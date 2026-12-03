/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 John Zheng <bluevisor@gmail.com>
 * Copyright(c) 2018-2019  Realtek Corporation
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * The hardware sequences are translated from the Linux rtw88 driver
 * (dual-licensed GPL-2.0 OR BSD-3-Clause; used here under BSD-3-Clause).
 */

#include <sys/cdefs.h>
#include "opt_wlan.h"

#include <sys/param.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/mbuf.h>
#include <sys/kernel.h>
#include <sys/socket.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/queue.h>
#include <sys/taskqueue.h>
#include <sys/bus.h>
#include <sys/endian.h>
#include <sys/linker.h>

#include <net/if.h>
#include <net/ethernet.h>
#include <net/if_media.h>

#include <net80211/ieee80211_var.h>
#include <net80211/ieee80211_radiotap.h>

#include <dev/rtwn/if_rtwnreg.h>
#include <dev/rtwn/if_rtwnvar.h>
#include <dev/rtwn/if_rtwn_debug.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_reg.h>
#include <dev/rtwn/rtl8821c/r21c_txpwr_tables.h>

/*
 * Transmit power. rtw88: rtw_phy_set_tx_power_level() and
 * rtw8821c_set_tx_power_index().
 *
 * The chip takes one power index (half dB steps, 0-63) per rate. It is the
 * calibrated value from the ROM for the channel group, plus the lower of
 * the rate's offset and the regulatory limit, both from tables.
 *
 * Not done yet: thermal tracking, which rtw88 adds as a slow correction.
 */

#define R21C_TXPWR_MAX		63
/* Used where the ROM holds no calibration. Low on purpose. */
#define R21C_TXPWR_UNCAL	0x20

enum {
	R21C_RS_CCK,
	R21C_RS_OFDM,
	R21C_RS_HT,
	R21C_RS_VHT
};

static int
r21c_rate_section(int ridx)
{
	if (ridx < 4)
		return (R21C_RS_CCK);
	if (ridx < 12)
		return (R21C_RS_OFDM);
	if (ridx < 20)
		return (R21C_RS_HT);
	return (R21C_RS_VHT);
}

/* Rate code as the chip numbers them. */
static uint8_t
r21c_rate_hw(int ridx)
{
	return (ridx < 20 ? ridx : 0x2c + (ridx - 20));
}

/* Signed 4-bit field of a ROM byte. */
static int
r21c_rom_diff(uint8_t byte, int high)
{
	int v = high ? byte >> 4 : byte & 0x0f;

	return (v >= 8 ? v - 16 : v);
}

/* Channel group the ROM calibration is stored by. rtw88: rtw_get_channel_group(). */
static int
r21c_chan_group(uint8_t chan, int cck)
{
	static const uint8_t last_5g[R21C_GROUPS_5G] = {
		42, 50, 58, 64, 106, 114, 122, 130, 138, 144, 155, 161, 171, 177
	};
	int i;

	if (chan <= 14) {
		if (chan == 14)
			return (cck ? 5 : 4);
		return (chan / 3);
	}
	for (i = 0; i < R21C_GROUPS_5G - 1; i++) {
		if (chan <= last_5g[i])
			break;
	}
	return (i);
}

/* Calibrated power for one rate, before offsets. */
static int
r21c_txpwr_base(struct r21c_softc *rs, uint8_t chan, int bw, int section)
{
	const struct r21c_txpwr_idx *rom = &rs->txpwr;
	int group = r21c_chan_group(chan, section == R21C_RS_CCK);
	int power, next;

	if (chan <= 14) {
		if (section == R21C_RS_CCK)
			power = rom->cck_2g[group];
		else
			power = rom->bw40_2g[group];
		if (power > R21C_TXPWR_MAX)
			return (R21C_TXPWR_UNCAL);

		if (section == R21C_RS_OFDM)
			power += r21c_rom_diff(rom->diff_2g[0], 0);
		else if (section != R21C_RS_CCK && bw == R21C_BW_20)
			power += r21c_rom_diff(rom->diff_2g[0], 1);
		return (power);
	}

	power = rom->bw40_5g[group];
	if (power > R21C_TXPWR_MAX)
		return (R21C_TXPWR_UNCAL);

	if (section == R21C_RS_OFDM)
		power += r21c_rom_diff(rom->diff_5g[0], 0);
	else if (bw == R21C_BW_20)
		power += r21c_rom_diff(rom->diff_5g[0], 1);
	else if (bw == R21C_BW_80) {
		/* 80 MHz sits between two 40 MHz calibration points. */
		next = rom->bw40_5g[MIN(group + 1, R21C_GROUPS_5G - 1)];
		if (next > R21C_TXPWR_MAX)
			next = power;
		power = (power + next) / 2 +
		    r21c_rom_diff(rom->diff_5g[6], 1);
	}
	return (power);
}

/*
 * Regulatory limit for one section: the lowest over every width from
 * 20 MHz up to the current one, each at its own center channel.
 */
static int
r21c_txpwr_limit(const uint8_t *cch, int bw, int section)
{
	int limit = R21C_TXPWR_MAX;
	int cur, i, v;

	if (section == R21C_RS_CCK || section == R21C_RS_OFDM)
		bw = R21C_BW_20;
	else if (section == R21C_RS_HT && bw > R21C_BW_40)
		bw = R21C_BW_40;

	for (cur = R21C_BW_20; cur <= bw; cur++) {
		if (cch[cur] <= 14) {
			/* Tables stop at 40 MHz and HT on this band. */
			if (cch[cur] == 0 || cur > R21C_BW_40 ||
			    section == R21C_RS_VHT)
				continue;
			v = r21c_pwr_lmt_2g[cur][section][cch[cur] - 1];
		} else {
			if (section == R21C_RS_CCK)
				continue;
			for (i = 0; i < nitems(r21c_pwr_lmt_chan_5g); i++) {
				if (r21c_pwr_lmt_chan_5g[i] == cch[cur])
					break;
			}
			if (i == nitems(r21c_pwr_lmt_chan_5g))
				continue;
			v = r21c_pwr_lmt_5g[cur][section - R21C_RS_OFDM][i];
		}
		if (v < limit)
			limit = v;
	}
	return (limit);
}

/*
 * Set the power of every rate for the current channel. cch[] is the center
 * channel for each width up to bw (cch[R21C_BW_20] is the primary channel).
 */
void
r21c_set_txpwr(struct rtwn_softc *sc, const uint8_t *cch, int bw)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const int band = cch[R21C_BW_20] <= 14 ? 0 : 1;
	uint32_t reg = 0;
	uint8_t hw;
	int ridx, section, offset, limit, power;

	/* No CCK rates on 5 GHz. */
	for (ridx = band == 0 ? 0 : 4; ridx < R21C_TXPWR_NRATES; ridx++) {
		section = r21c_rate_section(ridx);

		offset = r21c_pwr_by_rate[band][ridx];
		limit = r21c_txpwr_limit(cch, bw, section);
		if (limit < offset)
			offset = limit;

		power = r21c_txpwr_base(rs, cch[bw], bw, section) + offset;
		if (power < 0)
			power = 0;
		if (power > R21C_TXPWR_MAX)
			power = R21C_TXPWR_MAX;

		/* Four rates to a register. */
		hw = r21c_rate_hw(ridx);
		reg |= (uint32_t)power << ((hw & 3) * 8);
		if ((hw & 3) == 3 || ridx == R21C_TXPWR_NRATES - 1) {
			rtwn_bb_write(sc, R21C_TXAGC_A + (hw & 0xfc), reg);
			reg = 0;
		}
	}
}

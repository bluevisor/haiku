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

#include <dev/rtwn/if_rtwn_ridx.h>

#include <dev/rtwn/rtl8192c/r92c_rx_desc.h>
#include <dev/rtwn/rtl8812a/r12a_rx_desc.h>

#include <dev/rtwn/rtl8821c/r21c.h>

/*
 * Receive side. The Rx descriptor has the layout of the 8812A's; the
 * signal report in front of each frame ("PHY status") is this family's own.
 * rtw88: rtw8821c_query_rx_desc(), query_phy_status().
 */

void
r21c_get_rx_stats(struct rtwn_softc *sc, struct ieee80211_rx_stats *rxs,
    const void *desc, const void *physt_ptr)
{
	const struct r92c_rx_stat *stat = desc;
	const struct ieee80211_channel *c = sc->sc_ic.ic_curchan;
	uint32_t rxdw0, rxdw1, rxdw3, rxdw4;
	uint8_t rate;
	int is5ghz;

	rxdw0 = le32toh(stat->rxdw0);
	rxdw1 = le32toh(stat->rxdw1);
	rxdw3 = le32toh(stat->rxdw3);
	rxdw4 = le32toh(stat->rxdw4);
	rate = MS(rxdw3, R12A_RXDW3_RATE);

	if (rxdw4 & R12A_RXDW4_LDPC)
		rxs->c_pktflags |= IEEE80211_RX_F_LDPC;
	if (rxdw1 & R12A_RXDW1_AMPDU) {
		/* Only the first frame of an aggregate has a signal report. */
		if (rxdw0 & R92C_RXDW0_PHYST)
			rxs->c_pktflags |= IEEE80211_RX_F_AMPDU;
		else
			rxs->c_pktflags |= IEEE80211_RX_F_AMPDU_MORE;
	}

	if ((rxdw4 & R12A_RXDW4_SPLCP) &&
	    (RTWN_RATE_IS_HT(rate) || RTWN_RATE_IS_VHT(rate)))
		rxs->c_pktflags |= IEEE80211_RX_F_SHORTGI;

	switch (MS(rxdw4, R12A_RXDW4_BW)) {
	case R12A_RXDW4_BW20:
		rxs->c_width = IEEE80211_RX_FW_20MHZ;
		break;
	case R12A_RXDW4_BW40:
		rxs->c_width = IEEE80211_RX_FW_40MHZ;
		break;
	case R12A_RXDW4_BW80:
		rxs->c_width = IEEE80211_RX_FW_80MHZ;
		break;
	default:
		break;
	}

	is5ghz = c != IEEE80211_CHAN_ANYC && IEEE80211_IS_CHAN_5GHZ(c);
	if (RTWN_RATE_IS_CCK(rate)) {
		rxs->c_phytype = IEEE80211_RX_FP_11B;
		rxs->c_rate = ridx2rate[rate];
		rxs->c_pktflags |= IEEE80211_RX_F_CCK;
	} else if (RTWN_RATE_IS_OFDM(rate)) {
		rxs->c_phytype = is5ghz ?
		    IEEE80211_RX_FP_11A : IEEE80211_RX_FP_11G;
		rxs->c_rate = ridx2rate[rate];
		rxs->c_pktflags |= IEEE80211_RX_F_OFDM;
	} else if (RTWN_RATE_IS_HT(rate)) {
		rxs->c_phytype = is5ghz ?
		    IEEE80211_RX_FP_11NA : IEEE80211_RX_FP_11NG;
		rxs->c_rate = IEEE80211_RATE_MCS | RTWN_RIDX_TO_MCS(rate);
		rxs->c_pktflags |= IEEE80211_RX_F_HT;
	} else if (RTWN_RATE_IS_VHT(rate)) {
		/* net80211 has no VHT type here yet. */
		rxs->c_phytype = IEEE80211_RX_FP_11NA;
		rxs->c_vhtnss = (rate - RTWN_RIDX_VHT_MCS_SHIFT) / 10;
		rxs->c_rate = (rate - RTWN_RIDX_VHT_MCS_SHIFT) % 10;
		rxs->c_pktflags |= IEEE80211_RX_F_VHT;
	}
}

/*
 * Received power in dBm from the signal report. The report comes in
 * "pages": 0 for CCK frames (gain settings the receiver chose), 1 for
 * everything else (measured power).
 */
int8_t
r21c_get_rssi(struct rtwn_softc *sc, void *physt)
{
	/* Gain of each low-noise-amplifier step, by board type. */
	static const int8_t lna_gain_rfe0[8] = {
		22, 8, -6, -22, -31, -40, -46, -52
	};
	static const int8_t lna_gain[16] = {
		10, 6, 2, -2, -6, -10, -14, -17,
		-20, -24, -28, -31, -34, -37, -40, -44
	};
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint8_t *p = physt;
	uint32_t w0, w3;
	int lna, vga, power;

	w0 = le32dec(p);
	w3 = le32dec(p + 12);

	switch (w0 & 0xf) {
	case 0:
		vga = (w3 >> 8) & 0x1f;
		lna = ((w3 >> 13) & 0x7) | ((w3 >> 23) & 0x1) << 3;
		if (rs->rfe_option == 0) {
			if (lna >= nitems(lna_gain_rfe0))
				return (-120);
			power = lna_gain_rfe0[lna];
		} else
			power = lna_gain[lna];
		power -= 2 * vga;
		break;
	case 1:
		power = (int)((w0 >> 8) & 0xff) - 110;
		break;
	default:
		return (-120);
	}

	if (power < -120)
		power = -120;
	if (power > 0)
		power = 0;
	return (power);
}

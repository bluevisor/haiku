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
#include <dev/rtwn/rtl8821c/r21c_rom.h>

/* rtw88: rtw8821c_read_efuse(), USB layout. */
void
r21c_parse_rom(struct rtwn_softc *sc, uint8_t *buf)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	struct r12a_softc *rs12 = &rs->rs12;
	const struct r21c_rom *rom = (const struct r21c_rom *)buf;

	rs->rfe_option = rom->rfe_option & 0x1f;
	rs->pkg_type = (rom->rfe_option & 0x20) ? 1 : 0;
	switch (rs->rfe_option) {
	case 0x2:
	case 0x4:
	case 0x7:
	case 0xa:
	case 0xc:
	case 0xf:
		rs->rfe_btg = 1;
		break;
	}

	rs12->rfe_type = rs->rfe_option;
	rs12->board_type = MS(rom->rf_board_option, R92C_ROM_RF1_BOARD_TYPE);
	rs12->regulatory = MS(rom->rf_board_option, R92C_ROM_RF1_REGULATORY);
	rs12->crystalcap = rom->xtal_k;
	rs12->tx_bbswing_2g = rom->tx_bb_swing_setting_2g;
	rs12->tx_bbswing_5g = rom->tx_bb_swing_setting_5g;
	rs12->bt_coex = 1;
	rs12->bt_ant_num = 0;
	sc->thermal_meter = rom->thermal_meter;
	rs->txpwr = rom->txpwr[0];
	/*
	 * Boards with 2.4 GHz on the path shared with Bluetooth keep that
	 * band's calibration in the second slot.
	 */
	if (rs->rfe_option == 2 || rs->rfe_option == 4) {
		memcpy(rs->txpwr.cck_2g, rom->txpwr[1].cck_2g,
		    sizeof(rs->txpwr.cck_2g));
		memcpy(rs->txpwr.bw40_2g, rom->txpwr[1].bw40_2g,
		    sizeof(rs->txpwr.bw40_2g));
		memcpy(rs->txpwr.diff_2g, rom->txpwr[1].diff_2g,
		    sizeof(rs->txpwr.diff_2g));
	}

	IEEE80211_ADDR_COPY(sc->sc_ic.ic_macaddr, rom->macaddr);

	device_printf(sc->sc_dev,
	    "RTL8821C cut %c, RFE type %d%s, crystal cap 0x%02x, "
	    "channel plan 0x%02x, address %s\n", 'A' + rs->cut,
	    rs->rfe_option, rs->rfe_btg ? " (2.4 GHz on the BT path)" : "",
	    rom->xtal_k, rom->channel_plan, ether_sprintf(sc->sc_ic.ic_macaddr));
}

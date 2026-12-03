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

extern int r21cu_trace;

/* Change some bits of a radio register. */
static void
r21c_rf_setbits(struct rtwn_softc *sc, uint8_t addr, uint32_t clr,
    uint32_t set)
{
	r21c_rf_write(sc, 0, addr,
	    (r21c_rf_read(sc, 0, addr) & ~clr) | set);
}

/*
 * The antenna switch inside the chip: 5 GHz, 2.4 GHz on the Wi-Fi path,
 * or 2.4 GHz on the path shared with Bluetooth (BTG), depending on the
 * board. rtw88: rtw8821c_switch_rf_set().
 */
static void
r21c_switch_rf_set(struct rtwn_softc *sc, int is5ghz)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	uint32_t reg;

	rtwn_setbits_4(sc, R21C_CPU_DMEM_CON, 0, R21C_CPU_DMEM_CON_WL_PLATFORM_RST);
	rtwn_setbits_4(sc, R21C_SYS_CTRL, 0, R21C_SYS_CTRL_FEN_EN);

	reg = rtwn_bb_read(sc, R21C_RFECTL);
	reg &= ~(R21C_RFECTL_BTG | R21C_RFECTL_CTRL | R21C_RFECTL_WL |
	    R21C_RFECTL_WLG | R21C_RFECTL_WLA);
	if (is5ghz)
		reg |= R21C_RFECTL_WL | R21C_RFECTL_WLA;
	else if (rs->rfe_btg) {
		reg |= R21C_RFECTL_BTG;
		rtwn_bb_setbits(sc, R21C_ENRXCCA, 0x00ff0000, 0x0e << 16);
		rtwn_bb_setbits(sc, R21C_ENTXCCK, 0x0000ffff, 0xfc84);
	} else {
		reg |= R21C_RFECTL_WL | R21C_RFECTL_WLG;
		rtwn_bb_setbits(sc, R21C_ENRXCCA, 0x00ff0000, 0x12 << 16);
		rtwn_bb_setbits(sc, R21C_ENTXCCK, 0x0000ffff, 0x7532);
	}
	rtwn_bb_write(sc, R21C_RFECTL, reg);
}

/*
 * rtw88: rtw8821c_set_channel_bb(). chan is the center of the whole channel,
 * sc_idx says where the primary 20 MHz sits inside it (R21C_SC_*).
 */
static void
r21c_set_chan_bb(struct rtwn_softc *sc, uint8_t chan, int bw, int sc_idx)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	uint32_t val;

	if (chan <= 14) {
		rtwn_bb_setbits(sc, R21C_RXPSEL, 0, 0x10000000);
		rtwn_setbits_4(sc, R21C_CCK_CHECK, 0x80, 0);
		rtwn_bb_setbits(sc, R21C_ENTXCCK, 0x00040000, 0);
		rtwn_bb_setbits(sc, R21C_RXCCAMSK, 0x0000fc00, 15 << 10);
		rtwn_bb_setbits(sc, R21C_TXSCALE_A, 0x00000f00, 0);
		rtwn_bb_setbits(sc, R21C_CLKTRK, 0x1ffe0000, 0x96a << 17);

		/* CCK transmit filter. */
		if (chan == 14) {
			rtwn_bb_write(sc, R21C_TXSF2, 0x0000b81c);
			rtwn_bb_setbits(sc, R21C_TXSF6, 0x0000ffff, 0);
			rtwn_bb_write(sc, R21C_TXFILTER, 0x00003667);
		} else {
			rtwn_bb_write(sc, R21C_TXSF2, rs->ch_param[0]);
			rtwn_bb_setbits(sc, R21C_TXSF6, 0x0000ffff,
			    rs->ch_param[1] & 0xffff);
			rtwn_bb_write(sc, R21C_TXFILTER, rs->ch_param[2]);
		}
	} else {
		rtwn_bb_setbits(sc, R21C_ENTXCCK, 0, 0x00040000);
		rtwn_setbits_4(sc, R21C_CCK_CHECK, 0, 0x80);
		rtwn_bb_setbits(sc, R21C_RXPSEL, 0x10000000, 0);
		rtwn_bb_setbits(sc, R21C_RXCCAMSK, 0x0000fc00, 15 << 10);

		if (chan <= 64)
			val = 1;
		else if (chan <= 144)
			val = 2;
		else
			val = 3;
		rtwn_bb_setbits(sc, R21C_TXSCALE_A, 0x00000f00, val << 8);

		if (chan <= 48)
			val = 0x494;
		else if (chan <= 64)
			val = 0x453;
		else if (chan <= 116)
			val = 0x452;
		else
			val = 0x412;
		rtwn_bb_setbits(sc, R21C_CLKTRK, 0x1ffe0000, val << 17);
	}

	val = rtwn_bb_read(sc, R21C_ADCCLK);
	switch (bw) {
	case R21C_BW_40:
		/* Which half the CCK receiver listens to. */
		rtwn_bb_setbits(sc, R21C_RXSB, 0x10,
		    sc_idx == R21C_SC_20_UPPER ? 0x10 : 0);
		val = (val & 0xff3ff300) | 0x20020000 |
		    ((sc_idx & 0xf) << 2) | R21C_BW_40;
		break;
	case R21C_BW_80:
		val = (val & 0xfcffcf00) | 0x40040000 |
		    ((sc_idx & 0xf) << 2) | R21C_BW_80;
		break;
	default:
		val = (val & 0xffcffc00) | 0x10010000;
		break;
	}
	rtwn_bb_write(sc, R21C_ADCCLK, val);
	rtwn_bb_setbits(sc, R21C_ADC160, 0, 0x40000000);
}

/* rtw88: rtw_set_channel_mac(). */
static void
r21c_set_chan_mac(struct rtwn_softc *sc, uint8_t chan, int bw, int sc_idx)
{
	uint8_t sc40 = 0;

	/*
	 * Where narrower frames go inside the channel: the primary 20 MHz,
	 * and on an 80 MHz channel the 40 MHz half holding it.
	 */
	if (bw == R21C_BW_80) {
		sc40 = (sc_idx == R21C_SC_20_UPPER ||
		    sc_idx == R21C_SC_20_UPMOST) ?
		    R21C_SC_40_UPPER : R21C_SC_40_LOWER;
	}
	rtwn_write_1(sc, R21C_DATA_SC, (sc_idx & 0xf) | (sc40 << 4));
	rtwn_setbits_4(sc, R21C_WMAC_TRXPTCL_CTL, 0x00000180,
	    bw == R21C_BW_80 ? 0x100 : bw == R21C_BW_40 ? 0x080 : 0);

	/* The MAC always runs from the 80 MHz clock. */
	rtwn_setbits_4(sc, R21C_AFE_XTAL_CTRL, 0x00300000, 0);
	rtwn_write_1(sc, R21C_USTIME_TSF, 80);
	rtwn_write_1(sc, R21C_USTIME_EDCA, 80);

	/* No CCK on 5 GHz. */
	rtwn_setbits_1(sc, R21C_CCK_CHECK, 0x80, chan > 14 ? 0x80 : 0);
}

/* rtw88: rtw8821c_set_channel_rf(). */
static void
r21c_set_chan_rf(struct rtwn_softc *sc, uint8_t chan, int bw)
{
	uint32_t reg18;

	reg18 = r21c_rf_read(sc, 0, R21C_RF_CHNLBW);
	reg18 &= ~(R21C_RF_CHNLBW_BAND_M | R21C_RF_CHNLBW_CHNL_M |
	    R21C_RF_CHNLBW_RFSI_M | R21C_RF_CHNLBW_BW_M);
	reg18 |= chan;
	if (chan > 14)
		reg18 |= R21C_RF_CHNLBW_BAND_5G;
	if (chan >= 100 && chan <= 140)
		reg18 |= R21C_RF_CHNLBW_RFSI_GE;
	else if (chan > 140)
		reg18 |= R21C_RF_CHNLBW_RFSI_GT;
	reg18 |= bw == R21C_BW_80 ? R21C_RF_CHNLBW_BW_80 :
	    bw == R21C_BW_40 ? R21C_RF_CHNLBW_BW_40 : R21C_RF_CHNLBW_BW_20;

	r21c_switch_rf_set(sc, chan > 14);
	if (chan <= 14) {
		r21c_rf_setbits(sc, R21C_RF_LUTDBG, 0, 0x40);
		r21c_rf_setbits(sc, 0x64, 0, 0xf);
	} else
		r21c_rf_setbits(sc, R21C_RF_LUTDBG, 0x40, 0);

	r21c_rf_write(sc, 0, R21C_RF_CHNLBW, reg18);

	/* Make the synthesizer lock on the new channel. */
	r21c_rf_setbits(sc, R21C_RF_XTALX2, 0x80000, 0);
	r21c_rf_setbits(sc, R21C_RF_XTALX2, 0, 0x80000);
}

/*
 * Tune to a channel, 20, 40 or 80 MHz wide.
 * rtw88: rtw_update_channel() and rtw8821c_set_channel().
 */
void
r21c_set_chan(struct rtwn_softc *sc, struct ieee80211_channel *c)
{
	static const uint16_t swing2setting[4] = { 0x200, 0x16a, 0x101, 0x0b6 };
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint8_t pri = c->ic_ieee;
	uint8_t cch[R21C_BW_80 + 1] = { pri, 0, 0 };
	uint8_t chan, swing;
	int bw, sc_idx;

	/* Center of the whole channel, and where the primary sits in it. */
	chan = rtwn_chan2centieee(c);
	sc_idx = R21C_SC_DONT_CARE;
	bw = R21C_BW_20;
	if (IEEE80211_IS_CHAN_VHT80(c) && chan != pri) {
		bw = R21C_BW_80;
		if (pri > chan) {
			sc_idx = pri - chan == 2 ?
			    R21C_SC_20_UPPER : R21C_SC_20_UPMOST;
			cch[R21C_BW_40] = chan + 4;
		} else {
			sc_idx = chan - pri == 2 ?
			    R21C_SC_20_LOWER : R21C_SC_20_LOWEST;
			cch[R21C_BW_40] = chan - 4;
		}
	} else if ((IEEE80211_IS_CHAN_HT40(c) || IEEE80211_IS_CHAN_VHT40(c)) &&
	    chan != pri) {
		bw = R21C_BW_40;
		sc_idx = pri > chan ? R21C_SC_20_UPPER : R21C_SC_20_LOWER;
	} else
		chan = pri;
	cch[bw] = chan;

	if (r21cu_trace >= 1) {
		struct ieee80211com *ic = &sc->sc_ic;
		const uint32_t base = c->ic_flags &
		    ~(IEEE80211_CHAN_HT | IEEE80211_CHAN_VHT);

		device_printf(sc->sc_dev, "rtw CHAN primary %d center %d "
		    "width %d position %d flags 0x%x; list has ht40+ %d "
		    "ht40- %d vht80 %d\n", pri, chan, 20 << bw, sc_idx,
		    c->ic_flags,
		    ieee80211_find_channel(ic, c->ic_freq,
		    base | IEEE80211_CHAN_HT40U) != NULL,
		    ieee80211_find_channel(ic, c->ic_freq,
		    base | IEEE80211_CHAN_HT40D) != NULL,
		    ieee80211_find_channel(ic, c->ic_freq,
		    base | IEEE80211_CHAN_HT40U | IEEE80211_CHAN_VHT80) != NULL ||
		    ieee80211_find_channel(ic, c->ic_freq,
		    base | IEEE80211_CHAN_HT40D | IEEE80211_CHAN_VHT80) != NULL);
	}

	r21c_set_chan_bb(sc, chan, bw, sc_idx);

	/* Baseband output scale from the ROM. */
	swing = chan <= 14 ? rs->rs12.tx_bbswing_2g : rs->rs12.tx_bbswing_5g;
	if (swing > 9)
		swing = 0;
	rtwn_bb_setbits(sc, R21C_TXSCALE_A, 0xffe00000,
	    (uint32_t)swing2setting[swing / 3] << 21);

	r21c_set_chan_mac(sc, chan, bw, sc_idx);
	r21c_set_chan_rf(sc, chan, bw);
	r21c_coex_set_band(sc, chan > 14);

	/* Digital filters. rtw88: rtw8821c_set_channel_rxdfir(). */
	rtwn_bb_setbits(sc, R21C_ACBB0, 0x30000000, 0x20000000);
	rtwn_bb_setbits(sc, R21C_ACBBRXFIR, 0x30000000,
	    bw == R21C_BW_80 ? 0x10000000 : 0x20000000);
	rtwn_bb_setbits(sc, R21C_TXDFIR, 0x80000000,
	    bw == R21C_BW_20 ? 0x80000000 : 0);
	rtwn_bb_setbits(sc, R21C_CHFIR, 0x80000000,
	    bw == R21C_BW_80 ? 0x80000000 : 0);

	r21c_set_txpwr(sc, cch, bw);
}

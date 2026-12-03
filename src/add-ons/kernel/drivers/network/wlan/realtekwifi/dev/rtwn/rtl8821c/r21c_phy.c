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
#include <dev/rtwn/rtl8821c/r21c_tables.h>

/*
 * Radio registers. A read goes through a mirror of the radio's registers
 * in the baseband address space, a write through the serial interface.
 * rtw88: rtw_phy_read_rf(), rtw_phy_write_rf_reg_sipi().
 */
uint32_t
r21c_rf_read(struct rtwn_softc *sc, int chain, uint8_t addr)
{
	return (rtwn_bb_read(sc, R21C_RF_MIRROR + (addr << 2)) &
	    R21C_RF_DATA_M);
}

void
r21c_rf_write(struct rtwn_softc *sc, int chain, uint8_t addr, uint32_t val)
{
	rtwn_bb_write(sc, R21C_RF_SIPI,
	    ((uint32_t)addr << 20 | (val & R21C_RF_DATA_M)) & 0x0fffffff);
	rtwn_delay(sc, 13);
}

/*
 * Register tables are lists of (address, value) pairs with IF / ELSE IF /
 * ELSE / END IF marker pairs in between, which select the entries for
 * this board (front end type, package, bus and chip revision).
 * rtw88: rtw_parse_tbl_phy_cond().
 */
#define R21C_COND_POS		0x80000000
#define R21C_COND_NEG		0x40000000
#define R21C_COND_BRANCH(_c)	(((_c) >> 28) & 0x3)
#define R21C_COND_BRANCH_ELSE	2
#define R21C_COND_BRANCH_ENDIF	3
#define R21C_COND_CUT(_c)	(((_c) >> 24) & 0xf)
#define R21C_COND_PKG(_c)	(((_c) >> 12) & 0xf)
#define R21C_COND_INTF(_c)	(((_c) >> 8) & 0xf)
#define R21C_COND_RFE(_c)	((_c) & 0xff)
#define R21C_COND_INTF_USB	0x2

enum r21c_table_kind {
	R21C_TABLE_MAC,
	R21C_TABLE_BB,
	R21C_TABLE_AGC,
	R21C_TABLE_RF
};

static int
r21c_table_cond_match(struct rtwn_softc *sc, uint32_t cond)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint8_t cut = rs->cut != 0 ? rs->cut : 15;
	const uint8_t pkg = rs->pkg_type != 0 ? rs->pkg_type : 15;

	if (R21C_COND_CUT(cond) != 0 && R21C_COND_CUT(cond) != cut)
		return (0);
	if (R21C_COND_PKG(cond) != 0 && R21C_COND_PKG(cond) != pkg)
		return (0);
	if (R21C_COND_INTF(cond) != 0 &&
	    R21C_COND_INTF(cond) != R21C_COND_INTF_USB)
		return (0);
	return (R21C_COND_RFE(cond) == rs->rfe_option);
}

static void
r21c_table_entry(struct rtwn_softc *sc, enum r21c_table_kind kind,
    uint32_t addr, uint32_t val)
{
	switch (kind) {
	case R21C_TABLE_MAC:
		rtwn_write_1(sc, addr, val);
		break;
	case R21C_TABLE_AGC:
		rtwn_bb_write(sc, addr, val);
		break;
	case R21C_TABLE_BB:
		/* A few addresses mean "wait". */
		switch (addr) {
		case 0xfe:
			rtwn_delay(sc, 50000);
			break;
		case 0xfd:
			rtwn_delay(sc, 5000);
			break;
		case 0xfc:
			rtwn_delay(sc, 1000);
			break;
		case 0xfb:
			rtwn_delay(sc, 50);
			break;
		case 0xfa:
			rtwn_delay(sc, 5);
			break;
		case 0xf9:
			rtwn_delay(sc, 1);
			break;
		default:
			rtwn_bb_write(sc, addr, val);
			break;
		}
		break;
	case R21C_TABLE_RF:
		if (addr == 0xffe)
			rtwn_delay(sc, 50000);
		else if (addr == 0xfe)
			rtwn_delay(sc, 100);
		else {
			r21c_rf_write(sc, 0, addr, val);
			rtwn_delay(sc, 1);
		}
		break;
	}
}

static void
r21c_load_table(struct rtwn_softc *sc, enum r21c_table_kind kind,
    const uint32_t *tbl, int nitems)
{
	uint32_t cond = 0;
	int matched = 1, skipped = 0;
	int i;

	for (i = 0; i + 1 < nitems; i += 2) {
		const uint32_t addr = tbl[i], val = tbl[i + 1];

		if (addr & R21C_COND_POS) {
			switch (R21C_COND_BRANCH(addr)) {
			case R21C_COND_BRANCH_ENDIF:
				matched = 1;
				skipped = 0;
				break;
			case R21C_COND_BRANCH_ELSE:
				matched = !skipped;
				break;
			default:	/* IF, ELSE IF */
				cond = addr;
				break;
			}
		} else if (addr & R21C_COND_NEG) {
			/* End of an IF / ELSE IF condition. */
			if (!skipped && r21c_table_cond_match(sc, cond))
				matched = skipped = 1;
			else
				matched = 0;
		} else if (matched)
			r21c_table_entry(sc, kind, addr, val);
	}
}

#define R21C_LOAD_TABLE(_sc, _kind, _tbl)	\
	r21c_load_table((_sc), (_kind), (_tbl), nitems(_tbl))

/*
 * Baseband and radio setup: power them, load the register tables, tune
 * the crystal. rtw88: rtw8821c_phy_set_param().
 */
void
r21c_phy_init(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint8_t crystalcap = rs->rs12.crystalcap & 0x3f;
	uint8_t val;

	/* Power the baseband and radio, and pulse the baseband reset. */
	val = rtwn_read_1(sc, R21C_SYS_FUNC_EN) | R21C_SYS_FUNC_EN_PCIEA;
	rtwn_write_1(sc, R21C_SYS_FUNC_EN, val);
	val |= R21C_SYS_FUNC_EN_BB_RSTB | R21C_SYS_FUNC_EN_BB_GLB_RST;
	rtwn_write_1(sc, R21C_SYS_FUNC_EN, val);
	rtwn_write_1(sc, R21C_SYS_FUNC_EN, val &
	    ~(R21C_SYS_FUNC_EN_BB_RSTB | R21C_SYS_FUNC_EN_BB_GLB_RST));
	rtwn_write_1(sc, R21C_SYS_FUNC_EN, val);

	rtwn_write_1(sc, R21C_RF_CTRL, R21C_RF_CTRL_ON);
	rtwn_delay(sc, 10);
	rtwn_write_1(sc, R21C_WLRF1 + 3, R21C_RF_CTRL_ON);
	rtwn_delay(sc, 10);

	rtwn_bb_setbits(sc, R21C_RXPSEL, R21C_RXPSEL_RST, 0);

	R21C_LOAD_TABLE(sc, R21C_TABLE_MAC, r21c_mac_tbl);
	R21C_LOAD_TABLE(sc, R21C_TABLE_BB, r21c_bb_tbl);
	R21C_LOAD_TABLE(sc, R21C_TABLE_AGC, r21c_agc_tbl);
	/* Front ends that receive 2.4 GHz on the Bluetooth path. */
	if (rs->rfe_option == 2 || rs->rfe_option == 4)
		R21C_LOAD_TABLE(sc, R21C_TABLE_AGC, r21c_agc_btg_type2_tbl);
	R21C_LOAD_TABLE(sc, R21C_TABLE_RF, r21c_rf_a_tbl);

	rtwn_setbits_4(sc, R21C_AFE_XTAL_CTRL, 0x7e000000,
	    (uint32_t)crystalcap << 25);
	rtwn_setbits_4(sc, R21C_AFE_PLL_CTRL, 0x0000007e, crystalcap << 1);
	rtwn_bb_setbits(sc, R21C_CCK0_FAREPORT, 0x00440000, 0);

	rtwn_bb_setbits(sc, R21C_RXPSEL, 0, R21C_RXPSEL_RST);

	/* Transmit filter values of the tables; channel 14 changes them. */
	rs->ch_param[0] = rtwn_bb_read(sc, R21C_TXSF2);
	rs->ch_param[1] = rtwn_bb_read(sc, R21C_TXSF6);
	rs->ch_param[2] = rtwn_bb_read(sc, R21C_TXFILTER);

	/* Beamforming defaults. rtw88: rtw8821c_phy_bf_init(). */
	rtwn_setbits_4(sc, R21C_MU_TX_CTL, 0x0000f0bf, 0x0001a000);
	rtwn_write_1(sc, R21C_WMAC_MU_BF_OPTION, 0x70);
	rtwn_write_2(sc, R21C_WMAC_MU_BF_CTL, 0);
	rtwn_setbits_4(sc, R21C_TXBF_CTRL, 0, 0x40000000);
	rtwn_write_1(sc, R21C_NDPA_OPT_CTRL, 0x10);
	rtwn_setbits_4(sc, R21C_BBPSF_CTRL, 0x3f000000, 0x04000000);
	rtwn_bb_write(sc, 0x1c94, 0xafffafff);
}

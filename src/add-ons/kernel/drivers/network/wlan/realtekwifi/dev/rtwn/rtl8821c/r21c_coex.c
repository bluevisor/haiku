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

#include <dev/rtwn/rtl8188e/r88e.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_reg.h>

/*
 * Wi-Fi and Bluetooth of this chip share the antenna. Who may use it is
 * decided per packet by an arbiter in the chip (PTA) from the "grant"
 * signals; this file sets the arbiter up so that Wi-Fi is served whenever
 * it asks. There is none of the traffic-dependent scheduling that the
 * Linux driver does (rtw88: coex.c); with Bluetooth idle it is not needed.
 */

/*
 * rtw88: rtw_coex_power_on_setting(), rtw_coex_init_hw_config() and the
 * antenna setup of rtw_coex_set_ant_path(COEX_SET_ANT_2G).
 */
int
r21c_coex_init(struct rtwn_softc *sc)
{
	static const uint8_t leak_ap[] = { 0x0c, 0x01 };
	static const uint8_t tdma_off[] = { 0x00, 0x00, 0x00, 0x00, 0x00 };
	struct r21c_softc *rs = R21C_SOFTC(sc);
	uint32_t val;
	int error;

	rtwn_setbits_1(sc, R21C_SYS_FUNC_EN, 0,
	    R21C_SYS_FUNC_EN_BB_GLB_RST | R21C_SYS_FUNC_EN_BB_RSTB);

	/* Which side wins in each traffic situation: Wi-Fi, always. */
	rtwn_write_4(sc, R21C_BT_COEX_TABLE0, 0x55555555);
	rtwn_write_4(sc, R21C_BT_COEX_TABLE1, 0x55555555);
	rtwn_write_4(sc, R21C_BT_COEX_BRK_TABLE, 0xf0ffffff);

	rtwn_write_1(sc, 0xff1a, 0);

	/* Pins that could carry the grant signals carry something else. */
	rtwn_setbits_4(sc, R21C_PAD_CTRL1, 0x01108000, 0);
	rtwn_setbits_4(sc, R21C_GPIO_MUXCFG, R21C_GPIO_MUXCFG_FSPI_EN, 0);
	rtwn_setbits_4(sc, R21C_SYS_SDIO_CTRL, 0x08040000, 0);

#ifndef RTWN_WITHOUT_UCODE
	error = r88e_fw_cmd(sc, R21C_H2C_COEX_CTRL, leak_ap, sizeof(leak_ap));
	if (error != 0)
		return (error);
#endif

	/* rtw88: rtw8821c_coex_cfg_init(). */
	rtwn_setbits_1(sc, R21C_BCN_CTRL, 0, R21C_BCN_CTRL_EN_BCN);
	rtwn_setbits_1(sc, R21C_BT_TDMA_TIME, 0x3f, 5);
	rtwn_write_1(sc, R21C_BT_STAT_CTRL, 1);
	rtwn_setbits_4(sc, R21C_GPIO_MUXCFG, 0, 0x00000220);
	rtwn_setbits_1(sc, R21C_QUEUE_CTRL, 0x20, 0x10);
	rtwn_setbits_2(sc, R21C_BT_COEX_V2, 0, 0x1000);
	/* High priority for responses, beacons and the beacon queue. */
	rtwn_setbits_1(sc, R21C_BT_COEX_TABLE_H, 0, 0x18);
	rtwn_setbits_1(sc, R21C_BT_COEX_TABLE_H + 3, 0, 0x08);

	/* Both grants come from the arbiter (not forced low or high). */
	error = r21c_ltecoex_read(sc, R21C_LTECOEX_GNT, &val);
	if (error == 0) {
		error = r21c_ltecoex_write(sc, R21C_LTECOEX_GNT,
		    val & ~(R21C_LTECOEX_GNT_BT | R21C_LTECOEX_GNT_WL));
	}
	if (error != 0)
		return (error);
	rs->coex_5ghz = 0;

	/* The Wi-Fi side controls the antenna path... */
	rtwn_setbits_1(sc, R21C_SYS_SDIO_CTRL + 3, 0, 0x04);
	/* ...through the baseband's antenna switch pins. */
	rtwn_setbits_4(sc, R21C_LED_CFG, R21C_LED_CFG_DPDT_SEL_EN,
	    R21C_LED_CFG_DPDT_WL_SEL);
	rtwn_setbits_1(sc, R21C_RFE_CTRL8, 0xff, 0x77);
	rtwn_bb_setbits(sc, R21C_RFE_CTRL8, 0xf0000000,
	    (rs->rfe_option == 3 || rs->rfe_option == 4) ?
	    0x10000000 : 0x20000000);
	rtwn_setbits_1(sc, R21C_CTRL_TYPE, 0, 0x30);

	/* Tell Bluetooth that Wi-Fi is on and active. */
	rtwn_write_2(sc, R21C_WIFI_BT_INFO, 0x8003);

#ifndef RTWN_WITHOUT_UCODE
	/* No time slicing between the two. */
	error = r88e_fw_cmd(sc, R21C_H2C_COEX_TDMA, tdma_off,
	    sizeof(tdma_off));
#endif
	return (error);
}

/*
 * On 5 GHz Bluetooth is not in the way, and Wi-Fi's grant is forced on
 * instead of left to the arbiter, as the Linux driver does.
 * rtw88: rtw_coex_set_ant_path(COEX_SET_ANT_5G / COEX_SET_ANT_2G).
 */
void
r21c_coex_set_band(struct rtwn_softc *sc, int is5ghz)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	uint32_t val;

	if (rs->coex_5ghz == is5ghz)
		return;
	if (r21c_ltecoex_read(sc, R21C_LTECOEX_GNT, &val) != 0)
		return;
	val &= ~(R21C_LTECOEX_GNT_BT | R21C_LTECOEX_GNT_WL);
	if (is5ghz)
		val |= R21C_LTECOEX_GNT_WL;
	if (r21c_ltecoex_write(sc, R21C_LTECOEX_GNT, val) == 0)
		rs->coex_5ghz = is5ghz;
}

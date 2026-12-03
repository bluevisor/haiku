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

/* One step of a power sequence (rtw88's rtw_pwr_seq_cmd, USB steps only). */
struct r21c_pwr_cmd {
	uint16_t	addr;	/* register, or the delay for R21C_PWR_DELAY */
	uint8_t		cut_mask;
	uint8_t		cmd;
#define R21C_PWR_WRITE		1
#define R21C_PWR_POLLING	2
#define R21C_PWR_DELAY		3
#define R21C_PWR_END		4
	uint8_t		mask;
	uint8_t		value;	/* for R21C_PWR_DELAY: 0 = us, 1 = ms */
};

#include <dev/rtwn/rtl8821c/r21c_pwrseq.h>

#define R21C_PWR_POLL_COUNT	20000
#define R21C_PWR_POLL_DELAY	50	/* us */

static int
r21c_pwr_seq(struct rtwn_softc *sc, const struct r21c_pwr_cmd *cmd)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint8_t cut_mask = 1 << (rs->cut + 1);
	int ntries;

	for (; cmd->cmd != R21C_PWR_END; cmd++) {
		if (!(cmd->cut_mask & cut_mask))
			continue;

		switch (cmd->cmd) {
		case R21C_PWR_WRITE:
			rtwn_setbits_1(sc, cmd->addr, cmd->mask,
			    cmd->value & cmd->mask);
			break;
		case R21C_PWR_POLLING:
			for (ntries = 0; ntries < R21C_PWR_POLL_COUNT;
			    ntries++) {
				if ((rtwn_read_1(sc, cmd->addr) & cmd->mask) ==
				    (cmd->value & cmd->mask))
					break;
				rtwn_delay(sc, R21C_PWR_POLL_DELAY);
			}
			if (ntries == R21C_PWR_POLL_COUNT) {
				device_printf(sc->sc_dev,
				    "%s: register 0x%04x & 0x%02x never became "
				    "0x%02x\n", __func__, cmd->addr, cmd->mask,
				    cmd->value & cmd->mask);
				return (ETIMEDOUT);
			}
			break;
		case R21C_PWR_DELAY:
			rtwn_delay(sc, cmd->value ? cmd->addr * 1000 :
			    cmd->addr);
			break;
		}
	}

	return (0);
}

/* rtw88: rtw_mac_pre_system_cfg(), USB path. */
static void
r21c_pre_system_cfg(struct rtwn_softc *sc)
{
	rtwn_write_1(sc, R21C_RSV_CTRL, 0);

	/* Pin mux: the PA and LNA enables are shared with Bluetooth. */
	rtwn_setbits_4(sc, R21C_PAD_CTRL1, 0,
	    R21C_PAD_CTRL1_PAPE_WLBT_SEL | R21C_PAD_CTRL1_LNAON_WLBT_SEL);
	rtwn_setbits_4(sc, R21C_LED_CFG,
	    R21C_LED_CFG_PAPE_SEL_EN | R21C_LED_CFG_LNAON_SEL_EN, 0);
	rtwn_setbits_4(sc, R21C_GPIO_MUXCFG, 0, R21C_GPIO_MUXCFG_WLRFE_4_5_EN);

	/* Keep the baseband and the radio off until they are configured. */
	rtwn_setbits_1(sc, R21C_SYS_FUNC_EN,
	    R21C_SYS_FUNC_EN_BB_RSTB | R21C_SYS_FUNC_EN_BB_GLB_RST, 0);
	rtwn_setbits_1(sc, R21C_RF_CTRL,
	    R21C_RF_CTRL_SDM_RSTB | R21C_RF_CTRL_RSTB | R21C_RF_CTRL_EN, 0);
	rtwn_setbits_4(sc, R21C_WLRF1, R21C_WLRF1_BBRF_EN, 0);
}

/* rtw88: rtw_mac_power_switch(). EALREADY when already in that state. */
static int
r21c_power_switch(struct rtwn_softc *sc, int on)
{
	uint8_t rpwm;
	int cur, error;

	/* Tell a still running firmware about the change. */
	rpwm = rtwn_read_1(sc, R21C_USB_HRPWM);
	if (rtwn_read_2(sc, R21C_MCUFW_CTRL) == R21C_MCUFW_CTRL_FW_RUNNING) {
		rpwm = (rpwm ^ R21C_USB_HRPWM_TOGGLE) & R21C_USB_HRPWM_TOGGLE;
		rtwn_write_1(sc, R21C_USB_HRPWM, rpwm);
	}

	if (rtwn_read_1(sc, R21C_CR) == R21C_CR_POWERED_OFF)
		cur = 0;
	else if (rtwn_read_1(sc, R21C_SYS_STATUS1 + 1) & 0x01)
		cur = 0;
	else
		cur = 1;

	if (!on == !cur)
		return (EALREADY);

	if (on) {
		error = r21c_pwr_seq(sc, r21c_pwr_carddis_to_cardemu);
		if (error == 0)
			error = r21c_pwr_seq(sc, r21c_pwr_cardemu_to_act);
		rtwn_setbits_1(sc, R21C_SYS_STATUS1 + 1, 0x01, 0);
	} else {
		error = r21c_pwr_seq(sc, r21c_pwr_act_to_cardemu);
		if (error == 0)
			error = r21c_pwr_seq(sc, r21c_pwr_cardemu_to_carddis);
	}

	return (error);
}

/* rtw88: __rtw_mac_init_system_cfg(). */
static void
r21c_init_system_cfg(struct rtwn_softc *sc)
{
	uint32_t reg;

	rtwn_setbits_4(sc, R21C_CPU_DMEM_CON, 0,
	    R21C_CPU_DMEM_CON_WL_PLATFORM_RST | R21C_CPU_DMEM_CON_DDMA_EN);
	rtwn_setbits_1(sc, R21C_SYS_FUNC_EN + 1, 0, R21C_SYS_FUNC_EN_HI_DEF);
	rtwn_setbits_1(sc, R21C_CR_EXT + 3, 0x0f, 0x0c);

	/* The driver downloads the firmware: no boot from flash. */
	reg = rtwn_read_4(sc, R21C_MCUFW_CTRL);
	if (reg & R21C_MCUFW_CTRL_BOOT_FSPI_EN) {
		rtwn_write_4(sc, R21C_MCUFW_CTRL,
		    reg & ~R21C_MCUFW_CTRL_BOOT_FSPI_EN);
		rtwn_setbits_4(sc, R21C_GPIO_MUXCFG,
		    R21C_GPIO_MUXCFG_FSPI_EN, 0);
	}
}

/* rtw88: rtw_mac_power_on(). */
int
r21c_power_on(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	int error;

	r21c_pre_system_cfg(sc);
	error = r21c_power_switch(sc, 1);
	if (error == EALREADY) {
		/* Left on by someone else: start from a known state. */
		r21c_power_switch(sc, 0);
		r21c_pre_system_cfg(sc);
		error = r21c_power_switch(sc, 1);
	}
	if (error != 0) {
		device_printf(sc->sc_dev, "%s: power on failed, error %d\n",
		    __func__, error);
		return (error);
	}
	r21c_init_system_cfg(sc);
	rs->powered = 1;
	rs->h2c_seq = 0;

	return (0);
}

void
r21c_power_off(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);

	r21c_power_switch(sc, 0);
	rs->powered = 0;
}

/*
 * Everything between the firmware download and tuning to a channel, in
 * the order of the Linux driver. rtw88: rtw_power_on(), rtw_core_start().
 */
int
r21c_hw_init(struct rtwn_softc *sc)
{
	int error;

	error = r21c_mac_init(sc);
	if (error != 0) {
		device_printf(sc->sc_dev, "MAC setup failed (%d)\n", error);
		return (error);
	}

	r21c_phy_init(sc);

	error = r21c_fw_send_info(sc);
	if (error == 0)
		error = r21c_coex_init(sc);
	if (error != 0) {
		device_printf(sc->sc_dev,
		    "could not configure the firmware (%d)\n", error);
		return (error);
	}

	/* Encryption engine on. */
	rtwn_setbits_1(sc, R21C_CR + 1, 0, R21C_CR_HI_MAC_SEC_EN);

	/* The firmware picks the rate of data frames (r21c_ra.c). */
	sc->sc_ratectl = RTWN_RATECTL_FW;

	return (0);
}

/*
 * Called from the generic attach right before the efuse is read. Unlike
 * the older chips, the RTL8821C only answers efuse reads while its MAC is
 * powered, so power it here; r21c_efuse_postread() turns it off again.
 */
void
r21c_read_chipid_vendor(struct rtwn_softc *sc, uint32_t reg_sys_cfg)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);

	rs->cut = MS(reg_sys_cfg, R21C_SYS_CFG1_CHIP_VER);

	if (r21c_power_on(sc) != 0)
		return;

	/* Select the Wi-Fi efuse bank and turn the 2.5 V write supply off. */
	rtwn_setbits_4(sc, R21C_LDO_EFUSE_CTRL,
	    R21C_LDO_EFUSE_CTRL_BANK_SEL, 0);
	rtwn_setbits_1(sc, R21C_LDO_EFUSE_CTRL + 3,
	    R21C_LDO_EFUSE_CTRL_LDO25_EN, 0);
}

void
r21c_efuse_postread(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);

	if (rs->powered)
		r21c_power_off(sc);
}

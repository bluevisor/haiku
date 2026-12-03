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

#include <dev/rtwn/usb/rtwn_usb_var.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_reg.h>

/*
 * Queue to DMA channel mapping, queue sizes and the reserved part of the
 * Tx buffer. Values are the ones for three bulk OUT endpoints.
 * rtw88: txdma_queue_mapping(), priority_queue_cfg().
 */
static int
r21c_init_trx_cfg(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	struct rtwn_usb_softc *uc = RTWN_USB_SOFTC(sc);
	uint16_t rsvd, pubq;
	int ntries;

	if (uc->ntx != 3) {
		device_printf(sc->sc_dev,
		    "%s: %d bulk OUT endpoints are not handled yet\n",
		    __func__, uc->ntx);
		return (ENOTSUP);
	}

	rtwn_write_2(sc, R21C_TXDMA_PQ_MAP,
	    R21C_DMA_HIGH << R21C_TXDMA_PQ_MAP_HIQ_S |
	    R21C_DMA_HIGH << R21C_TXDMA_PQ_MAP_MGQ_S |
	    R21C_DMA_LOW << R21C_TXDMA_PQ_MAP_BKQ_S |
	    R21C_DMA_LOW << R21C_TXDMA_PQ_MAP_BEQ_S |
	    R21C_DMA_NORMAL << R21C_TXDMA_PQ_MAP_VIQ_S |
	    R21C_DMA_NORMAL << R21C_TXDMA_PQ_MAP_VOQ_S);
	rtwn_write_1(sc, R21C_CR, 0);
	rtwn_write_1(sc, R21C_CR, R21C_CR_TRX_ENABLE);
	rtwn_write_4(sc, R21C_H2CQ_CSR, R21C_H2CQ_CSR_FULL);
	rtwn_setbits_1(sc, R21C_TXDMA_PQ_MAP, 0,
	    R21C_TXDMA_PQ_MAP_RXDMA_ARBBW_EN);

	/*
	 * The top of the Tx buffer is reserved: firmware Tx buffer, the
	 * firmware command queue, two firmware info areas and, lowest,
	 * the driver's pages (beacon, probe response, ...).
	 */
	rsvd = R21C_RSVD_PAGES_DRV + R21C_RSVD_PAGES_H2C_EXTRAINFO +
	    R21C_RSVD_PAGES_H2C_STATICINFO + R21C_RSVD_PAGES_H2CQ +
	    R21C_RSVD_PAGES_FW_TXBUF;
	rs->rsvd_boundary = R21C_TXFF_PAGES - rsvd;
	rs->rsvd_h2cq_addr = R21C_TXFF_PAGES - R21C_RSVD_PAGES_FW_TXBUF -
	    R21C_RSVD_PAGES_H2CQ;
	pubq = rs->rsvd_boundary - R21C_PAGES_HQ - R21C_PAGES_LQ -
	    R21C_PAGES_NQ - R21C_PAGES_EXQ - R21C_PAGES_GAP;

	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_1, R21C_PAGES_HQ);
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_2, R21C_PAGES_LQ);
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_3, R21C_PAGES_NQ);
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_4, R21C_PAGES_EXQ);
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_5, pubq);
	rtwn_setbits_4(sc, R21C_RQPN_CTRL_2, 0, R21C_RQPN_CTRL_2_LD_RQPN);

	rtwn_write_2(sc, R21C_FIFOPAGE_CTRL_2, rs->rsvd_boundary);
	rtwn_setbits_1(sc, R21C_FWHW_TXQ_CTRL + 2, 0, 0x10);
	rtwn_write_2(sc, R21C_BCNQ_BDNY, rs->rsvd_boundary);
	rtwn_write_2(sc, R21C_FIFOPAGE_CTRL_2 + 2, rs->rsvd_boundary);
	rtwn_write_2(sc, R21C_BCNQ1_BDNY, rs->rsvd_boundary);
	rtwn_write_4(sc, R21C_RXFF_BNDY,
	    R21C_RXFF_SIZE - R21C_C2H_PKT_BUF - 1);

	/* USB: how many Tx descriptors one transfer may carry. */
	rtwn_setbits_1(sc, R21C_AUTO_LLT, R21C_AUTO_LLT_BLK_DESC_NUM_M,
	    uc->tx_agg_desc_num << R21C_AUTO_LLT_BLK_DESC_NUM_S);
	rtwn_write_1(sc, R21C_AUTO_LLT + 3, uc->tx_agg_desc_num);
	rtwn_setbits_1(sc, R21C_TXDMA_OFFSET_CHK + 1, 0, 0x02);

	/* Let the chip build its page list. */
	rtwn_setbits_1(sc, R21C_AUTO_LLT, 0, R21C_AUTO_LLT_INIT);
	for (ntries = 0; ntries < 1000; ntries++) {
		if (!(rtwn_read_4(sc, R21C_AUTO_LLT) & R21C_AUTO_LLT_INIT))
			break;
		rtwn_delay(sc, 50);
	}
	if (ntries == 1000) {
		device_printf(sc->sc_dev, "%s: page list setup timed out\n",
		    __func__);
		return (ETIMEDOUT);
	}
	rtwn_write_1(sc, R21C_CR + 3, 0);

	return (0);
}

/* The queue that carries commands to the firmware. rtw88: init_h2c(). */
static int
r21c_init_h2c(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint32_t addr = rs->rsvd_h2cq_addr << R21C_TX_PAGE_SHIFT;
	const uint32_t size = R21C_RSVD_PAGES_H2CQ << R21C_TX_PAGE_SHIFT;
	uint32_t wp, rp;

	rtwn_setbits_4(sc, R21C_H2C_HEAD, 0x0003ffff, addr);
	rtwn_setbits_4(sc, R21C_H2C_READ_ADDR, 0x0003ffff, addr);
	rtwn_setbits_4(sc, R21C_H2C_TAIL, 0x0003ffff, addr + size);
	rtwn_setbits_1(sc, R21C_H2C_INFO, 0x03, 0x01);
	rtwn_setbits_1(sc, R21C_H2C_INFO, 0x04, 0x04);
	rtwn_setbits_1(sc, R21C_TXDMA_OFFSET_CHK + 1, 0x80, 0x80);

	wp = rtwn_read_4(sc, R21C_H2C_PKT_WRITEADDR) & 0x3ffff;
	rp = rtwn_read_4(sc, R21C_H2C_PKT_READADDR) & 0x3ffff;
	if (wp != rp) {
		device_printf(sc->sc_dev,
		    "%s: firmware command queue is not empty (0x%x, 0x%x)\n",
		    __func__, wp, rp);
		return (EIO);
	}

	return (0);
}

/* Protocol timing and filters. rtw88: rtw8821c_mac_init(). */
static void
r21c_init_protocol(struct rtwn_softc *sc)
{
	/* Aggregation and protection limits. */
	rtwn_write_1(sc, R21C_AMPDU_MAX_TIME, 0x70);
	rtwn_setbits_1(sc, R21C_TX_HANG_CTRL, 0, 0x04);
	rtwn_write_1(sc, R21C_PRECNT_CTRL, 0xe4);
	rtwn_write_1(sc, R21C_PRECNT_CTRL + 1, 0x09);
	rtwn_write_4(sc, R21C_PROT_MODE_CTRL, 0x202008ff);
	rtwn_write_2(sc, R21C_BAR_MODE_CTRL + 2, 0x0801);
	rtwn_write_1(sc, R21C_FAST_EDCA_VOVI_SETTING, 0x06);
	rtwn_write_1(sc, R21C_FAST_EDCA_VOVI_SETTING + 2, 0x06);
	rtwn_write_1(sc, R21C_FAST_EDCA_BEBK_SETTING, 0x06);
	rtwn_write_1(sc, R21C_FAST_EDCA_BEBK_SETTING + 2, 0x06);
	rtwn_setbits_1(sc, R21C_INIRTS_RATE_SEL, 0, 0x20);

	/* EDCA. */
	rtwn_setbits_1(sc, R21C_TIMER0_SRC_SEL, 0x40, 0);
	rtwn_write_2(sc, R21C_TXPAUSE, 0);
	rtwn_write_1(sc, R21C_SLOT, 9);
	rtwn_write_1(sc, R21C_PIFS, 0x19);
	rtwn_write_4(sc, R21C_SIFS, 0x10100e0a);
	rtwn_write_2(sc, R21C_EDCA_VO_PARAM + 2, 0x0186);
	rtwn_write_2(sc, R21C_EDCA_VI_PARAM + 2, 0x03bc);
	rtwn_write_4(sc, R21C_RD_NAV_NXT, 0x001b0005);
	rtwn_write_2(sc, R21C_RXTSF_OFFSET_CCK, 0x3030);

	/* Beacon timing; the TSF runs from here on. */
	rtwn_setbits_1(sc, R21C_BCN_CTRL, 0, R21C_BCN_CTRL_EN_BCN);
	rtwn_write_4(sc, R21C_TBTT_PROHIBIT, 0x00006404);
	rtwn_write_1(sc, R21C_DRVERLYINT, 0x04);
	rtwn_write_1(sc, R21C_BCNDMATIM, 0x02);
	rtwn_setbits_1(sc, R21C_TX_PTCL_CTRL + 1, 0x10, 0);

	/* Receive filters and MAC options. */
	rtwn_write_4(sc, R21C_RXFLTMAP0, 0x0fffffff);
	rtwn_write_2(sc, R21C_RXFLTMAP2, 0xffff);
	rtwn_write_4(sc, R21C_RCR, 0xe400220e);
	rtwn_write_1(sc, R21C_RX_PKT_LIMIT, 12288 >> 9);
	rtwn_write_1(sc, R21C_TCR + 2, 0x30);
	rtwn_write_1(sc, R21C_TCR + 1, 0x30);
	rtwn_write_1(sc, R21C_ACKTO_CCK, 0x40);
	rtwn_setbits_1(sc, R21C_WMAC_TRXPTCL_CTL_H, 0, 0x02);
	rtwn_setbits_1(sc, R21C_SND_PTCL_CTRL, 0, 0x40);
	rtwn_write_4(sc, R21C_WMAC_OPTION_FUNCTION + 8, 0xb0810041);
	rtwn_write_1(sc, R21C_WMAC_OPTION_FUNCTION + 4, 0x98);
}

/*
 * Everything between "firmware runs" and "baseband setup".
 * rtw88: rtw_mac_init().
 */
int
r21c_mac_init(struct rtwn_softc *sc)
{
	int error;

	error = r21c_init_trx_cfg(sc);
	if (error != 0)
		return (error);
	error = r21c_init_h2c(sc);
	if (error != 0)
		return (error);

	r21c_init_protocol(sc);

	/* rtw88: rtw_drv_info_cfg(). */
	rtwn_write_1(sc, R21C_RX_DRVINFO_SZ, R21C_PHY_STATUS_SIZE);
	rtwn_setbits_1(sc, R21C_TRXFF_BNDY + 1, 0x0f, 0x0f);
	rtwn_setbits_4(sc, R21C_RCR, 0, R21C_RCR_APP_PHYSTS);
	rtwn_setbits_4(sc, R21C_WMAC_OPTION_FUNCTION + 4, 0x00000300, 0);

	/* rtw88: rtw_usb_init_burst_pkt_len(), high speed. */
	rtwn_write_1(sc, R21C_RXDMA_MODE, R21C_RXDMA_MODE_USB2);
	rtwn_setbits_2(sc, R21C_TXDMA_OFFSET_CHK, 0,
	    R21C_TXDMA_OFFSET_CHK_DROP_DATA_EN);

	return (0);
}

/*
 * The generic code switches the "beacon function" bit off when a station
 * leaves its network (r92c_beacon_enable). On this chip that cuts off
 * reception for our own address: the next join's authentication frame is
 * still acknowledged, but the reply never arrives, so joining a second
 * network after a first one always timed out. rtw88 sets the bit once at
 * start-up and never clears it; do the same.
 */
void
r21c_beacon_enable(struct rtwn_softc *sc, int id, int enable)
{

	rtwn_setbits_1(sc, R21C_BCN_CTRL, 0, R21C_BCN_CTRL_EN_BCN);
}

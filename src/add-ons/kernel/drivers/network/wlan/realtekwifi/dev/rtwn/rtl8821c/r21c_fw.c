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

#include <sys/firmware.h>

#include <dev/usb/usb.h>
#include <dev/usb/usbdi.h>
#include <dev/usb/usb_device.h>

#include <dev/rtwn/usb/rtwn_usb_var.h>
#include <dev/rtwn/usb/rtwn_usb_reg.h>
#include <dev/rtwn/usb/rtwn_usb_tx.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_reg.h>
#include <dev/rtwn/rtl8821c/r21c_tx_desc.h>

#ifndef RTWN_WITHOUT_UCODE

/* rtw88: struct rtw_fw_hdr. */
struct r21c_fw_hdr {
	uint16_t	signature;
	uint8_t		category;
	uint8_t		function;
	uint16_t	version;
	uint8_t		subversion;
	uint8_t		subindex;
	uint32_t	reserved1;
	uint32_t	feature;
	uint8_t		month;
	uint8_t		day;
	uint8_t		hour;
	uint8_t		minute;
	uint16_t	year;
	uint16_t	reserved2;
	uint8_t		mem_usage;
#define R21C_FW_MEM_USAGE_EMEM	0x10
	uint8_t		reserved3[3];
	uint16_t	h2c_fmt_ver;
	uint16_t	reserved4;
	uint32_t	dmem_addr;
	uint32_t	dmem_size;
	uint32_t	reserved5[2];
	uint32_t	imem_size;
	uint32_t	emem_size;
	uint32_t	emem_addr;
	uint32_t	imem_addr;
} __packed;

_Static_assert(sizeof(struct r21c_fw_hdr) == 64, "firmware header size");

#define R21C_FW_SIGNATURE	0x8821
#define R21C_FW_CHKSUM_SIZE	8	/* follows every section */
#define R21C_FW_CHUNK_SIZE	0x1000
#define R21C_FW_ADDR_M		0x7fffffff

/* Poll a register until (value & mask) is, or stops being, zero. */
static int
r21c_poll_4(struct rtwn_softc *sc, uint16_t addr, uint32_t mask, int set)
{
	int ntries;

	for (ntries = 0; ntries < 1000; ntries++) {
		if (!(rtwn_read_4(sc, addr) & mask) == !set)
			return (0);
		/* The first rounds are usually enough: no sleep yet. */
		rtwn_delay(sc, ntries < 20 ? 50 : 1000);
	}

	return (ETIMEDOUT);
}

/*
 * The coexistence block with the phone radio (LTE) sits behind an indirect
 * register pair. Downloading a firmware clobbers its register 0x38, so
 * rtw88 saves and restores it.
 */
int
r21c_ltecoex_read(struct rtwn_softc *sc, uint16_t reg, uint32_t *val)
{
	if (r21c_poll_4(sc, R21C_LTECOEX_CTRL, R21C_LTECOEX_CTRL_READY, 1))
		return (ETIMEDOUT);
	rtwn_write_4(sc, R21C_LTECOEX_CTRL, R21C_LTECOEX_CTRL_READ | reg);
	*val = rtwn_read_4(sc, R21C_LTECOEX_READ_DATA);
	return (0);
}

int
r21c_ltecoex_write(struct rtwn_softc *sc, uint16_t reg, uint32_t val)
{
	if (r21c_poll_4(sc, R21C_LTECOEX_CTRL, R21C_LTECOEX_CTRL_READY, 1))
		return (ETIMEDOUT);
	rtwn_write_4(sc, R21C_LTECOEX_WRITE_DATA, val);
	rtwn_write_4(sc, R21C_LTECOEX_CTRL, R21C_LTECOEX_CTRL_WRITE | reg);
	return (0);
}

/* rtw88: wlan_cpu_enable(). */
static void
r21c_fw_cpu_enable(struct rtwn_softc *sc, int enable)
{
	if (enable) {
		rtwn_setbits_1(sc, R21C_RSV_CTRL + 1, 0,
		    R21C_RSV_CTRL_HI_WLMCU_IOIF);
		rtwn_setbits_1(sc, R21C_SYS_FUNC_EN + 1, 0,
		    R21C_SYS_FUNC_EN_HI_CPUEN);
	} else {
		rtwn_setbits_1(sc, R21C_SYS_FUNC_EN + 1,
		    R21C_SYS_FUNC_EN_HI_CPUEN, 0);
		rtwn_setbits_1(sc, R21C_RSV_CTRL + 1,
		    R21C_RSV_CTRL_HI_WLMCU_IOIF, 0);
	}
}

/*
 * Put a buffer at the head of the chip's Tx buffer ("reserved page"):
 * it travels as a packet for the beacon queue, and the chip flags its
 * arrival in R21C_FIFOPAGE_CTRL_2.
 * rtw88: rtw_fw_write_data_rsvd_page().
 */
static int
r21c_write_rsvd_page(struct rtwn_softc *sc, uint16_t page, const uint8_t *buf,
    int len, uint8_t *pkt)
{
	struct r21c_tx_desc *txd = (struct r21c_tx_desc *)pkt;
	uint8_t bcn_ctrl, cr1;
	int error;

	/* A USB transfer must not end on a full packet. */
	if (((len + sizeof(*txd)) & 511) == 0)
		len++;

	memset(txd, 0, sizeof(*txd));
	txd->pktlen = htole16(len);
	txd->offset = sizeof(*txd);
	txd->txdw1 = htole32(SM(R21C_TXDW1_QSEL, R21C_TXDW1_QSEL_BEACON));
	txd->txdw7.usb_checksum = rtwn_usb_calc_tx_checksum(txd);
	memcpy(pkt + sizeof(*txd), buf, len);

	bcn_ctrl = rtwn_read_1(sc, R21C_BCN_CTRL);
	rtwn_write_2(sc, R21C_FIFOPAGE_CTRL_2,
	    (page & R21C_FIFOPAGE_CTRL_2_BCN_HEAD_M) |
	    R21C_FIFOPAGE_CTRL_2_BCN_VALID);
	cr1 = rtwn_read_1(sc, R21C_CR + 1);
	rtwn_write_1(sc, R21C_CR + 1, cr1 | R21C_CR_HI_ENSWBCN);
	rtwn_write_1(sc, R21C_BCN_CTRL,
	    (bcn_ctrl & ~R21C_BCN_CTRL_EN_BCN) | R21C_BCN_CTRL_DIS_TSF_UDT);

	error = rtwn_usb_tx_raw(sc, pkt, sizeof(*txd) + len);
	if (error == 0) {
		error = r21c_poll_4(sc, R21C_FIFOPAGE_CTRL_2,
		    R21C_FIFOPAGE_CTRL_2_BCN_VALID, 1);
	}

	rtwn_write_2(sc, R21C_FIFOPAGE_CTRL_2,
	    R21C_SOFTC(sc)->rsvd_boundary | R21C_FIFOPAGE_CTRL_2_BCN_VALID);
	rtwn_write_1(sc, R21C_BCN_CTRL, bcn_ctrl);
	rtwn_write_1(sc, R21C_CR + 1, cr1);

	return (error);
}

/*
 * One firmware section: each chunk goes to the Tx buffer, then the chip's
 * own DMA engine copies it to its final place and checksums it.
 * rtw88: download_firmware_to_mem().
 */
static int
r21c_fw_load_section(struct rtwn_softc *sc, const uint8_t *data, uint32_t dst,
    uint32_t size, uint8_t *pkt)
{
	uint32_t off, len, ctrl;
	uint8_t reg;
	int error;

	rtwn_setbits_4(sc, R21C_DDMA_CH0CTRL, 0,
	    R21C_DDMA_CH0CTRL_RESET_CHKSUM_STS);

	for (off = 0; off < size; off += len) {
		len = MIN(size - off, R21C_FW_CHUNK_SIZE);

		error = r21c_write_rsvd_page(sc, 0, data + off, len, pkt);
		if (error != 0) {
			device_printf(sc->sc_dev,
			    "%s: chunk at 0x%x never reached the chip "
			    "(error %d)\n", __func__, dst + off, error);
			return (error);
		}

		if (r21c_poll_4(sc, R21C_DDMA_CH0CTRL,
		    R21C_DDMA_CH0CTRL_OWN, 0) != 0)
			return (ETIMEDOUT);

		ctrl = R21C_DDMA_CH0CTRL_OWN | R21C_DDMA_CH0CTRL_CHKSUM_EN |
		    (len & R21C_DDMA_CH0CTRL_DLEN_M);
		if (off != 0)
			ctrl |= R21C_DDMA_CH0CTRL_CHKSUM_CONT;

		rtwn_write_4(sc, R21C_DDMA_CH0SA,
		    R21C_OCPBASE_TXBUF + sizeof(struct r21c_tx_desc));
		rtwn_write_4(sc, R21C_DDMA_CH0DA, dst + off);
		rtwn_write_4(sc, R21C_DDMA_CH0CTRL, ctrl);

		if (r21c_poll_4(sc, R21C_DDMA_CH0CTRL,
		    R21C_DDMA_CH0CTRL_OWN, 0) != 0) {
			device_printf(sc->sc_dev,
			    "%s: copy to 0x%x timed out\n", __func__,
			    dst + off);
			return (ETIMEDOUT);
		}
	}

	/* rtw88: check_fw_checksum(). */
	reg = rtwn_read_1(sc, R21C_MCUFW_CTRL);
	if (rtwn_read_4(sc, R21C_DDMA_CH0CTRL) & R21C_DDMA_CH0CTRL_CHKSUM_STS) {
		device_printf(sc->sc_dev,
		    "%s: wrong checksum for the section at 0x%x\n", __func__,
		    dst);
		return (EIO);
	}
	if (dst < R21C_OCPBASE_DMEM) {
		reg |= R21C_MCUFW_CTRL_IMEM_DW_OK |
		    R21C_MCUFW_CTRL_IMEM_CHKSUM_OK;
	} else {
		reg |= R21C_MCUFW_CTRL_DMEM_DW_OK |
		    R21C_MCUFW_CTRL_DMEM_CHKSUM_OK;
	}
	rtwn_write_1(sc, R21C_MCUFW_CTRL, reg);

	return (0);
}

/* rtw88: __rtw_download_firmware(). */
static int
r21c_fw_download(struct rtwn_softc *sc, const uint8_t *data, size_t size,
    uint8_t *pkt)
{
	const struct r21c_fw_hdr *hdr = (const struct r21c_fw_hdr *)data;
	uint32_t dmem_size, imem_size, emem_size, ltecoex, rqpn;
	uint16_t fifopage, reg;
	uint8_t pq_map, cr, bcn_ctrl;
	int error;

	dmem_size = le32toh(hdr->dmem_size) + R21C_FW_CHKSUM_SIZE;
	imem_size = le32toh(hdr->imem_size) + R21C_FW_CHKSUM_SIZE;
	emem_size = 0;
	if (hdr->mem_usage & R21C_FW_MEM_USAGE_EMEM)
		emem_size = le32toh(hdr->emem_size) + R21C_FW_CHKSUM_SIZE;

	if (le16toh(hdr->signature) != R21C_FW_SIGNATURE ||
	    sizeof(*hdr) + dmem_size + imem_size + emem_size != size) {
		device_printf(sc->sc_dev, "%s: not an RTL8821C firmware "
		    "(signature 0x%04x, %zu bytes)\n", sc->fwname,
		    le16toh(hdr->signature), size);
		return (EINVAL);
	}

	error = r21c_ltecoex_read(sc, R21C_LTECOEX_GNT, &ltecoex);
	if (error != 0)
		return (error);

	r21c_fw_cpu_enable(sc, 0);

	/*
	 * The download only uses the high queue: give it the whole Tx
	 * buffer and the top DMA priority, and keep beacons quiet. The
	 * previous setup comes back afterwards.
	 * rtw88: download_firmware_reg_backup().
	 */
	pq_map = rtwn_read_1(sc, R21C_TXDMA_PQ_MAP + 1);
	rtwn_write_1(sc, R21C_TXDMA_PQ_MAP + 1, R21C_TXDMA_PQ_MAP_HI_HIQ_HIGH);
	cr = rtwn_read_1(sc, R21C_CR);
	rtwn_write_1(sc, R21C_CR, R21C_CR_HCI_TXDMA_EN | R21C_CR_TXDMA_EN);
	rtwn_write_4(sc, R21C_H2CQ_CSR, R21C_H2CQ_CSR_FULL);
	fifopage = rtwn_read_2(sc, R21C_FIFOPAGE_INFO_1);
	rqpn = rtwn_read_4(sc, R21C_RQPN_CTRL_2) | R21C_RQPN_CTRL_2_LD_RQPN;
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_1, 0x200);
	rtwn_write_4(sc, R21C_RQPN_CTRL_2, rqpn);
	bcn_ctrl = rtwn_read_1(sc, R21C_BCN_CTRL);
	rtwn_write_1(sc, R21C_BCN_CTRL,
	    (bcn_ctrl & ~R21C_BCN_CTRL_EN_BCN) | R21C_BCN_CTRL_DIS_TSF_UDT);

	/* rtw88: download_firmware_reset_platform(). */
	rtwn_setbits_1(sc, R21C_CPU_DMEM_CON + 2,
	    R21C_CPU_DMEM_CON_WL_PLATFORM_RST >> 16, 0);
	rtwn_setbits_1(sc, R21C_SYS_CLK_CTRL + 1,
	    R21C_SYS_CLK_CTRL_HI_CPU_CLK_EN, 0);
	rtwn_setbits_1(sc, R21C_CPU_DMEM_CON + 2, 0,
	    R21C_CPU_DMEM_CON_WL_PLATFORM_RST >> 16);
	rtwn_setbits_1(sc, R21C_SYS_CLK_CTRL + 1, 0,
	    R21C_SYS_CLK_CTRL_HI_CPU_CLK_EN);

	/* rtw88: start_download_firmware(). */
	reg = rtwn_read_2(sc, R21C_MCUFW_CTRL) & 0x3800;
	rtwn_write_2(sc, R21C_MCUFW_CTRL, reg | R21C_MCUFW_CTRL_MCUFWDL_EN);

	data += sizeof(*hdr);
	error = r21c_fw_load_section(sc, data,
	    le32toh(hdr->dmem_addr) & R21C_FW_ADDR_M, dmem_size, pkt);
	if (error == 0) {
		data += dmem_size;
		error = r21c_fw_load_section(sc, data,
		    le32toh(hdr->imem_addr) & R21C_FW_ADDR_M, imem_size, pkt);
	}
	if (error == 0 && emem_size != 0) {
		data += imem_size;
		error = r21c_fw_load_section(sc, data,
		    le32toh(hdr->emem_addr) & R21C_FW_ADDR_M, emem_size, pkt);
	}
	if (error != 0)
		goto fail;

	/* rtw88: download_firmware_reg_restore(). */
	rtwn_write_1(sc, R21C_TXDMA_PQ_MAP + 1, pq_map);
	rtwn_write_1(sc, R21C_CR, cr);
	rtwn_write_4(sc, R21C_H2CQ_CSR, R21C_H2CQ_CSR_FULL);
	rtwn_write_2(sc, R21C_FIFOPAGE_INFO_1, fifopage);
	rtwn_write_4(sc, R21C_RQPN_CTRL_2, rqpn);
	rtwn_write_1(sc, R21C_BCN_CTRL, bcn_ctrl);

	/* rtw88: download_firmware_end_flow(). */
	rtwn_write_4(sc, R21C_TXDMA_STATUS, R21C_TXDMA_STATUS_PAGE_OVF);
	reg = rtwn_read_2(sc, R21C_MCUFW_CTRL);
	if ((reg & (R21C_MCUFW_CTRL_IMEM_CHKSUM_OK |
	    R21C_MCUFW_CTRL_DMEM_CHKSUM_OK)) ==
	    (R21C_MCUFW_CTRL_IMEM_CHKSUM_OK | R21C_MCUFW_CTRL_DMEM_CHKSUM_OK)) {
		reg |= R21C_MCUFW_CTRL_FW_DW_RDY;
		reg &= ~R21C_MCUFW_CTRL_MCUFWDL_EN;
		rtwn_write_2(sc, R21C_MCUFW_CTRL, reg);
	}

	r21c_fw_cpu_enable(sc, 1);

	error = r21c_ltecoex_write(sc, R21C_LTECOEX_GNT, ltecoex);
	if (error != 0)
		goto fail;

	/* The firmware reports in once it has booted. */
	{
		int ntries;

		for (ntries = 0; ntries < 1000; ntries++) {
			if (rtwn_read_2(sc, R21C_MCUFW_CTRL) ==
			    R21C_MCUFW_CTRL_FW_RUNNING)
				break;
			rtwn_delay(sc, ntries < 50 ? 50 : 1000);
		}
		if (ntries == 1000) {
			device_printf(sc->sc_dev,
			    "firmware did not start (status 0x%04x, "
			    "debug 0x%08x)\n",
			    rtwn_read_2(sc, R21C_MCUFW_CTRL),
			    rtwn_read_4(sc, R21C_FW_DBG7));
			error = ETIMEDOUT;
			goto fail;
		}
	}

	sc->fwver = le16toh(hdr->version);
	device_printf(sc->sc_dev, "firmware %u.%u.%u running\n",
	    le16toh(hdr->version), hdr->subversion, hdr->subindex);

	return (0);

fail:
	rtwn_setbits_1(sc, R21C_MCUFW_CTRL, R21C_MCUFW_CTRL_MCUFWDL_EN, 0);
	rtwn_setbits_1(sc, R21C_SYS_FUNC_EN + 1, 0, R21C_SYS_FUNC_EN_HI_CPUEN);
	return (error);
}

/*
 * Commands to the running firmware that travel as packets on the command
 * queue (the older, register-based mailbox is used as well, for short
 * commands). A packet is 32 bytes: category, command, sub-command,
 * length and sequence number, then the arguments.
 * rtw88: rtw_fw_send_h2c_packet().
 */
#define R21C_H2C_PKT_SIZE		32
#define R21C_H2C_PKT_HDR_SIZE		8
#define R21C_H2C_PKT_GENERAL_INFO	0x0d
#define R21C_H2C_PKT_IQK			0x0e
#define R21C_H2C_PKT_PHYDM_INFO		0x11

#define R21C_IQK_POLLS			100

static int
r21c_fw_send_h2c_pkt(struct rtwn_softc *sc, uint8_t sub_id, uint8_t arglen,
    uint32_t arg0, uint32_t arg1)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	uint8_t buf[sizeof(struct r21c_tx_desc) + R21C_H2C_PKT_SIZE];
	struct r21c_tx_desc *txd = (struct r21c_tx_desc *)buf;
	uint32_t *pkt = (uint32_t *)(buf + sizeof(*txd));

	memset(buf, 0, sizeof(buf));
	txd->pktlen = htole16(R21C_H2C_PKT_SIZE);
	txd->txdw1 = htole32(SM(R21C_TXDW1_QSEL, R21C_TXDW1_QSEL_H2C));
	txd->txdw7.usb_checksum = rtwn_usb_calc_tx_checksum(txd);

	pkt[0] = htole32(0x01 | 0xff << 8 | (uint32_t)sub_id << 16);
	pkt[1] = htole32((R21C_H2C_PKT_HDR_SIZE + arglen) |
	    (uint32_t)rs->h2c_seq++ << 16);
	pkt[2] = htole32(arg0);
	pkt[3] = htole32(arg1);

	return (rtwn_usb_tx_raw(sc, buf, sizeof(buf)));
}

/*
 * Tell the firmware where its part of the Tx buffer is and what the board
 * looks like. rtw88: rtw_fw_send_general_info(), rtw_fw_send_phydm_info().
 */
int
r21c_fw_send_info(struct rtwn_softc *sc)
{
	struct r21c_softc *rs = R21C_SOFTC(sc);
	const uint16_t fw_txbuf = R21C_TXFF_PAGES - R21C_RSVD_PAGES_FW_TXBUF;
	int error;

	error = r21c_fw_send_h2c_pkt(sc, R21C_H2C_PKT_GENERAL_INFO, 4,
	    (uint32_t)(fw_txbuf - rs->rsvd_boundary) << 16, 0);
	if (error != 0)
		return (error);

	/* Front end type, 1T1R (4), chip revision, Rx and Tx on path A. */
	return (r21c_fw_send_h2c_pkt(sc, R21C_H2C_PKT_PHYDM_INFO, 8,
	    rs->rfe_option | 4 << 8 | (uint32_t)rs->cut << 16 |
	    1 << 24 | 1 << 28, 0));
}

extern int r21cu_trace;

/*
 * IQ calibration. The firmware does the work (it sends test tones through
 * the loopback path and writes the correction into the baseband); the driver
 * starts it and waits for the "done" mark in an RF register.
 * rtw88: rtw8821c_do_iqk(), rtw_fw_do_iqk().
 */
void
r21c_iq_calib(struct rtwn_softc *sc)
{
	uint32_t arg, mask;
	int error, polls;

	/* Bit 1: do it in short pieces, for use while associated. */
	arg = sc->vaps_running > 0 ? 0x2 : 0;
	error = r21c_fw_send_h2c_pkt(sc, R21C_H2C_PKT_IQK, 1, arg, 0);
	if (error != 0) {
		device_printf(sc->sc_dev,
		    "could not start IQ calibration, error %d\n", error);
		return;
	}

	/* Linux waits up to 6 s; it takes about 0.15 s. */
	for (polls = 0; polls < R21C_IQK_POLLS; polls++) {
		if (r21c_rf_read(sc, 0, R21C_RF_DTXLOK) == R21C_RF_DTXLOK_DONE)
			break;
		rtwn_delay(sc, 20000);
	}
	r21c_rf_write(sc, 0, R21C_RF_DTXLOK, 0);

	mask = rtwn_bb_read(sc, R21C_IQKFAILMSK);
	if (polls == R21C_IQK_POLLS || (mask & R21C_IQKFAILMSK_FAIL) != 0) {
		device_printf(sc->sc_dev, "IQ calibration %s, status 0x%08x\n",
		    polls == R21C_IQK_POLLS ? "timed out" : "failed", mask);
	} else if (r21cu_trace >= 1) {
		printf("rtw IQK done after %d polls, status 0x%08x\n",
		    polls, mask);
	}
}

int
r21c_fw_load(struct rtwn_softc *sc)
{
	const struct firmware *fw;
	uint8_t *pkt;
	int error;

	/* Read firmware image from the filesystem. */
	RTWN_UNLOCK(sc);
	fw = firmware_get(sc->fwname);
	pkt = malloc(sizeof(struct r21c_tx_desc) + R21C_FW_CHUNK_SIZE + 1,
	    M_TEMP, M_WAITOK);
	RTWN_LOCK(sc);
	if (fw == NULL) {
		device_printf(sc->sc_dev,
		    "failed loadfirmware of file %s\n", sc->fwname);
		free(pkt, M_TEMP);
		return (ENOENT);
	}

	if (fw->datasize < sizeof(struct r21c_fw_hdr) ||
	    fw->datasize > sc->fwsize_limit) {
		device_printf(sc->sc_dev, "wrong firmware size (%zu)\n",
		    fw->datasize);
		error = EINVAL;
	} else
		error = r21c_fw_download(sc, fw->data, fw->datasize, pkt);

	free(pkt, M_TEMP);
	firmware_put(fw, FIRMWARE_UNLOAD);

	return (error);
}

#endif	/* RTWN_WITHOUT_UCODE */

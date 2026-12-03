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
#include <dev/usb/usb.h>
#include <dev/usb/usbdi.h>
#include <dev/usb/usb_device.h>

#include <dev/rtwn/if_rtwn_nop.h>

#include <dev/rtwn/usb/rtwn_usb_var.h>
#include <dev/rtwn/usb/rtwn_usb_reg.h>

#include <dev/rtwn/rtl8192c/r92c.h>
#include <dev/rtwn/rtl8188e/r88e.h>

#include <dev/rtwn/rtl8192c/r92c_rx_desc.h>

#include <dev/rtwn/rtl8812a/r12a.h>
#include <dev/rtwn/rtl8812a/r12a_var.h>
#include <dev/rtwn/rtl8812a/r12a_rx_desc.h>
#include <dev/rtwn/rtl8812a/usb/r12au.h>
#include <dev/rtwn/rtl8812a/usb/r12au_tx_desc.h>

#include <dev/rtwn/rtl8821a/r21a_reg.h>
#include <dev/rtwn/rtl8821a/r21a_priv.h>
#include <dev/rtwn/rtl8821a/usb/r21au.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_reg.h>
#include <dev/rtwn/rtl8821c/r21c_tx_desc.h>

void	r21cu_attach(struct rtwn_usb_softc *);

/*
 * Register access.
 *
 * The chip keeps part of its registers ("on" section: 0x0000-0x00ff and
 * 0x1000-0x10ff) on a supply of their own. Over USB an access to that
 * section only sticks if it is followed by a write to a register of the
 * switchable section: rtw88 (rtw_usb_reg_sec) writes the low byte of the
 * value to 0x04e0, and so do we.
 */
static __inline int
r21cu_reg_is_on_section(uint16_t addr)
{
	return (addr <= 0x00ff || (addr >= 0x1000 && addr <= 0x10ff));
}

/*
 * Bring-up aid: log register accesses in the format of the decoded Linux
 * usbmon capture (tools/usbmon_decode.py), so that the two can be compared
 * line by line. 0 = off, 1 = writes, 2 = writes and reads. The efuse
 * control register is left out: reading the efuse takes 1000 accesses.
 */
#ifdef RTWN_TEST_HOOKS
int r21cu_trace = 1;
#else
int r21cu_trace = 0;
#endif

#define R21CU_TRACE_W(_bits, _addr, _val) do {				\
	if (r21cu_trace >= 1 && (_addr) != R21C_EFUSE_CTRL)		\
		printf("rtw W%-2d 0x%04x = 0x%0*x\n", (_bits), (_addr),	\
		    (_bits) / 4, (unsigned)(_val));			\
} while (0)
#define R21CU_TRACE_R(_bits, _addr, _val) do {				\
	if (r21cu_trace >= 2 && (_addr) != R21C_EFUSE_CTRL)		\
		printf("rtw R%-2d 0x%04x -> 0x%0*x\n", (_bits), (_addr),	\
		    (_bits) / 4, (unsigned)(_val));			\
} while (0)

static int
r21cu_write_1(struct rtwn_softc *sc, uint16_t addr, uint8_t val)
{
	int error;

	R21CU_TRACE_W(8, addr, val);
	error = rtwn_usb_write_1(sc, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val);
	return (error);
}

static int
r21cu_write_2(struct rtwn_softc *sc, uint16_t addr, uint16_t val)
{
	int error;

	R21CU_TRACE_W(16, addr, val);
	error = rtwn_usb_write_2(sc, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val & 0xff);
	return (error);
}

static int
r21cu_write_4(struct rtwn_softc *sc, uint16_t addr, uint32_t val)
{
	int error;

	R21CU_TRACE_W(32, addr, val);
	error = rtwn_usb_write_4(sc, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val & 0xff);
	return (error);
}

static uint8_t
r21cu_read_1(struct rtwn_softc *sc, uint16_t addr)
{
	uint8_t val;

	val = rtwn_usb_read_1(sc, addr);
	R21CU_TRACE_R(8, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val);
	return (val);
}

static uint16_t
r21cu_read_2(struct rtwn_softc *sc, uint16_t addr)
{
	uint16_t val;

	val = rtwn_usb_read_2(sc, addr);
	R21CU_TRACE_R(16, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val & 0xff);
	return (val);
}

static uint32_t
r21cu_read_4(struct rtwn_softc *sc, uint16_t addr)
{
	uint32_t val;

	val = rtwn_usb_read_4(sc, addr);
	R21CU_TRACE_R(32, addr, val);
	if (r21cu_reg_is_on_section(addr))
		rtwn_usb_write_1(sc, R21C_USB_REG_SEC, val & 0xff);
	return (val);
}

/*
 * The chip is a Wi-Fi + Bluetooth combo: Bluetooth owns the first USB
 * interfaces, Wi-Fi is the one with several bulk OUT endpoints.
 */
static uint8_t
r21cu_find_iface(struct rtwn_usb_softc *uc)
{
	struct usb_endpoint *ep, *ep_end;
	int nout[8] = { 0 };
	uint8_t best = 0;
	int i;

	ep = uc->uc_udev->endpoints;
	ep_end = uc->uc_udev->endpoints + uc->uc_udev->endpoints_max;
	for (; ep != ep_end; ep++) {
		if (ep->edesc == NULL || ep->iface_index >= nitems(nout))
			continue;
		if (UE_GET_XFERTYPE(ep->edesc->bmAttributes) != UE_BULK ||
		    UE_GET_DIR(ep->edesc->bEndpointAddress) != UE_DIR_OUT)
			continue;
		nout[ep->iface_index]++;
	}
	for (i = 1; i < nitems(nout); i++) {
		if (nout[i] > nout[best])
			best = i;
	}

	return (best);
}

static uint8_t
r21cu_temp_read(struct rtwn_softc *sc)
{
	/* No thermal tracking yet. */
	return (0);
}

/*
 * Bring-up safety, second part, also only with -DRTWN_TEST_HOOKS. net80211
 * joins the best open network on its own when none is configured, which is
 * not wanted on whatever network happens to be near a test bench. While this
 * define is set the interface only scans; it joins a network only if the file
 * exists when the interface is created.
 */
#ifdef RTWN_TEST_HOOKS
#define R21CU_JOIN_FLAG		"/var/shared_memory/rtw8821cu-join"
#endif

#ifdef R21CU_JOIN_FLAG
extern int	open(const char *, int, ...);
extern int	close(int);
extern int	rtwn_test_only_chan;
#endif

static void
r21cu_vap_preattach(struct rtwn_softc *sc, struct ieee80211vap *vap)
{
	r12a_vap_preattach(sc, vap);

#ifdef R21CU_JOIN_FLAG
	{
		int fd = open(R21CU_JOIN_FLAG, 0);

		if (fd < 0) {
			vap->iv_roaming = IEEE80211_ROAMING_MANUAL;
			device_printf(sc->sc_dev,
			    "scan only: will not join a network (no %s)\n",
			    R21CU_JOIN_FLAG);
		} else
			close(fd);
	}
	/*
	 * Test aid: a file named <R21CU_JOIN_FLAG>-chan<N> makes only the
	 * access points on channel N visible.
	 */
	{
		char path[64];
		int chan, fd;

		rtwn_test_only_chan = 0;
		for (chan = 1; chan <= 177; chan++) {
			snprintf(path, sizeof(path), "%s-chan%d",
			    R21CU_JOIN_FLAG, chan);
			fd = open(path, 0);
			if (fd < 0)
				continue;
			close(fd);
			rtwn_test_only_chan = chan;
			device_printf(sc->sc_dev,
			    "test: only access points on channel %d\n", chan);
			break;
		}
	}
#endif
}

static void
r21cu_postattach(struct rtwn_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;

	/* No LED pin is wired on the modules seen so far. */
	sc->sc_set_led = (void (*)(struct rtwn_softc *, int, int))
	    rtwn_nop_softc_int;

	/* RXCKSUM */
	ic->ic_ioctl = r12a_ioctl_net;
}

static void
r21cu_attach_private(struct rtwn_softc *sc)
{
	struct r21c_softc *rs;
	struct r12a_softc *rs12;

	rs = malloc(sizeof(struct r21c_softc), M_RTWN_PRIV, M_WAITOK | M_ZERO);
	rs12 = &rs->rs12;

	rs12->rs_flags			= R12A_RXCKSUM_EN | R12A_RXCKSUM6_EN;

	rs12->rs_fix_spur		= rtwn_nop_softc_chan;
	rs12->rs_set_band_2ghz		= r21a_set_band_2ghz;
	rs12->rs_set_band_5ghz		= r21a_set_band_5ghz;
	rs12->rs_init_burstlen		= r12au_init_burstlen_usb2;
	rs12->rs_init_ampdu_fwhw	= r21a_init_ampdu_fwhw;
	rs12->rs_crystalcap_write	= r21a_crystalcap_write;
#ifndef RTWN_WITHOUT_UCODE
	rs12->rs_iq_calib_fw_supported	= r21a_iq_calib_fw_supported;
#endif
	rs12->rs_iq_calib_sw		= r21a_iq_calib_sw;

	rs12->ampdu_max_time		= 0x5e;
	rs12->ampdu_max_size		= 0xffff; /* 64k */

	rs12->ac_usb_dma_size		= 0x01;
	rs12->ac_usb_dma_time		= 0x10;

	sc->sc_priv = rs;
}

/* rtw88: rtw_init_ht_cap() and rtw_init_vht_cap(), one spatial stream. */
static void
r21cu_adj_devcaps(struct rtwn_softc *sc)
{
	struct ieee80211com *ic = &sc->sc_ic;

#ifdef R21CU_JOIN_FLAG
	/* Test aid: <R21CU_JOIN_FLAG>-nowide gives 20 MHz 802.11n only. */
	{
		int fd = open(R21CU_JOIN_FLAG "-nowide", 0);

		if (fd >= 0) {
			close(fd);
			device_printf(sc->sc_dev,
			    "test: no 40/80 MHz, no 802.11ac\n");
			return;
		}
	}
#endif

	/* 40 MHz channels; rtwn_getradiocaps() wants this for 80 MHz too. */
	sc->sc_ht40 = 1;
	ic->ic_htcaps |=
	    IEEE80211_HTCAP_CHWIDTH40 |
	    IEEE80211_HTCAP_SHORTGI40 |
	    IEEE80211_HTCAP_DSSSCCK40;

	/*
	 * 802.11ac with 80 MHz channels. The frame size stays at the
	 * smallest choice (3895 bytes), which is what the receive path
	 * can take in one piece.
	 */
	ic->ic_flags_ext |= IEEE80211_FEXT_VHT;
	ic->ic_vht_cap.vht_cap_info =
	    IEEE80211_VHTCAP_MAX_MPDU_LENGTH_3895 |
	    IEEE80211_VHTCAP_SHORT_GI_80 |
	    IEEE80211_VHTCAP_HTC_VHT |
	    _IEEE80211_SHIFTMASK(7,
	      IEEE80211_VHTCAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK);
	rtwn_attach_vht_cap_info_mcs(sc);
}

/* Bring-up aid: log the descriptor of each frame sent, as the capture has it. */
static void
r21cu_dump_tx_desc(struct rtwn_softc *sc, const void *desc)
{
	const uint8_t *p = desc;
	char hex[2 * sizeof(struct r21c_tx_desc) + 1];
	int i;

	if (r21cu_trace < 1)
		return;
	for (i = 0; i < sizeof(struct r21c_tx_desc); i++)
		snprintf(hex + 2 * i, 3, "%02x", p[i]);
	printf("rtw TX %s @%lld\n", hex, (long long)(system_time() / 1000));
}

/*
 * Bring-up aid: count probe responses addressed to this station. Access
 * points only send them in answer to a probe request, so seeing some
 * shows that frames from here go out on air.
 */
#define R21CU_RXDW2_C2H	0x10000000

/* Bring-up: show what the firmware reports (Tx reports among them). */
static int
r21cu_c2h_trace(const uint8_t *buf, int len)
{
	const struct r92c_rx_stat *stat = (const struct r92c_rx_stat *)buf;
	uint32_t rxdw0;
	char hex[2 * 16 + 1];
	int i, n, pos;

	if (len < sizeof(*stat) ||
	    !(le32toh(stat->rxdw2) & R21CU_RXDW2_C2H))
		return (0);
	if (r21cu_trace >= 1) {
		rxdw0 = le32toh(stat->rxdw0);
		pos = sizeof(*stat) + MS(rxdw0, R92C_RXDW0_INFOSZ) * 8 +
		    MS(rxdw0, R92C_RXDW0_SHIFT);
		n = len - pos;
		if (n > 16)
			n = 16;
		hex[0] = 0;
		for (i = 0; i < n; i++)
			snprintf(hex + 2 * i, 3, "%02x", buf[pos + i]);
		printf("rtw C2H %s @%lld\n", hex, (long long)(system_time() / 1000));
	}
	return (1);
}

static int
r21cu_classify_intr(struct rtwn_softc *sc, void *buf, int len)
{
	return (r21cu_c2h_trace(buf, len) ? RTWN_RX_OTHER : RTWN_RX_DATA);
}

static int
r21cu_check_frame(struct rtwn_softc *sc, struct mbuf *m)
{
	static int count;
	const struct r92c_rx_stat *stat;
	const struct ieee80211_frame *wh;
	uint32_t rxdw0;
	int off;

	if (r21cu_trace >= 1 && m->m_len >= sizeof(*stat)) {
		stat = mtod(m, const struct r92c_rx_stat *);
		rxdw0 = le32toh(stat->rxdw0);
		off = sizeof(*stat) + MS(rxdw0, R92C_RXDW0_INFOSZ) * 8 +
		    MS(rxdw0, R92C_RXDW0_SHIFT);
		if (m->m_len >= off + 10) {	/* up to address 1 */
			wh = (const struct ieee80211_frame *)
			    (mtod(m, const uint8_t *) + off);
			int probe = (wh->i_fc[0] &
			    (IEEE80211_FC0_TYPE_MASK |
			    IEEE80211_FC0_SUBTYPE_MASK)) ==
			    (IEEE80211_FC0_TYPE_MGT |
			    IEEE80211_FC0_SUBTYPE_PROBE_RESP);

			/* Everything sent to this station, probe responses thinned. */
			if (IEEE80211_ADDR_EQ(wh->i_addr1,
			    sc->sc_ic.ic_macaddr) &&
			    (!probe || count++ < 60)) {
				printf("rtw RX to us: fc %02x%02x, channel "
				    "%d, rate 0x%02x, %d dBm%s @%lld\n", wh->i_fc[0],
				    wh->i_fc[1], ieee80211_chan2ieee(
				    &sc->sc_ic, sc->sc_ic.ic_curchan),
				    (int)MS(le32toh(stat->rxdw3),
				    R12A_RXDW3_RATE),
				    r21c_get_rssi(sc,
				    mtod(m, uint8_t *) + sizeof(*stat) +
				    MS(rxdw0, R92C_RXDW0_SHIFT)),
				    probe ? " (probe response)" : "",
				    (long long)(system_time() / 1000));
			}
		}
	}
	return (r12a_check_frame_checksum(sc, m));
}

void
r21cu_attach(struct rtwn_usb_softc *uc)
{
	struct rtwn_softc *sc		= &uc->uc_sc;

	/*
	 * Encryption in software for now: the Tx descriptor does not name a
	 * cipher yet and the key table has not been checked on this chip.
	 */
	sc->sc_hwcrypto			= RTWN_CRYPTO_SW;

	/* USB part. */
	uc->uc_align_rx			= r12au_align_rx;
	uc->tx_agg_desc_num		= 3;
	uc->uc_iface_index		= r21cu_find_iface(uc);

	sc->sc_write_1			= r21cu_write_1;
	sc->sc_write_2			= r21cu_write_2;
	sc->sc_write_4			= r21cu_write_4;
	sc->sc_read_1			= r21cu_read_1;
	sc->sc_read_2			= r21cu_read_2;
	sc->sc_read_4			= r21cu_read_4;

	/* Common part. */
	sc->sc_flags			= RTWN_FLAG_EXT_HDR;

	sc->sc_set_chan			= r21c_set_chan;
	sc->sc_fill_tx_desc		= r21c_fill_tx_desc;
	sc->sc_fill_tx_desc_raw		= r21c_fill_tx_desc_raw;
	sc->sc_fill_tx_desc_null	= r21c_fill_tx_desc_null;
	sc->sc_dump_tx_desc		= r21cu_dump_tx_desc;
	sc->sc_tx_radiotap_flags	= r21c_tx_radiotap_flags;
	sc->sc_rx_radiotap_flags	= r12a_rx_radiotap_flags;
	sc->sc_get_rx_stats		= r21c_get_rx_stats;
	sc->sc_get_rssi_cck		= r21c_get_rssi;
	sc->sc_get_rssi_ofdm		= r21c_get_rssi;
	sc->sc_classify_intr		= r21cu_classify_intr;
	sc->sc_handle_tx_report		= rtwn_nop_softc_uint8_int;
	sc->sc_handle_tx_report2	= rtwn_nop_softc_uint8_int;
	sc->sc_handle_c2h_report	= rtwn_nop_softc_uint8_int;
	sc->sc_check_frame		= r21cu_check_frame;
	sc->sc_rf_read			= r21c_rf_read;
	sc->sc_rf_write			= r21c_rf_write;
	sc->sc_check_condition		= r21a_check_condition;
	sc->sc_efuse_postread		= r21c_efuse_postread;
	sc->sc_parse_rom		= r21c_parse_rom;
	sc->sc_power_on			= r21c_power_on;
	sc->sc_hw_init				= r21c_hw_init;
	sc->sc_power_off		= r21c_power_off;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_fw_load			= r21c_fw_load;
	sc->sc_fw_reset			= r21a_fw_reset;
	sc->sc_fw_download_enable	= r12a_fw_download_enable;
#endif
	sc->sc_llt_init			= rtwn_nop_int_softc;
	sc->sc_set_page_size 		= rtwn_nop_int_softc;
	sc->sc_lc_calib			= rtwn_nop_softc;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_iq_calib			= r21c_iq_calib;
	sc->sc_iq_calib_at_join		= 1;
#else
	sc->sc_iq_calib			= rtwn_nop_softc;
#endif
	sc->sc_read_chipid_vendor	= r21c_read_chipid_vendor;
	sc->sc_adj_devcaps		= r21cu_adj_devcaps;
	sc->sc_vap_preattach		= r21cu_vap_preattach;
	sc->sc_postattach		= r21cu_postattach;
	sc->sc_detach_private		= r12a_detach_private;
#ifndef RTWN_WITHOUT_UCODE
	sc->sc_set_rsvd_page		= r88e_set_rsvd_page;
	sc->sc_set_pwrmode		= r12a_set_pwrmode;
	sc->sc_set_media_status		= r21c_set_media_status;
	sc->sc_set_rssi			= r21c_set_rssi;
#else
	sc->sc_set_media_status		= rtwn_nop_softc_int;
#endif
	sc->sc_beacon_init		= r21a_beacon_init;
	sc->sc_beacon_enable		= r21c_beacon_enable;
	sc->sc_sta_beacon_enable	= r12a_sta_beacon_enable;
	sc->sc_beacon_set_rate		= r12a_beacon_set_rate;
	sc->sc_beacon_select		= r21a_beacon_select;
	sc->sc_temp_measure		= rtwn_nop_softc;
	sc->sc_temp_read		= r21cu_temp_read;
	sc->sc_init_tx_agg		= r21au_init_tx_agg;
	sc->sc_init_rx_agg 		= r12au_init_rx_agg;
	sc->sc_init_ampdu		= r12au_init_ampdu;
	sc->sc_init_intr		= r12a_init_intr;
	sc->sc_init_edca		= r12a_init_edca;
	sc->sc_init_bb			= r12a_init_bb;
	sc->sc_init_rf			= r12a_init_rf;
	sc->sc_init_antsel		= r12a_init_antsel;
	sc->sc_post_init		= rtwn_nop_softc;
	sc->sc_init_bcnq1_boundary	= r21a_init_bcnq1_boundary;
	sc->sc_set_tx_power		= rtwn_nop_int_softc_vap;

	sc->chan_list_5ghz[0]		= r12a_chan_5ghz_0;
	sc->chan_list_5ghz[1]		= r12a_chan_5ghz_1;
	sc->chan_list_5ghz[2]		= r12a_chan_5ghz_2;
	sc->chan_num_5ghz[0]		= nitems(r12a_chan_5ghz_0);
	sc->chan_num_5ghz[1]		= nitems(r12a_chan_5ghz_1);
	sc->chan_num_5ghz[2]		= nitems(r12a_chan_5ghz_2);

	sc->mac_prog			= NULL;
	sc->mac_size			= 0;
	sc->bb_prog			= NULL;
	sc->bb_size			= 0;
	sc->agc_prog			= NULL;
	sc->agc_size			= 0;
	sc->rf_prog			= NULL;

	sc->name			= "RTL8821CU";
	sc->fwname			= "rtwn-rtl8821cufw";
	sc->fwsig			= 0x821;

	sc->page_count			= R21A_TX_PAGE_COUNT;
	sc->pktbuf_count		= R12A_TXPKTBUF_COUNT;

	sc->ackto			= 0x80;
	sc->npubqpages			= R12A_PUBQ_NPAGES;
	sc->page_size			= R21A_TX_PAGE_SIZE;

	sc->txdesc_len			= sizeof(struct r21c_tx_desc);
	sc->efuse_maxlen		= R21C_EFUSE_MAX_LEN;
	sc->efuse_maplen		= R21C_EFUSE_MAP_LEN;
	sc->efuse_no_power_switch	= 1;
	sc->rx_dma_size			= R12A_RX_DMA_BUFFER_SIZE;

	sc->macid_limit			= R12A_MACID_MAX + 1;
	sc->cam_entry_limit		= R12A_CAM_ENTRY_COUNT;
	sc->fwsize_limit		= R21C_MAX_FW_SIZE;
	sc->temp_delta			= R88E_CALIB_THRESHOLD;

	sc->bcn_status_reg[0]		= R92C_TDECTRL;
	sc->bcn_status_reg[1]		= R21A_DWBCN1_CTRL;
	sc->rcr				= R21C_RCR_VHT_DACK |
					  R21C_RCR_DIS_CHK_PPDU_LEN;

	sc->ntxchains			= 1;
	sc->nrxchains			= 1;

	r21cu_attach_private(sc);
}

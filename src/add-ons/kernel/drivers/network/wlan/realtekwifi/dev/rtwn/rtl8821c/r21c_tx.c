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

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_tx_desc.h>

/*
 * Transmit descriptors. rtw88: rtw_tx_pkt_info_update() and
 * rtw_tx_fill_tx_desc().
 *
 * The chip's firmware chooses the rate of data frames: the descriptor
 * names the highest rate and the set of rates to pick from, and
 * r21c_fw_send_ra_info() tells the firmware what the peer supports.
 * Frames with a fixed rate (management, EAPOL, multicast) say so.
 */

/* Channel width used with this station. */
int
r21c_node_bw(const struct ieee80211_node *ni)
{
	const struct ieee80211_channel *c = ni->ni_chan;

	if (c == IEEE80211_CHAN_ANYC)
		return (R21C_BW_20);
	if (IEEE80211_IS_CHAN_VHT80(c))
		return (R21C_BW_80);
	if (IEEE80211_IS_CHAN_HT40(c) || IEEE80211_IS_CHAN_VHT40(c))
		return (R21C_BW_40);
	return (R21C_BW_20);
}

/* Rate set for a station. rtw88: get_rate_id(). */
uint8_t
r21c_node_raid(const struct ieee80211_node *ni)
{
	const struct ieee80211_channel *c = ni->ni_chan;

	if (c != IEEE80211_CHAN_ANYC && IEEE80211_IS_CHAN_5GHZ(c)) {
		if (ni->ni_flags & IEEE80211_NODE_VHT)
			return (R21C_RAID_AC_1SS);
		if (ni->ni_flags & IEEE80211_NODE_HT)
			return (R21C_RAID_GN_N1SS);
		return (R21C_RAID_G);
	}

	if (ni->ni_flags & IEEE80211_NODE_HT) {
		return (r21c_node_bw(ni) == R21C_BW_40 ?
		    R21C_RAID_BGN_40M_1SS : R21C_RAID_BGN_20M_1SS);
	}
	if (c != IEEE80211_CHAN_ANYC && IEEE80211_IS_CHAN_B(c))
		return (R21C_RAID_B);
	return (R21C_RAID_BG);
}

/* Highest rate a station takes; the firmware goes down from there. */
static uint8_t
r21c_node_top_rate(const struct ieee80211_node *ni)
{
	const struct ieee80211_channel *c = ni->ni_chan;

	if (ni->ni_flags & IEEE80211_NODE_VHT) {
		switch (ni->ni_vht_mcsinfo.tx_mcs_map & 0x3) {
		case IEEE80211_VHT_MCS_SUPPORT_0_7:
			return (RTWN_RIDX_VHT_MCS(0, 7));
		case IEEE80211_VHT_MCS_SUPPORT_0_8:
			return (RTWN_RIDX_VHT_MCS(0, 8));
		default:
			return (RTWN_RIDX_VHT_MCS(0, 9));
		}
	}
	if (ni->ni_flags & IEEE80211_NODE_HT)
		return (RTWN_RIDX_HT_MCS(7));
	if (c != IEEE80211_CHAN_ANYC && IEEE80211_IS_CHAN_B(c))
		return (RTWN_RIDX_CCK11);
	return (RTWN_RIDX_OFDM54);
}

/* A rate named by the driver, with no fallback to others. */
static void
r21c_tx_fixed_rate(struct r21c_tx_desc *txd, uint8_t ridx)
{
	txd->txdw1 |= htole32(SM(R21C_TXDW1_RAID,
	    RTWN_RATE_IS_CCK(ridx) ? R21C_RAID_B : R21C_RAID_G));
	txd->txdw3 |= htole32(R21C_TXDW3_DRVRATE | R21C_TXDW3_DISDATAFB);
	txd->txdw4 |= htole32(SM(R21C_TXDW4_DATARATE, ridx));
}

static void
r21c_tx_protection(struct r21c_tx_desc *txd, enum ieee80211_protmode mode)
{
	switch (mode) {
	case IEEE80211_PROT_CTSONLY:
		txd->txdw3 |= htole32(R21C_TXDW3_CTS2SELF);
		break;
	case IEEE80211_PROT_RTSCTS:
		txd->txdw3 |= htole32(R21C_TXDW3_RTSEN);
		break;
	default:
		return;
	}
	txd->txdw4 |= htole32(SM(R21C_TXDW4_RTSRATE, RTWN_RIDX_OFDM24));
	txd->txdw5 |= htole32(R21C_TXDW5_RTS_SHORT);
}

/* Sequence number: the chip numbers frames that are not QoS data. */
static void
r21c_tx_seq(struct r21c_tx_desc *txd, struct ieee80211_node *ni,
    struct mbuf *m, int hasqos, int tid, int id)
{
	uint16_t seqno;

	if (!hasqos) {
		txd->txdw8 |= htole32(R21C_TXDW8_HWSEQ_EN);
		txd->txdw3 |= htole32(SM(R21C_TXDW3_SEQ_SEL, id));
		return;
	}
	if (m->m_flags & M_AMPDU_MPDU) {
		seqno = ni->ni_txseqs[tid];
		ni->ni_txseqs[tid]++;
	} else
		seqno = M_SEQNO_GET(m) % IEEE80211_SEQ_RANGE;
	txd->txdw9 |= htole32(SM(R21C_TXDW9_SEQ, seqno));
}

/* Most frames in one aggregate, in units of two. */
static int
r21c_tx_max_agg(const struct ieee80211_node *ni, int tid)
{
	/* The peer takes 8 KiB << exponent; rtw88 counts 4 frames per 8 KiB. */
	int agg = (4 << (ni->ni_htparam & IEEE80211_HTCAP_MAXRXAMPDU)) - 1;
	int wnd = ni->ni_tx_ampdu[tid].txa_wnd / 2;

	if (wnd > 0 && wnd - 1 < agg)
		agg = wnd - 1;
	return (agg < 1 ? 1 : agg);
}

void
r21c_fill_tx_desc(struct rtwn_softc *sc, struct ieee80211_node *ni,
    struct mbuf *m, void *buf, uint8_t ridx, bool force_rate, int maxretry)
{
	struct ieee80211com *ic = &sc->sc_ic;
	struct ieee80211vap *vap = ni->ni_vap;
	struct rtwn_vap *uvp = RTWN_VAP(vap);
	struct ieee80211_frame *wh;
	struct r21c_tx_desc *txd;
	enum ieee80211_protmode prot;
	uint8_t type, tid, qos, qsel;
	int hasqos, ismcast, macid;

	wh = mtod(m, struct ieee80211_frame *);
	type = wh->i_fc[0] & IEEE80211_FC0_TYPE_MASK;
	hasqos = IEEE80211_QOS_HAS_SEQ(wh);
	ismcast = IEEE80211_IS_MULTICAST(wh->i_addr1);

	if (hasqos) {
		qos = ((const struct ieee80211_qosframe *)wh)->i_qos[0];
		tid = qos & IEEE80211_QOS_TID;
	} else {
		qos = 0;
		tid = 0;
	}

	txd = (struct r21c_tx_desc *)buf;
	txd->flags0 |= R21C_FLAGS0_LSG;
	if (ismcast)
		txd->flags0 |= R21C_FLAGS0_BMCAST;

	if (ismcast || type != IEEE80211_FC0_TYPE_DATA) {
		macid = ismcast ? RTWN_MACID_BC : RTWN_NODE(ni)->id;
		qsel = R21C_TXDW1_QSEL_MGNT;
		r21c_tx_fixed_rate(txd, ridx);
	} else {
		macid = RTWN_NODE(ni)->id;
		/* The queue is the traffic class, 0-7. */
		qsel = tid % 8;

		if (m->m_flags & M_AMPDU_MPDU) {
			txd->txdw2 |= htole32(R21C_TXDW2_AGGEN);
			txd->txdw2 |= htole32(SM(R21C_TXDW2_AMPDU_DEN,
			    ieee80211_ht_get_node_ampdu_density(ni)));
			txd->txdw3 |= htole32(SM(R21C_TXDW3_MAX_AGG,
			    r21c_tx_max_agg(ni, tid)));
		}

		if (force_rate || sc->sc_ratectl != RTWN_RATECTL_FW)
			r21c_tx_fixed_rate(txd, ridx);
		else {
			ridx = r21c_node_top_rate(ni);
			txd->txdw1 |= htole32(SM(R21C_TXDW1_RAID,
			    r21c_node_raid(ni)));
			txd->txdw4 |= htole32(SM(R21C_TXDW4_DATARATE, ridx));
			txd->txdw5 |= htole32(SM(R21C_TXDW5_DATA_BW,
			    r21c_node_bw(ni)));
		}

		prot = IEEE80211_PROT_NONE;
		if (RTWN_RATE_IS_HT(ridx) || RTWN_RATE_IS_VHT(ridx))
			prot = ic->ic_htprotmode;
		else if (ic->ic_flags & IEEE80211_F_USEPROT)
			prot = ic->ic_protmode;
		if (m->m_pkthdr.len + IEEE80211_CRC_LEN >
		    vap->iv_rtsthreshold &&
		    vap->iv_rtsthreshold != IEEE80211_RTS_MAX)
			prot = IEEE80211_PROT_RTSCTS;
		r21c_tx_protection(txd, prot);
	}

	txd->txdw1 |= htole32(SM(R21C_TXDW1_QSEL, qsel));
	txd->txdw1 |= htole32(SM(R21C_TXDW1_MACID, macid));
	r21c_tx_seq(txd, ni, m, hasqos, tid, uvp->id);
}

extern int r21cu_trace;

/*
 * net80211 sends management frames at the lowest rate of the band. An
 * access point that has its low rates switched off (common on 5 GHz:
 * nothing below 12 Mbit/s) does not even acknowledge those. For frames
 * to a known station use its lowest basic rate instead, like mac80211.
 */
static uint8_t
r21c_tx_raw_ridx(struct ieee80211_node *ni, const struct ieee80211_frame *wh,
    uint8_t ridx)
{
	const struct ieee80211_rateset *rs = &ni->ni_rates;
	int i, rate, basic;

	if (IEEE80211_IS_MULTICAST(wh->i_addr1) ||
	    !IEEE80211_ADDR_EQ(wh->i_addr1, ni->ni_macaddr))
		return (ridx);

	basic = 0;
	for (i = 0; i < rs->rs_nrates; i++) {
		if (!(rs->rs_rates[i] & IEEE80211_RATE_BASIC))
			continue;
		rate = rs->rs_rates[i] & IEEE80211_RATE_VAL;
		if (basic == 0 || rate < basic)
			basic = rate;
	}
	if (basic != 0 && rate2ridx(basic) > ridx)
		ridx = rate2ridx(basic);
	return (ridx);
}

void
r21c_fill_tx_desc_raw(struct rtwn_softc *sc, struct ieee80211_node *ni,
    struct mbuf *m, void *buf, const struct ieee80211_bpf_params *params)
{
	struct rtwn_vap *uvp = RTWN_VAP(ni->ni_vap);
	struct ieee80211_frame *wh;
	struct r21c_tx_desc *txd;

	wh = mtod(m, struct ieee80211_frame *);

	txd = (struct r21c_tx_desc *)buf;
	txd->flags0 |= R21C_FLAGS0_LSG;
	if (IEEE80211_IS_MULTICAST(wh->i_addr1))
		txd->flags0 |= R21C_FLAGS0_BMCAST;

	if (params->ibp_flags & IEEE80211_BPF_RTS)
		r21c_tx_protection(txd, IEEE80211_PROT_RTSCTS);
	if (params->ibp_flags & IEEE80211_BPF_CTS)
		r21c_tx_protection(txd, IEEE80211_PROT_CTSONLY);

	txd->txdw1 |= htole32(SM(R21C_TXDW1_MACID, RTWN_MACID_BC));
	txd->txdw1 |= htole32(SM(R21C_TXDW1_QSEL, R21C_TXDW1_QSEL_MGNT));
	r21c_tx_fixed_rate(txd, r21c_tx_raw_ridx(ni, wh,
	    rate2ridx(params->ibp_rate0)));
	/* Bring-up: ask the chip whether the frame was acknowledged. */
	if (r21cu_trace >= 1 && !IEEE80211_IS_MULTICAST(wh->i_addr1)) {
		txd->txdw2 |= htole32(R21C_TXDW2_SPE_RPT);
		txd->txdw6 |= htole32(0x004);	/* report tag */
	}
	r21c_tx_seq(txd, ni, m, IEEE80211_QOS_HAS_SEQ(wh), 0, uvp->id);
}

void
r21c_fill_tx_desc_null(struct rtwn_softc *sc, void *buf, int is11b, int qos,
    int id)
{
	struct r21c_tx_desc *txd = (struct r21c_tx_desc *)buf;

	txd->flags0 = R21C_FLAGS0_LSG | R21C_FLAGS0_DISQSELSEQ;
	txd->txdw1 = htole32(SM(R21C_TXDW1_QSEL, R21C_TXDW1_QSEL_MGNT));
	r21c_tx_fixed_rate(txd, is11b ? RTWN_RIDX_CCK1 : RTWN_RIDX_OFDM6);

	if (!qos) {
		txd->txdw8 = htole32(R21C_TXDW8_HWSEQ_EN);
		txd->txdw3 |= htole32(SM(R21C_TXDW3_SEQ_SEL, id));
	}
}

uint8_t
r21c_tx_radiotap_flags(const void *buf)
{
	const struct r21c_tx_desc *txd = buf;

	if (!(txd->txdw5 & htole32(R21C_TXDW5_DATA_SHORT)))
		return (0);
	if (RTWN_RATE_IS_CCK(MS(le32toh(txd->txdw4), R21C_TXDW4_DATARATE)))
		return (IEEE80211_RADIOTAP_F_SHORTPRE);
	return (IEEE80211_RADIOTAP_F_SHORTGI);
}

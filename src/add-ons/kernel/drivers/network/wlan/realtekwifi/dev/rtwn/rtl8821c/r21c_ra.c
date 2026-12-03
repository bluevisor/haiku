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
#include <dev/rtwn/if_rtwn_rx.h>

#include <dev/rtwn/rtl8188e/r88e.h>

#include <dev/rtwn/rtl8821c/r21c.h>
#include <dev/rtwn/rtl8821c/r21c_tx_desc.h>

/*
 * What the firmware is told about a station: that it is there, which
 * rates it takes, and how well it is heard. With that the firmware picks
 * the rate of each data frame. rtw88: rtw_fw_media_status_report(),
 * rtw_update_sta_info(), rtw_fw_send_ra_info(), rtw_fw_send_rssi_info().
 */

#define R21C_CMD_MEDIA_STATUS	0x01
#define R21C_CMD_RA_INFO	0x40
#define R21C_CMD_RSSI_INFO	0x42

extern int r21cu_trace;

/* Rate bitmap: 4 CCK rates, 8 OFDM rates, then MCS 0-7 or VHT MCS 0-9. */
#define R21C_RA_CCK		0x0000000f
#define R21C_RA_OFDM		0x00000ff0
#define R21C_RA_MCS_S		12
#define R21C_RA_HT_1SS		0x000ff000
#define R21C_RA_VHT_1SS		0x003ff000
/* Legacy rates kept as a last resort next to HT or VHT rates. */
#define R21C_RA_CCK_1_5		0x00000005
#define R21C_RA_OFDM_6		0x00000010
#define R21C_RA_OFDM_6_9	0x00000030

static void
r21c_fw_send_ra_info(struct rtwn_softc *sc, int macid)
{
	struct ieee80211_node *ni;
	const struct ieee80211_htrateset *rs_ht;
	uint32_t rates, htrates, mask, legacy;
	uint8_t cmd[7];
	int bw, is5ghz, sgi, vht;

	RTWN_NT_LOCK(sc);
	if (sc->node_list[macid] == NULL) {
		RTWN_NT_UNLOCK(sc);
		return;
	}
	ni = ieee80211_ref_node(sc->node_list[macid]);
	RTWN_NT_UNLOCK(sc);

	vht = (ni->ni_flags & IEEE80211_NODE_VHT) != 0;
	rs_ht = (ni->ni_flags & IEEE80211_NODE_HT) ? &ni->ni_htrates : NULL;
	rtwn_get_rates(sc, &ni->ni_rates, rs_ht, &rates, &htrates, NULL, 0);
	legacy = rates & (R21C_RA_CCK | R21C_RA_OFDM);
	is5ghz = ni->ni_chan != IEEE80211_CHAN_ANYC &&
	    IEEE80211_IS_CHAN_5GHZ(ni->ni_chan);

	/* One spatial stream. */
	mask = 0;
	if (vht) {
		switch (ni->ni_vht_mcsinfo.rx_mcs_map & 0x3) {
		case IEEE80211_VHT_MCS_SUPPORT_0_7:
			mask = 0x0ff << R21C_RA_MCS_S;
			break;
		case IEEE80211_VHT_MCS_SUPPORT_0_8:
			mask = 0x1ff << R21C_RA_MCS_S;
			break;
		case IEEE80211_VHT_MCS_SUPPORT_0_9:
			mask = 0x3ff << R21C_RA_MCS_S;
			break;
		}
	} else if (rs_ht != NULL)
		mask = (htrates & 0xff) << R21C_RA_MCS_S;

	if (is5ghz) {
		mask |= legacy & R21C_RA_OFDM;
		if (vht)
			mask &= R21C_RA_VHT_1SS | R21C_RA_OFDM_6;
		else if (rs_ht != NULL)
			mask &= R21C_RA_HT_1SS | R21C_RA_OFDM_6_9;
	} else {
		mask |= legacy;
		if (rs_ht != NULL) {
			mask &= R21C_RA_HT_1SS | R21C_RA_CCK_1_5 |
			    R21C_RA_OFDM_6;
		} else if (legacy & R21C_RA_OFDM)
			mask &= R21C_RA_OFDM | R21C_RA_CCK_1_5;
	}
	if (mask == 0)
		mask = legacy;

	bw = r21c_node_bw(ni);
	switch (bw) {
	case R21C_BW_80:
		sgi = vht && (ni->ni_vhtcap & IEEE80211_VHTCAP_SHORT_GI_80);
		break;
	case R21C_BW_40:
		sgi = rs_ht != NULL && ieee80211_ht_check_tx_shortgi_40(ni);
		break;
	default:
		sgi = rs_ht != NULL && ieee80211_ht_check_tx_shortgi_20(ni);
		break;
	}

	if (r21cu_trace >= 1) {
		device_printf(sc->sc_dev, "rtw RA chan %d flags 0x%x width %d; "
		    "AP says: ht ctl %d 2nd %d chw %d, vht width %d "
		    "center %d, vhtcap 0x%x\n",
		    ni->ni_chan->ic_ieee, ni->ni_chan->ic_flags, 20 << bw,
		    ni->ni_htctlchan, ni->ni_ht2ndchan, ni->ni_chw,
		    ni->ni_vht_chanwidth, ni->ni_vht_chan1, ni->ni_vhtcap);
	}

	cmd[0] = macid;
	cmd[1] = r21c_node_raid(ni) | (sgi ? 0x80 : 0);
	/* Width, VHT in bit 4, "no power training" in bit 6. */
	cmd[2] = bw | (vht ? 0x10 : 0) | 0x40;
	le32enc(&cmd[3], mask);

	ieee80211_free_node(ni);

	if (r88e_fw_cmd(sc, R21C_CMD_RA_INFO, cmd, sizeof(cmd)) != 0) {
		device_printf(sc->sc_dev,
		    "cannot send the rate set of station %d\n", macid);
	}
}

void
r21c_set_media_status(struct rtwn_softc *sc, int macid)
{
	uint8_t cmd[2];
	int connect = (macid & RTWN_MACID_VALID) != 0;

	macid &= ~RTWN_MACID_VALID;
	cmd[0] = connect ? 1 : 0;
	cmd[1] = macid;
	if (r88e_fw_cmd(sc, R21C_CMD_MEDIA_STATUS, cmd, sizeof(cmd)) != 0) {
		device_printf(sc->sc_dev,
		    "cannot tell the firmware about station %d\n", macid);
		return;
	}
	if (connect)
		r21c_fw_send_ra_info(sc, macid);
}

/* Called every two seconds: report how well each station is heard. */
void
r21c_set_rssi(struct rtwn_softc *sc)
{
	struct rtwn_node *un;
	uint8_t cmd[4];
	int i, pwdb;

	for (i = 0; i < sc->macid_limit; i++) {
		RTWN_NT_LOCK(sc);
		if (sc->node_list[i] == NULL) {
			RTWN_NT_UNLOCK(sc);
			continue;
		}
		un = RTWN_NODE(sc->node_list[i]);
		pwdb = un->avg_pwdb;
		RTWN_NT_UNLOCK(sc);

		/* Nothing received from it yet. */
		if (pwdb < 0)
			continue;

		cmd[0] = i;
		cmd[1] = 0;
		cmd[2] = pwdb;
		cmd[3] = 0;
		r88e_fw_cmd(sc, R21C_CMD_RSSI_INFO, cmd, sizeof(cmd));
	}
}

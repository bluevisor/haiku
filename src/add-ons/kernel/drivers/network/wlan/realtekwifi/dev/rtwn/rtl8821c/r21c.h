/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2026 John Zheng <bluevisor@gmail.com>
 *
 * RTL8821C backend for rtwn. Hardware knowledge comes from the Linux rtw88
 * driver (Copyright(c) 2018-2019 Realtek Corporation, dual-licensed
 * GPL-2.0 OR BSD-3-Clause).
 */

#ifndef R21C_H
#define R21C_H

#include <dev/rtwn/rtl8812a/r12a_var.h>

/* Channel widths, as the power tables index them. */
#define R21C_BW_20		0
#define R21C_BW_40		1
#define R21C_BW_80		2

/* Position of a narrower channel inside the tuned one (rtw88: RTW_SC_*). */
#define R21C_SC_DONT_CARE	0
#define R21C_SC_20_UPPER	1
#define R21C_SC_20_LOWER	2
#define R21C_SC_20_UPMOST	3
#define R21C_SC_20_LOWEST	4
#define R21C_SC_40_UPPER	9
#define R21C_SC_40_LOWER	10

/* 5 GHz channel groups the ROM calibration is stored by. */
#define R21C_GROUPS_5G		14
/* Rates with their own power: 4 CCK, 8 OFDM, MCS 0-7, VHT MCS 0-9. */
#define R21C_TXPWR_NRATES	30

/* Efuse: 512 physical bytes, 512-byte logical map. */
#define R21C_EFUSE_MAX_LEN		512
#define R21C_EFUSE_MAP_LEN		512

/* The 24.11.0 image is 139472 bytes. */
#define R21C_MAX_FW_SIZE		0x30000

/*
 * The RTL8821C is close enough to the RTL8812A / RTL8821A that their
 * routines keep working for the parts it did not change, so its private
 * data starts with theirs.
 */
#include <dev/rtwn/rtl8821c/r21c_rom.h>

struct r21c_softc {
	struct r12a_softc	rs12;		/* must be the first */

	uint8_t			cut;		/* 0 = A, 1 = B, ... */
	uint8_t			rfe_option;
	uint8_t			pkg_type;
	int			rfe_btg;	/* 2.4 GHz shares the BT path */
	int			powered;
	/* Antenna grant as last set: -1 unknown, else "is 5 GHz". */
	int			coex_5ghz;

	/* First page of the Tx buffer kept for the driver and firmware. */
	uint16_t		rsvd_boundary;
	/* Transmit filter registers as the tables leave them. */
	uint32_t		ch_param[3];
	/* Sequence number of the next firmware command packet. */
	uint16_t		h2c_seq;
	/* First page of the firmware command queue. */
	uint16_t		rsvd_h2cq_addr;
	/* Calibrated transmit power of the one antenna path. */
	struct r21c_txpwr_idx	txpwr;
};

#define R21C_SOFTC(_sc)	((struct r21c_softc *)((_sc)->sc_priv))

/* r21c_init.c */
int	r21c_hw_init(struct rtwn_softc *);
int	r21c_power_on(struct rtwn_softc *);
void	r21c_power_off(struct rtwn_softc *);
void	r21c_read_chipid_vendor(struct rtwn_softc *, uint32_t);
void	r21c_efuse_postread(struct rtwn_softc *);

/* r21c_fw.c */
#ifndef RTWN_WITHOUT_UCODE
int	r21c_fw_load(struct rtwn_softc *);
int	r21c_fw_send_info(struct rtwn_softc *);
void	r21c_iq_calib(struct rtwn_softc *);
int	r21c_ltecoex_read(struct rtwn_softc *, uint16_t, uint32_t *);
int	r21c_ltecoex_write(struct rtwn_softc *, uint16_t, uint32_t);
#endif

/* r21c_coex.c */
int	r21c_coex_init(struct rtwn_softc *);
void	r21c_coex_set_band(struct rtwn_softc *, int);
void	r21c_beacon_enable(struct rtwn_softc *, int, int);

/* r21c_chan.c */
void	r21c_set_chan(struct rtwn_softc *, struct ieee80211_channel *);
void	r21c_set_txpwr(struct rtwn_softc *, const uint8_t *, int);

int	r21c_node_bw(const struct ieee80211_node *);
uint8_t	r21c_node_raid(const struct ieee80211_node *);
void	r21c_fill_tx_desc(struct rtwn_softc *, struct ieee80211_node *,
	    struct mbuf *, void *, uint8_t, bool, int);
void	r21c_fill_tx_desc_raw(struct rtwn_softc *, struct ieee80211_node *,
	    struct mbuf *, void *, const struct ieee80211_bpf_params *);
void	r21c_fill_tx_desc_null(struct rtwn_softc *, void *, int, int, int);
uint8_t	r21c_tx_radiotap_flags(const void *);

void	r21c_get_rx_stats(struct rtwn_softc *, struct ieee80211_rx_stats *,
	    const void *, const void *);
int8_t	r21c_get_rssi(struct rtwn_softc *, void *);

void	r21c_set_media_status(struct rtwn_softc *, int);
void	r21c_set_rssi(struct rtwn_softc *);

/* r21c_mac.c */
int	r21c_mac_init(struct rtwn_softc *);

/* r21c_phy.c */
uint32_t	r21c_rf_read(struct rtwn_softc *, int, uint8_t);
void	r21c_rf_write(struct rtwn_softc *, int, uint8_t, uint32_t);
void	r21c_phy_init(struct rtwn_softc *);

/* r21c_rom.c */
void	r21c_parse_rom(struct rtwn_softc *, uint8_t *);

#endif	/* R21C_H */

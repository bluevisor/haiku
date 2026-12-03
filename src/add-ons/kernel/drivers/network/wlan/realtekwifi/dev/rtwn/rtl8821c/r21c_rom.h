/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright(c) 2018-2019  Realtek Corporation
 *
 * Logical efuse map of the RTL8821C, from the Linux rtw88 driver
 * (rtw8821c.h, dual-licensed GPL-2.0 OR BSD-3-Clause).
 */

#ifndef R21C_ROM_H
#define R21C_ROM_H

#define R21C_MAX_RF_PATH	4

/* One RF path: 2.4 GHz base indexes and differences, then 5 GHz. */
struct r21c_txpwr_idx {
	uint8_t		cck_2g[6];
	uint8_t		bw40_2g[5];
	uint8_t		diff_2g[7];
	uint8_t		bw40_5g[14];
	uint8_t		diff_5g[10];
} __packed;

struct r21c_rom {
	uint16_t		rtl_id;				/* 0x000 */
	uint8_t			reserved1[0x0e];
	struct r21c_txpwr_idx	txpwr[R21C_MAX_RF_PATH];	/* 0x010 */
	uint8_t			channel_plan;			/* 0x0b8 */
	uint8_t			xtal_k;
	uint8_t			thermal_meter;
	uint8_t			iqk_lck;
	uint8_t			pa_type;			/* 0x0bc */
	uint8_t			lna_type_2g[2];			/* 0x0bd */
	uint8_t			lna_type_5g[2];
	uint8_t			rf_board_option;		/* 0x0c1 */
	uint8_t			rf_feature_option;
	uint8_t			rf_bt_setting;
	uint8_t			eeprom_version;
	uint8_t			eeprom_customer_id;
	uint8_t			tx_bb_swing_setting_2g;
	uint8_t			tx_bb_swing_setting_5g;
	uint8_t			tx_pwr_calibrate_rate;
	uint8_t			rf_antenna_option;		/* 0x0c9 */
	uint8_t			rfe_option;
	uint8_t			country_code[2];
	uint8_t			reserved3[3];
	/* 0x0d0: interface part, USB layout. */
	uint8_t			reserved4[4];
	uint8_t			usb_optional_function;
	uint8_t			reserved5[0x20];
	uint8_t			serial[0x0b];			/* 0x0f5 */
	uint8_t			vid;				/* 0x100 */
	uint8_t			reserved6;
	uint8_t			pid;
	uint8_t			reserved7[4];
	uint8_t			macaddr[IEEE80211_ADDR_LEN];	/* 0x107 */
	uint8_t			reserved8[2];
	uint8_t			vendor_name[0x07];
	uint8_t			reserved9[2];
	uint8_t			device_name[0x14];
	uint8_t			reserved10[0xcf];
	uint8_t			package_type;			/* 0x1fb */
	uint8_t			reserved11[4];
} __packed;

_Static_assert(offsetof(struct r21c_rom, channel_plan) == 0x0b8, "channel_plan");
_Static_assert(offsetof(struct r21c_rom, rfe_option) == 0x0ca, "rfe_option");
_Static_assert(offsetof(struct r21c_rom, macaddr) == 0x107, "macaddr");
_Static_assert(sizeof(struct r21c_rom) == R21C_EFUSE_MAP_LEN, "rom size");

#endif	/* R21C_ROM_H */

/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright(c) 2018-2019  Realtek Corporation
 *
 * Tx descriptor of the RTL8821C (48 bytes), from the Linux rtw88 driver
 * (tx.h, dual-licensed GPL-2.0 OR BSD-3-Clause).
 */

#ifndef R21C_TX_DESC_H
#define R21C_TX_DESC_H

struct r21c_tx_desc {
	uint16_t	pktlen;
	uint8_t		offset;
	uint8_t		flags0;
#define R21C_FLAGS0_BMCAST	0x01
#define R21C_FLAGS0_LSG		0x04
#define R21C_FLAGS0_DISQSELSEQ	0x80

	uint32_t	txdw1;
#define R21C_TXDW1_MACID_M	0x0000007f
#define R21C_TXDW1_MACID_S	0
#define R21C_TXDW1_QSEL_M	0x00001f00
#define R21C_TXDW1_QSEL_S	8
#define R21C_TXDW1_QSEL_BEACON	0x10
#define R21C_TXDW1_QSEL_HIGH	0x11
#define R21C_TXDW1_QSEL_MGNT	0x12
#define R21C_TXDW1_QSEL_H2C	0x13
#define R21C_TXDW1_RAID_M	0x001f0000
#define R21C_TXDW1_RAID_S	16
#define R21C_TXDW1_CIPHER_M	0x00c00000
#define R21C_TXDW1_CIPHER_S	22
#define R21C_TXDW1_PKTOFF_M	0x1f000000
#define R21C_TXDW1_PKTOFF_S	24
#define R21C_TXDW1_MOREDATA	0x20000000

/* Rate sets the firmware picks rates from ("rate ID"). */
#define R21C_RAID_BGN_40M_1SS	1
#define R21C_RAID_BGN_20M_1SS	3
#define R21C_RAID_GN_N1SS	5
#define R21C_RAID_BG		6
#define R21C_RAID_G		7
#define R21C_RAID_B		8
#define R21C_RAID_AC_1SS	10

	uint32_t	txdw2;
#define R21C_TXDW2_AGGEN	0x00001000
#define R21C_TXDW2_SPE_RPT	0x00080000
#define R21C_TXDW2_AMPDU_DEN_M	0x00700000
#define R21C_TXDW2_AMPDU_DEN_S	20

	uint32_t	txdw3;
#define R21C_TXDW3_SEQ_SEL_M	0x000000c0
#define R21C_TXDW3_SEQ_SEL_S	6
#define R21C_TXDW3_DRVRATE	0x00000100
#define R21C_TXDW3_DISDATAFB	0x00000400
#define R21C_TXDW3_CTS2SELF	0x00000800
#define R21C_TXDW3_RTSEN	0x00001000
#define R21C_TXDW3_MAX_AGG_M	0x003e0000
#define R21C_TXDW3_MAX_AGG_S	17

	uint32_t	txdw4;
#define R21C_TXDW4_DATARATE_M	0x0000007f
#define R21C_TXDW4_DATARATE_S	0
#define R21C_TXDW4_RTSRATE_M	0x1f000000
#define R21C_TXDW4_RTSRATE_S	24

	uint32_t	txdw5;
#define R21C_TXDW5_DATA_SHORT	0x00000010
#define R21C_TXDW5_DATA_BW_M	0x00000060
#define R21C_TXDW5_DATA_BW_S	5
#define R21C_TXDW5_DATA_LDPC	0x00000080
#define R21C_TXDW5_RTS_SHORT	0x00001000

	uint32_t	txdw6;

	union txdw7_shared txdw7;
	uint16_t	txdw7_hi;

	uint32_t	txdw8;
#define R21C_TXDW8_HWSEQ_EN	0x00008000

	uint32_t	txdw9;
#define R21C_TXDW9_SEQ_M	0x00fff000
#define R21C_TXDW9_SEQ_S	12

	uint32_t	txdw10;
	uint32_t	txdw11;
} __packed __attribute__((aligned(4)));

_Static_assert(sizeof(struct r21c_tx_desc) == 48, "Tx descriptor size");

#endif	/* R21C_TX_DESC_H */

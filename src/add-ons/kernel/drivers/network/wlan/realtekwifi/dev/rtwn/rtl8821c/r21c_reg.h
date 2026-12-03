/*-
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright(c) 2018-2019  Realtek Corporation
 *
 * Registers of the RTL8821C that the RTL8192C..RTL8821A headers do not
 * describe (or describe differently). Names and values follow the Linux
 * rtw88 driver (reg.h, dual-licensed GPL-2.0 OR BSD-3-Clause).
 */

#ifndef R21C_REG_H
#define R21C_REG_H

#define R21C_SYS_FUNC_EN		0x0002
#define R21C_SYS_CLK_CTRL		0x0008
#define R21C_RSV_CTRL			0x001c
#define R21C_RF_CTRL			0x001f
#define R21C_EFUSE_CTRL			0x0030
#define R21C_LDO_EFUSE_CTRL		0x0034
#define R21C_GPIO_MUXCFG		0x0040
#define R21C_LED_CFG			0x004c
#define R21C_PAD_CTRL1			0x0064
#define R21C_MCUFW_CTRL			0x0080
#define R21C_WLRF1			0x00ec
#define R21C_SYS_CFG1			0x00f0
#define R21C_SYS_STATUS1		0x00f4
#define R21C_CR				0x0100
#define R21C_TXDMA_PQ_MAP		0x010c
#define R21C_FIFOPAGE_CTRL_2		0x0204
#define R21C_TXDMA_STATUS		0x0210
#define R21C_RQPN_CTRL_2		0x022c
#define R21C_FIFOPAGE_INFO_1		0x0230
#define R21C_USB_REG_SEC		0x04e0
#define R21C_BCN_CTRL			0x0550
#define R21C_CPU_DMEM_CON		0x1080
#define R21C_FW_DBG7			0x10fc
#define R21C_CR_EXT			0x1100
#define R21C_DDMA_CH0SA			0x1200
#define R21C_DDMA_CH0DA			0x1204
#define R21C_DDMA_CH0CTRL		0x1208
#define R21C_H2CQ_CSR			0x1330
#define R21C_LTECOEX_CTRL		0x1700
#define R21C_LTECOEX_WRITE_DATA		0x1704
#define R21C_LTECOEX_READ_DATA		0x1708
#define R21C_USB_HRPWM			0xfe58

/* Bits for R21C_SYS_FUNC_EN. */
#define R21C_SYS_FUNC_EN_BB_RSTB	0x01
#define R21C_SYS_FUNC_EN_BB_GLB_RST	0x02
/* Written to R21C_SYS_FUNC_EN + 1 once the MAC is powered. */
#define R21C_SYS_FUNC_EN_HI_DEF		0xd8

/* Bits for R21C_SYS_FUNC_EN + 1. */
#define R21C_SYS_FUNC_EN_HI_CPUEN	0x04

/* Bits for R21C_SYS_CLK_CTRL + 1. */
#define R21C_SYS_CLK_CTRL_HI_CPU_CLK_EN	0x40

/* Bits for R21C_RSV_CTRL + 1. */
#define R21C_RSV_CTRL_HI_WLMCU_IOIF	0x01

/* Bits for R21C_RF_CTRL. */
#define R21C_RF_CTRL_EN			0x01
#define R21C_RF_CTRL_RSTB		0x02
#define R21C_RF_CTRL_SDM_RSTB		0x04

/* Bits for R21C_LDO_EFUSE_CTRL. */
#define R21C_LDO_EFUSE_CTRL_BANK_SEL	0x00000300
#define R21C_LDO_EFUSE_CTRL_LDO25_EN	0x80	/* in byte 3 */

/* Bits for R21C_GPIO_MUXCFG. */
#define R21C_GPIO_MUXCFG_WLRFE_4_5_EN	0x00000004
#define R21C_GPIO_MUXCFG_FSPI_EN	0x00080000

/* Bits for R21C_LED_CFG. */
#define R21C_LED_CFG_PAPE_SEL_EN	0x02000000
#define R21C_LED_CFG_LNAON_SEL_EN	0x04000000

/* Bits for R21C_PAD_CTRL1. */
#define R21C_PAD_CTRL1_LNAON_WLBT_SEL	0x10000000
#define R21C_PAD_CTRL1_PAPE_WLBT_SEL	0x20000000

/* Bits for R21C_MCUFW_CTRL. */
#define R21C_MCUFW_CTRL_MCUFWDL_EN	0x0001
#define R21C_MCUFW_CTRL_IMEM_DW_OK	0x0008
#define R21C_MCUFW_CTRL_IMEM_CHKSUM_OK	0x0010
#define R21C_MCUFW_CTRL_DMEM_DW_OK	0x0020
#define R21C_MCUFW_CTRL_DMEM_CHKSUM_OK	0x0040
#define R21C_MCUFW_CTRL_FW_DW_RDY	0x4000
#define R21C_MCUFW_CTRL_FW_INIT_RDY	0x8000
#define R21C_MCUFW_CTRL_BOOT_FSPI_EN	0x00100000
/* Low 16 bits when the firmware is up and running. */
#define R21C_MCUFW_CTRL_FW_RUNNING	0xc078

/* Bits for R21C_WLRF1. */
#define R21C_WLRF1_BBRF_EN		0x07000000

/* Bits for R21C_SYS_CFG1. */
#define R21C_SYS_CFG1_CHIP_VER_M	0x0000f000
#define R21C_SYS_CFG1_CHIP_VER_S	12

/* R21C_CR reads this while the MAC is powered off. */
#define R21C_CR_POWERED_OFF		0xea

/* Bits for R21C_CR. */
#define R21C_CR_HCI_TXDMA_EN		0x01
#define R21C_CR_TXDMA_EN		0x04
#define R21C_CR_HI_ENSWBCN		0x01	/* in byte 1 */

/* R21C_TXDMA_PQ_MAP + 1: high queue on the high-priority DMA channel. */
#define R21C_TXDMA_PQ_MAP_HI_HIQ_HIGH	0xc0

/* Bits for R21C_FIFOPAGE_CTRL_2. */
#define R21C_FIFOPAGE_CTRL_2_BCN_HEAD_M	0x0fff
#define R21C_FIFOPAGE_CTRL_2_BCN_VALID	0x8000

/* Bits for R21C_TXDMA_STATUS. */
#define R21C_TXDMA_STATUS_PAGE_OVF	0x00000004

/* Bits for R21C_RQPN_CTRL_2. */
#define R21C_RQPN_CTRL_2_LD_RQPN	0x80000000

/* Bits for R21C_BCN_CTRL. */
#define R21C_BCN_CTRL_EN_BCN		0x08
#define R21C_BCN_CTRL_DIS_TSF_UDT	0x10

/* Bits for R21C_DDMA_CH0CTRL. */
#define R21C_DDMA_CH0CTRL_DLEN_M	0x0003ffff
#define R21C_DDMA_CH0CTRL_CHKSUM_CONT	0x01000000
#define R21C_DDMA_CH0CTRL_RESET_CHKSUM_STS 0x02000000
#define R21C_DDMA_CH0CTRL_DDMA_MODE	0x04000000
#define R21C_DDMA_CH0CTRL_CHKSUM_STS	0x08000000
#define R21C_DDMA_CH0CTRL_CHKSUM_EN	0x20000000
#define R21C_DDMA_CH0CTRL_OWN		0x80000000

/* Bits for R21C_H2CQ_CSR. */
#define R21C_H2CQ_CSR_FULL		0x80000000

/* Bits for R21C_LTECOEX_CTRL. */
#define R21C_LTECOEX_CTRL_READY		0x20000000
#define R21C_LTECOEX_CTRL_READ		0x800f0000
#define R21C_LTECOEX_CTRL_WRITE		0xc00f0000

/* Where the chip's CPU sees things (rtw88: OCPBASE_*_88XX). */
#define R21C_OCPBASE_DMEM		0x00200000
#define R21C_OCPBASE_TXBUF		0x18780000

/* Bits for R21C_CPU_DMEM_CON. */
#define R21C_CPU_DMEM_CON_DDMA_EN	0x00000100
#define R21C_CPU_DMEM_CON_WL_PLATFORM_RST 0x00010000

/* Bits for R21C_USB_HRPWM. */
#define R21C_USB_HRPWM_TOGGLE		0x80

/*
 * MAC setup (rtw88: rtw_mac_init() and rtw8821c_mac_init()).
 */
#define R21C_TRXFF_BNDY			0x0114
#define R21C_RXFF_BNDY			0x011c
#define R21C_AUTO_LLT			0x0208
#define R21C_TXDMA_OFFSET_CHK		0x020c
#define R21C_FIFOPAGE_INFO_2		0x0234
#define R21C_FIFOPAGE_INFO_3		0x0238
#define R21C_FIFOPAGE_INFO_4		0x023c
#define R21C_FIFOPAGE_INFO_5		0x0240
#define R21C_H2C_HEAD			0x0244
#define R21C_H2C_TAIL			0x0248
#define R21C_H2C_READ_ADDR		0x024c
#define R21C_H2C_INFO			0x0254
#define R21C_RXDMA_MODE			0x0290
#define R21C_FWHW_TXQ_CTRL		0x0420
#define R21C_BCNQ_BDNY			0x0424
#define R21C_AMPDU_MAX_TIME		0x0455
#define R21C_BCNQ1_BDNY			0x0456
#define R21C_TX_HANG_CTRL		0x045e
#define R21C_INIRTS_RATE_SEL		0x0480
#define R21C_PROT_MODE_CTRL		0x04c8
#define R21C_BAR_MODE_CTRL		0x04cc
#define R21C_PRECNT_CTRL		0x04e5
#define R21C_EDCA_VO_PARAM		0x0500
#define R21C_EDCA_VI_PARAM		0x0504
#define R21C_PIFS			0x0512
#define R21C_SIFS			0x0514
#define R21C_SLOT			0x051b
#define R21C_TX_PTCL_CTRL		0x0520
#define R21C_TXPAUSE			0x0522
#define R21C_TBTT_PROHIBIT		0x0540
#define R21C_RD_NAV_NXT			0x0544
#define R21C_DRVERLYINT			0x0558
#define R21C_BCNDMATIM			0x0559
#define R21C_RXTSF_OFFSET_CCK		0x055e
#define R21C_TIMER0_SRC_SEL		0x05b4
#define R21C_TCR			0x0604
#define R21C_RCR			0x0608
#define R21C_RX_PKT_LIMIT		0x060c
#define R21C_RX_DRVINFO_SZ		0x060f
#define R21C_ACKTO_CCK			0x0639
#define R21C_WMAC_TRXPTCL_CTL_H		0x066c
#define R21C_RXFLTMAP0			0x06a0
#define R21C_RXFLTMAP2			0x06a4
#define R21C_SND_PTCL_CTRL		0x0718
#define R21C_WMAC_OPTION_FUNCTION	0x07d0
#define R21C_H2C_PKT_READADDR		0x10d0
#define R21C_H2C_PKT_WRITEADDR		0x10d4
#define R21C_FAST_EDCA_VOVI_SETTING	0x1448
#define R21C_FAST_EDCA_BEBK_SETTING	0x144c

/* R21C_TXDMA_PQ_MAP: which DMA channel each queue rides on. */
#define R21C_DMA_EXTRA			0
#define R21C_DMA_LOW			1
#define R21C_DMA_NORMAL			2
#define R21C_DMA_HIGH			3
#define R21C_TXDMA_PQ_MAP_RXDMA_ARBBW_EN	0x0001
#define R21C_TXDMA_PQ_MAP_VOQ_S		4
#define R21C_TXDMA_PQ_MAP_VIQ_S		6
#define R21C_TXDMA_PQ_MAP_BEQ_S		8
#define R21C_TXDMA_PQ_MAP_BKQ_S		10
#define R21C_TXDMA_PQ_MAP_MGQ_S		12
#define R21C_TXDMA_PQ_MAP_HIQ_S		14

/* R21C_CR with every Tx/Rx block enabled (rtw88: MAC_TRX_ENABLE). */
#define R21C_CR_TRX_ENABLE		0xff

/* Bits for R21C_AUTO_LLT. */
#define R21C_AUTO_LLT_INIT		0x01
#define R21C_AUTO_LLT_BLK_DESC_NUM_M	0xf0
#define R21C_AUTO_LLT_BLK_DESC_NUM_S	4

/* Bits for R21C_TXDMA_OFFSET_CHK. */
#define R21C_TXDMA_OFFSET_CHK_DROP_DATA_EN	0x0200

/* R21C_RXDMA_MODE on a high-speed bus: DMA mode, 512-byte bursts. */
#define R21C_RXDMA_MODE_USB2		0x1e

/* Bits for R21C_RCR. */
#define R21C_RCR_DIS_CHK_PPDU_LEN	0x00100000
#define R21C_RCR_VHT_DACK		0x04000000
#define R21C_RCR_APP_PHYSTS		0x10000000

/* Tx buffer layout, in 128-byte pages (rtw88: set_trx_fifo_info()). */
#define R21C_TX_PAGE_SHIFT		7
#define R21C_TXFF_PAGES			512	/* 64 KiB */
#define R21C_RSVD_PAGES_DRV		8
#define R21C_RSVD_PAGES_H2C_EXTRAINFO	24
#define R21C_RSVD_PAGES_H2C_STATICINFO	8
#define R21C_RSVD_PAGES_H2CQ		8
#define R21C_RSVD_PAGES_FW_TXBUF	4
#define R21C_RXFF_SIZE			16384
#define R21C_C2H_PKT_BUF		256
/* Pages per queue with three bulk OUT endpoints (rtw88: page_table[3]). */
#define R21C_PAGES_HQ			16
#define R21C_PAGES_NQ			16
#define R21C_PAGES_LQ			16
#define R21C_PAGES_EXQ			0
#define R21C_PAGES_GAP			1

/* Size of the PHY status that precedes a received frame, in 8-byte units. */
#define R21C_PHY_STATUS_SIZE		4

/*
 * Baseband and radio (rtw88: rtw8821c_phy_set_param()).
 */
#define R21C_AFE_XTAL_CTRL		0x0024
#define R21C_AFE_PLL_CTRL		0x0028
#define R21C_RXPSEL			0x0808
#define R21C_TXSF2			0x0a24
#define R21C_TXSF6			0x0a28
#define R21C_CCK0_FAREPORT		0x0a2c
#define R21C_TXFILTER			0x0aac
#define R21C_RF_SIPI			0x0c90	/* radio serial interface */
#define R21C_RF_MIRROR			0x2800	/* + (radio register << 2) */
#define R21C_RF_DATA_M			0x000fffff

/* More bits for R21C_SYS_FUNC_EN. */
#define R21C_SYS_FUNC_EN_PCIEA		0x40

/* R21C_RF_CTRL and R21C_WLRF1 + 3: enabled and out of reset. */
#define R21C_RF_CTRL_ON			\
	(R21C_RF_CTRL_EN | R21C_RF_CTRL_RSTB | R21C_RF_CTRL_SDM_RSTB)

/* Bits for R21C_RXPSEL. */
#define R21C_RXPSEL_RST			0x30000000

#define R21C_TXBF_CTRL			0x042c
#define R21C_NDPA_OPT_CTRL		0x045f
#define R21C_BBPSF_CTRL			0x06dc
#define R21C_MU_TX_CTL			0x14c0
#define R21C_WMAC_MU_BF_OPTION		0x167c
#define R21C_WMAC_MU_BF_CTL		0x1680

/* Bits for R21C_CR + 1. */
#define R21C_CR_HI_MAC_SEC_EN		0x02

/*
 * Channel switch (rtw88: rtw8821c_set_channel()).
 */
#define R21C_SYS_CTRL			0x0000
#define R21C_CCK_CHECK			0x0454
#define R21C_DATA_SC			0x0483
#define R21C_USTIME_TSF			0x055c
#define R21C_USTIME_EDCA		0x0638
#define R21C_WMAC_TRXPTCL_CTL		0x0668
#define R21C_RXCCAMSK			0x0814
#define R21C_CLKTRK			0x0860
#define R21C_ADCCLK			0x08ac
#define R21C_ADC160			0x08c4
#define R21C_RXSB			0x0a00

/* IQ calibration: result register, and the RF register with the done mark. */
#define R21C_IQKFAILMSK			0x1bf0
#define R21C_IQKFAILMSK_FAIL		0x000000ff
#define R21C_IQKFAILMSK_RELOAD		0x00010000
#define R21C_RF_DTXLOK			0x08
#define R21C_RF_DTXLOK_DONE		0xabcde
#define R21C_CHFIR			0x08f0
#define R21C_ACBB0			0x0948
#define R21C_ACBBRXFIR			0x094c
#define R21C_ENTXCCK			0x0a80
#define R21C_ENRXCCA			0x0a84
#define R21C_TXSCALE_A			0x0c1c
/* Power index per rate, four rates to a register. */
#define R21C_TXAGC_A			0x1d00
#define R21C_TXDFIR			0x0c20
#define R21C_RFECTL			0x0cb8

#define R21C_SYS_CTRL_FEN_EN		0x04000000

/* Bits for R21C_RFECTL: the antenna switch. */
#define R21C_RFECTL_BTG			0x00010000
#define R21C_RFECTL_CTRL		0x00040000
#define R21C_RFECTL_WL			0x00500000
#define R21C_RFECTL_WLG			0x00200000
#define R21C_RFECTL_WLA			0x00800000

/* Radio registers. */
#define R21C_RF_CHNLBW			0x18
#define R21C_RF_XTALX2			0xb8
#define R21C_RF_LUTDBG			0xdf

#define R21C_RF_CHNLBW_CHNL_M		0x000ff
#define R21C_RF_CHNLBW_BAND_M		0x10300
#define R21C_RF_CHNLBW_BAND_5G		0x10100
#define R21C_RF_CHNLBW_BW_M		0x00c00
#define R21C_RF_CHNLBW_BW_20		0x00c00
#define R21C_RF_CHNLBW_BW_40		0x00800
#define R21C_RF_CHNLBW_BW_80		0x00400
#define R21C_RF_CHNLBW_RFSI_M		0x60000
#define R21C_RF_CHNLBW_RFSI_GE		0x20000
#define R21C_RF_CHNLBW_RFSI_GT		0x40000

/*
 * Sharing the antenna with Bluetooth (rtw88: coex.c).
 */
#define R21C_CTRL_TYPE			0x0067
#define R21C_SYS_SDIO_CTRL		0x0070
#define R21C_WIFI_BT_INFO		0x00aa
#define R21C_QUEUE_CTRL			0x04c6
#define R21C_BT_COEX_TABLE0		0x06c0
#define R21C_BT_COEX_TABLE1		0x06c4
#define R21C_BT_COEX_BRK_TABLE		0x06c8
#define R21C_BT_COEX_TABLE_H		0x06cc
#define R21C_BT_COEX_V2			0x0762
#define R21C_BT_STAT_CTRL		0x0778
#define R21C_BT_TDMA_TIME		0x0790
#define R21C_RFE_CTRL8			0x0cb4

#define R21C_LED_CFG_DPDT_SEL_EN	0x00800000
#define R21C_LED_CFG_DPDT_WL_SEL	0x01000000

/* Register behind R21C_LTECOEX_*: the grant signals. */
#define R21C_LTECOEX_GNT			0x38
#define R21C_LTECOEX_GNT_WL		0x00003300
#define R21C_LTECOEX_GNT_BT		0x0000cc00

/* Mailbox commands to the firmware. */
#define R21C_H2C_COEX_TDMA		0x60
#define R21C_H2C_COEX_CTRL		0x69

#endif	/* R21C_REG_H */

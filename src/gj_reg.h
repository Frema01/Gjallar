/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * RTL8822B registers. Addresses and bits are hardware facts documented by the
 * rtw88 driver, Copyright(c) 2018-2019 Realtek Corporation.
 */
#ifndef GJ_REG_H
#define GJ_REG_H

#include <linux/bits.h>

#define REG_SYS_PW_CTRL_1		0x0005
#define   SYS_PW_CTRL_1_OFF_BY_MAC	BIT(1)
#define REG_SYS_FUNC_EN			0x0002
#define   SYS_FUNC_BB_RESETS		GENMASK(1, 0)
#define REG_SYS_FUNC_EN_1		0x0003
#define   SYS_FUNC_1_CPU		BIT(2)
#define   SYS_FUNC_1_BLOCKS		0xdc	/* the CPU and its clocks */
#define REG_SYS_CLK_1			0x0009
#define   SYS_CLK_1_CPU			BIT(6)
#define REG_RSV_CTRL			0x001c
#define REG_RSV_CTRL_1			0x001d
#define   RSV_CTRL_1_CPU_IO		BIT(0)
#define REG_RF_CTRL			0x001f
#define   RF_CTRL_ENABLE		GENMASK(2, 0)
#define REG_EFUSE_CTRL			0x0030
#define   EFUSE_CTRL_DATA		GENMASK(7, 0)
#define   EFUSE_CTRL_ADDR		GENMASK(17, 8)
#define   EFUSE_CTRL_READY		BIT(31)
#define REG_LDO_EFUSE_CTRL		0x0034
#define   LDO_EFUSE_BANK		GENMASK(9, 8)
#define   LDO_EFUSE_PROGRAM_POWER	BIT(31)
#define REG_GPIO_MUXCFG			0x0040
#define   GPIO_MUX_RFE_4_5		BIT(2)
#define   GPIO_MUX_FLASH		BIT(19)
#define REG_LED_CFG			0x004c
#define   LED_CFG_PA_LNA_PINS		(BIT(25) | BIT(26))
#define REG_PAD_CTRL1			0x0064
#define   PAD_CTRL1_PA_LNA_WLAN		(BIT(28) | BIT(29))
#define REG_FW_CTRL			0x0080
#define   FW_CTRL_DOWNLOAD		BIT(0)
#define   FW_CTRL_IMEM_OK		(BIT(3) | BIT(4))
#define   FW_CTRL_DMEM_OK		(BIT(5) | BIT(6))
#define   FW_CTRL_KEEP			GENMASK(13, 11)
#define   FW_CTRL_CPU_CLK		GENMASK(13, 12)
#define   FW_CTRL_LOADED		BIT(14)
#define   FW_CTRL_BOOT_FROM_FLASH	BIT(20)
#define   FW_CTRL_RUNNING		0xc078
#define REG_WL_ACTIVE			0x00aa
#define REG_PAD_CTRL2			0x00c4
#define   PAD_CTRL2_USB_MODE		GENMASK(19, 18)
#define   PAD_CTRL2_USB_MODE_3		2
#define   PAD_CTRL2_USB_RESUME		BIT(16)
#define   PAD_CTRL2_USB_SWITCH		BIT(17)
#define   PAD_CTRL2_USB_TRANSITION	BIT(20)
#define REG_WLRF1			0x00ec
#define   WLRF1_ENABLE			GENMASK(26, 24)
#define REG_SYS_CFG1			0x00f0
#define   SYS_CFG1_CUT			GENMASK(15, 12)
#define   SYS_CFG1_TWO_PATHS		BIT(27)
#define REG_POWER_STATE			0x00f5
#define   POWER_STATE_OFF		BIT(0)
#define REG_CHIP_ID			0x00fc
#define   CHIP_ID_8822B			0x0a
#define REG_USB_STATE			0x00ff
#define   USB_STATE_USB3		0x20
#define REG_CR				0x0100
#define   CR_RUNNING			0xff	/* all DMA and MAC blocks */
#define   CR_TX_DMA			(BIT(0) | BIT(2))
#define   CR_RX_DMA			BIT(3)
#define   CR_POWERED_OFF		0xea
#define REG_CR_1			0x0101
#define   CR_1_STORE_PAGE		BIT(0)
#define   CR_1_CIPHERS			BIT(1)
#define REG_CR_2			0x0102
#define   CR_2_PORT_STATE		GENMASK(1, 0)
#define   CR_2_PORT_CONNECTED		2
#define REG_TXDMA_PQ_MAP		0x010c
#define   PQ_MAP_RX_ARBITER		BIT(0)
#define   PQ_MAP_RX_AGGREGATE		BIT(2)
#define   PQ_MAP_VO			GENMASK(5, 4)
#define   PQ_MAP_VI			GENMASK(7, 6)
#define   PQ_MAP_BE			GENMASK(9, 8)
#define   PQ_MAP_BK			GENMASK(11, 10)
#define   PQ_MAP_MGMT			GENMASK(13, 12)
#define   PQ_MAP_HI			GENMASK(15, 14)
#define REG_TXDMA_PQ_MAP_1		0x010d
#define   PQ_MAP_1_HIGH			(3 << 6)
#define REG_FW_EVENT			0x01a0
#define   FW_EVENT_ASK_FEATURES		0xfd
#define   FW_EVENT_FEATURES		0x19
#define REG_FW_EVENT_FEATURES		0x01a8
#define   FEATURES_STREAMS		GENMASK(4, 3)
#define   FEATURES_ANTENNAS		GENMASK(7, 5)
#define REG_RXFF_BOUNDARY		0x011c
#define REG_MAILBOX_BUSY		0x01cc	/* one bit per mailbox */
#define REG_MAILBOX(n)			(0x01d0 + (n) * 4)
#define REG_MAILBOX_MORE(n)		(0x01f0 + (n) * 4)
#define REG_FIFOPAGE_CTRL_2		0x0204
#define   FIFOPAGE_STORED		BIT(15)	/* write 1 to clear */
#define REG_RESERVED_PAGE		0x0206
#define REG_AUTO_LLT			0x0208
#define   AUTO_LLT_START		BIT(0)
#define REG_TXDMA_OFFSET_CHECK		0x020c
#define REG_TXDMA_STATUS		0x0210
#define   TXDMA_PAGE_OVERFLOW		BIT(2)
#define REG_RQPN_CTRL_2			0x022c
#define   RQPN_LOAD			BIT(31)
#define REG_FIFOPAGE_INFO_1		0x0230	/* high priority queue */
#define   FIFOPAGE_RESERVED		GENMASK(15, 0)
#define   FIFOPAGE_AVAILABLE		GENMASK(31, 16)
#define REG_FIFOPAGE_INFO_2		0x0234	/* low */
#define REG_FIFOPAGE_INFO_3		0x0238	/* normal */
#define REG_FIFOPAGE_INFO_4		0x023c	/* extra */
#define REG_FIFOPAGE_INFO_5		0x0240	/* shared by all */
#define REG_H2C_HEAD			0x0244
#define REG_H2C_TAIL			0x0248
#define REG_H2C_READ_ADDR		0x024c
#define REG_H2C_INFO			0x0254
#define REG_RX_AGGREGATION		0x0280
#define REG_RX_WAITING			0x0284
#define   RX_WAITING_IDLE		BIT(17)	/* nothing is being moved */
#define   RX_WAITING_FRAMES		GENMASK(31, 24)
#define REG_RXDMA_MODE			0x0290
#define REG_FWHW_TXQ_CTRL_2		0x0422
#define REG_BCNQ_BOUNDARY		0x0424
#define REG_REPLY_RATES			0x0440
#define   REPLY_RATES_2G		0x15f	/* 1-11, 6, 12 and 24 Mbit/s */
#define   REPLY_RATES_5G		0x150	/* 6, 12 and 24 Mbit/s */
#define REG_CCK_CHECK			0x0454
#define REG_BCNQ1_BOUNDARY		0x0456
#define REG_SUBCHANNEL			0x0483
#define REG_USB_SYNC			0x04e0
#define REG_QUEUE_VO			0x0500
#define REG_QUEUE_VI			0x0504
#define REG_QUEUE_BE			0x0508
#define REG_QUEUE_BK			0x050c
#define   QUEUE_AIFS			GENMASK(7, 0)
#define   QUEUE_CW_MIN			GENMASK(11, 8)
#define   QUEUE_CW_MAX			GENMASK(15, 12)
#define   QUEUE_TXOP			GENMASK(26, 16)
#define REG_SLOT			0x051b
#define REG_BCN_CTRL			0x0550
#define   BCN_CTRL_FOLLOW		BIT(3)	/* keep time with the network */
#define   BCN_CTRL_ENABLE		BIT(3)
#define   BCN_CTRL_NO_TSF_UPDATE	BIT(4)
#define REG_RCR				0x0608
#define   RCR_OTHER_STATIONS		BIT(0)
#define   RCR_OWN_BEACONS		BIT(7)	/* only from the own network */
#define   RCR_FCS_ERRORS		BIT(8)
#define   RCR_ALWAYS			0xf410400e
#define REG_OWN_ADDRESS			0x0610
#define REG_BSSID			0x0618
#define REG_TRX_MODE			0x0668
#define   TRX_MODE_WIDTH		GENMASK(8, 7)
#define REG_KEY_COMMAND			0x0670
#define   KEY_COMMAND_RUN		BIT(31)
#define   KEY_COMMAND_WRITE		BIT(16)
#define REG_KEY_DATA			0x0674
#define REG_CIPHER_CONFIG		0x0680
#define   CIPHER_CONFIG_ON		0x00cf	/* both directions, group keys */
#define REG_RXFLTMAP1			0x06a2	/* one bit per control type */
#define   RXFLTMAP1_ALL			0xffff
#define   RXFLTMAP1_NO_ACK_CTS		0x0fff
#define REG_ASSOCIATION_ID		0x06a8
#define   ASSOCIATION_ID		GENMASK(10, 0)
#define REG_CPU_DMEM_CON		0x1080
#define   CPU_DMEM_PLATFORM		BIT(16)
#define   CPU_DMEM_DMA			BIT(8)
#define REG_CPU_DMEM_CON_2		0x1082
#define   CPU_DMEM_2_PLATFORM		BIT(0)
#define REG_USB_IO_TIMEOUT		0x10c3
#define   USB_IO_TIMEOUT_OFF		BIT(0)
#define REG_H2C_WRITTEN			0x10d0
#define REG_H2C_READ			0x10d4
#define   H2C_POINTER			GENMASK(17, 0)
#define REG_CR_EXT_3			0x1103
#define REG_DDMA_SRC			0x1200
#define REG_DDMA_DST			0x1204
#define REG_DDMA_CTRL			0x1208
#define   DDMA_BUSY			BIT(31)
#define   DDMA_CHECKSUM			BIT(29)
#define   DDMA_CHECKSUM_BAD		BIT(27)
#define   DDMA_CHECKSUM_RESET		BIT(25)
#define   DDMA_CHECKSUM_CONTINUE	BIT(24)
#define   DDMA_LEN			GENMASK(17, 0)
#define   DDMA_TX_BUFFER		0x18780000
#define REG_H2CQ_CSR			0x1330
#define   H2CQ_FULL			BIT(31)
#define REG_COEX_CTRL			0x1700
#define   COEX_READY			BIT(29)
#define   COEX_READ			0x800f0000
#define   COEX_WRITE			0xc00f0000
#define REG_COEX_WDATA			0x1704
#define REG_COEX_RDATA			0x1708
#define   COEX_ANTENNA_OWNER		0x38	/* index, not an address */
#define   COEX_WIFI_SLOTS		0xa0
#define   COEX_BT_SLOTS			0xa4
#define REG_USB3_PHY_ADDR		0xff0c
#define   USB3_PHY_WRITE		BIT(7)
#define REG_USB3_PHY_DATA_L		0xff0d
#define REG_USB3_PHY_DATA_H		0xff0e
#define REG_USB_FW_WAKE			0xfe58
#define   USB_FW_WAKE_TOGGLE		BIT(7)
#define REG_USB_DMA_AGG_TO		0xfe5b
#define   USB_DMA_WAIT			BIT(4)	/* our name, it has none */

#endif /* GJ_REG_H */

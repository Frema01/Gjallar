// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Start of the MAC: queues, buffers, timing and what to receive.
 *
 * The values are hardware facts documented by the rtw88 driver, Copyright(c)
 * 2018-2019 Realtek Corporation.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/slab.h>

#include "gj_reg.h"
#include "gj_rx.h"
#include "gjallar.h"

/* The transmit buffer, in pages of 128 bytes. The last part is reserved. */
#define PAGE_SHIFT_TX		7
#define TX_PAGES		2048
#define PAGES_FW_TX		4
#define PAGES_COMMANDS		8
#define PAGES_OTHER_RESERVED	40
#define FIRST_FW_TX		(TX_PAGES - PAGES_FW_TX)
#define FIRST_COMMAND		(FIRST_FW_TX - PAGES_COMMANDS)
#define FIRST_RESERVED		(FIRST_COMMAND - PAGES_OTHER_RESERVED)
#define PAGES_PER_QUEUE		64
#define PAGES_GAP		1

#define RX_BUFFER_END		(24 * 1024 - 256 - 1)
#define LLT_TIMEOUT_MS		100

/* A receive transfer ends when it has this much data or is this old. */
#define RX_AGGREGATE_SIZE	0x05	/* in units of 4 KB */
#define RX_AGGREGATE_TIME	0x20	/* in units of 32 us */

/* Priorities of the USB endpoints */
#define PRIO_LOW		1
#define PRIO_NORMAL		2
#define PRIO_HIGH		3

#define COMMAND_SIZE		32
#define COMMAND_GENERAL_INFO	0x0d
#define COMMAND_CALIBRATE	0x0e
#define COMMAND_RADIO_INFO	0x11
#define SENT_TIMEOUT_MS		100

static const struct gj_reg_step protocol_steps[] = {
	/* aggregation, protection and retries */
	GJ_MOD8(0x04bc, BIT(6), 0),
	GJ_W8(0x0455, 0x70),
	GJ_MOD8(0x045e, BIT(2), BIT(2)),
	GJ_W32(0x04c8, 0x202008ff),
	GJ_W16(0x04ce, 0x0801),
	GJ_W8(0x1448, 0x06),
	GJ_W8(0x144a, 0x06),
	GJ_W8(0x144c, 0x06),
	GJ_W8(0x144e, 0x06),
	/* slot time, spacing between frames and transmit opportunities */
	GJ_MOD8(0x05b4, BIT(4) | BIT(5) | BIT(6), 0),
	GJ_W16(0x0522, 0),
	GJ_W8(0x051b, 0x09),
	GJ_W8(0x0512, 0x19),
	GJ_W32(0x0514, 0x10100e0a),
	GJ_W16(0x0502, 0x0186),
	GJ_W16(0x0506, 0x03bc),
	GJ_W32(0x0544, 0x001b0005),
	GJ_W16(0x055e, 0x3030),
	/* start the clock that time stamps received frames */
	GJ_MOD8(REG_BCN_CTRL, BCN_CTRL_ENABLE, BCN_CTRL_ENABLE),
	GJ_W32(0x0540, 0x00006404),
	GJ_W8(0x0558, 0x04),
	GJ_W8(0x0559, 0x02),
	GJ_MOD8(0x0521, BIT(4), 0),
	/* let all management and data frames through, but nothing yet */
	GJ_W32(REG_RCR, 0),
	GJ_W16(0x06a0, 0xffff),
	GJ_W16(REG_RXFLTMAP1, RXFLTMAP1_NO_ACK_CTS),
	GJ_W16(0x06a4, 0xffff),
	GJ_W8(0x060c, 12288 / 512),	/* longest frame */
	GJ_W8(0x0606, 0x30),
	GJ_W8(0x0605, 0x30),
	GJ_W32(0x07d8, 0xb0810041),
	GJ_W8(0x07d4, 0x98),
	GJ_MOD8(0x0718, BIT(6), BIT(6)),
	/* attach signal information to received frames */
	GJ_W8(0x060f, GJ_RX_PHY_STATUS_SIZE / 8),
	GJ_MOD8(0x0115, 0x0f, 0x0f),
	GJ_MOD32(0x07d4, BIT(8) | BIT(9), 0),
	/* 80 MHz MAC clock, and how many ticks there are in 1 us */
	GJ_MOD32(0x0024, BIT(20) | BIT(21), 0),
	GJ_W8(0x055c, 80),
	GJ_W8(0x0638, 80),
};

static int start_queues(struct gj_dev *gj)
{
	u8 low = gj->bulk_out_count > 2 ? PRIO_LOW : PRIO_NORMAL;
	u16 map = FIELD_PREP(PQ_MAP_HI, PRIO_HIGH) |
		  FIELD_PREP(PQ_MAP_MGMT, PRIO_HIGH) |
		  FIELD_PREP(PQ_MAP_VO, PRIO_NORMAL) |
		  FIELD_PREP(PQ_MAP_VI, PRIO_NORMAL) |
		  FIELD_PREP(PQ_MAP_BE, low) |
		  FIELD_PREP(PQ_MAP_BK, low);
	u16 low_pages = gj->bulk_out_count > 2 ? PAGES_PER_QUEUE : 0;
	u16 shared = FIRST_RESERVED - 2 * PAGES_PER_QUEUE - low_pages -
		     PAGES_GAP;
	const struct gj_reg_step steps[] = {
		GJ_W16(REG_TXDMA_PQ_MAP, map),
		GJ_W8(REG_CR, 0),
		GJ_W8(REG_CR, CR_RUNNING),
		GJ_W32(REG_H2CQ_CSR, H2CQ_FULL),
		GJ_MOD8(REG_TXDMA_PQ_MAP, PQ_MAP_RX_ARBITER, PQ_MAP_RX_ARBITER),
		/* share the pages between the queues */
		GJ_W16(REG_FIFOPAGE_INFO_1, PAGES_PER_QUEUE),
		GJ_W16(REG_FIFOPAGE_INFO_2, low_pages),
		GJ_W16(REG_FIFOPAGE_INFO_3, PAGES_PER_QUEUE),
		GJ_W16(REG_FIFOPAGE_INFO_4, 0),
		GJ_W16(REG_FIFOPAGE_INFO_5, shared),
		GJ_MOD32(REG_RQPN_CTRL_2, RQPN_LOAD, RQPN_LOAD),
		GJ_W16(REG_FIFOPAGE_CTRL_2, FIRST_RESERVED),
		GJ_MOD8(REG_FWHW_TXQ_CTRL_2, BIT(4), BIT(4)),
		GJ_W16(REG_BCNQ_BOUNDARY, FIRST_RESERVED),
		GJ_W16(REG_RESERVED_PAGE, FIRST_RESERVED),
		GJ_W16(REG_BCNQ1_BOUNDARY, FIRST_RESERVED),
		GJ_W32(REG_RXFF_BOUNDARY, RX_BUFFER_END),
		/* up to three frames per USB transfer */
		GJ_MOD8(REG_AUTO_LLT, 0xf0, 0x30),
		GJ_W8(REG_AUTO_LLT + 3, 3),
		GJ_MOD8(REG_TXDMA_OFFSET_CHECK + 1, BIT(1), BIT(1)),
		GJ_MOD8(REG_AUTO_LLT, AUTO_LLT_START, AUTO_LLT_START),
	};
	int ret;

	ret = gj_run_steps(gj, steps, ARRAY_SIZE(steps));
	if (ret)
		return ret;
	ret = gj_poll8(gj, REG_AUTO_LLT, AUTO_LLT_START, 0, LLT_TIMEOUT_MS);
	if (ret)
		return ret;
	return gj_write8(gj, REG_CR + 3, 0);
}

static int start_command_queue(struct gj_dev *gj)
{
	static const struct gj_reg_step steps[] = {
		GJ_MOD32(REG_H2C_HEAD, H2C_POINTER,
			 FIRST_COMMAND << PAGE_SHIFT_TX),
		GJ_MOD32(REG_H2C_READ_ADDR, H2C_POINTER,
			 FIRST_COMMAND << PAGE_SHIFT_TX),
		GJ_MOD32(REG_H2C_TAIL, H2C_POINTER,
			 FIRST_FW_TX << PAGE_SHIFT_TX),
		GJ_MOD8(REG_H2C_INFO, 0x03, 0x01),
		GJ_MOD8(REG_H2C_INFO, BIT(2), BIT(2)),
		GJ_MOD8(REG_TXDMA_OFFSET_CHECK + 1, BIT(7), BIT(7)),
	};
	u32 written, read;
	int ret;

	ret = gj_run_steps(gj, steps, ARRAY_SIZE(steps));
	if (ret)
		return ret;
	ret = gj_read32(gj, REG_H2C_WRITTEN, &written);
	if (ret)
		return ret;
	ret = gj_read32(gj, REG_H2C_READ, &read);
	if (ret)
		return ret;
	if ((written ^ read) & H2C_POINTER) {
		dev_err(gj->dev, "the command queue is not empty\n");
		return -EIO;
	}
	return 0;
}

static int start_usb_dma(struct gj_dev *gj)
{
	u8 burst = gj->udev->speed >= USB_SPEED_SUPER ? 0 :
		   gj->udev->speed == USB_SPEED_HIGH ? 1 : 2;
	const struct gj_reg_step steps[] = {
		GJ_W8(REG_RXDMA_MODE, 0x0e | burst << 4),
		GJ_MOD16(REG_TXDMA_OFFSET_CHECK, BIT(9), BIT(9)),
		/* several received frames per USB transfer */
		GJ_MOD8(REG_TXDMA_PQ_MAP, PQ_MAP_RX_AGGREGATE,
			PQ_MAP_RX_AGGREGATE),
		GJ_MOD8(REG_RX_AGGREGATION + 3, BIT(7), 0),
		GJ_W16(REG_RX_AGGREGATION,
		       RX_AGGREGATE_TIME << 8 | RX_AGGREGATE_SIZE),
	};

	return gj_run_steps(gj, steps, ARRAY_SIZE(steps));
}

int gj_mac_start(struct gj_dev *gj)
{
	int ret;

	ret = start_queues(gj);
	if (ret)
		return ret;
	ret = start_command_queue(gj);
	if (ret)
		return ret;
	ret = gj_run_steps(gj, protocol_steps, ARRAY_SIZE(protocol_steps));
	if (ret)
		return ret;
	return start_usb_dma(gj);
}

static int send_command(struct gj_dev *gj, u8 id, u8 len, u32 info)
{
	u8 *buf, *cmd;
	int ret;

	buf = kzalloc(GJ_TX_DESC_SIZE + COMMAND_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	cmd = buf + GJ_TX_DESC_SIZE;
	gj_tx_describe_command(buf, COMMAND_SIZE);
	put_unaligned_le32((u32)id << 16 | 0xff01, cmd);
	put_unaligned_le32((u32)gj->h2c_seq++ << 16 | len, cmd + 4);
	put_unaligned_le32(info, cmd + 8);
	ret = gj_bulk_send(gj, buf, GJ_TX_DESC_SIZE + COMMAND_SIZE);
	kfree(buf);
	return ret;
}

/* Tell the firmware where its buffer is and which radio it controls. */
int gj_mac_send_info(struct gj_dev *gj)
{
	u8 antennas = gj->rf_paths == 2 ? 0x33 : 0x11;
	u8 rf_type = gj->rf_paths == 2 ? 2 : 0;
	int ret;

	gj->h2c_seq = 0;
	ret = send_command(gj, COMMAND_GENERAL_INFO, 12,
			   (FIRST_FW_TX - FIRST_RESERVED) << 16);
	if (ret)
		return ret;
	return send_command(gj, COMMAND_RADIO_INFO, 16,
			    antennas << 24 | gj->cut << 16 | rf_type << 8 |
			    gj->efuse.rfe_type);
}

int gj_mac_ask_calibration(struct gj_dev *gj)
{
	return send_command(gj, COMMAND_CALIBRATE, 9, 0);
}

int gj_mac_set_filter(struct gj_dev *gj, unsigned int flags)
{
	u32 rcr = RCR_ALWAYS;
	int ret;

	if (flags & FIF_OTHER_BSS)
		rcr |= RCR_OTHER_STATIONS;
	if (flags & FIF_FCSFAIL)
		rcr |= RCR_FCS_ERRORS;
	if (!(flags & FIF_BCN_PRBRESP_PROMISC))
		rcr |= RCR_OWN_BEACONS;

	ret = gj_write16(gj, REG_RXFLTMAP1, flags & FIF_CONTROL ?
			 RXFLTMAP1_ALL : RXFLTMAP1_NO_ACK_CTS);
	if (ret)
		return ret;
	return gj_write32(gj, REG_RCR, rcr);
}

int gj_mac_wait_sent(struct gj_dev *gj, unsigned long outs)
{
	static const u16 regs[] = {
		REG_FIFOPAGE_INFO_1, REG_FIFOPAGE_INFO_3, REG_FIFOPAGE_INFO_2,
	};
	unsigned long deadline = jiffies + msecs_to_jiffies(SENT_TIMEOUT_MS);
	unsigned int out;
	bool last;
	u32 val;
	int ret;

	/* The pages of a queue are free again when its frames are sent. */
	for_each_set_bit(out, &outs, ARRAY_SIZE(regs)) {
		for (;;) {
			last = time_after(jiffies, deadline);
			ret = gj_read32(gj, regs[out], &val);
			if (ret)
				return ret;
			if (FIELD_GET(FIFOPAGE_RESERVED, val) ==
			    FIELD_GET(FIFOPAGE_AVAILABLE, val))
				break;
			if (last)
				return -ETIMEDOUT;
			usleep_range(100, 300);
		}
	}
	return 0;
}

int gj_mac_rx_waiting(struct gj_dev *gj, u32 *frames)
{
	u32 val;
	int ret;

	ret = gj_read32(gj, REG_RX_WAITING, &val);
	if (!ret)
		*frames = val & RX_WAITING_IDLE ? 0 :
			  FIELD_GET(RX_WAITING_FRAMES, val);
	return ret;
}

int gj_mac_free_reception(struct gj_dev *gj)
{
	int ret;

	ret = gj_write8(gj, REG_CR, CR_RUNNING & ~CR_RX_DMA);
	/* Without this the watchdog finds a chip that has lost its state. */
	return gj_write8(gj, REG_CR, CR_RUNNING) ?: ret;
}

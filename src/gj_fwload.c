// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Firmware download.
 *
 * The firmware is sent in pieces of up to 4 KB. Each piece is first stored in
 * the transmit buffer of the chip, as if it were a beacon, and is then copied
 * by a DMA engine in the chip to the memory of its CPU. That engine also
 * checks the checksum of each section.
 *
 * The register sequences are hardware facts documented by the rtw88 driver,
 * Copyright(c) 2018-2019 Realtek Corporation.
 */
#include <linux/bitfield.h>
#include <linux/slab.h>

#include "gj_fw.h"
#include "gj_reg.h"
#include "gjallar.h"

#define PIECE_SIZE		4096
#define DMA_TIMEOUT_MS		100
#define PAGE_TIMEOUT_MS		100
#define COEX_TIMEOUT_MS		100
#define BOOT_TIMEOUT_MS		500

/* Registers that are changed during the download and put back after it. */
struct saved_regs {
	u8 pq_map;
	u8 cr;
	u16 page_info;
	u32 rqpn;
	u8 bcn_ctrl;
};

static int cpu_stop(struct gj_dev *gj)
{
	int ret;

	ret = gj_update8(gj, REG_SYS_FUNC_EN_1, SYS_FUNC_1_CPU, 0);
	if (ret)
		return ret;
	return gj_update8(gj, REG_RSV_CTRL_1, RSV_CTRL_1_CPU_IO, 0);
}

static int cpu_start(struct gj_dev *gj)
{
	int ret;

	ret = gj_update8(gj, REG_RSV_CTRL_1, RSV_CTRL_1_CPU_IO,
			 RSV_CTRL_1_CPU_IO);
	if (ret)
		return ret;
	return gj_update8(gj, REG_SYS_FUNC_EN_1, SYS_FUNC_1_CPU,
			  SYS_FUNC_1_CPU);
}

static int cpu_reset(struct gj_dev *gj)
{
	int ret;

	ret = gj_update8(gj, REG_CPU_DMEM_CON_2, CPU_DMEM_2_PLATFORM, 0);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_SYS_CLK_1, SYS_CLK_1_CPU, 0);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_CPU_DMEM_CON_2, CPU_DMEM_2_PLATFORM,
			 CPU_DMEM_2_PLATFORM);
	if (ret)
		return ret;
	return gj_update8(gj, REG_SYS_CLK_1, SYS_CLK_1_CPU, SYS_CLK_1_CPU);
}

/* The reset of the CPU also clears who owns the antennas. */
static int coex_read(struct gj_dev *gj, u32 *val)
{
	int ret;

	ret = gj_poll32(gj, REG_COEX_CTRL, COEX_READY, COEX_READY,
			COEX_TIMEOUT_MS);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_COEX_CTRL, COEX_READ | COEX_ANTENNA_OWNER);
	if (ret)
		return ret;
	return gj_read32(gj, REG_COEX_RDATA, val);
}

int gj_coex_write(struct gj_dev *gj, u8 index, u32 val)
{
	int ret;

	ret = gj_poll32(gj, REG_COEX_CTRL, COEX_READY, COEX_READY,
			COEX_TIMEOUT_MS);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_COEX_WDATA, val);
	if (ret)
		return ret;
	return gj_write32(gj, REG_COEX_CTRL, COEX_WRITE | index);
}

static u8 beacon_off(u8 bcn_ctrl)
{
	return (bcn_ctrl & ~BCN_CTRL_ENABLE) | BCN_CTRL_NO_TSF_UPDATE;
}

/* Send only from the high priority queue, and give it all the pages. */
static int save_and_setup(struct gj_dev *gj, struct saved_regs *s)
{
	int ret;

	ret = gj_read8(gj, REG_TXDMA_PQ_MAP_1, &s->pq_map);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_TXDMA_PQ_MAP_1, PQ_MAP_1_HIGH);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_CR, &s->cr);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_CR, CR_TX_DMA);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_H2CQ_CSR, H2CQ_FULL);
	if (ret)
		return ret;
	ret = gj_read16(gj, REG_FIFOPAGE_INFO_1, &s->page_info);
	if (ret)
		return ret;
	ret = gj_read32(gj, REG_RQPN_CTRL_2, &s->rqpn);
	if (ret)
		return ret;
	s->rqpn |= RQPN_LOAD;
	ret = gj_write16(gj, REG_FIFOPAGE_INFO_1, 0x200);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_RQPN_CTRL_2, s->rqpn);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_BCN_CTRL, &s->bcn_ctrl);
	if (ret)
		return ret;
	return gj_write8(gj, REG_BCN_CTRL, beacon_off(s->bcn_ctrl));
}

static int restore(struct gj_dev *gj, const struct saved_regs *s)
{
	int ret;

	ret = gj_write8(gj, REG_TXDMA_PQ_MAP_1, s->pq_map);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_CR, s->cr);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_H2CQ_CSR, H2CQ_FULL);
	if (ret)
		return ret;
	ret = gj_write16(gj, REG_FIFOPAGE_INFO_1, s->page_info);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_RQPN_CTRL_2, s->rqpn);
	if (ret)
		return ret;
	return gj_write8(gj, REG_BCN_CTRL, s->bcn_ctrl);
}

/* Store one piece at the start of the transmit buffer. buf is scratch space. */
static int store_piece(struct gj_dev *gj, u8 *buf, const u8 *data, u32 len)
{
	u32 padded = len;
	u8 cr1, bcn_ctrl;
	int ret;

	/*
	 * A transfer that ends on a USB packet boundary would need an empty
	 * packet to mark its end. One extra byte avoids that.
	 */
	if ((GJ_TX_DESC_SIZE + len) % 512 == 0)
		padded++;

	gj_tx_describe_page(buf, padded);
	memcpy(buf + GJ_TX_DESC_SIZE, data, len);
	buf[GJ_TX_DESC_SIZE + len] = 0;

	ret = gj_write16(gj, REG_FIFOPAGE_CTRL_2, FIFOPAGE_STORED);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_CR_1, &cr1);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_CR_1, cr1 | CR_1_STORE_PAGE);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_BCN_CTRL, &bcn_ctrl);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_BCN_CTRL, beacon_off(bcn_ctrl));
	if (ret)
		return ret;

	ret = gj_bulk_send(gj, buf, GJ_TX_DESC_SIZE + padded);
	if (ret)
		return ret;
	ret = gj_poll32(gj, REG_FIFOPAGE_CTRL_2, FIFOPAGE_STORED,
			FIFOPAGE_STORED, PAGE_TIMEOUT_MS);
	if (ret)
		return ret;

	ret = gj_write16(gj, REG_FIFOPAGE_CTRL_2, FIFOPAGE_STORED);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_BCN_CTRL, bcn_ctrl);
	if (ret)
		return ret;
	return gj_write8(gj, REG_CR_1, cr1);
}

/* Copy the stored piece to the memory of the CPU. */
static int copy_piece(struct gj_dev *gj, u32 dst, u32 len, bool first)
{
	u32 ctrl = DDMA_BUSY | DDMA_CHECKSUM | FIELD_PREP(DDMA_LEN, len);
	int ret;

	if (!first)
		ctrl |= DDMA_CHECKSUM_CONTINUE;

	ret = gj_poll32(gj, REG_DDMA_CTRL, DDMA_BUSY, 0, DMA_TIMEOUT_MS);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_DDMA_SRC, DDMA_TX_BUFFER + GJ_TX_DESC_SIZE);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_DDMA_DST, dst);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_DDMA_CTRL, ctrl);
	if (ret)
		return ret;
	return gj_poll32(gj, REG_DDMA_CTRL, DDMA_BUSY, 0, DMA_TIMEOUT_MS);
}

static int load_section(struct gj_dev *gj, u8 *buf,
			const struct gj_fw_section *s)
{
	u32 done, ctrl;
	u8 fw_ctrl;
	int ret;

	ret = gj_update32(gj, REG_DDMA_CTRL, DDMA_CHECKSUM_RESET,
			  DDMA_CHECKSUM_RESET);
	if (ret)
		return ret;

	for (done = 0; done < s->len; ) {
		u32 len = min_t(u32, s->len - done, PIECE_SIZE);

		ret = store_piece(gj, buf, s->data + done, len);
		if (ret)
			return ret;
		ret = copy_piece(gj, s->addr + done, len, done == 0);
		if (ret)
			return ret;
		done += len;
	}

	ret = gj_read8(gj, REG_FW_CTRL, &fw_ctrl);
	if (ret)
		return ret;
	ret = gj_read32(gj, REG_DDMA_CTRL, &ctrl);
	if (ret)
		return ret;
	if (ctrl & DDMA_CHECKSUM_BAD) {
		dev_err(gj->dev, "firmware checksum is wrong at 0x%06x\n",
			s->addr);
		return -EBADMSG;
	}

	fw_ctrl |= s->addr < GJ_FW_DMEM_BASE ? FW_CTRL_IMEM_OK :
					       FW_CTRL_DMEM_OK;
	return gj_write8(gj, REG_FW_CTRL, fw_ctrl);
}

static int load_sections(struct gj_dev *gj, const struct gj_fw_image *fw)
{
	u16 fw_ctrl;
	u8 *buf;
	int ret, i;

	ret = gj_read16(gj, REG_FW_CTRL, &fw_ctrl);
	if (ret)
		return ret;
	ret = gj_write16(gj, REG_FW_CTRL,
			 (fw_ctrl & FW_CTRL_KEEP) | FW_CTRL_DOWNLOAD);
	if (ret)
		return ret;

	buf = kmalloc(GJ_TX_DESC_SIZE + PIECE_SIZE + 1, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	for (i = 0; i < fw->count; i++) {
		ret = load_section(gj, buf, &fw->sections[i]);
		if (ret)
			break;
	}
	kfree(buf);
	return ret;
}

static int finish(struct gj_dev *gj)
{
	u16 fw_ctrl;
	int ret;

	ret = gj_write32(gj, REG_TXDMA_STATUS, TXDMA_PAGE_OVERFLOW);
	if (ret)
		return ret;
	ret = gj_read16(gj, REG_FW_CTRL, &fw_ctrl);
	if (ret)
		return ret;
	return gj_write16(gj, REG_FW_CTRL,
			  (fw_ctrl | FW_CTRL_LOADED) & ~FW_CTRL_DOWNLOAD);
}

/* Load the firmware and wait until it runs. The chip must be powered on. */
int gj_fw_load(struct gj_dev *gj)
{
	struct saved_regs saved;
	struct gj_fw_image fw;
	u32 antenna_owner;
	int ret;

	ret = gj_fw_parse(gj->fw->data, gj->fw->size, &fw);
	if (ret) {
		dev_err(gj->dev, "firmware file is damaged\n");
		return ret;
	}

	ret = coex_read(gj, &antenna_owner);
	if (ret)
		return ret;
	ret = cpu_stop(gj);
	if (ret)
		return ret;
	ret = save_and_setup(gj, &saved);
	if (ret)
		return ret;
	ret = cpu_reset(gj);
	if (ret)
		return ret;
	ret = load_sections(gj, &fw);
	if (ret)
		goto err_download;
	ret = restore(gj, &saved);
	if (ret)
		goto err_download;
	ret = finish(gj);
	if (ret)
		goto err_download;
	ret = cpu_start(gj);
	if (ret)
		goto err_download;
	ret = gj_coex_write(gj, COEX_ANTENNA_OWNER, antenna_owner);
	if (ret)
		goto err_download;
	ret = gj_poll32(gj, REG_FW_CTRL, 0xffff & ~FW_CTRL_CPU_CLK,
			FW_CTRL_RUNNING, BOOT_TIMEOUT_MS);
	if (ret)
		goto err_download;

	dev_info(gj->dev, "firmware %u.%u.%u is running\n", fw.version,
		 fw.subversion, fw.subindex);
	return 0;

err_download:
	/* Do not leave the chip waiting for the rest of the firmware. */
	if (!gj_update8(gj, REG_FW_CTRL, FW_CTRL_DOWNLOAD, 0))
		gj_update8(gj, REG_SYS_FUNC_EN_1, SYS_FUNC_1_CPU,
			   SYS_FUNC_1_CPU);
	return ret;
}

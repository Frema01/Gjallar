// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Power control, identification and USB mode of RTL8822B.
 *
 * The register sequences are hardware facts documented by the rtw88 driver,
 * Copyright(c) 2018-2019 Realtek Corporation.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/slab.h>

#include "gj_reg.h"
#include "gjallar.h"

#define POWER_TIMEOUT_MS	1000
#define EFUSE_TIMEOUT_MS	100
#define FEATURES_TIMEOUT_MS	200
#define CUT_C			2
#define CUT_D			3

enum power_op {
	PWR_SET,	/* change the bits in mask to val */
	PWR_SET_CUT_C,	/* same, but only on chip revision C */
	PWR_WAIT,	/* wait until the bits in mask equal val */
	PWR_SLEEP_1MS,
};

struct power_step {
	enum power_op op;
	u16 addr;
	u8 mask;
	u8 val;
};

static const struct power_step power_on_steps[] = {
	/* leave the disabled state */
	{ PWR_SET, 0x004a, BIT(0), 0 },
	{ PWR_SET, 0x0005, BIT(3) | BIT(4) | BIT(7), 0 },
	/* start the regulators and wait until they are stable */
	{ PWR_SET, 0x0012, BIT(1), 0 },
	{ PWR_SET, 0x0012, BIT(0), BIT(0) },
	{ PWR_SET, 0x0020, BIT(0), BIT(0) },
	{ PWR_SLEEP_1MS },
	{ PWR_SET, 0x0000, BIT(5), 0 },
	{ PWR_SET, 0x0005, BIT(2) | BIT(3) | BIT(4), 0 },
	{ PWR_WAIT, 0x0006, BIT(1), BIT(1) },
	{ PWR_SET, 0xff1a, 0xff, 0 },
	/* request the active state; the chip clears the bit when done */
	{ PWR_SET, 0x0006, BIT(0), BIT(0) },
	{ PWR_SET, 0x0005, BIT(7), 0 },
	{ PWR_SET, 0x0005, BIT(3) | BIT(4), 0 },
	{ PWR_SET, 0x10c3, BIT(0), BIT(0) },
	{ PWR_SET, 0x0005, BIT(0), BIT(0) },
	{ PWR_WAIT, 0x0005, BIT(0), 0 },
	{ PWR_SET, 0x0020, BIT(3), BIT(3) },
	{ PWR_SET_CUT_C, 0x10a8, 0xff, 0x00 },
	{ PWR_SET_CUT_C, 0x10a9, 0xff, 0xef },
	{ PWR_SET_CUT_C, 0x10aa, 0xff, 0x0c },
	{ PWR_SET, 0x0029, 0xff, 0xf9 },
	{ PWR_SET, 0x0024, BIT(2), 0 },
	{ PWR_SET, 0x00af, BIT(5), BIT(5) },
};

static const struct power_step power_off_steps[] = {
	{ PWR_SET, 0x0093, BIT(3), 0 },
	{ PWR_SET, 0x001f, 0xff, 0 },
	{ PWR_SET, 0x00ef, 0xff, 0 },
	{ PWR_SET, 0xff1a, 0xff, 0x30 },
	{ PWR_SET, 0x0049, BIT(1), 0 },
	{ PWR_SET, 0x0006, BIT(0), BIT(0) },
	{ PWR_SET, 0x0002, BIT(1), 0 },
	{ PWR_SET, 0x10c3, BIT(0), 0 },
	/* leave the active state; the chip clears the bit when done */
	{ PWR_SET, 0x0005, BIT(1), BIT(1) },
	{ PWR_WAIT, 0x0005, BIT(1), 0 },
	{ PWR_SET, 0x0020, BIT(3), 0 },
	{ PWR_SET, 0x0000, BIT(5), BIT(5) },
	/* enter the disabled state */
	{ PWR_SET, 0x0007, 0xff, 0x20 },
	{ PWR_SET, 0x0067, BIT(5), 0 },
	{ PWR_SET, 0x004a, BIT(0), 0 },
	{ PWR_SET, 0x0081, BIT(6) | BIT(7), 0 },
	{ PWR_SET, 0x0005, BIT(3) | BIT(4), BIT(3) },
	{ PWR_SET, 0x0090, BIT(1), 0 },
};

static int run_power_steps(struct gj_dev *gj, const struct power_step *steps,
			   size_t count)
{
	size_t i;
	int ret;

	for (i = 0; i < count; i++) {
		const struct power_step *s = &steps[i];

		switch (s->op) {
		case PWR_SET_CUT_C:
			if (gj->cut != CUT_C)
				continue;
			fallthrough;
		case PWR_SET:
			ret = gj_update8(gj, s->addr, s->mask, s->val);
			break;
		case PWR_WAIT:
			ret = gj_poll8(gj, s->addr, s->mask, s->val,
				       POWER_TIMEOUT_MS);
			break;
		case PWR_SLEEP_1MS:
			usleep_range(1000, 1500);
			ret = 0;
			break;
		}
		if (ret)
			return ret;
	}

	return 0;
}

/* Firmware left running by an earlier driver may sleep and must be woken. */
static int wake_firmware(struct gj_dev *gj)
{
	u16 fw;
	u8 val;
	int ret;

	ret = gj_read8(gj, REG_USB_FW_WAKE, &val);
	if (ret)
		return ret;
	ret = gj_read16(gj, REG_FW_CTRL, &fw);
	if (ret || fw != FW_CTRL_RUNNING)
		return ret;

	return gj_write8(gj, REG_USB_FW_WAKE, ~val & USB_FW_WAKE_TOGGLE);
}

static int is_powered(struct gj_dev *gj, bool *powered)
{
	u8 cr, state;
	int ret;

	ret = gj_read8(gj, REG_CR, &cr);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_POWER_STATE, &state);
	if (ret)
		return ret;

	*powered = cr != CR_POWERED_OFF && !(state & POWER_STATE_OFF);
	return 0;
}

/*
 * When the buffers of the chip are full, a USB transfer has to wait. In USB 3
 * mode, transfers to the other endpoints fail instead, and stop them, unless
 * this bit is set. Realtek's own driver sets it at the same point.
 */
static int let_transfers_wait(struct gj_dev *gj)
{
	u8 state;
	int ret;

	ret = gj_read8(gj, REG_USB_STATE, &state);
	if (ret || state != USB_STATE_USB3)
		return ret;
	return gj_update8(gj, REG_USB_DMA_AGG_TO, USB_DMA_WAIT, USB_DMA_WAIT);
}

/* Route the pins to the radio front end and hold the radio in reset. */
static int prepare_pins(struct gj_dev *gj)
{
	int ret;

	ret = gj_write8(gj, REG_RSV_CTRL, 0);
	if (ret)
		return ret;
	ret = let_transfers_wait(gj);
	if (ret)
		return ret;
	ret = gj_update32(gj, REG_PAD_CTRL1, PAD_CTRL1_PA_LNA_WLAN,
			  PAD_CTRL1_PA_LNA_WLAN);
	if (ret)
		return ret;
	ret = gj_update32(gj, REG_LED_CFG, LED_CFG_PA_LNA_PINS, 0);
	if (ret)
		return ret;
	ret = gj_update32(gj, REG_GPIO_MUXCFG, GPIO_MUX_RFE_4_5,
			  GPIO_MUX_RFE_4_5);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_SYS_FUNC_EN, SYS_FUNC_BB_RESETS, 0);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_RF_CTRL, RF_CTRL_ENABLE, 0);
	if (ret)
		return ret;
	return gj_update32(gj, REG_WLRF1, WLRF1_ENABLE, 0);
}

static int power_on(struct gj_dev *gj)
{
	bool powered;
	int ret;

	ret = prepare_pins(gj);
	if (ret)
		return ret;
	ret = wake_firmware(gj);
	if (ret)
		return ret;
	ret = is_powered(gj, &powered);
	if (ret)
		return ret;

	/* Never build on the state another driver left behind. */
	if (powered) {
		ret = gj_chip_stop(gj);
		if (ret)
			return ret;
		ret = prepare_pins(gj);
		if (ret)
			return ret;
	}

	ret = run_power_steps(gj, power_on_steps, ARRAY_SIZE(power_on_steps));
	if (ret)
		return ret;
	return gj_update8(gj, REG_POWER_STATE, POWER_STATE_OFF, 0);
}

static int read_efuse_byte(void *ctx, u16 addr, u8 *val)
{
	struct gj_dev *gj = ctx;
	int ret;

	ret = gj_update32(gj, REG_EFUSE_CTRL,
			  EFUSE_CTRL_READY | EFUSE_CTRL_ADDR | EFUSE_CTRL_DATA,
			  FIELD_PREP(EFUSE_CTRL_ADDR, addr));
	if (ret)
		return ret;
	ret = gj_poll32(gj, REG_EFUSE_CTRL, EFUSE_CTRL_READY, EFUSE_CTRL_READY,
			EFUSE_TIMEOUT_MS);
	if (ret)
		return ret;
	return gj_read8(gj, REG_EFUSE_CTRL, val);
}

static int read_efuse(struct gj_dev *gj)
{
	u8 *map;
	int ret;

	/* Select the Wi-Fi bank, and make sure it cannot be programmed. */
	ret = gj_update32(gj, REG_LDO_EFUSE_CTRL,
			  LDO_EFUSE_BANK | LDO_EFUSE_PROGRAM_POWER, 0);
	if (ret)
		return ret;

	map = kmalloc(GJ_EFUSE_LOGICAL_SIZE, GFP_KERNEL);
	if (!map)
		return -ENOMEM;

	ret = gj_efuse_unpack(read_efuse_byte, gj, map, GJ_EFUSE_LOGICAL_SIZE);
	if (!ret)
		ret = gj_efuse_parse(map, GJ_EFUSE_LOGICAL_SIZE, &gj->efuse);
	kfree(map);
	return ret;
}

/* Turn on the blocks that the firmware and its download depend on. */
static int prepare_cpu(struct gj_dev *gj)
{
	u32 fw_ctrl;
	int ret;

	ret = gj_update32(gj, REG_CPU_DMEM_CON,
			  CPU_DMEM_PLATFORM | CPU_DMEM_DMA,
			  CPU_DMEM_PLATFORM | CPU_DMEM_DMA);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_SYS_FUNC_EN_1, SYS_FUNC_1_BLOCKS,
			 SYS_FUNC_1_BLOCKS);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_CR_EXT_3, 0x0f, 0x0c);
	if (ret)
		return ret;

	ret = gj_read32(gj, REG_FW_CTRL, &fw_ctrl);
	if (ret)
		return ret;
	if (fw_ctrl & FW_CTRL_BOOT_FROM_FLASH) {
		ret = gj_write32(gj, REG_FW_CTRL,
				 fw_ctrl & ~FW_CTRL_BOOT_FROM_FLASH);
		if (ret)
			return ret;
		ret = gj_update32(gj, REG_GPIO_MUXCFG, GPIO_MUX_FLASH, 0);
		if (ret)
			return ret;
	}

	/* The firmware answers this when it starts. Once is enough. */
	if (gj->streams)
		return 0;
	return gj_write8(gj, REG_FW_EVENT, FW_EVENT_ASK_FEATURES);
}

/* The firmware knows if this variant of the chip has fewer streams. */
static int read_features(struct gj_dev *gj)
{
	u8 val, streams;
	int ret;

	ret = gj_poll8(gj, REG_FW_EVENT, 0xff, FW_EVENT_FEATURES,
		       FEATURES_TIMEOUT_MS);
	if (ret)
		return ret;
	ret = gj_read8(gj, REG_FW_EVENT_FEATURES, &val);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_FW_EVENT, 0);
	if (ret)
		return ret;

	if (FIELD_GET(FEATURES_ANTENNAS, val) == 1)
		gj->rf_paths = 1;
	streams = FIELD_GET(FEATURES_STREAMS, val);
	/* 0 means that the firmware does not know. */
	gj->streams = streams ? min(streams, gj->rf_paths) : gj->rf_paths;
	return 0;
}

int gj_chip_start(struct gj_dev *gj)
{
	int ret;

	ret = power_on(gj);
	if (!ret)
		ret = prepare_cpu(gj);
	if (ret) {
		dev_err(gj->dev, "power on failed: %d\n", ret);
		return ret;
	}

	ret = gj_fw_load(gj);
	if (ret)
		dev_err(gj->dev, "loading firmware failed: %d\n", ret);
	return ret;
}

int gj_chip_stop(struct gj_dev *gj)
{
	int ret;

	ret = wake_firmware(gj);
	if (ret)
		return ret;
	return run_power_steps(gj, power_off_steps,
			       ARRAY_SIZE(power_off_steps));
}

/* A chip that was reset or lost its power does not have these blocks on. */
int gj_chip_is_alive(struct gj_dev *gj, bool *alive)
{
	u8 cr;
	int ret;

	ret = gj_read8(gj, REG_CR, &cr);
	if (!ret)
		*alive = cr == CR_RUNNING;
	return ret;
}

static int start_and_read(struct gj_dev *gj)
{
	int ret;

	ret = gj_chip_start(gj);
	if (ret)
		return ret;

	ret = read_efuse(gj);
	if (ret) {
		dev_err(gj->dev, "reading factory data failed: %d\n", ret);
		return ret;
	}

	ret = read_features(gj);
	if (ret) {
		dev_err(gj->dev, "no answer from the firmware: %d\n", ret);
		return ret;
	}

	gj->rfe = gj_8822b_rfe_tables(gj->efuse.rfe_type);
	gj->front_end = gj_phy_front_end(gj->efuse.rfe_type);
	if (!gj->rfe || !gj->front_end) {
		dev_err(gj->dev, "unsupported RFE type %u\n",
			gj->efuse.rfe_type);
		return -ENODEV;
	}
	gj_power_init(&gj->power, &gj->efuse, gj->rfe);
	return 0;
}

/* Later revisions need another setting for the USB 3 signal. */
static int tune_usb3(struct gj_dev *gj)
{
	static const struct gj_reg_step steps[] = {
		GJ_W8(REG_USB3_PHY_DATA_L, 0x41),
		GJ_W8(REG_USB3_PHY_DATA_H, 0xa8),
		GJ_W8(REG_USB3_PHY_ADDR, 0x01 | USB3_PHY_WRITE),
	};

	if (gj->cut != CUT_D)
		return 0;
	return gj_run_steps(gj, steps, ARRAY_SIZE(steps));
}

/*
 * The adapter always starts as a USB 2 device. When asked, it disconnects and
 * comes back as a USB 3 device. In a USB 2 port it comes back as USB 2, and it
 * remembers that it has tried.
 */
int gj_chip_switch_usb(struct gj_dev *gj)
{
	u32 pad;
	u8 state;
	int ret;

	if (!gj->efuse.can_switch_usb)
		return 0;
	ret = gj_read8(gj, REG_USB_STATE, &state);
	if (ret || state == USB_STATE_USB3)
		return ret;
	ret = gj_read32(gj, REG_PAD_CTRL2, &pad);
	if (ret)
		return ret;
	if (!(pad & (PAD_CTRL2_USB_MODE | PAD_CTRL2_USB_TRANSITION)) ||
	    FIELD_GET(PAD_CTRL2_USB_MODE, pad) == PAD_CTRL2_USB_MODE_3)
		return 0;

	ret = gj_update8(gj, REG_USB_IO_TIMEOUT, USB_IO_TIMEOUT_OFF, 0);
	if (ret)
		return ret;
	pad &= ~PAD_CTRL2_USB_MODE;
	pad |= FIELD_PREP(PAD_CTRL2_USB_MODE, PAD_CTRL2_USB_MODE_3) |
	       PAD_CTRL2_USB_RESUME;
	ret = gj_write32(gj, REG_PAD_CTRL2, pad);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_PAD_CTRL2 + 1, 4);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_SYS_PW_CTRL_1, SYS_PW_CTRL_1_OFF_BY_MAC,
			 SYS_PW_CTRL_1_OFF_BY_MAC);
	if (ret)
		return ret;
	usleep_range(1000, 1100);
	ret = gj_read32(gj, REG_PAD_CTRL2, &pad);
	if (ret)
		return ret;
	/* The adapter may leave before it has confirmed this. */
	ret = gj_write32(gj, REG_PAD_CTRL2, pad | PAD_CTRL2_USB_SWITCH);
	if (ret)
		dev_dbg(gj->dev, "no answer to the change of USB mode: %d\n",
			ret);
	return 1;
}

int gj_chip_identify(struct gj_dev *gj)
{
	int ret, off_ret;
	u32 cfg;
	u8 id;

	/* Nothing is written until the chip is known to be the right one. */
	ret = gj_read8(gj, REG_CHIP_ID, &id);
	if (ret)
		return dev_err_probe(gj->dev, ret, "no answer from the chip\n");
	if (id != CHIP_ID_8822B)
		return dev_err_probe(gj->dev, -ENODEV,
				     "unsupported chip, id 0x%02x\n", id);

	ret = gj_read32(gj, REG_SYS_CFG1, &cfg);
	if (ret)
		return dev_err_probe(gj->dev, ret, "no answer from the chip\n");
	gj->cut = FIELD_GET(SYS_CFG1_CUT, cfg);
	gj->rf_paths = cfg & SYS_CFG1_TWO_PATHS ? 2 : 1;

	ret = request_firmware(&gj->fw, GJ_FW_NAME, gj->dev);
	if (ret)
		return dev_err_probe(gj->dev, ret,
				     "firmware file %s failed to load\n",
				     GJ_FW_NAME);

	ret = tune_usb3(gj);
	if (ret)
		return dev_err_probe(gj->dev, ret, "no answer from the chip\n");
	ret = start_and_read(gj);
	off_ret = gj_chip_stop(gj);
	if (ret)
		return ret;
	if (off_ret) {
		dev_err(gj->dev, "power off failed: %d\n", off_ret);
		return off_ret;
	}

	if (!is_valid_ether_addr(gj->efuse.mac)) {
		eth_random_addr(gj->efuse.mac);
		dev_warn(gj->dev, "no valid address stored, using a random one\n");
	}

	dev_info(gj->dev,
		 "RTL8822B cut %c, %u antennas, %u streams, RFE type %u, %pM\n",
		 'A' + gj->cut, gj->rf_paths, gj->streams, gj->efuse.rfe_type,
		 gj->efuse.mac);
	return 0;
}

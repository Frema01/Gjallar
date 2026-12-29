// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Baseband and radio: start, channel and transmit power.
 *
 * A channel change touches about 40 registers, and most of them keep their
 * value. Each access costs a USB transfer, so the driver remembers what the
 * registers contain (the shadow) and only writes what changes. The registers
 * handled this way are changed by the driver alone.
 *
 * Register addresses, values and their order are hardware facts documented by
 * the rtw88 driver, Copyright(c) 2018-2019 Realtek Corporation.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>

#include "gj_reg.h"
#include "gjallar.h"

#define RF_WRITE_REG(path)	((path) ? 0x0e90 : 0x0c90)
#define RF_READ_REG(path, addr)	(((path) ? 0x2c00 : 0x2800) + (addr) * 4)
#define RF_DATA			GENMASK(19, 0)
#define RF_ADDR			GENMASK(27, 20)

#define RF_CHANNEL		0x18
#define   RF_CHANNEL_NUMBER	GENMASK(7, 0)
#define   RF_CHANNEL_5G		(BIT(16) | BIT(8))
#define   RF_CHANNEL_BAND	(BIT(16) | BIT(9) | BIT(8))
#define   RF_CHANNEL_WIDTH	GENMASK(11, 10)
#define   RF_CHANNEL_FROM_80	BIT(17)
#define   RF_CHANNEL_OVER_144	BIT(18)
#define   RF_CHANNEL_RANGE	(BIT(17) | BIT(18))
#define RF_CALIBRATION		0x08
#define   RF_CALIBRATION_DONE	0xabcde	/* written by the firmware */
#define RF_TABLE_ADDR		0x33
#define RF_TABLE_DATA1		0x3e
#define RF_TABLE_DATA0		0x3f
#define RF_THERMOMETER		0x42
#define   RF_THERMOMETER_START	GENMASK(17, 16)
#define   RF_THERMOMETER_VAL	GENMASK(15, 10)
#define RF_CRYSTAL		0xb8
#define   RF_CRYSTAL_RESTART	BIT(19)
#define RF_BAND_TUNING		0xbe
#define   RF_BAND_TUNING_VAL	GENMASK(17, 15)
#define RF_TABLE_DEBUG		0xdf
#define   RF_TABLE_DEBUG_CH144	BIT(18)
#define RF_TABLE_WRITE		0xef
#define   RF_TABLE_WRITE_ON	0x80000

#define BB_GAIN(path)		((path) ? 0x0e50 : 0x0c50)
#define   BB_GAIN_VAL		GENMASK(6, 0)
#define BB_RX_PATHS		0x0808
#define   BB_RX_PATHS_ON	GENMASK(7, 0)
#define   BB_CCK_ON		BIT(28)
#define BB_ENERGY_LEVELS	0x08a4
#define BB_POWER(path)		((path) ? 0x1d80 : 0x1d00)
#define BB_AMPLIFIER(path)	((path) ? 0x0e94 : 0x0c94)
#define   BB_AMPLIFIER_EXTRA	GENMASK(29, 25)
#define BB_SCALE(path)		((path) ? 0x0e1c : 0x0c1c)
#define   BB_SCALE_VAL		GENMASK(31, 21)
#define BB_ALARMS_OFDM		0x0f48
#define BB_ALARMS_CCK		0x0a5c
#define BB_CALIBRATION_RESULT	0x1bf0
#define   BB_CALIBRATION_FAILED	GENMASK(7, 0)

#define CALIBRATION_TIMEOUT_MS	2000

/* How sure the receiver must be before it reports a busy channel. */
struct detection {
	u32 reg_82c, reg_830, reg_838;
};

struct gj_front_end {
	struct detection detect_2g[2];	/* with one and two antennas */
	struct detection detect_5g[2];
	bool amplifier_5g;		/* external amplifiers for 5 GHz */
	/* Which signals control the switches on the board. */
	u32 pins_2g, pins_5g;
	u16 tx_rx_switch_5g;		/* 0 is the same as for 2.4 GHz */
};

static const struct gj_front_end front_end_mixed = {
	.detect_2g = {
		{ 0x75c97010, 0x79a0eaaa, 0x87765541 },
		{ 0x75c97010, 0x79a0eaac, 0x87746341 },
	},
	.detect_5g = {
		{ 0x75b86010, 0x79a0eaa8, 0x87766451 },
		{ 0x75b76010, 0x79a0eaaa, 0x87766431 },
	},
	.amplifier_5g = true,
	.pins_2g = 0x705770,
	.pins_5g = 0x177517,
};

static const struct gj_front_end front_end_internal = {
	.detect_2g = {
		{ 0x75da8010, 0x79a0eaaa, 0x87765541 },
		{ 0x75da8010, 0x97a0eaac, 0x86666341 },
	},
	.detect_5g = {
		{ 0x75da8010, 0x79a0eaaa, 0x87765561 },
		{ 0x75da8010, 0x79a0eaaa, 0x86666361 },
	},
	.pins_2g = 0x745774,
	.pins_5g = 0x477547,
	.tx_rx_switch_5g = 0xa5a5,
};

const struct gj_front_end *gj_phy_front_end(u8 rfe_type)
{
	switch (rfe_type) {
	case 2:
		return &front_end_mixed;
	case 3:
	case 5:
		return &front_end_internal;
	default:
		return NULL;
	}
}

/* --- registers with a shadow --- */

static int bb_read(struct gj_dev *gj, u16 addr, u32 *val)
{
	unsigned int i = addr / 4;
	int ret;

	if (!test_bit(i, gj->shadow_valid)) {
		ret = gj_read32(gj, addr, &gj->shadow[i]);
		if (ret)
			return ret;
		__set_bit(i, gj->shadow_valid);
	}
	*val = gj->shadow[i];
	return 0;
}

/* Write even if the value is the same, for registers that trigger something. */
static int bb_force(struct gj_dev *gj, u16 addr, u32 val)
{
	unsigned int i = addr / 4;
	int ret;

	ret = gj_write32(gj, addr, val);
	if (ret) {
		__clear_bit(i, gj->shadow_valid);
		return ret;
	}
	gj->shadow[i] = val;
	__set_bit(i, gj->shadow_valid);
	return 0;
}

static int bb_write(struct gj_dev *gj, u16 addr, u32 val)
{
	if (test_bit(addr / 4, gj->shadow_valid) && gj->shadow[addr / 4] == val)
		return 0;
	return bb_force(gj, addr, val);
}

static int bb_update(struct gj_dev *gj, u16 addr, u32 mask, u32 val)
{
	u32 old;
	int ret;

	ret = bb_read(gj, addr, &old);
	if (ret)
		return ret;
	return bb_write(gj, addr, (old & ~mask) | (val & mask));
}

/* The two antennas have the same registers, 0x200 apart. */
static int bb_update_both(struct gj_dev *gj, u16 addr, u32 mask, u32 val)
{
	int ret;

	ret = bb_update(gj, addr, mask, val);
	if (ret)
		return ret;
	return bb_update(gj, addr + 0x200, mask, val);
}

struct bb_step {
	u16 addr;
	u32 mask;
	u32 val;
};

static int bb_run(struct gj_dev *gj, const struct bb_step *steps, size_t count)
{
	size_t i;
	int ret;

	for (i = 0; i < count; i++) {
		ret = bb_update(gj, steps[i].addr, steps[i].mask, steps[i].val);
		if (ret)
			return ret;
	}
	return 0;
}

static int rf_write(struct gj_dev *gj, u8 path, u8 addr, u32 val)
{
	unsigned int bit = path * 256 + addr;
	int ret;

	ret = gj_write32(gj, RF_WRITE_REG(path),
			 FIELD_PREP(RF_ADDR, addr) | FIELD_PREP(RF_DATA, val));
	if (ret) {
		__clear_bit(bit, gj->rf_shadow_valid);
		return ret;
	}
	udelay(13);	/* the serial line to the radio is slow */
	gj->rf_shadow[path][addr] = val;
	__set_bit(bit, gj->rf_shadow_valid);
	return 0;
}

static int rf_read(struct gj_dev *gj, u8 path, u8 addr, u32 *val)
{
	unsigned int bit = path * 256 + addr;
	int ret;

	if (!test_bit(bit, gj->rf_shadow_valid)) {
		ret = gj_read32(gj, RF_READ_REG(path, addr),
				&gj->rf_shadow[path][addr]);
		if (ret)
			return ret;
		gj->rf_shadow[path][addr] &= RF_DATA;
		__set_bit(bit, gj->rf_shadow_valid);
	}
	*val = gj->rf_shadow[path][addr];
	return 0;
}

static int rf_update(struct gj_dev *gj, u8 path, u8 addr, u32 mask, u32 val)
{
	u32 old;
	int ret;

	ret = rf_read(gj, path, addr, &old);
	if (ret)
		return ret;
	val = (old & ~mask) | (val & mask);
	return val == old ? 0 : rf_write(gj, path, addr, val);
}

/* The next access to each register reads it from the chip. */
static void forget_shadow(struct gj_dev *gj)
{
	bitmap_zero(gj->shadow_valid, GJ_SHADOW_WORDS);
	bitmap_zero(gj->rf_shadow_valid, 2 * 256);
}

/* --- start --- */

/* Some addresses in the tables are pauses. */
static bool table_pause(u32 addr, bool is_radio)
{
	if (is_radio) {
		switch (addr) {
		case 0xffe:
			msleep(50);
			return true;
		case 0xfe:
			usleep_range(100, 110);
			return true;
		}
		return false;
	}

	switch (addr) {
	case 0xfe:
		msleep(50);
		return true;
	case 0xfd:
		usleep_range(5000, 5500);
		return true;
	case 0xfc:
		usleep_range(1000, 1100);
		return true;
	case 0xfb:
		usleep_range(50, 60);
		return true;
	case 0xfa:
		udelay(5);
		return true;
	case 0xf9:
		udelay(1);
		return true;
	}
	return false;
}

static int load_table(struct gj_dev *gj, const struct gj_table *table)
{
	bool is_radio = table == &gj_8822b_rf_a || table == &gj_8822b_rf_b;
	const struct gj_table_entry *e;
	struct gj_table_iter it;
	int ret;

	gj_table_start(&it, table, gj->cut, gj->efuse.rfe_type);
	while ((e = gj_table_next(&it))) {
		if (table == &gj_8822b_mac)
			ret = gj_write8(gj, e->addr, e->data);
		else if (table_pause(e->addr, is_radio))
			ret = 0;
		else if (is_radio)
			ret = rf_write(gj, table == &gj_8822b_rf_b, e->addr,
				       e->data);
		else
			ret = gj_write32(gj, e->addr, e->data);
		if (ret)
			return ret;
	}
	return 0;
}

static int load_tables(struct gj_dev *gj)
{
	const struct gj_table *tables[] = {
		&gj_8822b_mac, &gj_8822b_bb, &gj_8822b_agc,
		&gj_8822b_rf_a, &gj_8822b_rf_b,
	};
	unsigned int i, count = ARRAY_SIZE(tables);
	int ret;

	if (gj->rf_paths < 2)
		count--;
	for (i = 0; i < count; i++) {
		ret = load_table(gj, tables[i]);
		if (ret)
			return ret;
	}
	return 0;
}

static int enable_antennas(struct gj_dev *gj)
{
	bool two = gj->rf_paths == 2;
	u32 paths = two ? 0x33 : 0x11;
	const struct bb_step steps[] = {
		{ 0x0c08, 0xffff, 0x3231 },
		{ 0x0e08, 0xffff, two ? 0x3231 : 0x1111 },
		/* transmit */
		{ 0x093c, GENMASK(19, 18), GENMASK(19, 18) },
		{ 0x080c, GENMASK(30, 28), BIT(30) | BIT(28) },
		{ 0x093c, GENMASK(31, 20), BIT(20) },
		{ 0x0a04, GENMASK(31, 28), BIT(31) },
		{ 0x0940, GENMASK(15, 4), two ? 0x430 : 0x010 },
		{ 0x080c, GENMASK(7, 0), paths },
		/* receive */
		{ 0x0a2c, BIT(22) | BIT(18), 0 },
		{ 0x0a04, GENMASK(27, 24), 0 },
		{ BB_RX_PATHS, BB_RX_PATHS_ON, paths },
		{ 0x1904, BIT(16), two ? BIT(16) : 0 },
		{ 0x0800, BIT(28), two ? BIT(28) : 0 },
		{ 0x0850, BIT(23), two ? BIT(23) : 0 },
	};

	return bb_run(gj, steps, ARRAY_SIZE(steps));
}

/* Program the operating mode of radio A, and check that the radio answers. */
static int set_radio_mode(struct gj_dev *gj)
{
	const struct {
		u8 addr;
		u32 val;
	} steps[] = {
		{ RF_TABLE_WRITE, RF_TABLE_WRITE_ON },
		{ RF_TABLE_ADDR, 1 },
		{ RF_TABLE_DATA1, 0x00034 },
		{ RF_TABLE_DATA0, 0x4080c },
		{ RF_TABLE_WRITE, 0 },
	};
	unsigned int i;
	u32 val;
	int ret;

	for (i = 0; i < 100; i++) {
		ret = rf_write(gj, 0, RF_TABLE_WRITE, RF_TABLE_WRITE_ON);
		if (ret)
			return ret;
		ret = rf_write(gj, 0, RF_TABLE_ADDR, 1);
		if (ret)
			return ret;
		ret = gj_read32(gj, RF_READ_REG(0, RF_TABLE_ADDR), &val);
		if (ret)
			return ret;
		if ((val & RF_DATA) == 1)
			break;
	}
	if (i == 100) {
		dev_err(gj->dev, "no answer from the radio\n");
		return -EIO;
	}

	for (i = 0; i < ARRAY_SIZE(steps); i++) {
		ret = rf_write(gj, 0, steps[i].addr, steps[i].val);
		if (ret)
			return ret;
	}
	return 0;
}

/* The adapter has no Bluetooth, so Wi-Fi may always use the antennas. */
static int take_antennas(struct gj_dev *gj)
{
	static const struct gj_reg_step steps[] = {
		GJ_W16(REG_WL_ACTIVE, 0x8003),
		GJ_W8(0x0974, 0xff),
		GJ_MOD8(0x1991, GENMASK(1, 0), 0),
		GJ_MOD8(0x0cbe, BIT(3), 0),
		/* every time slot belongs to Wi-Fi */
		GJ_W32(0x06c0, 0x55555555),
		GJ_W32(0x06c4, 0x55555555),
		GJ_W32(0x06c8, 0xf0ffffff),
		/* no debug signals on the pins */
		GJ_MOD8(0x0066, BIT(4), 0),
		GJ_MOD8(0x0067, BIT(0), 0),
		GJ_MOD8(0x0042, BIT(3), 0),
		GJ_MOD8(0x0065, BIT(7), 0),
		GJ_MOD8(0x0073, BIT(3), 0),
		/* arbiter between Wi-Fi and Bluetooth */
		GJ_MOD8(0x0790, GENMASK(5, 0), 0x05),
		GJ_W8(0x0778, 0x01),
		GJ_MOD32(REG_GPIO_MUXCFG, BIT(5) | BIT(9), BIT(5) | BIT(9)),
		GJ_MOD8(0x04c6, BIT(4) | BIT(5), BIT(4)),
		GJ_MOD16(0x0762, BIT(12), BIT(12)),
		/* responses and beacons have high priority */
		GJ_MOD8(0x06cc, BIT(3) | BIT(4), BIT(3) | BIT(4)),
		GJ_MOD8(0x06cf, BIT(3), BIT(3)),
		/* the baseband controls the antenna switch */
		GJ_MOD8(0x0073, BIT(2), BIT(2)),
		GJ_MOD8(0x004e, BIT(7), 0),
		GJ_MOD8(0x004f, BIT(0), BIT(0)),
		GJ_W8(0x0cb4, 0x77),
	};
	int ret;

	ret = gj_run_steps(gj, steps, ARRAY_SIZE(steps));
	if (ret)
		return ret;
	ret = gj_coex_write(gj, COEX_WIFI_SLOTS, 0xffff);
	if (ret)
		return ret;
	ret = gj_coex_write(gj, COEX_BT_SLOTS, 0xffff);
	if (ret)
		return ret;
	return gj_coex_write(gj, COEX_ANTENNA_OWNER, 0x7700);
}

int gj_phy_start(struct gj_dev *gj)
{
	static const struct gj_reg_step power_up[] = {
		GJ_MOD8(REG_SYS_FUNC_EN, SYS_FUNC_BB_RESETS,
			SYS_FUNC_BB_RESETS),
		GJ_MOD8(REG_RF_CTRL, RF_CTRL_ENABLE, RF_CTRL_ENABLE),
		GJ_MOD32(REG_WLRF1, WLRF1_ENABLE, WLRF1_ENABLE),
		GJ_MOD32(BB_RX_PATHS, BIT(28) | BIT(29), 0),
	};
	const u8 cap = gj->efuse.crystal_cap & 0x3f;
	const struct gj_reg_step after_tables[] = {
		/* fine tuning of the crystal, measured at the factory */
		GJ_MOD32(0x0024, GENMASK(30, 25), (u32)cap << 25),
		GJ_MOD32(0x0028, GENMASK(6, 1), (u32)cap << 1),
		GJ_MOD32(BB_RX_PATHS, BIT(28) | BIT(29), BIT(28) | BIT(29)),
	};
	static const struct gj_reg_step finish[] = {
		/* pins of the radio front end */
		GJ_MOD32(REG_PAD_CTRL1, PAD_CTRL1_PA_LNA_WLAN,
			 PAD_CTRL1_PA_LNA_WLAN),
		GJ_MOD32(REG_LED_CFG, LED_CFG_PA_LNA_PINS, 0),
		GJ_MOD32(REG_GPIO_MUXCFG, GPIO_MUX_RFE_4_5, GPIO_MUX_RFE_4_5),
		GJ_MOD32(0x1990, 0xc3f, 0xc30),
		GJ_MOD32(0x0974, 0xc3f, 0xc3f),
		/* do not send while other equipment is heard */
		GJ_MOD32(0x0520, BIT(15), 0),
		GJ_MOD32(0x0524, BIT(11), BIT(11)),
		GJ_MOD32(0x0944, GENMASK(29, 28), BIT(28)),
		GJ_MOD32(0x08a0, GENMASK(1, 0), 0),
		GJ_MOD32(0x08dc, BIT(5), BIT(5)),
		/* beamforming, not used but set to defined values */
		GJ_MOD32(0x14c0, GENMASK(7, 0), 0),
		GJ_W8(0x167c, 0x70),
		GJ_W16(0x1680, 0),
		GJ_MOD32(0x042c, BIT(30), BIT(30)),
		GJ_W8(0x045f, 0x10),
		GJ_MOD32(0x06dc, BIT(24) | BIT(29), 0),
		GJ_W32(0x1c94, 0xafffafff),
	};
	u32 val;
	int ret;

	ret = gj_run_steps(gj, power_up, ARRAY_SIZE(power_up));
	if (ret)
		return ret;
	ret = load_tables(gj);
	if (ret)
		return ret;
	ret = gj_run_steps(gj, after_tables, ARRAY_SIZE(after_tables));
	if (ret)
		return ret;
	forget_shadow(gj);
	ret = enable_antennas(gj);
	if (ret)
		return ret;
	ret = set_radio_mode(gj);
	if (ret)
		return ret;
	ret = gj_run_steps(gj, finish, ARRAY_SIZE(finish));
	if (ret)
		return ret;
	ret = take_antennas(gj);
	if (ret)
		return ret;

	forget_shadow(gj);
	ret = bb_read(gj, 0x0840, &gj->table_840);
	if (ret)
		return ret;
	ret = bb_read(gj, 0x08c8, &gj->table_8c8);
	if (ret)
		return ret;
	ret = bb_read(gj, BB_SCALE(0), &val);
	if (ret)
		return ret;
	gj->scale_normal = gj_heat_find_scale(FIELD_GET(BB_SCALE_VAL, val));
	ret = bb_read(gj, BB_GAIN(0), &val);
	if (ret)
		return ret;
	gj_gain_start(&gj->gain, val & BB_GAIN_VAL);
	gj_heat_start(&gj->heat, gj->efuse.thermal);
	memset(&gj->calibrated, 0, sizeof(gj->calibrated));
	return 0;
}

/* --- channel --- */

static u32 band_tuning(u8 channel)
{
	static const u8 low[] = {
		7, 6, 6, 5, 0, 0, 7, 0, 6, 5, 0, 0, 7, 6, 6,
	};
	static const u8 middle[] = {
		6, 5, 0, 0, 7, 6, 6, 0, 0, 0, 7, 6, 6, 5, 0, 0, 7, 6, 6, 5, 0,
		0, 7,
	};
	static const u8 high[] = {
		5, 5, 0, 7, 7, 6, 5, 0, 0, 7, 7, 6, 5, 5, 0,
	};

	if (channel >= 36 && channel <= 64)
		return low[(channel - 36) / 2];
	if (channel >= 100 && channel <= 144)
		return middle[(channel - 100) / 2];
	if (channel >= 149 && channel <= 177)
		return high[(channel - 149) / 2];
	return 0;
}

static u32 gain_table(u8 channel)
{
	if (channel <= 14)
		return 0;
	if (channel < 100)
		return 1;
	return channel <= 144 ? 2 : 3;
}

static u32 clock_tracking(u8 channel)
{
	if (channel <= 14)
		return 0x96a;
	if (channel <= 48)
		return 0x494;
	if (channel <= 64)
		return 0x453;
	return channel <= 116 ? 0x452 : 0x412;
}

static int set_baseband(struct gj_dev *gj, const struct gj_chan *chan)
{
	static const u32 clock_bits[] = {
		[GJ_BW_20] = 0, [GJ_BW_40] = 1, [GJ_BW_80] = 2,
	};
	bool wide = chan->bw == GJ_BW_80;
	u8 ch = chan->center;
	const struct bb_step steps[] = {
		/* 802.11b exists on 2.4 GHz only */
		{ BB_RX_PATHS, BB_CCK_ON, chan->is_5g ? 0 : BB_CCK_ON },
		{ 0x0a80, BIT(18), chan->is_5g ? BIT(18) : 0 },
		{ REG_CCK_CHECK, BIT(7), chan->is_5g ? BIT(7) : 0 },
		{ 0x0814, GENMASK(15, 10), (chan->is_5g ? 34 : 15) << 10 },
		{ 0x0958, GENMASK(4, 0), gain_table(ch) },
		{ 0x0860, GENMASK(28, 17), clock_tracking(ch) << 17 },
		{ 0x0cbc, GENMASK(9, 8), chan->is_5g ? BIT(8) : BIT(9) },
		/* width, and where the primary channel is */
		{ 0x08ac, 0x03f03fff, chan->sub << 2 | clock_bits[chan->bw] },
		{ 0x08c4, BIT(30), BIT(30) },
		{ 0x0a00, BIT(4), chan->bw == GJ_BW_40 &&
				  chan->sub == GJ_SUB_UPPER ? BIT(4) : 0 },
	};
	int ret;

	ret = bb_run(gj, steps, ARRAY_SIZE(steps));
	if (ret)
		return ret;

	/* 802.11b on channel 14 needs a narrower spectrum. */
	if (!chan->is_5g) {
		ret = bb_write(gj, 0x0a24, ch == 14 ? 0x00006577 : 0x384f6577);
		if (ret)
			return ret;
		ret = bb_update(gj, 0x0a28, 0xffff, ch == 14 ? 0 : 0x1525);
		if (ret)
			return ret;
	}

	if (gj->efuse.rfe_type == 5)
		return 0;
	/* 80 MHz needs other values than those from the tables. */
	ret = bb_update(gj, 0x0840, GENMASK(15, 12),
			wide ? 6 << 12 : gj->table_840);
	if (ret)
		return ret;
	return bb_update(gj, 0x08c8, BIT(10), wide ? BIT(10) : gj->table_8c8);
}

static int set_mac_width(struct gj_dev *gj, const struct gj_chan *chan)
{
	bool upper = chan->sub == GJ_SUB_UPPER || chan->sub == GJ_SUB_UPMOST;
	u32 sub = chan->sub;
	int ret;

	/* For 80 MHz, also which half a 40 MHz frame must use: 9 or 10. */
	if (chan->bw == GJ_BW_80)
		sub |= (upper ? 9 : 10) << 4;
	ret = gj_write8(gj, REG_SUBCHANNEL, sub);
	if (ret)
		return ret;
	return bb_update(gj, REG_TRX_MODE, TRX_MODE_WIDTH,
			 FIELD_PREP(TRX_MODE_WIDTH, chan->bw));
}

static int set_radio(struct gj_dev *gj, const struct gj_chan *chan)
{
	static const u32 width_bits[] = {
		[GJ_BW_20] = 3, [GJ_BW_40] = 2, [GJ_BW_80] = 1,
	};
	u8 ch = chan->center, path;
	u32 val, crystal;
	int ret;

	ret = rf_read(gj, 0, RF_CHANNEL, &val);
	if (ret)
		return ret;
	val &= ~(RF_CHANNEL_NUMBER | RF_CHANNEL_BAND | RF_CHANNEL_WIDTH |
		 RF_CHANNEL_RANGE);
	val |= ch | FIELD_PREP(RF_CHANNEL_WIDTH, width_bits[chan->bw]);
	if (chan->is_5g)
		val |= RF_CHANNEL_5G;
	if (ch > 144)
		val |= RF_CHANNEL_OVER_144;
	else if (ch >= 80)
		val |= RF_CHANNEL_FROM_80;

	ret = rf_update(gj, 0, RF_BAND_TUNING, RF_BAND_TUNING_VAL,
			FIELD_PREP(RF_BAND_TUNING_VAL, band_tuning(ch)));
	if (ret)
		return ret;
	ret = rf_update(gj, 0, RF_TABLE_DEBUG, RF_TABLE_DEBUG_CH144,
			ch == 144 ? RF_TABLE_DEBUG_CH144 : 0);
	if (ret)
		return ret;
	/* This write is what makes the radio tune. */
	for (path = 0; path < gj->rf_paths; path++) {
		ret = rf_write(gj, path, RF_CHANNEL, val);
		if (ret)
			return ret;
	}

	ret = rf_read(gj, 0, RF_CRYSTAL, &crystal);
	if (ret)
		return ret;
	ret = rf_write(gj, 0, RF_CRYSTAL, crystal & ~RF_CRYSTAL_RESTART);
	if (ret)
		return ret;
	return rf_write(gj, 0, RF_CRYSTAL, crystal | RF_CRYSTAL_RESTART);
}

static int set_filters(struct gj_dev *gj, enum gj_bandwidth bw)
{
	static const struct {
		u8 reg_948, reg_94c, reg_c20;
	} vals[] = {
		[GJ_BW_20] = { 2, 2, 1 },
		[GJ_BW_40] = { 1, 0, 0 },
		[GJ_BW_80] = { 2, 1, 0 },
	};
	int ret;

	ret = bb_update(gj, 0x0948, GENMASK(29, 28), vals[bw].reg_948 << 28);
	if (ret)
		return ret;
	ret = bb_update(gj, 0x094c, GENMASK(29, 28), vals[bw].reg_94c << 28);
	if (ret)
		return ret;
	return bb_update_both(gj, 0x0c20, BIT(31), (u32)vals[bw].reg_c20 << 31);
}

/*
 * Make the receiver start over on the new channel. The gain must come last,
 * because a change of gain is what takes the radio into receive mode. In the
 * other order, about every third change to a 2.4 GHz channel left the radio
 * deaf until the next change.
 */
static int restart_receiver(struct gj_dev *gj)
{
	u32 val, gain;
	u8 path;
	int ret;

	ret = bb_read(gj, BB_RX_PATHS, &val);
	if (ret)
		return ret;
	ret = bb_force(gj, BB_RX_PATHS, val & ~BB_RX_PATHS_ON);
	if (ret)
		return ret;
	ret = bb_force(gj, BB_RX_PATHS, val);
	if (ret)
		return ret;

	for (path = 0; path < 2; path++) {
		ret = bb_read(gj, BB_GAIN(path), &val);
		if (ret)
			return ret;
		gain = val & BB_GAIN_VAL;
		ret = bb_force(gj, BB_GAIN(path), (val & ~BB_GAIN_VAL) |
			       ((gain - 2) & BB_GAIN_VAL));
		if (ret)
			return ret;
		ret = bb_force(gj, BB_GAIN(path), val);
		if (ret)
			return ret;
	}
	return 0;
}

static int set_detection(struct gj_dev *gj, const struct gj_chan *chan)
{
	const struct gj_front_end *fe = gj->front_end;
	bool two = gj->rf_paths == 2;
	struct detection d = chan->is_5g ? fe->detect_5g[two] :
					   fe->detect_2g[two];
	bool amplifier = chan->is_5g && fe->amplifier_5g;
	u8 ch = chan->center;
	int ret;

	if (!amplifier && two &&
	    ((gj->cut == 1 && chan->bw == GJ_BW_40) ||
	     (gj->efuse.rfe_type == 5 && chan->is_5g)))
		d.reg_830 = 0x79a0ea28;
	/* Channels 52-64 and 100-144 */
	if (chan->bw == GJ_BW_20 && ch >= 52 && ch <= 144)
		d.reg_838 = (d.reg_838 & ~0xf0) | 0x40;

	ret = bb_write(gj, 0x082c, d.reg_82c);
	if (ret)
		return ret;
	ret = bb_write(gj, 0x0830, d.reg_830);
	if (ret)
		return ret;
	ret = bb_write(gj, 0x0838, d.reg_838);
	if (ret)
		return ret;
	if (amplifier && gj->cut != 1)
		return bb_write(gj, 0x083c, 0x9194b2b9);
	return 0;
}

static int set_front_end(struct gj_dev *gj, const struct gj_chan *chan)
{
	const struct gj_front_end *fe = gj->front_end;
	u32 tx_rx_switch = gj->rf_paths == 2 ? 0xa501 : 0xa500;
	int ret;

	if (chan->is_5g && fe->tx_rx_switch_5g)
		tx_rx_switch = fe->tx_rx_switch_5g;

	ret = bb_update_both(gj, 0x0cb0, GENMASK(23, 0),
			     chan->is_5g ? fe->pins_5g : fe->pins_2g);
	if (ret)
		return ret;
	ret = bb_update_both(gj, 0x0cb4, GENMASK(15, 8),
			     (chan->is_5g ? 0x75 : 0x57) << 8);
	if (ret)
		return ret;
	ret = bb_update_both(gj, 0x0cbc, 0xc3f, 0);
	if (ret)
		return ret;
	return bb_update_both(gj, 0x0ca0, 0xffff, tx_rx_switch);
}

/*
 * The levels at which the channel counts as busy and as free again. Where the
 * rules demand it, the chip must yield to all equipment and not just Wi-Fi.
 */
static int set_energy_levels(struct gj_dev *gj)
{
	int busy, free;
	u32 gain;
	int ret;

	ret = bb_read(gj, BB_GAIN(0), &gain);
	if (ret)
		return ret;
	gain &= BB_GAIN_VAL;

	busy = max(gain + 8, 48);
	free = busy - 8;
	if (gj->region == GJ_REGION_ETSI && !gj->chan.is_5g) {
		busy = min(busy, 50);
		free = busy - 7;
	} else if (gj->region == GJ_REGION_ETSI) {
		busy = min(gain, 36);
		free = busy - 7;
	} else if (gj->region == GJ_REGION_MKK) {
		busy = min(gain, 60);
		free = busy - 7;
	}

	return bb_update(gj, BB_ENERGY_LEVELS, 0xffff,
			 (free & 0xff) << 8 | (busy & 0xff));
}

int gj_phy_correct_power(struct gj_dev *gj)
{
	u8 path, amplifier;
	u16 scale;
	int ret;

	for (path = 0; path < gj->rf_paths; path++) {
		gj_heat_divide(gj_heat_correction(&gj->heat, path,
						  gj->chan.is_5g),
			       gj->power_room[path], gj->scale_normal,
			       &amplifier, &scale);
		ret = bb_update(gj, BB_AMPLIFIER(path), BB_AMPLIFIER_EXTRA,
				FIELD_PREP(BB_AMPLIFIER_EXTRA, amplifier));
		if (ret)
			return ret;
		ret = bb_update(gj, BB_SCALE(path), BB_SCALE_VAL,
				FIELD_PREP(BB_SCALE_VAL, scale));
		if (ret)
			return ret;
	}
	return 0;
}

int gj_phy_set_power(struct gj_dev *gj)
{
	u8 index[GJ_POWER_RATES], path, highest;
	unsigned int rate;
	int ret;

	for (path = 0; path < gj->rf_paths; path++) {
		gj_power_compute(&gj->power, path, &gj->chan, gj->region,
				 gj->power_cap, index);
		highest = 0;
		for (rate = 0; rate < GJ_POWER_RATES; rate++)
			highest = max(highest, index[rate]);
		gj->power_room[path] = GJ_POWER_MAX - highest;
		/* 802.11b, a/g, n and ac with up to two streams */
		for (rate = gj->chan.is_5g ? 4 : 0; rate < GJ_POWER_RATES;
		     rate += 4) {
			if (rate == 0x1c)
				rate = 0x2c;
			ret = bb_write(gj, BB_POWER(path) + rate,
				       get_unaligned_le32(index + rate));
			if (ret)
				return ret;
		}
	}
	ret = gj_phy_correct_power(gj);
	if (ret)
		return ret;
	return set_energy_levels(gj);
}

int gj_phy_set_channel(struct gj_dev *gj, const struct gj_chan *chan)
{
	int ret;

	ret = set_baseband(gj, chan);
	if (ret)
		return ret;
	ret = set_mac_width(gj, chan);
	if (ret)
		return ret;
	ret = set_radio(gj, chan);
	if (ret)
		return ret;
	ret = set_filters(gj, chan->bw);
	if (ret)
		return ret;
	ret = restart_receiver(gj);
	if (ret)
		return ret;
	ret = set_detection(gj, chan);
	if (ret)
		return ret;
	ret = set_front_end(gj, chan);
	if (ret)
		return ret;

	gj->chan = *chan;
	return gj_phy_set_power(gj);
}

/* --- adjustment while running --- */

int gj_phy_set_gain(struct gj_dev *gj, u8 gain)
{
	int ret;

	ret = bb_update_both(gj, BB_GAIN(0), BB_GAIN_VAL, gain);
	if (ret)
		return ret;
	gj->stats.gain = gain;
	return set_energy_levels(gj);
}

int gj_phy_count_alarms(struct gj_dev *gj, u32 *alarms)
{
	/* Setting a bit one way and back starts the counters from 0. */
	static const struct {
		u16 addr;
		u32 bit;
		bool normal;
	} resets[] = {
		{ 0x09a4, BIT(17), false },
		{ 0x0a2c, BIT(15), true },
		{ 0x0b58, BIT(0), false },
	};
	unsigned int i;
	u16 count;
	u32 val;
	int ret;

	ret = gj_read16(gj, BB_ALARMS_OFDM, &count);
	if (ret)
		return ret;
	*alarms = count;
	if (!gj->chan.is_5g) {
		ret = gj_read16(gj, BB_ALARMS_CCK, &count);
		if (ret)
			return ret;
		*alarms += count;
	}

	for (i = 0; i < ARRAY_SIZE(resets); i++) {
		ret = bb_read(gj, resets[i].addr, &val);
		if (ret)
			return ret;
		val &= ~resets[i].bit;
		ret = bb_force(gj, resets[i].addr,
			       resets[i].normal ? val : val | resets[i].bit);
		if (ret)
			return ret;
		ret = bb_force(gj, resets[i].addr,
			       resets[i].normal ? val | resets[i].bit : val);
		if (ret)
			return ret;
	}
	return 0;
}

int gj_phy_ask_heat(struct gj_dev *gj)
{
	u32 val;
	int ret;

	/* The value changes by itself, so the shadow is of no use. */
	ret = gj_read32(gj, RF_READ_REG(0, RF_THERMOMETER), &val);
	if (ret)
		return ret;
	return rf_write(gj, 0, RF_THERMOMETER,
			(val & RF_DATA) | RF_THERMOMETER_START);
}

int gj_phy_read_heat(struct gj_dev *gj, u8 *reading)
{
	u32 val;
	int ret;

	ret = gj_read32(gj, RF_READ_REG(0, RF_THERMOMETER), &val);
	if (ret)
		return ret;
	*reading = FIELD_GET(RF_THERMOMETER_VAL, val);
	return 0;
}

bool gj_phy_is_calibrated(const struct gj_dev *gj)
{
	return gj_chan_equal(&gj->calibrated, &gj->chan);
}

int gj_phy_calibrate(struct gj_dev *gj)
{
	unsigned long deadline;
	ktime_t start = ktime_get();
	bool last;
	u32 val;
	int ret;

	/* Nothing else may be sent during the measurement. */
	ret = gj_data_pause(gj);
	if (ret && ret != -ETIMEDOUT)
		goto out;
	ret = gj_mac_ask_calibration(gj);
	if (ret)
		goto out;

	deadline = jiffies + msecs_to_jiffies(CALIBRATION_TIMEOUT_MS);
	for (;;) {
		last = time_after(jiffies, deadline);
		ret = gj_read32(gj, RF_READ_REG(0, RF_CALIBRATION), &val);
		if (ret)
			goto out;
		if ((val & RF_DATA) == RF_CALIBRATION_DONE)
			break;
		if (last) {
			ret = -ETIMEDOUT;
			break;
		}
		usleep_range(3000, 5000);
	}
	/* The firmware has changed registers behind the driver's back. */
	forget_shadow(gj);
	if (ret) {
		gj->stats.calibrations_failed++;
	} else {
		ret = rf_write(gj, 0, RF_CALIBRATION, 0);
		if (ret)
			goto out;
		ret = gj_read32(gj, BB_CALIBRATION_RESULT, &val);
		if (ret)
			goto out;
		if (val & BB_CALIBRATION_FAILED)
			gj->stats.calibrations_failed++;
	}
	/* Do not try again and again on a channel where it does not work. */
	gj->calibrated = gj->chan;
	gj->heat.calibrated = gj->heat.average ? gj_heat_now(&gj->heat) :
						 gj->heat.factory;
	gj->stats.calibrations++;
	gj->stats.calibration_us = ktime_us_delta(ktime_get(), start);
out:
	gj_data_release(gj);
	return ret;
}

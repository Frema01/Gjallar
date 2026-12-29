// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Temperature compensation for RTL8822B. The tables and limits are hardware
 * facts documented by the rtw88 driver, Copyright(c) 2018-2019 Realtek
 * Corporation.
 */
#include "gj_heat.h"

#define FRACTION_BITS		10
#define DRIFT_LIMIT		8
#define MAX_DIFFERENCE		29
#define SCALE_COUNT		37
#define SCALE_NORMAL		24	/* 0 dB, steps of 0.5 dB */
#define SCALE_HEADROOM		10
#define MAX_AMPLIFIER		15

/* Correction for each step of the thermometer away from the factory reading */
static const u8 cold_2g[] = {
	0, 1, 1, 1, 2, 2, 3, 3, 3, 4, 4, 5, 5, 5, 6,
	6, 7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 11, 11, 12,
};
static const u8 warm_2g[2][MAX_DIFFERENCE + 1] = {
	{ 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
	  8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15 },
	{ 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 6,
	  7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 12, 13, 13 },
};
static const u8 cold_5g[] = {
	0, 1, 2, 2, 3, 4, 5, 5, 6, 7, 8, 8, 9, 10, 11,
	11, 12, 13, 14, 14, 15, 16, 17, 17, 18, 19, 20, 20, 21, 22,
};
static const u8 warm_5g[] = {
	0, 1, 2, 2, 3, 4, 5, 5, 6, 7, 8, 9, 9, 10, 11,
	12, 13, 14, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 22, 23,
};

static const u16 scales[SCALE_COUNT] = {
	0x081, 0x088, 0x090, 0x099, 0x0a2, 0x0ac, 0x0b6, 0x0c0, 0x0cc, 0x0d8,
	0x0e5, 0x0f2, 0x101, 0x110, 0x120, 0x131, 0x143, 0x156, 0x16a, 0x180,
	0x197, 0x1af, 0x1c8, 0x1e3, 0x200, 0x21e, 0x23e, 0x261, 0x285, 0x2ab,
	0x2d3, 0x2fe, 0x32b, 0x35c, 0x38e, 0x3c4, 0x3fe,
};

void gj_heat_start(struct gj_heat *h, u8 factory)
{
	h->factory = factory;
	h->calibrated = factory;
	h->average = 0;
}

void gj_heat_add(struct gj_heat *h, u8 reading)
{
	u32 val = (u32)reading << FRACTION_BITS;

	h->average = h->average ? (h->average * 3 + val) / 4 : val;
}

u8 gj_heat_now(const struct gj_heat *h)
{
	return h->average >> FRACTION_BITS;
}

bool gj_heat_has_drifted(const struct gj_heat *h)
{
	int diff = (int)gj_heat_now(h) - h->calibrated;

	return h->factory != GJ_HEAT_NOT_CALIBRATED && h->average &&
	       (diff >= DRIFT_LIMIT || diff <= -DRIFT_LIMIT);
}

int gj_heat_correction(const struct gj_heat *h, unsigned int path, bool is_5g)
{
	int diff = (int)gj_heat_now(h) - h->factory;

	if (h->factory == GJ_HEAT_NOT_CALIBRATED || !h->average)
		return 0;
	if (diff > 0) {
		if (diff > MAX_DIFFERENCE)
			diff = MAX_DIFFERENCE;
		return is_5g ? warm_5g[diff] : warm_2g[path & 1][diff];
	}
	diff = -diff;
	if (diff > MAX_DIFFERENCE)
		diff = MAX_DIFFERENCE;
	return -(is_5g ? cold_5g[diff] : cold_2g[diff]);
}

void gj_heat_divide(int correction, unsigned int room, unsigned int normal,
		    u8 *amplifier, u16 *scale)
{
	int place = normal, extra, max = MAX_AMPLIFIER;

	if (room < MAX_AMPLIFIER)
		max = room;
	*amplifier = 0;
	if (correction > 0) {
		*amplifier = correction > max ? max : correction;
		extra = correction - *amplifier;
		place += extra > SCALE_HEADROOM ? SCALE_HEADROOM : extra;
	} else {
		place += correction;
	}
	if (place < 0)
		place = 0;
	if (place > SCALE_COUNT - 1)
		place = SCALE_COUNT - 1;
	*scale = scales[place];
}

unsigned int gj_heat_find_scale(u16 scale)
{
	unsigned int i;

	for (i = 0; i < SCALE_COUNT; i++)
		if (scales[i] == scale)
			return i;
	return SCALE_NORMAL;
}

// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/* Gain, temperature and rates, with any readings and any access point. */
#include <stdlib.h>

#include "../../src/gj_gain.h"
#include "../../src/gj_heat.h"
#include "../../src/gj_ra.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void check_gain(const uint8_t *data, size_t size)
{
	struct gj_gain g;
	u8 gain;

	gj_gain_start(&g, data[0]);
	for (; size >= 3; data += 3, size -= 3) {
		gain = gj_gain_next(&g, data[0], data[1] << 8 | data[2]);
		if (gain != g.history[0])
			abort();
		/* The start value may be anything, but it must not stay. */
		if (!g.resting && (gain < GJ_GAIN_MIN || gain > 0x5a))
			abort();
	}
}

static void check_heat(const uint8_t *data, size_t size)
{
	struct gj_heat h;
	int correction;
	u8 amplifier;
	u16 scale;

	gj_heat_start(&h, data[0]);
	for (; size >= 3; data += 3, size -= 3) {
		gj_heat_add(&h, data[0] & 0x3f);
		if (gj_heat_has_drifted(&h))
			h.calibrated = gj_heat_now(&h);
		if (gj_heat_has_drifted(&h))
			abort();
		correction = gj_heat_correction(&h, data[1] & 1, data[1] & 2);
		if (correction < -22 || correction > 23)
			abort();
		gj_heat_divide(correction, data[2], data[1] >> 2, &amplifier,
			       &scale);
		if (amplifier > 15 || amplifier > data[2] || scale < 0x081 ||
		    scale > 0x3fe)
			abort();
		if (gj_heat_find_scale(scale) > 36)
			abort();
	}
}

static void check_rates(const uint8_t *data)
{
	struct gj_peer peer = {
		.is_5g = data[0] & 1,
		.legacy = (data[1] << 8 | data[2]) & 0xfff,
		.ht = data[3] << 8 | data[4],
		.vht = { data[5] % 11, data[6] % 11 },
		.bw = data[7] % 3,
		.short_gi = { data[0] & 2, data[0] & 4, data[0] & 8 },
		.ldpc = data[0] & 16,
		.stbc = data[0] & 32,
	};
	unsigned int level = gj_ra_level(data[8] % 7, data[9]);
	struct gj_rate_plan plan;
	u32 msg[2];

	if (level > 6)
		abort();
	gj_ra_plan(&peer, 1 + (data[0] >> 7), level, &plan);
	/* The firmware must have something to send with, and on 5 GHz not 802.11b. */
	if (!plan.rates || (peer.is_5g && plan.rates & 0xf))
		abort();
	if (plan.bw > peer.bw || plan.highest.nss > 2)
		abort();
	gj_ra_message(&plan, data[8], data[0] & 64, msg);
	if ((msg[0] & 0xff) != 0x40 || (msg[0] >> 8 & 0xff) != data[8])
		abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	if (size < 10)
		return 0;
	check_rates(data);
	check_gain(data + 1, size - 1);
	check_heat(data + 1, size - 1);
	return 0;
}

// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/* No factory data may give a transmit power the chip can not hold. */
#include <stdlib.h>

#include "../../src/gj_power.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static const u8 rfe[] = { 2, 3, 5 };
	static const int offsets[] = { 0, 10, -10, 30, -30 };
	u8 index[GJ_POWER_RATES];
	struct gj_efuse ef = { 0 };
	struct gj_power power;
	struct gj_chan chan;
	unsigned int i;

	if (size < 5 + sizeof(ef.power))
		return 0;
	memcpy(ef.power, data + 5, sizeof(ef.power));
	ef.rfe_type = rfe[data[0] % 3];
	gj_power_init(&power, &ef, gj_8822b_rfe_tables(ef.rfe_type));
	if (data[1] < 1 || data[1] > 177 ||
	    gj_chan_init(&chan, data[1], offsets[data[2] % 5], data[2] / 5 % 3))
		return 0;
	gj_power_compute(&power, data[3] & 1, &chan, data[3] / 2 % 4,
			 data[4] % 128, index);
	for (i = 0; i < sizeof(index); i++)
		if (index[i] > GJ_POWER_MAX)
			abort();
	return 0;
}

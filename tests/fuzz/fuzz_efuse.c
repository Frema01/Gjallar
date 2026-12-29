// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include <stdlib.h>

#include "../../src/gj_efuse.h"

struct input {
	const uint8_t *data;
	size_t size;
};

static int input_read(void *ctx, u16 addr, u8 *val)
{
	const struct input *in = ctx;

	if (addr >= GJ_EFUSE_PHYSICAL_SIZE)
		abort();
	*val = addr < in->size ? in->data[addr] : 0xff;
	return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct input in = { data, size };
	u8 *map = malloc(GJ_EFUSE_LOGICAL_SIZE);
	struct gj_efuse ef;

	if (!gj_efuse_unpack(input_read, &in, map, GJ_EFUSE_LOGICAL_SIZE))
		gj_efuse_parse(map, GJ_EFUSE_LOGICAL_SIZE, &ef);
	free(map);
	return 0;
}

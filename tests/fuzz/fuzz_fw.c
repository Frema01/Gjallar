// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include <stdlib.h>

#include "../../src/gj_fw.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct gj_fw_image fw;
	volatile u8 sink = 0;
	size_t total = 64;
	int i;

	if (gj_fw_parse(data, size, &fw))
		return 0;
	for (i = 0; i < fw.count; i++) {
		sink ^= fw.sections[i].data[0];
		sink ^= fw.sections[i].data[fw.sections[i].len - 1];
		total += fw.sections[i].len;
	}
	if (total != size)
		abort();
	return 0;
}

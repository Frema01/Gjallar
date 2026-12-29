// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include <stdlib.h>

#include "../../src/gj_rx.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct gj_rx_entry e;
	enum gj_rx_result res;
	volatile u8 sink = 0;
	u32 pos = 0;

	for (;;) {
		u32 before = pos;

		res = gj_rx_next(data, size, &pos, &e);
		if (res == GJ_RX_END)
			break;
		if (pos <= before || pos > size)
			abort();
		if (res == GJ_RX_CORRUPT)
			continue;
		if (e.data < data || !e.len || e.data + e.len > data + size)
			abort();
		sink ^= e.data[0] ^ e.data[e.len - 1];
	}
	return 0;
}

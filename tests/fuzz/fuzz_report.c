// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/* Messages from the firmware, and frames that a program wants to send. */
#include <stdlib.h>

#include "../../src/gj_tx.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	struct gj_tx_rate_event rate;
	struct gj_tx_report report;
	struct gj_tx_frame frame = { 0 };
	u8 desc[GJ_TX_DESC_SIZE];
	unsigned int sum = 0;
	int i;

	if (!gj_tx_parse_report(data, size, &report) && report.report_id > 255)
		abort();
	if (!gj_tx_parse_rate(data, size, &rate) &&
	    (rate.rate.nss < 1 || rate.rate.nss > 4 || rate.bw > GJ_BW_80))
		abort();

	if (size < 6)
		return 0;
	frame.rate.mod = data[0] % 5;
	frame.rate.index = data[1];
	frame.rate.nss = data[2] % 5;
	frame.bw = data[3] % 4;
	frame.short_gi = data[4] & 1;
	frame.ldpc = data[4] & 2;
	frame.stbc = data[4] & 4;
	frame.report = data[4] & 8;
	frame.retries = data[5];
	frame.data = data + 6;
	frame.len = size - 6;
	if (gj_tx_describe_exact(desc, &frame))
		return 0;
	for (i = 0; i < 32; i += 2)
		sum ^= desc[i] | desc[i + 1] << 8;
	if (sum || (desc[0] | desc[1] << 8) != (int)frame.len)
		abort();
	return 0;
}

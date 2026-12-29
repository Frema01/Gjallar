/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_RX_H
#define GJ_RX_H

#include "gj_portable.h"
#include "gj_rate.h"

#define GJ_RX_DESC_SIZE		24
#define GJ_RX_PHY_STATUS_SIZE	32
#define GJ_RX_FCS_SIZE		4
#define GJ_RX_MAX_FRAME		11454	/* longest VHT MPDU */
#define GJ_RX_CHAINS		2

enum gj_rx_result {
	GJ_RX_END,	/* no more entries in this buffer */
	GJ_RX_FRAME,	/* an 802.11 frame, FCS included */
	GJ_RX_FW_EVENT,	/* a message from the firmware */
	GJ_RX_SKIP,	/* entry has a valid size but invalid contents */
	GJ_RX_CORRUPT,	/* entry size is invalid, rest of buffer is dropped */
};

struct gj_rx_entry {
	const u8 *data;	/* points into the caller's buffer */
	u32 len;

	/* The fields below are valid for GJ_RX_FRAME only. */
	u32 tsf;	/* low 32 bits of the adapter clock, microseconds */
	struct gj_rate rate;
	enum gj_bandwidth bw;
	bool fcs_error;
	bool decrypted;
	u8 chains;	/* bit per antenna with a valid chain_dbm */
	s8 chain_dbm[GJ_RX_CHAINS];
	s8 signal_dbm;	/* strongest chain, valid if chains is not 0 */
	u8 channel;	/* that the radio was tuned to, 0 if not known */
	bool ldpc;
	bool stbc;
};

/*
 * Return the entry at *pos in an aggregated receive buffer and advance *pos.
 * Call until it returns GJ_RX_END. No byte outside buf[0..len) is read, and
 * *pos always advances unless GJ_RX_END is returned.
 */
enum gj_rx_result gj_rx_next(const u8 *buf, u32 len, u32 *pos,
			     struct gj_rx_entry *entry);

/* The clock of the adapter, extended to 64 bits. Start with all zeros. */
struct gj_rx_clock {
	u64 latest;
	bool valid;
};

/*
 * Return the full time of a frame from its low 32 bits, which wrap around
 * after 71 minutes. Frames may arrive up to a second out of order.
 */
u64 gj_rx_extend_time(struct gj_rx_clock *clock, u32 low);

#endif /* GJ_RX_H */

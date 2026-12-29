/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * Which rates the firmware may use towards a station.
 *
 * The firmware measures how well each rate works and picks the best one. The
 * driver tells it what the station can receive, and rules out the slowest
 * rates when the signal is strong.
 */
#ifndef GJ_RA_H
#define GJ_RA_H

#include "gj_portable.h"
#include "gj_rate.h"

/* Rate tables of the chip for frames with one fixed, low rate. */
#define GJ_RATE_TABLE_OFDM	7
#define GJ_RATE_TABLE_CCK	8

/* What a station has told that it can receive. */
struct gj_peer {
	bool is_5g;
	u16 legacy;		/* 802.11b in bits 0-3, 802.11a/g in 4-11 */
	u16 ht;			/* one bit per MCS, 0 without 802.11n */
	u8 vht[2];		/* number of MCS with 1 and 2 streams, 0-10 */
	enum gj_bandwidth bw;
	bool short_gi[3];	/* by bandwidth */
	bool ldpc;
	bool stbc;
};

struct gj_rate_plan {
	u8 table;		/* the order in which rates are tried */
	u32 rates;		/* bits as in struct gj_peer, then MCS */
	struct gj_rate highest;
	enum gj_bandwidth bw;
	bool vht;
	bool short_gi;
	bool ldpc;
	bool stbc;
};

/* streams is what this adapter has. level comes from gj_ra_level(). */
void gj_ra_plan(const struct gj_peer *peer, unsigned int streams,
		unsigned int level, struct gj_rate_plan *plan);

/*
 * The message to the firmware. first starts the search for the best rate from
 * the beginning.
 */
void gj_ra_message(const struct gj_rate_plan *plan, u8 station, bool first,
		   u32 msg[2]);

/*
 * How strong the signal is, from 0 (weak) to 6. The higher, the more of the
 * slowest rates are left out.
 * signal is in dBm + 100. old is the previous result, so that a signal near a
 * limit does not go back and forth.
 */
unsigned int gj_ra_level(unsigned int old, unsigned int signal);

#endif /* GJ_RA_H */

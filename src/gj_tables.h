/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * Radio tables: register values from the chip vendor for the MAC, the
 * baseband, the gain control and the two radios. Parts of a table apply only
 * to some chip revisions (cut) or radio front end types (RFE).
 */
#ifndef GJ_TABLES_H
#define GJ_TABLES_H

#include "gj_portable.h"

struct gj_table_entry {
	u32 addr;	/* or one of the conditions below */
	u32 data;
};

#define GJ_TABLE_OP		GENMASK(31, 28)
#define GJ_TABLE_CUT		GENMASK(11, 8)	/* 0 matches every cut */
#define GJ_TABLE_RFE		GENMASK(7, 0)
#define GJ_OP_WRITE		0x0
#define GJ_OP_IF		0x8
#define GJ_OP_ELIF		0x9
#define GJ_OP_ELSE		0xa
#define GJ_OP_ENDIF		0xb

#define GJ_TABLE_COND(op, cut, rfe) \
	{ (u32)(op) << 28 | (cut) << 8 | (rfe), 0 }
#define GJ_TABLE_IF(cut, rfe)	GJ_TABLE_COND(GJ_OP_IF, cut, rfe)
#define GJ_TABLE_ELIF(cut, rfe)	GJ_TABLE_COND(GJ_OP_ELIF, cut, rfe)
#define GJ_TABLE_ELSE		GJ_TABLE_COND(GJ_OP_ELSE, 0, 0)
#define GJ_TABLE_ENDIF		GJ_TABLE_COND(GJ_OP_ENDIF, 0, 0)

struct gj_table {
	const struct gj_table_entry *entries;
	u32 count;
};

#define GJ_TABLE(array) \
	{ .entries = (array), .count = sizeof(array) / sizeof((array)[0]) }

struct gj_table_iter {
	const struct gj_table_entry *pos, *end;
	u8 cut, rfe;
	bool active;	/* entries at pos apply to this adapter */
	bool taken;	/* a branch of the current group has matched */
};

void gj_table_start(struct gj_table_iter *it, const struct gj_table *table,
		    u8 cut, u8 rfe);
/* Return the next entry to write, or NULL at the end of the table. */
const struct gj_table_entry *gj_table_next(struct gj_table_iter *it);

/* Transmit power per rate, relative to the calibrated power. */
struct gj_power_by_rate {
	u8 band;	/* 0 is 2.4 GHz, 1 is 5 GHz */
	u8 path;
	u8 streams;	/* 0 is one stream, 1 is two */
	u16 addr;	/* selects a group of four rates */
	u32 data;	/* one value per rate, in BCD */
};

/* Highest allowed transmit power per channel. */
struct gj_power_limit {
	u8 region;	/* 0 is FCC, 1 is MKK, 2 is ETSI */
	u8 band;
	u8 bandwidth;
	u8 rate_section;
	u8 channel;
	s8 limit;	/* in units of 0.5 dBm */
};

struct gj_rfe_tables {
	const struct gj_power_by_rate *by_rate;
	const struct gj_power_limit *limits;
	u32 by_rate_count;
	u32 limit_count;
};

#define GJ_RFE_TABLES(pg, lmt) {				\
	.by_rate = (pg),					\
	.limits = (lmt),					\
	.by_rate_count = sizeof(pg) / sizeof((pg)[0]),		\
	.limit_count = sizeof(lmt) / sizeof((lmt)[0]),		\
}

extern const struct gj_table gj_8822b_mac;
extern const struct gj_table gj_8822b_agc;
extern const struct gj_table gj_8822b_bb;
extern const struct gj_table gj_8822b_rf_a;
extern const struct gj_table gj_8822b_rf_b;

/* Returns NULL for a radio front end the tables do not cover. */
const struct gj_rfe_tables *gj_8822b_rfe_tables(u8 rfe_type);

#endif /* GJ_TABLES_H */

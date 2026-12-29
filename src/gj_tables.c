// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include "gj_tables.h"

void gj_table_start(struct gj_table_iter *it, const struct gj_table *table,
		    u8 cut, u8 rfe)
{
	it->pos = table->entries;
	it->end = table->entries + table->count;
	/* The tables use 15 for cut A, because 0 means any cut. */
	it->cut = cut ? cut : 15;
	it->rfe = rfe;
	it->active = true;
	it->taken = false;
}

static bool matches(const struct gj_table_iter *it, u32 cond)
{
	u32 cut = FIELD_GET(GJ_TABLE_CUT, cond);

	return (!cut || cut == it->cut) &&
	       FIELD_GET(GJ_TABLE_RFE, cond) == it->rfe;
}

const struct gj_table_entry *gj_table_next(struct gj_table_iter *it)
{
	while (it->pos < it->end) {
		const struct gj_table_entry *e = it->pos++;

		switch (FIELD_GET(GJ_TABLE_OP, e->addr)) {
		case GJ_OP_WRITE:
			if (it->active)
				return e;
			break;
		case GJ_OP_IF:
		case GJ_OP_ELIF:
			it->active = !it->taken && matches(it, e->addr);
			it->taken |= it->active;
			break;
		case GJ_OP_ELSE:
			it->active = !it->taken;
			break;
		case GJ_OP_ENDIF:
			it->active = true;
			it->taken = false;
			break;
		}
	}

	return NULL;
}

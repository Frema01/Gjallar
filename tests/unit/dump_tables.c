// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/* Print the tables as the driver reads them, for tools/gen_tables.py check. */
#include <stdio.h>

#include "../../src/gj_tables.h"

int main(void)
{
	static const struct {
		const char *name;
		const struct gj_table *table;
	} tables[] = {
		{ "mac", &gj_8822b_mac }, { "agc", &gj_8822b_agc },
		{ "bb", &gj_8822b_bb }, { "rf_a", &gj_8822b_rf_a },
		{ "rf_b", &gj_8822b_rf_b },
	};
	int cut, rfe, t;
	u32 i;

	for (cut = 0; cut < 16; cut++)
		for (rfe = 0; rfe < 256; rfe++) {
			const struct gj_rfe_tables *p = gj_8822b_rfe_tables(rfe);

			if (!p)
				continue;
			printf("# %d %d\n", cut, rfe);
			for (t = 0; t < 5; t++) {
				const struct gj_table_entry *e;
				struct gj_table_iter it;

				gj_table_start(&it, tables[t].table, cut, rfe);
				while ((e = gj_table_next(&it)))
					printf("%s %x %x\n", tables[t].name,
					       e->addr, e->data);
			}
			if (cut)
				continue;
			for (i = 0; i < p->by_rate_count; i++)
				printf("pg %x %x %x %x %x\n",
				       p->by_rate[i].band, p->by_rate[i].path,
				       p->by_rate[i].streams,
				       p->by_rate[i].addr, p->by_rate[i].data);
			for (i = 0; i < p->limit_count; i++)
				printf("lmt %d %d %d %d %d %d\n",
				       p->limits[i].region, p->limits[i].band,
				       p->limits[i].bandwidth,
				       p->limits[i].rate_section,
				       p->limits[i].channel,
				       p->limits[i].limit);
		}
	return 0;
}

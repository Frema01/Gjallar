/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * Transmit power.
 *
 * The chip wants one number per rate and antenna, in steps of 0.5 dB. The
 * factory calibration says which number gives the nominal power of a group of
 * rates. The tables say how far each rate may deviate from that, and how much
 * is allowed in each region.
 */
#ifndef GJ_POWER_H
#define GJ_POWER_H

#include "gj_chan.h"
#include "gj_efuse.h"
#include "gj_tables.h"

#define GJ_POWER_PATHS		2
#define GJ_POWER_RATES		64	/* rate numbers of the chip */
#define GJ_POWER_MAX		63
#define GJ_POWER_NO_CAP		127

enum gj_region {
	GJ_REGION_FCC,
	GJ_REGION_MKK,
	GJ_REGION_ETSI,
	GJ_REGION_UNKNOWN,	/* use the strictest limit of all */
};

/* Factory calibration of one antenna. */
struct gj_power_cal {
	u8 cck[6];		/* per channel group, 2.4 GHz */
	u8 bw40_2g[5];
	u8 bw40_5g[14];
	/* Differences from the values above, by number of streams - 1. */
	s8 ofdm_2g, ofdm_5g;
	s8 bw20_2g[2], bw20_5g[2];
	s8 bw40_2g_2s, bw40_5g_2s;
	s8 bw80_5g[2];
};

struct gj_power {
	struct gj_power_cal cal[GJ_POWER_PATHS];
	/* Nominal power in units of 0.5 dBm, by band, path and rate. */
	s8 nominal[2][GJ_POWER_PATHS][GJ_POWER_RATES];
	const struct gj_rfe_tables *tables;
};

void gj_power_init(struct gj_power *power, const struct gj_efuse *efuse,
		   const struct gj_rfe_tables *tables);

/*
 * Compute the value for every rate on this channel. cap is an extra limit in
 * units of 0.5 dBm. Rates that do not exist get 0.
 */
void gj_power_compute(const struct gj_power *power, unsigned int path,
		      const struct gj_chan *chan, enum gj_region region,
		      s8 cap, u8 index[GJ_POWER_RATES]);

#endif /* GJ_POWER_H */

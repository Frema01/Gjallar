// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Transmit power for RTL8822B.
 *
 * The layout of the calibration data and the way the parts are combined are
 * hardware facts documented by the rtw88 driver, Copyright(c) 2018-2019
 * Realtek Corporation.
 */
#include "gj_power.h"

#define NO_LIMIT		GJ_POWER_MAX
/*
 * Used if the factory data has no calibration. It is on the low side on
 * purpose, because the real power is unknown then.
 */
#define UNCALIBRATED		0x20

/* Groups of rates that share a limit, as numbered in the limit table. */
enum section {
	SEC_CCK, SEC_OFDM, SEC_HT_1S, SEC_HT_2S, SEC_VHT_1S, SEC_VHT_2S,
	SEC_COUNT,
};

/* First rate number of each section, number of rates, and the rate whose
 * power the calibration refers to.
 */
static const struct {
	u8 first, count, reference;
} sections[SEC_COUNT] = {
	[SEC_CCK]	= { 0x00, 4, 0x03 },
	[SEC_OFDM]	= { 0x04, 8, 0x0b },
	[SEC_HT_1S]	= { 0x0c, 8, 0x13 },
	[SEC_HT_2S]	= { 0x14, 8, 0x1b },
	[SEC_VHT_1S]	= { 0x2c, 10, 0x33 },
	[SEC_VHT_2S]	= { 0x36, 10, 0x3d },
};

static u8 calibrated(u8 raw)
{
	return raw > GJ_POWER_MAX ? UNCALIBRATED : raw;
}

/* Two signed 4-bit numbers per byte. */
static s8 low_nibble(u8 raw)
{
	return (s8)((raw & 0xf) ^ 8) - 8;
}

static s8 high_nibble(u8 raw)
{
	return low_nibble(raw >> 4);
}

static void parse_cal(struct gj_power_cal *cal,
		      const u8 raw[GJ_EFUSE_POWER_SIZE])
{
	unsigned int i;

	for (i = 0; i < 6; i++)
		cal->cck[i] = calibrated(raw[i]);
	for (i = 0; i < 5; i++)
		cal->bw40_2g[i] = calibrated(raw[6 + i]);
	cal->ofdm_2g = low_nibble(raw[11]);
	cal->bw20_2g[0] = high_nibble(raw[11]);
	cal->bw20_2g[1] = low_nibble(raw[12]);
	cal->bw40_2g_2s = high_nibble(raw[12]);
	for (i = 0; i < 14; i++)
		cal->bw40_5g[i] = calibrated(raw[18 + i]);
	cal->ofdm_5g = low_nibble(raw[32]);
	cal->bw20_5g[0] = high_nibble(raw[32]);
	cal->bw20_5g[1] = low_nibble(raw[33]);
	cal->bw40_5g_2s = high_nibble(raw[33]);
	cal->bw80_5g[0] = high_nibble(raw[38]);
	cal->bw80_5g[1] = high_nibble(raw[39]);
}

void gj_power_init(struct gj_power *power, const struct gj_efuse *efuse,
		   const struct gj_rfe_tables *tables)
{
	unsigned int path, i, j;

	memset(power, 0, sizeof(*power));
	power->tables = tables;
	for (path = 0; path < GJ_POWER_PATHS; path++)
		parse_cal(&power->cal[path], efuse->power[path]);

	for (i = 0; i < tables->by_rate_count; i++) {
		const struct gj_power_by_rate *e = &tables->by_rate[i];
		/* Each address from 0x20 up covers the next four rates. */
		unsigned int group = ((e->addr & 0xff) - 0x20) / 4;
		unsigned int rate = group < 7 ? group * 4 :
						0x2c + (group - 7) * 4;

		if (e->band > 1 || e->path >= GJ_POWER_PATHS ||
		    rate + 4 > GJ_POWER_RATES)
			continue;
		for (j = 0; j < 4; j++) {
			u8 bcd = e->data >> (j * 8);

			power->nominal[e->band][e->path][rate + j] =
				(bcd >> 4) * 10 + (bcd & 0xf);
		}
	}
}

/* Channels in the same group share a calibration value. */
static unsigned int group_2g(u8 channel, bool cck)
{
	if (channel <= 2)
		return 0;
	if (channel <= 11)
		return channel / 3;
	if (channel == 14 && cck)
		return 5;
	return 4;
}

static unsigned int group_5g(u8 channel)
{
	static const u8 last[] = {
		42, 50, 58, 64, 106, 114, 122, 130, 138, 144, 155, 161, 171,
	};
	unsigned int i;

	for (i = 0; i < sizeof(last); i++)
		if (channel <= last[i])
			break;
	return i;
}

/* The value that gives nominal power for the reference rate of a section. */
static int base_index(const struct gj_power_cal *cal, enum section sec,
		      const struct gj_chan *chan)
{
	bool two = sec == SEC_HT_2S || sec == SEC_VHT_2S;
	unsigned int group;
	int base;

	if (!chan->is_5g) {
		if (sec == SEC_CCK)
			return cal->cck[group_2g(chan->center, true)];
		base = cal->bw40_2g[group_2g(chan->center, false)];
		if (sec == SEC_OFDM)
			return base + cal->ofdm_2g;
		if (chan->bw == GJ_BW_20)
			return base + cal->bw20_2g[0] +
			       (two ? cal->bw20_2g[1] : 0);
		return base + (two ? cal->bw40_2g_2s : 0);
	}

	group = group_5g(chan->center);
	base = cal->bw40_5g[group];
	if (sec == SEC_OFDM)
		return base + cal->ofdm_5g;

	switch (chan->bw) {
	case GJ_BW_20:
		return base + cal->bw20_5g[0] + (two ? cal->bw20_5g[1] : 0);
	case GJ_BW_40:
		return base + (two ? cal->bw40_5g_2s : 0);
	default:
		/* 80 MHz spans two groups. */
		if (group + 1 < sizeof(cal->bw40_5g))
			base = (base + cal->bw40_5g[group + 1]) / 2;
		return base + cal->bw80_5g[0] + (two ? cal->bw80_5g[1] : 0);
	}
}

/* Collect the limits that apply to this channel, by width and section. */
static void find_limits(const struct gj_rfe_tables *tables,
			const struct gj_chan *chan, enum gj_region region,
			s8 limit[3][SEC_COUNT])
{
	const u8 channel[3] = { chan->primary, chan->center_40, chan->center };
	static const u8 partner[SEC_COUNT] = {
		[SEC_HT_1S] = SEC_VHT_1S, [SEC_VHT_1S] = SEC_HT_1S,
		[SEC_HT_2S] = SEC_VHT_2S, [SEC_VHT_2S] = SEC_HT_2S,
	};
	unsigned int bw, sec, i;

	memset(limit, NO_LIMIT, 3 * SEC_COUNT);

	for (i = 0; i < tables->limit_count; i++) {
		const struct gj_power_limit *e = &tables->limits[i];

		if (e->band != chan->is_5g || e->bandwidth > chan->bw ||
		    e->rate_section >= SEC_COUNT ||
		    e->channel != channel[e->bandwidth])
			continue;
		if (region != GJ_REGION_UNKNOWN && e->region != region)
			continue;
		if (e->limit < limit[e->bandwidth][e->rate_section])
			limit[e->bandwidth][e->rate_section] = e->limit;
	}

	/* On 5 GHz the table gives HT and VHT the same limit only once. */
	if (!chan->is_5g)
		return;
	for (bw = GJ_BW_20; bw <= GJ_BW_40; bw++)
		for (sec = SEC_HT_1S; sec < SEC_COUNT; sec++)
			if (limit[bw][sec] == NO_LIMIT)
				limit[bw][sec] = limit[bw][partner[sec]];
}

void gj_power_compute(const struct gj_power *power, unsigned int path,
		      const struct gj_chan *chan, enum gj_region region,
		      s8 cap, u8 index[GJ_POWER_RATES])
{
	const s8 *nominal = power->nominal[chan->is_5g][path];
	s8 limit[3][SEC_COUNT];
	unsigned int sec, bw, i;

	memset(index, 0, GJ_POWER_RATES);
	find_limits(power->tables, chan, region, limit);

	for (sec = chan->is_5g ? SEC_OFDM : SEC_CCK; sec < SEC_COUNT; sec++) {
		int base = base_index(&power->cal[path], sec, chan);
		int reference = nominal[sections[sec].reference];
		int highest = cap;
		unsigned int widest = chan->bw;

		if (sec <= SEC_OFDM)
			widest = GJ_BW_20;
		else if (sec <= SEC_HT_2S && widest > GJ_BW_40)
			widest = GJ_BW_40;
		/* A frame can be sent with any width up to the full one. */
		for (bw = GJ_BW_20; bw <= widest; bw++)
			if (limit[bw][sec] < NO_LIMIT &&
			    limit[bw][sec] < highest)
				highest = limit[bw][sec];

		for (i = 0; i < sections[sec].count; i++) {
			unsigned int rate = sections[sec].first + i;
			int dbm2 = nominal[rate], val;

			if (dbm2 > highest)
				dbm2 = highest;
			val = base + dbm2 - reference;
			if (val < 0)
				val = 0;
			index[rate] = val > GJ_POWER_MAX ? GJ_POWER_MAX : val;
		}
	}
}

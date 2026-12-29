// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Rate selection for RTL8822B, which is done by the firmware.
 *
 * The message, the numbers of the rate tables and the limits are hardware
 * facts documented by the rtw88 driver, Copyright(c) 2018-2019 Realtek
 * Corporation.
 */
#include "gj_ra.h"

/* Bits in the set of rates */
#define RATES_CCK		0x0000000fu
#define RATES_OFDM		0x00000ff0u
#define RATES_LEGACY		(RATES_CCK | RATES_OFDM)
#define FIRST_MCS		12
#define FIRST_VHT_2S		22

/* The few legacy rates that are worth trying together with others */
#define FALLBACK_CCK		0x00000005u	/* 1 and 5.5 Mbit/s */
#define FALLBACK_OFDM		0x00000010u	/* 6 Mbit/s */
#define FALLBACK_OFDM_HT_5G	0x00000030u	/* 6 and 9 Mbit/s */

enum rate_table {
	TABLE_BGN_40M_2S = 0,
	TABLE_BGN_40M_1S = 1,
	TABLE_BGN_20M_2S = 2,
	TABLE_BGN_20M_1S = 3,
	TABLE_AN_2S = 4,
	TABLE_AN_1S = 5,
	TABLE_BG = 6,
	TABLE_AC_2S = 9,
	TABLE_AC_1S = 10,
	TABLE_AC_2G_1S = 11,
	TABLE_AC_2G_2S = 12,
};

#define MSG_RATES		0x40
#define MSG_STATION		GENMASK(15, 8)
#define MSG_TABLE		GENMASK(20, 16)
#define MSG_START_LEVEL		GENMASK(22, 21)
#define MSG_SHORT_GI		BIT(23)
#define MSG_BANDWIDTH		GENMASK(25, 24)
#define MSG_LDPC		BIT(26)
#define MSG_KEEP_STATE		BIT(27)
#define MSG_VHT			BIT(28)
#define MSG_NO_POWER_TRAINING	BIT(30)

#define LEVEL_MARGIN		3

static u8 pick_table(const struct gj_peer *peer, unsigned int streams,
		     bool vht)
{
	bool two = streams > 1;

	if (vht && (peer->is_5g || peer->bw == GJ_BW_80))
		return two ? TABLE_AC_2S : TABLE_AC_1S;
	if (vht)
		return two ? TABLE_AC_2G_2S : TABLE_AC_2G_1S;
	if (peer->ht && peer->is_5g)
		return two ? TABLE_AN_2S : TABLE_AN_1S;
	if (peer->ht && peer->bw == GJ_BW_40)
		return two ? TABLE_BGN_40M_2S : TABLE_BGN_40M_1S;
	if (peer->ht)
		return two ? TABLE_BGN_20M_2S : TABLE_BGN_20M_1S;
	if (peer->is_5g)
		return GJ_RATE_TABLE_OFDM;
	return peer->legacy & RATES_OFDM ? TABLE_BG : GJ_RATE_TABLE_CCK;
}

static struct gj_rate find_highest(u32 rates, bool vht)
{
	struct gj_rate rate = { .mod = GJ_MOD_CCK, .nss = 1 };
	int bit = 31;

	while (bit > 0 && !(rates & BIT(bit)))
		bit--;

	if (bit >= FIRST_MCS && vht) {
		rate.mod = GJ_MOD_VHT;
		rate.nss = bit >= FIRST_VHT_2S ? 2 : 1;
		rate.index = bit - (rate.nss == 2 ? FIRST_VHT_2S : FIRST_MCS);
	} else if (bit >= FIRST_MCS) {
		rate.mod = GJ_MOD_HT;
		rate.index = bit - FIRST_MCS;
		rate.nss = rate.index / 8 + 1;
	} else if (bit >= 4) {
		rate.mod = GJ_MOD_OFDM;
		rate.index = bit - 4;
	} else {
		rate.index = bit;
	}
	return rate;
}

void gj_ra_plan(const struct gj_peer *peer, unsigned int streams,
		unsigned int level, struct gj_rate_plan *plan)
{
	/* Slow rates that are left out, by signal level */
	static const u32 too_slow[] = {
		0, 0x0000000f, 0x0000101f, 0x0000303f, 0x0000707f, 0x0000f0ff,
	};
	u32 legacy = peer->legacy & (peer->is_5g ? RATES_OFDM : RATES_LEGACY);
	u32 fast = 0, slow = legacy, rates;
	bool vht = peer->vht[0];

	memset(plan, 0, sizeof(*plan));
	if (vht) {
		fast = (BIT(peer->vht[0]) - 1) << FIRST_MCS;
		if (streams > 1)
			fast |= (BIT(peer->vht[1]) - 1) << FIRST_VHT_2S;
		slow &= FALLBACK_CCK | FALLBACK_OFDM;
	} else if (peer->ht) {
		fast = (u32)(streams > 1 ? peer->ht : peer->ht & 0xff) <<
		       FIRST_MCS;
		slow &= FALLBACK_CCK |
			(peer->is_5g ? FALLBACK_OFDM_HT_5G : FALLBACK_OFDM);
	} else if (legacy & RATES_OFDM) {
		slow &= FALLBACK_CCK | RATES_OFDM;
	}

	rates = fast | slow;
	/* Stations with 802.11b only have nothing better to offer. */
	if (level && (fast || (legacy & RATES_OFDM))) {
		if (level >= sizeof(too_slow) / sizeof(too_slow[0]))
			level = sizeof(too_slow) / sizeof(too_slow[0]) - 1;
		rates &= ~too_slow[level];
	}
	/* But something must be left. */
	if (!(rates & ~RATES_LEGACY))
		rates |= fast;
	if (!rates)
		rates = legacy;
	/* A station that offers nothing we know gets the lowest rate. */
	if (!rates)
		rates = peer->is_5g ? BIT(4) : BIT(0);

	plan->table = pick_table(peer, streams, vht);
	plan->rates = rates;
	plan->highest = find_highest(rates, vht);
	plan->bw = peer->bw;
	plan->vht = vht;
	plan->short_gi = fast && peer->short_gi[peer->bw];
	plan->ldpc = fast && peer->ldpc;
	plan->stbc = fast && peer->stbc && streams > 1;
}

void gj_ra_message(const struct gj_rate_plan *plan, u8 station, bool first,
		   u32 msg[2])
{
	msg[0] = MSG_RATES | FIELD_PREP(MSG_STATION, station) |
		 FIELD_PREP(MSG_TABLE, plan->table) |
		 FIELD_PREP(MSG_START_LEVEL, first) |
		 FIELD_PREP(MSG_BANDWIDTH, plan->bw) | MSG_NO_POWER_TRAINING;
	if (plan->short_gi)
		msg[0] |= MSG_SHORT_GI;
	if (plan->ldpc)
		msg[0] |= MSG_LDPC;
	if (!first)
		msg[0] |= MSG_KEEP_STATE;
	if (plan->vht)
		msg[0] |= MSG_VHT;
	msg[1] = plan->rates;
}

unsigned int gj_ra_level(unsigned int old, unsigned int signal)
{
	static const u8 limits[] = { 20, 34, 38, 42, 46, 50 };
	unsigned int i, count = sizeof(limits) / sizeof(limits[0]);

	/* Going up takes a little more than staying. */
	for (i = 0; i < count; i++)
		if (signal < limits[i] + (i >= old ? LEVEL_MARGIN : 0u))
			break;
	return i;
}

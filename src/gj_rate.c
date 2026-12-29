// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Rate numbers of RTL8822B. The numbering is a hardware fact documented by the
 * rtw88 driver, Copyright(c) 2018-2019 Realtek Corporation.
 */
#include "gj_rate.h"

#define RATE_CCK_FIRST		0x00
#define RATE_OFDM_FIRST		0x04
#define RATE_HT_FIRST		0x0c
#define RATE_HT_LAST		0x1b	/* MCS 15, the chip has two streams */
#define RATE_VHT_FIRST		0x2c
#define RATE_VHT_LAST		0x3f	/* two streams, MCS 9 */
#define VHT_RATES_PER_STREAM	10
#define HT_RATES_PER_STREAM	8

int gj_rate_decode(u8 hw_rate, struct gj_rate *rate)
{
	if (hw_rate < RATE_OFDM_FIRST) {
		rate->mod = GJ_MOD_CCK;
		rate->index = hw_rate - RATE_CCK_FIRST;
		rate->nss = 1;
	} else if (hw_rate < RATE_HT_FIRST) {
		rate->mod = GJ_MOD_OFDM;
		rate->index = hw_rate - RATE_OFDM_FIRST;
		rate->nss = 1;
	} else if (hw_rate <= RATE_HT_LAST) {
		rate->mod = GJ_MOD_HT;
		rate->index = hw_rate - RATE_HT_FIRST;
		rate->nss = rate->index / HT_RATES_PER_STREAM + 1;
	} else if (hw_rate >= RATE_VHT_FIRST && hw_rate <= RATE_VHT_LAST) {
		rate->mod = GJ_MOD_VHT;
		rate->index = (hw_rate - RATE_VHT_FIRST) % VHT_RATES_PER_STREAM;
		rate->nss = (hw_rate - RATE_VHT_FIRST) / VHT_RATES_PER_STREAM + 1;
	} else {
		return -EINVAL;
	}

	return 0;
}

int gj_rate_encode(const struct gj_rate *rate, u8 *hw_rate)
{
	switch (rate->mod) {
	case GJ_MOD_CCK:
		if (rate->index > 3)
			return -EINVAL;
		*hw_rate = RATE_CCK_FIRST + rate->index;
		return 0;
	case GJ_MOD_OFDM:
		if (rate->index > 7)
			return -EINVAL;
		*hw_rate = RATE_OFDM_FIRST + rate->index;
		return 0;
	case GJ_MOD_HT:
		if (rate->index > 15)
			return -EINVAL;
		*hw_rate = RATE_HT_FIRST + rate->index;
		return 0;
	case GJ_MOD_VHT:
		if (rate->index > 9 || rate->nss < 1 || rate->nss > 2)
			return -EINVAL;
		*hw_rate = RATE_VHT_FIRST + rate->index +
			   (rate->nss - 1) * VHT_RATES_PER_STREAM;
		return 0;
	}

	return -EINVAL;
}

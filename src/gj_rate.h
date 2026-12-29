/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_RATE_H
#define GJ_RATE_H

#include "gj_portable.h"

enum gj_modulation {
	GJ_MOD_CCK,
	GJ_MOD_OFDM,
	GJ_MOD_HT,
	GJ_MOD_VHT,
};

enum gj_bandwidth {
	GJ_BW_20,
	GJ_BW_40,
	GJ_BW_80,
};

struct gj_rate {
	enum gj_modulation mod;
	u8 index;	/* CCK 0-3, OFDM 0-7, HT MCS 0-15, VHT MCS 0-9 */
	u8 nss;
};

/* Translate between the rate numbers of the chip and struct gj_rate. */
int gj_rate_decode(u8 hw_rate, struct gj_rate *rate);
int gj_rate_encode(const struct gj_rate *rate, u8 *hw_rate);

#endif /* GJ_RATE_H */

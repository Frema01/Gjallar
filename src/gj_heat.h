/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * Keep the transmit power constant when the temperature changes.
 *
 * A warm amplifier gives less power. The adapter has a thermometer, and the
 * factory stored what it showed during calibration.
 */
#ifndef GJ_HEAT_H
#define GJ_HEAT_H

#include "gj_portable.h"

#define GJ_HEAT_NOT_CALIBRATED	0xff

struct gj_heat {
	u8 factory;	/* reading at the factory */
	u8 calibrated;	/* reading when the radio was last calibrated */
	u32 average;	/* 10 bits of fraction, 0 before the first reading */
};

void gj_heat_start(struct gj_heat *h, u8 factory);
void gj_heat_add(struct gj_heat *h, u8 reading);
u8 gj_heat_now(const struct gj_heat *h);

/* The radio should be calibrated again if this has changed much. */
bool gj_heat_has_drifted(const struct gj_heat *h);

/* How much more power to ask for, in steps of 0.5 dB. Negative when cold. */
int gj_heat_correction(const struct gj_heat *h, unsigned int path, bool is_5g);

/*
 * Divide the correction between two places in the chip: first the amplifier,
 * which has room for a few more steps, and then the size of the signal, which
 * is chosen from a list. normal is the place in that list without correction.
 */
void gj_heat_divide(int correction, unsigned int room, unsigned int normal,
		    u8 *amplifier, u16 *scale);

/* The place in the list for a value from the chip. */
unsigned int gj_heat_find_scale(u16 scale);

#endif /* GJ_HEAT_H */

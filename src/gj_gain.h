/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * How sensitive the receiver should be.
 *
 * A low gain value makes the receiver hear weak frames, but also makes it
 * react to noise. Each such false alarm keeps it busy while a real frame may
 * arrive. So the value goes slowly down as long as there are few false
 * alarms, and quickly up when there are many.
 *
 * Signals are given in dBm + 100.
 */
#ifndef GJ_GAIN_H
#define GJ_GAIN_H

#include "gj_portable.h"

#define GJ_GAIN_MIN		0x1c	/* the most sensitive */

struct gj_gain {
	u8 history[4];		/* the latest first */
	u32 alarms[4];
	u8 trend;		/* one bit per change, 1 is up */
	u8 last_signal;
	bool resting;		/* it went up and down, so leave it alone */
	u8 rest_runs;
	u8 rest_signal;
};

void gj_gain_start(struct gj_gain *g, u8 gain);

/*
 * Return the gain for the next period. alarms is the number of false alarms in
 * the last two seconds. signal is that of the access point, 0 if there is no
 * connection.
 */
u8 gj_gain_next(struct gj_gain *g, u8 signal, u32 alarms);

#endif /* GJ_GAIN_H */

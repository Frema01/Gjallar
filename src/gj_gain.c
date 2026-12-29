// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Gain control for RTL8822B. The limits and steps are documented by the rtw88
 * driver, Copyright(c) 2018-2019 Realtek Corporation.
 */
#include "gj_gain.h"

#define HIGHEST_CONNECTED	0x5a
#define HIGHEST_FLOOR		0x40
#define HIGHEST_SEARCHING	0x2a
#define MARGIN			15	/* above the signal it must receive */
#define STEP_DOWN		2

#define FEW_ALARMS		250
#define MANY_ALARMS		500
#define REST_RUNS		20
#define REST_SIGNAL_CHANGE	3

void gj_gain_start(struct gj_gain *g, u8 gain)
{
	memset(g, 0, sizeof(*g));
	g->history[0] = gain;
}

static bool is_swinging(const struct gj_gain *g)
{
	const u32 *a = g->alarms;
	const u8 *h = g->history;

	switch (g->trend & 0xf) {
	case 0x5:	/* down, up, down, up */
		return h[0] >= h[1] + 2 && h[2] >= h[3] + 2 &&
		       a[0] > MANY_ALARMS && a[1] < FEW_ALARMS &&
		       a[2] > MANY_ALARMS && a[3] < FEW_ALARMS;
	case 0x9:	/* up, down, down, up */
		return h[0] >= h[1] + 4 && h[3] >= h[2] + 2 &&
		       a[0] > MANY_ALARMS && a[1] < FEW_ALARMS &&
		       a[2] < FEW_ALARMS && a[3] > MANY_ALARMS;
	default:
		return false;
	}
}

/* Rest until the signal changes, but not for more than 40 seconds. */
static bool must_rest(struct gj_gain *g, u8 signal)
{
	int change = (int)signal - g->rest_signal;

	if (g->resting) {
		if (change <= REST_SIGNAL_CHANGE &&
		    change >= -REST_SIGNAL_CHANGE && g->rest_runs < REST_RUNS) {
			g->rest_runs++;
			return true;
		}
		g->resting = false;
		g->trend = 0;
		return false;
	}
	if (!is_swinging(g))
		return false;
	g->resting = true;
	g->rest_runs = 0;
	g->rest_signal = signal;
	return true;
}

u8 gj_gain_next(struct gj_gain *g, u8 signal, u32 alarms)
{
	static const u32 limits_connected[] = { 750, 500, 250 };
	static const u32 limits_searching[] = { 5000, 4000, 2000 };
	static const u8 steps_normal[] = { 4, 3, 2 };
	static const u8 steps_fading[] = { 6, 4, 2 };
	const u32 *limits = signal ? limits_connected : limits_searching;
	const u8 *steps = signal && signal < g->last_signal ? steps_fading :
							      steps_normal;
	int gain = g->history[0], low, high, i;

	g->last_signal = signal;
	if (must_rest(g, signal))
		return g->history[0];

	for (i = 0; i < 3; i++) {
		if (alarms > limits[i]) {
			gain += steps[i];
			break;
		}
	}
	gain -= STEP_DOWN;

	/* The access point must still be heard if its signal drops a bit. */
	low = signal > GJ_GAIN_MIN ? signal : GJ_GAIN_MIN;
	if (low > HIGHEST_FLOOR)
		low = HIGHEST_FLOOR;
	high = low + MARGIN;
	if (high > (signal ? HIGHEST_CONNECTED : HIGHEST_SEARCHING))
		high = signal ? HIGHEST_CONNECTED : HIGHEST_SEARCHING;
	if (gain < low)
		gain = low;
	if (gain > high)
		gain = high;

	g->trend = g->trend << 1 | (gain > g->history[0]);
	for (i = 3; i > 0; i--) {
		g->history[i] = g->history[i - 1];
		g->alarms[i] = g->alarms[i - 1];
	}
	g->history[0] = gain;
	g->alarms[0] = alarms;
	return gain;
}

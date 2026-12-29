// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include "gj_chan.h"

int gj_chan_init(struct gj_chan *chan, u8 primary, int center_offset_mhz,
		 enum gj_bandwidth bw)
{
	/* Channel numbers are 5 MHz apart. */
	int steps = center_offset_mhz / 5;

	memset(chan, 0, sizeof(*chan));
	chan->primary = primary;
	chan->bw = bw;
	chan->is_5g = primary > 14;

	switch (bw) {
	case GJ_BW_20:
		if (center_offset_mhz)
			return -EINVAL;
		break;
	case GJ_BW_40:
		if (center_offset_mhz != 10 && center_offset_mhz != -10)
			return -EINVAL;
		chan->sub = steps < 0 ? GJ_SUB_UPPER : GJ_SUB_LOWER;
		break;
	case GJ_BW_80:
		if (!chan->is_5g)
			return -EINVAL;
		switch (center_offset_mhz) {
		case -30:
			chan->sub = GJ_SUB_UPMOST;
			break;
		case -10:
			chan->sub = GJ_SUB_UPPER;
			break;
		case 10:
			chan->sub = GJ_SUB_LOWER;
			break;
		case 30:
			chan->sub = GJ_SUB_LOWEST;
			break;
		default:
			return -EINVAL;
		}
		break;
	default:
		return -EINVAL;
	}

	chan->center = primary + steps;
	chan->center_40 = chan->center;
	if (bw == GJ_BW_80)
		chan->center_40 += steps < 0 ? 4 : -4;
	return 0;
}

static bool covers(const struct gj_chan *chan, u8 number)
{
	return number == chan->primary || number == chan->center ||
	       number == chan->center_40;
}

u8 gj_chan_of_frame(const struct gj_chan_label *label, u8 reported)
{
	const struct gj_chan *now = &label->now, *before = &label->before;

	if (!label->uncertain || now->primary == before->primary)
		return now->primary;

	if (!reported || covers(now, reported) == covers(before, reported))
		return 0;
	return covers(now, reported) ? now->primary : before->primary;
}

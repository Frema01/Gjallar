/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_CHAN_H
#define GJ_CHAN_H

#include "gj_portable.h"
#include "gj_rate.h"

/* Where the primary 20 MHz channel lies within a wider one (chip values). */
enum gj_subchan {
	GJ_SUB_NONE	= 0,	/* the channel is 20 MHz */
	GJ_SUB_UPPER	= 1,	/* just above the center */
	GJ_SUB_LOWER	= 2,
	GJ_SUB_UPMOST	= 3,	/* 80 MHz only */
	GJ_SUB_LOWEST	= 4,
};

struct gj_chan {
	u8 primary;		/* channel number of the primary 20 MHz */
	u8 center;		/* channel number of the whole width */
	u8 center_40;		/* the 40 MHz half with the primary channel */
	enum gj_bandwidth bw;
	enum gj_subchan sub;
	bool is_5g;
};

/*
 * Describe a channel from its primary channel number and the distance in MHz
 * from there to the center. Returns -EINVAL if the two do not fit the width.
 */
int gj_chan_init(struct gj_chan *chan, u8 primary, int center_offset_mhz,
		 enum gj_bandwidth bw);

static inline bool gj_chan_equal(const struct gj_chan *a,
				 const struct gj_chan *b)
{
	return a->primary == b->primary && a->center == b->center &&
	       a->bw == b->bw;
}

/* Which channel a received frame belongs to while the channel changes. */
struct gj_chan_label {
	struct gj_chan now;
	struct gj_chan before;
	bool uncertain;		/* frames from both may still arrive */
};

/*
 * Return the primary channel a frame was received on, or 0 if that is not
 * known. reported is the channel number the chip attached to the frame, or 0.
 */
u8 gj_chan_of_frame(const struct gj_chan_label *label, u8 reported);

#endif /* GJ_CHAN_H */

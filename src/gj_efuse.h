/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_EFUSE_H
#define GJ_EFUSE_H

#include "gj_portable.h"

#define GJ_EFUSE_PHYSICAL_SIZE	(1024 - 96)	/* the last 96 are reserved */
#define GJ_EFUSE_LOGICAL_SIZE	768
#define GJ_EFUSE_POWER_SIZE	42	/* power calibration of one antenna */

/* Factory data stored in the adapter. */
struct gj_efuse {
	u8 mac[ETH_ALEN];
	u8 rfe_type;		/* which radio front end the board has */
	u8 board_option;
	u8 crystal_cap;
	u8 thermal;
	u8 channel_plan;
	u8 country[2];
	bool can_switch_usb;	/* may change from USB 2 to USB 3 */
	u8 power[2][GJ_EFUSE_POWER_SIZE];	/* see gj_power.c */
};

typedef int (*gj_efuse_read_fn)(void *ctx, u16 addr, u8 *val);

/*
 * Read the packed physical map through read() and expand it into map. Reading
 * stops at the first unused header. Bytes that are not programmed are 0xff.
 */
int gj_efuse_unpack(gj_efuse_read_fn read, void *ctx, u8 *map, size_t map_len);

/* Returns -ENODATA if the map is blank. */
int gj_efuse_parse(const u8 *map, size_t map_len, struct gj_efuse *efuse);

#endif /* GJ_EFUSE_H */

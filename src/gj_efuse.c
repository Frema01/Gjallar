// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Parser for the factory data (efuse) of RTL8822B USB adapters.
 *
 * The physical map is a list of blocks. Each block has a one or two byte
 * header followed by up to four 16-bit words:
 *
 *   one byte:   block[3:0] | absent[3:0]
 *   two bytes:  block[2:0] | 01111,  block[6:3] | absent[3:0]
 *
 * A set bit in "absent" means that word is not stored. The packing and the
 * field offsets are hardware facts documented by the rtw88 driver,
 * Copyright(c) 2018-2019 Realtek Corporation.
 */
#include "gj_efuse.h"

#define HDR_UNUSED		0xff
#define HDR_LONG_MASK		GENMASK(4, 0)
#define HDR_LONG		0x0f
#define WORDS_PER_BLOCK		4
#define BYTES_PER_BLOCK		8

#define OFFS_USB_MODE		0x006
#define   USB_MODE_SWITCH	BIT(7)
#define OFFS_POWER		0x010
#define OFFS_CHANNEL_PLAN	0x0b8
#define OFFS_CRYSTAL_CAP	0x0b9
#define OFFS_THERMAL		0x0ba
#define OFFS_BOARD_OPTION	0x0c1
#define OFFS_RFE_TYPE		0x0ca
#define OFFS_COUNTRY		0x0cb
#define OFFS_USB_MAC		0x107

int gj_efuse_unpack(gj_efuse_read_fn read, void *ctx, u8 *map, size_t map_len)
{
	u32 phys = 0;

	memset(map, 0xff, map_len);

	while (phys < GJ_EFUSE_PHYSICAL_SIZE) {
		u32 block, word;
		u8 hdr, absent;
		int ret;

		ret = read(ctx, phys++, &hdr);
		if (ret)
			return ret;
		if (hdr == HDR_UNUSED)
			return 0;

		block = hdr >> 4;
		absent = hdr & 0xf;

		if ((hdr & HDR_LONG_MASK) == HDR_LONG) {
			u8 ext;

			if (phys >= GJ_EFUSE_PHYSICAL_SIZE)
				return -EINVAL;
			ret = read(ctx, phys++, &ext);
			if (ret)
				return ret;
			if (ext == HDR_UNUSED)
				return 0;

			block = (ext & 0xf0) >> 1 | hdr >> 5;
			absent = ext & 0xf;
		}

		for (word = 0; word < WORDS_PER_BLOCK; word++) {
			size_t offs = block * BYTES_PER_BLOCK + word * 2;

			if (absent & BIT(word))
				continue;
			if (phys + 2 > GJ_EFUSE_PHYSICAL_SIZE ||
			    offs + 2 > map_len)
				return -EINVAL;

			ret = read(ctx, phys++, &map[offs]);
			if (ret)
				return ret;
			ret = read(ctx, phys++, &map[offs + 1]);
			if (ret)
				return ret;
		}
	}

	return 0;
}

int gj_efuse_parse(const u8 *map, size_t map_len, struct gj_efuse *efuse)
{
	size_t i;

	if (map_len < GJ_EFUSE_LOGICAL_SIZE)
		return -EINVAL;

	for (i = 0; i < map_len; i++)
		if (map[i] != 0xff)
			break;
	if (i == map_len)
		return -ENODATA;

	memcpy(efuse->mac, map + OFFS_USB_MAC, ETH_ALEN);
	efuse->rfe_type = map[OFFS_RFE_TYPE];
	efuse->board_option = map[OFFS_BOARD_OPTION];
	efuse->crystal_cap = map[OFFS_CRYSTAL_CAP];
	efuse->thermal = map[OFFS_THERMAL];
	efuse->channel_plan = map[OFFS_CHANNEL_PLAN];
	efuse->country[0] = map[OFFS_COUNTRY];
	efuse->country[1] = map[OFFS_COUNTRY + 1];
	efuse->can_switch_usb = map[OFFS_USB_MODE] & USB_MODE_SWITCH;
	memcpy(efuse->power, map + OFFS_POWER, sizeof(efuse->power));

	return 0;
}

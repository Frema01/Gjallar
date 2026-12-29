/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_FW_H
#define GJ_FW_H

#include "gj_portable.h"

#define GJ_FW_MAX_SECTIONS	3
#define GJ_FW_DMEM_BASE		0x00200000	/* data memory of the chip */

struct gj_fw_section {
	const u8 *data;
	u32 len;
	u32 addr;	/* where it goes in the memory of the chip */
};

struct gj_fw_image {
	u16 version;
	u8 subversion;
	u8 subindex;
	u8 count;
	struct gj_fw_section sections[GJ_FW_MAX_SECTIONS];
};

/* The sections point into data. Returns -EINVAL if the sizes do not add up. */
int gj_fw_parse(const u8 *data, size_t len, struct gj_fw_image *fw);

#endif /* GJ_FW_H */

// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Parser for the firmware file of RTL8822B. The file has a 64 byte header
 * followed by up to three sections, each with an 8 byte checksum at the end.
 *
 * The header layout is documented by the rtw88 driver, Copyright(c) 2018-2019
 * Realtek Corporation.
 */
#include "gj_fw.h"

#define FW_HEADER_SIZE		64
#define FW_CHECKSUM_SIZE	8

#define OFFS_VERSION		0x04
#define OFFS_SUBVERSION		0x06
#define OFFS_SUBINDEX		0x07
#define OFFS_FLAGS		0x18
#define   FLAG_HAS_EMEM		BIT(4)
#define OFFS_DMEM_ADDR		0x20
#define OFFS_DMEM_SIZE		0x24
#define OFFS_IMEM_SIZE		0x30
#define OFFS_EMEM_SIZE		0x34
#define OFFS_EMEM_ADDR		0x38
#define OFFS_IMEM_ADDR		0x3c

static int add_section(struct gj_fw_image *fw, const u8 **data, size_t *left,
		       u32 size, u32 addr)
{
	struct gj_fw_section *s = &fw->sections[fw->count];

	if (*left < FW_CHECKSUM_SIZE || size > *left - FW_CHECKSUM_SIZE)
		return -EINVAL;

	s->data = *data;
	s->len = size + FW_CHECKSUM_SIZE;
	s->addr = addr & ~BIT(31);
	*data += s->len;
	*left -= s->len;
	fw->count++;
	return 0;
}

int gj_fw_parse(const u8 *data, size_t len, struct gj_fw_image *fw)
{
	const u8 *next = data + FW_HEADER_SIZE;
	u32 emem_size;
	size_t left;
	int ret;

	memset(fw, 0, sizeof(*fw));
	if (len < FW_HEADER_SIZE)
		return -EINVAL;
	left = len - FW_HEADER_SIZE;

	fw->version = get_unaligned_le16(data + OFFS_VERSION);
	fw->subversion = data[OFFS_SUBVERSION];
	fw->subindex = data[OFFS_SUBINDEX];

	ret = add_section(fw, &next, &left,
			  get_unaligned_le32(data + OFFS_DMEM_SIZE),
			  get_unaligned_le32(data + OFFS_DMEM_ADDR));
	if (ret)
		return ret;
	ret = add_section(fw, &next, &left,
			  get_unaligned_le32(data + OFFS_IMEM_SIZE),
			  get_unaligned_le32(data + OFFS_IMEM_ADDR));
	if (ret)
		return ret;

	emem_size = get_unaligned_le32(data + OFFS_EMEM_SIZE);
	if ((data[OFFS_FLAGS] & FLAG_HAS_EMEM) && emem_size) {
		ret = add_section(fw, &next, &left, emem_size,
				  get_unaligned_le32(data + OFFS_EMEM_ADDR));
		if (ret)
			return ret;
	}

	return left ? -EINVAL : 0;
}

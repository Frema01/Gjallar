// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/* User-space tests for the code that parses and builds data. */
#include <stdio.h>
#include <stdlib.h>

#include "../../src/gj_efuse.h"
#include "../../src/gj_fw.h"
#include "../../src/gj_gain.h"
#include "../../src/gj_heat.h"
#include "../../src/gj_power.h"
#include "../../src/gj_ra.h"
#include "../../src/gj_rx.h"
#include "../../src/gj_tx.h"

#define ARRAY_SIZE(a)	(sizeof(a) / sizeof((a)[0]))

static int checks, failures;

#define CHECK(cond) do {						\
	checks++;							\
	if (!(cond)) {							\
		failures++;						\
		printf("FAIL %s:%d: %s\n", __func__, __LINE__, #cond);	\
	}								\
} while (0)

static void put_le32(u8 *p, u32 v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

struct entry_spec {
	u32 len, shift, phy_units, rate, bw, tsf, flags0, flags2;
	u32 phy[4];
	u8 fill;
};

/* Append one entry and return the offset where the next one starts. */
static u32 add_entry(u8 *buf, u32 pos, const struct entry_spec *s)
{
	u8 *d = buf + pos;
	u32 offs = GJ_RX_DESC_SIZE + s->shift;
	int i;

	put_le32(d, s->len | s->phy_units << 16 | s->shift << 24 | s->flags0);
	put_le32(d + 4, 0);
	put_le32(d + 8, s->flags2);
	put_le32(d + 12, s->rate);
	put_le32(d + 16, s->bw << 4);
	put_le32(d + 20, s->tsf);
	if (s->phy_units == 4)
		for (i = 0; i < 4; i++)
			put_le32(d + offs + i * 4, s->phy[i]);
	offs += s->phy_units * 8;
	memset(d + offs, s->fill, s->len);

	return pos + ((offs + s->len + 7) & ~7u);
}

#define HAS_PHY		(1u << 26)
#define FCS_ERR		(1u << 14)
#define NOT_DECRYPTED	(1u << 27)
#define CIPHER_AES	(4u << 20)
#define FW_EVENT	(1u << 28)

static void test_aggregate(void)
{
	static u8 buf[4096];
	const struct entry_spec vht = {
		.len = 101, .shift = 2, .phy_units = 4, .rate = 0x3f, .bw = 2,
		.tsf = 0xdeadbeef, .flags0 = HAS_PHY | CIPHER_AES,
		/* page 1, A = 60 (-50 dBm), B = 70 (-40 dBm), 80 MHz */
		.phy = { 1 | 60 << 8 | 70 << 16, 0, 0, 2u << 28 }, .fill = 0xa1,
	};
	const struct entry_spec event = {
		.len = 12, .flags2 = FW_EVENT, .fill = 0xb2,
	};
	const struct entry_spec cck = {
		.len = 60, .phy_units = 4, .rate = 3, .tsf = 7,
		.flags0 = HAS_PHY | FCS_ERR,
		.phy = { 0 | 20 << 8 }, .fill = 0xc3,
	};
	struct gj_rx_entry e;
	u32 pos = 0, len, second, third;

	second = add_entry(buf, 0, &vht);
	third = add_entry(buf, second, &event);
	len = add_entry(buf, third, &cck);

	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME);
	CHECK(pos == second);
	CHECK(e.data == buf + 24 + 2 + 32 && e.len == 101 && e.data[0] == 0xa1);
	CHECK(e.data[100] == 0xa1);
	CHECK(e.tsf == 0xdeadbeef);
	CHECK(e.rate.mod == GJ_MOD_VHT && e.rate.index == 9 && e.rate.nss == 2);
	CHECK(e.bw == GJ_BW_80);
	CHECK(e.decrypted && !e.fcs_error);
	CHECK(e.chains == 3 && e.chain_dbm[0] == -50 && e.chain_dbm[1] == -40);
	CHECK(e.signal_dbm == -40);

	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FW_EVENT);
	CHECK(pos == third && e.len == 12 && e.data[0] == 0xb2);

	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME);
	CHECK(e.rate.mod == GJ_MOD_CCK && e.rate.index == 3);
	CHECK(e.fcs_error && !e.decrypted);
	CHECK(e.chains == 1 && e.signal_dbm == -90 && e.bw == GJ_BW_20);
	CHECK(pos == len);
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_END);
}

/* The chip gives 0xff when it did not measure the strength. */
static void test_unknown_strength(void)
{
	static const struct {
		u32 rate, w0;
		u8 chains;
		s8 signal;
	} t[] = {
		{ 0x00, 0 | 0xff << 8, 0, 0 },
		{ 0x00, 0 | 110 << 8, 1, 0 },
		{ 0x00, 0 | 0 << 8, 1, -110 },
		{ 0x04, 1 | 0xff << 8 | 30 << 16, 2, -80 },
		{ 0x04, 1 | 30 << 8 | 0xff << 16, 1, -80 },
		{ 0x04, 1 | 0xff << 8 | 0xffu << 16, 0, 0 },
	};
	static u8 buf[512];
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(t); i++) {
		struct entry_spec spec = {
			.len = 60, .phy_units = 4, .rate = t[i].rate,
			.flags0 = HAS_PHY, .phy = { t[i].w0 },
		};
		struct gj_rx_entry e;
		u32 pos = 0, len = add_entry(buf, 0, &spec);

		CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME);
		CHECK(e.chains == t[i].chains);
		CHECK(!e.chains || e.signal_dbm == t[i].signal);
	}
}

static void test_subchannels(void)
{
	static const struct {
		u32 rate, w1, mode;
		enum gj_bandwidth bw;
	} t[] = {
		{ 0x04, 0 << 8, 1, GJ_BW_40 },
		{ 0x04, 1 << 8, 2, GJ_BW_20 },
		{ 0x04, 9 << 8, 2, GJ_BW_40 },
		{ 0x04, 13 << 8, 2, GJ_BW_80 },
		{ 0x04, 9 << 12, 2, GJ_BW_80 },	/* HT field ignored for OFDM */
		{ 0x0c, 8 << 12, 2, GJ_BW_20 },
		{ 0x2c, 12 << 12, 2, GJ_BW_40 },
		{ 0x2c, 1 << 8, 2, GJ_BW_80 },	/* legacy field ignored for VHT */
	};
	static u8 buf[256];
	size_t i;

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		struct entry_spec s = {
			.len = 40, .phy_units = 4, .rate = t[i].rate,
			.flags0 = HAS_PHY,
			.phy = { 1, t[i].w1, 0, t[i].mode << 28 },
		};
		struct gj_rx_entry e;
		u32 pos = 0, len = add_entry(buf, 0, &s);

		CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME);
		CHECK(e.bw == t[i].bw);
	}
}

static void test_bad_entries(void)
{
	static u8 buf[32768];
	struct entry_spec ok = { .len = 50, .rate = 4 };
	struct entry_spec s;
	struct gj_rx_entry e;
	u32 pos, len;

	/* A length past the end of the buffer drops the rest. */
	len = add_entry(buf, 0, &ok);
	pos = 0;
	CHECK(gj_rx_next(buf, 24 + 49, &pos, &e) == GJ_RX_CORRUPT);
	CHECK(pos == 24 + 49);
	CHECK(gj_rx_next(buf, 24 + 49, &pos, &e) == GJ_RX_END);

	/* The last entry may lack padding. */
	pos = 0;
	CHECK(gj_rx_next(buf, 24 + 50, &pos, &e) == GJ_RX_FRAME);
	CHECK(pos == 24 + 50);

	/* A zero length and a length above the limit are both corrupt. */
	s = ok;
	s.len = 0;
	add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, sizeof(buf), &pos, &e) == GJ_RX_CORRUPT);
	s.len = GJ_RX_MAX_FRAME + 1;
	add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, sizeof(buf), &pos, &e) == GJ_RX_CORRUPT);
	s.len = GJ_RX_MAX_FRAME;
	add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, sizeof(buf), &pos, &e) == GJ_RX_FRAME);

	/* Bad contents skip one entry only, the next one still arrives. */
	s = ok;
	s.rate = 0x1c;
	len = add_entry(buf, add_entry(buf, 0, &s), &ok);
	pos = 0;
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_SKIP);
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME);

	s = ok;
	s.flags0 = HAS_PHY;	/* claims PHY status, but has none */
	len = add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_SKIP);

	s = ok;
	s.phy_units = 3;
	len = add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_SKIP);

	s = ok;
	s.len = 4;		/* nothing but a checksum */
	len = add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_SKIP);

	/* An encrypted frame the chip did not decrypt. */
	s = ok;
	s.flags0 = CIPHER_AES | NOT_DECRYPTED;
	len = add_entry(buf, 0, &s);
	pos = 0;
	CHECK(gj_rx_next(buf, len, &pos, &e) == GJ_RX_FRAME && !e.decrypted);
}

static void test_rates(void)
{
	struct gj_rate r;
	int i, valid = 0;

	for (i = 0; i < 256; i++)
		if (!gj_rate_decode(i, &r)) {
			u8 back = 0xff;

			valid++;
			CHECK(!gj_rate_encode(&r, &back) && back == i);
			CHECK(r.nss >= 1 && r.nss <= 2);
			CHECK(r.index <= (r.mod == GJ_MOD_HT ? 15 : 9));
		}
	CHECK(valid == 4 + 8 + 16 + 20);
	CHECK(!gj_rate_decode(0x0b, &r) && r.mod == GJ_MOD_OFDM && r.index == 7);
	CHECK(!gj_rate_decode(0x14, &r) && r.index == 8 && r.nss == 2);
	CHECK(!gj_rate_decode(0x36, &r) && r.index == 0 && r.nss == 2);
}

struct phys {
	u8 data[GJ_EFUSE_PHYSICAL_SIZE];
	int fail_at;
};

static int phys_read(void *ctx, u16 addr, u8 *val)
{
	struct phys *p = ctx;

	if (addr == p->fail_at)
		return -EIO;
	*val = p->data[addr];
	return 0;
}

static void test_efuse(void)
{
	static u8 map[GJ_EFUSE_LOGICAL_SIZE];
	struct phys p = { .fail_at = -1 };
	struct gj_efuse ef;
	int n = 0;

	memset(p.data, 0xff, sizeof(p.data));
	/* Block 0x00, words 0 only, one byte header. */
	p.data[n++] = 0x0e;
	p.data[n++] = 0x22; p.data[n++] = 0x88;
	/* Block 0x20 (offset 0x100), words 3: bytes 0x106-0x107. */
	p.data[n++] = 0x0f; p.data[n++] = 0x47;
	p.data[n++] = 0x00; p.data[n++] = 0x02;
	/* Block 0x21 (offset 0x108), words 0-2: bytes 0x108-0x10d. */
	p.data[n++] = 0x2f; p.data[n++] = 0x48;
	p.data[n++] = 0x11; p.data[n++] = 0x22; p.data[n++] = 0x33;
	p.data[n++] = 0x44; p.data[n++] = 0x55; p.data[n++] = 0xff;
	/* Block 0x19 (offset 0xc8), word 1: bytes 0xca-0xcb. */
	p.data[n++] = 0x2f; p.data[n++] = 0x3d;
	p.data[n++] = 0x03; p.data[n++] = 'N';

	CHECK(!gj_efuse_unpack(phys_read, &p, map, sizeof(map)));
	CHECK(map[0] == 0x22 && map[1] == 0x88 && map[2] == 0xff);
	CHECK(!gj_efuse_parse(map, sizeof(map), &ef));
	CHECK(!memcmp(ef.mac, "\x02\x11\x22\x33\x44\x55", 6));
	CHECK(ef.rfe_type == 3 && ef.country[0] == 'N');

	/* A later block overrides an earlier one. */
	p.data[n++] = 0x0e; p.data[n++] = 0x99; p.data[n++] = 0x77;
	CHECK(!gj_efuse_unpack(phys_read, &p, map, sizeof(map)));
	CHECK(map[0] == 0x99 && map[1] == 0x77);

	/* Read errors are passed on. */
	p.fail_at = 4;
	CHECK(gj_efuse_unpack(phys_read, &p, map, sizeof(map)) == -EIO);
	p.fail_at = -1;

	/* A block outside the logical map is rejected. */
	memset(p.data, 0xff, sizeof(p.data));
	p.data[0] = 0x0f; p.data[1] = 0xce; p.data[2] = 1; p.data[3] = 2;
	CHECK(gj_efuse_unpack(phys_read, &p, map, sizeof(map)) == -EINVAL);

	/* A map without an end marker stops at the end of the efuse. */
	memset(p.data, 0x00, sizeof(p.data));
	CHECK(gj_efuse_unpack(phys_read, &p, map, sizeof(map)) == -EINVAL);

	memset(p.data, 0xff, sizeof(p.data));
	CHECK(!gj_efuse_unpack(phys_read, &p, map, sizeof(map)));
	CHECK(gj_efuse_parse(map, sizeof(map), &ef) == -ENODATA);
	CHECK(gj_efuse_parse(map, sizeof(map) - 1, &ef) == -EINVAL);
}

/* Read a descriptor field: byte offset, first bit and width. */
static u32 field(const u8 *desc, int offs, int shift, int width)
{
	return get_unaligned_le32(desc + offs) >> shift &
	       (width == 32 ? ~0u : (1u << width) - 1);
}

/* Field positions as listed in halmac_tx_desc_nic.h of the 88x2bu driver. */
#define TXPKTSIZE	0x00, 0, 16
#define OFFSET		0x00, 16, 8
#define BMC		0x00, 24, 1
#define LS		0x00, 26, 1
#define DISQSELSEQ	0x00, 31, 1
#define QSEL		0x04, 8, 5
#define RATE_ID		0x04, 16, 5
#define SPE_RPT		0x08, 19, 1
#define USE_RATE	0x0c, 8, 1
#define DISDATAFB	0x0c, 10, 1
#define NAVUSEHDR	0x0c, 15, 1
#define DATARATE	0x10, 0, 7
#define RTY_LMT_EN	0x10, 17, 1
#define RTY_LMT		0x10, 18, 6
#define DATA_SHORT	0x14, 4, 1
#define DATA_BW		0x14, 5, 2
#define DATA_LDPC	0x14, 7, 1
#define DATA_STBC	0x14, 8, 2
#define SW_DEFINE	0x18, 0, 12
#define EN_HWSEQ	0x20, 15, 1
#define SW_SEQ		0x24, 12, 12
#define MACID		0x04, 0, 8
#define SEC_TYPE	0x04, 22, 2
#define AGG_EN		0x08, 12, 1
#define AMPDU_DEN	0x08, 20, 3
#define USE_RTS		0x0c, 12, 1
#define MAX_AGG_NUM	0x0c, 17, 5
#define RTSRATE		0x10, 24, 5
#define RTS_SHORT	0x14, 12, 1
#define AGG_COUNT	0x1c, 24, 8

static bool desc_checksum_ok(const u8 *desc)
{
	u32 sum = 0;
	int i;

	for (i = 0; i < 32; i += 2)
		sum ^= desc[i] | desc[i + 1] << 8;
	return sum == 0;
}

static void test_tx_exact(void)
{
	/* Beacon to broadcast, sequence number 0xabc, fragment 5. */
	u8 beacon[60] = { 0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	/* Data to one receiver. */
	u8 data[1500] = { 0x08, 0x02, 0, 0, 0x02, 1, 2, 3, 4, 5 };
	u8 cts[10] = { 0xc4, 0, 0x34, 0x12, 0x02, 1, 2, 3, 4, 5 };
	u8 desc[GJ_TX_DESC_SIZE];
	struct gj_tx_frame f = {
		.data = beacon, .len = sizeof(beacon),
		.rate = { GJ_MOD_OFDM, 4, 1 },
	};
	int i;

	beacon[22] = 0xc5; beacon[23] = 0xab;
	CHECK(!gj_tx_describe_exact(desc, &f));
	CHECK(desc_checksum_ok(desc));
	CHECK(field(desc, TXPKTSIZE) == 60 && field(desc, OFFSET) == 48);
	CHECK(field(desc, LS) == 1 && field(desc, BMC) == 1);
	CHECK(field(desc, QSEL) == 18 && field(desc, RATE_ID) == 7);
	CHECK(field(desc, USE_RATE) == 1 && field(desc, DISDATAFB) == 1);
	CHECK(field(desc, DATARATE) == 0x08);	/* 24 Mbit/s */
	CHECK(field(desc, SW_SEQ) == 0xabc);
	CHECK(field(desc, EN_HWSEQ) == 0 && field(desc, DISQSELSEQ) == 0);
	CHECK(field(desc, NAVUSEHDR) == 1);
	CHECK(field(desc, RTY_LMT_EN) == 1 && field(desc, RTY_LMT) == 0);
	CHECK(field(desc, SPE_RPT) == 0);

	f = (struct gj_tx_frame) {
		.data = data, .len = sizeof(data),
		.rate = { GJ_MOD_VHT, 7, 2 }, .bw = GJ_BW_80,
		.short_gi = true, .ldpc = true, .stbc = true, .retries = 63,
		.report = true,
	};
	data[22] = 0x10;
	CHECK(!gj_tx_describe_exact(desc, &f));
	CHECK(desc_checksum_ok(desc));
	CHECK(field(desc, TXPKTSIZE) == 1500 && field(desc, BMC) == 0);
	CHECK(field(desc, QSEL) == 18 && field(desc, DATARATE) == 0x3d);
	CHECK(field(desc, DATA_BW) == 2 && field(desc, DATA_SHORT) == 1);
	CHECK(field(desc, DATA_LDPC) == 1 && field(desc, DATA_STBC) == 1);
	CHECK(field(desc, RTY_LMT) == 63 && field(desc, SW_SEQ) == 1);
	CHECK(field(desc, SPE_RPT) == 1);

	/* Every sequence number and every rate arrives unchanged. */
	for (i = 0; i < 4096; i++) {
		data[22] = i << 4;
		data[23] = i >> 4;
		if (gj_tx_describe_exact(desc, &f) || !desc_checksum_ok(desc) ||
		    field(desc, SW_SEQ) != (u32)i)
			break;
	}
	CHECK(i == 4096);
	f.bw = GJ_BW_20;
	f.short_gi = f.ldpc = f.stbc = false;
	for (i = 0; i < 0x40; i++) {
		if (gj_rate_decode(i, &f.rate))
			continue;
		CHECK(!gj_tx_describe_exact(desc, &f));
		CHECK(field(desc, DATARATE) == (u32)i);
		CHECK(field(desc, RATE_ID) == (i < 4 ? 8 : 7));
	}

	/* Short control frames have no sequence number. */
	f = (struct gj_tx_frame) {
		.data = cts, .len = sizeof(cts), .rate = { GJ_MOD_CCK, 0, 1 },
	};
	CHECK(!gj_tx_describe_exact(desc, &f));
	CHECK(field(desc, SW_SEQ) == 0 && field(desc, RATE_ID) == 8);

	/* Requests the radio cannot carry out are refused, not changed. */
	f.len = 9;
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.len = sizeof(cts);
	f.bw = GJ_BW_40;
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.bw = GJ_BW_20;
	f.short_gi = true;
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.short_gi = false;
	f.retries = 64;
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.retries = 0;
	f.rate = (struct gj_rate) { GJ_MOD_HT, 16, 1 };
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.rate = (struct gj_rate) { GJ_MOD_VHT, 0, 3 };
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f.rate = (struct gj_rate) { GJ_MOD_HT, 0, 1 };
	f.bw = GJ_BW_80;
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
	f = (struct gj_tx_frame) {
		.data = beacon, .len = 23, .rate = { GJ_MOD_OFDM, 0, 1 },
	};
	CHECK(gj_tx_describe_exact(desc, &f) == -EINVAL);
}

static void test_tx_page(void)
{
	u8 desc[GJ_TX_DESC_SIZE];

	gj_tx_describe_page(desc, 4096);
	CHECK(desc_checksum_ok(desc));
	CHECK(field(desc, TXPKTSIZE) == 4096 && field(desc, OFFSET) == 48);
	CHECK(field(desc, QSEL) == 16 && field(desc, LS) == 1);
}

static void test_firmware(void)
{
	static u8 file[64 + 108 + 208 + 58];
	struct gj_fw_image fw;

	memset(file, 0x11, sizeof(file));
	memset(file, 0, 64);
	file[4] = 30; file[6] = 20; file[7] = 1;
	put_le32(file + 0x20, 0x80200000);
	put_le32(file + 0x24, 100);
	put_le32(file + 0x30, 200);
	put_le32(file + 0x34, 50);
	put_le32(file + 0x38, 0x80100000);
	put_le32(file + 0x3c, 0x80030000);

	/* The third section exists only if the flag is set. */
	CHECK(gj_fw_parse(file, sizeof(file), &fw) == -EINVAL);
	CHECK(!gj_fw_parse(file, sizeof(file) - 58, &fw) && fw.count == 2);
	file[0x18] = 0x10;
	CHECK(!gj_fw_parse(file, sizeof(file), &fw) && fw.count == 3);
	CHECK(fw.version == 30 && fw.subversion == 20 && fw.subindex == 1);
	CHECK(fw.sections[0].addr == 0x200000 && fw.sections[0].len == 108);
	CHECK(fw.sections[1].addr == 0x030000 && fw.sections[1].len == 208);
	CHECK(fw.sections[2].addr == 0x100000 && fw.sections[2].len == 58);
	CHECK(fw.sections[2].data == file + 64 + 108 + 208);

	CHECK(gj_fw_parse(file, sizeof(file) - 1, &fw) == -EINVAL);
	CHECK(gj_fw_parse(file, 63, &fw) == -EINVAL);
	CHECK(gj_fw_parse(file, 64, &fw) == -EINVAL);
	/* A size that wraps around to 0 must not pass, even if the rest fits. */
	file[0x18] = 0;
	put_le32(file + 0x24, 0xfffffff8);
	CHECK(gj_fw_parse(file, 64 + 208, &fw) == -EINVAL);
}

static void test_report_id(void)
{
	static const u8 data[30] = { 0x08, 0x02 };
	struct gj_tx_frame f = {
		.data = data, .len = sizeof(data), .report = true,
		.rate = { .mod = GJ_MOD_OFDM, .nss = 1 },
	};
	u8 plain[GJ_TX_DESC_SIZE], desc[GJ_TX_DESC_SIZE];
	int id, wrong = 0;

	CHECK(!gj_tx_describe_exact(plain, &f));
	for (id = 0; id < 4096; id++) {
		memcpy(desc, plain, sizeof(desc));
		/* The last one counts, and nothing else may change. */
		gj_tx_set_report_id(desc, 4095 - id);
		gj_tx_set_report_id(desc, id);
		wrong += !desc_checksum_ok(desc) ||
			 field(desc, SW_DEFINE) != (u32)id;
		memcpy(desc + 24, plain + 24, 2);
		memcpy(desc + 28, plain + 28, 2);
		wrong += !!memcmp(desc, plain, sizeof(desc));
	}
	CHECK(!wrong);
}

static void test_tx_command(void)
{
	u8 desc[GJ_TX_DESC_SIZE];

	/* The bytes that the in-kernel driver sends for such a command. */
	gj_tx_describe_command(desc, 32);
	CHECK(!memcmp(desc, "\x20\0\0\0\0\x13\0\0", 8));
	CHECK(desc[28] == 0x20 && desc[29] == 0x13);
	CHECK(desc_checksum_ok(desc));
}

static void test_reports(void)
{
	u8 ext[16] = { 0xff, 7, 0x0f }, plain[16] = { 0x03, 7 };
	struct gj_tx_report r;
	u32 len;

	ext[10] = 0xac;
	ext[12] = 5;
	CHECK(!gj_tx_parse_report(ext, sizeof(ext), &r));
	CHECK(r.report_id == 0xac && r.acked && r.retries == 5);
	ext[11] = 0x40;
	CHECK(!gj_tx_parse_report(ext, sizeof(ext), &r) && !r.acked);
	ext[11] = 0x80;
	CHECK(!gj_tx_parse_report(ext, sizeof(ext), &r) && !r.acked);

	plain[8] = 0x57;
	plain[4] = 0xc3;
	CHECK(!gj_tx_parse_report(plain, sizeof(plain), &r));
	CHECK(r.report_id == 0x54 && r.acked && r.retries == 3);
	plain[2] = 0x80;
	CHECK(!gj_tx_parse_report(plain, sizeof(plain), &r) && !r.acked);

	/* Other messages and short ones are not reports. */
	ext[2] = 0x0e;
	CHECK(gj_tx_parse_report(ext, sizeof(ext), &r));
	plain[0] = 0x04;
	CHECK(gj_tx_parse_report(plain, sizeof(plain), &r));
	ext[2] = 0x0f;
	plain[0] = 0x03;
	for (len = 0; len < 9; len++) {
		CHECK(gj_tx_parse_report(ext, len, &r));
		CHECK(len > 8 || gj_tx_parse_report(plain, len, &r));
	}
}

static void test_tx_data(void)
{
	u8 header[24] = { 0x88, 0x41, 0, 0, 0x02, 1, 2, 3, 4, 5 };
	struct gj_tx_data d = {
		.header = header, .len = 1500, .tid = 5, .station = 3,
		.rate_table = 9, .rate = { GJ_MOD_VHT, 9, 2 }, .bw = GJ_BW_80,
		.ldpc = true, .stbc = true, .rts = true, .cipher = GJ_TX_CCMP,
		.aggregate = 31, .density = 5, .report = true,
	};
	u8 desc[GJ_TX_DESC_SIZE], before[GJ_TX_DESC_SIZE];

	header[22] = 0x30; header[23] = 0x12;
	CHECK(!gj_tx_describe_data(desc, &d) && desc_checksum_ok(desc));
	CHECK(field(desc, TXPKTSIZE) == 1500 && field(desc, OFFSET) == 48);
	CHECK(field(desc, BMC) == 0 && field(desc, LS) == 1);
	CHECK(field(desc, MACID) == 3 && field(desc, QSEL) == 5);
	CHECK(field(desc, RATE_ID) == 9 && field(desc, SEC_TYPE) == 3);
	CHECK(field(desc, AGG_EN) == 1 && field(desc, AMPDU_DEN) == 5);
	CHECK(field(desc, MAX_AGG_NUM) == 31 && field(desc, SPE_RPT) == 1);
	/* The firmware chooses the rate, and the chip the duration. */
	CHECK(field(desc, USE_RATE) == 0 && field(desc, DISDATAFB) == 0);
	CHECK(field(desc, NAVUSEHDR) == 0 && field(desc, RTY_LMT_EN) == 0);
	CHECK(field(desc, DATARATE) == 0x3f && field(desc, DATA_BW) == 2);
	CHECK(field(desc, DATA_LDPC) == 1 && field(desc, DATA_STBC) == 1);
	CHECK(field(desc, USE_RTS) == 1 && field(desc, RTSRATE) == 8);
	CHECK(field(desc, RTS_SHORT) == 1 && field(desc, AGG_COUNT) == 0);
	CHECK(field(desc, SW_SEQ) == 0x123 && field(desc, EN_HWSEQ) == 0);

	/* The number of frames in the transfer changes nothing else. */
	memcpy(before, desc, sizeof(desc));
	gj_tx_set_count(desc, 3);
	CHECK(desc_checksum_ok(desc) && field(desc, AGG_COUNT) == 3);
	gj_tx_set_count(desc, 0);
	CHECK(!memcmp(before, desc, sizeof(desc)));
	gj_tx_set_report_id(desc, 60 << 2);
	CHECK(desc_checksum_ok(desc) && field(desc, SW_DEFINE) == 60 << 2);

	d = (struct gj_tx_data) {
		.header = header, .len = 100,
		.rate_table = GJ_RATE_TABLE_CCK, .rate = { GJ_MOD_CCK, 0, 1 },
		.fixed_rate = true,
	};
	header[4] = 0xff;
	CHECK(!gj_tx_describe_data(desc, &d) && desc_checksum_ok(desc));
	CHECK(field(desc, USE_RATE) == 1 && field(desc, DISDATAFB) == 1);
	CHECK(field(desc, AGG_EN) == 0 && field(desc, SEC_TYPE) == 0);
	CHECK(field(desc, BMC) == 1 && field(desc, USE_RTS) == 0);
	CHECK(field(desc, SPE_RPT) == 0 && field(desc, RATE_ID) == 8);

	d.len = 23;
	CHECK(gj_tx_describe_data(desc, &d) == -EINVAL);
	d.len = 11455;
	CHECK(gj_tx_describe_data(desc, &d) == -EINVAL);
	d.len = 11454;
	CHECK(!gj_tx_describe_data(desc, &d));
	d.tid = 8;
	CHECK(gj_tx_describe_data(desc, &d) == -EINVAL);
	d.tid = 0;
	d.rate.index = 4;
	CHECK(gj_tx_describe_data(desc, &d) == -EINVAL);
}

static void test_rate_event(void)
{
	/* VHT, two streams, MCS 9, short guard interval, station 7, 80 MHz */
	u8 event[9] = { 0x0c, 1, 0xbf, 7, 0, 0, 0, 0, 2 };
	struct gj_tx_rate_event r;

	CHECK(!gj_tx_parse_rate(event, 9, &r));
	CHECK(r.station == 7 && r.bw == GJ_BW_80 && r.short_gi);
	CHECK(r.rate.mod == GJ_MOD_VHT && r.rate.index == 9 && r.rate.nss == 2);
	event[8] = 1;
	event[2] = 0x04;
	CHECK(!gj_tx_parse_rate(event, 9, &r) && r.bw == GJ_BW_40);
	CHECK(r.rate.mod == GJ_MOD_OFDM && r.rate.index == 0 && !r.short_gi);
	CHECK(gj_tx_parse_rate(event, 8, &r) == -ENOENT);
	CHECK(gj_tx_parse_rate(event, 0, &r) == -ENOENT);
	event[2] = 0x7f;
	CHECK(gj_tx_parse_rate(event, 9, &r) == -EINVAL);
	event[0] = 0x03;
	CHECK(gj_tx_parse_rate(event, 9, &r) == -ENOENT);
}

static void test_rate_plan(void)
{
	struct gj_peer ac = {
		.is_5g = true, .legacy = 0xff0, .ht = 0xffff, .vht = { 10, 10 },
		.bw = GJ_BW_80, .short_gi = { true, true, true },
		.ldpc = true, .stbc = true,
	};
	struct gj_peer n = {
		.legacy = 0xfff, .ht = 0xffff, .bw = GJ_BW_20,
		.short_gi = { true },
	};
	struct gj_peer g = { .legacy = 0xfff }, b = { .legacy = 0x00f };
	struct gj_peer a = { .is_5g = true, .legacy = 0xff0 };
	struct gj_rate_plan p;
	unsigned int level;
	u32 msg[2];

	/* The masks are those that the in-kernel driver computes. */
	gj_ra_plan(&ac, 2, 0, &p);
	CHECK(p.table == 9 && p.rates == 0xfffff010 && p.vht && p.stbc);
	CHECK(p.highest.mod == GJ_MOD_VHT && p.highest.index == 9 &&
	      p.highest.nss == 2 && p.bw == GJ_BW_80 && p.short_gi && p.ldpc);
	gj_ra_message(&p, 5, true, msg);
	CHECK((msg[0] & 0xff) == 0x40 && (msg[0] >> 8 & 0xff) == 5);
	CHECK((msg[0] >> 16 & 0x1f) == 9 && (msg[0] >> 21 & 3) == 1);
	CHECK((msg[0] >> 23 & 1) == 1 && (msg[0] >> 24 & 3) == 2);
	CHECK((msg[0] >> 26 & 1) == 1 && (msg[0] >> 27 & 1) == 0);
	CHECK((msg[0] >> 28 & 3) == 1 && (msg[0] >> 30 & 1) == 1);
	CHECK(msg[1] == 0xfffff010);
	gj_ra_message(&p, 5, false, msg);
	CHECK((msg[0] >> 21 & 3) == 0 && (msg[0] >> 27 & 1) == 1);

	gj_ra_plan(&ac, 1, 0, &p);
	CHECK(p.table == 10 && p.rates == 0x003ff010 && !p.stbc);
	CHECK(p.highest.index == 9 && p.highest.nss == 1);
	ac.vht[0] = 8;
	ac.vht[1] = 0;
	gj_ra_plan(&ac, 2, 0, &p);
	CHECK(p.rates == 0x000ff010 && p.highest.index == 7);

	gj_ra_plan(&n, 2, 0, &p);
	CHECK(p.table == 2 && p.rates == 0x0ffff015 && !p.vht && p.short_gi);
	CHECK(p.highest.mod == GJ_MOD_HT && p.highest.index == 15 &&
	      p.highest.nss == 2);
	n.bw = GJ_BW_40;
	gj_ra_plan(&n, 1, 0, &p);
	CHECK(p.table == 1 && p.rates == 0x000ff015 && !p.short_gi);

	gj_ra_plan(&g, 2, 0, &p);
	CHECK(p.table == 6 && p.rates == 0xff5 && !p.ldpc && !p.stbc);
	CHECK(p.highest.mod == GJ_MOD_OFDM && p.highest.index == 7);
	gj_ra_plan(&a, 2, 0, &p);
	CHECK(p.table == GJ_RATE_TABLE_OFDM && p.rates == 0xff0);
	for (level = 0; level < 10; level++) {
		gj_ra_plan(&b, 2, level, &p);
		CHECK(p.table == GJ_RATE_TABLE_CCK && p.rates == 0xf);
		CHECK(p.highest.mod == GJ_MOD_CCK && p.highest.index == 3);
		gj_ra_plan(&g, 2, level, &p);
		CHECK(p.rates & 0x800);
		gj_ra_plan(&n, 2, level, &p);
		CHECK(p.rates >> 19);
	}
	gj_ra_plan(&n, 2, 5, &p);
	CHECK(p.rates == (0x0ffff015 & ~0xf0ffu));

	/* A signal near a limit stays where it was. */
	CHECK(gj_ra_level(0, 0) == 0 && gj_ra_level(0, 100) == 6);
	CHECK(gj_ra_level(0, 20) == 0 && gj_ra_level(0, 22) == 0);
	CHECK(gj_ra_level(0, 23) == 1 && gj_ra_level(1, 20) == 1);
	CHECK(gj_ra_level(1, 19) == 0 && gj_ra_level(6, 50) == 6);
	CHECK(gj_ra_level(6, 49) == 5 && gj_ra_level(5, 52) == 5);
}

static void test_gain(void)
{
	struct gj_gain g;
	int i;

	/* Quiet: as sensitive as possible, but no lower. */
	gj_gain_start(&g, 0x20);
	CHECK(gj_gain_next(&g, 0, 0) == 0x1e);
	for (i = 0; i < 10; i++)
		gj_gain_next(&g, 0, 0);
	CHECK(g.history[0] == GJ_GAIN_MIN);
	/* Noise: less sensitive, but only up to a limit. */
	CHECK(gj_gain_next(&g, 0, 6000) == GJ_GAIN_MIN + 2);
	for (i = 0; i < 20; i++)
		gj_gain_next(&g, 0, 6000);
	CHECK(g.history[0] == 0x2a);

	/* Connected: the signal decides the limits. */
	gj_gain_start(&g, 0x20);
	CHECK(gj_gain_next(&g, 60, 0) == 60);
	for (i = 0; i < 20; i++)
		gj_gain_next(&g, 60, 1000);
	CHECK(g.history[0] == 60 + 15);
	gj_gain_start(&g, 0x20);
	CHECK(gj_gain_next(&g, 90, 0) == 0x40);
	for (i = 0; i < 20; i++)
		gj_gain_next(&g, 90, 1000);
	CHECK(g.history[0] == 0x40 + 15);
	/* It follows at once when the signal gets weaker. */
	CHECK(gj_gain_next(&g, 30, 0) == 30 + 15);
	CHECK(gj_gain_next(&g, 10, 0) == GJ_GAIN_MIN + 15);

	/* Up and down again and again: leave it alone for a while. */
	gj_gain_start(&g, 0x30);
	g.last_signal = 40;
	for (i = 0; i < 4 && !g.resting; i++)
		gj_gain_next(&g, 40, i % 2 ? 1000 : 0);
	CHECK(!g.resting && g.trend == 5);
	i = g.history[0];
	CHECK(gj_gain_next(&g, 40, 0) == i && g.resting);
	CHECK(gj_gain_next(&g, 43, 5000) == i && g.resting);
	CHECK(gj_gain_next(&g, 44, 5000) == i + 2 && !g.resting);
	for (i = 0; i < 4; i++)
		g.alarms[i] = i % 2 ? 0 : 1000;
	g.trend = 5;
	g.history[0] = g.history[2] = 50;
	g.history[1] = g.history[3] = 48;
	for (i = 0; i < 21; i++)
		CHECK(gj_gain_next(&g, 44, 0) == 50 && g.resting);
	CHECK(gj_gain_next(&g, 44, 0) == 48 && !g.resting);
}

static void test_heat(void)
{
	struct gj_heat h;
	u8 amplifier;
	u16 scale;
	int i;

	gj_heat_start(&h, 30);
	CHECK(gj_heat_correction(&h, 0, false) == 0 && !gj_heat_has_drifted(&h));
	gj_heat_add(&h, 30);
	CHECK(gj_heat_now(&h) == 30 && gj_heat_correction(&h, 0, true) == 0);
	for (i = 0; i < 60; i++)
		gj_heat_add(&h, 40);
	CHECK(gj_heat_now(&h) == 39 || gj_heat_now(&h) == 40);
	gj_heat_start(&h, 30);
	gj_heat_add(&h, 37);
	CHECK(!gj_heat_has_drifted(&h));
	gj_heat_start(&h, 30);
	gj_heat_add(&h, 38);
	CHECK(gj_heat_has_drifted(&h));
	CHECK(gj_heat_correction(&h, 0, false) == 4);
	CHECK(gj_heat_correction(&h, 1, false) == 4);
	CHECK(gj_heat_correction(&h, 0, true) == 6);
	h.calibrated = 38;
	CHECK(!gj_heat_has_drifted(&h));
	gj_heat_start(&h, 30);
	gj_heat_add(&h, 20);
	CHECK(gj_heat_has_drifted(&h));
	CHECK(gj_heat_correction(&h, 0, false) == -4);
	CHECK(gj_heat_correction(&h, 1, true) == -8);
	/* Far outside the table */
	gj_heat_start(&h, 1);
	gj_heat_add(&h, 63);
	CHECK(gj_heat_correction(&h, 0, false) == 15);
	CHECK(gj_heat_correction(&h, 1, false) == 13);
	CHECK(gj_heat_correction(&h, 0, true) == 23);
	/* Without a reading from the factory there is nothing to compare with. */
	gj_heat_start(&h, GJ_HEAT_NOT_CALIBRATED);
	gj_heat_add(&h, 10);
	CHECK(gj_heat_correction(&h, 0, true) == 0 && !gj_heat_has_drifted(&h));

	gj_heat_divide(0, 10, 24, &amplifier, &scale);
	CHECK(amplifier == 0 && scale == 0x200);
	gj_heat_divide(6, 10, 24, &amplifier, &scale);
	CHECK(amplifier == 6 && scale == 0x200);
	gj_heat_divide(6, 4, 24, &amplifier, &scale);
	CHECK(amplifier == 4 && scale == 0x23e);
	gj_heat_divide(23, 60, 24, &amplifier, &scale);
	CHECK(amplifier == 15 && scale == 0x32b);
	gj_heat_divide(23, 0, 24, &amplifier, &scale);
	CHECK(amplifier == 0 && scale == 0x38e);
	gj_heat_divide(23, 0, 36, &amplifier, &scale);
	CHECK(amplifier == 0 && scale == 0x3fe);
	gj_heat_divide(-3, 60, 24, &amplifier, &scale);
	CHECK(amplifier == 0 && scale == 0x1af);
	gj_heat_divide(-22, 60, 5, &amplifier, &scale);
	CHECK(amplifier == 0 && scale == 0x081);
	CHECK(gj_heat_find_scale(0x200) == 24 && gj_heat_find_scale(0x3fe) == 36);
	CHECK(gj_heat_find_scale(0x201) == 24);
}

static void test_chan(void)
{
	/* primary, offset to center, width, center, 40 MHz half, position */
	static const struct {
		int primary, offset, bw, center, center_40, sub;
	} good[] = {
		{ 1, 0, GJ_BW_20, 1, 1, GJ_SUB_NONE },
		{ 14, 0, GJ_BW_20, 14, 14, GJ_SUB_NONE },
		{ 6, 10, GJ_BW_40, 8, 8, GJ_SUB_LOWER },
		{ 11, -10, GJ_BW_40, 9, 9, GJ_SUB_UPPER },
		{ 36, 10, GJ_BW_40, 38, 38, GJ_SUB_LOWER },
		{ 36, 30, GJ_BW_80, 42, 38, GJ_SUB_LOWEST },
		{ 40, 10, GJ_BW_80, 42, 38, GJ_SUB_LOWER },
		{ 44, -10, GJ_BW_80, 42, 46, GJ_SUB_UPPER },
		{ 48, -30, GJ_BW_80, 42, 46, GJ_SUB_UPMOST },
		{ 144, -30, GJ_BW_80, 138, 142, GJ_SUB_UPMOST },
	}, bad[] = {
		{ .primary = 1, .offset = 10, .bw = GJ_BW_20 },
		{ .primary = 6, .offset = 0, .bw = GJ_BW_40 },
		{ .primary = 6, .offset = 30, .bw = GJ_BW_40 },
		{ .primary = 6, .offset = 30, .bw = GJ_BW_80 },
		{ .primary = 36, .offset = 20, .bw = GJ_BW_80 },
		{ .primary = 36, .offset = 0, .bw = GJ_BW_80 },
		{ .primary = 36, .offset = 0, .bw = 3 },
	};
	struct gj_chan c;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(good); i++) {
		CHECK(!gj_chan_init(&c, good[i].primary, good[i].offset,
				    good[i].bw));
		CHECK(c.primary == good[i].primary &&
		      (int)c.bw == good[i].bw);
		CHECK(c.center == good[i].center);
		CHECK(c.center_40 == good[i].center_40);
		CHECK((int)c.sub == good[i].sub);
		CHECK(c.is_5g == (good[i].primary > 14));
	}
	for (i = 0; i < ARRAY_SIZE(bad); i++)
		CHECK(gj_chan_init(&c, bad[i].primary, bad[i].offset,
				   bad[i].bw));
}

static void test_chan_label(void)
{
	struct gj_chan_label l = { .uncertain = false };

	gj_chan_init(&l.before, 1, 0, GJ_BW_20);
	gj_chan_init(&l.now, 36, 30, GJ_BW_80);
	/* Well after a change, the channel is known. */
	CHECK(gj_chan_of_frame(&l, 0) == 36);
	CHECK(gj_chan_of_frame(&l, 1) == 36);

	/* During it, only the number in the frame can tell. */
	l.uncertain = true;
	CHECK(gj_chan_of_frame(&l, 1) == 1);
	CHECK(gj_chan_of_frame(&l, 36) == 36);
	CHECK(gj_chan_of_frame(&l, 38) == 36);
	CHECK(gj_chan_of_frame(&l, 42) == 36);
	CHECK(!gj_chan_of_frame(&l, 0));
	CHECK(!gj_chan_of_frame(&l, 6));

	/* The same primary channel with a new width is not a doubt. */
	gj_chan_init(&l.before, 36, 0, GJ_BW_20);
	CHECK(gj_chan_of_frame(&l, 0) == 36);
	/* Two channels in the same 80 MHz are told apart by the primary. */
	gj_chan_init(&l.before, 48, -30, GJ_BW_80);
	CHECK(gj_chan_of_frame(&l, 48) == 48);
	CHECK(gj_chan_of_frame(&l, 36) == 36);
	CHECK(!gj_chan_of_frame(&l, 42));
}

static void test_clock(void)
{
	struct gj_rx_clock c = { 0 };

	CHECK(gj_rx_extend_time(&c, 5000) == 5000);
	CHECK(gj_rx_extend_time(&c, 4990) == 4990);	/* out of order */
	CHECK(gj_rx_extend_time(&c, 6000) == 6000);
	CHECK(gj_rx_extend_time(&c, 0x80000000) == 0x80000000);
	CHECK(gj_rx_extend_time(&c, 0xfffffff0) == 0xfffffff0);
	CHECK(gj_rx_extend_time(&c, 0x10) == 0x100000010ull);
	CHECK(gj_rx_extend_time(&c, 0xfffffff8) == 0xfffffff8);
	CHECK(gj_rx_extend_time(&c, 0x20) == 0x100000020ull);
	/* A quiet hour is not taken for a step back. */
	CHECK(gj_rx_extend_time(&c, 3600u * 1000000) ==
	      0x100000000ull + 3600u * 1000000);

	/* Never below zero when the first frames are out of order. */
	c = (struct gj_rx_clock) { 0 };
	CHECK(gj_rx_extend_time(&c, 100) == 100);
	CHECK(gj_rx_extend_time(&c, 0xffffff00) <= 0xffffff00);
}

/* Calibration as in the simulated adapter in tests/vm. */
static const u8 power_cal[42] = {
	0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x2b, 0x2c, 0x2d, 0x2e,
	0x1e, 0xf2, 0xee, 0xee, 0xee, 0xee, 0xee,
	0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
	0x2a, 0x2b, 0x2c, 0x2d,
	0x2f, 0xe1, 0xee, 0xee, 0xee, 0xee, 0x1e, 0xd2, 0xee, 0xee,
};

static void test_power(void)
{
	/* What the in-kernel driver writes on channel 1 with ETSI limits. */
	static const u32 channel_1[] = {
		0x20202020, 0x2a2a2a2a, 0x282a2a2a, 0x2f2f2f2f, 0x2b2d2f2f,
		0x25252525, 0x25252525,
	};
	static const u8 list[] = { 1, 6, 11, 13, 14, 36, 64, 100, 144, 149,
				   165 };
	int region, cap, above = 0, looser = 0, rising = 0, wrong = 0;
	u8 index[GJ_POWER_RATES], strict[GJ_POWER_RATES];
	struct gj_efuse ef = { .rfe_type = 3 };
	struct gj_power power;
	struct gj_chan chan;
	unsigned int i, r, path;

	memcpy(ef.power[0], power_cal, sizeof(power_cal));
	memcpy(ef.power[1], power_cal, sizeof(power_cal));
	gj_power_init(&power, &ef, gj_8822b_rfe_tables(3));
	gj_chan_init(&chan, 1, 0, GJ_BW_20);
	gj_power_compute(&power, 0, &chan, GJ_REGION_ETSI, 40, index);
	for (i = 0; i < ARRAY_SIZE(channel_1); i++)
		CHECK(get_unaligned_le32(index + i * 4) == channel_1[i]);

	for (i = 0; i < ARRAY_SIZE(list); i++) {
		gj_chan_init(&chan, list[i], 0, GJ_BW_20);
		for (path = 0; path < 2; path++) {
			gj_power_compute(&power, path, &chan,
					 GJ_REGION_UNKNOWN, GJ_POWER_NO_CAP,
					 strict);
			for (region = 0; region < 3; region++) {
				u8 last[GJ_POWER_RATES] = { 0 };

				for (cap = 0; cap <= 60; cap += 2) {
					gj_power_compute(&power, path, &chan,
							 region, cap, index);
					for (r = 0; r < sizeof(index); r++) {
						above += index[r] > 63;
						rising += index[r] < last[r];
					}
					memcpy(last, index, sizeof(last));
				}
				gj_power_compute(&power, path, &chan, region,
						 GJ_POWER_NO_CAP, index);
				for (r = 0; r < sizeof(index); r++) {
					looser += strict[r] > index[r];
					wrong += index[r] < last[r];
				}
			}
		}
	}
	CHECK(!above);		/* the field has 6 bits */
	CHECK(!rising);		/* a higher limit never gives less power */
	CHECK(!looser);		/* unknown country: the strictest limit */
	CHECK(!wrong);

	/* An adapter without calibration gets a moderate, legal value. */
	memset(ef.power, 0xff, sizeof(ef.power));
	gj_power_init(&power, &ef, gj_8822b_rfe_tables(3));
	gj_chan_init(&chan, 1, 0, GJ_BW_20);
	gj_power_compute(&power, 0, &chan, GJ_REGION_ETSI, 40, index);
	for (r = 0; r < 0x1c; r++)
		CHECK(index[r] > 0 && index[r] < 63);
}

int main(void)
{
	test_aggregate();
	test_unknown_strength();
	test_subchannels();
	test_bad_entries();
	test_rates();
	test_efuse();
	test_tx_exact();
	test_tx_page();
	test_report_id();
	test_tx_command();
	test_reports();
	test_tx_data();
	test_rate_event();
	test_rate_plan();
	test_gain();
	test_heat();
	test_chan();
	test_chan_label();
	test_clock();
	test_power();
	test_firmware();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}

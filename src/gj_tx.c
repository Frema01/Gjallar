// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Transmit descriptors for RTL8822B.
 *
 * The layout is a hardware fact documented by the rtw88 driver, Copyright(c)
 * 2018-2019 Realtek Corporation. The retry fields are documented by Realtek's
 * own 88x2bu driver.
 */
#include "gj_ra.h"
#include "gj_tx.h"

#define W0_LEN			GENMASK(15, 0)
#define W0_OFFSET		GENMASK(23, 16)
#define W0_GROUP_ADDRESSED	BIT(24)
#define W0_LAST_SEGMENT		BIT(26)
#define W1_STATION		GENMASK(7, 0)
#define W1_QUEUE		GENMASK(12, 8)
#define W1_RATE_TABLE		GENMASK(20, 16)
#define W1_CIPHER		GENMASK(23, 22)
#define W2_AGGREGATE		BIT(12)
#define W2_REPORT		BIT(19)
#define W2_DENSITY		GENMASK(22, 20)
#define W3_FIXED_RATE		BIT(8)
#define W3_NO_RATE_FALLBACK	BIT(10)
#define W3_RTS			BIT(12)
#define W3_KEEP_DURATION	BIT(15)
#define W3_MAX_AGGREGATE	GENMASK(21, 17)
#define W4_RATE			GENMASK(6, 0)
#define W4_LIMIT_RETRIES	BIT(17)
#define W4_RETRIES		GENMASK(23, 18)
#define W4_RTS_RATE		GENMASK(28, 24)
#define W5_SHORT_GI		BIT(4)
#define W5_BANDWIDTH		GENMASK(6, 5)
#define W5_LDPC			BIT(7)
#define W5_STBC			GENMASK(9, 8)
#define W5_RTS_SHORT		BIT(12)
#define W6_REPORT_ID		GENMASK(11, 0)
#define W7_CHECKSUM		GENMASK(15, 0)
#define W7_FRAME_COUNT		GENMASK(31, 24)
#define W9_SEQUENCE		GENMASK(23, 12)

#define RATE_24M		8
#define CHECKSUM_BYTES		32

/* Reports come in two layouts, depending on the firmware. */
#define EVENT_REPORT		0x03
#define EVENT_RATE		0x0c
#define EVENT_EXTENDED		0xff
#define EXTENDED_REPORT		0x0f
#define REPORT_ID		GENMASK(7, 2)
#define REPORT_FAILED		GENMASK(7, 6)	/* too old, too many retries */
#define REPORT_RETRIES		GENMASK(5, 0)
#define RATE_NUMBER		GENMASK(6, 0)
#define RATE_SHORT_GI		BIT(7)

/* 802.11 header */
#define FC_TYPE			GENMASK(3, 2)
#define FC_TYPE_CONTROL		1
#define ADDR1_OFFSET		4
#define SEQ_OFFSET		22
#define MIN_HEADER_LEN		10	/* ACK and CTS */
#define MIN_SEQ_HEADER_LEN	24
#define MAX_FRAME_LEN		11454

static void write_desc(u8 *desc, u32 w[GJ_TX_DESC_SIZE / 4])
{
	u32 sum = 0;
	int i;

	/* The first 32 bytes, read as 16-bit words, must add up to 0 by XOR. */
	for (i = 0; i < CHECKSUM_BYTES / 4; i++)
		sum ^= w[i];
	w[7] |= FIELD_PREP(W7_CHECKSUM, (sum ^ sum >> 16) & 0xffff);

	for (i = 0; i < GJ_TX_DESC_SIZE / 4; i++)
		put_unaligned_le32(w[i], desc + i * 4);
}

int gj_tx_describe_exact(u8 desc[GJ_TX_DESC_SIZE],
			 const struct gj_tx_frame *frame)
{
	u32 w[GJ_TX_DESC_SIZE / 4] = { 0 };
	u32 type, seq = 0;
	u8 hw_rate;
	int ret;

	if (frame->len < MIN_HEADER_LEN || frame->len > MAX_FRAME_LEN)
		return -EINVAL;
	if (frame->retries > GJ_TX_MAX_RETRIES)
		return -EINVAL;
	/* CCK and OFDM have one bandwidth and no optional features. */
	if ((frame->rate.mod == GJ_MOD_CCK || frame->rate.mod == GJ_MOD_OFDM) &&
	    (frame->bw != GJ_BW_20 || frame->short_gi || frame->ldpc ||
	     frame->stbc))
		return -EINVAL;
	if (frame->rate.mod == GJ_MOD_HT && frame->bw == GJ_BW_80)
		return -EINVAL;
	ret = gj_rate_encode(&frame->rate, &hw_rate);
	if (ret)
		return ret;

	type = FIELD_GET(FC_TYPE, frame->data[0]);
	if (type != FC_TYPE_CONTROL) {
		if (frame->len < MIN_SEQ_HEADER_LEN)
			return -EINVAL;
		seq = get_unaligned_le16(frame->data + SEQ_OFFSET) >> 4;
	}

	w[0] = FIELD_PREP(W0_LEN, frame->len) |
	       FIELD_PREP(W0_OFFSET, GJ_TX_DESC_SIZE) | W0_LAST_SEGMENT;
	if (frame->data[ADDR1_OFFSET] & 1)
		w[0] |= W0_GROUP_ADDRESSED;

	w[1] = FIELD_PREP(W1_QUEUE, GJ_TX_QUEUE_MGMT) |
	       FIELD_PREP(W1_RATE_TABLE, frame->rate.mod == GJ_MOD_CCK ?
					 GJ_RATE_TABLE_CCK :
					 GJ_RATE_TABLE_OFDM);

	w[3] = W3_FIXED_RATE | W3_NO_RATE_FALLBACK;
	if (!frame->set_duration)
		w[3] |= W3_KEEP_DURATION;

	w[4] = FIELD_PREP(W4_RATE, hw_rate) | W4_LIMIT_RETRIES |
	       FIELD_PREP(W4_RETRIES, frame->retries);

	w[5] = FIELD_PREP(W5_BANDWIDTH, frame->bw);
	if (frame->short_gi)
		w[5] |= W5_SHORT_GI;
	if (frame->ldpc)
		w[5] |= W5_LDPC;
	if (frame->stbc)
		w[5] |= FIELD_PREP(W5_STBC, 1);

	if (frame->report)
		w[2] = W2_REPORT;

	/*
	 * The chip can also number the frames itself (bit 15 in word 8). That
	 * would replace the number chosen by the sender, so it stays off.
	 */
	w[9] = FIELD_PREP(W9_SEQUENCE, seq);

	write_desc(desc, w);
	return 0;
}

int gj_tx_describe_data(u8 desc[GJ_TX_DESC_SIZE],
			const struct gj_tx_data *data)
{
	u32 w[GJ_TX_DESC_SIZE / 4] = { 0 };
	u8 hw_rate;
	int ret;

	if (data->len < MIN_SEQ_HEADER_LEN || data->len > MAX_FRAME_LEN ||
	    data->tid > 7)
		return -EINVAL;
	ret = gj_rate_encode(&data->rate, &hw_rate);
	if (ret)
		return ret;

	w[0] = FIELD_PREP(W0_LEN, data->len) |
	       FIELD_PREP(W0_OFFSET, GJ_TX_DESC_SIZE) | W0_LAST_SEGMENT;
	if (data->header[ADDR1_OFFSET] & 1)
		w[0] |= W0_GROUP_ADDRESSED;

	w[1] = FIELD_PREP(W1_STATION, data->station) |
	       FIELD_PREP(W1_QUEUE, data->tid) |
	       FIELD_PREP(W1_RATE_TABLE, data->rate_table) |
	       FIELD_PREP(W1_CIPHER, data->cipher);

	if (data->aggregate) {
		w[2] = W2_AGGREGATE | FIELD_PREP(W2_DENSITY, data->density);
		w[3] = FIELD_PREP(W3_MAX_AGGREGATE, data->aggregate);
	}
	if (data->report)
		w[2] |= W2_REPORT;
	if (data->fixed_rate)
		w[3] |= W3_FIXED_RATE | W3_NO_RATE_FALLBACK;

	w[4] = FIELD_PREP(W4_RATE, hw_rate);
	/* The firmware decides about the short guard interval. */
	w[5] = FIELD_PREP(W5_BANDWIDTH, data->bw);
	if (data->ldpc)
		w[5] |= W5_LDPC;
	if (data->stbc)
		w[5] |= FIELD_PREP(W5_STBC, 1);
	if (data->rts) {
		w[3] |= W3_RTS;
		w[4] |= FIELD_PREP(W4_RTS_RATE, RATE_24M);
		w[5] |= W5_RTS_SHORT;
	}

	w[9] = FIELD_PREP(W9_SEQUENCE,
			  get_unaligned_le16(data->header + SEQ_OFFSET) >> 4);

	write_desc(desc, w);
	return 0;
}

/* Change one field of a finished descriptor. */
static void change_desc(u8 *desc, unsigned int word, u32 mask, u32 val)
{
	u32 w[GJ_TX_DESC_SIZE / 4];
	int i;

	for (i = 0; i < GJ_TX_DESC_SIZE / 4; i++)
		w[i] = get_unaligned_le32(desc + i * 4);
	w[word] = (w[word] & ~mask) | val;
	w[7] &= ~W7_CHECKSUM;
	write_desc(desc, w);
}

void gj_tx_set_count(u8 desc[GJ_TX_DESC_SIZE], u8 count)
{
	change_desc(desc, 7, W7_FRAME_COUNT, FIELD_PREP(W7_FRAME_COUNT, count));
}

void gj_tx_set_report_id(u8 desc[GJ_TX_DESC_SIZE], u16 report_id)
{
	change_desc(desc, 6, W6_REPORT_ID, FIELD_PREP(W6_REPORT_ID, report_id));
}

void gj_tx_describe_page(u8 desc[GJ_TX_DESC_SIZE], u16 len)
{
	u32 w[GJ_TX_DESC_SIZE / 4] = { 0 };

	w[0] = FIELD_PREP(W0_LEN, len) |
	       FIELD_PREP(W0_OFFSET, GJ_TX_DESC_SIZE) | W0_LAST_SEGMENT;
	w[1] = FIELD_PREP(W1_QUEUE, GJ_TX_QUEUE_BEACON);
	write_desc(desc, w);
}

/* The offset is left out, as it is in the rtw88 driver. */
void gj_tx_describe_command(u8 desc[GJ_TX_DESC_SIZE], u16 len)
{
	u32 w[GJ_TX_DESC_SIZE / 4] = { 0 };

	w[0] = FIELD_PREP(W0_LEN, len);
	w[1] = FIELD_PREP(W1_QUEUE, GJ_TX_QUEUE_COMMAND);
	write_desc(desc, w);
}

int gj_tx_parse_report(const u8 *event, u32 len, struct gj_tx_report *report)
{
	if (len >= 9 && event[0] == EVENT_REPORT) {
		report->report_id = event[8] & REPORT_ID;
		report->acked = !(event[2] & REPORT_FAILED);
		report->retries = event[4] & REPORT_RETRIES;
		return 0;
	}
	if (len >= 13 && event[0] == EVENT_EXTENDED &&
	    event[2] == EXTENDED_REPORT) {
		report->report_id = event[10] & REPORT_ID;
		report->acked = !(event[11] & REPORT_FAILED);
		report->retries = event[12] & REPORT_RETRIES;
		return 0;
	}
	return -ENOENT;
}

int gj_tx_parse_rate(const u8 *event, u32 len, struct gj_tx_rate_event *rate)
{
	if (len < 9 || event[0] != EVENT_RATE)
		return -ENOENT;
	if (gj_rate_decode(event[2] & RATE_NUMBER, &rate->rate))
		return -EINVAL;
	rate->short_gi = event[2] & RATE_SHORT_GI;
	rate->station = event[3];
	rate->bw = event[8] == 2 ? GJ_BW_80 : event[8] == 1 ? GJ_BW_40 :
		   GJ_BW_20;
	return 0;
}

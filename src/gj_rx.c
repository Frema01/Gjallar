// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Parser for aggregated receive buffers from RTL8822B.
 *
 * Each entry in a buffer is laid out as
 *
 *   descriptor (24) | shift (0-3) | PHY status (0 or 32) | data | padding
 *
 * and the next entry starts on an 8-byte boundary.
 *
 * The descriptor and PHY status layouts are hardware facts documented by the
 * rtw88 driver, Copyright(c) 2018-2019 Realtek Corporation. The channel, LDPC
 * and STBC fields are documented by Realtek's own 88x2bu driver.
 */
#include "gj_rx.h"

#define W0_LEN			GENMASK(13, 0)
#define W0_FCS_ERROR		BIT(14)
#define W0_PHY_STATUS_UNITS	GENMASK(19, 16)	/* in units of 8 bytes */
#define W0_CIPHER		GENMASK(22, 20)
#define W0_SHIFT		GENMASK(25, 24)
#define W0_HAS_PHY_STATUS	BIT(26)
#define W0_NOT_DECRYPTED	BIT(27)
#define W2_FW_EVENT		BIT(28)
#define W3_RATE			GENMASK(6, 0)
#define W4_BANDWIDTH		GENMASK(5, 4)

#define PHY0_PAGE		GENMASK(3, 0)
#define PHY0_POWER_A		GENMASK(15, 8)
#define PHY0_POWER_B		GENMASK(23, 16)
#define PHY1_SUBCHAN_LEGACY	GENMASK(11, 8)
#define PHY1_SUBCHAN_HT		GENMASK(15, 12)
#define PHY1_CHANNEL		GENMASK(23, 16)
#define PHY1_LDPC		BIT(29)
#define PHY1_STBC		BIT(30)
#define PHY3_RF_MODE		GENMASK(29, 28)

#define PHY_PAGE_CCK		0
#define PHY_PAGE_OFDM		1
#define PHY_POWER_OFFSET	110

#define ONE_SECOND_US		1000000u

static enum gj_bandwidth decode_bandwidth(u32 hw_bw)
{
	switch (hw_bw) {
	case 1:
		return GJ_BW_40;
	case 2:
		return GJ_BW_80;
	default:
		return GJ_BW_20;
	}
}

/*
 * Now and then the chip gives 0xff for a frame that it received well. That is
 * no strength, and nothing that arrives through the air is above 0 dBm.
 */
static void decode_power(struct gj_rx_entry *entry, unsigned int chain, u32 raw)
{
	s8 dbm;

	if (raw > PHY_POWER_OFFSET)
		return;
	dbm = (int)raw - PHY_POWER_OFFSET;
	if (!entry->chains || dbm > entry->signal_dbm)
		entry->signal_dbm = dbm;
	entry->chain_dbm[chain] = dbm;
	entry->chains |= BIT(chain);
}

static void parse_phy_status(const u8 *phy, struct gj_rx_entry *entry)
{
	u32 w0 = get_unaligned_le32(phy);
	u32 w1 = get_unaligned_le32(phy + 4);
	u32 w3 = get_unaligned_le32(phy + 12);
	u32 subchan;

	switch (FIELD_GET(PHY0_PAGE, w0)) {
	case PHY_PAGE_CCK:
		/* CCK is received on antenna A only and is always 20 MHz. */
		decode_power(entry, 0, FIELD_GET(PHY0_POWER_A, w0));
		entry->bw = GJ_BW_20;
		entry->channel = FIELD_GET(PHY1_CHANNEL, w1);
		break;
	case PHY_PAGE_OFDM:
		decode_power(entry, 0, FIELD_GET(PHY0_POWER_A, w0));
		decode_power(entry, 1, FIELD_GET(PHY0_POWER_B, w0));
		entry->channel = FIELD_GET(PHY1_CHANNEL, w1);

		if (entry->rate.mod == GJ_MOD_HT || entry->rate.mod == GJ_MOD_VHT) {
			subchan = FIELD_GET(PHY1_SUBCHAN_HT, w1);
			entry->ldpc = w1 & PHY1_LDPC;
			entry->stbc = w1 & PHY1_STBC;
		} else {
			subchan = FIELD_GET(PHY1_SUBCHAN_LEGACY, w1);
		}

		/* 0 means the full width the radio is tuned to. */
		if (subchan == 0)
			entry->bw = decode_bandwidth(FIELD_GET(PHY3_RF_MODE, w3));
		else if (subchan <= 8)
			entry->bw = GJ_BW_20;
		else if (subchan <= 12)
			entry->bw = GJ_BW_40;
		else
			entry->bw = GJ_BW_80;
		break;
	default:
		/* Unknown page: deliver the frame without signal data. */
		break;
	}
}

enum gj_rx_result gj_rx_next(const u8 *buf, u32 len, u32 *pos,
			     struct gj_rx_entry *entry)
{
	u32 left, w0, w2, w3, w4, phy_len, shift, offset, size;
	const u8 *desc;

	memset(entry, 0, sizeof(*entry));

	if (*pos >= len || len - *pos < GJ_RX_DESC_SIZE)
		return GJ_RX_END;

	left = len - *pos;
	desc = buf + *pos;
	w0 = get_unaligned_le32(desc);
	w2 = get_unaligned_le32(desc + 8);
	w3 = get_unaligned_le32(desc + 12);
	w4 = get_unaligned_le32(desc + 16);

	entry->len = FIELD_GET(W0_LEN, w0);
	phy_len = FIELD_GET(W0_PHY_STATUS_UNITS, w0) * 8;
	shift = FIELD_GET(W0_SHIFT, w0);
	offset = GJ_RX_DESC_SIZE + shift + phy_len;
	size = offset + entry->len;

	/* A wrong size means the start of the next entry is unknown too. */
	if (!entry->len || entry->len > GJ_RX_MAX_FRAME || size > left) {
		*pos = len;
		return GJ_RX_CORRUPT;
	}

	entry->data = desc + offset;
	size = (size + 7) & ~7u;
	*pos += size < left ? size : left;

	if (w2 & W2_FW_EVENT)
		return GJ_RX_FW_EVENT;

	if (entry->len <= GJ_RX_FCS_SIZE)
		return GJ_RX_SKIP;
	if (phy_len && phy_len != GJ_RX_PHY_STATUS_SIZE)
		return GJ_RX_SKIP;
	if ((w0 & W0_HAS_PHY_STATUS) && !phy_len)
		return GJ_RX_SKIP;
	if (gj_rate_decode(FIELD_GET(W3_RATE, w3), &entry->rate))
		return GJ_RX_SKIP;

	entry->tsf = get_unaligned_le32(desc + 20);
	entry->fcs_error = w0 & W0_FCS_ERROR;
	entry->decrypted = FIELD_GET(W0_CIPHER, w0) && !(w0 & W0_NOT_DECRYPTED);
	entry->bw = decode_bandwidth(FIELD_GET(W4_BANDWIDTH, w4));

	if (w0 & W0_HAS_PHY_STATUS)
		parse_phy_status(desc + GJ_RX_DESC_SIZE + shift, entry);

	return GJ_RX_FRAME;
}

u64 gj_rx_extend_time(struct gj_rx_clock *clock, u32 low)
{
	u32 behind = (u32)clock->latest - low;

	if (!clock->valid) {
		clock->valid = true;
		clock->latest = low;
	} else if (behind && behind < ONE_SECOND_US) {
		return clock->latest > behind ? clock->latest - behind : 0;
	} else {
		clock->latest += (u32)-behind;
	}
	return clock->latest;
}

// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * The connection to an access point: what the chip and its firmware must know
 * about it, and the encryption keys.
 *
 * Registers and messages are hardware facts documented by the rtw88 driver,
 * Copyright(c) 2018-2019 Realtek Corporation.
 */
#include <linux/bitfield.h>
#include <linux/etherdevice.h>
#include <linux/log2.h>

#include "gj_reg.h"
#include "gjallar.h"

#define MAILBOXES		4
#define MAILBOX_TIMEOUT_MS	10

#define MSG_CONNECTED		0x01
#define   MSG_CONNECTED_YES	BIT(8)
#define MSG_MAIN_PORT		0x2c
#define MSG_SIGNAL		0x42
#define   MSG_SIGNAL_VAL	GENMASK(31, 24)
#define   MSG_SIGNAL_STBC	BIT(1)		/* in the second word */

#define KEY_WORDS		8	/* per entry in the table */
#define KEY_ID			GENMASK(1, 0)
#define KEY_TYPE		GENMASK(4, 2)
#define KEY_GROUP		BIT(6)
#define KEY_VALID		BIT(15)
#define KEY_ADDRESS		GENMASK(31, 16)
#define FIRST_PAIRWISE_KEY	4	/* group keys have fixed places */

#define KEY_TYPE_CCMP		4

/* A short message to the firmware. The four mailboxes are used in turn. */
static int send_message(struct gj_dev *gj, u32 first, u32 second)
{
	u8 box = gj->mailbox;
	int ret;

	ret = gj_poll8(gj, REG_MAILBOX_BUSY, BIT(box), 0, MAILBOX_TIMEOUT_MS);
	if (ret)
		return ret;
	/* Writing the first word is what sends the message. */
	ret = gj_write32(gj, REG_MAILBOX_MORE(box), second);
	if (ret)
		return ret;
	ret = gj_write32(gj, REG_MAILBOX(box), first);
	if (ret)
		return ret;
	gj->mailbox = (box + 1) % MAILBOXES;
	return 0;
}

static int write_address(struct gj_dev *gj, u16 reg, const u8 *addr)
{
	int ret;

	ret = gj_write32(gj, reg, get_unaligned_le32(addr));
	if (ret)
		return ret;
	return gj_write16(gj, reg + 4, get_unaligned_le16(addr + 4));
}

/* With this address the chip answers with an ACK. */
int gj_link_set_address(struct gj_dev *gj, const u8 *addr)
{
	return write_address(gj, REG_OWN_ADDRESS, addr);
}

int gj_link_set_bssid(struct gj_dev *gj, const u8 *bssid)
{
	return write_address(gj, REG_BSSID, bssid);
}

/* Called when a station interface appears or, with NULL, disappears. */
int gj_link_open(struct gj_dev *gj, const u8 *addr)
{
	static const u8 none[ETH_ALEN];
	int ret;

	ret = gj_link_set_address(gj, addr ?: none);
	if (ret)
		return ret;
	ret = gj_link_set_bssid(gj, none);
	if (ret)
		return ret;
	ret = gj_update8(gj, REG_CR_2, CR_2_PORT_STATE, 0);
	if (ret)
		return ret;
	ret = gj_write8(gj, REG_BCN_CTRL, addr ? BCN_CTRL_FOLLOW : 0);
	if (ret)
		return ret;
	/*
	 * Without a station interface the ciphers are off, so a monitor always
	 * gets the frames as they were in the air.
	 */
	ret = gj_update32(gj, REG_CIPHER_CONFIG, CIPHER_CONFIG_ON,
			  addr ? CIPHER_CONFIG_ON : 0);
	if (ret)
		return ret;
	return gj_update8(gj, REG_CR_1, CR_1_CIPHERS, addr ? CR_1_CIPHERS : 0);
}

int gj_link_set_associated(struct gj_dev *gj, bool associated, u16 id)
{
	int ret;

	/* The watchdog writes to the first byte, see check_reception(). */
	ret = gj_update8(gj, REG_CR_2, CR_2_PORT_STATE,
			 associated ? CR_2_PORT_CONNECTED : 0);
	if (ret)
		return ret;
	ret = gj_update32(gj, REG_ASSOCIATION_ID, ASSOCIATION_ID,
			  associated ? id : 0);
	if (ret || !associated)
		return ret;
	ret = gj_write32(gj, REG_REPLY_RATES,
			 gj->chan.is_5g ? REPLY_RATES_5G : REPLY_RATES_2G);
	if (ret)
		return ret;
	/* Port 0 and station 0, so there is nothing more to say. */
	return send_message(gj, MSG_MAIN_PORT, 0);
}

int gj_link_set_station(struct gj_dev *gj, bool connected)
{
	return send_message(gj, MSG_CONNECTED |
			    (connected ? MSG_CONNECTED_YES : 0), 0);
}

int gj_link_set_rates(struct gj_dev *gj, const struct gj_rate_plan *plan,
		      bool first)
{
	u32 msg[2];

	gj_ra_message(plan, GJ_STATION_AP, first, msg);
	return send_message(gj, msg[0], msg[1]);
}

/* signal is in dBm + 100. */
int gj_link_set_signal(struct gj_dev *gj, u8 signal, bool stbc)
{
	return send_message(gj, MSG_SIGNAL |
			    FIELD_PREP(MSG_SIGNAL_VAL, signal),
			    stbc ? MSG_SIGNAL_STBC : 0);
}

/* How long to wait for a free channel, by priority. */
int gj_link_set_queue(struct gj_dev *gj, unsigned int ac,
		      const struct ieee80211_tx_queue_params *params,
		      bool short_slot)
{
	static const u16 regs[IEEE80211_NUM_ACS] = {
		[IEEE80211_AC_VO] = REG_QUEUE_VO,
		[IEEE80211_AC_VI] = REG_QUEUE_VI,
		[IEEE80211_AC_BE] = REG_QUEUE_BE,
		[IEEE80211_AC_BK] = REG_QUEUE_BK,
	};
	unsigned int slot = short_slot ? 9 : 20;
	unsigned int sifs = gj->chan.is_5g ? 16 : 10;

	return gj_write32(gj, regs[ac],
			  FIELD_PREP(QUEUE_TXOP, params->txop) |
			  FIELD_PREP(QUEUE_CW_MAX, ilog2(params->cw_max + 1)) |
			  FIELD_PREP(QUEUE_CW_MIN, ilog2(params->cw_min + 1)) |
			  FIELD_PREP(QUEUE_AIFS, params->aifs * slot + sifs));
}

int gj_link_set_slot(struct gj_dev *gj, bool short_slot)
{
	return gj_write8(gj, REG_SLOT, short_slot ? 9 : 20);
}

static int write_key_word(struct gj_dev *gj, unsigned int place,
			  unsigned int word, u32 val)
{
	int ret;

	ret = gj_write32(gj, REG_KEY_DATA, val);
	if (ret)
		return ret;
	return gj_write32(gj, REG_KEY_COMMAND,
			  KEY_COMMAND_RUN | KEY_COMMAND_WRITE |
			  (place * KEY_WORDS + word));
}

/*
 * Only CCMP, which WPA2 and WPA3 use, is left to the chip. For other ciphers
 * this returns -EOPNOTSUPP, and then mac80211 does the work. The old ones are
 * slow and unsafe anyway.
 */
int gj_link_add_key(struct gj_dev *gj, const u8 *addr,
		    struct ieee80211_key_conf *key)
{
	bool pairwise = key->flags & IEEE80211_KEY_FLAG_PAIRWISE;
	u32 words[KEY_WORDS] = { 0 };
	unsigned int place, i;
	int ret;

	if (key->cipher != WLAN_CIPHER_SUITE_CCMP)
		return -EOPNOTSUPP;
	place = key->keyidx;
	if (pairwise)
		place = find_next_zero_bit(gj->keys, GJ_KEY_PLACES,
					   FIRST_PAIRWISE_KEY);
	if (place >= (pairwise ? GJ_KEY_PLACES : FIRST_PAIRWISE_KEY))
		return -EOPNOTSUPP;

	words[0] = FIELD_PREP(KEY_ID, key->keyidx) |
		   FIELD_PREP(KEY_TYPE, KEY_TYPE_CCMP) | KEY_VALID |
		   FIELD_PREP(KEY_ADDRESS, get_unaligned_le16(addr));
	if (!pairwise)
		words[0] |= KEY_GROUP;
	words[1] = get_unaligned_le32(addr + 2);
	for (i = 0; i < 4; i++)
		words[2 + i] = get_unaligned_le32(key->key + i * 4);

	/* The word that makes the entry valid comes last. */
	for (i = KEY_WORDS; i-- > 0;) {
		ret = write_key_word(gj, place, i, words[i]);
		if (ret)
			break;
	}
	memzero_explicit(words, sizeof(words));
	if (ret)
		return ret;

	__set_bit(place, gj->keys);
	key->hw_key_idx = place;
	/* The chip needs the packet number in the frame, and data only. */
	key->flags |= IEEE80211_KEY_FLAG_GENERATE_IV |
		      IEEE80211_KEY_FLAG_SW_MGMT_TX;
	return 0;
}

int gj_link_remove_key(struct gj_dev *gj, unsigned int place)
{
	unsigned int i;
	int ret;

	if (place >= GJ_KEY_PLACES || !test_bit(place, gj->keys))
		return 0;
	__clear_bit(place, gj->keys);
	/* First make the entry invalid, and then forget the key itself. */
	for (i = 0; i < KEY_WORDS; i++) {
		ret = write_key_word(gj, place, i, 0);
		if (ret)
			return ret;
	}
	return 0;
}

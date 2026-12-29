// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Frames in both directions over USB.
 *
 * Completed transfers are only put on a list in interrupt context. All
 * contact with mac80211 happens in one bottom half work item, because
 * mac80211 wants received frames and send status one at a time.
 *
 * Reception: a fixed set of buffers is always with the USB host controller.
 * A transfer that fails is tried again later, so a passing error can not stop
 * reception.
 *
 * Transmission of injected frames and of frames that manage the connection: a
 * frame occupies a slot until USB is done with it and, if it expects an ACK,
 * until the chip has reported whether one came. When there are no more slots,
 * frames wait in one common queue and keep their order. mac80211 is never told
 * to stop, because it has one queue per priority and would change the order.
 * The limit is the send buffer of each socket, which a frame counts against
 * until its fate is known.
 *
 * Transmission of ordinary data: mac80211 keeps the frames and shares the time
 * fairly between their senders. The driver fetches only as many as USB can
 * take at once, a few in each transfer (a batch). The chip is asked about the
 * fate of some of them, because a report about each would cost too much.
 */
#include <linux/crc32.h>
#include <linux/etherdevice.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/slab.h>
#include <net/cfg80211.h>

#include "gjallar.h"

#define RADIOTAP_ROOM		128	/* so mac80211 need not move the frame */
#define WATCHDOG_MS		500
#define RETRY_MS		20
#define MAX_RESETS		50	/* without a transfer that works */
#define REPORT_TIMEOUT_MS	500
#define USB_TIMEOUT_MS		3000
#define LOOK_MS			50	/* between looks at the reception */
#define MAX_JAMS		5	/* without anything received in between */
#define DRAIN_TIMEOUT_MS	100
#define MAX_WAITING		4096	/* only reached without a socket */
#define MIN_FRAME_LEN		10	/* ACK and CTS */
#define MAX_FRAME_LEN		11454
#define BATCH_SIZE		(20 * 1592)	/* the same as in rtw88 */
#define SAMPLE_MS		100	/* between reports about data */
#define OFFER_MS		5000	/* between offers of aggregation */

/* Index in pipe_out, which is also the priority in the chip */
#define OUT_HIGH		0
#define OUT_NORMAL		1
#define OUT_LOW			2

/* --- reception --- */

static void rx_complete(struct urb *urb)
{
	struct gj_rx_urb *rx = urb->context;
	struct gj_dev *gj = rx->gj;
	unsigned long flags;

	spin_lock_irqsave(&gj->rx_lock, flags);
	if (gj_usb_stops_endpoint(urb->status))
		gj->rx_stopped = true;
	else if (!urb->status)
		gj->rx_resets = 0;
	gj->rx_transfers++;
	if (gj->rx_on)
		list_add_tail(&rx->list, &gj->rx_done);
	spin_unlock_irqrestore(&gj->rx_lock, flags);
	queue_work(system_bh_highpri_wq, &gj->bh_work);
}

/* Keep a buffer for the watchdog, and make it run soon. */
static void rx_later(struct gj_dev *gj, struct gj_rx_urb *rx)
{
	spin_lock_irq(&gj->rx_lock);
	if (gj->rx_on) {
		list_add_tail(&rx->list, &gj->rx_idle);
		mod_delayed_work(system_percpu_wq, &gj->watchdog,
				 msecs_to_jiffies(RETRY_MS));
	}
	spin_unlock_irq(&gj->rx_lock);
}

/* Give a buffer to the host controller. */
static void rx_submit(struct gj_dev *gj, struct gj_rx_urb *rx, gfp_t gfp)
{
	int ret;

	if (READ_ONCE(gj->rx_stopped)) {
		rx_later(gj, rx);
		return;
	}
	usb_fill_bulk_urb(rx->urb, gj->udev, gj->pipe_in, rx->buf,
			  GJ_RX_BUF_SIZE, rx_complete, rx);
	usb_anchor_urb(rx->urb, &gj->rx_anchor);
	ret = usb_submit_urb(rx->urb, gfp);
	if (!ret)
		return;

	usb_unanchor_urb(rx->urb);
	gj->stats.rx_usb_errors++;
	rx_later(gj, rx);
}

/* Follow the signal of the access point. Called with label_lock held. */
static void note_signal(struct gj_dev *gj, const struct gj_rx_entry *entry)
{
	const struct ieee80211_hdr *hdr = (const void *)entry->data;
	u32 signal;

	if (entry->fcs_error || !entry->chains ||
	    entry->len < MIN_FRAME_LEN + ETH_ALEN ||
	    is_zero_ether_addr(gj->ap_addr) ||
	    !ether_addr_equal_unaligned(hdr->addr2, gj->ap_addr))
		return;
	signal = clamp(entry->signal_dbm + 100, 1, 100) << 8;
	gj->ap_signal = gj->ap_signal ? (gj->ap_signal * 15 + signal) / 16 :
					signal;
}

static u8 channel_of(struct gj_dev *gj, const struct gj_rx_entry *entry)
{
	u8 channel;

	spin_lock_bh(&gj->label_lock);
	if (gj->label.uncertain && ktime_after(ktime_get(), gj->label_until))
		gj->label.uncertain = false;
	channel = gj_chan_of_frame(&gj->label, entry->channel);
	note_signal(gj, entry);
	spin_unlock_bh(&gj->label_lock);
	return channel;
}

static const u8 rate_widths[] = {
	[GJ_BW_20] = RATE_INFO_BW_20,
	[GJ_BW_40] = RATE_INFO_BW_40,
	[GJ_BW_80] = RATE_INFO_BW_80,
};

static void fill_rate(struct ieee80211_rx_status *status,
		      const struct gj_rx_entry *entry)
{
	status->bw = rate_widths[entry->bw];
	status->rate_idx = entry->rate.index;
	switch (entry->rate.mod) {
	case GJ_MOD_CCK:
		break;
	case GJ_MOD_OFDM:
		/* On 2.4 GHz the four CCK rates come first. */
		if (status->band == NL80211_BAND_2GHZ)
			status->rate_idx += 4;
		break;
	case GJ_MOD_HT:
		status->encoding = RX_ENC_HT;
		break;
	case GJ_MOD_VHT:
		status->encoding = RX_ENC_VHT;
		status->nss = entry->rate.nss;
		break;
	}
	if (entry->ldpc)
		status->enc_flags |= RX_ENC_FLAG_LDPC;
	if (entry->stbc)
		status->enc_flags |= 1 << RX_ENC_FLAG_STBC_SHIFT;
}

/*
 * The chip checks frames as they come from the air. When its reception jams,
 * see check_reception(), some are damaged after that. A frame that the chip has
 * decrypted cannot be checked, because the checksum is of the encrypted one.
 */
static bool damaged_in_chip(const struct gj_rx_entry *entry)
{
	u32 len = entry->len - GJ_RX_FCS_SIZE;

	return !entry->fcs_error && !entry->decrypted &&
	       ~crc32_le(~0, entry->data, len) !=
	       get_unaligned_le32(entry->data + len);
}

static void rx_frame(struct gj_dev *gj, const struct gj_rx_entry *entry,
		     struct list_head *list)
{
	struct ieee80211_rx_status *status;
	struct sk_buff *skb;
	unsigned int i;
	u8 channel;

	if (damaged_in_chip(entry)) {
		gj->stats.rx_corrupt++;
		return;
	}
	channel = channel_of(gj, entry);
	/* 802.11b on 5 GHz does not exist, so the label must be wrong. */
	if (!channel || (channel > 14 && entry->rate.mod == GJ_MOD_CCK)) {
		gj->stats.rx_unknown_channel++;
		return;
	}

	skb = dev_alloc_skb(RADIOTAP_ROOM + entry->len);
	if (!skb)
		return;
	skb_reserve(skb, RADIOTAP_ROOM);
	skb_put_data(skb, entry->data, entry->len);

	status = IEEE80211_SKB_RXCB(skb);
	memset(status, 0, sizeof(*status));
	status->band = channel > 14 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
	status->freq = ieee80211_channel_to_frequency(channel, status->band);
	status->mactime = gj_rx_extend_time(&gj->rx_clock, entry->tsf);
	status->flag = RX_FLAG_MACTIME_START;
	if (entry->fcs_error) {
		status->flag |= RX_FLAG_FAILED_FCS_CRC;
		gj->stats.rx_fcs_errors++;
	}
	if (entry->decrypted)
		status->flag |= RX_FLAG_DECRYPTED;
	fill_rate(status, entry);
	if (entry->chains) {
		status->signal = entry->signal_dbm;
		status->chains = entry->chains;
		for (i = 0; i < GJ_RX_CHAINS; i++)
			status->chain_signal[i] = entry->chain_dbm[i];
	} else {
		status->flag |= RX_FLAG_NO_SIGNAL_VAL;
	}

	gj->stats.rx_frames++;
	ieee80211_rx_list(gj->hw, NULL, skb, list);
}

static void take_event(struct gj_dev *gj, const u8 *event, u32 len);

static void rx_buffer(struct gj_dev *gj, const u8 *buf, u32 len)
{
	enum gj_rx_result result;
	struct gj_rx_entry entry;
	LIST_HEAD(list);
	u32 pos = 0, start;

	rcu_read_lock();
	for (;;) {
		start = pos;
		result = gj_rx_next(buf, len, &pos, &entry);
		if (result == GJ_RX_END)
			break;
		switch (result) {
		case GJ_RX_FRAME:
			rx_frame(gj, &entry, &list);
			break;
		case GJ_RX_FW_EVENT:
			take_event(gj, entry.data, entry.len);
			break;
		case GJ_RX_CORRUPT:
			gj->stats.rx_corrupt++;
			dev_dbg(gj->dev, "damaged at %u of %u bytes: %*ph\n",
				start, len, (int)min(len - start, 64u),
				buf + start);
			break;
		default:
			break;
		}
	}
	rcu_read_unlock();
	/* The network stack handles many packets at once better than one. */
	netif_receive_skb_list(&list);
}

static void rx_work(struct gj_dev *gj)
{
	struct gj_rx_urb *rx, *next;
	LIST_HEAD(done);

	spin_lock_irq(&gj->rx_lock);
	list_splice_init(&gj->rx_done, &done);
	spin_unlock_irq(&gj->rx_lock);

	list_for_each_entry_safe(rx, next, &done, list) {
		list_del(&rx->list);
		if (rx->urb->status) {
			if (gj_usb_stops_endpoint(rx->urb->status))
				gj->stats.rx_usb_errors++;
			rx_later(gj, rx);
			continue;
		}
		rx_buffer(gj, rx->buf, rx->urb->actual_length);
		rx_submit(gj, rx, GFP_ATOMIC);
	}
}

/*
 * Both sides number the packets of an endpoint. A reset starts again from 0,
 * and then no transfer may be on its way.
 */
static int reset_endpoint(struct gj_dev *gj, struct usb_anchor *transfers,
			  unsigned int pipe)
{
	usb_kill_anchored_urbs(transfers);
	gj->stats.usb_resets++;
	return usb_clear_halt(gj->udev, pipe);
}

/* Runs in the watchdog, because a reset must sleep. */
static void rx_retry(struct gj_dev *gj)
{
	struct gj_rx_urb *rx, *next;
	LIST_HEAD(idle);

	if (READ_ONCE(gj->rx_stopped)) {
		gj->rx_resets++;
		reset_endpoint(gj, &gj->rx_anchor, gj->pipe_in);
		/* If that failed, the next transfer fails too. */
		WRITE_ONCE(gj->rx_stopped, false);
	}
	spin_lock_irq(&gj->rx_lock);
	list_splice_init(&gj->rx_idle, &idle);
	spin_unlock_irq(&gj->rx_lock);

	list_for_each_entry_safe(rx, next, &idle, list) {
		list_del(&rx->list);
		rx_submit(gj, rx, GFP_KERNEL);
	}
}

/* --- transmission --- */

static void fill_status(const struct gj_tx_slot *slot)
{
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(slot->skb);

	info->status.rates[0].count = slot->attempts;
	if (!slot->wants_report)
		info->flags |= IEEE80211_TX_STAT_NOACK_TRANSMITTED;
	else if (slot->acked)
		info->flags |= IEEE80211_TX_STAT_ACK;
}

static bool slot_done(const struct gj_tx_slot *slot)
{
	return slot->skb && slot->usb_done &&
	       (slot->usb_failed || !slot->wants_report || slot->reported);
}

/* USB is done with a transfer. Called with tx_lock held. */
static void note_result(struct gj_dev *gj, unsigned int out, int status)
{
	gj->tx_on_usb--;
	if (!status) {
		gj->tx_resets[out] = 0;
		return;
	}
	gj->stats.tx_usb_errors++;
	if (!gj_usb_stops_endpoint(status))
		return;
	__set_bit(out, &gj->tx_stopped);
	if (gj->tx_on)
		mod_delayed_work(system_percpu_wq, &gj->watchdog,
				 msecs_to_jiffies(RETRY_MS));
}

static void tx_complete(struct urb *urb)
{
	struct gj_tx_slot *slot = urb->context;
	struct gj_dev *gj = slot->gj;
	unsigned long flags;

	spin_lock_irqsave(&gj->tx_lock, flags);
	slot->usb_done = true;
	slot->usb_failed = urb->status;
	note_result(gj, OUT_HIGH, urb->status);
	spin_unlock_irqrestore(&gj->tx_lock, flags);

	wake_up(&gj->tx_idle);
	queue_work(system_bh_highpri_wq, &gj->bh_work);
}

/* How long a combined frame may be, so that it takes about as long to send. */
static u16 amsdu_limit(u32 bitrate)
{
	if (bitrate < 550)	/* in units of 100 kbit/s */
		return 1;	/* do not combine */
	if (bitrate < 1800)
		return 1200;
	if (bitrate < 4000)
		return 2600;
	return bitrate < 7000 ? 3500 : 0;	/* 0 is no limit */
}

void gj_data_rate_info(struct gj_dev *gj, struct rate_info *info)
{
	const struct ieee80211_rate *legacy = gj->bands[0].bitrates;
	struct gj_tx_rate_event ap;
	unsigned long flags;

	memset(info, 0, sizeof(*info));
	spin_lock_irqsave(&gj->tx_lock, flags);
	ap = gj->ap_rate;
	if (!gj->ap_rate_known)
		ap.rate = (struct gj_rate){ .mod = GJ_MOD_OFDM };
	spin_unlock_irqrestore(&gj->tx_lock, flags);

	info->bw = rate_widths[ap.bw];
	info->mcs = ap.rate.index;
	info->nss = ap.rate.nss;
	if (ap.short_gi)
		info->flags |= RATE_INFO_FLAGS_SHORT_GI;
	if (ap.rate.mod == GJ_MOD_VHT)
		info->flags |= RATE_INFO_FLAGS_VHT_MCS;
	else if (ap.rate.mod == GJ_MOD_HT)
		info->flags |= RATE_INFO_FLAGS_MCS;
	else
		info->legacy = legacy[ap.rate.index +
				      (ap.rate.mod == GJ_MOD_OFDM ? 4 : 0)].bitrate;
}

void gj_data_forget_rate(struct gj_dev *gj)
{
	spin_lock_irq(&gj->tx_lock);
	gj->ap_rate_known = false;
	spin_unlock_irq(&gj->tx_lock);
}

static void take_rate(struct gj_dev *gj, const struct gj_tx_rate_event *rate)
{
	struct ieee80211_sta *sta;
	struct rate_info info;

	sta = rcu_dereference(gj->ap);
	if (!sta || rate->station != GJ_STATION_AP)
		return;
	spin_lock_irq(&gj->tx_lock);
	gj->ap_rate = *rate;
	gj->ap_rate_known = true;
	spin_unlock_irq(&gj->tx_lock);

	gj_data_rate_info(gj, &info);
	sta->deflink.agg.max_rc_amsdu_len =
		amsdu_limit(cfg80211_calculate_bitrate(&info));
}

static void take_event(struct gj_dev *gj, const u8 *event, u32 len)
{
	struct gj_tx_rate_event rate;
	struct gj_tx_report report;
	struct gj_tx_slot *slot;

	if (!gj_tx_parse_rate(event, len, &rate)) {
		take_rate(gj, &rate);
		return;
	}
	if (gj_tx_parse_report(event, len, &report))
		return;

	spin_lock_irq(&gj->tx_lock);
	gj->tx_reports_seen = true;
	slot = &gj->tx_slots[(report.report_id >> 2) % GJ_TX_SLOTS];
	if (slot->skb && slot->wants_report && !slot->reported) {
		slot->reported = true;
		slot->acked = report.acked;
		slot->attempts = report.retries + 1;
	}
	spin_unlock_irq(&gj->tx_lock);
}

static struct gj_tx_slot *find_free_slot(struct gj_dev *gj)
{
	unsigned int i;

	/* Start after the last one, so a number is not used again at once. */
	for (i = 0; i < GJ_TX_SLOTS; i++) {
		struct gj_tx_slot *slot =
			&gj->tx_slots[(gj->tx_next + i) % GJ_TX_SLOTS];

		if (!slot->skb) {
			gj->tx_next = slot - gj->tx_slots + 1;
			return slot;
		}
	}
	return NULL;
}

static void occupy_slot(struct gj_tx_slot *slot, bool wants_report)
{
	slot->wants_report = wants_report;
	slot->in_batch = false;
	slot->usb_done = false;
	slot->usb_failed = false;
	slot->reported = false;
	slot->acked = false;
	slot->attempts = 1;
	slot->started = jiffies;
}

static bool translate_rate(struct gj_dev *gj,
			   const struct ieee80211_tx_info *info,
			   struct gj_tx_frame *frame)
{
	const struct ieee80211_tx_rate *rate = &info->control.rates[0];
	bool given = info->control.flags & IEEE80211_TX_CTRL_RATE_INJECT;

	if (given && (rate->flags & IEEE80211_TX_RC_VHT_MCS)) {
		frame->rate.mod = GJ_MOD_VHT;
		frame->rate.index = ieee80211_rate_get_vht_mcs(rate);
		frame->rate.nss = ieee80211_rate_get_vht_nss(rate);
	} else if (given && (rate->flags & IEEE80211_TX_RC_MCS)) {
		frame->rate.mod = GJ_MOD_HT;
		frame->rate.index = rate->idx;
		frame->rate.nss = rate->idx / 8 + 1;
	} else {
		/* Without a rate, use the lowest, which reaches farthest. */
		int idx = given && rate->idx >= 0 ? rate->idx : 0;

		if (gj->chan.is_5g)
			idx += 4;
		frame->rate.mod = idx < 4 ? GJ_MOD_CCK : GJ_MOD_OFDM;
		frame->rate.index = idx < 4 ? idx : idx - 4;
		frame->rate.nss = 1;
		return idx < 12;
	}

	if (rate->flags & IEEE80211_TX_RC_80_MHZ_WIDTH)
		frame->bw = GJ_BW_80;
	else if (rate->flags & IEEE80211_TX_RC_40_MHZ_WIDTH)
		frame->bw = GJ_BW_40;
	/* The radio can not send wider than it is tuned. */
	frame->bw = min(frame->bw, gj->chan.bw);
	frame->short_gi = rate->flags & IEEE80211_TX_RC_SHORT_GI;
	frame->ldpc = info->flags & IEEE80211_TX_CTL_LDPC;
	frame->stbc = info->flags & IEEE80211_TX_CTL_STBC;
	return frame->rate.nss <= gj->streams;
}

/*
 * mac80211 leaves the rates of frames that are not injected to the driver. The
 * driver uses the space to remember what it needs when the frame is sent.
 */
static void note_choices(struct gj_dev *gj, struct sk_buff *skb)
{
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	const struct ieee80211_vif *vif = info->control.vif;
	struct ieee80211_tx_rate *rates = info->control.rates;
	u32 basic = vif ? vif->bss_conf.basic_rates : 0;

	memset(rates, 0, sizeof(info->control.rates));
	/* Everybody in the network can receive the lowest basic rate. */
	rates[0].idx = basic ? __ffs(basic) : 0;
	rates[0].count = gj->hw->conf.short_frame_max_tx_count;
	info->control.flags |= IEEE80211_TX_CTRL_RATE_INJECT;
}

/* Write the descriptor in front of the frame. Called with tx_lock held. */
static int describe(struct gj_dev *gj, struct sk_buff *skb,
		    struct gj_tx_slot *slot)
{
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct gj_tx_frame frame = { .data = skb->data, .len = skb->len };
	u8 desc[GJ_TX_DESC_SIZE];
	bool rate_given, wants_ack;
	int attempts, ret;

	/*
	 * The band may have changed while the frame was waiting. Frames that
	 * the chip must encrypt do not come this way, and must not be sent
	 * without it.
	 */
	if (skb->len < MIN_FRAME_LEN || info->control.hw_key ||
	    (info->band == NL80211_BAND_5GHZ) != gj->chan.is_5g ||
	    !translate_rate(gj, info, &frame))
		return -EINVAL;

	rate_given = info->control.flags & IEEE80211_TX_CTRL_RATE_INJECT;
	attempts = rate_given ? info->control.rates[0].count :
				gj->hw->conf.short_frame_max_tx_count;
	/*
	 * Some distributions change mac80211 to set NO_ACK on all injected
	 * frames. Someone who asks for retries does want to wait for an ACK.
	 */
	wants_ack = !is_multicast_ether_addr(skb->data + 4) &&
		    (!(info->flags & IEEE80211_TX_CTL_NO_ACK) ||
		     (rate_given && attempts > 1));
	if (wants_ack)
		frame.retries = clamp(attempts - 1, 0, GJ_TX_MAX_RETRIES);
	frame.report = wants_ack && !gj->tx_reports_off &&
		       (info->flags & IEEE80211_TX_CTL_REQ_TX_STATUS);
	frame.set_duration = !(info->flags & IEEE80211_TX_CTL_INJECTED);

	ret = gj_tx_describe_exact(desc, &frame);
	if (ret)
		return ret;
	if (frame.report)
		gj_tx_set_report_id(desc, (slot - gj->tx_slots) << 2);
	memcpy(skb_push(skb, GJ_TX_DESC_SIZE), desc, GJ_TX_DESC_SIZE);

	ieee80211_tx_info_clear_status(info);
	occupy_slot(slot, frame.report);
	return 0;
}

static bool may_send(const struct gj_dev *gj)
{
	return gj->tx_on && !test_bit(OUT_HIGH, &gj->tx_stopped) &&
	       !skb_queue_empty(&gj->tx_wait) &&
	       (!gj->tx_held || gj->tx_before_hold);
}

/* Start as many waiting frames as possible. Called with tx_lock held. */
static void tx_start_waiting(struct gj_dev *gj, struct sk_buff_head *failed)
{
	struct gj_tx_slot *slot;
	struct sk_buff *skb;

	while (may_send(gj) && (slot = find_free_slot(gj))) {
		skb = __skb_dequeue(&gj->tx_wait);
		if (gj->tx_held)
			gj->tx_before_hold--;
		if (describe(gj, skb, slot)) {
			gj->stats.tx_refused++;
			__skb_queue_tail(failed, skb);
			continue;
		}

		usb_fill_bulk_urb(slot->urb, gj->udev, gj->pipe_out[OUT_HIGH],
				  skb->data, skb->len, tx_complete, slot);
		slot->urb->transfer_flags |= URB_ZERO_PACKET;
		usb_anchor_urb(slot->urb, &gj->tx_anchor[OUT_HIGH]);
		if (usb_submit_urb(slot->urb, GFP_ATOMIC)) {
			usb_unanchor_urb(slot->urb);
			gj->stats.tx_usb_errors++;
			__skb_queue_tail(failed, skb);
			continue;
		}
		slot->skb = skb;
		gj->tx_in_flight++;
		gj->tx_on_usb++;
		set_bit(OUT_HIGH, &gj->tx_used);
		gj->stats.tx_frames++;
	}
}

/* --- batches of ordinary data --- */

static void batch_complete(struct urb *urb)
{
	struct gj_tx_batch *b = urb->context;
	struct gj_dev *gj = b->gj;
	unsigned long flags;

	spin_lock_irqsave(&gj->tx_lock, flags);
	b->failed = urb->status;
	b->state = GJ_BATCH_DONE;
	note_result(gj, b->out, urb->status);
	spin_unlock_irqrestore(&gj->tx_lock, flags);

	wake_up(&gj->tx_idle);
	queue_work(system_bh_highpri_wq, &gj->bh_work);
}

static struct gj_tx_batch *take_batch(struct gj_dev *gj, unsigned int out)
{
	struct gj_tx_batch *b = NULL;
	unsigned int i;

	spin_lock_irq(&gj->tx_lock);
	for (i = 0; i < GJ_TX_BATCHES && gj->tx_on && !gj->tx_held &&
		    !test_bit(out, &gj->tx_stopped); i++) {
		if (gj->tx_batches[i].state != GJ_BATCH_FREE ||
		    gj->tx_batches[i].out != out)
			continue;
		b = &gj->tx_batches[i];
		b->state = GJ_BATCH_FILLING;
		b->len = 0;
		b->count = 0;
		b->slot_count = 0;
		/* It counts from now, so gj_data_hold() waits for it. */
		gj->tx_on_usb++;
		break;
	}
	spin_unlock_irq(&gj->tx_lock);
	return b;
}

static void send_batch(struct gj_dev *gj, struct gj_tx_batch *b)
{
	int ret = 0;

	if (b->count) {
		if (b->count > 1)
			gj_tx_set_count(b->buf, b->count);
		usb_fill_bulk_urb(b->urb, gj->udev, gj->pipe_out[b->out],
				  b->buf, b->len, batch_complete, b);
		b->urb->transfer_flags |= URB_ZERO_PACKET;
		spin_lock_irq(&gj->tx_lock);
		b->started = jiffies;
		b->state = GJ_BATCH_SENT;
		spin_unlock_irq(&gj->tx_lock);
		usb_anchor_urb(b->urb, &gj->tx_anchor[b->out]);
		ret = usb_submit_urb(b->urb, GFP_ATOMIC);
		if (!ret)
			return;
		usb_unanchor_urb(b->urb);
	}

	spin_lock_irq(&gj->tx_lock);
	b->failed = ret;
	b->state = b->count ? GJ_BATCH_DONE : GJ_BATCH_FREE;
	if (ret)
		gj->stats.tx_usb_errors++;
	gj->tx_on_usb--;
	/*
	 * tx_work() cleans up, and mac80211 is asked again soon enough. After
	 * gj_data_stop() has begun, the watchdog must not start again.
	 */
	if (ret && gj->tx_on)
		mod_delayed_work(system_percpu_wq, &gj->watchdog,
				 msecs_to_jiffies(RETRY_MS));
	spin_unlock_irq(&gj->tx_lock);
	wake_up(&gj->tx_idle);
}

/* Frames to the same station can be sent together if it agrees first. */
static void offer_aggregation(struct ieee80211_txq *txq,
			      struct sk_buff *skb)
{
	const struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct ieee80211_sta *sta = txq->sta;
	struct gj_sta *st;

	if (!sta || !sta->deflink.ht_cap.ht_supported || txq->tid > 7 ||
	    txq->ac == IEEE80211_AC_VO ||
	    (info->flags & IEEE80211_TX_CTL_AMPDU) ||
	    skb->protocol == cpu_to_be16(ETH_P_PAE))
		return;
	st = (struct gj_sta *)sta->drv_priv;
	if (time_before(jiffies, st->next_offer[txq->tid]))
		return;
	st->next_offer[txq->tid] = jiffies + msecs_to_jiffies(OFFER_MS);
	ieee80211_start_tx_ba_session(sta, txq->tid, 0);
}

/* A slot keeps the frame until the report about it arrives. */
static struct gj_tx_slot *slot_for_report(struct gj_dev *gj,
					  struct sk_buff *skb)
{
	const struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct gj_tx_slot *slot = NULL;

	spin_lock_irq(&gj->tx_lock);
	if (!gj->tx_reports_off && !(info->flags & IEEE80211_TX_CTL_NO_ACK) &&
	    ((info->flags & IEEE80211_TX_CTL_REQ_TX_STATUS) ||
	     time_after(jiffies, gj->tx_sample)))
		slot = find_free_slot(gj);
	if (slot) {
		occupy_slot(slot, true);
		slot->in_batch = true;
		slot->skb = skb;
		gj->tx_in_flight++;
		gj->tx_sample = jiffies + msecs_to_jiffies(SAMPLE_MS);
	}
	spin_unlock_irq(&gj->tx_lock);
	return slot;
}

static int describe_data(struct gj_dev *gj, struct ieee80211_sta *sta,
			 struct sk_buff *skb, struct gj_tx_data *data)
{
	const struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	const struct ieee80211_vif *vif = info->control.vif;
	struct gj_rate_plan plan;
	struct gj_sta *st;
	u32 basic;

	if (skb->len > MAX_FRAME_LEN ||
	    skb_headlen(skb) < sizeof(struct ieee80211_hdr_3addr) ||
	    (info->band == NL80211_BAND_5GHZ) != gj->chan.is_5g)
		return -EINVAL;

	memset(data, 0, sizeof(*data));
	data->header = skb->data;
	data->len = skb->len;
	data->tid = skb->priority & 7;
	data->station = GJ_STATION_AP;
	/* Only keys that gj_link_add_key() has accepted come here. */
	data->cipher = info->control.hw_key ? GJ_TX_CCMP : GJ_TX_PLAIN;

	if (!sta || (info->flags & IEEE80211_TX_CTL_USE_MINRATE)) {
		basic = vif ? vif->bss_conf.basic_rates : 0;
		data->fixed_rate = true;
		data->rate.nss = 1;
		data->rate.index = basic ? __ffs(basic) : 0;
		data->rate.mod = GJ_MOD_OFDM;
		if (!gj->chan.is_5g && data->rate.index < 4)
			data->rate.mod = GJ_MOD_CCK;
		else if (!gj->chan.is_5g)
			data->rate.index -= 4;
		data->rate_table = data->rate.mod == GJ_MOD_CCK ?
				   GJ_RATE_TABLE_CCK : GJ_RATE_TABLE_OFDM;
		return 0;
	}

	st = (struct gj_sta *)sta->drv_priv;
	spin_lock_irq(&gj->tx_lock);
	plan = st->plan;
	spin_unlock_irq(&gj->tx_lock);
	data->rate_table = plan.table;
	data->rate = plan.highest;
	data->bw = plan.bw;
	data->ldpc = plan.ldpc;
	data->stbc = plan.stbc;
	if (info->flags & IEEE80211_TX_CTL_AMPDU) {
		data->aggregate = st->aggregate;
		data->density = st->density;
	}
	data->rts = skb->len > gj->hw->wiphy->rts_threshold ||
		    (vif && vif->bss_conf.use_cts_prot &&
		     plan.highest.mod != GJ_MOD_CCK);
	return 0;
}

/* Copy a frame to the end of the batch. */
static void add_to_batch(struct gj_dev *gj, struct gj_tx_batch *b,
			 struct ieee80211_sta *sta, struct sk_buff *skb)
{
	struct gj_tx_slot *slot;
	struct gj_tx_data data;
	u32 pos = ALIGN(b->len, 8);
	u8 *desc = b->buf + pos;

	if (describe_data(gj, sta, skb, &data)) {
		gj->stats.tx_refused++;
		ieee80211_free_txskb(gj->hw, skb);
		return;
	}
	slot = slot_for_report(gj, skb);
	data.report = slot;
	if (gj_tx_describe_data(desc, &data) ||
	    skb_copy_bits(skb, 0, desc + GJ_TX_DESC_SIZE, skb->len)) {
		gj->stats.tx_refused++;
		if (slot) {
			spin_lock_irq(&gj->tx_lock);
			slot->skb = NULL;
			gj->tx_in_flight--;
			spin_unlock_irq(&gj->tx_lock);
		}
		ieee80211_free_txskb(gj->hw, skb);
		return;
	}

	ieee80211_tx_info_clear_status(IEEE80211_SKB_CB(skb));
	if (slot) {
		gj_tx_set_report_id(desc, (slot - gj->tx_slots) << 2);
		b->slots[b->slot_count++] = slot;
	} else {
		__skb_queue_tail(&b->frames, skb);
	}
	memset(b->buf + b->len, 0, pos - b->len);
	b->len = pos + GJ_TX_DESC_SIZE + skb->len;
	b->count++;
	gj->stats.tx_frames++;
}

static bool has_room(const struct gj_tx_batch *b)
{
	return b->count < GJ_TX_BATCH_FRAMES &&
	       ALIGN(b->len, 8) + GJ_TX_DESC_SIZE + MAX_FRAME_LEN <= BATCH_SIZE;
}

static void fetch_data(struct gj_dev *gj, unsigned int ac)
{
	bool low = ac == IEEE80211_AC_BE || ac == IEEE80211_AC_BK;
	unsigned int out = low && gj->bulk_out_count > OUT_LOW ? OUT_LOW :
								 OUT_NORMAL;
	struct ieee80211_txq *txq;
	struct gj_tx_batch *b;
	struct sk_buff *skb;
	bool more;

	/* One batch from each sender in turn, until there is nothing left. */
	do {
		more = false;
		ieee80211_txq_schedule_start(gj->hw, ac);
		while ((b = take_batch(gj, out))) {
			txq = ieee80211_next_txq(gj->hw, ac);
			if (!txq) {
				send_batch(gj, b);
				break;
			}
			/* gj_data_inject() empties the queues of monitors. */
			while (txq->vif->type != NL80211_IFTYPE_MONITOR &&
			       has_room(b) &&
			       (skb = ieee80211_tx_dequeue(gj->hw, txq))) {
				if (IEEE80211_SKB_CB(skb)->flags &
				    IEEE80211_TX_CTL_INJECTED) {
					gj_data_send(gj, skb);
					continue;
				}
				offer_aggregation(txq, skb);
				add_to_batch(gj, b, txq->sta, skb);
			}
			if (b->count) {
				more = true;
				set_bit(out, &gj->tx_used);
			}
			send_batch(gj, b);
			ieee80211_return_txq(gj->hw, txq, false);
		}
		ieee80211_txq_schedule_end(gj->hw, ac);
	} while (more && b);
}

static void finish_batches(struct gj_dev *gj)
{
	struct ieee80211_tx_info *info;
	struct sk_buff *skb;
	unsigned int i, k;
	bool done;

	for (i = 0; i < GJ_TX_BATCHES; i++) {
		struct gj_tx_batch *b = &gj->tx_batches[i];

		spin_lock_irq(&gj->tx_lock);
		done = b->state == GJ_BATCH_DONE;
		for (k = 0; k < b->slot_count && done; k++) {
			b->slots[k]->usb_done = true;
			b->slots[k]->usb_failed = b->failed;
		}
		spin_unlock_irq(&gj->tx_lock);
		if (!done)
			continue;
		/* Now nobody else touches it. */
		while ((skb = __skb_dequeue(&b->frames))) {
			if (b->failed) {
				ieee80211_free_txskb(gj->hw, skb);
				continue;
			}
			/* Sent, but nobody knows whether it arrived. */
			info = IEEE80211_SKB_CB(skb);
			info->flags |= IEEE80211_TX_STAT_NOACK_TRANSMITTED;
			ieee80211_tx_status_skb(gj->hw, skb);
		}
		spin_lock_irq(&gj->tx_lock);
		b->state = GJ_BATCH_FREE;
		spin_unlock_irq(&gj->tx_lock);
	}
}

static void data_work(struct gj_dev *gj)
{
	int ac;

	finish_batches(gj);
	rcu_read_lock();
	for (ac = IEEE80211_AC_VO; ac <= IEEE80211_AC_BK; ac++)
		fetch_data(gj, ac);
	rcu_read_unlock();
}

/*
 * Injected frames must keep their order also when some of them are data and go
 * through a queue in mac80211, so they are moved on at once.
 */
void gj_data_inject(struct gj_dev *gj, struct ieee80211_txq *txq)
{
	struct sk_buff *skb;

	spin_lock_bh(&gj->inject_lock);
	while ((skb = ieee80211_tx_dequeue(gj->hw, txq)))
		gj_data_send(gj, skb);
	spin_unlock_bh(&gj->inject_lock);
}

void gj_data_wake(struct gj_dev *gj)
{
	queue_work(system_bh_highpri_wq, &gj->bh_work);
}

static void drop_all(struct gj_dev *gj, struct sk_buff_head *list)
{
	struct sk_buff *skb;

	while ((skb = __skb_dequeue(list)))
		ieee80211_free_txskb(gj->hw, skb);
}

static void tx_kick(struct gj_dev *gj)
{
	struct sk_buff_head failed;
	unsigned long flags;

	__skb_queue_head_init(&failed);
	spin_lock_irqsave(&gj->tx_lock, flags);
	tx_start_waiting(gj, &failed);
	spin_unlock_irqrestore(&gj->tx_lock, flags);
	drop_all(gj, &failed);
}

static void tx_work(struct gj_dev *gj)
{
	struct sk_buff_head sent, in_batch, failed;
	struct sk_buff *skb;
	unsigned int i;

	__skb_queue_head_init(&sent);
	__skb_queue_head_init(&in_batch);
	__skb_queue_head_init(&failed);

	spin_lock_irq(&gj->tx_lock);
	for (i = 0; i < GJ_TX_SLOTS && gj->tx_in_flight; i++) {
		struct gj_tx_slot *slot = &gj->tx_slots[i];

		if (!slot_done(slot))
			continue;
		fill_status(slot);
		__skb_queue_tail(slot->usb_failed ? &failed :
				 slot->in_batch ? &in_batch : &sent, slot->skb);
		slot->skb = NULL;
		gj->tx_in_flight--;
	}
	tx_start_waiting(gj, &failed);
	spin_unlock_irq(&gj->tx_lock);

	drop_all(gj, &failed);
	while ((skb = __skb_dequeue(&sent))) {
		/* The frame starts after the descriptor again. */
		skb_pull(skb, GJ_TX_DESC_SIZE);
		ieee80211_tx_status_skb(gj->hw, skb);
	}
	while ((skb = __skb_dequeue(&in_batch)))
		ieee80211_tx_status_skb(gj->hw, skb);
}

void gj_data_send(struct gj_dev *gj, struct sk_buff *skb)
{
	unsigned long flags;

	if (!(IEEE80211_SKB_CB(skb)->flags & IEEE80211_TX_CTL_INJECTED))
		note_choices(gj, skb);
	/* Make room for the descriptor while it is allowed to allocate. */
	if (skb_linearize(skb) || skb_cow_head(skb, GJ_TX_DESC_SIZE)) {
		ieee80211_free_txskb(gj->hw, skb);
		return;
	}

	spin_lock_irqsave(&gj->tx_lock, flags);
	if (gj->tx_on && skb_queue_len(&gj->tx_wait) < MAX_WAITING) {
		__skb_queue_tail(&gj->tx_wait, skb);
		skb = NULL;
	}
	spin_unlock_irqrestore(&gj->tx_lock, flags);
	if (skb)
		ieee80211_free_txskb(gj->hw, skb);
	else
		tx_kick(gj);
}

/* Hold back all frames except, if queue_first is set, those in the queue. */
static int hold(struct gj_dev *gj, bool queue_first)
{
	struct sk_buff_head late;
	unsigned long used;
	long left;

	__skb_queue_head_init(&late);
	spin_lock_irq(&gj->tx_lock);
	gj->tx_held = true;
	gj->tx_before_hold = queue_first ? skb_queue_len(&gj->tx_wait) : 0;
	left = gj->tx_used || gj->tx_before_hold || gj->tx_on_usb;
	spin_unlock_irq(&gj->tx_lock);
	if (!left)
		return 0;

	/* First from the computer to the chip, and then out in the air. */
	left = wait_event_timeout(gj->tx_idle,
				  !READ_ONCE(gj->tx_on_usb) &&
				  !READ_ONCE(gj->tx_before_hold),
				  msecs_to_jiffies(DRAIN_TIMEOUT_MS));

	spin_lock_irq(&gj->tx_lock);
	for (; gj->tx_before_hold; gj->tx_before_hold--)
		__skb_queue_tail(&late, __skb_dequeue(&gj->tx_wait));
	used = xchg(&gj->tx_used, 0);
	spin_unlock_irq(&gj->tx_lock);
	gj->stats.tx_refused += skb_queue_len(&late);
	local_bh_disable();
	drop_all(gj, &late);
	local_bh_enable();

	return left ? gj_mac_wait_sent(gj, used) : -ETIMEDOUT;
}

int gj_data_hold(struct gj_dev *gj)
{
	return hold(gj, true);
}

int gj_data_pause(struct gj_dev *gj)
{
	return hold(gj, false);
}

void gj_data_release(struct gj_dev *gj)
{
	spin_lock_irq(&gj->tx_lock);
	gj->tx_held = false;
	gj->tx_before_hold = 0;
	spin_unlock_irq(&gj->tx_lock);
	local_bh_disable();
	tx_kick(gj);
	local_bh_enable();
	gj_data_wake(gj);
}

/* --- common --- */

static void bh_work(struct work_struct *work)
{
	struct gj_dev *gj = container_of(work, struct gj_dev, bh_work);

	rx_work(gj);
	data_work(gj);
	tx_work(gj);
}

/* Give up waiting for lost reports. Returns true if USB is stuck. */
static bool check_slots(struct gj_dev *gj)
{
	bool stuck = false, expired = false, give_up;
	unsigned int i;

	spin_lock_irq(&gj->tx_lock);
	for (i = 0; i < GJ_TX_SLOTS; i++) {
		struct gj_tx_slot *slot = &gj->tx_slots[i];

		if (!slot->skb)
			continue;
		if (!slot->usb_done) {
			stuck |= time_after(jiffies, slot->started +
					    msecs_to_jiffies(USB_TIMEOUT_MS));
		} else if (slot->wants_report && !slot->reported &&
			   time_after(jiffies, slot->started +
				      msecs_to_jiffies(REPORT_TIMEOUT_MS))) {
			slot->reported = true;
			expired = true;
			gj->stats.tx_reports_lost++;
		}
	}
	for (i = 0; i < GJ_TX_BATCHES; i++)
		stuck |= gj->tx_batches[i].state == GJ_BATCH_SENT &&
			 time_after(jiffies, gj->tx_batches[i].started +
				    msecs_to_jiffies(USB_TIMEOUT_MS));
	/* Waiting for reports that never come would make sending very slow. */
	give_up = expired && !gj->tx_reports_seen && !gj->tx_reports_off &&
		  gj->stats.tx_reports_lost >= GJ_TX_SLOTS;
	gj->tx_reports_off |= give_up;
	spin_unlock_irq(&gj->tx_lock);
	if (give_up)
		dev_warn(gj->dev, "no reports about ACKs from the adapter, going on without\n");
	if (expired)
		queue_work(system_bh_highpri_wq, &gj->bh_work);
	return stuck;
}

/* Returns true if resets do not help. */
static bool reset_stopped(struct gj_dev *gj)
{
	bool hopeless = gj->rx_resets > MAX_RESETS;
	unsigned long stopped;
	unsigned int out;

	spin_lock_irq(&gj->tx_lock);
	stopped = gj->tx_stopped;
	spin_unlock_irq(&gj->tx_lock);
	/* Until the bit is cleared, no new transfers are started. */
	for_each_set_bit(out, &stopped, gj->bulk_out_count) {
		reset_endpoint(gj, &gj->tx_anchor[out], gj->pipe_out[out]);
		spin_lock_irq(&gj->tx_lock);
		__clear_bit(out, &gj->tx_stopped);
		hopeless |= ++gj->tx_resets[out] > MAX_RESETS;
		spin_unlock_irq(&gj->tx_lock);
	}
	return hopeless;
}

/*
 * In USB 3 the chip may stop moving received frames from its memory to USB, most
 * often with much traffic. No transfer fails, and it does not end by itself.
 * Then frames wait in the chip in two looks after each other, while none come
 * out. Returns true if a new start of that part does not help.
 */
static bool check_reception(struct gj_dev *gj)
{
	unsigned int transfers = READ_ONCE(gj->rx_transfers);
	u32 waiting = 0;

	if (transfers != gj->rx_transfers_seen) {
		gj->rx_transfers_seen = transfers;
		gj->rx_last = jiffies;
		gj->rx_waiting = 0;
		gj->rx_jams = 0;
		return false;
	}
	/* With no buffer to move them to, they wait for this driver. */
	if (usb_anchor_empty(&gj->rx_anchor) || gj_mac_rx_waiting(gj, &waiting))
		return false;
	if (!waiting || !gj->rx_waiting) {
		gj->rx_waiting = waiting;
		return false;
	}
	gj->rx_waiting = 0;
	gj->stats.rx_jams++;
	dev_dbg(gj->dev, "the reception is jammed with %u frames\n", waiting);
	gj_mac_free_reception(gj);
	return ++gj->rx_jams > MAX_JAMS;
}

static void watchdog(struct work_struct *work)
{
	struct gj_dev *gj = container_of(work, struct gj_dev, watchdog.work);
	bool alive = true, stuck, deaf;
	unsigned int next = LOOK_MS;

	if (gj->restarting)
		return;
	rx_retry(gj);
	stuck = reset_stopped(gj);
	/* Also starts again what could not be sent the last time. */
	gj_data_wake(gj);
	stuck |= check_slots(gj);
	deaf = check_reception(gj);
	if (time_after_eq(jiffies, gj->next_check)) {
		gj->next_check = jiffies + msecs_to_jiffies(WATCHDOG_MS);
		/* An error is an unplugged adapter or a passing USB problem. */
		if (gj_chip_is_alive(gj, &alive))
			alive = true;
	}

	if (stuck || deaf || !alive) {
		dev_warn(gj->dev, "%s, starting it again\n",
			 !alive ? "the adapter has lost its state" :
			 stuck ? "the adapter stopped taking frames" :
				 "the adapter stopped giving frames");
		gj->stats.restarts++;
		gj->restarting = true;
		ieee80211_restart_hw(gj->hw);
		return;		/* gj_data_start() starts the watchdog again */
	}
	/* Where nothing is heard, there is nothing to look after. */
	if (time_after(jiffies, gj->rx_last + msecs_to_jiffies(WATCHDOG_MS)) &&
	    !gj->rx_waiting)
		next = WATCHDOG_MS;
	/* If something went wrong in the meantime, it already runs sooner. */
	queue_delayed_work(system_percpu_wq, &gj->watchdog,
			   msecs_to_jiffies(next));
}

int gj_data_start(struct gj_dev *gj)
{
	unsigned int i;

	/* What stopped before the adapter was started again */
	if (gj->rx_stopped)
		reset_endpoint(gj, &gj->rx_anchor, gj->pipe_in);
	reset_stopped(gj);
	gj->rx_stopped = false;
	gj->rx_resets = 0;
	memset(gj->tx_resets, 0, sizeof(gj->tx_resets));

	spin_lock_irq(&gj->tx_lock);
	gj->tx_on = true;
	gj->tx_held = false;
	gj->tx_before_hold = 0;
	gj->tx_used = 0;
	gj->tx_sample = jiffies;
	spin_unlock_irq(&gj->tx_lock);

	memset(&gj->rx_clock, 0, sizeof(gj->rx_clock));
	spin_lock_irq(&gj->rx_lock);
	gj->rx_on = true;
	spin_unlock_irq(&gj->rx_lock);
	for (i = 0; i < GJ_RX_URBS; i++)
		rx_submit(gj, &gj->rx_urbs[i], GFP_KERNEL);

	gj->rx_waiting = 0;
	gj->rx_jams = 0;
	gj->rx_last = jiffies;
	gj->next_check = jiffies + msecs_to_jiffies(WATCHDOG_MS);
	gj->restarting = false;
	schedule_delayed_work(&gj->watchdog, msecs_to_jiffies(WATCHDOG_MS));
	return 0;
}

static void kill_transfers(struct gj_dev *gj)
{
	unsigned int out;

	usb_kill_anchored_urbs(&gj->rx_anchor);
	for (out = 0; out < GJ_MAX_BULK_OUT; out++)
		usb_kill_anchored_urbs(&gj->tx_anchor[out]);
}

/* Afterwards nothing is with USB, and no frame is left in the driver. */
void gj_data_stop(struct gj_dev *gj)
{
	struct sk_buff *skb;
	unsigned int i;

	spin_lock_irq(&gj->rx_lock);
	gj->rx_on = false;
	spin_unlock_irq(&gj->rx_lock);
	spin_lock_irq(&gj->tx_lock);
	gj->tx_on = false;
	spin_unlock_irq(&gj->tx_lock);
	cancel_delayed_work_sync(&gj->watchdog);

	kill_transfers(gj);
	cancel_work_sync(&gj->bh_work);
	/* The work may have started a transfer while it was stopped. */
	kill_transfers(gj);
	cancel_work_sync(&gj->bh_work);

	INIT_LIST_HEAD(&gj->rx_done);
	INIT_LIST_HEAD(&gj->rx_idle);
	for (i = 0; i < GJ_TX_SLOTS; i++) {
		skb = gj->tx_slots[i].skb;
		gj->tx_slots[i].skb = NULL;
		if (skb)
			ieee80211_free_txskb(gj->hw, skb);
	}
	for (i = 0; i < GJ_TX_BATCHES; i++) {
		drop_all(gj, &gj->tx_batches[i].frames);
		gj->tx_batches[i].state = GJ_BATCH_FREE;
	}
	drop_all(gj, &gj->tx_wait);
	gj->tx_in_flight = 0;
	gj->tx_on_usb = 0;
}

int gj_data_init(struct gj_dev *gj)
{
	unsigned int i;

	init_usb_anchor(&gj->rx_anchor);
	for (i = 0; i < GJ_MAX_BULK_OUT; i++)
		init_usb_anchor(&gj->tx_anchor[i]);
	spin_lock_init(&gj->label_lock);
	spin_lock_init(&gj->rx_lock);
	spin_lock_init(&gj->tx_lock);
	spin_lock_init(&gj->inject_lock);
	INIT_LIST_HEAD(&gj->rx_done);
	INIT_LIST_HEAD(&gj->rx_idle);
	__skb_queue_head_init(&gj->tx_wait);
	init_waitqueue_head(&gj->tx_idle);
	INIT_WORK(&gj->bh_work, bh_work);
	INIT_DELAYED_WORK(&gj->watchdog, watchdog);

	for (i = 0; i < GJ_TX_SLOTS; i++) {
		gj->tx_slots[i].gj = gj;
		gj->tx_slots[i].urb = usb_alloc_urb(0, GFP_KERNEL);
		if (!gj->tx_slots[i].urb)
			return -ENOMEM;
	}
	for (i = 0; i < GJ_TX_BATCHES; i++) {
		struct gj_tx_batch *b = &gj->tx_batches[i];

		b->gj = gj;
		b->out = i % 2 && gj->bulk_out_count > OUT_LOW ? OUT_LOW :
								 OUT_NORMAL;
		__skb_queue_head_init(&b->frames);
		b->urb = usb_alloc_urb(0, GFP_KERNEL);
		b->buf = kmalloc(BATCH_SIZE, GFP_KERNEL);
		if (!b->urb || !b->buf)
			return -ENOMEM;
	}
	for (i = 0; i < GJ_RX_URBS; i++) {
		gj->rx_urbs[i].gj = gj;
		gj->rx_urbs[i].urb = usb_alloc_urb(0, GFP_KERNEL);
		gj->rx_urbs[i].buf = kmalloc(GJ_RX_BUF_SIZE, GFP_KERNEL);
		if (!gj->rx_urbs[i].urb || !gj->rx_urbs[i].buf)
			return -ENOMEM;
	}
	return 0;
}

/* Also cleans up after a gj_data_init() that failed. */
void gj_data_free(struct gj_dev *gj)
{
	unsigned int i;

	/* mac80211 may have woken a queue after the last stop. */
	cancel_work_sync(&gj->bh_work);
	for (i = 0; i < GJ_TX_SLOTS; i++)
		usb_free_urb(gj->tx_slots[i].urb);
	for (i = 0; i < GJ_TX_BATCHES; i++) {
		usb_free_urb(gj->tx_batches[i].urb);
		kfree(gj->tx_batches[i].buf);
	}
	for (i = 0; i < GJ_RX_URBS; i++) {
		usb_free_urb(gj->rx_urbs[i].urb);
		kfree(gj->rx_urbs[i].buf);
	}
}

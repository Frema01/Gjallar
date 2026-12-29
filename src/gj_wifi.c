// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * The Wi-Fi interface towards the kernel (mac80211): one station interface,
 * monitor interfaces, or both at the same time on the same channel.
 */
#include <linux/ctype.h>
#include <linux/debugfs.h>
#include <linux/ktime.h>
#include <net/cfg80211.h>

#include "gjallar.h"

/*
 * Frames received just before a channel change are still on their way when it
 * is done. This is how long they may take.
 */
#define LATE_FRAMES_MS		10

#define MAX_ATTEMPTS		31	/* ieee80211_tx_rate.count has 5 bits */

#define CHAN_2G(num, freq) {						\
	.band = NL80211_BAND_2GHZ, .hw_value = (num),			\
	.center_freq = (freq), .max_power = 30,				\
}
#define CHAN_5G(num) {							\
	.band = NL80211_BAND_5GHZ, .hw_value = (num),			\
	.center_freq = 5000 + (num) * 5, .max_power = 30,		\
}

static const struct ieee80211_channel channels_2g[] = {
	CHAN_2G(1, 2412), CHAN_2G(2, 2417), CHAN_2G(3, 2422), CHAN_2G(4, 2427),
	CHAN_2G(5, 2432), CHAN_2G(6, 2437), CHAN_2G(7, 2442), CHAN_2G(8, 2447),
	CHAN_2G(9, 2452), CHAN_2G(10, 2457), CHAN_2G(11, 2462),
	CHAN_2G(12, 2467), CHAN_2G(13, 2472), CHAN_2G(14, 2484),
};

static const struct ieee80211_channel channels_5g[] = {
	CHAN_5G(36), CHAN_5G(40), CHAN_5G(44), CHAN_5G(48),
	CHAN_5G(52), CHAN_5G(56), CHAN_5G(60), CHAN_5G(64),
	CHAN_5G(100), CHAN_5G(104), CHAN_5G(108), CHAN_5G(112),
	CHAN_5G(116), CHAN_5G(120), CHAN_5G(124), CHAN_5G(128),
	CHAN_5G(132), CHAN_5G(136), CHAN_5G(140), CHAN_5G(144),
	CHAN_5G(149), CHAN_5G(153), CHAN_5G(157), CHAN_5G(161), CHAN_5G(165),
};

/* 5 GHz uses the same list without the four 802.11b rates. */
static struct ieee80211_rate rates[] = {
	{ .bitrate = 10 },
	{ .bitrate = 20 },
	{ .bitrate = 55 },
	{ .bitrate = 110 },
	{ .bitrate = 60 },
	{ .bitrate = 90 },
	{ .bitrate = 120 },
	{ .bitrate = 180 },
	{ .bitrate = 240 },
	{ .bitrate = 360 },
	{ .bitrate = 480 },
	{ .bitrate = 540 },
};

/* Unplugging the adapter is not an error, so it is not reported. */
static void report_error(struct gj_dev *gj, const char *what, int ret)
{
	if (ret && ret != -ENODEV)
		dev_err(gj->dev, "%s failed: %d\n", what, ret);
}

static int set_channel(struct gj_dev *gj, const struct cfg80211_chan_def *def)
{
	ktime_t start = ktime_get();
	enum gj_bandwidth bw;
	struct gj_chan chan;
	u32 us;
	int ret;

	switch (def->width) {
	case NL80211_CHAN_WIDTH_20_NOHT:
	case NL80211_CHAN_WIDTH_20:
		bw = GJ_BW_20;
		break;
	case NL80211_CHAN_WIDTH_40:
		bw = GJ_BW_40;
		break;
	case NL80211_CHAN_WIDTH_80:
		bw = GJ_BW_80;
		break;
	default:
		return -EINVAL;
	}
	ret = gj_chan_init(&chan, def->chan->hw_value,
			   (int)def->center_freq1 - def->chan->center_freq, bw);
	if (ret)
		return ret;

	/* A timeout here must not keep the user on the old channel. */
	ret = gj_data_hold(gj);
	if (ret && ret != -ETIMEDOUT)
		goto out;

	spin_lock_bh(&gj->label_lock);
	/* The first channel after the start has nothing before it. */
	gj->label.uncertain = gj->label.now.primary;
	gj->label.before = gj->label.now;
	gj->label.now = chan;
	gj->label_until = KTIME_MAX;
	spin_unlock_bh(&gj->label_lock);

	ret = gj_phy_set_channel(gj, &chan);
	gj->tuned = ret ? (struct cfg80211_chan_def){ } : *def;

	spin_lock_bh(&gj->label_lock);
	gj->label_until = ktime_add_ms(ktime_get(), LATE_FRAMES_MS);
	spin_unlock_bh(&gj->label_lock);
out:
	gj_data_release(gj);

	us = ktime_us_delta(ktime_get(), start);
	gj->stats.channel_switches++;
	gj->stats.channel_switch_us = us;
	gj->stats.channel_switch_max_us =
		max(us, gj->stats.channel_switch_max_us);
	return ret;
}

struct power_limit {
	const struct ieee80211_vif *leaving;
	int dbm;
};

static void limit_power(void *data, u8 *mac, struct ieee80211_vif *vif)
{
	struct power_limit *limit = data;

	/* INT_MIN means that it has not been set. */
	if (vif != limit->leaving && vif->bss_conf.txpower != INT_MIN)
		limit->dbm = min(limit->dbm, vif->bss_conf.txpower);
}

/*
 * The limit for the channel, and the lowest that is set for an interface. One
 * that is being added or removed is not in the list, or still in it.
 */
static void read_power_cap(struct gj_dev *gj, struct ieee80211_vif *arriving,
			   const struct ieee80211_vif *leaving)
{
	struct power_limit limit = {
		.leaving = leaving,
		.dbm = gj->hw->conf.power_level,
	};

	if (arriving)
		limit_power(&limit, NULL, arriving);
	ieee80211_iterate_active_interfaces_atomic(gj->hw,
						   IEEE80211_IFACE_ITER_NORMAL,
						   limit_power, &limit);
	gj->power_cap = clamp(limit.dbm, 0, GJ_POWER_MAX) * 2;
}

/*
 * mac80211 does not always tell when the last monitor interface stops wanting
 * the frames of others, damaged frames and control frames.
 */
static int apply_filter(struct gj_dev *gj)
{
	unsigned int flags = gj->filter;

	if (!gj->monitors)
		flags &= ~(FIF_OTHER_BSS | FIF_FCSFAIL | FIF_CONTROL);
	return gj_mac_set_filter(gj, flags);
}

struct channel_use {
	const struct cfg80211_chan_def *wanted;
	struct cfg80211_chan_def taken;	/* without .chan if there is none */
};

static void find_taken(void *data, u8 *mac, struct ieee80211_vif *vif)
{
	const struct ieee80211_chanctx_conf *ctx;
	struct channel_use *use = data;

	/* An access point that changes channel takes its station with it. */
	ctx = rcu_dereference(vif->bss_conf.chanctx_conf);
	if (ctx && !vif->bss_conf.csa_active &&
	    !cfg80211_chandef_compatible(use->wanted, &ctx->def))
		use->taken = ctx->def;
}

/*
 * There is one radio, but mac80211 lets a monitor interface and a connection
 * ask for different channels, and then the last one wins without the other
 * knowing. Here the first one keeps its channel, and the last gets an error.
 * To leave the channel for a moment, for a scan, is always allowed.
 */
static int change_channel(struct gj_dev *gj)
{
	struct ieee80211_conf *conf = &gj->hw->conf;
	struct channel_use use = { .wanted = &conf->chandef };
	int ret = 0;

	/*
	 * When a monitor changes channel, mac80211 first lets go of the old one
	 * and asks for its default channel. Going there would double the time
	 * of every change, so wait and see if a new channel comes at once. With
	 * a station interface, it may be a real request for that channel.
	 */
	if (conf->flags & IEEE80211_CONF_OFFCHANNEL && !gj->vif) {
		wiphy_work_queue(gj->hw->wiphy, &gj->unused_channel);
		return 0;
	}

	if (!(conf->flags & IEEE80211_CONF_OFFCHANNEL))
		ieee80211_iterate_active_interfaces_atomic(gj->hw,
					IEEE80211_IFACE_ITER_NORMAL,
					find_taken, &use);
	if (!use.taken.chan)
		return set_channel(gj, &conf->chandef);

	/* The next request for the same channel must come here again. */
	conf->chandef = use.taken;
	if (!cfg80211_chandef_identical(&gj->tuned, &use.taken))
		ret = set_channel(gj, &use.taken);
	return ret ? ret : -EBUSY;
}

/* No other channel came. */
static void unused_channel_work(struct wiphy *wiphy, struct wiphy_work *work)
{
	struct gj_dev *gj = container_of(work, struct gj_dev, unused_channel);
	const struct cfg80211_chan_def *def = &gj->hw->conf.chandef;

	mutex_lock(&gj->lock);
	if (gj->running && !cfg80211_chandef_identical(&gj->tuned, def))
		report_error(gj, "changing channel", set_channel(gj, def));
	mutex_unlock(&gj->lock);
}

static void stop_locked(struct gj_dev *gj)
{
	if (!gj->running)
		return;
	gj->running = false;
	wiphy_work_cancel(gj->hw->wiphy, &gj->unused_channel);
	gj_track_stop(gj);
	gj_data_stop(gj);
	gj_chip_stop(gj);
}

static int gj_op_start(struct ieee80211_hw *hw)
{
	struct gj_dev *gj = hw->priv;
	int ret;

	mutex_lock(&gj->lock);
	/* After ieee80211_restart_hw() there was no stop. */
	stop_locked(gj);
	memset(&gj->label, 0, sizeof(gj->label));
	/* It adds interfaces, stations and keys again after this. */
	gj->vif = NULL;
	gj->monitors = 0;
	RCU_INIT_POINTER(gj->ap, NULL);
	bitmap_zero(gj->keys, GJ_KEY_PLACES);
	eth_zero_addr(gj->ap_addr);
	gj->ap_signal = 0;
	gj->mailbox = 0;

	ret = gj_chip_start(gj);
	if (ret)
		goto err_stop;
	ret = gj_mac_start(gj);
	if (ret)
		goto err_stop;
	ret = gj_phy_start(gj);
	if (ret)
		goto err_stop;
	ret = gj_mac_send_info(gj);
	if (ret)
		goto err_stop;
	/* mac80211 only tells about changes, and not about the first channel. */
	read_power_cap(gj, NULL, NULL);
	ret = set_channel(gj, &hw->conf.chandef);
	if (ret)
		goto err_stop;
	ret = gj_track_start(gj);
	if (ret)
		goto err_stop;
	ret = gj_data_start(gj);
	if (ret)
		goto err_stop;
	gj->running = true;
	mutex_unlock(&gj->lock);
	return 0;

err_stop:
	report_error(gj, "starting the radio", ret);
	gj_track_stop(gj);
	gj_chip_stop(gj);
	mutex_unlock(&gj->lock);
	return ret;
}

static void gj_op_stop(struct ieee80211_hw *hw, bool suspend)
{
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	stop_locked(gj);
	mutex_unlock(&gj->lock);
}

static int gj_op_config(struct ieee80211_hw *hw, int radio_idx, u32 changed)
{
	struct gj_dev *gj = hw->priv;
	int ret = 0;

	mutex_lock(&gj->lock);
	if (!gj->running)
		goto out;

	read_power_cap(gj, NULL, NULL);
	if (changed & IEEE80211_CONF_CHANGE_CHANNEL)
		ret = change_channel(gj);
	else if (changed & IEEE80211_CONF_CHANGE_POWER)
		ret = gj_phy_set_power(gj);
	if (ret != -EBUSY)
		report_error(gj, "changing channel or power", ret);
out:
	mutex_unlock(&gj->lock);
	return ret;
}

static int gj_op_add_interface(struct ieee80211_hw *hw,
			       struct ieee80211_vif *vif)
{
	struct gj_dev *gj = hw->priv;
	int ret = 0;

	mutex_lock(&gj->lock);
	if (vif->type == NL80211_IFTYPE_STATION) {
		/* The chip answers for one address. */
		ret = gj->vif ? -EBUSY : gj_link_open(gj, vif->addr);
		if (!ret)
			gj->vif = vif;
	} else if (vif->type == NL80211_IFTYPE_MONITOR) {
		gj->monitors++;
		/*
		 * It lost its channel when it was closed. If mac80211 still
		 * remembered it, frames from other channels would be dropped.
		 */
		if (!rcu_access_pointer(vif->bss_conf.chanctx_conf))
			memset(&vif->bss_conf.chanreq, 0,
			       sizeof(vif->bss_conf.chanreq));
	} else {
		ret = -EOPNOTSUPP;
	}
	if (!ret)
		read_power_cap(gj, vif, NULL);
	mutex_unlock(&gj->lock);
	return ret;
}

/* Tell the receive path whose signal it should follow. */
static void follow_signal(struct gj_dev *gj, const u8 *addr)
{
	spin_lock_bh(&gj->label_lock);
	ether_addr_copy(gj->ap_addr, addr);
	gj->ap_signal = 0;
	spin_unlock_bh(&gj->label_lock);
}

static int apply_slot(struct gj_dev *gj, bool short_slot)
{
	unsigned int ac;
	int ret;

	ret = gj_link_set_slot(gj, short_slot);
	for (ac = 0; ac < IEEE80211_NUM_ACS && !ret; ac++)
		ret = gj_link_set_queue(gj, ac, &gj->queues[ac], short_slot);
	return ret;
}

static int apply_bss(struct gj_dev *gj, const struct ieee80211_vif *vif,
		     const struct ieee80211_bss_conf *info, u64 changed)
{
	int ret = 0;

	if (changed & BSS_CHANGED_BSSID) {
		follow_signal(gj, info->bssid);
		ret = gj_link_set_bssid(gj, info->bssid);
	}
	if (!ret && (changed & BSS_CHANGED_ASSOC))
		ret = gj_link_set_associated(gj, vif->cfg.assoc, vif->cfg.aid);
	if (!ret && (changed & BSS_CHANGED_ERP_SLOT))
		ret = apply_slot(gj, info->use_short_slot);
	return ret;
}

static void gj_op_bss_info_changed(struct ieee80211_hw *hw,
				   struct ieee80211_vif *vif,
				   struct ieee80211_bss_conf *info, u64 changed)
{
	struct gj_dev *gj = hw->priv;
	int ret = 0;

	mutex_lock(&gj->lock);
	if (gj->running && vif == gj->vif)
		ret = apply_bss(gj, vif, info, changed);
	if (changed & BSS_CHANGED_TXPOWER) {
		read_power_cap(gj, NULL, NULL);
		if (gj->running && !ret)
			ret = gj_phy_set_power(gj);
	}
	report_error(gj, "changing the connection", ret);
	mutex_unlock(&gj->lock);
}

static void gj_op_remove_interface(struct ieee80211_hw *hw,
				   struct ieee80211_vif *vif)
{
	struct gj_dev *gj = hw->priv;
	s8 power_before;
	int ret = 0;

	mutex_lock(&gj->lock);
	power_before = gj->power_cap;
	if (vif == gj->vif) {
		if (gj->running)
			report_error(gj, "clearing the address",
				     gj_link_open(gj, NULL));
		follow_signal(gj, (const u8[ETH_ALEN]){ 0 });
		gj->vif = NULL;
	}
	read_power_cap(gj, NULL, vif);
	if (gj->running && gj->power_cap != power_before)
		ret = gj_phy_set_power(gj);
	if (vif->type == NL80211_IFTYPE_MONITOR && !--gj->monitors &&
	    gj->running && !ret)
		ret = apply_filter(gj);
	report_error(gj, "removing an interface", ret);
	mutex_unlock(&gj->lock);
}

static void gj_op_configure_filter(struct ieee80211_hw *hw,
				   unsigned int changed, unsigned int *flags,
				   u64 multicast)
{
	struct gj_dev *gj = hw->priv;

	/* Probe requests and multicast are always received. */
	*flags &= FIF_OTHER_BSS | FIF_FCSFAIL | FIF_CONTROL | FIF_PSPOLL |
		  FIF_BCN_PRBRESP_PROMISC | FIF_PROBE_REQ | FIF_ALLMULTI;
	*flags |= FIF_PROBE_REQ | FIF_ALLMULTI;

	mutex_lock(&gj->lock);
	gj->filter = *flags;
	if (gj->running)
		report_error(gj, "changing the receive filter",
			     apply_filter(gj));
	mutex_unlock(&gj->lock);
}

static void gj_op_tx(struct ieee80211_hw *hw,
		     struct ieee80211_tx_control *control, struct sk_buff *skb)
{
	gj_data_send(hw->priv, skb);
}

static void gj_op_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			u32 queues, bool drop)
{
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	if (gj->running) {
		gj_data_hold(gj);
		gj_data_release(gj);
	}
	mutex_unlock(&gj->lock);
}

/* The driver reads the value for each frame. Injected frames ignore it. */
static int gj_op_set_rts_threshold(struct ieee80211_hw *hw, int radio_idx,
				   u32 value)
{
	return 0;
}

static void gj_op_wake_tx_queue(struct ieee80211_hw *hw,
				struct ieee80211_txq *txq)
{
	if (txq->vif->type == NL80211_IFTYPE_MONITOR) {
		gj_data_inject(hw->priv, txq);
		return;
	}
	ieee80211_schedule_txq(hw, txq);
	gj_data_wake(hw->priv);
}

static int gj_op_conf_tx(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			 unsigned int link_id, u16 ac,
			 const struct ieee80211_tx_queue_params *params)
{
	struct gj_dev *gj = hw->priv;
	int ret = 0;

	mutex_lock(&gj->lock);
	if (gj->running && vif == gj->vif) {
		gj->queues[ac] = *params;
		ret = gj_link_set_queue(gj, ac, params,
					vif->bss_conf.use_short_slot);
	}
	mutex_unlock(&gj->lock);
	return ret;
}

static int gj_op_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd,
			 struct ieee80211_vif *vif, struct ieee80211_sta *sta,
			 struct ieee80211_key_conf *key)
{
	static const u8 everybody[ETH_ALEN] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff
	};
	struct gj_dev *gj = hw->priv;
	int ret = -EOPNOTSUPP;

	mutex_lock(&gj->lock);
	if (cmd == SET_KEY && gj->running && vif == gj->vif) {
		ret = gj_link_add_key(gj, sta ? sta->addr : everybody, key);
	} else if (cmd == DISABLE_KEY && !gj->running) {
		ret = 0;	/* it went when the chip was turned off */
	} else if (cmd == DISABLE_KEY) {
		/* Frames that were encrypted with it must be gone first. */
		gj_data_pause(gj);
		report_error(gj, "removing a key",
			     gj_link_remove_key(gj, key->hw_key_idx));
		gj_data_release(gj);
		ret = 0;
	}
	mutex_unlock(&gj->lock);
	return ret;
}

/* The access point has accepted this station. */
static int gj_op_sta_add(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			 struct ieee80211_sta *sta)
{
	const struct ieee80211_sta_ht_cap *ht = &sta->deflink.ht_cap;
	struct gj_sta *st = (struct gj_sta *)sta->drv_priv;
	struct gj_dev *gj = hw->priv;
	int ret = -EBUSY;

	mutex_lock(&gj->lock);
	if (vif != gj->vif || rcu_access_pointer(gj->ap))
		goto out;

	memset(st, 0, sizeof(*st));
	if (ht->ht_supported) {
		st->aggregate = (4 << ht->ampdu_factor) - 1;
		st->density = ht->ampdu_density;
	}
	/* Do not combine frames before the rate is known. */
	sta->deflink.agg.max_rc_amsdu_len = 1;

	/* All rates to begin with. The slowest go when the signal is known. */
	gj->signal_level = 0;
	gj_data_forget_rate(gj);
	/* The firmware may answer at once, so be ready first. */
	rcu_assign_pointer(gj->ap, sta);
	ret = gj_track_set_rates(gj, sta, true);
	if (!ret)
		ret = gj_link_set_station(gj, true);
	if (ret)
		RCU_INIT_POINTER(gj->ap, NULL);
out:
	mutex_unlock(&gj->lock);
	if (ret)
		synchronize_net();	/* mac80211 will free it */
	return ret;
}

static int gj_op_sta_remove(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
			    struct ieee80211_sta *sta)
{
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	if (rcu_access_pointer(gj->ap) == sta) {
		RCU_INIT_POINTER(gj->ap, NULL);
		if (gj->running) {
			gj_data_pause(gj);
			report_error(gj, "removing the access point",
				     gj_link_set_station(gj, false));
			gj_data_release(gj);
		}
	}
	mutex_unlock(&gj->lock);
	synchronize_net();	/* bh_work may still be using it */
	return 0;
}

/* This may not sleep, so the work is left to gj_track.c. */
static void gj_op_link_sta_rc_update(struct ieee80211_hw *hw,
				     struct ieee80211_vif *vif,
				     struct ieee80211_link_sta *link_sta,
				     u32 changed)
{
	struct gj_dev *gj = hw->priv;

	if (rcu_access_pointer(gj->ap) != link_sta->sta)
		return;
	WRITE_ONCE(gj->rates_changed, true);
	wiphy_delayed_work_queue(hw->wiphy, &gj->track, 0);
}

static void gj_op_sta_statistics(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif,
				 struct ieee80211_sta *sta,
				 struct station_info *sinfo)
{
	struct gj_dev *gj = hw->priv;

	if (rcu_access_pointer(gj->ap) != sta)
		return;
	gj_data_rate_info(gj, &sinfo->txrate);
	sinfo->filled |= BIT_ULL(NL80211_STA_INFO_TX_BITRATE);
}

/* The chip takes care of aggregation. It only needs a yes. */
static int gj_op_ampdu_action(struct ieee80211_hw *hw,
			      struct ieee80211_vif *vif,
			      struct ieee80211_ampdu_params *params)
{
	switch (params->action) {
	case IEEE80211_AMPDU_TX_START:
		return IEEE80211_AMPDU_TX_START_IMMEDIATE;
	case IEEE80211_AMPDU_TX_STOP_CONT:
	case IEEE80211_AMPDU_TX_STOP_FLUSH:
	case IEEE80211_AMPDU_TX_STOP_FLUSH_CONT:
		ieee80211_stop_tx_ba_cb_irqsafe(vif, params->sta->addr,
						params->tid);
		return 0;
	case IEEE80211_AMPDU_TX_OPERATIONAL:
	case IEEE80211_AMPDU_RX_START:
	case IEEE80211_AMPDU_RX_STOP:
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

static void gj_op_sw_scan_start(struct ieee80211_hw *hw,
				struct ieee80211_vif *vif, const u8 *mac_addr)
{
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	gj->scanning = true;
	/* Listen for weak networks, and answer for a random address. */
	if (gj->running && (gj_phy_set_gain(gj, GJ_GAIN_MIN) ||
			    (vif == gj->vif &&
			     gj_link_set_address(gj, mac_addr))))
		dev_dbg(gj->dev, "preparing the scan failed\n");
	mutex_unlock(&gj->lock);
}

static void gj_op_sw_scan_complete(struct ieee80211_hw *hw,
				   struct ieee80211_vif *vif)
{
	struct gj_dev *gj = hw->priv;
	u32 alarms;

	mutex_lock(&gj->lock);
	gj->scanning = false;
	/* False alarms from other channels are not counted. */
	if (gj->running && (gj_phy_set_gain(gj, gj->gain.history[0]) ||
			    gj_phy_count_alarms(gj, &alarms) ||
			    (vif == gj->vif &&
			     gj_link_set_address(gj, vif->addr))))
		dev_dbg(gj->dev, "ending the scan failed\n");
	mutex_unlock(&gj->lock);
}

/* Called before the first frame of a new connection. */
static void gj_op_mgd_prepare_tx(struct ieee80211_hw *hw,
				 struct ieee80211_vif *vif,
				 struct ieee80211_prep_tx_info *info)
{
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	if (gj->running && !gj_phy_is_calibrated(gj))
		report_error(gj, "calibration", gj_phy_calibrate(gj));
	mutex_unlock(&gj->lock);
}

static const struct ieee80211_ops gj_wifi_ops = {
	.start = gj_op_start,
	.stop = gj_op_stop,
	.config = gj_op_config,
	.add_interface = gj_op_add_interface,
	.remove_interface = gj_op_remove_interface,
	.bss_info_changed = gj_op_bss_info_changed,
	.configure_filter = gj_op_configure_filter,
	.tx = gj_op_tx,
	.wake_tx_queue = gj_op_wake_tx_queue,
	.conf_tx = gj_op_conf_tx,
	.set_key = gj_op_set_key,
	.sta_add = gj_op_sta_add,
	.sta_remove = gj_op_sta_remove,
	.link_sta_rc_update = gj_op_link_sta_rc_update,
	.sta_statistics = gj_op_sta_statistics,
	.ampdu_action = gj_op_ampdu_action,
	.sw_scan_start = gj_op_sw_scan_start,
	.sw_scan_complete = gj_op_sw_scan_complete,
	.mgd_prepare_tx = gj_op_mgd_prepare_tx,
	.flush = gj_op_flush,
	.set_rts_threshold = gj_op_set_rts_threshold,
	/* The adapter has one radio, on one channel at a time. */
	.add_chanctx = ieee80211_emulate_add_chanctx,
	.remove_chanctx = ieee80211_emulate_remove_chanctx,
	.change_chanctx = ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx = ieee80211_emulate_switch_vif_chanctx,
};

/* The country decides how strong and how considerate the radio must be. */
static void reg_notifier(struct wiphy *wiphy,
			 struct regulatory_request *request)
{
	struct ieee80211_hw *hw = wiphy_to_ieee80211_hw(wiphy);
	struct gj_dev *gj = hw->priv;

	mutex_lock(&gj->lock);
	switch (request->dfs_region) {
	case NL80211_DFS_FCC:
		gj->region = GJ_REGION_FCC;
		break;
	case NL80211_DFS_ETSI:
		gj->region = GJ_REGION_ETSI;
		break;
	case NL80211_DFS_JP:
		gj->region = GJ_REGION_MKK;
		break;
	default:
		gj->region = GJ_REGION_UNKNOWN;
		break;
	}
	if (gj->running && gj->chan.primary)
		report_error(gj, "changing the transmit power",
			     gj_phy_set_power(gj));
	mutex_unlock(&gj->lock);
}

static void init_ht(struct gj_dev *gj, struct ieee80211_sta_ht_cap *ht)
{
	unsigned int i;

	ht->ht_supported = true;
	ht->cap = IEEE80211_HT_CAP_SUP_WIDTH_20_40 | IEEE80211_HT_CAP_SGI_20 |
		  IEEE80211_HT_CAP_SGI_40 | IEEE80211_HT_CAP_LDPC_CODING |
		  IEEE80211_HT_CAP_DSSSCCK40 | IEEE80211_HT_CAP_MAX_AMSDU |
		  1 << IEEE80211_HT_CAP_RX_STBC_SHIFT;
	if (gj->rf_paths > 1)
		ht->cap |= IEEE80211_HT_CAP_TX_STBC;
	ht->ampdu_factor = IEEE80211_HT_MAX_AMPDU_64K;
	ht->ampdu_density = IEEE80211_HT_MPDU_DENSITY_16;
	for (i = 0; i < gj->streams; i++)
		ht->mcs.rx_mask[i] = 0xff;
	ht->mcs.tx_params = IEEE80211_HT_MCS_TX_DEFINED;
}

static void init_vht(struct gj_dev *gj, struct ieee80211_sta_vht_cap *vht)
{
	u16 map = 0;
	unsigned int i;

	for (i = 0; i < 8; i++)
		map |= (i < gj->streams ? IEEE80211_VHT_MCS_SUPPORT_0_9 :
					  IEEE80211_VHT_MCS_NOT_SUPPORTED) <<
		       (i * 2);
	vht->vht_supported = true;
	vht->cap = IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454 |
		   IEEE80211_VHT_CAP_RXLDPC | IEEE80211_VHT_CAP_SHORT_GI_80 |
		   IEEE80211_VHT_CAP_RXSTBC_1 | IEEE80211_VHT_CAP_HTC_VHT |
		   IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK;
	if (gj->rf_paths > 1)
		vht->cap |= IEEE80211_VHT_CAP_TXSTBC;
	vht->vht_mcs.rx_mcs_map = cpu_to_le16(map);
	vht->vht_mcs.tx_mcs_map = cpu_to_le16(map);
}

static int init_bands(struct gj_dev *gj)
{
	struct ieee80211_supported_band *b2 = &gj->bands[0];
	struct ieee80211_supported_band *b5 = &gj->bands[1];

	/* The kernel writes to the lists, so each adapter has its own. */
	b2->channels = devm_kmemdup(gj->dev, channels_2g, sizeof(channels_2g),
				    GFP_KERNEL);
	b5->channels = devm_kmemdup(gj->dev, channels_5g, sizeof(channels_5g),
				    GFP_KERNEL);
	if (!b2->channels || !b5->channels)
		return -ENOMEM;

	b2->band = NL80211_BAND_2GHZ;
	b2->n_channels = ARRAY_SIZE(channels_2g);
	b2->bitrates = rates;
	b2->n_bitrates = ARRAY_SIZE(rates);
	init_ht(gj, &b2->ht_cap);

	b5->band = NL80211_BAND_5GHZ;
	b5->n_channels = ARRAY_SIZE(channels_5g);
	b5->bitrates = rates + 4;
	b5->n_bitrates = ARRAY_SIZE(rates) - 4;
	init_ht(gj, &b5->ht_cap);
	init_vht(gj, &b5->vht_cap);

	gj->hw->wiphy->bands[NL80211_BAND_2GHZ] = b2;
	gj->hw->wiphy->bands[NL80211_BAND_5GHZ] = b5;
	return 0;
}

static void add_debugfs(struct gj_dev *gj)
{
	struct dentry *dir;

	dir = debugfs_create_dir("gjallar", gj->hw->wiphy->debugfsdir);
#define ADD(name) debugfs_create_u32(#name, 0444, dir, &gj->stats.name)
	ADD(rx_frames);
	ADD(rx_fcs_errors);
	ADD(rx_unknown_channel);
	ADD(rx_corrupt);
	ADD(rx_usb_errors);
	ADD(rx_jams);
	ADD(tx_frames);
	ADD(tx_refused);
	ADD(tx_usb_errors);
	ADD(tx_reports_lost);
	ADD(usb_resets);
	ADD(channel_switches);
	ADD(channel_switch_us);
	ADD(channel_switch_max_us);
	ADD(restarts);
	ADD(calibrations);
	ADD(calibration_us);
	ADD(calibrations_failed);
	ADD(gain);
	ADD(false_alarms);
	ADD(thermometer);
	ADD(signal);
#undef ADD
}

struct gj_dev *gj_wifi_alloc(struct device *dev)
{
	struct ieee80211_hw *hw;
	struct gj_dev *gj;

	hw = ieee80211_alloc_hw(sizeof(*gj), &gj_wifi_ops);
	if (!hw)
		return NULL;
	SET_IEEE80211_DEV(hw, dev);
	gj = hw->priv;
	gj->hw = hw;
	gj->dev = dev;
	gj->region = GJ_REGION_UNKNOWN;
	mutex_init(&gj->lock);
	wiphy_work_init(&gj->unused_channel, unused_channel_work);
	gj_track_init(gj);
	return gj;
}

void gj_wifi_free(struct gj_dev *gj)
{
	mutex_destroy(&gj->lock);
	ieee80211_free_hw(gj->hw);
}

int gj_wifi_register(struct gj_dev *gj)
{
	struct ieee80211_hw *hw = gj->hw;
	int ret;

	ret = gj_data_init(gj);
	if (ret)
		goto err_free;
	ret = init_bands(gj);
	if (ret)
		goto err_free;

	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, RX_INCLUDES_FCS);
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);
	/*
	 * A monitor interface has a channel and a power of its own. Otherwise
	 * it loses its channel as soon as another interface is opened.
	 */
	ieee80211_hw_set(hw, NO_VIRTUAL_MONITOR);
	/* Without this, mac80211 does not tell about its power. */
	ieee80211_hw_set(hw, WANT_MONITOR_VIF);
	/* This keeps the duration and rate of injected frames as they are. */
	ieee80211_hw_set(hw, HAS_RATE_CONTROL);
	ieee80211_hw_set(hw, AMPDU_AGGREGATION);
	ieee80211_hw_set(hw, MFP_CAPABLE);
	/* The driver copies the frames, so they may come in pieces. */
	ieee80211_hw_set(hw, SUPPORT_FAST_XMIT);
	ieee80211_hw_set(hw, SUPPORTS_AMSDU_IN_AMPDU);
	ieee80211_hw_set(hw, TX_AMSDU);
	ieee80211_hw_set(hw, TX_FRAG_LIST);

	hw->queues = IEEE80211_NUM_ACS;	/* required for 802.11n and ac */
	hw->extra_tx_headroom = GJ_TX_DESC_SIZE;
	hw->max_rates = 1;
	hw->max_rate_tries = MAX_ATTEMPTS;
	hw->sta_data_size = sizeof(struct gj_sta);
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION) |
				     BIT(NL80211_IFTYPE_MONITOR);
	hw->wiphy->features |= NL80211_FEATURE_SCAN_RANDOM_MAC_ADDR;
	wiphy_ext_feature_set(hw->wiphy, NL80211_EXT_FEATURE_CAN_REPLACE_PTK0);
	hw->wiphy->reg_notifier = reg_notifier;
	SET_IEEE80211_PERM_ADDR(hw, gj->efuse.mac);

	ret = ieee80211_register_hw(hw);
	if (ret)
		goto err_free;
	gj->registered = true;
	add_debugfs(gj);

	/* Some adapters are made for one country. */
	if (isupper(gj->efuse.country[0]) && isupper(gj->efuse.country[1]))
		regulatory_hint(hw->wiphy, gj->efuse.country);
	return 0;

err_free:
	gj_data_free(gj);
	return ret;
}

void gj_wifi_unregister(struct gj_dev *gj)
{
	if (!gj->registered)
		return;
	ieee80211_unregister_hw(gj->hw);
	gj_data_free(gj);
	gj->registered = false;
}

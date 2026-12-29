// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Adjustment of the radio while it runs, every two seconds: how sensitive the
 * receiver is, how much power the transmitter needs at this temperature, and
 * which rates suit the signal of the access point.
 */
#include <linux/ieee80211.h>
#include <linux/jiffies.h>
#include <linux/rcupdate.h>
#include <net/mac80211.h>

#include "gjallar.h"

#define TRACK_MS		2000

static struct ieee80211_sta *access_point(struct gj_dev *gj)
{
	return rcu_dereference_protected(gj->ap, lockdep_is_held(&gj->lock));
}

static u8 vht_rate_count(u16 map, unsigned int streams)
{
	switch (map >> (streams - 1) * 2 & 3) {
	case IEEE80211_VHT_MCS_SUPPORT_0_7:
		return 8;
	case IEEE80211_VHT_MCS_SUPPORT_0_8:
		return 9;
	case IEEE80211_VHT_MCS_SUPPORT_0_9:
		return 10;
	default:
		return 0;
	}
}

static void describe_peer(const struct gj_dev *gj,
			  const struct ieee80211_link_sta *sta,
			  struct gj_peer *peer)
{
	const struct ieee80211_sta_vht_cap *vht = &sta->vht_cap;
	const struct ieee80211_sta_ht_cap *ht = &sta->ht_cap;
	bool one_stream = sta->rx_nss == 1;
	u16 map;

	memset(peer, 0, sizeof(*peer));
	peer->is_5g = gj->chan.is_5g;
	peer->legacy = peer->is_5g ? sta->supp_rates[NL80211_BAND_5GHZ] << 4 :
				     sta->supp_rates[NL80211_BAND_2GHZ];
	if (ht->ht_supported) {
		peer->ht = ht->mcs.rx_mask[0];
		if (!one_stream)
			peer->ht |= ht->mcs.rx_mask[1] << 8;
		peer->short_gi[GJ_BW_20] = ht->cap & IEEE80211_HT_CAP_SGI_20;
		peer->short_gi[GJ_BW_40] = ht->cap & IEEE80211_HT_CAP_SGI_40;
		peer->ldpc = ht->cap & IEEE80211_HT_CAP_LDPC_CODING;
		peer->stbc = ht->cap & IEEE80211_HT_CAP_RX_STBC;
	}
	if (vht->vht_supported) {
		map = le16_to_cpu(vht->vht_mcs.rx_mcs_map);
		peer->vht[0] = vht_rate_count(map, 1);
		if (!one_stream)
			peer->vht[1] = vht_rate_count(map, 2);
		peer->short_gi[GJ_BW_80] =
			vht->cap & IEEE80211_VHT_CAP_SHORT_GI_80;
		peer->ldpc = vht->cap & IEEE80211_VHT_CAP_RXLDPC;
		peer->stbc = vht->cap & IEEE80211_VHT_CAP_RXSTBC_MASK;
	}
	if (sta->bandwidth >= IEEE80211_STA_RX_BW_80)
		peer->bw = GJ_BW_80;
	else if (sta->bandwidth == IEEE80211_STA_RX_BW_40)
		peer->bw = GJ_BW_40;
	peer->bw = min(peer->bw, gj->chan.bw);
}

int gj_track_set_rates(struct gj_dev *gj, struct ieee80211_sta *sta, bool first)
{
	struct gj_sta *st = (struct gj_sta *)sta->drv_priv;
	struct gj_rate_plan plan;
	struct gj_peer peer;
	u32 old[2], new[2];

	describe_peer(gj, &sta->deflink, &peer);
	gj_ra_plan(&peer, gj->streams, gj->signal_level, &plan);
	gj_ra_message(&st->plan, GJ_STATION_AP, first, old);
	gj_ra_message(&plan, GJ_STATION_AP, first, new);

	spin_lock_irq(&gj->tx_lock);
	st->plan = plan;
	spin_unlock_irq(&gj->tx_lock);
	if (!first && old[0] == new[0] && old[1] == new[1])
		return 0;
	return gj_link_set_rates(gj, &plan, first);
}

/* The average signal of the access point in dBm + 100, or 0 if not known. */
static u8 read_signal(struct gj_dev *gj)
{
	u32 signal;

	spin_lock_bh(&gj->label_lock);
	signal = gj->ap_signal >> 8;
	spin_unlock_bh(&gj->label_lock);
	return signal;
}

static int track_rates(struct gj_dev *gj, u8 signal)
{
	struct ieee80211_sta *sta = access_point(gj);
	int ret;

	if (!sta || !signal)
		return 0;
	gj->signal_level = gj_ra_level(gj->signal_level, signal);
	ret = gj_track_set_rates(gj, sta, false);
	if (ret)
		return ret;
	return gj_link_set_signal(gj, signal,
				  ((struct gj_sta *)sta->drv_priv)->plan.stbc);
}

static int track_gain(struct gj_dev *gj, u8 signal)
{
	u8 old = gj->gain.history[0], gain;
	u32 alarms;
	int ret;

	ret = gj_phy_count_alarms(gj, &alarms);
	if (ret)
		return ret;
	gj->stats.false_alarms = alarms;

	gain = gj_gain_next(&gj->gain, signal, alarms);
	return gain == old ? 0 : gj_phy_set_gain(gj, gain);
}

/* Every other time the thermometer is started, and then it is read. */
static int track_heat(struct gj_dev *gj)
{
	u8 reading;
	int ret;

	if (gj->heat.factory == GJ_HEAT_NOT_CALIBRATED)
		return 0;
	gj->heat_asked = !gj->heat_asked;
	if (gj->heat_asked)
		return gj_phy_ask_heat(gj);

	ret = gj_phy_read_heat(gj, &reading);
	if (ret)
		return ret;
	gj->stats.thermometer = reading;
	gj_heat_add(&gj->heat, reading);
	return gj_phy_correct_power(gj);
}

/*
 * Calibration takes a moment in which nothing is received. A connection is
 * calibrated before it starts. In monitor mode it waits until the radio has
 * been on the same channel for a while, so scanning is never disturbed.
 */
static bool wants_calibration(struct gj_dev *gj)
{
	bool stayed = gj_chan_equal(&gj->stayed_on, &gj->chan);

	gj->stayed_on = gj->chan;
	if (gj->vif && !access_point(gj))
		return false;
	return stayed && (!gj_phy_is_calibrated(gj) ||
			  gj_heat_has_drifted(&gj->heat));
}

static int track(struct gj_dev *gj)
{
	u8 signal = read_signal(gj);
	int ret;

	gj->stats.signal = signal;
	ret = track_gain(gj, signal);
	if (ret)
		return ret;
	ret = track_rates(gj, signal);
	if (ret)
		return ret;
	ret = track_heat(gj);
	if (ret)
		return ret;
	return wants_calibration(gj) ? gj_phy_calibrate(gj) : 0;
}

static void track_work(struct wiphy *wiphy, struct wiphy_work *work)
{
	struct gj_dev *gj = container_of(work, struct gj_dev, track.work);
	struct ieee80211_sta *sta;
	int ret = 0;

	mutex_lock(&gj->lock);
	if (!gj->running)
		goto out;
	/* While scanning, the radio is on other channels most of the time. */
	sta = access_point(gj);
	if (gj->scanning)
		ret = 0;
	else if (xchg(&gj->rates_changed, false) && sta)
		ret = gj_track_set_rates(gj, sta, false);
	else
		ret = track(gj);
	/* An unplugged or stuck adapter is noticed elsewhere. */
	if (ret)
		dev_dbg(gj->dev, "adjusting the radio failed: %d\n", ret);
	wiphy_delayed_work_queue(wiphy, &gj->track, msecs_to_jiffies(TRACK_MS));
out:
	mutex_unlock(&gj->lock);
}

void gj_track_init(struct gj_dev *gj)
{
	wiphy_delayed_work_init(&gj->track, track_work);
}

int gj_track_start(struct gj_dev *gj)
{
	u32 alarms;

	gj->heat_asked = false;
	gj->scanning = false;
	gj->signal_level = 0;
	memset(&gj->stayed_on, 0, sizeof(gj->stayed_on));
	wiphy_delayed_work_queue(gj->hw->wiphy, &gj->track,
				 msecs_to_jiffies(TRACK_MS));
	/* Start counting. */
	return gj_phy_count_alarms(gj, &alarms);
}

void gj_track_stop(struct gj_dev *gj)
{
	wiphy_delayed_work_cancel(gj->hw->wiphy, &gj->track);
}

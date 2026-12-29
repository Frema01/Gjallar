/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJALLAR_H
#define GJALLAR_H

#include <linux/bitmap.h>
#include <linux/firmware.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/usb.h>
#include <linux/workqueue.h>
#include <net/mac80211.h>

#include "gj_chan.h"
#include "gj_efuse.h"
#include "gj_gain.h"
#include "gj_heat.h"
#include "gj_power.h"
#include "gj_ra.h"
#include "gj_rx.h"
#include "gj_tables.h"
#include "gj_tx.h"

#define GJ_MAX_BULK_OUT		4
#define GJ_RX_URBS		8
#define GJ_RX_BUF_SIZE		32768
#define GJ_TX_SLOTS		64	/* frames in flight */
#define GJ_TX_BATCHES		16
#define GJ_TX_BATCH_FRAMES	3	/* the most the chip accepts */
#define GJ_SHADOW_WORDS		(0x2000 / 4)
#define GJ_KEY_PLACES		32
#define GJ_STATION_AP		0	/* what the firmware calls the peer */

struct gj_dev;

struct gj_rx_urb {
	struct gj_dev *gj;
	struct urb *urb;
	u8 *buf;
	struct list_head list;	/* on rx_done or rx_idle */
};

/* One frame on its way out. The slot number identifies it in reports. */
struct gj_tx_slot {
	struct gj_dev *gj;
	struct urb *urb;
	struct sk_buff *skb;	/* NULL if the slot is free */
	unsigned long started;	/* jiffies */
	bool wants_report;
	bool in_batch;		/* the transfer belongs to a batch */
	bool usb_done;
	bool usb_failed;
	bool reported;
	bool acked;
	u8 attempts;
};

enum gj_batch_state {
	GJ_BATCH_FREE,
	GJ_BATCH_FILLING,
	GJ_BATCH_SENT,		/* it is with USB */
	GJ_BATCH_DONE,
};

/* A few frames with ordinary data that share one USB transfer. */
struct gj_tx_batch {
	struct gj_dev *gj;
	struct urb *urb;
	u8 *buf;		/* descriptors and copies of the frames */
	u32 len;
	u8 count;
	u8 out;			/* index in pipe_out */
	enum gj_batch_state state;
	bool failed;
	unsigned long started;	/* jiffies */
	struct sk_buff_head frames;	/* those without a report */
	struct gj_tx_slot *slots[GJ_TX_BATCH_FRAMES];	/* the others */
	u8 slot_count;
};

/* What the driver keeps for each station, in sta->drv_priv. */
struct gj_sta {
	struct gj_rate_plan plan;	/* protected by tx_lock */
	u8 aggregate;		/* as in struct gj_tx_data */
	u8 density;
	unsigned long next_offer[8];	/* when to suggest aggregation */
};

/* For debugfs. Written without locks, so they are approximate. */
struct gj_stats {
	u32 rx_frames;
	u32 rx_fcs_errors;
	u32 rx_unknown_channel;	/* dropped, the channel was uncertain */
	u32 rx_corrupt;		/* damaged between the radio and here */
	u32 rx_usb_errors;
	u32 rx_jams;		/* in the chip, see check_reception() */
	u32 tx_frames;
	u32 tx_refused;		/* the frame could not be described */
	u32 tx_usb_errors;
	u32 tx_reports_lost;
	u32 usb_resets;		/* of endpoints that had stopped */
	u32 channel_switches;
	u32 channel_switch_us;	/* duration of the last one */
	u32 channel_switch_max_us;
	u32 restarts;
	u32 calibrations;
	u32 calibration_us;	/* duration of the last one */
	u32 calibrations_failed;
	/* The latest values, not counters */
	u32 gain;
	u32 false_alarms;
	u32 thermometer;
	u32 signal;		/* of the access point, dBm + 100 */
};

struct gj_dev {
	struct ieee80211_hw *hw;
	struct usb_device *udev;
	struct device *dev;
	unsigned int pipe_in;
	unsigned int pipe_out[GJ_MAX_BULK_OUT];	/* highest priority first */
	u8 bulk_out_count;

	struct mutex io_lock;	/* protects io_buf */
	__le32 *io_buf;		/* DMA-able, for one register */

	/* Set once in probe. */
	u8 cut;			/* chip revision, 0 is A */
	u8 rf_paths;
	u8 streams;
	struct gj_efuse efuse;
	const struct gj_rfe_tables *rfe;
	const struct gj_front_end *front_end;
	const struct firmware *fw;
	struct gj_power power;
	struct ieee80211_supported_band bands[2];
	bool registered;

	/* lock protects the state of the radio, down to the next comment. */
	struct mutex lock;
	bool running;
	struct gj_chan chan;
	enum gj_region region;
	s8 power_cap;		/* in units of 0.5 dBm */
	struct cfg80211_chan_def tuned;	/* the channel of the radio */
	struct wiphy_work unused_channel;	/* see change_channel() */
	unsigned int monitors;	/* open monitor interfaces */
	unsigned int filter;	/* what mac80211 wants to receive, FIF_* */
	u16 h2c_seq;
	u32 table_840, table_8c8;	/* before the first channel */
	/* What the baseband and radio registers contain, to avoid reading. */
	u32 shadow[GJ_SHADOW_WORDS];
	DECLARE_BITMAP(shadow_valid, GJ_SHADOW_WORDS);
	u32 rf_shadow[2][256];
	DECLARE_BITMAP(rf_shadow_valid, 2 * 256);

	/* Adjustment of the radio while it runs, see gj_track.c */
	struct wiphy_delayed_work track;
	struct gj_gain gain;
	struct gj_heat heat;
	bool heat_asked;	/* the thermometer has been started */
	unsigned int scale_normal;	/* see gj_heat_divide() */
	u8 power_room[2];	/* steps up to the maximum, per antenna */
	struct gj_chan calibrated;	/* channel of the last calibration */
	struct gj_chan stayed_on;	/* channel at the last adjustment */
	bool scanning;

	/* The connection to an access point */
	struct ieee80211_vif *vif;	/* the station interface, or NULL */
	struct ieee80211_tx_queue_params queues[IEEE80211_NUM_ACS];
	DECLARE_BITMAP(keys, GJ_KEY_PLACES);
	u8 mailbox;		/* the next one to use */
	unsigned int signal_level;	/* see gj_ra_level() */
	bool rates_changed;	/* set without the lock */
	struct ieee80211_sta __rcu *ap;	/* while associated */

	/* Which channel received frames belong to, and who sent them. */
	spinlock_t label_lock;
	struct gj_chan_label label;
	ktime_t label_until;	/* when only the new channel remains */
	u8 ap_addr[ETH_ALEN];
	u32 ap_signal;		/* average, 8 bits of fraction, 0 if none */

	/* Reception */
	struct gj_rx_urb rx_urbs[GJ_RX_URBS];
	struct usb_anchor rx_anchor;
	spinlock_t rx_lock;	/* protects the lists and rx_on */
	struct list_head rx_done;
	struct list_head rx_idle;	/* failed, to be tried again */
	bool rx_on;
	bool rx_stopped;	/* the endpoint must be reset */
	unsigned int rx_resets;	/* since the last transfer that worked */
	unsigned int rx_transfers;	/* that have ended */
	/* Only for the watchdog, to notice a reception that is jammed */
	unsigned int rx_transfers_seen;
	unsigned int rx_jams;	/* since the last transfer */
	u32 rx_waiting;		/* frames in the chip the last time */
	unsigned long rx_last;	/* when there was a new transfer */
	unsigned long next_check;	/* of everything else */
	struct gj_rx_clock rx_clock;

	/* Transmission */
	struct gj_tx_slot tx_slots[GJ_TX_SLOTS];
	struct gj_tx_batch tx_batches[GJ_TX_BATCHES];
	struct usb_anchor tx_anchor[GJ_MAX_BULK_OUT];
	spinlock_t inject_lock;	/* keeps the order in gj_data_inject() */
	spinlock_t tx_lock;	/* protects the slots and what follows */
	struct sk_buff_head tx_wait;
	unsigned int tx_next;
	unsigned int tx_in_flight;
	unsigned int tx_on_usb;
	bool tx_on;
	bool tx_held;		/* a channel switch is in progress */
	unsigned long tx_stopped;	/* endpoints that must be reset */
	unsigned int tx_resets[GJ_MAX_BULK_OUT];	/* as rx_resets */
	bool tx_reports_seen;	/* the chip does send reports */
	bool tx_reports_off;	/* it does not, so stop waiting for them */
	bool restarting;	/* mac80211 has been asked to start again */
	unsigned int tx_before_hold;	/* that may still go, on the old one */
	unsigned long tx_used;	/* endpoints used since the last hold */
	unsigned long tx_sample;	/* when to ask for the next report */
	struct gj_tx_rate_event ap_rate;	/* towards the access point */
	bool ap_rate_known;
	wait_queue_head_t tx_idle;

	struct work_struct bh_work;	/* frames in both directions */
	struct delayed_work watchdog;

	struct gj_stats stats;
};

/* gj_usb.c: every register access can fail, for example on unplug. */
int gj_read8(struct gj_dev *gj, u16 addr, u8 *val);
int gj_read16(struct gj_dev *gj, u16 addr, u16 *val);
int gj_read32(struct gj_dev *gj, u16 addr, u32 *val);
int gj_write8(struct gj_dev *gj, u16 addr, u8 val);
int gj_write16(struct gj_dev *gj, u16 addr, u16 val);
int gj_write32(struct gj_dev *gj, u16 addr, u32 val);
int gj_update8(struct gj_dev *gj, u16 addr, u8 mask, u8 val);
int gj_update32(struct gj_dev *gj, u16 addr, u32 mask, u32 val);

/* Read until the bits in mask equal want. Returns -ETIMEDOUT if they do not. */
int gj_poll8(struct gj_dev *gj, u16 addr, u8 mask, u8 want,
	     unsigned int timeout_ms);
int gj_poll32(struct gj_dev *gj, u16 addr, u32 mask, u32 want,
	      unsigned int timeout_ms);
/* Send buf, which must be DMA-able, to the high priority queue. */
int gj_bulk_send(struct gj_dev *gj, void *buf, u32 len);
/* Whether a transfer that ended like this has stopped its endpoint. */
bool gj_usb_stops_endpoint(int status);

/* A list of register changes. Bits outside mask keep their value. */
struct gj_reg_step {
	u16 addr;
	u8 size;
	u32 mask;
	u32 val;
};

#define GJ_W8(addr, val)	{ (addr), 1, 0xff, (val) }
#define GJ_W16(addr, val)	{ (addr), 2, 0xffff, (val) }
#define GJ_W32(addr, val)	{ (addr), 4, 0xffffffff, (val) }
#define GJ_MOD8(addr, mask, val)	{ (addr), 1, (mask), (val) }
#define GJ_MOD16(addr, mask, val)	{ (addr), 2, (mask), (val) }
#define GJ_MOD32(addr, mask, val)	{ (addr), 4, (mask), (val) }

int gj_run_steps(struct gj_dev *gj, const struct gj_reg_step *steps,
		 size_t count);

/* gj_fwload.c */
#define GJ_FW_NAME	"rtw88/rtw8822b_fw.bin"

int gj_fw_load(struct gj_dev *gj);
int gj_coex_write(struct gj_dev *gj, u8 index, u32 val);

/* gj_chip.c */
int gj_chip_identify(struct gj_dev *gj);
/* Ask the adapter to come back as a USB 3 device. Returns 1 if it will. */
int gj_chip_switch_usb(struct gj_dev *gj);
int gj_chip_start(struct gj_dev *gj);
int gj_chip_stop(struct gj_dev *gj);
int gj_chip_is_alive(struct gj_dev *gj, bool *alive);

/* gj_mac.c */
int gj_mac_start(struct gj_dev *gj);
int gj_mac_send_info(struct gj_dev *gj);
int gj_mac_set_filter(struct gj_dev *gj, unsigned int flags);
/* Wait until the chip has sent all frames from these endpoints. */
int gj_mac_wait_sent(struct gj_dev *gj, unsigned long outs);
int gj_mac_ask_calibration(struct gj_dev *gj);
/* How many received frames wait in the chip, if it is not moving them now. */
int gj_mac_rx_waiting(struct gj_dev *gj, u32 *frames);
/* Start the part that moves them to USB again. The frames are kept. */
int gj_mac_free_reception(struct gj_dev *gj);

/* gj_phy.c */
const struct gj_front_end *gj_phy_front_end(u8 rfe_type);
int gj_phy_start(struct gj_dev *gj);
int gj_phy_set_channel(struct gj_dev *gj, const struct gj_chan *chan);
/* Apply gj->region and gj->power_cap to the current channel. */
int gj_phy_set_power(struct gj_dev *gj);
int gj_phy_set_gain(struct gj_dev *gj, u8 gain);
/* False alarms since the last call */
int gj_phy_count_alarms(struct gj_dev *gj, u32 *alarms);
/* Start the thermometer. The result can be read a little later. */
int gj_phy_ask_heat(struct gj_dev *gj);
int gj_phy_read_heat(struct gj_dev *gj, u8 *reading);
/* Adjust the power for the temperature in gj->heat. */
int gj_phy_correct_power(struct gj_dev *gj);
/* The firmware measures and corrects errors of the radio on this channel. */
int gj_phy_calibrate(struct gj_dev *gj);
bool gj_phy_is_calibrated(const struct gj_dev *gj);

/* gj_link.c */
int gj_link_open(struct gj_dev *gj, const u8 *addr);
int gj_link_set_address(struct gj_dev *gj, const u8 *addr);
int gj_link_set_bssid(struct gj_dev *gj, const u8 *bssid);
int gj_link_set_associated(struct gj_dev *gj, bool associated, u16 id);
int gj_link_set_station(struct gj_dev *gj, bool connected);
int gj_link_set_rates(struct gj_dev *gj, const struct gj_rate_plan *plan,
		      bool first);
int gj_link_set_signal(struct gj_dev *gj, u8 signal, bool stbc);
int gj_link_set_queue(struct gj_dev *gj, unsigned int ac,
		      const struct ieee80211_tx_queue_params *params,
		      bool short_slot);
int gj_link_set_slot(struct gj_dev *gj, bool short_slot);
int gj_link_add_key(struct gj_dev *gj, const u8 *addr,
		    struct ieee80211_key_conf *key);
int gj_link_remove_key(struct gj_dev *gj, unsigned int place);

/* gj_track.c: called with gj->lock held */
void gj_track_init(struct gj_dev *gj);
int gj_track_start(struct gj_dev *gj);
void gj_track_stop(struct gj_dev *gj);
/* Choose rates for the access point. first is for a new connection. */
int gj_track_set_rates(struct gj_dev *gj, struct ieee80211_sta *sta,
		       bool first);

/* gj_data.c */
int gj_data_init(struct gj_dev *gj);
void gj_data_free(struct gj_dev *gj);
int gj_data_start(struct gj_dev *gj);
void gj_data_stop(struct gj_dev *gj);
/* Frames that are injected, or that manage the connection */
void gj_data_send(struct gj_dev *gj, struct sk_buff *skb);
/* The queue of a monitor interface has frames. */
void gj_data_inject(struct gj_dev *gj, struct ieee80211_txq *txq);
/* There is ordinary data to fetch from mac80211. */
void gj_data_wake(struct gj_dev *gj);
/* The rate the firmware uses towards the access point */
void gj_data_rate_info(struct gj_dev *gj, struct rate_info *info);
void gj_data_forget_rate(struct gj_dev *gj);
/*
 * Send the frames that were queued before this call and hold back all others.
 * Frames that can not be sent within a short time are dropped.
 */
int gj_data_hold(struct gj_dev *gj);
/* The same, but let the queued frames wait too. None are dropped. */
int gj_data_pause(struct gj_dev *gj);
void gj_data_release(struct gj_dev *gj);

/* gj_wifi.c */
struct gj_dev *gj_wifi_alloc(struct device *dev);
int gj_wifi_register(struct gj_dev *gj);
void gj_wifi_unregister(struct gj_dev *gj);
void gj_wifi_free(struct gj_dev *gj);

#endif /* GJALLAR_H */

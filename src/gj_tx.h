/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
#ifndef GJ_TX_H
#define GJ_TX_H

#include "gj_portable.h"
#include "gj_rate.h"

#define GJ_TX_DESC_SIZE		48
#define GJ_TX_MAX_RETRIES	63

/* Queue numbers of the chip. 0-7 are the data priorities (TID). */
#define GJ_TX_QUEUE_BEACON	16	/* also used to store reserved pages */
#define GJ_TX_QUEUE_MGMT	18
#define GJ_TX_QUEUE_COMMAND	19	/* commands to the firmware */

/*
 * A frame that is to be sent exactly as written: with this rate, and with the
 * sequence number and duration that are already in the frame. All such frames
 * use the same queue, so they are sent in the order they are given.
 */
struct gj_tx_frame {
	const u8 *data;		/* 802.11 frame without FCS */
	u32 len;
	struct gj_rate rate;
	enum gj_bandwidth bw;
	bool short_gi;
	bool ldpc;
	bool stbc;
	u8 retries;		/* extra attempts if no ACK is received */
	bool set_duration;	/* the chip replaces the duration */
	bool report;		/* ask for a report when sending is done */
};

/* Fill in the descriptor that goes in front of the frame. */
int gj_tx_describe_exact(u8 desc[GJ_TX_DESC_SIZE],
			 const struct gj_tx_frame *frame);

enum gj_tx_cipher {
	GJ_TX_PLAIN = 0,	/* or already encrypted */
	GJ_TX_CCMP = 3,
};

/*
 * A frame with ordinary data. The firmware chooses the rate, and the chip may
 * send several frames together and encrypts them with a key it already has.
 */
struct gj_tx_data {
	const u8 *header;	/* first 24 bytes of the 802.11 frame */
	u32 len;		/* of the frame without FCS */
	u8 tid;			/* 0-7, decides the queue */
	u8 station;		/* the firmware's number for the receiver */
	u8 rate_table;		/* see gj_ra.h */
	struct gj_rate rate;	/* the first to try */
	enum gj_bandwidth bw;
	bool fixed_rate;	/* use only that rate */
	bool ldpc;
	bool stbc;
	bool rts;		/* reserve the channel first */
	enum gj_tx_cipher cipher;
	u8 aggregate;		/* 0, or half of how many may go together */
	u8 density;		/* spacing between them, as in 802.11n */
	bool report;
};

int gj_tx_describe_data(u8 desc[GJ_TX_DESC_SIZE],
			const struct gj_tx_data *data);

/* Say how many frames follow each other in one USB transfer. */
void gj_tx_set_count(u8 desc[GJ_TX_DESC_SIZE], u8 count);

/* Set the number that comes back in the report about this frame. */
void gj_tx_set_report_id(u8 desc[GJ_TX_DESC_SIZE], u16 report_id);

/* Descriptor for data that is stored in the chip and not transmitted. */
void gj_tx_describe_page(u8 desc[GJ_TX_DESC_SIZE], u16 len);

/* Descriptor for a command to the firmware. */
void gj_tx_describe_command(u8 desc[GJ_TX_DESC_SIZE], u16 len);

/* What became of a frame that was sent with report set. */
struct gj_tx_report {
	u16 report_id;		/* only bits 2-7 are returned by the chip */
	bool acked;
	u8 retries;
};

/* Returns -ENOENT if the event from the firmware is about something else. */
int gj_tx_parse_report(const u8 *event, u32 len, struct gj_tx_report *report);

/* The rate that the firmware has chosen for a station. */
struct gj_tx_rate_event {
	u8 station;
	struct gj_rate rate;
	enum gj_bandwidth bw;
	bool short_gi;
};

/* Returns -ENOENT if the event is about something else. */
int gj_tx_parse_rate(const u8 *event, u32 len, struct gj_tx_rate_event *rate);

#endif /* GJ_TX_H */

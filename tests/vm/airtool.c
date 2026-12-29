// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * Capture and inject frames through a monitor interface, for the VM tests.
 *
 * usage: airtool capture <interface> <milliseconds>
 *	  airtool count <interface> <milliseconds>
 *	  airtool inject <interface> <count> <rate> [retries]
 *	  airtool echo <interface> <count>
 *	  airtool sent <trace file> <first line>
 *	  airtool ping <address> <type of service> <count>
 *	  airtool load <address> <ms> send|echo
 *	  airtool listen <interface> <ms> <network>
 *	  airtool labels <interface> <ms>
 *	  airtool ask <interface> <network> <rate> <count>
 *
 * capture reads the beacons of the simulated adapter. They say which channel
 * they were sent on, which must match the channel in the radiotap header.
 * It can be stopped before the time is over with SIGTERM.
 * count tells how many beacons and data frames come from a real network.
 * inject sends frames where the rate is a number of 500 kbit/s, "htN",
 * "vhtN" (80 MHz), "vntN" (20 MHz) or "none".
 * echo sends frames and reads back whether each got an ACK.
 * sent describes the frames that reached the simulated adapter, from a line in
 * its trace and on, and checks that they are unchanged and in order.
 * ping can send with a priority, which the ping in busybox can not. It sends
 * 20 each second and tells how many answers came.
 * load sends as much as it can: packets that nobody answers, or pings.
 */
#include <arpa/inet.h>
#include <endian.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define FLAG_FCS_ERROR	0x40
#define TX_FAIL		0x0001
#define TX_NOACK	0x0008
#define TX_NOSEQ	0x0010

struct radiotap {
	uint32_t present;
	uint8_t flags;
	uint16_t freq;
	uint16_t tx_flags;
	uint8_t retries;
	int8_t signal;
	uint8_t rate;
	uint8_t mcs, vht;
	uint64_t tsft;
};

/* Size and alignment of the fields we may meet, by number. */
static const uint8_t field[][2] = {
	{ 8, 8 }, { 1, 1 }, { 1, 1 }, { 4, 2 }, { 2, 2 }, { 1, 1 }, { 1, 1 },
	{ 2, 2 }, { 2, 2 }, { 2, 2 }, { 1, 1 }, { 1, 1 }, { 1, 1 }, { 1, 1 },
	{ 2, 2 }, { 2, 2 }, { 1, 1 }, { 1, 1 }, { 8, 4 }, { 3, 1 }, { 8, 4 },
	{ 12, 2 }, { 12, 8 },
};

static int64_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000ll + t.tv_nsec / 1000000;
}

/* Returns the length of the header, or -1. */
static int parse(const uint8_t *p, int len, struct radiotap *r)
{
	int hdr, pos = 8;
	uint32_t more;
	unsigned int i;

	memset(r, 0, sizeof(*r));
	if (len < 8)
		return -1;
	hdr = p[2] | p[3] << 8;
	if (hdr > len)
		return -1;
	memcpy(&r->present, p + 4, 4);
	r->present = le32toh(r->present);
	/* Skip the words that describe the single antennas. */
	for (more = r->present; more & 1u << 31; pos += 4) {
		memcpy(&more, p + pos, 4);
		more = le32toh(more);
	}
	for (i = 0; i < sizeof(field) / sizeof(field[0]); i++) {
		if (!(r->present & 1u << i))
			continue;
		pos = (pos + field[i][1] - 1) & ~(field[i][1] - 1);
		if (pos + field[i][0] > hdr)
			return -1;
		switch (i) {
		case 0:
			memcpy(&r->tsft, p + pos, 8);
			r->tsft = le64toh(r->tsft);
			break;
		case 1:
			r->flags = p[pos];
			break;
		case 2:
			r->rate = p[pos];
			break;
		case 3:
			r->freq = p[pos] | p[pos + 1] << 8;
			break;
		case 5:
			r->signal = p[pos];
			break;
		case 15:
			r->tx_flags = p[pos] | p[pos + 1] << 8;
			break;
		case 17:
			r->retries = p[pos];
			break;
		case 19:
			r->mcs = p[pos + 2];
			break;
		case 21:
			r->vht = p[pos + 4];
			break;
		}
		pos += field[i][0];
	}
	return hdr;
}

static int channel_of(int freq)
{
	if (freq == 2484)
		return 14;
	return freq < 5000 ? (freq - 2407) / 5 : (freq - 5000) / 5;
}

static int open_interface(const char *name)
{
	struct sockaddr_ll addr = {
		.sll_family = AF_PACKET,
		.sll_protocol = htons(ETH_P_ALL),
		.sll_ifindex = if_nametoindex(name),
	};
	/* Hear nothing before bind(), which would lose a frame on the way. */
	int fd = socket(AF_PACKET, SOCK_RAW, 0), size = 4 << 20;

	if (fd < 0 || !addr.sll_ifindex ||
	    bind(fd, (struct sockaddr *)&addr, sizeof(addr))) {
		perror(name);
		exit(1);
	}
	setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &size, sizeof(size));
	return fd;
}

static volatile sig_atomic_t stopped;

static void stop(int number)
{
	(void)number;
	stopped = 1;
}

/* The FCS comes right after the number, and may look like more digits. */
static int three_digits(const uint8_t *p)
{
	char text[4] = { p[0], p[1], p[2], 0 };

	return atoi(text);
}

static int capture(int fd, int ms)
{
	int right = 0, wrong = 0, control = 0, damaged = 0, bad = 0, gaps = 0;
	int ht = 0, vht = 0, legacy = 0, back = 0, last_seq = -1;
	int64_t end = now_ms() + ms, left;
	struct tpacket_stats stats = { 0 };
	socklen_t size = sizeof(stats);
	uint64_t last_time = 0;

	signal(SIGTERM, stop);
	while (!stopped && (left = end - now_ms()) > 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		uint8_t buf[4096];
		struct radiotap r;
		int len, hdr, seq, sent, reported;

		if (poll(&pfd, 1, left) <= 0)
			break;
		len = recv(fd, buf, sizeof(buf), 0);
		hdr = len < 0 ? -1 : parse(buf, len, &r);
		if (hdr < 0 || len - hdr < 10) {
			bad++;
			continue;
		}
		if (r.tx_flags || r.present & 1 << 15)
			continue;	/* our own frame */
		if (r.flags & FLAG_FCS_ERROR) {
			damaged++;
			continue;
		}
		if (buf[hdr] == 0xc4) {
			control++;
			continue;
		}
		if (buf[hdr] != 0x80 || len - hdr < 43 ||
		    memcmp(buf + hdr + 38, "ch", 2)) {
			bad++;
			continue;
		}
		sent = three_digits(buf + hdr + 40);
		reported = channel_of(r.freq);
		/* The beacon has the center of a 20, 40 or 80 MHz channel. */
		if (abs(sent - reported) <= (sent > 14 ? 6 : 2) &&
		    (sent > 14) == (reported > 14)) {
			right++;
		} else {
			if (!wrong++)
				printf("sent on %d, reported on %d\n", sent,
				       reported);
		}
		seq = (buf[hdr + 22] | buf[hdr + 23] << 8) >> 4;
		if (last_seq >= 0 && seq != ((last_seq + 1) & 4095) &&
		    gaps++ < 3)
			printf("beacon %d came after %d, %d ms before the end\n",
			       seq, last_seq, (int)left);
		last_seq = seq;
		if (r.tsft < last_time)
			back++;
		last_time = r.tsft;
		if (r.present & 1 << 19)
			ht++;
		else if (r.present & 1 << 21)
			vht++;
		else
			legacy++;
	}
	/* Frames that this program was too slow to read. */
	if (!getsockopt(fd, SOL_PACKET, PACKET_STATISTICS, &stats, &size) &&
	    stats.tp_drops)
		printf("not read in time: %u\n", stats.tp_drops);
	printf("right=%d wrong=%d bad=%d damaged=%d control=%d gaps=%d back=%d legacy=%d ht=%d vht=%d\n",
	       right, wrong, bad, damaged, control, gaps, back, legacy, ht, vht);
	return wrong || bad;
}

static int count(int fd, int ms)
{
	int64_t end = now_ms() + ms, left;
	int beacons = 0, data = 0, bad = 0;

	while ((left = end - now_ms()) > 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		uint8_t buf[4096];
		struct radiotap r;
		int len, hdr;

		if (poll(&pfd, 1, left) <= 0)
			break;
		len = recv(fd, buf, sizeof(buf), 0);
		hdr = len < 0 ? -1 : parse(buf, len, &r);
		if (hdr < 0 || len - hdr < 10)
			bad++;
		else if (r.present & 1 << 15)
			continue;	/* our own frame */
		else if (buf[hdr] == 0x80)
			beacons++;
		else if ((buf[hdr] & 0x0c) == 0x08)
			data++;
	}
	printf("beacons=%d data=%d bad=%d\n", beacons, data, bad);
	return bad;
}

/* A data frame from us to one station, or to all. */
static int make_frame(uint8_t *p, int seq, bool group)
{
	static const uint8_t head[24] = {
		0x08, 0x02, 0x34, 0x12, 0x02, 0, 0, 0, 0, 0,
		0x02, 0, 0, 0, 0, 0x99, 0x02, 0, 0, 0, 0, 0x99, 0, 0,
	};

	memcpy(p, head, sizeof(head));
	if (group)
		memset(p + 4, 0xff, 6);
	p[9] = group ? 0xff : seq;		/* odd ones answer */
	p[22] = seq << 4;
	p[23] = seq >> 4;
	memset(p + 24, seq, 40);
	return 64;
}

/* Returns the number of the element in a beacon, or 0. */
static int element(const uint8_t *buf, int hdr, int len, int id)
{
	int at;

	for (at = hdr + 36; at + 2 <= len && at + 2 + buf[at + 1] <= len;
	     at += 2 + buf[at + 1])
		if (buf[at] == id)
			return at;
	return 0;
}

static bool is_network(const uint8_t *buf, int hdr, int len, const char *ssid)
{
	int at = element(buf, hdr, len, 0);

	return at && ssid[0] && buf[at + 1] == strlen(ssid) &&
	       !memcmp(buf + at + 2, ssid, strlen(ssid));
}

/* Real networks. Tells nothing about them, except about the one asked for. */
static int listen_only(int fd, int ms, const char *ssid)
{
	int frames = 0, damaged = 0, beacons = 0, right = 0, far = 0, own = 0;
	int64_t end = now_ms() + ms, left;
	int own_channel = 0, sum = 0, best = -128, unknown = 0;

	while ((left = end - now_ms()) > 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int len, hdr, at, channel = 0;
		uint8_t buf[4096];
		struct radiotap r;

		if (poll(&pfd, 1, left) <= 0)
			break;
		len = recv(fd, buf, sizeof(buf), 0);
		hdr = len < 0 ? -1 : parse(buf, len, &r);
		if (hdr < 0 || len - hdr < 10)
			continue;
		if (r.flags & FLAG_FCS_ERROR) {
			damaged++;
			continue;
		}
		frames++;
		if (!(r.present & 1 << 5))
			unknown++;
		else if (r.signal > best)
			best = r.signal;
		if (r.present & 1 << 5 && r.signal > -20)
			printf("(loud: type %02x, %d bytes, rate %d, mcs %d, %d dBm) ",
			       buf[hdr], len - hdr, r.rate, r.mcs, r.signal);
		if (buf[hdr] != 0x80)
			continue;
		beacons++;
		/* The channel of the sender, on 2.4 and on 5 GHz */
		at = element(buf, hdr, len, 3) ?: element(buf, hdr, len, 61);
		if (at && buf[at + 1])
			channel = buf[at + 2];
		if (channel == channel_of(r.freq))
			right++;
		else if (channel)
			far++;
		if (is_network(buf, hdr, len, ssid)) {
			own++;
			sum += r.signal;
			own_channel = channel;
		}
	}
	printf("frames=%d damaged=%d beacons=%d same_channel=%d other_channel=%d no_signal=%d strongest=%d dBm",
	       frames, damaged, beacons, right, far, unknown, best);
	if (own)
		printf(", own network: %d beacons, channel %d, %d dBm", own,
		       own_channel, sum / own);
	printf("\n");
	return 0;
}

static int make_radiotap(uint8_t *p, const char *rate, int retries)
{
	uint32_t present = 0;
	int n = 8;

	memset(p, 0, 32);
	if (rate[0] >= '0' && rate[0] <= '9') {
		present |= 1 << 2;
		p[n++] = atoi(rate);
	}
	if (retries >= 0) {
		present |= 1 << 17;
		p[n++] = retries;
	}
	/* ht7 is MCS 7 with a short guard interval, and hl7 with a long one. */
	if (!strncmp(rate, "ht", 2) || !strncmp(rate, "hl", 2)) {
		present |= 1 << 19;
		p[n++] = 0x07;		/* width, MCS and guard interval */
		p[n++] = rate[1] == 't' ? 0x04 : 0;	/* 20 MHz */
		p[n++] = atoi(rate + 2);
	} else if (rate[0] == 'v') {
		n = (n + 1) & ~1;
		present |= 1 << 21;
		p[n] = 0x44;		/* width and guard interval */
		p[n + 2] = 0x04;	/* short guard interval */
		p[n + 3] = rate[1] == 'h' ? 4 : 0;
		p[n + 4] = atoi(rate + 3) << 4 | 2;	/* two streams */
		n += 12;
	}
	p[2] = n;
	present = htole32(present);
	memcpy(p + 4, &present, 4);
	return n;
}

static int send_frame(int fd, int seq, const char *rate, int retries,
		      bool group)
{
	uint8_t buf[256];
	int n = make_radiotap(buf, rate, retries);

	n += make_frame(buf + n, seq, group);
	return send(fd, buf, n, 0) == n ? 0 : -1;
}

static int inject(int fd, int count, const char *rate, int retries)
{
	int i, failed = 0;

	for (i = 0; i < count; i++)
		failed += !!send_frame(fd, i, rate, retries, false);
	printf("sent=%d failed=%d\n", count - failed, failed);
	return !!failed;
}

/* The kernel returns each frame with its fate. */
/*
 * Compare the channel in the radiotap header with the one that each beacon
 * tells, while the channel changes. On 2.4 GHz a beacon is also heard some
 * channels away, but never on another band.
 */
static int labels(int fd, int ms)
{
	int64_t end = now_ms() + ms, left;
	int right = 0, wrong = 0;

	while ((left = end - now_ms()) > 0) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		int len, hdr, at, told, label;
		uint8_t buf[4096];
		struct radiotap r;

		if (poll(&pfd, 1, left) <= 0)
			break;
		len = recv(fd, buf, sizeof(buf), 0);
		hdr = len < 0 ? -1 : parse(buf, len, &r);
		if (hdr < 0 || len - hdr < 38 || buf[hdr] != 0x80 ||
		    r.flags & FLAG_FCS_ERROR)
			continue;
		at = element(buf, hdr, len, 3) ?: element(buf, hdr, len, 61);
		if (!at || !buf[at + 1])
			continue;
		told = buf[at + 2];
		label = channel_of(r.freq);
		if (told == label ||
		    (told <= 14 && label <= 14 && abs(told - label) <= 4)) {
			right++;
		} else {
			wrong++;
			printf("sent on %d, label %d, %d dBm\n", told, label,
			       r.signal);
		}
	}
	printf("beacons: right=%d wrong=%d\n", right, wrong);
	return !!wrong;
}

/*
 * Ask an access point for its name and rates, as every telephone does when it
 * looks for networks. If it answers, the frames did reach the air. The rate of
 * its ACKs also tells about ours: 1 or 2 Mbit/s for 802.11b, and at most the
 * rate that was used for the others.
 */
static int ask(int fd, const char *ssid, const char *rate, int count)
{
	static const uint8_t me[6] = { 0x02, 0x11, 0x22, 0x33, 0x44, 0x66 };
	static const uint8_t rates[] = { 1, 8, 0x82, 0x84, 0x8b, 0x96,
					 0x0c, 0x12, 0x18, 0x24 };
	int reported = 0, acked = 0, retries = 0, answers = 0, heard = 0;
	int ack_rate[256] = { 0 }, i, n;
	int64_t end = now_ms() + 2000;
	uint8_t buf[4096], out[256], ap[6];
	struct radiotap r;
	bool found = false;

	for (i = -1; i < count; i++) {
		if (i >= 0) {
			n = make_radiotap(out, rate, 3);
			memset(out + n, 0, 24);
			out[n] = 0x40;
			memcpy(out + n + 4, ap, 6);
			memcpy(out + n + 10, me, 6);
			memcpy(out + n + 16, ap, 6);
			out[n + 22] = i << 4;
			out[n + 23] = i >> 4;
			n += 24;
			out[n++] = 0;
			out[n++] = strlen(ssid);
			memcpy(out + n, ssid, strlen(ssid));
			n += strlen(ssid);
			memcpy(out + n, rates, sizeof(rates));
			n += sizeof(rates);
			if (send(fd, out, n, 0) != n)
				perror("send");
			end = now_ms() + 40;
		}
		while (now_ms() < end && (i >= 0 || !found)) {
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			int len, hdr;

			if (poll(&pfd, 1, end - now_ms()) <= 0)
				break;
			len = recv(fd, buf, sizeof(buf), 0);
			hdr = len < 0 ? -1 : parse(buf, len, &r);
			if (hdr < 0 || len - hdr < 10)
				continue;
			if (i < 0) {
				if (buf[hdr] == 0x80 &&
				    is_network(buf, hdr, len, ssid)) {
					n = element(buf, hdr, len, 7);
					printf("country %.2s, ", n ?
					       (char *)buf + n + 2 : "--");
					memcpy(ap, buf + hdr + 16, 6);
					found = true;
				}
			} else if (r.present & 1 << 15) {
				if (memcmp(buf + hdr + 10, me, 6))
					continue;
				reported++;
				acked += !(r.tx_flags & TX_FAIL);
				retries += r.retries;
			} else if (!memcmp(buf + hdr + 4, me, 6)) {
				if (buf[hdr] == 0xd4) {
					heard++;
					ack_rate[r.rate]++;
				} else if (buf[hdr] == 0x50) {
					answers++;
				}
			}
		}
		if (!found) {
			printf("network not found\n");
			return 1;
		}
	}
	printf("asked for rate %s: sent=%d reported=%d acked=%d retries=%d answers=%d, heard %d ACKs",
	       rate, count, reported, acked, retries, answers, heard);
	for (i = 0; i < 256; i++)
		if (ack_rate[i])
			printf(" %dx%.1f", ack_rate[i], i / 2.0);
	printf("\n");
	return 0;
}

static int echo(int fd, int count)
{
	int acked = 0, lost = 0, wrong = 0, retries = 0, seen = 0, i;
	int64_t end;

	for (i = 0; i < count; i++)
		if (send_frame(fd, i, "12", 4, false))
			return 1;
	end = now_ms() + 3000;
	while (seen < count && now_ms() < end) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		uint8_t buf[4096];
		struct radiotap r;
		int len, hdr;

		if (poll(&pfd, 1, 100) <= 0)
			continue;
		len = recv(fd, buf, sizeof(buf), 0);
		hdr = len < 0 ? -1 : parse(buf, len, &r);
		if (hdr < 0 || !(r.present & 1 << 15) || len - hdr < 24 ||
		    buf[hdr + 15] != 0x99)
			continue;
		seen++;
		retries += r.retries;
		if (r.tx_flags & TX_FAIL)
			lost++;
		else
			acked++;
		wrong += (r.tx_flags & TX_FAIL ? 0 : 1) != (buf[hdr + 9] & 1);
	}
	printf("seen=%d acked=%d lost=%d wrong=%d retries=%d\n", seen, acked,
	       lost, wrong, retries);
	return seen != count || wrong;
}

static int sent(const char *path, long first)
{
	static char line[8192];
	char last[128] = "", now[128];
	int count = 0, total = 0, order = 0, changed = 0, offset;
	uint8_t p[512], want[256];
	unsigned int byte;
	int channel, n, seq;
	long nr = 0;
	FILE *f = fopen(path, "r");

	if (!f)
		return 1;
	while (fgets(line, sizeof(line), f)) {
		if (++nr < first ||
		    sscanf(line, "T %*d %d %n", &channel, &offset) != 1)
			continue;
		for (n = 0; n < (int)sizeof(p) &&
		     sscanf(line + offset + n * 2, "%2x", &byte) == 1; n++)
			p[n] = byte;
		if (n < 48 + 24)
			return 1;
		seq = p[48 + 22] >> 4 | p[48 + 23] << 4;
		if (seq != total % 4096)
			order++;
		n -= make_frame(want, total, p[48 + 4] == 0xff);
		if (n != 48 || memcmp(p + 48, want, 64))
			changed++;
		total++;
		snprintf(now, sizeof(now),
			 "ch%d rate=%02x bw=%d sgi=%d retries=%d report=%d",
			 channel, p[16] & 0x7f, p[20] >> 5 & 3, p[20] >> 4 & 1,
			 p[18] >> 2, p[10] >> 3 & 1);
		if (count && strcmp(now, last)) {
			printf("%d x %s\n", count, last);
			count = 0;
		}
		strcpy(last, now);
		count++;
	}
	fclose(f);
	printf("%d x %s\ntotal=%d misplaced=%d changed=%d\n", count, last,
	       total, order, changed);
	return order || changed;
}

static int ping(const char *address, int tos, int count)
{
	struct sockaddr_in to = { .sin_family = AF_INET };
	struct icmphdr echo = { .type = ICMP_ECHO };
	int fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP), i, answers = 0;
	struct timespec pause = { .tv_nsec = 50000000 };
	uint8_t buf[256];

	if (fd < 0 || inet_pton(AF_INET, address, &to.sin_addr) != 1 ||
	    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos)))
		return 2;
	echo.un.echo.id = htons(getpid() & 0xffff);
	for (i = 0; i < count + 20; i++) {
		if (i < count) {
			uint32_t sum;

			echo.un.echo.sequence = htons(i);
			echo.checksum = 0;
			sum = ntohs(echo.un.echo.id) + i + (ICMP_ECHO << 8);
			sum = (sum & 0xffff) + (sum >> 16);
			echo.checksum = htons(~(sum + (sum >> 16)));
			sendto(fd, &echo, sizeof(echo), 0,
			       (struct sockaddr *)&to, sizeof(to));
		}
		nanosleep(&pause, NULL);
		for (;;) {
			ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
			size_t skip = (buf[0] & 15) * 4;
			struct icmphdr got;

			if (n < 0)
				break;
			if (n < (ssize_t)(skip + sizeof(got)))
				continue;
			memcpy(&got, buf + skip, sizeof(got));
			answers += got.type == ICMP_ECHOREPLY &&
				   got.un.echo.id == echo.un.echo.id;
		}
		if (answers == count)
			break;
	}
	printf("%d of %d\n", answers, count);
	return answers == count ? 0 : 1;
}

/* Up to 32 pings are on their way at a time. */
static int load(const char *address, int ms, bool echoes)
{
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9) };
	int fd = echoes ? socket(AF_INET, SOCK_RAW, IPPROTO_ICMP) :
			  socket(AF_INET, SOCK_DGRAM, 0);
	int64_t start = now_ms(), end = start + ms, heard = start;
	unsigned int count = 0, answers = 0, waiting = 0, i, sum;
	uint8_t out[1400] = { 0 }, in[2048];
	struct icmphdr echo = { .type = ICMP_ECHO };

	if (fd < 0 || inet_pton(AF_INET, address, &to.sin_addr) != 1)
		return 2;
	echo.un.echo.id = htons(getpid() & 0xffff);
	while (now_ms() < end) {
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		struct icmphdr got;
		size_t skip;
		ssize_t n;

		if (echoes && waiting < 32) {
			echo.un.echo.sequence = htons(count & 0xffff);
			echo.checksum = 0;
			memcpy(out, &echo, sizeof(echo));
			for (sum = i = 0; i < sizeof(echo); i += 2)
				sum += out[i] << 8 | out[i + 1];
			sum = (sum & 0xffff) + (sum >> 16);
			echo.checksum = htons(~(sum + (sum >> 16)));
			memcpy(out, &echo, sizeof(echo));
		}
		if (!echoes || waiting < 32) {
			if (sendto(fd, out, sizeof(out), 0,
				   (struct sockaddr *)&to, sizeof(to)) > 0) {
				count++;
				waiting++;
			}
			if (!echoes || waiting < 32)
				continue;
		}
		poll(&pfd, 1, 50);
		while ((n = recv(fd, in, sizeof(in), MSG_DONTWAIT)) > 0) {
			skip = (in[0] & 15) * 4;
			if (n < (ssize_t)(skip + sizeof(got)))
				continue;
			memcpy(&got, in + skip, sizeof(got));
			if (got.type != ICMP_ECHOREPLY ||
			    got.un.echo.id != echo.un.echo.id)
				continue;
			answers++;
			waiting -= !!waiting;
			heard = now_ms();
		}
		/* The missing ones are lost. */
		if (now_ms() - heard > 300) {
			waiting = 0;
			heard = now_ms();
		}
	}
	ms = now_ms() - start;
	printf("sent %u packets, %.1f Mbit/s", count,
	       count * sizeof(out) * 8.0 / ms / 1000);
	if (echoes)
		printf(", %u answers", answers);
	printf("\n");
	return 0;
}

int main(int argc, char **argv)
{
	int fd;

	if (argc < 4)
		return 2;
	if (!strcmp(argv[1], "sent"))
		return sent(argv[2], atol(argv[3]));
	if (!strcmp(argv[1], "ping") && argc > 4)
		return ping(argv[2], strtol(argv[3], NULL, 0), atoi(argv[4]));
	if (!strcmp(argv[1], "load") && argc > 4)
		return load(argv[2], atoi(argv[3]), !strcmp(argv[4], "echo"));
	fd = open_interface(argv[2]);
	if (!strcmp(argv[1], "capture"))
		return capture(fd, atoi(argv[3]));
	if (!strcmp(argv[1], "count"))
		return count(fd, atoi(argv[3]));
	if (!strcmp(argv[1], "labels"))
		return labels(fd, atoi(argv[3]));
	if (!strcmp(argv[1], "ask") && argc > 5)
		return ask(fd, argv[3], argv[4], atoi(argv[5]));
	if (!strcmp(argv[1], "listen"))
		return listen_only(fd, atoi(argv[3]), argc > 4 ? argv[4] : "");
	if (!strcmp(argv[1], "inject") && argc > 4)
		return inject(fd, atoi(argv[3]), argv[4],
			      argc > 5 ? atoi(argv[5]) : -1);
	if (!strcmp(argv[1], "echo"))
		return echo(fd, atoi(argv[3]));
	return 2;
}

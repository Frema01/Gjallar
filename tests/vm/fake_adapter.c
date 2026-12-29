// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
/*
 * A simulated RTL8822B adapter for driver tests, built on FunctionFS.
 *
 * It models the registers used for power control, identification, firmware
 * download and radio setup, and it sends and receives frames. It is not proof
 * that the driver works on a real chip, but it checks the order of operations
 * and lets every error path be tested on demand.
 *
 * In the mode "ap" it is connected to an access point, see fake_air.h.
 *
 * SIGUSR1 writes all registers of the MAC and the radio to <trace file>.regs.
 * SIGUSR2 makes the chip lose its state, as if it had crashed.
 * SIGALRM makes it 10 steps warmer.
 *
 * usage: fake_adapter <functionfs dir> <trace file> <mode> [count]
 */
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usb/functionfs.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fake_air.h"

enum mode {
	NORMAL, WARM, CUT_C, WRONG_CHIP, NO_POWER, NO_ACTIVE, EFUSE_STUCK,
	EFUSE_BLANK, EFUSE_GARBAGE, NO_MAC, STALL, HANG, VANISH, SHORT_READ,
	RFE_UNKNOWN, ONE_STREAM, FW_CHECKSUM, FW_NO_BOOT, FW_NO_PAGE,
	FW_BULK_HANG, FW_NO_REPORT, NO_CHANNEL, USB2, USB2_PORT, NO_TX_REPORT,
	TX_HANG, SLOW_AIR, AP, USB2_QUICK, RX_JAM, RX_JAM_HARD,
};

static const char *const mode_names[] = {
	"normal", "warm", "cut-c", "wrong-chip", "no-power", "no-active",
	"efuse-stuck", "efuse-blank", "efuse-garbage", "no-mac", "stall",
	"hang", "vanish", "short-read", "rfe-unknown", "one-stream",
	"fw-checksum", "fw-no-boot", "fw-no-page", "fw-bulk-hang",
	"fw-no-report", "no-channel", "usb2", "usb2-port", "no-tx-report",
	"tx-hang", "slow-air", "ap", "usb2-quick",
	"rx-jam", "rx-jam-hard",
};

static uint8_t mem[65536];
static uint8_t efuse[1024];
static enum mode mode;
static bool powered;
static volatile bool hang;	/* set by SIGUSR2 in tx-hang and rx-jam */

/* Frames that wait to be sent, in the mode slow-air. */
#define MAX_SLOW_FRAME	256
static uint8_t air[256][48 + MAX_SLOW_FRAME];
static unsigned int air_in, air_out;
static FILE *trace;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

#define FW_FILE		"/lib/firmware/rtw88/rtw8822b_fw.bin"
#define TX_BUFFER	0x18780000
#define TX_DESC_SIZE	48

static uint8_t tx_buffer[256 * 1024];
static uint8_t cpu_mem[4 * 1024 * 1024];	/* memory of the chip's CPU */
static uint16_t store_page;
static uint32_t coex[256];
static const char *ffs_dir, *trace_path;

/* What the firmware knows about each station */
static bool has_rates[256], is_connected[256];
static uint32_t keys[256];	/* 32 entries of 8 words */
static uint8_t box_busy[4];	/* reads until the mailbox is free */
static int temperature = 0x1a;	/* as in the factory data */

#define RF_BASE(path)	((path) ? 0x2c00 : 0x2800)
#define RF_THERMOMETER	(RF_BASE(0) + 0x42 * 4)
#define QUEUE_BEACON	16
#define QUEUE_H2C	19
#define H2C_IQK		0x0e

#define EP_COUNT 4

struct ep_ss {
	struct usb_endpoint_descriptor_no_audio ep;
	struct usb_ss_ep_comp_descriptor comp;
} __attribute__((packed));

struct speed_descs {
	struct usb_interface_descriptor intf;
	struct usb_endpoint_descriptor_no_audio ep[EP_COUNT];
} __attribute__((packed));

static struct {
	struct usb_functionfs_descs_head_v2 head;
	__le32 fs_count, hs_count, ss_count;
	struct speed_descs fs, hs;
	struct usb_interface_descriptor ss_intf;
	struct ep_ss ss_ep[EP_COUNT];
} __attribute__((packed)) descs;

static const struct {
	struct usb_functionfs_strings_head head;
} __attribute__((packed)) strings = {
	.head = {
		.magic = FUNCTIONFS_STRINGS_MAGIC,
		.length = sizeof(strings),
	},
};

static void die(const char *what)
{
	perror(what);
	exit(1);
}

static void fill_interface(struct usb_interface_descriptor *i)
{
	i->bLength = sizeof(*i);
	i->bDescriptorType = USB_DT_INTERFACE;
	i->bNumEndpoints = EP_COUNT;
	i->bInterfaceClass = 0xff;
	i->bInterfaceSubClass = 0xff;
	i->bInterfaceProtocol = 0xff;
}

static void fill_endpoint(struct usb_endpoint_descriptor_no_audio *e, int n,
			  int packet)
{
	e->bLength = sizeof(*e);
	e->bDescriptorType = USB_DT_ENDPOINT;
	e->bEndpointAddress = (n + 1) | (n ? USB_DIR_OUT : USB_DIR_IN);
	e->bmAttributes = USB_ENDPOINT_XFER_BULK;
	e->wMaxPacketSize = htole16(packet);
}

static void write_descriptors(int ep0)
{
	int i;

	descs.head.magic = htole32(FUNCTIONFS_DESCRIPTORS_MAGIC_V2);
	descs.head.flags = htole32(FUNCTIONFS_HAS_FS_DESC |
				   FUNCTIONFS_HAS_HS_DESC |
				   FUNCTIONFS_HAS_SS_DESC |
				   FUNCTIONFS_ALL_CTRL_RECIP);
	descs.head.length = htole32(sizeof(descs));
	descs.fs_count = htole32(1 + EP_COUNT);
	descs.hs_count = htole32(1 + EP_COUNT);
	descs.ss_count = htole32(1 + 2 * EP_COUNT);
	fill_interface(&descs.fs.intf);
	fill_interface(&descs.hs.intf);
	fill_interface(&descs.ss_intf);
	for (i = 0; i < EP_COUNT; i++) {
		fill_endpoint(&descs.fs.ep[i], i, 64);
		fill_endpoint(&descs.hs.ep[i], i, 512);
		fill_endpoint(&descs.ss_ep[i].ep, i, 1024);
		descs.ss_ep[i].comp.bLength = sizeof(descs.ss_ep[i].comp);
		descs.ss_ep[i].comp.bDescriptorType = USB_DT_SS_ENDPOINT_COMP;
	}

	if (write(ep0, &descs, sizeof(descs)) != sizeof(descs))
		die("descriptors");
	if (write(ep0, &strings, sizeof(strings)) != sizeof(strings))
		die("strings");
}

static int efuse_block(int n, int offs, const uint8_t *data, int words)
{
	int block = offs / 8, i;

	efuse[n++] = (block & 7) << 5 | 0x0f;
	efuse[n++] = (block >> 3) << 4 | (0xf & ~((1 << words) - 1));
	for (i = 0; i < words * 2; i++)
		efuse[n++] = data[i];
	return n;
}

static uint32_t get32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static void init_model(void)
{
	static const uint8_t id[] = { 0x22, 0x88, 0xff, 0xff };
	static const uint8_t board[] = { 0x7f, 0x20, 0x1a, 0xff };
	uint8_t rfe[] = { 0xff, 0xff, 0x03, 'N', 'O', 0xff };
	static const uint8_t mac_lo[] = { 0xff, 0xff, 0xff, 0xff,
					  0xff, 0xff, 0xff, 0x02 };
	static const uint8_t mac_hi[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0xff };
	/* Power calibration of one antenna, with a new value in each field. */
	static const uint8_t power[42] = {
		0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
		0x2a, 0x2b, 0x2c, 0x2d, 0x2e,
		0x1e, 0xf2, 0xee, 0xee, 0xee, 0xee, 0xee,
		0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
		0x2a, 0x2b, 0x2c, 0x2d,
		0x2f, 0xe1, 0xee, 0xee, 0xee, 0xee, 0x1e, 0xd2, 0xee, 0xee,
	};
	int cut = mode == CUT_C ? 2 : 3, n = 0, i;
	uint8_t both[88];

	if (mode == RFE_UNKNOWN)
		rfe[2] = 4;
	memset(efuse, 0xff, sizeof(efuse));
	if (mode == EFUSE_GARBAGE) {
		memset(efuse, 0x5a, sizeof(efuse));
	} else if (mode != EFUSE_BLANK) {
		n = efuse_block(n, 0x000, id, 2);
		memset(both, 0xff, sizeof(both));
		memcpy(both, power, sizeof(power));
		for (i = 0; i < (int)sizeof(power); i++)	/* antenna B */
			both[42 + i] = power[i] + (i < 11 || (i >= 18 && i < 32));
		for (i = 0; i < (int)sizeof(both); i += 8)
			n = efuse_block(n, 0x010 + i, both + i, 4);
		n = efuse_block(n, 0x0b8, board, 2);
		n = efuse_block(n, 0x0c8, rfe, 3);
		if (mode != NO_MAC) {
			n = efuse_block(n, 0x100, mac_lo, 4);
			n = efuse_block(n, 0x108, mac_hi, 3);
		}
	}

	/* Non-zero reset values make lost bits visible in the trace. */
	memset(mem, 0xa5, sizeof(mem));
	mem[0x05] = 0x98;
	mem[0x06] = 0;
	mem[0x80] = mem[0x81] = 0;
	/* Bit 20 makes the chip start from flash if the driver lets it. */
	mem[0x82] = mode == CUT_C ? 0x10 : 0;
	put32(mem + 0x1208, 0);
	mem[0x1cc] = 0;		/* all firmware mailboxes are free */
	/* Few false alarms */
	put32(mem + 0xf48, 100);
	put32(mem + 0xa5c, 50);
	put32(mem + 0x1bf0, 0);
	put32(mem + 0x10d0, 0);
	put32(mem + 0x10d4, 0);
	mem[0x1703] = 0x20;
	coex[0x38] = 0x7700;
	mem[0xf0] = 0x33;
	mem[0xf1] = cut << 4;
	mem[0xf2] = 0;
	mem[0xf3] = 0x08;
	mem[0xf5] = 0x01;
	mem[0xfc] = mode == WRONG_CHIP ? 0x0d : 0x0a;
	mem[0xff] = 0x20;	/* connected in USB 3 mode */
	if ((mode == USB2 || mode == USB2_QUICK) || mode == USB2_PORT) {
		mem[0xff] = 0;
		/* The second time in a USB 2 port, the mode is already 3. */
		mem[0xc6] = (mode == USB2 || mode == USB2_QUICK) ? 0x04 : 0x08;
	}
	mem[0x100] = 0;

	if (mode == WARM) {
		powered = true;
		mem[0x05] = 0;
		mem[0x80] = 0x78;
		mem[0x81] = 0xc0;
		mem[0xf5] = 0;
	}
}

static bool rx_jammed(void)
{
	return hang && (mode == RX_JAM || mode == RX_JAM_HARD);
}

static uint8_t model_read(uint16_t addr)
{
	int i;

	if (addr == 0x1cc) {
		uint8_t busy = 0;

		for (i = 0; i < 4; i++)
			if (box_busy[i])
				busy |= box_busy[i]-- ? 1 << i : 0;
		return busy;
	}
	if (addr == 0x100 && !powered)
		return 0xea;
	/* Received frames that wait in the chip, and whether it moves them. */
	if (addr == 0x286)
		return rx_jammed() ? 0 : 0x02;
	if (addr == 0x287)
		return rx_jammed() ? 0x29 : 0;
	if (addr == 0x06) {
		/* Regulators are stable once they run and are not isolated. */
		bool up = (mem[0x20] & 1) && !(mem[0x00] & 0x20) &&
			  !(mem[0x05] & 0x1c) && mode != NO_POWER;

		return (mem[0x06] & ~2) | (up ? 2 : 0);
	}
	/* How many pages are free for frames with high priority. */
	if (addr == 0x232 || addr == 0x233)
		return ((mem[0x230] | mem[0x231] << 8) - (air_in - air_out)) >>
		       (addr == 0x233 ? 8 : 0);
	return mem[addr];
}

/* Compare the memory of the CPU with the firmware file. */
static bool firmware_matches(void)
{
	static uint8_t file[1024 * 1024];
	static const struct { int size, addr; } sect[] = {
		{ 0x24, 0x20 }, { 0x30, 0x3c }, { 0x34, 0x38 },
	};
	size_t len, pos = 64;
	FILE *f = fopen(FW_FILE, "r");
	int i;

	if (!f)
		return false;
	len = fread(file, 1, sizeof(file), f);
	fclose(f);
	for (i = 0; i < ((file[0x18] & 0x10) ? 3 : 2); i++) {
		uint32_t size = get32(file + sect[i].size) + 8;
		uint32_t addr = get32(file + sect[i].addr) & 0x7fffffff;

		if (pos + size > len || addr + size > sizeof(cpu_mem) ||
		    memcmp(cpu_mem + addr, file + pos, size))
			return false;
		pos += size;
	}
	return pos == len;
}

static void copy_to_cpu(void)
{
	uint32_t src = get32(mem + 0x1200), dst = get32(mem + 0x1204);
	uint32_t ctrl = get32(mem + 0x1208), len = ctrl & 0x3ffff;

	src -= TX_BUFFER;
	if (!powered || !(mem[0x1081] & 1) || !(mem[0x1082] & 1) ||
	    !(mem[0x80] & 1) || !(ctrl & 1 << 29) ||
	    src > sizeof(tx_buffer) || len > sizeof(tx_buffer) - src ||
	    dst > sizeof(cpu_mem) || len > sizeof(cpu_mem) - dst) {
		fprintf(trace, "BADCOPY\n");
		return;
	}
	memcpy(cpu_mem + dst, tx_buffer + src, len);
	mem[0x120b] &= ~0x80;
	if (mode == FW_CHECKSUM)
		mem[0x120b] |= 0x08;
}

static void start_cpu(void)
{
	uint16_t fw = mem[0x80] | mem[0x81] << 8;

	if ((fw & 0x4079) != 0x4078 || !(mem[0x1d] & 1) || mode == FW_NO_BOOT)
		return;
	fprintf(trace, "%s\n", firmware_matches() ? "FWOK" : "FWBAD");
	mem[0x80] = 0x78;
	mem[0x81] = 0xc0;
	if (mem[0x1a0] == 0xfd && mode != FW_NO_REPORT) {
		mem[0x1a0] = 0x19;
		/* 80 MHz, streams, two antennas; VHT */
		mem[0x1a8] = 7 | (mode == ONE_STREAM ? 1 : 2) << 3 | 2 << 5;
		mem[0x1a9] = 3 << 2;
	}
}

/* A packet that the driver stores in the transmit buffer. */
static void store_packet(const uint8_t *p, int len)
{
	uint16_t sum = 0;
	int i;

	fprintf(trace, "B %d ", len);
	for (i = 0; i < TX_DESC_SIZE && i < len; i++)
		fprintf(trace, "%02x", p[i]);
	fputc('\n', trace);

	for (i = 0; i < 32; i++)
		sum ^= p[i] << (i & 1 ? 8 : 0);
	if (len <= TX_DESC_SIZE || sum || p[2] != TX_DESC_SIZE ||
	    (p[0] | p[1] << 8) != len - TX_DESC_SIZE || (p[5] & 31) != 16 ||
	    !powered || (mem[0x100] & 5) != 5 || !(mem[0x101] & 1) ||
	    store_page * 128 + len > (int)sizeof(tx_buffer)) {
		fprintf(trace, "BADPAGE\n");
		return;
	}
	memcpy(tx_buffer + store_page * 128, p, len);
	if (mode != FW_NO_PAGE)
		mem[0x205] |= 0x80;
}

static int rf_channel(void);

/* What the driver will receive next, in the mode ap. */
static uint8_t inbox[65536];
static int inbox_len;
static pthread_cond_t inbox_filled = PTHREAD_COND_INITIALIZER;

/* Reports waiting to be received by the driver, one per frame sent. */
static struct {
	uint8_t id;
	bool acked;
	uint8_t retries;
} reports[256];
static unsigned int reports_in, reports_out;

static void send_report(const uint8_t *desc, bool acked)
{
	uint8_t limit = (desc[16 + 2] >> 2) & 63;

	if (!(desc[8 + 2] & 0x08) || mode == NO_TX_REPORT)
		return;
	reports[reports_in % 256].id = desc[24];
	reports[reports_in % 256].acked = acked;
	reports[reports_in % 256].retries = acked ? 1 : limit;
	reports_in++;
}

static void send_to_ap(int ep, const uint8_t *desc, const uint8_t *frame,
		       int size);

/* The trace also gets the channel that the frame went out on. */
static void send_on_air(int ep, const uint8_t *d, int size)
{
	int i;

	if (mode == AP) {
		send_to_ap(ep, d, d + TX_DESC_SIZE, size);
		return;
	}
	fprintf(trace, "T %d %d ", ep, rf_channel());
	for (i = 0; i < TX_DESC_SIZE + size; i++)
		fprintf(trace, "%02x", d[i]);
	fputc('\n', trace);
	/* Stations with an odd last byte in their address send an ACK. */
	send_report(d, d[TX_DESC_SIZE + 9] & 1);
}

/* In the mode slow-air each frame needs some time, as with a real radio. */
static void *slow_air_thread(void *arg)
{
	(void)arg;
	for (;;) {
		usleep(1000);
		pthread_mutex_lock(&lock);
		if (air_in != air_out) {
			const uint8_t *d = air[air_out % 256];

			send_on_air(2, d, d[0] | d[1] << 8);
			air_out++;
		}
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

static bool checksum_ok(const uint8_t *p)
{
	uint16_t sum = 0;
	int i;

	for (i = 0; i < 32; i++)
		sum ^= p[i] << (i & 1 ? 8 : 0);
	return !sum;
}

/* One or more frames or firmware commands in one transfer. */
static void take_transfer(int ep, const uint8_t *p, int len)
{
	int pos = 0, count = 0, i;

	while (pos + TX_DESC_SIZE <= len) {
		const uint8_t *d = p + pos;
		int size = d[0] | d[1] << 8, queue = d[5] & 31;

		/* rtw88 leaves the offset out of its firmware commands. */
		if ((d[2] != TX_DESC_SIZE && (queue != QUEUE_H2C || d[2])) ||
		    !size || !checksum_ok(d) ||
		    size > len - pos - TX_DESC_SIZE || !powered ||
		    (mem[0x100] & 0x55) != 0x55) {
			fprintf(trace, "BADSEND ep%d %d\n", ep, len);
			return;
		}
		if (queue == QUEUE_H2C) {
			fprintf(trace, "H %d ", ep);
			for (i = 0; i < TX_DESC_SIZE + size; i++)
				fprintf(trace, "%02x", d[i]);
			fputc('\n', trace);
		} else if (mode == SLOW_AIR && size <= MAX_SLOW_FRAME &&
			   air_in - air_out < 256) {
			memcpy(air[air_in++ % 256], d, TX_DESC_SIZE + size);
		} else {
			send_on_air(ep, d, size);
		}
		if (queue == QUEUE_H2C && d[TX_DESC_SIZE + 2] == H2C_IQK)
			put32(mem + RF_BASE(0) + 0x08 * 4, 0xabcde);
		pos += (TX_DESC_SIZE + size + 7) & ~7;
		count++;
	}
	/* The first descriptor tells the chip how many there are. */
	if (count > 3 || (count > 1 && p[31] != count) ||
	    (count == 1 && p[31] > 1))
		fprintf(trace, "BADCOUNT %d %d\n", count, p[31]);
	if (count > 1)
		fprintf(trace, "A %d\n", count);
}

static void *bulk_thread(void *arg)
{
	int ep = (int)(intptr_t)arg, fd;
	uint8_t *buf = malloc(32768);
	char path[256];

	snprintf(path, sizeof(path), "%s/ep%d", ffs_dir, ep);
	fd = open(path, O_RDWR);
	if (fd < 0 || !buf)
		die(path);
	for (;;) {
		ssize_t n;

		/* Like a chip that has crashed and takes no more frames. */
		while (mode == TX_HANG && hang)
			usleep(1000);
		n = read(fd, buf, 32768);
		if (n <= 0) {
			usleep(1000);
			continue;
		}
		pthread_mutex_lock(&lock);
		if (n >= TX_DESC_SIZE && (buf[5] & 31) != QUEUE_BEACON)
			take_transfer(ep, buf, n);
		else
			store_packet(buf, n);
		pthread_mutex_unlock(&lock);
	}
	return NULL;
}

struct rx_frame {
	int rate;	/* rate number of the chip */
	int bw;		/* 0 is 20, 1 is 40, 2 is 80 MHz */
	int subchan;
	bool bad_fcs;
	bool encrypted;		/* with CCMP */
	bool decrypted;		/* and the chip had the key */
	bool bad_mic;
};

/* The channel the radio is tuned to, as the RF register has it. */
static int rf_channel(void)
{
	return mem[RF_BASE(0) + 0x18 * 4];
}

static uint32_t checksum(const uint8_t *p, int len)
{
	uint32_t crc = ~0u;
	int bit;

	while (len-- > 0) {
		crc ^= *p++;
		for (bit = 0; bit < 8; bit++)
			crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
	}
	return ~crc;
}

static int put_entry(uint8_t *p, const struct rx_frame *f, const uint8_t *body,
		     int len, uint32_t tsf)
{
	bool phy = f, cck = f && f->rate < 4;
	int n = 24;

	memset(p, 0, 24 + 32);
	put32(p, len | (f && f->bad_fcs) << 14 | (phy ? 4 << 16 | 1 << 26 : 0) |
	      (f && f->bad_mic) << 15 | (f && f->encrypted ? 4 << 20 : 0) |
	      !(f && f->decrypted) << 27);
	put32(p + 8, f ? 0 : 1 << 28);
	put32(p + 12, f ? f->rate : 0);
	put32(p + 16, f ? f->bw << 4 : 0);
	put32(p + 20, tsf);
	if (phy) {
		uint8_t *s = p + 24;

		if (cck) {
			s[0] = 0;
			s[1] = 110 - 42;
		} else {
			s[0] = 1;
			s[1] = 110 - 50;
			s[2] = 110 - 47;
			s[5] = f->subchan | f->subchan << 4;
			s[15] = f->bw << 4;
		}
		s[6] = mode == NO_CHANNEL ? 0 : rf_channel();
		s[7] = rf_channel() > 14;
		n += 32;
	}
	memcpy(p + n, body, len);
	/* The last bytes of a frame are its FCS. */
	if (phy)
		put32(p + n + len - 4, checksum(body, len - 4) ^ f->bad_fcs);
	n += len;
	while (n & 7)
		p[n++] = 0;
	return n;
}

/* A beacon that says which channel it was really sent on. */
static int make_beacon(uint8_t *p, unsigned int seq)
{
	static const uint8_t head[] = {
		0x80, 0, 0, 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 1, 0, 0,
		0, 0, 0, 0, 0, 0, 0, 0, 100, 0, 1, 0, 0, 5,
	};
	int n = sizeof(head);

	memcpy(p, head, n);
	p[22] = seq << 4;
	p[23] = seq >> 4;
	n += sprintf((char *)p + n, "ch%03d", rf_channel());
	return n + 4;			/* put_entry() adds the FCS */
}

static int put_report(uint8_t *p, int n)
{
	uint8_t event[16] = { 0xff, 0, 0x0f };

	event[10] = reports[n % 256].id;
	event[11] = reports[n % 256].acked ? 0 : 0x80;
	event[12] = reports[n % 256].retries;
	return put_entry(p, NULL, event, sizeof(event), 0);
}

/* --- connected to an access point --- */

/* Receive DMA and MAC on, and baseband on. */
static bool radio_is_on(void)
{
	return powered && (mem[0x100] & 0xaa) == 0xaa &&
	       (mem[0x02] & 3) == 3 && (mem[0x808] & 0x33);
}

/* Does the channel that the radio is tuned to include this frequency? */
static bool is_tuned(int freq)
{
	int center = rf_channel(), width = 20;

	if (mem[0x669] & 1)
		width = 80;
	else if (mem[0x668] & 0x80)
		width = 40;
	center = center > 14 ? 5000 + 5 * center : 2407 + 5 * center;
	return freq >= center - width / 2 && freq <= center + width / 2;
}

/*
 * The key for a frame, from the table that the driver has filled in. A group
 * key is found by its number, and other keys by the address.
 */
static bool find_key(const uint8_t *addr, int id, bool group, uint8_t key[16])
{
	int i, k;

	if (!(mem[0x101] & 2) || (mem[0x680] & 0xcf) != 0xcf)
		return false;
	for (i = group ? id : 0; i < (group ? id + 1 : 32); i++) {
		const uint32_t *w = keys + i * 8;

		if (!(w[0] & 0x8000) || (w[0] >> 2 & 7) != 4 ||
		    !(w[0] & 0x40) == group || (int)(w[0] & 3) != id)
			continue;
		if (!group &&
		    ((w[0] >> 16) != (addr[0] | (uint32_t)addr[1] << 8) ||
		     w[1] != get32(addr + 2)))
			continue;
		for (k = 0; k < 4; k++)
			put32(key + k * 4, w[2 + k]);
		return true;
	}
	return false;
}

static uint8_t ap_address[6];
static int ap_freq;
static time_t ap_seen;		/* an access point without beacons is gone */

static void add_to_inbox(const struct rx_frame *f, const uint8_t *body, int len)
{
	if (inbox_len + len + 64 > (int)sizeof(inbox))
		return;
	inbox_len += put_entry(inbox + inbox_len, f, body, len, 0);
	pthread_cond_signal(&inbox_filled);
}

static void send_to_ap(int ep, const uint8_t *desc, const uint8_t *frame,
		       int size)
{
	static const uint8_t pae[] = { 0xaa, 0xaa, 3, 0, 0, 0, 0x88, 0x8e };
	static uint8_t buf[16384];
	int queue = desc[5] & 31, cipher = desc[6] >> 6, station = desc[4], i;
	int hdr = header_len(frame);
	bool data = (frame[0] >> 2 & 3) == 2 && !(frame[0] & 0x40);
	bool acked, protected = frame[1] & 0x40;
	uint8_t key[16];

	fprintf(trace, "T %d %d ", ep, rf_channel());
	for (i = 0; i < TX_DESC_SIZE + size && i < TX_DESC_SIZE + 40; i++)
		fprintf(trace, "%02x", desc[i]);
	fputc('\n', trace);

	if (ep != (queue >= 8 ? 2 : queue >= 4 ? 3 : 4))
		fprintf(trace, "BADQUEUE %d on endpoint %d\n", queue, ep);
	if (queue < 8 && !(desc[13] & 1) &&
	    (!has_rates[station] || !is_connected[station]))
		fprintf(trace, "BADSTATION %d is not known\n", station);
	if (data && !protected && find_key(frame + 4, 0, false, key) &&
	    memcmp(frame + hdr, pae, sizeof(pae)))
		fprintf(trace, "BADPLAIN data without encryption\n");
	/* Injected frames keep their duration, and may have any address. */
	if (!(desc[13] & 0x80) && memcmp(frame + 10, mem + 0x610, 6))
		fprintf(trace, "BADADDRESS not the one that gets the ACK\n");

	memcpy(buf, frame, size);
	if (cipher) {
		if (cipher != 3 || !protected ||
		    !find_key(frame + 4, frame[hdr + 3] >> 6, false, key)) {
			fprintf(trace, "BADKEY cipher %d\n", cipher);
			return;
		}
		ccmp_encrypt(key, buf, size);
		size += CCMP_MIC;
	}
	if (size > 2304)
		fprintf(trace, "BADSIZE %d is too much for this test\n", size);

	acked = !memcmp(frame + 4, ap_address, 6) && is_tuned(ap_freq) &&
		time(NULL) - ap_seen < 2;
	send_report(desc, acked);
	while (reports_out != reports_in) {
		uint8_t event[16] = { 0xff, 0, 0x0f };

		event[10] = reports[reports_out % 256].id;
		event[11] = reports[reports_out % 256].acked ? 0 : 0x80;
		event[12] = reports[reports_out % 256].retries;
		add_to_inbox(NULL, event, sizeof(event));
		reports_out++;
	}
	if (is_tuned(ap_freq))
		ap_send(buf, size, -50);
}

/* Returns whether the chip answers with an ACK. */
static bool receive_from_ap(uint8_t *frame, int len, int freq)
{
	struct rx_frame f = { .rate = freq > 3000 ? 4 : 0 };
	bool group = frame[4] & 1, own = !memcmp(frame + 4, mem + 0x610, 6);
	bool management = !(frame[0] & 0x0c);
	int hdr = header_len(frame);
	uint8_t key[16];

	if ((frame[0] & 0xfc) == 0x80) {
		memcpy(ap_address, frame + 10, 6);
		ap_freq = freq;
		ap_seen = time(NULL);
	}
	if (!radio_is_on() || !is_tuned(freq))
		return false;
	if (!own && !group && !(mem[0x608] & 1))
		return false;
	/* Beacons and probe responses from other networks */
	if (management && ((frame[0] & 0xf0) == 0x80 || (frame[0] & 0xf0) == 0x50) &&
	    (mem[0x608] & 0x80) && memcmp(frame + 16, mem + 0x618, 6))
		return own;
	if (frame[1] & 0x40) {
		f.encrypted = true;
		if (find_key(group ? frame + 4 : frame + 10,
			     frame[hdr + 3] >> 6, group, key)) {
			f.decrypted = true;
			f.bad_mic = !ccmp_decrypt(key, frame, len);
			if (f.bad_mic)
				fprintf(trace, "MIC failure\n");
		}
		fprintf(trace, "E %s %s\n", group ? "group" : "own",
			f.decrypted ? "chip" : "software");
	}
	memset(frame + len, 0xcc, 4);
	add_to_inbox(&f, frame, len + 4);
	return own;
}

static void *ap_thread(void *arg)
{
	static uint8_t frame[4096];
	int len, freq;
	bool acked;

	(void)arg;
	for (;;) {
		len = ap_receive(frame, sizeof(frame) - 4, &freq);
		if (len < 24)
			continue;
		pthread_mutex_lock(&lock);
		acked = receive_from_ap(frame, len, freq);
		pthread_mutex_unlock(&lock);
		ap_acknowledge(acked);
	}
	return NULL;
}

/* Frames that have come since the last transfer share the next one. */
static void *inbox_thread(void *arg)
{
	static uint8_t buf[32768];
	char path[256];
	int fd, len;

	(void)arg;
	snprintf(path, sizeof(path), "%s/ep1", ffs_dir);
	fd = open(path, O_RDWR);
	if (fd < 0)
		die(path);
	for (;;) {
		pthread_mutex_lock(&lock);
		while (!inbox_len)
			pthread_cond_wait(&inbox_filled, &lock);
		/* A transfer ends between two entries. */
		for (len = 0; len < inbox_len;) {
			const uint8_t *p = inbox + len;
			int size = 24 + (p[2] & 15) * 8 +
				   ((p[0] | p[1] << 8) & 0x3fff);

			size = (size + 7) & ~7;
			if (len + size > (int)sizeof(buf))
				break;
			len += size;
		}
		memcpy(buf, inbox, len);
		inbox_len -= len;
		memmove(inbox, inbox + len, inbox_len);
		pthread_mutex_unlock(&lock);
		if (write(fd, buf, len) < 0)
			usleep(1000);
	}
	return NULL;
}

/* A message that the driver has written to one of the four mailboxes */
static void take_message(int box)
{
	uint32_t msg = get32(mem + 0x1d0 + box * 4);
	uint8_t station = msg >> 8, event[16] = { 0x0c };

	fprintf(trace, "M %d %08x %08x\n", box, msg,
		get32(mem + 0x1f0 + box * 4));
	if (box_busy[box])
		fprintf(trace, "BADBOX %d was not empty\n", box);
	box_busy[box] = 2;
	if ((msg & 0xff) == 0x01)
		is_connected[msg >> 16 & 0xff] = msg & 0x100;
	if ((msg & 0xff) != 0x40)
		return;
	has_rates[station] = true;
	/* The firmware tells which rate it has chosen: MCS 7. */
	event[2] = (msg & 1 << 28 ? 0x2c : 0x0c) + 7;
	event[2] |= 0x80;
	event[3] = station;
	if (mode == AP)
		add_to_inbox(NULL, event, 9);
}

/* What is on the air: a few frames of different kinds every 2 ms. */
static void *air_thread(void *arg)
{
	static const uint8_t cts[] = { 0xc4, 0, 0, 0, 2, 0, 0, 0, 0, 1,
				       0xcc, 0xcc, 0xcc, 0xcc };
	static const uint8_t event[] = { 0x15, 0, 1, 2, 3, 4, 5, 6 };
	static uint8_t buf[16384];
	uint8_t frame[256];
	unsigned int seq = 0;
	bool damage = true;
	char path[256];
	int fd;

	(void)arg;
	snprintf(path, sizeof(path), "%s/ep1", ffs_dir);
	fd = open(path, O_RDWR);
	if (fd < 0)
		die(path);
	for (;;) {
		bool ht, on;
		int n = 0;

		usleep(2000);
		pthread_mutex_lock(&lock);
		/* These frames are for other stations. */
		on = radio_is_on() && (mem[0x608] & 1);
		if (on) {
			struct rx_frame f = { .rate = rf_channel() > 14 ? 4 : 0 };
			uint32_t tsf = 1000 * seq;
			int len;

			ht = seq & 2;
			len = make_beacon(frame, seq++);
			n += put_entry(buf + n, &f, frame, len, tsf);
			n += put_entry(buf + n, NULL, event, sizeof(event), 0);
			f.rate = ht ? 0x0c + 7 : 0x2c + 9;
			f.bw = (mem[0x668] >> 7) & 1;
			if (mem[0x669] & 1)
				f.bw = 2;
			f.subchan = 0;
			len = make_beacon(frame, seq++);
			n += put_entry(buf + n, &f, frame, len, tsf + 100);
			f.rate = 0x04;
			f.bw = 0;
			f.subchan = 1;
			if (mem[0x6a3] & 0x10)	/* CTS is let through */
				n += put_entry(buf + n, &f, cts, sizeof(cts),
					       tsf + 200);
			while (reports_out != reports_in && n < 12000)
				n += put_report(buf + n, reports_out++);
			if (mem[0x609] & 1) {	/* so are damaged frames */
				f.bad_fcs = true;
				len = make_beacon(frame, 0xbad);
				n += put_entry(buf + n, &f, frame, len,
					       tsf + 300);
			}
		}
		pthread_mutex_unlock(&lock);
		if (!on || (rx_jammed() && !damage))
			continue;
		/* The last one before a jam is damaged after it was checked. */
		if (rx_jammed())
			memset(buf + 24 + 32 + 24, 0, 24);
		damage = !rx_jammed();
		/* The frames reach the host after a possible channel change. */
		usleep(3000);
		if (write(fd, buf, n) < 0)
			usleep(1000);
	}
	return NULL;
}

static void lose_state(void)
{
	powered = false;
	memset(cpu_mem, 0, sizeof(cpu_mem));
	memset(tx_buffer, 0, sizeof(tx_buffer));
	mem[0x80] = mem[0x81] = 0;
	mem[0xf5] |= 1;
	memset(keys, 0, sizeof(keys));
	memset(has_rates, 0, sizeof(has_rates));
	memset(is_connected, 0, sizeof(is_connected));
	fprintf(trace, "CRASH\n");
}

static void *signal_thread(void *arg)
{
	sigset_t *set = arg;
	char path[256], tmp[300];
	int sig, i;
	FILE *f;

	snprintf(path, sizeof(path), "%s.regs", trace_path);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	for (;;) {
		if (sigwait(set, &sig))
			continue;
		if (sig == SIGUSR2) {
			pthread_mutex_lock(&lock);
			if (mode == TX_HANG || mode == RX_JAM ||
			    mode == RX_JAM_HARD)
				hang = true;
			else
				lose_state();
			pthread_mutex_unlock(&lock);
			continue;
		}
		if (sig == SIGALRM) {
			temperature += 10;
			continue;
		}
		f = fopen(tmp, "w");
		if (!f)
			die(tmp);
		pthread_mutex_lock(&lock);
		for (i = 0; i < 0x3000; i += 4)
			fprintf(f, "%04x %08x\n", i, get32(mem + i));
		pthread_mutex_unlock(&lock);
		fclose(f);
		rename(tmp, path);
	}
	return NULL;
}

static void model_write(uint16_t addr, const uint8_t *data, int len)
{
	bool cpu_was_on = mem[0x03] & 4;
	int i;

	for (i = 0; i < len; i++)
		mem[(uint16_t)(addr + i)] = data[i];

	if (addr == 0x204 && len == 2 && (data[1] & 0x80)) {
		store_page = data[0] | (data[1] & 0xf) << 8;
		mem[0x205] &= 0x7f;
	}
	if (addr == 0x1208 && len == 4) {
		if (data[3] & 0x02)
			mem[0x120b] &= ~0x0a;
		if (data[3] & 0x80)
			copy_to_cpu();
	}
	if (addr == 0x1082 && !(data[0] & 1))
		coex[0x38] = 0;
	if (addr == 0x1700 && len == 4) {
		if (data[3] & 0x40)
			coex[data[0]] = get32(mem + 0x1704);
		else
			put32(mem + 0x1708, coex[data[0]]);
		mem[0x1703] |= 0x20;
	}
	if (addr == 0x03 && (data[0] & 4) && !cpu_was_on)
		start_cpu();
	if (addr == 0x208)
		mem[0x208] &= ~1;	/* the page list is ready at once */
	/* Radio registers are written through one register per path. */
	if ((addr == 0xc90 || addr == 0xe90) && len == 4) {
		uint32_t v = get32(data);

		put32(mem + RF_BASE(addr == 0xe90) + (v >> 20 & 0xff) * 4,
		      v & 0xfffff);
		/* The thermometer has been started. */
		if (addr == 0xc90 && v >> 20 == 0x42 && (v & 0x30000))
			put32(mem + RF_THERMOMETER,
			      (v & 0xf03ff) | temperature << 10);
	}
	if (addr >= 0x1d0 && addr < 0x1e0 && len == 4)
		take_message((addr - 0x1d0) / 4);
	if (addr == 0x670 && len == 4) {
		uint32_t v = get32(data);

		if (v & 1u << 30)
			memset(keys, 0, sizeof(keys));
		else if ((v & 1u << 31) && (v & 1 << 16))
			keys[v & 0xff] = get32(mem + 0x674);
		mem[0x673] &= 0x7f;
	}

	/* The part that moves received frames is started again. */
	if (addr == 0x100 && !(data[0] & 0x08) && mode == RX_JAM)
		hang = false;
	if (addr == 0x05 && (data[0] & 1) && mode != NO_ACTIVE) {
		powered = true;
		mem[0x05] &= ~1;
	}
	if (addr == 0x05 && (data[0] & 2)) {
		powered = false;
		hang = false;
		memset(cpu_mem, 0, sizeof(cpu_mem));
		memset(tx_buffer, 0, sizeof(tx_buffer));
		mem[0x05] &= ~2;
		mem[0x80] = mem[0x81] = 0;
		mem[0xf5] |= 1;
	}
	/* The efuse answers only while the chip is powered. */
	if (addr == 0x30 && len == 4 && !(data[3] & 0x80) && powered &&
	    mode != EFUSE_STUCK) {
		mem[0x30] = efuse[data[1] | (data[2] & 3) << 8];
		mem[0x33] |= 0x80;
	}
}

static bool is_on_section(uint16_t addr)
{
	return addr <= 0xff || (addr >= 0x1000 && addr <= 0x10ff);
}

static void stall(int ep0, bool in)
{
	char c;

	/* FunctionFS stalls when the transfer goes in the wrong direction. */
	if (in)
		(void)!read(ep0, &c, 0);
	else
		(void)!write(ep0, &c, 0);
}

static void handle_setup(int ep0, const struct usb_ctrlrequest *req)
{
	uint16_t addr = le16toh(req->wValue), len = le16toh(req->wLength);
	bool in = req->bRequestType & USB_DIR_IN;
	static bool sync_expected;
	static int usb_mode_writes;
	uint8_t data[4] = { 0 };
	bool sync;
	int i;

	if ((req->bRequestType & 0x7f) != 0x40 || req->bRequest != 0x05 ||
	    !len || len > 4 || mode == STALL) {
		fprintf(trace, "STALL %02x %02x %04x %u\n", req->bRequestType,
			req->bRequest, addr, len);
		stall(ep0, in);
		return;
	}
	if (mode == HANG)
		for (;;)
			pause();

	/* A real adapter leaves before it confirms the last step. */
	if (mode == USB2_QUICK && !in && addr == 0xc4 && len == 4 &&
	    usb_mode_writes++) {
		fprintf(trace, "GONE\n");
		stall(ep0, in);
		return;
	}

	sync = !in && addr == 0x4e0 && len == 1;
	if (sync_expected != sync)
		fprintf(trace, "BADSYNC %04x\n", addr);
	sync_expected = is_on_section(addr);

	if (in) {
		for (i = 0; i < len; i++)
			data[i] = model_read(addr + i);
		if (mode == SHORT_READ && len == 4)
			len = 1;
		if (write(ep0, data, len) != len)
			return;
	} else if (read(ep0, data, len) != len) {
		return;
	} else {
		model_write(addr, data, len);
	}

	if (sync) {
		fprintf(trace, "S\n");
	} else {
		fprintf(trace, "%c %04x ", in ? 'R' : 'W', addr);
		for (i = len - 1; i >= 0; i--)
			fprintf(trace, "%02x", data[i]);
		fputc('\n', trace);
	}
}

int main(int argc, char **argv)
{
	struct usb_functionfs_event ev[4];
	long left = argc > 4 ? atol(argv[4]) : -1;
	static sigset_t signals;
	char path[256];
	pthread_t thread;
	size_t i;
	int ep0, ep;

	if (argc < 4)
		return 2;
	for (i = 0; i < sizeof(mode_names) / sizeof(mode_names[0]); i++)
		if (!strcmp(argv[3], mode_names[i]))
			break;
	if (i == sizeof(mode_names) / sizeof(mode_names[0]))
		return 2;
	mode = i;
	ffs_dir = argv[1];
	trace_path = argv[2];
	init_model();
	sigemptyset(&signals);
	sigaddset(&signals, SIGUSR1);
	sigaddset(&signals, SIGUSR2);
	sigaddset(&signals, SIGALRM);
	pthread_sigmask(SIG_BLOCK, &signals, NULL);

	trace = fopen(argv[2], "a");
	if (!trace)
		die(argv[2]);
	setvbuf(trace, NULL, _IOLBF, 0);

	snprintf(path, sizeof(path), "%s/ep0", argv[1]);
	ep0 = open(path, O_RDWR);
	if (ep0 < 0)
		die(path);
	write_descriptors(ep0);
	for (ep = 2; ep <= EP_COUNT && mode != FW_BULK_HANG; ep++)
		if (pthread_create(&thread, NULL, bulk_thread,
				   (void *)(intptr_t)ep))
			die("thread");
	if (mode == AP && !ap_open())
		die("access point");
	if (pthread_create(&thread, NULL, mode == AP ? inbox_thread :
					  air_thread, NULL) ||
	    (mode == AP && pthread_create(&thread, NULL, ap_thread, NULL)) ||
	    pthread_create(&thread, NULL, slow_air_thread, NULL) ||
	    pthread_create(&thread, NULL, signal_thread, &signals))
		die("thread");
	fprintf(trace, "READY\n");

	for (;;) {
		ssize_t n = read(ep0, ev, sizeof(ev));

		if (n < 0) {
			if (errno == EINTR || errno == EIDRM)
				continue;
			die("event");
		}
		for (i = 0; i < n / sizeof(ev[0]); i++) {
			if (ev[i].type != FUNCTIONFS_SETUP)
				continue;
			/* Leaving closes ep0, which unplugs the adapter. */
			if (mode == VANISH && left-- == 0)
				_exit(0);
			pthread_mutex_lock(&lock);
			handle_setup(ep0, &ev[i].u.setup);
			pthread_mutex_unlock(&lock);
		}
	}
}

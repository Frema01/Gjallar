// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Frema01
#include <errno.h>
#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "fake_air.h"

/* --- CCMP --- */

static uint8_t sbox[256];

static uint8_t mul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;

	for (; b; b >>= 1) {
		if (b & 1)
			r ^= a;
		a = a << 1 ^ (a & 0x80 ? 0x1b : 0);
	}
	return r;
}

/* The table follows from its definition: inverse, then a linear map. */
static void make_sbox(void)
{
	int a, b, i;

	for (a = 0; a < 256; a++) {
		uint8_t inverse = 0, v;

		for (b = 1; b < 256 && a; b++)
			if (mul(a, b) == 1)
				inverse = b;
		v = inverse;
		for (i = 1; i < 5; i++)
			v ^= (uint8_t)(inverse << i | inverse >> (8 - i));
		sbox[a] = v ^ 0x63;
	}
}

static void aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
	uint8_t k[16], s[16], t[16], round_const = 1;
	int round, i;

	memcpy(k, key, 16);
	for (i = 0; i < 16; i++)
		s[i] = in[i] ^ k[i];
	for (round = 1; round <= 10; round++) {
		for (i = 0; i < 16; i++)
			t[i] = sbox[s[(i + 4 * (i % 4)) % 16]];
		for (i = 0; i < 16; i++) {
			const uint8_t *c = t + i / 4 * 4;

			s[i] = round == 10 ? t[i] :
			       mul(c[i % 4], 2) ^ mul(c[(i + 1) % 4], 3) ^
			       c[(i + 2) % 4] ^ c[(i + 3) % 4];
		}
		for (i = 0; i < 4; i++)
			k[i] ^= sbox[k[12 + (i + 1) % 4]];
		k[0] ^= round_const;
		round_const = mul(round_const, 2);
		for (i = 4; i < 16; i++)
			k[i] ^= k[i - 4];
		for (i = 0; i < 16; i++)
			s[i] ^= k[i];
	}
	memcpy(out, s, 16);
}

int header_len(const uint8_t *f)
{
	int type = f[0] >> 2 & 3, len = 24;

	if (type == 2) {
		if ((f[1] & 3) == 3)
			len += 6;
		if (f[0] & 0x80)
			len += 2;
	}
	return len;
}

struct ccm {
	uint8_t nonce[13];
	uint8_t aad[32];	/* with its length in front, padded with 0 */
	int aad_len;
};

static void prepare(struct ccm *c, const uint8_t *f)
{
	int hdr = header_len(f), n = 2, i;
	const uint8_t *iv = f + hdr;
	bool data = (f[0] >> 2 & 3) == 2, qos = data && (f[0] & 0x80);
	uint8_t tid = qos ? f[hdr - 2] & 15 : 0;

	memset(c, 0, sizeof(*c));
	c->nonce[0] = tid | (data ? 0 : 0x10);
	memcpy(c->nonce + 1, f + 10, 6);
	for (i = 0; i < 4; i++)
		c->nonce[7 + i] = iv[7 - i];
	c->nonce[11] = iv[1];
	c->nonce[12] = iv[0];

	/* Bits that may change on the way are left out. */
	c->aad[n++] = f[0] & (data ? 0x8f : 0xff);
	c->aad[n++] = (f[1] & (qos ? 0x47 : 0xc7)) | 0x40;
	memcpy(c->aad + n, f + 4, 18);
	n += 18;
	c->aad[n++] = f[22] & 0x0f;
	c->aad[n++] = 0;
	if (data && (f[1] & 3) == 3) {
		memcpy(c->aad + n, f + 24, 6);
		n += 6;
	}
	if (qos) {
		c->aad[n++] = tid;
		c->aad[n++] = 0;
	}
	c->aad[1] = n - 2;
	c->aad_len = n;
}

static void counter_block(const struct ccm *c, int n, uint8_t block[16])
{
	block[0] = 1;
	memcpy(block + 1, c->nonce, 13);
	block[14] = n >> 8;
	block[15] = n;
}

static void crypt_data(const uint8_t key[16], const struct ccm *c, uint8_t *p,
		       int len)
{
	uint8_t block[16];
	int i;

	for (i = 0; i < len; i++) {
		if (i % 16 == 0) {
			counter_block(c, i / 16 + 1, block);
			aes(key, block, block);
		}
		p[i] ^= block[i % 16];
	}
}

static void make_mic(const uint8_t key[16], const struct ccm *c,
		     const uint8_t *p, int len, uint8_t mic[CCMP_MIC])
{
	uint8_t x[16], s0[16];
	int i;

	x[0] = 0x59;		/* AAD, a MIC of 8 bytes, 2 bytes of length */
	memcpy(x + 1, c->nonce, 13);
	x[14] = len >> 8;
	x[15] = len;
	aes(key, x, x);
	for (i = 0; i < c->aad_len; i++) {
		x[i % 16] ^= c->aad[i];
		if (i % 16 == 15 || i == c->aad_len - 1)
			aes(key, x, x);
	}
	for (i = 0; i < len; i++) {
		x[i % 16] ^= p[i];
		if (i % 16 == 15 || i == len - 1)
			aes(key, x, x);
	}
	counter_block(c, 0, s0);
	aes(key, s0, s0);
	for (i = 0; i < CCMP_MIC; i++)
		mic[i] = x[i] ^ s0[i];
}

void ccmp_encrypt(const uint8_t key[16], uint8_t *frame, int len)
{
	int start = header_len(frame) + CCMP_HEADER;
	struct ccm c;

	prepare(&c, frame);
	make_mic(key, &c, frame + start, len - start, frame + len);
	crypt_data(key, &c, frame + start, len - start);
}

bool ccmp_decrypt(const uint8_t key[16], uint8_t *frame, int len)
{
	int start = header_len(frame) + CCMP_HEADER, end = len - CCMP_MIC;
	uint8_t mic[CCMP_MIC];
	struct ccm c;

	if (end < start)
		return false;
	prepare(&c, frame);
	crypt_data(key, &c, frame + start, end - start);
	make_mic(key, &c, frame + start, end - start, mic);
	return !memcmp(mic, frame + end, CCMP_MIC);
}

/* The example in IEEE 802.11, annex J.6.4 */
__attribute__((constructor)) static void check_ccmp(void)
{
	static const uint8_t key[16] = {
		0xc9, 0x7c, 0x1f, 0x67, 0xce, 0x37, 0x11, 0x85,
		0x51, 0x4a, 0x8a, 0x19, 0xf2, 0xbd, 0xd5, 0x2f,
	};
	static const uint8_t clear[52] = {
		0x08, 0x48, 0xc3, 0x2c, 0x0f, 0xd2, 0xe1, 0x28, 0xa5, 0x7c,
		0x50, 0x30, 0xf1, 0x84, 0x44, 0x08, 0xab, 0xae, 0xa5, 0xb8,
		0xfc, 0xba, 0x80, 0x33, 0x0c, 0xe7, 0x00, 0x20, 0x76, 0x97,
		0x03, 0xb5, 0xf8, 0xba, 0x1a, 0x55, 0xd0, 0x2f, 0x85, 0xae,
		0x96, 0x7b, 0xb6, 0x2f, 0xb6, 0xcd, 0xa8, 0xeb, 0x7e, 0x78,
		0xa0, 0x50,
	};
	static const uint8_t mic[8] = {
		0x78, 0x45, 0xce, 0x0b, 0x16, 0xf9, 0x76, 0x23,
	};
	uint8_t f[52 + CCMP_MIC];

	make_sbox();
	memcpy(f, clear, sizeof(clear));
	ccmp_encrypt(key, f, sizeof(clear));
	if (memcmp(f + 52, mic, 8) || !ccmp_decrypt(key, f, sizeof(f)) ||
	    memcmp(f, clear, sizeof(clear))) {
		fprintf(stderr, "the CCMP code is wrong\n");
		exit(1);
	}
}

/* --- mac80211_hwsim --- */

enum { CMD_REGISTER = 1, CMD_FRAME, CMD_TX_INFO };
enum {
	ATTR_RECEIVER = 1, ATTR_TRANSMITTER, ATTR_FRAME, ATTR_FLAGS,
	ATTR_RX_RATE, ATTR_SIGNAL, ATTR_TX_INFO, ATTR_COOKIE,
	ATTR_FREQ = 19,
};
#define FLAG_ACK		4
#define TX_INFO_LEN		8

struct message {
	struct nlmsghdr nl;
	struct genlmsghdr genl;
	uint8_t attrs[4096];
};

static int sock = -1;
static uint16_t family;
static uint8_t radio[6];	/* the access point's */
static bool radio_known;
static struct {
	uint32_t flags;
	uint8_t cookie[8];
	uint8_t tx_info[TX_INFO_LEN];
} last;
static pthread_mutex_t send_lock = PTHREAD_MUTEX_INITIALIZER;

static void start_message(struct message *m, uint16_t type, uint8_t cmd)
{
	memset(m, 0, sizeof(m->nl) + sizeof(m->genl));
	m->nl.nlmsg_len = NLMSG_LENGTH(GENL_HDRLEN);
	m->nl.nlmsg_type = type;
	m->nl.nlmsg_flags = NLM_F_REQUEST;
	m->genl.cmd = cmd;
	m->genl.version = 1;
}

static void add_attr(struct message *m, int type, const void *val, int len)
{
	struct nlattr *a = (void *)((uint8_t *)m + NLMSG_ALIGN(m->nl.nlmsg_len));

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + len;
	memcpy((uint8_t *)a + NLA_HDRLEN, val, len);
	m->nl.nlmsg_len = NLMSG_ALIGN(m->nl.nlmsg_len) + NLA_ALIGN(a->nla_len);
}

static void send_message(const struct message *m)
{
	pthread_mutex_lock(&send_lock);
	if (send(sock, m, m->nl.nlmsg_len, 0) < 0)
		perror("message to mac80211_hwsim");
	pthread_mutex_unlock(&send_lock);
}

/* Find an attribute. Returns its length, or -1. */
static int find_attr(const struct message *m, int type, const uint8_t **val)
{
	const uint8_t *p = m->attrs, *end = (const uint8_t *)m + m->nl.nlmsg_len;

	while (p + NLA_HDRLEN <= end) {
		const struct nlattr *a = (const void *)p;

		if (a->nla_len < NLA_HDRLEN || p + a->nla_len > end)
			break;
		if ((a->nla_type & NLA_TYPE_MASK) == type) {
			*val = p + NLA_HDRLEN;
			return a->nla_len - NLA_HDRLEN;
		}
		p += NLA_ALIGN(a->nla_len);
	}
	return -1;
}

bool ap_open(void)
{
	struct sockaddr_nl addr = { .nl_family = AF_NETLINK };
	static struct message m;
	const uint8_t *val;

	sock = socket(AF_NETLINK, SOCK_RAW, NETLINK_GENERIC);
	if (sock < 0 || bind(sock, (void *)&addr, sizeof(addr)))
		return false;
	start_message(&m, GENL_ID_CTRL, CTRL_CMD_GETFAMILY);
	add_attr(&m, CTRL_ATTR_FAMILY_NAME, "MAC80211_HWSIM", 15);
	send_message(&m);
	if (recv(sock, &m, sizeof(m), 0) < 0 || m.nl.nlmsg_type == NLMSG_ERROR ||
	    find_attr(&m, CTRL_ATTR_FAMILY_ID, &val) != 2)
		return false;
	memcpy(&family, val, 2);
	start_message(&m, family, CMD_REGISTER);
	send_message(&m);
	return true;
}

int ap_receive(uint8_t *frame, int size, int *freq)
{
	static struct message m;
	const uint8_t *val;
	int len;

	for (;;) {
		if (recv(sock, &m, sizeof(m), 0) < 0)
			continue;
		if (m.nl.nlmsg_type != family || m.genl.cmd != CMD_FRAME)
			continue;
		if (find_attr(&m, ATTR_TRANSMITTER, &val) != 6)
			continue;
		memcpy(radio, val, 6);
		radio_known = true;
		if (find_attr(&m, ATTR_FLAGS, &val) == 4)
			memcpy(&last.flags, val, 4);
		if (find_attr(&m, ATTR_COOKIE, &val) == 8)
			memcpy(last.cookie, val, 8);
		if (find_attr(&m, ATTR_TX_INFO, &val) >= TX_INFO_LEN)
			memcpy(last.tx_info, val, TX_INFO_LEN);
		*freq = 0;
		if (find_attr(&m, ATTR_FREQ, &val) == 4)
			memcpy(freq, val, 4);
		len = find_attr(&m, ATTR_FRAME, &val);
		if (len < 0 || len > size)
			continue;
		memcpy(frame, val, len);
		return len;
	}
}

void ap_acknowledge(bool acked)
{
	uint32_t flags = last.flags | (acked ? FLAG_ACK : 0);
	static struct message m;
	int32_t signal = -50;

	start_message(&m, family, CMD_TX_INFO);
	add_attr(&m, ATTR_TRANSMITTER, radio, 6);
	add_attr(&m, ATTR_FLAGS, &flags, 4);
	add_attr(&m, ATTR_SIGNAL, &signal, 4);
	add_attr(&m, ATTR_TX_INFO, last.tx_info, TX_INFO_LEN);
	add_attr(&m, ATTR_COOKIE, last.cookie, 8);
	send_message(&m);
}

void ap_send(const uint8_t *frame, int len, int signal)
{
	int32_t val = signal;
	uint32_t rate = 0;
	struct message m;

	if (!radio_known || len > 2304)
		return;
	start_message(&m, family, CMD_FRAME);
	add_attr(&m, ATTR_RECEIVER, radio, 6);
	add_attr(&m, ATTR_FRAME, frame, len);
	add_attr(&m, ATTR_RX_RATE, &rate, 4);
	add_attr(&m, ATTR_SIGNAL, &val, 4);
	send_message(&m);
}

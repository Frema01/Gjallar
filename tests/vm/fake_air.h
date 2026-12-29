/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (c) 2026 Frema01 */
/*
 * The air between the simulated adapter and an access point in the same VM.
 *
 * The access point is hostapd on a radio from mac80211_hwsim. That module lets
 * a program carry the frames, which is what happens here.
 */
#ifndef FAKE_AIR_H
#define FAKE_AIR_H

#include <stdbool.h>
#include <stdint.h>

/* CCMP with a 128-bit key, as in IEEE 802.11. All frames are without FCS. */
#define CCMP_HEADER	8
#define CCMP_MIC	8

/* Encrypt in place. There must be room for the MIC after len bytes. */
void ccmp_encrypt(const uint8_t key[16], uint8_t *frame, int len);
/* Decrypt in place. The header and the MIC stay. Returns false if it fails. */
bool ccmp_decrypt(const uint8_t key[16], uint8_t *frame, int len);
int header_len(const uint8_t *frame);

/* Returns false if the module is not there. */
bool ap_open(void);
/*
 * Wait for a frame from the access point. Returns its length, and the channel
 * as a frequency in MHz.
 */
int ap_receive(uint8_t *frame, int size, int *freq);
/* Tell whether somebody answered the last frame with an ACK. */
void ap_acknowledge(bool acked);
/* Give the access point a frame. signal is in dBm. */
void ap_send(const uint8_t *frame, int len, int signal);

#endif /* FAKE_AIR_H */

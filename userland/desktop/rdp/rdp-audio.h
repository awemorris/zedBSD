/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound of a Remote Desktop session: the server's blocks of 16 bit PCM
 * are written to a playback stream of libkeiland, and each block is confirmed
 * once its last frame was played.  One thread uses a struct rdp_audio.
 *
 * A block that cannot be played (no stream, too much held already) is
 * confirmed at once, so that the server never waits for it.
 */

#ifndef ZEDBSD_RDP_AUDIO_H
#define ZEDBSD_RDP_AUDIO_H

#include <stddef.h>
#include <stdint.h>

struct rdp_audio;

/* confirm tells the server a block was played. */
struct rdp_audio *rdp_audio_create(void (*confirm)(void *user, uint16_t stamp, uint8_t block), void *user);
void rdp_audio_destroy(struct rdp_audio *audio);
void rdp_audio_format(struct rdp_audio *audio, uint32_t rate, uint32_t channels);
void rdp_audio_data(struct rdp_audio *audio, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block, int64_t now_ms);
void rdp_audio_close(struct rdp_audio *audio);
/* Starts, stops and confirms what is due; returns the ms until it must be called again, or -1. */
int rdp_audio_run(struct rdp_audio *audio, int64_t now_ms);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recorder's H.264 encoder (libmedia) and the slots the compositor writes
 * pictures into: the hardware encoder's own GPU images, or shared memory for
 * the software encoder.
 */

#ifndef RECORDER_VIDEO_H
#define RECORDER_VIDEO_H

#include "userland/desktop/libmedia/media-encoder.h"
#include "userland/desktop/recorder/rate.h"
#include "userland/desktop/recorder/record-wire.h"

#include <stddef.h>
#include <stdint.h>

/* The most bytes of an avcC. */
#define RECORD_AVCC_MAX		1024U

/*
 * One slot: what SLOT says of it, its descriptor (the encoder's own for a GPU
 * slot, this process's for shared memory) and, for shared memory, the map the
 * pictures are read from.
 */
struct record_video_slot {
	struct record_slot message;
	int descriptor;
	uint8_t *map;
};

/*
 * The encoder of one recording.  quantizer is the hardware encoder's (0 for
 * the software one, which keeps its own bit rate).  sent_us is the time of
 * the last picture sent, key_us of the last key picture out.
 */
struct record_video {
	struct media_encoder *encoder;
	struct record_size size;
	struct record_video_slot slots[RECORD_SLOTS_MAX];
	unsigned count;
	int hardware;
	unsigned quantizer;
	struct record_rate rate;
	int sent;
	int64_t sent_us;
	int keyed;
	int64_t key_us;
	uint8_t avcc[RECORD_AVCC_MAX];
	size_t avcc_size;
};

/*
 * Opens the encoder START asks for -- the hardware of its device, else, when
 * allowed, the software one -- and makes its slots, all of them free.
 * Returns 0, ENODEV when no encoder takes it, or ENOMEM and other errno
 * values.
 */
int record_video_open(struct record_video *video, const struct record_start *start, int64_t now_us);

/*
 * Encodes the picture in slot index at time_us, after the last one's, and
 * waits for it.  *freed is a slot the compositor may write again.  Returns 0
 * with *packet (the encoder's until the next call), EAGAIN when the picture
 * gave none, or EIO when the encoder is lost.
 */
int record_video_encode(struct record_video *video, unsigned index, int64_t time_us, struct media_encoded *packet, unsigned *freed);

/* Moves the hardware encoder's quantizer once a second. */
void record_video_step(struct record_video *video, int64_t now_us);

/* Closes the encoder and frees the slots. */
void record_video_close(struct record_video *video);

#endif

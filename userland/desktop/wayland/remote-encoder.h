/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The encoder of a picture sent to a remote display (a headless session's or
 * an extended display's): the hardware H.264 encoder when the machine has one,
 * else libmedia's software encoder, which also takes over when the hardware
 * fails.  One is used by one thread at a time.
 */

#ifndef KWL_REMOTE_ENCODER_H
#define KWL_REMOTE_ENCODER_H

#include "userland/desktop/libmedia/media-encoder.h"

#include <stddef.h>
#include <stdint.h>

/*
 * An encoder and the NV12 picture it is given.  Cleared to zero before the
 * first open.
 *
 * picture holds width by height luma samples, then the interleaved CbCr rows,
 * without padding: picture_bytes in all.  hardware is 1 while the open encoder
 * is a hardware one.  hardware_refused is 1 once the hardware is not to be
 * tried again; it outlives a close.  sent is 1 once this encoder took a
 * picture, last_us that picture's time.
 */
struct kwl_remote_encoder {
	struct media_encoder *encoder;
	const char *name;
	uint8_t *picture;
	size_t picture_bytes;
	uint32_t width;
	uint32_t height;
	int hardware;
	int hardware_refused;
	int sent;
	int64_t last_us;
};

/*
 * Opens an encoder for pictures of width by height (both even) and makes the
 * NV12 picture.  name ("RDP", "NETDISP") is what the log calls it and stays
 * the caller's.  Returns 0; ENOMEM; or EIO when no encoder opened.  On an error
 * nothing is left open.
 */
int kwl_remote_encoder_open(struct kwl_remote_encoder *remote, const char *name, uint32_t width, uint32_t height);

/*
 * Converts a picture of 4 bytes a pixel, rows packed, into remote->picture:
 * BT.709 in full range, the chroma the rounded mean of 2 by 2 pixels.  is_rgba
 * is nonzero for R first, zero for B first.  The encoder's stream says so.
 */
void kwl_remote_encoder_load(struct kwl_remote_encoder *remote, const uint8_t *pixels, int is_rgba);

/*
 * Hashes every sample of remote->picture, luma and chroma, to tell whether it
 * changed.  A change within one 8 byte word always gives another hash.
 */
uint64_t kwl_remote_encoder_hash(const struct kwl_remote_encoder *remote);

/*
 * Encodes remote->picture and waits for its packet, which stays valid until
 * the next call.  flags are MEDIA_ENCODE_FORCE_KEY and
 * MEDIA_ENCODE_HIGH_QUALITY.  A hardware encoder that fails is replaced by the
 * software one within the call.  Returns 0 and *packet (never empty), or an
 * errno value when the software encoder failed too; the next call opens it
 * again.
 */
int kwl_remote_encoder_encode(struct kwl_remote_encoder *remote, int64_t time_us, unsigned flags, struct media_encoded *packet);

/* Closes the encoder and frees the picture.  Closing one that is not open is allowed. */
void kwl_remote_encoder_close(struct kwl_remote_encoder *remote);

#endif

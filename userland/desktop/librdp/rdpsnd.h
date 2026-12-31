/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sound output of MS-RDPEA as it runs over the dynamic channel
 * AUDIO_PLAYBACK_DVC: whole messages in and out, and the state of one
 * channel.  The caller owns the channel that carries them.
 */

#ifndef LIBRDP_RDPSND_H
#define LIBRDP_RDPSND_H

#include "rdp-internal.h"

/*
 * What the sound asks of its owner: sending a message on the channel, and the
 * format, the blocks and the end of what the server plays.  send returns
 * RDP_OK or why the channel failed.
 */
struct rdp_snd_ops {
	int (*send)(void *ctx, const uint8_t *msg, size_t len);
	void (*format)(void *ctx, uint32_t rate, uint32_t channels);
	void (*data)(void *ctx, const uint8_t *pcm, size_t len, uint16_t stamp, uint8_t block);
	void (*close)(void *ctx);
};

/*
 * One channel's sound state.  Its only memory is the block being gathered, so
 * rdp_snd_close must run before the structure that holds it goes away.
 */
struct rdp_snd {
	const struct rdp_snd_ops *ops;
	void *ctx;
	int started;		/* on_audio_format was told, and no close since. */
	uint32_t channels;	/* Of the format taken. */
	int answered;		/* The formats were answered. */
	int wave_next;		/* A WaveInfo came: the next message is its Wave. */
	uint16_t wave_format;
	uint16_t wave_stamp;
	uint8_t wave_block;
	uint8_t wave_head[4];
	size_t wave_rest;	/* The bytes the Wave must hold after its pad. */
	struct rdp_buf wave;
};

void rdp_snd_init(struct rdp_snd *snd, const struct rdp_snd_ops *ops, void *ctx);
int rdp_snd_feed(struct rdp_snd *snd, const uint8_t *msg, size_t len);
/* Tells the server a block was played. */
int rdp_snd_confirm(struct rdp_snd *snd, uint16_t stamp, uint8_t block);
/* The channel is gone: tells close when sound had started, and forgets the channel's state. */
void rdp_snd_close(struct rdp_snd *snd);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text clipboard of MS-RDPECLIP: whole messages in and out, and the state
 * of one side.  The caller owns the static channel that carries them.
 */

#ifndef LIBRDP_CLIPRDR_H
#define LIBRDP_CLIPRDR_H

#include "rdp-internal.h"

/* The longest message taken from the channel: its header and 8 MiB of data. */
#define RDP_CLIP_MESSAGE_MAX	(8U * 1024U * 1024U + 8U)

/*
 * What the clipboard asks of its owner: sending a message on the channel, and
 * what the other side did.  send returns RDP_OK or why the channel failed.
 */
struct rdp_clip_ops {
	int (*send)(void *ctx, const uint8_t *msg, size_t len);
	void (*ready)(void *ctx);
	void (*offer)(void *ctx, int has_text);
	void (*text)(void *ctx, const char *text, size_t len);
	void (*request)(void *ctx);
};

/*
 * One side's clipboard state for one connection.  It holds no memory of its
 * own, so it lives and dies with the structure that holds it.
 */
struct rdp_clip {
	const struct rdp_clip_ops *ops;
	void *ctx;
	int server;		/* The server's side: it sends the start, and the client's first list makes it ready. */
	int peer_caps;		/* The other side's capabilities came. */
	int long_names;		/* Both sides use long format names. */
	int ready;		/* The initialization is done: formats may be listed. */
	int local_text;		/* This side holds text to offer. */
	int asked;		/* A request of ours waits for its answer. */
	int again;		/* That answer is old: ask once more. */
	unsigned wanted;	/* The other side's requests not answered. */
};

void rdp_clip_init(struct rdp_clip *clip, const struct rdp_clip_ops *ops, void *ctx);
/* The server's start: its capabilities and the monitor ready message. */
int rdp_clip_start(struct rdp_clip *clip);
/* cut: the message was longer than what was kept of it. */
int rdp_clip_feed(struct rdp_clip *clip, const uint8_t *msg, size_t len, int cut);
int rdp_clip_offer(struct rdp_clip *clip, int has_text);
int rdp_clip_request(struct rdp_clip *clip);
int rdp_clip_send(struct rdp_clip *clip, const char *text, size_t len);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of the WebSocket protocol (RFC 6455 5): reading what a server
 * sends into whole messages and control frames, and writing what a client
 * sends.  This layer knows nothing of the connection that carries them.
 */

#ifndef LIBBROWSER_NET_WS_H
#define LIBBROWSER_NET_WS_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/* The opcodes. */
#define WS_CONTINUATION		0
#define WS_TEXT			1
#define WS_BINARY		2
#define WS_CLOSE		8
#define WS_PING			9
#define WS_PONG			10

/* One whole message or control frame, borrowed until the next feed; op is -1 for none. */
struct ws_item {
	int op;
	const unsigned char *bytes;
	size_t length;
};

/*
 * What is read so far of a server's frames: the head of the one being read
 * (and how long it is), its opcode, FIN bit and the bytes still to come, the
 * message being put together of its fragments, the control frame being read,
 * and, after a failure, the close code and reason it calls for (quiet: the
 * reason is for the console only and is not sent).  Zeroed memory is a new
 * reader.
 */
struct ws_reader {
	unsigned char head[14];
	size_t head_used;
	size_t head_need;
	int body;
	int fin;
	int op;
	uint64_t left;
	int in_message;
	int message_op;
	struct wb_buffer message;
	unsigned char control[125];
	size_t control_used;
	int code;
	int quiet;
	char reason[64];
};

/*
 * ws_reader_feed: reads bytes until one message or control frame is whole
 * (item holds it) or all are used (item->op is -1); *used is how many it
 * took.  Returns 0, ENOMEM, or EPROTO (reader->code and reason say why).
 * ws_reader_release: frees what a reader holds.
 * ws_frame: appends one masked frame of a message or control frame to out,
 * with a key of random bytes.  Returns 0, ENOMEM, or why no key was made.
 */
int ws_reader_feed(struct ws_reader *reader, const unsigned char *bytes, size_t length, size_t *used, struct ws_item *item);
void ws_reader_release(struct ws_reader *reader);
int ws_frame(int op, const unsigned char *bytes, size_t length, struct wb_buffer *out);

#endif

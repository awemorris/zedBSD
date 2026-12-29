/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of the WebSocket protocol (RFC 6455 5).
 *
 * A reader takes the bytes a server sends, in pieces of any size, and gives
 * whole messages (their fragments put together) and control frames.  A frame
 * that breaks the protocol fails the reader with the close code and reason
 * it calls for (RFC 6455 7.4).  A message longer than
 * NET_SOCKET_MESSAGE_MAX fails before its bytes are kept.
 */

#include "net/ws.h"
#include "net/net.h"
#include "base/os-system.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The close codes of the failures (RFC 6455 7.4.1). */
#define WS_PROTOCOL_ERROR	1002
#define WS_TOO_BIG		1009

static int ws_head(struct ws_reader *reader);
static int ws_length(struct ws_reader *reader);
static int ws_complete(struct ws_reader *reader, struct ws_item *item);
static int ws_close_judge(struct ws_reader *reader);
static int ws_refuse(struct ws_reader *reader, int code, const char *reason, int quiet);
static int ws_utf8_valid(const unsigned char *bytes, size_t length);

/* Reads until one message or control frame is whole, or all the bytes are used. */
int
ws_reader_feed(
	struct ws_reader *reader,
	const unsigned char *bytes,
	size_t length,
	size_t *used,
	struct ws_item *item)
{
	size_t at;
	size_t take;
	int error;

	/* Nothing is whole yet. */
	item->op = -1;
	item->bytes = NULL;
	item->length = 0;

	/* The head a byte at a time, then the payload as it comes. */
	at = 0;
	for (;;) {
		if (!reader->body) {
			if (at == length)
				break;
			reader->head[reader->head_used] = bytes[at];
			reader->head_used++;
			at++;

			/* The first two bytes say what the frame is and how long its head is. */
			if (reader->head_used == 2U) {
				error = ws_head(reader);
				if (error != 0)
					return error;
			}
			if (reader->head_used >= 2U && reader->head_used == reader->head_need) {
				error = ws_length(reader);
				if (error != 0)
					return error;
			}
			continue;
		}

		/* The payload goes to the control frame or the message. */
		if (reader->left != 0) {
			if (at == length)
				break;
			take = length - at;
			if (reader->left < (uint64_t)take)
				take = (size_t)reader->left;
			if (reader->op >= WS_CLOSE) {
				memcpy(reader->control + reader->control_used, bytes + at, take);
				reader->control_used += take;
			} else {
				error = wb_buffer_append(&reader->message, bytes + at, take);
				if (error != 0)
					return error;
			}
			reader->left -= (uint64_t)take;
			at += take;
			continue;
		}

		/* The frame is whole. */
		reader->body = 0;
		reader->head_used = 0;
		error = ws_complete(reader, item);
		if (error != 0)
			return error;
		if (item->op >= 0)
			break;
	}

	/* Succeeded: what was taken, and what became whole. */
	*used = at;
	return 0;
}

/* Frees what a reader holds. */
void
ws_reader_release(
	struct ws_reader *reader)
{
	/* The message being put together. */
	wb_buffer_release(&reader->message);
}

/* Appends one masked frame of a message or control frame to out. */
int
ws_frame(
	int op,
	const unsigned char *bytes,
	size_t length,
	struct wb_buffer *out)
{
	unsigned char head[14];
	unsigned char key[4];
	size_t size;
	size_t index;
	size_t at;
	int error;

	/* The key, which the server cannot predict (RFC 6455 5.3). */
	error = wb_os_random(key, sizeof(key));
	if (error != 0)
		return error;

	/* A whole frame, with the shortest form of its length and the mask bit. */
	head[0] = (unsigned char)(0x80 | op);
	if (length < 126U) {
		head[1] = (unsigned char)(0x80U | length);
		size = 2U;
	} else if (length <= 0xffffU) {
		head[1] = 0x80U | 126U;
		head[2] = (unsigned char)(length >> 8);
		head[3] = (unsigned char)length;
		size = 4U;
	} else {
		head[1] = 0x80U | 127U;
		for (index = 0; index < 8U; index++)
			head[2U + index] = (unsigned char)((uint64_t)length >> (56U - 8U * index));
		size = 10U;
	}
	memcpy(head + size, key, sizeof(key));
	size += sizeof(key);

	/* The head, then the payload, which is masked where it lies. */
	error = wb_buffer_append(out, head, size);
	if (error == 0 && length != 0)
		error = wb_buffer_append(out, bytes, length);
	if (error != 0)
		return error;
	at = out->length - length;
	for (index = 0; index < length; index++)
		out->data[at + index] ^= key[index & 3U];

	/* Succeeded: the frame is at the end of out. */
	return 0;
}

/* Judges the first two bytes of a frame and finds how long its head is (RFC 6455 5.2). */
static int
ws_head(
	struct ws_reader *reader)
{
	unsigned first;
	unsigned second;
	unsigned op;
	unsigned short_length;
	int fin;

	/* The bits and the opcode. */
	first = reader->head[0];
	second = reader->head[1];
	op = first & 15U;
	short_length = second & 127U;
	fin = (first & 0x80U) != 0;
	if ((first & 0x70U) != 0)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Invalid reserved bit", 0);
	if ((second & 0x80U) != 0)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Masked frame from server", 0);
	if ((op > WS_BINARY && op < WS_CLOSE) || op > WS_PONG)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Unknown opcode", 0);

	/* A control frame is small and whole; a message's fragments come in order. */
	if (op >= WS_CLOSE) {
		if (short_length > 125U || !fin)
			return ws_refuse(reader, WS_PROTOCOL_ERROR, "WebSocket Protocol Error", 0);
	} else if (op == WS_CONTINUATION) {
		if (!reader->in_message)
			return ws_refuse(reader, WS_PROTOCOL_ERROR, "Unexpected continuation", 0);
	} else if (reader->in_message) {
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Previous data frame unfinished", 0);
	}

	/* The head's length: the extended length follows for 126 and 127. */
	reader->head_need = 2U;
	if (short_length == 126U)
		reader->head_need = 4U;
	if (short_length == 127U)
		reader->head_need = 10U;

	/* Succeeded: the head can be taken. */
	return 0;
}

/* Reads the length of a frame whose head is whole, and makes ready for its payload. */
static int
ws_length(
	struct ws_reader *reader)
{
	uint64_t size;
	size_t index;

	/* The length, in the shortest form it could take. */
	size = reader->head[1] & 127U;
	if (reader->head_need > 2U) {
		size = 0;
		for (index = 2U; index < reader->head_need; index++)
			size = (size << 8) | reader->head[index];
		if (reader->head_need == 4U && size < 126U)
			return ws_refuse(reader, WS_PROTOCOL_ERROR, "WebSocket Protocol Error", 0);
		if (reader->head_need == 10U && ((reader->head[2] & 0x80U) != 0 || size < 65536U))
			return ws_refuse(reader, WS_PROTOCOL_ERROR, "WebSocket Protocol Error", 0);
	}
	reader->fin = (reader->head[0] & 0x80U) != 0;
	reader->op = (int)(reader->head[0] & 15U);

	/* A control frame starts afresh; a message starts at its first frame and may not grow past the most. */
	if (reader->op >= WS_CLOSE) {
		reader->control_used = 0;
	} else {
		if (reader->op != WS_CONTINUATION) {
			reader->message_op = reader->op;
			reader->in_message = 1;
			wb_buffer_clear(&reader->message);
		}
		if (size > (uint64_t)(NET_SOCKET_MESSAGE_MAX - reader->message.length))
			return ws_refuse(reader, WS_TOO_BIG, "Message too big", 0);
	}
	reader->left = size;
	reader->body = 1;

	/* Succeeded: the payload follows. */
	return 0;
}

/* Gives what a whole frame completes: a control frame, a whole message, or nothing yet. */
static int
ws_complete(
	struct ws_reader *reader,
	struct ws_item *item)
{
	int valid;
	int error;

	/* A control frame stands alone. */
	if (reader->op >= WS_CLOSE) {
		if (reader->op == WS_CLOSE) {
			error = ws_close_judge(reader);
			if (error != 0)
				return error;
		}
		item->op = reader->op;
		item->bytes = reader->control;
		item->length = reader->control_used;
		return 0;
	}

	/* A message is whole at its last fragment, and a text one must then be UTF-8. */
	if (!reader->fin)
		return 0;
	reader->in_message = 0;
	if (reader->message_op == WS_TEXT) {
		valid = ws_utf8_valid(reader->message.data, reader->message.length);
		if (!valid)
			return ws_refuse(reader, WS_PROTOCOL_ERROR, "Invalid UTF-8 in text frame", 0);
	}
	item->op = reader->message_op;
	item->bytes = reader->message.data;
	item->length = reader->message.length;

	/* Succeeded: the message is whole. */
	return 0;
}

/* Judges the payload of a close frame: none, or a code that may be sent and a UTF-8 reason (RFC 6455 5.5.1). */
static int
ws_close_judge(
	struct ws_reader *reader)
{
	int code;
	int valid;

	/* No payload has nothing to judge. */
	if (reader->control_used == 0)
		return 0;

	/* A lone byte is not a code, and some codes are never sent. */
	if (reader->control_used == 1U)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Invalid close frame", 1);
	code = (reader->control[0] << 8) | reader->control[1];
	if (code == 1005 || code == 1006 || code == 1015)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Invalid close frame", 1);

	/* The reason. */
	valid = ws_utf8_valid(reader->control + 2, reader->control_used - 2U);
	if (!valid)
		return ws_refuse(reader, WS_PROTOCOL_ERROR, "Invalid UTF-8 in Close frame", 0);

	/* Succeeded: the frame may be answered. */
	return 0;
}

/* Keeps why the reader failed; EPROTO. */
static int
ws_refuse(
	struct ws_reader *reader,
	int code,
	const char *reason,
	int quiet)
{
	/* The code to close with and the reason. */
	reader->code = code;
	reader->quiet = quiet;
	snprintf(reader->reason, sizeof(reader->reason), "%s", reason);

	/* The protocol was broken. */
	return EPROTO;
}

/* Tells whether bytes are UTF-8 from first to last. */
static int
ws_utf8_valid(
	const unsigned char *bytes,
	size_t length)
{
	size_t at;
	size_t used;
	uint32_t code_point;
	int real;

	/* Each character; a replacement character is an error unless the bytes spell it. */
	for (at = 0; at < length; at += used) {
		used = wb_utf8_decode(bytes + at, length - at, &code_point);
		if (code_point != WB_REPLACEMENT)
			continue;
		real = used == 3U && bytes[at] == 0xefU && bytes[at + 1U] == 0xbfU && bytes[at + 2U] == 0xbdU;
		if (!real)
			return 0;
	}

	/* All of it is well formed. */
	return 1;
}

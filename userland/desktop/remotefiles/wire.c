/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The framing between the parent and a child (wire.h).  An answer to a
 * question carries a password, so every buffer of this file wipes a byte as
 * soon as it has been sent or taken, and no buffer grows by a call that would
 * leave an unwiped copy behind.
 */

#include "userland/desktop/remotefiles/wire.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* "RFW1" as it stands in a header. */
#define WIRE_MAGIC		0x31574652U

/* The version of the header. */
#define WIRE_VERSION		1U

/* The bytes of one header. */
#define WIRE_HEADER_SIZE	16U

/* The room for what has arrived: one whole message of the largest size. */
#define WIRE_IN_SIZE		(WIRE_HEADER_SIZE + RF_WIRE_PAYLOAD_MOST)

/* The room for the text of one message as it is written, with the newline and the NUL. */
#define WIRE_TEXT_SIZE		(RF_WIRE_PAYLOAD_MOST + 2U)

/* The most that waits to be written before a send is refused. */
#define WIRE_OUT_MOST		(512U * 1024U)

/*
 * One end of the socket.  It is owned by the one thread that steps it; in and
 * out hold what has arrived and is not taken, and what is not yet written.
 */
struct rf_wire {
	int descriptor;
	int ended;			/* 0, EPIPE or EPROTO */
	unsigned char *in;		/* WIRE_IN_SIZE bytes */
	size_t in_used;
	unsigned char *out;
	size_t out_used;
	size_t out_size;
	char *text;			/* WIRE_TEXT_SIZE bytes, wiped after each send */
};

static int wire_write_text(struct rf_wire *wire, const struct mj_value *body, size_t *length);
static int wire_make_room(struct rf_wire *wire, size_t need);
static void wire_read(struct rf_wire *wire);
static void wire_flush(struct rf_wire *wire);
static int wire_check(const struct rf_wire *wire);
static int wire_header_fine(const unsigned char *header);
static uint32_t wire_get16(const unsigned char *bytes);
static uint32_t wire_get32(const unsigned char *bytes);
static void wire_put16(unsigned char *bytes, uint32_t value);
static void wire_put32(unsigned char *bytes, uint32_t value);

/*
 * Makes an end of the wire on a stream socket, which it owns from now on.
 */
int
rf_wire_open(
	int descriptor,
	struct rf_wire **wire)
{
	struct rf_wire *made;
	int flags;
	int status;

	/* A step must never wait for the other end. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return errno;
	status = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (status < 0)
		return errno;

	/* Makes the end. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->descriptor = descriptor;

	/* Makes the room for what arrives. */
	made->in = malloc(WIRE_IN_SIZE);
	if (made->in == NULL) {
		free(made);
		return ENOMEM;
	}

	/* Makes the room for the text of a message that is sent. */
	made->text = malloc(WIRE_TEXT_SIZE);
	if (made->text == NULL) {
		free(made->in);
		free(made);
		return ENOMEM;
	}

	*wire = made;

	/* Succeeded: the descriptor is the wire's. */
	return 0;
}

/*
 * Wipes the buffers and closes the socket.
 */
void
rf_wire_close(
	struct rf_wire *wire)
{
	/* Nothing was made. */
	if (wire == NULL)
		return;

	/* Leaves no byte of a message behind. */
	explicit_bzero(wire->in, WIRE_IN_SIZE);
	explicit_bzero(wire->text, WIRE_TEXT_SIZE);
	if (wire->out != NULL)
		explicit_bzero(wire->out, wire->out_size);

	/* Lets go of everything. */
	(void)close(wire->descriptor);
	free(wire->in);
	free(wire->text);
	free(wire->out);
	free(wire);
}

/*
 * Queues one message.
 */
int
rf_wire_send(
	struct rf_wire *wire,
	unsigned op,
	const struct mj_value *body,
	int secret)
{
	unsigned char *header;
	size_t length;
	int error;

	/* Every message is wiped once it is sent, so a secret one needs no more. */
	(void)secret;

	/* Nothing more goes into an ended wire. */
	if (wire->ended != 0)
		return wire->ended;

	/* Writes the text of the body. */
	length = 0U;
	error = wire_write_text(wire, body, &length);
	if (error != 0) {
		explicit_bzero(wire->text, WIRE_TEXT_SIZE);
		return error;
	}

	/* Makes room for the header and the text behind what waits. */
	error = wire_make_room(wire, WIRE_HEADER_SIZE + length);
	if (error != 0) {
		explicit_bzero(wire->text, WIRE_TEXT_SIZE);
		return error;
	}

	/* The header, and the text after it. */
	header = wire->out + wire->out_used;
	wire_put32(header, WIRE_MAGIC);
	wire_put16(header + 4, WIRE_VERSION);
	wire_put16(header + 6, (uint32_t)op);
	wire_put32(header + 8, (uint32_t)length);
	wire_put32(header + 12, 0U);
	memcpy(header + WIRE_HEADER_SIZE, wire->text, length);
	wire->out_used += WIRE_HEADER_SIZE + length;

	/* The text now waits in out alone. */
	explicit_bzero(wire->text, WIRE_TEXT_SIZE);

	/* Succeeded: the next steps write it. */
	return 0;
}

/*
 * Reads what arrived and writes what waits, without waiting.
 */
int
rf_wire_step(
	struct rf_wire *wire,
	short revents)
{
	int error;

	/* An ended wire stays ended. */
	if (wire->ended != 0)
		return wire->ended;

	/* Reads first, so that what came before a close is not lost. */
	if ((revents & (POLLIN | POLLHUP | POLLERR)) != 0)
		wire_read(wire);

	/* Writes what waits. */
	if (wire->ended == 0)
		wire_flush(wire);

	/* A header that is not one breaks the wire for good. */
	error = wire_check(wire);
	if (error != 0)
		wire->ended = error;

	/* Reports why the wire ended, if it did. */
	if (wire->ended != 0)
		return wire->ended;

	/* Succeeded: the wire goes on. */
	return 0;
}

/*
 * Takes the oldest whole message out of what has arrived.
 */
int
rf_wire_take(
	struct rf_wire *wire,
	unsigned *op,
	char **json,
	size_t *length)
{
	char *copy;
	size_t payload;
	size_t frame;
	size_t rest;
	int fine;

	/* A whole header first. */
	if (wire->in_used < WIRE_HEADER_SIZE)
		return 0;
	fine = wire_header_fine(wire->in);
	if (fine == 0)
		return 0;

	/* Then the whole text. */
	payload = wire_get32(wire->in + 8);
	frame = WIRE_HEADER_SIZE + payload;
	if (wire->in_used < frame)
		return 0;

	/* Copies the text out, with a NUL; without memory the message waits. */
	copy = malloc(payload + 1U);
	if (copy == NULL)
		return 0;
	memcpy(copy, wire->in + WIRE_HEADER_SIZE, payload);
	copy[payload] = '\0';
	*op = wire_get16(wire->in + 6);

	/* Wipes the message and brings the rest forward, leaving no copy of it behind. */
	rest = wire->in_used - frame;
	explicit_bzero(wire->in, frame);
	memmove(wire->in, wire->in + frame, rest);
	explicit_bzero(wire->in + rest, frame);
	wire->in_used = rest;

	*json = copy;
	*length = payload;

	/* Succeeded: one message is the caller's. */
	return 1;
}

/*
 * Gives the socket, for poll.
 */
int
rf_wire_descriptor(
	const struct rf_wire *wire)
{
	/* The socket of this end. */
	return wire->descriptor;
}

/*
 * Gives the events a poll of the socket is to wait for.
 */
short
rf_wire_wants(
	const struct rf_wire *wire)
{
	short events;

	/* What the other end says is always waited for. */
	events = POLLIN;
	if (wire->out_used != 0U)
		events = (short)(POLLIN | POLLOUT);

	/* The events. */
	return events;
}

/* Writes the body as JSON text into wire->text; no other copy of it is kept. */
static int
wire_write_text(
	struct rf_wire *wire,
	const struct mj_value *body,
	size_t *length)
{
	FILE *stream;
	long end;
	int status;
	int error;

	/* No body is an empty object. */
	if (body == NULL) {
		memcpy(wire->text, "{}", 2U);
		*length = 2U;
		return 0;
	}

	/* A stream on the room of the wire, unbuffered so that stdio keeps no copy. */
	stream = fmemopen(wire->text, WIRE_TEXT_SIZE, "w");
	if (stream == NULL)
		return errno;
	status = setvbuf(stream, NULL, _IONBF, 0U);
	if (status != 0) {
		(void)fclose(stream);
		return ENOMEM;
	}

	/* Writes the tree. */
	error = mj_write(stream, body);
	end = ftell(stream);
	status = fclose(stream);
	if (end < 0)
		return EIO;

	/* A text that filled the room did not fit. */
	if ((size_t)end > RF_WIRE_PAYLOAD_MOST)
		return EMSGSIZE;
	if (error != 0)
		return error;
	if (status != 0)
		return EIO;

	*length = (size_t)end;

	/* Succeeded. */
	return 0;
}

/* Makes out large enough for need more bytes, wiping the room that is left. */
static int
wire_make_room(
	struct rf_wire *wire,
	size_t need)
{
	unsigned char *larger;
	size_t size;

	/* Too much waiting means the other end does not read. */
	if (need > WIRE_OUT_MOST || wire->out_used > WIRE_OUT_MOST - need)
		return ENOBUFS;

	/* It already fits. */
	if (wire->out_used + need <= wire->out_size)
		return 0;

	/* Doubles until it fits. */
	size = 4096U;
	while (size < wire->out_used + need)
		size *= 2U;

	/* Copies by hand, because realloc would leave the old bytes where they were. */
	larger = malloc(size);
	if (larger == NULL)
		return ENOMEM;
	if (wire->out_used != 0U)
		memcpy(larger, wire->out, wire->out_used);
	if (wire->out != NULL)
		explicit_bzero(wire->out, wire->out_size);
	free(wire->out);
	wire->out = larger;
	wire->out_size = size;

	/* Succeeded. */
	return 0;
}

/* Reads as much as there is and room for; the other end's close ends the wire. */
static void
wire_read(
	struct rf_wire *wire)
{
	ssize_t count;

	/* One read after another until nothing is left. */
	while (wire->in_used < WIRE_IN_SIZE) {
		count = recv(wire->descriptor, wire->in + wire->in_used, WIRE_IN_SIZE - wire->in_used, 0);
		if (count > 0) {
			wire->in_used += (size_t)count;
			continue;
		}

		/* A close, an interrupted call, or nothing there. */
		if (count == 0) {
			wire->ended = EPIPE;
		} else if (errno == EINTR) {
			continue;
		} else if (errno != EAGAIN && errno != EWOULDBLOCK) {
			wire->ended = EPIPE;
		}

		break;
	}
}

/* Writes what waits, wiping each byte once it is gone. */
static void
wire_flush(
	struct rf_wire *wire)
{
	ssize_t count;
	size_t rest;

	/* One write after another until the socket is full or nothing waits. */
	while (wire->out_used != 0U) {
		count = send(wire->descriptor, wire->out, wire->out_used, MSG_NOSIGNAL);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			if (errno != EAGAIN && errno != EWOULDBLOCK)
				wire->ended = EPIPE;
			break;
		}

		/* Brings the rest forward and wipes what was sent. */
		rest = wire->out_used - (size_t)count;
		memmove(wire->out, wire->out + count, rest);
		explicit_bzero(wire->out + rest, (size_t)count);
		wire->out_used = rest;
	}
}

/* Looks at every whole header that waits; 0 or EPROTO. */
static int
wire_check(
	const struct rf_wire *wire)
{
	size_t at;
	size_t payload;
	int fine;

	/* One message after another, up to the first one that is not whole. */
	at = 0U;
	while (wire->in_used - at >= WIRE_HEADER_SIZE) {
		fine = wire_header_fine(wire->in + at);
		if (fine == 0)
			return EPROTO;

		/* The next header is after this message's text. */
		payload = wire_get32(wire->in + at + 8);
		if (wire->in_used - at - WIRE_HEADER_SIZE < payload)
			break;
		at += WIRE_HEADER_SIZE + payload;
	}

	/* Succeeded: every header is one. */
	return 0;
}

/* Tells whether a header is one of this version with a length that may come. */
static int
wire_header_fine(
	const unsigned char *header)
{
	uint32_t magic;
	uint32_t version;
	uint32_t length;

	/* The magic and the version. */
	magic = wire_get32(header);
	version = wire_get16(header + 4);
	if (magic != WIRE_MAGIC || version != WIRE_VERSION)
		return 0;

	/* A longer text than the largest one is not read. */
	length = wire_get32(header + 8);
	if (length > RF_WIRE_PAYLOAD_MOST)
		return 0;

	/* The header is one. */
	return 1;
}

/* Reads two bytes, the low one first. */
static uint32_t
wire_get16(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The low byte and the high one. */
	value = (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);

	/* The number. */
	return value;
}

/* Reads four bytes, the lowest first. */
static uint32_t
wire_get32(
	const unsigned char *bytes)
{
	uint32_t value;

	/* The bytes from the lowest to the highest. */
	value = (uint32_t)bytes[0] |
		((uint32_t)bytes[1] << 8) |
		((uint32_t)bytes[2] << 16) |
		((uint32_t)bytes[3] << 24);

	/* The number. */
	return value;
}

/* Writes two bytes, the low one first. */
static void
wire_put16(
	unsigned char *bytes,
	uint32_t value)
{
	/* The low byte and the high one. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
}

/* Writes four bytes, the lowest first. */
static void
wire_put32(
	unsigned char *bytes,
	uint32_t value)
{
	/* The bytes from the lowest to the highest. */
	bytes[0] = (unsigned char)(value & 0xffU);
	bytes[1] = (unsigned char)((value >> 8) & 0xffU);
	bytes[2] = (unsigned char)((value >> 16) & 0xffU);
	bytes[3] = (unsigned char)((value >> 24) & 0xffU);
}

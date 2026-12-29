/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The calls of <keiland/keiland_secret.h>.  Each connects to the account
 * daemon, sends one request and waits for its answer, all within 5 seconds.
 */

#include "connection.h"

#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

/* The time a whole call may take, in milliseconds. */
#define SECRET_WAIT_MS		5000

/* How long between two tries to connect, in milliseconds. */
#define SECRET_RETRY_MS		100

/* The room of a request or its answer: a label and a named secret. */
#define SECRET_ROOM		16384U

/* The request number of the one request of a connection. */
#define SECRET_REQUEST		1U

static int check_request(const unsigned char *frame, size_t length, uint16_t op);
static int exchange(unsigned char *buffer, size_t length, struct acp_header *header);
static int connect_until(int *descriptor, int64_t deadline);
static int send_until(int descriptor, const unsigned char *bytes, size_t length, int64_t deadline);
static int receive_until(int descriptor, unsigned char *buffer, struct acp_header *header, int64_t deadline);
static int ready_until(int descriptor, short events, int64_t deadline);
static int status_of(const unsigned char *body, size_t length, uint32_t *number);
static int error_of(uint32_t number);
static int find(const unsigned char *body, size_t length, uint16_t tag, struct acp_item *item);
static void release(unsigned char *buffer);

/*
 * Keeps a secret of the user under a label.
 */
int
kl_secret_save(
	const char *label,
	const void *secret,
	size_t size)
{
	struct acp_writer writer;
	struct acp_header header;
	unsigned char *buffer;
	uint32_t number;
	size_t length;
	int error;

	/* A label and 1 to KL_SECRET_SIZE_MAX bytes. */
	if (label == NULL || secret == NULL || size == 0 || size > KL_SECRET_SIZE_MAX)
		return EINVAL;

	/* The request. */
	buffer = malloc(SECRET_ROOM);
	if (buffer == NULL)
		return ENOMEM;
	acp_begin(&writer, buffer, SECRET_ROOM, ACP_OP_SECRET_SAVE, SECRET_REQUEST);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	acp_put_bytes(&writer, ACP_TAG_SECRET, secret, size);
	length = acp_end(&writer);
	error = check_request(buffer, length, ACP_OP_SECRET_SAVE);
	if (error != 0) {
		release(buffer);
		return error;
	}

	/* Its answer: an END with the protocol's error number. */
	error = exchange(buffer, length, &header);
	if (error == 0) {
		if (header.op != ACP_OP_END) {
			error = EIO;
		} else {
			error = status_of(buffer + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE, &number);
			if (error == 0)
				error = error_of(number);
		}
	}

	release(buffer);
	if (error != 0)
		return error;

	/* Succeeded: the secret is kept. */
	return 0;
}

/*
 * Copies the secret under a label.
 */
int
kl_secret_load(
	const char *label,
	void *secret,
	size_t *size)
{
	struct acp_writer writer;
	struct acp_header header;
	struct acp_item item;
	unsigned char *buffer;
	const unsigned char *body;
	uint32_t number;
	size_t length;
	size_t room;
	int found;
	int error;

	/* A label, a buffer and its room. */
	if (label == NULL || secret == NULL || size == NULL)
		return EINVAL;

	/* The request. */
	buffer = malloc(SECRET_ROOM);
	if (buffer == NULL)
		return ENOMEM;
	acp_begin(&writer, buffer, SECRET_ROOM, ACP_OP_SECRET_LOAD, SECRET_REQUEST);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	length = acp_end(&writer);
	error = check_request(buffer, length, ACP_OP_SECRET_LOAD);
	if (error != 0) {
		release(buffer);
		return error;
	}

	/* The answer: the secret, or an END saying why not. */
	error = exchange(buffer, length, &header);
	if (error != 0) {
		release(buffer);
		return error;
	}

	body = buffer + ACP_HEADER_SIZE;
	length = header.length - ACP_HEADER_SIZE;
	error = status_of(body, length, &number);
	if (error == 0)
		error = error_of(number);

	/* Only SECRET carries the bytes; an END without an error brings none. */
	found = 0;
	if (error == 0 && header.op == ACP_OP_SECRET)
		found = find(body, length, ACP_TAG_SECRET, &item);
	if (error == 0 && !found)
		error = EIO;
	if (error != 0) {
		release(buffer);
		return error;
	}

	/* The secret, if the program's buffer holds it; its size either way. */
	room = *size;
	*size = item.length;
	if (item.length > room) {
		release(buffer);
		return ERANGE;
	}

	memcpy(secret, item.data, item.length);
	release(buffer);

	/* Succeeded: the caller has the secret. */
	return 0;
}

/*
 * Removes the secret under a label.
 */
int
kl_secret_erase(
	const char *label)
{
	struct acp_writer writer;
	struct acp_header header;
	unsigned char *buffer;
	uint32_t number;
	size_t length;
	int error;

	/* A label. */
	if (label == NULL)
		return EINVAL;

	/* The request. */
	buffer = malloc(SECRET_ROOM);
	if (buffer == NULL)
		return ENOMEM;
	acp_begin(&writer, buffer, SECRET_ROOM, ACP_OP_SECRET_ERASE, SECRET_REQUEST);
	acp_put_text(&writer, ACP_TAG_LABEL, label);
	length = acp_end(&writer);
	error = check_request(buffer, length, ACP_OP_SECRET_ERASE);
	if (error != 0) {
		release(buffer);
		return error;
	}

	/* Its answer: an END with the protocol's error number. */
	error = exchange(buffer, length, &header);
	if (error == 0) {
		if (header.op != ACP_OP_END) {
			error = EIO;
		} else {
			error = status_of(buffer + ACP_HEADER_SIZE, header.length - ACP_HEADER_SIZE, &number);
			if (error == 0)
				error = error_of(number);
		}
	}

	release(buffer);
	if (error != 0)
		return error;

	/* Succeeded: the label holds nothing. */
	return 0;
}

/* Checks a built request against the protocol: 0 or EINVAL. */
static int
check_request(
	const unsigned char *frame,
	size_t length,
	uint16_t op)
{
	int error;

	/* A value too long for the frame. */
	if (length == 0)
		return EINVAL;

	/* A label of plain UTF-8 within its limit, and a secret within its own. */
	error = acp_check(op, frame + ACP_HEADER_SIZE, length - ACP_HEADER_SIZE);
	if (error != 0)
		return EINVAL;

	/* Succeeded. */
	return 0;
}

/*
 * Sends the request in buffer and reads its answer into it, within the time of
 * a call.
 */
static int
exchange(
	unsigned char *buffer,
	size_t length,
	struct acp_header *header)
{
	int64_t deadline;
	int descriptor;
	int error;

	/* Until when the whole call may take. */
	deadline = keiui_online_now() + SECRET_WAIT_MS;

	/* The daemon, waited for while it starts. */
	error = connect_until(&descriptor, deadline);
	if (error != 0)
		return error;

	/* The request, then the answer. */
	error = send_until(descriptor, buffer, length, deadline);
	if (error == 0)
		error = receive_until(descriptor, buffer, header, deadline);
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded: buffer holds the answer. */
	return 0;
}

/* Connects, trying again while the daemon's socket is not there yet. */
static int
connect_until(
	int *descriptor,
	int64_t deadline)
{
	char path[KEIUI_ONLINE_PATH_SIZE];
	int overridden;
	int status;
	int64_t left;
	int error;

	/* Where the daemon is. */
	keiui_online_socket_path(path, sizeof(path), &overridden);

	/* Each try until one works, a system without a daemon, or the time. */
	for (;;) {
		error = keiui_online_connect(path, overridden, descriptor);
		if (error == 0)
			break;

		/* Only a socket not there yet, a refusal or a full backlog is worth another try. */
		if (error != ENOENT && error != ECONNREFUSED && error != EAGAIN && error != EINTR)
			return EIO;
		if ((error == ENOENT || error == ECONNREFUSED) && !overridden) {
			status = access(KEIUI_ONLINE_DAEMON, F_OK);
			if (status != 0)
				return ENOTSUP;
		}

		/* A short sleep within what is left. */
		left = deadline - keiui_online_now();
		if (left <= 0)
			return ETIMEDOUT;
		if (left > SECRET_RETRY_MS)
			left = SECRET_RETRY_MS;
		(void)poll(NULL, 0, (int)left);
	}

	/* Succeeded. */
	return 0;
}

/* Writes a whole frame before the deadline. */
static int
send_until(
	int descriptor,
	const unsigned char *bytes,
	size_t length,
	int64_t deadline)
{
	ssize_t written;
	size_t done;
	int error;

	/* Writes until all of it is gone. */
	done = 0;
	while (done < length) {
		written = send(descriptor, bytes + done, length - done, MSG_NOSIGNAL);
		if (written >= 0) {
			done += (size_t)written;
			continue;
		}

		if (errno == EINTR)
			continue;
		if (errno != EAGAIN && errno != EWOULDBLOCK)
			return EIO;
		error = ready_until(descriptor, POLLOUT, deadline);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads until the frame that answers the request is in buffer, its header
 * in header.
 */
static int
receive_until(
	int descriptor,
	unsigned char *buffer,
	struct acp_header *header,
	int64_t deadline)
{
	ssize_t got;
	size_t have;
	int error;

	/* Reads frames until the one of the request. */
	have = 0;
	for (;;) {
		/* A whole frame at the front of the buffer. */
		if (have >= ACP_HEADER_SIZE) {
			error = acp_header_read(buffer, header);
			if (error != 0 || header->length > SECRET_ROOM)
				return EIO;
			if (have >= header->length) {
				if (header->request == SECRET_REQUEST)
					break;

				/* A frame of another number is skipped. */
				memmove(buffer, buffer + header->length, have - header->length);
				have -= header->length;
				continue;
			}
		}

		/* More of it, waited for. */
		got = read(descriptor, buffer + have, SECRET_ROOM - have);
		if (got > 0) {
			have += (size_t)got;
			continue;
		}

		if (got == 0)
			return EIO;
		if (errno == EINTR)
			continue;
		if (errno != EAGAIN && errno != EWOULDBLOCK)
			return EIO;
		error = ready_until(descriptor, POLLIN, deadline);
		if (error != 0)
			return error;
	}

	/* Only SECRET and END answer a named secret, and each within the protocol. */
	if (header->op != ACP_OP_SECRET && header->op != ACP_OP_END)
		return EIO;
	error = acp_check(header->op, buffer + ACP_HEADER_SIZE, header->length - ACP_HEADER_SIZE);
	if (error != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

/* Waits for the socket before the deadline: 0, ETIMEDOUT or EIO. */
static int
ready_until(
	int descriptor,
	short events,
	int64_t deadline)
{
	struct pollfd waited;
	int64_t left;
	int status;

	/* Waits again after a signal, with what is left. */
	for (;;) {
		left = deadline - keiui_online_now();
		if (left <= 0)
			return ETIMEDOUT;
		waited.fd = descriptor;
		waited.events = events;
		waited.revents = 0;
		status = poll(&waited, 1, (int)left);
		if (status > 0)
			break;
		if (status < 0 && errno != EINTR)
			return EIO;
	}

	/* Succeeded: ready, or closed, which the next call reports. */
	return 0;
}

/* Reads the protocol's error number of an answer: 0 or EIO when it has none. */
static int
status_of(
	const unsigned char *body,
	size_t length,
	uint32_t *number)
{
	struct acp_item item;
	int found;
	int error;

	/* The ERRNO item. */
	found = find(body, length, ACP_TAG_ERRNO, &item);
	if (!found)
		return EIO;
	error = acp_u32(&item, number);
	if (error != 0)
		return EIO;

	/* Succeeded. */
	return 0;
}

/* The errno of a number of the protocol. */
static int
error_of(
	uint32_t number)
{
	/* The protocol's numbers, not the system's. */
	switch (number) {
	case ACP_ERR_OK:
		return 0;
	case ACP_ERR_ENOENT:
		return ENOENT;
	case ACP_ERR_ENOSPC:
		return ENOSPC;
	case ACP_ERR_EINVAL:
		return EINVAL;
	default:
		return EIO;
	}
}

/* Finds the item of a tag in a body: 1 with it, or 0. */
static int
find(
	const unsigned char *body,
	size_t length,
	uint16_t tag,
	struct acp_item *item)
{
	struct acp_reader reader;
	int found;

	/* Walks the items until the tag or the end. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, item);
		if (found <= 0)
			break;
		if (item->tag == tag)
			return 1;
	}

	/* The body has no such item. */
	return 0;
}

/* Wipes and frees the buffer of a call, which held the secret. */
static void
release(
	unsigned char *buffer)
{
	/* The whole room, then the memory. */
	explicit_bzero(buffer, SECRET_ROOM);
	free(buffer);
}

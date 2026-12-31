/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host tests' stand-in for the node of a chip (device.h): a connection to
 * the UNIX socket TPM_TEST_SOCKET, where tests/passkey-tpm-chip.py serves a
 * false chip.  A connection is a claim.  No device is opened.
 */

#include "userland/base/libsecurity/device.h"

#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef TPM_TEST_SOCKET
#error "TPM_TEST_SOCKET must name the socket of the false chip"
#endif

/* The largest command and response of the false chip. */
#define NODE_MESSAGE_MAX	4096U

/* How much later than asked a command without an answer is given up, as a chip that does not answer a cancel. */
#define NODE_LATE_MS		2000

static int node_connect(int *descriptor);
static int node_read(int descriptor, void *bytes, size_t size);
static int node_write(int descriptor, const void *bytes, size_t size);
static uint64_t node_now_ms(void);
static void node_wait(unsigned milliseconds);
static void node_put_u32(uint8_t *bytes, uint32_t number);
static uint32_t node_get_u32(const uint8_t *bytes);
static int node_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned timeout_ms);

/*
 * Claims the false chip.
 */
int
tpm2_node_open(
	struct tpm2_node *node,
	struct tpm2_device *device,
	unsigned wait_ms)
{
	uint64_t deadline_ms;
	uint64_t now_ms;
	int descriptor;
	int error;

	/* No chip until one is claimed. */
	node->descriptor = -1;
	node->generation = 0U;

	/* Asks again while another connection holds the chip and there is time. */
	deadline_ms = node_now_ms() + wait_ms;
	for (;;) {
		error = node_connect(&descriptor);
		if (error != EBUSY)
			break;
		now_ms = node_now_ms();
		if (now_ms >= deadline_ms)
			break;
		node_wait(TPM2_CLAIM_STEP_MS);
	}
	if (error != 0)
		return error;

	/* The connection and the way through it; nothing is sent before a deadline is set. */
	node->descriptor = descriptor;
	device->transmit = node_transmit;
	device->context = node;
	device->max_command = NODE_MESSAGE_MAX;
	device->max_response = NODE_MESSAGE_MAX;
	device->deadline_ms = 0U;
	return 0;
}

/*
 * Closes the caller's connection.
 */
void
tpm2_node_close(
	struct tpm2_node *node)
{
	if (node->descriptor < 0)
		return;
	(void)close(node->descriptor);
	node->descriptor = -1;
}

/* Connects and reads the claim's errno; ENODEV without a server. */
static int
node_connect(
	int *descriptor)
{
	struct sockaddr_un address;
	uint8_t answer[4];
	int connected;
	int status;
	int error;

	/* A connection to the server's path. */
	connected = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (connected < 0)
		return errno;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	strncpy(address.sun_path, TPM_TEST_SOCKET, sizeof(address.sun_path) - 1U);
	status = connect(connected, (const struct sockaddr *)&address, sizeof(address));
	if (status != 0) {
		(void)close(connected);
		return ENODEV;
	}
	/* The claim's answer. */
	error = node_read(connected, answer, sizeof(answer));
	if (error != 0) {
		(void)close(connected);
		return ENODEV;
	}
	error = (int)node_get_u32(answer);
	if (error != 0) {
		(void)close(connected);
		return error;
	}
	*descriptor = connected;
	return 0;
}

/* Reads all the bytes; EPIPE when the other side ended. */
static int
node_read(
	int descriptor,
	void *bytes,
	size_t size)
{
	uint8_t *place;
	ssize_t got;

	place = bytes;
	while (size != 0U) {
		got = read(descriptor, place, size);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return errno;
		if (got == 0)
			return EPIPE;
		place += got;
		size -= (size_t)got;
	}
	return 0;
}

/* Writes all the bytes. */
static int
node_write(
	int descriptor,
	const void *bytes,
	size_t size)
{
	const uint8_t *place;
	ssize_t written;

	place = bytes;
	while (size != 0U) {
		written = send(descriptor, place, size, MSG_NOSIGNAL);
		if (written < 0 && errno == EINTR)
			continue;
		if (written < 0)
			return errno;
		place += written;
		size -= (size_t)written;
	}
	return 0;
}

/* The monotonic clock in milliseconds. */
static uint64_t
node_now_ms(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Sleeps for some milliseconds. */
static void
node_wait(
	unsigned milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000U;
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&time, NULL);
}

/* Writes a number as 4 bytes, big endian. */
static void
node_put_u32(
	uint8_t *bytes,
	uint32_t number)
{
	bytes[0] = (uint8_t)(number >> 24);
	bytes[1] = (uint8_t)(number >> 16);
	bytes[2] = (uint8_t)(number >> 8);
	bytes[3] = (uint8_t)number;
}

/* Reads a number of 4 bytes, big endian. */
static uint32_t
node_get_u32(
	const uint8_t *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | (uint32_t)bytes[3];
}

/* Sends a command and takes its answer within timeout_ms, and NODE_LATE_MS later when none came. */
static int
node_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	unsigned timeout_ms)
{
	struct tpm2_node *node;
	struct pollfd ready;
	uint8_t head[8];
	uint8_t length[4];
	uint64_t deadline_ms;
	uint64_t now_ms;
	uint32_t answer_size;
	int left_ms;
	int status;
	int error;

	node = context;

	/* The length and the command. */
	node_put_u32(length, (uint32_t)size);
	error = node_write(node->descriptor, length, sizeof(length));
	if (error != 0)
		return error;
	error = node_write(node->descriptor, command, size);
	if (error != 0)
		return error;

	/* Waits for the first byte of the answer. */
	deadline_ms = node_now_ms() + timeout_ms;
	ready.fd = node->descriptor;
	ready.events = POLLIN;
	for (;;) {
		now_ms = node_now_ms();
		left_ms = 0;
		if (now_ms < deadline_ms)
			left_ms = (int)(deadline_ms - now_ms);
		status = poll(&ready, 1U, left_ms);
		if (status < 0 && errno == EINTR)
			continue;
		break;
	}
	if (status < 0)
		return errno;
	if (status == 0) {
		node_wait(NODE_LATE_MS);
		return ETIMEDOUT;
	}

	/* The errno, the size and the response. */
	error = node_read(node->descriptor, head, sizeof(head));
	if (error != 0)
		return error;
	error = (int)node_get_u32(head);
	answer_size = node_get_u32(head + 4);
	if (error != 0)
		return error;
	if (answer_size > capacity)
		return EMSGSIZE;
	error = node_read(node->descriptor, response, answer_size);
	if (error != 0)
		return error;
	*response_size = answer_size;
	return 0;
}

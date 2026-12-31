/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's way to a chip on zedBSD (device.h): /dev/securityN, as
 * <uapi/security.h> and security(4) have it.
 *
 * The first node whose chip is a TPM 2.0 is claimed, and its commands go
 * through SECURITY_TRANSMIT with the claim's generation.  The kernel's errno
 * values are passed on as they are.
 */

#include "userland/base/libsecurity/device.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <uapi/security.h>

/* The nodes' names, and how many numbers are looked at. */
#define TPM2_NODE_PATH		"/dev/security%u"
#define TPM2_NODE_PATH_MAX	32U
#define TPM2_NODE_LIMIT		16U

static int tpm2_node_probe(unsigned number, int *descriptor, struct security_info *info);
static int tpm2_node_claim(int descriptor, unsigned wait_ms, uint32_t *generation);
static int tpm2_node_now(uint64_t *now_ms);
static void tpm2_node_wait(void);
static int tpm2_node_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned timeout_ms);

/*
 * Opens and claims the first TPM 2.0.
 *
 * device->deadline_ms is left 0, so that nothing is sent before the caller
 * sets the time of its first stage.
 */
int
tpm2_node_open(
	struct tpm2_node *node,
	struct tpm2_device *device,
	unsigned wait_ms)
{
	struct security_info info;
	unsigned number;
	int descriptor;
	int error;

	/* No chip until one is claimed. */
	node->descriptor = -1;
	node->generation = 0U;

	/* Looks at the nodes in the order of their numbers; the first TPM 2.0 counts. */
	descriptor = -1;
	for (number = 0U; number < TPM2_NODE_LIMIT; number++) {
		error = tpm2_node_probe(number, &descriptor, &info);
		if (error == 0)
			break;

		/* The numbers have no gaps: past the last node there is no more. */
		if (error == ENOENT)
			break;

		/* Anything but another chip or a gone one ends the search. */
		if (error != ENODEV)
			return error;
	}

	/* None of the nodes held a TPM 2.0. */
	if (descriptor < 0)
		return ENODEV;

	/* Takes the chip, waiting while another program holds it. */
	error = tpm2_node_claim(descriptor, wait_ms, &node->generation);
	if (error != 0) {
		close(descriptor);
		return error;
	}

	/* The node and the way through it. */
	node->descriptor = descriptor;
	device->transmit = tpm2_node_transmit;
	device->context = node;
	device->max_command = info.max_command;
	device->max_response = info.max_response;
	device->deadline_ms = 0U;

	/* Succeeded: the chip is claimed. */
	return 0;
}

/*
 * Closes the caller's descriptor of the chip.
 */
void
tpm2_node_close(
	struct tpm2_node *node)
{
	/* A node that is not open has nothing to close. */
	if (node->descriptor < 0)
		return;

	/* The claim ends when the last holder of the open file closes it. */
	close(node->descriptor);
	node->descriptor = -1;
	node->generation = 0U;
}

/*
 * Opens one node and asks what its chip is.  0 with the open descriptor for a
 * TPM 2.0; ENODEV for another chip or one that is gone, ENOENT past the last
 * node, or the errno value of the failure, with nothing left open.
 */
static int
tpm2_node_probe(
	unsigned number,
	int *descriptor,
	struct security_info *info)
{
	char path[TPM2_NODE_PATH_MAX];
	int opened;
	int status;
	int error;

	/* Opens the node, closed again on exec. */
	snprintf(path, sizeof(path), TPM2_NODE_PATH, number);
	opened = open(path, O_RDWR | O_CLOEXEC);
	if (opened < 0)
		return errno;

	/* Asks what the chip is, which needs no claim. */
	memset(info, 0, sizeof(*info));
	status = ioctl(opened, SECURITY_GET_INFO, info);
	if (status != 0) {
		error = errno;
		close(opened);
		return error;
	}

	/* A chip that speaks something else. */
	if (info->kind != SECURITY_KIND_TPM2) {
		close(opened);
		return ENODEV;
	}

	/* Succeeded: an open TPM 2.0. */
	*descriptor = opened;
	return 0;
}

/*
 * Claims the chip, asking again every TPM2_CLAIM_STEP_MS while another open
 * holds it and wait_ms are not over.
 */
static int
tpm2_node_claim(
	int descriptor,
	unsigned wait_ms,
	uint32_t *generation)
{
	struct security_claim claim;
	uint64_t now_ms;
	uint64_t deadline_ms;
	int status;
	int error;

	/* The time by which the claim must be had. */
	error = tpm2_node_now(&now_ms);
	if (error != 0)
		return error;
	deadline_ms = now_ms + wait_ms;

	/* Asks again while the chip is busy and there is time. */
	for (;;) {
		/* Asks for the chip, the reserved words 0. */
		memset(&claim, 0, sizeof(claim));
		status = ioctl(descriptor, SECURITY_CLAIM, &claim);
		if (status == 0)
			break;

		/* Only another holder is waited for. */
		error = errno;
		if (error != EBUSY)
			return error;

		/* The wait is over. */
		error = tpm2_node_now(&now_ms);
		if (error != 0)
			return error;
		if (now_ms >= deadline_ms)
			return EBUSY;

		/* Leaves the holder a step of time. */
		tpm2_node_wait();
	}

	/* Succeeded: the generation every command of the claim carries. */
	*generation = claim.generation;
	return 0;
}

/* The monotonic clock in milliseconds. */
static int
tpm2_node_now(
	uint64_t *now_ms)
{
	struct timespec now;
	int status;

	/* Reads the clock the waits are measured by. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return errno;

	/* Succeeded: the time. */
	*now_ms = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
	return 0;
}

/* Waits TPM2_CLAIM_STEP_MS, through any signal. */
static void
tpm2_node_wait(void)
{
	struct timespec left;
	int status;

	/* Sets the time of one step. */
	left.tv_sec = 0;
	left.tv_nsec = (long)TPM2_CLAIM_STEP_MS * 1000000L;

	/* A signal leaves what remains of the step. */
	do {
		status = nanosleep(&left, &left);
	} while (status != 0 && errno == EINTR);
}

/* Sends one command through the claimed node and takes its response. */
static int
tpm2_node_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	unsigned timeout_ms)
{
	struct tpm2_node *node;
	struct security_transmit request;
	int status;

	/* The command, the room for its response, the wait and the claim's generation. */
	node = context;
	memset(&request, 0, sizeof(request));
	request.command = (uint64_t)(uintptr_t)command;
	request.response = (uint64_t)(uintptr_t)response;
	request.command_size = (uint32_t)size;
	request.response_capacity = (uint32_t)capacity;
	request.timeout_ms = timeout_ms;
	request.generation = node->generation;

	/* Sends it; ESTALE says that the chip lost its state since the claim. */
	status = ioctl(node->descriptor, SECURITY_TRANSMIT, &request);
	if (status != 0)
		return errno;

	/* Succeeded: the response and its size. */
	*response_size = request.response_size;
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's way to a chip: one function that sends a command and takes
 * its response, and what it needs.  Everything else of the library calls the
 * function only, so a test puts a TPM simulator's socket in its place.
 *
 * The zedBSD side (device-zedbsd.c) is /dev/securityN (<uapi/security.h>).
 */

#ifndef LIBSECURITY_DEVICE_H
#define LIBSECURITY_DEVICE_H

#include <stddef.h>
#include <stdint.h>

/* How often a chip another program holds is asked for again, in milliseconds. */
#define TPM2_CLAIM_STEP_MS	50U

/*
 * Sends one command and takes its whole response within timeout_ms.
 * Returns 0, or an errno value: ETIMEDOUT, ESTALE (the chip lost its keys and
 * sessions since the claim), EPERM (the command is not one a program may
 * send), or another one when the chip or the way to it failed.  A response
 * code of the chip is not an error here.
 */
typedef int (*tpm2_transmit_fn)(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, unsigned timeout_ms);

/*
 * A chip in use: the function and its context, the largest command and
 * response the chip takes, and the time by which everything the caller wants
 * must be done (CLOCK_MONOTONIC in milliseconds).  The caller sets the
 * deadline again for each stage; every command gets what is left of it.
 */
struct tpm2_device {
	tpm2_transmit_fn transmit;
	void *context;
	size_t max_command;
	size_t max_response;
	uint64_t deadline_ms;
};

/* An open and claimed /dev/securityN; the context of its tpm2_device. */
struct tpm2_node {
	int descriptor;
	uint32_t generation;
};

/*
 * Opens the first node, in the order of the numbers, whose chip is a TPM 2.0,
 * and claims it, asking again every TPM2_CLAIM_STEP_MS until wait_ms are
 * over.  Fills node and device.  Returns 0, ENODEV when there is no such
 * chip, EBUSY when another program held it the whole time, or another errno
 * value.  The descriptor is closed on exec.
 *
 * The claim belongs to the open file: a child that inherits the descriptor
 * uses it on, and the claim ends when the last process closes it.
 */
int tpm2_node_open(struct tpm2_node *node, struct tpm2_device *device, unsigned wait_ms);

/* Closes the caller's descriptor. */
void tpm2_node_close(struct tpm2_node *node);

#endif

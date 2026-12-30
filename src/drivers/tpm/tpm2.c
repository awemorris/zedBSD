/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the TPM 2.0 driver does whatever the interface is (tpm2.h): the
 * commands a program may send, the wait and the cancelling of a command, the
 * kernel's own commands, the chip's condition and the power.
 *
 * Not implemented yet: no chip is started.
 */

#include "tpm2.h"

#include <uapi/errno.h>

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

static int tpm2_transmit(void *context, const uint8_t *command, size_t size, uint8_t *response, size_t capacity, size_t *response_size, uint64_t deadline);
static int tpm2_flush(void *context, uint64_t deadline);
static int tpm2_recover(void *context, uint64_t deadline);
static int tpm2_suspend(void *context, uint64_t deadline);
static int tpm2_resume(void *context, int *lost, uint64_t deadline);
static void tpm2_shutdown(void *context, uint64_t deadline);

/* The operations of every chip's node. */
const struct drv_security_ops tpm2_security_ops = {
	.check = tpm2_check,
	.transmit = tpm2_transmit,
	.flush = tpm2_flush,
	.recover = tpm2_recover,
	.suspend = tpm2_suspend,
	.resume = tpm2_resume,
	.shutdown = tpm2_shutdown
};

/*
 * Tells whether a program may send the command.
 */
int
tpm2_check(
	void *context,
	const uint8_t *command,
	size_t size)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Sends one command and takes its response.
 */
int
tpm2_command(
	struct tpm_chip *chip,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	unsigned wait,
	uint64_t deadline)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(response);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(response_size);
	UNUSED_PARAMETER(wait);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Gives a response's code without the parameter's number.
 */
uint32_t
tpm2_code(
	const uint8_t *response,
	size_t size)
{
	UNUSED_PARAMETER(response);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return TPM_RC_FAILURE;
}

/*
 * Starts a chip and fills its node's information.
 */
int
tpm2_start(
	struct tpm_chip *chip,
	struct security_info *info,
	uint64_t deadline)
{
	UNUSED_PARAMETER(chip);
	UNUSED_PARAMETER(info);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Waits a little between two looks at a register.
 */
void
tpm_pause(
	uint64_t started)
{
	UNUSED_PARAMETER(started);
}

/*
 * Sends a program's command and takes its response.
 */
static int
tpm2_transmit(
	void *context,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(command);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(response);
	UNUSED_PARAMETER(capacity);
	UNUSED_PARAMETER(response_size);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Unloads every key and session left in the chip.
 */
static int
tpm2_flush(
	void *context,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Brings a chip that did not answer back to where it takes a command.
 */
static int
tpm2_recover(
	void *context,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Saves the chip's state before the system sleeps.
 */
static int
tpm2_suspend(
	void *context,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Starts the chip after the sleep and tells whether its state was lost.
 */
static int
tpm2_resume(
	void *context,
	int *lost,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(lost);
	UNUSED_PARAMETER(deadline);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells the chip that the power goes away.
 */
static void
tpm2_shutdown(
	void *context,
	uint64_t deadline)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(deadline);
}

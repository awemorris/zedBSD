/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hardware access port helpers of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-io.h"

/*
 * Tells whether a stop was requested through a cancel port.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_cancel_requested(
	const struct ace_cancel *cancel)
{
	(void)cancel;

	/* Reports that no stop was requested. */
	return 0;
}

/*
 * Sleeps for a total time in slices short enough to notice a stop request.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_io_sleep_cancel(
	const struct drv_ace_io *io,
	const struct ace_cancel *cancel,
	unsigned total_ms)
{
	(void)io;
	(void)cancel;
	(void)total_ms;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Polls an 8-bit register until its masked value matches.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_io_poll8(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us)
{
	(void)io;
	(void)offset;
	(void)mask;
	(void)value;
	(void)interval_us;
	(void)timeout_us;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Polls a 16-bit register until its masked value matches.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_io_poll16(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us)
{
	(void)io;
	(void)offset;
	(void)mask;
	(void)value;
	(void)interval_us;
	(void)timeout_us;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Polls a 32-bit register until its masked value matches.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_io_poll32(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us)
{
	(void)io;
	(void)offset;
	(void)mask;
	(void)value;
	(void)interval_us;
	(void)timeout_us;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Polls a 32-bit register in two stages, a short busy wait and then sleeps.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_io_poll_fast(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned spin_budget_us,
	unsigned timeout_us)
{
	(void)io;
	(void)offset;
	(void)mask;
	(void)value;
	(void)spin_budget_us;
	(void)timeout_us;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

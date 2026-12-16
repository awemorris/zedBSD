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
#include <stdint.h>

#include <uapi/errno.h>

#include "ace-io.h"

/*
 * The width of the register a poll reads.
 */
enum ace_io_width {
	ACE_IO_WIDTH_8,
	ACE_IO_WIDTH_16,
	ACE_IO_WIDTH_32
};

/*
 * The time between reads in the busy stage of a poll, and between reads in
 * the second stage of a two-stage poll, in microseconds.
 */
#define ACE_IO_FAST_SPIN_STEP_US 2U
#define ACE_IO_FAST_SLEEP_STEP_US 100U

/* Reads a register of the given width and widens the value. */
static int ace_io_read(const struct drv_ace_io *io, enum ace_io_width width, uint32_t offset, uint32_t *value);

/* Tells how many microseconds have passed since a start time. */
static uint64_t ace_io_elapsed(const struct drv_ace_io *io, uint64_t start);

/* Polls a register of the given width, busy first and then at an interval. */
static int ace_io_poll(const struct drv_ace_io *io, enum ace_io_width width, uint32_t offset, uint32_t mask, uint32_t value, unsigned spin_budget_us, unsigned interval_us, unsigned timeout_us);

/*
 * Tells whether a stop was requested through a cancel port.
 *
 * A port without a hook never requests a stop.  The hook is called once and
 * its answer is reduced to 0 or 1.
 */
int
ace_cancel_requested(
	const struct ace_cancel *cancel)
{
	int requested;

	/* Reports no stop for a missing port or a port without a hook. */
	if (cancel == NULL)
		return 0;
	if (cancel->requested == NULL)
		return 0;

	/* Asks the owner of the port whether a stop was requested. */
	requested = cancel->requested(cancel->context);

	/* Reports a stop when the owner asked for one. */
	if (requested != 0)
		return 1;

	/* Reports that no stop was requested. */
	return 0;
}

/*
 * Sleeps for a total time in slices short enough to notice a stop request.
 *
 * The time is cut into slices of at most ACE_IO_CANCEL_STEP_MS.  The cancel
 * port is looked at before the first slice and after every slice, so a stop
 * requested during a slice is noticed when that slice ends.
 */
int
ace_io_sleep_cancel(
	const struct drv_ace_io *io,
	const struct ace_cancel *cancel,
	unsigned total_ms)
{
	unsigned remaining;
	unsigned slice;
	int requested;

	/* Refuses a call that has no way to sleep. */
	if (io == NULL)
		return EINVAL;
	if (io->sleep_us == NULL)
		return EINVAL;

	/* Returns at once when there is nothing to wait for. */
	if (total_ms == 0)
		return 0;

	/* Returns without sleeping when a stop was already requested. */
	requested = ace_cancel_requested(cancel);
	if (requested != 0)
		return ECANCELED;

	/* Sleeps slice by slice until the whole time has passed. */
	remaining = total_ms;
	while (remaining > 0) {
		/* Takes the next slice, never longer than the step. */
		slice = remaining;
		if (slice > ACE_IO_CANCEL_STEP_MS)
			slice = ACE_IO_CANCEL_STEP_MS;

		/* Sleeps the slice. */
		io->sleep_us(io->context, slice * 1000U);
		remaining -= slice;

		/* Stops early when the slice ended with a stop requested. */
		requested = ace_cancel_requested(cancel);
		if (requested != 0)
			return ECANCELED;
	}

	/* Succeeded: the whole time passed without a stop request. */
	return 0;
}

/*
 * Polls an 8-bit register until its masked value matches.
 *
 * The register is read through read8 only, so a status byte next to it is
 * never touched by a wider access.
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
	int error;

	/* Polls the register at its own width. */
	error = ace_io_poll(io, ACE_IO_WIDTH_8, offset, mask, value, 0,
			    interval_us, timeout_us);

	/* Reports how the poll ended. */
	return error;
}

/*
 * Polls a 16-bit register until its masked value matches.
 *
 * The register is read through read16 only.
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
	int error;

	/* Polls the register at its own width. */
	error = ace_io_poll(io, ACE_IO_WIDTH_16, offset, mask, value, 0,
			    interval_us, timeout_us);

	/* Reports how the poll ended. */
	return error;
}

/*
 * Polls a 32-bit register until its masked value matches.
 *
 * The register is read through read32 only.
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
	int error;

	/* Polls the register at its own width. */
	error = ace_io_poll(io, ACE_IO_WIDTH_32, offset, mask, value, 0,
			    interval_us, timeout_us);

	/* Reports how the poll ended. */
	return error;
}

/*
 * Polls a 32-bit register in two stages, a short busy wait and then sleeps.
 *
 * While less than spin_budget_us has passed the register is read every two
 * microseconds with a busy wait, which catches a condition that is met within
 * a few frames without giving up the CPU.  After that it is read every 100
 * microseconds with a sleep.  As in every poll, a mismatch after the deadline
 * is followed by one more read before the timeout is reported.  The deadline
 * is measured from the start of the busy stage.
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
	int error;

	/* Polls with the busy stage first and then sleeping steps. */
	error = ace_io_poll(io, ACE_IO_WIDTH_32, offset, mask, value,
			    spin_budget_us, ACE_IO_FAST_SLEEP_STEP_US,
			    timeout_us);

	/* Reports how the poll ended. */
	return error;
}

/*
 * Reads a register of the given width and widens the value.
 *
 * It fails with EINVAL when the table has no read function of that width.
 */
static int
ace_io_read(
	const struct drv_ace_io *io,
	enum ace_io_width width,
	uint32_t offset,
	uint32_t *value)
{
	/* Reads the register with the access of its own width. */
	switch (width) {
	case ACE_IO_WIDTH_8:
		if (io->read8 == NULL)
			return EINVAL;
		*value = io->read8(io->context, offset);
		break;
	case ACE_IO_WIDTH_16:
		if (io->read16 == NULL)
			return EINVAL;
		*value = io->read16(io->context, offset);
		break;
	default:
		if (io->read32 == NULL)
			return EINVAL;
		*value = io->read32(io->context, offset);
		break;
	}

	/* Succeeded: the register value is widened into value. */
	return 0;
}

/*
 * Tells how many microseconds have passed since a start time.
 *
 * A clock that appears to run backwards counts as no time having passed, so a
 * poll never ends early because of it.
 */
static uint64_t
ace_io_elapsed(
	const struct drv_ace_io *io,
	uint64_t start)
{
	uint64_t now;

	/* Reads the clock. */
	now = io->now_us(io->context);

	/* Counts a clock that went backwards as no elapsed time. */
	if (now < start)
		return 0;

	/* Reports the time since the start. */
	return now - start;
}

/*
 * Polls a register of the given width, busy first and then at an interval.
 *
 * While less than spin_budget_us has passed the register is read every
 * ACE_IO_FAST_SPIN_STEP_US with a busy wait.  After that the wait between two
 * reads is interval_us, a busy wait if that is below ACE_IO_SPIN_MAX_US and a
 * sleep otherwise.  The register is read first and the clock afterwards, and
 * a mismatch after the deadline is followed by one more read: a sleep that is
 * rounded up to the scheduler's granularity can step over a short deadline
 * while the condition was met, and an order that looked at the clock first
 * would report a timeout for it.
 */
static int
ace_io_poll(
	const struct drv_ace_io *io,
	enum ace_io_width width,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned spin_budget_us,
	unsigned interval_us,
	unsigned timeout_us)
{
	uint64_t start;
	uint64_t elapsed;
	uint32_t seen;
	int error;

	/* Refuses a call that lacks a clock or a way to wait. */
	if (io == NULL)
		return EINVAL;
	if (interval_us == 0)
		return EINVAL;
	if (io->now_us == NULL)
		return EINVAL;
	if (io->spin_us == NULL)
		return EINVAL;
	if (io->sleep_us == NULL)
		return EINVAL;

	/* Notes when the poll started. */
	start = io->now_us(io->context);

	/* Reads until the value matches or the deadline has passed. */
	for (;;) {
		/* Reads the register. */
		error = ace_io_read(io, width, offset, &seen);
		if (error != 0)
			return error;

		/* Succeeds as soon as the masked value matches. */
		if ((seen & mask) == value)
			return 0;

		/* Looks at the clock only after the register was read. */
		elapsed = ace_io_elapsed(io, start);

		/*
		 * Reads once more when the deadline has passed, because the
		 * condition may have been met while the clock was being
		 * read.  A mismatch then is the timeout.
		 */
		if (elapsed >= timeout_us) {
			error = ace_io_read(io, width, offset, &seen);
			if (error != 0)
				return error;
			if ((seen & mask) == value)
				return 0;

			/* Reports that the value never matched in time. */
			return ETIMEDOUT;
		}

		/* Waits a busy step while the busy budget lasts. */
		if (elapsed < spin_budget_us) {
			io->spin_us(io->context, ACE_IO_FAST_SPIN_STEP_US);
			continue;
		}

		/* Waits one interval, busy for a short one. */
		if (interval_us < ACE_IO_SPIN_MAX_US)
			io->spin_us(io->context, interval_us);
		else
			io->sleep_us(io->context, interval_us);
	}
}

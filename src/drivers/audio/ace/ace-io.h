/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The hardware access port shared by every hardware module of the Intel ACE
 * audio driver, the bounded polling helpers built on it, and the cancel port
 * that lets a long wait notice a stop request.
 *
 * Conventions for every header of this driver:
 *
 * A function returns 0 on success or a positive errno value.  EINVAL means
 * invalid arguments or corrupt input, ENODEV means the expected hardware is
 * absent, ETIMEDOUT means a deadline passed, EIO means the device answered
 * with an error, ENODATA means the device did not answer, ENOTSUP means the
 * request is outside the supported range, ENOMEM means an allocation failed,
 * EBUSY means the resource is in use, and ECANCELED means a stop request
 * interrupted the wait.
 *
 * The code is C89.  Arithmetic never relies on undefined behavior: products
 * are formed in a 64-bit type, shifts are applied to unsigned values and
 * widths are checked before they are used.
 *
 * Every function comment names the locks in a "Locks" line.  The lock names
 * are ctl_mutex, amp_mutex, codec_mutex, spi_mutex, sdw_mutex and irq_lock;
 * they are always taken in that order, and a lock is never taken while one
 * that comes after it is held.
 *
 * A poll reads the register, returns success when it matches, and only then
 * looks at the clock: when the deadline has passed it reads once more and
 * accepts a match before reporting ETIMEDOUT.  A sleep granularity of one
 * tick can step over a short deadline, and checking the clock first would
 * report a timeout for a condition that was already satisfied.
 */

#ifndef ACE_IO_H
#define ACE_IO_H

#include <stddef.h>
#include <stdint.h>

/*
 * The longest single busy wait a spin_us call may be asked for.
 *
 * Longer waits go through sleep_us so a worker never monopolises a CPU.
 */
#define ACE_IO_SPIN_MAX_US 50U

/*
 * The default busy-wait budget of a two-stage poll, in microseconds.
 *
 * It is longer than the 250 microsecond interval of twelve frames, so a
 * command that completes within one stream sync period never reaches the
 * sleeping stage.
 */
#define ACE_IO_SPIN_BUDGET_DEFAULT_US 400U

/*
 * The longest slice, in milliseconds, between two looks at a cancel port.
 *
 * It bounds how long a stop request waits behind a sleeping job.
 */
#define ACE_IO_CANCEL_STEP_MS 100U

/*
 * The set of hardware operations a module needs, with the context they act
 * on.
 *
 * Offsets are counted from the start of the controller's first register
 * window; the SoundWire windows are addressed in the same space.  The widths
 * are exact: an 8-bit register is touched with read8 and write8 only, so a
 * write cannot clear a neighbouring write-one-to-clear status byte, and a
 * 16-bit register is touched with read16 and write16 only.  update_shared32
 * performs a read-modify-write of a register that interrupt context also
 * modifies, under the lock that protects it; it replaces the bits of the
 * register selected by mask with the same bits of value.  spin_us is a busy
 * wait of at most ACE_IO_SPIN_MAX_US, sleep_us may sleep and is rounded up to
 * the scheduler's granularity, and now_us returns a monotonic time in
 * microseconds.  The structure is filled by the code that maps the register
 * window and is read-only afterwards; the table and the context outlive every
 * module that was given a pointer to it.
 */
struct drv_ace_io {
	void *context;
	uint8_t (*read8)(void *context, uint32_t offset);
	void (*write8)(void *context, uint32_t offset, uint8_t value);
	uint16_t (*read16)(void *context, uint32_t offset);
	void (*write16)(void *context, uint32_t offset, uint16_t value);
	uint32_t (*read32)(void *context, uint32_t offset);
	void (*write32)(void *context, uint32_t offset, uint32_t value);
	void (*update_shared32)(void *context, uint32_t offset,
				uint32_t mask, uint32_t value);
	void (*spin_us)(void *context, unsigned microseconds);
	void (*sleep_us)(void *context, unsigned microseconds);
	uint64_t (*now_us)(void *context);
};

/*
 * A way for a long wait to find out that its job was asked to stop.
 *
 * requested returns nonzero once a stop was requested.  It never sleeps,
 * takes no lock other than irq_lock and may be called with any lock held.
 * A NULL port, or a NULL requested, means the wait is never cancelled.  The
 * lower layers know only this type; they know neither the worker nor the
 * controller.
 */
struct ace_cancel {
	int (*requested)(void *context);
	void *context;
};

/*
 * Tells whether a stop was requested through a cancel port.
 *
 * Input: cancel may be NULL.
 * Output: returns nonzero when cancel is not NULL and its requested hook
 * reports a stop, 0 otherwise.  Nothing is modified.
 * Precondition: none.
 * Errors: none.
 * Spec: none.
 * Untrusted input: not applicable; the hook is called at most once.
 * Locks: any lock may be held; the hook takes at most irq_lock.
 */
int
ace_cancel_requested(
	const struct ace_cancel *cancel);

/*
 * Sleeps for a total time in slices short enough to notice a stop request.
 *
 * Input: io is not NULL; cancel may be NULL; total_ms is the time to sleep,
 * 0 returns at once.
 * Output: returns 0 after the whole time has passed, or ECANCELED as soon as
 * a slice ends with a stop requested (a stop that was already requested on
 * entry returns without sleeping).
 * Precondition: the caller may sleep.
 * Errors: ECANCELED when a stop was requested, EINVAL when io is NULL.
 * Spec: none.
 * Untrusted input: any total_ms terminates in at most total_ms of waiting;
 * the sum of the slices is computed without overflow.
 * Locks: no spinlock held; any mutex may be held.
 */
int
ace_io_sleep_cancel(
	const struct drv_ace_io *io,
	const struct ace_cancel *cancel,
	unsigned total_ms);

/*
 * Polls an 8-bit register until its masked value matches.
 *
 * Input: io is not NULL; offset is a register offset; mask selects the bits
 * to compare, value is the expected masked value; interval_us is the time
 * between reads (below ACE_IO_SPIN_MAX_US it busy waits, otherwise it
 * sleeps); timeout_us is the deadline measured with now_us.
 * Output: returns 0 once (read & mask) == value, reading once more after the
 * deadline before giving up.
 * Precondition: when interval_us is not below ACE_IO_SPIN_MAX_US the caller
 * may sleep.
 * Errors: ETIMEDOUT when the value never matched, EINVAL when io is NULL or
 * interval_us is 0.
 * Spec: none.
 * Untrusted input: the register content is arbitrary; the loop ends by the
 * deadline and the deadline arithmetic cannot overflow.
 * Locks: no spinlock held; any mutex may be held.
 */
int
ace_io_poll8(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us);

/*
 * Polls a 16-bit register until its masked value matches.
 *
 * Input, Output, Preconditions, Errors, Untrusted input and Locks are those
 * of ace_io_poll8, applied to read16.
 * Spec: none.
 */
int
ace_io_poll16(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us);

/*
 * Polls a 32-bit register until its masked value matches.
 *
 * Input, Output, Preconditions, Errors, Untrusted input and Locks are those
 * of ace_io_poll8, applied to read32.
 * Spec: none.
 */
int
ace_io_poll32(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned interval_us,
	unsigned timeout_us);

/*
 * Polls a 32-bit register in two stages, a short busy wait and then sleeps.
 *
 * Input: io, offset, mask and value as in ace_io_poll32; spin_budget_us is
 * the busy-wait budget (ACE_IO_SPIN_BUDGET_DEFAULT_US is the usual value),
 * read every 2 microseconds; timeout_us is the whole deadline, after which
 * the sleeping stage reads every 100 microseconds.
 * Output: returns 0 once (read & mask) == value, reading once more after the
 * deadline before giving up.
 * Precondition: the caller may sleep.
 * Errors: ETIMEDOUT when the value never matched, EINVAL when io is NULL.
 * Spec: none.
 * Untrusted input: the register content is arbitrary; the loop ends by the
 * deadline.
 * Locks: no spinlock held; any mutex may be held.
 */
int
ace_io_poll_fast(
	const struct drv_ace_io *io,
	uint32_t offset,
	uint32_t mask,
	uint32_t value,
	unsigned spin_budget_us,
	unsigned timeout_us);

#endif

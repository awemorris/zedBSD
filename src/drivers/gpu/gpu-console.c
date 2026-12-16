/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display core's decisions about the text console.
 *
 * Every function here works on the state the caller hands it, with no lock,
 * no log and no kernel call besides the screen comparison.  The core's
 * console mutex protects the state, so these run one at a time, except that
 * the console's place is also read by the flip fast path, hence the release
 * stores of it.
 */

#include <uapi/errno.h>

#include "gpu-console.h"
#include "drivers/kapi/platform.h"
#include "drivers/kapi/text-display.h"

/*
 * Reserves one display lease before the driver is asked to claim.
 *
 * Counting first closes the gap in which the console could come back while
 * a claim is on its way: the count is not zero from this call on, and a
 * return waiting for a quiet display is cancelled.
 */
int
drv_gpu_console_reserve(
	struct gpu_console_state *state)
{
	/* The count would wrap and look like no lease at all. */
	if (state->leases == UINT_MAX)
		return EOVERFLOW;

	/* The lease counts, and a return waiting for a quiet display no longer applies. */
	state->leases++;
	state->pending = 0U;

	/* Succeeded: one more lease is counted. */
	return 0;
}

/*
 * Gives back count leases, and tells whether a return is now due.
 *
 * A give of more leases than there are is a core bug: the count stops at
 * zero and underflow records it for one log line.  Returns 1 when the
 * count fell to zero with the console off the display, which has the
 * caller wake the worker that returns it after the delay.
 */
int
drv_gpu_console_give(
	struct gpu_console_state *state,
	unsigned count,
	uint64_t now)
{
	/* Nothing was given back, so nothing fell to zero. */
	if (count == 0U)
		return 0;

	/* More than the count holds is recorded, and the count stops at zero. */
	if (count > state->leases) {
		state->leases = 0U;
		state->underflow = 1U;
	} else {
		state->leases -= count;
	}

	/* Leases are still held, so the console stays off. */
	if (state->leases != 0U)
		return 0;

	/* A console that never left, or left for good, has nothing to come back to. */
	if (state->console != GPU_CONSOLE_LEFT)
		return 0;

	/* The display went quiet now; the worker returns the console after the delay. */
	state->pending = 1U;
	state->zero_tick = now;

	/* Succeeded: a return is waiting. */
	return 1;
}

/*
 * Decides whether a flip moves the console off the display.
 *
 * A flip of a display lease moves it only while a lease is counted: a flip
 * that arrives after the lease ended (a present racing the release) must
 * not push the console off a display nobody holds.  A flip with no lease
 * at all (GPU_PRESENT) always moves it.  Returns 1 when the caller moves
 * the console off the display now.
 */
int
drv_gpu_console_flip(
	struct gpu_console_state *state,
	unsigned kind)
{
	/* Only a console that draws can be moved off. */
	if (state->console != GPU_CONSOLE_DRAWING)
		return 0;

	/* A flip of a lease the system no longer counts leaves the console where it is. */
	if (kind != GPU_CONSOLE_FLIP_UNLEASED && state->leases == 0U)
		return 0;

	/* The place is read without the mutex by the fast path, so it is stored with a release. */
	__atomic_store_n(&state->console, GPU_CONSOLE_LEFT, __ATOMIC_RELEASE);

	/* A return planned for an earlier quiet no longer applies. */
	state->pending = 0U;

	/* Succeeded: the caller moves the console off. */
	return 1;
}

/*
 * Records what moving the console off the display returned.
 *
 * A board whose console cannot leave (ENOTSUP) never draws or comes back,
 * so the place becomes gone; any other result leaves the console where the
 * flip put it.
 */
void
drv_gpu_console_left(
	struct gpu_console_state *state,
	int error)
{
	/* A console that cannot be moved off is not the core's to bring back. */
	if (error == ENOTSUP)
		__atomic_store_n(&state->console, GPU_CONSOLE_GONE, __ATOMIC_RELEASE);

	/* Succeeded: the place is recorded. */
	return;
}

/*
 * Tells when the waiting return is due.
 *
 * Returns GPU_CONSOLE_NOT_DUE when no return waits, a lease is counted or
 * the console is not off the display, 0 when delay ticks have passed since
 * the display went quiet, and otherwise the ticks still to wait.
 */
uint64_t
drv_gpu_console_due(
	const struct gpu_console_state *state,
	uint64_t now,
	uint64_t delay)
{
	uint64_t elapsed;

	/* No return is waiting. */
	if (state->pending == 0U)
		return GPU_CONSOLE_NOT_DUE;

	/* A lease is counted again. */
	if (state->leases != 0U)
		return GPU_CONSOLE_NOT_DUE;

	/* The console is not off the display, or is off for good. */
	if (state->console != GPU_CONSOLE_LEFT)
		return GPU_CONSOLE_NOT_DUE;

	/* A clock that reads earlier than the quiet moment counts as no time passed. */
	elapsed = 0U;
	if (now > state->zero_tick)
		elapsed = now - state->zero_tick;

	/* The delay has passed. */
	if (elapsed >= delay)
		return 0U;

	/* Succeeded: the ticks still to wait. */
	return delay - elapsed;
}

/*
 * Records that a driver says the boot framebuffer may be shown again now.
 *
 * Returns 1 when a return is now waiting, which has the caller wake the
 * worker; the quiet moment is left as it was, so a delay that has passed
 * already is not waited again.
 */
int
drv_gpu_console_poke(
	struct gpu_console_state *state)
{
	/* A lease is counted: the display is not quiet. */
	if (state->leases != 0U)
		return 0;

	/* The console is not off the display, or is off for good. */
	if (state->console != GPU_CONSOLE_LEFT)
		return 0;

	/* The next look at the drivers happens when the delay is over. */
	state->pending = 1U;

	/* Succeeded: a return is waiting. */
	return 1;
}

/*
 * Tells whether the console may be asked back now, without waiting.
 *
 * It is the condition of the return on request: no lease is counted and
 * the console is off the display.
 */
int
drv_gpu_console_can_return(
	const struct gpu_console_state *state)
{
	/* A lease is counted. */
	if (state->leases != 0U)
		return 0;

	/* The console is not off the display, or is off for good. */
	if (state->console != GPU_CONSOLE_LEFT)
		return 0;

	/* Succeeded: nothing holds a display and the console is off it. */
	return 1;
}

/*
 * Decides from the display devices' answers whether the console comes back.
 *
 * The answers are in device order.  The first device with no
 * console_surface, or with an answer that is neither 0 nor ENODEV, ends the
 * decision and its index goes to chosen: as a refusal, or as the wait when
 * the answer is EINPROGRESS (the device is bringing the screen back and
 * tells the core when it is done).  Otherwise exactly
 * one device must have answered 0, with the screen the boot handed over,
 * and its index goes to chosen.  Returns GPU_CONSOLE_RESTART, the wait
 * (GPU_CONSOLE_STAY_WAIT), or the reason the console stays off.
 */
unsigned
drv_gpu_console_verdict(
	const struct gpu_console_answer *answers,
	unsigned count,
	const struct kern_boot_framebuffer *boot,
	unsigned *chosen)
{
	unsigned owners;
	unsigned owner;
	unsigned index;
	int same;

	/* The index reported with a refusal, when there is none to point at. */
	if (chosen != NULL)
		*chosen = 0U;

	/* Without the screen the boot handed over there is nothing to compare. */
	if (boot == NULL)
		return GPU_CONSOLE_STAY_NO_BOOT;

	/* Each device in order, stopping at the first that refuses or cannot answer. */
	owners = 0U;
	owner = 0U;
	for (index = 0U; index < count; index++) {
		/* A device with no way to answer. */
		if (answers[index].has_op == 0U) {
			if (chosen != NULL)
				*chosen = index;
			return GPU_CONSOLE_STAY_NO_OP;
		}

		/* A device that is bringing the screen back now and will say when it is done. */
		if (answers[index].error == EINPROGRESS) {
			if (chosen != NULL)
				*chosen = index;
			return GPU_CONSOLE_STAY_WAIT;
		}

		/* A device that has the screen but is not showing it as it was, or failed. */
		if (answers[index].error != 0 && answers[index].error != ENODEV) {
			if (chosen != NULL)
				*chosen = index;
			return GPU_CONSOLE_STAY_BUSY;
		}

		/* A device that says the screen is its own. */
		if (answers[index].error == 0) {
			owners++;
			owner = index;
		}
	}

	/* Every device said the screen is not its own. */
	if (owners == 0U)
		return GPU_CONSOLE_STAY_NOBODY;

	/* More than one device claims the same screen. */
	if (owners > 1U)
		return GPU_CONSOLE_STAY_AMBIGUOUS;

	/* The owner scans out a different screen than the console drew on. */
	same = kern_text_surface_same(&answers[owner].surface, boot);
	if (same == 0) {
		if (chosen != NULL)
			*chosen = owner;
		return GPU_CONSOLE_STAY_MISMATCH;
	}

	/* Succeeded: one device shows the boot framebuffer as it was. */
	if (chosen != NULL)
		*chosen = owner;
	return GPU_CONSOLE_RESTART;
}

/*
 * Tells whether the core asks a display device whether the boot framebuffer
 * is shown again.
 *
 * A device being withdrawn or reset is not asked and counts as busy.  A
 * device the GPU failed on is asked: its display often runs apart from the
 * GPU, so its driver answers from the display's own state.
 */
int
drv_gpu_console_askable(
	unsigned online,
	unsigned recovering)
{
	/* A device being withdrawn is going away. */
	if (online == 0U)
		return 0;

	/* A device being reset has its hardware taken by the reset. */
	if (recovering != 0U)
		return 0;

	/* Succeeded: the driver may be asked. */
	return 1;
}

/*
 * Orders a display driver's four facts into the answer of the
 * console_surface display operation.
 *
 * A boot framebuffer that is not the device's is ENODEV whatever else is
 * true of the device.  A lease, a failed display, or an output that no
 * longer scans out the boot framebuffer as it was are EBUSY.  Only a device
 * that owns the screen and shows it again as it was answers 0.
 */
int
drv_gpu_console_answer(
	const struct gpu_console_scan *scan)
{
	/* The boot framebuffer is another device's, so the question is not this device's to answer. */
	if (scan->on_device == 0U)
		return ENODEV;

	/* A client holds the display, so the screen is not shown again. */
	if (scan->leased != 0U)
		return EBUSY;

	/* A broken, stopped or lost display cannot show the screen. */
	if (scan->failed != 0U)
		return EBUSY;

	/* The output scans out something other than the boot framebuffer as it was. */
	if (scan->shows_boot == 0U)
		return EBUSY;

	/* Succeeded: the device owns the screen and shows it as it was. */
	return 0;
}

/*
 * Tells whether the boot framebuffer lies wholly inside a range.
 *
 * A range or a framebuffer of no bytes, or either one wrapping past the end
 * of the address space, is not inside anything.
 */
int
drv_gpu_console_within(
	const struct kern_boot_framebuffer *screen,
	uint64_t base,
	uint64_t bytes)
{
	uint64_t screen_end;
	uint64_t range_end;

	/* A framebuffer of no bytes is nowhere. */
	if (screen->size == 0U)
		return 0;

	/* A range of no bytes holds nothing. */
	if (bytes == 0U)
		return 0;

	/* Finds where the framebuffer ends; a sum smaller than the start wrapped. */
	screen_end = screen->physical_base + screen->size;
	if (screen_end < screen->physical_base)
		return 0;

	/* Finds where the range ends; a sum smaller than the start wrapped. */
	range_end = base + bytes;
	if (range_end < base)
		return 0;

	/* The framebuffer starts before the range. */
	if (screen->physical_base < base)
		return 0;

	/* The framebuffer ends after the range. */
	if (screen_end > range_end)
		return 0;

	/* Succeeded: the framebuffer lies inside the range. */
	return 1;
}

/*
 * Records what restarting the console returned.
 *
 * 0 puts the console back on the display; ENOTSUP means the board cannot
 * or will never bring it back, so it is gone for the rest of the boot;
 * any other error leaves it off the display for a later try.  The waiting
 * return is over either way.
 */
void
drv_gpu_console_returned(
	struct gpu_console_state *state,
	int error)
{
	/* The console draws on the display again. */
	if (error == 0) {
		__atomic_store_n(&state->console, GPU_CONSOLE_DRAWING, __ATOMIC_RELEASE);
	} else if (error == ENOTSUP) {
		/* The board cannot bring it back, or an end for good was called. */
		__atomic_store_n(&state->console, GPU_CONSOLE_GONE, __ATOMIC_RELEASE);
	}

	/* Another try waits for a new quiet moment or a driver's word. */
	state->pending = 0U;

	/* Succeeded: the result is recorded. */
	return;
}

/*
 * Tells whether a reason has been logged, and marks it as logged.
 *
 * Returns 1 the first time for each reason, so a reason that repeats at
 * every quiet moment makes one line in the log for the whole boot.
 */
int
drv_gpu_console_log_once(
	struct gpu_console_state *state,
	unsigned reason)
{
	uint32_t bit;

	/* A reason that has no bit is never logged. */
	if (reason >= 32U)
		return 0;

	/* The reason was logged before. */
	bit = (uint32_t)1U << reason;
	if ((state->logged & bit) != 0U)
		return 0;

	/* The first time: the caller logs, and the bit stops the next. */
	state->logged |= bit;

	/* Succeeded: the caller logs the reason now. */
	return 1;
}

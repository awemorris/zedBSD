/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The process's maker of shared images (share.h): one for every view and
 * thread, made on the physical device of the first view that was given one.
 * A tab behind the front one and a frame on a thread of its own have no
 * device of their own, so what a script draws with is found here.  Only the
 * identity of that device is kept, so that a window and its instance may go.
 */

#include "gpu/share.h"

#include "base/os-time.h"
#include "base/thread.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/* The longest a script waits for a device to be noted, and the nanoseconds of a millisecond. */
#define PROCESS_WAIT_MS		2000U
#define PROCESS_MILLISECOND	1000000U

/*
 * The lock of every state below, which live as long as the process.  The
 * condition is made the first time the lock is taken, and is signalled when
 * the expectation or the identity changes.
 */
static struct wb_static_mutex process_lock = WB_STATIC_MUTEX_INIT;
static struct wb_cond process_changed;

/* Whether a view is about to be given a device. */
static int process_expected;

/* The identity of the first device noted, never freed; NULL before one is. */
static struct gpu_share_identity *process_identity;

/* The maker once it was opened, never closed. */
static struct gpu_share *process_share;

/* Whether the noted device was found unable to share, which it stays. */
static int process_unsupported;

static int process_take(void);
static void process_wait(void);
static int process_open(void);

/*
 * Says that the program is about to give a view a device, or that none comes
 * after all, which ends the waits for one.
 */
void
gpu_share_expect(
	int expected)
{
	int error;

	/* Without the program's threads nothing waits. */
	error = process_take();
	if (error != 0)
		return;

	/* Told, and whoever waits looks again. */
	process_expected = 0;
	if (expected != 0)
		process_expected = 1;
	wb_cond_broadcast(&process_changed);

	wb_static_mutex_unlock(&process_lock);
}

/*
 * Notes the device a view was given.  The first one stays the process's: its
 * identity alone is taken, while its instance lives.
 */
void
gpu_share_note(
	VkInstance instance,
	VkPhysicalDevice physical)
{
	int error;

	/* Without the program's threads nothing waits. */
	error = process_take();
	if (error != 0)
		return;

	/* The first device's identity; without memory a later note may still give one. */
	if (process_identity == NULL)
		process_identity = gpu_share_identity_make(instance, physical);

	/* The expected device came: whoever waits goes on. */
	process_expected = 0;
	wb_cond_broadcast(&process_changed);

	wb_static_mutex_unlock(&process_lock);
}

/*
 * Gives the process's maker of shared images, opened at the first call.  A
 * device that is expected is waited for first, two seconds at most.  Reports
 * 0, ENOTSUP, ENOMEM or EIO.
 */
int
gpu_share_process(
	struct gpu_share **share)
{
	int error;

	*share = NULL;

	/* Without the program's threads there is no lock to keep the maker with. */
	error = process_take();
	if (error != 0)
		return ENOTSUP;

	/* The device a program announced, then the maker on it. */
	process_wait();
	error = process_open();
	if (error == 0)
		*share = process_share;

	wb_static_mutex_unlock(&process_lock);

	/* What the opening reported. */
	if (error != 0)
		return error;

	/* Succeeded: the caller has the process's maker. */
	return 0;
}

/* Takes the lock, with the condition made; 0 with the lock held, or what failed without it. */
static int
process_take(
	void)
{
	int error;

	/* The lock of static storage, made at its first taking. */
	error = wb_static_mutex_lock(&process_lock);
	if (error != 0)
		return error;

	/* The condition, under the lock. */
	if (process_changed.handle == NULL) {
		error = wb_cond_init(&process_changed);
		if (error != 0) {
			wb_static_mutex_unlock(&process_lock);
			return error;
		}
	}

	/* Succeeded: the lock is held. */
	return 0;
}

/* Waits while a device is expected and none was noted, at most PROCESS_WAIT_MS in all.  The lock is held. */
static void
process_wait(
	void)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t left;

	/* The end of the wait, from now. */
	deadline = wb_os_monotonic_ns();
	deadline += (uint64_t)PROCESS_WAIT_MS * PROCESS_MILLISECOND;

	/* While the device may still come. */
	while (process_expected != 0 && process_identity == NULL) {
		now = wb_os_monotonic_ns();
		if (now >= deadline)
			break;
		left = (uint32_t)((deadline - now + PROCESS_MILLISECOND - 1U) / PROCESS_MILLISECOND);
		(void)wb_cond_wait_for(&process_changed, &process_lock.mutex, left);
	}
}

/* Opens the maker on the noted device unless it is open.  The lock is held.  0, ENOTSUP, ENOMEM or EIO. */
static int
process_open(
	void)
{
	int error;

	/* Opened before. */
	if (process_share != NULL)
		return 0;

	/* No device, or one found unable to share. */
	if (process_identity == NULL || process_unsupported != 0)
		return ENOTSUP;

	/* The maker; a device that cannot share is remembered, a shortage is not. */
	error = gpu_share_open_identity(process_identity, &process_share);
	if (error == ENOTSUP)
		process_unsupported = 1;
	if (error != 0)
		return error;

	/* Succeeded: the maker is the process's. */
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's runtime power management: the count of its users, the
 * delay after the last user before the device sleeps (D3hot), and the
 * state the device is in.
 *
 * This file touches no hardware.  The suspend and the resume themselves
 * are reached through an operations table (pm.c's runtime suspend and
 * resume), so the same logic runs against stand-ins in the host tests.
 *
 * The rules every caller keeps:
 *
 *   - a get is taken only at the outermost entry into the driver (a GPU
 *     core op, a node op, a sysctl, a recovery reset, a diagnose), before
 *     any lock of the xe driver or of the GPU core is taken, and the
 *     functions under that entry take none;
 *   - the operations and every function they call take no get (a get
 *     from the thread that runs them stops on an assertion: it would wait
 *     for itself);
 *   - a put may come from any context, an interrupt handler and a
 *     spinlock's hold included.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c (the
 * runtime suspend and resume around the PCI core's runtime power
 * management, and the callback task that must not resume itself).
 */

#ifndef DRIVERS_GPU_XE_RPM_H
#define DRIVERS_GPU_XE_RPM_H

#include <kern/lock.h>
#include <kern/waitq.h>

#include <stdint.h>

struct thread;

/*
 * How long the device stays awake after its last user, in milliseconds.
 *
 * Value referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_runtime_init(): the autosuspend delay).
 */
#define XE_RPM_DELAY_MS			1000U

/*
 * What a failed suspend delays the next try by: the first delay, the
 * longest one, and how many failures in a row stop the tries until the
 * next get or put.
 */
#define XE_RPM_RETRY_FIRST_MS		1000U
#define XE_RPM_RETRY_LONGEST_MS		60000U
#define XE_RPM_RETRY_LIMIT		5U

/*
 * The states of the runtime power management.
 *
 *   DISABLED    from the attach to the end of the start, during a system
 *               sleep, and from the stop on: the device is awake and a
 *               put never puts it to sleep;
 *   ACTIVE      awake and managed: once the users are 0 the delay runs;
 *   SUSPENDING  the suspend operation runs;
 *   SUSPENDED   asleep (D3hot);
 *   RESUMING    the resume operation runs;
 *   ERROR       a resume failed: the hardware cannot be used, and every
 *               get and enable return EIO.
 */
enum xe_rpm_state {
	XE_RPM_DISABLED = 0,
	XE_RPM_ACTIVE,
	XE_RPM_SUSPENDING,
	XE_RPM_SUSPENDED,
	XE_RPM_RESUMING,
	XE_RPM_ERROR
};

/*
 * The device end of the runtime power management.  Both are called from
 * the runtime power management's own thread (or a get's thread for a
 * synchronous resume), with no lock of this file held, and return 0 or a
 * positive errno.
 */
struct xe_rpm_ops {
	/* Puts the device to sleep; on failure the device is left awake. */
	int (*suspend)(void *context);

	/* Wakes the device; on failure the device cannot be used. */
	int (*resume)(void *context);
};

/*
 * One device's runtime power management.
 *
 * It lives in its device from the attach (drv_xe_rpm_init()) to the
 * detach (drv_xe_rpm_fini()).  The spinlock (taken with interrupts off,
 * since a put comes from interrupt handlers and from under a GT's
 * submission state lock; its rank is below the device's) guards every
 * field below it; the operations are never called under it.  The queue
 * wakes the thread (a deadline or a stop) and whoever waits for a state
 * to change.
 */
struct xe_rpm {
	const struct xe_rpm_ops *ops;
	void *context;
	uint32_t delay_ms;

	struct spinlock lock;
	struct wait_queue queue;

	/* The state, and the users that need the device awake. */
	enum xe_rpm_state state;
	unsigned users;

	/*
	 * The timer: nonzero armed, and the deadline in ticks at which the
	 * thread tries the suspend when the users are still 0 and the state
	 * is ACTIVE.
	 */
	unsigned armed;
	uint64_t deadline;

	/*
	 * The thread that runs the timed suspend (made by the first enable,
	 * NULL before), nonzero stop until fini asked it to leave, nonzero
	 * running until it has left.
	 */
	struct thread *thread;
	unsigned stop;
	unsigned running;

	/* The thread that runs an operation now, NULL when none runs. */
	struct thread *callback_thread;

	/* Suspends that failed in a row: they delay the next try, and at XE_RPM_RETRY_LIMIT stop the tries. */
	unsigned failures;
};

/*
 * Prepares a device's runtime power management.
 *
 * Input: ops and context, the device's operations and what they are
 * given; delay_ms, the delay after the last user (XE_RPM_DELAY_MS).
 * Called at the attach, before anything may get or put.
 *
 * Output: the state DISABLED, 0 users, no timer, no thread.
 *
 * Errors: none.
 */
void
drv_xe_rpm_init(
	struct xe_rpm *rpm,
	const struct xe_rpm_ops *ops,
	void *context,
	uint32_t delay_ms);

/*
 * Lets the device sleep when unused: at the end of the start, after a
 * system resume and after a system suspend that failed.
 *
 * Output: the thread made on the first enable; DISABLED becomes ACTIVE,
 * and with 0 users the timer is armed.  ERROR stays ERROR.  ACTIVE and the
 * other states are left as they are.
 *
 * Returns 0, ENOMEM or the thread creation's errno (the state stays
 * DISABLED), or EIO in ERROR.
 */
int
drv_xe_rpm_enable(
	struct xe_rpm *rpm);

/*
 * Keeps the device awake and unmanaged: before a system suspend and
 * before the stop.  Waits for an operation that runs; a sleeping device
 * is resumed (synchronously, in the caller's thread).
 *
 * Output: DISABLED and no timer on success.  A resume that fails leaves
 * ERROR.
 *
 * Returns 0, or EIO (ERROR, or the resume failed): the caller refuses the
 * system suspend or takes the path that touches no hardware.  May sleep.
 */
int
drv_xe_rpm_disable(
	struct xe_rpm *rpm);

/*
 * Stops the thread and waits for it to leave.  Called after
 * drv_xe_rpm_disable(), at the detach.  Errors: none.
 */
void
drv_xe_rpm_fini(
	struct xe_rpm *rpm);

/*
 * Takes a user: the device is awake when it returns 0.
 *
 * Output: the users raised by 1; a SUSPENDED or SUSPENDING device is
 * resumed (waiting for a suspend that runs to end first).  In DISABLED
 * only the users are raised (the start runs the hardware).
 *
 * Returns 0, or EIO in ERROR or when the resume failed (the users are put
 * back as they were).  Precondition: a context that may sleep, outside
 * every lock of the xe driver and of the GPU core, and not the thread
 * that runs an operation (asserted).
 */
int
drv_xe_rpm_get(
	struct xe_rpm *rpm);

/*
 * Takes a user only if the device is awake and managed: for a read that
 * need not wake the device (the telemetry).
 *
 * Returns 1 with the users raised by 1 in ACTIVE, 0 otherwise (nothing
 * changed).  Never sleeps.
 */
int
drv_xe_rpm_get_if_active(
	struct xe_rpm *rpm);

/*
 * Drops a user taken by a get.  When the users reach 0 in ACTIVE the timer
 * is armed again for the delay.  Any context; never sleeps.  Errors: none.
 */
void
drv_xe_rpm_put(
	struct xe_rpm *rpm);

#endif

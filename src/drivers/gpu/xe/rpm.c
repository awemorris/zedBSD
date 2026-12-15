/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's runtime power management (rpm.h): the users, the delay
 * after the last one, the thread that tries the suspend, and the state.
 * It touches no hardware; the suspend and the resume are its operations.
 *
 * Every field of struct xe_rpm is read and written under its spinlock, and
 * the operations run with the lock given back.  While an operation runs
 * the state is SUSPENDING or RESUMING, which keeps every other caller out:
 * a get and a disable wait for it on the queue, the timed suspend does not
 * start, and the users cannot change.
 */

#include "rpm.h"

#include <kern/clock.h>
#include <kern/klog.h>
#include <kern/lock.h>
#include <kern/panic.h>
#include <kern/sched.h>
#include <kern/thread.h>
#include <kern/waitq.h>

#include <uapi/errno.h>

#include <stdint.h>

static void xe_rpm_wait(struct xe_rpm *rpm);
static void xe_rpm_arm(struct xe_rpm *rpm, uint64_t delay_ms);
static int xe_rpm_resume(struct xe_rpm *rpm, unsigned long *enabled, enum xe_rpm_state done);
static void xe_rpm_suspend(struct xe_rpm *rpm, unsigned long *enabled);
static uint64_t xe_rpm_retry_delay(unsigned failures);
static void xe_rpm_thread(void *argument);

/*
 * Prepares a device's runtime power management.
 *
 * Nothing runs yet: no thread, no timer, the state DISABLED.  The
 * operations are only kept for the first enable, get or disable that needs
 * one.
 */
void
drv_xe_rpm_init(
	struct xe_rpm *rpm,
	const struct xe_rpm_ops *ops,
	void *context,
	uint32_t delay_ms)
{
	/* Keeps what the operations are and what they are given. */
	rpm->ops = ops;
	rpm->context = context;
	rpm->delay_ms = delay_ms;

	/* The lock and the queue every later call uses. */
	spin_init(&rpm->lock, LOCK_RANK_DEVICE, "xe rpm");
	waitq_init(&rpm->queue, "xe rpm");

	/* The device is awake and unmanaged, with no user, until the start enables it. */
	rpm->state = XE_RPM_DISABLED;
	rpm->users = 0U;
	rpm->armed = 0U;
	rpm->deadline = 0U;
	rpm->thread = NULL;
	rpm->stop = 0U;
	rpm->running = 0U;
	rpm->callback_thread = NULL;
	rpm->failures = 0U;
}

/*
 * Lets the device sleep when unused.
 *
 * The first enable makes the thread that runs the timed suspend.  The
 * state becomes ACTIVE and, with no user, the delay starts.
 */
int
drv_xe_rpm_enable(
	struct xe_rpm *rpm)
{
	struct thread *thread;
	unsigned long enabled;
	unsigned need_thread;
	int error;

	/* Refuses a device that cannot be used, and leaves a managed one as it is. */
	enabled = spin_lock_irqsave(&rpm->lock);

	if (rpm->state == XE_RPM_ERROR) {
		spin_unlock_irqrestore(&rpm->lock, enabled);

		return EIO;
	}

	if (rpm->state != XE_RPM_DISABLED) {
		spin_unlock_irqrestore(&rpm->lock, enabled);

		return 0;
	}

	/* The thread is made once, by the first enable. */
	need_thread = 0U;
	if (rpm->thread == NULL) {
		need_thread = 1U;

		/* The thread counts as running from here on, so the teardown always waits for it to leave. */
		rpm->stop = 0U;
		rpm->running = 1U;
	}

	spin_unlock_irqrestore(&rpm->lock, enabled);

	/* Makes the thread that tries the timed suspend. */
	if (need_thread != 0U) {
		error = kthread_create(xe_rpm_thread, rpm, SCHED_PRIORITY_DEFAULT, &thread);
		if (error != 0) {
			enabled = spin_lock_irqsave(&rpm->lock);

			rpm->running = 0U;

			spin_unlock_irqrestore(&rpm->lock, enabled);

			return error;
		}

		/* The thread reclaims itself when it leaves. */
		thread->detached = 1U;

		enabled = spin_lock_irqsave(&rpm->lock);

		rpm->thread = thread;

		spin_unlock_irqrestore(&rpm->lock, enabled);

		thread_start(thread);
	}

	/* Starts managing the device: with no user the delay begins now. */
	enabled = spin_lock_irqsave(&rpm->lock);

	rpm->state = XE_RPM_ACTIVE;
	rpm->failures = 0U;
	if (rpm->users == 0U)
		xe_rpm_arm(rpm, rpm->delay_ms);

	spin_unlock_irqrestore(&rpm->lock, enabled);

	/* Succeeded: the device sleeps once it is unused for the delay. */
	return 0;
}

/*
 * Keeps the device awake and unmanaged.
 *
 * An operation that runs is waited for, and a sleeping device is resumed
 * in the caller's thread.
 */
int
drv_xe_rpm_disable(
	struct xe_rpm *rpm)
{
	struct thread *self;
	unsigned long enabled;
	int error;

	self = curthread;

	enabled = spin_lock_irqsave(&rpm->lock);

	/* A caller inside an operation would wait for itself. */
	if (rpm->callback_thread == self)
		KERN_FATAL("xe rpm: disable from the thread that runs an operation");

	/* Each pass looks at the state once and either finishes or waits for it to change. */
	for (;;) {
		if (rpm->state == XE_RPM_DISABLED) {
			spin_unlock_irqrestore(&rpm->lock, enabled);

			return 0;
		}

		if (rpm->state == XE_RPM_ERROR) {
			spin_unlock_irqrestore(&rpm->lock, enabled);

			return EIO;
		}

		if (rpm->state == XE_RPM_ACTIVE) {
			/* The timer stops, and the thread is told so it does not wait for a deadline. */
			rpm->state = XE_RPM_DISABLED;
			rpm->armed = 0U;
			waitq_wake_all(&rpm->queue);

			spin_unlock_irqrestore(&rpm->lock, enabled);

			return 0;
		}

		if (rpm->state == XE_RPM_SUSPENDED) {
			/* Wakes the device, and the wake ends in DISABLED. */
			error = xe_rpm_resume(rpm, &enabled, XE_RPM_DISABLED);
			if (error != 0) {
				spin_unlock_irqrestore(&rpm->lock, enabled);

				return EIO;
			}

			continue;
		}

		/* SUSPENDING and RESUMING: waits for the operation that runs. */
		xe_rpm_wait(rpm);
	}
}

/*
 * Stops the thread and waits for it to leave.
 */
void
drv_xe_rpm_fini(
	struct xe_rpm *rpm)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&rpm->lock);

	/* A device that was never enabled has no thread. */
	if (rpm->thread == NULL) {
		spin_unlock_irqrestore(&rpm->lock, enabled);

		return;
	}

	/* Asks the thread to leave, and waits until it has. */
	rpm->armed = 0U;
	rpm->stop = 1U;
	waitq_wake_all(&rpm->queue);

	while (rpm->running != 0U)
		xe_rpm_wait(rpm);

	/* The next enable makes a new thread. */
	rpm->thread = NULL;
	rpm->stop = 0U;

	spin_unlock_irqrestore(&rpm->lock, enabled);
}

/*
 * Takes a user: the device is awake when it returns 0.
 *
 * A sleeping device is resumed in the caller's thread, and a device that
 * is going to sleep or waking is waited for first.
 */
int
drv_xe_rpm_get(
	struct xe_rpm *rpm)
{
	struct thread *self;
	unsigned long enabled;
	int error;

	self = curthread;

	enabled = spin_lock_irqsave(&rpm->lock);

	/* A caller inside an operation would wait for itself. */
	if (rpm->callback_thread == self)
		KERN_FATAL("xe rpm: get from the thread that runs an operation");

	/* Each pass looks at the state once and either takes the user or waits for the state to change. */
	for (;;) {
		if (rpm->state == XE_RPM_ERROR) {
			spin_unlock_irqrestore(&rpm->lock, enabled);

			return EIO;
		}

		if (rpm->state == XE_RPM_ACTIVE || rpm->state == XE_RPM_DISABLED) {
			/*
			 * One more user keeps the device awake, and a new use
			 * starts the count of failed suspends over.
			 */
			rpm->users++;
			rpm->armed = 0U;
			rpm->failures = 0U;

			spin_unlock_irqrestore(&rpm->lock, enabled);

			return 0;
		}

		if (rpm->state == XE_RPM_SUSPENDED) {
			/* Wakes the device; the user is taken on the next pass, with the lock held throughout. */
			error = xe_rpm_resume(rpm, &enabled, XE_RPM_ACTIVE);
			if (error != 0) {
				spin_unlock_irqrestore(&rpm->lock, enabled);

				return EIO;
			}

			continue;
		}

		/* SUSPENDING and RESUMING: waits for the operation that runs. */
		xe_rpm_wait(rpm);
	}
}

/*
 * Takes a user only if the device is awake and managed.
 */
int
drv_xe_rpm_get_if_active(
	struct xe_rpm *rpm)
{
	unsigned long enabled;
	int taken;

	/* Takes a user in ACTIVE, and changes nothing in any other state. */
	taken = 0;
	enabled = spin_lock_irqsave(&rpm->lock);

	if (rpm->state == XE_RPM_ACTIVE) {
		rpm->users++;
		rpm->armed = 0U;
		taken = 1;
	}

	spin_unlock_irqrestore(&rpm->lock, enabled);

	/* Reports whether the caller now holds a user. */
	return taken;
}

/*
 * Drops a user, and starts the delay when it was the last one.
 */
void
drv_xe_rpm_put(
	struct xe_rpm *rpm)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&rpm->lock);

	/* A put with no get is a caller's mistake; the count stays where it is. */
	if (rpm->users == 0U) {
		spin_unlock_irqrestore(&rpm->lock, enabled);

		kern_logf("xe: runtime power management: a put without a get\n");

		return;
	}

	/* The last user leaving a managed device starts the delay again. */
	rpm->users--;
	if (rpm->users == 0U && rpm->state == XE_RPM_ACTIVE) {
		rpm->failures = 0U;
		xe_rpm_arm(rpm, rpm->delay_ms);
	}

	spin_unlock_irqrestore(&rpm->lock, enabled);
}

/*
 * Sleeps once on the queue, with the lock given back, until the state may
 * have changed.  The lock is held on entry and on return.
 */
static void
xe_rpm_wait(
	struct xe_rpm *rpm)
{
	uint64_t observed;

	/* Sleeps until a wake of the queue moves its sequence. */
	observed = waitq_sequence(&rpm->queue);
	(void)waitq_sleep(&rpm->queue, &rpm->lock, observed, 0U, 0U);
}

/*
 * Starts the delay before the timed suspend, and tells the thread.  The
 * lock is held.
 */
static void
xe_rpm_arm(
	struct xe_rpm *rpm,
	uint64_t delay_ms)
{
	uint64_t now;

	/* The deadline the thread tries the suspend at, if the users are still 0 then. */
	now = clock_ticks();
	rpm->deadline = now + kern_ms_to_ticks(delay_ms);
	rpm->armed = 1U;

	/* The thread may be asleep with no deadline or with an older one. */
	waitq_wake_all(&rpm->queue);
}

/*
 * Wakes a SUSPENDED device in the caller's thread.  The lock is held on
 * entry and on return (`enabled` is the flags of the latest take).
 *
 * The state is RESUMING while the operation runs, which keeps every other
 * caller waiting.  A success leaves the state `done`; a failure leaves
 * ERROR.  Either way the waiters are woken.
 */
static int
xe_rpm_resume(
	struct xe_rpm *rpm,
	unsigned long *enabled,
	enum xe_rpm_state done)
{
	struct thread *self;
	int error;

	self = curthread;

	/* Claims the wake, so nobody else runs an operation meanwhile. */
	rpm->state = XE_RPM_RESUMING;
	rpm->callback_thread = self;

	spin_unlock_irqrestore(&rpm->lock, *enabled);

	/* Wakes the device, with the lock given back. */
	error = rpm->ops->resume(rpm->context);

	*enabled = spin_lock_irqsave(&rpm->lock);

	/* Records how the wake ended, and lets the waiters see it. */
	rpm->callback_thread = NULL;
	if (error != 0) {
		rpm->state = XE_RPM_ERROR;
	} else {
		rpm->state = done;
	}

	waitq_wake_all(&rpm->queue);

	/* Reports that the device cannot be used. */
	if (error != 0)
		return error;

	/* Succeeded: the device is awake. */
	return 0;
}

/*
 * Tries the timed suspend in the thread.  The lock is held on entry and on
 * return, and the state is ACTIVE with no user on entry.
 *
 * A success leaves SUSPENDED.  A failure leaves ACTIVE, and the next try
 * waits longer each time, until XE_RPM_RETRY_LIMIT failures in a row stop
 * the tries (the next get or put starts them again).
 */
static void
xe_rpm_suspend(
	struct xe_rpm *rpm,
	unsigned long *enabled)
{
	struct thread *self;
	uint64_t delay_ms;
	int error;

	self = curthread;

	/* Claims the suspend, so a get waits for it instead of racing it. */
	rpm->armed = 0U;
	rpm->state = XE_RPM_SUSPENDING;
	rpm->callback_thread = self;

	spin_unlock_irqrestore(&rpm->lock, *enabled);

	/* Puts the device to sleep, with the lock given back. */
	error = rpm->ops->suspend(rpm->context);

	*enabled = spin_lock_irqsave(&rpm->lock);

	rpm->callback_thread = NULL;

	/* A suspend that worked leaves the device asleep. */
	if (error == 0) {
		rpm->state = XE_RPM_SUSPENDED;
		rpm->failures = 0U;
		waitq_wake_all(&rpm->queue);

		return;
	}

	/* A suspend that failed leaves the device awake, and the next try later. */
	rpm->state = XE_RPM_ACTIVE;
	rpm->failures++;
	if (rpm->failures >= XE_RPM_RETRY_LIMIT) {
		kern_logf("xe: runtime suspend failed %u times in a row (%d); no more tries until the next use\n",
			  rpm->failures,
			  error);
	} else {
		delay_ms = xe_rpm_retry_delay(rpm->failures);
		xe_rpm_arm(rpm, delay_ms);
	}

	waitq_wake_all(&rpm->queue);
}

/*
 * Reports how long the next try waits after `failures` failures in a row:
 * XE_RPM_RETRY_FIRST_MS after the first, doubling, at most
 * XE_RPM_RETRY_LONGEST_MS.
 */
static uint64_t
xe_rpm_retry_delay(
	unsigned failures)
{
	uint64_t delay_ms;
	unsigned count;

	/* Doubles the first delay once for every failure after the first. */
	delay_ms = XE_RPM_RETRY_FIRST_MS;
	for (count = 1U;
	     count < failures;
	     count++) {
		delay_ms = delay_ms * 2U;
		if (delay_ms >= XE_RPM_RETRY_LONGEST_MS) {
			delay_ms = XE_RPM_RETRY_LONGEST_MS;
			break;
		}
	}

	/* Reports the wait before the next try. */
	return delay_ms;
}

/*
 * The thread that runs the timed suspend: sleeps until the delay after the
 * last user is over, tries the suspend, and leaves when the stop is asked.
 */
static void
xe_rpm_thread(
	void *argument)
{
	struct xe_rpm *rpm;
	uint64_t deadline;
	uint64_t observed;
	uint64_t now;
	unsigned long enabled;

	rpm = argument;

	enabled = spin_lock_irqsave(&rpm->lock);

	/* Waits for a deadline or a wake, and tries the suspend when the deadline passed. */
	for (;;) {
		if (rpm->stop != 0U)
			break;

		/* Sleeps without a deadline unless a managed, unused device is waiting for its delay. */
		deadline = 0U;
		if (rpm->state == XE_RPM_ACTIVE && rpm->users == 0U && rpm->armed != 0U)
			deadline = rpm->deadline;

		/* A deadline that is over starts the suspend; the lock is given back during it. */
		now = clock_ticks();
		if (deadline != 0U && now >= deadline) {
			xe_rpm_suspend(rpm, &enabled);

			continue;
		}

		/* Sleeps until the deadline, or until a wake of the queue. */
		observed = waitq_sequence(&rpm->queue);
		(void)waitq_sleep(&rpm->queue, &rpm->lock, observed, deadline, 0U);
	}

	/* Reports that the thread has left, so the teardown goes on. */
	rpm->running = 0U;
	waitq_wake_all(&rpm->queue);

	spin_unlock_irqrestore(&rpm->lock, enabled);
}

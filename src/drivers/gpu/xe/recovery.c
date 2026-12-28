/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Recovery of an xe device: the GT reset, the device's failure and
 * reset, its reports, and the function reset before a restart.
 *
 * The GuC resets a hung engine itself and reports the context, which
 * alone fails (context.c).  A GuC that cannot, that stops answering, whose
 * transport breaks, or that leaves a context's scheduling change
 * unanswered is mended only by resetting its GT: anyone may ask the
 * device's recovery thread for it, the GT's receiver thread too, and the
 * thread resets the GT: no new work is taken, the GuC is stopped, the
 * whole GT is reset, every context of the GT fails (the GuC forgot them
 * all), the memory kept for the GT goes back (tlb.c), and the GT is set up
 * again as at its start, from the memory attributes to the GuC's load and
 * the golden images it keeps.  A reset
 * that fails, or a GT that needs one reset too many in a short time,
 * fails the device: new work is refused and every context fails, and only
 * root's device reset brings it back.
 *
 * Before the machine restarts the driver resets the whole function, which
 * stops the microcontrollers and unlocks the WOPCM, so the next system
 * starts the device as after a cold boot.  It also wipes the stolen
 * memory, the firmware's framebuffer with it, so it is never done while
 * the system keeps running.
 */

#include "xe.h"
#include "session.h"
#include "regs.h"
#include <drivers/gpu/gpu.h>
#include <kern/clock.h>
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/kmem.h>
#include <kern/sched.h>
#include <kern/thread.h>

#include <uapi/errno.h>
#include <uapi/xe.h>

/* The status report has a place for each GT and each context state. */
_Static_assert(XE_DIAGNOSE_GTS == XE_GT_COUNT, "a status report entry per GT");
_Static_assert(XE_DIAGNOSE_CONTEXT_STATES >= XE_CONTEXT_STATE_COUNT, "a count per context state");

static void xe_recovery_thread(void *argument);
static int xe_recovery_enter(struct xe_recovery *recovery);
static void xe_recovery_leave(struct xe_recovery *recovery);
static int xe_recovery_reset_gt(struct xe_gt *gt, const char *reason, unsigned asked);
static int xe_recovery_too_often(struct xe_recovery *recovery);
static int xe_recovery_full_reset(struct xe_gt *gt);
static void xe_recovery_status(struct xe_device *device, struct xe_diagnose_status *status);
static int xe_recovery_copy(struct drv_gpu_report *report, const void *source, uint64_t total);

/*
 * Prepares a device's recovery and starts its thread, which sleeps until
 * a GT reset is asked for.
 */
int
drv_xe_recovery_init(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	struct thread *thread;
	int error;

	recovery = &device->recovery;

	/* A recovery prepared by an earlier start is kept. */
	if (recovery->initialized != 0U)
		return 0;

	/* The locks and the queue the thread sleeps on. */
	(void)mutex_init(&recovery->lock, LOCK_RANK_DEVICE, "xe recovery");
	spin_init(&recovery->request_lock, LOCK_RANK_DEVICE, "xe recovery request");
	waitq_init(&recovery->queue, "xe recovery");
	recovery->requested = 0U;
	recovery->stop = 0U;
	recovery->armed = 0U;
	recovery->holds = 0U;
	recovery->busy = 0U;

	/* The thread counts as running from here on, so the teardown always waits for it to leave. */
	recovery->running = 1U;
	error = kthread_create(xe_recovery_thread, device, SCHED_PRIORITY_DEFAULT, &thread);
	if (error != 0) {
		recovery->running = 0U;
		return error;
	}

	/* The thread reclaims itself when it leaves. */
	thread->detached = 1U;
	thread_start(thread);

	recovery->initialized = 1U;

	/* Succeeded: GT resets can be asked for once the start arms them. */
	return 0;
}

/*
 * Lets GT resets be asked for, once the device's start brought its GuCs up.
 */
void
drv_xe_recovery_arm(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	unsigned long enabled;

	recovery = &device->recovery;

	/* A recovery that was never prepared cannot be armed. */
	if (recovery->initialized == 0U)
		return;

	/* From here on an ask is run. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->armed = 1U;

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * Stops a device's recovery thread: no reset is asked for from now on,
 * and the resets that run, the thread's and the device's, are finished
 * first.
 */
void
drv_xe_recovery_fini(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	uint64_t observed;
	unsigned long enabled;

	recovery = &device->recovery;

	/* A recovery that was never prepared has no thread. */
	if (recovery->initialized == 0U)
		return;

	/* Asks the thread to leave and waits until it has. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->armed = 0U;
	recovery->stop = 1U;
	recovery->requested = 0U;
	waitq_wake_all(&recovery->queue);

	/* Sleeps until the thread reports that it has left its loop, and no reset of the device runs. */
	while (recovery->running != 0U || recovery->busy != 0U) {
		observed = waitq_sequence(&recovery->queue);
		(void)waitq_sleep(&recovery->queue, &recovery->request_lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&recovery->request_lock, enabled);

	recovery->initialized = 0U;
}

/*
 * Asks the recovery thread to reset a GT.  A device not yet started, one
 * that failed, or one whose recovery stops ignores the ask; an ask for a
 * GT already asked for keeps its first reason.
 */
void
drv_xe_gt_reset_request(
	struct xe_gt *gt,
	const char *reason)
{
	struct xe_recovery *recovery;
	unsigned long enabled;
	unsigned bit;

	recovery = &gt->device->recovery;
	bit = 1U << gt->index;

	/* A recovery that was never prepared takes no ask. */
	if (recovery->initialized == 0U)
		return;

	/* Records the ask and wakes the thread. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	if (recovery->armed != 0U && recovery->failed == 0U && recovery->stop == 0U && (recovery->requested & bit) == 0U) {
		recovery->requested |= bit;
		recovery->reason[gt->index] = reason;
		waitq_wake_all(&recovery->queue);
	}

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * Drops the reset asked for a GT that was just reset.
 */
void
drv_xe_recovery_settled(
	struct xe_gt *gt)
{
	struct xe_recovery *recovery;
	unsigned long enabled;

	recovery = &gt->device->recovery;

	/* A recovery that was never prepared holds no ask. */
	if (recovery->initialized == 0U)
		return;

	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->requested &= ~(1U << gt->index);

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * Resets an awake GT whose GuC was stopped, unless another reset runs.
 */
int
drv_xe_recovery_reset_idle(
	struct xe_gt *gt)
{
	struct xe_recovery *recovery;
	int taken;
	int error;

	recovery = &gt->device->recovery;

	/* A recovery that was never prepared has no lock to take. */
	if (recovery->initialized == 0U)
		return ENODEV;

	/*
	 * Never waited for: the sleep that asks here does not depend on how
	 * long whoever holds the lock keeps it.
	 */
	taken = mutex_trylock(&recovery->lock);
	if (taken == 0)
		return EBUSY;

	error = xe_recovery_full_reset(gt);

	mutex_unlock(&recovery->lock);

	/* Reports how the reset ended. */
	return error;
}

/*
 * Fails a device: new work is refused, every context of both GTs fails and
 * finishes its jobs, and a reset asked for is dropped.
 */
void
drv_xe_device_fault(
	struct xe_device *device,
	int error)
{
	struct xe_recovery *recovery;
	unsigned long enabled;
	unsigned index;
	unsigned already;

	recovery = &device->recovery;

	/* Marks the failure once. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	already = recovery->failed;
	if (already == 0U) {
		recovery->failed = 1U;
		recovery->failure = error;
		recovery->requested = 0U;
	}

	spin_unlock_irqrestore(&recovery->request_lock, enabled);

	/* A device failed before stays as it is. */
	if (already != 0U)
		return;

	kern_logf("xe: device 8086:%04x failed: %d; new work is refused until a device reset\n",
	    (unsigned)device->product,
	    error);

	/* Refuses new work and fails every context of each present GT, keeping what the GPU may still reach. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		if (device->gts[index].present == 0U)
			continue;

		drv_xe_submission_block(&device->gts[index], EIO, 0U);
		drv_xe_submission_fail(&device->gts[index], error, 0U);
	}
}

/*
 * Resets both GTs of a device and sets them up again, then lets the
 * device take work.  It starts no reset while a sleep holds the recovery:
 * it waits for the release first, with the recovery's lock free.
 */
int
drv_xe_device_reset(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	struct xe_gt *gt;
	unsigned long enabled;
	unsigned index;
	int error;

	recovery = &device->recovery;

	/* A recovery that was never prepared has nothing to reset. */
	if (recovery->initialized == 0U)
		return ENODEV;

	/* Waits for the end of a hold and counts this reset; a device that never started its GuCs, or stops, has nothing to reset. */
	error = xe_recovery_enter(recovery);
	if (error != 0)
		return error;

	/* Resets run one at a time. */
	mutex_lock(&recovery->lock);

	/* The failure is cleared for the reset; a GT that fails it fails the device again. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->failed = 0U;
	recovery->failure = 0;
	recovery->requested = 0U;

	spin_unlock_irqrestore(&recovery->request_lock, enabled);

	/* Resets each present GT, refusing work until it is set up again. */
	error = 0;
	for (index = 0U; index < XE_GT_COUNT; index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		drv_xe_submission_block(gt, EAGAIN, 1U);
		error = xe_recovery_reset_gt(gt, "a device reset was asked for", 0U);
		if (error != 0)
			break;
	}

	mutex_unlock(&recovery->lock);

	/* The reset is through, however it ended. */
	xe_recovery_leave(recovery);

	/* A GT that was not set up again failed the device. */
	if (error != 0)
		return error;

	/* Succeeded: both GTs run again and take work. */
	return 0;
}

/*
 * Fills one piece of one of the device's reports.  The status reads the
 * GuCs' status registers, never while a reset runs.
 */
int
drv_xe_device_diagnose(
	struct xe_device *device,
	struct drv_gpu_report *report)
{
	struct xe_diagnose_status status;
	struct xe_diagnose_context *records;
	struct xe_gt *gt;
	unsigned count;
	int error;

	/* The device's state, read between resets. */
	if (report->kind == XE_DIAGNOSE_STATUS) {
		if (device->recovery.initialized != 0U)
			mutex_lock(&device->recovery.lock);

		xe_recovery_status(device, &status);

		if (device->recovery.initialized != 0U)
			mutex_unlock(&device->recovery.lock);

		error = xe_recovery_copy(report, &status, sizeof(status));
		if (error != 0)
			return error;

		/* Succeeded: the piece of the status is filled. */
		return 0;
	}

	/* The other reports name a present GT. */
	if (report->kind != XE_DIAGNOSE_GUC_LOG && report->kind != XE_DIAGNOSE_CONTEXTS)
		return ENOTSUP;
	if (report->argument >= XE_GT_COUNT || device->gts[report->argument].present == 0U)
		return EINVAL;

	gt = &device->gts[report->argument];

	/* The GuC's log as the GuC wrote it into memory; empty before the GuC's objects exist. */
	if (report->kind == XE_DIAGNOSE_GUC_LOG) {
		if (gt->guc.log.allocated == 0U)
			return xe_recovery_copy(report, NULL, 0U);

		error = xe_recovery_copy(report, gt->guc.log.buffer.address, gt->guc.log.bytes);
		if (error != 0)
			return error;

		/* Succeeded: the piece of the log is filled. */
		return 0;
	}

	/* The GT's contexts, gathered whole and copied piece by piece. */
	records = kern_malloc(XE_CONTEXT_IDS * sizeof(*records));
	if (records == NULL)
		return ENOMEM;

	count = drv_xe_submission_contexts(gt, 0U, records, XE_CONTEXT_IDS);
	if (count > XE_CONTEXT_IDS)
		count = XE_CONTEXT_IDS;

	error = xe_recovery_copy(report, records, (uint64_t)count * sizeof(*records));
	kern_free(records);
	if (error != 0)
		return error;

	/* Succeeded: the piece of the contexts is filled. */
	return 0;
}

/*
 * Resets the device's function before the machine restarts: waits for an
 * earlier reset to be through, clears the done bit, starts the reset,
 * waits for the teardown and then for the device to be set up again, and
 * clears the done bit.  The firmware may forbid the reset.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_device.c
 * (xe_device_shutdown(), xe_driver_flr_disabled(), __xe_driver_flr()).
 */
void
drv_xe_device_flr(
	struct xe_device *device)
{
	const struct xe_mmio *mmio;
	uint32_t protection;
	uint32_t control;
	uint32_t last;
	int error;

	mmio = &device->gts[XE_GT_PRIMARY].mmio;

	/* A device whose registers were never mapped was never touched. */
	if (device->registers_mapped == 0U)
		return;

	/* The firmware may keep the reset for itself. */
	protection = drv_xe_mmio_read32(mmio, XE_REG_FLR_PROTECTED);
	if ((protection & XE_FLR_FORBIDDEN) != 0U) {
		kern_logf("xe: device 8086:%04x: the firmware forbids the function reset\n", (unsigned)device->product);
		device->recovery.flr_result = EPERM;
		return;
	}

	/* An earlier reset must be through, and its done bit cleared. */
	error = drv_xe_mmio_wait32(mmio, XE_REG_FLR_CONTROL, XE_FLR_START, 0U, XE_FLR_TIMEOUT_US, 0, &last);
	if (error != 0) {
		kern_logf("xe: device 8086:%04x: an earlier function reset is not through (0x%08x)\n",
		    (unsigned)device->product,
		    (unsigned)last);
		device->recovery.flr_result = error;
		return;
	}

	drv_xe_mmio_write32(mmio, XE_REG_FLR_STATUS, XE_FLR_DONE);

	/* Starts the reset and waits for the teardown. */
	control = drv_xe_mmio_read32(mmio, XE_REG_FLR_CONTROL);
	drv_xe_mmio_write32(mmio, XE_REG_FLR_CONTROL, control | XE_FLR_START);
	error = drv_xe_mmio_wait32(mmio, XE_REG_FLR_CONTROL, XE_FLR_START, 0U, XE_FLR_TIMEOUT_US, 0, &last);
	if (error != 0) {
		kern_logf("xe: device 8086:%04x: the function reset's teardown did not finish (0x%08x)\n",
		    (unsigned)device->product,
		    (unsigned)last);
		device->recovery.flr_result = error;
		return;
	}

	/* Waits for the hardware and its firmware to be set up again, then clears the done bit. */
	error = drv_xe_mmio_wait32(mmio, XE_REG_FLR_STATUS, XE_FLR_DONE, XE_FLR_DONE, XE_FLR_TIMEOUT_US, 0, &last);
	if (error != 0) {
		kern_logf("xe: device 8086:%04x: the device was not set up again after its function reset (0x%08x)\n",
		    (unsigned)device->product,
		    (unsigned)last);
		device->recovery.flr_result = error;
		return;
	}

	drv_xe_mmio_write32(mmio, XE_REG_FLR_STATUS, XE_FLR_DONE);
	device->recovery.flr_result = 0;
}

/*
 * Counts a device reset as running, once no sleep holds the recovery.
 * Returns 0, or ENODEV for a recovery that is not armed or stops.
 */
static int
xe_recovery_enter(
	struct xe_recovery *recovery)
{
	uint64_t observed;
	unsigned long enabled;
	int error;

	enabled = spin_lock_irqsave(&recovery->request_lock);

	/* Sleeps until the holds end, or no reset can run any more. */
	while (recovery->holds != 0U && recovery->stop == 0U && recovery->armed != 0U) {
		observed = waitq_sequence(&recovery->queue);
		(void)waitq_sleep(&recovery->queue, &recovery->request_lock, observed, 0U, 0U);
	}

	/* Counted under the lock the holds were looked at with, so that a hold from here on waits for the reset. */
	error = ENODEV;
	if (recovery->stop == 0U && recovery->armed != 0U) {
		recovery->busy++;
		error = 0;
	}

	spin_unlock_irqrestore(&recovery->request_lock, enabled);

	/* Reports whether the reset may run. */
	return error;
}

/* Ends a reset that was counted as running, and wakes whoever waits for it. */
static void
xe_recovery_leave(
	struct xe_recovery *recovery)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->busy--;
	waitq_wake_all(&recovery->queue);

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * The recovery thread: sleeps until a GT reset is asked for, runs it, and
 * leaves when the recovery stops.
 */
static void
xe_recovery_thread(
	void *argument)
{
	struct xe_device *device;
	struct xe_recovery *recovery;
	const char *reason;
	uint64_t observed;
	unsigned long enabled;
	unsigned index;
	unsigned ready;
	int wake_error;

	device = argument;
	recovery = &device->recovery;

	/* Takes one asked reset at a time, the primary GT's first. */
	for (;;) {
		enabled = spin_lock_irqsave(&recovery->request_lock);

		/* Sleeps until a reset is asked for and none is held back, or the recovery stops. */
		while ((recovery->requested == 0U || recovery->holds != 0U) && recovery->stop == 0U) {
			observed = waitq_sequence(&recovery->queue);
			(void)waitq_sleep(&recovery->queue, &recovery->request_lock, observed, 0U, 0U);
		}

		/* A stopping recovery runs no more resets. */
		if (recovery->stop != 0U) {
			spin_unlock_irqrestore(&recovery->request_lock, enabled);
			break;
		}

		spin_unlock_irqrestore(&recovery->request_lock, enabled);

		/*
		 * The reset reaches the GT's registers and the GuC's load, so the
		 * device is awake until it is through.  The thread is not yet
		 * busy: a runtime suspend that holds the recovery meanwhile does
		 * not wait for a thread that waits for it.
		 */
		wake_error = drv_xe_rpm_get(&device->rpm);

		/* Takes the ask unless a hold, a stop or another taker came while the device woke. */
		enabled = spin_lock_irqsave(&recovery->request_lock);

		/* The ask is taken only when no stop, hold or other taker stands in its way. */
		ready = 0U;
		if (recovery->stop == 0U && recovery->holds == 0U && recovery->requested != 0U)
			ready = 1U;

		index = 0U;
		reason = NULL;
		if (ready != 0U) {
			/* The lowest GT asked for; its ask is taken, so an ask during the reset asks again. */
			if ((recovery->requested & 1U) == 0U)
				index = 1U;

			recovery->requested &= ~(1U << index);
			reason = recovery->reason[index];

			/* A hold waits for this reset from here on, though it has not taken the lock yet. */
			recovery->busy++;
		}

		spin_unlock_irqrestore(&recovery->request_lock, enabled);

		/* An ask that cannot be taken now is looked at again from the top. */
		if (ready == 0U) {
			if (wake_error == 0)
				drv_xe_rpm_put(&device->rpm);

			continue;
		}

		/* A device that cannot wake has no GT to reset: it fails, so nothing more is made on it. */
		if (wake_error != 0) {
			kern_logf("xe: %s GT: the reset asked for is not run: the device could not be woken: %d\n",
			    device->gts[index].name,
			    wake_error);

			mutex_lock(&recovery->lock);

			drv_xe_device_fault(device, EIO);
			drv_xe_node_report_failure(device, EIO);

			mutex_unlock(&recovery->lock);
		} else {
			/* Resets the GT, one reset of the device at a time. */
			mutex_lock(&recovery->lock);

			(void)xe_recovery_reset_gt(&device->gts[index], reason, 1U);

			mutex_unlock(&recovery->lock);

			drv_xe_rpm_put(&device->rpm);
		}

		/* Tells a hold that waits that the reset is through. */
		xe_recovery_leave(recovery);
	}

	/* Reports that the thread has left, so the teardown goes on. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->running = 0U;
	waitq_wake_all(&recovery->queue);

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * Resets one GT and sets it up again; the caller holds the recovery lock.
 * A reset asked for by a failure (asked nonzero) is not run on a failed
 * device, and one asked too often fails the device instead.  A reset that
 * fails fails the device.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (gt_reset(), do_gt_reset(), do_gt_restart()).
 */
static int
xe_recovery_reset_gt(
	struct xe_gt *gt,
	const char *reason,
	unsigned asked)
{
	struct xe_device *device;
	struct xe_recovery *recovery;
	unsigned long enabled;
	unsigned failed;
	int too_often;
	int error;

	device = gt->device;
	recovery = &device->recovery;

	/* A failed device waits for root's reset; an asked reset that comes too often fails the device. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	failed = recovery->failed;

	spin_unlock_irqrestore(&recovery->request_lock, enabled);

	if (asked != 0U && failed != 0U)
		return EIO;

	too_often = 0;
	if (asked != 0U)
		too_often = xe_recovery_too_often(recovery);
	if (too_often != 0) {
		kern_logf("xe: %s GT: %u resets within %u ms; the device is failed instead\n",
		    gt->name,
		    XE_RECOVERY_BURST,
		    XE_RECOVERY_BURST_MS);
		drv_xe_device_fault(device, EIO);
		drv_xe_node_report_failure(device, EIO);
		return EIO;
	}

	kern_logf("xe: %s GT: reset: %s\n", gt->name, reason != NULL ? reason : "asked for");

	/* No new work while the GT is reset, the render C-states come back, and the GuC stops. */
	drv_xe_submission_block(gt, EAGAIN, 0U);
	drv_xe_power_stop(gt);
	drv_xe_guc_halt(gt);

	/* Resets the whole GT and sets it up again, awake. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error == 0) {
		error = xe_recovery_full_reset(gt);

		/* The GuC forgot every context: each fails, the abandoned ones go, and an ask made before is met. */
		if (error == 0) {
			drv_xe_submission_fail(gt, EIO, 1U);
			drv_xe_recovery_settled(gt);
		}

		/* The memory attributes, then the GuC's whole start, from its WOPCM to its submission. */
		if (error == 0)
			error = drv_xe_gt_program_attributes(gt);
		if (error == 0)
			error = drv_xe_guc_start(gt);

		drv_xe_gt_sleep(gt, XE_WAKE_GT);
	}

	/* A GT not set up again fails the device. */
	if (error != 0) {
		recovery->reset_failures++;
		kern_logf("xe: %s GT: reset failed: %d\n", gt->name, error);
		drv_xe_guc_halt(gt);
		drv_xe_device_fault(device, EIO);

		/* A reset the device's own recovery ran tells the GPU framework; root's reset answers with its error. */
		if (asked != 0U)
			drv_xe_node_report_failure(device, EIO);
		return error;
	}

	recovery->resets[gt->index]++;
	drv_xe_submission_block(gt, 0, 0U);
	kern_logf("xe: %s GT: reset done; the GuC runs again\n", gt->name);

	/* Succeeded: the GT takes work again. */
	return 0;
}

/*
 * Records the start of an asked reset and reports nonzero when the resets
 * before it came too often: the oldest of the last XE_RECOVERY_BURST
 * started within XE_RECOVERY_BURST_MS.
 */
static int
xe_recovery_too_often(
	struct xe_recovery *recovery)
{
	uint64_t now;
	uint64_t oldest;
	uint64_t burst;

	now = clock_ticks();
	burst = kern_ms_to_ticks(XE_RECOVERY_BURST_MS);
	oldest = recovery->burst[recovery->burst_next];

	/* Keeps this start in place of the oldest. */
	recovery->burst[recovery->burst_next] = now;
	recovery->burst_next = (recovery->burst_next + 1U) % XE_RECOVERY_BURST;

	/* Too often when the oldest kept start is recent (a start never kept reads 0). */
	if (oldest != 0U && now - oldest < burst)
		return 1;

	/* Not too often. */
	return 0;
}

/*
 * Resets the whole GT and waits for the hardware to finish; the GT domain
 * is awake.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (do_gt_reset()).
 */
static int
xe_recovery_full_reset(
	struct xe_gt *gt)
{
	uint32_t last;
	int error;

	/* Asks for the reset and waits for the bit to clear. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_GT_RESET, XE_GT_RESET_FULL);
	error = drv_xe_mmio_wait32(&gt->mmio,
				   XE_REG_GT_RESET,
				   XE_GT_RESET_FULL,
				   0U,
				   XE_GT_RESET_FULL_TIMEOUT_US,
				   0,
				   &last);
	if (error != 0) {
		kern_logf("xe: %s GT: the GT reset did not finish (0x%08x)\n", gt->name, (unsigned)last);
		return error;
	}

	/* Nothing of the GT runs from here: its GuC is not loaded. */
	gt->guc.loaded = 0U;

	/* Succeeded: the GT is reset. */
	return 0;
}

/* Fills the status report; the caller holds the recovery lock when the recovery exists. */
static void
xe_recovery_status(
	struct xe_device *device,
	struct xe_diagnose_status *status)
{
	struct xe_diagnose_context *records;
	struct xe_diagnose_gt *entry;
	struct xe_gt *gt;
	unsigned count;
	unsigned index;
	unsigned context;
	unsigned long enabled;
	int awake;

	kern_memset(status, 0, sizeof(*status));
	status->version = XE_DIAGNOSE_VERSION;
	status->size = sizeof(*status);
	status->product = device->product;
	status->failed = device->recovery.failed;
	status->failure = device->recovery.failure;
	status->flr_result = device->recovery.flr_result;
	status->reset_failures = device->recovery.reset_failures;
	status->interrupts = device->irq_served;
	status->interrupt_strays = device->irq_strays;

	/* The contexts are counted from records gathered once for both GTs. */
	records = kern_malloc(XE_CONTEXT_IDS * sizeof(*records));

	/* Each present GT's GuC, transport, submission and contexts. */
	for (index = 0U; index < XE_GT_COUNT; index++) {
		gt = &device->gts[index];
		entry = &status->gts[index];
		if (gt->present == 0U)
			continue;

		entry->present = 1U;
		entry->guc_loaded = gt->guc.loaded;
		entry->transport_enabled = gt->guc.ct.enabled;
		entry->transport_broken = gt->guc.ct.broken;
		entry->submission_enabled = gt->submission.enabled;
		entry->engine_count = gt->submission.engine_count;
		entry->resets = device->recovery.resets[index];
		entry->events = gt->submission.events;
		entry->strays = gt->submission.strays;

		/* Why work is refused. */
		if (gt->submission.initialized != 0U) {
			enabled = spin_lock_irqsave(&gt->submission.state_lock);

			entry->blocked = gt->submission.blocked;

			spin_unlock_irqrestore(&gt->submission.state_lock, enabled);
		}

		/* The GuC's status register, read with the GT awake once the registers are mapped. */
		awake = ENODEV;
		if (device->registers_mapped != 0U)
			awake = drv_xe_gt_wake(gt, XE_WAKE_GT);
		if (awake == 0) {
			entry->guc_status = drv_xe_mmio_read32(&gt->mmio, XE_REG_GUC_STATUS);
			drv_xe_gt_sleep(gt, XE_WAKE_GT);
		}

		/* The contexts by state, and those that failed. */
		if (records == NULL)
			continue;

		count = drv_xe_submission_contexts(gt, 0U, records, XE_CONTEXT_IDS);
		if (count > XE_CONTEXT_IDS)
			count = XE_CONTEXT_IDS;

		for (context = 0U; context < count; context++) {
			if (records[context].state < XE_DIAGNOSE_CONTEXT_STATES)
				entry->contexts[records[context].state]++;
			if (records[context].error != 0)
				entry->contexts_failed++;
		}
	}

	if (records != NULL)
		kern_free(records);
}

/*
 * Copies one piece of a report of total bytes into the report's buffer,
 * from the report's offset: as much as the buffer holds.
 */
static int
xe_recovery_copy(
	struct drv_gpu_report *report,
	const void *source,
	uint64_t total)
{
	uint64_t left;
	uint32_t bytes;

	report->total = total;
	report->bytes = 0U;

	/* Only the total was asked for, or the offset is past the end. */
	if (report->capacity == 0U || report->offset >= total)
		return 0;

	/* As much of the rest as the buffer holds. */
	left = total - report->offset;
	bytes = report->capacity;
	if ((uint64_t)bytes > left)
		bytes = (uint32_t)left;

	kern_memcpy(report->buffer, (const uint8_t *)source + report->offset, bytes);
	report->bytes = bytes;

	/* Succeeded: the piece is copied. */
	return 0;
}

/*
 * ==== The sleep ====
 */

/*
 * Keeps the recovery thread from starting a GT reset: waits for the one it
 * runs, and keeps the asks made meanwhile until the release.
 */
void
drv_xe_recovery_hold(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	uint64_t observed;
	unsigned long enabled;

	recovery = &device->recovery;

	/* A recovery that was never prepared has no thread to hold. */
	if (recovery->initialized == 0U)
		return;

	/* The thread takes no ask from now on, and the one it has taken ends. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	recovery->holds++;
	while (recovery->busy != 0U) {
		observed = waitq_sequence(&recovery->queue);
		(void)waitq_sleep(&recovery->queue, &recovery->request_lock, observed, 0U, 0U);
	}

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/* Ends the hold of the recovery: an ask kept meanwhile runs now. */
void
drv_xe_recovery_release(
	struct xe_device *device)
{
	struct xe_recovery *recovery;
	unsigned long enabled;

	recovery = &device->recovery;

	/* A recovery that was never prepared was never held. */
	if (recovery->initialized == 0U)
		return;

	/* Lets the thread take the ask it kept. */
	enabled = spin_lock_irqsave(&recovery->request_lock);

	if (recovery->holds != 0U)
		recovery->holds--;

	waitq_wake_all(&recovery->queue);

	spin_unlock_irqrestore(&recovery->request_lock, enabled);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe device's sleeps: the system suspend and resume (S0ix) and the
 * runtime suspend and resume (D3hot).
 *
 * This file only orders the steps other files carry out: the GTs' work
 * and GuCs (context.c, guc.c, power.c), the GGTT (ggtt.c), the interrupts
 * (irq.c), the recovery (recovery.c), the display (display/) and the PCI
 * function's power (the PCI core).  A suspend that fails undoes the steps
 * it did, the failed one included, in the resume's order; a resume tries
 * every step and returns the first errno.
 *
 * A sleep shows nothing about what a GT still reaches.  A GT that has a job
 * ended before its seqno, a context the GuC did not take down or memory
 * that waits for its reset, or whose GuC did not stop, is reset at the
 * sleep, where no job runs; any other GT sleeps without a reset.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_suspend(), xe_pm_resume(), xe_pm_runtime_suspend(),
 * xe_pm_runtime_resume()).
 */

#include "xe.h"
#include "regs.h"
#include "display/backlight.h"
#include "display/bootfb.h"
#include "display/native.h"
#include "display/outputs.h"
#include "display/tc.h"
#include <kern/kcrt.h>
#include <kern/klog.h>
#include <kern/lock.h>

#include <uapi/errno.h>

/* How long a GT's work may take to end before a system suspend gives up (EBUSY), in milliseconds. */
#define XE_PM_QUIESCE_MS		2000U

/*
 * How long a GT's work may take to end before a runtime suspend gives up
 * (EBUSY), in milliseconds.  The suspend runs with no user, so the work
 * that is left is the tail of a job that ended a moment ago.
 */
#define XE_PM_RUNTIME_QUIESCE_MS	100U

/*
 * How far a suspend took one GT, for the undo.
 *
 * NONE: nothing was done to the GT (its wake failed or it was not reached).
 * STOPPED: the GT's power management was stopped but its GuC park failed,
 * so the GuC still runs and the contexts are still registered with it.
 * PARKED: the GuC was parked and let go and the contexts forgotten.
 */
enum xe_pm_depth {
	XE_PM_DEPTH_NONE = 0,
	XE_PM_DEPTH_STOPPED,
	XE_PM_DEPTH_PARKED
};

/*
 * What one suspend did, so that a failure undoes exactly that, the failed
 * step included.
 *
 * It lives on the stack of the suspend, from the first step to its end.
 * A step is marked before it runs, so a step that stopped half way is
 * undone too.  Every field is zero before the step it names.
 */
struct xe_pm_done {
	/* The recovery's hold was taken. */
	unsigned recovery_held;

	/* Bit n: GT n's contexts were asked to quiesce (a failed quiesce included). */
	unsigned quiesced_gts;

	/* The display's first half ran (the DC states held off for the sleep). */
	unsigned display_first;

	/* The GGTT's park was tried. */
	unsigned ggtt_parked;

	/* How far each GT's step went. */
	enum xe_pm_depth depth[XE_GT_COUNT];

	/* The interrupts were turned off. */
	unsigned irq_off;

	/* The display core's power down was tried. */
	unsigned core_down;
};

/*
 * What one runtime suspend did, so that a failure undoes exactly that, the
 * failed step included.  It lives on the stack of the suspend; a step is
 * marked before it runs.
 */
struct xe_pm_runtime_done {
	/* The recovery's hold was taken. */
	unsigned recovery_held;

	/* Bit n: GT n's contexts were asked to quiesce (a failed quiesce included). */
	unsigned quiesced_gts;

	/* The display's park was tried. */
	unsigned display_parked;

	/* How far each GT's step went. */
	enum xe_pm_depth depth[XE_GT_COUNT];

	/* The interrupts were turned off. */
	unsigned irq_off;

	/* The PCI state was saved and the function was asked to go to D3hot; an undo discards the state. */
	unsigned pci_saved;
};

/* Forward declarations of the static functions. */
static void xe_pm_note(int *first, int error);
static void xe_pm_log_failure(const char *step, int error);
static unsigned xe_pm_has_display(const struct xe_device *device);
static int xe_pm_c6_off(struct xe_gt *gt);
static void xe_pm_gt_forget(struct xe_gt *gt);
static int xe_pm_gt_down(struct xe_gt *gt, enum xe_pm_depth *depth);
static int xe_pm_gt_up(struct xe_gt *gt, enum xe_pm_depth depth);
static int xe_pm_display_after(struct xe_device *device);
static int xe_pm_wake_steps(struct xe_device *device, const struct xe_pm_done *done, unsigned c6_off);
static void xe_pm_irq_off(struct xe_device *device);
static void xe_pm_rpm_enable(struct xe_device *device);
static int xe_pm_runtime_wake_steps(struct xe_device *device, const struct xe_pm_runtime_done *done);

/*
 * Puts a device to sleep for a system suspend.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_suspend()): the GT's work ends, the display goes dark, the GuC
 * lets the driver's state go, the interrupts are reset and the display core
 * powers down.
 */
int
drv_xe_device_suspend(
	struct xe_device *device)
{
	struct xe_pm_done done;
	struct xe_de *de;
	struct xe_gt *gt;
	unsigned display;
	unsigned index;
	int first;
	int error;

	/* Leaves a device the hardware of which was not touched, or was given back, as it is. */
	if (device->state == XE_DEVICE_PENDING ||
	    device->state == XE_DEVICE_HELD_BEFORE ||
	    device->state == XE_DEVICE_STOPPED)
		return 0;

	/* Refuses a device that is being brought up. */
	if (device->state == XE_DEVICE_STARTING) {
		kern_logf("xe: pm: the device is starting; the sleep is refused\n");
		return EBUSY;
	}

	/*
	 * Wakes a device the runtime power management put to sleep, and keeps
	 * it from sleeping again until the system resumes.  One that cannot
	 * be woken has no hardware to put to sleep.
	 */
	error = drv_xe_rpm_disable(&device->rpm);
	if (error != 0) {
		xe_pm_log_failure("runtime wake", error);
		return EIO;
	}

	/* A device held after the start has no display; only a published one has. */
	display = xe_pm_has_display(device);

	/* Refuses a sleep the display cannot make: no native display, a failed core or a stopped CD clock. */
	if (display != 0U) {
		error = drv_xe_native_sleep_allowed(device);
		if (error != 0) {
			/* The device stays as it was: the runtime power management goes on. */
			xe_pm_rpm_enable(device);
			return error;
		}
	}

	kern_memset(&done, 0, sizeof(done));
	first = 0;

	/* Keeps the recovery from starting a GT reset until the resume ends. */
	done.recovery_held = 1U;
	drv_xe_recovery_hold(device);

	/* Waits until every GT's work ended and makes later work wait for the wake. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		done.quiesced_gts |= 1U << index;
		error = drv_xe_submission_quiesce(gt, XE_PM_QUIESCE_MS);
		if (error != 0) {
			xe_pm_log_failure("quiesce", error);
			xe_pm_note(&first, error);
			goto undo;
		}
	}

	/*
	 * Puts the display's first half to sleep, in the reverse of the order
	 * it wakes: the DC states are held off for the whole sleep, the light
	 * and the external outputs go, then the panel, then the Type-C ports.
	 */
	if (display != 0U) {
		done.display_first = 1U;
		de = drv_xe_native_de(device);
		if (de != NULL)
			drv_xe_de_dc_off_get(de, XE_DC_SLEEP);

		drv_xe_backlight_sleep(device);
		drv_xe_outputs_sleep(device);
		drv_xe_bootfb_sleep(device);
		drv_xe_tc_sleep(device);
	}

	/* Stops the GGTT's table from being written; the resume writes it back from the records. */
	done.ggtt_parked = 1U;
	error = drv_xe_ggtt_park(device);
	if (error != 0) {
		xe_pm_log_failure("ggtt park", error);
		xe_pm_note(&first, error);
		goto undo;
	}

	/* Takes each GT's power management and GuC out of the driver's state. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		error = xe_pm_gt_down(gt, &done.depth[index]);
		if (error != 0) {
			xe_pm_log_failure("GuC park", error);
			xe_pm_note(&first, error);
			goto undo;
		}
	}

	/*
	 * Keeps a handler that still runs from turning the tile master back
	 * on, then turns every interrupt source off.
	 */
	done.irq_off = 1U;
	xe_pm_irq_off(device);

	/* Powers the display core down, as far as DC9. */
	if (display != 0U) {
		done.core_down = 1U;
		error = drv_xe_native_core_down(device);
		if (error != 0) {
			xe_pm_log_failure("display core down", error);
			xe_pm_note(&first, error);
			goto undo;
		}
	}

	/* Drops the residency's reference, as the hardware's count starts again. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		drv_xe_power_forget_residency(gt);
	}

	/* Marks the device asleep for the resume. */
	device->suspended = 1U;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: pm: suspended\n");

	/* Succeeded: the hardware may lose its power. */
	return 0;

undo:
	/* Undoes what was done, the failed step included, in the resume's order. */
	(void)xe_pm_wake_steps(device, &done, 0U);
	kern_logf("xe: pm: the suspend failed: %d\n", first);

	/* The device stays as it was: the runtime power management goes on. */
	xe_pm_rpm_enable(device);

	/* Reports the first failure. */
	return first;
}

/*
 * Wakes a device after a system suspend.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_resume()): the C-states are turned off and the tile's
 * workarounds applied, the display core comes up, the interrupts are
 * turned on, each GT's GuC starts again, and the display comes back.
 * Linux's wait for the PCODE (xe_pcode_ready()) and the tile workaround
 * 22010954014 (xe_wa_apply_tile_workarounds()) apply to discrete and DG2
 * devices only; this driver's devices are integrated graphics, so they
 * are not done.
 */
int
drv_xe_device_resume(
	struct xe_device *device)
{
	struct xe_pm_done done;
	unsigned display;
	unsigned index;
	int first;

	/* Leaves a device that did not sleep as it is. */
	if (device->suspended == 0U)
		return 0;

	/* Every step of the suspend that a published device ran, and only those of a held one. */
	display = xe_pm_has_display(device);

	kern_memset(&done, 0, sizeof(done));
	done.recovery_held = 1U;
	done.display_first = display;
	done.core_down = display;
	done.ggtt_parked = 1U;
	done.irq_off = 1U;

	/* Every GT was taken down all the way. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		if (device->gts[index].present == 0U)
			continue;

		done.quiesced_gts |= 1U << index;
		done.depth[index] = XE_PM_DEPTH_PARKED;
	}

	/* Runs the steps in the resume's order, every one whatever failed before it. */
	first = xe_pm_wake_steps(device, &done, 1U);

	/* Ends the sleep. */
	device->suspended = 0U;
	kern_logf_debug(KERN_LOG_CLASS_XE, "xe: pm: resumed\n");

	/* Lets the device sleep when unused again. */
	xe_pm_rpm_enable(device);

	/* Reports the first failure, or 0. */
	return first;
}

/*
 * Puts an unused device to sleep (D3hot): the runtime power management's
 * suspend operation.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_runtime_suspend(), the D3hot path): the GT's work ends, the
 * display parks, the GuC lets the driver's state go, the interrupts are
 * reset, and the function's configuration is saved before it goes to
 * D3hot.  The display core stays up and the GGTT's table stays written: a
 * function in D3hot keeps its memory (Linux powers them down only for
 * D3cold).
 */
int
drv_xe_device_runtime_suspend(
	struct xe_device *device)
{
	struct xe_pm_runtime_done done;
	struct xe_gt *gt;
	unsigned index;
	int error;

	kern_memset(&done, 0, sizeof(done));

	/* Keeps the recovery from starting a GT reset until the runtime resume ends. */
	done.recovery_held = 1U;
	drv_xe_recovery_hold(device);

	/* Waits until every GT's work ended and makes later work wait for the wake. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		done.quiesced_gts |= 1U << index;
		error = drv_xe_submission_quiesce(gt, XE_PM_RUNTIME_QUIESCE_MS);
		if (error != 0) {
			xe_pm_log_failure("runtime quiesce", error);
			goto undo;
		}
	}

	/* Stops the hotplug thread and lowers the display's power demand; nothing is lit. */
	done.display_parked = 1U;
	drv_xe_display_runtime_park(device);

	/* Takes each GT's power management and GuC out of the driver's state. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		error = xe_pm_gt_down(gt, &done.depth[index]);
		if (error != 0) {
			xe_pm_log_failure("runtime GuC park", error);
			goto undo;
		}
	}

	/* Turns every interrupt source off. */
	done.irq_off = 1U;
	xe_pm_irq_off(device);

	/* Keeps the function's configuration for the wake, which a function that loses it in D3hot needs. */
	error = drv_pci_device_save_state(device->pci, &device->pci_saved);
	if (error != 0) {
		xe_pm_log_failure("PCI save", error);
		goto undo;
	}

	/* Puts the function to sleep. */
	done.pci_saved = 1U;
	error = drv_pci_device_set_power_state(device->pci, DRV_PCI_D3_HOT);
	if (error != 0) {
		xe_pm_log_failure("D3hot", error);
		goto undo;
	}

	/* Marks the device asleep for the runtime resume. */
	device->runtime_suspended = 1U;

	/* Succeeded: the function is in D3hot and the recovery stays held. */
	return 0;

undo:
	/* Undoes what was done, the failed step included, in the runtime resume's order. */
	(void)xe_pm_runtime_wake_steps(device, &done);

	/* Reports the failure. */
	return error;
}

/*
 * Wakes a device from D3hot: the runtime power management's resume
 * operation.  Every step is tried and the first failure is reported.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_runtime_resume(), the D3hot path).
 */
int
drv_xe_device_runtime_resume(
	struct xe_device *device)
{
	struct xe_pm_runtime_done done;
	unsigned index;
	int first;
	int error;

	/* Leaves a device that did not sleep as it is. */
	if (device->runtime_suspended == 0U)
		return 0;

	first = 0;

	/* Every step of the runtime suspend was done, the PCI state's save included. */
	kern_memset(&done, 0, sizeof(done));
	done.recovery_held = 1U;
	done.display_parked = 1U;
	done.irq_off = 1U;
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		if (device->gts[index].present == 0U)
			continue;

		done.quiesced_gts |= 1U << index;
		done.depth[index] = XE_PM_DEPTH_PARKED;
	}

	/* Brings the function back to D0 and writes its configuration back. */
	error = drv_pci_device_set_power_state(device->pci, DRV_PCI_D0);
	if (error != 0) {
		xe_pm_log_failure("D0", error);
		xe_pm_note(&first, error);
	}

	error = drv_pci_device_restore_state(device->pci, &device->pci_saved);
	if (error != 0) {
		xe_pm_log_failure("PCI restore", error);
		xe_pm_note(&first, error);
	}

	/* Runs the rest in the order a failed suspend's undo does. */
	error = xe_pm_runtime_wake_steps(device, &done);
	xe_pm_note(&first, error);

	/* Ends the sleep. */
	device->runtime_suspended = 0U;

	/* Reports the first failure, or 0. */
	return first;
}

/* Records the first failure of a run of steps. */
static void
xe_pm_note(
	int *first,
	int error)
{
	/* Keeps the first errno; later failures are only logged. */
	if (*first == 0)
		*first = error;
}

/* Logs a step that failed. */
static void
xe_pm_log_failure(
	const char *step,
	int error)
{
	kern_logf("xe: pm: %s failed: %d\n", step, error);
}

/* Reports whether the sleep includes the display: a published device has one, a held one does not. */
static unsigned
xe_pm_has_display(
	const struct xe_device *device)
{
	/* Only a published device's display was brought up. */
	if (device->state == XE_DEVICE_PUBLISHED)
		return 1U;

	/* Succeeded: the sleep leaves the display alone. */
	return 0U;
}

/*
 * Turns a GT's render C-states off, with the GT awake, as the resume's
 * first step does before anything else runs.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt_idle.c
 * (xe_gt_idle_disable_c6()).
 */
static int
xe_pm_c6_off(
	struct xe_gt *gt)
{
	int error;

	/* Wakes the GT, whose registers hold the C-state controls. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return error;

	/* Turns the render C-states off and clears their state. */
	drv_xe_mmio_write32(&gt->mmio, XE_REG_RENDER_SLEEP_CONTROL, 0U);
	drv_xe_mmio_write32(&gt->mmio, XE_REG_RENDER_SLEEP_STATE, 0U);

	drv_xe_gt_sleep(gt, XE_WAKE_GT);

	/* Succeeded: the C-states are off. */
	return 0;
}

/* Forgets an awake GT's contexts for the sleep, resetting the GT first when something of it is not shown let go. */
static void
xe_pm_gt_forget(
	struct xe_gt *gt)
{
	unsigned reset;
	int wanted;
	int error;

	/* A GuC that did not stop may run anything. */
	wanted = drv_xe_submission_unsettled(gt);
	if (gt->guc.loaded != 0U)
		wanted = 1;

	reset = 0U;
	if (wanted != 0) {
		error = drv_xe_recovery_reset_idle(gt);
		if (error == 0)
			reset = 1U;
		else
			kern_logf("xe: pm: %s GT: the reset at the sleep failed: %d\n", gt->name, error);
	}

	drv_xe_submission_forget(gt, reset);

	/* A reset asked for before is met. */
	if (reset != 0U)
		drv_xe_recovery_settled(gt);
}

/*
 * Takes one GT's power management and GuC out of the driver's state for
 * the sleep, with the GT awake, and records how far it went.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (xe_gt_suspend()) and drivers/gpu/drm/xe/xe_guc.c (xe_guc_suspend()).
 */
static int
xe_pm_gt_down(
	struct xe_gt *gt,
	enum xe_pm_depth *depth)
{
	int error;

	/* Wakes the GT; a refused wake leaves nothing done. */
	*depth = XE_PM_DEPTH_NONE;
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0)
		return error;

	/* Takes the render C-states back from the GuC. */
	drv_xe_power_stop(gt);
	*depth = XE_PM_DEPTH_STOPPED;

	/* Makes the GuC drop what it keeps of the driver; on success it is let go. */
	error = drv_xe_guc_park_for_sleep(gt);
	if (error == 0) {
		/* The GuC no longer knows the contexts; each registers again at its next submit. */
		xe_pm_gt_forget(gt);
		*depth = XE_PM_DEPTH_PARKED;
	}

	drv_xe_gt_sleep(gt, XE_WAKE_GT);

	/* Reports the park's result. */
	return error;
}

/*
 * Starts one GT's GuC again, with the GT awake; a GT whose GuC still ran
 * (the park failed) is first stopped and its contexts forgotten, so the
 * start finds the state a parked GT has.  A GT that does not come up is
 * handed to the recovery's reset, which runs once the resume ends.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_gt.c
 * (xe_gt_resume()) and drivers/gpu/drm/xe/xe_guc.c (xe_guc_sanitize()).
 */
static int
xe_pm_gt_up(
	struct xe_gt *gt,
	enum xe_pm_depth depth)
{
	int error;

	/* Wakes the GT; a refused wake leaves the GT to the recovery. */
	error = drv_xe_gt_wake(gt, XE_WAKE_GT);
	if (error != 0) {
		xe_pm_log_failure("GT wake", error);
		drv_xe_gt_reset_request(gt, "the GT did not wake after a sleep");
		return error;
	}

	/* Brings a GuC the park left running to the state a parked one has. */
	if (depth == XE_PM_DEPTH_STOPPED) {
		drv_xe_guc_halt(gt);
		xe_pm_gt_forget(gt);
	}

	/* Programs the GT's memory attributes, which the GuC's load relies on. */
	error = drv_xe_gt_program_attributes(gt);
	if (error != 0) {
		xe_pm_log_failure("memory attributes", error);
	} else {
		/*
		 * Starts the GuC again, which brings the engines, the transport and the power management up.
		 * No job runs: the submission sleeps until the wake step, and a job's reserve would wait for it for ever.
		 */
		error = drv_xe_guc_restart(gt);
		if (error != 0)
			xe_pm_log_failure("GuC start", error);
	}

	drv_xe_gt_sleep(gt, XE_WAKE_GT);

	/* Hands a GT that did not come up to the recovery. */
	if (error != 0)
		drv_xe_gt_reset_request(gt, "the GuC did not start after a sleep");

	/* Reports why the GT did not come up, or 0. */
	return error;
}

/*
 * Wakes the display's second half: the Type-C ports, the panel, the
 * external outputs, the light, then the DC states are let go.
 */
static int
xe_pm_display_after(
	struct xe_device *device)
{
	struct xe_de *de;
	int first;
	int error;

	first = 0;

	/* Reads the Type-C ports' live status again. */
	drv_xe_tc_wake(device);

	/* Lights the panel again from cold when its power is wanted on. */
	error = drv_xe_bootfb_wake(device);
	if (error != 0) {
		xe_pm_log_failure("panel wake", error);
		xe_pm_note(&first, error);
	}

	/* Enables the external outputs' hotplug detection. */
	error = drv_xe_outputs_wake(device);
	if (error != 0) {
		xe_pm_log_failure("outputs wake", error);
		xe_pm_note(&first, error);
	}

	/* Lets the light follow the panel. */
	drv_xe_backlight_wake(device);

	/* Ends the sleep's hold of the DC states, which lets them be enabled. */
	de = drv_xe_native_de(device);
	if (de != NULL)
		drv_xe_de_dc_off_put(de, XE_DC_SLEEP);

	/* Reports the first failure, or 0. */
	return first;
}

/*
 * Runs the resume's steps for what a suspend did, in the resume's order,
 * every one whatever failed before it, and reports the first failure.  The
 * resume runs it with everything done and the C-states step; a suspend
 * that failed runs it with what it did, the failed step included, and no
 * C-states step (the GT never lost its power).
 */
static int
xe_pm_wake_steps(
	struct xe_device *device,
	const struct xe_pm_done *done,
	unsigned c6_off)
{
	struct xe_gt *gt;
	unsigned index;
	int first;
	int error;

	first = 0;

	/* Turns each GT's render C-states off before anything else runs. */
	if (c6_off != 0U) {
		for (index = 0U;
		     index < XE_GT_COUNT;
		     index++) {
			gt = &device->gts[index];
			if (gt->present == 0U)
				continue;

			error = xe_pm_c6_off(gt);
			if (error != 0) {
				xe_pm_log_failure("C-states off", error);
				xe_pm_note(&first, error);
			}
		}
	}

	/* Brings the display core up, as far as the base clock. */
	if (done->core_down != 0U) {
		error = drv_xe_native_core_up(device);
		if (error != 0) {
			xe_pm_log_failure("display core up", error);
			xe_pm_note(&first, error);
		}
	}

	/* Writes the GGTT's table back from the records, before anything reads through it. */
	if (done->ggtt_parked != 0U) {
		error = drv_xe_ggtt_restore(device);
		if (error != 0) {
			xe_pm_log_failure("ggtt restore", error);
			xe_pm_note(&first, error);
		}
	}

	/* Turns the interrupt master back on. */
	if (done->irq_off != 0U) {
		error = drv_xe_irq_rearm(device);
		if (error != 0) {
			xe_pm_log_failure("interrupt rearm", error);
			xe_pm_note(&first, error);
		}
	}

	/* Starts each taken-down GT's GuC again. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		if (done->depth[index] == XE_PM_DEPTH_NONE)
			continue;

		error = xe_pm_gt_up(gt, done->depth[index]);
		xe_pm_note(&first, error);
	}

	/* Lets the contexts that waited for the sleep go on. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if ((done->quiesced_gts & (1U << index)) == 0U)
			continue;

		drv_xe_submission_wake(gt);
	}

	/* Wakes the display's second half. */
	if (done->display_first != 0U) {
		error = xe_pm_display_after(device);
		xe_pm_note(&first, error);
	}

	/* Lets the recovery reset a GT again. */
	if (done->recovery_held != 0U)
		drv_xe_recovery_release(device);

	/* Reports the first failure, or 0. */
	return first;
}

/*
 * Turns the interrupts off: a handler that still runs is kept from turning
 * the tile master back on, then every interrupt source is turned off.
 */
static void
xe_pm_irq_off(
	struct xe_device *device)
{
	unsigned long enabled;

	enabled = spin_lock_irqsave(&device->interrupt_lock);

	device->interrupts_on = 0U;

	spin_unlock_irqrestore(&device->interrupt_lock, enabled);

	drv_xe_irq_reset(device);
}

/*
 * Lets the runtime power management put the device to sleep when it is
 * unused again.  The device works without it, so a failure is only logged.
 */
static void
xe_pm_rpm_enable(
	struct xe_device *device)
{
	int error;

	error = drv_xe_rpm_enable(&device->rpm);
	if (error != 0)
		xe_pm_log_failure("runtime enable", error);
}

/*
 * Runs the runtime resume's steps after the PCI function is back, for what
 * a runtime suspend did, in the resume's order, every one whatever failed
 * before it, and reports the first failure.  The resume runs it with
 * everything done; a runtime suspend that failed runs it with what it did,
 * the failed step included, and discards the PCI state it kept, as the
 * function never left D0.
 */
static int
xe_pm_runtime_wake_steps(
	struct xe_device *device,
	const struct xe_pm_runtime_done *done)
{
	struct xe_gt *gt;
	unsigned index;
	int first;
	int error;

	first = 0;

	/* A state kept for a wake that did not come is let go. */
	if (done->pci_saved != 0U)
		drv_pci_device_discard_state(&device->pci_saved);

	/* Turns the interrupt master back on. */
	if (done->irq_off != 0U) {
		error = drv_xe_irq_rearm(device);
		if (error != 0) {
			xe_pm_log_failure("interrupt rearm", error);
			xe_pm_note(&first, error);
		}
	}

	/* Starts each taken-down GT's GuC again. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if (gt->present == 0U)
			continue;

		if (done->depth[index] == XE_PM_DEPTH_NONE)
			continue;

		error = xe_pm_gt_up(gt, done->depth[index]);
		xe_pm_note(&first, error);
	}

	/* Lets the contexts that waited for the sleep go on. */
	for (index = 0U;
	     index < XE_GT_COUNT;
	     index++) {
		gt = &device->gts[index];
		if ((done->quiesced_gts & (1U << index)) == 0U)
			continue;

		drv_xe_submission_wake(gt);
	}

	/* Raises the display's power demand back and lets the hotplug thread go. */
	if (done->display_parked != 0U)
		drv_xe_display_runtime_unpark(device);

	/* Lets the recovery reset a GT again. */
	if (done->recovery_held != 0U)
		drv_xe_recovery_release(device);

	/* Reports the first failure, or 0. */
	return first;
}

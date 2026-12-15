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
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_pm.c
 * (xe_pm_suspend(), xe_pm_resume(), xe_pm_runtime_suspend(),
 * xe_pm_runtime_resume()).
 */

#include "xe.h"

#include <uapi/errno.h>

/* Puts a device to sleep for a system suspend. */
int
drv_xe_device_suspend(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Wakes a device after a system suspend. */
int
drv_xe_device_resume(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Puts an unused device to sleep (D3hot). */
int
drv_xe_device_runtime_suspend(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Wakes a device from D3hot. */
int
drv_xe_device_runtime_resume(
	struct xe_device *device)
{
	UNUSED_PARAMETER(device);

	/* XXX unimplemented. */
	return ENOSYS;
}

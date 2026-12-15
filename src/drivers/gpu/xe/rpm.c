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
 */

#include "rpm.h"

#include <uapi/errno.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* Prepares a device's runtime power management. */
void
drv_xe_rpm_init(
	struct xe_rpm *rpm,
	const struct xe_rpm_ops *ops,
	void *context,
	uint32_t delay_ms)
{
	UNUSED_PARAMETER(rpm);
	UNUSED_PARAMETER(ops);
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(delay_ms);

	/* XXX unimplemented. */
}

/* Lets the device sleep when unused. */
int
drv_xe_rpm_enable(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Keeps the device awake and unmanaged. */
int
drv_xe_rpm_disable(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Stops the thread and waits for it to leave. */
void
drv_xe_rpm_fini(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
}

/* Takes a user. */
int
drv_xe_rpm_get(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
	return ENOSYS;
}

/* Takes a user only if the device is awake and managed. */
int
drv_xe_rpm_get_if_active(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
	return 0;
}

/* Drops a user. */
void
drv_xe_rpm_put(
	struct xe_rpm *rpm)
{
	UNUSED_PARAMETER(rpm);

	/* XXX unimplemented. */
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security chips' class (drivers/generic/security.h,
 * docs/architecture/security.md).
 *
 * Each registered chip gets the lowest free number N and the character device
 * securityN.  Any number of files may be open on it; SECURITY_CLAIM gives it
 * to one of them.  The driver's operations run one at a time under the node's
 * operations mutex; the claim, the generation and the state are guarded by
 * the node's spinlock, so that the information never waits for a command.
 *
 * Not implemented yet: nothing registers a chip and no node is published.
 */

#include <drivers/generic/security.h>

#include <uapi/errno.h>

/* Marks a parameter an operation does not use. */
#define UNUSED_PARAMETER(parameter)	((void)(parameter))

/*
 * Publishes the node of a chip.
 */
int
drv_security_register(
	const struct drv_security_ops *ops,
	void *context,
	const struct security_info *info,
	struct drv_security **security)
{
	UNUSED_PARAMETER(ops);
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(info);
	UNUSED_PARAMETER(security);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells a driver whether the system wants the chip to stop.
 */
int
drv_security_stopping(
	struct drv_security *security)
{
	UNUSED_PARAMETER(security);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Takes a driver's report of the chip's own condition.
 */
void
drv_security_condition(
	struct drv_security *security,
	uint32_t condition)
{
	UNUSED_PARAMETER(security);
	UNUSED_PARAMETER(condition);
}

/*
 * Stops every chip and saves its state before the system sleeps.
 */
void
drv_security_suspend_all(void)
{
	/* Not implemented yet. */
}

/*
 * Starts every chip again after the system woke.
 */
void
drv_security_resume_all(void)
{
	/* Not implemented yet. */
}

/*
 * Stops every chip and tells it that the power goes away.
 */
void
drv_security_shutdown_all(void)
{
	/* Not implemented yet. */
}

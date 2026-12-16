/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The _DSD property reader of the Intel ACE audio driver.
 */

#include <stddef.h>

#include <uapi/errno.h>

#include "ace-dsd.h"

/*
 * Parses a _DSD package into the two property tables.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_dsd_parse(
	const struct drv_acpi_object *dsd,
	struct ace_dsd *out)
{
	(void)dsd;
	(void)out;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Looks up an integer property by name.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_dsd_integer(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *value)
{
	(void)dsd;
	(void)name;
	(void)value;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Looks up a property that is an array of integers.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_dsd_integer_array(
	const struct ace_dsd *dsd,
	const char *name,
	uint64_t *values,
	unsigned max,
	unsigned *count)
{
	(void)dsd;
	(void)name;
	(void)values;
	(void)max;
	(void)count;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

/*
 * Looks up the name of a child property package.
 *
 * The function has no implementation yet and does nothing.
 */
int
ace_dsd_child_name(
	const struct ace_dsd *dsd,
	const char *name,
	const char **child)
{
	(void)dsd;
	(void)name;
	(void)child;

	/* Reports that the operation is not available. */
	return ENOSYS;
}

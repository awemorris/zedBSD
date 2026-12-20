/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The characters of a bracket expression that match one character.
 */

#include "src/libc/regex/rx-set.h"

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_set_init(struct zed_rx_set *set, unsigned flags)
{
	/* The arguments are not used until the function is written. */
	(void)set;
	(void)flags;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_set_add_range(struct zed_rx_set *set, zed_rx_code low,
		zed_rx_code high)
{
	/* The arguments are not used until the function is written. */
	(void)set;
	(void)low;
	(void)high;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_set_add_class(struct zed_rx_set *set, wctype_t klass)
{
	/* The arguments are not used until the function is written. */
	(void)set;
	(void)klass;

	/* Reports that the work cannot be done, as the function is not written yet. */
	return REG_ESPACE;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_set_finish(struct zed_rx_set *set)
{
	/* The arguments are not used until the function is written. */
	(void)set;
}

/*
 * Stands in for the function until it is written.
 */
int
__zed_rx_set_has(const struct zed_rx_set *set, zed_rx_code code)
{
	/* The arguments are not used until the function is written. */
	(void)set;
	(void)code;

	/* Reports that the answer is no, as the function is not written yet. */
	return 0;
}

/*
 * Stands in for the function until it is written.
 */
void
__zed_rx_set_free(struct zed_rx_set *set)
{
	/* The arguments are not used until the function is written. */
	(void)set;
}

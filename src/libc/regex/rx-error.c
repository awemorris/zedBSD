/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The message of a regular expression error.
 */

#include <regex.h>
#include <stdio.h>
#include <string.h>

/*
 * Stands in for the function until it is written.
 */
size_t
regerror(int code, const regex_t *compiled, char *buffer, size_t size)
{
	/* The arguments are not used until the function is written. */
	(void)code;
	(void)compiled;
	(void)buffer;
	(void)size;

	/* Reports 0, as the function is not written yet. */
	return 0;
}

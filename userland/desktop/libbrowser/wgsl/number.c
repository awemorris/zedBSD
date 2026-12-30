/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading one number of a WGSL source.
 */

#include "wgsl/internal.h"
#include "base/base.h"

#include <errno.h>

/*
 * Reads the number that begins at offset into token.
 */
int
wgsl_number_read(
	const char *source,
	size_t length,
	size_t offset,
	struct wgsl_token *token,
	struct wgsl_error *error)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(token);

	/* No number is read yet. */
	wgsl_error_set(error, offset, 0U, "not implemented");
	return EINVAL;
}

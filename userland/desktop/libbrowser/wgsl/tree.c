/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The parser of WGSL, not yet written. */

#include "wgsl/parse.h"
#include "wgsl/internal.h"

#include <errno.h>

/*
 * Reads nothing yet.
 */
int
wgsl_module_read(
	const char *source,
	size_t length,
	struct wgsl_module **module,
	struct wgsl_error *error)
{
	(void)source;
	(void)length;
	(void)module;
	wgsl_error_set(error, 0U, 0U, "the parser is not written");

	/* Succeeded: nothing is read. */
	return EINVAL;
}

/*
 * Frees nothing yet.
 */
void
wgsl_module_free(
	struct wgsl_module *module)
{
	(void)module;
}

/*
 * Names no token yet.
 */
const char *
wgsl_module_text(
	const struct wgsl_module *module,
	uint32_t token,
	size_t *length)
{
	(void)module;
	(void)token;
	*length = 0;

	/* Succeeded: nothing. */
	return "";
}

/*
 * Sets no error yet.
 */
void
wgsl_module_error(
	const struct wgsl_module *module,
	uint32_t node,
	const char *text,
	struct wgsl_error *error)
{
	(void)module;
	(void)node;
	wgsl_error_set(error, 0U, 0U, text);
}

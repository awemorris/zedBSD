/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Telling the '<' and '>' of a template list from the comparison and shift
 * signs.
 */

#include "wgsl/internal.h"
#include "base/base.h"

#include <errno.h>

/*
 * Marks the template lists of a token array and joins the other '<' and '>'.
 */
int
wgsl_templates_find(
	struct wgsl_token *tokens,
	uint32_t *count)
{
	UNUSED_PARAMETER(tokens);
	UNUSED_PARAMETER(count);

	/* Nothing is found yet. */
	return EINVAL;
}

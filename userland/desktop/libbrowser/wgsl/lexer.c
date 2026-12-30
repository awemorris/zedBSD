/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a WGSL source into its tokens.
 */

#include "wgsl/internal.h"
#include "base/base.h"

#include <errno.h>

/*
 * Reads a source into its tokens.
 */
int
wgsl_tokens_read(
	const char *source,
	size_t length,
	struct wgsl_token **tokens,
	uint32_t *count,
	struct wgsl_error *error)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(tokens);
	UNUSED_PARAMETER(count);

	/* Nothing is read yet. */
	wgsl_error_set(error, 0U, 0U, "not implemented");
	return EINVAL;
}

/*
 * Names a kind of token as a message about an error writes it.
 */
const char *
wgsl_token_name(
	enum wgsl_token_kind kind)
{
	UNUSED_PARAMETER(kind);

	/* No name yet. */
	return "";
}

/*
 * Tells where a run of bytes of a source is, as a page counts places.
 */
void
wgsl_place_of(
	const char *source,
	size_t length,
	uint32_t offset,
	uint32_t bytes,
	struct wgsl_place *place)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(offset);
	UNUSED_PARAMETER(bytes);

	/* No place yet. */
	place->line = 0U;
	place->column = 0U;
	place->offset = 0U;
	place->length = 0U;
}

/*
 * Records what is wrong with a source and the bytes it is about.
 */
void
wgsl_error_set(
	struct wgsl_error *error,
	size_t offset,
	size_t bytes,
	const char *text)
{
	UNUSED_PARAMETER(text);

	error->offset = (uint32_t)offset;
	error->length = (uint32_t)bytes;
	error->text[0] = '\0';
}

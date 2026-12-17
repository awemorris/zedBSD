/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The answers about a media type (canPlayType, MediaSource.isTypeSupported).
 *
 * Not written yet: every type is answered NO.
 */

#include "base/base.h"
#include "base/media-type.h"

#include <errno.h>
#include <stddef.h>

/*
 * Answers a type for a use.
 *
 * Every well-formed question is answered NO until the rules are written.
 */
int
wb_media_type_check(
	const char *text,
	size_t length,
	unsigned use,
	unsigned *answer,
	unsigned *kinds)
{
	/* The arguments. */
	if (answer == NULL || kinds == NULL)
		return EINVAL;
	if (text == NULL && length > 0U)
		return EINVAL;
	if (use != MEDIA_TYPE_PLAY && use != MEDIA_TYPE_MSE)
		return EINVAL;

	/* No type is taken yet. */
	*answer = MEDIA_TYPE_NO;
	*kinds = 0U;
	return 0;
}

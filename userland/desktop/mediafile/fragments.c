/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push parser of fragmented MP4 (fragments.h).
 */

#include "fragments.h"
#include "mp4-box.h"
#include "mediafile-private.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/*
 * Makes a parser that waits for an initialization segment.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_fragments_create(
	struct media_fragments **parser)
{
	/* Nothing is made yet. */
	if (parser != NULL)
		*parser = NULL;
	return ENOSYS;
}

/*
 * Appends bytes of the stream and parses the boxes they complete.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_fragments_append(
	struct media_fragments *parser,
	const unsigned char *bytes,
	size_t length,
	const struct media_fragments_callbacks *callbacks)
{
	/* Nothing is parsed yet. */
	(void)parser;
	(void)bytes;
	(void)length;
	(void)callbacks;
	return ENOSYS;
}

/*
 * Tells whether the parser is within a media segment.
 *
 * Not built yet: reports 0.
 */
int
media_fragments_in_segment(
	const struct media_fragments *parser)
{
	/* No segment yet. */
	(void)parser;
	return 0;
}

/*
 * Tells whether the parser has had an initialization segment.
 *
 * Not built yet: reports 0.
 */
int
media_fragments_has_init(
	const struct media_fragments *parser)
{
	/* No initialization yet. */
	(void)parser;
	return 0;
}

/*
 * Drops the bytes kept and the media segment parsed so far.
 *
 * Not built yet: does nothing.
 */
void
media_fragments_reset(
	struct media_fragments *parser)
{
	/* Nothing is kept yet. */
	(void)parser;
}

/*
 * Frees a parser.
 *
 * Not built yet: frees nothing (nothing is made).
 */
void
media_fragments_destroy(
	struct media_fragments *parser)
{
	/* Nothing is made yet. */
	free(parser);
}

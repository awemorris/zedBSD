/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A media element's bytes fetched by ranges: the block cache a media
 * engine reads through and the requests it asks of the page's thread
 * (page/media-range.h).
 */

#include "page/media-range.h"
#include "base/thread.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * Makes an empty reader.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_create(
	size_t budget,
	void (*ring)(void *context),
	void *ring_context,
	struct media_range **range)
{
	/* Nothing is made yet. */
	(void)budget;
	(void)ring;
	(void)ring_context;
	if (range != NULL)
		*range = NULL;
	return ENOSYS;
}

/*
 * Frees a reader and its blocks.
 *
 * Not built yet: does nothing (nothing is made).
 */
void
media_range_destroy(
	struct media_range *range)
{
	/* Nothing is made yet. */
	(void)range;
}

/*
 * Sets the resource's whole size.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_set_size(
	struct media_range *range,
	uint64_t size)
{
	/* Nothing is kept yet. */
	(void)range;
	(void)size;
	return ENOSYS;
}

/*
 * Reports the size set.
 *
 * Not built yet: reports 0.
 */
uint64_t
media_range_size(
	const struct media_range *range)
{
	/* No size yet. */
	(void)range;
	return 0;
}

/*
 * Sets how many blocks are asked ahead of the reading.
 *
 * Not built yet: does nothing.
 */
void
media_range_set_ahead(
	struct media_range *range,
	unsigned blocks)
{
	/* Nothing is kept yet. */
	(void)range;
	(void)blocks;
}

/*
 * Reads bytes at an offset, waiting for the blocks it lacks.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_read_at(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	/* Nothing is read yet. */
	(void)context;
	(void)offset;
	(void)data;
	(void)size;
	return ENOSYS;
}

/*
 * Asks for the blocks that hold some bytes, without waiting.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_want(
	struct media_range *range,
	uint64_t offset,
	uint64_t length)
{
	/* Nothing is asked yet. */
	(void)range;
	(void)offset;
	(void)length;
	return ENOSYS;
}

/*
 * Takes the next block to fetch.
 *
 * Not built yet: reports none.
 */
int
media_range_next(
	struct media_range *range,
	uint64_t *first,
	uint64_t *last)
{
	/* Nothing is wanted yet. */
	(void)range;
	(void)first;
	(void)last;
	return ENOENT;
}

/*
 * Delivers the body of a 206 answer.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_deliver(
	struct media_range *range,
	uint64_t first,
	const unsigned char *bytes,
	size_t length)
{
	/* Nothing is stored yet. */
	(void)range;
	(void)first;
	(void)bytes;
	(void)length;
	return ENOSYS;
}

/*
 * Tells that a block's fetch failed.
 *
 * Not built yet: does nothing.
 */
void
media_range_fail(
	struct media_range *range,
	uint64_t first)
{
	/* Nothing waits yet. */
	(void)range;
	(void)first;
}

/*
 * Stops the reader.
 *
 * Not built yet: does nothing.
 */
void
media_range_stop(
	struct media_range *range)
{
	/* Nothing waits yet. */
	(void)range;
}

/*
 * Reports the bytes the cache holds.
 *
 * Not built yet: reports 0.
 */
size_t
media_range_bytes(
	const struct media_range *range)
{
	/* Nothing is held yet. */
	(void)range;
	return 0;
}

/*
 * Reads a Content-Range header's value.
 *
 * Not built yet: returns ENOSYS.
 */
int
media_range_parse_content_range(
	const char *value,
	size_t length,
	uint64_t *first,
	uint64_t *last,
	uint64_t *total)
{
	/* Nothing is read yet. */
	(void)value;
	(void)length;
	(void)first;
	(void)last;
	(void)total;
	return ENOSYS;
}

/*
 * Writes the header lines of a range request.
 *
 * Not built yet: writes "" and returns ENOSYS.
 */
int
media_range_request_headers(
	uint64_t first,
	uint64_t last,
	const char *validator,
	char *out,
	size_t size)
{
	/* Nothing is written yet. */
	(void)first;
	(void)last;
	(void)validator;
	if (out != NULL && size > 0U)
		out[0] = '\0';
	return ENOSYS;
}

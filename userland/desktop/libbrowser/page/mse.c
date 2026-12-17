/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The stores of Media Source Extensions (page/mse.h): a MediaSource's,
 * its SourceBuffers' track buffers, and the feed a media engine reads.
 *
 * Not written yet: no store is made.
 */

#include "base/base.h"
#include "page/mse.h"

#include <errno.h>
#include <math.h>
#include <stddef.h>

/*
 * Makes a MediaSource's store.
 *
 * Not written yet: no store is made.
 */
int
mse_source_create(
	struct mse_source **source)
{
	if (source == NULL)
		return EINVAL;
	*source = NULL;
	return ENOSYS;
}

/*
 * Destroys a MediaSource's store.
 *
 * Not written yet: there is nothing to free.
 */
void
mse_source_destroy(
	struct mse_source *source)
{
	UNUSED_PARAMETER(source);
}

/*
 * Adds a SourceBuffer's store to a MediaSource's.
 *
 * Not written yet: no buffer is added.
 */
int
mse_buffer_add(
	struct mse_source *source,
	size_t quota,
	struct mse_buffer **buffer)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(quota);
	if (buffer == NULL)
		return EINVAL;
	*buffer = NULL;
	return ENOSYS;
}

/*
 * Removes a SourceBuffer's store from its MediaSource's.
 *
 * Not written yet: there is nothing to remove.
 */
void
mse_buffer_remove(
	struct mse_source *source,
	struct mse_buffer *buffer)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(buffer);
}

/*
 * Makes room for incoming bytes before an append.
 *
 * Not written yet: nothing is removed.
 */
int
mse_buffer_evict(
	struct mse_buffer *buffer,
	size_t incoming,
	double position)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(incoming);
	UNUSED_PARAMETER(position);
	return ENOSYS;
}

/*
 * Appends bytes to a SourceBuffer's store.
 *
 * Not written yet: nothing is appended.
 */
int
mse_buffer_append(
	struct mse_buffer *buffer,
	const unsigned char *bytes,
	size_t length,
	struct mse_append *append)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(append);
	return ENOSYS;
}

/*
 * Resets a SourceBuffer's parser.
 *
 * Not written yet: there is no parser.
 */
void
mse_buffer_reset(
	struct mse_buffer *buffer)
{
	UNUSED_PARAMETER(buffer);
}

/*
 * Tells whether a SourceBuffer's store has had an initialization segment.
 *
 * Not written yet: none has come.
 */
int
mse_buffer_has_init(
	const struct mse_buffer *buffer)
{
	UNUSED_PARAMETER(buffer);
	return 0;
}

/*
 * Gives a SourceBuffer's buffered ranges.
 *
 * Not written yet: ranges is left as it was.
 */
int
mse_buffer_ranges(
	struct mse_buffer *buffer,
	struct wb_ranges *ranges)
{
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(ranges);
	return ENOSYS;
}

/*
 * Tells how many bytes a SourceBuffer's store holds.
 *
 * Not written yet: it holds none.
 */
size_t
mse_buffer_bytes(
	struct mse_buffer *buffer)
{
	UNUSED_PARAMETER(buffer);
	return 0U;
}

/*
 * Tells whether every SourceBuffer of a MediaSource has an initialization segment.
 *
 * Not written yet: it is never ready.
 */
int
mse_source_ready(
	struct mse_source *source)
{
	UNUSED_PARAMETER(source);
	return 0;
}

/*
 * Gives a MediaSource's buffered ranges (the element's).
 *
 * Not written yet: ranges is left as it was.
 */
int
mse_source_ranges(
	struct mse_source *source,
	struct wb_ranges *ranges)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(ranges);
	return ENOSYS;
}

/*
 * Gives the highest end of the frames of a MediaSource.
 *
 * Not written yet: there are no frames.
 */
double
mse_source_highest(
	struct mse_source *source)
{
	UNUSED_PARAMETER(source);
	return NAN;
}

/*
 * Gives the highest start of the frames of a MediaSource.
 *
 * Not written yet: there are no frames.
 */
double
mse_source_highest_start(
	struct mse_source *source)
{
	UNUSED_PARAMETER(source);
	return NAN;
}

/*
 * Tells a MediaSource's store that its stream ended or goes on.
 *
 * Not written yet: there is nothing to tell.
 */
void
mse_source_end(
	struct mse_source *source,
	int ended)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(ended);
}

/*
 * Makes a MediaSource's store an engine's feed.
 *
 * Not written yet: there is no feed.
 */
int
mse_source_feed(
	struct mse_source *source,
	struct media_feed *feed)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(feed);
	return ENOSYS;
}

/*
 * Sets the engine a MediaSource's store kicks.
 *
 * Not written yet: no engine is kicked.
 */
void
mse_source_set_engine(
	struct mse_source *source,
	struct media_engine *engine)
{
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(engine);
}

/*
 * Tells how many bytes the stores of a MediaSource hold.
 *
 * Not written yet: they hold none.
 */
size_t
mse_source_bytes(
	struct mse_source *source)
{
	UNUSED_PARAMETER(source);
	return 0U;
}

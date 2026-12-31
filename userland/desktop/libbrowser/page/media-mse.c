/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MediaSource stores of the page's media elements (bind_host.mse):
 * attaching a MediaSource to an element, its SourceBuffers, the appends,
 * the engine over the stores, the duration and the end of the stream.
 *
 * A MediaSource and a SourceBuffer are known to the script by numbers
 * (the MediaSource's is the place of its element in the page's table, the
 * SourceBuffer's is counted in its MediaSource).  The stores themselves
 * are page/mse.c's; the engine reads them as a feed.  The element's state
 * machine (page/media-element.c) asks this file for the ready state the
 * buffered data allows and for the ranges, and tells it when to let go.
 */

#include "page/media-private.h"
#include "base/media-type.h"
#include "base/stats.h"
#include "base/watch.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int mse_attach(void *context, struct dom_element *element, uint32_t *source);
static int mse_add(void *context, uint32_t source, unsigned kinds, uint32_t *buffer);
static int mse_remove(void *context, uint32_t source, uint32_t buffer);
static int mse_append(void *context, uint32_t source, uint32_t buffer, const unsigned char *bytes, size_t length, struct bind_mse_append *append);
static int mse_buffered(void *context, uint32_t source, uint32_t buffer, struct wb_vector *ranges);
static int mse_duration(void *context, uint32_t source, int set, double *value);
static int mse_end(void *context, uint32_t source, int error);
static int mse_erase(void *context, uint32_t source, uint32_t buffer, double start, double end);
static int mse_reset(void *context, uint32_t source, uint32_t buffer, int change_type, unsigned kinds);
static int mse_live(void *context, uint32_t source, int set, double start, double end);
static void media_mse_unend(struct media_mse *mse);
static struct page_media *media_mse_find(const struct page *page, uint32_t source);
static int media_mse_slot(const struct media_mse *mse, uint32_t buffer);
static void media_mse_open(struct page_media *media);
static void media_mse_close_engine(struct page_media *media);
static unsigned media_mse_container(unsigned kinds);
static void media_mse_change_duration(struct page_media *media, double duration);
static int media_mse_push_ranges(const struct wb_ranges *ranges, struct wb_vector *vector);

/*
 * The calls the window makes for the page's MediaSources.
 *
 * Constant for the program's life; script.c hands it to every window.
 */
const struct bind_mse_calls page_mse_calls = {
	mse_attach,
	mse_add,
	mse_remove,
	mse_append,
	mse_buffered,
	mse_duration,
	mse_end,
	mse_erase,
	mse_reset,
	mse_live,
};

/*
 * Lets go of the MediaSource attached to an element: its engine is
 * closed (the stores stop kicking it first), then the stores are
 * destroyed and the record freed.  The script's side is not told.
 */
void
media_mse_release(
	struct page_media *media)
{
	struct media_mse *mse;

	/* An element with no MediaSource has nothing to let go. */
	mse = media->mse;
	if (mse == NULL)
		return;

	/* The engine reads the stores, so it goes first. */
	media_mse_close_engine(media);

	/* The stores and the record. */
	mse_source_destroy(mse->source);
	free(mse);
	media->mse = NULL;
}

/*
 * Detaches the MediaSource from an element (the media element load
 * algorithm): what it holds is let go and the script's MediaSource is told
 * to close.
 */
void
media_mse_detach(
	struct page_media *media)
{
	/* The log tells where the element stood when its page let the MediaSource go. */
	if (media->mse != NULL) {
		fprintf(stderr, "BROWSER MEDIA MSE closed position_ms=%lld ready=%d error=%d buffers=%u\n",
			(long long)(media->current_time * 1000.0), media->ready_state, media->error, media->mse->count);
	}

	/* The stores and the engine. */
	media_mse_release(media);

	/* The script's MediaSource closes, and its SourceBuffers go. */
	if (media_window(media) != NULL)
		(void)bind_media_notify(media_window(media), media->element, BIND_MEDIA_NOTIFY_DETACH, NULL, NULL);
}

/*
 * Tells the ready state the buffered data of an element's MediaSource
 * allows: the metadata when nothing is buffered where the element stands,
 * else by how much is buffered ahead of the position, and enough once the
 * stream ended and the position is at its end.  An element whose engine is
 * not open keeps the ready state it has.
 */
int
media_mse_ready_target(
	const struct page_media *media)
{
	const struct media_mse *mse;
	struct wb_ranges ranges;
	double position;
	double start;
	double end;
	double base;
	double remaining;
	double highest;
	size_t index;
	int target;
	int found;
	int error;

	/* Without an engine the element keeps what it has. */
	mse = media->mse;
	if (mse == NULL || !mse->engine_open)
		return media->ready_state;

	/* What is buffered (an error of making the ranges leaves the metadata). */
	wb_ranges_init(&ranges);
	error = mse_source_ranges(mse->source, &ranges);
	if (error != 0) {
		wb_ranges_release(&ranges);
		return BIND_MEDIA_HAVE_METADATA;
	}
	target = BIND_MEDIA_HAVE_METADATA;
	position = media->current_time;

	/* A stream that ended and a position at its end: playing there is as good as having everything. */
	if (ranges.count > 0U && mse->ended) {
		end = ranges.items[ranges.count * 2U - 1U];
		if (position >= end - MSE_FUTURE_SECONDS)
			target = BIND_MEDIA_HAVE_ENOUGH_DATA;
	}

	/* The range the position is in; before the first range, when that starts within the slack of the stream's start, the first range. */
	found = 0;
	index = 0;
	base = position;
	if (target == BIND_MEDIA_HAVE_METADATA && ranges.count > 0U) {
		found = wb_ranges_find(&ranges, position, &index);
		if (!found && ranges.items[0] <= MSE_START_SLACK && position < ranges.items[0]) {
			found = 1;
			index = 0;
		}
	}

	/* The data ahead of the position (or ahead of the range's start, for a position before it) decides. */
	if (found) {
		start = ranges.items[index * 2U];
		end = ranges.items[index * 2U + 1U];
		if (base < start)
			base = start;
		remaining = end - base;
		highest = mse_source_highest(mse->source);
		if (remaining >= MSE_ENOUGH_SECONDS) {
			target = BIND_MEDIA_HAVE_ENOUGH_DATA;
		} else if (mse->ended && !isnan(highest) && end >= highest) {
			target = BIND_MEDIA_HAVE_ENOUGH_DATA;
		} else if (remaining >= MSE_FUTURE_SECONDS) {
			target = BIND_MEDIA_HAVE_FUTURE_DATA;
		} else {
			target = BIND_MEDIA_HAVE_CURRENT_DATA;
		}
	}
	wb_ranges_release(&ranges);

	/* Succeeded: the ready state the data allows. */
	return target;
}

/*
 * Appends the buffered or the seekable ranges of an element with a
 * MediaSource to a vector of doubles (start and end pairs).  The buffered
 * ranges are the ones every SourceBuffer has; the seekable range is from 0
 * to the duration, or, while the duration is not known (+Infinity), from 0
 * to the end of what is buffered, widened to the live range the script
 * gave.  Returns 0 or the error of making them.
 */
int
media_mse_ranges(
	const struct page_media *media,
	int which,
	struct wb_vector *ranges)
{
	struct wb_ranges buffered;
	double start;
	double end;
	int found;
	int error;

	/* The buffered ranges are the stores'. */
	if (which == BIND_MEDIA_BUFFERED) {
		wb_ranges_init(&buffered);
		error = mse_source_ranges(media->mse->source, &buffered);
		if (error == 0)
			error = media_mse_push_ranges(&buffered, ranges);
		wb_ranges_release(&buffered);
		if (error != 0)
			return error;
		return 0;
	}

	/* The seekable range needs the metadata and a length. */
	if (media->ready_state < BIND_MEDIA_HAVE_METADATA || isnan(media->duration))
		return 0;

	/* A length that is known: from 0 to it. */
	start = 0.0;
	end = media->duration;
	if (!isinf(end)) {
		if (!(end > 0.0))
			return 0;
	} else {
		/* A stream of no end: what is buffered, and the live range the script gave. */
		wb_ranges_init(&buffered);
		error = mse_source_ranges(media->mse->source, &buffered);
		if (error != 0) {
			wb_ranges_release(&buffered);
			return error;
		}
		found = 0;
		if (buffered.count > 0U) {
			start = 0.0;
			end = buffered.items[buffered.count * 2U - 1U];
			found = 1;
		}
		if (media->mse->live_set) {
			if (!found) {
				start = media->mse->live_start;
				end = media->mse->live_end;
			} else {
				if (media->mse->live_start < buffered.items[0])
					start = media->mse->live_start;
				else
					start = buffered.items[0];
				if (media->mse->live_end > end)
					end = media->mse->live_end;
			}
			found = 1;
		}
		wb_ranges_release(&buffered);
		if (!found)
			return 0;
	}

	/* The range. */
	error = wb_vector_push(ranges, &start);
	if (error != 0)
		return error;
	error = wb_vector_push(ranges, &end);
	if (error != 0)
		return error;

	/* Succeeded: the range is in the vector. */
	return 0;
}

/*
 * Attaches a new MediaSource to a media element: its store is made and the
 * element is given its number.  Returns 0, EINVAL when the element has no
 * media entry or has a MediaSource already, ENOSPC when the numbers are used up,
 * or the store's error (ENOTSUP without threads).
 */
static int
mse_attach(
	void *context,
	struct dom_element *element,
	uint32_t *source)
{
	struct media_mse *mse;
	struct page_media *media;
	struct page *page;
	int error;

	/* The element's media entry, which has no MediaSource yet. */
	page = context;
	media = media_find(page, element);
	if (media == NULL || media->mse != NULL)
		return EINVAL;

	/* The MediaSource's number goes up and is not used again, so a number an old script keeps cannot name another element. */
	if (page->media_next_source >= 0xfffffffeU)
		return ENOSPC;

	/* The record, with the duration not known. */
	mse = calloc(1, sizeof(*mse));
	if (mse == NULL)
		return ENOMEM;
	mse->id = ++page->media_next_source;
	mse->next_buffer = 1U;
	mse->duration = NAN;

	/* The store (a program without threads cannot make one). */
	error = mse_source_create(&mse->source);
	if (error != 0) {
		free(mse);
		return error;
	}

	/* Succeeded: the element has the MediaSource. */
	media->mse = mse;
	*source = mse->id;
	return 0;
}

/*
 * Adds a SourceBuffer to a MediaSource.  Its quota is the video's when its
 * type names a video codec, else the sound's.  Returns 0, EINVAL for a
 * MediaSource the page does not have, ENOSPC when it has the most
 * SourceBuffers, or ENOMEM.
 */
static int
mse_add(
	void *context,
	uint32_t source,
	unsigned kinds,
	uint32_t *buffer)
{
	struct media_mse_buffer *entry;
	struct media_mse *mse;
	struct page_media *media;
	size_t quota;
	int error;

	/* The MediaSource, with room for another SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	if (mse->count >= MSE_BUFFERS_MAX)
		return ENOSPC;

	/* The quota the buffer's kinds ask for. */
	quota = MSE_AUDIO_QUOTA;
	if ((kinds & MEDIA_TYPE_VIDEO) != 0U)
		quota = MSE_VIDEO_QUOTA;

	/* The store of the SourceBuffer. */
	entry = &mse->buffers[mse->count];
	memset(entry, 0, sizeof(*entry));
	error = mse_buffer_add(mse->source, quota, &entry->buffer);
	if (error != 0)
		return error;

	/* A type whose container is WebM has the store read it so. */
	if ((kinds & MEDIA_TYPE_WEBM) != 0U) {
		error = mse_buffer_set_container(entry->buffer, media_mse_container(kinds));
		if (error != 0) {
			mse_buffer_remove(mse->source, entry->buffer);
			memset(entry, 0, sizeof(*entry));
			return error;
		}
	}

	/* A SourceBuffer added after the engine opened is buffered but not played: the page is told once. */
	if (mse->engine_open && !mse->warned_late && media_window(media) != NULL) {
		mse->warned_late = 1;
		bind_console(media_window(media), BIND_CONSOLE_WARN, "a SourceBuffer added after playback started is not played");
	}

	/* Its number, counted in the MediaSource. */
	entry->id = mse->next_buffer;
	mse->next_buffer++;
	entry->kinds = kinds;
	mse->count++;

	/* Succeeded: the SourceBuffer has its number. */
	*buffer = entry->id;
	return 0;
}

/*
 * Removes a SourceBuffer from its MediaSource.  The engine is closed first;
 * it opens again over the SourceBuffers that are left when every one of
 * them has its initialization segment.  Returns 0 or EINVAL for a number
 * the page does not know.
 */
static int
mse_remove(
	void *context,
	uint32_t source,
	uint32_t buffer)
{
	struct media_mse *mse;
	struct page_media *media;
	int slot;
	int ready;

	/* The MediaSource and the SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	slot = media_mse_slot(mse, buffer);
	if (slot < 0)
		return EINVAL;

	/* An engine that plays stops where it stood, and is closed before the store goes. */
	if (mse->engine_open) {
		if (media->engine != NULL) {
			media_engine_status(media->engine, &media->status);
			if (!media->seeking && media->status.state == MEDIA_PLAYING && !media->paused)
				media->current_time = media->status.position;
		}
		media_mse_close_engine(media);
	}

	/* The store goes, and the record closes the gap. */
	mse_buffer_remove(mse->source, mse->buffers[slot].buffer);
	while ((unsigned)slot + 1U < mse->count) {
		mse->buffers[slot] = mse->buffers[slot + 1];
		slot++;
	}
	mse->count--;
	memset(&mse->buffers[mse->count], 0, sizeof(mse->buffers[mse->count]));

	/* The engine opens again over what is left when all of it can be read. */
	ready = mse_source_ready(mse->source);
	if (mse->count > 0U && ready)
		media_mse_open(media);

	/* Succeeded: the SourceBuffer is gone. */
	return 0;
}

/*
 * Appends bytes to a SourceBuffer: room is made first, the bytes are
 * parsed into the store, and the first initialization segment sets the
 * duration and, once every SourceBuffer has one, opens the engine.
 * Returns 0, ENOSPC (no room: nothing was appended), EPROTO (the append
 * error: the parser was reset), ENOMEM, or EINVAL for numbers the page does
 * not know.
 */
static int
mse_append(
	void *context,
	uint32_t source,
	uint32_t buffer,
	const unsigned char *bytes,
	size_t length,
	struct bind_mse_append *append)
{
	struct media_mse_buffer *entry;
	struct media_mse *mse;
	struct page_media *media;
	struct mse_append stored;
	struct media_status now;
	int64_t began_us;
	int watched;
	double highest;
	int slot;
	int ready;
	int error;

	/* The MediaSource and the SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	slot = media_mse_slot(mse, buffer);
	if (slot < 0)
		return EINVAL;
	entry = &mse->buffers[slot];

	/* An append after the stream's end takes the stream up again. */
	media_mse_unend(mse);

	/* Room for the bytes, where the element stands; none leaves everything as it is. */
	error = mse_buffer_evict(entry->buffer, length, media->current_time);
	if (error != 0) {
		/* The first refusal of a run goes to the log (a page may ask again and again). */
		if (!entry->full) {
			fprintf(stderr, "BROWSER MEDIA MSE full buffer=%u video=%d held=%lu incoming=%lu position_ms=%lld ready=%d\n",
				(unsigned)buffer, (entry->kinds & MEDIA_TYPE_VIDEO) != 0U, (unsigned long)mse_buffer_bytes(entry->buffer),
				(unsigned long)length, (long long)(media->current_time * 1000.0), media->ready_state);
		}
		entry->full = 1;
		return ENOSPC;
	}
	entry->full = 0;

	/* The bytes are parsed into the store. */
	memset(&stored, 0, sizeof(stored));
	stored.timestamp_offset = append->timestamp_offset;
	stored.window_start = append->window_start;
	stored.window_end = append->window_end;
	watched = wb_watch_on();
	began_us = 0;
	if (watched)
		began_us = wb_stats_now_us();
	error = mse_buffer_append(entry->buffer, bytes, length, &stored);
	if (watched) {
		wb_watch_line("append from=%lld to=%lld bytes=%lu init=%d width=%d error=%d",
			      (long long)began_us, (long long)wb_stats_now_us(), (unsigned long)length, (stored.flags & MSE_APPEND_INIT) != 0U, stored.width, error);
	}
	if (error != 0) {
		fprintf(stderr, "BROWSER MEDIA MSE append error=%d buffer=%u video=%d incoming=%lu position_ms=%lld\n",
			error, (unsigned)buffer, (entry->kinds & MEDIA_TYPE_VIDEO) != 0U, (unsigned long)length, (long long)(media->current_time * 1000.0));

		/* The parser may be left in its error state, also after a failure of memory. */
		mse_buffer_reset(entry->buffer);
		if (error == ENOMEM)
			return ENOMEM;
		return EPROTO;
	}

	/* An initialization segment: the SourceBuffer has one now, the MediaSource its duration if it had none, and the video its size. */
	if ((stored.flags & MSE_APPEND_INIT) != 0U) {
		entry->has_init = 1;
		if (isnan(mse->duration))
			media_mse_change_duration(media, stored.init_duration);
		if (mse->width == 0 && stored.width > 0 && stored.height > 0) {
			mse->width = stored.width;
			mse->height = stored.height;
		}
	}

	/* Every SourceBuffer has its initialization segment: the engine opens. */
	ready = mse_source_ready(mse->source);
	if (!mse->engine_open && ready)
		media_mse_open(media);

	/*
	 * Frames went in: frames past a known duration make it longer (the coded
	 * frame processing's last step), and the element tells that bytes came (a
	 * progress event now and then).
	 */
	if ((stored.flags & MSE_APPEND_FRAMES) != 0U) {
		if (isfinite(mse->duration)) {
			highest = mse_source_highest(mse->source);
			if (!isnan(highest) && highest > mse->duration)
				media_mse_change_duration(media, highest);
		}
		media_element_network(media, MEDIA_NET_BYTES);
	}

	/* The append is counted, and how far ahead of the position the frames reach is noted for the diagnostics. */
	wb_stats_add(WB_STAT_MSE_APPEND_COUNT, 1);
	if (media->engine != NULL) {
		media_engine_status(media->engine, &now);
		media_mse_note(media, &now);
	} else {
		media_mse_note(media, NULL);
	}

	/* Succeeded: what the append did. */
	append->flags = stored.flags;
	return 0;
}

/*
 * Notes for the diagnostics (mse.ahead.ms) the end of the frames the media
 * source holds against the element's position, which is the engine's
 * status's when there is one (status NULL: the element's own, standing).
 */
void
media_mse_note(
	struct page_media *media,
	const struct media_status *status)
{
	double highest;
	double position;
	int64_t rate_milli;

	/* Frames to speak of. */
	if (media->mse == NULL || media->mse->source == NULL)
		return;
	highest = mse_source_highest(media->mse->source);
	if (isnan(highest))
		return;

	/* The position, and the rate it moves at while the engine plays on. */
	position = media->current_time;
	rate_milli = 0;
	if (status != NULL) {
		position = status->position;
		if (status->state == MEDIA_PLAYING && !status->waiting)
			rate_milli = (int64_t)(media->playback_rate * 1000.0);
	}
	wb_stats_mse_note((int64_t)(highest * 1000.0), (int64_t)(position * 1000.0), rate_milli);
}

/* Gives a SourceBuffer's buffered ranges as pairs of doubles. */
static int
mse_buffered(
	void *context,
	uint32_t source,
	uint32_t buffer,
	struct wb_vector *ranges)
{
	struct media_mse *mse;
	struct page_media *media;
	struct wb_ranges buffered;
	int slot;
	int error;

	/* The MediaSource and the SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	slot = media_mse_slot(mse, buffer);
	if (slot < 0)
		return EINVAL;

	/* The store's ranges, pushed as pairs. */
	wb_ranges_init(&buffered);
	error = mse_buffer_ranges(mse->buffers[slot].buffer, &buffered);
	if (error == 0)
		error = media_mse_push_ranges(&buffered, ranges);
	wb_ranges_release(&buffered);
	if (error != 0)
		return error;

	/* Succeeded: the ranges are in the vector. */
	return 0;
}

/*
 * Reads or sets a MediaSource's duration.  A duration below the highest
 * presentation time buffered is refused (EINVAL).
 */
static int
mse_duration(
	void *context,
	uint32_t source,
	int set,
	double *value)
{
	struct page_media *media;
	double highest;

	/* The MediaSource. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;

	/* Reading gives what the MediaSource has. */
	if (!set) {
		*value = media->mse->duration;
		return 0;
	}

	/* Setting: not below the start of the latest frame buffered. */
	highest = mse_source_highest_start(media->mse->source);
	if (!isnan(highest) && *value < highest)
		return EINVAL;
	media_mse_change_duration(media, *value);

	/* Succeeded: the duration is set. */
	return 0;
}

/*
 * Ends a MediaSource's stream: without an error the stores are told and
 * the duration becomes the end of what is buffered; with a network or a
 * decode error the element fails (a dedicated failure before its metadata);
 * with -1 an ended stream is taken up again, as an append does.
 */
static int
mse_end(
	void *context,
	uint32_t source,
	int error)
{
	struct media_mse *mse;
	struct page_media *media;
	double highest;

	/* The MediaSource. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;

	/* The script opened an ended stream again (the timestamp offset was set): the stores go on. */
	if (error < 0) {
		media_mse_unend(mse);
		return 0;
	}

	/* An error of the network or of decoding. */
	if (error == 1) {
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		return 0;
	}
	if (error == 2) {
		media_element_fail(media, BIND_MEDIA_ERR_DECODE, "decode error");
		return 0;
	}

	/* The stream ends: the stores answer the end of data once they have given everything, and the duration is where the frames end. */
	mse_source_end(mse->source, 1);
	mse->ended = 1;
	highest = mse_source_highest(mse->source);
	if (isnan(highest))
		highest = 0.0;
	media_mse_change_duration(media, highest);

	/* Succeeded: the stream is ended. */
	return 0;
}

/*
 * Removes the frames of a time range from a SourceBuffer (the script's
 * remove()).  An ended stream goes on first.  The engine's frames read
 * ahead are dropped when the range reaches the position or beyond it, so
 * a removed picture is not shown; the ready state follows what is left.
 * Returns 0, or EINVAL for numbers the page does not know or times that
 * are not so.
 */
static int
mse_erase(
	void *context,
	uint32_t source,
	uint32_t buffer,
	double start,
	double end)
{
	struct media_mse *mse;
	struct page_media *media;
	int slot;
	int error;

	/* The MediaSource and the SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	slot = media_mse_slot(mse, buffer);
	if (slot < 0)
		return EINVAL;

	/* A removal after the stream's end takes the stream up again. */
	media_mse_unend(mse);

	/* The frames go from the store. */
	error = mse_buffer_erase(mse->buffers[slot].buffer, start, end, mse->duration);
	if (error != 0)
		return error;

	/* Without an engine there is nothing else that holds the frames. */
	if (!mse->engine_open)
		return 0;
	if (media->engine == NULL)
		return 0;

	/* The engine reads pictures ahead of the position: a range that reaches the position or beyond makes it read again from the position. */
	if (end > media->current_time) {
		if (!media->seeking)
			media_element_seek(media, media->current_time, 1);
	}

	/* The ready state follows what is left where the element stands. */
	if (!media->readying)
		media_element_set_ready(media, media_mse_ready_target(media));

	/* Succeeded: the frames are removed. */
	return 0;
}

/*
 * Resets a SourceBuffer's parser (the script's abort() with change_type 0,
 * changeType() with 1; the latter takes an ended stream up again and reads
 * the container of the new type's kinds).  Returns 0, EINVAL for numbers
 * the page does not know, or ENOMEM (nothing changes).
 */
static int
mse_reset(
	void *context,
	uint32_t source,
	uint32_t buffer,
	int change_type,
	unsigned kinds)
{
	struct media_mse *mse;
	struct page_media *media;
	unsigned container;
	int slot;
	int error;

	/* The MediaSource and the SourceBuffer. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;
	slot = media_mse_slot(mse, buffer);
	if (slot < 0)
		return EINVAL;

	/* A new type of the stream's frames: its container first (a failure changes nothing), then an ended stream goes on. */
	if (change_type) {
		container = media_mse_container(kinds);

		/* The store reads it so; a failure changes nothing. */
		error = mse_buffer_set_container(mse->buffers[slot].buffer, container);
		if (error != 0)
			return error;

		/* The new type's kinds. */
		mse->buffers[slot].kinds = kinds;
		media_mse_unend(mse);
		mse_buffer_change_type(mse->buffers[slot].buffer);
		return 0;
	}

	/* An abort only resets the parser. */
	mse_buffer_reset(mse->buffers[slot].buffer);

	/* Succeeded: the parser is reset. */
	return 0;
}

/*
 * Takes VP9 back after a MediaSource element's engine failed, where it plays
 * WebM pictures and a decoder failed (EIO) or was refused (a problem): the
 * page's next question then finds only what plays.  Running out of memory
 * changes nothing.  The process keeps VP9 refused from then on.
 */
void
media_mse_failed(
	struct page_media *media,
	const struct media_status *status)
{
	const struct media_mse *mse;
	unsigned both;
	unsigned kinds;
	int pictures;
	size_t index;

	/* Only a MediaSource's. */
	mse = media->mse;
	if (mse == NULL)
		return;

	/* One of its SourceBuffers takes WebM pictures, which are VP9. */
	both = MEDIA_TYPE_VIDEO | MEDIA_TYPE_WEBM;
	pictures = 0;
	for (index = 0; index < mse->count; index++) {
		kinds = mse->buffers[index].kinds;
		if ((kinds & both) == both)
			pictures = 1;
	}
	if (pictures == 0)
		return;

	/* The decoder's failures and refusals, not a lack of memory. */
	if (status->error != EIO && status->problem == 0)
		return;

	/* The types' answers change now. */
	wb_media_type_vp9_set(0U, 0U);
	fprintf(stderr, "BROWSER MEDIA VP9 lost error=%d problem=%d\n", status->error, status->problem);
}

/*
 * Sets or clears the live seekable range of a MediaSource.  Returns 0, or
 * EINVAL for a MediaSource the page does not have or a range that is not
 * 0 <= start <= end.
 */
static int
mse_live(
	void *context,
	uint32_t source,
	int set,
	double start,
	double end)
{
	struct media_mse *mse;
	struct page_media *media;

	/* The MediaSource. */
	media = media_mse_find(context, source);
	if (media == NULL)
		return EINVAL;
	mse = media->mse;

	/* Clearing. */
	if (!set) {
		mse->live_set = 0;
		return 0;
	}

	/* Setting: a range that is a range. */
	if (!(start >= 0.0))
		return EINVAL;
	if (!(end >= start))
		return EINVAL;
	mse->live_set = 1;
	mse->live_start = start;
	mse->live_end = end;

	/* Succeeded: the range is set. */
	return 0;
}

/*
 * Takes an ended MediaSource's stream up again: the stores answer
 * end-of-data no more.  A stream that did not end is left as it is.
 */
static void
media_mse_unend(
	struct media_mse *mse)
{
	/* Only a stream that ended. */
	if (!mse->ended)
		return;

	mse_source_end(mse->source, 0);
	mse->ended = 0;
}

/* Finds the media element whose MediaSource has a number. */
static struct page_media *
media_mse_find(
	const struct page *page,
	uint32_t source)
{
	struct page_media *media;
	size_t index;

	/* The element whose MediaSource has the number (the table is small). */
	if (source == 0U)
		return NULL;
	for (index = 0; index < page->media.count; index++) {
		media = *(struct page_media **)wb_vector_at(&page->media, index);
		if (media->element != NULL && media->mse != NULL && media->mse->id == source)
			return media;
	}
	return NULL;
}

/* Finds the place of a SourceBuffer in its MediaSource's record, -1 for one it does not have. */
static int
media_mse_slot(
	const struct media_mse *mse,
	uint32_t buffer)
{
	unsigned index;

	/* The numbers are not used twice, so the first is the one. */
	for (index = 0; index < mse->count; index++) {
		if (mse->buffers[index].id == buffer)
			return (int)index;
	}

	/* Not one of its SourceBuffers. */
	return -1;
}

/*
 * Opens the engine over the stores of an element's MediaSource, when every
 * SourceBuffer has its initialization segment.  The first time the element
 * has its metadata then; opening again (a SourceBuffer was removed) keeps
 * the element's state.  An engine that cannot open fails the element.
 */
static void
media_mse_open(
	struct page_media *media)
{
	struct media_mse *mse;
	struct media_feed feed;
	int first;
	int error;

	/* The engine is opened over the stores as they are; the element has its metadata already when this is a second opening. */
	mse = media->mse;
	first = media->ready_state == BIND_MEDIA_HAVE_NOTHING;

	/* The feed the stores make. */
	error = mse_source_feed(mse->source, &feed);
	if (error != 0) {
		media_element_fail(media, BIND_MEDIA_ERR_DECODE, "decode error");
		return;
	}

	/* The engine, with the element's sound. */
	error = media_open_feed(media, &feed);
	if (error != 0) {
		media_element_fail(media, BIND_MEDIA_ERR_DECODE, "decode error");
		return;
	}

	/* The stores kick this engine when frames come. */
	mse_source_set_engine(mse->source, media->engine);
	mse->engine_open = 1;
	mse->engine_buffers = mse->count;

	/* The first time: the video's size before the engine's first picture, and the metadata (after the engine is open, so a position set before reaches it). */
	if (first) {
		media->status.width = mse->width;
		media->status.height = mse->height;
		media_element_set_ready(media, BIND_MEDIA_HAVE_METADATA);
	}
}

/* Closes the engine over a MediaSource's stores: the stores stop kicking it, then it and its sound are closed. */
static void
media_mse_close_engine(
	struct page_media *media)
{
	struct media_mse *mse;

	/* No kick comes once the engine is taken from the stores. */
	mse = media->mse;
	mse_source_set_engine(mse->source, NULL);
	media_engine_stop(media);
	mse->engine_open = 0;
	mse->engine_buffers = 0U;
}

/*
 * Changes the MediaSource's duration.  The element learns it at its
 * metadata when it has none yet; after that it is told (durationchange) at
 * once.
 */
static void
media_mse_change_duration(
	struct page_media *media,
	double duration)
{
	/* The MediaSource's own. */
	media->mse->duration = duration;

	/* The element's, from its metadata on. */
	if (media->ready_state != BIND_MEDIA_HAVE_NOTHING)
		media_element_duration(media, duration);
}

/* Pushes the pairs of a set of ranges to a vector of doubles.  Returns 0 or ENOMEM. */
static int
media_mse_push_ranges(
	const struct wb_ranges *ranges,
	struct wb_vector *vector)
{
	size_t index;
	int error;

	/* The starts and the ends in turn. */
	for (index = 0; index < ranges->count * 2U; index++) {
		error = wb_vector_push(vector, &ranges->items[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the pairs are in the vector. */
	return 0;
}

/* The container a type's store reads: WebM's pictures are stored apart from WebM's sound alone. */
static unsigned
media_mse_container(
	unsigned kinds)
{
	/* A type that is not WebM is MP4. */
	if ((kinds & MEDIA_TYPE_WEBM) == 0U)
		return MSE_CONTAINER_MP4;

	/* WebM with pictures. */
	if ((kinds & MEDIA_TYPE_VIDEO) != 0U)
		return MSE_CONTAINER_WEBM_VIDEO;

	/* WebM of sound alone. */
	return MSE_CONTAINER_WEBM;
}

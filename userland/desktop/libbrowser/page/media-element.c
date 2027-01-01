/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The state machine of a media element (HTMLMediaElement): the load
 * algorithm, the choice of a resource, the network and ready states, the
 * events, play and pause, the seek and the errors.  The engine and the
 * fetching are page/media.c's; this file decides what the element is and
 * what its script is told.
 *
 * Every event goes to the element's script side through one call
 * (bind_media_notify), which queues it behind the events before it, so
 * that all the media events of a page come in the order they were made.
 * A play() promise is settled the same way.  Nothing here runs a script.
 */

#include "page/media-private.h"
#include "base/media-type.h"
#include "base/os-time.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How soon after one progress event the next may come (seconds). */
#define ELEMENT_PROGRESS_SECONDS	0.35

/* How far the position moves before another timeupdate follows (seconds). */
#define ELEMENT_TIMEUPDATE_SECONDS	0.25

/* How close two played ranges are to be one (seconds). */
#define ELEMENT_PLAYED_SLACK		0.001

/* How the resource selection chose what to load. */
#define ELEMENT_SELECT_NONE		0
#define ELEMENT_SELECT_OBJECT		1
#define ELEMENT_SELECT_ATTRIBUTE	2
#define ELEMENT_SELECT_CHILDREN		3

static int media_element_has_attribute(const struct page_media *media, const char *name);
static int media_element_choose(const struct page_media *media, struct wb_buffer *text);
static void media_element_select_begin(struct page_media *media);
static void media_element_select_resource(struct page_media *media, const char *text, size_t length);
static struct dom_node *media_element_after_pointer(const struct page_media *media);
static int media_element_is_source(const struct dom_node *node);
static void media_element_select_child(struct page_media *media);
static void media_element_queue_at(struct page_media *media, struct dom_element *target, const char *type);
static int media_element_is_video(const struct page_media *media);
static void media_element_timeupdate(struct page_media *media);
static void media_element_playing(struct page_media *media);
static void media_element_autoplay(struct page_media *media);
static void media_element_note_played(struct page_media *media, double end);
static void media_element_stop_playing(struct page_media *media, double end);
static double media_element_engine_duration(const struct page_media *media);
static int media_element_target(const struct page_media *media);
static void media_element_step_up(struct page_media *media);
static void media_element_step_down(struct page_media *media);
static void media_element_open(struct page_media *media);
static void media_element_ended_engine(struct page_media *media);
static double media_element_limit(const struct page_media *media, double seconds);
static int media_element_same_double(double a, double b);
static void media_element_tell_page(struct page_media *media);

/*
 * Gives a new media element its defaults: nothing loaded, paused, volume
 * 1, rates 1, a length not known; muted when its muted attribute says so.
 */
void
media_element_init(
	struct page_media *media)
{
	/* The defaults of HTML's media element. */
	media->network_state = BIND_MEDIA_NETWORK_EMPTY;
	media->ready_state = BIND_MEDIA_HAVE_NOTHING;
	media->paused = 1;
	media->autoplaying = 1;
	media->duration = NAN;
	media->playback_rate = 1.0;
	media->default_rate = 1.0;
	media->engine_rate = 1.0;
	media->volume = 1.0;
	media->preserves_pitch = 1;
	media->play_from = NAN;
	media->seek_next = NAN;
	media->cue_at = NAN;
	wb_ranges_init(&media->played);

	/* Muted at first when its muted attribute is there. */
	media->muted = media_element_has_attribute(media, "muted");
}

/*
 * Frees what an element's state holds.
 */
void
media_element_release(
	struct page_media *media)
{
	/* The error's reason, the location chosen and the ranges played. */
	free(media->error_message);
	media->error_message = NULL;
	free(media->current_src);
	media->current_src = NULL;
	wb_ranges_release(&media->played);
}

/*
 * Runs the media element load algorithm: whatever was loading is given up,
 * the element goes back to nothing loaded, and the resource is chosen again
 * (at the next stable state).  object is 1 when the element has a
 * srcObject, 0 when it has none, -1 for the one it had.  Returns 0.
 */
int
media_element_load(
	struct page_media *media,
	int object)
{
	/* The srcObject the script set or took away. */
	if (object == 0 || object == 1)
		media->object = object;

	/* The cue times asked for belong to the media given up. */
	media->cue_at = NAN;

	/* A choice not yet made is dropped, and the fetches of the one before are told apart. */
	media->select_pending = 0;
	media->select_next = 0;
	media->select_waiting = 0;
	media->select_pointer = NULL;
	media->select_mode = ELEMENT_SELECT_NONE;
	media->load_serial++;
#if VM_HEAP_NEW

	/* Clears the element's mirrored <source> edge so idle tracing releases it. */
	if (media->element != NULL)
		media->element->media_source = NULL;
#endif

	/* A load that was under way is aborted. */
	if (media->network_state == BIND_MEDIA_NETWORK_LOADING ||
	    media->network_state == BIND_MEDIA_NETWORK_IDLE)
		media_element_queue(media, "abort");

	/* An element that had something loaded goes back to nothing. */
	if (media->network_state != BIND_MEDIA_NETWORK_EMPTY) {
		/* What was fetched and played is given up, and the MediaSource attached lets go (its SourceBuffers and its close are told before emptied). */
		if (media->mse != NULL)
			media_mse_detach(media);
		media_engine_stop(media);
		media_picture_clear(media);
		media_fetch_clear(media);
		media_element_queue(media, "emptied");

		/* No data, and not playing. */
		media->ready_state = BIND_MEDIA_HAVE_NOTHING;
		media->paused = 1;
		media->seeking = 0;
		media->seek_next = NAN;
		media->seek_carried_us = 0U;
		media->ended_seen = 0;
		media->play_from = NAN;

		/* The position goes back to the start. */
		if (media->current_time != 0.0) {
			media->current_time = 0.0;
			media_element_timeupdate(media);
		}
		media->default_start = 0.0;

		/* Nothing is known of the media. */
		media->duration = NAN;
		media->told_width = 0;
		media->told_height = 0;

		/* The play() promises that waited are rejected. */
		media_element_settle(media, "AbortError");
	}

	/* The element's state for the media to come. */
	media->told_time = 0.0;
	media->playback_rate = media->default_rate;
	media->error = 0;
	free(media->error_message);
	media->error_message = NULL;
	media->autoplaying = 1;
	media->poster_done = 0;
	media->loaded_data = 0;
	wb_ranges_clear(&media->played);
	media->play_from = NAN;
	media->seeks_asked = 0;
	media->seek_carried_us = 0U;

	/* The count of the pictures starts again (the engines it came from are closed above). */
	media->quality_decoded = 0U;
	media->quality_dropped = 0U;
	media->frames_before = 0U;
	media->frame_told = 0U;

	/* The resource is chosen at the stable state. */
	media_element_select_begin(media);
	return 0;
}

/*
 * Starts the choice of a resource of an element that has none loaded when a
 * source is there to choose (the page was searched again and found one).
 */
void
media_element_resume(
	struct page_media *media)
{
	int wanted;

	/* An element whose <source> children all failed goes on when one is now after the last it passed. */
	if (media->select_waiting) {
		if (media_element_after_pointer(media) == NULL)
			return;
		media->select_waiting = 0;
		media->network_state = BIND_MEDIA_NETWORK_LOADING;
		media->select_next = 1;
		return;
	}

	/* Only an element with nothing loaded and no choice made. */
	if (media->network_state != BIND_MEDIA_NETWORK_EMPTY || media->select_pending)
		return;

	/* A source is there. */
	wanted = media_element_select_wanted(media);
	if (!wanted)
		return;
	media_element_select_begin(media);
}

/*
 * Tells whether the element has a resource to choose: a srcObject, a src
 * attribute, or a <source> child whose type can be played.
 */
int
media_element_select_wanted(
	const struct page_media *media)
{
	struct wb_buffer text;
	int mode;

	/* The mode the choice would take. */
	wb_buffer_init(&text);
	mode = media_element_choose(media, &text);
	wb_buffer_release(&text);
	if (mode == ELEMENT_SELECT_NONE)
		return 0;
	return 1;
}

/*
 * Chooses the resource at the stable state (the page's turn, outside any
 * script): from the srcObject, the src attribute or the first <source>
 * child, then starts it.  Nothing to choose from leaves the element empty.
 */
void
media_element_select_run(
	struct page_media *media)
{
	struct wb_buffer text;
	int mode;

	/* After a <source> child failed: the next one, at this stable state. */
	if (media->select_next) {
		media->select_next = 0;
		media_element_select_child(media);
		return;
	}

	/* Only a choice that was asked for. */
	if (!media->select_pending)
		return;
	media->select_pending = 0;

	/* Which resource there is. */
	wb_buffer_init(&text);
	mode = media_element_choose(media, &text);
	if (mode == ELEMENT_SELECT_NONE) {
		media->network_state = BIND_MEDIA_NETWORK_EMPTY;
		wb_buffer_release(&text);
		return;
	}

	/* Loading begins. */
	media->select_mode = mode;
	media->network_state = BIND_MEDIA_NETWORK_LOADING;
	media_element_queue(media, "loadstart");

	/* The <source> children are tried one by one from the first. */
	if (mode == ELEMENT_SELECT_CHILDREN) {
		wb_buffer_release(&text);
		media->select_pointer = NULL;
#if VM_HEAP_NEW

		/* Clears the element's mirrored <source> edge before starting from the first child. */
		if (media->element != NULL)
			media->element->media_source = NULL;
#endif

		/* Starts trying <source> children from the beginning. */
		media_element_select_child(media);
		return;
	}

	/* A srcObject is a MediaSource or nothing this element can play. */
	if (mode == ELEMENT_SELECT_OBJECT) {
		media_element_select_resource(media, NULL, 0U);
		wb_buffer_release(&text);
		return;
	}

	/* A URL: from the src attribute. */
	media_element_select_resource(media, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
}

/*
 * Moves the ready state to a value, one step at a time (each step has its
 * own events), up or down; while a seek is under way it rises no further
 * than the current data (the round that ends the seek takes it on).
 */
void
media_element_set_ready(
	struct page_media *media,
	int ready)
{
	/* One step toward the value until it is reached (a seek made by a step does not move the state on its own meanwhile). */
	media->readying = 1;
	while (media->ready_state != ready) {
		if (media->ready_state < ready) {
			/* A seek under way rises no further than the current data: canplay and playing come after seeked. */
			if (media->seeking && media->ready_state >= BIND_MEDIA_HAVE_CURRENT_DATA)
				break;
			media_element_step_up(media);
		} else {
			media_element_step_down(media);
		}
	}
	media->readying = 0;
}

/*
 * Runs the play steps of an element: play() and the controls' button, and
 * a muted autoplay.  Returns 0, or ENOTSUP when the element's source could
 * not be played (play() then rejects).
 */
int
media_element_play(
	struct page_media *media)
{
	/* An element whose source could not be played does not play. */
	if (media->error == BIND_MEDIA_ERR_SRC_NOT_SUPPORTED)
		return ENOTSUP;

	/* Nothing loaded: the choice begins. */
	if (media->network_state == BIND_MEDIA_NETWORK_EMPTY)
		media_element_select_begin(media);

	/* A played-out element goes back to its start. */
	if (media->ended_seen && media->playback_rate >= 0.0)
		media_element_seek(media, 0.0, 0);

	/* Paused: it plays now, and says so by the data it has. */
	media_poster_end(media);
	if (media->paused) {
		media->paused = 0;
		media_element_queue(media, "play");
		if (media->ready_state <= BIND_MEDIA_HAVE_CURRENT_DATA)
			media_element_queue(media, "waiting");
		else
			media_element_playing(media);
	} else if (media->ready_state >= BIND_MEDIA_HAVE_FUTURE_DATA) {
		/* Already playing with data: the promise is kept at once. */
		media_element_settle(media, NULL);
	}

	/* An explicit play ends the autoplay's turn, and the engine follows. */
	media->autoplaying = 0;
	media_element_engine_sync(media);
	return 0;
}

/*
 * Runs pause() and the controls' button: an element with nothing loaded
 * begins the choice of a resource, then the pause steps run.
 */
void
media_element_pause(
	struct page_media *media)
{
	/* Nothing loaded: the choice begins. */
	if (media->network_state == BIND_MEDIA_NETWORK_EMPTY)
		media_element_select_begin(media);

	/* The pause steps. */
	media_element_pause_steps(media);
}

/*
 * Runs the pause steps of an element (HTML's internal pause steps): those
 * of pause(), and of an element that left the document.
 */
void
media_element_pause_steps(
	struct page_media *media)
{
	/* No autoplay after this. */
	media->autoplaying = 0;

	/* Playing: it stops where the engine is, and the promises waiting are rejected. */
	if (!media->paused) {
		media->paused = 1;
		if (media->engine != NULL && !media->seeking && media->status.state == MEDIA_PLAYING)
			media->current_time = media->status.position;
		media_element_stop_playing(media, media->current_time);
		media_element_timeupdate(media);
		media_element_queue(media, "pause");
		media_element_settle(media, "AbortError");
	}

	/* The engine follows. */
	media_element_engine_sync(media);
}

/*
 * Runs the seek steps (currentTime =, the end of a loop): the position goes
 * to the time at once and the engine is asked to move there.  An internal
 * seek (the engine's own placing at the position) is asked of the engine
 * and nothing else.
 */
void
media_element_seek(
	struct page_media *media,
	double seconds,
	int internal)
{
	/* Before the length is known the time waits as the default start. */
	if (media->ready_state == BIND_MEDIA_HAVE_NOTHING) {
		media->default_start = seconds;
		return;
	}

	/* A seek takes the element out of the ended state. */
	media->ended_seen = 0;

	/* The time within what can be sought. */
	seconds = media_element_limit(media, seconds);

	/* An internal seek moves the engine only, and is counted so that the done ones can be told. */
	if (internal) {
		if (media->engine != NULL) {
			media_engine_seek(media->engine, seconds);
			media->seeks_asked++;
		}
		return;
	}

	/* What was played is kept up to here, and the seek is under way. */
	media_poster_end(media);
	media_element_stop_playing(media, media->current_time);
	media->seek_next = NAN;
	media->seeking = 1;
	media->seek_carried_us = 0U;
	media->current_time = seconds;
	media_element_queue(media, "seeking");

	/* Without an engine there is nothing to wait for: the seek is done. */
	if (media->engine == NULL) {
		media->seeking = 0;
		media_element_timeupdate(media);
		media_element_queue(media, "seeked");
		return;
	}

	/* The engine moves; it leaves its ended state at once, and a wait for data that was before the seek is over (media_busy reads it). */
	media_engine_seek(media->engine, seconds);
	media->seeks_asked++;
	media->status.waiting = 0;
	if (media->status.state == MEDIA_ENDED)
		media->status.state = MEDIA_PAUSED;

	/* A MediaSource's data is where it was buffered: a time outside it takes the ready state down now (waiting), not at the next round. */
	if (media->mse != NULL && !media->readying)
		media_element_set_ready(media, media_mse_ready_target(media));
}

/*
 * Queues an event of a type at the element (a media event does not bubble).
 */
void
media_element_queue(
	struct page_media *media,
	const char *type)
{
	/* At the element itself. */
	media_element_queue_at(media, media->element, type);
}

/*
 * Settles the play() promises that wait: resolved (exception NULL), or
 * rejected with the DOMException of the name.
 */
void
media_element_settle(
	struct page_media *media,
	const char *exception)
{
	struct bind_window *window;

	/* A page without scripts has no promises. */
	window = media_window(media);
	if (window == NULL)
		return;
	(void)bind_media_notify(window, media->element, BIND_MEDIA_NOTIFY_SETTLE, exception, NULL);
}

/*
 * Fails the element's media: before the metadata, the dedicated media
 * source failure (the source is not supported, whatever the cause); after
 * it, an error of the code given.  A second failure of a load is ignored.
 */
void
media_element_fail(
	struct page_media *media,
	int code,
	const char *message)
{
	char *copy;

	/* Only the first failure of a load counts. */
	if (media->error != 0)
		return;

	/* A <source> child failed before the metadata: the error is the child's, and the next child is looked for at the stable state (the element has no error). */
	if (media->select_mode == ELEMENT_SELECT_CHILDREN && media->ready_state == BIND_MEDIA_HAVE_NOTHING) {
		if (media->select_next || media->select_waiting)
			return;
		media_engine_stop(media);
		if (media->select_pointer != NULL && media_element_is_source(media->select_pointer))
			media_element_queue_at(media, (struct dom_element *)media->select_pointer, "error");
		media->select_next = 1;
		return;
	}

	/* The log tells the failure, with the engine's own error behind it. */
	fprintf(stderr, "BROWSER MEDIA MEDIA fail code=%d reason=\"%s\" position_ms=%lld ready=%d error=%d problem=%d\n",
		code, message, (long long)(media->current_time * 1000.0), media->ready_state, media->status.error, media->status.problem);

	/* The reason, kept for MediaError.message. */
	copy = strdup(message);
	free(media->error_message);
	media->error_message = copy;

	/* Before the metadata: the source is not supported, the media is given up, and the play() promises are rejected. */
	if (media->ready_state == BIND_MEDIA_HAVE_NOTHING) {
		media->error = BIND_MEDIA_ERR_SRC_NOT_SUPPORTED;
		media->network_state = BIND_MEDIA_NETWORK_NO_SOURCE;
		media_engine_stop(media);
		media_element_queue(media, "error");
		media_element_settle(media, "NotSupportedError");
		media_element_tell_page(media);
		return;
	}

	/* After it: the error, and the element stays as it was (the engine's last picture stays). */
	media->error = code;
	media->network_state = BIND_MEDIA_NETWORK_IDLE;
	media_element_queue(media, "error");
}

/*
 * Tells the element that the media's duration changed (a MediaSource's
 * duration change): a new length is kept, durationchange is queued when it
 * differs, and the position is brought within it.  An element that had
 * played out and now has a length past its position is no longer ended.
 */
void
media_element_duration(
	struct page_media *media,
	double duration)
{
	int same;

	/* The length, told only when it changed. */
	same = media_element_same_double(duration, media->duration);
	media->duration = duration;
	if (!same)
		media_element_queue(media, "durationchange");

	/* A position past the new end goes back to it (no timeupdate: the seek of the standard is left out). */
	if (!isnan(duration) && media->current_time > duration)
		media->current_time = duration;

	/* A length that grew past the position of an element that had played out: it is no longer at the end, and play() goes on from here. */
	if (!media->ended_seen)
		return;
	if (isnan(duration))
		return;
	if (!(duration > media->current_time))
		return;
	media->ended_seen = 0;

	/* The engine stands at its end: it moves to the position again (no event), and waits paused for the next play(). */
	if (media->engine != NULL && media->status.state == MEDIA_ENDED) {
		media_element_seek(media, media->current_time, 1);
		media->status.state = MEDIA_PAUSED;
	}
}

/*
 * Follows the engine of an element for one round of the page: what it
 * opened to, the seek that was done, the position, the end and the
 * failure, and the ready state the engine's data allows; the engine is
 * then made to play or pause as the element is.  media->status is read
 * already; before is the engine's state as of the round before.
 */
void
media_element_follow(
	struct page_media *media,
	unsigned before)
{
	struct media_status *status;
	struct bind_window *window;
	int target;

	/* The engine opened. */
	status = &media->status;
	if (before == MEDIA_OPENING &&
	    (status->state == MEDIA_PAUSED || status->state == MEDIA_PLAYING || status->state == MEDIA_ENDED))
		media_element_open(media);

	/* A seek the engine has done. */
	if (media->seeking && status->seeked >= media->seeks_asked && media_seek_pictured(media)) {
		media->seek_carried_us = 0U;
		media->seeking = 0;
		media_element_timeupdate(media);
		media_element_queue(media, "seeked");

		/* A drag of the controls' track went on meanwhile: the seek to where it is now. */
		if (!isnan(media->seek_next))
			media_element_seek(media, media->seek_next, 0);
	}

	/* Whether the position has moved since the engine began to play. */
	if (status->state != MEDIA_PLAYING || media->seeking) {
		media->start_position = status->position;
		media->advanced = 0;
	} else if (status->position != media->start_position) {
		media->advanced = 1;
	}

	/* The position while playing, and the time played. */
	if (!media->seeking && !media->paused && status->state == MEDIA_PLAYING) {
		media->current_time = status->position;
		if (isnan(media->play_from))
			media->play_from = status->position;
		media_element_note_played(media, status->position);
		if (status->position - media->told_time >= ELEMENT_TIMEUPDATE_SECONDS || status->position < media->told_time)
			media_element_timeupdate(media);

		/* The script's next cue time, reached: it looks at its cues again. */
		if (!isnan(media->cue_at) && media->current_time >= media->cue_at) {
			media->cue_at = NAN;
			window = media_window(media);
			if (window != NULL)
				(void)bind_media_notify(window, media->element, BIND_MEDIA_NOTIFY_CUES, NULL, NULL);
		}
	}

	/* The video's picture changed its size (a MediaSource's engine knows it only after its first picture: a size of 0 is not a change). */
	if (media->ready_state != BIND_MEDIA_HAVE_NOTHING && media_element_is_video(media) &&
	    (media->mse == NULL || (status->width > 0 && status->height > 0))) {
		if (status->width != media->told_width || status->height != media->told_height) {
			media->told_width = status->width;
			media->told_height = status->height;
			media_element_queue(media, "resize");
		}
	}

	/* The end. */
	if (before != MEDIA_ENDED && status->state == MEDIA_ENDED && !media->seeking)
		media_element_ended_engine(media);

	/* An engine that is neither playing nor at its end has no stretch under way. */
	if (status->state != MEDIA_PLAYING && status->state != MEDIA_ENDED)
		media->play_from = NAN;

	/* A failure; a MediaSource's takes VP9 back before the 'error' event is queued, so that its page asks anew. */
	if (before != MEDIA_FAILED && status->state == MEDIA_FAILED) {
		media_mse_failed(media, status);
		if (media->ready_state == BIND_MEDIA_HAVE_NOTHING)
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		else if (media->range_mode == MEDIA_RANGE_DEAD || (media->range != NULL && status->error == EIO))
			media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
		else
			media_element_fail(media, BIND_MEDIA_ERR_DECODE, "decode error");
	}

	/* The engine may be gone (the failure gave it up): nothing more to follow. */
	if (media->engine == NULL)
		return;

	/* The ready state the data allows (a failed engine keeps what it had); a MediaSource's is the buffered data's, the metadata while its engine opens. */
	if (status->state != MEDIA_FAILED && media->ready_state != BIND_MEDIA_HAVE_NOTHING) {
		if (media->mse == NULL)
			target = media_element_target(media);
		else if (status->state == MEDIA_OPENING)
			target = BIND_MEDIA_HAVE_METADATA;
		else
			target = media_mse_ready_target(media);
		media_element_set_ready(media, target);
	}

	/* The engine plays or pauses as the element is. */
	media_element_engine_sync(media);
}

/*
 * Tells the element what the fetching did: a request went out, bytes came,
 * or nothing more is being fetched.  The network state and the progress
 * and suspend events follow from it.
 */
void
media_element_network(
	struct page_media *media,
	int what)
{
	double now;

	/* The time, for the pace of the progress events. */
	now = (double)wb_os_monotonic_ns() / 1000000000.0;

	/* The fetching of a <source> child that failed tells nothing. */
	if (media->select_next || media->select_waiting)
		return;

	/* A request went out: an idle element loads again (no event). */
	if (what == MEDIA_NET_SENT) {
		if (media->network_state == BIND_MEDIA_NETWORK_IDLE)
			media->network_state = BIND_MEDIA_NETWORK_LOADING;
		return;
	}

	/* The rest is about an element that is loading. */
	if (media->network_state != BIND_MEDIA_NETWORK_LOADING)
		return;

	/* Bytes came: a progress event now and then. */
	if (what == MEDIA_NET_BYTES) {
		if (now - media->progress_at >= ELEMENT_PROGRESS_SECONDS) {
			media->progress_at = now;
			media_element_queue(media, "progress");
		}
		return;
	}

	/* Nothing more to fetch: the last progress, and the element is idle. */
	media->progress_at = now;
	media_element_queue(media, "progress");
	media->network_state = BIND_MEDIA_NETWORK_IDLE;
	media_element_queue(media, "suspend");
}

/*
 * Sets the element's volume (0 to 1) and tells the sound; a change
 * queues volumechange.
 */
void
media_element_volume(
	struct page_media *media,
	double volume)
{
	/* Within 0 and 1. */
	if (volume < 0.0)
		volume = 0.0;
	if (volume > 1.0)
		volume = 1.0;

	/* Nothing changed. */
	if (volume == media->volume)
		return;

	/* The new volume reaches the sound. */
	media->volume = volume;
	media_sound_gain(media);
	media_element_queue(media, "volumechange");
}

/*
 * Mutes or unmutes the element and tells the sound; a change queues
 * volumechange.
 */
void
media_element_mute(
	struct page_media *media,
	int muted)
{
	/* Nothing changed. */
	if (muted != 0)
		muted = 1;
	if (muted == media->muted)
		return;

	/* The new state reaches the sound. */
	media->muted = muted;
	media_sound_gain(media);
	media_element_queue(media, "volumechange");
}

/*
 * Sets the playback rate or the default rate (0, or 0.0625 to 16); a
 * change queues ratechange.  Returns 0, or ENOTSUP for a rate the element
 * does not play at.
 */
int
media_element_rate(
	struct page_media *media,
	double rate,
	int is_default)
{
	/* Zero holds the playing; others must be within what the engine plays. */
	if (rate != 0.0 && !(rate >= MEDIA_RATE_MIN && rate <= MEDIA_RATE_MAX))
		return ENOTSUP;

	/* The default rate is kept for the next load. */
	if (is_default) {
		if (rate == media->default_rate)
			return 0;
		media->default_rate = rate;
		media_element_queue(media, "ratechange");
		return 0;
	}

	/* The rate of playing, and the engine at it. */
	if (rate == media->playback_rate)
		return 0;
	media->playback_rate = rate;
	media_engine_rate(media);
	media_element_queue(media, "ratechange");
	media_element_engine_sync(media);
	return 0;
}

/*
 * Makes the engine play or pause as the element is: it plays when the
 * element is not paused, has not ended, has no error and a rate other
 * than 0.
 */
void
media_element_engine_sync(
	struct page_media *media)
{
	int wanted;

	/* An engine that is open and has not failed. */
	if (media->engine == NULL)
		return;
	if (media->status.state == MEDIA_OPENING || media->status.state == MEDIA_FAILED)
		return;

	/* Whether the element is to play. */
	wanted = 1;
	if (media->paused)
		wanted = 0;
	if (media->ended_seen)
		wanted = 0;
	if (media->error != 0)
		wanted = 0;
	if (media->playback_rate == 0.0)
		wanted = 0;

	/* An engine at its end stays there until a seek (the element's play steps seek first): nothing to ask. */
	if (wanted && media->status.state == MEDIA_ENDED)
		return;

	/* The engine's call. */
	if (wanted)
		media_engine_play(media->engine);
	else
		media_engine_pause(media->engine);
}

/*
 * Tells whether the element's ended attribute is true: the engine ended
 * and no seek or load came since, and the element does not loop.
 */
int
media_element_ended(
	const struct page_media *media)
{
	int looping;

	/* Not at the end. */
	if (!media->ended_seen)
		return 0;

	/* A looping element never stays at the end. */
	looping = media_element_has_attribute(media, "loop");
	if (looping)
		return 0;
	if (media->playback_rate < 0.0)
		return 0;
	return 1;
}

/*
 * Appends an element's time ranges (buffered, seekable or played) to a
 * vector of doubles as start and end pairs.  Returns 0 or ENOMEM.
 */
int
media_element_ranges(
	const struct page_media *media,
	int which,
	struct wb_vector *ranges)
{
	double edge;
	size_t index;
	int error;

	/* Played is what was recorded. */
	if (which == BIND_MEDIA_PLAYED) {
		/* Each range, start then end. */
		for (index = 0; index < media->played.count * 2U; index++) {
			edge = media->played.items[index];
			error = wb_vector_push(ranges, &edge);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A MediaSource's are the ones its stores have. */
	if (media->mse != NULL) {
		error = media_mse_ranges(media, which, ranges);
		if (error != 0)
			return error;
		return 0;
	}

	/* A file is all there once its length is known. */
	if (media->ready_state < BIND_MEDIA_HAVE_METADATA)
		return 0;
	if (isnan(media->duration) || isinf(media->duration) || media->duration <= 0.0)
		return 0;
	edge = 0.0;
	error = wb_vector_push(ranges, &edge);
	if (error != 0)
		return error;

	/* The end of the one range. */
	edge = media->duration;
	error = wb_vector_push(ranges, &edge);
	if (error != 0)
		return error;

	/* Succeeded: the start and the end are in the vector. */
	return 0;
}

/* Tells whether the element has an attribute. */
static int
media_element_has_attribute(
	const struct page_media *media,
	const char *name)
{
	struct wb_buffer value;
	int found;

	/* The attribute is there or not; its value is not read. */
	wb_buffer_init(&value);
	found = media_attribute(media->page, media->element, name, &value);
	wb_buffer_release(&value);
	return found;
}

/*
 * Finds what the resource selection would load: the srcObject, the src
 * attribute, or the <source> children; text gets the src attribute's
 * value.  Returns ELEMENT_SELECT_*.
 */
static int
media_element_choose(
	const struct page_media *media,
	struct wb_buffer *text)
{
	const struct dom_node *child;
	int found;

	/* A srcObject comes first. */
	if (media->object)
		return ELEMENT_SELECT_OBJECT;

	/* Then the src attribute (an empty one is a failure of its own). */
	found = media_attribute(media->page, media->element, "src", text);
	if (found)
		return ELEMENT_SELECT_ATTRIBUTE;

	/* Then any <source> child (each is tried in turn, and one that cannot be played fails with its own error). */
	for (child = media->element->node.first_child; child != NULL; child = child->next) {
		if (media_element_is_source(child)) {
			wb_buffer_clear(text);
			return ELEMENT_SELECT_CHILDREN;
		}
	}

	/* Nothing to load. */
	wb_buffer_clear(text);
	return ELEMENT_SELECT_NONE;
}

/*
 * Starts the choice of a resource: the network state says there is none yet
 * and the page's next turn chooses.
 */
static void
media_element_select_begin(
	struct page_media *media)
{
	/* The resource is not chosen yet. */
	media->network_state = BIND_MEDIA_NETWORK_NO_SOURCE;
	media->select_pending = 1;
	free(media->current_src);
	media->current_src = NULL;
}

/*
 * Loads the resource a choice came to: text is the src's value (NULL for a
 * srcObject).  A failing source is the dedicated failure.
 */
static void
media_element_select_resource(
	struct page_media *media,
	const char *text,
	size_t length)
{
	struct wb_buffer location;
	int answer;
	int refused;
	int error;

	/* An element of a template's inert contents fetches nothing: its source fails. */
	if (dom_template_inert(&media->element->node)) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* A srcObject: only a MediaSource is taken, by the script's side. */
	if (text == NULL) {
		answer = 0;
		if (media_window(media) != NULL)
			(void)bind_media_notify(media_window(media), media->element, BIND_MEDIA_NOTIFY_SELECT, NULL, &answer);
		if (answer != 1)
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* An empty src, or one not to be resolved against this page, fails. */
	if (length == 0U || media->page->base == NULL) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}
	wb_buffer_init(&location);
	error = media_resolve(media, text, &location);
	if (error != 0) {
		wb_buffer_release(&location);
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}

	/* A blob: URL, when the window's media-src takes it, is a MediaSource's if the script's side has one for it, else a Blob's. */
	if (strncmp(wb_buffer_string(&location), "blob:", 5U) == 0) {
		refused = media_policy_refused(media, wb_buffer_string(&location), NULL);
		if (refused) {
			wb_buffer_release(&location);
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
			return;
		}
		answer = 0;
		if (media_window(media) != NULL)
			(void)bind_media_notify(media_window(media), media->element, BIND_MEDIA_NOTIFY_SELECT, wb_buffer_string(&location), &answer);

		/* The blob URL is the current source. */
		free(media->current_src);
		media->current_src = strdup(wb_buffer_string(&location));
		wb_buffer_release(&location);
		if (media->current_src == NULL) {
			media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
			return;
		}

		/* A MediaSource was attached: the element stays loading until the stream ends.  A Blob is played from its bytes. */
		if (answer != 1)
			media_blob_start(media, media->current_src);
		return;
	}

	/* The location is the current source, and its fetching starts. */
	free(media->current_src);
	media->current_src = strdup(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (media->current_src == NULL) {
		media_element_fail(media, BIND_MEDIA_ERR_SRC_NOT_SUPPORTED, "unsupported source");
		return;
	}
	error = media_fetch_start(media, media->current_src);
	if (error != 0)
		media_element_fail(media, BIND_MEDIA_ERR_NETWORK, "network error");
}

/*
 * The child after the one the choice last passed: the first child before
 * any, or when the one passed is no longer a child of the element.
 */
static struct dom_node *
media_element_after_pointer(
	const struct page_media *media)
{
	/* From the start. */
	if (media->select_pointer == NULL || media->select_pointer->parent != &media->element->node)
		return media->element->node.first_child;
	return media->select_pointer->next;
}

/* Tells whether a node is an HTML <source> element. */
static int
media_element_is_source(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* An element of HTML's namespace with the tag. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_SOURCE)
		return 0;
	return 1;
}

/*
 * Tries the <source> children after the one last passed: a child without
 * a src, with an empty one, or with a type that cannot be played fails at
 * once (its error event) and the next is taken; the first other one is
 * loaded.  When none is left the element waits for one to be inserted.
 */
static void
media_element_select_child(
	struct page_media *media)
{
	struct dom_element *candidate;
	struct dom_node *node;
	struct wb_buffer text;
	struct wb_buffer type;
	unsigned answer;
	unsigned kinds;
	int found;
	int error;

	/* What the candidate before had begun is given up. */
	if (media->mse != NULL)
		media_mse_detach(media);
	media_engine_stop(media);
	media_fetch_clear(media);
	media->network_state = BIND_MEDIA_NETWORK_LOADING;

	/* Each child after the pointer, the pointer passing it. */
	for (;;) {
		node = media_element_after_pointer(media);
		if (node == NULL)
			break;
		media->select_pointer = node;

		/* The record's cell holds it now (a DOM node is made old and never moved, so no other barrier is needed). */
		vm_heap_barrier(media->page->heap, &media->keep->cell, node);
#if VM_HEAP_NEW

		/* Mirrors the chosen <source> child onto the element so idle tracing keeps it alive. */
		if (media->element != NULL)
			media->element->media_source = node;
#endif
		if (!media_element_is_source(node))
			continue;
		candidate = (struct dom_element *)node;

		/* A src that is there and not empty. */
		wb_buffer_init(&text);
		found = media_attribute(media->page, candidate, "src", &text);
		if (!found || text.length == 0U) {
			wb_buffer_release(&text);
			media_element_queue_at(media, candidate, "error");
			continue;
		}

		/* A type that can be played, when one is given. */
		wb_buffer_init(&type);
		found = media_attribute(media->page, candidate, "type", &type);
		error = 0;
		answer = MEDIA_TYPE_MAYBE;
		if (found && type.length > 0U)
			error = wb_media_type_check(wb_buffer_string(&type), type.length, MEDIA_TYPE_PLAY, &answer, &kinds);
		wb_buffer_release(&type);
		if (error != 0 || answer == MEDIA_TYPE_NO) {
			wb_buffer_release(&text);
			media_element_queue_at(media, candidate, "error");
			continue;
		}

		/* The candidate is loaded (a failure of it comes back to media_element_fail). */
		media_element_select_resource(media, wb_buffer_string(&text), text.length);
		wb_buffer_release(&text);
		return;
	}

	/* None is left: the element waits for a <source> child inserted after the last one. */
	media->network_state = BIND_MEDIA_NETWORK_NO_SOURCE;
	media->select_waiting = 1;
}

/* Queues an event of a type at an element: the media element or one of its <source> children (a media event does not bubble). */
static void
media_element_queue_at(
	struct page_media *media,
	struct dom_element *target,
	const char *type)
{
	struct bind_window *window;

	/* A page without scripts has nobody to tell. */
	window = media_window(media);
	if (window == NULL)
		return;
	(void)bind_media_notify(window, target, BIND_MEDIA_NOTIFY_EVENT, type, NULL);
}

/* Tells whether the element is a <video>. */
static int
media_element_is_video(
	const struct page_media *media)
{
	/* The tag decides. */
	if (media->element->tag == DOM_TAG_VIDEO)
		return 1;
	return 0;
}

/* Queues a timeupdate and remembers the position it told. */
static void
media_element_timeupdate(
	struct page_media *media)
{
	/* The event, and the position it told. */
	media->told_time = media->current_time;
	media_element_queue(media, "timeupdate");
}

/* Tells that the element is playing now (the playing event, and the play() promises kept). */
static void
media_element_playing(
	struct page_media *media)
{
	/* The event, then the promises. */
	media_element_queue(media, "playing");
	media_element_settle(media, NULL);
}

/*
 * Starts a paused element playing when its autoplay attribute says so, once
 * it has enough data: only a muted one, until the script plays it.
 */
static void
media_element_autoplay(
	struct page_media *media)
{
	int wanted;

	/* A paused element that no script played or paused. */
	if (!media->paused || !media->autoplaying)
		return;

	/* With the attribute, and muted. */
	wanted = media_element_has_attribute(media, "autoplay");
	if (!wanted || !media->muted)
		return;

	/* It plays. */
	media->paused = 0;
	media_poster_end(media);
	media_element_queue(media, "play");
	media_element_playing(media);
	media->autoplaying = 0;
}

/* Adds the time played from where this playing began up to a position. */
static void
media_element_note_played(
	struct page_media *media,
	double end)
{
	/* Only a stretch that has a start and some length. */
	if (isnan(media->play_from) || !(end > media->play_from))
		return;

	/* The stretch joins the played ranges (a range left out for want of room is left out). */
	(void)wb_ranges_add(&media->played, media->play_from, end, ELEMENT_PLAYED_SLACK);
	media->play_from = end;
}

/* Adds the stretch played up to a position, and ends the playing. */
static void
media_element_stop_playing(
	struct page_media *media,
	double end)
{
	/* The stretch, then no stretch is under way. */
	media_element_note_played(media, end);
	media->play_from = NAN;
}

/* The length the engine reports, NaN when it does not know one. */
static double
media_element_engine_duration(
	const struct page_media *media)
{
	double length;

	/* A length above 0 that is finite. */
	length = media->status.duration;
	if (!(length > 0.0) || isinf(length))
		return NAN;
	return length;
}

/* The ready state the engine's data allows: nothing while it opens, the current frame while it waits for sound, else enough. */
static int
media_element_target(
	const struct page_media *media)
{
	/* An engine still opening has no data. */
	if (media->status.state == MEDIA_OPENING)
		return BIND_MEDIA_HAVE_NOTHING;

	/* One that ran out of sound stands at the current data; the first moments of playing do not count, the sink is not fed yet. */
	if (media->status.waiting && media->advanced)
		return BIND_MEDIA_HAVE_CURRENT_DATA;
	return BIND_MEDIA_HAVE_ENOUGH_DATA;
}

/* Takes the ready state one step up, with the step's events. */
static void
media_element_step_up(
	struct page_media *media)
{
	double length;
	double start;
	int changed;

	/* The step from the state it is at. */
	switch (media->ready_state) {
	case BIND_MEDIA_HAVE_NOTHING:
		/* The length is known (told when it changed), and a video's size.  A MediaSource's length is its own. */
		if (media->mse != NULL)
			length = media->mse->duration;
		else
			length = media_element_engine_duration(media);
		changed = !media_element_same_double(length, media->duration);
		media->duration = length;
		if (changed)
			media_element_queue(media, "durationchange");
		if (media_element_is_video(media) && media->status.width > 0 && media->status.height > 0) {
			media->told_width = media->status.width;
			media->told_height = media->status.height;
			media_element_queue(media, "resize");
		}

		/* The metadata is there; a position set before it is sought now. */
		media->ready_state = BIND_MEDIA_HAVE_METADATA;
		media_element_queue(media, "loadedmetadata");
		if (media->default_start != 0.0) {
			start = media->default_start;
			media->default_start = 0.0;
			media_element_seek(media, start, 0);
		}
		break;

	case BIND_MEDIA_HAVE_METADATA:
		/* The data of the current position is there; the first time, the frame is loaded. */
		media->ready_state = BIND_MEDIA_HAVE_CURRENT_DATA;
		if (!media->loaded_data) {
			media->loaded_data = 1;
			media_element_queue(media, "loadeddata");
		}
		break;

	case BIND_MEDIA_HAVE_CURRENT_DATA:
		/* Data for the next frame too: it can play, and a playing element is playing. */
		media->ready_state = BIND_MEDIA_HAVE_FUTURE_DATA;
		media_element_queue(media, "canplay");
		if (!media->paused)
			media_element_playing(media);
		break;

	default:
		/* Enough to play on to the end: a muted autoplay starts, and canplaythrough. */
		media->ready_state = BIND_MEDIA_HAVE_ENOUGH_DATA;
		media_element_autoplay(media);
		media_element_queue(media, "canplaythrough");
		break;
	}
}

/* Takes the ready state one step down, with the step's events. */
static void
media_element_step_down(
	struct page_media *media)
{
	int playing;

	/* From the future data: an element that was playing now waits for data. */
	if (media->ready_state == BIND_MEDIA_HAVE_FUTURE_DATA) {
		playing = 0;
		if (!media->paused && !media->ended_seen && media->error == 0)
			playing = 1;
		media->ready_state = BIND_MEDIA_HAVE_CURRENT_DATA;
		if (playing) {
			media_element_timeupdate(media);
			media_element_queue(media, "waiting");
		}
		return;
	}

	/* The others lose the data without a word. */
	media->ready_state--;
}

/*
 * The engine has opened: the length, the video's size and the ready state
 * its data allows are told, one step at a time; a file of a local path has
 * nothing to fetch, so it is idle now.
 */
static void
media_element_open(
	struct page_media *media)
{
	/* A local file is read where it is: no fetching to wait for. */
	if (media->local && media->network_state == BIND_MEDIA_NETWORK_LOADING) {
		media->network_state = BIND_MEDIA_NETWORK_IDLE;
		media_element_queue(media, "suspend");
	}

	/* The engine's speed for the element's rate, now that it is known whether there are pictures. */
	media_engine_rate(media);

	/* A MediaSource's engine starts where the element stands (its frames need not begin at 0); the ready state follows its buffered data. */
	if (media->mse != NULL) {
		media_element_seek(media, media->current_time, 1);
		return;
	}

	/* The data it has. */
	media_element_set_ready(media, media_element_target(media));
}

/*
 * The engine played to its end: a looping element goes back to its start
 * and goes on, another stops there and says so.
 */
static void
media_element_ended_engine(
	struct page_media *media)
{
	double end;
	int looping;

	/* A looping element plays on from the start (it stays as paused as it was). */
	looping = media_element_has_attribute(media, "loop");
	if (looping && media->playback_rate >= 0.0) {
		media_element_seek(media, 0.0, 0);
		return;
	}

	/* Another stands at its end: the length, or where the engine stopped. */
	end = media->duration;
	if (isnan(end))
		end = media->status.position;
	media_element_stop_playing(media, end);
	media->current_time = end;
	media_element_timeupdate(media);

	/* A playing element is now paused at the end. */
	if (!media->paused) {
		media->paused = 1;
		media_element_queue(media, "pause");
		media_element_settle(media, "AbortError");
	}
	media->ended_seen = 1;
	media_element_queue(media, "ended");
}

/* Keeps a time within what can be sought: 0 to the length, or as far as there is for a stream without one. */
static double
media_element_limit(
	const struct page_media *media,
	double seconds)
{
	/* Never before the start. */
	if (seconds < 0.0)
		seconds = 0.0;

	/* A length bounds it; a MediaSource of no end bounds nothing (the data may come later), and another stream of no end holds the start. */
	if (!isnan(media->duration) && !isinf(media->duration) && seconds > media->duration)
		seconds = media->duration;
	if (isinf(media->duration) && media->mse == NULL)
		seconds = 0.0;
	return seconds;
}

/* Tells whether two lengths are the same, NaN being the same as NaN. */
static int
media_element_same_double(
	double a,
	double b)
{
	/* Both not known. */
	if (isnan(a) && isnan(b))
		return 1;

	/* Equal. */
	if (a == b)
		return 1;
	return 0;
}

/*
 * Shows the line that says a sound or a video cannot be played, which a document made around one holds, hidden, after its
 * element: a failure of any other element's media is its page's to tell.
 */
static void
media_element_tell_page(
	struct page_media *media)
{
	struct dom_node *next;
	struct vm_string *hidden;
	int paragraph;

	/* Only the element of the document the page made around the media. */
	if (!media->page->media_document || media->element->node.document != media->page->document)
		return;

	/* The line stands next to it. */
	next = media->element->node.next;
	if (next == NULL)
		return;
	paragraph = dom_element_is(next, DOM_NS_HTML, DOM_TAG_P);
	if (!paragraph)
		return;

	/* The attribute that hides it goes; without memory the line stays hidden. */
	hidden = vm_atom_from_ascii(media->page->heap, "hidden");
	if (hidden == NULL)
		return;
	(void)dom_element_remove_attribute((struct dom_element *)next, hidden);
}

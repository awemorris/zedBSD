/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine's sound: the program's sound output (browser_audio_set) and
 * the mixer of the media elements' sources over it (base/audio.h).
 *
 * Time.  The output's frames are numbered on one axis, G, in frames of
 * WB_AUDIO_RATE.  The mixer sums the sources' frames ahead of what the
 * output consumed, G frame by G frame (mixed_g is where the sums reached),
 * and each source remembers where its frames went in G (its anchors).
 * What the output heard (heard_g) then says what each source heard.  While
 * no output plays (a virtual output) heard_g follows the monotonic clock.
 *
 * Who owns what.  The state of the output (its stream, the sums' position,
 * the virtual output) belongs to the one thread that pumps, so it needs no
 * lock.  The mixer's lock guards the list of sources and the quit flag; a
 * source's lock guards its mixed position and its anchors.  The lock order
 * is the mixer's, then a source's.  No lock is held across a call into the
 * program's output.  The ring of a source is written by its writer without
 * a lock: the writer's count (written) is published with release, and the
 * writer reuses only the room below the position the mixer last published
 * (floor).
 *
 * A call into the output that waits (open, start, stop, close) is bracketed
 * by the sources' call_on: their heard positions then run on at the
 * monotonic clock's pace, up to what was written, and the frames so heard
 * are passed over unmixed afterwards.  A source whose sound has yet to
 * begin stands still first, for up to WB_AUDIO_HOLD_MS a call, so that its
 * first frames are not among those.  When the stream starts, what the
 * virtual output mixed ahead and dropped is mixed again for the device.
 *
 * A diverted source is read by its owner (wb_audio_source_take), not mixed:
 * the mixer keeps its floor up to date and, when nobody takes from it, moves
 * it on by the clock.  Its heard position is reckoned from the last take:
 * the frame it reached and the time that frame is heard.
 */

#include "base/audio.h"

#include "base/os-time.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <browser/browser.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The states of the output's stream. */
#define STREAM_CLOSED		0
#define STREAM_STOPPED		1
#define STREAM_RUNNING		2
#define STREAM_STOPPING		3

/* What a tick does to the output's stream. */
#define ACTION_NONE		0
#define ACTION_OPEN		1
#define ACTION_START		2
#define ACTION_STOP		3
#define ACTION_CLOSE		4

/* The most calls into the output's stream one tick makes (open, then start). */
#define PUMP_STEPS		4

/* Nanoseconds in a millisecond. */
#define NS_PER_MS		1000000ULL

/* The sample value that is 1.0 as a float, for the frames a diverted source's reader takes. */
#define SAMPLE_UNIT		32768.0f

/* The range of a sample, as the floats of a sum. */
#define SAMPLE_MIN		(-32768.0f)
#define SAMPLE_MAX		(32767.0f)

/*
 * Where a run of one source's frames went in the output: the output's
 * frame (in G), the source's first frame, and how many frames.
 */
struct wb_audio_anchor {
	uint64_t out;
	uint64_t from;
	uint64_t count;
};

/*
 * One media element's sound: a ring its writer fills and the mixer reads.
 * Lives from wb_audio_source_open to wb_audio_source_close.
 */
struct wb_audio_source {
	struct wb_audio_mixer *mixer;
	struct wb_audio_source *next;

	/* The ring: source frame f is at ring[(f % WB_AUDIO_RING_FRAMES) * 2]. */
	int16_t ring[WB_AUDIO_RING_FRAMES * WB_AUDIO_CHANNELS];

	/* The frames written, by the writer alone; stored with release, read with acquire. */
	uint64_t written;

	/* The ring's room is counted from here: the position the mixer last published as heard. */
	uint64_t floor;

	/* Whether the mixer reads this source (1) or holds it (0). */
	int playing;

	/* The gain as the bits of a float. */
	uint32_t gain_bits;

	/* Guards everything below. */
	struct wb_mutex lock;

	/* Where the mixer reads next; a hold takes it back to the heard position. */
	uint64_t mixed;

	/* The anchors of the frames mixed and not yet forgotten, oldest first, as a ring. */
	struct wb_audio_anchor anchors[WB_AUDIO_ANCHORS];
	unsigned anchor_first;
	unsigned anchor_count;

	/* The largest heard position given out (heard never goes back). */
	uint64_t heard_last;

	/*
	 * While a call into the output waits (call_on): the heard position and
	 * the time it runs on from, at the clock's pace.  The time is later than
	 * the call's beginning for a source whose sound has yet to begin: its
	 * heard position stands still until then.
	 */
	int call_on;
	uint64_t call_h0;
	uint64_t call_t0_ns;

	/* The heard position a hold stands at. */
	uint64_t held_at;

	/* Whether the last tick read frames from this source. */
	int read_last_tick;

	/* Whether its owner's reader reads it (1) instead of the mixer (0). */
	int diverted;

	/* A diverted source: the source frame the reader reached, and when (ns) that frame is heard. */
	uint64_t taken_end;
	uint64_t taken_end_ns;

	/* The time of the last take (or of the divert or play), and of the last tick that looked. */
	uint64_t pulled_ns;
	uint64_t tick_ns;

	/* Nobody takes from it: the clock moves it on from the frame paced_from at paced_ns. */
	int paced;
	uint64_t paced_from;
	uint64_t paced_ns;
};

/*
 * The positions of the output at one tick, in G: what it heard and what it
 * consumed, and the time (monotonic, ns) the heard position was reckoned at.
 */
struct audio_position {
	uint64_t heard_g;
	uint64_t consumed_g;
	int64_t time_ns;
};

/*
 * A mixer: the sources, the output, and the state of the output's stream.
 */
struct wb_audio_mixer {
	struct browser_audio output;
	int has_output;
	unsigned flags;

	/* Guards the sources, quit and thread_started. */
	struct wb_mutex lock;
	struct wb_cond wake;
	struct wb_audio_source *sources;
	struct wb_thread thread;
	int thread_started;
	int quit;

	/* The state below belongs to the thread that pumps. */
	int started;
	uint64_t mixed_g;
	int16_t pending[WB_AUDIO_LEAD_FRAMES * WB_AUDIO_CHANNELS];
	size_t pending_count;
	float work[WB_AUDIO_LEAD_FRAMES * WB_AUDIO_CHANNELS];
	int stream_state;
	void *stream;
	uint64_t device_written;
	int64_t base;
	uint64_t virtual_g0;
	uint64_t virtual_t0_ns;
	int inaudible;
	uint64_t inaudible_since_ns;
	int open_failed;
	uint64_t open_failed_ns;
	int audible_before;

	/* The last pump's time (for a mixer without a thread, its clock); atomic. */
	uint64_t last_now_ns;

	/* The last tick's heard position of the output (G) and the time it holds at; atomic. */
	uint64_t tick_heard_g;
	int64_t tick_time_ns;

	/* The diagnostic line of BROWSER_AUDIO_TRACE: whether it is on, and when it was last written (ns). */
	int trace;
	uint64_t trace_last_ns;
};

/*
 * The table the program gave with browser_audio_set, the mixer of the
 * process made over it and the lock of both.  The table is given once;
 * the mixer is made at the first use and is never freed.
 */
static struct wb_static_mutex process_lock = WB_STATIC_MUTEX_INIT;
static struct browser_audio process_table;
static int process_table_given;
static struct wb_audio_mixer *process_mixer;

static uint64_t audio_frames_between(uint64_t from_ns, uint64_t to_ns);
static int audio_table_valid(const struct browser_audio *table);
static uint64_t mixer_clock(struct wb_audio_mixer *mixer);
static uint64_t mixer_now(struct wb_audio_mixer *mixer, uint64_t now_ns);
static float gain_value(const struct wb_audio_source *source);
static uint64_t source_value(struct wb_audio_source *source, uint64_t position);
static uint64_t source_position(struct wb_audio_mixer *mixer);
static void source_cut(struct wb_audio_source *source, uint64_t value);
static void source_add_anchor(struct wb_audio_source *source, uint64_t out, uint64_t from, uint64_t count);
static void source_trim(struct wb_audio_source *source, uint64_t heard_g);
static void source_capture_call(struct wb_audio_source *source, uint64_t now_ns);
static int source_call_holds(struct wb_audio_source *source, uint64_t value);
static void source_restart_call(struct wb_audio_source *source);
static void source_finish_call(struct wb_audio_source *source, uint64_t now_ns);
static int source_audible(struct wb_audio_source *source);
static uint64_t source_taken_value(struct wb_audio_source *source);
static void source_pace(struct wb_audio_source *source);
static void mixer_read_position(struct wb_audio_mixer *mixer, uint64_t now_ns, struct audio_position *position);
static int mixer_any_audible(struct wb_audio_mixer *mixer);
static int mixer_decide(struct wb_audio_mixer *mixer, uint64_t now_ns, int audible, int became_audible, const struct audio_position *position);
static int mixer_call(struct wb_audio_mixer *mixer, int action, const struct audio_position *position);
static void mixer_sum(struct wb_audio_mixer *mixer, const struct audio_position *position);
static void mixer_write(struct wb_audio_mixer *mixer);
static void mixer_publish(struct wb_audio_mixer *mixer, const struct audio_position *position);
static void mixer_trace(struct wb_audio_mixer *mixer, uint64_t now_ns, const struct audio_position *position);
static void mixer_close_stream(struct wb_audio_mixer *mixer);
static void mixer_run(void *argument);

/*
 * Gives the engine the program's sound output (<browser/browser.h>).
 *
 * Returns 0, EINVAL (NULL), ENOTSUP (a version the engine does not know or
 * a missing call) or EBUSY (a table was given, or the process's mixer was
 * made without one).
 */
int
browser_audio_set(
	const struct browser_audio *audio)
{
	int valid;
	int error;

	/* A table is needed. */
	if (audio == NULL)
		return EINVAL;

	/* A table of this version or an older one, with every call. */
	if (audio->version < 1 || audio->version > BROWSER_AUDIO_VERSION)
		return ENOTSUP;
	valid = audio_table_valid(audio);
	if (!valid)
		return ENOTSUP;

	/* The one lock of the process's table and mixer. */
	error = wb_static_mutex_lock(&process_lock);
	if (error != 0)
		return error;

	/* Only one table, and none once the mixer began without one. */
	if (process_table_given || process_mixer != NULL) {
		wb_static_mutex_unlock(&process_lock);
		return EBUSY;
	}

	/* Keeps the table. */
	process_table = *audio;
	process_table_given = 1;
	wb_static_mutex_unlock(&process_lock);

	/* Succeeded: the engine has the program's sound output. */
	return 0;
}

/*
 * Makes a mixer over an output table.
 *
 * Returns 0 with *mixer, EINVAL, ENOMEM, or what the making of a lock
 * returned (ENOTSUP without the program's threads).
 */
int
wb_audio_mixer_create(
	const struct browser_audio *output,
	unsigned flags,
	struct wb_audio_mixer **mixer)
{
	struct wb_audio_mixer *made;
	int valid;
	int error;

	/* A place for the result, and only the flags there are. */
	if (mixer == NULL)
		return EINVAL;
	*mixer = NULL;
	if ((flags & ~WB_AUDIO_THREADED) != 0)
		return EINVAL;

	/* A table of a version the engine knows, with every call. */
	if (output != NULL) {
		if (output->version < 1 || output->version > BROWSER_AUDIO_VERSION)
			return EINVAL;
		valid = audio_table_valid(output);
		if (!valid)
			return EINVAL;
	}

	/* Allocates the mixer. */
	made = (struct wb_audio_mixer *)calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Makes its lock and its condition. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}
	error = wb_cond_init(&made->wake);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Keeps the output and how the mixer runs. */
	if (output != NULL) {
		made->output = *output;
		made->has_output = 1;
	}
	made->flags = flags;
	made->stream_state = STREAM_CLOSED;

	/* A developer's trace: BROWSER_AUDIO_TRACE makes the pump write one line of the output's positions a second. */
	if (getenv("BROWSER_AUDIO_TRACE") != NULL)
		made->trace = 1;

	/* Succeeded: the mixer is the caller's. */
	*mixer = made;
	return 0;
}

/*
 * Frees a mixer: ends its thread, closes the output's stream.
 */
void
wb_audio_mixer_destroy(
	struct wb_audio_mixer *mixer)
{
	/* Nothing to free. */
	if (mixer == NULL)
		return;

	/* The thread ends the stream itself; a mixer without one is closed here. */
	if (mixer->thread_started) {
		wb_mutex_lock(&mixer->lock);

		mixer->quit = 1;
		wb_cond_broadcast(&mixer->wake);

		wb_mutex_unlock(&mixer->lock);

		/* Waits for the thread, outside the lock (it takes the lock to end). */
		wb_thread_join(&mixer->thread);
	} else {
		mixer_close_stream(mixer);
	}

	/* Frees what the mixer holds. */
	wb_cond_destroy(&mixer->wake);
	wb_mutex_destroy(&mixer->lock);
	free(mixer);
}

/*
 * Does one tick of a mixer's work at the monotonic time now_ns.
 *
 * Returns 0, or the errno value of the output's open when it failed in this
 * tick.
 */
int
wb_audio_mixer_pump(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns)
{
	struct audio_position position;
	uint64_t now;
	int steps;
	int action;
	int audible;
	int became_audible;
	int call_error;
	int open_error;

	/* The clock of a mixer without a thread is the time it was pumped at. */
	portable_atomic_store(&mixer->last_now_ns, now_ns, PORTABLE_RELEASE);
	now = now_ns;
	open_error = 0;

	/* The virtual output starts at frame 0 at the first pump. */
	if (!mixer->started) {
		mixer->started = 1;
		mixer->virtual_g0 = mixer->mixed_g;
		mixer->virtual_t0_ns = now;
	}

	/* Whether any source makes a sound now, and whether that began with this tick. */
	audible = mixer_any_audible(mixer);
	became_audible = 0;
	if (audible && !mixer->audible_before)
		became_audible = 1;
	mixer->audible_before = audible;

	/* Opens, starts, stops or closes the output's stream as the state says, one call at a time. */
	position.heard_g = 0;
	position.consumed_g = 0;
	position.time_ns = 0;
	for (steps = 0;
	     steps < PUMP_STEPS;
	     steps++) {
		mixer_read_position(mixer, now, &position);
		action = mixer_decide(mixer, now, audible, became_audible, &position);
		if (action == ACTION_NONE)
			break;

		call_error = mixer_call(mixer, action, &position);
		if (action == ACTION_OPEN && call_error != 0)
			open_error = call_error;
		now = mixer_now(mixer, now);
	}

	/* The positions as they are after the last call. */
	if (steps == PUMP_STEPS)
		mixer_read_position(mixer, now, &position);

	/* Sums the sources, writes the sum, and tells the sources what was heard. */
	mixer_sum(mixer, &position);
	mixer_write(mixer);
	mixer_publish(mixer, &position);

	/* Writes the diagnostic line, when it is wanted and a second has passed. */
	if (mixer->trace)
		mixer_trace(mixer, now_ns, &position);

	/* Reports the open's failure of this tick, if any. */
	return open_error;
}

/*
 * Gets the process's mixer, made at the first call.
 *
 * Returns 0 with *mixer, or what the making of the mixer returned.
 */
int
wb_audio_mixer_process(
	struct wb_audio_mixer **mixer)
{
	const struct browser_audio *table;
	int error;

	/* A place for the result. */
	if (mixer == NULL)
		return EINVAL;

	/* The one lock of the process's table and mixer. */
	error = wb_static_mutex_lock(&process_lock);
	if (error != 0) {
		*mixer = NULL;
		return error;
	}

	/* Makes the mixer over the table given with browser_audio_set, if one was. */
	if (process_mixer == NULL) {
		table = NULL;
		if (process_table_given)
			table = &process_table;
		error = wb_audio_mixer_create(table, WB_AUDIO_THREADED, &process_mixer);
		if (error != 0) {
			wb_static_mutex_unlock(&process_lock);
			*mixer = NULL;
			return error;
		}
	}
	*mixer = process_mixer;
	wb_static_mutex_unlock(&process_lock);

	/* Succeeded: the process's mixer. */
	return 0;
}

/*
 * Opens a source on a mixer.
 *
 * Returns 0 with *source, EINVAL, ENOMEM, or what the start of the thread
 * or the making of a lock returned.
 */
int
wb_audio_source_open(
	struct wb_audio_mixer *mixer,
	struct wb_audio_source **source)
{
	struct wb_audio_source *made;
	float one;
	int error;

	/* A mixer and a place for the result. */
	if (mixer == NULL || source == NULL)
		return EINVAL;
	*source = NULL;

	/* Allocates the source: an empty ring, held, gain 1. */
	made = (struct wb_audio_source *)calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->mixer = mixer;
	one = 1.0f;
	memcpy(&made->gain_bits, &one, sizeof(made->gain_bits));

	/* Makes its lock. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Puts the source on the list; the thread starts with the first one ever. */
	wb_mutex_lock(&mixer->lock);

	if ((mixer->flags & WB_AUDIO_THREADED) != 0 && !mixer->thread_started) {
		error = wb_thread_start("browser-audio", 0, mixer_run, mixer, &mixer->thread);
		if (error != 0) {
			wb_mutex_unlock(&mixer->lock);
			wb_mutex_destroy(&made->lock);
			free(made);
			return error;
		}
		mixer->thread_started = 1;
	}
	made->next = mixer->sources;
	mixer->sources = made;
	wb_cond_broadcast(&mixer->wake);

	wb_mutex_unlock(&mixer->lock);

	/* Succeeded: the source is the caller's. */
	*source = made;
	return 0;
}

/*
 * Closes a source: the mixer stops reading it and it is freed.
 */
void
wb_audio_source_close(
	struct wb_audio_source *source)
{
	struct wb_audio_mixer *mixer;
	struct wb_audio_source **link;

	/* Nothing to close. */
	if (source == NULL)
		return;
	mixer = source->mixer;

	/* Takes the source off the list; the mixer reads the list only under this lock. */
	wb_mutex_lock(&mixer->lock);

	link = &mixer->sources;
	while (*link != NULL && *link != source)
		link = &(*link)->next;
	if (*link == source)
		*link = source->next;

	wb_mutex_unlock(&mixer->lock);

	/* Frees it: nothing reaches it any more. */
	wb_mutex_destroy(&source->lock);
	free(source);
}

/*
 * Writes frames into a source's ring, as many as there is room for.
 */
size_t
wb_audio_source_write(
	struct wb_audio_source *source,
	const int16_t *frames,
	size_t count)
{
	uint64_t written;
	uint64_t floor;
	uint64_t room;
	size_t take;
	size_t start;
	size_t first;

	/* The writer's own count, and the position below which the ring may be reused. */
	written = portable_atomic_load(&source->written, PORTABLE_RELAXED);
	floor = portable_atomic_load(&source->floor, PORTABLE_ACQUIRE);

	/* The room: the ring less the frames not yet heard. */
	room = 0;
	if (written - floor < WB_AUDIO_RING_FRAMES)
		room = WB_AUDIO_RING_FRAMES - (written - floor);
	take = count;
	if ((uint64_t)take > room)
		take = (size_t)room;
	if (take == 0)
		return 0;

	/* Copies the frames in, in two pieces where the ring wraps. */
	start = (size_t)(written % WB_AUDIO_RING_FRAMES);
	first = take;
	if (first > WB_AUDIO_RING_FRAMES - start)
		first = WB_AUDIO_RING_FRAMES - start;
	memcpy(&source->ring[start * WB_AUDIO_CHANNELS], frames, first * WB_AUDIO_CHANNELS * sizeof(int16_t));
	if (take > first)
		memcpy(&source->ring[0], frames + first * WB_AUDIO_CHANNELS, (take - first) * WB_AUDIO_CHANNELS * sizeof(int16_t));

	/* Publishes the frames to the mixer. */
	portable_atomic_store(&source->written, written + take, PORTABLE_RELEASE);

	/* Succeeded: the frames taken. */
	return take;
}

/*
 * Reports how many of the frames written to a source the mixer has not taken.
 */
size_t
wb_audio_source_waiting(
	struct wb_audio_source *source)
{
	uint64_t written;
	uint64_t mixed;

	/* The writer's own count, which no other thread changes. */
	written = portable_atomic_load(&source->written, PORTABLE_RELAXED);

	/* Where the mixer reads next. */
	wb_mutex_lock(&source->lock);

	mixed = source->mixed;

	wb_mutex_unlock(&source->lock);

	/* A mixer that reached the writer's count has nothing left to take. */
	if (mixed >= written)
		return 0;

	/* Succeeded: the frames that wait. */
	return (size_t)(written - mixed);
}

/*
 * Reports how many of a source's frames were heard.
 */
uint64_t
wb_audio_source_heard(
	struct wb_audio_source *source)
{
	uint64_t position;
	uint64_t value;

	/* Where the output is now, reckoned outside the source's lock. */
	position = source_position(source->mixer);

	/* The source's heard position at that point. */
	wb_mutex_lock(&source->lock);

	value = source_value(source, position);

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the frames heard. */
	return value;
}

/*
 * Drops what a source holds and was not heard.
 */
void
wb_audio_source_flush(
	struct wb_audio_source *source)
{

	/* Only the source's own lock: the mixer's output calls are not waited for. */
	wb_mutex_lock(&source->lock);

	portable_atomic_store(&source->written, 0, PORTABLE_RELEASE);
	portable_atomic_store(&source->floor, 0, PORTABLE_RELEASE);
	source->mixed = 0;
	source->anchor_first = 0;
	source->anchor_count = 0;
	source->heard_last = 0;
	source->call_h0 = 0;
	source->held_at = 0;
	source->taken_end = 0;
	source->taken_end_ns = 0;
	source->paced = 0;

	/* While a call waits, what is written next runs on from here. */
	if (source->call_on)
		source_restart_call(source);

	wb_mutex_unlock(&source->lock);
}

/*
 * Makes a source play or hold.
 */
void
wb_audio_source_play(
	struct wb_audio_source *source,
	int playing)
{
	struct wb_audio_mixer *mixer;
	uint64_t position;
	uint64_t value;
	int now_playing;

	mixer = source->mixer;
	position = source_position(mixer);

	wb_mutex_lock(&source->lock);

	now_playing = portable_atomic_load(&source->playing, PORTABLE_RELAXED);
	if (playing != 0 && !now_playing) {
		/* Plays: the next sum reads from the held position; a call that waits runs it on from now. */
		if (source->call_on)
			source_restart_call(source);

		/* A diverted source's reader has a while to take from it before the clock moves it on. */
		source->pulled_ns = mixer_clock(mixer);
		source->tick_ns = source->pulled_ns;
		source->paced = 0;
		portable_atomic_store(&source->playing, 1, PORTABLE_RELEASE);
	} else if (playing == 0 && now_playing) {
		/* Holds: heard stands still at its value now, and what was mixed and not heard is mixed again. */
		value = source_value(source, position);
		source->held_at = value;
		source->call_h0 = value;
		source->mixed = value;
		source_cut(source, value);
		source->taken_end = value;
		source->taken_end_ns = 0;
		source->paced = 0;
		portable_atomic_store(&source->playing, 0, PORTABLE_RELEASE);
	}

	wb_mutex_unlock(&source->lock);
}

/*
 * Has a source read by its owner's reader instead of the mixer, or by the
 * mixer again.
 */
void
wb_audio_source_divert(
	struct wb_audio_source *source,
	int diverted)
{
	struct wb_audio_mixer *mixer;
	uint64_t position;
	uint64_t value;
	uint64_t now;
	int wanted;

	mixer = source->mixer;
	position = source_position(mixer);
	wanted = 0;
	if (diverted != 0)
		wanted = 1;

	wb_mutex_lock(&source->lock);

	/* Nothing changes for a source already read as wanted. */
	if (source->diverted == wanted) {
		wb_mutex_unlock(&source->lock);
		return;
	}

	/* What was heard stands; what was read ahead of it goes to the new reader. */
	value = source_value(source, position);
	now = mixer_clock(mixer);
	source->held_at = value;
	source->mixed = value;
	source->anchor_first = 0;
	source->anchor_count = 0;
	source->read_last_tick = 0;
	source->call_h0 = value;
	source->call_t0_ns = now;
	source->call_on = 0;

	/* The new reader starts from here. */
	source->taken_end = value;
	source->taken_end_ns = 0;
	source->pulled_ns = now;
	source->tick_ns = now;
	source->paced = 0;
	source->diverted = wanted;

	wb_mutex_unlock(&source->lock);
}

/*
 * Takes frames of a diverted, playing source for its owner's reader.
 */
size_t
wb_audio_source_take(
	struct wb_audio_source *source,
	float *frames,
	size_t count,
	uint64_t lead_ns)
{
	uint64_t written;
	uint64_t available;
	uint64_t now;
	size_t slot;
	size_t i;
	float gain;
	float sample;
	int playing;

	wb_mutex_lock(&source->lock);

	/* Only a diverted source that plays gives its frames. */
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
	if (!source->diverted || !playing) {
		wb_mutex_unlock(&source->lock);
		return 0;
	}

	/* The reader is there: the clock does not move the source on. */
	now = mixer_clock(source->mixer);
	source->pulled_ns = now;
	source->paced = 0;

	/* As many as were written and not taken. */
	written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
	available = 0;
	if (written > source->mixed)
		available = written - source->mixed;
	if ((uint64_t)count > available)
		count = (size_t)available;

	/* Copies them out as floats, the gain applied. */
	gain = gain_value(source);
	slot = (size_t)(source->mixed % WB_AUDIO_RING_FRAMES);
	for (i = 0;
	     i < count;
	     i++) {
		sample = (float)source->ring[slot * WB_AUDIO_CHANNELS];
		frames[i * WB_AUDIO_CHANNELS] = sample / SAMPLE_UNIT * gain;
		sample = (float)source->ring[slot * WB_AUDIO_CHANNELS + 1U];
		frames[i * WB_AUDIO_CHANNELS + 1U] = sample / SAMPLE_UNIT * gain;
		slot++;
		if (slot == WB_AUDIO_RING_FRAMES)
			slot = 0;
	}

	/* The last of them is heard after the reader's lead and their own length. */
	if (count > 0) {
		source->mixed += count;
		source->taken_end = source->mixed;
		source->taken_end_ns = now + lead_ns + (uint64_t)count * 1000000000ULL / WB_AUDIO_RATE;
	}

	wb_mutex_unlock(&source->lock);

	/* Succeeded: the frames taken. */
	return count;
}

/*
 * Sets a source's gain.
 */
void
wb_audio_source_set_gain(
	struct wb_audio_source *source,
	float gain)
{
	uint32_t bits;

	/* A NaN is taken as 0; a value outside 0 to 1 is clamped. */
	if (gain != gain)
		gain = 0.0f;
	if (gain < 0.0f)
		gain = 0.0f;
	if (gain > 1.0f)
		gain = 1.0f;

	/* The mixer reads it with the next sum. */
	memcpy(&bits, &gain, sizeof(bits));
	portable_atomic_store(&source->gain_bits, bits, PORTABLE_RELAXED);
}

/*
 * Tells whether a source is audible.
 */
int
wb_audio_source_audible(
	struct wb_audio_source *source)
{
	int audible;

	wb_mutex_lock(&source->lock);

	audible = source_audible(source);

	wb_mutex_unlock(&source->lock);

	/* Succeeded: whether the source makes a sound. */
	return audible;
}

/* Reckons the frames of WB_AUDIO_RATE between two monotonic times (0 when the second is not later). */
static uint64_t
audio_frames_between(
	uint64_t from_ns,
	uint64_t to_ns)
{
	uint64_t frames;

	/* No time passed. */
	if (to_ns <= from_ns)
		return 0;

	/* 48 frames in a millisecond. */
	frames = (to_ns - from_ns) * (WB_AUDIO_RATE / 1000U) / 1000000U;

	/* Succeeded: the frames. */
	return frames;
}

/* Tells whether an output table has every call (1) or lacks one (0). */
static int
audio_table_valid(
	const struct browser_audio *table)
{
	/* Every call is needed. */
	if (table->open == NULL || table->close == NULL)
		return 0;
	if (table->start == NULL || table->stop == NULL)
		return 0;
	if (table->write == NULL)
		return 0;
	if (table->heard == NULL || table->consumed == NULL)
		return 0;

	/* Every call is there. */
	return 1;
}

/* Reads the mixer's clock: the monotonic clock of a threaded mixer, else the time it was pumped at. */
static uint64_t
mixer_clock(
	struct wb_audio_mixer *mixer)
{
	uint64_t now;

	/* The mixer's thread runs on the real clock. */
	if ((mixer->flags & WB_AUDIO_THREADED) != 0) {
		now = wb_os_monotonic_ns();
		return now;
	}

	/* The owner's clock. */
	now = portable_atomic_load(&mixer->last_now_ns, PORTABLE_ACQUIRE);
	return now;
}

/* Gives the time a pump goes on at after a call into the output: fresh for a threaded mixer, else the same. */
static uint64_t
mixer_now(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns)
{
	uint64_t now;

	/* A call that waited took real time. */
	if ((mixer->flags & WB_AUDIO_THREADED) != 0) {
		now = wb_os_monotonic_ns();
		return now;
	}

	/* The owner's clock does not move within a pump. */
	return now_ns;
}

/* Reads a source's gain. */
static float
gain_value(
	const struct wb_audio_source *source)
{
	uint32_t bits;
	float gain;

	/* The float is kept as its bits so that it can be read atomically. */
	bits = portable_atomic_load(&source->gain_bits, PORTABLE_RELAXED);
	memcpy(&gain, &bits, sizeof(gain));

	/* Succeeded: the gain. */
	return gain;
}

/*
 * Reckons where the output is now in G for a source's heard position: the
 * last tick's heard position run on at the monotonic clock's pace (a mixer
 * without a thread: as of its last pump).
 */
static uint64_t
source_position(
	struct wb_audio_mixer *mixer)
{
	uint64_t heard_g;
	int64_t time_ns;
	uint64_t now;
	uint64_t position;

	/* The last tick's values. */
	heard_g = portable_atomic_load(&mixer->tick_heard_g, PORTABLE_ACQUIRE);
	if ((mixer->flags & WB_AUDIO_THREADED) == 0)
		return heard_g;
	time_ns = portable_atomic_load(&mixer->tick_time_ns, PORTABLE_ACQUIRE);

	/* Run on from the time the position was reckoned at. */
	now = wb_os_monotonic_ns();
	position = heard_g;
	if (time_ns > 0)
		position = heard_g + audio_frames_between((uint64_t)time_ns, now);

	/* Succeeded: the output's position now. */
	return position;
}

/*
 * Reckons a source's heard position with the output at position (G); the
 * source's lock is held.  The value never goes back and never passes what
 * was written.
 */
static uint64_t
source_value(
	struct wb_audio_source *source,
	uint64_t position)
{
	struct wb_audio_mixer *mixer;
	const struct wb_audio_anchor *anchor;
	uint64_t value;
	uint64_t written;
	uint64_t offset;
	unsigned index;
	unsigned i;
	int playing;
	int found;

	mixer = source->mixer;
	written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);

	if (!playing) {
		/* A hold stands still. */
		value = source->held_at;
	} else if (source->diverted) {
		/* A diverted source is heard as its reader took it. */
		value = source_taken_value(source);
	} else if (source->call_on) {
		/* While the output's call waits, heard runs on at the clock's pace, up to what was written. */
		value = source->call_h0 + audio_frames_between(source->call_t0_ns, mixer_clock(mixer));
		if (value > written)
			value = written;
		if (value > source->heard_last) {
			/* Its writer may reuse the ring below what was so heard, so that it can write on. */
			portable_atomic_store(&source->floor, value, PORTABLE_RELEASE);
		}
	} else {
		/* The latest anchor at or before the output's position. */
		value = source->heard_last;
		found = 0;
		for (i = source->anchor_count;
		     i > 0 && !found;
		     i--) {
			index = (source->anchor_first + i - 1) % WB_AUDIO_ANCHORS;
			anchor = &source->anchors[index];
			if (anchor->out <= position) {
				offset = position - anchor->out;
				if (offset > anchor->count)
					offset = anchor->count;
				value = anchor->from + offset;
				found = 1;
			}
		}
	}

	/* Never past what was written, never back. */
	if (value > written)
		value = written;
	if (value < source->heard_last)
		value = source->heard_last;
	source->heard_last = value;

	/* Succeeded: the frames heard. */
	return value;
}

/*
 * Reckons a diverted source's heard position from the last take: the frame
 * it reached, less the frames still to be heard.  The source's lock is held.
 */
static uint64_t
source_taken_value(
	struct wb_audio_source *source)
{
	uint64_t now;
	uint64_t left;
	uint64_t value;

	/* The frames between now and the time the last taken one is heard. */
	now = mixer_clock(source->mixer);
	left = audio_frames_between(now, source->taken_end_ns);
	value = 0;
	if (source->taken_end > left)
		value = source->taken_end - left;
	if (value > source->mixed)
		value = source->mixed;

	/* Succeeded: the frames heard. */
	return value;
}

/*
 * Moves a diverted, playing source on by the clock when nobody took from it
 * for WB_AUDIO_UNPULLED_MS: the frames that time passed are heard and thrown
 * away, up to what was written (a shortage is not caught up later).  The
 * source's lock is held.
 */
static void
source_pace(
	struct wb_audio_source *source)
{
	uint64_t now;
	uint64_t reached;
	uint64_t written;
	int playing;

	/* Only a diverted source. */
	if (!source->diverted)
		return;

	/* A held source, or one whose reader took lately, waits. */
	now = mixer_clock(source->mixer);
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
	if (!playing || now < source->pulled_ns + WB_AUDIO_UNPULLED_MS * NS_PER_MS) {
		source->tick_ns = now;
		return;
	}

	/* The clock takes over from the last tick. */
	if (!source->paced) {
		source->paced = 1;
		source->paced_from = source->mixed;
		source->paced_ns = source->tick_ns;
	}

	/* As far as the clock got, up to what was written. */
	reached = source->paced_from + audio_frames_between(source->paced_ns, now);
	written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
	if (reached >= written) {
		reached = written;
		source->paced_from = written;
		source->paced_ns = now;
	}
	if (reached > source->mixed)
		source->mixed = reached;

	/* What was thrown away is heard now. */
	source->taken_end = source->mixed;
	source->taken_end_ns = now;
	source->tick_ns = now;
}

/* Cuts a source's anchors at a source frame: what lies beyond it is forgotten; the source's lock is held. */
static void
source_cut(
	struct wb_audio_source *source,
	uint64_t value)
{
	struct wb_audio_anchor *tail;
	unsigned index;
	int done;

	/* The anchors from the newest on: those wholly beyond go, the one it falls in is shortened. */
	done = 0;
	while (source->anchor_count > 0 && !done) {
		index = (source->anchor_first + source->anchor_count - 1) % WB_AUDIO_ANCHORS;
		tail = &source->anchors[index];
		if (tail->from >= value) {
			source->anchor_count--;
		} else {
			if (tail->from + tail->count > value)
				tail->count = value - tail->from;
			done = 1;
		}
	}
}

/* Records that count frames of a source from source frame from were mixed at out; the source's lock is held. */
static void
source_add_anchor(
	struct wb_audio_source *source,
	uint64_t out,
	uint64_t from,
	uint64_t count)
{
	struct wb_audio_anchor *tail;
	struct wb_audio_anchor *second;
	unsigned index;

	/* A run that goes on from the last anchor's end extends it. */
	if (source->anchor_count > 0) {
		index = (source->anchor_first + source->anchor_count - 1) % WB_AUDIO_ANCHORS;
		tail = &source->anchors[index];
		if (tail->out + tail->count == out && tail->from + tail->count == from) {
			tail->count += count;
			return;
		}
	}

	/* When all are kept, joins the two oldest into one. */
	if (source->anchor_count == WB_AUDIO_ANCHORS) {
		index = (source->anchor_first + 1) % WB_AUDIO_ANCHORS;
		second = &source->anchors[index];
		second->count = (second->from + second->count) - source->anchors[source->anchor_first].from;
		second->out = source->anchors[source->anchor_first].out;
		second->from = source->anchors[source->anchor_first].from;
		source->anchor_first = index;
		source->anchor_count--;
	}

	/* A new anchor. */
	index = (source->anchor_first + source->anchor_count) % WB_AUDIO_ANCHORS;
	source->anchors[index].out = out;
	source->anchors[index].from = from;
	source->anchors[index].count = count;
	source->anchor_count++;
}

/* Forgets the anchors the output heard all of, but the last (the heard position is reckoned from it); the source's lock is held. */
static void
source_trim(
	struct wb_audio_source *source,
	uint64_t heard_g)
{
	const struct wb_audio_anchor *first;

	/* Drops from the oldest on. */
	while (source->anchor_count > 1) {
		first = &source->anchors[source->anchor_first];
		if (first->out + first->count > heard_g)
			break;
		source->anchor_first = (source->anchor_first + 1) % WB_AUDIO_ANCHORS;
		source->anchor_count--;
	}
}

/* Notes where a source's heard position stands as a call into the output begins to wait. */
static void
source_capture_call(
	struct wb_audio_source *source,
	uint64_t now_ns)
{
	uint64_t position;
	uint64_t value;
	int holds;

	position = source_position(source->mixer);

	wb_mutex_lock(&source->lock);

	/* A diverted source's reader does not wait for the output. */
	if (source->diverted) {
		wb_mutex_unlock(&source->lock);
		return;
	}

	value = source_value(source, position);
	source->call_h0 = value;
	source->call_t0_ns = now_ns;
	source->call_on = 1;

	/* A sound that has yet to begin waits for the output, for a while, so that its first frames are heard. */
	holds = source_call_holds(source, value);
	if (holds)
		source->call_t0_ns = now_ns + WB_AUDIO_HOLD_MS * NS_PER_MS;

	wb_mutex_unlock(&source->lock);
}

/*
 * Tells whether a source with the heard position value stands still as a
 * call into the output begins to wait: its sound has yet to begin, as at
 * its start or after a hold or a flush.  The source's lock is held.
 */
static int
source_call_holds(
	struct wb_audio_source *source,
	uint64_t value)
{
	float gain;
	int playing;

	/* Frames mixed and not yet heard are on their way: the source's clock is running, and it goes on. */
	if (source->mixed > value)
		return 0;

	/* A held source may begin to play while the call waits. */
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
	if (!playing)
		return 1;

	/* A muted one loses no sound, so its clock need not wait. */
	gain = gain_value(source);
	if (!(gain > 0.0f))
		return 0;

	/* Its next frame is the first to be heard. */
	return 1;
}

/* Has a source's heard position run on from now while a call waits, or later if it still stands still; the source's lock is held. */
static void
source_restart_call(
	struct wb_audio_source *source)
{
	uint64_t now;

	/* The later of the two times. */
	now = mixer_clock(source->mixer);
	if (source->call_t0_ns < now)
		source->call_t0_ns = now;
}

/*
 * Passes over the frames a source heard while a call into the output waited:
 * its heard position is where it ran on to, and the mixer reads on from
 * there.  The anchors of the frames mixed before the call stay: they still
 * say where those went in the output.
 */
static void
source_finish_call(
	struct wb_audio_source *source,
	uint64_t now_ns)
{
	uint64_t written;
	uint64_t reached;
	int playing;

	wb_mutex_lock(&source->lock);

	written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
	if (playing && !source->diverted) {
		reached = source->call_h0 + audio_frames_between(source->call_t0_ns, now_ns);
		if (reached > written)
			reached = written;
		if (reached > source->heard_last)
			source->heard_last = reached;
		if (source->mixed < source->heard_last)
			source->mixed = source->heard_last;
	}
	source->call_on = 0;

	wb_mutex_unlock(&source->lock);
}

/* Tells whether a source is audible; the source's lock is held. */
static int
source_audible(
	struct wb_audio_source *source)
{
	uint64_t written;
	float gain;
	int playing;

	/* A held source is silent. */
	playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
	if (!playing)
		return 0;

	/* A diverted one is not the mixer's to play. */
	if (source->diverted)
		return 0;

	/* So is a muted one. */
	gain = gain_value(source);
	if (!(gain > 0.0f))
		return 0;

	/* It sounds while it has frames to read, or read some in the last tick. */
	written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
	if (written > source->mixed)
		return 1;
	if (source->read_last_tick)
		return 1;

	/* Nothing to read. */
	return 0;
}

/* Reads the output's positions in G (calling the output's heard and consumed, which do not wait) or the virtual output's. */
static void
mixer_read_position(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns,
	struct audio_position *position)
{
	uint64_t heard;
	uint64_t consumed;
	uint64_t virtual_g;
	int64_t time_ns;

	if (mixer->stream_state == STREAM_RUNNING || mixer->stream_state == STREAM_STOPPING) {
		/* The device's positions, never past what was written and never apart. */
		time_ns = 0;
		heard = mixer->output.heard(mixer->output.context, mixer->stream, &time_ns);
		consumed = mixer->output.consumed(mixer->output.context, mixer->stream);
		if (heard > mixer->device_written)
			heard = mixer->device_written;
		if (consumed > mixer->device_written)
			consumed = mixer->device_written;
		if (consumed < heard)
			consumed = heard;
		if (time_ns <= 0)
			time_ns = (int64_t)now_ns;
		position->heard_g = (uint64_t)(mixer->base + (int64_t)heard);
		position->consumed_g = (uint64_t)(mixer->base + (int64_t)consumed);
		position->time_ns = time_ns;
		return;
	}

	/* The virtual output hears at the clock's pace, never past what was mixed. */
	virtual_g = mixer->virtual_g0 + audio_frames_between(mixer->virtual_t0_ns, now_ns);
	if (virtual_g > mixer->mixed_g) {
		virtual_g = mixer->mixed_g;
		mixer->virtual_g0 = virtual_g;
		mixer->virtual_t0_ns = now_ns;
	}
	position->heard_g = virtual_g;
	position->consumed_g = virtual_g;
	position->time_ns = (int64_t)now_ns;
}

/* Tells whether any source of the mixer is audible. */
static int
mixer_any_audible(
	struct wb_audio_mixer *mixer)
{
	struct wb_audio_source *source;
	int audible;
	int one;

	audible = 0;

	wb_mutex_lock(&mixer->lock);

	/* Asks each source. */
	for (source = mixer->sources;
	     source != NULL;
	     source = source->next) {
		wb_mutex_lock(&source->lock);
		one = source_audible(source);
		wb_mutex_unlock(&source->lock);
		if (one)
			audible = 1;
	}

	wb_mutex_unlock(&mixer->lock);

	/* Succeeded: whether a sound is wanted. */
	return audible;
}

/*
 * Decides which call the output's stream needs now, if any, and makes the
 * changes of state that need no call.
 */
static int
mixer_decide(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns,
	int audible,
	int became_audible,
	const struct audio_position *position)
{
	uint64_t quiet_ns;
	uint64_t written_g;

	/* Without an output the virtual one plays alone. */
	if (!mixer->has_output)
		return ACTION_NONE;

	if (audible) {
		/* A sound is wanted: the stream is opened and started. */
		mixer->inaudible = 0;
		if (mixer->stream_state == STREAM_CLOSED) {
			if (!mixer->open_failed)
				return ACTION_OPEN;
			if (became_audible && now_ns >= mixer->open_failed_ns + WB_AUDIO_RETRY_MS * NS_PER_MS)
				return ACTION_OPEN;
			return ACTION_NONE;
		}
		if (mixer->stream_state == STREAM_STOPPED)
			return ACTION_START;
		if (mixer->stream_state == STREAM_STOPPING)
			mixer->stream_state = STREAM_RUNNING;
		return ACTION_NONE;
	}

	/* Silence: the wait for it starts. */
	if (!mixer->inaudible) {
		mixer->inaudible = 1;
		mixer->inaudible_since_ns = now_ns;
	}
	quiet_ns = now_ns - mixer->inaudible_since_ns;

	if (mixer->stream_state == STREAM_RUNNING) {
		/* A second of silence: no more is written, so that the device runs dry. */
		if (quiet_ns >= WB_AUDIO_STOP_MS * NS_PER_MS)
			mixer->stream_state = STREAM_STOPPING;
	}
	if (mixer->stream_state == STREAM_STOPPING) {
		/* Stops once all that was written was consumed. */
		written_g = (uint64_t)(mixer->base + (int64_t)mixer->device_written);
		if (position->consumed_g >= written_g && mixer->pending_count == 0)
			return ACTION_STOP;
		return ACTION_NONE;
	}
	if (mixer->stream_state == STREAM_STOPPED) {
		/* Ten seconds of silence: the stream goes. */
		if (quiet_ns >= WB_AUDIO_CLOSE_MS * NS_PER_MS)
			return ACTION_CLOSE;
	}
	return ACTION_NONE;
}

/*
 * Makes a call into the output's stream that may wait, with the sources'
 * heard positions running on meanwhile, and takes the result into the
 * state.  Returns the open's errno when the call was an open that failed,
 * else 0.
 */
static int
mixer_call(
	struct wb_audio_mixer *mixer,
	int action,
	const struct audio_position *position)
{
	struct wb_audio_source *source;
	void *stream;
	uint64_t began_ns;
	uint64_t ended_ns;
	uint64_t elapsed;
	uint64_t heard_after;
	uint64_t value;
	int error;

	/* Notes where each source stands, then says that a call is waiting. */
	began_ns = mixer_clock(mixer);

	wb_mutex_lock(&mixer->lock);

	for (source = mixer->sources;
	     source != NULL;
	     source = source->next)
		source_capture_call(source, began_ns);

	wb_mutex_unlock(&mixer->lock);

	/* The call itself, with no lock held. */
	error = 0;
	if (action == ACTION_OPEN) {
		stream = NULL;
		error = mixer->output.open(mixer->output.context, WB_AUDIO_RATE, WB_AUDIO_CHANNELS, &stream);
		if (error == 0)
			mixer->stream = stream;
	} else if (action == ACTION_START) {
		(void)mixer->output.start(mixer->output.context, mixer->stream);
	} else if (action == ACTION_STOP) {
		(void)mixer->output.stop(mixer->output.context, mixer->stream);
	} else if (action == ACTION_CLOSE) {
		mixer->output.close(mixer->output.context, mixer->stream);
	}

	/* How long it waited, in frames, and where the output would have got to meanwhile. */
	ended_ns = mixer_clock(mixer);
	elapsed = audio_frames_between(began_ns, ended_ns);
	heard_after = position->heard_g + elapsed;

	/* Passes over the frames heard meanwhile, and ends the wait. */
	wb_mutex_lock(&mixer->lock);

	for (source = mixer->sources;
	     source != NULL;
	     source = source->next)
		source_finish_call(source, ended_ns);
	if (heard_after > mixer->mixed_g)
		mixer->mixed_g = heard_after;

	wb_mutex_unlock(&mixer->lock);

	/* Takes the result into the stream's state. */
	if (action == ACTION_OPEN) {
		if (error == 0) {
			mixer->stream_state = STREAM_STOPPED;
			mixer->device_written = 0;
			mixer->open_failed = 0;
		} else {
			mixer->open_failed = 1;
			mixer->open_failed_ns = ended_ns;
		}
	} else if (action == ACTION_START) {
		/*
		 * What the virtual output mixed ahead and dropped is mixed again for the
		 * device: each source's mixing position goes back to what it heard.
		 */
		wb_mutex_lock(&mixer->lock);

		for (source = mixer->sources;
		     source != NULL;
		     source = source->next) {
			wb_mutex_lock(&source->lock);
			if (!source->diverted) {
				value = source_value(source, heard_after);
				if (source->mixed > value)
					source->mixed = value;
				source_cut(source, value);
			}
			wb_mutex_unlock(&source->lock);
		}

		wb_mutex_unlock(&mixer->lock);

		mixer->mixed_g = heard_after;
		mixer->pending_count = 0;
		mixer->base = (int64_t)mixer->mixed_g - (int64_t)mixer->device_written;
		mixer->stream_state = STREAM_RUNNING;
	} else if (action == ACTION_STOP) {
		mixer->stream_state = STREAM_STOPPED;
		mixer->pending_count = 0;
	} else if (action == ACTION_CLOSE) {
		mixer->stream_state = STREAM_CLOSED;
		mixer->stream = NULL;
		mixer->device_written = 0;
	}

	/* A stream that is not running is replaced by the virtual output, from where the output had got to. */
	if (mixer->stream_state != STREAM_RUNNING) {
		mixer->virtual_g0 = heard_after;
		mixer->virtual_t0_ns = ended_ns;
	}

	/* The open's failure, if it was one. */
	if (action == ACTION_OPEN && error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Sums the playing sources into the frames the output lacks, as 16-bit samples in the pending buffer. */
static void
mixer_sum(
	struct wb_audio_mixer *mixer,
	const struct audio_position *position)
{
	struct wb_audio_source *source;
	uint64_t ahead;
	uint64_t available;
	uint64_t written;
	size_t count;
	size_t take;
	size_t slot;
	size_t i;
	float gain;
	float sample;
	int playing;

	/* Nothing is added while the last sum waits to be written, or while the stream runs dry. */
	if (mixer->pending_count != 0)
		return;
	if (mixer->stream_state == STREAM_STOPPING)
		return;

	/* The frames the output lacks of its lead. */
	ahead = 0;
	if (mixer->mixed_g > position->consumed_g)
		ahead = mixer->mixed_g - position->consumed_g;
	if (ahead >= WB_AUDIO_LEAD_FRAMES)
		return;
	count = (size_t)(WB_AUDIO_LEAD_FRAMES - ahead);

	/* Sums every playing source, in float. */
	memset(mixer->work, 0, count * WB_AUDIO_CHANNELS * sizeof(float));

	wb_mutex_lock(&mixer->lock);

	for (source = mixer->sources;
	     source != NULL;
	     source = source->next) {
		wb_mutex_lock(&source->lock);

		source->read_last_tick = 0;
		playing = portable_atomic_load(&source->playing, PORTABLE_ACQUIRE);
		written = portable_atomic_load(&source->written, PORTABLE_ACQUIRE);
		available = 0;
		if (playing && !source->diverted && written > source->mixed)
			available = written - source->mixed;
		take = count;
		if ((uint64_t)take > available)
			take = (size_t)available;

		if (take > 0) {
			gain = gain_value(source);
			slot = (size_t)(source->mixed % WB_AUDIO_RING_FRAMES);
			for (i = 0;
			     i < take;
			     i++) {
				sample = (float)source->ring[slot * WB_AUDIO_CHANNELS];
				mixer->work[i * WB_AUDIO_CHANNELS] += sample * gain;
				sample = (float)source->ring[slot * WB_AUDIO_CHANNELS + 1U];
				mixer->work[i * WB_AUDIO_CHANNELS + 1U] += sample * gain;
				slot++;
				if (slot == WB_AUDIO_RING_FRAMES)
					slot = 0;
			}
			source_add_anchor(source, mixer->mixed_g, source->mixed, take);
			source->mixed += take;
			source->read_last_tick = 1;
		}

		wb_mutex_unlock(&source->lock);
	}

	wb_mutex_unlock(&mixer->lock);

	/* Clips the sum once, to the samples' range. */
	for (i = 0;
	     i < count * WB_AUDIO_CHANNELS;
	     i++) {
		sample = mixer->work[i];
		if (sample > SAMPLE_MAX)
			sample = SAMPLE_MAX;
		if (sample < SAMPLE_MIN)
			sample = SAMPLE_MIN;
		if (sample >= 0.0f)
			mixer->pending[i] = (int16_t)(sample + 0.5f);
		else
			mixer->pending[i] = (int16_t)(sample - 0.5f);
	}
	mixer->pending_count = count;
	mixer->mixed_g += count;
}

/* Writes the pending frames to the device when the stream runs; drops them when the virtual output plays. */
static void
mixer_write(
	struct wb_audio_mixer *mixer)
{
	size_t accepted;
	size_t left;

	/* The virtual output hears what was summed without a device. */
	if (mixer->stream_state != STREAM_RUNNING && mixer->stream_state != STREAM_STOPPING) {
		mixer->pending_count = 0;
		return;
	}
	if (mixer->pending_count == 0)
		return;

	/* What the device takes goes; the rest waits for the next tick. */
	accepted = mixer->output.write(mixer->output.context, mixer->stream, mixer->pending, mixer->pending_count);
	if (accepted > mixer->pending_count)
		accepted = mixer->pending_count;
	mixer->device_written += accepted;
	left = mixer->pending_count - accepted;
	if (accepted > 0 && left > 0)
		memmove(mixer->pending, mixer->pending + accepted * WB_AUDIO_CHANNELS, left * WB_AUDIO_CHANNELS * sizeof(int16_t));
	mixer->pending_count = left;
}

/* Tells the sources what was heard: forgets the anchors heard, publishes the position, and sets each ring's floor. */
static void
mixer_publish(
	struct wb_audio_mixer *mixer,
	const struct audio_position *position)
{
	struct wb_audio_source *source;
	uint64_t value;

	/* The position the sources reckon from between ticks. */
	portable_atomic_store(&mixer->tick_time_ns, position->time_ns, PORTABLE_RELEASE);
	portable_atomic_store(&mixer->tick_heard_g, position->heard_g, PORTABLE_RELEASE);

	wb_mutex_lock(&mixer->lock);

	/* Each source: its heard position at the output's, below which its writer may reuse the ring. */
	for (source = mixer->sources;
	     source != NULL;
	     source = source->next) {
		wb_mutex_lock(&source->lock);

		source_pace(source);
		value = source_value(source, position->heard_g);
		source_trim(source, position->heard_g);
		portable_atomic_store(&source->floor, value, PORTABLE_RELEASE);

		wb_mutex_unlock(&source->lock);
	}

	wb_mutex_unlock(&mixer->lock);
}

/*
 * Writes the diagnostic line of BROWSER_AUDIO_TRACE to the standard error, at most once a second: which output plays
 * (the device, the virtual one, or none after a failed open), the stream's state, and the positions in frames.
 */
static void
mixer_trace(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns,
	const struct audio_position *position)
{
	const char *output_name;
	const char *state_name;

	/* One line a second; the first pump writes one too. */
	if (mixer->trace_last_ns != 0 && now_ns - mixer->trace_last_ns < 1000000000ULL)
		return;
	mixer->trace_last_ns = now_ns;

	/* Which output the positions come from. */
	if (mixer->stream_state == STREAM_RUNNING || mixer->stream_state == STREAM_STOPPING)
		output_name = "device";
	else if (mixer->stream_state == STREAM_CLOSED && mixer->open_failed)
		output_name = "failed";
	else
		output_name = "virtual";

	/* The name of the stream's state. */
	if (mixer->stream_state == STREAM_STOPPED)
		state_name = "stopped";
	else if (mixer->stream_state == STREAM_RUNNING)
		state_name = "running";
	else if (mixer->stream_state == STREAM_STOPPING)
		state_name = "stopping";
	else
		state_name = "closed";

	/* One call, so that the line stays whole beside the lines of other threads. */
	fprintf(stderr, "WB AUDIO t_ms=%llu out=%s state=%s mixed=%llu consumed=%llu heard=%llu written=%llu\n",
	    (unsigned long long)(now_ns / 1000000ULL), output_name, state_name,
	    (unsigned long long)mixer->mixed_g, (unsigned long long)position->consumed_g,
	    (unsigned long long)position->heard_g, (unsigned long long)mixer->device_written);
}

/* Stops and closes the output's stream on the calling thread, if it is open. */
static void
mixer_close_stream(
	struct wb_audio_mixer *mixer)
{
	/* A stream that plays is stopped. */
	if (mixer->stream_state == STREAM_RUNNING || mixer->stream_state == STREAM_STOPPING)
		(void)mixer->output.stop(mixer->output.context, mixer->stream);

	/* An open stream is closed. */
	if (mixer->stream_state != STREAM_CLOSED && mixer->stream != NULL)
		mixer->output.close(mixer->output.context, mixer->stream);
	mixer->stream = NULL;
	mixer->stream_state = STREAM_CLOSED;
}

/* The mixer's thread: pumps every tick until told to quit; it sleeps while there is no source and no stream. */
static void
mixer_run(
	void *argument)
{
	struct wb_audio_mixer *mixer;
	uint64_t now;

	mixer = (struct wb_audio_mixer *)argument;

	wb_mutex_lock(&mixer->lock);

	/* Ticks until the mixer is destroyed. */
	while (!mixer->quit) {
		if (mixer->sources == NULL && mixer->stream_state == STREAM_CLOSED) {
			wb_cond_wait(&mixer->wake, &mixer->lock);
			continue;
		}

		wb_mutex_unlock(&mixer->lock);

		now = wb_os_monotonic_ns();
		(void)wb_audio_mixer_pump(mixer, now);

		wb_mutex_lock(&mixer->lock);

		if (mixer->quit)
			break;
		(void)wb_cond_wait_for(&mixer->wake, &mixer->lock, WB_AUDIO_TICK_MS);
	}

	wb_mutex_unlock(&mixer->lock);

	/* Closes the stream, on this thread, which made every call into the output. */
	mixer_close_stream(mixer);
}

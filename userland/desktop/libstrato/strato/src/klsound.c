/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Sound for Keiland
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Sound on libkeiland.  Each of the sound tracks plays through its own
 * stream; the desktop's sound service mixes them.
 *
 * One thread makes every call to the sound service, because its controls
 * wait for the desktop's answer (up to two seconds).  The program's thread
 * only changes a track's wave, volume and flags under the track's lock, so
 * that it never waits longer than one period's decoding.
 *
 * A wave ends when it gives no more samples; the track is finished once the
 * stream has consumed every frame written.  A stream that is lost goes on as
 * a silent sink, so the wave playing still ends, and the next play opens the
 * stream anew.  A stream that takes no frames for a second (its output is
 * gone and the service holds it) is decoded past by the clock instead, so
 * that a wave still ends in its time and a looping one keeps its place; when
 * the stream takes frames again, the writing goes on.
 */

#include <strato/strato.h>

#include "klsound.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

/* What the streams are opened with: 16-bit little-endian stereo. */
#define KLSOUND_RATE		44100U
#define KLSOUND_CHANNELS	2U
#define KLSOUND_BUFFER_FRAMES	8820U

/* The frames decoded and written at once (20 ms). */
#define KLSOUND_PERIOD_FRAMES	882U

/* The most periods one turn of the thread writes into one stream. */
#define KLSOUND_FILLS		4

/* The longest the thread sleeps while a track is playing (20 ms). */
#define KLSOUND_TICK_NS		20000000L

/* A period's time, in microseconds. */
#define KLSOUND_PERIOD_US	((uint64_t)KLSOUND_PERIOD_FRAMES * 1000000U / KLSOUND_RATE)

/* A started stream that holds frames and takes none for this long has stalled. */
#define KLSOUND_STALL_US	1000000U

/* The most the decoding of a stalled stream's wave lags behind the clock. */
#define KLSOUND_LAG_US		1000000U

/* How long after a failed open another one may be tried, in microseconds. */
#define KLSOUND_REOPEN_US	5000000U

/* The controls in a row that may answer EAGAIN before the stream is taken as broken. */
#define KLSOUND_RETRIES		3U

/* What the thread does for a track. */
enum klsound_phase {
	KLSOUND_IDLE,		/* nothing to play */
	KLSOUND_RESET,		/* the wave before is still to be stopped and flushed */
	KLSOUND_OPEN,		/* a new wave waits for its stream */
	KLSOUND_PLAY		/* the wave is decoded, written and watched to its end */
};

/* One sound track. */
struct klsound_track {
	/* Guards the fields up to finished; held at most for one period's decoding. */
	pthread_mutex_t lock;
	struct hal_wave *wave;		/* NULL: nothing is played */
	unsigned generation;		/* counted up by every play and stop */
	float volume;
	bool finished;

	/* The sound thread's own. */
	struct kl_audio_stream *stream;
	unsigned seen;			/* the generation the thread works on */
	enum klsound_phase phase;
	uint64_t final;			/* the position the wave ends at, when ending */
	uint64_t consumed_seen;		/* consumed, as of moved_us */
	uint64_t moved_us;		/* when consumed last advanced, or nothing was left to take */
	uint64_t held_us;		/* stalled: the time the frames left in the stream last */
	uint64_t skip_us;		/* stalled: the time the wave is decoded up to */
	uint64_t reopen_at;		/* no open before this time (kl_clock_us) */
	unsigned retries;		/* controls that answered EAGAIN in a row */
	bool wanted;			/* the generation has a wave to play */
	bool started;
	bool ending;			/* the wave gave its last samples */
	bool broken;			/* to be closed before the next wave */
	bool stalled;			/* the stream takes no frames */
};

static struct klsound_track klsound_tracks[HAL_SOUND_TRACKS];

/* The sound thread and what wakes it. */
static pthread_t klsound_thread;
static pthread_mutex_t klsound_wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t klsound_wake;
static bool klsound_pending;		/* guarded by klsound_wake_lock */
static bool klsound_quit;		/* guarded by klsound_wake_lock */

/* Whether the sound thread runs; only the program's thread touches it. */
static bool klsound_running;

static void klsound_change(int stream, struct hal_wave *wave, bool finished);
static void klsound_signal(bool quit);
static void *klsound_run(void *argument);
static void klsound_sleep(bool playing);
static bool klsound_quitting(void);
static bool klsound_step(struct klsound_track *track);
static void klsound_take(struct klsound_track *track);
static void klsound_reset(struct klsound_track *track);
static void klsound_open(struct klsound_track *track);
static void klsound_play(struct klsound_track *track);
static void klsound_measure(struct klsound_track *track, uint64_t now);
static void klsound_fill(struct klsound_track *track);
static void klsound_skip(struct klsound_track *track, uint64_t now);
static void klsound_finish(struct klsound_track *track);
static void klsound_start(struct klsound_track *track);
static void klsound_stop_stream(struct klsound_track *track);
static void klsound_drop(struct klsound_track *track);
static void klsound_watch(struct klsound_track *track);
static void klsound_close(struct klsound_track *track);
static void klsound_scale(uint32_t *frames, int count, float volume);

/*
 * Starts the sound thread.  Returns false when there is no thread; every
 * play then ends at once.
 */
bool
init_sound(void)
{
	pthread_condattr_t attributes;
	int track;
	int error;

	/* The tracks, silent and at full volume. */
	memset(klsound_tracks, 0, sizeof(klsound_tracks));
	for (track = 0; track < HAL_SOUND_TRACKS; track++) {
		pthread_mutex_init(&klsound_tracks[track].lock, NULL);
		klsound_tracks[track].volume = 1.0f;
		klsound_tracks[track].finished = true;
	}

	/* The thread's waits are timed by the clock that never steps. */
	pthread_condattr_init(&attributes);
	pthread_condattr_setclock(&attributes, CLOCK_MONOTONIC);
	error = pthread_cond_init(&klsound_wake, &attributes);
	pthread_condattr_destroy(&attributes);
	if (error != 0)
		return false;

	klsound_pending = false;
	klsound_quit = false;
	error = pthread_create(&klsound_thread, NULL, klsound_run, NULL);
	if (error != 0) {
		pthread_cond_destroy(&klsound_wake);
		return false;
	}

	klsound_running = true;

	/* Succeeded: waves can be played. */
	return true;
}

/*
 * Stops the sound thread and closes the streams.  The waves stay the
 * program's.
 */
void
cleanup_sound(void)
{
	int track;

	if (!klsound_running)
		return;

	klsound_signal(true);
	pthread_join(klsound_thread, NULL);
	klsound_running = false;

	/* The streams and the locks, now that only this thread is left. */
	for (track = 0; track < HAL_SOUND_TRACKS; track++) {
		klsound_close(&klsound_tracks[track]);
		pthread_mutex_destroy(&klsound_tracks[track].lock);
	}

	pthread_cond_destroy(&klsound_wake);
}

/*
 * Plays a wave on a track in place of what it plays.  The wave stays the
 * caller's: it is not destroyed here, and is not used after the track is
 * stopped or finished.
 */
bool
hal_play_sound(
	int stream,
	struct hal_wave *w)
{
	if (stream < 0 || stream >= HAL_SOUND_TRACKS)
		return false;

	/* Without sound, the wave has ended at once, so that the program goes on. */
	if (!klsound_running)
		return true;

	klsound_change(stream, w, w == NULL);

	/* Succeeded: the thread takes the wave up. */
	return true;
}

/*
 * Stops a track.  On return the track's wave is not used any more.
 */
bool
hal_stop_sound(
	int stream)
{
	if (stream < 0 || stream >= HAL_SOUND_TRACKS)
		return false;

	if (klsound_running)
		klsound_change(stream, NULL, true);

	/* Succeeded: the track is silent. */
	return true;
}

/*
 * Sets a track's volume, from 0 to 1.
 */
bool
hal_set_sound_volume(
	int stream,
	float vol)
{
	struct klsound_track *track;

	if (stream < 0 || stream >= HAL_SOUND_TRACKS)
		return false;

	/* Anything not above 0, including what is not a number, is silence. */
	if (!(vol > 0.0f))
		vol = 0.0f;
	if (vol > 1.0f)
		vol = 1.0f;

	if (!klsound_running)
		return true;

	track = &klsound_tracks[stream];
	pthread_mutex_lock(&track->lock);

	track->volume = vol;

	pthread_mutex_unlock(&track->lock);

	/* Succeeded: the next samples are scaled by it. */
	return true;
}

/*
 * Returns whether a track has played its wave to the end, or plays none.
 */
bool
hal_is_sound_finished(
	int stream)
{
	struct klsound_track *track;
	bool finished;

	/* A track that cannot play has nothing left to play. */
	if (stream < 0 || stream >= HAL_SOUND_TRACKS || !klsound_running)
		return true;

	track = &klsound_tracks[stream];
	pthread_mutex_lock(&track->lock);

	finished = track->finished;

	pthread_mutex_unlock(&track->lock);

	/* Whether the track is done. */
	return finished;
}

/* Gives a track a new wave (or none) and wakes the thread. */
static void
klsound_change(
	int stream,
	struct hal_wave *wave,
	bool finished)
{
	struct klsound_track *track;

	track = &klsound_tracks[stream];
	pthread_mutex_lock(&track->lock);

	track->wave = wave;
	track->generation++;
	track->finished = finished;

	pthread_mutex_unlock(&track->lock);

	klsound_signal(false);
}

/* Wakes the sound thread, to work or to end. */
static void
klsound_signal(
	bool quit)
{
	pthread_mutex_lock(&klsound_wake_lock);

	klsound_pending = true;
	if (quit)
		klsound_quit = true;
	pthread_cond_signal(&klsound_wake);

	pthread_mutex_unlock(&klsound_wake_lock);
}

/* The sound thread: gives every track its turn until it is told to end. */
static void *
klsound_run(
	void *argument)
{
	bool playing;
	bool busy;
	bool quit;
	int track;

	UNUSED_PARAMETER(argument);

	/* A turn for every track, then a sleep until the next is due. */
	for (;;) {
		/* A slow service does not keep the program waiting for the other tracks. */
		playing = false;
		for (track = 0; track < HAL_SOUND_TRACKS; track++) {
			quit = klsound_quitting();
			if (quit)
				break;
			busy = klsound_step(&klsound_tracks[track]);
			if (busy)
				playing = true;
		}

		quit = klsound_quitting();
		if (quit)
			break;

		klsound_sleep(playing);

		quit = klsound_quitting();
		if (quit)
			break;
	}

	/* The thread ends; the streams are closed by the one that joins it. */
	return NULL;
}

/* Sleeps until the thread is woken, at most a tick while a track is playing. */
static void
klsound_sleep(
	bool playing)
{
	struct timespec deadline;
	int error;

	clock_gettime(CLOCK_MONOTONIC, &deadline);
	deadline.tv_nsec += KLSOUND_TICK_NS;
	if (deadline.tv_nsec >= 1000000000L) {
		deadline.tv_nsec -= 1000000000L;
		deadline.tv_sec++;
	}

	pthread_mutex_lock(&klsound_wake_lock);

	/* Waits for a change, or for the tick to pass. */
	while (!klsound_pending) {
		if (!playing) {
			pthread_cond_wait(&klsound_wake, &klsound_wake_lock);
			continue;
		}
		error = pthread_cond_timedwait(&klsound_wake, &klsound_wake_lock, &deadline);
		if (error == ETIMEDOUT)
			break;
	}
	klsound_pending = false;

	pthread_mutex_unlock(&klsound_wake_lock);
}

/* Returns whether the thread is told to end. */
static bool
klsound_quitting(void)
{
	bool quit;

	pthread_mutex_lock(&klsound_wake_lock);

	quit = klsound_quit;

	pthread_mutex_unlock(&klsound_wake_lock);

	/* Set once and never cleared while the thread runs. */
	return quit;
}

/* Gives one track its turn; returns whether it needs another soon. */
static bool
klsound_step(
	struct klsound_track *track)
{
	bool quit;

	klsound_take(track);

	if (track->phase == KLSOUND_RESET)
		klsound_reset(track);

	/* Each control may wait for the desktop, so an end is looked for between them. */
	quit = klsound_quitting();
	if (track->phase == KLSOUND_OPEN && !quit)
		klsound_open(track);
	quit = klsound_quitting();
	if (track->phase == KLSOUND_PLAY && !quit)
		klsound_play(track);

	/* A track with nothing left to do sleeps until the next change. */
	return track->phase != KLSOUND_IDLE;
}

/* Takes up a play or a stop made since the last turn, and hears the stream. */
static void
klsound_take(
	struct klsound_track *track)
{
	unsigned generation;
	bool wanted;
	uint64_t written;
	uint64_t consumed;

	pthread_mutex_lock(&track->lock);

	generation = track->generation;
	wanted = track->wave != NULL;

	pthread_mutex_unlock(&track->lock);

	/* What the desktop told: a lost stream goes on as a silent sink. */
	if (track->stream != NULL)
		klsound_watch(track);

	if (generation == track->seen)
		return;

	track->seen = generation;
	track->wanted = wanted;
	track->ending = false;
	track->retries = 0;

	/* What the stream still holds of the wave before is dropped first. */
	track->phase = KLSOUND_OPEN;
	if (track->stream != NULL) {
		written = kl_audio_stream_written(track->stream);
		consumed = kl_audio_stream_consumed(track->stream);
		if (track->started || written != consumed)
			track->phase = KLSOUND_RESET;
	}
}

/* Stops and flushes the stream of the wave before; a broken one is closed instead. */
static void
klsound_reset(
	struct klsound_track *track)
{
	bool quit;
	int error;

	/* A stop that answers EAGAIN is tried again at the next turn. */
	if (!track->broken && track->started) {
		klsound_stop_stream(track);
		if (track->started && !track->broken)
			return;
		quit = klsound_quitting();
		if (quit)
			return;
	}

	if (!track->broken) {
		error = kl_audio_stream_flush(track->stream);
		if (error == EAGAIN && track->retries + 1 < KLSOUND_RETRIES) {
			track->retries++;
			return;
		}
		if (error != 0)
			track->broken = true;
		track->retries = 0;
	}

	if (track->broken)
		klsound_close(track);

	track->started = false;
	track->phase = KLSOUND_OPEN;
}

/* Makes sure a wave that waits has a stream to play through. */
static void
klsound_open(
	struct klsound_track *track)
{
	struct kl_audio_format format;
	uint64_t now;
	int error;

	/* A stop leaves the stream for the next wave. */
	if (!track->wanted) {
		track->phase = KLSOUND_IDLE;
		return;
	}

	if (track->stream != NULL && track->broken)
		klsound_close(track);

	if (track->stream == NULL) {
		/* A service that refused is not asked again for a while. */
		now = kl_clock_us();
		if (now < track->reopen_at) {
			klsound_drop(track);
			return;
		}

		memset(&format, 0, sizeof(format));
		format.format = KL_AUDIO_FORMAT_S16_LE;
		format.channels = KLSOUND_CHANNELS;
		format.rate = KLSOUND_RATE;
		format.buffer_frames = KLSOUND_BUFFER_FRAMES;
		format.period_frames = KLSOUND_PERIOD_FRAMES;
		error = kl_audio_stream_open(&format, &track->stream);
		if (error != 0) {
			hal_log_warn("Can't play sound (%s).", strerror(error));
			track->stream = NULL;
			track->reopen_at = kl_clock_us() + KLSOUND_REOPEN_US;
			klsound_drop(track);
			return;
		}
	}

	track->phase = KLSOUND_PLAY;
}

/* Decodes and writes the wave, starts the stream, and watches for the end. */
static void
klsound_play(
	struct klsound_track *track)
{
	uint64_t written;
	uint64_t consumed;
	uint64_t now;
	bool quit;

	now = kl_clock_us();
	klsound_measure(track, now);

	/* A stalled stream is not written; the wave is decoded past instead. */
	if (!track->ending) {
		if (track->stalled)
			klsound_skip(track, now);
		else
			klsound_fill(track);
	}

	/* The first frames are written before the stream is started. */
	written = kl_audio_stream_written(track->stream);
	consumed = kl_audio_stream_consumed(track->stream);
	quit = klsound_quitting();
	if (!track->started && written != consumed && !quit) {
		klsound_start(track);
		if (track->phase != KLSOUND_PLAY)
			return;
	}

	if (!track->ending)
		return;

	/*
	 * The end is heard once every frame written has been consumed, or, on a
	 * stalled stream, once the frames it held would have been heard.
	 */
	consumed = kl_audio_stream_consumed(track->stream);
	if (consumed < track->final) {
		if (!track->stalled || now - track->moved_us < track->held_us)
			return;
	}

	klsound_finish(track);
}

/* Notes when the stream last took frames; one that holds frames and takes none has stalled. */
static void
klsound_measure(
	struct klsound_track *track,
	uint64_t now)
{
	uint64_t written;
	uint64_t consumed;

	written = kl_audio_stream_written(track->stream);
	consumed = kl_audio_stream_consumed(track->stream);

	/* A stream not started, one with nothing left to take, and one that took frames are not stalled. */
	if (!track->started || written == consumed || consumed != track->consumed_seen) {
		track->consumed_seen = consumed;
		track->moved_us = now;
		track->stalled = false;
		return;
	}

	if (track->stalled || now - track->moved_us < KLSOUND_STALL_US)
		return;

	/* The wave is decoded by the clock from where the frames held would have ended. */
	track->held_us = (written - consumed) * 1000000U / KLSOUND_RATE;
	track->skip_us = track->moved_us + track->held_us;
	track->stalled = true;
}

/* Decodes periods of the wave into the stream while it has room for them. */
static void
klsound_fill(
	struct klsound_track *track)
{
	uint32_t frames[KLSOUND_PERIOD_FRAMES];
	uint64_t written;
	uint64_t consumed;
	size_t capacity;
	bool current;
	bool eos;
	int count;
	int fill;

	/* At most a few periods, so that the other tracks get their turns. */
	capacity = kl_audio_stream_capacity(track->stream);
	for (fill = 0; fill < KLSOUND_FILLS; fill++) {
		written = kl_audio_stream_written(track->stream);
		consumed = kl_audio_stream_consumed(track->stream);
		if (capacity - (size_t)(written - consumed) < KLSOUND_PERIOD_FRAMES)
			break;

		/* The decoding is under the lock, so that a stop waits for it and then has the wave to itself. */
		pthread_mutex_lock(&track->lock);

		if (track->generation != track->seen) {
			pthread_mutex_unlock(&track->lock);
			return;
		}
		count = hal_get_wave_samples(track->wave, frames, (int)KLSOUND_PERIOD_FRAMES);
		eos = hal_is_wave_eos(track->wave);
		klsound_scale(frames, count, track->volume);

		pthread_mutex_unlock(&track->lock);

		/* A play or a stop made meanwhile drops these samples. */
		pthread_mutex_lock(&track->lock);

		current = track->generation == track->seen;

		pthread_mutex_unlock(&track->lock);

		if (!current)
			return;

		if (count > 0)
			kl_audio_stream_write(track->stream, frames, (size_t)count);

		/* A wave that gives nothing more, or says it ended, ends here. */
		if (count <= 0 || eos) {
			track->ending = true;
			track->final = kl_audio_stream_written(track->stream);
			return;
		}
	}
}

/* Decodes and drops the periods of the wave that the clock has passed while the stream is stalled. */
static void
klsound_skip(
	struct klsound_track *track,
	uint64_t now)
{
	uint32_t frames[KLSOUND_PERIOD_FRAMES];
	bool eos;
	int count;
	int skip;

	/* A thread held up does not owe more than the longest lag. */
	if (now > track->skip_us + KLSOUND_LAG_US)
		track->skip_us = now - KLSOUND_LAG_US;

	/* At most a few periods, so that the other tracks get their turns. */
	for (skip = 0; skip < KLSOUND_FILLS; skip++) {
		if (track->skip_us + KLSOUND_PERIOD_US > now)
			break;

		/* Under the lock like every decoding, so that a stop waits for it. */
		pthread_mutex_lock(&track->lock);

		if (track->generation != track->seen) {
			pthread_mutex_unlock(&track->lock);
			return;
		}
		count = hal_get_wave_samples(track->wave, frames, (int)KLSOUND_PERIOD_FRAMES);
		eos = hal_is_wave_eos(track->wave);

		pthread_mutex_unlock(&track->lock);

		track->skip_us += KLSOUND_PERIOD_US;

		/* A wave that gives nothing more, or says it ended, ends here. */
		if (count <= 0 || eos) {
			track->ending = true;
			track->final = kl_audio_stream_written(track->stream);
			return;
		}
	}
}

/* Starts the stream that holds the first frames of a wave. */
static void
klsound_start(
	struct klsound_track *track)
{
	int error;

	error = kl_audio_stream_start(track->stream);
	if (error == 0 || error == EPIPE) {
		/* A lost stream's sink took the start: the wave still runs to its end. */
		if (error == EPIPE)
			track->broken = true;
		track->started = true;
		track->retries = 0;

		/* The answer may have taken long: the consuming is measured from here. */
		track->consumed_seen = kl_audio_stream_consumed(track->stream);
		track->moved_us = kl_clock_us();
		return;
	}

	if (error == EAGAIN && track->retries + 1 < KLSOUND_RETRIES) {
		track->retries++;
		return;
	}

	/* Nothing would be consumed, so the wave is given up. */
	hal_log_warn("Can't start sound (%s).", strerror(error));
	track->broken = true;
	track->retries = 0;
	klsound_drop(track);
}

/* Stops the stream; started stays set while the stop is to be tried again. */
static void
klsound_stop_stream(
	struct klsound_track *track)
{
	int error;

	error = kl_audio_stream_stop(track->stream);
	if (error == EAGAIN && track->retries + 1 < KLSOUND_RETRIES) {
		track->retries++;
		return;
	}

	if (error != 0)
		track->broken = true;
	track->started = false;
	track->retries = 0;
}

/*
 * Lets go of a wave that played to its end.  A working stream is stopped and
 * flushed like one whose wave is replaced, so that a stop that answers EAGAIN
 * is tried again; a broken one is closed at the next wave.
 */
static void
klsound_finish(
	struct klsound_track *track)
{
	klsound_drop(track);
	if (track->broken)
		return;

	track->wanted = false;
	track->retries = 0;
	track->phase = KLSOUND_RESET;
}

/* Finishes the generation the thread works on: its wave is let go. */
static void
klsound_drop(
	struct klsound_track *track)
{
	pthread_mutex_lock(&track->lock);

	if (track->generation == track->seen) {
		track->wave = NULL;
		track->finished = true;
	}

	pthread_mutex_unlock(&track->lock);

	track->phase = KLSOUND_IDLE;
}

/* Hears what the desktop told of the stream. */
static void
klsound_watch(
	struct klsound_track *track)
{
	unsigned events;
	int error;

	events = 0;
	error = kl_audio_stream_dispatch(track->stream, &events);
	if (error == EPIPE || (events & KL_AUDIO_EVENT_LOST) != 0)
		track->broken = true;
}

/* Closes the stream, if there is one. */
static void
klsound_close(
	struct klsound_track *track)
{
	if (track->stream != NULL)
		kl_audio_stream_close(track->stream);
	track->stream = NULL;
	track->started = false;
	track->broken = false;
}

/* Scales 16-bit stereo frames by a volume, on the curve the ALSA code uses. */
static void
klsound_scale(
	uint32_t *frames,
	int count,
	float volume)
{
	float scale;
	int32_t left;
	int32_t right;
	int frame;

	/* The volume is turned into a factor on an exponential curve. */
	scale = (powf(10.0f, volume) - 1.0f) / (10.0f - 1.0f);

	/* Both channels of every frame. */
	for (frame = 0; frame < count; frame++) {
		left = (int32_t)((float)(int16_t)(uint16_t)frames[frame] * scale);
		right = (int32_t)((float)(int16_t)(uint16_t)(frames[frame] >> 16) * scale);
		if (left > 32767)
			left = 32767;
		if (left < -32768)
			left = -32768;
		if (right > 32767)
			right = 32767;
		if (right < -32768)
			right = -32768;
		frames[frame] = (uint32_t)(uint16_t)left | ((uint32_t)(uint16_t)right << 16);
	}
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Remote Desktop session's sound.  The server's format opens a playback
 * stream of libkeiland with a ring of half a second.  The blocks are written
 * into the ring; the stream starts once a tenth of a second is held, or a
 * short while after the first write, stops when the ring runs dry, and each
 * block is confirmed once the device took its last frame.  What is held is
 * bounded, so that the delay never grows past the bound.
 *
 * A stream whose sound service went takes the frames silently at their rate,
 * so the confirmations go on and the session keeps running without sound.
 */

#include "rdp-audio.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The frames held before the stream starts, as milliseconds. */
#define AUDIO_START_MS		100

/* Or the stream starts this long after the first write (ms). */
#define AUDIO_START_WAIT_MS	150

/* A block that comes while more than this is held is not taken (ms). */
#define AUDIO_HELD_MAX_MS	400

/* The ring asked for, as milliseconds. */
#define AUDIO_RING_MS		500

/* The blocks that may wait to be confirmed at once. */
#define AUDIO_BLOCKS		64U

/* How soon to look again while blocks wait (ms). */
#define AUDIO_RUN_MS		10

/* The bytes of one sample of the server's sound. */
#define AUDIO_SAMPLE_BYTES	2U

/*
 * One block written into the stream's ring and not confirmed yet.
 */
struct rdp_audio_block {
	uint64_t end;		/* kl_audio_stream_written after its last frame. */
	int64_t came_ms;
	uint16_t stamp;
	uint8_t block;
};

/*
 * The sound of one session.  The blocks form a ring in the order they were
 * written, so their ends only grow and the oldest is always due first.
 */
struct rdp_audio {
	void (*confirm)(void *user, uint16_t stamp, uint8_t block);
	void *user;
	struct kl_audio_stream *stream;	/* NULL when none is open. */
	uint32_t rate;
	uint32_t channels;
	int running;		/* Started, or draining. */
	int waiting;		/* Frames wait for the start. */
	int64_t waiting_since;	/* When the first of them was written. */
	int64_t now_ms;		/* The latest time told. */
	struct rdp_audio_block blocks[AUDIO_BLOCKS];
	unsigned first;
	unsigned count;
};

static void audio_open(struct rdp_audio *audio, uint32_t rate, uint32_t channels);
static void audio_shut(struct rdp_audio *audio);
static void audio_start(struct rdp_audio *audio);
static uint64_t audio_held(const struct rdp_audio *audio);
static uint64_t audio_held_ms(const struct rdp_audio *audio);
static void audio_push(struct rdp_audio *audio, uint16_t stamp, uint8_t block, int64_t came_ms, uint64_t end);
static void audio_confirm_first(struct rdp_audio *audio);
static void audio_confirm(struct rdp_audio *audio, uint16_t stamp, uint8_t block, int64_t came_ms);

/*
 * Makes the sound of a session, with no stream until a format comes.
 *
 * Returns NULL without memory.
 */
struct rdp_audio *
rdp_audio_create(
	void (*confirm)(void *user, uint16_t stamp, uint8_t block),
	void *user)
{
	struct rdp_audio *audio;

	/* The state starts with no stream and no block. */
	audio = (struct rdp_audio *)calloc(1U, sizeof(*audio));
	if (audio == NULL)
		return NULL;

	/* The confirmations go to the session. */
	audio->confirm = confirm;
	audio->user = user;

	/* Succeeded: the caller owns the sound. */
	return audio;
}

/*
 * Closes the stream and frees the sound.  The blocks still waiting are not
 * confirmed, so no confirmation follows this call.
 */
void
rdp_audio_destroy(
	struct rdp_audio *audio)
{
	/* A session without sound has nothing to free. */
	if (audio == NULL)
		return;

	/* The stream goes first, then the state. */
	if (audio->stream != NULL)
		kl_audio_stream_close(audio->stream);

	/* Then the state. */
	free(audio);
}

/*
 * Takes the format of the sound that starts.  The stream of the same format
 * is kept; another format takes a new stream.  A stream that cannot open
 * leaves the session silent until the next format.
 */
void
rdp_audio_format(
	struct rdp_audio *audio,
	uint32_t rate,
	uint32_t channels)
{
	/* A session without sound ignores the format. */
	if (audio == NULL)
		return;

	/* The same shape keeps the stream and what it holds. */
	if (audio->stream != NULL &&
	    audio->rate == rate &&
	    audio->channels == channels)
		return;

	/* Another shape takes a stream of its own. */
	audio_shut(audio);
	audio_open(audio, rate, channels);
}

/*
 * Takes one block of PCM: it is written into the ring, or confirmed at once
 * when it cannot be played.  What does not fit the ring is dropped.
 */
void
rdp_audio_data(
	struct rdp_audio *audio,
	const uint8_t *pcm,
	size_t len,
	uint16_t stamp,
	uint8_t block,
	int64_t now_ms)
{
	uint64_t held_ms;
	uint64_t end;
	size_t frames;
	size_t written;

	/* A session without sound has no one to confirm the block to. */
	if (audio == NULL)
		return;

	/* The confirmations are stamped from this time. */
	audio->now_ms = now_ms;

	/* Without a stream nothing plays, and the server must not wait for it. */
	if (audio->stream == NULL) {
		audio_confirm(audio, stamp, block, now_ms);
		return;
	}

	/* More held than the delay allowed: the block is let go. */
	held_ms = audio_held_ms(audio);
	if (held_ms > AUDIO_HELD_MAX_MS) {
		audio_confirm(audio, stamp, block, now_ms);
		return;
	}

	/* Writes the whole frames that fit the ring. */
	frames = len / (audio->channels * AUDIO_SAMPLE_BYTES);
	written = kl_audio_stream_write(audio->stream, pcm, frames);
	if (written == 0U) {
		audio_confirm(audio, stamp, block, now_ms);
		return;
	}

	/* The block is confirmed once the stream took its last frame. */
	end = kl_audio_stream_written(audio->stream);
	audio_push(audio, stamp, block, now_ms, end);

	/* A stopped stream starts a short while after the first write at the latest. */
	if (audio->running == 0 && audio->waiting == 0) {
		audio->waiting = 1;
		audio->waiting_since = now_ms;
	}
}

/*
 * Takes the end of the server's sound: what was written plays out and the
 * stream stops.  The stream stays open for the next format.
 */
void
rdp_audio_close(
	struct rdp_audio *audio)
{
	uint64_t held;

	/* Without a stream nothing plays. */
	if (audio == NULL || audio->stream == NULL)
		return;

	/* A stream not started yet starts, so that what is held is heard. */
	if (audio->running == 0) {
		held = audio_held(audio);
		if (held == 0U)
			return;

		/* Plays what is held. */
		audio_start(audio);
		if (audio->running == 0)
			return;
	}

	/* Plays what is written, then stops; a lost stream's sink takes it too. */
	(void)kl_audio_stream_drain(audio->stream);
}

/*
 * Stops the stream when its ring ran dry, starts it when enough is held,
 * and confirms the blocks that were played.
 *
 * Returns the milliseconds until it must be called again, or -1 when only a
 * new message of the server needs it.
 */
int
rdp_audio_run(
	struct rdp_audio *audio,
	int64_t now_ms)
{
	uint64_t consumed;
	uint64_t held;
	uint64_t held_ms;
	int64_t waited;
	int64_t left;
	unsigned events;
	unsigned stale;

	/* Without a stream every block was confirmed as it came. */
	if (audio == NULL || audio->stream == NULL)
		return -1;

	/* The confirmations are stamped from this time. */
	audio->now_ms = now_ms;

	/* Takes what the desktop told; a lost stream's sink goes on by itself. */
	events = 0U;
	(void)kl_audio_stream_dispatch(audio->stream, &events);

	/* A dry ring stops the stream, which starts again once enough is held. */
	if (audio->running != 0 && (events & KL_AUDIO_EVENT_UNDERRUN) != 0U) {
		(void)kl_audio_stream_stop(audio->stream);

		/* Underruns told before it stopped are of the same dry stretch. */
		stale = 0U;
		(void)kl_audio_stream_dispatch(audio->stream, &stale);
		audio->running = 0;
	}

	/* A drain that completed left the stream stopped. */
	if ((events & KL_AUDIO_EVENT_DRAINED) != 0U)
		audio->running = 0;

	/* Starts a stopped stream once enough is held, or long enough after the first write. */
	if (audio->running == 0) {
		held = audio_held(audio);
		if (held == 0U) {
			audio->waiting = 0;
		} else if (audio->waiting == 0) {
			audio->waiting = 1;
			audio->waiting_since = now_ms;
		}

		/* Held frames start the stream at the level or the deadline, whichever comes first. */
		if (audio->waiting != 0) {
			held_ms = audio_held_ms(audio);
			waited = now_ms - audio->waiting_since;
			if (held_ms >= AUDIO_START_MS || waited >= AUDIO_START_WAIT_MS)
				audio_start(audio);
		}
	}

	/* Confirms in order the blocks whose last frame was taken. */
	consumed = kl_audio_stream_consumed(audio->stream);
	while (audio->count > 0U && audio->blocks[audio->first].end <= consumed)
		audio_confirm_first(audio);

	/* Looks again soon while blocks wait. */
	if (audio->count > 0U)
		return AUDIO_RUN_MS;

	/* A start still waiting is due at the end of its wait. */
	if (audio->waiting != 0) {
		left = audio->waiting_since + AUDIO_START_WAIT_MS - now_ms;
		if (left <= 0)
			return AUDIO_RUN_MS;

		/* The time left until the start. */
		return (int)left;
	}

	/* Succeeded: nothing is due until the server sends more. */
	return -1;
}

/* Opens a stopped stream of the server's format; on a failure the sound stays without one. */
static void
audio_open(
	struct rdp_audio *audio,
	uint32_t rate,
	uint32_t channels)
{
	struct kl_audio_format format;
	int error;

	/* The stream's shape, with a ring of half a second. */
	memset(&format, 0, sizeof(format));
	format.format = KL_AUDIO_FORMAT_S16_LE;
	format.channels = channels;
	format.rate = rate;
	format.buffer_frames = (unsigned)((uint64_t)rate * AUDIO_RING_MS / 1000U);
	error = kl_audio_stream_open(&format, &audio->stream);
	if (error != 0) {
		audio->stream = NULL;
		return;
	}

	/* Succeeded: the stream plays this shape. */
	audio->rate = rate;
	audio->channels = channels;
}

/* Closes the stream and confirms the blocks that it will never play. */
static void
audio_shut(
	struct rdp_audio *audio)
{
	/* Only an open stream holds blocks. */
	if (audio->stream == NULL)
		return;

	/* The stream goes, and with it what it held. */
	kl_audio_stream_close(audio->stream);
	audio->stream = NULL;
	audio->running = 0;
	audio->waiting = 0;

	/* Every waiting block is confirmed, oldest first. */
	while (audio->count > 0U)
		audio_confirm_first(audio);
}

/* Starts the stream; a refusal leaves it stopped, to be tried again. */
static void
audio_start(
	struct rdp_audio *audio)
{
	int error;

	/* A lost stream's sink takes the start as well. */
	error = kl_audio_stream_start(audio->stream);
	if (error != 0 && error != EPIPE)
		return;

	/* Succeeded: the device reads the ring. */
	audio->running = 1;
	audio->waiting = 0;
}

/* Reports the frames written and not taken yet. */
static uint64_t
audio_held(
	const struct rdp_audio *audio)
{
	uint64_t written;
	uint64_t consumed;

	/* The difference of the two positions is what the ring holds. */
	written = kl_audio_stream_written(audio->stream);
	consumed = kl_audio_stream_consumed(audio->stream);
	if (written <= consumed)
		return 0U;

	/* Succeeded: the frames held. */
	return written - consumed;
}

/* Reports the time that the held frames play. */
static uint64_t
audio_held_ms(
	const struct rdp_audio *audio)
{
	uint64_t held;

	/* Multiplied before the division, in 64 bits. */
	held = audio_held(audio);

	/* Succeeded: the milliseconds held. */
	return held * 1000U / audio->rate;
}

/* Keeps a written block until it is played; a full table lets the oldest go. */
static void
audio_push(
	struct rdp_audio *audio,
	uint16_t stamp,
	uint8_t block,
	int64_t came_ms,
	uint64_t end)
{
	struct rdp_audio_block *slot;

	/* The oldest block of a full table is confirmed early. */
	if (audio->count == AUDIO_BLOCKS)
		audio_confirm_first(audio);

	/* The newest block goes after the ones waiting. */
	slot = &audio->blocks[(audio->first + audio->count) % AUDIO_BLOCKS];
	slot->end = end;
	slot->came_ms = came_ms;
	slot->stamp = stamp;
	slot->block = block;
	audio->count++;
}

/* Takes the oldest waiting block out of the table and confirms it. */
static void
audio_confirm_first(
	struct rdp_audio *audio)
{
	struct rdp_audio_block slot;

	/* The block leaves the table before the confirmation is sent. */
	slot = audio->blocks[audio->first];
	audio->first = (audio->first + 1U) % AUDIO_BLOCKS;
	audio->count--;

	/* Sends the confirmation. */
	audio_confirm(audio, slot.stamp, slot.block, slot.came_ms);
}

/* Confirms a block with its stamp moved on by the time since it came. */
static void
audio_confirm(
	struct rdp_audio *audio,
	uint16_t stamp,
	uint8_t block,
	int64_t came_ms)
{
	uint64_t elapsed;

	/* The server measures the delay from the stamp it gets back. */
	elapsed = 0U;
	if (audio->now_ms > came_ms)
		elapsed = (uint64_t)(audio->now_ms - came_ms);

	/* The stamp wraps at 16 bits. */
	audio->confirm(audio->user, (uint16_t)(stamp + elapsed), block);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording's sound (sound.h).
 *
 * Each source's samples go to its line of time at the index their times give
 * (sound-line.h); a unit of 1024 samples is made of both lines once both have
 * come that far, or 400 ms after its time, so that a source with nothing to
 * give (nothing plays, audiod gone) is silence.  A unit is not made past the
 * latest picture, so that the sound does not outlast the pictures, unless the
 * pictures are more than 1.2 seconds late, so that the lines do not overflow.
 * Before the first picture, the runs are held with their times for about a
 * second.
 */

#include "userland/desktop/recorder/sound.h"

#include "userland/base/audiod/protocol.h"
#include "userland/desktop/recorder/record-wire.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The samples past a unit's time it waits for (400 ms), and the lag of the pictures it goes past them (1.2 s). */
#define SOUND_WAIT		19200
#define SOUND_PICTURES_LATE	57600

/* The farthest past now an end is taken (1 s), the wait between looks at the end, and the retry of a lost source. */
#define SOUND_END_AHEAD		48000
#define SOUND_END_POLL_NS	5000000
#define SOUND_RETRY_NS		1000000000

static void sound_release(struct record_sound *sound);
static int sound_source_open(struct record_sound_source *source);
static void sound_source_read(struct record_sound *sound, struct record_sound_source *source, int64_t now_ns);
static void sound_source_lose(struct record_sound_source *source, int error, int64_t now_ns);
static void sound_source_close(struct record_sound_source *source);
static void sound_hold(struct record_sound_source *source, const int16_t *frames, uint32_t count, int64_t time_ns);
static void sound_read(struct record_sound *sound, int64_t now_ns);
static int sound_ready(const struct record_sound *sound, int64_t end, int64_t now_index);
static void sound_unit(struct record_sound *sound, struct record_output *output, int silent);
static int64_t sound_index(const struct record_sound *sound, int64_t time_ns);
static int64_t sound_now_ns(void);

/*
 * Opens the sources asked for and the encoder.
 */
void
record_sound_open(
	struct record_sound *sound,
	uint32_t flags)
{
	struct record_sound_source *source;
	unsigned index;
	unsigned opened;
	int error;

	/* Nothing is held yet; the system's sound first, then the microphone. */
	memset(sound, 0, sizeof(*sound));
	sound->source[0].direction = AUDIOD_MONITOR;
	sound->source[0].name = "system sound";
	if ((flags & RECORD_SYSTEM_SOUND) != 0U)
		sound->source[0].asked = 1;

	/* The microphone is the second source. */
	sound->source[1].direction = AUDIOD_CAPTURE;
	sound->source[1].name = "microphone";
	if ((flags & RECORD_MICROPHONE) != 0U)
		sound->source[1].asked = 1;

	/* Each one asked for; a source that does not open is missing from the whole file. */
	opened = 0U;
	for (index = 0U; index < RECORD_SOUND_SOURCES; index++) {
		source = &sound->source[index];
		if (!source->asked)
			continue;

		/* Opens the source's stream and makes its memory. */
		error = sound_source_open(source);
		if (error != 0) {
			printf("RECORDER no %s: %s\n", source->name, strerror(error));
			source->partial = 1;
			continue;
		}

		/* The source gives its samples to the mix from now on. */
		source->wanted = 1;
		opened++;
	}

	/* Without a source the file has no sound track. */
	if (opened == 0U)
		return;

	/* The one encoder of the mix, and what a decoder needs to know of it. */
	error = media_aac_encoder_create(AUDIO_SOURCE_RATE, RECORD_SOUND_CHANNELS, RECORD_SOUND_BITRATE, &sound->encoder);
	if (error == 0)
		error = media_aac_audio_specific_config(sound->encoder, sound->config);

	/* Without the encoder the file has no sound track either. */
	if (error != 0) {
		printf("RECORDER no sound encoder: %s\n", strerror(error));
		sound_release(sound);
		sound->failed = 1;
	}
}

/*
 * Fills the sound part of the file's description.
 */
void
record_sound_describe(
	const struct record_sound *sound,
	struct media_writer_config *config)
{
	/* A file without sound keeps no channel. */
	if (sound->encoder == NULL)
		return;

	/* One stereo AAC-LC track, the encoder's delay left out of what is heard. */
	config->channels = RECORD_SOUND_CHANNELS;
	config->sample_rate = AUDIO_SOURCE_RATE;
	config->sound_config = sound->config;
	config->sound_config_size = sizeof(sound->config);
	config->sound_bitrate = RECORD_SOUND_BITRATE;
	config->sound_delay = RECORD_SOUND_DELAY;
}

/*
 * Takes a picture's time; the first one sets the track's 0 and places the
 * samples held.
 */
void
record_sound_picture(
	struct record_sound *sound,
	int64_t zero_ns,
	int64_t time_ns)
{
	struct record_sound_source *source;
	struct record_sound_run *run;
	unsigned index;
	unsigned each;
	int64_t at;

	/* Without sound there is nothing to lay out. */
	if (sound->encoder == NULL)
		return;

	/* The first picture: the track starts at the file's 0, and what came before is placed by its times. */
	if (!sound->zeroed) {
		sound->zeroed = 1;
		sound->zero_ns = zero_ns;
		for (index = 0U; index < RECORD_SOUND_SOURCES; index++) {
			source = &sound->source[index];
			if (!source->wanted)
				continue;

			/* Each held run goes to the line at the index its time gives, the oldest first. */
			for (each = 0U; each < source->held_count; each++) {
				run = &source->held[(source->held_first + each) % RECORD_SOUND_HELD];
				at = sound_index(sound, run->time_ns);
				sound_line_put(source->line, run->frames, run->count, at);
			}

			/* No run waits any more. */
			source->held_count = 0U;
		}
	}

	/* How far the pictures have come. */
	sound->pictured = sound_index(sound, time_ns);
}

/*
 * Takes what the sources have and writes the units due.
 */
void
record_sound_step(
	struct record_sound *sound,
	struct record_output *output,
	int64_t now_ns)
{
	int64_t now_index;
	int64_t limit;
	int64_t end;
	int ready;

	/* Without sound, or after it failed, there is nothing to do. */
	if (sound->encoder == NULL || sound->failed)
		return;

	/* The samples that came. */
	sound_read(sound, now_ns);
	if (!sound->zeroed)
		return;

	/* Each unit that is due, not past the pictures (or far behind the present when they are late). */
	now_index = sound_index(sound, now_ns);
	limit = sound->pictured;
	if (now_index - SOUND_PICTURES_LATE > limit)
		limit = now_index - SOUND_PICTURES_LATE;

	/* Makes one unit after another while the next is due. */
	for (;;) {
		end = (sound->units + 1) * (int64_t)MEDIA_AAC_FRAME_SAMPLES;
		if (end > limit || sound->failed)
			break;

		/* The next unit waits for every source, up to a limit. */
		ready = sound_ready(sound, end, now_index);
		if (!ready)
			break;

		/* Writes the unit. */
		sound_unit(sound, output, 0);
	}
}

/*
 * Writes the sound up to the end of the pictures, then the delay's unit.
 */
void
record_sound_finish(
	struct record_sound *sound,
	struct record_output *output,
	int64_t end_us)
{
	struct timespec wait;
	int64_t end_index;
	int64_t now_index;
	int64_t end;
	int64_t now_ns;
	int ready;
	int error;

	/* A file without sound, without a picture, or already broken takes no more. */
	if (sound->encoder == NULL ||
	    sound->failed ||
	    !sound->zeroed)
		return;

	/* The samples up to the end of the last picture, never far past the present. */
	end_index = (end_us * 48 + 999) / 1000;
	now_ns = sound_now_ns();
	now_index = sound_index(sound, now_ns);
	if (end_index > now_index + SOUND_END_AHEAD)
		end_index = now_index + SOUND_END_AHEAD;

	/* Each unit up to there, waiting for the sources at most as while recording. */
	while (sound->units * (int64_t)MEDIA_AAC_FRAME_SAMPLES < end_index && !sound->failed) {
		error = record_output_error(output);
		if (error != 0)
			return;

		/* Takes what came meanwhile and looks whether the unit can be made. */
		now_ns = sound_now_ns();
		sound_read(sound, now_ns);
		end = (sound->units + 1) * (int64_t)MEDIA_AAC_FRAME_SAMPLES;
		now_index = sound_index(sound, now_ns);
		ready = sound_ready(sound, end, now_index);
		if (!ready) {
			wait.tv_sec = 0;
			wait.tv_nsec = SOUND_END_POLL_NS;
			(void)nanosleep(&wait, NULL);
			continue;
		}

		/* Writes the unit. */
		sound_unit(sound, output, 0);
	}

	/* The encoder holds the last unit's samples back by one unit. */
	if (!sound->failed)
		sound_unit(sound, output, 1);
}

/*
 * Answers what of the sound asked for is missing.
 */
uint32_t
record_sound_flags(
	const struct record_sound *sound)
{
	uint32_t flags;

	/* A source missing for a while, or all of the sound once the encoder failed. */
	flags = 0U;
	if (sound->source[0].asked &&
	    (sound->source[0].partial ||
	     sound->failed))
		flags |= RECORD_DONE_SYSTEM_PARTIAL;
	if (sound->source[1].asked &&
	    (sound->source[1].partial ||
	     sound->failed))
		flags |= RECORD_DONE_MICROPHONE_PARTIAL;

	/* Succeeded: the bits. */
	return flags;
}

/*
 * Closes the sources and the encoder.
 */
void
record_sound_close(
	struct record_sound *sound)
{
	unsigned index;

	/* The streams' counts go into them before they are told. */
	for (index = 0U; index < RECORD_SOUND_SOURCES; index++)
		sound_source_close(&sound->source[index]);

	/* A recording that asked for sound says how much it made and lost. */
	if (sound->source[0].asked || sound->source[1].asked) {
		printf("RECORDER sound units %lld dropped periods system %u microphone %u\n",
		       (long long)sound->units,
		       sound->source[0].overruns,
		       sound->source[1].overruns);
	}

	/* Lets the encoder, the lines and the held runs go. */
	sound_release(sound);
}

/* Closes the streams and the encoder and frees the lines. */
static void
sound_release(
	struct record_sound *sound)
{
	struct record_sound_source *source;
	unsigned index;

	/* Each source's stream and memory. */
	for (index = 0U; index < RECORD_SOUND_SOURCES; index++) {
		source = &sound->source[index];
		sound_source_close(source);
		free(source->line);
		source->line = NULL;
		free(source->held);
		source->held = NULL;
		source->wanted = 0;
	}

	/* The encoder, if one was made. */
	media_aac_encoder_destroy(sound->encoder);
	sound->encoder = NULL;
}

/* Makes a source's line and held runs and opens its stream. */
static int
sound_source_open(
	struct record_sound_source *source)
{
	int error;

	/* Its line of time. */
	source->line = malloc(sizeof(*source->line));
	if (source->line == NULL)
		return ENOMEM;

	/* Empties the line. */
	sound_line_start(source->line);

	/* The runs before the first picture. */
	source->held = calloc(RECORD_SOUND_HELD, sizeof(*source->held));
	if (source->held == NULL)
		return ENOMEM;

	/* The stream of audiod's. */
	error = audio_source_open(source->direction, &source->stream);
	if (error != 0)
		return error;

	/* Succeeded: it records. */
	return 0;
}

/* Takes every run a source has; a lost stream is opened again once a second. */
static void
sound_source_read(
	struct record_sound *sound,
	struct record_sound_source *source,
	int64_t now_ns)
{
	int16_t frames[MEDIA_AAC_FRAME_SAMPLES * RECORD_SOUND_CHANNELS];
	uint32_t count;
	int64_t time_ns;
	int64_t at;
	int error;

	/* A lost stream: one try each second. */
	if (source->stream == NULL) {
		if (now_ns < source->retry_ns)
			return;

		/* Opens the stream again. */
		error = audio_source_open(source->direction, &source->stream);
		if (error != 0) {
			source->retry_ns = now_ns + SOUND_RETRY_NS;
			return;
		}

		/* Says that the source records again. */
		printf("RECORDER %s again\n", source->name);
	}

	/* Each run waiting, to the line once the track's 0 is known. */
	for (;;) {
		error = audio_source_read(source->stream, frames, MEDIA_AAC_FRAME_SAMPLES, &count, &time_ns);
		if (error != 0) {
			sound_source_lose(source, error, now_ns);
			return;
		}

		/* Nothing more waits. */
		if (count == 0U)
			break;

		/* Before the first picture the run is held, after it the line takes it. */
		if (sound->zeroed) {
			at = sound_index(sound, time_ns);
			sound_line_put(source->line, frames, count, at);
		} else {
			sound_hold(source, frames, count, time_ns);
		}
	}
}

/* Gives up a stream that ended; the file is silent there from now. */
static void
sound_source_lose(
	struct record_sound_source *source,
	int error,
	int64_t now_ns)
{
	/* Once per loss, and tried again after a second. */
	printf("RECORDER %s lost: %s\n", source->name, strerror(error));
	sound_source_close(source);
	source->partial = 1;
	source->retry_ns = now_ns + SOUND_RETRY_NS;
}

/* Closes a source's stream, keeping its count of dropped periods. */
static void
sound_source_close(
	struct record_sound_source *source)
{
	/* A source without a stream has nothing to close. */
	if (source->stream == NULL)
		return;

	/* Keeps the stream's count of dropped periods. */
	source->overruns += audio_source_overruns(source->stream);
	audio_source_close(source->stream);
	source->stream = NULL;
}

/* Keeps a run that came before the first picture, letting the oldest go. */
static void
sound_hold(
	struct record_sound_source *source,
	const int16_t *frames,
	uint32_t count,
	int64_t time_ns)
{
	struct record_sound_run *run;

	/* The slot after the newest, or the oldest's when full. */
	if (source->held_count == RECORD_SOUND_HELD) {
		source->held_first = (source->held_first + 1U) % RECORD_SOUND_HELD;
		source->held_count--;
	}

	/* The run goes after the newest held. */
	run = &source->held[(source->held_first + source->held_count) % RECORD_SOUND_HELD];
	source->held_count++;

	/* The run with its time. */
	run->time_ns = time_ns;
	run->count = count;
	memcpy(run->frames, frames, (size_t)count * RECORD_SOUND_CHANNELS * sizeof(*frames));
}

/* Takes what every wanted source has. */
static void
sound_read(
	struct record_sound *sound,
	int64_t now_ns)
{
	unsigned index;

	/* A source that did not open at the start stays out. */
	for (index = 0U; index < RECORD_SOUND_SOURCES; index++) {
		if (sound->source[index].wanted)
			sound_source_read(sound, &sound->source[index], now_ns);
	}
}

/* Whether the unit ending at end may be made: every source has come to it, or it is 400 ms past. */
static int
sound_ready(
	const struct record_sound *sound,
	int64_t end,
	int64_t now_index)
{
	unsigned index;
	int64_t reach;

	/* Late enough, it is made with what there is. */
	if (now_index >= end + SOUND_WAIT)
		return 1;

	/* Else every source wanted must have come that far. */
	for (index = 0U; index < RECORD_SOUND_SOURCES; index++) {
		if (!sound->source[index].wanted)
			continue;

		/* A source behind the unit's end is waited for. */
		reach = sound_line_reach(sound->source[index].line);
		if (reach < end)
			return 0;
	}

	/* Succeeded: all of it is there. */
	return 1;
}

/* Mixes the next unit of the lines (or takes silence), encodes it and writes it. */
static void
sound_unit(
	struct record_sound *sound,
	struct record_output *output,
	int silent)
{
	int32_t mix[MEDIA_AAC_FRAME_SAMPLES * RECORD_SOUND_CHANNELS];
	int16_t pcm[MEDIA_AAC_FRAME_SAMPLES * RECORD_SOUND_CHANNELS];
	uint8_t unit[MEDIA_AAC_UNIT_MAX];
	size_t length;
	int64_t at;
	int32_t value;
	unsigned index;
	uint32_t each;
	int error;

	/* The sum of both sources, silence where they have nothing. */
	memset(mix, 0, sizeof(mix));
	at = sound->units * (int64_t)MEDIA_AAC_FRAME_SAMPLES;
	for (index = 0U; !silent && index < RECORD_SOUND_SOURCES; index++) {
		if (sound->source[index].wanted)
			(void)sound_line_take(sound->source[index].line, at, mix, MEDIA_AAC_FRAME_SAMPLES);
	}

	/* Saturated to 16 bits. */
	for (each = 0U; each < MEDIA_AAC_FRAME_SAMPLES * RECORD_SOUND_CHANNELS; each++) {
		value = mix[each];
		if (value > 32767)
			value = 32767;

		/* The lower bound of a sample. */
		if (value < -32768)
			value = -32768;

		/* The mixed sample. */
		pcm[each] = (int16_t)value;
	}

	/* One access unit of the track. */
	error = media_aac_encode(sound->encoder, pcm, unit, sizeof(unit), &length);
	if (error != 0) {
		printf("RECORDER sound encoder lost: %s\n", strerror(error));
		sound->failed = 1;
		return;
	}

	/* The unit is encoded and counted. */
	sound->units++;

	/* A write that failed ends the recording, which the caller sees in the file's error. */
	error = record_output_sound(output, unit, length);
	if (error != 0)
		sound->failed = 1;
}

/* The index of a time on the track, rounded down. */
static int64_t
sound_index(
	const struct record_sound *sound,
	int64_t time_ns)
{
	int64_t from_zero;
	int64_t seconds;
	int64_t rest;

	/* In two parts, so that hours do not overflow. */
	from_zero = time_ns - sound->zero_ns;
	seconds = from_zero / 1000000000;
	rest = from_zero % 1000000000;

	/* Succeeded: the samples since 0. */
	return seconds * (int64_t)AUDIO_SOURCE_RATE + rest * (int64_t)AUDIO_SOURCE_RATE / 1000000000;
}

/* CLOCK_MONOTONIC in nanoseconds. */
static int64_t
sound_now_ns(
	void)
{
	struct timespec now;

	/* The clock. */
	clock_gettime(CLOCK_MONOTONIC, &now);

	/* Succeeded: nanoseconds. */
	return (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
}

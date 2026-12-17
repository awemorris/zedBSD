/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The engine's sound: the program's sound output (browser_audio_set) and
 * the mixer of the media elements' sources over it (base/audio.h).
 */

#include "base/audio.h"

#include <browser/browser.h>

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Gives the engine the program's sound output (<browser/browser.h>).
 *
 * Not built yet: returns ENOSYS.
 */
int
browser_audio_set(
	const struct browser_audio *audio)
{
	/* Nothing is kept yet. */
	(void)audio;
	return ENOSYS;
}

/*
 * Makes a mixer over an output table.
 *
 * Not built yet: returns ENOSYS.
 */
int
wb_audio_mixer_create(
	const struct browser_audio *output,
	unsigned flags,
	struct wb_audio_mixer **mixer)
{
	/* Nothing is made yet. */
	(void)output;
	(void)flags;
	if (mixer != NULL)
		*mixer = NULL;
	return ENOSYS;
}

/*
 * Frees a mixer.
 *
 * Not built yet: does nothing (nothing is made).
 */
void
wb_audio_mixer_destroy(
	struct wb_audio_mixer *mixer)
{
	/* Nothing is made yet. */
	(void)mixer;
}

/*
 * Does one tick of a mixer's work.
 *
 * Not built yet: returns ENOSYS.
 */
int
wb_audio_mixer_pump(
	struct wb_audio_mixer *mixer,
	uint64_t now_ns)
{
	/* Nothing is mixed yet. */
	(void)mixer;
	(void)now_ns;
	return ENOSYS;
}

/*
 * Gets the process's mixer.
 *
 * Not built yet: returns ENOSYS.
 */
int
wb_audio_mixer_process(
	struct wb_audio_mixer **mixer)
{
	/* Nothing is made yet. */
	if (mixer != NULL)
		*mixer = NULL;
	return ENOSYS;
}

/*
 * Opens a source on a mixer.
 *
 * Not built yet: returns ENOSYS.
 */
int
wb_audio_source_open(
	struct wb_audio_mixer *mixer,
	struct wb_audio_source **source)
{
	/* Nothing is made yet. */
	(void)mixer;
	if (source != NULL)
		*source = NULL;
	return ENOSYS;
}

/*
 * Closes a source.
 *
 * Not built yet: does nothing (nothing is made).
 */
void
wb_audio_source_close(
	struct wb_audio_source *source)
{
	/* Nothing is made yet. */
	(void)source;
}

/*
 * Writes frames into a source's ring.
 *
 * Not built yet: takes none.
 */
size_t
wb_audio_source_write(
	struct wb_audio_source *source,
	const int16_t *frames,
	size_t count)
{
	/* Nothing is taken yet. */
	(void)source;
	(void)frames;
	(void)count;
	return 0;
}

/*
 * Reports how many of a source's frames were heard.
 *
 * Not built yet: reports 0.
 */
uint64_t
wb_audio_source_heard(
	struct wb_audio_source *source)
{
	/* Nothing is heard yet. */
	(void)source;
	return 0;
}

/*
 * Drops what a source holds and was not heard.
 *
 * Not built yet: does nothing.
 */
void
wb_audio_source_flush(
	struct wb_audio_source *source)
{
	/* Nothing is held yet. */
	(void)source;
}

/*
 * Makes a source play or hold.
 *
 * Not built yet: does nothing.
 */
void
wb_audio_source_play(
	struct wb_audio_source *source,
	int playing)
{
	/* Nothing plays yet. */
	(void)source;
	(void)playing;
}

/*
 * Sets a source's gain.
 *
 * Not built yet: does nothing.
 */
void
wb_audio_source_set_gain(
	struct wb_audio_source *source,
	float gain)
{
	/* Nothing is mixed yet. */
	(void)source;
	(void)gain;
}

/*
 * Tells whether a source is audible.
 *
 * Not built yet: reports 0.
 */
int
wb_audio_source_audible(
	struct wb_audio_source *source)
{
	/* Nothing sounds yet. */
	(void)source;
	return 0;
}

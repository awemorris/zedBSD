/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One source's line of time (sound-line.h).
 *
 * The ring holds the samples from taken to taken + SOUND_LINE_FRAMES; a slot
 * is zeroed when its sample is handed out, so that a gap is silence without
 * any account of it.
 */

#include "userland/desktop/recorder/sound-line.h"

#include <string.h>

static int64_t line_correct(struct sound_line *line, int64_t index);
static void line_fade_out(struct sound_line *line, int64_t from, int64_t to);
static void line_write(struct sound_line *line, const int16_t *frames, uint32_t count, int64_t index);
static size_t line_slot(int64_t index);

/*
 * Empties a line.
 */
void
sound_line_start(
	struct sound_line *line)
{
	/* Silence everywhere, nothing handed out, no run yet. */
	memset(line, 0, sizeof(*line));
	line->fade_from = -1;
}

/*
 * Places a run of samples at, or right after, where the line says they go.
 */
void
sound_line_put(
	struct sound_line *line,
	const int16_t *frames,
	uint32_t count,
	int64_t index)
{
	int64_t at;

	/* A run of nothing changes nothing. */
	if (count == 0U)
		return;

	/* The first run goes at its own index; a later one is checked for drift. */
	if (!line->started) {
		line->started = 1;
		line->next = index;
	}

	/* Finds where the run goes. */
	at = line_correct(line, index);

	/* Its samples, and where the next run goes. */
	line_write(line, frames, count, at);
	line->next = at + (int64_t)count;
}

/*
 * Adds samples to mix and lets them go.
 */
uint32_t
sound_line_take(
	struct sound_line *line,
	int64_t index,
	int32_t *mix,
	uint32_t count)
{
	int64_t at;
	int64_t upto;
	int64_t until;
	uint32_t reached;
	size_t slot;

	/* Adds what the ring holds of the samples asked for. */
	until = index + (int64_t)count;
	for (at = index; at < until; at++) {
		if (at < line->taken || at >= line->taken + (int64_t)SOUND_LINE_FRAMES)
			continue;

		/* Adds the sample's two channels. */
		slot = line_slot(at);
		mix[(at - index) * 2] += line->frames[slot * 2U];
		mix[(at - index) * 2 + 1] += line->frames[slot * 2U + 1U];
	}

	/* How far of them the sources had come. */
	upto = line->end - index;
	if (upto < 0)
		upto = 0;

	/* Never more than was asked for. */
	if (upto > (int64_t)count)
		upto = (int64_t)count;

	/* What the caller learns it got. */
	reached = (uint32_t)upto;

	/* Lets everything before the end of the run go: a whole ring is emptied at once, else slot by slot. */
	if (until - line->taken >= (int64_t)SOUND_LINE_FRAMES) {
		memset(line->frames, 0, sizeof(line->frames));
	} else {
		for (at = line->taken; at < until; at++) {
			slot = line_slot(at);
			line->frames[slot * 2U] = 0;
			line->frames[slot * 2U + 1U] = 0;
		}
	}

	/* What was asked for is let go, whether it was there or not. */
	if (until > line->taken)
		line->taken = until;

	/* The placed end never falls behind what is held. */
	if (line->end < line->taken)
		line->end = line->taken;

	/* Succeeded: how many of them were there. */
	return reached;
}

/*
 * Answers how far the line has come.
 */
int64_t
sound_line_reach(
	const struct sound_line *line)
{
	/* One past the last sample placed. */
	return line->end;
}

/* Where a run whose first sample is at index by its times goes: at next, or at index past a seam. */
static int64_t
line_correct(
	struct sound_line *line,
	int64_t index)
{
	int64_t drift;
	int64_t sum;
	int64_t average;
	unsigned each;
	int far_off;

	/* Keeps this run's drift with the last ones. */
	drift = index - line->next;
	line->drifts[line->drift_next] = drift;
	line->drift_next = (line->drift_next + 1U) % SOUND_LINE_DRIFTS;
	if (line->drift_count < SOUND_LINE_DRIFTS)
		line->drift_count++;

	/* The average of the runs held. */
	sum = 0;
	for (each = 0U; each < line->drift_count; each++)
		sum += line->drifts[each];

	/* Their average, which one late run does not move far. */
	average = sum / (int64_t)line->drift_count;

	/* Strayed on the average, or far at once. */
	far_off = 0;
	if (average > SOUND_LINE_DRIFT || average < -SOUND_LINE_DRIFT)
		far_off = 1;

	/* One large drift does not wait for the average. */
	if (drift > SOUND_LINE_JUMP || drift < -SOUND_LINE_JUMP)
		far_off = 1;

	/* Near enough: the run goes on where the last one ended. */
	if (!far_off)
		return line->next;

	/* The whole drift is corrected at once and measured anew. */
	line->drift_count = 0U;
	line->drift_next = 0U;
	line->corrections++;

	/* The old sound fades out to the seam, the new one in after it: where it starts, or where the old one ends when it goes back. */
	line_fade_out(line, line->end - SOUND_LINE_FADE, line->end);
	line->fade_from = index;
	if (index < line->end)
		line->fade_from = line->end;

	/* Succeeded: the run goes where its times say. */
	return index;
}

/* Fades the samples from from to to (not yet handed out) down to silence. */
static void
line_fade_out(
	struct sound_line *line,
	int64_t from,
	int64_t to)
{
	int64_t at;
	int64_t left;
	size_t slot;

	/* The samples still held, each quieter the nearer the seam. */
	for (at = from; at < to; at++) {
		if (at < line->taken || at >= line->taken + (int64_t)SOUND_LINE_FRAMES)
			continue;

		/* Scales the sample by how far it is from the seam. */
		slot = line_slot(at);
		left = to - at - 1;
		line->frames[slot * 2U] = (int16_t)((int64_t)line->frames[slot * 2U] * left / SOUND_LINE_FADE);
		line->frames[slot * 2U + 1U] = (int16_t)((int64_t)line->frames[slot * 2U + 1U] * left / SOUND_LINE_FADE);
	}
}

/* Writes a run whose first sample goes at index, leaving out what was already placed, handed out, or is too far. */
static void
line_write(
	struct sound_line *line,
	const int16_t *frames,
	uint32_t count,
	int64_t index)
{
	int64_t at;
	int64_t first;
	int64_t last;
	int64_t step;
	int32_t left;
	int32_t right;
	size_t slot;

	/* From the run's start, the line's placed end or the start of what is held, to the run's end or the ring's. */
	first = index;
	if (first < line->end)
		first = line->end;

	/* Nothing before what is held can be written. */
	if (first < line->taken)
		first = line->taken;

	/* The run's end, cut to what the ring holds. */
	last = index + (int64_t)count;
	if (last > line->taken + (int64_t)SOUND_LINE_FRAMES)
		last = line->taken + (int64_t)SOUND_LINE_FRAMES;

	/* Copies them, rising from silence after a seam. */
	for (at = first; at < last; at++) {
		slot = line_slot(at);
		left = frames[(at - index) * 2];
		right = frames[(at - index) * 2 + 1];
		step = at - line->fade_from;
		if (line->fade_from >= 0 &&
		    step >= 0 &&
		    step < SOUND_LINE_FADE) {
			left = (int32_t)((int64_t)left * step / SOUND_LINE_FADE);
			right = (int32_t)((int64_t)right * step / SOUND_LINE_FADE);
		}

		/* The ring's slot takes the sample. */
		line->frames[slot * 2U] = (int16_t)left;
		line->frames[slot * 2U + 1U] = (int16_t)right;
	}

	/* The line has come to what was written; a run with nothing written (late, or beyond the ring) moves nothing. */
	if (first < last && last > line->end)
		line->end = last;
}

/* The ring's slot of a sample. */
static size_t
line_slot(
	int64_t index)
{
	/* Only samples at or after 0 reach here. */
	return (size_t)(index % (int64_t)SOUND_LINE_FRAMES);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One source's samples laid on the recording's own line of time: stereo at
 * 48 kHz, index 0 being the first picture.  Pure: it knows no clock and no
 * socket.
 *
 * The samples of a source come in order, each run with the index its times
 * say its first sample is at.  While that index stays within 20 ms of where
 * the run before ended (on the average of the last runs), the run is put
 * right after it, so that a clock's jitter does not cut the sound.  When it
 * strays further, the run is put at its index: what is missing stays silent,
 * what is too much is left out, and the seam fades over 2 ms.
 */

#ifndef RECORDER_SOUND_LINE_H
#define RECORDER_SOUND_LINE_H

#include <stdint.h>

/* The line's rate, and the stereo samples its ring holds (2 s). */
#define SOUND_LINE_RATE		48000
#define SOUND_LINE_FRAMES	96000U

/* The drift corrected on the average (20 ms), and the one corrected at once (100 ms). */
#define SOUND_LINE_DRIFT	960
#define SOUND_LINE_JUMP		4800

/* The runs the drift is averaged over, and the samples a seam fades over (2 ms). */
#define SOUND_LINE_DRIFTS	16U
#define SOUND_LINE_FADE		96

/*
 * One source's line.  It lasts as long as the recording's sound.  taken is
 * the first sample not yet handed out; next is where the next sample goes if
 * the source goes on without a seam; end is one past the last sample written
 * into the ring (never behind taken).  drifts are the last runs' index less next.
 * fade_from is where a seam's fade-in starts (-1: none).  corrections counts
 * the seams.
 */
struct sound_line {
	int16_t frames[SOUND_LINE_FRAMES * 2U];
	int64_t taken;
	int64_t next;
	int64_t end;
	int64_t drifts[SOUND_LINE_DRIFTS];
	unsigned drift_count;
	unsigned drift_next;
	int started;
	int64_t fade_from;
	unsigned corrections;
};

/* Empties a line: nothing placed, the first run goes at its own index. */
void sound_line_start(struct sound_line *line);

/*
 * Places a run of count stereo samples whose first is at index by its times.
 * Samples before the start of the recording, before what was handed out, and
 * further than the ring from it are left out.
 */
void sound_line_put(struct sound_line *line, const int16_t *frames, uint32_t count, int64_t index);

/*
 * Adds count stereo samples from index to mix; what is missing adds nothing.
 * The line then lets everything before index + count go.  Returns how many of
 * the count the line had reached (less than count: the rest is not there
 * yet).
 */
uint32_t sound_line_take(struct sound_line *line, int64_t index, int32_t *mix, uint32_t count);

/* One past the last sample written into the line. */
int64_t sound_line_reach(const struct sound_line *line);

#endif

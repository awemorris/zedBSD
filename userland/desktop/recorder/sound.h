/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording's sound: the system's sound and the microphone, when START
 * asks for them, each from a stream of audiod's laid on the recording's line
 * of time, mixed and encoded to one AAC track of the file.  Time 0 of the
 * track is the file's, the first picture written.
 */

#ifndef RECORDER_SOUND_H
#define RECORDER_SOUND_H

#include "userland/desktop/libmedia/media-aac-encoder.h"
#include "userland/desktop/recorder/audio-source.h"
#include "userland/desktop/recorder/output.h"
#include "userland/desktop/recorder/sound-line.h"

#include <stdint.h>

/* The two sources, the file's sound and the encoder's delay. */
#define RECORD_SOUND_SOURCES	2U
#define RECORD_SOUND_CHANNELS	2U
#define RECORD_SOUND_BITRATE	128000U
#define RECORD_SOUND_DELAY	1024U

/* The most runs of samples held before the first picture (about a second). */
#define RECORD_SOUND_HELD	64U

/* One run of samples that came before the first picture, with its first sample's time. */
struct record_sound_run {
	int64_t time_ns;
	uint32_t count;
	int16_t frames[MEDIA_AAC_FRAME_SAMPLES * RECORD_SOUND_CHANNELS];
};

/*
 * One source.  asked: START wants it.  wanted: it opened at the start, so
 * its samples are waited for and it is opened again when lost.  partial: it
 * is missing from some of the file.  stream is NULL while audiod does not
 * give it, until retry_ns.  held is a ring of the runs before the first
 * picture, held_first its oldest.  overruns counts the periods its streams
 * dropped.
 */
struct record_sound_source {
	unsigned direction;
	const char *name;
	int asked;
	int wanted;
	int partial;
	struct audio_source *stream;
	struct sound_line *line;
	struct record_sound_run *held;
	unsigned held_first;
	unsigned held_count;
	uint32_t overruns;
	int64_t retry_ns;
};

/*
 * The sound of one recording; encoder is NULL when the file has none.
 * zero_ns is the time of the track's 0, known once zeroed; pictured the
 * index of the latest picture written; units the access units made.  failed
 * stops the sound after the encoder failed.
 */
struct record_sound {
	struct record_sound_source source[RECORD_SOUND_SOURCES];
	struct media_aac_encoder *encoder;
	uint8_t config[MEDIA_AAC_CONFIG_BYTES];
	int zeroed;
	int64_t zero_ns;
	int64_t pictured;
	int64_t units;
	int failed;
};

/*
 * Opens the sources START's flags ask for and, when any opens, the encoder.
 * A source that does not open is left out; with none, the file has no sound.
 */
void record_sound_open(struct record_sound *sound, uint32_t flags);

/* Fills the sound part of the file's description (nothing when there is no sound). */
void record_sound_describe(const struct record_sound *sound, struct media_writer_config *config);

/* A picture shown at time_ns was written, the file's time 0 being zero_ns. */
void record_sound_picture(struct record_sound *sound, int64_t zero_ns, int64_t time_ns);

/*
 * Takes what the sources have and writes the units that are due: all there
 * from both, or 400 ms past.  Call every 20 ms while the recording runs.
 */
void record_sound_step(struct record_sound *sound, struct record_output *output, int64_t now_ns);

/*
 * Writes the sound up to end_us on the file's times, waiting for what is
 * late, and a silent unit that brings out the encoder's delay.
 */
void record_sound_finish(struct record_sound *sound, struct record_output *output, int64_t end_us);

/* What of the sound asked for is missing (RECORD_DONE_*). */
uint32_t record_sound_flags(const struct record_sound *sound);

/* Closes the sources and the encoder. */
void record_sound_close(struct record_sound *sound);

#endif

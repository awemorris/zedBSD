/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Wave HAL for Ogg Vorbis
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 1996-2026 Awe Morris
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

#include <strato/strato.h>

#include <stdlib.h>
#include <string.h>
#include <assert.h>

#if !defined(HAL_USE_OWN_VORBIS)

#include <tremor/ivorbiscodec.h>
#include <tremor/ivorbisfile.h>

#define USE_TREMOR

/* libvorbis */
#if 0
#if defined(__llvm__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wshorten-64-to-32"
#include <vorbis/vorbisfile.h>
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#include <vorbis/vorbisfile.h>
#pragma GCC diagnostic pop
#else
#include <vorbis/vorbisfile.h>
#endif
#endif

#define SAMPLING_RATE	(44100)
#define IOSIZE		(4096)

/*
 * PCM stream with a format of 44.1kHz, 16bit, stereo
 */
struct hal_wave {
	/* Input file. */
	char *file;
	struct hal_rfile *rf;
	bool loop;
	uint32_t loop_start;
	uint32_t loop_length;
	bool monaural;

	/*
	 * Enabled when loop=true.
	 *  -1: infinite loop
	 *  0-: remaining loop count
	 */
	int times;

	/* Status. */
	bool eos;
	bool err;
	bool do_skip;
	long consumed_bytes;

	/* Vorbis object. */
	OggVorbis_File ovf;
};

/*
 * Forward declarations.
 */
static bool reopen(struct hal_wave *w, bool loop);
static size_t read_func(void *ptr, size_t size, size_t nmemb, void *datasource);
static int get_wave_samples_monaural(struct hal_wave *w, uint32_t *buf, int samples);
static int get_wave_samples_stereo(struct hal_wave *w, uint32_t *buf, int samples);
static void skip_if_needed(struct hal_wave *w, int sample_bytes);

/*
 * Create a PCM stream from a file.
 */
bool
hal_create_wave_from_file(
	const char *fname,
	bool loop,
	struct hal_wave **w)
{
	vorbis_info *vi;
	vorbis_comment *vc;
	int i;

	const char *LOOPSTART = "LOOPSTART=";
	const char *LOOPLENGTH = "LOOPLENGTH=";
	const size_t LOOPSTART_LEN = strlen(LOOPSTART);
	const size_t LOOPLENGTH_LEN = strlen(LOOPLENGTH);

#ifndef USE_TREMOR
	UNUSED_PARAMETER(OV_CALLBACKS_STREAMONLY_NOCLOSE);
	UNUSED_PARAMETER(OV_CALLBACKS_STREAMONLY);
	UNUSED_PARAMETER(OV_CALLBACKS_STREAMONLY);
	UNUSED_PARAMETER(OV_CALLBACKS_NOCLOSE);
	UNUSED_PARAMETER(OV_CALLBACKS_NOCLOSE);
	UNUSED_PARAMETER(OV_CALLBACKS_DEFAULT);
#endif

	/* Alloc a wave struct. */
	*w = malloc(sizeof(struct hal_wave));
	if (*w == NULL) {
		hal_log_out_of_memory();
		return false;
	}
	memset(*w, 0, sizeof(struct hal_wave));

	/* Save a file name. */
	(*w)->file = strdup(fname);
	if ((*w)->file == NULL) {
		hal_log_out_of_memory();
		free(*w);
		*w = NULL;
		return false;
	}

	/* Open a file. */
	if (!reopen(*w, false)) {
		*w = NULL;
		return false;
	}

	/* TODO: Check sampling rate and channel count by using ov_info(). */
	vi = ov_info(&(*w)->ovf, -1);
	if (vi == NULL) {
		free(*w);
		*w = NULL;
		return false;
	}
	(*w)->monaural = vi->channels == 1 ? true : false;

	/* Alloc a wave struct. */
	(*w)->loop = loop;
	(*w)->loop_start = 0;
	(*w)->loop_length = 0;
	(*w)->times = -1;
	(*w)->eos = false;
	(*w)->err = false;
	(*w)->do_skip = false;
	(*w)->consumed_bytes = 0;

	/* Get LOOPSTART and LOOPLENGTH. */
	vc = ov_comment(&(*w)->ovf, -1);
	if (vc != NULL) {
		for (i = 0; i < vc->comments; i++) {
			if (strncmp(vc->user_comments[i], LOOPSTART, LOOPSTART_LEN) == 0) {
				(*w)->loop = true;
				(*w)->loop_start = (uint32_t)atol(vc->user_comments[i] + LOOPSTART_LEN);
			} else if (strncmp(vc->user_comments[i], LOOPLENGTH, LOOPLENGTH_LEN) == 0) {
				(*w)->loop = true;
				(*w)->loop_length = (uint32_t)atol(vc->user_comments[i] + LOOPLENGTH_LEN);
			}
		}
	}

	/* Succeeded. */
	return true;
}

/* Reopen a file. */
static bool
reopen(
	struct hal_wave *w,
	bool loop)
{
	ov_callbacks cb;
	int err;

	if (w->rf == NULL) {
		/* Open a file input stream. */
		if (!hal_open_rfile(w->file, &w->rf)) {
			free(w->file);
			free(w);
			return false;
		}
	} else {
		hal_rewind_rfile(w->rf);
	}

	/* Open a file by a callback. */
	memset(&cb, 0, sizeof(cb));
	cb.read_func = read_func;
	cb.close_func = NULL;
	cb.seek_func = NULL;
	cb.tell_func = NULL;
	err = ov_open_callbacks(w, &w->ovf, NULL, 0, cb);
	if (err != 0) {
		hal_log_error("Audio file format error (%s).", w->file);
		free(w->file);
		free(w);
		return false;
	}

	w->do_skip = loop;
	w->consumed_bytes = 0;

	return true;
}

/* File input callback. */
static size_t
read_func(
	void *ptr,
	size_t size,
	size_t nmemb,
	void *datasource)
{
	struct hal_wave *w;	
	size_t len;

	assert(ptr != NULL);
	assert(datasource != NULL);

	w = (struct hal_wave *)datasource;

	if (!hal_read_rfile(w->rf, ptr, size * nmemb, &len))
		return 0;

	return len / size;
}

#if 0
/* File close callback. */
static int
close_func(
	void *datasource)
{
	struct hal_wave *w;

	assert(datasource != NULL);

	w = (struct hal_wave *)datasource;

	if (w->loop && w->times != -1) {
		close_rfile(w->rf);
		w->rf = NULL;
	}

	return 0;
}
#endif

/*
 * Set a loop count for a PCM stream.
 */
void
hal_set_wave_repeat_times(
	struct hal_wave *w,
	int n)
{
	assert(w != NULL);
	assert(n > 0);

	w->times = n;
}

/*
 * Destroy a PCM stream.
 */
void
hal_destroy_wave(
	struct hal_wave *w)
{
	ov_clear(&w->ovf);
	free(w->file);
	w->file = NULL;
	if (w->rf != NULL) {
		hal_close_rfile(w->rf);
		w->rf = NULL;
	}
	free(w);
}

/*
 * Check if a PCM stream reached end-of-stream.
 */
bool
hal_is_wave_eos(
	struct hal_wave *w)
{
	return w->eos;
}

/*
 * Get PCM samples from a stream.
 */
int
hal_get_wave_samples(
	struct hal_wave *w,
	uint32_t *buf,
	int samples)
{
	/* If already reached end-of-stream. */
	if (w->eos)
		return 0;

	/* Monaural case. */
	if (w->monaural)
		return get_wave_samples_monaural(w, buf, samples);

	/* Stereo case. */
	return get_wave_samples_stereo(w, buf, samples);
}

/* Get samples from a monaural stream. */
static int
get_wave_samples_monaural(
	struct hal_wave *w,
	uint32_t *buf,
	int samples)
{
	unsigned char mbuf[IOSIZE];
	long read_bytes, ret_bytes, last_ret_bytes;
	int retain, bitstream, i;
	bool loop_end;

	/* Until finish reading or reach eos. */
	retain = 0;
	last_ret_bytes = -1;
	while (retain < samples) {
		/* Skip for LOOPSTART. */
		skip_if_needed(w, 2);

		/* Decode. */
		read_bytes = (samples - retain) * 2 > IOSIZE ? IOSIZE :
			     (samples - retain) * 2;
		loop_end = false;
		if (w->loop_length > 0 &&
		    w->consumed_bytes + read_bytes >= (long)(w->loop_start + w->loop_length) * 2) {
			read_bytes = (long)(w->loop_start + w->loop_length) * 2 - w->consumed_bytes;
			loop_end = true;
		}
#ifndef USE_TREMOR
		ret_bytes = ov_read(&w->ovf, (char *)mbuf, (int)read_bytes, 0, 2, 1, &bitstream);
#else
		ret_bytes = ov_read(&w->ovf, (char *)mbuf, (int)read_bytes, &bitstream);
#endif
		if (ret_bytes == 0 || (loop_end && ret_bytes == read_bytes)) {
			/* End-of-stream. */
			if ((w->loop && (w->times == -1 || w->times > 0)) || loop_end) {
				/* Reopen. */
				if (last_ret_bytes == 0)
					return 0; 	/* Error */
				ov_clear(&w->ovf);
				if (!reopen(w, true))
					return 0;	/* Error */
				last_ret_bytes = 0;
				if (w->times != -1)
					w->times--;
			} else {
				/* Return read samples. */
				w->eos = true;
				return retain;
			}
		} else {
			w->consumed_bytes += ret_bytes;
		}

		/* Convert to stereo. */
		for (i = 0; i < ret_bytes / 2; i++) {
			buf[retain + i] = (uint32_t)(mbuf[i*2] |
						     (mbuf[i*2 + 1] << 8) |
						     (mbuf[i*2] << 16) |
						     (mbuf[i*2 + 1] << 24));
		}
		retain += (int)ret_bytes / 2;
	}

	/* Fully filled. */
	return samples;
}

/* Get samples from a stereo stream. */
static int
get_wave_samples_stereo(
	struct hal_wave *w,
	uint32_t *buf,
	int samples)
{
	long read_bytes, ret_bytes, last_ret_bytes;
	int retain, bitstream;
	bool loop_end;

	/* Until finish reading or reach eos. */
	retain = 0;
	last_ret_bytes = -1;
	while (retain < samples) {
		/* Skip for LOOPSTART. */
		skip_if_needed(w, 4);

		/* Decode. */
		read_bytes = (samples - retain) * 4;
		loop_end = false;
		if (w->loop_length > 0 &&
		    w->consumed_bytes + read_bytes >= (long)(w->loop_start + w->loop_length) * 4) {
			read_bytes = (long)(w->loop_start + w->loop_length) * 4 - w->consumed_bytes;
			loop_end = true;
		}
#ifndef USE_TREMOR
		ret_bytes = ov_read(&w->ovf, (char *)(buf + retain), (int)read_bytes, 0, 2, 1, &bitstream);
#else
		ret_bytes = ov_read(&w->ovf, (char *)(buf + retain), (int)read_bytes, &bitstream);
#endif
		if (ret_bytes == 0 || (loop_end && ret_bytes == read_bytes)) {
			/* End-of-stream. */
			if ((w->loop && (w->times == -1 || w->times > 0)) || loop_end) {
				/* Reopen. */
				if (last_ret_bytes == 0)
					return 0; 	/* Error. */
				ov_clear(&w->ovf);
				if (!reopen(w, true))
					return 0;	/* Error. */
				last_ret_bytes = 0;
				if (w->times != -1)
					w->times--;
			} else {
				/* Return read sample. */
				w->eos = true;
				return retain;
			}
		} else {
			w->consumed_bytes += ret_bytes;
		}
		retain += (int)ret_bytes / 4;
	}

	/* Fully filled. */
	return samples;
}

/* Skip for LOOPSTART. */
static void
skip_if_needed(
	struct hal_wave *w,
	int sample_bytes)
{
	uint32_t buf[1024];
	size_t remain_samples;
	size_t get_samples;
	long ret_bytes;
	int bitstream;

	if (!w->do_skip || w->loop_start == 0)
		return;

	remain_samples = w->loop_start;
	while (remain_samples > 0) {
		get_samples = remain_samples > 1024 ? 1024 : remain_samples;

#ifndef USE_TREMOR
		ret_bytes = ov_read(&w->ovf, (char *)buf, (int)get_samples * sample_bytes, 0, 2, 1, &bitstream);
#else
		ret_bytes = ov_read(&w->ovf, (char *)buf, (int)get_samples * sample_bytes, &bitstream);
#endif
		if (ret_bytes <= 0)
			break;

		remain_samples -= (size_t)(ret_bytes / sample_bytes);
	}

	w->do_skip = false;
	w->consumed_bytes = (long)w->loop_start * sample_bytes;
}

#else

#include "vorbis/vorbis.h"

#define WAVE_IO_FRAMES		(1024)
#define WAVE_EXPECTED_RATE	(44100L)

/*
 * PCM stream decoded by the tree's Vorbis decoder as 16-bit stereo frames.
 */
struct hal_wave {
	/* Input file and loop parameters. */
	char *file;
	struct hal_rfile *rf;
	bool loop;
	uint32_t loop_start;
	uint32_t loop_length;
	bool monaural;

	/*
	 * Enabled when loop=true.
	 *  -1: infinite loop
	 *  0-: remaining loop count
	 */
	int times;

	/* Playback and error status. */
	bool eos;
	bool err;
	bool do_skip;
	uint64_t consumed_frames;

	/* Active Vorbis stream handle. */
	struct strato_vorbis *vorbis;
};

static bool reopen(struct hal_wave *w, bool loop);
static size_t read_func(void *context, void *buffer, size_t size);
static int read_wave_frames(struct hal_wave *w, uint32_t *buf, int samples);
static void skip_if_needed(struct hal_wave *w);

/*
 * Creates a PCM wave stream from a Vorbis file.
 *
 * Returns true on success or false if the file cannot be opened or decoded.
 */
bool
hal_create_wave_from_file(
	const char *fname,
	bool loop,
	struct hal_wave **w)
{
	struct hal_wave *wave;
	size_t fname_len;
	int channels;
	long rate;
	unsigned idx;
	const char *comment;
	const char *loop_start_tag;
	const char *loop_length_tag;
	size_t loop_start_len;
	size_t loop_length_len;
	long parsed_val;

	loop_start_tag = "LOOPSTART=";
	loop_length_tag = "LOOPLENGTH=";
	loop_start_len = strlen(loop_start_tag);
	loop_length_len = strlen(loop_length_tag);

	/* Clears output handle before validating inputs. */
	if (w != NULL)
		*w = NULL;

	if (fname == NULL || w == NULL)
		return false;

	/* Allocates the zeroed wave descriptor. */
	wave = malloc(sizeof(struct hal_wave));
	if (wave == NULL) {
		hal_log_out_of_memory();
		return false;
	}
	memset(wave, 0, sizeof(struct hal_wave));

	/* Saves a copy of the filename for diagnostics. */
	fname_len = strlen(fname);
	wave->file = malloc(fname_len + 1U);
	if (wave->file == NULL) {
		hal_log_out_of_memory();
		free(wave);
		return false;
	}
	memcpy(wave->file, fname, fname_len + 1U);

	/* Opens the backing file and decodes Vorbis stream headers. */
	if (!reopen(wave, false)) {
		hal_destroy_wave(wave);
		return false;
	}

	/* Validates decoded channel count (mono or stereo) and sampling rate. */
	channels = strato_vorbis_channels(wave->vorbis);
	if (channels != 1 && channels != 2) {
		hal_log_error("Unsupported channel count %d (%s).", channels, wave->file);
		hal_destroy_wave(wave);
		return false;
	}
	wave->monaural = (channels == 1);

	rate = strato_vorbis_rate(wave->vorbis);
	if (rate != WAVE_EXPECTED_RATE)
		hal_log_warn("Unsupported audio sampling rate %ld Hz (%s).", rate, wave->file);

	/* Initializes playback flags and scans LOOPSTART / LOOPLENGTH tags. */
	wave->loop = loop;
	wave->loop_start = 0;
	wave->loop_length = 0;
	wave->times = -1;
	wave->eos = false;
	wave->err = false;
	wave->do_skip = false;
	wave->consumed_frames = 0;

	for (idx = 0U; ; idx++) {
		comment = strato_vorbis_comment(wave->vorbis, idx);
		if (comment == NULL)
			break;

		if (strncmp(comment, loop_start_tag, loop_start_len) == 0) {
			parsed_val = atol(comment + loop_start_len);
			if (parsed_val < 0L)
				parsed_val = 0L;
			wave->loop = true;
			wave->loop_start = (uint32_t)parsed_val;
		} else if (strncmp(comment, loop_length_tag, loop_length_len) == 0) {
			parsed_val = atol(comment + loop_length_len);
			if (parsed_val < 0L)
				parsed_val = 0L;
			wave->loop = true;
			wave->loop_length = (uint32_t)parsed_val;
		}
	}

	*w = wave;

	/* Succeeded: wave stream is ready to read PCM frames. */
	return true;
}

/*
 * Sets the repeat count for a looped PCM stream.
 */
void
hal_set_wave_repeat_times(
	struct hal_wave *w,
	int n)
{
	assert(w != NULL);
	assert(n > 0);

	/* Stores remaining loop iterations. */
	w->times = n;
}

/*
 * Destroys a PCM stream and frees its decoder, file handle, and descriptor.
 */
void
hal_destroy_wave(
	struct hal_wave *w)
{
	/* Allows NULL to be destroyed safely. */
	if (w == NULL)
		return;

	/* Closes the Vorbis decoder, file handle, and path string before freeing w. */
	if (w->vorbis != NULL) {
		strato_vorbis_close(w->vorbis);
		w->vorbis = NULL;
	}
	free(w->file);
	w->file = NULL;
	if (w->rf != NULL) {
		hal_close_rfile(w->rf);
		w->rf = NULL;
	}
	free(w);
}

/*
 * Returns whether the PCM stream has reached end-of-stream or error.
 */
bool
hal_is_wave_eos(
	struct hal_wave *w)
{
	/* Treats NULL handles as ended. */
	if (w == NULL)
		return true;

	/* Reports latched EOS status. */
	return w->eos;
}

/*
 * Decodes up to samples packed stereo frames into buf.
 *
 * Returns the number of frames written into buf.
 */
int
hal_get_wave_samples(
	struct hal_wave *w,
	uint32_t *buf,
	int samples)
{
	/* Rejects invalid handles, buffers, or already-ended streams. */
	if (w == NULL || buf == NULL || samples <= 0 || w->eos || w->vorbis == NULL)
		return 0;

	/* Decodes, packs, and handles looping into buf. */
	return read_wave_frames(w, buf, samples);
}

/* Opens the file on first call or rewinds and reopens Vorbis on loop. */
static bool
reopen(
	struct hal_wave *w,
	bool loop)
{
	int err;

	/* Releases any active Vorbis decoder before rewinding the backing file. */
	if (w->vorbis != NULL) {
		strato_vorbis_close(w->vorbis);
		w->vorbis = NULL;
	}

	/* Opens the file initially or rewinds an already-open file stream. */
	if (w->rf == NULL) {
		if (!hal_open_rfile(w->file, &w->rf)) {
			w->err = true;
			w->eos = true;
			return false;
		}
	} else {
		hal_rewind_rfile(w->rf);
	}

	/* Opens a fresh Vorbis stream without freeing w on failure. */
	err = strato_vorbis_open(read_func, w, &w->vorbis);
	if (err != 0) {
		hal_log_error("Audio file format error (%s).", w->file);
		w->err = true;
		w->eos = true;
		return false;
	}

	w->do_skip = loop;
	w->consumed_frames = 0;

	/* Succeeded: stream is positioned at the start of audio. */
	return true;
}

/* Sequential input callback bridging hal_read_rfile to strato_vorbis. */
static size_t
read_func(
	void *context,
	void *buffer,
	size_t size)
{
	struct hal_wave *w;
	size_t len;

	assert(context != NULL);
	assert(buffer != NULL);

	w = (struct hal_wave *)context;
	len = 0;

	/* Reads up to size bytes from the HAL file stream. */
	if (!hal_read_rfile(w->rf, buffer, size, &len))
		return 0;

	/* Reports bytes delivered to the Vorbis demultiplexer. */
	return len;
}

/* Decodes mono or stereo Vorbis frames, handling loops, errors, and empty loops. */
static int
read_wave_frames(
	struct hal_wave *w,
	uint32_t *buf,
	int samples)
{
	short sbuf[WAVE_IO_FRAMES * 2];
	int retain;
	long last_ret_frames;
	long req_frames;
	long ret_frames;
	long i;
	uint64_t loop_limit;
	uint16_t left_u;
	uint16_t right_u;
	bool loop_end;
	bool can_loop;

	retain = 0;
	last_ret_frames = -1L;

	/* Fills buf up to samples frames across loop boundaries until EOS or error. */
	while (retain < samples) {
		skip_if_needed(w);

		req_frames = (long)(samples - retain);
		if (req_frames > WAVE_IO_FRAMES)
			req_frames = WAVE_IO_FRAMES;

		loop_end = false;
		if (w->loop_length > 0U) {
			loop_limit = (uint64_t)w->loop_start + (uint64_t)w->loop_length;
			if (w->consumed_frames >= loop_limit) {
				req_frames = 0L;
				loop_end = true;
			} else if (w->consumed_frames + (uint64_t)req_frames >= loop_limit) {
				req_frames = (long)(loop_limit - w->consumed_frames);
				loop_end = true;
			}
		}

		if (req_frames > 0L)
			ret_frames = strato_vorbis_read_s16(w->vorbis, sbuf, req_frames);
		else
			ret_frames = 0L;

		/* Stops and marks EOS on any Vorbis decode error while returning prior frames. */
		if (ret_frames < 0L) {
			w->err = true;
			w->eos = true;
			return retain;
		}

		/* Packs decoded mono or stereo frames into 32-bit stereo output slots. */
		if (ret_frames > 0L) {
			for (i = 0L; i < ret_frames; i++) {
				if (w->monaural) {
					left_u = (uint16_t)sbuf[i];
					right_u = left_u;
				} else {
					left_u = (uint16_t)sbuf[i * 2L];
					right_u = (uint16_t)sbuf[i * 2L + 1L];
				}
				buf[retain + (int)i] = (uint32_t)left_u | ((uint32_t)right_u << 16);
			}
			retain += (int)ret_frames;
			w->consumed_frames += (uint64_t)ret_frames;
		}

		/* Handles end-of-stream or configured loop_length endpoint. */
		if (ret_frames == 0L || (loop_end && ret_frames == req_frames)) {
			can_loop = false;
			if (loop_end)
				can_loop = true;
			else if (w->loop && (w->times == -1 || w->times > 0))
				can_loop = true;

			if (can_loop) {
				/* Aborts an empty loop that yields zero frames after reopening. */
				if (ret_frames == 0L && last_ret_frames == 0L) {
					w->err = true;
					w->eos = true;
					return retain;
				}

				if (!reopen(w, true))
					return retain;

				last_ret_frames = ret_frames;
				if (w->times != -1)
					w->times--;
			} else {
				w->eos = true;
				return retain;
			}
		} else {
			last_ret_frames = ret_frames;
		}
	}

	/* Succeeded: filled all requested samples. */
	return samples;
}

/* Discards loop_start leading frames after a loop reopen. */
static void
skip_if_needed(
	struct hal_wave *w)
{
	short sbuf[WAVE_IO_FRAMES * 2];
	uint64_t remain_frames;
	uint64_t get_frames;
	long ret_frames;

	/* Skips only immediately after a loop reopen when LOOPSTART is nonzero. */
	if (!w->do_skip || w->loop_start == 0U)
		return;

	remain_frames = (uint64_t)w->loop_start;
	while (remain_frames > 0U) {
		get_frames = remain_frames > (uint64_t)WAVE_IO_FRAMES ?
			     (uint64_t)WAVE_IO_FRAMES : remain_frames;
		ret_frames = strato_vorbis_read_s16(w->vorbis, sbuf, (long)get_frames);
		if (ret_frames <= 0L)
			break;

		remain_frames -= (uint64_t)ret_frames;
	}

	w->do_skip = false;
	w->consumed_frames = (uint64_t)w->loop_start;
}

#endif /* !defined(HAL_USE_OWN_VORBIS) */

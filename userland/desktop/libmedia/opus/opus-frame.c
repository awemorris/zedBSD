/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One Opus frame after another (RFC 6716 4.5).  A frame is coded by SILK, by
 * CELT or by both; where the mode changes, a short extra CELT frame inside
 * the frame (redundancy) or a filled-in piece of the sound before smooths the
 * change.  A frame that is empty, or a packet that is broken, is filled in
 * from the sound made before.
 */

#include "opus-frame.h"

#include "opus-celt.h"
#include "opus-packet.h"
#include "opus-range.h"
#include "opus-silk.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The mode of the frame before, when there was none. */
#define OPUS_FRAME_NONE		3U

/* The samples of 2.5 and 5 ms at 48 kHz. */
#define OPUS_FRAME_EIGHTH	120U
#define OPUS_FRAME_FIVE		240U

/* The longest CELT frame, 20 ms. */
#define OPUS_FRAME_CELT_MOST	960U

/* The samples kept for filling in: 40 ms. */
#define OPUS_FRAME_HISTORY	1920U

/* The samples over which the filled-in sound dies away: 60 ms. */
#define OPUS_FRAME_FADE		2880U

/* The periods tried for filling in, in steps of 4 samples: 2.5 to 20 ms. */
#define OPUS_FRAME_LAG_LEAST	30U
#define OPUS_FRAME_LAG_MOST	240U

/* The period taken when the sound shows none, in the same steps: 10 ms. */
#define OPUS_FRAME_LAG_DEFAULT	120U

/* The samples of the sound made four times coarser, and of its last 10 ms. */
#define OPUS_FRAME_COARSE	480U
#define OPUS_FRAME_WINDOW	120U

/* The least energy of the last 10 ms that can show a period. */
#define OPUS_FRAME_QUIET	1.0e-6f

/*
 * The last band a frame codes, by its bandwidth: 4, 6, 8, 12 and 20 kHz.
 * Medium-band SILK's extra CELT frame is wideband.
 *
 * Values referenced: RFC 6716 section 4.3, Table 55, and section 4.5.1.4
 */
static const unsigned opus_frame_ends[5] = { 13U, 17U, 17U, 19U, 21U };

/*
 * The sound rate of SILK by the bandwidth of a SILK-only frame.
 *
 * Values referenced: RFC 6716 section 2, Table 1
 */
static const unsigned opus_frame_rates[3] = { 8000U, 12000U, 16000U };

/*
 * The extra CELT frame that a SILK-only or hybrid frame may carry: present,
 * whether it belongs at the frame's beginning, its bytes, and the final state
 * of its own range decoder (0 without one).
 */
struct opus_redundancy {
	int present;
	int beginning;
	const unsigned char *data;
	size_t size;
	uint32_t range;
};

/*
 * A decoder: the two layers, the mode of the frame before and whether it
 * ended with an extra CELT frame, what filling in needs (the last 40 ms of
 * sound, the period being repeated and how far into the loss it is), and the
 * room of one frame's work.  heard is 1 once a frame was decoded.
 */
struct media_opus {
	struct media_opus_silk *silk;
	struct media_opus_celt *celt;
	struct media_opus_packet packet;
	unsigned mode;
	int last_tail;
	int heard;
	size_t lost;
	size_t period;
	float history[OPUS_FRAME_HISTORY * 2U];
	float repeat[OPUS_FRAME_HISTORY * 2U];
	float layer[OPUS_FRAME_CELT_MOST * 2U];
	float redundant[OPUS_FRAME_FIVE * 2U];
	float bridge[OPUS_FRAME_FIVE * 2U];
};

static void opus_frame_decode(struct media_opus *opus, const unsigned char *data, size_t size, float *stereo, uint32_t *range);
static size_t opus_frame_redundancy(struct media_opus_range *coder, unsigned mode, const unsigned char *data, size_t size, struct opus_redundancy *redundancy);
static void opus_frame_extra(struct media_opus *opus, struct opus_redundancy *redundancy);
static void opus_frame_celt(struct media_opus *opus, struct media_opus_range *coder, size_t size, float *stereo);
static unsigned opus_frame_shift(size_t samples);
static void opus_frame_fade(float *out, const float *old, const float *fresh);
static void opus_frame_conceal(struct media_opus *opus, float *stereo, size_t samples);
static void opus_frame_bridge(struct media_opus *opus);
static size_t opus_frame_period(const float *history);
static void opus_frame_repeat(const float *source, size_t period, size_t start, float *stereo, size_t samples);
static void opus_frame_remember(struct media_opus *opus, const float *stereo, size_t samples);

/*
 * Makes a decoder.
 */
int
media_opus_create(
	struct media_opus **opus)
{
	struct media_opus *made;
	int error;

	/* Makes the decoder's memory, cleared; a refused one gives none. */
	*opus = NULL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The two layers. */
	error = media_opus_silk_create(&made->silk);
	if (error == 0)
		error = media_opus_celt_create(&made->celt);

	/* A layer that was not made leaves nothing behind. */
	if (error != 0) {
		media_opus_free(made);
		return error;
	}

	/* Starts the decoder before the first frame and hands it out. */
	media_opus_reset(made);
	*opus = made;

	/* Succeeded: the decoder starts a stream. */
	return 0;
}

/*
 * Gives back a decoder.
 */
void
media_opus_free(
	struct media_opus *opus)
{
	/* NULL is allowed. */
	if (opus == NULL)
		return;

	/* Gives back both layers and the decoder. */
	media_opus_silk_free(opus->silk);
	media_opus_celt_free(opus->celt);
	free(opus);
}

/*
 * Puts the decoder at the start of a stream.
 */
void
media_opus_reset(
	struct media_opus *opus)
{
	/* Starts both layers over and forgets the sound before. */
	media_opus_silk_reset(opus->silk);
	media_opus_celt_reset(opus->celt);
	opus->mode = OPUS_FRAME_NONE;
	opus->last_tail = 0;
	opus->heard = 0;
	opus->lost = 0;
	opus->period = 0;
	memset(opus->history, 0, sizeof(opus->history));
}

/*
 * Decodes one packet.
 *
 * Procedure referenced: RFC 6716 sections 3.4 and 4.4
 */
int
media_opus_decode(
	struct media_opus *opus,
	const unsigned char *data,
	size_t size,
	float *stereo,
	size_t *samples,
	uint32_t *range)
{
	struct media_opus_packet packet;
	int error;

	/* Nothing is decoded yet. */
	*samples = 0;
	if (range != NULL)
		*range = 0;

	/* A broken packet is filled in for the time it was to last. */
	error = media_opus_packet_read(data, size, &packet);
	if (error != 0) {
		if (packet.samples_total == 0U)
			return error;

		/* Fills the packet's time, which no extra frame follows. */
		media_opus_fill(opus, stereo, packet.samples_total);
		*samples = packet.samples_total;

		/* Succeeded: the packet's time is filled. */
		return 0;
	}

	/* The frames of the packet. */
	media_opus_decode_split(opus, data, &packet, stereo, range);
	*samples = packet.samples_total;

	/* Succeeded: the packet's sound. */
	return 0;
}

/*
 * Decodes the frames of a packet already split from data.
 *
 * Procedure referenced: RFC 6716 section 4.4
 */
void
media_opus_decode_split(
	struct media_opus *opus,
	const unsigned char *data,
	const struct media_opus_packet *packet,
	float *stereo,
	uint32_t *range)
{
	uint32_t last;
	size_t at;
	unsigned frame;

	/* The frame decoder reads the packet it works on from the decoder. */
	opus->packet = *packet;

	/* The frames one after another. */
	at = 0;
	last = 0;
	for (frame = 0; frame < opus->packet.count; frame++) {
		opus_frame_decode(opus, data + opus->packet.offset[frame], opus->packet.length[frame], stereo + 2U * at, &last);
		at += opus->packet.samples;
	}

	/* Reports the last frame's final range. */
	if (range != NULL)
		*range = last;
}

/*
 * Fills in a lost or broken packet from the sound before it.
 *
 * Procedure referenced: RFC 6716 section 3.4
 */
void
media_opus_fill(
	struct media_opus *opus,
	float *stereo,
	size_t samples)
{
	/* The sound before is carried on, and no extra frame follows it. */
	opus_frame_conceal(opus, stereo, samples);
	opus->last_tail = 0;
}

/*
 * Decodes one frame of the packet in opus->packet into stereo, and gives its
 * final range.
 *
 * Procedure referenced: RFC 6716 sections 4.5.1 to 4.5.3
 */
static void
opus_frame_decode(
	struct media_opus *opus,
	const unsigned char *data,
	size_t size,
	float *stereo,
	uint32_t *range)
{
	const struct media_opus_packet *packet;
	struct media_opus_range coder;
	struct opus_redundancy redundancy;
	size_t bytes;
	size_t samples;
	size_t tail;
	size_t index;
	unsigned mode;
	unsigned milliseconds;
	unsigned rate;
	int bridge;

	/* Takes the packet's description and what its frame is. */
	packet = &opus->packet;
	samples = packet->samples;
	mode = packet->mode;

	/* An empty frame is filled in, and no layer's state changes. */
	if (size <= 1U) {
		opus_frame_conceal(opus, stereo, samples);
		opus->last_tail = 0;
		*range = 0;
		return;
	}

	/* The SILK layer and the extra CELT frame that follows it. */
	memset(&redundancy, 0, sizeof(redundancy));
	bytes = size;
	media_opus_range_start(&coder, data, size);
	if (mode != MEDIA_OPUS_CELT) {
		if (opus->mode == MEDIA_OPUS_CELT)
			media_opus_silk_reset(opus->silk);

		/* A SILK-only frame has its bandwidth's rate, a hybrid one 16 kHz. */
		rate = 16000U;
		if (mode == MEDIA_OPUS_SILK)
			rate = opus_frame_rates[packet->bandwidth];

		/* Reads and makes SILK's sound, then finds the extra frame after it. */
		milliseconds = (unsigned)(samples / 48U);
		media_opus_silk_decode(opus->silk, &coder, rate, packet->channels, milliseconds, stereo);
		bytes = opus_frame_redundancy(&coder, mode, data, size, &redundancy);
	}

	/* A change of mode without an extra frame is bridged with sound made from the past. */
	bridge = 0;
	if (opus->mode != OPUS_FRAME_NONE && !redundancy.present) {
		if (mode == MEDIA_OPUS_CELT &&
		    opus->mode != MEDIA_OPUS_CELT &&
		    !opus->last_tail)
			bridge = 1;

		/* A change into SILK or hybrid from CELT is bridged too. */
		if (mode != MEDIA_OPUS_CELT && opus->mode == MEDIA_OPUS_CELT)
			bridge = 1;
	}

	/* Makes the bridge from the past before the layers change. */
	if (bridge)
		opus_frame_bridge(opus);

	/* An extra frame at the beginning continues the CELT layer of the frame before. */
	if (redundancy.present && redundancy.beginning)
		opus_frame_extra(opus, &redundancy);

	/* The CELT layer, or the tail of a hybrid frame's that dies away after it. */
	if (mode != MEDIA_OPUS_SILK) {
		if (opus->mode != OPUS_FRAME_NONE &&
		    opus->mode != mode &&
		    !opus->last_tail)
			media_opus_celt_reset(opus->celt);

		/* Decodes the CELT layer. */
		opus_frame_celt(opus, &coder, bytes, stereo);
	} else if (opus->mode == MEDIA_OPUS_HYBRID &&
	    !(redundancy.present &&
	      redundancy.beginning &&
	      opus->last_tail)) {
		media_opus_celt_silence(opus->celt, 0, opus->layer);
		for (index = 0; index < 2U * OPUS_FRAME_EIGHTH; index++)
			stereo[index] += opus->layer[index];
	}

	/* The range decoder's final state is the frame's. */
	*range = coder.range;

	/* An extra frame at the end leads into the next frame's CELT. */
	if (redundancy.present && !redundancy.beginning) {
		media_opus_celt_reset(opus->celt);
		opus_frame_extra(opus, &redundancy);
		tail = samples - OPUS_FRAME_EIGHTH;
		opus_frame_fade(stereo + 2U * tail, stereo + 2U * tail, opus->redundant + 2U * OPUS_FRAME_EIGHTH);
	}

	/* An extra frame at the beginning is heard first, then fades into the frame. */
	if (redundancy.present && redundancy.beginning) {
		memcpy(stereo, opus->redundant, 2U * OPUS_FRAME_EIGHTH * sizeof(stereo[0]));
		opus_frame_fade(stereo + 2U * OPUS_FRAME_EIGHTH, opus->redundant + 2U * OPUS_FRAME_EIGHTH, stereo + 2U * OPUS_FRAME_EIGHTH);
	}

	/* The bridge: heard first and then faded out, or only faded out in the shortest frame. */
	if (bridge) {
		if (samples > OPUS_FRAME_EIGHTH) {
			memcpy(stereo, opus->bridge, 2U * OPUS_FRAME_EIGHTH * sizeof(stereo[0]));
			opus_frame_fade(stereo + 2U * OPUS_FRAME_EIGHTH, opus->bridge + 2U * OPUS_FRAME_EIGHTH, stereo + 2U * OPUS_FRAME_EIGHTH);
		} else {
			opus_frame_fade(stereo, opus->bridge, stereo);
		}
	}

	/* The range, and what the next frame needs to know. */
	*range ^= redundancy.range;
	if (bytes <= 1U)
		*range = 0;

	/* The mode, the loss and the sound heard are what the next frame looks at. */
	opus->mode = mode;
	opus->last_tail = 0;
	if (redundancy.present && !redundancy.beginning)
		opus->last_tail = 1;

	/* A frame was decoded, so no loss is in progress. */
	opus->lost = 0;
	opus->heard = 1;
	opus_frame_remember(opus, stereo, samples);
}

/*
 * Reads whether a SILK-only or hybrid frame carries an extra CELT frame, where
 * it belongs and how long it is, and takes its bytes off the end of the frame.
 * Returns the bytes left to the frame, 0 for a broken one.
 *
 * Procedure referenced: RFC 6716 sections 4.5.1.1 to 4.5.1.3
 */
static size_t
opus_frame_redundancy(
	struct media_opus_range *coder,
	unsigned mode,
	const unsigned char *data,
	size_t size,
	struct opus_redundancy *redundancy)
{
	int32_t bytes;
	int32_t count;
	int32_t tell;
	int present;

	/* Whether there is one: implied by the room in a SILK frame, a rare bit in a hybrid one. */
	bytes = (int32_t)size;
	tell = media_opus_range_tell(coder);
	present = 0;
	if (mode == MEDIA_OPUS_SILK) {
		if (tell + 17 <= 8 * bytes)
			present = 1;
	} else if (tell + 37 <= 8 * bytes) {
		present = media_opus_range_bit(coder, 12U);
	}

	/* Without one the whole frame is left. */
	if (!present)
		return size;

	/* Where it goes, and how many bytes it takes. */
	redundancy->beginning = media_opus_range_bit(coder, 1U);
	if (mode == MEDIA_OPUS_HYBRID) {
		count = (int32_t)media_opus_range_uniform(coder, 256U) + 2;
	} else {
		tell = media_opus_range_tell(coder);
		count = bytes - (tell + 7) / 8;
	}

	/* A length that does not fit is damage: no extra frame, and nothing left for CELT. */
	tell = media_opus_range_tell(coder);
	if (count > bytes || 8 * (bytes - count) < tell) {
		media_opus_range_shorten(coder, 0);
		return 0;
	}

	/* The extra frame's bytes are the last of the frame's, and the range decoder ends before them. */
	bytes -= count;
	redundancy->present = 1;
	redundancy->data = data + bytes;
	redundancy->size = (size_t)count;
	media_opus_range_shorten(coder, (size_t)bytes);

	/* Succeeded: what is left is the frame's. */
	return (size_t)bytes;
}

/*
 * Decodes the extra CELT frame, 5 ms of every band of the frame's bandwidth,
 * with a range decoder of its own.
 *
 * Procedure referenced: RFC 6716 section 4.5.1.4
 */
static void
opus_frame_extra(
	struct media_opus *opus,
	struct opus_redundancy *redundancy)
{
	const struct media_opus_packet *packet;
	struct media_opus_range coder;
	unsigned end;

	/* Takes the last band of the packet's bandwidth. */
	packet = &opus->packet;
	end = opus_frame_ends[packet->bandwidth];
	media_opus_range_start(&coder, redundancy->data, redundancy->size);
	media_opus_celt_decode(opus->celt, &coder, redundancy->size, 1U, packet->channels, 0U, end, opus->redundant);
	redundancy->range = coder.range;
}

/*
 * Decodes the frame's CELT layer: alone into stereo, or in a hybrid frame the
 * bands from 17 up, added to SILK's sound.
 */
static void
opus_frame_celt(
	struct media_opus *opus,
	struct media_opus_range *coder,
	size_t size,
	float *stereo)
{
	const struct media_opus_packet *packet;
	size_t index;
	unsigned shift;
	unsigned end;

	/* Takes the frame's size and the bands it codes. */
	packet = &opus->packet;
	shift = opus_frame_shift(packet->samples);
	end = opus_frame_ends[packet->bandwidth];

	/* A CELT-only frame is the whole sound. */
	if (packet->mode == MEDIA_OPUS_CELT) {
		media_opus_celt_decode(opus->celt, coder, size, shift, packet->channels, 0U, end, stereo);
		return;
	}

	/* SILK's sound and CELT's high bands together. */
	media_opus_celt_decode(opus->celt, coder, size, shift, packet->channels, 17U, end, opus->layer);
	for (index = 0; index < 2U * packet->samples; index++)
		stereo[index] += opus->layer[index];
}

/* Gives a CELT frame's length as the shift of its 120 samples. */
static unsigned
opus_frame_shift(
	size_t samples)
{
	unsigned shift;

	/* 120, 240, 480 or 960 samples. */
	for (shift = 0; shift < 3U; shift++) {
		if (((size_t)OPUS_FRAME_EIGHTH << shift) >= samples)
			break;
	}

	/* Reports the shift. */
	return shift;
}

/*
 * Fades 2.5 ms from old into fresh with the square of CELT's window; out may
 * be either.
 *
 * Procedure referenced: RFC 6716 section 4.5.1.4
 */
static void
opus_frame_fade(
	float *out,
	const float *old,
	const float *fresh)
{
	const float *window;
	float rise;
	size_t index;
	size_t sample;

	/* Takes CELT's window and weighs the two by its square. */
	window = media_opus_celt_window();
	for (index = 0; index < 2U * OPUS_FRAME_EIGHTH; index++) {
		sample = index / 2U;
		rise = window[sample] * window[sample];
		out[index] = rise * fresh[index] + (1.0f - rise) * old[index];
	}
}

/*
 * Fills samples of a lost frame: the last period of the sound before the loss,
 * repeated and fading to silence after 60 ms.
 */
static void
opus_frame_conceal(
	struct media_opus *opus,
	float *stereo,
	size_t samples)
{
	/* Nothing was heard yet. */
	if (!opus->heard) {
		memset(stereo, 0, 2U * samples * sizeof(stereo[0]));
		opus_frame_remember(opus, stereo, samples);
		return;
	}

	/* The loss begins: find the period and keep the last of it. */
	if (opus->lost == 0U) {
		opus->period = opus_frame_period(opus->history);
		memcpy(opus->repeat, opus->history + 2U * (OPUS_FRAME_HISTORY - opus->period), 2U * opus->period * sizeof(opus->repeat[0]));
	}

	/* Repeats the period, fading. */
	opus_frame_repeat(opus->repeat, opus->period, opus->lost, stereo, samples);

	/* The place within the loss; past the fade everything is silent. */
	opus->lost += samples;
	if (opus->lost > OPUS_FRAME_FADE)
		opus->lost = OPUS_FRAME_FADE;

	/* The filled sound is now the past. */
	opus_frame_remember(opus, stereo, samples);
}

/*
 * Makes the 5 ms that bridge a change of mode, the same way as a loss would
 * but leaving the loss's own state alone.
 */
static void
opus_frame_bridge(
	struct media_opus *opus)
{
	const float *source;
	size_t period;

	/* The loss goes on from where it is. */
	if (opus->lost != 0U) {
		opus_frame_repeat(opus->repeat, opus->period, opus->lost, opus->bridge, OPUS_FRAME_FIVE);
		return;
	}

	/* The last period of what was heard. */
	period = opus_frame_period(opus->history);
	source = opus->history + 2U * (OPUS_FRAME_HISTORY - period);
	opus_frame_repeat(source, period, 0U, opus->bridge, OPUS_FRAME_FIVE);
}

/*
 * Finds the period of the end of the history: the lag, in steps of 4 samples,
 * whose shifted copy of the last 10 ms matches it best.
 */
static size_t
opus_frame_period(
	const float *history)
{
	float coarse[OPUS_FRAME_COARSE];
	const float *last;
	const float *earlier;
	float energy;
	float cross;
	float other;
	float match;
	float best;
	float norm;
	size_t index;
	size_t lag;
	size_t chosen;

	/* The two channels added, every fourth sample, the last one included. */
	for (index = 0; index < OPUS_FRAME_COARSE; index++)
		coarse[index] = history[2U * (4U * index + 3U)] + history[2U * (4U * index + 3U) + 1U];

	/* The energy of the last 10 ms; a silent end has no period. */
	last = coarse + OPUS_FRAME_COARSE - OPUS_FRAME_WINDOW;
	energy = 0.0f;
	for (index = 0; index < OPUS_FRAME_WINDOW; index++)
		energy += last[index] * last[index];

	/* A silent end takes the default period. */
	chosen = OPUS_FRAME_LAG_DEFAULT;
	if (energy < OPUS_FRAME_QUIET)
		return 4U * chosen;

	/* The best normalized match, the shortest of equals. */
	best = 0.0f;
	for (lag = OPUS_FRAME_LAG_LEAST; lag <= OPUS_FRAME_LAG_MOST; lag++) {
		earlier = last - lag;
		cross = 0.0f;
		other = 0.0f;
		for (index = 0; index < OPUS_FRAME_WINDOW; index++) {
			cross += last[index] * earlier[index];
			other += earlier[index] * earlier[index];
		}

		/* Scales the match by the two energies. */
		norm = sqrtf(energy * other + 1.0e-9f);
		match = cross / norm;
		if (match > best) {
			best = match;
			chosen = lag;
		}
	}

	/* Reports the lag in samples. */
	return 4U * chosen;
}

/*
 * Writes samples of the repeated period starting start samples into the loss,
 * each scaled down the further it is into the loss.
 */
static void
opus_frame_repeat(
	const float *source,
	size_t period,
	size_t start,
	float *stereo,
	size_t samples)
{
	float gain;
	size_t index;
	size_t position;
	size_t place;

	/* Copies the period, fading with the place in the loss. */
	for (index = 0; index < samples; index++) {
		position = start + index;
		gain = 0.0f;
		if (position < OPUS_FRAME_FADE)
			gain = 1.0f - (float)position / (float)OPUS_FRAME_FADE;

		/* Takes the sample's place within the period. */
		place = position % period;
		stereo[2U * index] = gain * source[2U * place];
		stereo[2U * index + 1U] = gain * source[2U * place + 1U];
	}
}

/* Keeps the last 40 ms of the sound given. */
static void
opus_frame_remember(
	struct media_opus *opus,
	const float *stereo,
	size_t samples)
{
	size_t kept;

	/* A long frame holds them all. */
	if (samples >= OPUS_FRAME_HISTORY) {
		memcpy(opus->history, stereo + 2U * (samples - OPUS_FRAME_HISTORY), sizeof(opus->history));
		return;
	}

	/* The older sound moves down to make room. */
	kept = OPUS_FRAME_HISTORY - samples;
	memmove(opus->history, opus->history + 2U * samples, 2U * kept * sizeof(opus->history[0]));
	memcpy(opus->history + 2U * kept, stereo, 2U * samples * sizeof(opus->history[0]));
}

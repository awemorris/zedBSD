/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoding of decodeAudioData (decode.h).
 *
 * The file's bytes are read where they are by mediafile.  The packets of its
 * first sound track go to a decoder of libmedia, which gives the sound as
 * 16-bit stereo at the rate asked for; it is turned into floats that grow as
 * it comes, the left side alone for a mono track.  A file that stops being
 * readable or decodable part of the way through gives what came before, and
 * only one that gives no frame at all is refused.
 */

#include "webaudio/decode.h"

#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/mediafile/mediafile.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The rates libmedia converts to (media_decoder_sound). */
#define DECODE_RATE_LEAST	8000U
#define DECODE_RATE_MOST	192000U

/* The frames taken from the decoder at once. */
#define DECODE_PIECE		4096U

/* The frames each channel has room for when it first grows. */
#define DECODE_ROOM_FIRST	16384U

/* The bytes of the file, which mediafile reads where they are. */
struct decode_memory {
	const unsigned char *bytes;
	size_t length;
};

/*
 * One decoding: the rate asked of libmedia, the channels kept and the most
 * frames of each, the frames so far and the room for them, the piece taken
 * from the decoder, and whether the decoder has said it cannot go on.
 */
struct decode_run {
	const int *stop;
	uint32_t rate;
	uint32_t channels;
	size_t most;
	size_t frames;
	size_t room;
	float *samples[2];
	int16_t *piece;
	int over;
};

static int decode_read_at(void *context, uint64_t offset, void *data, size_t size);
static uint32_t decode_rate(double rate, double *kept);
static int decode_track(struct media_file *file, unsigned *index);
static int decode_packets(struct decode_run *run, struct media_file *file, struct media_decoder *decoder, unsigned index);
static int decode_feed(struct decode_run *run, struct media_decoder *decoder, const struct media_packet *packet);
static int decode_drain(struct decode_run *run, struct media_decoder *decoder);
static int decode_append(struct decode_run *run, size_t count);
static int decode_grow(struct decode_run *run, size_t needed);
static int decode_stopped(const struct decode_run *run);
static int decode_publish(const struct decode_run *run, double rate, struct webaudio_buffer **buffer);

/*
 * Decodes the first sound track of a file into a buffer: 0, EINVAL, EFBIG,
 * ENOMEM or ECANCELED.
 */
int
webaudio_decode(
	const unsigned char *bytes,
	size_t length,
	double rate,
	const int *stop,
	struct webaudio_buffer **buffer)
{
	struct decode_memory memory;
	struct media_source source;
	struct media_file *file;
	struct media_decoder *decoder;
	const struct media_track *track;
	struct decode_run run;
	double kept;
	double expected;
	unsigned index;
	int found;
	int error;

	/* Nothing is held yet. */
	*buffer = NULL;
	file = NULL;
	decoder = NULL;
	memset(&run, 0, sizeof(run));
	run.stop = stop;
	run.rate = decode_rate(rate, &kept);

	/* Reads the container where the bytes are; one it does not know is refused. */
	memory.bytes = bytes;
	memory.length = length;
	memset(&source, 0, sizeof(source));
	source.read_at = decode_read_at;
	source.size = length;
	source.context = &memory;
	error = media_file_open_source(&source, &file);
	if (error != 0) {
		if (error == ENOMEM)
			return ENOMEM;
		return EINVAL;
	}

	/* The first sound track, whose channels set how many are kept. */
	found = decode_track(file, &index);
	if (!found) {
		error = EINVAL;
		goto out;
	}
	track = media_file_track(file, index);
	run.channels = 2U;
	if (track->channels == 1U)
		run.channels = 1U;
	run.most = (size_t)WEBAUDIO_DECODE_BYTES_MAX / sizeof(float) / run.channels;

	/* One that says it lasts far longer than a buffer may be is refused before it is decoded that far. */
	expected = (double)track->duration_us / 1.0e6 * (double)run.rate;
	if (expected > (double)run.most * 2.0) {
		error = EFBIG;
		goto out;
	}

	/* Its decoder; a codec libmedia has none of is refused. */
	error = media_decoder_open(track, &decoder);
	if (error != 0) {
		if (error != ENOMEM)
			error = EINVAL;
		goto out;
	}

	/* The piece the decoder's sound is taken through. */
	run.piece = malloc((size_t)DECODE_PIECE * 2U * sizeof(run.piece[0]));
	if (run.piece == NULL) {
		error = ENOMEM;
		goto out;
	}

	/* Decodes the track and then drains what the decoder holds. */
	error = decode_packets(&run, file, decoder, index);
	if (error != 0)
		goto out;

	/* Nothing in it is as much a failure as a file not known. */
	if (run.frames == 0U) {
		error = EINVAL;
		goto out;
	}

	/* The buffer the script is given. */
	error = decode_publish(&run, kept, buffer);

out:
	free(run.piece);
	free(run.samples[0]);
	free(run.samples[1]);
	media_decoder_close(decoder);
	media_file_close(file);

	/* Succeeded or failed, as error says. */
	return error;
}

/* Copies bytes of the file, all of them, refusing what lies past its end. */
static int
decode_read_at(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	const struct decode_memory *memory;

	/* Past the end. */
	memory = context;
	if (offset > memory->length || size > memory->length - (size_t)offset)
		return EINVAL;

	/* Succeeded: the bytes. */
	if (size != 0U)
		memcpy(data, memory->bytes + offset, size);
	return 0;
}

/*
 * The rate libmedia is asked for, the whole number nearest the context's
 * within what it converts to; kept is the rate the buffer says it has.
 */
static uint32_t
decode_rate(
	double rate,
	double *kept)
{
	double nearest;

	/* A context outside what libmedia converts to gets the nearest it does, and the buffer says so. */
	if (!(rate >= (double)DECODE_RATE_LEAST)) {
		*kept = (double)DECODE_RATE_LEAST;
		return DECODE_RATE_LEAST;
	}
	if (rate > (double)DECODE_RATE_MOST) {
		*kept = (double)DECODE_RATE_MOST;
		return DECODE_RATE_MOST;
	}

	/* Succeeded: the context's own rate, converted to as a whole number. */
	*kept = rate;
	nearest = floor(rate + 0.5);
	return (uint32_t)nearest;
}

/* Finds the first sound track of a file: 1 with its index, or 0. */
static int
decode_track(
	struct media_file *file,
	unsigned *index)
{
	const struct media_track *track;
	unsigned count;
	unsigned i;

	/* Each track in the file's order. */
	count = media_file_track_count(file);
	for (i = 0; i < count; i++) {
		track = media_file_track(file, i);
		if (track != NULL && track->kind == MEDIA_TRACK_AUDIO) {
			*index = i;
			return 1;
		}
	}

	/* No sound in it. */
	return 0;
}

/*
 * Gives the decoder the track's packets and then the end, taking the sound as
 * it comes: 0, or ENOMEM, EFBIG or ECANCELED.
 */
static int
decode_packets(
	struct decode_run *run,
	struct media_file *file,
	struct media_decoder *decoder,
	unsigned index)
{
	struct media_packet packet;
	int stopped;
	int status;
	int error;

	/* Each packet of the track; a file that cannot be read further ends here. */
	while (!run->over) {
		stopped = decode_stopped(run);
		if (stopped)
			return ECANCELED;
		status = media_file_read(file, &packet);
		if (status == ENOMEM)
			return ENOMEM;
		if (status != 0)
			break;
		if (packet.track != index)
			continue;
		error = decode_feed(run, decoder, &packet);
		if (error != 0)
			return error;
	}

	/* The end, which makes the decoder give what it still holds. */
	if (!run->over) {
		error = decode_feed(run, decoder, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: all that could be decoded. */
	return 0;
}

/*
 * Gives the decoder a packet (NULL for the end) and takes its sound.  A
 * packet the decoder cannot take ends the decoding (run->over), with what
 * came before.  Returns 0, or ENOMEM, EFBIG or ECANCELED.
 */
static int
decode_feed(
	struct decode_run *run,
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	int status;
	int error;

	/* A full decoder gives its sound first, then takes the packet. */
	status = media_decoder_send(decoder, packet);
	if (status == EAGAIN) {
		error = decode_drain(run, decoder);
		if (error != 0)
			return error;
		status = media_decoder_send(decoder, packet);
	}
	if (status == ENOMEM)
		return ENOMEM;
	if (status != 0) {
		run->over = 1;
		return 0;
	}

	/* What the packet gives. */
	error = decode_drain(run, decoder);
	if (error != 0)
		return error;

	/* Succeeded: the packet is taken. */
	return 0;
}

/* Takes every block of sound the decoder has ready: 0, or ENOMEM, EFBIG or ECANCELED. */
static int
decode_drain(
	struct decode_run *run,
	struct media_decoder *decoder)
{
	int64_t time_us;
	size_t count;
	int received;
	int stopped;
	int error;

	/* Each block, until the decoder wants another packet or cannot go on. */
	for (;;) {
		stopped = decode_stopped(run);
		if (stopped)
			return ECANCELED;
		received = media_decoder_receive(decoder, &time_us);
		if (received == -ENOMEM)
			return ENOMEM;
		if (received < 0) {
			run->over = 1;
			return 0;
		}
		if (received == 0)
			break;

		/* The block's sound, a piece at a time. */
		for (;;) {
			count = media_decoder_sound(decoder, run->piece, DECODE_PIECE, run->rate);
			if (count == 0U)
				break;
			error = decode_append(run, count);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: all that was ready. */
	return 0;
}

/* Adds a piece of 16-bit stereo to the channels as floats: 0, ENOMEM or EFBIG. */
static int
decode_append(
	struct decode_run *run,
	size_t count)
{
	uint32_t channel;
	size_t frame;
	int error;

	/* Room for it, within the most a buffer may be. */
	if (count > run->most - run->frames)
		return EFBIG;
	error = decode_grow(run, run->frames + count);
	if (error != 0)
		return error;

	/* Each channel from its side of the stereo. */
	for (channel = 0; channel < run->channels; channel++) {
		for (frame = 0; frame < count; frame++)
			run->samples[channel][run->frames + frame] = (float)run->piece[frame * 2U + channel] / 32768.0f;
	}
	run->frames += count;

	/* Succeeded: the piece is kept. */
	return 0;
}

/* Gives each channel room for a number of frames, doubling it: 0 or ENOMEM. */
static int
decode_grow(
	struct decode_run *run,
	size_t needed)
{
	float *grown;
	size_t room;
	uint32_t channel;

	/* There is room. */
	if (needed <= run->room)
		return 0;

	/* Twice as much until it is enough, up to the most a buffer may be. */
	room = run->room;
	if (room == 0U)
		room = DECODE_ROOM_FIRST;
	while (room < needed)
		room *= 2U;
	if (room > run->most)
		room = run->most;

	/* Each channel; one that has grown keeps its new place when a later one fails. */
	for (channel = 0; channel < run->channels; channel++) {
		grown = realloc(run->samples[channel], room * sizeof(grown[0]));
		if (grown == NULL)
			return ENOMEM;
		run->samples[channel] = grown;
	}
	run->room = room;

	/* Succeeded: the room is there. */
	return 0;
}

/* Tells whether the owner asked the decoding to end. */
static int
decode_stopped(
	const struct decode_run *run)
{
	int stop;

	/* None was given. */
	if (run->stop == NULL)
		return 0;

	/* What the owner set. */
	stop = portable_atomic_load(run->stop, PORTABLE_ACQUIRE);
	return stop;
}

/* Makes the buffer of a rate from the decoded channels: 0 or ENOMEM. */
static int
decode_publish(
	const struct decode_run *run,
	double rate,
	struct webaudio_buffer **buffer)
{
	struct webaudio_buffer *made;
	uint32_t channel;
	int error;

	/* The buffer, of the frames decoded. */
	made = NULL;
	error = webaudio_buffer_create(rate, run->channels, (uint32_t)run->frames, &made);
	if (error != 0)
		return ENOMEM;

	/* Each channel's samples. */
	for (channel = 0; channel < run->channels; channel++)
		memcpy(made->samples[channel], run->samples[channel], run->frames * sizeof(float));

	/* Succeeded: the caller holds the buffer. */
	*buffer = made;
	return 0;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WAVE reader: a RIFF 'WAVE' file, its format chunk (fmt: PCM, IEEE
 * float, or the extensible form of either) and its data chunk, whose
 * samples are handed out in packets of WAV_PACKET_FRAMES frames, each timed
 * by the frames before it over the rate.  A data chunk whose size is 0 or
 * runs past the file (a file written as a stream, or cut short) is taken
 * to the end of the file.  A seek moves to the packet the time is in.
 */

#include "mediafile-private.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The frames of one packet. */
#define WAV_PACKET_FRAMES	1024U

/* The sound formats (wFormatTag) read. */
#define WAV_FORMAT_PCM		0x0001U
#define WAV_FORMAT_FLOAT	0x0003U
#define WAV_FORMAT_EXTENSIBLE	0xfffeU

/* The most channels read. */
#define WAV_CHANNELS_MAX	8U

/* The most chunks looked at before the data chunk. */
#define WAV_CHUNKS_MAX		64U

/*
 * The reader's state: where the samples start, how many frames there are,
 * the bytes of one frame, and the next frame to hand out.
 */
struct wav_state {
	uint64_t data;
	uint64_t frames;
	uint32_t block;
	uint64_t next;
};

static int wav_open(struct media_file *file);
static int wav_read(struct media_file *file, struct media_packet *packet);
static int wav_seek(struct media_file *file, int64_t time_us);
static void wav_close(struct media_file *file);
static int wav_format(struct media_track *track, const unsigned char *fmt, size_t size, uint32_t *block);
static uint32_t wav_le32(const unsigned char *bytes);
static uint16_t wav_le16(const unsigned char *bytes);

/* The reader as mediafile.c calls it. */
const struct mf_format mf_wav_format = {
	"wav",
	wav_open,
	wav_read,
	wav_seek,
	wav_close,
};

/*
 * Tells whether a file's first bytes are a WAVE file's: RIFF and 'WAVE'.
 */
int
mf_wav_detect(
	const unsigned char *head,
	size_t length)
{
	int riff;
	int wave;

	/* RIFF, its size, then the form type. */
	if (length < 12U)
		return 0;
	riff = memcmp(head, "RIFF", 4);
	wave = memcmp(head + 8, "WAVE", 4);
	if (riff != 0 || wave != 0)
		return 0;

	/* A WAVE file. */
	return 1;
}

/*
 * Reads the chunks up to the data chunk: the format makes the one track,
 * the data chunk's place and size give the frames and the length.
 * Returns 0, or EINVAL for a file without both or with a format not read.
 */
static int
wav_open(
	struct media_file *file)
{
	struct wav_state *state;
	struct media_track *track;
	unsigned char header[8];
	unsigned char fmt[40];
	uint64_t position;
	uint64_t size;
	uint64_t bytes;
	uint32_t block;
	unsigned chunks;
	int have_fmt;
	int compared;
	int error;

	/* The state, kept in the file so that media_file_close frees it on any failure. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	file->state = state;
	track = &file->tracks[0];

	/* Each chunk after the form type, until the data chunk. */
	have_fmt = 0;
	block = 0;
	position = 12U;
	for (chunks = 0; chunks < WAV_CHUNKS_MAX; chunks++) {
		/* The chunk's header. */
		if (position > file->size || file->size - position < 8U)
			return EINVAL;
		error = mf_read_at(file, position, header, sizeof(header));
		if (error != 0)
			return error;
		size = wav_le32(header + 4);
		position += 8U;

		/* The format: its first 16 bytes, and the extensible form's 40. */
		compared = memcmp(header, "fmt ", 4);
		if (compared == 0) {
			if (size < 16U || size > file->size - position)
				return EINVAL;
			bytes = size;
			if (bytes > sizeof(fmt))
				bytes = sizeof(fmt);
			error = mf_read_at(file, position, fmt, (size_t)bytes);
			if (error != 0)
				return error;
			error = wav_format(track, fmt, (size_t)bytes, &block);
			if (error != 0)
				return error;
			have_fmt = 1;
		}

		/* The data: to the end of the file when its size is 0 or runs past it. */
		compared = memcmp(header, "data", 4);
		if (compared == 0) {
			if (!have_fmt)
				return EINVAL;
			if (size == 0U || size > file->size - position)
				size = file->size - position;
			state->data = position;
			state->frames = size / block;
			break;
		}

		/* The next chunk, after the padding byte of an odd size. */
		position += size + (size & 1U);
	}

	/* Refuses a file without the data chunk among the first chunks. */
	if (state->data == 0U)
		return EINVAL;

	/* The track and the length. */
	state->block = block;
	track->kind = MEDIA_TRACK_AUDIO;
	track->codec = MEDIA_CODEC_PCM;
	track->duration_us = (int64_t)(state->frames * 1000000U / track->sample_rate);
	track->packet_count = (state->frames + WAV_PACKET_FRAMES - 1U) / WAV_PACKET_FRAMES;
	file->track_count = 1;
	file->duration_us = track->duration_us;

	/* Succeeded: the samples are known. */
	return 0;
}

/*
 * Hands out the next packet: up to WAV_PACKET_FRAMES frames.
 */
static int
wav_read(
	struct media_file *file,
	struct media_packet *packet)
{
	struct wav_state *state;
	uint64_t frames;
	size_t size;
	int error;

	/* The end. */
	state = file->state;
	if (state->next >= state->frames)
		return ENODATA;

	/* Its bytes. */
	frames = state->frames - state->next;
	if (frames > WAV_PACKET_FRAMES)
		frames = WAV_PACKET_FRAMES;
	size = (size_t)frames * state->block;
	error = mf_packet_room(file, size);
	if (error != 0)
		return error;
	error = mf_read_at(file, state->data + state->next * state->block, file->buffer, size);
	if (error != 0)
		return error;

	/* The packet, timed by the frames before it, and the reading moves on. */
	packet->track = 0;
	packet->pts_us = (int64_t)(state->next * 1000000U / file->tracks[0].sample_rate);
	packet->dts_us = packet->pts_us;
	packet->keyframe = 1;
	packet->data = file->buffer;
	packet->size = size;
	state->next += frames;

	/* Succeeded: one packet. */
	return 0;
}

/*
 * Moves to the packet the time is in (the last packet for a time past the
 * end, which then ends the reading).  The time's whole seconds and the rest
 * are turned into frames apart, so that no time overflows.
 */
static int
wav_seek(
	struct media_file *file,
	int64_t time_us)
{
	struct wav_state *state;
	uint64_t frame;
	uint64_t whole;
	uint64_t rest;
	uint32_t rate;

	/* The frame of the time, the end for a time past it. */
	state = file->state;
	rate = file->tracks[0].sample_rate;
	whole = (uint64_t)time_us / 1000000U;
	rest = (uint64_t)time_us % 1000000U;
	frame = state->frames;
	if (whole <= state->frames / rate)
		frame = whole * rate + rest * rate / 1000000U;

	/* Never past the end. */
	if (frame > state->frames)
		frame = state->frames;

	/* At the start of its packet. */
	state->next = frame - frame % WAV_PACKET_FRAMES;
	return 0;
}

/*
 * Lets the reader's state go.
 */
static void
wav_close(
	struct media_file *file)
{
	/* The state. */
	free(file->state);
	file->state = NULL;
}

/*
 * Reads the format chunk into the track: the channels, the rate and the
 * samples' form, named as the decoders know them.  Returns 0 with the bytes
 * of a frame in block, or EINVAL for a format not read.
 */
static int
wav_format(
	struct media_track *track,
	const unsigned char *fmt,
	size_t size,
	uint32_t *block)
{
	unsigned tag;
	unsigned channels;
	unsigned bits;
	uint32_t rate;
	uint32_t align;

	/* The common 16 bytes. */
	tag = wav_le16(fmt);
	channels = wav_le16(fmt + 2);
	rate = wav_le32(fmt + 4);
	align = wav_le16(fmt + 12);
	bits = wav_le16(fmt + 14);

	/* The extensible form: its sub-format's first two bytes are the tag. */
	if (tag == WAV_FORMAT_EXTENSIBLE) {
		if (size < 40U)
			return EINVAL;
		tag = wav_le16(fmt + 24);
	}

	/* The channels, the rate and the frame. */
	if (channels == 0U || channels > WAV_CHANNELS_MAX || rate == 0U)
		return EINVAL;
	if (bits == 0U || (bits % 8U) != 0U || align != channels * (bits / 8U))
		return EINVAL;

	/* The samples' form. */
	if (tag == WAV_FORMAT_PCM && bits == 8U)
		mf_set_codec_name(track, "pcm_u8", 6U);
	else if (tag == WAV_FORMAT_PCM && bits == 16U)
		mf_set_codec_name(track, "pcm_s16le", 9U);
	else if (tag == WAV_FORMAT_PCM && bits == 24U)
		mf_set_codec_name(track, "pcm_s24le", 9U);
	else if (tag == WAV_FORMAT_PCM && bits == 32U)
		mf_set_codec_name(track, "pcm_s32le", 9U);
	else if (tag == WAV_FORMAT_FLOAT && bits == 32U)
		mf_set_codec_name(track, "pcm_f32le", 9U);
	else
		return EINVAL;

	/* Succeeded: the track's sound. */
	track->channels = channels;
	track->sample_rate = rate;
	*block = align;
	return 0;
}

/* Reads a little-endian 32-bit number. */
static uint32_t
wav_le32(
	const unsigned char *bytes)
{
	/* Low byte first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* Reads a little-endian 16-bit number. */
static uint16_t
wav_le16(
	const unsigned char *bytes)
{
	/* Low byte first. */
	return (uint16_t)((unsigned)bytes[0] | ((unsigned)bytes[1] << 8));
}

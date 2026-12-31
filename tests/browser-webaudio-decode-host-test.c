/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the decoding of decodeAudioData (webaudio/decode.c) over mediafile
 * and libmedia.  The files are made here from their formats: WAVE files, a
 * FLAC stream of verbatim frames, a run of silent MP3 frames and an MP4 of
 * AAC sound, so that the expected lengths, rates and samples follow from how
 * each was made.  A file named on the command line is decoded too and only its
 * length and rate are told.
 *
 *   browser-webaudio-decode-host-test [mutate | FILE...]
 *
 * "mutate" decodes two thousand damaged copies of each made file.
 */

#include "userland/desktop/libmedia/media-aac-encoder.h"
#include "media-private.h"
#include "userland/desktop/mediafile/mp4-write.h"
#include "webaudio/decode.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

/* A file being made in memory. */
struct bytes {
	unsigned char *data;
	size_t size;
	size_t room;
};

/* The checks made and failed. */
static int checks;
static int failures;

/* libmedia's log, which the players' engine writes; the decoders' lines are not looked at here. */
void
media_log(
	const char *format,
	...)
{
	(void)format;
}

static void check(int good, const char *name, double got, double want);
static void append(struct bytes *out, const void *data, size_t size);
static void append_le(struct bytes *out, uint32_t value, unsigned count);
static void append_be(struct bytes *out, uint64_t value, unsigned count);
static void release(struct bytes *out);
static int16_t wave_sample(size_t frame, unsigned channel, uint32_t rate);
static void make_wave(struct bytes *out, uint32_t rate, unsigned channels, size_t frames);
static void make_flac(struct bytes *out, unsigned channels, unsigned blocks);
static void make_mp3(struct bytes *out, unsigned frames);
static void make_aac(struct bytes *out, unsigned units);
static int sink_write(void *context, uint64_t offset, const void *data, size_t size);
static int sink_sync(void *context);
static void decodes(const char *name, const struct bytes *file, double rate, double want_rate, unsigned want_channels, size_t want_length, size_t slack);
static void refuses(const char *name, const unsigned char *data, size_t size, int want);
static void exact(const char *name, const struct bytes *file, unsigned channels, size_t frames);
static void wave_checks(void);
static void format_checks(void);
static void damaged(const char *name, const struct bytes *file, unsigned seed);
static void mutate(void);
static int named(const char *path);

/*
 * Runs the checks, or the damaged files, or the files named.
 */
int
main(
	int argc,
	char **argv)
{
	int index;
	int status;
	int is_mutate;

	/* The damaged files. */
	is_mutate = 0;
	if (argc == 2) {
		status = strcmp(argv[1], "mutate");
		if (status == 0)
			is_mutate = 1;
	}
	if (is_mutate) {
		mutate();
	} else if (argc > 1) {
		/* Each file named. */
		for (index = 1; index < argc; index++) {
			status = named(argv[index]);
			if (status != 0)
				failures++;
		}
	} else {
		wave_checks();
		format_checks();
	}

	/* Succeeded or not. */
	printf("browser-webaudio-decode: %d checks, %d failures\n", checks, failures);
	if (failures != 0)
		return 1;
	return 0;
}

/* Counts one check and tells of a failed one. */
static void
check(
	int good,
	const char *name,
	double got,
	double want)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL %s (got %g, want %g)\n", name, got, want);
}

/* Adds bytes to a file being made. */
static void
append(
	struct bytes *out,
	const void *data,
	size_t size)
{
	unsigned char *grown;
	size_t room;

	/* Grows by doubling. */
	if (size > out->room - out->size) {
		room = out->room * 2U + size + 4096U;
		grown = realloc(out->data, room);
		if (grown == NULL)
			exit(2);
		out->data = grown;
		out->room = room;
	}
	if (size != 0U)
		memcpy(out->data + out->size, data, size);
	out->size += size;
}

/* Adds a number, least significant byte first. */
static void
append_le(
	struct bytes *out,
	uint32_t value,
	unsigned count)
{
	unsigned char byte;
	unsigned i;

	/* Each byte. */
	for (i = 0; i < count; i++) {
		byte = (unsigned char)(value >> (8U * i));
		append(out, &byte, 1U);
	}
}

/* Adds a number, most significant byte first. */
static void
append_be(
	struct bytes *out,
	uint64_t value,
	unsigned count)
{
	unsigned char byte;
	unsigned i;

	/* Each byte. */
	for (i = count; i > 0U; i--) {
		byte = (unsigned char)(value >> (8U * (i - 1U)));
		append(out, &byte, 1U);
	}
}

/* Lets a file go. */
static void
release(
	struct bytes *out)
{
	free(out->data);
	memset(out, 0, sizeof(*out));
}

/* The sample of a made WAVE file: a sine of 440 Hz, louder on the left than on the right. */
static int16_t
wave_sample(
	size_t frame,
	unsigned channel,
	uint32_t rate)
{
	double value;

	value = sin(2.0 * PI * 440.0 * (double)frame / (double)rate);
	if (channel == 0U)
		value *= 20000.0;
	else
		value *= 9000.0;
	return (int16_t)value;
}

/* A RIFF WAVE file of 16-bit PCM. */
static void
make_wave(
	struct bytes *out,
	uint32_t rate,
	unsigned channels,
	size_t frames)
{
	size_t frame;
	unsigned channel;
	uint32_t length;

	/* The header, its format and the data's size. */
	length = (uint32_t)(frames * channels * 2U);
	append(out, "RIFF", 4U);
	append_le(out, 36U + length, 4U);
	append(out, "WAVEfmt ", 8U);
	append_le(out, 16U, 4U);
	append_le(out, 1U, 2U);
	append_le(out, channels, 2U);
	append_le(out, rate, 4U);
	append_le(out, rate * channels * 2U, 4U);
	append_le(out, channels * 2U, 2U);
	append_le(out, 16U, 2U);
	append(out, "data", 4U);
	append_le(out, length, 4U);

	/* The samples, a frame at a time. */
	for (frame = 0; frame < frames; frame++) {
		for (channel = 0; channel < channels; channel++)
			append_le(out, (uint16_t)wave_sample(frame, channel, rate), 2U);
	}
}

/* A FLAC stream at 44100 Hz of 16-bit verbatim frames, 4096 samples each. */
static void
make_flac(
	struct bytes *out,
	unsigned channels,
	unsigned blocks)
{
	uint64_t total;
	size_t start;
	unsigned block;
	unsigned channel;
	unsigned i;
	unsigned bit;
	uint32_t crc;

	/* The marker and the STREAMINFO block, the last metadata block. */
	total = (uint64_t)blocks * 4096U;
	append(out, "fLaC", 4U);
	append_be(out, 0x80000022U, 4U);
	append_be(out, 4096U, 2U);
	append_be(out, 4096U, 2U);
	append_be(out, 0U, 3U);
	append_be(out, 0U, 3U);
	append_be(out, ((uint64_t)44100U << 44) | ((uint64_t)(channels - 1U) << 41) | ((uint64_t)15U << 36) | total, 8U);
	append_be(out, 0U, 8U);
	append_be(out, 0U, 8U);

	/* Each frame: its header with the CRC-8, the subframes, and the CRC-16. */
	for (block = 0; block < blocks; block++) {
		start = out->size;
		append_be(out, 0xfff8U, 2U);
		/* Block size 4096 (code 12), rate from STREAMINFO (code 0), channels, 16 bits (code 4). */
		append_be(out, 0xc0U, 1U);
		append_be(out, ((channels - 1U) << 4) | (4U << 1), 1U);
		/* The frame number, which is below 128 here. */
		append_be(out, block, 1U);
		crc = 0U;
		for (i = (unsigned)start; i < out->size; i++) {
			crc ^= out->data[i];
			for (bit = 0; bit < 8U; bit++) {
				if (crc & 0x80U)
					crc = (crc << 1) ^ 0x07U;
				else
					crc <<= 1;
				crc &= 0xffU;
			}
		}
		append_be(out, crc, 1U);

		/* One verbatim subframe of each channel. */
		for (channel = 0; channel < channels; channel++) {
			append_be(out, 0x02U, 1U);
			for (i = 0; i < 4096U; i++)
				append_be(out, (uint16_t)wave_sample((size_t)block * 4096U + i, channel, 44100U), 2U);
		}

		/* The CRC-16 of the whole frame. */
		crc = 0U;
		for (i = (unsigned)start; i < out->size; i++) {
			crc ^= (uint32_t)out->data[i] << 8;
			for (bit = 0; bit < 8U; bit++) {
				if (crc & 0x8000U)
					crc = (crc << 1) ^ 0x8005U;
				else
					crc <<= 1;
				crc &= 0xffffU;
			}
		}
		append_be(out, crc, 2U);
	}
}

/*
 * A run of MPEG-1 Layer III frames at 44100 Hz, 128 kbit/s, mono: a header
 * and a side information and main data of zeros, which are silence.  Each
 * holds 1152 samples.
 */
static void
make_mp3(
	struct bytes *out,
	unsigned frames)
{
	static const unsigned char zeros[417 - 4];
	unsigned i;

	/* 144 * 128000 / 44100 is 417 bytes, without padding. */
	for (i = 0; i < frames; i++) {
		append_be(out, 0xfffb90c4U, 4U);
		append(out, zeros, sizeof(zeros));
	}
}

/* An MP4 of one dummy picture and a number of AAC units at 48000 Hz, stereo. */
static void
make_aac(
	struct bytes *out,
	unsigned units)
{
	static const uint8_t avcc[] = { 1, 0x42, 0, 0x1e, 0xff, 0xe0, 0 };
	static const unsigned char picture[] = { 0, 0, 0, 1, 0x65 };
	struct media_aac_encoder *encoder;
	struct media_writer_sink sink;
	struct media_writer_config config;
	struct media_writer *writer;
	uint8_t unit[MEDIA_AAC_UNIT_MAX];
	uint8_t sound_config[MEDIA_AAC_CONFIG_BYTES];
	int16_t pcm[MEDIA_AAC_FRAME_SAMPLES * 2U];
	size_t length;
	unsigned i;
	unsigned k;
	int status;

	/* The encoder and its configuration. */
	status = media_aac_encoder_create(48000U, 2U, 128000U, &encoder);
	if (status != 0)
		exit(2);
	status = media_aac_audio_specific_config(encoder, sound_config);
	if (status != 0)
		exit(2);

	/* The file, written to memory. */
	memset(&sink, 0, sizeof(sink));
	sink.write_at = sink_write;
	sink.sync = sink_sync;
	sink.context = out;
	memset(&config, 0, sizeof(config));
	config.width = 16U;
	config.height = 16U;
	config.avcc = avcc;
	config.avcc_size = sizeof(avcc);
	config.channels = 2U;
	config.sample_rate = 48000U;
	config.sound_config = sound_config;
	config.sound_config_size = sizeof(sound_config);
	config.sound_bitrate = 128000U;
	config.sound_delay = MEDIA_AAC_FRAME_SAMPLES;
	status = media_writer_open(&sink, &config, &writer);
	if (status != 0)
		exit(2);
	status = media_writer_picture(writer, picture, sizeof(picture), 0, 1);
	if (status != 0)
		exit(2);

	/* The units of a sine. */
	for (i = 0; i < units; i++) {
		for (k = 0; k < MEDIA_AAC_FRAME_SAMPLES; k++) {
			pcm[2U * k] = wave_sample((size_t)i * MEDIA_AAC_FRAME_SAMPLES + k, 0U, 48000U);
			pcm[2U * k + 1U] = pcm[2U * k];
		}
		status = media_aac_encode(encoder, pcm, unit, sizeof(unit), &length);
		if (status != 0)
			exit(2);
		status = media_writer_sound(writer, unit, length);
		if (status != 0)
			exit(2);
	}
	status = media_writer_finish(writer, 1000000);
	if (status != 0)
		exit(2);
	media_writer_close(writer);
	media_aac_encoder_destroy(encoder);
}

/* The writer's sink: a file in memory. */
static int
sink_write(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	struct bytes *out;
	static const unsigned char zero;

	out = context;
	while (out->size < offset)
		append(out, &zero, 1U);
	if (offset + size <= out->size) {
		memcpy(out->data + offset, data, size);
		return 0;
	}
	out->size = (size_t)offset;
	append(out, data, size);
	return 0;
}

/* The writer's sync: nothing to do in memory. */
static int
sink_sync(
	void *context)
{
	(void)context;
	return 0;
}

/* A file decodes into a buffer of the rate, channels and length (within a slack) expected. */
static void
decodes(
	const char *name,
	const struct bytes *file,
	double rate,
	double want_rate,
	unsigned want_channels,
	size_t want_length,
	size_t slack)
{
	struct webaudio_buffer *buffer;
	double difference;
	int error;

	buffer = NULL;
	error = webaudio_decode(file->data, file->size, rate, NULL, &buffer);
	check(error == 0, name, error, 0);
	if (error != 0)
		return;
	difference = fabs((double)buffer->length - (double)want_length);
	check(buffer->rate == want_rate, name, buffer->rate, want_rate);
	check(buffer->channels == want_channels, name, buffer->channels, want_channels);
	check(difference <= (double)slack, name, buffer->length, (double)want_length);
	printf("ok %s: %u channels, %u frames at %g\n", name, buffer->channels, buffer->length, buffer->rate);
	webaudio_buffer_release(buffer);
}

/* A file is refused with an error. */
static void
refuses(
	const char *name,
	const unsigned char *data,
	size_t size,
	int want)
{
	struct webaudio_buffer *buffer;
	int error;

	buffer = NULL;
	error = webaudio_decode(data, size, 48000.0, NULL, &buffer);
	check(error == want, name, error, want);
	check(buffer == NULL, name, 1, 0);
	webaudio_buffer_release(buffer);
}

/* A WAVE file decoded at its own rate gives its samples, within 1/32768. */
static void
exact(
	const char *name,
	const struct bytes *file,
	unsigned channels,
	size_t frames)
{
	struct webaudio_buffer *buffer;
	double difference;
	double worst;
	size_t frame;
	unsigned channel;
	int error;

	buffer = NULL;
	error = webaudio_decode(file->data, file->size, 48000.0, NULL, &buffer);
	check(error == 0, name, error, 0);
	if (error != 0)
		return;
	check(buffer->channels == channels && buffer->length == frames, name, buffer->length, (double)frames);

	/* The farthest sample from the one the file was made with. */
	worst = 0.0;
	for (channel = 0; channel < buffer->channels && buffer->length == frames; channel++) {
		for (frame = 0; frame < frames; frame++) {
			difference = fabs((double)buffer->samples[channel][frame] - wave_sample(frame, channel, 48000U) / 32768.0);
			if (difference > worst)
				worst = difference;
		}
	}
	check(worst <= 1.0 / 32768.0, name, worst, 0.0);
	webaudio_buffer_release(buffer);
}

/* The WAVE files and the refusals. */
static void
wave_checks(void)
{
	struct bytes file;
	struct webaudio_buffer *buffer;
	int stop;
	int error;

	memset(&file, 0, sizeof(file));

	/* One second of stereo at 44100 Hz decoded at the context's 48000. */
	make_wave(&file, 44100U, 2U, 44100U);
	decodes("wave 44100 stereo at 48000", &file, 48000.0, 48000.0, 2U, 48000U, 1U);
	decodes("wave at a rate below the range", &file, 3000.0, 8000.0, 2U, 8000U, 1U);
	decodes("wave at a rate above the range", &file, 768000.0, 192000.0, 2U, 192000U, 1U);
	decodes("wave at a fractional rate", &file, 44100.25, 44100.25, 2U, 44100U, 1U);

	/* A file cut in the middle of its samples gives what came before. */
	decodes("wave at 44100", &file, 44100.0, 44100.0, 2U, 44100U, 0U);
	file.size = 44U + 22050U * 4U + 1U;
	decodes("wave cut in half", &file, 44100.0, 44100.0, 2U, 22050U, 1U);

	/* Nothing in it, or not a file at all. */
	refuses("wave with no samples", file.data, 44U, EINVAL);
	refuses("empty bytes", file.data, 0U, EINVAL);
	refuses("short bytes", file.data, 11U, EINVAL);
	refuses("zeros", (const unsigned char *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16U, EINVAL);
	refuses("text", (const unsigned char *)"this is not an audio file at all, only words", 44U, EINVAL);

	/* A decoding asked to stop says so. */
	stop = 1;
	buffer = NULL;
	error = webaudio_decode(file.data, file.size, 48000.0, &stop, &buffer);
	check(error == ECANCELED && buffer == NULL, "stopped", error, ECANCELED);
	release(&file);

	/* The samples come through as they are, mono and stereo. */
	make_wave(&file, 48000U, 2U, 48000U);
	exact("wave stereo samples", &file, 2U, 48000U);
	release(&file);
	make_wave(&file, 48000U, 1U, 12000U);
	exact("wave mono samples", &file, 1U, 12000U);
	decodes("wave mono", &file, 48000.0, 48000.0, 1U, 12000U, 0U);
	release(&file);
}

/* The FLAC, MP3 and AAC files. */
static void
format_checks(void)
{
	struct bytes file;

	memset(&file, 0, sizeof(file));

	/* Ten frames of 4096 samples. */
	make_flac(&file, 2U, 10U);
	decodes("flac stereo", &file, 44100.0, 44100.0, 2U, 40960U, 0U);
	decodes("flac stereo at 48000", &file, 48000.0, 48000.0, 2U, 44582U, 1U);

	/* One whose header counts far more samples than a buffer may hold (the low half of the eight bytes at 18). */
	memset(file.data + 22, 0xff, 4U);
	refuses("flac longer than a buffer", file.data, file.size, EFBIG);
	release(&file);
	make_flac(&file, 1U, 3U);
	decodes("flac mono", &file, 44100.0, 44100.0, 1U, 12288U, 0U);
	release(&file);

	/* Forty silent MP3 frames of 1152 samples. */
	make_mp3(&file, 40U);
	decodes("mp3", &file, 44100.0, 44100.0, 1U, 46080U, 0U);
	release(&file);

	/* 48 AAC units of 1024 samples, the encoder's delay of one unit left out. */
	make_aac(&file, 48U);
	decodes("aac in mp4", &file, 48000.0, 48000.0, 2U, 47U * 1024U, 1U);
	release(&file);
}

/* Decodes damaged copies of a file: cut at each of its first 64 bytes, and 2000 with one byte changed. */
static void
damaged(
	const char *name,
	const struct bytes *file,
	unsigned seed)
{
	struct webaudio_buffer *buffer;
	unsigned char *copy;
	size_t at;
	size_t cut;
	size_t room;
	size_t span;
	unsigned i;
	int error;
	unsigned decoded;

	/* Cut short, in a block of its own size so that reading past the end is seen. */
	decoded = 0U;
	for (cut = 0; cut <= 64U && cut <= file->size; cut++) {
		room = cut;
		if (room == 0U)
			room = 1U;
		copy = malloc(room);
		if (copy == NULL)
			exit(2);
		memcpy(copy, file->data, cut);
		buffer = NULL;
		error = webaudio_decode(copy, cut, 48000.0, NULL, &buffer);
		if (error == 0)
			decoded++;
		webaudio_buffer_release(buffer);
		free(copy);
	}

	/* One byte changed, mostly near the start where the headers are. */
	copy = malloc(file->size);
	if (copy == NULL)
		exit(2);
	srand(seed);
	for (i = 0; i < 2000U; i++) {
		memcpy(copy, file->data, file->size);
		span = file->size;
		if ((i & 1U) == 0U && span > 512U)
			span = 512U;
		at = (size_t)rand() % span;
		copy[at] = (unsigned char)(copy[at] ^ (1 + rand() % 255));
		buffer = NULL;
		error = webaudio_decode(copy, file->size, 48000.0, NULL, &buffer);
		if (error == 0)
			decoded++;
		check(error == 0 || error == EINVAL || error == EFBIG || error == ENOMEM, name, error, EINVAL);
		webaudio_buffer_release(buffer);
	}
	free(copy);
	printf("ok %s damaged: %u still decode\n", name, decoded);
}

/* The damaged files of each format. */
static void
mutate(void)
{
	struct bytes file;

	memset(&file, 0, sizeof(file));
	make_wave(&file, 44100U, 2U, 2000U);
	damaged("wave", &file, 1U);
	release(&file);
	make_flac(&file, 2U, 1U);
	damaged("flac", &file, 2U);
	release(&file);
	make_mp3(&file, 8U);
	damaged("mp3", &file, 3U);
	release(&file);
	make_aac(&file, 8U);
	damaged("aac", &file, 4U);
	release(&file);
}

/* Decodes a file of the disk and tells what came: 0, or -1 when it did not decode. */
static int
named(
	const char *path)
{
	struct webaudio_buffer *buffer;
	struct bytes file;
	unsigned char block[4096];
	FILE *stream;
	size_t got;
	int error;

	/* The whole file. */
	stream = fopen(path, "rb");
	if (stream == NULL)
		return -1;
	memset(&file, 0, sizeof(file));
	for (;;) {
		got = fread(block, 1U, sizeof(block), stream);
		if (got == 0U)
			break;
		append(&file, block, got);
	}
	(void)fclose(stream);

	/* Decoded at 48000. */
	buffer = NULL;
	error = webaudio_decode(file.data, file.size, 48000.0, NULL, &buffer);
	release(&file);
	if (error != 0) {
		printf("FAIL %s (error %d)\n", path, error);
		return -1;
	}
	checks++;
	printf("ok %s: %u channels, %u frames at %g\n", path, buffer->channels, buffer->length, buffer->rate);
	webaudio_buffer_release(buffer);
	return 0;
}

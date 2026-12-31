/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the FLAC decoder (tests/flac-decode-host-test.sh makes the files and
 * ffmpeg's decoded bytes of them):
 *
 *   files  every frame of each file against ffmpeg's bytes and STREAMINFO's
 *          MD5; a 48 kHz stereo file through the back end, byte for byte, and
 *          its seeks;
 *   built  frames the test codes itself (every kind of subframe, rice method,
 *          partition and channel coding at 8 to 32 bits), forbidden values,
 *          the gains of 1 to 8 channels and damaged frames as silence;
 *   fuzz   frames with changed bytes and cut frames, their CRC-16 made right;
 *   time   a 60-second file decoded, timed.
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/flac/flac-frame.h"
#include "userland/desktop/mediafile/mediafile.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most samples a built frame's channel has. */
#define TEST_SAMPLES		4096U

/* The frames taken from the back end at once. */
#define TEST_BLOCK		1024U

/* The seeks made through the back end. */
#define TEST_SEEKS		30U

/* The most seed frames of the fuzz. */
#define TEST_SEEDS		64U

/* The subframes' kinds the test codes. */
#define KIND_CONSTANT		0U
#define KIND_VERBATIM		1U
#define KIND_FIXED		8U
#define KIND_LPC		32U

/* Bytes built bit by bit, the first bit highest. */
struct test_bits {
	unsigned char data[1U << 18];
	size_t length;
	unsigned pending;
	int count;
};

/* How a subframe is coded.  param is -1 for an escaped partition of raw bits. */
struct test_coding {
	unsigned kind;
	unsigned order;
	unsigned precision;
	int shift;
	int32_t coefficients[32];
	unsigned method;
	unsigned partition_order;
	int param;
	unsigned raw;
	unsigned wasted;
};

/* Sound as interleaved signed 16-bit stereo. */
struct test_sound {
	int16_t *samples;
	size_t frames;
	size_t room;
};

/* A frame kept to be changed, with its stream. */
struct test_seed_frame {
	unsigned char *data;
	size_t size;
	struct flac_stream stream;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, const char *name, long long got, long long want);
static uint32_t test_random(void);
static unsigned char *test_load(const char *folder, const char *name, size_t *size);
static void test_md5(const char *folder, const unsigned char *data, size_t size, char *text);
static struct media_file *test_open(const char *folder, const char *name, struct flac_stream *stream);
static void test_file(const char *folder, const char *name);
static void test_drain(struct media_decoder *decoder, struct test_sound *sound, uint32_t rate);
static void test_send(struct media_decoder *decoder, const struct media_packet *packet, struct test_sound *sound, uint32_t rate);
static void test_backend(const char *folder);
static void test_put(struct test_bits *bits, uint64_t value, unsigned count);
static void test_align(struct test_bits *bits);
static unsigned test_crc(const unsigned char *data, size_t size, unsigned width, unsigned polynomial);
static int64_t test_predict(const struct test_coding *coding, const int64_t *values, unsigned index);
static void test_subframe(struct test_bits *bits, const struct test_coding *coding, unsigned depth, const int64_t *values, unsigned samples);
static size_t test_encode(struct test_bits *bits, const struct flac_stream *stream, unsigned assignment, unsigned samples, int64_t values[8][TEST_SAMPLES], const struct test_coding *coding);
static void test_stream_of(struct flac_stream *stream, unsigned channels, unsigned bits, unsigned samples);
static void test_walk(int64_t *values, unsigned samples, int64_t start, int64_t step, unsigned depth);
static void test_round(const char *name, unsigned bits, unsigned assignment, unsigned channels, unsigned samples, const struct test_coding *coding, int side_heavy, unsigned wasted);
static void test_codings(void);
static void test_forbidden(void);
static void test_gains(void);
static void test_silence(void);
static void test_fuzz_case(const struct test_seed_frame *seed, unsigned char *data, size_t size, const char *what);
static void test_fuzz(const char *folder, unsigned long rounds);
static void test_time(const char *folder);

/*
 * Runs the mode named over the folder's files.
 */
int
main(
	int argc,
	char **argv)
{
	char path[1024];
	char name[256];
	FILE *list;
	unsigned long rounds;
	int fields;
	int compared;

	/* The mode and the folder. */
	if (argc < 3)
		return 2;
	compared = strcmp(argv[1], "files");
	if (compared == 0) {
		snprintf(path, sizeof(path), "%s/list", argv[2]);
		list = fopen(path, "r");
		if (list == NULL)
			return 2;
		for (;;) {
			fields = fscanf(list, "%255s", name);
			if (fields != 1)
				break;
			test_file(argv[2], name);
		}
		fclose(list);
		test_backend(argv[2]);
	}
	compared = strcmp(argv[1], "built");
	if (compared == 0) {
		test_codings();
		test_forbidden();
		test_gains();
		test_silence();
	}
	compared = strcmp(argv[1], "fuzz");
	if (compared == 0) {
		rounds = 50000UL;
		if (argc > 3)
			rounds = strtoul(argv[3], NULL, 10);
		test_fuzz(argv[2], rounds);
	}
	compared = strcmp(argv[1], "time");
	if (compared == 0)
		test_time(argv[2]);

	/* The verdict of the mode. */
	printf("flac-decode %s: %lu checks, %lu failed\n", argv[1], test_checks, test_failures);
	if (test_failures != 0UL)
		return 1;
	return 0;
}

/* Counts a check and prints a failed one. */
static void
test_check(
	int ok,
	const char *what,
	const char *name,
	long long got,
	long long want)
{
	/* One more check. */
	test_checks++;
	if (ok)
		return;

	/* What failed, and the numbers. */
	test_failures++;
	if (test_failures <= 40UL)
		printf("FAIL %s %s: got %lld, want %lld\n", name, what, got, want);
}

/* Gives the next random number (xorshift). */
static uint32_t
test_random(void)
{
	/* The next state. */
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* It. */
	return test_seed;
}

/* Reads a whole file of the folder. */
static unsigned char *
test_load(
	const char *folder,
	const char *name,
	size_t *size)
{
	char path[1024];
	unsigned char *data;
	FILE *input;
	long length;
	size_t got;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	input = fopen(path, "rb");
	if (input == NULL) {
		printf("cannot open %s\n", path);
		exit(2);
	}
	fseek(input, 0, SEEK_END);
	length = ftell(input);
	fseek(input, 0, SEEK_SET);

	/* Its bytes. */
	data = malloc((size_t)length + 1U);
	if (data == NULL)
		exit(2);
	got = fread(data, 1, (size_t)length, input);
	if (got != (size_t)length)
		exit(2);
	fclose(input);
	*size = got;
	return data;
}

/* Gives the MD5 of bytes as md5sum prints it. */
static void
test_md5(
	const char *folder,
	const unsigned char *data,
	size_t size,
	char *text)
{
	char path[1024];
	char command[1200];
	FILE *output;
	FILE *pipe;
	size_t written;
	int fields;

	/* The bytes in a file. */
	snprintf(path, sizeof(path), "%s/md5.raw", folder);
	output = fopen(path, "wb");
	if (output == NULL)
		exit(2);
	written = fwrite(data, 1, size, output);
	if (written != size)
		exit(2);
	fclose(output);

	/* md5sum's line. */
	snprintf(command, sizeof(command), "md5sum '%s'", path);
	pipe = popen(command, "r");
	if (pipe == NULL)
		exit(2);
	fields = fscanf(pipe, "%32s", text);
	if (fields != 1)
		exit(2);
	pclose(pipe);
}

/* Opens a file of the folder and reads its stream description. */
static struct media_file *
test_open(
	const char *folder,
	const char *name,
	struct flac_stream *stream)
{
	char path[1024];
	struct media_file *file;
	const struct media_track *track;
	int error;

	/* The file and its STREAMINFO. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", name, error, 0);
	if (error != 0)
		exit(1);
	track = media_file_track(file, 0);
	error = flac_stream_read(track->private_data, stream);
	test_check(error == 0, "streaminfo", name, error, 0);
	return file;
}

/* Decodes every frame of a file: the bytes are ffmpeg's and their MD5 is STREAMINFO's. */
static void
test_file(
	const char *folder,
	const char *name)
{
	struct flac_stream stream;
	struct flac_header header;
	struct media_file *file;
	struct media_packet packet;
	unsigned char *bytes;
	unsigned char *raw;
	int32_t *samples;
	char raw_name[300];
	char digest[33];
	char stated[33];
	size_t width;
	size_t length;
	size_t room;
	size_t raw_size;
	size_t at;
	uint64_t total;
	unsigned channel;
	unsigned byte;
	unsigned index;
	int32_t value;
	int compared;
	int error;

	/* The file and room for its sound. */
	file = test_open(folder, name, &stream);
	width = (stream.bits + 7U) / 8U;
	room = (size_t)(stream.total + stream.block_max) * stream.channels * width;
	bytes = malloc(room);
	samples = malloc((size_t)stream.channels * stream.block_max * sizeof(*samples));
	if (bytes == NULL || samples == NULL)
		exit(2);

	/* Each frame, its samples interleaved, low byte first. */
	length = 0U;
	total = 0U;
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;
		error = flac_frame_decode(&stream, packet.data, packet.size, &header, samples);
		test_check(error == 0, "decode", name, error, 0);
		if (error != 0)
			break;
		at = length;
		for (index = 0; index < header.samples; index++) {
			for (channel = 0; channel < stream.channels; channel++) {
				value = samples[(size_t)channel * header.samples + index];
				for (byte = 0; byte < width && at < room; byte++)
					bytes[at++] = (unsigned char)((uint32_t)value >> (8U * byte));
			}
		}
		length = at;
		total += header.samples;
	}
	test_check(total == stream.total, "samples", name, (long long)total, (long long)stream.total);

	/* Against ffmpeg's bytes. */
	snprintf(raw_name, sizeof(raw_name), "%s.raw", name);
	raw = test_load(folder, raw_name, &raw_size);
	compared = -1;
	if (raw_size == length)
		compared = memcmp(raw, bytes, length);
	test_check(compared == 0, "bytes", name, (long long)length, (long long)raw_size);

	/* Against the MD5 the encoder wrote. */
	test_md5(folder, bytes, length, digest);
	for (byte = 0; byte < 16U; byte++)
		snprintf(stated + 2U * byte, 3, "%02x", stream.md5[byte]);
	compared = strcmp(digest, stated);
	test_check(compared == 0, "md5", name, compared, 0);

	/* Done. */
	media_file_close(file);
	free(raw);
	free(bytes);
	free(samples);
}

/* Takes every block the decoder has ready. */
static void
test_drain(
	struct media_decoder *decoder,
	struct test_sound *sound,
	uint32_t rate)
{
	int16_t *more;
	int64_t time_us;
	size_t frames;
	int ready;

	/* Each ready block, and its frames. */
	for (;;) {
		ready = media_decoder_receive(decoder, &time_us);
		if (ready <= 0)
			break;
		for (;;) {
			if (sound->room - sound->frames < TEST_BLOCK) {
				sound->room = sound->room * 2U + 4U * TEST_BLOCK;
				more = realloc(sound->samples, sound->room * 2U * sizeof(*more));
				if (more == NULL)
					exit(2);
				sound->samples = more;
			}
			frames = media_decoder_sound(decoder, sound->samples + sound->frames * 2U, TEST_BLOCK, rate);
			if (frames == 0U)
				break;
			sound->frames += frames;
		}
	}
	test_check(ready == 0, "receive", "back end", ready, 0);
}

/* Sends a packet, taking sound while the decoder is full; NULL ends the stream and drains. */
static void
test_send(
	struct media_decoder *decoder,
	const struct media_packet *packet,
	struct test_sound *sound,
	uint32_t rate)
{
	unsigned round;
	int status;

	/* Until it is taken. */
	for (round = 0U; round < 100000U; round++) {
		status = media_decoder_send(decoder, packet);
		if (status != EAGAIN)
			break;
		test_drain(decoder, sound, rate);
	}
	test_check(status == 0, "send", "back end", status, 0);
	test_drain(decoder, sound, rate);
}

/* The 48 kHz stereo file through the back end: every byte of ffmpeg's, and from random times after a seek. */
static void
test_backend(
	const char *folder)
{
	struct flac_stream stream;
	struct media_file *file;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound sound;
	const struct media_track *track;
	unsigned char *raw;
	size_t raw_size;
	size_t raw_frames;
	size_t first;
	int64_t time_us;
	int64_t number;
	unsigned seek;
	int compared;
	int error;

	/* The file, its bytes and the decoder. */
	file = test_open(folder, "stereo48.flac", &stream);
	raw = test_load(folder, "stereo48.flac.raw", &raw_size);
	raw_frames = raw_size / 4U;
	track = media_file_track(file, 0);
	error = media_decoder_open(track, &decoder);
	test_check(error == 0, "decoder", "stereo48", error, 0);
	if (error != 0)
		exit(1);
	compared = strcmp(media_decoder_name(decoder), "flac");
	test_check(compared == 0, "name", "stereo48", compared, 0);

	/* The whole file. */
	memset(&sound, 0, sizeof(sound));
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;
		test_send(decoder, &packet, &sound, 48000);
	}
	test_send(decoder, NULL, &sound, 48000);
	compared = -1;
	if (sound.frames == raw_frames)
		compared = memcmp(sound.samples, raw, raw_size);
	test_check(compared == 0, "whole", "stereo48", (long long)sound.frames, (long long)raw_frames);

	/* Seeks: the frame that holds the time, trimmed to it. */
	for (seek = 0U; seek < TEST_SEEKS; seek++) {
		time_us = (int64_t)(test_random() % 1999000U);
		error = media_file_seek(file, time_us);
		test_check(error == 0, "seek", "stereo48", error, 0);
		media_decoder_flush(decoder);
		media_decoder_trim(decoder, time_us);
		error = media_file_read(file, &packet);
		test_check(error == 0, "seek read", "stereo48", error, 0);
		number = (packet.pts_us * 48000 + 999999) / 1000000;
		first = (size_t)number;
		if (time_us > packet.pts_us)
			first += (size_t)(((time_us - packet.pts_us) * 48000 + 999999) / 1000000);
		sound.frames = 0U;
		while (error == 0) {
			test_send(decoder, &packet, &sound, 48000);
			error = media_file_read(file, &packet);
		}
		test_send(decoder, NULL, &sound, 48000);
		compared = -1;
		if (first <= raw_frames && sound.frames == raw_frames - first)
			compared = memcmp(sound.samples, raw + first * 4U, sound.frames * 4U);
		test_check(compared == 0, "after seek", "stereo48", (long long)sound.frames, (long long)(raw_frames - first));
	}

	/* Done. */
	media_decoder_close(decoder);
	media_file_close(file);
	free(sound.samples);
	free(raw);
}

/* Appends count bits of value, the highest first. */
static void
test_put(
	struct test_bits *bits,
	uint64_t value,
	unsigned count)
{
	unsigned bit;

	/* A bit at a time into the pending byte. */
	while (count > 0U) {
		count--;
		bit = (unsigned)(value >> count) & 1U;
		bits->pending = (bits->pending << 1) | bit;
		bits->count++;
		if (bits->count < 8)
			continue;
		if (bits->length >= sizeof(bits->data))
			exit(2);
		bits->data[bits->length++] = (unsigned char)bits->pending;
		bits->pending = 0U;
		bits->count = 0;
	}
}

/* Fills the last byte with zeros. */
static void
test_align(
	struct test_bits *bits)
{
	/* Up to the next byte. */
	while (bits->count != 0)
		test_put(bits, 0U, 1U);
}

/* Gives a CRC of width bits from 0, a bit at a time. */
static unsigned
test_crc(
	const unsigned char *data,
	size_t size,
	unsigned width,
	unsigned polynomial)
{
	unsigned crc;
	unsigned top;
	size_t index;
	unsigned bit;

	/* The polynomial division. */
	crc = 0U;
	top = 1U << (width - 1U);
	for (index = 0; index < size; index++) {
		crc ^= (unsigned)data[index] << (width - 8U);
		for (bit = 0U; bit < 8U; bit++) {
			if ((crc & top) != 0U)
				crc = (crc << 1) ^ polynomial;
			else
				crc <<= 1;
			crc &= (top << 1) - 1U;
		}
	}
	return crc;
}

/* The value a coding predicts for sample index from the ones before it. */
static int64_t
test_predict(
	const struct test_coding *coding,
	const int64_t *values,
	unsigned index)
{
	int64_t sum;
	unsigned step;

	/* Linear prediction, or one of the fixed polynomials. */
	if (coding->kind == KIND_LPC) {
		sum = 0;
		for (step = 0; step < coding->order; step++)
			sum += (int64_t)coding->coefficients[step] * values[index - 1U - step];
		return sum >> coding->shift;
	}
	switch (coding->order) {
	case 1:
		return values[index - 1U];
	case 2:
		return 2 * values[index - 1U] - values[index - 2U];
	case 3:
		return 3 * values[index - 1U] - 3 * values[index - 2U] + values[index - 3U];
	case 4:
		return 4 * values[index - 1U] - 6 * values[index - 2U] + 4 * values[index - 3U] - values[index - 4U];
	default:
		return 0;
	}
}

/* Writes one subframe of depth bits for values as coding says (also forbidden codings). */
static void
test_subframe(
	struct test_bits *bits,
	const struct test_coding *coding,
	unsigned depth,
	const int64_t *values,
	unsigned samples)
{
	static int64_t shifted[TEST_SAMPLES];
	int64_t residual;
	uint64_t folded;
	unsigned type;
	unsigned index;
	unsigned part;
	unsigned count;
	unsigned at;
	unsigned zero;
	unsigned parameter_bits;

	/* The header: the kind and the low bits left out. */
	type = coding->kind;
	if (coding->kind == KIND_FIXED)
		type = 8U + coding->order;
	if (coding->kind == KIND_LPC)
		type = 32U + coding->order - 1U;
	test_put(bits, 0U, 1U);
	test_put(bits, type, 6U);
	test_put(bits, coding->wasted != 0U, 1U);
	if (coding->wasted != 0U) {
		for (zero = 1; zero < coding->wasted; zero++)
			test_put(bits, 0U, 1U);
		test_put(bits, 1U, 1U);
	}
	if (coding->wasted >= depth)
		return;
	depth -= coding->wasted;
	for (index = 0; index < samples; index++)
		shifted[index] = values[index] >> coding->wasted;

	/* A constant or verbatim subframe (a reserved kind is written as verbatim). */
	if (coding->kind == KIND_CONSTANT) {
		test_put(bits, (uint64_t)shifted[0], depth);
		return;
	}
	if (coding->kind != KIND_FIXED && coding->kind != KIND_LPC) {
		for (index = 0; index < samples; index++)
			test_put(bits, (uint64_t)shifted[index], depth);
		return;
	}

	/* The warm-up, and LPC's precision, shift and coefficients. */
	for (index = 0; index < coding->order && index < samples; index++)
		test_put(bits, (uint64_t)shifted[index], depth);
	if (coding->kind == KIND_LPC) {
		test_put(bits, coding->precision - 1U, 4U);
		test_put(bits, (uint64_t)coding->shift, 5U);
		for (index = 0; index < coding->order; index++)
			test_put(bits, (uint64_t)coding->coefficients[index], coding->precision);
	}

	/* The residual's method and partitions. */
	test_put(bits, coding->method, 2U);
	test_put(bits, coding->partition_order, 4U);
	parameter_bits = 4U;
	if (coding->method == 1U)
		parameter_bits = 5U;
	at = coding->order;
	for (part = 0; part < (1U << coding->partition_order) && at < samples; part++) {
		count = samples >> coding->partition_order;
		if (part == 0U)
			count -= count < coding->order ? count : coding->order;
		if (coding->param < 0) {
			test_put(bits, (1U << parameter_bits) - 1U, parameter_bits);
			test_put(bits, coding->raw, 5U);
		} else {
			test_put(bits, (uint64_t)coding->param, parameter_bits);
		}
		for (index = 0; index < count && at < samples; index++, at++) {
			residual = shifted[at] - (coding->shift >= 0 ? test_predict(coding, shifted, at) : 0);
			if (coding->param < 0) {
				test_put(bits, (uint64_t)residual, coding->raw);
				continue;
			}
			folded = residual >= 0 ? (uint64_t)residual * 2U : (uint64_t)(-residual) * 2U - 1U;
			for (zero = 0; zero < (folded >> coding->param); zero++)
				test_put(bits, 0U, 1U);
			test_put(bits, 1U, 1U);
			test_put(bits, folded, (unsigned)coding->param);
		}
	}
}

/* Writes a frame for the channels' values (independent or as a coded pair); gives its size. */
static size_t
test_encode(
	struct test_bits *bits,
	const struct flac_stream *stream,
	unsigned assignment,
	unsigned samples,
	int64_t values[8][TEST_SAMPLES],
	const struct test_coding *coding)
{
	static const unsigned depth_codes[33] = { [8] = 1, [12] = 2, [16] = 4, [20] = 5, [24] = 6, [32] = 7 };
	static int64_t coded[8][TEST_SAMPLES];
	unsigned channel;
	unsigned depth;
	unsigned index;
	unsigned crc;
	size_t header;

	/* The header: a 16-bit block size, the stream's rate, frame number 0. */
	memset(bits, 0, sizeof(*bits));
	test_put(bits, 0xfff8U, 16U);
	test_put(bits, 0x70U, 8U);
	test_put(bits, assignment, 4U);
	test_put(bits, depth_codes[stream->bits], 3U);
	test_put(bits, 0U, 1U);
	test_put(bits, 0U, 8U);
	test_put(bits, samples - 1U, 16U);
	header = bits->length;
	test_put(bits, test_crc(bits->data, header, 8U, 0x07U), 8U);

	/* The coded channels: as they are, or a side with the other or the mid. */
	for (channel = 0; channel < stream->channels; channel++)
		for (index = 0; index < samples; index++)
			coded[channel][index] = values[channel][index];
	for (index = 0; index < samples; index++) {
		if (assignment == 8U)
			coded[1][index] = values[0][index] - values[1][index];
		if (assignment == 9U)
			coded[0][index] = values[0][index] - values[1][index];
		if (assignment == 10U) {
			coded[0][index] = (values[0][index] + values[1][index]) >> 1;
			coded[1][index] = values[0][index] - values[1][index];
		}
	}

	/* Each subframe, the side one bit wider. */
	for (channel = 0; channel < stream->channels; channel++) {
		depth = stream->bits;
		if ((assignment == 8U && channel == 1U) || (assignment == 9U && channel == 0U) || (assignment == 10U && channel == 1U))
			depth++;
		test_subframe(bits, &coding[channel], depth, coded[channel], samples);
	}

	/* The footer. */
	test_align(bits);
	crc = test_crc(bits->data, bits->length, 16U, 0x8005U);
	test_put(bits, crc, 16U);
	return bits->length;
}

/* A stream of one block size. */
static void
test_stream_of(
	struct flac_stream *stream,
	unsigned channels,
	unsigned bits,
	unsigned samples)
{
	/* The description the frames are read against. */
	memset(stream, 0, sizeof(*stream));
	stream->block_min = samples;
	stream->block_max = samples;
	stream->rate = 48000;
	stream->channels = channels;
	stream->bits = bits;
}

/* A walk of small steps from start, kept inside depth bits. */
static void
test_walk(
	int64_t *values,
	unsigned samples,
	int64_t start,
	int64_t step,
	unsigned depth)
{
	int64_t value;
	int64_t limit;
	unsigned index;

	/* Each value near the one before. */
	limit = (int64_t)1 << (depth - 1U);
	value = start;
	for (index = 0; index < samples; index++) {
		value += (int64_t)(test_random() % (uint32_t)(2 * step + 1)) - step;
		if (value >= limit)
			value = limit - 1;
		if (value < -limit)
			value = -limit;
		values[index] = value;
	}
}

/* Codes a frame as given and compares the decoded samples with the values. */
static void
test_round(
	const char *name,
	unsigned bits,
	unsigned assignment,
	unsigned channels,
	unsigned samples,
	const struct test_coding *coding,
	int side_heavy,
	unsigned wasted)
{
	static int64_t values[8][TEST_SAMPLES];
	static struct test_bits written;
	struct test_coding codings[8];
	struct flac_stream stream;
	struct flac_header header;
	int32_t *samples_out;
	unsigned char *data;
	int64_t limit;
	int64_t start;
	unsigned channel;
	unsigned index;
	size_t size;
	int same;
	int error;

	/* The values: small walks; for side tests the two sides near opposite ends. */
	limit = (int64_t)1 << (bits - 1U);
	for (channel = 0; channel < channels; channel++) {
		start = 0;
		if (side_heavy)
			start = channel == 0U ? limit - limit / 16 : -(limit - limit / 16);
		test_walk(values[channel], samples, start, 3, bits);
		if (coding->kind == KIND_CONSTANT || (coding->param < 0 && coding->raw == 0U)) {
			for (index = 1; index < samples; index++)
				values[channel][index] = values[channel][0];
		}
		for (index = 0; index < samples && wasted != 0U; index++)
			values[channel][index] = (values[channel][index] >> wasted) * ((int64_t)1 << wasted);
		codings[channel] = *coding;
		codings[channel].wasted = wasted;
	}

	/* The frame and its decoding, in room of exactly the right size. */
	test_stream_of(&stream, channels, bits, samples);
	size = test_encode(&written, &stream, assignment, samples, values, codings);
	data = malloc(size);
	samples_out = malloc((size_t)channels * samples * sizeof(*samples_out));
	if (data == NULL || samples_out == NULL)
		exit(2);
	memcpy(data, written.data, size);
	error = flac_frame_decode(&stream, data, size, &header, samples_out);
	test_check(error == 0, "decode", name, error, 0);
	same = error == 0;
	for (channel = 0; channel < channels && same; channel++)
		for (index = 0; index < samples; index++)
			if (samples_out[(size_t)channel * samples + index] != (int32_t)values[channel][index]) {
				same = 0;
				break;
			}
	test_check(same, "values", name, bits, assignment);
	free(samples_out);
	free(data);
}

/* Every kind of coding at 8, 16, 24 and 32 bits, independent and each coded pair. */
static void
test_codings(void)
{
	static const unsigned depths[4] = { 8, 16, 24, 32 };
	static const unsigned assignments[4] = { 1, 8, 9, 10 };
	struct test_coding coding;
	char name[64];
	unsigned depth;
	unsigned which;
	unsigned order;
	unsigned step;
	unsigned bits;

	for (depth = 0; depth < 4U; depth++) {
		bits = depths[depth];
		for (which = 0; which < 4U; which++) {
			/* Verbatim and constant. */
			memset(&coding, 0, sizeof(coding));
			coding.kind = KIND_VERBATIM;
			snprintf(name, sizeof(name), "verbatim %u/%u", bits, assignments[which]);
			test_round(name, bits, assignments[which], 2, 256, &coding, which != 0U, 0);
			coding.kind = KIND_CONSTANT;
			snprintf(name, sizeof(name), "constant %u/%u", bits, assignments[which]);
			test_round(name, bits, assignments[which], 2, 192, &coding, which != 0U, 0);

			/* The five fixed predictors, 4-bit rice parameters and partitions. */
			for (order = 0; order <= 4U; order++) {
				memset(&coding, 0, sizeof(coding));
				coding.kind = KIND_FIXED;
				coding.order = order;
				coding.param = 7;
				coding.partition_order = order;
				snprintf(name, sizeof(name), "fixed %u %u/%u", order, bits, assignments[which]);
				test_round(name, bits, assignments[which], 2, 256, &coding, which != 0U && order >= 1U, 0);
			}

			/* 5-bit parameters, escaped partitions of raw bits, and one partition per sample. */
			memset(&coding, 0, sizeof(coding));
			coding.kind = KIND_FIXED;
			coding.order = 2;
			coding.method = 1;
			coding.param = 3;
			snprintf(name, sizeof(name), "rice2 %u/%u", bits, assignments[which]);
			test_round(name, bits, assignments[which], 2, 256, &coding, which != 0U, 0);
			coding.param = -1;
			coding.raw = 9;
			coding.partition_order = 3;
			snprintf(name, sizeof(name), "escape %u/%u", bits, assignments[which]);
			test_round(name, bits, assignments[which], 2, 256, &coding, which != 0U, 0);
			coding.order = 1;
			coding.partition_order = 8;
			snprintf(name, sizeof(name), "partitions %u/%u", bits, assignments[which]);
			test_round(name, bits, assignments[which], 2, 256, &coding, which != 0U, 0);

			/* Linear prediction of 1, 8 and 32 orders: the last sample, with small other terms. */
			for (order = 1; order <= 32U; order = order == 1U ? 8U : order * 4U) {
				memset(&coding, 0, sizeof(coding));
				coding.kind = KIND_LPC;
				coding.order = order;
				coding.precision = 15;
				coding.shift = 13;
				coding.coefficients[0] = 1 << 13;
				for (step = 1; step < order; step++)
					coding.coefficients[step] = (step & 1U) != 0U ? 1 : -1;
				coding.method = 1;
				coding.param = 18;
				coding.partition_order = 2;
				snprintf(name, sizeof(name), "lpc %u %u/%u", order, bits, assignments[which]);
				test_round(name, bits, assignments[which], 2, 512, &coding, which != 0U, 0);
			}
		}

		/* Low bits left out, and a frame of one channel. */
		memset(&coding, 0, sizeof(coding));
		coding.kind = KIND_FIXED;
		coding.order = 1;
		coding.param = 4;
		snprintf(name, sizeof(name), "wasted %u", bits);
		test_round(name, bits, 0, 1, 300, &coding, 0, 3);
		coding.kind = KIND_VERBATIM;
		test_round(name, bits, 0, 1, 16, &coding, 0, bits - 1U);
	}

	/* A residual of zero raw bits: a constant run predicted exactly. */
	memset(&coding, 0, sizeof(coding));
	coding.kind = KIND_FIXED;
	coding.order = 1;
	coding.param = -1;
	coding.raw = 0;
	test_round("raw 0", 16, 0, 1, 64, &coding, 0, 0);
}

/* Each forbidden value makes the frame damaged. */
static void
test_forbidden(void)
{
	static int64_t values[8][TEST_SAMPLES];
	static struct test_bits written;
	struct test_coding coding[2];
	struct flac_stream stream;
	struct flac_header header;
	int32_t samples_out[512];
	unsigned which;
	unsigned samples;
	unsigned crc;
	size_t size;
	size_t cut;
	int error;

	for (which = 0; which < 12U; which++) {
		/* A good stereo coding, then one thing forbidden in the first channel. */
		samples = 256;
		test_walk(values[0], samples, 0, 3, 16);
		test_walk(values[1], samples, 0, 3, 16);
		memset(coding, 0, sizeof(coding));
		coding[0].kind = KIND_FIXED;
		coding[0].order = 2;
		coding[0].param = 4;
		coding[1] = coding[0];
		switch (which) {
		case 0:
			coding[0].kind = 2U;
			break;
		case 1:
			coding[0].kind = 13U;
			break;
		case 2:
			coding[0].kind = KIND_LPC;
			coding[0].order = 1;
			coding[0].precision = 16;
			coding[0].coefficients[0] = 1;
			break;
		case 3:
			coding[0].kind = KIND_LPC;
			coding[0].order = 1;
			coding[0].precision = 4;
			coding[0].shift = -1;
			coding[0].coefficients[0] = 1;
			break;
		case 4:
			coding[0].method = 2;
			break;
		case 5:
			coding[0].order = 4;
			coding[0].partition_order = 7;
			break;
		case 6:
			samples = 100;
			coding[0].partition_order = 3;
			break;
		case 7:
			coding[0].wasted = 16;
			break;
		case 8:
			/* A predictor that runs out of range: 16000 times 1000 with no residual. */
			for (size = 0; size < samples; size++)
				values[0][size] = 1000;
			coding[0].kind = KIND_LPC;
			coding[0].order = 1;
			coding[0].precision = 15;
			coding[0].coefficients[0] = 16000;
			coding[0].param = -1;
			coding[0].raw = 0;
			break;
		default:
			break;
		}
		test_stream_of(&stream, 2, 16, samples);
		size = test_encode(&written, &stream, 1, samples, values, coding);
		if (which == 9U)
			written.data[size - 1U] ^= 1U;
		cut = size;
		if (which == 10U)
			cut = size - 1U;
		if (which == 11U) {
			/* A whole byte more before the footer, the CRC-16 right: the frame is not used up. */
			written.data[size - 2U] = 0U;
			crc = test_crc(written.data, size - 1U, 16U, 0x8005U);
			written.data[size - 1U] = (unsigned char)(crc >> 8);
			written.data[size] = (unsigned char)crc;
			cut = size + 1U;
		}
		error = flac_frame_decode(&stream, written.data, cut, &header, samples_out);
		test_check(error == EBADMSG, "forbidden", "frame", error, (long long)which);
	}
}

/* 1 to 8 channels of constant values through the back end: each at its place's gain. */
static void
test_gains(void)
{
	static const float places[8][8][2] = {
		{ { 1.0f, 1.0f } },
		{ { 1, 0 }, { 0, 1 } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0.70710678f } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0 }, { 0, 0.70710678f } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0.70710678f }, { 0.70710678f, 0 }, { 0, 0.70710678f } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0.70710678f }, { 0, 0 }, { 0.70710678f, 0 }, { 0, 0.70710678f } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0.70710678f }, { 0, 0 }, { 0.5f, 0.5f }, { 0.70710678f, 0 }, { 0, 0.70710678f } },
		{ { 1, 0 }, { 0, 1 }, { 0.70710678f, 0.70710678f }, { 0, 0 }, { 0.70710678f, 0 }, { 0, 0.70710678f }, { 0.70710678f, 0 },
		  { 0, 0.70710678f } } };
	static int64_t values[8][TEST_SAMPLES];
	static struct test_bits written;
	struct test_coding coding[8];
	struct flac_stream stream;
	struct media_track track;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound sound;
	unsigned char info[34];
	double sum[2];
	double normal;
	double expected;
	unsigned channels;
	unsigned channel;
	unsigned index;
	unsigned side;
	size_t size;
	int near;
	int error;

	for (channels = 1; channels <= 8U; channels++) {
		/* Constant channels of distinct values. */
		memset(coding, 0, sizeof(coding));
		for (channel = 0; channel < channels; channel++) {
			for (index = 0; index < 2048U; index++)
				values[channel][index] = 1000 * (int64_t)(channel + 1U);
		}
		test_stream_of(&stream, channels, 16, 2048);
		size = test_encode(&written, &stream, channels - 1U, 2048, values, coding);

		/* The track: a STREAMINFO of the frame. */
		memset(info, 0, sizeof(info));
		info[0] = 2048 >> 8;
		info[2] = 2048 >> 8;
		info[10] = (unsigned char)(48000 >> 12);
		info[11] = (unsigned char)(48000 >> 4);
		info[12] = (unsigned char)(((48000 & 15) << 4) | ((channels - 1U) << 1));
		info[13] = 0xf0U;
		memset(&track, 0, sizeof(track));
		track.kind = MEDIA_TRACK_AUDIO;
		track.codec = MEDIA_CODEC_FLAC;
		track.sample_rate = 48000;
		track.channels = channels;
		track.private_data = info;
		track.private_size = sizeof(info);
		error = media_decoder_open(&track, &decoder);
		test_check(error == 0, "open", "gains", error, 0);
		if (error != 0)
			continue;
		memset(&sound, 0, sizeof(sound));
		memset(&packet, 0, sizeof(packet));
		packet.data = written.data;
		packet.size = size;
		test_send(decoder, &packet, &sound, 48000);
		test_send(decoder, NULL, &sound, 48000);
		test_check(sound.frames == 2048U, "frames", "gains", (long long)sound.frames, 2048);

		/* Each side: the channels' values by their gains, over the larger sum of gains when past 1. */
		sum[0] = 0;
		sum[1] = 0;
		for (channel = 0; channel < channels; channel++)
			for (side = 0; side < 2U; side++)
				sum[side] += places[channels - 1U][channel][side];
		normal = sum[0] > sum[1] ? sum[0] : sum[1];
		if (normal < 1.0 || channels == 1U)
			normal = 1.0;
		for (side = 0; side < 2U && sound.frames != 0U; side++) {
			expected = 0;
			for (channel = 0; channel < channels; channel++)
				expected += 1000.0 * (channel + 1U) * places[channels - 1U][channel][side] / normal;
			near = sound.samples[2U * 100U + side] >= expected - 1.0 && sound.samples[2U * 100U + side] <= expected + 1.0;
			test_check(near, "gain", "gains", sound.samples[2U * 100U + side], (long long)expected);
		}
		media_decoder_close(decoder);
		free(sound.samples);
	}
}

/* A damaged frame between two good ones is silence of its length. */
static void
test_silence(void)
{
	static int64_t values[8][TEST_SAMPLES];
	static struct test_bits written;
	static unsigned char frames[3][1U << 14];
	size_t sizes[3];
	struct test_coding coding[2];
	struct flac_stream stream;
	struct media_track track;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound sound;
	unsigned char info[34];
	unsigned frame;
	unsigned index;
	size_t zero;
	int error;

	/* Three frames of 1024 loud verbatim samples, the middle one's footer broken. */
	memset(coding, 0, sizeof(coding));
	coding[0].kind = KIND_VERBATIM;
	coding[1] = coding[0];
	test_stream_of(&stream, 2, 16, 1024);
	for (frame = 0; frame < 3U; frame++) {
		test_walk(values[0], 1024, 20000, 3, 16);
		test_walk(values[1], 1024, -20000, 3, 16);
		sizes[frame] = test_encode(&written, &stream, 1, 1024, values, coding);
		memcpy(frames[frame], written.data, sizes[frame]);
	}
	frames[1][sizes[1] - 1U] ^= 1U;

	/* Through the back end. */
	memset(info, 0, sizeof(info));
	info[0] = 1024 >> 8;
	info[2] = 1024 >> 8;
	info[10] = (unsigned char)(48000 >> 12);
	info[11] = (unsigned char)(48000 >> 4);
	info[12] = (unsigned char)(((48000 & 15) << 4) | (1U << 1));
	info[13] = 0xf0U;
	memset(&track, 0, sizeof(track));
	track.kind = MEDIA_TRACK_AUDIO;
	track.codec = MEDIA_CODEC_FLAC;
	track.sample_rate = 48000;
	track.channels = 2;
	track.private_data = info;
	track.private_size = sizeof(info);
	error = media_decoder_open(&track, &decoder);
	test_check(error == 0, "open", "silence", error, 0);
	if (error != 0)
		return;
	memset(&sound, 0, sizeof(sound));
	for (frame = 0; frame < 3U; frame++) {
		memset(&packet, 0, sizeof(packet));
		packet.data = frames[frame];
		packet.size = sizes[frame];
		packet.pts_us = (int64_t)frame * 1024 * 1000000 / 48000;
		test_send(decoder, &packet, &sound, 48000);
	}
	test_send(decoder, NULL, &sound, 48000);
	test_check(sound.frames == 3072U, "frames", "silence", (long long)sound.frames, 3072);
	zero = 0;
	for (index = 1024; index < 2048U && index < sound.frames; index++)
		if (sound.samples[index * 2U] == 0 && sound.samples[index * 2U + 1U] == 0)
			zero++;
	test_check(zero == 1024U, "silent frames", "silence", (long long)zero, 1024);
	if (sound.frames == 3072U)
		test_check(sound.samples[0] > 10000 && sound.samples[2U * 2048U] > 10000, "sound around", "silence", sound.samples[0], 20000);
	media_decoder_close(decoder);
	free(sound.samples);
}

/* Decodes changed bytes with exactly the room the stream asks; anything but a crash is allowed. */
static void
test_fuzz_case(
	const struct test_seed_frame *seed,
	unsigned char *data,
	size_t size,
	const char *what)
{
	struct flac_header header;
	unsigned char *exact;
	int32_t *samples;
	int error;

	/* Copies of the exact size, so that a read or a write past them is seen. */
	exact = malloc(size + 1U);
	samples = malloc((size_t)seed->stream.channels * seed->stream.block_max * sizeof(*samples));
	if (exact == NULL || samples == NULL)
		exit(2);
	memcpy(exact, data, size);
	error = flac_frame_decode(&seed->stream, exact, size, &header, samples);
	test_check(error == 0 || error == EBADMSG || error == EINVAL || error == EAGAIN, what, "fuzz", error, 0);
	free(samples);
	free(exact);
}

/* Changed and cut frames of files and of the test's own codings, their CRC-16 made right. */
static void
test_fuzz(
	const char *folder,
	unsigned long rounds)
{
	static const char *const names[] = {
		"l8-s16-c2-44100.flac", "l12-s32-c6-96000.flac", "l5-s32-c2-192000.flac", "stereo48.flac" };
	static struct test_seed_frame seeds[TEST_SEEDS];
	static unsigned char copy[1U << 18];
	struct flac_stream stream;
	struct media_file *file;
	struct media_packet packet;
	struct flac_header header;
	unsigned count;
	unsigned which;
	unsigned taken;
	unsigned long round;
	unsigned change;
	unsigned changes;
	unsigned seed;
	size_t size;
	size_t from;
	size_t length;
	unsigned crc;
	int error;

	/* A few frames of each file. */
	count = 0;
	for (which = 0; which < 4U; which++) {
		file = test_open(folder, names[which], &stream);
		for (taken = 0; taken < 8U && count < TEST_SEEDS; taken++) {
			error = media_file_read(file, &packet);
			if (error != 0 || packet.size > sizeof(copy) - 2U)
				break;
			seeds[count].data = malloc(packet.size);
			if (seeds[count].data == NULL)
				exit(2);
			memcpy(seeds[count].data, packet.data, packet.size);
			seeds[count].size = packet.size;
			seeds[count].stream = stream;
			count++;
		}
		media_file_close(file);
	}
	test_check(count >= 16U, "seeds", "fuzz", count, 16);

	/* One to four bytes changed, half the time only after the header, the CRC-16 made right. */
	for (round = 0; round < rounds; round++) {
		seed = test_random() % count;
		size = seeds[seed].size;
		memcpy(copy, seeds[seed].data, size);
		from = 0;
		error = flac_header_read(copy, size, &seeds[seed].stream, &header);
		if (error == 0 && (round & 1U) != 0U)
			from = header.size;
		changes = 1U + test_random() % 4U;
		for (change = 0; change < changes; change++)
			copy[from + test_random() % (size - 2U - from)] ^= (unsigned char)(1U << (test_random() % 8U));
		crc = test_crc(copy, size - 2U, 16U, 0x8005U);
		copy[size - 2U] = (unsigned char)(crc >> 8);
		copy[size - 1U] = (unsigned char)crc;
		test_fuzz_case(&seeds[seed], copy, size, "changed");
	}

	/* Every length of a few frames, as cut and with the CRC-16 made right. */
	for (seed = 0; seed < count; seed += 7U) {
		for (length = 0; length <= seeds[seed].size; length++) {
			memcpy(copy, seeds[seed].data, length);
			test_fuzz_case(&seeds[seed], copy, length, "cut");
			if (length < 2U)
				continue;
			crc = test_crc(copy, length - 2U, 16U, 0x8005U);
			copy[length - 2U] = (unsigned char)(crc >> 8);
			copy[length - 1U] = (unsigned char)crc;
			test_fuzz_case(&seeds[seed], copy, length, "cut, checked");
		}
	}
	for (seed = 0; seed < count; seed++)
		free(seeds[seed].data);
}

/* The 60-second file decoded through the reader and the back end, timed. */
static void
test_time(
	const char *folder)
{
	struct flac_stream stream;
	struct media_file *file;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound sound;
	struct timespec start;
	struct timespec stop;
	double seconds;
	int error;

	/* Everything from the open to the last sample. */
	clock_gettime(CLOCK_MONOTONIC, &start);
	file = test_open(folder, "minute.flac", &stream);
	error = media_decoder_open(media_file_track(file, 0), &decoder);
	test_check(error == 0, "open", "time", error, 0);
	if (error != 0)
		return;
	memset(&sound, 0, sizeof(sound));
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;
		test_send(decoder, &packet, &sound, 44100);
	}
	test_send(decoder, NULL, &sound, 44100);
	clock_gettime(CLOCK_MONOTONIC, &stop);
	seconds = (double)(stop.tv_sec - start.tv_sec) + (double)(stop.tv_nsec - start.tv_nsec) / 1.0e9;
	printf("flac-decode time: %zu frames of 60 s in %.3f s\n", sound.frames, seconds);
	media_decoder_close(decoder);
	media_file_close(file);
	free(sound.samples);
}

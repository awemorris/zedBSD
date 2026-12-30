/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the FLAC reader (tests/flac-reader-host-test.sh makes the files and
 * ffprobe's list of their packets in the folder named on the command line):
 * the track, the packets and their times, the lengths and the seeks of a file
 * and of a source; streams the test builds itself (variable blocks, every
 * sample size, a false sync inside a frame, seek tables, ID3v2, other metadata,
 * no length); damaged, cut and refused files.
 */

#include "userland/desktop/mediafile/mediafile.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The seeks made on each file and source. */
#define TEST_SEEKS		100U

/* The most bytes a case of the damaged files may take, in seconds. */
#define TEST_CASE_SECONDS	1.0

/* The most frames a built stream has. */
#define TEST_FRAMES		400U

/* A packet as it was read: its bytes (a copy) and its time. */
struct test_packet {
	unsigned char *data;
	size_t size;
	int64_t pts_us;
};

/* Every packet of a file, read from the start. */
struct test_stream {
	struct test_packet *packets;
	size_t count;
	size_t room;
	int64_t duration_us;
	int64_t end_us;
	uint64_t dropped;
};

/* A file held in memory and read as a source. */
struct test_memory {
	const unsigned char *data;
	size_t size;
};

/* Bytes built bit by bit, the first bit highest. */
struct test_bits {
	unsigned char *data;
	size_t length;
	size_t room;
	unsigned pending;
	int count;
};

/* A stream the test builds: its bytes, and where each frame is and its first sample. */
struct test_built {
	struct test_bits bits;
	size_t offset[TEST_FRAMES];
	size_t size[TEST_FRAMES];
	uint64_t number[TEST_FRAMES];
	size_t frames;
	size_t first;
	uint64_t samples;
};

/* What a built stream is made of. */
struct test_shape {
	int variable;
	unsigned rate;
	unsigned channels;
	unsigned bits;
	unsigned block_min;
	unsigned block_max;
	uint64_t total;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, const char *name, long long got, long long want);
static uint32_t test_random(void);
static unsigned char *test_load(const char *folder, const char *name, size_t *size);
static void test_save(const char *path, const unsigned char *data, size_t size);
static int test_memory_read(void *context, uint64_t offset, void *data, size_t size);
static int test_open_memory(struct test_memory *memory, const unsigned char *data, size_t size, struct media_file **file);
static void test_read_all(struct media_file *file, struct test_stream *stream);
static void test_free(struct test_stream *stream);
static int64_t test_time(uint64_t number, unsigned rate);
static void test_file_case(const char *folder, const char *name, unsigned rate, unsigned channels, long long samples);
static void test_probe(const char *folder, const char *name, const unsigned char *data, unsigned rate, const struct test_stream *stream);
static void test_seeks(const char *name, struct media_file *file, const struct test_stream *stream);
static void test_put(struct test_bits *bits, uint64_t value, unsigned count);
static void test_align(struct test_bits *bits);
static unsigned test_crc(const unsigned char *data, size_t size, unsigned width, unsigned polynomial);
static size_t test_header(unsigned char *header, const struct test_shape *shape, uint64_t number, unsigned samples);
static void test_frame(struct test_built *built, const struct test_shape *shape, unsigned samples, const unsigned char *inject, size_t inject_size);
static void test_stream_start(struct test_built *built, const struct test_shape *shape, const unsigned char *seektable, size_t seektable_size);
static void test_stream_make(struct test_built *built, const struct test_shape *shape, const unsigned *sizes, size_t count);
static void test_built_case(const char *folder, const char *name, const struct test_built *built, const struct test_shape *shape, const unsigned char *data, size_t size, size_t skip, uint64_t dropped);
static void test_built_streams(const char *folder);
static void test_seek_tables(const char *folder);
static void test_refused(const char *folder);
static void test_damaged(const char *folder);
static void test_exercise(const unsigned char *data, size_t size, const char *what);

/*
 * Runs every case over the folder's files.
 */
int
main(
	int argc,
	char **argv)
{
	char path[1024];
	char name[256];
	FILE *list;
	unsigned rate;
	unsigned channels;
	long long samples;
	int fields;

	/* The folder of the files. */
	if (argc != 2)
		return 2;

	/* Each file the script made. */
	snprintf(path, sizeof(path), "%s/list", argv[1]);
	list = fopen(path, "r");
	if (list == NULL)
		return 2;
	for (;;) {
		fields = fscanf(list, "%255s %u %u %lld", name, &rate, &channels, &samples);
		if (fields != 4)
			break;
		test_file_case(argv[1], name, rate, channels, samples);
	}
	fclose(list);

	/* The streams the test builds, then the refused and the damaged ones. */
	test_built_streams(argv[1]);
	test_seek_tables(argv[1]);
	test_refused(argv[1]);
	test_damaged(argv[1]);

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("flac-reader-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("flac-reader-host-test: PASS (%lu checks)\n", test_checks);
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

/* Writes bytes to a file. */
static void
test_save(
	const char *path,
	const unsigned char *data,
	size_t size)
{
	FILE *output;
	size_t written;

	/* All of them, or the test cannot go on. */
	output = fopen(path, "wb");
	if (output == NULL)
		exit(2);
	written = fwrite(data, 1, size, output);
	if (written != size)
		exit(2);
	fclose(output);
}

/* Reads a source's bytes from memory. */
static int
test_memory_read(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	struct test_memory *memory;

	/* Past the end is refused. */
	memory = context;
	if (offset > memory->size || size > memory->size - offset)
		return EINVAL;

	/* The bytes. */
	memcpy(data, memory->data + offset, size);
	return 0;
}

/* Opens bytes in memory as a source. */
static int
test_open_memory(
	struct test_memory *memory,
	const unsigned char *data,
	size_t size,
	struct media_file **file)
{
	struct media_source source;
	int error;

	/* The source. */
	memory->data = data;
	memory->size = size;
	source.read_at = test_memory_read;
	source.size = size;
	source.context = memory;

	/* The open. */
	error = media_file_open_source(&source, file);
	return error;
}

/* Reads every packet, keeping copies, and the file's length and drops. */
static void
test_read_all(
	struct media_file *file,
	struct test_stream *stream)
{
	const struct media_track *track;
	struct media_packet packet;
	struct test_packet *more;
	int error;

	/* The length before the reading. */
	memset(stream, 0, sizeof(*stream));
	track = media_file_track(file, 0);
	stream->duration_us = media_file_duration_us(file);
	stream->end_us = track->end_us;

	/* Each packet. */
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;
		if (stream->count == stream->room) {
			stream->room = stream->room * 2U + 64U;
			more = realloc(stream->packets, stream->room * sizeof(*more));
			if (more == NULL)
				exit(2);
			stream->packets = more;
		}
		stream->packets[stream->count].data = malloc(packet.size + 1U);
		if (stream->packets[stream->count].data == NULL)
			exit(2);
		memcpy(stream->packets[stream->count].data, packet.data, packet.size);
		stream->packets[stream->count].size = packet.size;
		stream->packets[stream->count].pts_us = packet.pts_us;
		stream->count++;
	}

	/* The end and the drops. */
	test_check(error == ENODATA, "end", "read", error, ENODATA);
	stream->dropped = media_file_dropped(file);
}

/* Lets the copies go. */
static void
test_free(
	struct test_stream *stream)
{
	size_t index;

	/* Each packet and the array. */
	for (index = 0; index < stream->count; index++)
		free(stream->packets[index].data);
	free(stream->packets);
}

/* Gives a sample's time in microseconds, cut down. */
static int64_t
test_time(
	uint64_t number,
	unsigned rate)
{
	/* Whole seconds and the rest. */
	return (int64_t)(number / rate * 1000000U + number % rate * 1000000U / rate);
}

/* One file of ffmpeg's: the track, the packets against ffprobe, the length and the seeks. */
static void
test_file_case(
	const char *folder,
	const char *name,
	unsigned rate,
	unsigned channels,
	long long samples)
{
	char path[1024];
	struct test_memory memory;
	struct test_stream stream;
	struct media_file *file;
	const struct media_track *track;
	const char *format;
	unsigned char *data;
	size_t size;
	int64_t duration;
	int compared;
	int error;

	/* The open. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	data = test_load(folder, name, &size);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", name, error, 0);
	if (error != 0) {
		free(data);
		return;
	}

	/* The track. */
	format = media_file_format_name(file);
	compared = strcmp(format, "flac");
	test_check(compared == 0, "format", name, compared, 0);
	track = media_file_track(file, 0);
	test_check(media_file_track_count(file) == 1U, "tracks", name, media_file_track_count(file), 1);
	test_check(track->kind == MEDIA_TRACK_AUDIO, "kind", name, track->kind, MEDIA_TRACK_AUDIO);
	test_check(track->codec == MEDIA_CODEC_FLAC, "codec", name, track->codec, MEDIA_CODEC_FLAC);
	test_check(track->sample_rate == rate, "rate", name, track->sample_rate, rate);
	test_check(track->channels == channels, "channels", name, track->channels, channels);
	compared = -1;
	if (track->private_size == 34U)
		compared = memcmp(track->private_data, data + 8, 34U);
	test_check(compared == 0, "private", name, (long long)track->private_size, 34);

	/* The packets, their times and the length. */
	test_read_all(file, &stream);
	duration = test_time((uint64_t)samples, rate);
	test_check(stream.duration_us == duration, "duration", name, stream.duration_us, duration);
	test_check(stream.end_us == duration, "end_us", name, stream.end_us, duration);
	test_check(stream.dropped == 0U, "dropped", name, (long long)stream.dropped, 0);
	test_probe(folder, name, data, rate, &stream);

	/* The seeks, of the file and then of a source. */
	test_seeks(name, file, &stream);
	media_file_close(file);
	error = test_open_memory(&memory, data, size, &file);
	test_check(error == 0, "open source", name, error, 0);
	if (error == 0) {
		test_seeks(name, file, &stream);
		media_file_close(file);
	}

	/* Done. */
	test_free(&stream);
	free(data);
}

/* Compares the packets with ffprobe's: how many, their sizes, bytes and times. */
static void
test_probe(
	const char *folder,
	const char *name,
	const unsigned char *data,
	unsigned rate,
	const struct test_stream *stream)
{
	char path[1024];
	FILE *probe;
	unsigned long long pts;
	unsigned long long size;
	unsigned long long pos;
	size_t index;
	int64_t time;
	int compared;
	int fields;

	/* ffprobe's list. */
	snprintf(path, sizeof(path), "%s/%s.probe", folder, name);
	probe = fopen(path, "r");
	if (probe == NULL)
		exit(2);

	/* Each line against the packet at the same place. */
	index = 0;
	for (;;) {
		fields = fscanf(probe, "%llu,%llu,%llu", &pts, &size, &pos);
		if (fields != 3)
			break;
		if (index >= stream->count)
			break;
		time = test_time(pts, rate);
		test_check(stream->packets[index].size == size, "size", name, (long long)stream->packets[index].size, (long long)size);
		test_check(stream->packets[index].pts_us == time, "pts", name, stream->packets[index].pts_us, time);
		compared = -1;
		if (stream->packets[index].size == size)
			compared = memcmp(stream->packets[index].data, data + pos, size);
		test_check(compared == 0, "bytes", name, (long long)index, 0);
		index++;
	}
	test_check(fields != 3 && index == stream->count, "count", name, (long long)stream->count, (long long)index);
	fclose(probe);
}

/* Seeks to random times and frame boundaries: the next packet is the last one not after the time. */
static void
test_seeks(
	const char *name,
	struct media_file *file,
	const struct test_stream *stream)
{
	struct media_packet packet;
	int64_t time;
	unsigned seek;
	size_t index;
	size_t want;
	int compared;
	int error;

	/* Nothing to seek in. */
	if (stream->count == 0U)
		return;

	/* The times: random ones, a frame's own and the microsecond before it. */
	for (seek = 0; seek < TEST_SEEKS; seek++) {
		index = test_random() % stream->count;
		time = stream->packets[index].pts_us;
		if (seek % 3U == 1U)
			time -= 1;
		if (seek % 3U == 2U && stream->end_us > 0)
			time = (int64_t)(test_random() % (uint32_t)(stream->end_us));

		/* The last packet whose time is not after it. */
		want = 0;
		while (want + 1U < stream->count && stream->packets[want + 1U].pts_us <= time)
			want++;

		/* A time inside a frame that was passed over (frames of one size here) gives the next one, or the end. */
		if (stream->dropped != 0U && stream->count > 1U &&
		    time > stream->packets[want].pts_us + (stream->packets[1].pts_us - stream->packets[0].pts_us) + 1)
			want++;

		/* The seek and one read. */
		error = media_file_seek(file, time);
		test_check(error == 0, "seek", name, error, 0);
		error = media_file_read(file, &packet);
		if (want >= stream->count) {
			test_check(error == ENODATA, "read in a cut end", name, error, ENODATA);
			continue;
		}
		test_check(error == 0, "read after seek", name, error, 0);
		if (error != 0)
			continue;
		compared = -1;
		if (packet.size == stream->packets[want].size)
			compared = memcmp(packet.data, stream->packets[want].data, packet.size);
		test_check(compared == 0 && packet.pts_us == stream->packets[want].pts_us, "seek frame", name, packet.pts_us, stream->packets[want].pts_us);
	}

	/* A time before the start gives the first packet; far past the end gives the end. */
	error = media_file_seek(file, -5);
	test_check(error == 0, "seek before", name, error, 0);
	error = media_file_read(file, &packet);
	test_check(error == 0 && packet.pts_us == stream->packets[0].pts_us, "first", name, error, 0);
	error = media_file_seek(file, INT64_MAX);
	test_check(error == 0, "seek past", name, error, 0);
	error = media_file_read(file, &packet);
	test_check(error == ENODATA, "past end", name, error, ENODATA);
	test_check(media_file_dropped(file) == stream->dropped, "seek drops", name, (long long)media_file_dropped(file), (long long)stream->dropped);
}

/* Appends count bits of value, the highest first. */
static void
test_put(
	struct test_bits *bits,
	uint64_t value,
	unsigned count)
{
	unsigned char *more;
	unsigned bit;

	/* A bit at a time into the pending byte. */
	while (count > 0U) {
		count--;
		bit = (unsigned)(value >> count) & 1U;
		bits->pending = (bits->pending << 1) | bit;
		bits->count++;
		if (bits->count < 8)
			continue;
		if (bits->length == bits->room) {
			bits->room = bits->room * 2U + 4096U;
			more = realloc(bits->data, bits->room);
			if (more == NULL)
				exit(2);
			bits->data = more;
		}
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

/* Writes a frame header with a 16-bit block size and the stream's rate; gives its size. */
static size_t
test_header(
	unsigned char *header,
	const struct test_shape *shape,
	uint64_t number,
	unsigned samples)
{
	static const unsigned depth[33] = { [8] = 1, [12] = 2, [16] = 4, [20] = 5, [24] = 6, [32] = 7 };
	size_t at;
	unsigned length;
	unsigned index;

	/* The sync, the blocking, the block size code 7, the rate code 0, the channels and depth. */
	header[0] = 0xffU;
	header[1] = (unsigned char)(0xf8U | (unsigned)shape->variable);
	header[2] = 0x70U;
	header[3] = (unsigned char)(((shape->channels - 1U) << 4) | (depth[shape->bits] << 1));

	/* The number as UTF-8 codes it. */
	at = 4;
	if (number < 0x80U) {
		header[at++] = (unsigned char)number;
	} else {
		length = 2U;
		while (number >= (1ULL << (5U * length + 1U)))
			length++;
		header[at++] = (unsigned char)((0xffU << (8U - length)) | (number >> (6U * (length - 1U))));
		for (index = length - 1U; index > 0U; index--)
			header[at++] = (unsigned char)(0x80U | ((number >> (6U * (index - 1U))) & 0x3fU));
	}

	/* The block size less one, then the CRC-8. */
	header[at++] = (unsigned char)((samples - 1U) >> 8);
	header[at++] = (unsigned char)(samples - 1U);
	header[at] = (unsigned char)test_crc(header, at, 8U, 0x07U);
	return at + 1U;
}

/* Appends a frame of verbatim random samples; inject replaces bytes of the first channel's samples. */
static void
test_frame(
	struct test_built *built,
	const struct test_shape *shape,
	unsigned samples,
	const unsigned char *inject,
	size_t inject_size)
{
	struct test_bits *bits;
	unsigned char header[24];
	size_t header_size;
	size_t start;
	size_t index;
	size_t at;
	uint64_t number;
	unsigned channel;
	unsigned sample;
	unsigned value;
	unsigned crc;

	/* The number: the frame's in a fixed stream, the first sample's in a variable one. */
	number = built->samples;
	if (!shape->variable)
		number = built->frames;
	header_size = test_header(header, shape, number, samples);
	bits = &built->bits;
	start = bits->length;
	for (index = 0; index < header_size; index++)
		test_put(bits, header[index], 8U);

	/* Each channel: a verbatim subframe of random samples. */
	for (channel = 0; channel < shape->channels; channel++) {
		test_put(bits, 0x02U, 8U);
		for (sample = 0; sample < samples; sample++) {
			value = test_random();
			test_put(bits, value, shape->bits);
		}
		test_align(bits);
	}

	/* The bytes of a false header, a few samples in. */
	if (inject != NULL) {
		at = start + header_size + 1U + 20U;
		memcpy(bits->data + at, inject, inject_size);
	}

	/* The CRC-16 over the frame. */
	test_align(bits);
	crc = test_crc(bits->data + start, bits->length - start, 16U, 0x8005U);
	test_put(bits, crc, 16U);

	/* Where it is. */
	built->offset[built->frames] = start;
	built->size[built->frames] = bits->length - start;
	built->number[built->frames] = built->samples;
	built->frames++;
	built->samples += samples;
}

/* Starts a stream: the marker, STREAMINFO and, if given, a seek table. */
static void
test_stream_start(
	struct test_built *built,
	const struct test_shape *shape,
	const unsigned char *seektable,
	size_t seektable_size)
{
	struct test_bits *bits;
	size_t index;

	/* The marker and STREAMINFO. */
	memset(built, 0, sizeof(*built));
	bits = &built->bits;
	test_put(bits, 0x664c6143U, 32U);
	test_put(bits, seektable == NULL ? 0x80U : 0x00U, 8U);
	test_put(bits, 34U, 24U);
	test_put(bits, shape->block_min, 16U);
	test_put(bits, shape->block_max, 16U);
	test_put(bits, 0U, 24U);
	test_put(bits, 0U, 24U);
	test_put(bits, shape->rate, 20U);
	test_put(bits, shape->channels - 1U, 3U);
	test_put(bits, shape->bits - 1U, 5U);
	test_put(bits, shape->total, 36U);
	for (index = 0; index < 16U; index++)
		test_put(bits, 0U, 8U);

	/* The seek table. */
	if (seektable != NULL) {
		test_put(bits, 0x83U, 8U);
		test_put(bits, seektable_size, 24U);
		for (index = 0; index < seektable_size; index++)
			test_put(bits, seektable[index], 8U);
	}
	built->first = bits->length;
}

/* Builds a whole stream of frames of the sizes. */
static void
test_stream_make(
	struct test_built *built,
	const struct test_shape *shape,
	const unsigned *sizes,
	size_t count)
{
	size_t index;

	/* The start and each frame. */
	test_stream_start(built, shape, NULL, 0U);
	for (index = 0; index < count; index++)
		test_frame(built, shape, sizes[index], NULL, 0U);
}

/* Opens data (saved as a file, so the unknown length is searched) and compares the packets with the built frames, skipping frame skip. */
static void
test_built_case(
	const char *folder,
	const char *name,
	const struct test_built *built,
	const struct test_shape *shape,
	const unsigned char *data,
	size_t size,
	size_t skip,
	uint64_t dropped)
{
	char path[1024];
	struct test_stream stream;
	struct media_file *file;
	size_t frame;
	size_t index;
	int64_t time;
	size_t prefix;
	int compared;
	int error;

	/* The file. */
	snprintf(path, sizeof(path), "%s/built.flac", folder);
	test_save(path, data, size);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", name, error, 0);
	if (error != 0)
		return;
	test_read_all(file, &stream);

	/* The frames the reader should give, all but the skipped one. */
	prefix = 0;
	while (prefix + 4U < size && memcmp(data + prefix, "fLaC", 4) != 0)
		prefix++;
	index = 0;
	for (frame = 0; frame < built->frames; frame++) {
		if (frame == skip)
			continue;
		if (index >= stream.count)
			break;
		time = test_time(built->number[frame], shape->rate);
		compared = -1;
		if (stream.packets[index].size == built->size[frame])
			compared = memcmp(stream.packets[index].data, built->bits.data + built->offset[frame], built->size[frame]);
		test_check(compared == 0, "bytes", name, (long long)stream.packets[index].size, (long long)built->size[frame]);
		test_check(stream.packets[index].pts_us == time, "pts", name, stream.packets[index].pts_us, time);
		index++;
	}
	frame = built->frames;
	if (skip < built->frames)
		frame--;
	test_check(stream.count == frame, "count", name, (long long)stream.count, (long long)frame);
	test_check(stream.dropped == dropped, "dropped", name, (long long)stream.dropped, (long long)dropped);

	/* The seeks. */
	test_seeks(name, file, &stream);
	media_file_close(file);
	test_free(&stream);
}

/* The streams the test builds: the blockings, sample sizes, a false sync, ID3v2, other metadata, no length, damage. */
static void
test_built_streams(
	const char *folder)
{
	static const unsigned fixed[6] = { 1000, 1000, 1000, 1000, 1000, 300 };
	static const unsigned variable[6] = { 100, 4096, 16, 1000, 4096, 32 };
	static const unsigned depths[6] = { 8, 12, 16, 20, 24, 32 };
	char path[1024];
	struct test_built built;
	struct test_built other;
	struct test_shape shape;
	struct test_memory memory;
	struct media_file *file;
	struct test_stream stream;
	unsigned char fake[16];
	unsigned char *data;
	char name[64];
	size_t fake_size;
	size_t size;
	size_t index;
	size_t at;
	int64_t duration;
	unsigned blocks;
	int error;

	/* A fixed stream with a short last frame, and a variable one. */
	shape.variable = 0;
	shape.rate = 44100;
	shape.channels = 2;
	shape.bits = 16;
	shape.block_min = 1000;
	shape.block_max = 1000;
	shape.total = 5300;
	test_stream_make(&built, &shape, fixed, 6);
	test_built_case(folder, "fixed", &built, &shape, built.bits.data, built.bits.length, SIZE_MAX, 0);
	free(built.bits.data);
	shape.variable = 1;
	shape.block_min = 16;
	shape.block_max = 4096;
	shape.total = 9340;
	test_stream_make(&built, &shape, variable, 6);
	test_built_case(folder, "variable", &built, &shape, built.bits.data, built.bits.length, SIZE_MAX, 0);

	/* The same with no length: a file finds it at its end, a source keeps 0. */
	free(built.bits.data);
	shape.total = 0;
	test_stream_make(&built, &shape, variable, 6);
	snprintf(path, sizeof(path), "%s/built.flac", folder);
	test_save(path, built.bits.data, built.bits.length);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", "no length", error, 0);
	if (error == 0) {
		duration = test_time(9340, 44100);
		test_check(media_file_duration_us(file) == duration, "found length", "no length", media_file_duration_us(file), duration);
		media_file_close(file);
	}
	error = test_open_memory(&memory, built.bits.data, built.bits.length, &file);
	test_check(error == 0, "open source", "no length", error, 0);
	if (error == 0) {
		test_check(media_file_duration_us(file) == 0, "source length", "no length", media_file_duration_us(file), 0);
		test_read_all(file, &stream);
		test_seeks("no length source", file, &stream);
		test_free(&stream);
		media_file_close(file);
	}
	free(built.bits.data);

	/* Every sample size, in three channels. */
	for (index = 0; index < 6U; index++) {
		shape.variable = 0;
		shape.channels = 3;
		shape.bits = depths[index];
		shape.block_min = 512;
		shape.block_max = 512;
		shape.total = 512U * 4U;
		test_stream_start(&built, &shape, NULL, 0U);
		for (blocks = 0; blocks < 4U; blocks++)
			test_frame(&built, &shape, 512, NULL, 0U);
		snprintf(name, sizeof(name), "%u-bit", depths[index]);
		test_built_case(folder, name, &built, &shape, built.bits.data, built.bits.length, SIZE_MAX, 0);
		free(built.bits.data);
	}

	/* A false sync inside frame 1: the very header of frame 2, with its CRC-8 and number. */
	shape.variable = 0;
	shape.channels = 2;
	shape.bits = 16;
	shape.block_min = 512;
	shape.block_max = 512;
	shape.total = 512U * 4U;
	fake_size = test_header(fake, &shape, 2U, 512);
	test_stream_start(&built, &shape, NULL, 0U);
	test_frame(&built, &shape, 512, NULL, 0U);
	test_frame(&built, &shape, 512, fake, fake_size);
	test_frame(&built, &shape, 512, NULL, 0U);
	test_frame(&built, &shape, 512, NULL, 0U);
	test_built_case(folder, "false sync", &built, &shape, built.bits.data, built.bits.length, SIZE_MAX, 0);

	/* One byte of a frame's samples changed: that frame is passed over. */
	size = built.bits.length;
	data = malloc(size + 64U);
	if (data == NULL)
		exit(2);
	memcpy(data, built.bits.data, size);
	data[built.offset[2] + 100U] ^= 0x5aU;
	test_built_case(folder, "damaged samples", &built, &shape, data, size, 2U, 1U);

	/* The last frame cut: it is not given. */
	test_built_case(folder, "cut", &built, &shape, built.bits.data, size - 10U, 3U, 1U);

	/* ID3v2 tags before the marker. */
	memcpy(data, "ID3\x04\x00\x00\x00\x00\x00\x14", 10);
	memset(data + 10, 0, 20);
	memcpy(data + 30, built.bits.data, size);
	test_built_case(folder, "id3", &built, &shape, data, size + 30U, SIZE_MAX, 0);
	free(data);

	/* Padding, an application block, a picture and an unknown kind after STREAMINFO. */
	data = malloc(size + 64U);
	if (data == NULL)
		exit(2);
	memcpy(data, built.bits.data, 42U);
	data[4] = 0x00U;
	at = 42;
	memcpy(data + at, "\x01\x00\x00\x08\x00\x00\x00\x00\x00\x00\x00\x00", 12);
	at += 12;
	memcpy(data + at, "\x02\x00\x00\x04test", 8);
	at += 8;
	memcpy(data + at, "\x06\x00\x00\x02xx", 6);
	at += 6;
	memcpy(data + at, "\xe4\x00\x00\x02yy", 6);
	at += 6;
	memcpy(data + at, built.bits.data + 42U, size - 42U);
	test_built_case(folder, "metadata", &built, &shape, data, size + at - 42U, SIZE_MAX, 0);

	/* The kind no stream has. */
	data[42 + 12 + 8] = 0x7fU;
	error = test_open_memory(&memory, data, size + at - 42U, &file);
	test_check(error == EINVAL, "kind 127", "metadata", error, EINVAL);
	if (error == 0)
		media_file_close(file);
	free(data);

	/* A frame whose header is changed takes the one before it with it: its end is not found. */
	memset(&other, 0, sizeof(other));
	data = malloc(size);
	if (data == NULL)
		exit(2);
	memcpy(data, built.bits.data, size);
	data[built.offset[2] + 3U] ^= 0x02U;
	snprintf(path, sizeof(path), "%s/built.flac", folder);
	test_save(path, data, size);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", "damaged header", error, 0);
	if (error == 0) {
		test_read_all(file, &stream);
		test_check(stream.count == 2U, "count", "damaged header", (long long)stream.count, 2);
		test_check(stream.dropped == 1U, "dropped", "damaged header", (long long)stream.dropped, 1);
		test_free(&stream);
		media_file_close(file);
	}
	free(data);
	free(built.bits.data);
}

/* A long stream with a seek table, right and wrong. */
static void
test_seek_tables(
	const char *folder)
{
	struct test_built built;
	struct test_built made;
	struct test_shape shape;
	unsigned char table[18 * 8];
	uint64_t sample;
	uint64_t offset;
	size_t point;
	size_t index;
	unsigned frame;
	unsigned variant;
	unsigned byte;

	/* The frames' places, from a stream without a table. */
	shape.variable = 0;
	shape.rate = 48000;
	shape.channels = 2;
	shape.bits = 16;
	shape.block_min = 1000;
	shape.block_max = 1000;
	shape.total = 300U * 1000U;
	test_stream_start(&built, &shape, NULL, 0U);
	for (frame = 0; frame < 300U; frame++)
		test_frame(&built, &shape, 1000, NULL, 0U);

	/* Right points; points at wrong places; points out of order and placeholders. */
	for (variant = 0; variant < 3U; variant++) {
		for (point = 0; point < 8U; point++) {
			index = point * 40U;
			sample = built.number[index];
			offset = built.offset[index] - built.first;
			if (variant == 1U)
				offset += 7U + point * 1000U;
			if (variant == 2U && point % 2U == 0U)
				sample = UINT64_MAX;
			if (variant == 2U && point == 3U)
				offset = UINT64_MAX;
			for (byte = 0; byte < 8U; byte++) {
				table[point * 18U + byte] = (unsigned char)(sample >> (56U - 8U * byte));
				table[point * 18U + 8U + byte] = (unsigned char)(offset >> (56U - 8U * byte));
			}
			table[point * 18U + 16U] = 0x03U;
			table[point * 18U + 17U] = 0xe8U;
		}
		test_stream_start(&made, &shape, table, sizeof(table));
		for (frame = 0; frame < built.frames; frame++) {
			made.offset[frame] = made.first + built.offset[frame] - built.first;
			made.size[frame] = built.size[frame];
			made.number[frame] = built.number[frame];
		}
		for (index = built.first; index < built.bits.length; index++)
			test_put(&made.bits, built.bits.data[index], 8U);
		made.frames = built.frames;
		test_built_case(folder, variant == 0U ? "seek table" : variant == 1U ? "wrong seek table" : "odd seek table",
				&made, &shape, made.bits.data, made.bits.length, SIZE_MAX, 0);
		free(made.bits.data);
	}
	free(built.bits.data);
}

/* Files the reader refuses or ends at once. */
static void
test_refused(
	const char *folder)
{
	static const unsigned sizes[2] = { 100, 100 };
	struct test_built built;
	struct test_shape shape;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	unsigned char *data;
	size_t size;
	unsigned which;
	int error;

	/* The stream that is changed. */
	(void)folder;
	shape.variable = 0;
	shape.rate = 44100;
	shape.channels = 2;
	shape.bits = 16;
	shape.block_min = 100;
	shape.block_max = 100;
	shape.total = 200;
	test_stream_make(&built, &shape, sizes, 2);
	size = built.bits.length;
	data = malloc(size);
	if (data == NULL)
		exit(2);

	/* The marker alone, no STREAMINFO first, rate 0, block under 16, bits under 4, a block past the end. */
	for (which = 0; which < 6U; which++) {
		memcpy(data, built.bits.data, size);
		switch (which) {
		case 0:
			error = test_open_memory(&memory, data, 4U, &file);
			break;
		case 1:
			data[4] = 0x81U;
			error = test_open_memory(&memory, data, size, &file);
			break;
		case 2:
			data[18] = 0U;
			data[19] = 0U;
			data[20] &= 0x0fU;
			error = test_open_memory(&memory, data, size, &file);
			break;
		case 3:
			data[10] = 0U;
			data[11] = 8U;
			error = test_open_memory(&memory, data, size, &file);
			break;
		case 4:
			data[20] &= 0xfeU;
			data[21] &= 0x0fU;
			data[21] |= 0x20U;
			error = test_open_memory(&memory, data, size, &file);
			break;
		default:
			data[5] = 0xffU;
			data[6] = 0xffU;
			data[7] = 0xffU;
			error = test_open_memory(&memory, data, size, &file);
			break;
		}
		test_check(error == EINVAL, "refused", "stream", which, EINVAL);
		if (error == 0)
			media_file_close(file);
	}

	/* No frames at all: it opens and ends. */
	error = test_open_memory(&memory, built.bits.data, built.first, &file);
	test_check(error == 0, "open", "no frames", error, 0);
	if (error == 0) {
		error = media_file_read(file, &packet);
		test_check(error == ENODATA, "end", "no frames", error, ENODATA);
		media_file_seek(file, INT64_MAX);
		media_file_close(file);
	}
	free(data);
	free(built.bits.data);
}

/* Cuts and single changed bytes: every one opens or is refused, reads to the end and seeks, in time. */
static void
test_damaged(
	const char *folder)
{
	static const unsigned sizes[8] = { 192, 4096, 16, 100, 300, 16, 500, 40 };
	struct test_built built;
	struct test_shape shape;
	unsigned char *data;
	unsigned char *real;
	size_t real_size;
	size_t size;
	size_t length;
	size_t at;
	unsigned round;

	/* A small built stream and one of ffmpeg's. */
	shape.variable = 1;
	shape.rate = 8000;
	shape.channels = 1;
	shape.bits = 8;
	shape.block_min = 16;
	shape.block_max = 4096;
	shape.total = 0;
	test_stream_make(&built, &shape, sizes, 8);
	real = test_load(folder, "level-5.flac", &real_size);
	if (real_size > 40000U)
		real_size = 40000U;

	/* Every cut up to 4096 bytes of both. */
	for (length = 0; length <= 4096U; length++) {
		if (length <= built.bits.length)
			test_exercise(built.bits.data, length, "cut built");
		test_exercise(real, length, "cut real");
	}

	/* One byte changed, 5000 times, in one and then the other. */
	data = malloc(real_size + built.bits.length);
	if (data == NULL)
		exit(2);
	for (round = 0; round < 5000U; round++) {
		size = built.bits.length;
		if (round % 5U == 0U) {
			size = real_size;
			memcpy(data, real, size);
		} else {
			memcpy(data, built.bits.data, size);
		}
		at = test_random() % size;
		if (round % 4U == 1U)
			at = test_random() % 64U;
		data[at] = (unsigned char)test_random();
		test_exercise(data, size, "changed");
	}
	free(data);
	free(real);
	free(built.bits.data);
}

/* Opens bytes, reads everything and seeks, all within the time. */
static void
test_exercise(
	const unsigned char *data,
	size_t size,
	const char *what)
{
	struct timespec start;
	struct timespec stop;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	double seconds;
	unsigned count;
	int error;

	/* The open, every packet, then seeks and more packets. */
	clock_gettime(CLOCK_MONOTONIC, &start);
	error = test_open_memory(&memory, data, size, &file);
	if (error == 0) {
		count = 0;
		while (count < 100000U) {
			error = media_file_read(file, &packet);
			if (error != 0)
				break;
			count++;
		}
		media_file_seek(file, 0);
		media_file_seek(file, 100000);
		media_file_read(file, &packet);
		media_file_seek(file, 600000);
		media_file_read(file, &packet);
		media_file_seek(file, INT64_MAX);
		media_file_read(file, &packet);
		media_file_close(file);
	}
	clock_gettime(CLOCK_MONOTONIC, &stop);
	seconds = (double)(stop.tv_sec - start.tv_sec) + (double)(stop.tv_nsec - start.tv_nsec) / 1.0e9;
	test_check(seconds < TEST_CASE_SECONDS, "time", what, (long long)(seconds * 1000.0), 1000);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the MP3 reader (tests/mp3-reader-host-test.sh makes the files and
 * ffprobe's list of their packets in the folder named on the command line):
 * the packets and their times, the lengths, the seeks of a file and of a
 * source, the tags and records in front of and behind the frames, damaged and
 * cut files.
 */

#include "userland/desktop/mediafile/mediafile.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most packets a file of the test has. */
#define TEST_PACKETS		2000U

/* The frames the reader starts before a seek's target. */
#define TEST_PREROLL		32

/* The most bytes a case of the damaged files may take, in seconds. */
#define TEST_CASE_SECONDS	1.0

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
	int64_t duration_us;
	int64_t end_us;
	uint64_t dropped;
	unsigned rate;
};

/* A file held in memory and read as a source; total counts the bytes it handed out. */
struct test_memory {
	const unsigned char *data;
	size_t size;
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
static int test_save(const char *path, const unsigned char *data, size_t size);
static int test_memory_read(void *context, uint64_t offset, void *data, size_t size);
static int test_open_memory(struct test_memory *memory, const unsigned char *data, size_t size, struct media_file **file);
static void test_read_all(struct media_file *file, struct test_stream *stream);
static void test_free(struct test_stream *stream);
static void test_file_case(const char *folder, const char *name, unsigned rate, unsigned channels, long long samples);
static void test_probe(const char *folder, const char *name, const struct test_stream *stream);
static void test_seek_file(const char *folder, const char *name, const struct test_stream *stream);
static void test_seek_source(const char *folder, const char *name, const struct test_stream *stream);
static long test_find(const struct test_stream *stream, const unsigned char *data, size_t size);
static void test_same(const char *what, const unsigned char *data, size_t size, const struct test_stream *want, size_t skip, uint64_t dropped);
static unsigned char *test_join(const unsigned char *a, size_t a_size, const unsigned char *b, size_t b_size, size_t *size);
static void test_built(const char *folder);
static void test_damaged(const char *folder);
static void test_exercise(const char *folder, const unsigned char *data, size_t size, int by_path, const char *what);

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

	/* The files the test makes itself, then the damaged and cut ones. */
	test_built(argv[1]);
	test_damaged(argv[1]);

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("mp3-reader-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("mp3-reader-host-test: PASS (%lu checks)\n", test_checks);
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
static int
test_save(
	const char *path,
	const unsigned char *data,
	size_t size)
{
	FILE *output;
	size_t put;

	/* The file. */
	output = fopen(path, "wb");
	if (output == NULL)
		return -1;
	put = fwrite(data, 1, size, output);
	fclose(output);
	if (put != size)
		return -1;

	/* Succeeded: written. */
	return 0;
}

/* Reads from a file held in memory. */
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
	memory->total += size;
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
	memory->total = 0U;
	source.read_at = test_memory_read;
	source.size = size;
	source.context = memory;

	/* The open. */
	error = media_file_open_source(&source, file);
	return error;
}

/* Reads every packet from the start. */
static void
test_read_all(
	struct media_file *file,
	struct test_stream *stream)
{
	const struct media_track *track;
	struct media_packet packet;
	int error;

	/* The numbers of the track. */
	memset(stream, 0, sizeof(*stream));
	track = media_file_track(file, 0);
	if (track == NULL)
		return;
	stream->duration_us = media_file_duration_us(file);
	stream->end_us = track->end_us;
	stream->rate = track->sample_rate;
	stream->packets = calloc(TEST_PACKETS, sizeof(*stream->packets));
	if (stream->packets == NULL)
		exit(2);

	/* Each packet. */
	while (stream->count < TEST_PACKETS) {
		error = media_file_read(file, &packet);
		if (error != 0) {
			test_check(error == ENODATA, "read ends with ENODATA", "read", error, ENODATA);
			break;
		}
		stream->packets[stream->count].data = malloc(packet.size);
		if (stream->packets[stream->count].data == NULL)
			exit(2);
		memcpy(stream->packets[stream->count].data, packet.data, packet.size);
		stream->packets[stream->count].size = packet.size;
		stream->packets[stream->count].pts_us = packet.pts_us;
		stream->count++;
	}
	stream->dropped = media_file_dropped(file);
}

/* Frees the packets. */
static void
test_free(
	struct test_stream *stream)
{
	size_t i;

	/* Each copy. */
	for (i = 0; i < stream->count; i++)
		free(stream->packets[i].data);
	free(stream->packets);
	memset(stream, 0, sizeof(*stream));
}

/* Finds the packet with the same bytes. */
static long
test_find(
	const struct test_stream *stream,
	const unsigned char *data,
	size_t size)
{
	size_t i;
	int compared;

	/* Each packet. */
	for (i = 0; i < stream->count; i++) {
		if (stream->packets[i].size != size)
			continue;
		compared = memcmp(stream->packets[i].data, data, size);
		if (compared == 0)
			return (long)i;
	}

	/* None. */
	return -1;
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
	struct media_file *file;
	const struct media_track *track;
	struct test_stream stream;
	const char *format;
	int noxing;
	int compared;
	int error;
	long long want;

	/* The file opens as MP3. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	error = media_file_open(path, &file);
	test_check(error == 0, "open", name, error, 0);
	if (error != 0)
		return;
	format = media_file_format_name(file);
	compared = strcmp(format, "mp3");
	test_check(compared == 0, "format", name, compared, 0);
	track = media_file_track(file, 0);
	test_check(track->codec == MEDIA_CODEC_MP3, "codec", name, track->codec, MEDIA_CODEC_MP3);
	test_check(track->sample_rate == rate, "rate", name, track->sample_rate, rate);
	test_check(track->channels == channels, "channels", name, track->channels, channels);
	test_read_all(file, &stream);
	media_file_close(file);
	test_check(stream.dropped == 0U, "nothing dropped", name, (long long)stream.dropped, 0);

	/* The packets ffprobe lists. */
	test_probe(folder, name, &stream);

	/* The length: the samples made, where the record counts them. */
	noxing = strncmp(name, "noxing", 6);
	want = samples * 1000000 / (long long)rate;
	if (noxing != 0) {
		test_check(stream.duration_us == want, "duration", name, stream.duration_us, want);
		test_check(stream.end_us == want, "end", name, stream.end_us, want);
		test_check(stream.count > 0U && stream.packets[0].pts_us == -(long long)(1105LL * 1000000 / rate),
			   "first time", name, stream.count > 0U ? stream.packets[0].pts_us : 0,
			   -(long long)(1105LL * 1000000 / rate));
	} else {
		test_check(stream.end_us == 0, "no end without a record", name, stream.end_us, 0);
		/* A variable stream's length from its first frame's rate is only a guess. */
		if (strncmp(name, "noxing-vbr", 10) == 0) {
			test_check(stream.duration_us > 0, "length from the bytes", name, stream.duration_us, want);
		} else {
			test_check(stream.duration_us > want - 200000 && stream.duration_us < want + 600000,
				   "length from the bytes", name, stream.duration_us, want);
		}
		test_check(stream.count > 0U && stream.packets[0].pts_us == 0, "first time", name,
			   stream.count > 0U ? stream.packets[0].pts_us : -1, 0);
	}

	/* The seeks. */
	test_seek_file(folder, name, &stream);
	test_seek_source(folder, name, &stream);
	test_free(&stream);
}

/* Compares the packets' sizes and times with ffprobe's list (the times may differ by a constant). */
static void
test_probe(
	const char *folder,
	const char *name,
	const struct test_stream *stream)
{
	char path[1024];
	FILE *probe;
	double seconds;
	unsigned long size;
	size_t count;
	long long offset;
	long long difference;
	long long delta;
	int fields;

	/* Each line: the time and the size. */
	snprintf(path, sizeof(path), "%s/%s.probe", folder, name);
	probe = fopen(path, "r");
	if (probe == NULL)
		exit(2);
	count = 0;
	offset = 0;
	for (;;) {
		fields = fscanf(probe, "%lf,%lu%*[^\n]", &seconds, &size);
		if (fields != 2)
			break;
		if (count < stream->count) {
			test_check(stream->packets[count].size == size, "size", name,
				   (long long)stream->packets[count].size, (long long)size);
			difference = stream->packets[count].pts_us - (long long)(seconds * 1000000.0);
			if (count == 0U)
				offset = difference;
			delta = difference - offset;
			test_check(delta >= -3 && delta <= 3, "time step", name, delta, 0);
		}
		count++;
	}
	fclose(probe);
	test_check(stream->count == count, "packet count", name, (long long)stream->count, (long long)count);
}

/* 100 seeks of the file: the first packet after is the one TEST_PREROLL frames before the time's. */
static void
test_seek_file(
	const char *folder,
	const char *name,
	const struct test_stream *stream)
{
	char path[1024];
	struct media_file *file;
	struct media_packet packet;
	int64_t time_us;
	int64_t frame_us;
	long long low;
	long long high;
	long index;
	long at;
	unsigned i;
	unsigned n;
	int error;

	/* A fresh open; one frame's length from the packets' times. */
	if (stream->count < 20U)
		return;
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	error = media_file_open(path, &file);
	if (error != 0)
		return;
	frame_us = stream->packets[1].pts_us - stream->packets[0].pts_us;

	/* Random times, past the end too. */
	for (i = 0; i < 100U; i++) {
		time_us = (int64_t)(test_random() % (uint32_t)(stream->duration_us * 11 / 10 + 1));
		error = media_file_seek(file, time_us);
		test_check(error == 0, "seek", name, error, 0);

		/* The packet the time is in, from the list. */
		at = 0;
		for (n = 0; n < stream->count; n++) {
			if (stream->packets[n].pts_us <= time_us)
				at = (long)n;
		}
		low = at - TEST_PREROLL;
		if (low < 0)
			low = 0;
		high = low;
		/* A time past the end: the last TEST_PREROLL frames, or (the count unknown) fewer. */
		if (time_us >= stream->packets[stream->count - 1U].pts_us + frame_us) {
			low = (long long)stream->count - TEST_PREROLL - 1;
			if (low < 0)
				low = 0;
			high = (long long)stream->count - 1;
		}

		/* What is read after it, and the three after that. */
		for (n = 0; n < 4U; n++) {
			error = media_file_read(file, &packet);
			if (error != 0)
				break;
			index = test_find(stream, packet.data, packet.size);
			if (n == 0U)
				test_check(index >= low && index <= high, "seek target", name, index, low);
			test_check(index >= 0 && packet.pts_us == stream->packets[index].pts_us, "seek time", name,
				   packet.pts_us, index >= 0 ? stream->packets[index].pts_us : -1);
		}
	}
	media_file_close(file);
}

/* The seeks of a source: near the place, without reading the whole stream. */
static void
test_seek_source(
	const char *folder,
	const char *name,
	const struct test_stream *stream)
{
	struct media_file *file;
	struct test_memory memory;
	struct media_packet packet;
	unsigned char *data;
	size_t size;
	int64_t time_us;
	uint64_t before;
	long index;
	long at;
	long long slack;
	unsigned i;
	unsigned n;
	int variable;
	int error;

	/* The source. */
	if (stream->count < 20U)
		return;
	data = test_load(folder, name, &size);
	error = test_open_memory(&memory, data, size, &file);
	test_check(error == 0, "open source", name, error, 0);
	if (error != 0) {
		free(data);
		return;
	}
	variable = strncmp(name, "vbr", 3) == 0 || strncmp(name, "long-vbr", 8) == 0;
	slack = variable ? 20 : 0;

	/* Random times within the sound. */
	for (i = 0; i < 40U; i++) {
		time_us = (int64_t)(test_random() % (uint32_t)(stream->duration_us + 1));
		error = media_file_seek(file, time_us);
		test_check(error == 0, "source seek", name, error, 0);
		at = 0;
		for (n = 0; n < stream->count; n++) {
			if (stream->packets[n].pts_us <= time_us)
				at = (long)n;
		}
		at -= TEST_PREROLL;
		if (at < 0)
			at = 0;
		error = media_file_read(file, &packet);
		if (error != 0)
			continue;
		index = test_find(stream, packet.data, packet.size);
		test_check(index >= 0 && index >= at - slack && index <= at + slack, "source seek target", name,
			   index, at);
	}

	/* A long stream's seek near its end reads only a part of it. */
	if (size > 256U * 1024U) {
		error = media_file_seek(file, 0);
		before = memory.total;
		error = media_file_seek(file, stream->duration_us * 9 / 10);
		test_check(error == 0, "far seek", name, error, 0);
		error = media_file_read(file, &packet);
		test_check(error == 0, "far read", name, error, 0);
		test_check(memory.total - before < size / 2U, "far seek reads little", name,
			   (long long)(memory.total - before), (long long)(size / 2U));
	}
	media_file_close(file);
	free(data);
}

/* Opens the built bytes and compares the packets with a stream, leaving out one packet of it (skip < count). */
static void
test_same(
	const char *what,
	const unsigned char *data,
	size_t size,
	const struct test_stream *want,
	size_t skip,
	uint64_t dropped)
{
	struct test_memory memory;
	struct media_file *file;
	struct test_stream got;
	size_t expected;
	size_t i;
	size_t j;
	int compared;
	int error;

	/* The open. */
	error = test_open_memory(&memory, data, size, &file);
	test_check(error == 0, "open", what, error, 0);
	if (error != 0)
		return;
	test_read_all(file, &got);
	media_file_close(file);

	/* The packets. */
	expected = want->count;
	if (skip < want->count)
		expected--;
	test_check(got.count == expected, "packet count", what, (long long)got.count, (long long)expected);
	test_check(got.dropped == dropped, "dropped", what, (long long)got.dropped, (long long)dropped);
	j = 0;
	for (i = 0; i < want->count && j < got.count; i++) {
		if (i == skip)
			continue;
		compared = got.packets[j].size != want->packets[i].size;
		if (!compared)
			compared = memcmp(got.packets[j].data, want->packets[i].data, want->packets[i].size);
		test_check(compared == 0, "packet bytes", what, (long long)j, (long long)i);
		j++;
	}
	test_free(&got);
}

/* Puts two runs of bytes end to end. */
static unsigned char *
test_join(
	const unsigned char *a,
	size_t a_size,
	const unsigned char *b,
	size_t b_size,
	size_t *size)
{
	unsigned char *joined;

	/* The room, and the two copies. */
	joined = malloc(a_size + b_size + 1U);
	if (joined == NULL)
		exit(2);
	if (a_size != 0U)
		memcpy(joined, a, a_size);
	if (b_size != 0U)
		memcpy(joined + a_size, b, b_size);
	*size = a_size + b_size;
	return joined;
}

/* The files the test makes: tags and padding in front, tags behind, damage, records and the ends of the ranges. */
static void
test_built(
	const char *folder)
{
	static const unsigned char id3_empty[10] = { 'I', 'D', '3', 4, 0, 0, 0, 0, 0, 0 };
	static const unsigned char id3_footer[25] = {
		'I', 'D', '3', 4, 0, 0x10, 0, 0, 0, 5, 1, 2, 3, 4, 5,
		'3', 'D', 'I', 4, 0, 0x10, 0, 0, 0, 5
	};
	unsigned char *plain;
	unsigned char *noxing;
	unsigned char *built;
	unsigned char *more;
	unsigned char *zeros;
	unsigned char vbri[1500];
	unsigned char tail[200];
	unsigned char id3[10];
	char path[1024];
	struct test_stream stream;
	struct test_stream bare;
	struct test_stream got;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	size_t plain_size;
	size_t noxing_size;
	size_t size;
	size_t more_size;
	size_t first;
	size_t offset;
	size_t bare_first;
	size_t i;
	unsigned char *found;
	unsigned count;
	unsigned n;
	int error;
	long long want;

	/* The stream without tags, with its Info record, and the one without a record. */
	plain = test_load(folder, "noid3.mp3", &plain_size);
	error = test_open_memory(&memory, plain, plain_size, &file);
	test_check(error == 0, "open", "noid3", error, 0);
	if (error != 0)
		exit(2);
	test_read_all(file, &stream);
	media_file_close(file);
	found = memmem(plain, plain_size, stream.packets[0].data, stream.packets[0].size);
	if (found == NULL)
		exit(2);
	first = (size_t)(found - plain);
	noxing = test_load(folder, "noxing.mp3", &noxing_size);
	error = test_open_memory(&memory, noxing, noxing_size, &file);
	if (error != 0)
		exit(2);
	test_read_all(file, &bare);
	media_file_close(file);
	found = memmem(noxing, noxing_size, bare.packets[0].data, bare.packets[0].size);
	if (found == NULL)
		exit(2);
	bare_first = (size_t)(found - noxing);

	/* b: an ID3v2 tag, then padding, then the frames. */
	zeros = calloc(1, 70000U);
	if (zeros == NULL)
		exit(2);
	built = test_join(id3_empty, sizeof(id3_empty), zeros, 3000U, &size);
	more = test_join(built, size, plain, plain_size, &more_size);
	test_same("padding", more, more_size, &stream, stream.count, 0U);
	free(built);
	free(more);
	built = test_join(id3_empty, sizeof(id3_empty), zeros, 70000U, &size);
	more = test_join(built, size, plain, plain_size, &more_size);
	error = test_open_memory(&memory, more, more_size, &file);
	test_check(error == EINVAL, "padding past reach", "padding", error, EINVAL);
	if (error == 0)
		media_file_close(file);
	free(built);
	free(more);
	free(zeros);

	/* a: two tags in a row, the first with a footer. */
	built = test_join(id3_footer, sizeof(id3_footer), id3_empty, sizeof(id3_empty), &size);
	more = test_join(built, size, plain, plain_size, &more_size);
	test_same("two tags", more, more_size, &stream, stream.count, 0U);
	free(built);
	free(more);

	/* c: without a tag the second header must be there. */
	built = test_join(plain, plain_size, NULL, 0U, &size);
	built[first] = 0;
	error = test_open_memory(&memory, built, size, &file);
	test_check(error == EINVAL, "one header only", "second header", error, EINVAL);
	if (error == 0)
		media_file_close(file);
	free(built);

	/* g: an APEv2 tag with its header and an ID3v1 tag behind the frames. */
	memset(tail, 0, sizeof(tail));
	memcpy(tail, "APETAGEX", 8);
	tail[8] = 0xd0;
	tail[9] = 0x07;
	tail[12] = 20U + 32U;
	tail[20] = 0;
	tail[23] = 0xa0;
	memcpy(tail + 32, "01234567890123456789", 20);
	memcpy(tail + 52, "APETAGEX", 8);
	tail[60] = 0xd0;
	tail[61] = 0x07;
	tail[64] = 20U + 32U;
	tail[75] = 0x80;
	built = test_join(plain, plain_size, tail, 84U, &size);
	memset(tail, 0, sizeof(tail));
	memcpy(tail, "TAG", 3);
	more = test_join(built, size, tail, 128U, &more_size);
	test_same("tags behind", more, more_size, &stream, stream.count, 0U);
	free(built);
	free(more);

	/* h: a run of bytes between two frames, and one header zeroed. */
	offset = first;
	for (i = 0; i < 20U; i++)
		offset += stream.packets[i].size;
	zeros = malloc(500U);
	if (zeros == NULL)
		exit(2);
	memset(zeros, 0x55, 500U);
	built = test_join(plain, offset, zeros, 500U, &size);
	more = test_join(built, size, plain + offset, plain_size - offset, &more_size);
	test_same("bytes between", more, more_size, &stream, stream.count, 1U);
	free(built);
	free(more);
	free(zeros);
	built = test_join(plain, plain_size, NULL, 0U, &size);
	offset = first;
	for (i = 0; i < 30U; i++)
		offset += stream.packets[i].size;
	memset(built + offset, 0, 4U);
	test_same("lost header", built, size, &stream, 30U, 1U);
	free(built);

	/* i: a last frame cut short. */
	test_same("cut end", plain, plain_size - 10U, &stream, stream.count - 1U, 0U);

	/* k: a rate that changes in the middle is damage. */
	built = test_join(plain, plain_size, NULL, 0U, &size);
	offset = first;
	for (i = 0; i < 40U; i++)
		offset += stream.packets[i].size;
	built[offset + 2U] ^= 0x04U;
	test_same("changed rate", built, size, &stream, 40U, 1U);
	free(built);

	/* d: a VBRI frame before the sound of a stream without a record. */
	memset(vbri, 0, sizeof(vbri));
	memcpy(vbri, noxing + bare_first, 4U);
	memcpy(vbri + 36, "VBRI", 4);
	vbri[36 + 17] = 100U;
	built = test_join(noxing, bare_first, vbri, bare.packets[0].size, &size);
	more = test_join(built, size, noxing + bare_first, noxing_size - bare_first, &more_size);
	test_same("vbri", more, more_size, &bare, bare.count, 0U);
	error = test_open_memory(&memory, more, more_size, &file);
	test_check(error == 0, "open", "vbri", error, 0);
	if (error == 0) {
		want = 100LL * 1152 * 1000000 / bare.rate;
		test_check(media_file_duration_us(file) == want, "duration", "vbri",
			   media_file_duration_us(file), want);
		media_file_close(file);
	}
	free(built);
	free(more);

	/* d: a record written by another encoder has no delay; one that names too many frames is not believed. */
	built = test_join(plain, plain_size, NULL, 0U, &size);
	found = memmem(built, first, "Lavc", 4);
	if (found == NULL)
		found = memmem(built, first, "Lavf", 4);
	test_check(found != NULL, "encoder name", "record", found != NULL, 1);
	if (found != NULL) {
		memcpy(found, "abcd", 4);
		error = test_open_memory(&memory, built, size, &file);
		if (error == 0) {
			test_read_all(file, &got);
			want = (long long)stream.count * 1152 * 1000000 / stream.rate;
			test_check(got.count > 0U && got.packets[0].pts_us == 0, "no delay", "record",
				   got.count > 0U ? got.packets[0].pts_us : -1, 0);
			test_check(got.duration_us == want, "duration", "record", got.duration_us, want);
			test_free(&got);
			media_file_close(file);
		}
	}
	free(built);
	built = test_join(plain, plain_size, NULL, 0U, &size);
	found = memmem(built, first, "Info", 4);
	test_check(found != NULL, "record", "huge count", found != NULL, 1);
	if (found != NULL) {
		memset(found + 8, 0xff, 4U);
		error = test_open_memory(&memory, built, size, &file);
		test_check(error == 0, "open", "huge count", error, 0);
		if (error == 0) {
			test_check(media_file_track(file, 0)->end_us == 0, "count not believed", "huge count",
				   media_file_track(file, 0)->end_us, 0);
			media_file_close(file);
		}
	}
	free(built);

	/* l: a tag larger than the file, or with a high bit in its size. */
	memcpy(id3, id3_empty, sizeof(id3));
	id3[6] = 0x7f;
	id3[7] = 0x7f;
	built = test_join(id3, sizeof(id3), plain, plain_size, &size);
	error = test_open_memory(&memory, built, size, &file);
	test_check(error == EINVAL, "tag past the end", "tag size", error, EINVAL);
	free(built);
	memcpy(id3, id3_empty, sizeof(id3));
	id3[9] = 0x80;
	built = test_join(id3, sizeof(id3), plain, plain_size, &size);
	error = test_open_memory(&memory, built, size, &file);
	test_check(error == EINVAL, "high bit", "tag size", error, EINVAL);
	free(built);

	/* l: a seek past every end, from a file and a source. */
	for (n = 0; n < 2U; n++) {
		if (n == 0U) {
			error = test_open_memory(&memory, plain, plain_size, &file);
		} else {
			snprintf(path, sizeof(path), "%s/noid3.mp3", folder);
			error = media_file_open(path, &file);
		}
		if (error != 0)
			continue;
		error = media_file_seek(file, INT64_MAX);
		test_check(error == 0, "huge seek", "seek", error, 0);
		count = 0;
		do {
			error = media_file_read(file, &packet);
			count++;
		} while (error == 0 && count < 100U);
		test_check(error == ENODATA && count <= TEST_PREROLL + 2U, "huge seek ends", "seek", count, TEST_PREROLL + 1);
		error = media_file_seek(file, INT64_MIN);
		test_check(error == 0, "negative seek", "seek", error, 0);
		error = media_file_read(file, &packet);
		test_check(error == 0 && packet.size == stream.packets[0].size, "start again", "seek", error, 0);
		media_file_close(file);
	}

	test_free(&stream);
	test_free(&bare);
	free(plain);
	free(noxing);
}

/* Opens, reads and seeks a damaged file, which must end within its time. */
static void
test_exercise(
	const char *folder,
	const unsigned char *data,
	size_t size,
	int by_path,
	const char *what)
{
	char path[1024];
	struct timespec start;
	struct timespec stop;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	double seconds;
	unsigned count;
	int error;

	/* The open. */
	clock_gettime(CLOCK_MONOTONIC, &start);
	if (by_path) {
		snprintf(path, sizeof(path), "%s/damaged.mp3", folder);
		error = test_save(path, data, size);
		if (error != 0)
			exit(2);
		error = media_file_open(path, &file);
	} else {
		error = test_open_memory(&memory, data, size, &file);
	}

	/* Every packet, then seeks and more packets. */
	if (error == 0) {
		count = 0;
		while (count < TEST_PACKETS) {
			error = media_file_read(file, &packet);
			if (error != 0)
				break;
			count++;
		}
		media_file_seek(file, 0);
		media_file_seek(file, 1000000);
		media_file_read(file, &packet);
		media_file_seek(file, 2500000);
		media_file_read(file, &packet);
		media_file_seek(file, INT64_MAX);
		media_file_read(file, &packet);
		media_file_close(file);
	}
	clock_gettime(CLOCK_MONOTONIC, &stop);
	seconds = (double)(stop.tv_sec - start.tv_sec) + (double)(stop.tv_nsec - start.tv_nsec) / 1.0e9;
	test_check(seconds < TEST_CASE_SECONDS, "time", what, (long long)(seconds * 1000.0), 1000);
}

/* Every cut length up to 1500 bytes, and 5000 single changed bytes. */
static void
test_damaged(
	const char *folder)
{
	static const char *const names[] = {
		"cbr-44100.mp3", "vbr-22050.mp3", "noid3.mp3", "noxing-vbr.mp3", "id3v1.mp3", "id3v23.mp3"
	};
	unsigned char *bytes[6];
	unsigned char *copy;
	size_t sizes[6];
	size_t length;
	size_t at;
	unsigned which;
	unsigned i;

	/* The bases. */
	for (i = 0; i < 6U; i++)
		bytes[i] = test_load(folder, names[i], &sizes[i]);

	/* Cut at every length up to 1500. */
	for (i = 0; i < 6U; i++) {
		for (length = 0; length <= 1500U && length <= sizes[i]; length++) {
			copy = malloc(length + 1U);
			if (copy == NULL)
				exit(2);
			memcpy(copy, bytes[i], length);
			test_exercise(folder, copy, length, length % 7U == 0U, "cut");
			free(copy);
		}
	}

	/* One byte changed, half of the time near the start where the tags and records are. */
	for (i = 0; i < 5000U; i++) {
		which = test_random() % 6U;
		at = test_random() % sizes[which];
		if (i % 2U == 0U)
			at = test_random() % 600U;
		if (at >= sizes[which])
			at = 0;
		copy = malloc(sizes[which]);
		if (copy == NULL)
			exit(2);
		memcpy(copy, bytes[which], sizes[which]);
		copy[at] ^= (unsigned char)(1U + test_random() % 255U);
		test_exercise(folder, copy, sizes[which], i % 3U == 0U, "changed");
		free(copy);
	}
	for (i = 0; i < 6U; i++)
		free(bytes[i]);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the push parser of WebM (mediafile/webm-stream.h) on bytes the test
 * builds, on files ffmpeg makes (in the folder named on the command line,
 * compared with the file's reader), cut into pieces, broken off, too large,
 * out of order and damaged.  Every expected time and length is worked out
 * by hand from RFC 9559 and RFC 6716's table-of-contents byte (0xf8 is a
 * 20 ms Opus packet, 0xf0 a 10 ms one, 0xe0 a 2.5 ms one).
 */

#include "userland/desktop/mediafile/mediafile-private.h"
#include "userland/desktop/mediafile/webm-stream.h"
#include "tests/webm-build.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most frames one record keeps. */
#define TEST_FRAMES		4096U

/* The damaged and cut streams tried. */
#define TEST_CASES		2000U

/* The largest file the test loads. */
#define TEST_FILE_MAX		(8U * 1024U * 1024U)

/* The bytes the sanitizer's allocator holds now (its runtime's call). */
size_t __sanitizer_get_current_allocated_bytes(void);

/* The ways of cutting a stream into appends: whole, or pieces of this many bytes; random ones. */
#define FEED_WHOLE		0
#define FEED_RANDOM		(-1)

/* One frame as called back. */
struct record_frame {
	unsigned track;
	uint64_t generation;
	int64_t dts_us;
	int64_t pts_us;
	int64_t duration_us;
	int keyframe;
	size_t size;
	unsigned char first;
};

/*
 * What a parser called back: the whole sequence as bytes (to compare two
 * runs), the latest initialization segment and each frame.
 */
struct record {
	struct test_buffer events;
	struct test_buffer payload;
	unsigned inits;
	unsigned count;
	int64_t duration_us;
	uint64_t generation;
	struct media_track info[MEDIA_FRAGMENTS_TRACK_MAX];
	uint32_t ids[MEDIA_FRAGMENTS_TRACK_MAX];
	uint32_t timescales[MEDIA_FRAGMENTS_TRACK_MAX];
	int64_t shifts[MEDIA_FRAGMENTS_TRACK_MAX];
	int64_t delays[MEDIA_FRAGMENTS_TRACK_MAX];
	unsigned char head[64];
	const unsigned char *private_data;
	struct record_frame frames[TEST_FRAMES];
	size_t frame_count;
	int init_error;
	int frame_error;
};

/* A built stream: its bytes, where its initialization segment ends, and where its clusters and blocks are. */
struct stream {
	struct test_buffer bytes;
	size_t init_length;
	size_t cluster_start[64];
	size_t cluster_count;
	size_t block_end[256];
	size_t block_cluster[256];
	size_t block_count;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, long long got, long long want);
static uint32_t test_random(void);
static int record_init(void *context, const struct media_fragments_init *init);
static int record_frame(void *context, const struct media_coded_frame *frame);
static void record_start(struct record *record);
static void record_end(struct record *record);
static int append(struct media_webm_stream *parser, struct record *record, const unsigned char *data, size_t size);
static int feed(struct media_webm_stream *parser, struct record *record, const unsigned char *data, size_t size, int mode);
static struct media_webm_stream *parser_new(void);
static void check_frame(const char *what, const struct record *record, size_t index, unsigned track, int64_t pts_us, int64_t duration_us, int keyframe);
static void tracks_av(struct test_webm *webm);
static void tracks_audio(struct test_webm *webm, uint64_t delay_ns, uint64_t default_ns);
static void add_block(struct stream *stream, struct test_webm *webm, unsigned track, int relative, int keyframe, const unsigned char *payload, size_t size);
static void build_av(struct stream *stream, int unknown_clusters, int unknown_segment, double duration);
static void build_end(struct stream *stream, struct test_webm *webm);
static void stream_free(struct stream *stream);
static void test_basic(void);
static void test_chunks(const unsigned char *data, size_t size, const char *what);
static void test_lacing(void);
static void test_durations(void);
static void test_keyframes(void);
static void test_generations(void);
static void test_passed_over(void);
static void test_cluster_ends(void);
static void test_in_segment(void);
static void test_truncated(void);
static void test_limits(void);
static void test_order(void);
static void test_order_case(const char *what, const struct test_buffer *built, int want);
static void cluster_case(const char *what, struct test_webm *webm, int want);
static void test_callbacks(void);
static void test_damaged(void);
static void test_made(const char *folder, const char *name);
static unsigned char *load(const char *folder, const char *name, size_t *size);

/*
 * Runs every case; the folder named holds ffmpeg's files.
 */
int
main(
	int argc,
	char **argv)
{
	struct stream stream;

	/* The folder of the files. */
	if (argc != 2)
		return 2;

	/* The built streams. */
	test_basic();
	build_av(&stream, 0, 0, 2000.0);
	test_chunks(stream.bytes.data, stream.bytes.length, "chunks of known clusters");
	stream_free(&stream);
	build_av(&stream, 1, 1, 2000.0);
	test_chunks(stream.bytes.data, stream.bytes.length, "chunks of unknown clusters");
	stream_free(&stream);
	test_lacing();
	test_durations();
	test_keyframes();
	test_generations();
	test_passed_over();
	test_cluster_ends();
	test_in_segment();
	test_truncated();
	test_limits();
	test_order();
	test_callbacks();
	test_damaged();

	/* ffmpeg's files, against the file's reader. */
	test_made(argv[1], "opus.webm");
	test_made(argv[1], "live.webm");
	test_made(argv[1], "av.webm");

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("webm-stream-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check passed. */
	printf("webm-stream-host-test: PASS (%lu checks)\n", test_checks);

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and names it when it fails. */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	/* The count, and the failure's name and numbers. */
	test_checks++;
	if (!ok) {
		test_failures++;
		printf("FAIL: %s: got %lld, want %lld\n", what, got, want);
	}
}

/* The next random number (xorshift). */
static uint32_t
test_random(void)
{
	/* The three shifts. */
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;

	/* Succeeded: the next number. */
	return test_seed;
}

/* The init callback: keeps the tracks and appends the whole segment to the events. */
static int
record_init(
	void *context,
	const struct media_fragments_init *init)
{
	struct record *record;
	const struct media_fragments_track *track;
	unsigned i;

	/* The segment. */
	record = context;
	record->inits++;
	record->count = init->count;
	record->duration_us = init->duration_us;
	record->generation = init->generation;
	put_byte(&record->events, 'I');
	put_number(&record->events, init->count, 4U);
	put_number(&record->events, (uint64_t)init->duration_us, 8U);
	put_number(&record->events, init->generation, 8U);

	/* Its tracks. */
	for (i = 0; i < init->count; i++) {
		track = &init->tracks[i];
		record->info[i] = track->info;
		record->ids[i] = track->id;
		record->timescales[i] = track->timescale;
		record->shifts[i] = track->shift_us;
		record->delays[i] = track->delay_us;
		put_number(&record->events, track->info.kind, 4U);
		put_number(&record->events, track->info.codec, 4U);
		put_number(&record->events, track->info.width, 4U);
		put_number(&record->events, track->info.height, 4U);
		put_number(&record->events, track->info.channels, 4U);
		put_number(&record->events, track->info.sample_rate, 4U);
		put_number(&record->events, track->id, 4U);
		put_number(&record->events, (uint64_t)track->delay_us, 8U);
		put_number(&record->events, track->info.private_size, 8U);
		put_bytes(&record->events, track->info.private_data, track->info.private_size);
		if (i == 0 &&
		    track->info.private_size <= sizeof(record->head) &&
		    track->info.private_size != 0) {
			memcpy(record->head, track->info.private_data, track->info.private_size);
			record->private_data = track->info.private_data;
		}
	}

	/* What the test asks to fail with. */
	return record->init_error;
}

/* The frame callback: keeps the frame's numbers and appends it with its bytes to the events. */
static int
record_frame(
	void *context,
	const struct media_coded_frame *frame)
{
	struct record *record;
	struct record_frame *kept;

	/* The frame. */
	record = context;
	if (record->frame_count < TEST_FRAMES) {
		kept = &record->frames[record->frame_count];
		kept->track = frame->track;
		kept->generation = frame->generation;
		kept->dts_us = frame->dts_us;
		kept->pts_us = frame->pts_us;
		kept->duration_us = frame->duration_us;
		kept->keyframe = frame->keyframe;
		kept->size = frame->size;
		kept->first = frame->data[0];
		record->frame_count++;
	}

	/* The bytes, on their own too. */
	put_bytes(&record->payload, frame->data, frame->size);

	/* The events. */
	put_byte(&record->events, 'F');
	put_number(&record->events, frame->track, 4U);
	put_number(&record->events, frame->generation, 8U);
	put_number(&record->events, (uint64_t)frame->dts_us, 8U);
	put_number(&record->events, (uint64_t)frame->pts_us, 8U);
	put_number(&record->events, (uint64_t)frame->duration_us, 8U);
	put_number(&record->events, (uint64_t)frame->keyframe, 4U);
	put_number(&record->events, frame->size, 8U);
	put_bytes(&record->events, frame->data, frame->size);

	/* What the test asks to fail with. */
	return record->frame_error;
}

/* An empty record. */
static void
record_start(
	struct record *record)
{
	/* Nothing called back. */
	memset(record, 0, sizeof(*record));
}

/* Lets a record's events go. */
static void
record_end(
	struct record *record)
{
	/* The bytes. */
	buffer_free(&record->events);
	buffer_free(&record->payload);
}

/* Appends one piece from a buffer of exactly its size, so that a read past it is caught. */
static int
append(
	struct media_webm_stream *parser,
	struct record *record,
	const unsigned char *data,
	size_t size)
{
	struct media_fragments_callbacks callbacks;
	unsigned char *piece;
	int error;

	/* The callbacks. */
	callbacks.context = record;
	callbacks.init = record_init;
	callbacks.frame = record_frame;

	/* A copy that is freed at once, so that a pointer kept to it is caught. */
	piece = malloc(size == 0 ? 1U : size);
	if (piece == NULL)
		exit(2);

	/* The caller's bytes, in the copy. */
	if (size != 0)
		memcpy(piece, data, size);

	/* Appended from the copy, which goes at once. */
	error = media_webm_stream_append(parser, piece, size, &callbacks);
	free(piece);
	if (error != 0)
		return error;

	/* Succeeded: the parser took the piece. */
	return 0;
}

/* Appends a stream in pieces; returns the first error. */
static int
feed(
	struct media_webm_stream *parser,
	struct record *record,
	const unsigned char *data,
	size_t size,
	int mode)
{
	size_t at;
	size_t take;
	size_t limit;
	int error;

	/* Piece by piece. */
	for (at = 0; at < size; at += take) {
		take = size - at;
		if (mode > 0 && take > (size_t)mode)
			take = (size_t)mode;

		/* A random length caps the piece. */
		if (mode == FEED_RANDOM) {
			limit = 1U + test_random() % 97U;
			if (take > limit)
				take = limit;
		}

		/* Appended; the first error stops the feed. */
		error = append(parser, record, data + at, take);
		if (error != 0)
			return error;
	}

	/* Succeeded: all of it was taken. */
	return 0;
}

/* A new parser. */
static struct media_webm_stream *
parser_new(void)
{
	struct media_webm_stream *parser;
	int error;

	/* Created. */
	error = media_webm_stream_create(&parser);
	test_check(error == 0, "create", error, 0);
	if (error != 0)
		exit(2);

	/* Succeeded: the parser is made. */
	return parser;
}

/* Checks one frame of a record; dts is the pts. */
static void
check_frame(
	const char *what,
	const struct record *record,
	size_t index,
	unsigned track,
	int64_t pts_us,
	int64_t duration_us,
	int keyframe)
{
	const struct record_frame *frame;

	/* A frame that is there. */
	test_check(index < record->frame_count, what, (long long)record->frame_count, (long long)index + 1);
	if (index >= record->frame_count)
		return;

	/* Its numbers. */
	frame = &record->frames[index];
	test_check(frame->track == track, what, frame->track, track);
	test_check(frame->pts_us == pts_us, what, frame->pts_us, pts_us);
	test_check(frame->dts_us == pts_us, what, frame->dts_us, pts_us);
	test_check(frame->duration_us == duration_us, what, frame->duration_us, duration_us);
	test_check(frame->keyframe == keyframe, what, frame->keyframe, keyframe);
}

/* An Opus track 1 (delay 6.5 ms, two channels of 48 kHz) and a VP9 track 2 (33.333333 ms a frame). */
static void
tracks_av(
	struct test_webm *webm)
{
	/* The sound. */
	opus_track(webm, 6500000U, 0U, 0U);
	webm->tracks[0].channels = 2U;
	webm->tracks[0].rate = 48000.0;

	/* The picture. */
	webm->tracks[1].number = 2U;
	webm->tracks[1].type = 1U;
	webm->tracks[1].codec = "V_VP9";
	webm->tracks[1].default_ns = 33333333U;
	webm->track_count = 2U;
}

/* An Opus track 1 only. */
static void
tracks_audio(
	struct test_webm *webm,
	uint64_t delay_ns,
	uint64_t default_ns)
{
	/* The sound. */
	opus_track(webm, delay_ns, 0U, default_ns);
	webm->tracks[0].channels = 2U;
	webm->tracks[0].rate = 48000.0;
}

/* Appends a SimpleBlock and notes where it ends. */
static void
add_block(
	struct stream *stream,
	struct test_webm *webm,
	unsigned track,
	int relative,
	int keyframe,
	const unsigned char *payload,
	size_t size)
{
	/* The block. */
	if (keyframe)
		webm_block(webm, track, relative, LACE_NONE, payload, size);
	else
		webm_delta(webm, track, relative, payload, size);

	/* Where it ends in the clusters, and of which cluster it is. */
	stream->block_end[stream->block_count] = webm->clusters.length;
	stream->block_cluster[stream->block_count] = webm->cluster_count - 1U;
	stream->block_count++;
}

/*
 * The standard stream of a picture and sound: two clusters of eight blocks
 * in all.  Times (ms): sound 0, 20, 40 and 1000, 1020; picture 0, 33 and
 * 1000.
 */
static void
build_av(
	struct stream *stream,
	int unknown_clusters,
	int unknown_segment,
	double duration)
{
	static const unsigned char sound[5][2] = { { 0xf8, 1 }, { 0xf8, 2 }, { 0xf8, 3 }, { 0xf8, 4 }, { 0xf8, 5 } };
	static const unsigned char picture[3][3] = { { 0x11, 1, 1 }, { 0x22, 2, 2 }, { 0x33, 3, 3 } };
	struct test_webm webm;

	/* The tracks. */
	memset(stream, 0, sizeof(*stream));
	webm_start(&webm);
	webm.duration = duration;
	webm.unknown_segment = unknown_segment;
	tracks_av(&webm);

	/* The first cluster, at 0. */
	if (unknown_clusters)
		webm_cluster_unknown(&webm, 0U);
	else
		webm_cluster(&webm, 0U);

	/* Its blocks, sound and pictures in turn. */
	add_block(stream, &webm, 1U, 0, 1, sound[0], 2U);
	add_block(stream, &webm, 2U, 0, 1, picture[0], 3U);
	add_block(stream, &webm, 1U, 20, 1, sound[1], 2U);
	add_block(stream, &webm, 2U, 33, 0, picture[1], 3U);
	add_block(stream, &webm, 1U, 40, 1, sound[2], 2U);

	/* The second, at 1 s. */
	if (unknown_clusters)
		webm_cluster_unknown(&webm, 1000U);
	else
		webm_cluster(&webm, 1000U);

	/* Its blocks; then the file is put together. */
	add_block(stream, &webm, 2U, 0, 1, picture[2], 3U);
	add_block(stream, &webm, 1U, 0, 1, sound[3], 2U);
	add_block(stream, &webm, 1U, 20, 1, sound[4], 2U);
	build_end(stream, &webm);
}

/*
 * Puts the file together and notes where the initialization segment ends
 * and where the clusters start (the clusters are the file's end).
 */
static void
build_end(
	struct stream *stream,
	struct test_webm *webm)
{
	size_t i;

	/* The bytes. */
	webm_build(webm, &stream->bytes);
	stream->init_length = stream->bytes.length - webm->clusters.length;

	/* The offsets of the clusters and blocks become the stream's. */
	stream->cluster_count = webm->cluster_count;
	for (i = 0; i < webm->cluster_count; i++)
		stream->cluster_start[i] = stream->init_length + (size_t)webm->cluster_offset[i];

	/* The ends of the blocks too. */
	for (i = 0; i < stream->block_count; i++)
		stream->block_end[i] += stream->init_length;

	/* The builder is done with. */
	webm_free(webm);
}

/* Lets a stream go. */
static void
stream_free(
	struct stream *stream)
{
	/* The bytes. */
	buffer_free(&stream->bytes);
}

/* The initialization segment and the frames of clusters of known and unknown size. */
static void
test_basic(void)
{
	static const unsigned char head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0, 0, 0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	int unknown;
	int compared;
	int error;

	/* Known and unknown clusters give the same. */
	for (unknown = 0; unknown < 2; unknown++) {
		build_av(&stream, unknown, unknown, 2000.0);
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
		test_check(error == 0, "basic append", error, 0);

		/* The segment: one init, its tracks and length (2000 ticks of 1 ms). */
		test_check(record.inits == 1U, "basic inits", record.inits, 1);
		test_check(record.generation == 1U, "basic generation", (long long)record.generation, 1);
		test_check(record.count == 2U, "basic count", record.count, 2);
		test_check(record.duration_us == 2000000, "basic duration", record.duration_us, 2000000);
		test_check(record.info[0].kind == MEDIA_TRACK_AUDIO, "basic kind sound", record.info[0].kind, MEDIA_TRACK_AUDIO);
		test_check(record.info[0].codec == MEDIA_CODEC_OPUS, "basic codec sound", record.info[0].codec, MEDIA_CODEC_OPUS);
		test_check(record.info[0].channels == 2U, "basic channels", record.info[0].channels, 2);
		test_check(record.info[0].sample_rate == 48000U, "basic rate", record.info[0].sample_rate, 48000);
		test_check(record.info[0].private_size == sizeof(head), "basic private size", (long long)record.info[0].private_size, sizeof(head));
		compared = memcmp(record.head, head, sizeof(head));
		test_check(compared == 0, "basic private", compared, 0);
		test_check(record.info[1].kind == MEDIA_TRACK_VIDEO, "basic kind picture", record.info[1].kind, MEDIA_TRACK_VIDEO);
		test_check(record.info[1].codec == MEDIA_CODEC_VP9, "basic codec picture", record.info[1].codec, MEDIA_CODEC_VP9);
		test_check(record.info[1].width == 64U && record.info[1].height == 64U, "basic size", record.info[1].width, 64);
		test_check(record.ids[0] == 1U && record.ids[1] == 2U, "basic ids", record.ids[1], 2);
		test_check(record.timescales[0] == 0U && record.shifts[0] == 0, "basic timescale and shift", record.shifts[0], 0);
		test_check(record.delays[0] == 6500, "basic delay", record.delays[0], 6500);
		test_check(record.delays[1] == 0, "basic delay of the picture", record.delays[1], 0);

		/* The frames: the container's times, the delay not taken off. */
		test_check(record.frame_count == 8U, "basic frames", (long long)record.frame_count, 8);
		check_frame("basic 0", &record, 0U, 0U, 0, 20000, 1);
		check_frame("basic 1", &record, 1U, 1U, 0, 33333, 1);
		check_frame("basic 2", &record, 2U, 0U, 20000, 20000, 1);
		check_frame("basic 3", &record, 3U, 1U, 33000, 33333, 0);
		check_frame("basic 4", &record, 4U, 0U, 40000, 20000, 1);
		check_frame("basic 5", &record, 5U, 1U, 1000000, 33333, 1);
		check_frame("basic 6", &record, 6U, 0U, 1000000, 20000, 1);
		check_frame("basic 7", &record, 7U, 0U, 1020000, 20000, 1);
		test_check(record.frames[0].size == 2U && record.frames[0].first == 0xf8U, "basic bytes", record.frames[0].first, 0xf8);
		test_check(record.frames[3].size == 3U && record.frames[3].first == 0x22U, "basic picture bytes", record.frames[3].first, 0x22);
		test_check(record.frames[0].generation == 1U, "basic frame generation", (long long)record.frames[0].generation, 1);
		media_webm_stream_destroy(parser);
		record_end(&record);
		stream_free(&stream);
	}

	/* An Info without a Duration says 0. */
	build_av(&stream, 0, 0, 0.0);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0 && record.duration_us == 0, "no duration", record.duration_us, 0);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* Pieces of 1, of 7 and of random lengths call back the same as the whole. */
static void
test_chunks(
	const unsigned char *data,
	size_t size,
	const char *what)
{
	static struct record whole;
	static struct record cut;
	struct media_webm_stream *parser;
	int compared;
	int error;
	int i;
	int mode;

	/* The whole stream. */
	record_start(&whole);
	parser = parser_new();
	error = feed(parser, &whole, data, size, FEED_WHOLE);
	test_check(error == 0, what, error, 0);
	media_webm_stream_destroy(parser);

	/* One byte, seven bytes, then twenty random ways. */
	for (i = 0; i < 22; i++) {
		mode = FEED_RANDOM;
		if (i == 0)
			mode = 1;

		/* The second way is seven bytes at a time. */
		if (i == 1)
			mode = 7;

		/* The same bytes, cut that way. */
		record_start(&cut);
		parser = parser_new();
		error = feed(parser, &cut, data, size, mode);
		test_check(error == 0, what, error, 0);
		test_check(cut.events.length == whole.events.length, what, (long long)cut.events.length, (long long)whole.events.length);
		compared = 1;
		if (cut.events.length == whole.events.length)
			compared = memcmp(cut.events.data, whole.events.data, whole.events.length);

		/* The two records match byte for byte. */
		test_check(compared == 0, what, compared, 0);
		media_webm_stream_destroy(parser);
		record_end(&cut);
	}

	/* The whole feed's record goes. */
	record_end(&whole);
}

/* The packets of a laced block start after the ones before them. */
static void
test_lacing(void)
{
	static const unsigned char tocs[3] = { 0xf0, 0xf8, 0xe0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	unsigned char payload[8];
	unsigned lacing;
	int i;
	int error;

	/* Xiph and EBML lacing of packets of 10, 20 and 2.5 ms. */
	for (i = 0; i < 2; i++) {
		lacing = i == 0 ? LACE_XIPH : LACE_EBML;
		memset(&stream, 0, sizeof(stream));
		webm_start(&webm);
		tracks_audio(&webm, 0U, 0U);
		webm_cluster(&webm, 0U);
		webm_laced(&webm, 100, lacing, tocs, 3U);
		build_end(&stream, &webm);
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
		test_check(error == 0, "laced append", error, 0);
		test_check(record.frame_count == 3U, "laced frames", (long long)record.frame_count, 3);
		check_frame("laced 0", &record, 0U, 0U, 100000, 10000, 1);
		check_frame("laced 1", &record, 1U, 0U, 110000, 20000, 1);
		check_frame("laced 2", &record, 2U, 0U, 130000, 2500, 1);
		media_webm_stream_destroy(parser);
		record_end(&record);
		stream_free(&stream);
	}

	/* A frame of no bytes is not handed out, but takes its 20 ms. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 20000000U);
	webm_cluster(&webm, 0U);
	payload[0] = 2;
	payload[1] = 2;
	payload[2] = 0;
	payload[3] = 0xf8;
	payload[4] = 0;
	payload[5] = 0xf8;
	payload[6] = 0;
	webm_block(&webm, 1U, 100, LACE_XIPH, payload, 7U);
	build_end(&stream, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "empty frame append", error, 0);
	test_check(record.frame_count == 2U, "empty frame count", (long long)record.frame_count, 2);
	check_frame("empty frame 0", &record, 0U, 0U, 100000, 20000, 1);
	check_frame("empty frame 1", &record, 1U, 0U, 140000, 20000, 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* The duration: the BlockDuration, else DefaultDuration, else the Opus packet's, else 0. */
static void
test_durations(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	struct test_buffer group;
	struct test_buffer body;
	static const unsigned char laced[10] = { 0x81, 0x01, 0x90, 0x02, 0x01, 0x02, 0xf8, 0, 0xf8, 0 };
	int error;

	/* The sound track with no default: BlockDuration, the packet's, one too long, a laced group. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_group(&webm, 1U, 0, opus, 2U, 40, 0);
	webm_group(&webm, 1U, 100, opus, 2U, -1, 0);
	webm_group(&webm, 1U, 200, opus, 2U, 10001, 0);
	webm_group(&webm, 1U, 300, opus, 2U, 10000, 0);

	/* A Xiph-laced Block of two packets with a BlockDuration, which is not one frame's. */
	memset(&body, 0, sizeof(body));
	memset(&group, 0, sizeof(group));
	put_bytes(&body, laced, sizeof(laced));
	put_element(&group, ID_BLOCK, body.data, body.length);
	put_uint(&group, ID_BLOCKDURATION, 500U);
	webm_child(&webm, ID_BLOCKGROUP, group.data, group.length);
	buffer_free(&body);
	buffer_free(&group);
	build_end(&stream, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "duration append", error, 0);
	test_check(record.frame_count == 6U, "duration frames", (long long)record.frame_count, 6);
	check_frame("block duration", &record, 0U, 0U, 0, 40000, 1);
	check_frame("opus duration", &record, 1U, 0U, 100000, 20000, 1);
	check_frame("block duration too long", &record, 2U, 0U, 200000, 20000, 1);
	check_frame("block duration of ten seconds", &record, 3U, 0U, 300000, 10000000, 1);
	check_frame("laced group 0", &record, 4U, 0U, 400000, 20000, 1);
	check_frame("laced group 1", &record, 5U, 0U, 420000, 20000, 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);

	/* DefaultDuration wins over the packet's; a codec without a known length says 0. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 30000000U);
	webm.tracks[1].number = 2U;
	webm.tracks[1].type = 2U;
	webm.tracks[1].codec = "A_VORBIS";
	webm.track_count = 2U;
	webm_cluster(&webm, 0U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	webm_block(&webm, 2U, 0, LACE_NONE, opus, 2U);
	build_end(&stream, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "default append", error, 0);
	check_frame("default duration", &record, 0U, 0U, 0, 30000, 1);
	check_frame("no duration", &record, 1U, 1U, 0, 0, 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* Keyframes, a group without a block, an unknown track and a negative time. */
static void
test_keyframes(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	struct test_buffer group;
	int error;

	/* SimpleBlocks with and without the flag, groups with and without a reference. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_delta(&webm, 1U, -5, opus, 2U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	webm_block(&webm, 7U, 5, LACE_NONE, opus, 2U);
	webm_group(&webm, 1U, 20, opus, 2U, -1, 1);
	webm_group(&webm, 1U, 40, opus, 2U, -1, 0);
	memset(&group, 0, sizeof(group));
	put_uint(&group, ID_BLOCKDURATION, 20U);
	webm_child(&webm, ID_BLOCKGROUP, group.data, group.length);
	buffer_free(&group);
	build_end(&stream, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "key append", error, 0);
	test_check(record.frame_count == 4U, "key frames", (long long)record.frame_count, 4);
	check_frame("delta at a negative time", &record, 0U, 0U, -5000, 20000, 0);
	check_frame("keyframe", &record, 1U, 0U, 0, 20000, 1);
	check_frame("referencing group", &record, 2U, 0U, 20000, 20000, 0);
	check_frame("group without a reference", &record, 3U, 0U, 40000, 20000, 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* The same initialization segment keeps its generation; a different one adds one. */
static void
test_generations(void)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct stream same;
	struct stream delayed;
	struct stream longer;
	const unsigned char *private_data;
	struct test_webm webm;
	int error;

	/* The same twice. */
	build_av(&same, 0, 0, 2000.0);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, same.bytes.data, same.bytes.length, FEED_WHOLE);
	private_data = record.private_data;
	error |= feed(parser, &record, same.bytes.data, same.bytes.length, FEED_WHOLE);
	test_check(error == 0, "same append", error, 0);
	test_check(record.inits == 2U && record.generation == 1U, "same generation", (long long)record.generation, 1);
	test_check(record.private_data == private_data, "same private data", record.private_data == private_data, 1);
	test_check(record.frames[15].generation == 1U, "same frame generation", (long long)record.frames[15].generation, 1);

	/* A different Tracks. */
	memset(&delayed, 0, sizeof(delayed));
	webm_start(&webm);
	webm.duration = 2000.0;
	tracks_av(&webm);
	webm.tracks[0].delay_ns = 7000000U;
	webm_cluster(&webm, 0U);
	webm_frame(&webm, 1U, 0, 0xf8U);
	build_end(&delayed, &webm);
	error = feed(parser, &record, delayed.bytes.data, delayed.bytes.length, FEED_WHOLE);
	test_check(error == 0, "delayed append", error, 0);
	test_check(record.generation == 2U, "delayed generation", (long long)record.generation, 2);
	test_check(record.delays[0] == 7000, "delayed delay", record.delays[0], 7000);
	test_check(record.frames[16].generation == 2U, "delayed frame generation", (long long)record.frames[16].generation, 2);

	/* A different Duration only, then the same again. */
	build_av(&longer, 0, 0, 3000.0);
	error = feed(parser, &record, longer.bytes.data, longer.bytes.length, FEED_WHOLE);
	error |= feed(parser, &record, longer.bytes.data, longer.bytes.length, FEED_WHOLE);
	test_check(error == 0, "longer append", error, 0);
	test_check(record.generation == 3U && record.duration_us == 3000000, "longer generation", (long long)record.generation, 3);
	test_check(record.inits == 5U, "inits", record.inits, 5);
	media_webm_stream_destroy(parser);
	record_end(&record);

	/* A Duration alone, then a tick alone, is a new segment. */
	stream_free(&delayed);
	memset(&delayed, 0, sizeof(delayed));
	webm_start(&webm);
	webm.duration = 3000.0;
	webm.scale = 2000000U;
	tracks_av(&webm);
	webm_cluster(&webm, 0U);
	build_end(&delayed, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, same.bytes.data, same.bytes.length, FEED_WHOLE);
	error |= feed(parser, &record, longer.bytes.data, longer.bytes.length, FEED_WHOLE);
	test_check(error == 0 && record.generation == 2U, "duration alone", (long long)record.generation, 2);
	error = feed(parser, &record, delayed.bytes.data, delayed.bytes.length, FEED_WHOLE);
	test_check(error == 0 && record.generation == 3U, "tick alone", (long long)record.generation, 3);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&same);
	stream_free(&delayed);
	stream_free(&longer);
}

/* SeekHead, Cues, Tags, Void and unknown elements are passed over, wherever they are. */
static void
test_passed_over(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static const unsigned char junk[40] = { 0 };
	static const unsigned char opus_head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0, 0, 0x80, 0xbb, 0, 0, 0, 0, 0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct test_webm webm;
	struct test_buffer header;
	struct test_buffer body;
	struct test_buffer info;
	struct test_buffer tracks;
	struct test_buffer entry;
	static const unsigned char unknown[2] = { 0x55, 0x55 };
	int error;

	/* The Segment's parts by hand: junk before, between and after Info and Tracks. */
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_child(&webm, ID_VOID, junk, sizeof(junk));
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	webm_child(&webm, 0x5555U, unknown, sizeof(unknown));
	webm_block(&webm, 1U, 20, LACE_NONE, opus, 2U);
	put_element(&webm.clusters, ID_CUES, junk, sizeof(junk));
	put_element(&webm.clusters, ID_TAGS, junk, sizeof(junk));
	webm_cluster(&webm, 40U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);

	/* A Segment with junk before, between and after its Info and Tracks. */
	memset(&header, 0, sizeof(header));
	memset(&body, 0, sizeof(body));
	memset(&info, 0, sizeof(info));
	memset(&tracks, 0, sizeof(tracks));
	put_element(&header, ID_DOCTYPE, "webm", 4U);
	put_element(&body, ID_EBML, header.data, header.length);
	put_number(&body, ID_SEGMENT, 4U);
	put_byte(&body, 0x01U);
	put_number(&body, 0x00ffffffffffffffULL, 7U);
	put_element(&body, ID_SEEKHEAD, junk, sizeof(junk));
	put_element(&body, ID_VOID, junk, sizeof(junk));
	put_uint(&info, ID_SCALE, 1000000U);
	put_element(&body, ID_INFO, info.data, info.length);
	put_element(&body, ID_VOID, junk, sizeof(junk));
	memset(&entry, 0, sizeof(entry));
	put_uint(&entry, ID_NUMBER, 1U);
	put_uint(&entry, ID_TYPE, 2U);
	put_element(&entry, ID_CODEC, "A_OPUS", 6U);
	put_element(&entry, ID_PRIVATE, opus_head, sizeof(opus_head));
	put_element(&tracks, ID_ENTRY, entry.data, entry.length);
	buffer_free(&entry);
	put_element(&body, ID_TRACKS, tracks.data, tracks.length);
	put_element(&body, ID_CHAPTERS, junk, sizeof(junk));
	put_element(&body, ID_ATTACHMENTS, junk, sizeof(junk));
	put_bytes(&body, webm.clusters.data, webm.clusters.length);

	/* The whole of it, in one piece. */
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, body.data, body.length, FEED_WHOLE);
	test_check(error == 0, "passed over", error, 0);
	test_check(record.inits == 1U, "passed over inits", record.inits, 1);
	test_check(record.frame_count == 3U, "passed over frames", (long long)record.frame_count, 3);
	check_frame("passed over 0", &record, 0U, 0U, 0, 20000, 1);
	check_frame("passed over 1", &record, 1U, 0U, 20000, 20000, 1);
	check_frame("passed over 2", &record, 2U, 0U, 40000, 20000, 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	buffer_free(&header);
	buffer_free(&body);
	buffer_free(&info);
	buffer_free(&tracks);
	webm_free(&webm);
}

/* A cluster of unknown size ends at the next element of the Segment's level. */
static void
test_cluster_ends(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static const uint32_t ends[8] = { ID_CUES, ID_TAGS, ID_SEEKHEAD, ID_CHAPTERS, ID_ATTACHMENTS, ID_INFO, ID_TRACKS, ID_CLUSTER };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	struct test_buffer tail;
	int error;
	size_t i;

	/* One element after the unknown cluster: the cluster is over, and the next cluster reads. */
	for (i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) {
		memset(&stream, 0, sizeof(stream));
		webm_start(&webm);
		tracks_audio(&webm, 0U, 0U);
		webm_cluster_unknown(&webm, 0U);
		webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
		build_end(&stream, &webm);
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
		test_check(error == 0 && media_webm_stream_in_segment(parser) == 1, "unknown cluster", error, 0);

		/* The header of the ending element (a cluster of one block, or an element of nothing). */
		memset(&tail, 0, sizeof(tail));
		if (ends[i] == ID_CLUSTER) {
			webm_start(&webm);
			webm_cluster_unknown(&webm, 100U);
			webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
			put_bytes(&tail, webm.clusters.data, webm.clusters.length);
			webm_free(&webm);
		} else {
			put_element(&tail, ends[i], "", 0U);
		}

		/* The ending element's header arrives. */
		error = feed(parser, &record, tail.data, tail.length, FEED_WHOLE);
		test_check(error == 0, "cluster end", error, 0);
		if (ends[i] == ID_CLUSTER) {
			check_frame("next cluster", &record, 1U, 0U, 100000, 20000, 1);
			test_check(media_webm_stream_in_segment(parser) == 1, "in the next cluster", media_webm_stream_in_segment(parser), 1);
		} else {
			test_check(media_webm_stream_in_segment(parser) == 0, "out of the cluster", media_webm_stream_in_segment(parser), 0);
		}

		/* This case's parser and bytes go. */
		media_webm_stream_destroy(parser);
		record_end(&record);
		buffer_free(&tail);
		stream_free(&stream);
	}

	/* A new EBML header after an unknown cluster starts a new segment. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster_unknown(&webm, 0U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	build_end(&stream, &webm);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	error |= feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "second EBML", error, 0);
	test_check(record.inits == 2U && record.frame_count == 2U, "second EBML frames", (long long)record.frame_count, 2);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* In a cluster from its header to its end. */
static void
test_in_segment(void)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	size_t at;
	int in;
	int want;
	int error;
	unsigned cluster;
	unsigned header;
	size_t end;

	/* Known clusters, byte by byte: in from the end of a cluster's header to its end. */
	build_av(&stream, 0, 0, 2000.0);
	record_start(&record);
	parser = parser_new();
	for (at = 0; at < stream.bytes.length; at++) {
		error = append(parser, &record, stream.bytes.data + at, 1U);
		test_check(error == 0, "in segment append", error, 0);
		if (error != 0)
			break;

		/* Whether the parser says it is in a cluster. */
		in = media_webm_stream_in_segment(parser);

		/* A cluster's header is its 4-byte ID and 8-byte size. */
		want = 0;
		for (cluster = 0; cluster < stream.cluster_count; cluster++) {
			header = 12U;

			/* The cluster ends where the next one starts, or with the file. */
			end = stream.bytes.length;
			if (cluster + 1U < stream.cluster_count)
				end = stream.cluster_start[cluster + 1U];

			/* Past its header and short of its end. */
			if (at + 1U >= stream.cluster_start[cluster] + header && at + 1U < end)
				want = 1;
		}

		/* The parser agrees with the offsets. */
		test_check(in == want, "in segment of known clusters", in, want);
	}

	/* The known clusters are done. */
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);

	/* Unknown clusters stay in to the end. */
	build_av(&stream, 1, 1, 2000.0);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.init_length, FEED_WHOLE);
	test_check(error == 0 && media_webm_stream_in_segment(parser) == 0, "in segment after init", error, 0);
	error = feed(parser, &record, stream.bytes.data + stream.init_length, 11U, FEED_WHOLE);
	test_check(error == 0 && media_webm_stream_in_segment(parser) == 0, "in segment before the header is whole", media_webm_stream_in_segment(parser), 0);
	error = feed(parser, &record, stream.bytes.data + stream.init_length + 11U, stream.bytes.length - stream.init_length - 11U, FEED_WHOLE);
	test_check(error == 0 && media_webm_stream_in_segment(parser) == 1, "in segment at the end", media_webm_stream_in_segment(parser), 1);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
	test_check(media_webm_stream_in_segment(NULL) == 0, "in segment of none", 0, 0);
}

/*
 * A stream of unknown clusters broken off at every byte: after a reset the
 * frames that were whole and those of the clusters after it are all handed
 * out.
 */
static void
test_truncated(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	size_t cut;
	size_t cluster;
	size_t from;
	size_t i;
	size_t want;
	int error;

	/* Three clusters of unknown size, three blocks each. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	webm.unknown_segment = 1;
	tracks_audio(&webm, 0U, 0U);
	for (cluster = 0; cluster < 3U; cluster++) {
		webm_cluster_unknown(&webm, cluster * 100U);
		add_block(&stream, &webm, 1U, 0, 1, opus, 2U);
		add_block(&stream, &webm, 1U, 20, 1, opus, 2U);
		add_block(&stream, &webm, 1U, 40, 1, opus, 2U);
	}

	/* The file of them. */
	build_end(&stream, &webm);
	test_check(stream.bytes.length <= 2048U, "truncated stream size", (long long)stream.bytes.length, 2048);

	/* Every cut. */
	for (cut = 0; cut <= stream.bytes.length; cut++) {
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, stream.bytes.data, cut, FEED_WHOLE);
		test_check(error == 0, "truncated append", error, 0);
		media_webm_stream_reset(parser);

		/* The clusters from the first that starts at or after the cut. */
		from = stream.bytes.length;
		for (cluster = 0; cluster < stream.cluster_count; cluster++) {
			if (stream.cluster_start[cluster] >= cut) {
				from = stream.cluster_start[cluster];
				break;
			}
		}

		/* The rest, from that cluster on. */
		error = feed(parser, &record, stream.bytes.data + from, stream.bytes.length - from, FEED_WHOLE);

		/* Without an initialization segment no cluster is taken. */
		if (cut < stream.init_length) {
			if (from < stream.bytes.length)
				test_check(error == EINVAL, "truncated before the init", error, EINVAL);

			/* No segment and no frame came of it. */
			test_check(record.inits == 0U && record.frame_count == 0U, "truncated init", record.inits, 0);
			media_webm_stream_destroy(parser);
			record_end(&record);
			continue;
		}

		/* With the initialization segment, the rest is taken. */
		test_check(error == 0, "truncated rest", error, 0);

		/* The whole blocks before the cut and the blocks of the clusters after it. */
		want = 0;
		for (i = 0; i < stream.block_count; i++) {
			if (stream.block_end[i] <= cut || stream.cluster_start[stream.block_cluster[i]] >= from)
				want++;
		}

		/* Exactly those frames came. */
		test_check(record.frame_count == want, "truncated frames", (long long)record.frame_count, (long long)want);
		media_webm_stream_destroy(parser);
		record_end(&record);
	}

	/* The stream goes. */
	stream_free(&stream);
}

/*
 * The largest element kept: 16 MiB exactly is taken with nothing set aside
 * for it, one byte more is refused; a larger element passed over is fine,
 * and an EBML header of more than 4,096 bytes is refused.
 */
static void
test_limits(void)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct stream stream;
	struct test_webm webm;
	struct test_buffer head;
	size_t before;
	size_t after;
	size_t which;
	int error;

	/* An init and an unknown cluster with its time. */
	memset(&stream, 0, sizeof(stream));
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster_unknown(&webm, 0U);
	build_end(&stream, &webm);

	/* A SimpleBlock of 16 MiB and of one byte more: the header only. */
	for (which = 0; which < 2U; which++) {
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
		test_check(error == 0, "limit init", error, 0);
		memset(&head, 0, sizeof(head));
		put_number(&head, ID_SIMPLE, 1U);
		put_byte(&head, 0x01U);
		put_number(&head, MEDIA_FRAGMENTS_BOX_MAX + which, 7U);
		before = __sanitizer_get_current_allocated_bytes();
		error = append(parser, &record, head.data, head.length);
		after = __sanitizer_get_current_allocated_bytes();
		if (which == 0U) {
			test_check(error == 0, "16 MiB block", error, 0);
			test_check(after < before + 1024U * 1024U, "16 MiB block allocation", (long long)(after - before), 0);

			/* One byte of it: room for what came, not for what the head says. */
			error = append(parser, &record, head.data, 1U);
			after = __sanitizer_get_current_allocated_bytes();
			test_check(error == 0 && after < before + 1024U * 1024U, "16 MiB block byte", (long long)(after - before), 0);
		} else {
			test_check(error == EFBIG, "larger block", error, EFBIG);
			error = append(parser, &record, head.data, head.length);
			test_check(error == EINVAL, "after EFBIG", error, EINVAL);
		}

		/* This size's parser goes. */
		buffer_free(&head);
		media_webm_stream_destroy(parser);
		record_end(&record);
	}

	/* Tags of 2^40 bytes ends the cluster and is passed over. */
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	memset(&head, 0, sizeof(head));
	put_number(&head, ID_TAGS, 4U);
	put_byte(&head, 0x01U);
	put_number(&head, (uint64_t)1U << 40, 7U);
	error |= append(parser, &record, head.data, head.length);
	test_check(error == 0, "huge Tags", error, 0);
	test_check(media_webm_stream_in_segment(parser) == 0, "huge Tags end the cluster", media_webm_stream_in_segment(parser), 0);
	buffer_free(&head);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);

	/* An EBML header of 4,097 bytes. */
	record_start(&record);
	parser = parser_new();
	memset(&head, 0, sizeof(head));
	put_number(&head, ID_EBML, 4U);
	put_byte(&head, 0x01U);
	put_number(&head, 4097U, 7U);
	error = append(parser, &record, head.data, head.length);
	test_check(error == EINVAL, "large EBML header", error, EINVAL);
	buffer_free(&head);
	media_webm_stream_destroy(parser);
	record_end(&record);
}

/* A whole stream gives want at once, then EINVAL until a reset, and a good stream after it. */
static void
test_order_case(
	const char *what,
	const struct test_buffer *built,
	int want)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct stream good;
	int error;

	/* The stream. */
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, built->data, built->length, FEED_WHOLE);
	test_check(error == want, what, error, want);

	/* The error state, and out of it. */
	if (want != 0) {
		error = append(parser, &record, built->data, built->length);
		test_check(error == EINVAL, what, error, EINVAL);
		media_webm_stream_reset(parser);
		build_av(&good, 0, 0, 2000.0);
		error = feed(parser, &record, good.bytes.data, good.bytes.length, FEED_RANDOM);
		test_check(error == 0, what, error, 0);
		stream_free(&good);
	}

	/* The parser and the record go. */
	media_webm_stream_destroy(parser);
	record_end(&record);
}

/* The clusters of a built WebM (of one Opus track) after its init. */
static void
cluster_case(
	const char *what,
	struct test_webm *webm,
	int want)
{
	struct test_buffer built;

	/* The bytes and the case. */
	memset(&built, 0, sizeof(built));
	webm_build(webm, &built);
	test_order_case(what, &built, want);
	buffer_free(&built);
	webm_free(webm);
}

/* What is out of order, too long or damaged. */
static void
test_order(void)
{
	static const unsigned char opus[2] = { 0xf8, 0 };
	static const unsigned char junk[8] = { 0 };
	static const unsigned char bad_lace[4] = { 0x81, 0, 0, 0x02 };
	static const unsigned char cluster_first[5] = { 0x1f, 0x43, 0xb6, 0x75, 0x80 };
	static const unsigned char five_id[2] = { 0x08, 0x80 };
	static const unsigned char zero_size[2] = { 0xec, 0x00 };
	static const unsigned char zero_id[2] = { 0x00, 0x80 };
	static const unsigned char unknown_void[2] = { 0xec, 0xff };
	static const unsigned char void_only[2] = { 0xec, 0x80 };
	static const unsigned char segment_again[5] = { 0x18, 0x53, 0x80, 0x67, 0xff };
	static const unsigned char nine[9] = { 0 };
	static const uint64_t times[3] = { UINT64_MAX, (uint64_t)INT64_MAX - 1U, (uint64_t)1U << 62 };
	struct test_webm webm;
	struct test_buffer built;
	struct test_buffer head;
	struct test_buffer tracks;
	struct test_buffer entry;
	struct test_buffer info;
	unsigned i;
	unsigned t;

	/* What may not be first. */
	built.data = (unsigned char *)cluster_first;
	built.length = sizeof(cluster_first);
	built.room = 0;
	test_order_case("cluster first", &built, EINVAL);
	built.data = (unsigned char *)five_id;
	built.length = sizeof(five_id);
	test_order_case("ID of five bytes", &built, EINVAL);
	built.data = (unsigned char *)zero_id;
	built.length = sizeof(zero_id);
	test_order_case("ID without a marker", &built, EINVAL);
	built.data = (unsigned char *)zero_size;
	built.length = sizeof(zero_size);
	test_order_case("size without a marker", &built, EINVAL);

	/* A Matroska document type, and after the EBML header no Segment. */
	memset(&head, 0, sizeof(head));
	memset(&built, 0, sizeof(built));
	put_element(&head, ID_DOCTYPE, "matroska", 8U);
	put_element(&built, ID_EBML, head.data, head.length);
	test_order_case("matroska", &built, EINVAL);
	buffer_free(&built);
	buffer_free(&head);
	memset(&head, 0, sizeof(head));
	put_element(&head, ID_DOCTYPE, "webm", 4U);
	put_element(&built, ID_EBML, head.data, head.length);
	put_bytes(&built, void_only, sizeof(void_only));
	test_order_case("no segment", &built, EINVAL);
	built.length -= sizeof(void_only);
	put_number(&built, ID_SEGMENT, 4U);
	put_byte(&built, 0x01U);
	put_number(&built, 0x00ffffffffffffffULL, 7U);

	/* The bytes of the header of an unknown segment: a Void of unknown size, a second Segment. */
	put_bytes(&built, unknown_void, sizeof(unknown_void));
	test_order_case("void of unknown size", &built, EINVAL);
	built.length -= sizeof(unknown_void);
	put_bytes(&built, segment_again, sizeof(segment_again));
	test_order_case("segment again", &built, EINVAL);
	built.length -= sizeof(segment_again);

	/* Tracks before the Info, and a Cluster before the Tracks. */
	memset(&tracks, 0, sizeof(tracks));
	memset(&entry, 0, sizeof(entry));
	memset(&info, 0, sizeof(info));
	put_uint(&entry, ID_NUMBER, 1U);
	put_uint(&entry, ID_TYPE, 2U);
	put_element(&entry, ID_CODEC, "A_OPUS", 6U);
	put_element(&tracks, ID_ENTRY, entry.data, entry.length);
	put_element(&built, ID_TRACKS, tracks.data, tracks.length);
	test_order_case("tracks before info", &built, EINVAL);
	built.length -= 4U + 8U + tracks.length;
	put_element(&built, ID_INFO, info.data, info.length);
	put_bytes(&built, cluster_first, sizeof(cluster_first));
	test_order_case("cluster before tracks", &built, EINVAL);
	buffer_free(&built);
	buffer_free(&head);
	buffer_free(&tracks);
	buffer_free(&entry);
	buffer_free(&info);

	/* The Segment of a known size too small for its Info. */
	memset(&head, 0, sizeof(head));
	memset(&built, 0, sizeof(built));
	memset(&info, 0, sizeof(info));
	put_element(&head, ID_DOCTYPE, "webm", 4U);
	put_element(&built, ID_EBML, head.data, head.length);
	put_number(&built, ID_SEGMENT, 4U);
	put_byte(&built, 0x80U | 8U);
	put_uint(&info, ID_SCALE, 1000000U);
	put_element(&built, ID_INFO, info.data, info.length);
	test_order_case("info past a known segment", &built, EINVAL);
	buffer_free(&built);
	buffer_free(&head);
	buffer_free(&info);

	/* The blocks of a cluster: before its time, back in time, damaged. */
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm.clusters.length -= 1U + 8U + 8U;	/* the Timecode */
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	cluster_case("block before the time", &webm, EINVAL);
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 100U);
	webm_block(&webm, 1U, 20, LACE_NONE, opus, 2U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	cluster_case("back in time", &webm, EINVAL);
	webm_start(&webm);
	tracks_av(&webm);
	webm_cluster(&webm, 100U);
	webm_block(&webm, 1U, 20, LACE_NONE, opus, 2U);
	webm_block(&webm, 2U, 19, LACE_NONE, opus, 2U);
	webm_block(&webm, 1U, 40, LACE_NONE, opus, 2U);
	webm_block(&webm, 2U, 30, LACE_NONE, opus, 2U);
	cluster_case("back in time across tracks", &webm, 0);
	webm_start(&webm);
	tracks_av(&webm);
	webm_cluster(&webm, 100U);
	webm_block(&webm, 2U, 40, LACE_NONE, opus, 2U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	webm_block(&webm, 2U, 20, LACE_NONE, opus, 2U);
	cluster_case("back in time of one of two tracks", &webm, EINVAL);
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_child(&webm, ID_SIMPLE, bad_lace, sizeof(bad_lace));
	cluster_case("damaged block", &webm, EINVAL);

	/* Elements of the Segment in a cluster of known size. */
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_child(&webm, ID_TAGS, junk, sizeof(junk));
	cluster_case("tags in a known cluster", &webm, EINVAL);

	/* A child past the end of a cluster of known size, and a child of unknown size. */
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_block(&webm, 1U, 0, LACE_NONE, opus, 2U);
	webm.clusters.data[11] -= 1U;
	cluster_case("child past its cluster", &webm, EINVAL);
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster(&webm, 0U);
	put_bytes(&webm.clusters, unknown_void, sizeof(unknown_void));
	webm.clusters.data[11] += 2U;
	cluster_case("child of unknown size", &webm, EINVAL);

	/* A Timecode of nine bytes, and cluster times at the end of 64 bits. */
	webm_start(&webm);
	tracks_audio(&webm, 0U, 0U);
	webm_cluster_unknown(&webm, 0U);
	webm_child(&webm, ID_TIMECODE, nine, sizeof(nine));
	cluster_case("timecode of nine bytes", &webm, EINVAL);
	for (i = 0; i < 3U; i++) {
		webm_start(&webm);
		tracks_audio(&webm, 0U, 0U);
		webm_cluster(&webm, times[i]);
		webm_block(&webm, 1U, 100, LACE_NONE, opus, 2U);
		cluster_case("time past 64 bits", &webm, EINVAL);
	}

	/* No track to play, too many, and four. */
	webm_start(&webm);
	webm.tracks[0].number = 1U;
	webm.tracks[0].type = 17U;
	webm.tracks[0].codec = "S_TEXT/UTF8";
	webm.track_count = 1U;
	webm_cluster(&webm, 0U);
	cluster_case("no track to play", &webm, ENOTSUP);
	for (i = 4U; i <= 5U; i++) {
		webm_start(&webm);
		for (t = 0; t < i; t++) {
			opus_track(&webm, 0U, 0U, 0U);
			webm.tracks[t].number = t + 1U;
		}

		/* A cluster of no block ends the case. */
		webm_cluster(&webm, 0U);

		/* Four are taken, five are refused. */
		if (i == 4U)
			cluster_case("four tracks", &webm, 0);
		else
			cluster_case("five tracks", &webm, ENOTSUP);
	}
}

/* The arguments, and what a callback returns. */
static void
test_callbacks(void)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct media_fragments_callbacks callbacks;
	struct stream stream;
	int error;

	/* Arguments that are missing do not break the parser. */
	error = media_webm_stream_create(NULL);
	test_check(error == EINVAL, "create of none", error, EINVAL);
	media_webm_stream_destroy(NULL);
	media_webm_stream_reset(NULL);
	build_av(&stream, 0, 0, 2000.0);
	record_start(&record);
	parser = parser_new();
	callbacks.context = &record;
	callbacks.init = record_init;
	callbacks.frame = record_frame;
	error = media_webm_stream_append(NULL, stream.bytes.data, stream.bytes.length, &callbacks);
	test_check(error == EINVAL, "no parser", error, EINVAL);
	error = media_webm_stream_append(parser, stream.bytes.data, stream.bytes.length, NULL);
	test_check(error == EINVAL, "no callbacks", error, EINVAL);
	callbacks.frame = NULL;
	error = media_webm_stream_append(parser, stream.bytes.data, stream.bytes.length, &callbacks);
	test_check(error == EINVAL, "no frame callback", error, EINVAL);
	callbacks.frame = record_frame;
	error = media_webm_stream_append(parser, NULL, 1U, &callbacks);
	test_check(error == EINVAL, "no bytes", error, EINVAL);
	error = media_webm_stream_append(parser, NULL, 0U, &callbacks);
	test_check(error == 0, "empty append", error, 0);
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == 0, "after the arguments", error, 0);
	media_webm_stream_destroy(parser);
	record_end(&record);

	/* A frame callback's error ends the append and keeps the parser in error. */
	record_start(&record);
	record.frame_error = ECANCELED;
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == ECANCELED && record.frame_count == 1U, "frame callback", error, ECANCELED);
	error = append(parser, &record, stream.bytes.data, 1U);
	test_check(error == EINVAL, "after the callback", error, EINVAL);
	media_webm_stream_destroy(parser);
	record_end(&record);

	/* An init callback's error too. */
	record_start(&record);
	record.init_error = ENOMEM;
	parser = parser_new();
	error = feed(parser, &record, stream.bytes.data, stream.bytes.length, FEED_WHOLE);
	test_check(error == ENOMEM && record.frame_count == 0U, "init callback", error, ENOMEM);
	media_webm_stream_destroy(parser);
	record_end(&record);
	stream_free(&stream);
}

/* Streams with one byte changed or cut short, in random pieces: an error state that a reset leaves. */
static void
test_damaged(void)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct stream streams[2];
	struct stream *stream;
	unsigned char *copy;
	size_t size;
	uint32_t draw;
	unsigned i;
	int error;
	int again;

	/* The standard streams. */
	build_av(&streams[0], 0, 0, 2000.0);
	build_av(&streams[1], 1, 1, 2000.0);
	for (i = 0; i < TEST_CASES; i++) {
		stream = &streams[i & 1U];
		copy = malloc(stream->bytes.length);
		if (copy == NULL)
			exit(2);

		/* The copy that is damaged. */
		memcpy(copy, stream->bytes.data, stream->bytes.length);
		size = stream->bytes.length;

		/* Cut short, or one byte changed. */
		draw = test_random();
		if (draw % 3U == 0U)
			size = test_random() % (size + 1U);
		else
			copy[test_random() % size] ^= (unsigned char)(1U + test_random() % 255U);

		/* The damaged stream. */
		record_start(&record);
		parser = parser_new();
		error = feed(parser, &record, copy, size, FEED_RANDOM);
		if (error != 0) {
			again = append(parser, &record, stream->bytes.data, 1U);
			test_check(again == EINVAL, "damaged then more", again, EINVAL);
		}

		/* A reset, and a good stream. */
		media_webm_stream_reset(parser);
		record_end(&record);
		record_start(&record);
		error = feed(parser, &record, stream->bytes.data, stream->bytes.length, FEED_WHOLE);
		test_check(error == 0 && record.inits == 1U, "damaged then good", error, 0);
		media_webm_stream_destroy(parser);
		record_end(&record);
		free(copy);
	}

	/* The two streams go. */
	stream_free(&streams[0]);
	stream_free(&streams[1]);
}

/* A file ffmpeg made: the push parser's frames against the file reader's packets. */
static void
test_made(
	const char *folder,
	const char *name)
{
	static struct record record;
	struct media_webm_stream *parser;
	struct media_file *file;
	struct media_packet packet;
	struct test_buffer want;
	unsigned char *data;
	char path[1024];
	size_t size;
	size_t index;
	int compared;
	int error;

	/* The file, by the push parser. */
	data = load(folder, name, &size);
	record_start(&record);
	parser = parser_new();
	error = feed(parser, &record, data, size, FEED_WHOLE);
	test_check(error == 0, name, error, 0);
	media_webm_stream_destroy(parser);

	/* The same file by the file's reader. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	error = media_file_open(path, &file);
	test_check(error == 0, name, error, 0);
	if (error != 0)
		exit(2);

	/* The file reader's bytes are gathered as it goes. */
	memset(&want, 0, sizeof(want));
	index = 0;
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;

		/* The next frame has the packet's track, bytes, keyframe and time, plus the delay. */
		if (index < record.frame_count) {
			test_check(record.frames[index].track == packet.track, name, record.frames[index].track, packet.track);
			test_check(record.frames[index].size == packet.size, name, (long long)record.frames[index].size, (long long)packet.size);
			test_check(record.frames[index].keyframe == packet.keyframe, name, record.frames[index].keyframe, packet.keyframe);
			test_check(record.frames[index].pts_us == packet.pts_us + record.delays[packet.track], name, record.frames[index].pts_us, packet.pts_us + record.delays[packet.track]);
		}

		/* Its bytes go after the others. */
		put_bytes(&want, packet.data, packet.size);
		index++;
	}

	/* It read to the end, and as many packets as frames. */
	test_check(error == ENODATA, name, error, ENODATA);
	test_check(index == record.frame_count && index > 0U, name, (long long)record.frame_count, (long long)index);
	media_file_close(file);

	/* The frames' bytes are the packets', in order. */
	compared = 1;
	if (want.length == record.payload.length)
		compared = memcmp(want.data, record.payload.data, want.length);

	/* They must be the same. */
	test_check(compared == 0, name, (long long)record.payload.length, (long long)want.length);
	test_chunks(data, size, name);
	record_end(&record);
	buffer_free(&want);
	free(data);
}

/* Reads a whole file of the folder. */
static unsigned char *
load(
	const char *folder,
	const char *name,
	size_t *size)
{
	char path[1024];
	unsigned char *data;
	FILE *stream;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	stream = fopen(path, "rb");
	if (stream == NULL)
		exit(2);

	/* Room for the largest file the test takes. */
	data = malloc(TEST_FILE_MAX);
	if (data == NULL)
		exit(2);

	/* The whole of it. */
	*size = fread(data, 1U, TEST_FILE_MAX, stream);
	fclose(stream);
	if (*size == 0 || *size == TEST_FILE_MAX)
		exit(2);

	/* Succeeded: the file's bytes, the caller's to free. */
	return data;
}

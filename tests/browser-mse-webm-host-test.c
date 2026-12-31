/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks a SourceBuffer's store (libbrowser's page/mse.c) reading a WebM of
 * VP9 pictures (their lengths from their times, the held last frame, resets,
 * changes of size, seek and ffmpeg's files) and of Opus sound: the container chosen with mse_buffer_set_container, the
 * initialization segment and the frames, buffered, what the feed hands an
 * engine and its seek, the timestamp offset and the append window, what is
 * refused, a change between MP4 and WebM, appends cut anywhere, broken
 * input and eviction.  The one argument is the folder of ffmpeg's files.
 *
 * Every expected number is worked out by hand: a packet's first byte 0xf8
 * is a 20 ms Opus packet (RFC 6716 3.1), packet n is at n * 20 ms, the
 * track's CodecDelay is 6.5 ms (taken off what the feed hands over), and
 * Opus needs 80 ms before the time it starts at (RFC 7845 4.6).
 */

#include "page/mse.h"
#include "base/media-type.h"
#include "base/ranges.h"
#include "base/thread.h"
#include "userland/desktop/libmedia/media.h"
#include "userland/tests/browser-threads/threads-posix.h"
#include "tests/webm-build.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most frames a drain collects. */
#define FRAMES_MAX	2048U

/* The damaged and cut streams tried. */
#define BROKEN_CASES	500U

/* The CodecDelay of the built tracks, in nanoseconds and in microseconds. */
#define DELAY_NS	6500000U
#define DELAY_US	6500

/* The checks made and the ones that failed. */
static unsigned long checks;
static unsigned long failures;

/* The picture's size the latest append reported. */
static int last_width;
static int last_height;

/* The folder of ffmpeg's files. */
static const char *folder;

/* The state of the random numbers, the same on every run. */
static uint32_t seed = 20261231U;

/* What a built initialization segment says of its tracks. */
struct init_options {
	const char *codec;		/* of the sound */
	unsigned channels;
	int encoded;			/* the sound is compressed or encrypted */
	int video;			/* a video track too */
	int no_audio;			/* no sound track */
};

/* A source with one buffer and its feed. */
struct rig {
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct media_feed feed;
};

/* The frames a feed handed over, in order. */
struct drained {
	size_t count;
	int64_t pts[FRAMES_MAX];
	int64_t dts[FRAMES_MAX];
	uint64_t generation[FRAMES_MAX];
	unsigned number[FRAMES_MAX];
	size_t size[FRAMES_MAX];
	int key[FRAMES_MAX];
};

static void check(int ok, const char *what, int line);
static void check_equal(long long got, long long want, const char *what, int line);
static void check_text(const char *got, const char *want, const char *what, int line);
static uint32_t random_number(void);
static void init_default(struct init_options *options);
static void build_init(struct test_buffer *out, const struct init_options *options);
static void build_cluster(struct test_buffer *out, unsigned first, unsigned count, size_t payload);
static void rig_make(struct rig *rig, size_t quota, unsigned container);
static void rig_free(struct rig *rig);
static int append_at(struct mse_buffer *buffer, const unsigned char *bytes, size_t length, double offset, double start, double end, unsigned *flags);
static int append(struct rig *rig, const struct test_buffer *bytes, unsigned *flags);
static int append_pieces(struct mse_buffer *buffer, const unsigned char *bytes, size_t length, size_t piece);
static void ranges_text(struct mse_buffer *buffer, char *out, size_t size);
static int drain(struct rig *rig, struct drained *out);
static int seek_read(struct rig *rig, int64_t time, int64_t *start, int64_t *pts, unsigned *number);
static unsigned char *load(const char *name, size_t *size);
static void test_init_and_frames(void);
static void test_seek(void);
static void test_times(void);
static void test_refused(void);
static void test_change(void);
static void test_cut(void);
static void test_pieces(void);
static void test_broken(void);
static void test_quota(void);
static void test_types(void);
static void test_vp9_types(void);
static void check_vp9_table(int taken);
static void test_made(void);
static void build_video_init(struct test_buffer *out, unsigned width, unsigned height, int with_sound, const char *codec);
struct video_frame;
static void build_video_cluster(struct test_buffer *out, uint64_t time, const struct video_frame *frames, unsigned count, unsigned first, int unknown);
static size_t drain_pictures(struct rig *rig, uint64_t *generations, size_t room, int *error);
static void end_before(struct rig *rig, double from, const char *want, int line);
static void test_video_init(void);
static void test_video_lengths(void);
static void test_video_said_lengths(void);
static void test_video_clusters(void);
static void test_video_unknown(void);
static void test_video_reset(void);
static void test_video_sizes(void);
static void test_video_times(void);
static void test_video_made(void);

#define CHECK(condition)		check((condition) != 0, #condition, __LINE__)
#define CHECK_EQ(got, want)		check_equal((long long)(got), (long long)(want), #got, __LINE__)
#define CHECK_TEXT(got, want)		check_text((got), (want), #got, __LINE__)

/*
 * Runs every case.
 */
int
main(
	int argc,
	char **argv)
{
	int error;

	/* The folder of the files, and the threads the store's lock needs. */
	if (argc != 2)
		return 2;

	/* The folder the files are in. */
	folder = argv[1];
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;

	/* The cases. */
	test_init_and_frames();
	test_seek();
	test_times();
	test_refused();
	test_change();
	test_cut();
	test_pieces();
	test_broken();
	test_quota();
	test_types();
	test_vp9_types();
	test_made();
	test_video_init();
	test_video_lengths();
	test_video_said_lengths();
	test_video_clusters();
	test_video_unknown();
	test_video_reset();
	test_video_sizes();
	test_video_times();
	test_video_made();

	/* The verdict. */
	if (failures != 0UL) {
		printf("browser-mse-webm-host-test: FAIL (%lu of %lu checks)\n", failures, checks);
		return 1;
	}

	/* Every check passed. */
	printf("browser-mse-webm-host-test: PASS (%lu checks)\n", checks);

	/* Succeeded: every check held. */
	return 0;
}

/* Counts one check and names it when it fails. */
static void
check(
	int ok,
	const char *what,
	int line)
{
	/* The count, and the failure's name. */
	checks++;
	if (!ok) {
		failures++;
		printf("FAIL line %d: %s\n", line, what);
	}
}

/* Counts one check of two numbers. */
static void
check_equal(
	long long got,
	long long want,
	const char *what,
	int line)
{
	/* The count, and both numbers on a failure. */
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL line %d: %s = %lld, want %lld\n", line, what, got, want);
	}
}

/* Counts one check of two texts. */
static void
check_text(
	const char *got,
	const char *want,
	const char *what,
	int line)
{
	int compared;

	/* The count, and both texts on a failure. */
	checks++;
	compared = strcmp(got, want);
	if (compared != 0) {
		failures++;
		printf("FAIL line %d: %s = \"%s\", want \"%s\"\n", line, what, got, want);
	}
}

/* The next random number (xorshift). */
static uint32_t
random_number(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;

	/* Succeeded: the next number. */
	return seed;
}

/* The options of an Opus sound track alone, two channels. */
static void
init_default(
	struct init_options *options)
{
	memset(options, 0, sizeof(*options));
	options->codec = "A_OPUS";
	options->channels = 2U;
}

/*
 * An initialization segment: the EBML header, a Segment of unknown size (so
 * that clusters may follow), its Info and its Tracks.
 */
static void
build_init(
	struct test_buffer *out,
	const struct init_options *options)
{
	static struct test_webm webm;
	struct test_track *track;

	/* An EBML header, and a Segment of unknown size. */
	webm_start(&webm);
	webm.unknown_segment = 1;
	if (!options->no_audio) {
		opus_track(&webm, DELAY_NS, 80000000U, 0U);
		track = &webm.tracks[webm.track_count - 1U];
		track->codec = options->codec;
		track->channels = options->channels;
		track->rate = 48000.0;
		track->encoded = options->encoded;
	}

	/* The video track, where asked for. */
	if (options->video) {
		track = &webm.tracks[webm.track_count];
		track->number = 2U;
		track->type = 1U;
		track->codec = "V_VP9";
		webm.track_count++;
	}

	/* The builder's bytes; then it goes. */
	webm_build(&webm, out);
	webm_free(&webm);
}

/*
 * A cluster of count Opus packets from packet first, 20 ms apart, each of
 * payload bytes: the TOC byte 0xf8 and the packet's number.
 */
static void
build_cluster(
	struct test_buffer *out,
	unsigned first,
	unsigned count,
	size_t payload)
{
	static struct test_webm webm;
	unsigned char *bytes;
	unsigned i;
	unsigned number;

	/* One block's bytes, numbered for each block. */
	bytes = calloc(1, payload);
	if (bytes == NULL)
		exit(2);

	/* One cluster, timed at the first block's place. */
	webm_start(&webm);
	webm_cluster(&webm, (uint64_t)first * 20U);
	for (i = 0; i < count; i++) {
		number = first + i;
		bytes[0] = 0xf8U;
		bytes[1] = (unsigned char)(number & 0xffU);
		bytes[2] = (unsigned char)(number >> 8);
		webm_block(&webm, 1U, (int)(i * 20U), LACE_NONE, bytes, payload);
	}

	/* Only the cluster is kept. */
	put_bytes(out, webm.clusters.data, webm.clusters.length);
	webm_free(&webm);
	free(bytes);
}

/* Makes a source and a buffer of a container. */
static void
rig_make(
	struct rig *rig,
	size_t quota,
	unsigned container)
{
	int error;

	/* A source with one buffer of the quota and container. */
	memset(rig, 0, sizeof(*rig));
	error = mse_source_create(&rig->source);
	if (error != 0)
		exit(2);

	/* Its buffer. */
	error = mse_buffer_add(rig->source, quota, &rig->buffer);
	if (error != 0)
		exit(2);

	/* Of the asked container. */
	error = mse_buffer_set_container(rig->buffer, container);
	if (error != 0)
		exit(2);
}

/* Destroys a rig. */
static void
rig_free(
	struct rig *rig)
{
	mse_source_destroy(rig->source);
	memset(rig, 0, sizeof(*rig));
}

/* Appends bytes with an offset and an append window; *flags are the append's. */
static int
append_at(
	struct mse_buffer *buffer,
	const unsigned char *bytes,
	size_t length,
	double offset,
	double start,
	double end,
	unsigned *flags)
{
	struct mse_append record;
	int error;

	/* The window and the offset of this append. */
	memset(&record, 0, sizeof(record));
	record.timestamp_offset = offset;
	record.window_start = start;
	record.window_end = end;
	error = mse_buffer_append(buffer, bytes, length, &record);
	last_width = record.width;
	last_height = record.height;
	if (flags != NULL)
		*flags = record.flags;

	/* The append's own error. */
	if (error != 0)
		return error;

	/* Succeeded: the piece was taken. */
	return 0;
}

/* Appends a built piece with no offset and the window open. */
static int
append(
	struct rig *rig,
	const struct test_buffer *bytes,
	unsigned *flags)
{
	int error;

	/* The whole piece at once. */
	error = append_at(rig->buffer, bytes->data, bytes->length, 0.0, 0.0, INFINITY, flags);
	if (error != 0)
		return error;

	/* Succeeded: the piece was taken. */
	return 0;
}

/* Appends bytes in pieces of piece bytes (0: random lengths of 1 to 200). */
static int
append_pieces(
	struct mse_buffer *buffer,
	const unsigned char *bytes,
	size_t length,
	size_t piece)
{
	size_t done;
	size_t take;
	int error;

	/* Piece by piece; the first error stops it. */
	for (done = 0; done < length; done += take) {
		take = piece;
		if (take == 0U)
			take = 1U + random_number() % 200U;

		/* The last piece is what is left. */
		if (take > length - done)
			take = length - done;

		/* One piece. */
		error = append_at(buffer, bytes + done, take, 0.0, 0.0, INFINITY, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: all of it was taken. */
	return 0;
}

/* The buffered ranges of a buffer as text, "[a, b) [c, d)". */
static void
ranges_text(
	struct mse_buffer *buffer,
	char *out,
	size_t size)
{
	struct wb_ranges ranges;
	size_t used;
	size_t i;
	int error;
	const char *separator;

	/* The ranges, as text. */
	wb_ranges_init(&ranges);
	out[0] = 0;
	used = 0;
	error = mse_buffer_ranges(buffer, &ranges);
	if (error != 0)
		snprintf(out, size, "error %d", error);

	/* One range after another. */
	for (i = 0; error == 0 && i < ranges.count && used < size; i++) {
		/* A space between two ranges. */
		separator = " ";
		if (i == 0)
			separator = "";

		/* This range. */
		used += (size_t)snprintf(out + used, size - used, "%s[%.6f, %.6f)", separator, ranges.items[2U * i], ranges.items[2U * i + 1U]);
	}

	/* The list goes. */
	wb_ranges_release(&ranges);
}

/* Reads frames of the sound until the feed gives none; returns that error. */
static int
drain(
	struct rig *rig,
	struct drained *out)
{
	struct media_packet packet;
	uint64_t generation;
	void *hold;
	size_t i;
	int error;

	/* The feed of the source's tracks. */
	error = mse_source_feed(rig->source, &rig->feed);
	if (error != 0)
		return error;

	/* Every frame until there is no more. */
	out->count = 0;
	for (;;) {
		error = rig->feed.read(rig->feed.context, MEDIA_TRACK_AUDIO, &packet, &generation, &hold);
		if (error != 0)
			return error;

		/* Kept while there is room. */
		i = out->count;
		if (i < FRAMES_MAX) {
			out->pts[i] = packet.pts_us;
			out->dts[i] = packet.dts_us;
			out->generation[i] = generation;
			out->key[i] = packet.keyframe;
			out->size[i] = packet.size;
			out->number[i] = 0;
			if (packet.size >= 3U)
				out->number[i] = (unsigned)packet.data[1] | (unsigned)packet.data[2] << 8;

			/* One more frame kept. */
			out->count++;
		}

		/* The packet is given back. */
		rig->feed.release(rig->feed.context, hold);
	}
}

/* Seeks the feed to a time, then reads one frame. */
static int
seek_read(
	struct rig *rig,
	int64_t time,
	int64_t *start,
	int64_t *pts,
	unsigned *number)
{
	struct media_packet packet;
	uint64_t generation;
	void *hold;
	int error;

	/* Nothing yet. */
	*start = 0;
	*pts = 0;
	*number = 0;
	error = mse_source_feed(rig->source, &rig->feed);
	if (error != 0)
		return error;

	/* Sought to the time. */
	error = rig->feed.seek(rig->feed.context, time, start);
	if (error != 0)
		return error;

	/* The first packet after it. */
	error = rig->feed.read(rig->feed.context, MEDIA_TRACK_AUDIO, &packet, &generation, &hold);
	if (error != 0)
		return error;

	/* Its time and number. */
	*pts = packet.pts_us;
	if (packet.size >= 3U)
		*number = (unsigned)packet.data[1] | (unsigned)packet.data[2] << 8;

	/* The packet is given back. */
	rig->feed.release(rig->feed.context, hold);

	/* Succeeded: the packet was read. */
	return 0;
}

/* Reads a file of the folder whole. */
static unsigned char *
load(
	const char *name,
	size_t *size)
{
	char path[1024];
	FILE *file;
	unsigned char *data;
	long length;
	size_t got;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "rb");
	if (file == NULL)
		exit(2);

	/* Its length. */
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	data = malloc((size_t)length + 1U);
	if (data == NULL)
		exit(2);

	/* The whole of it. */
	got = fread(data, 1, (size_t)length, file);
	if (got != (size_t)length)
		exit(2);

	/* The file is read. */
	fclose(file);
	*size = (size_t)length;

	/* Succeeded: the bytes, the caller's to free. */
	return data;
}

/*
 * The initialization segment, the frames, buffered and what the feed hands
 * over: the codec's delay taken off.
 */
static void
test_init_and_frames(void)
{
	static struct drained got;
	struct test_buffer init;
	struct test_buffer media;
	struct init_options options;
	struct media_track track;
	struct rig rig;
	uint64_t actual;
	char text[256];
	unsigned flags;
	unsigned i;
	int wrong;
	int error;

	/* An initialization segment and three clusters of media. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	init_default(&options);
	build_init(&init, &options);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);

	/* The init: the first one, and the feed's track is Opus with its OpusHead. */
	error = append(&rig, &init, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_INIT | MSE_APPEND_FIRST_INIT);
	error = mse_source_feed(rig.source, &rig.feed);
	CHECK_EQ(error, 0);
	memset(&track, 0, sizeof(track));
	error = rig.feed.track(rig.feed.context, MEDIA_TRACK_AUDIO, 0U, &actual, &track);
	CHECK_EQ(error, 0);
	CHECK_EQ(track.codec, MEDIA_CODEC_OPUS);
	CHECK_EQ(track.private_size, 19);
	CHECK(track.private_data != NULL && memcmp(track.private_data, "OpusHead", 8) == 0);

	/* Three clusters of a second: 150 packets, none lost, buffered from 0 to the last one's end. */
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 50U, 3U);
	build_cluster(&media, 100U, 50U, 3U);
	error = append(&rig, &media, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 3.000000)");

	/* The reading: the container's times less 6.5 ms, the bytes as they are; then waiting, then the end. */
	error = drain(&rig, &got);
	CHECK_EQ(error, EAGAIN);
	CHECK_EQ(got.count, 150);
	wrong = 0;
	for (i = 0; i < got.count; i++) {
		if (got.pts[i] != (int64_t)i * 20000 - DELAY_US || got.dts[i] != got.pts[i])
			wrong++;

		/* Numbers, sizes and keyframes as built. */
		if (got.number[i] != i ||
		    got.size[i] != 3U ||
		    got.key[i] != 1)
			wrong++;
	}

	/* None differed. */
	CHECK_EQ(wrong, 0);
	CHECK_EQ(got.pts[0], -6500);
	mse_source_end(rig.source, 1);
	error = drain(&rig, &got);
	CHECK_EQ(error, ENODATA);

	/* Everything goes. */
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);
}

/*
 * The seek: back to the packet holding the time 80 ms earlier, but not over
 * a gap beyond the slack (twice the longest frame, 40 ms) or another
 * generation.
 */
static void
test_seek(void)
{
	struct test_buffer init;
	struct test_buffer other;
	struct test_buffer media;
	struct init_options options;
	struct rig rig;
	int64_t start;
	int64_t pts;
	unsigned number;
	int error;

	/* An initialization segment in stereo, one in mono, and media. */
	memset(&init, 0, sizeof(init));
	memset(&other, 0, sizeof(other));
	memset(&media, 0, sizeof(media));
	init_default(&options);
	build_init(&init, &options);
	options.channels = 1U;
	build_init(&other, &options);

	/* Two seconds and a half of packets. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 50U, 3U);
	build_cluster(&media, 100U, 25U, 3U);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);

	/* 2 s is in packet 100 (2.00 to 2.02); 1.92 s is the start of packet 96. */
	error = seek_read(&rig, 2000000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 96);
	CHECK_EQ(pts, 1920000 - DELAY_US);
	CHECK_EQ(start, 1920000);

	/* 2.01 s: 1.93 s is in packet 96 too. */
	error = seek_read(&rig, 2010000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 96);

	/* Within 80 ms of the head: the first packet. */
	error = seek_read(&rig, 50000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 0);
	CHECK_EQ(pts, -DELAY_US);
	error = seek_read(&rig, 0, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 0);
	rig_free(&rig);
	buffer_free(&media);

	/* A gap of 60 ms (from 1.90 to 1.96): the reading starts after it. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 45U, 3U);
	build_cluster(&media, 98U, 27U, 3U);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = seek_read(&rig, 2000000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 98);
	CHECK_EQ(pts, 1960000 - DELAY_US);
	rig_free(&rig);
	buffer_free(&media);

	/* A gap of 40 ms, the slack itself (from 1.96 to 2.00), is crossed: 1.92 s is packet 96. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 48U, 3U);
	build_cluster(&media, 100U, 25U, 3U);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = seek_read(&rig, 2000000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 96);
	rig_free(&rig);
	buffer_free(&media);

	/* Another generation from packet 98 on (1.96 s): the reading starts with it. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 48U, 3U);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &other, NULL);
	CHECK_EQ(error, 0);
	buffer_free(&media);
	build_cluster(&media, 98U, 27U, 3U);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = seek_read(&rig, 2000000, &start, &pts, &number);
	CHECK_EQ(error, 0);
	CHECK_EQ(number, 98);

	/* A time not buffered waits. */
	error = seek_read(&rig, 60000000, &start, &pts, &number);
	CHECK_EQ(error, EAGAIN);

	/* Everything goes. */
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&other);
	buffer_free(&media);
}

/* The timestamp offset and the append window work on the container's times. */
static void
test_times(void)
{
	static struct drained got;
	struct test_buffer init;
	struct test_buffer media;
	struct init_options options;
	struct rig rig;
	char text[256];
	int error;

	/* An initialization segment and three seconds of media. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	init_default(&options);
	build_init(&init, &options);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&media, 50U, 50U, 3U);
	build_cluster(&media, 100U, 50U, 3U);

	/* An offset of 10 s. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length, 10.0, 0.0, INFINITY, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[10.000000, 13.000000)");
	error = drain(&rig, &got);
	CHECK_EQ(error, EAGAIN);
	CHECK_EQ(got.pts[0], 10000000 - DELAY_US);
	rig_free(&rig);

	/* An append window of 0.5 to 1.0 s: packets 25 to 49. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length, 0.0, 0.5, 1.0, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.500000, 1.000000)");
	error = drain(&rig, &got);
	CHECK_EQ(error, EAGAIN);
	CHECK_EQ(got.count, 25);
	CHECK_EQ(got.number[0], 25);
	CHECK_EQ(got.pts[0], 500000 - DELAY_US);
	rig_free(&rig);

	/* An offset of -1 s: packets before 0 are dropped, packet 50 comes at 0. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length, -1.0, 0.0, INFINITY, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 2.000000)");
	error = drain(&rig, &got);
	CHECK_EQ(got.count, 100);
	CHECK_EQ(got.number[0], 50);
	CHECK_EQ(got.pts[0], -DELAY_US);
	rig_free(&rig);

	/* The built bytes go. */
	buffer_free(&init);
	buffer_free(&media);
}

/* What is refused: video, sound other than Opus, encryption, and MP4 bytes. */
static void
test_refused(void)
{
	struct test_buffer bytes;
	struct test_buffer media;
	struct init_options options;
	struct rig rig;
	unsigned flags;
	unsigned which;
	int error;

	/* Each kind of track that is not taken. */
	memset(&bytes, 0, sizeof(bytes));
	memset(&media, 0, sizeof(media));
	for (which = 0; which < 4U; which++) {
		init_default(&options);
		if (which == 0U) {
			options.video = 1;
		} else if (which == 1U) {
			options.video = 1;
			options.no_audio = 1;
		} else if (which == 2U) {
			options.codec = "A_VORBIS";
		} else {
			options.encoded = 1;
		}

		/* Refused, with nothing taken. */
		build_init(&bytes, &options);
		rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
		error = append(&rig, &bytes, &flags);
		CHECK_EQ(error, ENOTSUP);
		CHECK_EQ(flags & (MSE_APPEND_INIT | MSE_APPEND_FRAMES), 0);
		rig_free(&rig);
		buffer_free(&bytes);
	}

	/* MP4 bytes in a WebM buffer: the append error, and the buffer takes a WebM after the reset. */
	put_box(&bytes, "ftyp", "isom\0\0\0\0isom", 12U);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &bytes, NULL);
	CHECK_EQ(error, EINVAL);
	mse_buffer_reset(rig.buffer);
	buffer_free(&bytes);
	init_default(&options);
	build_init(&bytes, &options);
	build_cluster(&media, 0U, 10U, 3U);
	error = append(&rig, &bytes, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_INIT | MSE_APPEND_FIRST_INIT);
	error = append(&rig, &media, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES);
	rig_free(&rig);

	/* WebM bytes in an MP4 buffer are passed over as a large unknown box: no error, no init. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_MP4);
	error = append(&rig, &bytes, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, 0);
	CHECK_EQ(mse_buffer_has_init(rig.buffer), 0);
	rig_free(&rig);

	/* The container's arguments. */
	CHECK_EQ(mse_buffer_set_container(NULL, MSE_CONTAINER_WEBM), EINVAL);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_MP4);
	CHECK_EQ(mse_buffer_set_container(rig.buffer, 7U), EINVAL);
	rig_free(&rig);

	/* The built bytes go. */
	buffer_free(&bytes);
	buffer_free(&media);
}

/* A change between MP4 and WebM (changeType): the frames stay, an init comes first. */
static void
test_change(void)
{
	static struct drained got;
	struct test_buffer init;
	struct test_buffer media;
	struct init_options options;
	struct rig rig;
	unsigned char *mp4;
	unsigned char *av;
	size_t mp4_size;
	size_t av_size;
	struct wb_ranges ranges;
	unsigned flags;
	int error;

	/* The WebM pieces and the two MP4 files. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	init_default(&options);
	build_init(&init, &options);
	build_cluster(&media, 0U, 50U, 3U);
	mp4 = load("aac.mp4", &mp4_size);
	av = load("av.mp4", &av_size);

	/* AAC in MP4, then Opus in WebM from 5 s, then AAC again from 10 s. */
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_MP4);
	error = append_at(rig.buffer, mp4, mp4_size, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags & (MSE_APPEND_INIT | MSE_APPEND_FIRST_INIT | MSE_APPEND_FRAMES), MSE_APPEND_INIT | MSE_APPEND_FIRST_INIT | MSE_APPEND_FRAMES);
	CHECK_EQ(mse_buffer_set_container(rig.buffer, MSE_CONTAINER_WEBM), 0);

	/* A cluster before the new init is the append error. */
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, EINVAL);
	mse_buffer_reset(rig.buffer);
	error = append(&rig, &init, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_INIT);
	error = append_at(rig.buffer, media.data, media.length, 5.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES);

	/* The same container again changes nothing: the next cluster needs no init. */
	CHECK_EQ(mse_buffer_set_container(rig.buffer, MSE_CONTAINER_WEBM), 0);
	buffer_free(&media);
	build_cluster(&media, 50U, 50U, 3U);
	error = append_at(rig.buffer, media.data, media.length, 5.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES);

	/* The buffer changes its type to MP4. */
	CHECK_EQ(mse_buffer_set_container(rig.buffer, MSE_CONTAINER_MP4), 0);
	error = append_at(rig.buffer, mp4, mp4_size, 10.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags & (MSE_APPEND_INIT | MSE_APPEND_FRAMES), MSE_APPEND_INIT | MSE_APPEND_FRAMES);

	/* Three ranges: the AAC, the Opus from 5 to 7 s, the AAC again. */
	wb_ranges_init(&ranges);
	error = mse_buffer_ranges(rig.buffer, &ranges);
	CHECK_EQ(error, 0);
	CHECK_EQ(ranges.count, 3);
	if (ranges.count == 3U) {
		CHECK(ranges.items[0] < 0.1);
		CHECK(ranges.items[2] == 5.0 && ranges.items[3] == 7.0);
		CHECK(ranges.items[4] >= 10.0 && ranges.items[4] < 10.1);
	}

	/* The ranges go. */
	wb_ranges_release(&ranges);
	error = drain(&rig, &got);
	CHECK_EQ(error, EAGAIN);
	rig_free(&rig);

	/* An MP4 of pictures and sound cannot become a WebM of sound alone: the number of tracks differs. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_MP4);
	error = append_at(rig.buffer, av, av_size, 0.0, 0.0, INFINITY, NULL);
	CHECK_EQ(error, 0);
	CHECK_EQ(mse_buffer_set_container(rig.buffer, MSE_CONTAINER_WEBM), 0);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, EINVAL);
	rig_free(&rig);

	/* Everything goes. */
	free(mp4);
	free(av);
	buffer_free(&init);
	buffer_free(&media);
}

/* An append cut in the middle of a cluster, reset, and a cluster at another time. */
static void
test_cut(void)
{
	static struct drained got;
	struct test_buffer init;
	struct test_buffer media;
	struct test_buffer later;
	struct init_options options;
	struct rig rig;
	char text[256];
	unsigned flags;
	size_t cut;
	int error;

	/* A cluster to cut, and one after the cut. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	memset(&later, 0, sizeof(later));
	init_default(&options);
	build_init(&init, &options);
	build_cluster(&media, 0U, 50U, 3U);
	build_cluster(&later, 250U, 25U, 3U);

	/* The cluster's header is 12 bytes, its Timecode 17, each block 16: 30 blocks and half of one. */
	cut = 12U + 17U + 30U * 16U + 8U;
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, cut, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES | MSE_APPEND_IN_SEGMENT);
	mse_buffer_reset(rig.buffer);
	error = append(&rig, &later, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags, MSE_APPEND_FRAMES);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.600000) [5.000000, 5.500000)");
	error = drain(&rig, &got);
	CHECK_EQ(got.count, 30);
	rig_free(&rig);

	/* The built bytes go. */
	buffer_free(&init);
	buffer_free(&media);
	buffer_free(&later);
}

/* A stream appended in small pieces gives what one append gives. */
static void
test_pieces(void)
{
	static struct drained whole;
	static struct drained pieces;
	struct test_buffer stream;
	struct init_options options;
	struct rig rig;
	struct rig other;
	char text[256];
	char other_text[256];
	static const size_t lengths[] = { 1U, 7U, 64U, 0U, 0U, 0U };
	unsigned flags;
	unsigned which;
	unsigned i;
	int wrong;
	int error;

	/* A stream of two clusters, appended whole. */
	memset(&stream, 0, sizeof(stream));
	init_default(&options);
	build_init(&stream, &options);
	build_cluster(&stream, 0U, 50U, 3U);
	build_cluster(&stream, 50U, 50U, 3U);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append(&rig, &stream, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	error = drain(&rig, &whole);
	CHECK_EQ(whole.count, 100);

	/* Each piece length gives the same frames. */
	for (which = 0; which < sizeof(lengths) / sizeof(lengths[0]); which++) {
		rig_make(&other, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
		error = append_pieces(other.buffer, stream.data, stream.length, lengths[which]);
		CHECK_EQ(error, 0);
		ranges_text(other.buffer, other_text, sizeof(other_text));
		CHECK_TEXT(other_text, text);
		error = drain(&other, &pieces);
		CHECK_EQ(pieces.count, whole.count);
		wrong = 0;
		for (i = 0; i < whole.count && i < pieces.count; i++) {
			if (pieces.pts[i] != whole.pts[i] ||
			    pieces.number[i] != whole.number[i] ||
			    pieces.size[i] != whole.size[i])
				wrong++;
		}

		/* None differed. */
		CHECK_EQ(wrong, 0);
		rig_free(&other);
	}

	/* A cluster partly appended is within a media segment; its last byte ends it. */
	rig_free(&rig);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append_at(rig.buffer, stream.data, stream.length - 1U, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK(flags & MSE_APPEND_IN_SEGMENT);
	error = append_at(rig.buffer, stream.data + stream.length - 1U, 1U, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK(!(flags & MSE_APPEND_IN_SEGMENT));

	/* Everything goes. */
	rig_free(&rig);
	buffer_free(&stream);
}

/* Changed and cut streams: only the append errors, and a correct stream after the reset. */
static void
test_broken(void)
{
	static struct drained got;
	struct test_buffer stream;
	struct init_options options;
	struct rig rig;
	unsigned char *copy;
	unsigned char *exact;
	size_t length;
	size_t at;
	unsigned round;
	unsigned wrong;
	int error;

	/* A stream of three clusters, and room for a copy. */
	memset(&stream, 0, sizeof(stream));
	init_default(&options);
	build_init(&stream, &options);
	build_cluster(&stream, 0U, 20U, 3U);
	build_cluster(&stream, 20U, 20U, 3U);
	build_cluster(&stream, 40U, 20U, 3U);
	copy = malloc(stream.length);
	if (copy == NULL)
		exit(2);

	/* Many damaged copies. */
	wrong = 0;
	for (round = 0; round < BROKEN_CASES; round++) {
		/* One byte changed, or the stream cut. */
		memcpy(copy, stream.data, stream.length);
		length = stream.length;
		if (round % 2U == 0U) {
			at = random_number() % length;
			copy[at] = (unsigned char)(copy[at] + 1U + random_number() % 255U);
		} else {
			length = random_number() % length;
		}

		/* In an allocation of its own size, so that a read past it is seen. */
		exact = malloc(length + 1U);
		if (exact == NULL)
			exit(2);

		/* The damaged bytes. */
		memcpy(exact, copy, length);
		rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
		error = append_pieces(rig.buffer, exact, length, 0U);
		if (error != 0 &&
		    error != EINVAL &&
		    error != ENOTSUP &&
		    error != EFBIG &&
		    error != ENOBUFS)
			wrong++;

		/* The copy goes. */
		free(exact);

		/* After the reset a correct stream is taken and read to its end. */
		mse_buffer_reset(rig.buffer);
		error = append(&rig, &stream, NULL);
		if (error != 0)
			wrong++;

		/* Read to the end of the stream. */
		mse_source_end(rig.source, 1);
		error = drain(&rig, &got);
		if (error != ENODATA && error != EAGAIN)
			wrong++;

		/* The rig goes. */
		rig_free(&rig);
	}

	/* No copy went wrong. */
	CHECK_EQ(wrong, 0);

	/* The stream goes. */
	free(copy);
	buffer_free(&stream);
}

/* Eviction: read frames behind the position go; what cannot go leaves ENOSPC. */
static void
test_quota(void)
{
	static struct drained got;
	struct test_buffer init;
	struct test_buffer media;
	struct init_options options;
	struct rig rig;
	struct wb_ranges ranges;
	size_t quota;
	unsigned i;
	int error;

	/* Four clusters of large packets. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	init_default(&options);
	build_init(&init, &options);
	for (i = 0; i < 4U; i++)
		build_cluster(&media, i * 50U, 50U, 1000U);

	/* A quota of 256 KiB. */
	quota = (size_t)256 * 1024U;

	/* 200 packets of 1,000 bytes; all read, the position 3 s. */
	rig_make(&rig, quota, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = drain(&rig, &got);
	CHECK_EQ(got.count, 200);
	error = mse_buffer_evict(rig.buffer, (size_t)100 * 1024U, 3.0);
	CHECK_EQ(error, 0);
	CHECK(mse_buffer_bytes(rig.buffer) + (size_t)100 * 1024U <= quota);
	wb_ranges_init(&ranges);
	error = mse_buffer_ranges(rig.buffer, &ranges);
	CHECK_EQ(error, 0);
	CHECK_EQ(ranges.count, 1);
	if (ranges.count == 1U) {
		CHECK(ranges.items[0] > 0.0 && ranges.items[0] < 3.0);
		CHECK(ranges.items[1] == 4.0);
	}

	/* The ranges go. */
	wb_ranges_release(&ranges);
	error = mse_buffer_evict(rig.buffer, (size_t)300 * 1024U, 3.0);
	CHECK_EQ(error, ENOSPC);
	rig_free(&rig);

	/* Nothing played yet: nothing goes. */
	rig_make(&rig, quota, MSE_CONTAINER_WEBM);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = mse_buffer_evict(rig.buffer, (size_t)100 * 1024U, 0.0);
	CHECK_EQ(error, ENOSPC);
	rig_free(&rig);

	/* The built bytes go. */
	buffer_free(&init);
	buffer_free(&media);
}

/* One type and the answers of canPlayType and of Media Source Extensions, with the kinds of a positive answer. */
struct type_case {
	const char *type;
	unsigned play;
	unsigned mse;
	unsigned kinds;
};

/*
 * The answers about WebM and Ogg types and about Opus: Opus sound is taken,
 * VP9 is not, and Media Source Extensions take Opus in WebM only.
 */
static void
test_types(void)
{
	static const struct type_case types[] = {
		{ "audio/webm; codecs=\"opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_PROBABLY, MEDIA_TYPE_AUDIO | MEDIA_TYPE_WEBM },
		{ "video/webm; codecs=\"opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_PROBABLY, MEDIA_TYPE_AUDIO | MEDIA_TYPE_WEBM },
		{ "audio/webm", MEDIA_TYPE_MAYBE, MEDIA_TYPE_NO, MEDIA_TYPE_AUDIO | MEDIA_TYPE_WEBM },
		{ "video/webm", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "video/webm; codecs=\"vp9\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "video/webm; codecs=\"vp9,opus\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "video/webm; codecs=\"opus,vp9\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "video/webm; codecs=\"avc1.42E01E,opus\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "audio/webm; codecs=\"vorbis\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "audio/webm; codecs=\"mp4a.40.2\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "audio/ogg; codecs=\"opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_NO, MEDIA_TYPE_AUDIO },
		{ "audio/ogg", MEDIA_TYPE_MAYBE, MEDIA_TYPE_NO, MEDIA_TYPE_AUDIO },
		{ "audio/ogg; codecs=\"vorbis\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "audio/mp4; codecs=\"opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_NO, MEDIA_TYPE_AUDIO },
		{ "audio/mp4; codecs=\"Opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_NO, MEDIA_TYPE_AUDIO },
		{ "video/mp4; codecs=\"avc1.64001F, opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_NO, MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO },
		{ "video/x-matroska; codecs=\"avc1.64001F,opus\"", MEDIA_TYPE_PROBABLY, MEDIA_TYPE_NO, MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO },
		{ "audio/wav; codecs=\"opus\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U },
		{ "audio/x-m4a; codecs=\"opus\"", MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U }
	};
	unsigned expected;
	unsigned answer;
	unsigned kinds;
	unsigned use;
	unsigned i;
	int error;

	/* Each type, for each use. */
	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		for (use = MEDIA_TYPE_PLAY; use <= MEDIA_TYPE_MSE; use++) {
			expected = types[i].play;
			if (use == MEDIA_TYPE_MSE)
				expected = types[i].mse;
			answer = MEDIA_TYPE_PROBABLY;
			kinds = MEDIA_TYPE_AUDIO;
			error = wb_media_type_check(types[i].type, strlen(types[i].type), use, &answer, &kinds);
			CHECK_EQ(error, 0);
			CHECK_EQ(answer, expected);
			CHECK_EQ(kinds, expected == MEDIA_TYPE_NO ? 0U : types[i].kinds);
		}
	}
}

/* The bits of the kinds a VP9 type says. */
#define VP9_PICTURE		(MEDIA_TYPE_VIDEO | MEDIA_TYPE_WEBM)
#define VP9_BOTH		(MEDIA_TYPE_VIDEO | MEDIA_TYPE_AUDIO | MEDIA_TYPE_WEBM)

/* A row of the VP9 table: the answers where VP9 is taken; a refused row is NO. */
#define VP9_TAKEN(type, kinds)	{ type, MEDIA_TYPE_PROBABLY, MEDIA_TYPE_PROBABLY, kinds }
#define VP9_REFUSED(type)	{ type, MEDIA_TYPE_NO, MEDIA_TYPE_NO, 0U }

/*
 * The answers about VP9 types: every row refused while VP9 is not taken, as
 * the table says once it is, and refused again once it is taken back.
 */
static void
test_vp9_types(void)
{
	static const char full[] = "vp09.00.41.08.01.01.01.01.00";
	char type[64];
	char *exact;
	unsigned expected;
	unsigned answer;
	unsigned kinds;
	uint32_t width;
	uint32_t height;
	size_t length;
	size_t size;
	int error;
	int taken;

	/* The process starts without it. */
	taken = wb_media_type_vp9(&width, &height);
	CHECK_EQ(taken, 0);
	CHECK_EQ(width, 0);
	CHECK_EQ(height, 0);
	check_vp9_table(0);

	/* Taken: the sizes are kept, those above 16 bits at the most that fits. */
	wb_media_type_vp9_set(70000U, 100U);
	taken = wb_media_type_vp9(&width, &height);
	CHECK_EQ(taken, 1);
	CHECK_EQ(width, 65535);
	CHECK_EQ(height, 100);
	wb_media_type_vp9_set(4096U, 2304U);
	taken = wb_media_type_vp9(&width, &height);
	CHECK_EQ(taken, 1);
	CHECK_EQ(width, 4096);
	CHECK_EQ(height, 2304);
	check_vp9_table(1);

	/*
	 * A long form cut at every length up to 16: whole at 13 and 16 only,
	 * and an empty codecs is a WebM with none, a maybe.  Each type has a
	 * buffer of its own length, so that a read past it is caught.
	 */
	for (length = 0U; length <= 16U; length++) {
		snprintf(type, sizeof(type), "video/webm; codecs=\"%.*s\"", (int)length, full);
		size = strlen(type);
		exact = malloc(size);
		if (exact == NULL)
			exit(2);
		memcpy(exact, type, size);
		expected = MEDIA_TYPE_NO;
		if (length == 13U || length == 16U)
			expected = MEDIA_TYPE_PROBABLY;
		error = wb_media_type_check(exact, size, MEDIA_TYPE_MSE, &answer, &kinds);
		CHECK_EQ(error, 0);
		CHECK_EQ(answer, expected);
		if (length == 0U)
			expected = MEDIA_TYPE_MAYBE;
		error = wb_media_type_check(exact, size, MEDIA_TYPE_PLAY, &answer, &kinds);
		CHECK_EQ(error, 0);
		CHECK_EQ(answer, expected);
		free(exact);
	}

	/* The same with the type itself cut: what is left is refused or a maybe, and nothing past it is read. */
	for (size = 1U; size < strlen(type); size++) {
		exact = malloc(size);
		if (exact == NULL)
			exit(2);
		memcpy(exact, type, size);
		error = wb_media_type_check(exact, size, MEDIA_TYPE_MSE, &answer, &kinds);
		CHECK_EQ(error, 0);
		CHECK_EQ(answer, MEDIA_TYPE_NO);
		free(exact);
	}

	/* Taken back, by either side being 0. */
	wb_media_type_vp9_set(0U, 2304U);
	taken = wb_media_type_vp9(&width, &height);
	CHECK_EQ(taken, 0);
	CHECK_EQ(height, 0);
	check_vp9_table(0);
}

/* Asks every row of the VP9 table for both uses; taken says whether VP9 is. */
static void
check_vp9_table(
	int taken)
{
	static const struct type_case types[] = {
		VP9_TAKEN("video/webm; codecs=\"vp9\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=vp9", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp9.0\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp9,opus\"", VP9_BOTH),
		VP9_TAKEN("video/webm; codecs=\"opus, vp9\"", VP9_BOTH),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.10.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.11.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.20.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.21.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.30.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.31.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.40.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.50.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.51.08\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08,opus\"", VP9_BOTH),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08.00\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08.01.09\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08.01.01.01\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08.01.01.14.09\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp09.00.41.08.01.01.01.01.00\"", VP9_PICTURE),
		VP9_TAKEN("video/webm; codecs=\"vp9\"; width=1280; framerate=30", VP9_PICTURE),
		{ "video/webm", MEDIA_TYPE_MAYBE, MEDIA_TYPE_NO, VP9_PICTURE },
		VP9_REFUSED("video/webm; codecs=\"vp8\""),
		VP9_REFUSED("video/webm; codecs=\"vp8.0\""),
		VP9_REFUSED("video/webm; codecs=\"vp9.1\""),
		VP9_REFUSED("video/webm; codecs=\"VP9\""),
		VP9_REFUSED("video/webm; codecs=\"vp9,vorbis\""),
		VP9_REFUSED("video/webm; codecs=\"avc1.42E01E\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.01.41.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.02.41.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.03.41.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.10\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.12\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.12.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.52.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.60.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.02\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.01.01.16\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.01.01.18\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.01.01.01.00\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.01.01.01.01.00.00\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.0.41.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.041.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.8\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.41.08.1\""),
		VP9_REFUSED("video/webm; codecs=\"vp09.00.4a.08\""),
		VP9_REFUSED("video/webm; codecs=\"vp09-00.41.08\""),
		VP9_REFUSED("audio/webm; codecs=\"vp9\""),
		VP9_REFUSED("audio/webm; codecs=\"vp09.00.41.08\""),
		VP9_REFUSED("video/mp4; codecs=\"vp9\""),
		VP9_REFUSED("video/mp4; codecs=\"vp09.00.41.08\""),
		VP9_REFUSED("video/x-matroska; codecs=\"vp9\"")
	};
	unsigned expected;
	unsigned expected_kinds;
	unsigned answer;
	unsigned kinds;
	unsigned use;
	unsigned i;
	int error;

	/* Each type, for each use; while VP9 is not taken every row is refused. */
	for (i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
		for (use = MEDIA_TYPE_PLAY; use <= MEDIA_TYPE_MSE; use++) {
			expected = types[i].play;
			if (use == MEDIA_TYPE_MSE)
				expected = types[i].mse;
			if (!taken)
				expected = MEDIA_TYPE_NO;
			expected_kinds = types[i].kinds;
			if (expected == MEDIA_TYPE_NO)
				expected_kinds = 0U;
			answer = MEDIA_TYPE_PROBABLY;
			kinds = MEDIA_TYPE_AUDIO;
			error = wb_media_type_check(types[i].type, strlen(types[i].type), use, &answer, &kinds);
			CHECK_EQ(error, 0);
			CHECK_EQ(answer, expected);
			CHECK_EQ(kinds, expected_kinds);
		}
	}
}

/*
 * ffmpeg's WebM of 3 s of sound: libopus's delay is 312 samples at 48 kHz
 * (6.5 ms), and 144,000 samples and the delay make 151 packets of 960.
 */
static void
test_made(void)
{
	static struct drained got;
	struct rig rig;
	unsigned char *data;
	size_t size;
	char text[256];
	unsigned flags;
	int error;

	/* The file, appended whole. */
	data = load("opus.webm", &size);
	rig_make(&rig, MSE_AUDIO_QUOTA, MSE_CONTAINER_WEBM);
	error = append_at(rig.buffer, data, size, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK_EQ(flags & (MSE_APPEND_INIT | MSE_APPEND_FRAMES), MSE_APPEND_INIT | MSE_APPEND_FRAMES);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK(strncmp(text, "[0.000000, 3.0", 14) == 0);
	CHECK(strchr(text + 1, '[') == NULL);
	error = drain(&rig, &got);
	CHECK_EQ(error, EAGAIN);
	CHECK_EQ(got.count, 151);
	CHECK_EQ(got.pts[0], -DELAY_US);
	rig_free(&rig);
	free(data);
}

/* One frame of a built VP9 cluster: its time within the cluster in milliseconds, and whether it is a key frame. */
struct video_frame {
	int time;
	int key;
};

/*
 * An initialization segment of a VP9 track (number 1) of a size, with an
 * Opus track (number 2) where with_sound, and the codec name given (NULL:
 * V_VP9).
 */
static void
build_video_init(
	struct test_buffer *out,
	unsigned width,
	unsigned height,
	int with_sound,
	const char *codec)
{
	static struct test_webm webm;
	struct test_track *track;

	/* An EBML header, and a Segment of unknown size. */
	webm_start(&webm);
	webm.unknown_segment = 1;
	vp9_track(&webm, 1U, width, height, 0U);
	if (codec != NULL)
		webm.tracks[0].codec = codec;

	/* The sound after the pictures. */
	if (with_sound) {
		opus_track(&webm, DELAY_NS, 80000000U, 0U);
		track = &webm.tracks[webm.track_count - 1U];
		track->number = 2U;
		track->channels = 2U;
		track->rate = 48000.0;
	}

	webm_build(&webm, out);
	webm_free(&webm);
}

/*
 * A cluster at a time (milliseconds) of VP9 frames without lengths, of
 * unknown size where unknown.  A frame's bytes are 0x82, its number (first
 * and up) and 0.
 */
static void
build_video_cluster(
	struct test_buffer *out,
	uint64_t time,
	const struct video_frame *frames,
	unsigned count,
	unsigned first,
	int unknown)
{
	static struct test_webm webm;
	unsigned char bytes[3];
	unsigned i;

	/* One cluster, of a size or not. */
	webm_start(&webm);
	if (unknown)
		webm_cluster_unknown(&webm, time);
	else
		webm_cluster(&webm, time);

	/* Its frames, numbered. */
	for (i = 0; i < count; i++) {
		bytes[0] = 0x82U;
		bytes[1] = (unsigned char)(first + i);
		bytes[2] = 0;
		if (frames[i].key)
			webm_block(&webm, 1U, frames[i].time, LACE_NONE, bytes, sizeof(bytes));
		else
			webm_delta(&webm, 1U, frames[i].time, bytes, sizeof(bytes));
	}

	/* Only the cluster is kept. */
	put_bytes(out, webm.clusters.data, webm.clusters.length);
	webm_free(&webm);
}

/* How many video frames the feed gives before it has no more. */
static size_t
drain_pictures(
	struct rig *rig,
	uint64_t *generations,
	size_t room,
	int *error)
{
	struct media_packet packet;
	uint64_t generation;
	void *hold;
	size_t count;
	int status;

	count = 0;
	status = mse_source_feed(rig->source, &rig->feed);
	while (status == 0) {
		status = rig->feed.read(rig->feed.context, MEDIA_TRACK_VIDEO, &packet, &generation, &hold);
		if (status != 0)
			break;
		if (generations != NULL && count < room)
			generations[count] = generation;
		count++;
		rig->feed.release(rig->feed.context, hold);
	}

	/* The error that ended the reading. */
	if (error != NULL)
		*error = status;

	/* Succeeded: the frames read. */
	return count;
}

/* The end of the first buffered range after the frames at and after a time (seconds) are removed. */
static void
end_before(
	struct rig *rig,
	double from,
	const char *want,
	int line)
{
	char text[256];
	int error;

	error = mse_buffer_erase(rig->buffer, from, 1000000.0, INFINITY);
	check_equal(error, 0, "erase", line);
	ranges_text(rig->buffer, text, sizeof(text));
	check_text(text, want, "range after erase", line);
}

#define CHECK_END(rig, from, want)	end_before((rig), (from), (want), __LINE__)

/* The VP9 init: taken where the buffer was made for pictures, with sizes; refused else. */
static void
test_video_init(void)
{
	static const char *const refused[] = { "V_VP8", "V_AV1", "A_VORBIS" };
	struct test_buffer init;
	struct media_track track;
	struct rig rig;
	uint64_t actual;
	unsigned flags;
	unsigned which;
	int with_sound;
	int error;

	memset(&init, 0, sizeof(init));
	for (with_sound = 0; with_sound < 2; with_sound++) {
		build_video_init(&init, 640U, 360U, with_sound, NULL);

		/* For pictures: taken, with the size. */
		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
		error = append(&rig, &init, &flags);
		CHECK_EQ(error, 0);
		CHECK_EQ(flags, MSE_APPEND_INIT | MSE_APPEND_FIRST_INIT);
		CHECK_EQ(last_width, 640);
		CHECK_EQ(last_height, 360);
		error = mse_source_feed(rig.source, &rig.feed);
		CHECK_EQ(error, 0);
		memset(&track, 0, sizeof(track));
		error = rig.feed.track(rig.feed.context, MEDIA_TRACK_VIDEO, 0U, &actual, &track);
		CHECK_EQ(error, 0);
		CHECK_EQ(track.codec, MEDIA_CODEC_VP9);
		CHECK_EQ(track.width, 640);
		CHECK_EQ(track.height, 360);
		rig_free(&rig);

		/* For sound alone: refused. */
		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM);
		error = append(&rig, &init, &flags);
		CHECK_EQ(error, ENOTSUP);
		CHECK_EQ(flags & (MSE_APPEND_INIT | MSE_APPEND_FRAMES), 0);
		rig_free(&rig);
		buffer_free(&init);
	}

	/* Another codec of pictures or of sound is refused by the buffer made for VP9. */
	for (which = 0; which < 3U; which++) {
		if (which < 2U) {
			build_video_init(&init, 640U, 360U, 0, refused[which]);
		} else {
			static struct test_webm webm;

			webm_start(&webm);
			webm.unknown_segment = 1;
			vp9_track(&webm, 1U, 640U, 360U, 0U);
			opus_track(&webm, DELAY_NS, 80000000U, 0U);
			webm.tracks[1].number = 2U;
			webm.tracks[1].codec = refused[which];
			webm.tracks[1].channels = 2U;
			webm.tracks[1].rate = 48000.0;
			webm_build(&webm, &init);
			webm_free(&webm);
		}
		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
		error = append(&rig, &init, &flags);
		CHECK_EQ(error, ENOTSUP);
		rig_free(&rig);
		buffer_free(&init);
	}

	/* A change between the two of WebM replaces the parser: a cluster before the new init is refused. */
	build_video_init(&init, 640U, 360U, 0, NULL);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM);
	CHECK_EQ(mse_buffer_set_container(rig.buffer, MSE_CONTAINER_WEBM_VIDEO), 0);
	error = append(&rig, &init, &flags);
	CHECK_EQ(error, 0);
	rig_free(&rig);
	buffer_free(&init);
}

/* Frames without lengths get them from the next frame of their cluster, however the bytes come. */
static void
test_video_lengths(void)
{
	static const struct video_frame four[] = { { 0, 1 }, { 33, 0 }, { 67, 0 }, { 100, 0 } };
	static const size_t pieces[] = { 0U, 137U, 1U };
	static const struct {
		double from;
		const char *want;
	} ends[] = {
		{ 0.100, "[0.000000, 0.100000)" },
		{ 0.067, "[0.000000, 0.067000)" },
		{ 0.033, "[0.000000, 0.033000)" }
	};
	struct test_buffer init;
	struct test_buffer media;
	struct rig rig;
	char text[256];
	unsigned which;
	unsigned cut;
	int error;

	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	build_video_init(&init, 160U, 90U, 0, NULL);
	build_video_cluster(&media, 0U, four, 4U, 0U, 0);

	/* The placed lengths are 33, 34, 33 and, at the end of the cluster, 33 ms. */
	for (which = 0; which < 3U; which++) {
		for (cut = 0; cut < 3U; cut++) {
			rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
			error = append(&rig, &init, NULL);
			CHECK_EQ(error, 0);
			if (pieces[which] == 0U) {
				error = append(&rig, &media, NULL);
			} else {
				error = append_pieces(rig.buffer, media.data, media.length, pieces[which]);
			}
			CHECK_EQ(error, 0);
			ranges_text(rig.buffer, text, sizeof(text));
			CHECK_TEXT(text, "[0.000000, 0.133000)");
			CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 4);
			CHECK_END(&rig, ends[cut].from, ends[cut].want);
			rig_free(&rig);
		}
	}
	buffer_free(&init);
	buffer_free(&media);
}

/* A stream that says its lengths keeps them, and nothing is held back. */
static void
test_video_said_lengths(void)
{
	static const struct video_frame three[] = { { 0, 1 }, { 70, 1 }, { 140, 1 } };
	static struct test_webm webm;
	struct test_buffer init;
	struct test_buffer media;
	struct rig rig;
	unsigned char bytes[3];
	unsigned i;
	char text[256];
	unsigned flags;
	int error;

	/* A DefaultDuration of 40 ms. */
	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	webm_start(&webm);
	webm.unknown_segment = 1;
	vp9_track(&webm, 1U, 160U, 90U, 40000000U);
	webm_build(&webm, &init);
	webm_free(&webm);
	build_video_cluster(&media, 0U, three, 3U, 0U, 0);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.180000)");
	CHECK_END(&rig, 0.070, "[0.000000, 0.040000)");
	rig_free(&rig);

	/* An append cut in the second block leaves nothing held: the end of the stream adds nothing. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length - 6U, 0.0, 0.0, INFINITY, &flags);
	CHECK_EQ(error, 0);
	CHECK(flags & MSE_APPEND_IN_SEGMENT);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.110000)");
	mse_source_end(rig.source, 1);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.110000)");
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);

	/* A BlockDuration of 50 ms. */
	build_video_init(&init, 160U, 90U, 0, NULL);
	webm_start(&webm);
	webm_cluster(&webm, 0U);
	for (i = 0; i < 3U; i++) {
		bytes[0] = 0x82U;
		bytes[1] = (unsigned char)i;
		bytes[2] = 0;
		webm_group(&webm, 1U, (int)(i * 70U), bytes, sizeof(bytes), 50, 0);
	}
	put_bytes(&media, webm.clusters.data, webm.clusters.length);
	webm_free(&webm);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.190000)");
	CHECK_END(&rig, 0.070, "[0.000000, 0.050000)");
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);
}

/* Across clusters the length is the one before, not the difference; one frame alone, and a picture a second. */
static void
test_video_clusters(void)
{
	static const struct video_frame two[] = { { 0, 1 }, { 40, 0 } };
	static const struct video_frame one[] = { { 0, 1 } };
	static const struct video_frame slow[] = { { 0, 1 }, { 1000, 0 }, { 2000, 0 }, { 3000, 0 } };
	struct test_buffer init;
	struct test_buffer media;
	struct rig rig;
	char text[256];
	int unknown;
	int error;

	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	build_video_init(&init, 160U, 90U, 0, NULL);

	/* The frame at 40 of the first cluster lasts 40, not the 60 to the next cluster's. */
	for (unknown = 0; unknown < 2; unknown++) {
		build_video_cluster(&media, 0U, two, 2U, 0U, unknown);
		build_video_cluster(&media, 100U, one, 1U, 2U, 0);
		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
		error = append(&rig, &init, NULL);
		CHECK_EQ(error, 0);
		error = append(&rig, &media, NULL);
		CHECK_EQ(error, 0);
		ranges_text(rig.buffer, text, sizeof(text));
		CHECK_TEXT(text, "[0.000000, 0.140000)");
		CHECK_END(&rig, 0.100, "[0.000000, 0.080000)");
		rig_free(&rig);
		buffer_free(&media);
	}

	/* One frame alone lasts a thirtieth of a second. */
	build_video_cluster(&media, 0U, one, 1U, 0U, 0);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.033333)");
	rig_free(&rig);
	buffer_free(&media);

	/* A picture a second is no gap. */
	build_video_cluster(&media, 0U, slow, 4U, 0U, 0);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 4.000000)");
	CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 4);
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);
}

/* A cluster of unknown size keeps its last frame until the next one or the end of the stream. */
static void
test_video_unknown(void)
{
	static const struct video_frame three[] = { { 0, 1 }, { 33, 0 }, { 67, 0 } };
	static const struct video_frame later[] = { { 0, 1 }, { 33, 0 } };
	struct test_buffer init;
	struct test_buffer media;
	struct test_buffer more;
	struct rig rig;
	char text[256];
	unsigned flags;
	double highest;
	int error;

	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	memset(&more, 0, sizeof(more));
	build_video_init(&init, 160U, 90U, 0, NULL);
	build_video_cluster(&media, 0U, three, 3U, 0U, 1);
	build_video_cluster(&more, 101U, later, 2U, 3U, 0);

	/* The last frame waits; the end of the stream places it, with the duration's last end. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, &flags);
	CHECK_EQ(error, 0);
	CHECK(flags & MSE_APPEND_IN_SEGMENT);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.067000)");
	CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 2);
	mse_source_end(rig.source, 1);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.101000)");
	highest = mse_source_highest(rig.source);
	CHECK(highest > 0.1009 && highest < 0.1011);
	/* The feed reads on from where it was: only the frame just placed. */
	CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 1);

	/* The stream goes on after it. */
	mse_source_end(rig.source, 0);
	error = append(&rig, &more, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.167000)");
	CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 2);
	rig_free(&rig);

	/* Without the end of the stream the next cluster places it, as long as the one before. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &more, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.167000)");
	CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 5);
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);
	buffer_free(&more);
}

/* A reset, a change of type, a removal or broken bytes with a frame held: nothing leaks and the next key frame goes in. */
static void
test_video_reset(void)
{
	static const struct video_frame three[] = { { 0, 1 }, { 33, 0 }, { 67, 0 } };
	static const struct video_frame later[] = { { 0, 1 }, { 33, 0 } };
	static const unsigned char garbage[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	struct test_buffer init;
	struct test_buffer other;
	struct test_buffer media;
	struct test_buffer more;
	struct rig rig;
	char text[256];
	unsigned which;
	int error;

	memset(&init, 0, sizeof(init));
	memset(&other, 0, sizeof(other));
	memset(&media, 0, sizeof(media));
	memset(&more, 0, sizeof(more));
	build_video_init(&init, 160U, 90U, 0, NULL);
	build_video_init(&other, 160U, 90U, 0, "V_VP8");
	build_video_cluster(&media, 0U, three, 3U, 0U, 1);
	build_video_cluster(&more, 1000U, later, 2U, 3U, 0);

	for (which = 0; which < 3U; which++) {
		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
		error = append(&rig, &init, NULL);
		CHECK_EQ(error, 0);
		error = append(&rig, &media, NULL);
		CHECK_EQ(error, 0);
		if (which == 0U) {
			/* The parser's reset drops the held frame. */
			mse_buffer_reset(rig.buffer);
		} else if (which == 1U) {
			/* A change of type drops it, and an init comes first. */
			mse_buffer_change_type(rig.buffer);
			error = append(&rig, &init, NULL);
			CHECK_EQ(error, 0);
		} else {
			/* Broken bytes are the append error, and the reset after it drops it. */
			error = append_at(rig.buffer, garbage, sizeof(garbage), 0.0, 0.0, INFINITY, NULL);
			CHECK_EQ(error, EINVAL);
			mse_buffer_reset(rig.buffer);
		}
		error = append(&rig, &more, NULL);
		CHECK_EQ(error, 0);
		ranges_text(rig.buffer, text, sizeof(text));
		CHECK_TEXT(text, "[0.000000, 0.067000) [1.000000, 1.066000)");
		CHECK_EQ(drain_pictures(&rig, NULL, 0U, NULL), 2);
		rig_free(&rig);
	}

	/* A buffer removed, and a source destroyed, with a frame held. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	mse_buffer_remove(rig.source, rig.buffer);
	rig_free(&rig);
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	rig_free(&rig);

	/* A segment that is refused goes after the frame held, which is placed before it. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &other, NULL);
	CHECK_EQ(error, ENOTSUP);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.101000)");
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&other);
	buffer_free(&media);
	buffer_free(&more);
}

/* A change of size makes a generation each, and the size before comes back to its generation. */
static void
test_video_sizes(void)
{
	static const struct video_frame two[] = { { 0, 1 }, { 33, 0 } };
	struct test_buffer stream;
	struct test_buffer piece;
	struct media_track track;
	struct rig rig;
	uint64_t generations[8];
	uint64_t actual;
	size_t count;
	int unknown;
	int error;

	memset(&stream, 0, sizeof(stream));
	memset(&piece, 0, sizeof(piece));
	for (unknown = 0; unknown < 2; unknown++) {
		/* 640x360, 1280x720 and 640x360 again, a cluster of two frames each. */
		build_video_init(&piece, 640U, 360U, 0, NULL);
		put_bytes(&stream, piece.data, piece.length);
		buffer_free(&piece);
		build_video_cluster(&stream, 0U, two, 2U, 0U, unknown);
		build_video_init(&piece, 1280U, 720U, 0, NULL);
		put_bytes(&stream, piece.data, piece.length);
		buffer_free(&piece);
		build_video_cluster(&stream, 66U, two, 2U, 2U, unknown);
		build_video_init(&piece, 640U, 360U, 0, NULL);
		put_bytes(&stream, piece.data, piece.length);
		buffer_free(&piece);
		build_video_cluster(&stream, 132U, two, 2U, 4U, 0);

		rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
		error = append(&rig, &stream, NULL);
		CHECK_EQ(error, 0);
		memset(generations, 0, sizeof(generations));
		count = drain_pictures(&rig, generations, 8U, NULL);
		CHECK_EQ(count, 6);
		CHECK(generations[0] == generations[1] && generations[2] == generations[3] && generations[4] == generations[5]);
		CHECK(generations[0] != generations[2] && generations[4] == generations[0]);

		/* Each generation's size. */
		memset(&track, 0, sizeof(track));
		error = rig.feed.track(rig.feed.context, MEDIA_TRACK_VIDEO, generations[2], &actual, &track);
		CHECK_EQ(error, 0);
		CHECK_EQ(track.width, 1280);
		CHECK_EQ(track.height, 720);
		memset(&track, 0, sizeof(track));
		error = rig.feed.track(rig.feed.context, MEDIA_TRACK_VIDEO, generations[4], &actual, &track);
		CHECK_EQ(error, 0);
		CHECK_EQ(track.width, 640);
		rig_free(&rig);
		buffer_free(&stream);
	}
}

/* Seek to a time: the key frame at or before it; the offset and the append window as for every frame. */
static void
test_video_times(void)
{
	static const struct video_frame group[] = { { 0, 1 }, { 33, 0 }, { 67, 0 }, { 100, 1 }, { 133, 0 } };
	static const struct video_frame three[] = { { 0, 1 }, { 33, 0 }, { 67, 0 } };
	struct media_packet packet;
	struct test_buffer init;
	struct test_buffer media;
	struct test_buffer unknown;
	struct rig rig;
	uint64_t generation;
	void *hold;
	int64_t start;
	char text[256];
	int error;

	memset(&init, 0, sizeof(init));
	memset(&media, 0, sizeof(media));
	memset(&unknown, 0, sizeof(unknown));
	build_video_init(&init, 160U, 90U, 0, NULL);
	build_video_cluster(&media, 0U, group, 5U, 0U, 0);
	build_video_cluster(&unknown, 0U, three, 3U, 0U, 1);

	/* 80 ms is in the group of the key frame at 0; 150 ms in the one of the key frame at 100. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append(&rig, &media, NULL);
	CHECK_EQ(error, 0);
	error = mse_source_feed(rig.source, &rig.feed);
	CHECK_EQ(error, 0);
	start = -1;
	error = rig.feed.seek(rig.feed.context, 80000, &start);
	CHECK_EQ(error, 0);
	CHECK_EQ(start, 0);
	error = rig.feed.read(rig.feed.context, MEDIA_TRACK_VIDEO, &packet, &generation, &hold);
	CHECK_EQ(error, 0);
	CHECK_EQ(packet.pts_us, 0);
	CHECK_EQ(packet.keyframe, 1);
	rig.feed.release(rig.feed.context, hold);
	error = rig.feed.seek(rig.feed.context, 150000, &start);
	CHECK_EQ(error, 0);
	CHECK_EQ(start, 100000);
	rig_free(&rig);

	/* An offset of 10 s. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, unknown.data, unknown.length, 10.0, 0.0, INFINITY, NULL);
	CHECK_EQ(error, 0);
	mse_source_end(rig.source, 1);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[10.000000, 10.101000)");
	rig_free(&rig);

	/* A window that ends at 0.07 s: the frame at 67 ends past it. */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length, 0.0, 0.0, 0.07, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.000000, 0.067000)");
	rig_free(&rig);

	/* A window that starts at 0.05 s: the frames before it go, and the next key frame is at 0.1 (133 lasts 33). */
	rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
	error = append(&rig, &init, NULL);
	CHECK_EQ(error, 0);
	error = append_at(rig.buffer, media.data, media.length, 0.0, 0.05, INFINITY, NULL);
	CHECK_EQ(error, 0);
	ranges_text(rig.buffer, text, sizeof(text));
	CHECK_TEXT(text, "[0.100000, 0.166000)");
	rig_free(&rig);
	buffer_free(&init);
	buffer_free(&media);
	buffer_free(&unknown);
}

/* ffmpeg's VP9 and Opus: every picture ffprobe counts is placed, whole and in small pieces. */
static void
test_video_made(void)
{
	static const char *const names[] = { "vp9.webm", "vp9-dash.webm", "vp9-limit.webm" };
	struct rig rig;
	unsigned char *data;
	char path[1024];
	FILE *file;
	size_t size;
	size_t count;
	long pictures;
	unsigned which;
	unsigned cut;
	int error;
	int status;

	for (which = 0; which < sizeof(names) / sizeof(names[0]); which++) {
		/* The number of pictures ffprobe counts. */
		snprintf(path, sizeof(path), "%s/%s.count", folder, names[which]);
		file = fopen(path, "r");
		if (file == NULL)
			exit(2);
		pictures = 0;
		if (fscanf(file, "%ld", &pictures) != 1)
			exit(2);
		fclose(file);

		data = load(names[which], &size);
		for (cut = 0; cut < 2U; cut++) {
			rig_make(&rig, MSE_VIDEO_QUOTA, MSE_CONTAINER_WEBM_VIDEO);
			if (cut == 0U)
				error = append_at(rig.buffer, data, size, 0.0, 0.0, INFINITY, NULL);
			else
				error = append_pieces(rig.buffer, data, size, 0U);
			CHECK_EQ(error, 0);
			mse_source_end(rig.source, 1);
			count = drain_pictures(&rig, NULL, 0U, &status);
			CHECK_EQ(count, pictures);
			CHECK_EQ(status, ENODATA);
			rig_free(&rig);
		}
		free(data);
	}
}

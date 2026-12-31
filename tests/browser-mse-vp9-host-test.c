/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks VP9 from a SourceBuffer's store to pictures: libbrowser's page/mse.c
 * as the feed of libmedia's real engine, over a Vulkan Video runtime of the
 * test's own whose pictures are painted a plain grey.  The streams are
 * ffmpeg's libvpx-vp9 in WebM, so no Vulkan library is needed.  The cases:
 * the size changing twice and a seek; a video decoder that cannot be opened
 * although the sound can; a device that stops once, twice, and a decoder
 * that cannot be opened at a change of size; and media_codec_hardware.
 * The one argument is the folder of ffmpeg's files.
 */

#include "page/mse.h"
#include "base/thread.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/video/vkvideo-runtime.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The longest wait for an engine to reach a state (seconds). */
#define TEST_LIMIT		20.0

/* The most sizes a run keeps. */
#define SIZES_MAX		16U

#define CHECK(condition)	check((condition) != 0, __LINE__, #condition)
#define CHECK_EQ(got, want)	check_equal((long long)(got), (long long)(want), __LINE__, #got)

/* The fake runtime of one context. */
struct vkvideo_runtime {
	uint32_t ticket;
};

/* What the fake device is asked to do, and what it saw. */
static int fake_open_problem;
static unsigned fake_open_limit;	/* the opens that succeed before fake_open_problem (0: every one fails when it is set) */
static unsigned fake_opens;
static unsigned fake_closes;
static unsigned fake_submits;
static unsigned fake_failures_at[2];	/* the submits (from 1) whose finish reports the device stopped */
static int fake_limits_problem;

/* What the engine told the sink, which plays at once. */
static uint64_t sink_written;

/* The distinct picture sizes of a run, in order, and the pictures taken. */
struct run {
	int width[SIZES_MAX];
	int height[SIZES_MAX];
	unsigned sizes;
	unsigned taken;
	unsigned state;
	int error;
	int problem;
	uint64_t decoded;
	uint64_t seek_shown;
	double first_time;
};

static unsigned long checks;
static unsigned long failures;
static const char *folder;

static void check(int passed, int line, const char *what);
static void check_equal(long long got, long long want, int line, const char *what);
static double now_seconds(void);
static void pause_ms(void);
static unsigned char *load(const char *name, size_t *size);
static void fake_reset(void);
static struct mse_source *make_source(const char *const *names, const double *offsets, unsigned count, struct mse_buffer **buffer);
static void run_to(struct media_engine *engine, uint64_t shown, struct run *run);
static struct media_engine *open_engine(struct mse_source *source, unsigned flags, const struct media_sound *sound);
static void test_sizes(void);
static void test_open_refused(void);
static void test_stopped(void);
static void test_switch_refused(void);
static void test_hardware(void);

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
	folder = argv[1];
	error = browser_threads_set(browser_threads_posix());
	if (error != 0)
		return 2;

	/* The cases. */
	test_sizes();
	test_open_refused();
	test_stopped();
	test_switch_refused();
	test_hardware();

	/* The verdict. */
	if (failures != 0UL) {
		printf("browser-mse-vp9-host-test: FAIL (%lu of %lu checks)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-mse-vp9-host-test: PASS (%lu checks)\n", checks);
	return 0;
}

/* Counts one check and names it when it fails. */
static void
check(
	int passed,
	int line,
	const char *what)
{
	checks++;
	if (!passed) {
		failures++;
		printf("FAIL line %d: %s\n", line, what);
	}
}

/* Counts one check of two numbers. */
static void
check_equal(
	long long got,
	long long want,
	int line,
	const char *what)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL line %d: %s = %lld, want %lld\n", line, what, got, want);
	}
}

/* The monotonic clock in seconds. */
static double
now_seconds(void)
{
	struct timespec time;

	(void)clock_gettime(CLOCK_MONOTONIC, &time);

	/* The clock. */
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

/* Waits two milliseconds. */
static void
pause_ms(void)
{
	struct timespec time;

	time.tv_sec = 0;
	time.tv_nsec = 2000000L;
	(void)nanosleep(&time, NULL);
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

	snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "rb");
	if (file == NULL)
		exit(2);
	fseek(file, 0, SEEK_END);
	length = ftell(file);
	fseek(file, 0, SEEK_SET);
	data = malloc((size_t)length + 1U);
	if (data == NULL)
		exit(2);
	got = fread(data, 1, (size_t)length, file);
	if (got != (size_t)length)
		exit(2);
	fclose(file);
	*size = (size_t)length;

	/* Succeeded: the bytes, the caller's to free. */
	return data;
}

/* Puts the fake device back to one that decodes everything. */
static void
fake_reset(void)
{
	fake_open_problem = 0;
	fake_open_limit = 0U;
	fake_opens = 0U;
	fake_closes = 0U;
	fake_submits = 0U;
	fake_failures_at[0] = 0U;
	fake_failures_at[1] = 0U;
	sink_written = 0U;
}

/* A sink that hears all it is written at once. */
static size_t
sink_write(
	void *context,
	const int16_t *frames,
	size_t count)
{
	(void)context;
	(void)frames;
	sink_written += count;

	/* All taken. */
	return count;
}

/* The frames heard: those written. */
static uint64_t
sink_heard(
	void *context)
{
	(void)context;

	/* All of them. */
	return sink_written;
}

/* Drops the sound not heard. */
static void
sink_flush(
	void *context)
{
	(void)context;
	sink_written = 0U;
}

/* The sink plays or holds; it has nothing to do. */
static void
sink_start(
	void *context)
{
	(void)context;
}

/* The sink holds. */
static void
sink_stop(
	void *context)
{
	(void)context;
}

/* A SourceBuffer for pictures with the files appended, each at its offset, and the end of the stream told. */
static struct mse_source *
make_source(
	const char *const *names,
	const double *offsets,
	unsigned count,
	struct mse_buffer **buffer)
{
	struct mse_source *source;
	struct mse_append record;
	unsigned char *data;
	size_t size;
	unsigned index;
	int error;

	error = mse_source_create(&source);
	if (error != 0)
		exit(2);
	error = mse_buffer_add(source, MSE_VIDEO_QUOTA, buffer);
	if (error != 0)
		exit(2);
	error = mse_buffer_set_container(*buffer, MSE_CONTAINER_WEBM_VIDEO);
	if (error != 0)
		exit(2);
	for (index = 0U; index < count; index++) {
		data = load(names[index], &size);
		memset(&record, 0, sizeof(record));
		record.timestamp_offset = offsets[index];
		record.window_start = 0.0;
		record.window_end = INFINITY;
		error = mse_buffer_append(*buffer, data, size, &record);
		CHECK_EQ(error, 0);
		free(data);
	}
	mse_source_end(source, 1);

	/* Succeeded: the store holds the stream. */
	return source;
}

/* An engine on the store's feed, its thread started. */
static struct media_engine *
open_engine(
	struct mse_source *source,
	unsigned flags,
	const struct media_sound *sound)
{
	struct media_engine *engine;
	struct media_feed feed;
	int error;

	error = mse_source_feed(source, &feed);
	CHECK_EQ(error, 0);
	engine = NULL;
	error = media_engine_open_feed(&feed, sound, flags, NULL, NULL, NULL, &engine);
	CHECK_EQ(error, 0);
	if (engine != NULL)
		mse_source_set_engine(source, engine);

	/* The engine, or NULL where it could not be started. */
	return engine;
}

/*
 * Plays an engine until it ends or fails, keeping the pictures' sizes.  An
 * end counts only once shown seeks have had their picture.
 */
static void
run_to(
	struct media_engine *engine,
	uint64_t shown,
	struct run *run)
{
	struct media_status status;
	struct media_frame *frame;
	double limit;
	double next;
	int width;
	int height;
	int taken;

	memset(run, 0, sizeof(*run));
	run->first_time = -1.0;
	limit = now_seconds() + TEST_LIMIT;
	media_engine_play(engine);
	for (;;) {
		media_engine_status(engine, &status);
		if (status.state == MEDIA_FAILED)
			break;

		/* A picture that is due. */
		frame = NULL;
		taken = media_engine_take(engine, &frame, &next);
		if (taken == 1) {
			media_frame_size(frame, &width, &height);
			media_engine_status(engine, &status);
			if (run->first_time < 0.0)
				run->first_time = status.picture_time;
			run->taken++;
			if (run->sizes == 0U ||
			    run->width[run->sizes - 1U] != width ||
			    run->height[run->sizes - 1U] != height) {
				if (run->sizes < SIZES_MAX) {
					run->width[run->sizes] = width;
					run->height[run->sizes] = height;
					run->sizes++;
				}
			}
			media_frame_free(&frame);
		}

		/* The end, once nothing more is due. */
		media_engine_status(engine, &status);
		if (status.state == MEDIA_ENDED && status.seek_shown >= shown && taken != 1)
			break;

		/* A play asked before the open finished did nothing: asked again while paused. */
		if (status.state == MEDIA_PAUSED)
			media_engine_play(engine);
		if (now_seconds() > limit)
			break;
		pause_ms();
	}
	media_engine_status(engine, &status);
	run->state = status.state;
	run->error = status.error;
	run->problem = status.problem;
	run->decoded = status.decoded;
	run->seek_shown = status.seek_shown;
}

/* 640x360, 1280x720 and 640x360 again, played to the end, then sought into the middle one. */
static void
test_sizes(void)
{
	static const char *const names[] = { "small.webm", "large.webm", "small.webm" };
	static const double offsets[] = { 0.0, 0.334, 0.667 };
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct media_engine *engine;
	struct run run;

	fake_reset();
	source = make_source(names, offsets, 3U, &buffer);
	engine = open_engine(source, 0U, NULL);
	if (engine == NULL)
		return;

	run_to(engine, 0U, &run);
	CHECK_EQ(run.state, MEDIA_ENDED);
	CHECK_EQ(run.decoded, 30);
	CHECK_EQ(run.sizes, 3);
	CHECK(run.width[0] == 640 && run.height[0] == 360);
	CHECK(run.width[1] == 1280 && run.height[1] == 720);
	CHECK(run.width[2] == 640 && run.height[2] == 360);

	/* 0.5 s is in the middle file: its key frame is decoded, the picture first shown is the one at 0.5. */
	media_engine_seek(engine, 0.5);
	run_to(engine, 1U, &run);
	CHECK_EQ(run.state, MEDIA_ENDED);
	CHECK_EQ(run.seek_shown, 1);
	CHECK(run.first_time >= 0.46 && run.first_time <= 0.53);
	CHECK(run.width[0] == 1280 && run.height[0] == 720);
	CHECK_EQ(run.sizes, 2);
	CHECK(run.width[1] == 640 && run.height[1] == 360);

	media_engine_close(engine);
	mse_source_set_engine(source, NULL);
	mse_source_destroy(source);
	CHECK_EQ(fake_closes, fake_opens);
}

/* The video's decoder is busy or there is no device while the sound opens: the engine fails with that reason. */
static void
test_open_refused(void)
{
	static const char *const names[] = { "av.webm" };
	static const double offsets[] = { 0.0 };
	static const int problems[] = { MEDIA_PROBLEM_BUSY, MEDIA_PROBLEM_DEVICE };
	const struct media_sound sound = { NULL, 48000U, sink_write, sink_heard, sink_flush, sink_start, sink_stop };
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct media_engine *engine;
	struct run run;
	unsigned which;

	for (which = 0U; which < 2U; which++) {
		fake_reset();
		fake_open_problem = problems[which];
		source = make_source(names, offsets, 1U, &buffer);
		engine = open_engine(source, MEDIA_SOUND, &sound);
		if (engine == NULL)
			continue;
		run_to(engine, 0U, &run);
		CHECK_EQ(run.state, MEDIA_FAILED);
		CHECK_EQ(run.error, ENOTSUP);
		CHECK_EQ(run.problem, problems[which]);
		media_engine_close(engine);
		mse_source_set_engine(source, NULL);
		mse_source_destroy(source);
		CHECK_EQ(fake_opens, 0);
	}
}

/* A device that stops once is made again and decoding goes on at the next key frame; the second time ends it. */
static void
test_stopped(void)
{
	static const char *const names[] = { "keys.webm", "large.webm" };
	static const double offsets[] = { 0.0, 0.334 };
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct media_engine *engine;
	struct run run;

	/*
	 * Once, at the third decode: that picture and the two before the next
	 * key frame (the sixth) are lost, so 2 + 5 + 10 pictures come.
	 */
	fake_reset();
	fake_failures_at[0] = 3U;
	source = make_source(names, offsets, 2U, &buffer);
	engine = open_engine(source, 0U, NULL);
	if (engine == NULL)
		return;
	run_to(engine, 0U, &run);
	CHECK_EQ(run.state, MEDIA_ENDED);
	CHECK_EQ(run.error, 0);
	CHECK_EQ(run.width[run.sizes - 1U], 1280);
	CHECK_EQ(run.taken, 17);

	/* The opening's probe, the small frames' context, its replacement after the stop, and the large frames' one. */
	CHECK_EQ(fake_opens, 4);
	media_engine_close(engine);
	mse_source_set_engine(source, NULL);
	mse_source_destroy(source);
	CHECK_EQ(fake_closes, fake_opens);

	/* Twice in one decoder: the third decode, and the next key frame's, the fourth. */
	fake_reset();
	fake_failures_at[0] = 3U;
	fake_failures_at[1] = 4U;
	source = make_source(names, offsets, 1U, &buffer);
	engine = open_engine(source, 0U, NULL);
	if (engine == NULL)
		return;
	run_to(engine, 0U, &run);
	CHECK_EQ(run.state, MEDIA_FAILED);
	CHECK_EQ(run.error, EIO);
	CHECK_EQ(run.problem, 0);
	media_engine_close(engine);
	mse_source_set_engine(source, NULL);
	mse_source_destroy(source);
	CHECK_EQ(fake_closes, fake_opens);
}

/* The context of the new size cannot be opened: the engine fails. */
static void
test_switch_refused(void)
{
	static const char *const names[] = { "small.webm", "large.webm" };
	static const double offsets[] = { 0.0, 0.334 };
	struct mse_source *source;
	struct mse_buffer *buffer;
	struct media_engine *engine;
	struct run run;

	fake_reset();
	fake_open_problem = MEDIA_PROBLEM_BUSY;
	/* The opening's probe and the small frames' context succeed. */
	fake_open_limit = 2U;
	source = make_source(names, offsets, 2U, &buffer);
	engine = open_engine(source, 0U, NULL);
	if (engine == NULL)
		return;
	run_to(engine, 0U, &run);
	CHECK_EQ(run.state, MEDIA_FAILED);
	CHECK_EQ(run.width[0], 640);
	CHECK_EQ(run.error, ENOTSUP);
	CHECK_EQ(run.problem, MEDIA_PROBLEM_BUSY);
	media_engine_close(engine);
	mse_source_set_engine(source, NULL);
	mse_source_destroy(source);
	CHECK_EQ(fake_closes, fake_opens);
}

/* What media_codec_hardware answers. */
static void
test_hardware(void)
{
	uint32_t width;
	uint32_t height;
	int error;

	fake_reset();
	fake_limits_problem = 0;
	width = 1U;
	height = 1U;
	error = media_codec_hardware(MEDIA_CODEC_VP9, &width, &height);
	CHECK_EQ(error, 0);
	CHECK_EQ(width, 4096);
	CHECK_EQ(height, 2304);

	/* A device without VP9: the problem, and no size. */
	fake_limits_problem = MEDIA_PROBLEM_DEVICE;
	error = media_codec_hardware(MEDIA_CODEC_VP9, &width, &height);
	CHECK_EQ(error, MEDIA_PROBLEM_DEVICE);
	CHECK_EQ(width, 0);
	CHECK_EQ(height, 0);

	/* Somewhere to put the answer, and only VP9 asked. */
	CHECK_EQ(media_codec_hardware(MEDIA_CODEC_VP9, NULL, &height), EINVAL);
	CHECK_EQ(media_codec_hardware(MEDIA_CODEC_VP9, &width, NULL), EINVAL);
	fake_limits_problem = 0;
	width = 1U;
	height = 1U;
	CHECK_EQ(media_codec_hardware(MEDIA_CODEC_H264, &width, &height), ENOTSUP);
	CHECK_EQ(width, 0);
	CHECK_EQ(height, 0);
}

/*
 * The entry points of the Vulkan Video runtime, as the test has them: only
 * VP9 contexts are made, which paint their pictures.
 */
int
media_vkvideo_vp9_limits(
	uint32_t *width,
	uint32_t *height)
{
	*width = 0U;
	*height = 0U;
	if (fake_limits_problem != 0)
		return fake_limits_problem;
	*width = 4096U;
	*height = 2304U;

	/* Succeeded: the fake device's limits. */
	return 0;
}

int
media_vkvideo_runtime_open(
	const StdVideoH264SequenceParameterSet *sps,
	unsigned reorder,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	(void)sps;
	(void)reorder;
	(void)hold;
	*runtime = NULL;

	/* No H.264 device. */
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_runtime_open_h265(
	const struct vkvideo_shape *shape,
	unsigned reorder,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	(void)shape;
	(void)reorder;
	(void)hold;
	*runtime = NULL;

	/* No H.265 device. */
	return MEDIA_PROBLEM_DEVICE;
}

int
media_vkvideo_runtime_open_vp9(
	const struct vkvideo_shape *shape,
	unsigned hold,
	struct vkvideo_runtime **runtime)
{
	struct vkvideo_runtime *video;

	(void)shape;
	(void)hold;
	*runtime = NULL;
	if (fake_open_problem != 0 && fake_opens >= fake_open_limit)
		return fake_open_problem;
	video = calloc(1U, sizeof(*video));
	if (video == NULL)
		return ENOMEM;
	fake_opens++;
	*runtime = video;

	/* Succeeded: a context. */
	return 0;
}

int
media_vkvideo_runtime_parameters(
	struct vkvideo_runtime *video,
	const struct h264_stream *stream)
{
	(void)video;
	(void)stream;

	/* No H.264. */
	return EINVAL;
}

int
media_vkvideo_runtime_parameters_h265(
	struct vkvideo_runtime *video,
	const VkVideoDecodeH265SessionParametersAddInfoKHR *add)
{
	(void)video;
	(void)add;

	/* No H.265. */
	return EINVAL;
}

int
media_vkvideo_runtime_reserve(
	struct vkvideo_runtime *video)
{
	(void)video;

	/* Room for one. */
	return 0;
}

int
media_vkvideo_runtime_submit(
	struct vkvideo_runtime *video,
	const struct h264_stream *stream,
	const struct h264_picture *picture,
	const struct h264_dpb_plan *plan,
	int64_t time_us,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)video;
	(void)stream;
	(void)picture;
	(void)plan;
	(void)time_us;
	(void)output;
	(void)ticket;

	/* No H.264. */
	return EINVAL;
}

int
media_vkvideo_runtime_submit_h265(
	struct vkvideo_runtime *video,
	const struct vkvideo_job *job,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)video;
	(void)job;
	(void)output;
	(void)ticket;

	/* No H.265. */
	return EINVAL;
}

int
media_vkvideo_runtime_submit_vp9(
	struct vkvideo_runtime *video,
	const struct vkvideo_job *job,
	struct media_picture *output,
	uint32_t *ticket)
{
	(void)job;
	fake_submits++;

	/* A plain grey picture. */
	memset(output->luma, 0x80, (size_t)output->pitch * output->height);
	memset(output->chroma, 0x80, (size_t)output->pitch * ((output->height + 1U) / 2U));
	video->ticket++;
	*ticket = video->ticket;

	/* Succeeded: submitted. */
	return 0;
}

int
media_vkvideo_runtime_finish(
	struct vkvideo_runtime *video,
	uint32_t ticket)
{
	(void)video;
	(void)ticket;

	/* The device stops at the decodes chosen. */
	if (fake_submits == fake_failures_at[0] || fake_submits == fake_failures_at[1])
		return EIO;

	/* Succeeded: decoded. */
	return 0;
}

void
media_vkvideo_runtime_discard(
	struct vkvideo_runtime *video)
{
	(void)video;
}

uint32_t
media_vkvideo_runtime_busy(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* No picture is held on a GPU. */
	return 0U;
}

uint32_t
media_vkvideo_runtime_slots(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* The references and the written picture. */
	return 9U;
}

uint32_t
media_vkvideo_runtime_flights(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* One at a time. */
	return 1U;
}

int
media_vkvideo_runtime_skips_failed(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* Never. */
	return 0;
}

int
media_vkvideo_runtime_gpu(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* Pictures are in the CPU's memory. */
	return 0;
}

unsigned
media_vkvideo_runtime_hold(
	const struct vkvideo_runtime *video)
{
	(void)video;

	/* None held. */
	return 0U;
}

void
media_vkvideo_runtime_close(
	struct vkvideo_runtime *video)
{
	if (video == NULL)
		return;
	fake_closes++;
	free(video);
}

void
media_vkvideo_runtime_reset(
	struct vkvideo_runtime *video)
{
	(void)video;
}

void
media_vkvideo_runtime_unseen(
	struct vkvideo_runtime *video,
	int64_t before_us)
{
	(void)video;
	(void)before_us;
}

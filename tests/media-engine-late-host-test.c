/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for late software video decoding in libmedia's engine and
 * Video Player's deblocking filter follower.  Links engine.c and
 * media-os-posix.c against a fake H.264 decoder with configurable reorder
 * depth and per-frame decode delay, fed from an in-memory avcC H.264 feed.
 *
 * Usage:
 *   media-engine-late-host-test CASE [TRACE_FILE]
 *
 * CASE is one of A, B, C, D, E, E2, vp, or all.  TRACE_FILE is the path
 * that stderr was redirected to so MEDIA AV trace lines can be inspected
 * after the engine closes.
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Maximum number of packets generated for one synthetic H.264 stream. */
#define TEST_MAX_PACKETS	600U

/* Maximum reorder buffer depth supported by the fake H.264 decoder. */
#define TEST_MAX_REORDER	32U

/* Length of one synthetic avcC H.264 NAL packet (4-byte length plus 2-byte NAL). */
#define TEST_PACKET_BYTES	6U

/* Pre-roll pictures awaited while paused before playback starts. */
#define TEST_PREROLL_PICTURES	4U

/* Maximum acceptable picture gap in case B after dynamic skip_ahead (ms). */
#define TEST_B_MAX_GAP_MS	180.0

/* Minimum pictures expected in case D (fast 60 fps decoder over 6 s). */
#define TEST_D_MIN_SHOWN	300U

/* Minimum pictures expected in case C (at least 95% of the 94-95 baseline). */
#define TEST_C_MIN_SHOWN	90U

/* Video Player state constant needed by the extracted deblock follower. */
#define VP_PLAYING		1U

/*
 * Minimal Video Player structures for testing the extracted
 * media_deblock_follow and media_deblock_choose functions.
 */
struct vp_media {
	int lock;
	unsigned state;
	int seek_wanted;
	double clock_now;
};

struct app_decoder {
	unsigned calls;
	unsigned mask;
	unsigned max_mode;
	unsigned last_mode;
};

struct media_reader {
	struct vp_media *media;
	struct app_decoder *video;
	unsigned deblock;
	double late_since;
	double calm_since;
	double calm_needed;
	double stepped_back;
	int deblock_fixed;
};

/*
 * One synthetic H.264 packet in the test feed.
 */
struct test_packet {
	int64_t pts_us;
	int64_t dts_us;
	int keyframe;
	unsigned char bytes[TEST_PACKET_BYTES];
};

/*
 * Configuration and recorded observations for one fake decoder run.
 */
struct test_case_config {
	unsigned reorder;
	unsigned decode_ms;
	int64_t frame_us;
	int64_t pts_bias_us;
	unsigned packets_sent;
	unsigned deblock_calls;
	unsigned deblock_mask;
	unsigned max_deblock;
	unsigned last_deblock;
};

/*
 * Active fake decoder instance owned by libmedia's engine.
 */
struct media_decoder {
	struct test_case_config *config;
	int64_t pts_buf[TEST_MAX_REORDER];
	unsigned buf_count;
	int draining;
};

/*
 * Feed context holding a generated packet stream and wake synchronization.
 */
struct test_feed {
	pthread_mutex_t lock;
	pthread_cond_t wake;
	int woken;
	struct test_packet packets[TEST_MAX_PACKETS];
	unsigned count;
	unsigned next_index;
	unsigned read_count;
	unsigned active_holds;
	unsigned width;
	unsigned height;
};

/*
 * Parsed summary of MEDIA AV trace lines collected from one engine run.
 */
struct av_summary {
	unsigned lines;
	int has_skipped;
	int has_shown;
	int has_deblock;
	int has_ahead;
	uint64_t last_skipped;
	uint64_t last_shown;
	unsigned max_deblock;
	unsigned last_deblock;
	unsigned ahead_min;
	unsigned ahead_max;
	unsigned ahead_last;
	unsigned ahead_bad;
};

/*
 * Results collected during one engine playback test case.
 */
struct run_result {
	unsigned shown;
	double max_gap_ms;
	unsigned packets_read;
	unsigned packets_sent;
	unsigned skipped_calc;
	unsigned deblock_calls;
	unsigned deblock_mask;
	unsigned max_deblock;
	unsigned active_holds;
	struct media_status status;
	struct av_summary av;
};

/*
 * Minimal valid avcC record: version 1 with 4-byte NAL length prefix.
 * Kept static because struct media_feed.track requires private_data to
 * stay valid until the engine closes.
 */
static const unsigned char test_avcc_record[7] = {
	0x01U, 0x64U, 0x00U, 0x28U, 0xffU, 0xe0U, 0x00U
};

/*
 * Pointer to the configuration of the single engine case running in this
 * process; set before media_engine_open_feed and read by the fake decoder.
 */
static struct test_case_config *active_decoder_config;

static void kl_mutex_lock(int *lock);
static void kl_mutex_unlock(int *lock);
static double vp_media_clock(struct vp_media *media);
static int app_decoder_deblock(struct app_decoder *decoder, unsigned mode);
static void vp_log(const char *format, ...);
static void media_deblock_follow(struct media_reader *reader, double time);
static void media_deblock_choose(struct media_reader *reader, unsigned deblock, double clock);

#include "vp-deblock.inc"

static double now_ms(void);
static void sleep_ms(unsigned milliseconds);
static void fill_packet(struct test_packet *packet, int64_t pts_us, int keyframe, int reference);
static void feed_init(struct test_feed *feed, unsigned width, unsigned height);
static void feed_destroy(struct test_feed *feed);
static void feed_wake_cb(void *context);
static int feed_track(void *context, unsigned kind, uint64_t generation, uint64_t *actual, struct media_track *track);
static int feed_read(void *context, unsigned kind, struct media_packet *packet, uint64_t *generation, void **hold);
static void feed_release(void *context, void *hold);
static int feed_seek(void *context, int64_t time_us, int64_t *start_us);
static int parse_u64_field(const char *line, const char *key, uint64_t *value);
static int parse_ll_field(const char *line, const char *key, long long *value);
static void parse_av_trace(const char *path, struct av_summary *summary);
static int run_engine_case(struct test_feed *feed, struct test_case_config *config, unsigned play_ms, const char *trace_path, struct run_result *result);
static int run_case_a(const char *trace_path);
static int run_case_b(const char *trace_path);
static int run_case_c(const char *trace_path);
static int run_case_d(const char *trace_path);
static int run_case_e(const char *trace_path);
static int run_case_e2(const char *trace_path);
static int run_case_vp(void);

/*
 * Dispatches one named test case or all cases sequentially.
 */
int
main(
	int argc,
	char **argv)
{
	const char *which;
	const char *trace_path;
	int failed;

	/* Select the case name and optional stderr trace capture path. */
	which = "all";
	trace_path = NULL;
	if (argc >= 2)
		which = argv[1];
	if (argc >= 3)
		trace_path = argv[2];

	/* Ensure MEDIA_AV_TRACE is active for engine diagnostic lines. */
	(void)setenv("MEDIA_AV_TRACE", "1", 1);

	/* Run the requested test case. */
	failed = 0;
	if (strcmp(which, "A") == 0) {
		failed = run_case_a(trace_path);
	} else if (strcmp(which, "B") == 0) {
		failed = run_case_b(trace_path);
	} else if (strcmp(which, "C") == 0) {
		failed = run_case_c(trace_path);
	} else if (strcmp(which, "D") == 0) {
		failed = run_case_d(trace_path);
	} else if (strcmp(which, "E") == 0) {
		failed = run_case_e(trace_path);
	} else if (strcmp(which, "E2") == 0) {
		failed = run_case_e2(trace_path);
	} else if (strcmp(which, "vp") == 0) {
		failed = run_case_vp();
	} else if (strcmp(which, "all") == 0) {
		failed |= run_case_a(trace_path);
		failed |= run_case_b(trace_path);
		failed |= run_case_c(trace_path);
		failed |= run_case_d(trace_path);
		failed |= run_case_e(trace_path);
		failed |= run_case_e2(trace_path);
		failed |= run_case_vp();
	} else {
		printf("unknown case: %s\n", which);
		return 2;
	}

	/* Report failure if any executed case failed. */
	if (failed != 0)
		return 1;

	/* Succeeded: all requested cases passed. */
	return 0;
}

/*
 * Opens the fake video decoder bound to active_decoder_config.
 */
int
media_decoder_open_options(
	const struct media_track *track,
	const struct media_decoder_options *options,
	struct media_decoder **decoder)
{
	struct media_decoder *made;

	(void)options;

	/* Reject non-video tracks or missing test configuration. */
	if (track == NULL || track->kind != MEDIA_TRACK_VIDEO || active_decoder_config == NULL)
		return MEDIA_PROBLEM_FORMAT;

	/* Allocate and bind the fake decoder state. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->config = active_decoder_config;
	*decoder = made;

	/* Succeeded: the fake decoder is ready. */
	return 0;
}

/*
 * Reports that the fake decoder always produces CPU pictures.
 */
void
media_decoder_gpu_status(
	const struct media_decoder *decoder,
	unsigned *hold,
	int *gpu)
{
	(void)decoder;

	/* CPU pictures hold no GPU slots. */
	if (hold != NULL)
		*hold = 0U;
	if (gpu != NULL)
		*gpu = 0;
}

/*
 * Reports the name of the fake decoder.
 */
const char *
media_decoder_name(
	const struct media_decoder *decoder)
{
	/* Return none when no decoder is open. */
	if (decoder == NULL)
		return "none";

	/* Succeeded: fixed test decoder name. */
	return "fake-h264";
}

/*
 * Reports that the CPU fake decoder always has room for another packet.
 */
int
media_decoder_room(
	struct media_decoder *decoder)
{
	(void)decoder;

	/* CPU decoders never block on GPU image slots. */
	return 1;
}

/*
 * Accepts one packet, sleeps decode_ms to simulate CPU decoding, and inserts
 * its timestamp into the reorder buffer.
 */
int
media_decoder_send(
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	int64_t out_pts;

	/* Reject a NULL decoder handle. */
	if (decoder == NULL)
		return EINVAL;

	/* A NULL packet starts draining the reorder buffer. */
	if (packet == NULL) {
		decoder->draining = 1;
		return 0;
	}

	/* Guard against overflowing the reorder buffer. */
	if (decoder->buf_count >= TEST_MAX_REORDER)
		return EAGAIN;

	/* Simulate the configured per-frame CPU decode time. */
	if (decoder->config->decode_ms > 0U)
		sleep_ms(decoder->config->decode_ms);

	/* Record the packet and store its presentation time in the reorder buffer. */
	decoder->config->packets_sent++;
	out_pts = packet->pts_us + decoder->config->pts_bias_us;
	decoder->pts_buf[decoder->buf_count] = out_pts;
	decoder->buf_count++;

	/* Succeeded: the packet entered the reorder buffer. */
	return 0;
}

/*
 * Emits the lowest presentation timestamp once the reorder buffer exceeds the
 * configured reorder depth, or while draining.
 */
int
media_decoder_receive(
	struct media_decoder *decoder,
	int64_t *time_us)
{
	unsigned index;
	unsigned best;

	/* Nothing to emit when the buffer is empty. */
	if (decoder == NULL || decoder->buf_count == 0U)
		return 0;

	/* Hold pictures until more than reorder pictures are buffered unless draining. */
	if (!decoder->draining && decoder->buf_count <= decoder->config->reorder)
		return 0;

	/* Find the smallest presentation timestamp currently buffered. */
	best = 0U;
	for (index = 1U; index < decoder->buf_count; index++) {
		if (decoder->pts_buf[index] < decoder->pts_buf[best])
			best = index;
	}

	/* Remove the chosen timestamp and hand it to the engine. */
	*time_us = decoder->pts_buf[best];
	decoder->buf_count--;
	if (best < decoder->buf_count)
		decoder->pts_buf[best] = decoder->pts_buf[decoder->buf_count];

	/* Succeeded: one picture is ready. */
	return 1;
}

/*
 * Allocates a dummy frame for the picture just reported by media_decoder_receive.
 */
struct media_frame *
media_decoder_picture(
	struct media_decoder *decoder)
{
	struct media_frame *frame;

	(void)decoder;

	/* Allocate a small placeholder frame object. */
	frame = calloc(1, sizeof(*frame));
	if (frame == NULL)
		return NULL;

	/* Succeeded: caller owns the frame reference. */
	return frame;
}

/*
 * Returns zero sound samples because the fake decoder handles video only.
 */
size_t
media_decoder_sound(
	struct media_decoder *decoder,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	(void)decoder;
	(void)samples;
	(void)capacity;
	(void)rate;

	/* No sound samples. */
	return 0U;
}

/*
 * Reports that audio priming trim is unsupported by the fake video decoder.
 */
int
media_decoder_trim(
	struct media_decoder *decoder,
	int64_t before_us)
{
	(void)decoder;
	(void)before_us;

	/* Video decoder does not trim sound. */
	return ENOTSUP;
}

/*
 * Reports the configured duration of one picture in microseconds.
 */
int64_t
media_decoder_frame_us(
	const struct media_decoder *decoder)
{
	/* Return zero if no decoder is open. */
	if (decoder == NULL)
		return 0;

	/* Succeeded: frame period of the stream. */
	return decoder->config->frame_us;
}

/*
 * Empties the reorder buffer on seek.
 */
void
media_decoder_flush(
	struct media_decoder *decoder)
{
	/* Drop buffered timestamps and clear drain mode. */
	if (decoder == NULL)
		return;
	decoder->buf_count = 0U;
	decoder->draining = 0;
}

/*
 * Records every deblocking mode chosen by the engine.
 */
int
media_decoder_deblock(
	struct media_decoder *decoder,
	unsigned mode)
{
	/* Reject missing decoder or out-of-range mode. */
	if (decoder == NULL || mode > MEDIA_DEBLOCK_OFF)
		return EINVAL;

	/* Record the mode for the case verdict. */
	decoder->config->deblock_calls++;
	if (mode < 31U)
		decoder->config->deblock_mask |= (1U << mode);
	if (mode > decoder->config->max_deblock)
		decoder->config->max_deblock = mode;
	decoder->config->last_deblock = mode;

	/* Succeeded: mode accepted. */
	return 0;
}

/*
 * Reports that unseen-picture readback skipping is absent, matching the CPU decoder.
 */
int
media_decoder_unseen(
	struct media_decoder *decoder,
	int64_t before_us,
	unsigned *passed)
{
	(void)decoder;
	(void)before_us;

	/* Software CPU decoders return ENOTSUP so engine->unseen_told stays 0. */
	if (passed != NULL)
		*passed = 0U;
	return ENOTSUP;
}

/*
 * Frees the fake decoder.
 */
void
media_decoder_close(
	struct media_decoder *decoder)
{
	/* Release the decoder structure. */
	free(decoder);
}

/*
 * Frees a dummy frame and clears the caller's pointer.
 */
void
media_frame_free(
	struct media_frame **frame)
{
	/* Ignore NULL pointer or already empty slot. */
	if (frame == NULL || *frame == NULL)
		return;

	/* Free the placeholder object. */
	free(*frame);
	*frame = NULL;
}

/*
 * Reports fixed dimensions for a dummy frame.
 */
void
media_frame_size(
	const struct media_frame *frame,
	int *width,
	int *height)
{
	(void)frame;

	/* Fixed 640x360 frame size. */
	if (width != NULL)
		*width = 640;
	if (height != NULL)
		*height = 360;
}

/*
 * Reports that dummy frames live in CPU memory rather than GPU memory.
 */
int
media_frame_gpu(
	const struct media_frame *frame,
	struct media_gpu_picture *gpu)
{
	(void)frame;
	(void)gpu;

	/* Not a GPU picture. */
	return ENOTSUP;
}

/*
 * Stub scaler for CPU frames (unused when media_engine_take is used).
 */
int
media_frame_scale(
	const struct media_frame *frame,
	struct media_scaler **scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	(void)frame;
	(void)scaler;
	(void)pixels;
	(void)stride;
	(void)width;
	(void)height;

	/* Succeeded without writing pixels. */
	return 0;
}

/*
 * Stub scaler destructor.
 */
void
media_scaler_free(
	struct media_scaler *scaler)
{
	(void)scaler;
}

/*
 * File-mode mediafile stubs (unused in feed mode, linked to satisfy engine.c).
 */
int
media_file_open(
	const char *path,
	struct media_file **file)
{
	(void)path;
	(void)file;
	return ENOTSUP;
}

/*
 * Source-based mediafile open stub.
 */
int
media_file_open_source(
	const struct media_source *source,
	struct media_file **file)
{
	(void)source;
	(void)file;
	return ENOTSUP;
}

/*
 * File close stub.
 */
void
media_file_close(
	struct media_file *file)
{
	(void)file;
}

/*
 * File track count stub.
 */
unsigned
media_file_track_count(
	const struct media_file *file)
{
	(void)file;
	return 0U;
}

/*
 * File track getter stub.
 */
const struct media_track *
media_file_track(
	const struct media_file *file,
	unsigned index)
{
	(void)file;
	(void)index;
	return NULL;
}

/*
 * File duration stub.
 */
int64_t
media_file_duration_us(
	const struct media_file *file)
{
	(void)file;
	return 0;
}

/*
 * File format name stub.
 */
const char *
media_file_format_name(
	const struct media_file *file)
{
	(void)file;
	return "none";
}

/*
 * File read stub.
 */
int
media_file_read(
	struct media_file *file,
	struct media_packet *packet)
{
	(void)file;
	(void)packet;
	return ENODATA;
}

/*
 * File seek stub.
 */
int
media_file_seek(
	struct media_file *file,
	int64_t time_us)
{
	(void)file;
	(void)time_us;
	return ENOTSUP;
}

/*
 * File dropped packet count stub.
 */
uint64_t
media_file_dropped(
	const struct media_file *file)
{
	(void)file;
	return 0U;
}

/* No-op mutex lock for the single-threaded Video Player unit check. */
static void
kl_mutex_lock(
	int *lock)
{
	(void)lock;
}

/* No-op mutex unlock for the single-threaded Video Player unit check. */
static void
kl_mutex_unlock(
	int *lock)
{
	(void)lock;
}

/* Returns the synthetic clock configured for the Video Player unit check. */
static double
vp_media_clock(
	struct vp_media *media)
{
	/* Return the virtual clock set by the test driver. */
	return media->clock_now;
}

/* Records deblock mode transitions requested by Video Player's follower. */
static int
app_decoder_deblock(
	struct app_decoder *decoder,
	unsigned mode)
{
	/* Record the chosen deblock level. */
	decoder->calls++;
	if (mode < 31U)
		decoder->mask |= (1U << mode);
	if (mode > decoder->max_mode)
		decoder->max_mode = mode;
	decoder->last_mode = mode;

	/* Succeeded: mode accepted. */
	return 0;
}

/* Discards Video Player log lines during the unit check. */
static void
vp_log(
	const char *format,
	...)
{
	(void)format;
}

/* Reads the monotonic clock in milliseconds. */
static double
now_ms(void)
{
	struct timespec now;

	/* Query CLOCK_MONOTONIC. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1000000.0;
}

/* Sleeps for the requested number of milliseconds. */
static void
sleep_ms(
	unsigned milliseconds)
{
	struct timespec req;

	/* Convert milliseconds into a timespec and sleep. */
	req.tv_sec = (time_t)(milliseconds / 1000U);
	req.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&req, NULL);
}

/* Populates one synthetic avcC H.264 packet with nal_ref_idc 0 or 1/3. */
static void
fill_packet(
	struct test_packet *packet,
	int64_t pts_us,
	int keyframe,
	int reference)
{
	unsigned char nal_header;

	/* Choose an IDR keyframe, reference non-IDR slice, or non-reference slice header. */
	if (keyframe) {
		nal_header = 0x65U;
	} else if (reference) {
		nal_header = 0x21U;
	} else {
		nal_header = 0x01U;
	}

	/* Fill timing metadata and a 4-byte length-prefixed 2-byte NAL unit. */
	packet->pts_us = pts_us;
	packet->dts_us = pts_us;
	packet->keyframe = keyframe;
	packet->bytes[0] = 0x00U;
	packet->bytes[1] = 0x00U;
	packet->bytes[2] = 0x00U;
	packet->bytes[3] = 0x02U;
	packet->bytes[4] = nal_header;
	packet->bytes[5] = 0x88U;
}

/* Initializes an empty synthetic feed context. */
static void
feed_init(
	struct test_feed *feed,
	unsigned width,
	unsigned height)
{
	/* Clear state and initialize synchronization primitives. */
	memset(feed, 0, sizeof(*feed));
	(void)pthread_mutex_init(&feed->lock, NULL);
	(void)pthread_cond_init(&feed->wake, NULL);
	feed->width = width;
	feed->height = height;
}

/* Destroys synchronization primitives of a synthetic feed context. */
static void
feed_destroy(
	struct test_feed *feed)
{
	/* Release pthread objects. */
	(void)pthread_cond_destroy(&feed->wake);
	(void)pthread_mutex_destroy(&feed->lock);
}

/* Wakes the test presenter thread when the engine publishes a picture or state change. */
static void
feed_wake_cb(
	void *context)
{
	struct test_feed *feed;

	/* Signal the presenter condition under the feed lock. */
	feed = context;
	(void)pthread_mutex_lock(&feed->lock);
	feed->woken = 1;
	(void)pthread_cond_broadcast(&feed->wake);
	(void)pthread_mutex_unlock(&feed->lock);
}

/* Describes the single H.264 avcC video track of the synthetic feed. */
static int
feed_track(
	void *context,
	unsigned kind,
	uint64_t generation,
	uint64_t *actual,
	struct media_track *track)
{
	struct test_feed *feed;

	(void)generation;

	/* Only video is present; the engine uses its inner monotonic clock. */
	if (kind != MEDIA_TRACK_VIDEO)
		return ENOENT;

	/* Fill the H.264 track descriptor with an avcC record. */
	feed = context;
	memset(track, 0, sizeof(*track));
	track->kind = MEDIA_TRACK_VIDEO;
	track->codec = MEDIA_CODEC_H264;
	track->width = feed->width;
	track->height = feed->height;
	track->private_data = test_avcc_record;
	track->private_size = sizeof(test_avcc_record);
	*actual = 1U;

	/* Succeeded: video track described. */
	return 0;
}

/* Hands the next synthetic H.264 packet to the engine thread. */
static int
feed_read(
	void *context,
	unsigned kind,
	struct media_packet *packet,
	uint64_t *generation,
	void **hold)
{
	struct test_feed *feed;
	struct test_packet *item;

	/* Only video packets exist. */
	if (kind != MEDIA_TRACK_VIDEO)
		return ENODATA;

	/* Return the next packet or ENODATA at the end of the generated stream. */
	feed = context;
	(void)pthread_mutex_lock(&feed->lock);
	if (feed->next_index >= feed->count) {
		(void)pthread_mutex_unlock(&feed->lock);
		return ENODATA;
	}
	item = &feed->packets[feed->next_index];
	feed->next_index++;
	feed->read_count++;
	feed->active_holds++;
	(void)pthread_mutex_unlock(&feed->lock);

	/* Populate the caller's packet descriptor. */
	memset(packet, 0, sizeof(*packet));
	packet->pts_us = item->pts_us;
	packet->dts_us = item->dts_us;
	packet->keyframe = item->keyframe;
	packet->data = item->bytes;
	packet->size = TEST_PACKET_BYTES;
	*generation = 1U;
	*hold = (void *)(uintptr_t)1U;

	/* Succeeded: packet handed out. */
	return 0;
}

/* Releases one packet hold returned by feed_read. */
static void
feed_release(
	void *context,
	void *hold)
{
	struct test_feed *feed;

	(void)hold;

	/* Account for the released hold. */
	feed = context;
	(void)pthread_mutex_lock(&feed->lock);
	if (feed->active_holds > 0U)
		feed->active_holds--;
	(void)pthread_mutex_unlock(&feed->lock);
}

/* Resets the synthetic feed cursor for a seek request. */
static int
feed_seek(
	void *context,
	int64_t time_us,
	int64_t *start_us)
{
	struct test_feed *feed;

	/* Rewind to packet zero and report the requested time. */
	feed = context;
	(void)pthread_mutex_lock(&feed->lock);
	feed->next_index = 0U;
	(void)pthread_mutex_unlock(&feed->lock);
	*start_us = time_us;

	/* Succeeded: seek repositioned the feed. */
	return 0;
}

/* Extracts an unsigned 64-bit decimal field preceded by key= from a log line. */
static int
parse_u64_field(
	const char *line,
	const char *key,
	uint64_t *value)
{
	const char *found;
	char *end;
	unsigned long long parsed;

	/* Locate the key prefix. */
	found = strstr(line, key);
	if (found == NULL)
		return 0;
	found += strlen(key);
	if (*found < '0' || *found > '9')
		return 0;

	/* Parse the unsigned integer. */
	errno = 0;
	parsed = strtoull(found, &end, 10);
	if (errno != 0 || end == found)
		return 0;

	/* Succeeded: field parsed. */
	*value = (uint64_t)parsed;
	return 1;
}

/* Extracts a signed 64-bit decimal field preceded by key= from a log line. */
static int
parse_ll_field(
	const char *line,
	const char *key,
	long long *value)
{
	const char *found;
	char *end;
	long long parsed;

	/* Locate the key prefix. */
	found = strstr(line, key);
	if (found == NULL)
		return 0;
	found += strlen(key);
	if (*found != '-' && (*found < '0' || *found > '9'))
		return 0;

	/* Parse the signed integer. */
	errno = 0;
	parsed = strtoll(found, &end, 10);
	if (errno != 0 || end == found)
		return 0;

	/* Succeeded: field parsed. */
	*value = parsed;
	return 1;
}

/* Parses all MEDIA AV lines from the captured stderr trace file. */
static void
parse_av_trace(
	const char *path,
	struct av_summary *summary)
{
	FILE *file;
	char line[1024];
	char *read_line;
	uint64_t val_u64;
	long long val_ll;
	int found;

	/* Initialize summary bounds before scanning. */
	memset(summary, 0, sizeof(*summary));
	summary->ahead_min = UINT_MAX;
	if (path == NULL)
		return;

	/* Open the captured stderr file for reading. */
	file = fopen(path, "r");
	if (file == NULL)
		return;

	/* Inspect every MEDIA AV line emitted by the engine. */
	for (;;) {
		read_line = fgets(line, (int)sizeof(line), file);
		if (read_line == NULL)
			break;
		if (strncmp(line, "MEDIA AV ", 9U) != 0)
			continue;
		summary->lines++;

		/* Parse skipped= counter if present. */
		found = parse_u64_field(line, " skipped=", &val_u64);
		if (found) {
			summary->has_skipped = 1;
			summary->last_skipped = val_u64;
		}

		/* Parse shown= counter if present. */
		found = parse_u64_field(line, " shown=", &val_u64);
		if (found) {
			summary->has_shown = 1;
			summary->last_shown = val_u64;
		}

		/* Parse deblock= mode if present. */
		found = parse_u64_field(line, " deblock=", &val_u64);
		if (found) {
			summary->has_deblock = 1;
			summary->last_deblock = (unsigned)val_u64;
			if ((unsigned)val_u64 > summary->max_deblock)
				summary->max_deblock = (unsigned)val_u64;
		}

		/* Parse ahead_ms= and track range and out-of-bounds values. */
		found = parse_ll_field(line, " ahead_ms=", &val_ll);
		if (found) {
			summary->has_ahead = 1;
			if (val_ll < 0 || val_ll > 300) {
				summary->ahead_bad++;
			} else {
				summary->ahead_last = (unsigned)val_ll;
				if ((unsigned)val_ll < summary->ahead_min)
					summary->ahead_min = (unsigned)val_ll;
				if ((unsigned)val_ll > summary->ahead_max)
					summary->ahead_max = (unsigned)val_ll;
			}
		}
	}

	/* Close the trace file. */
	(void)fclose(file);
}

/*
 * Opens a feed engine with the given fake decoder settings, pre-rolls the ring,
 * plays for play_ms milliseconds while taking due pictures, and records results.
 */
static int
run_engine_case(
	struct test_feed *feed,
	struct test_case_config *config,
	unsigned play_ms,
	const char *trace_path,
	struct run_result *result)
{
	struct media_feed table;
	struct media_engine *engine;
	struct media_frame *frame;
	struct media_status status;
	struct timespec until;
	double start_ms;
	double elapsed_ms;
	double take_ms;
	double prev_take_ms;
	double gap_ms;
	double next_due;
	unsigned wait_ms;
	int taken;
	int error;

	/* Initialize output and bind the global fake decoder configuration. */
	memset(result, 0, sizeof(*result));
	active_decoder_config = config;

	/* Populate the feed callback table. */
	memset(&table, 0, sizeof(table));
	table.context = feed;
	table.track = feed_track;
	table.read = feed_read;
	table.release = feed_release;
	table.seek = feed_seek;

	/* Open the engine in feed mode with the inner monotonic clock. */
	engine = NULL;
	error = media_engine_open_feed(&table, NULL, 0U, NULL, feed_wake_cb, feed, &engine);
	if (error != 0)
		return error;

	/* Wait until the engine thread finishes opening the feed track. */
	start_ms = now_ms();
	for (;;) {
		media_engine_status(engine, &status);
		if (status.state != MEDIA_OPENING)
			break;
		elapsed_ms = now_ms() - start_ms;
		if (elapsed_ms > 5000.0) {
			media_engine_close(engine);
			return ETIMEDOUT;
		}
		sleep_ms(2U);
	}

	/* Abort if the open failed unexpectedly. */
	if (status.state != MEDIA_PAUSED) {
		result->status = status;
		media_engine_close(engine);
		return EIO;
	}

	/* Pre-roll up to TEST_PREROLL_PICTURES while paused so normal streams start buffered. */
	start_ms = now_ms();
	for (;;) {
		media_engine_status(engine, &status);
		if (status.decoded >= TEST_PREROLL_PICTURES || status.state == MEDIA_FAILED)
			break;
		elapsed_ms = now_ms() - start_ms;
		if (elapsed_ms > 3000.0)
			break;
		sleep_ms(5U);
	}

	/* Start playback and poll for due pictures for play_ms milliseconds. */
	media_engine_play(engine);
	start_ms = now_ms();
	prev_take_ms = -1.0;
	for (;;) {
		/* Stop once the requested playback duration has elapsed. */
		elapsed_ms = now_ms() - start_ms;
		if (elapsed_ms >= (double)play_ms)
			break;

		/* Take every picture currently due and measure inter-picture gaps. */
		frame = NULL;
		next_due = -1.0;
		taken = media_engine_take(engine, &frame, &next_due);
		if (taken > 0 && frame != NULL) {
			take_ms = now_ms();
			if (prev_take_ms >= 0.0) {
				gap_ms = take_ms - prev_take_ms;
				if (gap_ms > result->max_gap_ms)
					result->max_gap_ms = gap_ms;
			}
			prev_take_ms = take_ms;
			result->shown++;
			media_frame_free(&frame);
			continue;
		}

		/* Stop early if the engine ended or failed. */
		media_engine_status(engine, &status);
		if (status.state == MEDIA_ENDED || status.state == MEDIA_FAILED)
			break;

		/* Choose a bounded sleep until the next picture or wake signal. */
		wait_ms = 5U;
		if (next_due > 0.0 && next_due * 1000.0 < (double)wait_ms) {
			wait_ms = (unsigned)(next_due * 1000.0);
			if (wait_ms < 1U)
				wait_ms = 1U;
		}

		/* Wait on the wake condition up to wait_ms milliseconds. */
		(void)clock_gettime(CLOCK_REALTIME, &until);
		until.tv_nsec += (long)wait_ms * 1000000L;
		if (until.tv_nsec >= 1000000000L) {
			until.tv_sec += until.tv_nsec / 1000000000L;
			until.tv_nsec %= 1000000000L;
		}
		(void)pthread_mutex_lock(&feed->lock);
		if (!feed->woken)
			(void)pthread_cond_timedwait(&feed->wake, &feed->lock, &until);
		feed->woken = 0;
		(void)pthread_mutex_unlock(&feed->lock);
	}

	/* Snapshot engine counters before closing the thread. */
	media_engine_status(engine, &result->status);
	media_engine_close(engine);
	(void)fflush(stderr);

	/* Collect decoder and feed statistics after the engine thread has joined. */
	result->packets_read = feed->read_count;
	result->packets_sent = config->packets_sent;
	result->skipped_calc = 0U;
	if (result->packets_read > result->packets_sent)
		result->skipped_calc = result->packets_read - result->packets_sent;
	result->deblock_calls = config->deblock_calls;
	result->deblock_mask = config->deblock_mask;
	result->max_deblock = config->max_deblock;
	result->active_holds = feed->active_holds;

	/* Parse MEDIA AV lines from the captured stderr trace file. */
	parse_av_trace(trace_path, &result->av);
	active_decoder_config = NULL;

	/* Succeeded: run results populated. */
	return 0;
}

/*
 * Case A: all-reference 30 fps stream, 45 ms per picture, 6 seconds.
 * Deblock must reach FAST (1) and never pass OFF (2).
 */
static int
run_case_a(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build 210 all-reference packets at 30 fps (7 seconds). */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 210U;
	for (index = 0U; index < feed.count; index++) {
		pts_us = (int64_t)index * 1000000 / 30;
		fill_packet(&feed.packets[index], pts_us, (index % 30U) == 0U, 1);
	}

	/* Configure a slow 45 ms CPU decoder with no reordering. */
	memset(&config, 0, sizeof(config));
	config.reorder = 0U;
	config.decode_ms = 45U;
	config.frame_us = 33333;

	/* Run the engine for 6 seconds. */
	error = run_engine_case(&feed, &config, 6000U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("A: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: deblock must step to 1 and never receive 2 (OFF) or any other mode. */
	passed = 1;
	if (result.deblock_calls == 0U)
		passed = 0;
	if ((result.deblock_mask & (1U << MEDIA_DEBLOCK_FAST)) == 0U)
		passed = 0;
	if ((result.deblock_mask & ~((1U << MEDIA_DEBLOCK_EXACT) | (1U << MEDIA_DEBLOCK_FAST))) != 0U)
		passed = 0;
	if (result.max_deblock > MEDIA_DEBLOCK_FAST)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("A: shown=%u decoded=%llu dropped=%llu deblock_calls=%u deblock_mask=0x%x max_deblock=%u av_lines=%u av_deblock=%u verdict=%s\n",
	    result.shown,
	    (unsigned long long)result.status.decoded,
	    (unsigned long long)result.status.dropped,
	    result.deblock_calls,
	    result.deblock_mask,
	    result.max_deblock,
	    result.av.lines,
	    result.av.last_deblock,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case A passed. */
	return 0;
}

/*
 * Case B: 60 fps stream with 1 reference in 30, reorder 1, 25 ms per picture, 6 seconds.
 * Max gap between shown pictures must stay at or below 180 ms and non-ref packets must be skipped.
 */
static int
run_case_b(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build 420 packets at 60 fps (7 seconds): every 30th picture is a reference. */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 420U;
	for (index = 0U; index < feed.count; index++) {
		pts_us = (int64_t)index * 1000000 / 60;
		fill_packet(&feed.packets[index], pts_us, (index % 30U) == 0U, (index % 30U) == 0U);
	}

	/* Configure a 25 ms decoder with 1-picture reordering. */
	memset(&config, 0, sizeof(config));
	config.reorder = 1U;
	config.decode_ms = 25U;
	config.frame_us = 16667;

	/* Run the engine for 6 seconds. */
	error = run_engine_case(&feed, &config, 6000U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("B: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: max picture gap <= 180 ms and non-reference packets skipped. */
	passed = 1;
	if (result.shown < 30U)
		passed = 0;
	if (result.max_gap_ms > TEST_B_MAX_GAP_MS)
		passed = 0;
	if (result.skipped_calc == 0U)
		passed = 0;
	if (!result.av.has_skipped || result.av.last_skipped == 0U)
		passed = 0;
	if (!result.av.has_shown || result.av.last_shown == 0U)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("B: shown=%u max_gap_ms=%.1f read=%u sent=%u skipped_calc=%u av_skipped=%llu av_shown=%llu av_ahead_min=%u av_ahead_max=%u verdict=%s\n",
	    result.shown,
	    result.max_gap_ms,
	    result.packets_read,
	    result.packets_sent,
	    result.skipped_calc,
	    (unsigned long long)result.av.last_skipped,
	    (unsigned long long)result.av.last_shown,
	    result.av.has_ahead ? result.av.ahead_min : 0U,
	    result.av.has_ahead ? result.av.ahead_max : 0U,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case B passed. */
	return 0;
}

/*
 * Case C: 24 fps stream, reorder 10, 1 reference + 2 non-reference, 55 ms per picture, 6 seconds.
 * skip_ahead must reach 300 ms (0.3 s) and shown pictures must stay at least 95% of baseline.
 */
static int
run_case_c(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build 216 packets at 24 fps (9 seconds): 1 reference followed by 2 non-reference pictures. */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 216U;
	for (index = 0U; index < feed.count; index++) {
		pts_us = (int64_t)index * 1000000 / 24;
		fill_packet(&feed.packets[index], pts_us, (index % 24U) == 0U, (index % 3U) == 0U);
	}

	/* Configure a 55 ms decoder with 10-picture reordering. */
	memset(&config, 0, sizeof(config));
	config.reorder = 10U;
	config.decode_ms = 55U;
	config.frame_us = 41667;

	/* Run the engine for 6 seconds. */
	error = run_engine_case(&feed, &config, 6000U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("C: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: ahead_ms reaches 300 ms and shown count meets the throughput floor. */
	passed = 1;
	if (!result.av.has_ahead || result.av.ahead_last != 300U)
		passed = 0;
	if (result.shown < TEST_C_MIN_SHOWN)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("C: shown=%u max_gap_ms=%.1f decoded=%llu dropped=%llu skipped_calc=%u av_skipped=%llu av_shown=%llu av_ahead_last=%u verdict=%s\n",
	    result.shown,
	    result.max_gap_ms,
	    (unsigned long long)result.status.decoded,
	    (unsigned long long)result.status.dropped,
	    result.skipped_calc,
	    (unsigned long long)result.av.last_skipped,
	    (unsigned long long)result.av.last_shown,
	    result.av.has_ahead ? result.av.ahead_last : 0U,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case C passed. */
	return 0;
}

/*
 * Case D: fast 3 ms decoder on the same 60 fps stream as case B.
 * Must skip 0 packets, drop 0 pictures, and keep deblock at EXACT (0).
 */
static int
run_case_d(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build the same 60 fps stream as case B. */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 420U;
	for (index = 0U; index < feed.count; index++) {
		pts_us = (int64_t)index * 1000000 / 60;
		fill_packet(&feed.packets[index], pts_us, (index % 30U) == 0U, (index % 30U) == 0U);
	}

	/* Configure a fast 3 ms decoder with 1-picture reordering. */
	memset(&config, 0, sizeof(config));
	config.reorder = 1U;
	config.decode_ms = 3U;
	config.frame_us = 16667;

	/* Run the engine for 6 seconds. */
	error = run_engine_case(&feed, &config, 6000U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("D: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: zero skips, zero drops, deblock stays at EXACT (0). */
	passed = 1;
	if (result.shown < TEST_D_MIN_SHOWN)
		passed = 0;
	if (result.skipped_calc != 0U)
		passed = 0;
	if (result.status.dropped != 0U)
		passed = 0;
	if (result.deblock_calls != 0U || result.max_deblock != MEDIA_DEBLOCK_EXACT)
		passed = 0;
	if (!result.av.has_skipped || result.av.last_skipped != 0U)
		passed = 0;
	if (!result.av.has_deblock || result.av.max_deblock != MEDIA_DEBLOCK_EXACT)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("D: shown=%u decoded=%llu dropped=%llu skipped_calc=%u av_skipped=%llu deblock_calls=%u av_deblock=%u verdict=%s\n",
	    result.shown,
	    (unsigned long long)result.status.decoded,
	    (unsigned long long)result.status.dropped,
	    result.skipped_calc,
	    (unsigned long long)result.av.last_skipped,
	    result.deblock_calls,
	    result.av.last_deblock,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case D passed. */
	return 0;
}

/*
 * Case E: stream whose timestamp jumps 1 hour ahead and returns.
 * Must not fail or crash, and ahead_ms must remain within 0..300.
 */
static int
run_case_e(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build 200 packets at 60 fps with packet 30 jumping +1 hour ahead and packet 31 returning. */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 200U;
	for (index = 0U; index < feed.count; index++) {
		if (index == 30U) {
			pts_us = 3600LL * 1000000LL;
		} else {
			pts_us = (int64_t)index * 1000000 / 60;
		}
		fill_packet(&feed.packets[index], pts_us, (index % 30U) == 0U, (index % 30U) == 0U);
	}

	/* Configure a 10 ms decoder with 1-picture reordering so packets after the jump flow through. */
	memset(&config, 0, sizeof(config));
	config.reorder = 1U;
	config.decode_ms = 10U;
	config.frame_us = 16667;

	/* Run the engine for 2.5 seconds. */
	error = run_engine_case(&feed, &config, 2500U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("E: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: engine stayed healthy and ahead_ms stayed within 0..300 across all MEDIA AV lines. */
	passed = 1;
	if (result.status.state == MEDIA_FAILED)
		passed = 0;
	if (result.av.lines == 0U || !result.av.has_ahead)
		passed = 0;
	if (result.av.ahead_bad != 0U)
		passed = 0;
	if (result.av.ahead_min > 300U || result.av.ahead_max > 300U)
		passed = 0;
	if (result.av.ahead_last != 300U)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("E: shown=%u av_lines=%u ahead_min=%u ahead_max=%u ahead_last=%u ahead_bad=%u verdict=%s\n",
	    result.shown,
	    result.av.lines,
	    result.av.has_ahead ? result.av.ahead_min : 0U,
	    result.av.has_ahead ? result.av.ahead_max : 0U,
	    result.av.has_ahead ? result.av.ahead_last : 0U,
	    result.av.ahead_bad,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case E passed. */
	return 0;
}

/*
 * Case E2: output picture timestamps ahead of sent_time (negative sent_time - time).
 * Verifies ahead_ms clamps cleanly to 0 without crashing.
 */
static int
run_case_e2(
	const char *trace_path)
{
	struct test_feed feed;
	struct test_case_config config;
	struct run_result result;
	unsigned index;
	int64_t pts_us;
	int passed;
	int error;

	/* Build 140 packets at 60 fps. */
	feed_init(&feed, 1920U, 1080U);
	feed.count = 140U;
	for (index = 0U; index < feed.count; index++) {
		pts_us = (int64_t)index * 1000000 / 60;
		fill_packet(&feed.packets[index], pts_us, (index % 30U) == 0U, 1);
	}

	/* Bias output timestamps +100 ms ahead of sent_time so sent_time - time + margin < 0. */
	memset(&config, 0, sizeof(config));
	config.reorder = 1U;
	config.decode_ms = 5U;
	config.frame_us = 16667;
	config.pts_bias_us = 100000;

	/* Run the engine for 1.6 seconds. */
	error = run_engine_case(&feed, &config, 1600U, trace_path, &result);
	feed_destroy(&feed);
	if (error != 0) {
		printf("E2: FAIL error=%d\n", error);
		return 1;
	}

	/* Judge: ahead_ms clamped to 0 and stayed in 0..300. */
	passed = 1;
	if (result.status.state == MEDIA_FAILED)
		passed = 0;
	if (result.av.lines == 0U || !result.av.has_ahead)
		passed = 0;
	if (result.av.ahead_bad != 0U)
		passed = 0;
	if (result.av.ahead_min != 0U || result.av.ahead_max > 300U)
		passed = 0;
	if (result.active_holds != 0U)
		passed = 0;

	/* Print the measured metrics and verdict. */
	printf("E2: shown=%u av_lines=%u ahead_min=%u ahead_max=%u ahead_last=%u ahead_bad=%u verdict=%s\n",
	    result.shown,
	    result.av.lines,
	    result.av.has_ahead ? result.av.ahead_min : 0U,
	    result.av.has_ahead ? result.av.ahead_max : 0U,
	    result.av.has_ahead ? result.av.ahead_last : 0U,
	    result.av.ahead_bad,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any criterion was missed. */
	if (!passed)
		return 1;

	/* Succeeded: case E2 passed. */
	return 0;
}

/*
 * Case vp: verifies Video Player's media_deblock_follow and media_deblock_choose
 * stop at FAST (1) over 5 seconds of lateness and only double calm_needed on step-down.
 */
static int
run_case_vp(void)
{
	struct vp_media media;
	struct app_decoder decoder;
	struct media_reader reader;
	unsigned step;
	double clock_s;
	int passed;

	/* Initialize synthetic Video Player state at EXACT deblocking. */
	memset(&media, 0, sizeof(media));
	memset(&decoder, 0, sizeof(decoder));
	memset(&reader, 0, sizeof(reader));
	media.state = VP_PLAYING;
	reader.media = &media;
	reader.video = &decoder;
	reader.deblock = MEDIA_DEBLOCK_EXACT;
	reader.late_since = -1.0;
	reader.calm_since = -1.0;
	reader.calm_needed = MEDIA_CALM_SECONDS;
	reader.stepped_back = -1.0;

	/* Feed 5 seconds of late pictures in 50 ms steps. */
	for (step = 0U; step <= 100U; step++) {
		clock_s = (double)step * 0.05;
		media.clock_now = clock_s;
		media_deblock_follow(&reader, clock_s - 0.1);
	}

	/* Verify deblock stepped 0 -> 1 and never reached 2, and calm_needed did not change. */
	passed = 1;
	if (reader.deblock != MEDIA_DEBLOCK_FAST)
		passed = 0;
	if (decoder.max_mode != MEDIA_DEBLOCK_FAST)
		passed = 0;
	if ((decoder.mask & (1U << MEDIA_DEBLOCK_OFF)) != 0U)
		passed = 0;
	if (reader.calm_needed != MEDIA_CALM_SECONDS)
		passed = 0;

	/* Feed 11 seconds of on-time pictures so the filter steps back to EXACT. */
	for (step = 1U; step <= 220U; step++) {
		clock_s = 5.0 + (double)step * 0.05;
		media.clock_now = clock_s;
		media_deblock_follow(&reader, clock_s + 0.1);
	}
	if (reader.deblock != MEDIA_DEBLOCK_EXACT)
		passed = 0;

	/* Feed 4 seconds of late pictures within the relapse window; calm_needed doubles once on 0 -> 1. */
	for (step = 1U; step <= 80U; step++) {
		clock_s = 16.0 + (double)step * 0.05;
		media.clock_now = clock_s;
		media_deblock_follow(&reader, clock_s - 0.1);
	}
	if (reader.deblock != MEDIA_DEBLOCK_FAST)
		passed = 0;
	if (decoder.max_mode != MEDIA_DEBLOCK_FAST)
		passed = 0;
	if ((decoder.mask & (1U << MEDIA_DEBLOCK_OFF)) != 0U)
		passed = 0;
	if (reader.calm_needed != MEDIA_CALM_SECONDS * 2.0)
		passed = 0;

	/* Print the measured Video Player follower state and verdict. */
	printf("vp: calls=%u mask=0x%x max_mode=%u final_deblock=%u calm_needed=%.1f verdict=%s\n",
	    decoder.calls,
	    decoder.mask,
	    decoder.max_mode,
	    reader.deblock,
	    reader.calm_needed,
	    passed ? "PASS" : "FAIL");

	/* Report failure if any assertion failed. */
	if (!passed)
		return 1;

	/* Succeeded: Video Player deblock checks passed. */
	return 0;
}

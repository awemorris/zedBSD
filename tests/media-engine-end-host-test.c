/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the end of a file in libmedia's engine: a file whose length
 * is shorter than its pictures, as one that counts its length by the times of
 * decoding, and one whose edit list ends the pictures before the samples do.
 * Links engine.c and media-os-posix.c against a file and a video decoder made
 * here, and plays each case in real time.
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-private.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most pictures the decoder holds back. */
#define TEST_HELD_MAX		8U

/* How long a case may take, in milliseconds, before it counts as one that never ends. */
#define TEST_WAIT_MS		5000U

/* How far two times may lie apart and still be the same, in seconds: less than a millisecond, as the files count microseconds. */
#define TEST_SAME_SECONDS	0.001

/* Checks a value and reports it with the case's name. */
#define CHECK(name, condition, ...) do {		\
	checks++;					\
	if (!(condition)) {				\
		failures++;				\
		printf("FAIL: %s: ", name);		\
		printf(__VA_ARGS__);			\
		printf("\n");				\
	}						\
} while (0)

/*
 * One file and what playing it comes to: how many pictures it has, how long
 * each is and when the first is shown (microseconds), how many pictures the
 * decoder holds back, the length the file tells, and the end its edit list
 * gives the pictures (0: none).  Then the length and the time of the last
 * picture at the end, and the most packets the decoder may be given (0: any
 * number).
 */
struct end_case {
	const char *name;
	unsigned count;
	int64_t picture_us;
	int64_t first_us;
	unsigned held;
	int64_t length_us;
	int64_t edit_end_us;
	double length_at_end;
	double last_picture;
	unsigned packets_max;
};

/* The file the engine reads: the case, its one track, and the next packet. */
struct media_file {
	const struct end_case *wanted;
	struct media_track track;
	unsigned next;
};

/* The decoder: the times of the pictures it holds back. */
struct media_decoder {
	int64_t times[TEST_HELD_MAX + 1U];
	unsigned count;
	int draining;
};

static void run_case(const struct end_case *wanted);
static void play_out(struct media_engine *engine, const struct end_case *wanted, const char *when);
static void sleep_ms(unsigned milliseconds);
static int same(double left, double right);

/* The avcC record of the track: version 1, lengths of 4 bytes. */
static const unsigned char avcc_record[7] = { 0x01U, 0x64U, 0x00U, 0x28U, 0xffU, 0xe0U, 0x00U };

/* A key picture's slice, and another's. */
static const unsigned char key_slice[6] = { 0x00U, 0x00U, 0x00U, 0x02U, 0x65U, 0x88U };
static const unsigned char other_slice[6] = { 0x00U, 0x00U, 0x00U, 0x02U, 0x21U, 0x88U };

/* The case that plays, and how many packets its decoder was given. */
static const struct end_case *active_case;
static unsigned packets_sent;

static unsigned checks;
static unsigned failures;

/*
 * The files, at 25 pictures a second unless the name says otherwise.  The
 * last one's first edit ends before the file does, as others follow it.
 */
static const struct end_case end_cases[] = {
	{ "the length is the pictures' own", 12U, 40000, 0, 2U, 480000, 0, 0.480, 0.440, 0U },
	{ "the pictures end two pictures later", 12U, 40000, 80000, 2U, 480000, 0, 0.560, 0.520, 0U },
	{ "the last picture starts at the length", 12U, 40000, 0, 2U, 440000, 0, 0.480, 0.440, 0U },
	{ "the last picture ends later", 5U, 125000, 20000, 0U, 625000, 0, 0.625, 0.520, 0U },
	{ "pictures of 125 ms end one later", 5U, 125000, 125000, 0U, 625000, 0, 0.750, 0.625, 0U },
	{ "no length is told", 12U, 40000, 80000, 2U, 0, 0, 0.0, 0.520, 0U },
	{ "the edit list ends the pictures", 24U, 40000, 0, 2U, 480000, 480000, 0.480, 0.440, 0U },
	{ "the samples go on long after the edit", 100U, 40000, 0, 2U, 480000, 480000, 0.480, 0.440, 38U },
	{ "the file goes on after the first edit", 24U, 40000, 0, 2U, 960000, 480000, 0.960, 0.920, 0U },
};

/* Plays every case. */
int
main(void)
{
	size_t index;

	/* One file after another. */
	for (index = 0U; index < sizeof(end_cases) / sizeof(end_cases[0]); index++)
		run_case(&end_cases[index]);

	/* What came of them. */
	printf("%u of %u checks failed\n", failures, checks);
	if (failures != 0U || checks == 0U)
		return 1;
	return 0;
}

/* Plays one file to its end, and once more from its last picture. */
static void
run_case(
	const struct end_case *wanted)
{
	struct media_engine *engine;
	struct media_status status;
	unsigned waited;
	int error;

	/* The engine, silent: the clock is its own. */
	active_case = wanted;
	packets_sent = 0U;
	engine = NULL;
	error = media_engine_open("file", NULL, NULL, 0U, NULL, NULL, NULL, &engine);
	CHECK(wanted->name, error == 0, "open gives %d", error);
	if (error != 0)
		return;

	/* It plays once its file is open. */
	for (waited = 0U; waited < TEST_WAIT_MS; waited += 5U) {
		media_engine_status(engine, &status);
		if (status.state != MEDIA_OPENING)
			break;
		sleep_ms(5U);
	}
	play_out(engine, wanted, "played");

	/* The decoder was not given the rest of a long file. */
	if (wanted->packets_max != 0U)
		CHECK(wanted->name, packets_sent <= wanted->packets_max, "%u packets decoded, not %u at most", packets_sent, wanted->packets_max);

	/* Once more, from where its last picture is shown. */
	media_engine_seek(engine, wanted->last_picture);
	play_out(engine, wanted, "sought");
	media_engine_close(engine);
}

/* Plays an engine to its end and checks where it comes to; when tells the two times apart. */
static void
play_out(
	struct media_engine *engine,
	const struct end_case *wanted,
	const char *when)
{
	struct media_frame *frame;
	struct media_status status;
	double next;
	unsigned waited;
	int taken;

	/* Every picture that is due is taken, until the engine ends, fails or takes too long. */
	media_engine_play(engine);
	for (waited = 0U; waited < TEST_WAIT_MS; waited += 5U) {
		taken = media_engine_take(engine, &frame, &next);
		if (taken == 1)
			media_frame_free(&frame);
		media_engine_status(engine, &status);
		if (status.state == MEDIA_ENDED || status.state == MEDIA_FAILED)
			break;
		sleep_ms(5U);
	}

	/* It ended where the pictures do. */
	CHECK(wanted->name, status.state == MEDIA_ENDED, "%s: state %u at %.3f of %.3f", when, status.state, status.position, status.duration);
	CHECK(wanted->name, same(status.duration, wanted->length_at_end), "%s: length %.3f, not %.3f", when, status.duration, wanted->length_at_end);
	CHECK(wanted->name, same(status.picture_time, wanted->last_picture), "%s: last picture %.3f, not %.3f", when, status.picture_time, wanted->last_picture);
}

/* Whether two times are the same. */
static int
same(
	double left,
	double right)
{
	/* Apart by more than rounding, in either direction. */
	if (left - right > TEST_SAME_SECONDS || right - left > TEST_SAME_SECONDS)
		return 0;

	/* The same. */
	return 1;
}

/* Sleeps for some milliseconds. */
static void
sleep_ms(
	unsigned milliseconds)
{
	struct timespec time;

	/* Shorter sleeps do no harm here. */
	time.tv_sec = (time_t)(milliseconds / 1000U);
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&time, NULL);
}

/* Opens the file of the case that plays. */
int
media_file_open(
	const char *path,
	struct media_file **file)
{
	struct media_file *made;

	/* The file, at its first packet. */
	(void)path;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->wanted = active_case;

	/* Its one track. */
	made->track.kind = MEDIA_TRACK_VIDEO;
	made->track.codec = MEDIA_CODEC_H264;
	made->track.width = 640U;
	made->track.height = 360U;
	made->track.private_data = avcc_record;
	made->track.private_size = sizeof(avcc_record);
	made->track.end_us = active_case->edit_end_us;

	/* Succeeded: the file is open. */
	*file = made;
	return 0;
}

/* Opens a file from a caller's bytes: never asked for here. */
int
media_file_open_source(
	const struct media_source *source,
	struct media_file **file)
{
	(void)source;
	(void)file;
	return ENOTSUP;
}

/* Closes the file. */
void
media_file_close(
	struct media_file *file)
{
	free(file);
}

/* Tells how many tracks the file has. */
unsigned
media_file_track_count(
	const struct media_file *file)
{
	(void)file;
	return 1U;
}

/* Tells of the one track. */
const struct media_track *
media_file_track(
	const struct media_file *file,
	unsigned index)
{
	(void)index;
	return &file->track;
}

/* Tells the length the file says. */
int64_t
media_file_duration_us(
	const struct media_file *file)
{
	return file->wanted->length_us;
}

/* Names the kind of file. */
const char *
media_file_format_name(
	const struct media_file *file)
{
	(void)file;
	return "test";
}

/* Reads the next packet; its time of decoding is that of a file whose first picture is shown at once. */
int
media_file_read(
	struct media_file *file,
	struct media_packet *packet)
{
	/* The end of the file. */
	if (file->next >= file->wanted->count)
		return ENODATA;

	/* The packet, whose first is a key picture's. */
	memset(packet, 0, sizeof(*packet));
	packet->dts_us = (int64_t)file->next * file->wanted->picture_us;
	packet->pts_us = packet->dts_us + file->wanted->first_us;
	packet->data = other_slice;
	packet->size = sizeof(other_slice);
	if (file->next == 0U) {
		packet->keyframe = 1;
		packet->data = key_slice;
		packet->size = sizeof(key_slice);
	}
	file->next++;

	/* Succeeded: one packet. */
	return 0;
}

/* Goes back to the file's only key picture. */
int
media_file_seek(
	struct media_file *file,
	int64_t time_us)
{
	(void)time_us;
	file->next = 0U;
	return 0;
}

/* Tells how many packets the file lost. */
uint64_t
media_file_dropped(
	const struct media_file *file)
{
	(void)file;
	return 0U;
}

/* Opens the decoder. */
int
media_decoder_open_options(
	const struct media_track *track,
	const struct media_decoder_options *options,
	struct media_decoder **decoder)
{
	struct media_decoder *made;

	/* An empty one. */
	(void)track;
	(void)options;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: it holds no picture. */
	*decoder = made;
	return 0;
}

/* Closes the decoder. */
void
media_decoder_close(
	struct media_decoder *decoder)
{
	free(decoder);
}

/* Names the decoder. */
const char *
media_decoder_name(
	const struct media_decoder *decoder)
{
	(void)decoder;
	return "test";
}

/* Tells that its pictures are in the CPU's memory. */
void
media_decoder_gpu_status(
	const struct media_decoder *decoder,
	unsigned *hold,
	int *gpu)
{
	(void)decoder;
	if (hold != NULL)
		*hold = 0U;
	if (gpu != NULL)
		*gpu = 0;
}

/* Tells that it takes another packet. */
int
media_decoder_room(
	struct media_decoder *decoder)
{
	(void)decoder;
	return 1;
}

/* Takes a packet, whose picture is held back; NULL gives up those held. */
int
media_decoder_send(
	struct media_decoder *decoder,
	const struct media_packet *packet)
{
	/* No more packets come. */
	if (packet == NULL) {
		decoder->draining = 1;
		return 0;
	}

	/* No room before a picture is taken. */
	if (decoder->count > active_case->held)
		return EAGAIN;

	/* Succeeded: one more picture is held. */
	decoder->times[decoder->count] = packet->pts_us;
	decoder->count++;
	packets_sent++;
	return 0;
}

/* Gives the earliest picture, when more than the case's are held or none more comes. */
int
media_decoder_receive(
	struct media_decoder *decoder,
	int64_t *time_us)
{
	/* Nothing to give yet. */
	if (decoder->count == 0U)
		return 0;
	if (!decoder->draining && decoder->count <= active_case->held)
		return 0;

	/* The packets come in the order of showing, so the earliest is the first. */
	*time_us = decoder->times[0];
	decoder->count--;
	memmove(decoder->times, decoder->times + 1, decoder->count * sizeof(decoder->times[0]));
	return 1;
}

/* Gives the picture just received. */
struct media_frame *
media_decoder_picture(
	struct media_decoder *decoder)
{
	(void)decoder;
	return calloc(1U, sizeof(struct media_frame));
}

/* Gives no sound. */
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
	return 0U;
}

/* Cuts no sound. */
int
media_decoder_trim(
	struct media_decoder *decoder,
	int64_t before_us)
{
	(void)decoder;
	(void)before_us;
	return ENOTSUP;
}

/* Tells how long a picture is shown. */
int64_t
media_decoder_frame_us(
	const struct media_decoder *decoder)
{
	(void)decoder;
	return active_case->picture_us;
}

/* Forgets the pictures held. */
void
media_decoder_flush(
	struct media_decoder *decoder)
{
	decoder->count = 0U;
	decoder->draining = 0;
}

/* Takes any deblocking mode. */
int
media_decoder_deblock(
	struct media_decoder *decoder,
	unsigned mode)
{
	(void)decoder;
	(void)mode;
	return 0;
}

/* Passes over no picture unseen. */
int
media_decoder_unseen(
	struct media_decoder *decoder,
	int64_t before_us,
	unsigned *passed)
{
	(void)decoder;
	(void)before_us;
	if (passed != NULL)
		*passed = 0U;
	return ENOTSUP;
}

/* Frees a picture. */
void
media_frame_free(
	struct media_frame **frame)
{
	if (frame == NULL)
		return;
	free(*frame);
	*frame = NULL;
}

/* Tells a picture's size. */
void
media_frame_size(
	const struct media_frame *frame,
	int *width,
	int *height)
{
	(void)frame;
	if (width != NULL)
		*width = 640;
	if (height != NULL)
		*height = 360;
}

/* Tells that a picture is not the GPU's. */
int
media_frame_gpu(
	const struct media_frame *frame,
	struct media_gpu_picture *gpu)
{
	(void)frame;
	(void)gpu;
	return ENOTSUP;
}

/* Scales a picture: never asked for here. */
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
	return ENOTSUP;
}

/* Frees no scaler. */
void
media_scaler_free(
	struct media_scaler *scaler)
{
	(void)scaler;
}

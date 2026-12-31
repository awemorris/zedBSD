/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for a video its container turns (the matrix of an MP4's track
 * header): the turn read from whole and fragmented files and by the push
 * parser, the matrices that are not turns, and the pictures libmedia gives
 * of a turned track (their size, aspect, planes, scaled pixels, corners and
 * the engine's status), and the pictures of the applications' decoder adapter
 * with a software decoder of its own (libavcodec's place, made here).
 *
 * Usage:
 *   media-turn-host-test DIRECTORY
 *
 * DIRECTORY holds r0.mp4, r90.mp4, r180.mp4 and r270.mp4 (a 320x180 H.264
 * picture with red at its top left, green at its top right, blue at its
 * bottom right and white at its bottom left, rotated by ffmpeg), the same
 * fragmented (f*.mp4), and a43.mp4 and b43.mp4 (samples 4:3, b43.mp4 turned
 * as r270.mp4 is).
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/media-decoder.h"
#include "userland/desktop/media-app/private.h"
#include "userland/desktop/mediafile/fragments.h"
#include "userland/desktop/mediafile/mp4-box.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The stored picture's size. */
#define TEST_WIDTH	320
#define TEST_HEIGHT	180

/* What the guard pixels past a scaled row hold. */
#define TEST_GUARD	0xdeadbeefU

/* The number of checks that failed so far; main reports it. */
static int failures;

/* One rotation ffmpeg was given (anticlockwise) and what is expected of it: the quarter turns clockwise, and the corners shown. */
struct test_rotation {
	int degrees;
	unsigned turn;
	const char *corners;
};

/* The four rotations, with the corners of the picture shown, clockwise from its top left (a channel is 1 above 200). */
static const struct test_rotation rotations[4] = {
	{ 0, 0U, "100 000 001 111" },
	{ 270, 1U, "111 100 000 001" },
	{ 180, 2U, "001 111 100 000" },
	{ 90, 3U, "000 001 111 100" },
};

/* The application's software decoder's state: whether its one picture is still to come. */
struct test_fallback {
	int waiting;
};

/* What the push parser told of its initialization segment. */
struct test_push {
	int called;
	unsigned turn;
	uint32_t width;
	uint32_t height;
};

static void check(int passed, const char *what, int degrees);
static void check_header(void);
static unsigned turn_of(unsigned version, const uint32_t *matrix, size_t payload);
static void check_container(const char *directory, const char *prefix, const struct test_rotation *rotation);
static void check_push(const char *directory, const struct test_rotation *rotation);
static int push_init(void *context, const struct media_fragments_init *init);
static int push_frame(void *context, const struct media_coded_frame *frame);
static struct media_frame *first_picture(const char *directory, const char *name);
static void check_picture(const char *directory, const struct test_rotation *rotation);
static void check_scaled(const struct media_frame *frame, int width, int height, const char *corners, int degrees);
static void corners_of(const uint32_t *pixels, size_t pitch, int width, int height, char *text);
static void check_aspect(const char *directory, const char *name, int num, int den);
static void check_turn_pixels(unsigned turn);
static void check_corners(unsigned turn);
static void check_engine(const char *directory, const struct test_rotation *rotation);
static void check_fallback(const struct test_rotation *rotation);
static void check_fallback_scaled(const struct app_frame *frame, int width, int height, const struct test_rotation *rotation);
static int fallback_load(void);
static const char *fallback_reason(void);
static int fallback_open(const struct media_track *track, void **state);
static const char *fallback_name(const void *state);
static int fallback_send(void *state, const struct media_packet *packet);
static int fallback_receive(void *state, int64_t *time_us);
static void *fallback_picture(void *state);
static size_t fallback_sound(void *state, int16_t *samples, size_t capacity, uint32_t rate);
static void fallback_flush(void *state);
static void fallback_close(void *state);
static void fallback_picture_free(void *picture);
static void fallback_picture_size(const void *picture, int *width, int *height);
static int fallback_picture_scale(const void *picture, void **scaler, uint32_t *pixels, size_t stride, int width, int height);
static void fallback_scaler_free(void *scaler);

/*
 * The software decoder the applications' adapter falls back to, in place of
 * the libavcodec add-in: it takes VP9, which libmedia has no decoder of, and
 * gives one picture, the fixtures' corners painted as stored.
 */
const struct app_decoder_ops app_avcodec_ops = {
	"fallback",
	fallback_load,
	fallback_reason,
	fallback_open,
	fallback_name,
	fallback_send,
	fallback_receive,
	fallback_picture,
	fallback_sound,
	fallback_flush,
	fallback_close,
	fallback_picture_free,
	fallback_picture_size,
	fallback_picture_scale,
	fallback_scaler_free,
	NULL,
	NULL,
	NULL
};

/*
 * Runs every check of a turned video and reports the failures.
 */
int
main(
	int argc,
	char **argv)
{
	unsigned turn;
	int index;

	/* The fixtures' directory. */
	if (argc != 2) {
		fprintf(stderr, "usage: media-turn-host-test DIRECTORY\n");
		return 2;
	}

	/* The matrices read and refused, and the pixels and corners turned. */
	check_header();
	for (turn = 0U; turn < 4U; turn++) {
		check_turn_pixels(turn);
		check_corners(turn);
	}

	/* The files of each rotation, whole, fragmented and pushed, and their pictures. */
	for (index = 0; index < 4; index++) {
		check_container(argv[1], "r", &rotations[index]);
		check_container(argv[1], "f", &rotations[index]);
		check_push(argv[1], &rotations[index]);
		check_picture(argv[1], &rotations[index]);
		check_engine(argv[1], &rotations[index]);
		check_fallback(&rotations[index]);
	}

	/* The samples' aspect is exchanged by a quarter turn. */
	check_aspect(argv[1], "a43.mp4", 4, 3);
	check_aspect(argv[1], "b43.mp4", 3, 4);

	/* Reports the outcome. */
	if (failures != 0) {
		printf("media-turn-host-test: %d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("media-turn-host-test: every check passed\n");
	return 0;
}

/* Counts and names a check that failed. */
static void
check(
	int passed,
	const char *what,
	int degrees)
{
	/* Only a failure is told. */
	if (passed)
		return;
	failures++;
	printf("FAIL %s (rotation %d)\n", what, degrees);
}

/* Checks the turn read from track headers made by hand: the four turns in both versions, and what is not a turn. */
static void
check_header(void)
{
	static const uint32_t identity[4] = { 0x00010000U, 0U, 0U, 0x00010000U };
	static const uint32_t quarter[4] = { 0U, 0x00010000U, 0xffff0000U, 0U };
	static const uint32_t half[4] = { 0xffff0000U, 0U, 0U, 0xffff0000U };
	static const uint32_t three[4] = { 0U, 0xffff0000U, 0x00010000U, 0U };
	static const uint32_t doubled[4] = { 0x00020000U, 0U, 0U, 0x00020000U };
	static const uint32_t mirrored[4] = { 0xffff0000U, 0U, 0U, 0x00010000U };
	static const uint32_t sheared[4] = { 0x00010000U, 0x00010000U, 0U, 0x00010000U };
	struct mf_box trak;
	unsigned turn;

	/* The four turns, in a version 0 and a version 1 header. */
	turn = turn_of(0U, identity, 84U);
	check(turn == 0U, "identity, version 0", 0);
	turn = turn_of(0U, quarter, 84U);
	check(turn == 1U, "quarter turn, version 0", 270);
	turn = turn_of(0U, half, 84U);
	check(turn == 2U, "half turn, version 0", 180);
	turn = turn_of(0U, three, 84U);
	check(turn == 3U, "three quarter turns, version 0", 90);
	turn = turn_of(1U, quarter, 96U);
	check(turn == 1U, "quarter turn, version 1", 270);
	turn = turn_of(1U, three, 96U);
	check(turn == 3U, "three quarter turns, version 1", 90);

	/* A scale, a mirror and a shear are not turns. */
	turn = turn_of(0U, doubled, 84U);
	check(turn == 0U, "a scale of 2 is no turn", 0);
	turn = turn_of(0U, mirrored, 84U);
	check(turn == 0U, "a mirror is no turn", 0);
	turn = turn_of(0U, sheared, 84U);
	check(turn == 0U, "a shear is no turn", 0);

	/* A header too short for its matrix, or of another version. */
	turn = turn_of(0U, quarter, 75U);
	check(turn == 0U, "a short version 0 header", 270);
	turn = turn_of(1U, quarter, 87U);
	check(turn == 0U, "a short version 1 header", 270);
	turn = turn_of(2U, quarter, 96U);
	check(turn == 0U, "a version 2 header", 270);

	/* A track without a header. */
	memset(&trak, 0, sizeof(trak));
	trak.payload = (const unsigned char *)"";
	turn = mf_mp4_track_turn(&trak);
	check(turn == 0U, "no header", 0);
}

/* Makes a track box holding one tkhd of a version and a payload's length with a matrix's a, b, c and d, and reads its turn. */
static unsigned
turn_of(
	unsigned version,
	const uint32_t *matrix,
	size_t payload)
{
	unsigned char box[8 + 96];
	struct mf_box trak;
	unsigned turn;
	size_t start;
	size_t index;
	size_t at;
	uint32_t value;

	/* The box's header: its size and type. */
	memset(box, 0, sizeof(box));
	box[3] = (unsigned char)(8U + payload);
	memcpy(box + 4, "tkhd", 4);
	box[8] = (unsigned char)version;

	/* The matrix's a, b, u, c, d: a and b are its words 0 and 1, c and d its words 3 and 4. */
	start = 40U;
	if (version == 1U)
		start = 52U;
	for (index = 0U; index < 4U; index++) {
		value = matrix[index];
		at = 8U + start + 4U * index;
		if (index >= 2U)
			at += 4U;
		box[at] = (unsigned char)(value >> 24);
		box[at + 1U] = (unsigned char)(value >> 16);
		box[at + 2U] = (unsigned char)(value >> 8);
		box[at + 3U] = (unsigned char)value;
	}

	/* The track box's payload is the header box. */
	memset(&trak, 0, sizeof(trak));
	memcpy(trak.type, "trak", 4);
	trak.payload = box;
	trak.size = 8U + payload;
	turn = mf_mp4_track_turn(&trak);
	return turn;
}

/* Checks the turn and the shown size of a file's video track. */
static void
check_container(
	const char *directory,
	const char *prefix,
	const struct test_rotation *rotation)
{
	const struct media_track *track;
	struct media_file *file;
	char path[512];
	uint32_t width;
	uint32_t height;
	unsigned index;
	unsigned count;
	int status;

	/* The file. */
	(void)snprintf(path, sizeof(path), "%s/%s%d.mp4", directory, prefix, rotation->degrees);
	status = media_file_open(path, &file);
	check(status == 0, "the file opens", rotation->degrees);
	if (status != 0)
		return;

	/* Its video track. */
	count = media_file_track_count(file);
	track = NULL;
	for (index = 0U; index < count; index++) {
		track = media_file_track(file, index);
		if (track->kind == MEDIA_TRACK_VIDEO)
			break;
		track = NULL;
	}
	check(track != NULL, "the file has a video track", rotation->degrees);
	if (track != NULL) {
		check(track->turn == rotation->turn, "the track's turn", rotation->degrees);
		check(track->width == TEST_WIDTH && track->height == TEST_HEIGHT, "the track keeps the stored size", rotation->degrees);
		media_track_shown_size(track, &width, &height);
		if ((rotation->turn & 1U) != 0U) {
			check(width == TEST_HEIGHT && height == TEST_WIDTH, "the shown size of a quarter turn", rotation->degrees);
		} else {
			check(width == TEST_WIDTH && height == TEST_HEIGHT, "the shown size", rotation->degrees);
		}
	}
	media_file_close(file);
}

/* Checks the turn the push parser reads from a fragmented file's initialization segment. */
static void
check_push(
	const char *directory,
	const struct test_rotation *rotation)
{
	struct media_fragments_callbacks callbacks;
	struct media_fragments *parser;
	struct test_push told;
	unsigned char *bytes;
	char path[512];
	FILE *stream;
	long length;
	size_t read;
	int status;

	/* The file's bytes. */
	(void)snprintf(path, sizeof(path), "%s/f%d.mp4", directory, rotation->degrees);
	stream = fopen(path, "rb");
	check(stream != NULL, "the fragmented file opens", rotation->degrees);
	if (stream == NULL)
		return;
	(void)fseek(stream, 0L, SEEK_END);
	length = ftell(stream);
	(void)fseek(stream, 0L, SEEK_SET);
	bytes = malloc((size_t)length);
	read = 0U;
	if (bytes != NULL)
		read = fread(bytes, 1U, (size_t)length, stream);
	(void)fclose(stream);

	/* Pushed through the parser. */
	memset(&told, 0, sizeof(told));
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.context = &told;
	callbacks.init = push_init;
	callbacks.frame = push_frame;
	status = media_fragments_create(&parser);
	check(status == 0 && read == (size_t)length, "the parser is made", rotation->degrees);
	if (status == 0 && read == (size_t)length) {
		status = media_fragments_append(parser, bytes, read, &callbacks);
		check(status == 0, "the bytes parse", rotation->degrees);
		check(told.called, "an initialization segment comes", rotation->degrees);
		check(told.turn == rotation->turn, "the pushed track's turn", rotation->degrees);
		check(told.width == TEST_WIDTH && told.height == TEST_HEIGHT, "the pushed track's stored size", rotation->degrees);
		media_fragments_destroy(parser);
	}
	free(bytes);
}

/* Keeps what the initialization segment says of its video track. */
static int
push_init(
	void *context,
	const struct media_fragments_init *init)
{
	struct test_push *told;
	unsigned index;

	/* The first video track. */
	told = context;
	for (index = 0U; index < init->count; index++) {
		if (init->tracks[index].info.kind != MEDIA_TRACK_VIDEO)
			continue;
		told->called = 1;
		told->turn = init->tracks[index].info.turn;
		told->width = init->tracks[index].info.width;
		told->height = init->tracks[index].info.height;
		break;
	}

	/* Succeeded: the parsing goes on. */
	return 0;
}

/* Passes over a coded frame. */
static int
push_frame(
	void *context,
	const struct media_coded_frame *frame)
{
	(void)context;
	(void)frame;

	/* Succeeded: nothing is kept. */
	return 0;
}

/* Decodes a file's first picture; NULL when it cannot be had. */
static struct media_frame *
first_picture(
	const char *directory,
	const char *name)
{
	const struct media_track *track;
	struct media_file *file;
	struct media_decoder *decoder;
	struct media_frame *frame;
	struct media_packet packet;
	char path[512];
	int64_t time_us;
	unsigned index;
	unsigned count;
	unsigned video;
	int status;

	/* The file and its video track. */
	(void)snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = media_file_open(path, &file);
	if (status != 0)
		return NULL;
	count = media_file_track_count(file);
	video = count;
	for (index = 0U; index < count; index++) {
		track = media_file_track(file, index);
		if (track->kind == MEDIA_TRACK_VIDEO) {
			video = index;
			break;
		}
	}
	if (video == count) {
		media_file_close(file);
		return NULL;
	}

	/* A decoder for it. */
	status = media_decoder_open(media_file_track(file, video), &decoder);
	if (status != 0) {
		media_file_close(file);
		return NULL;
	}

	/* The packets until a picture comes, then the end of the stream. */
	frame = NULL;
	while (frame == NULL) {
		status = media_file_read(file, &packet);
		if (status != 0)
			break;
		if (packet.track != video)
			continue;
		status = media_decoder_send(decoder, &packet);
		if (status != 0 && status != EAGAIN)
			break;
		status = media_decoder_receive(decoder, &time_us);
		if (status == 1)
			frame = media_decoder_picture(decoder);
	}
	if (frame == NULL) {
		(void)media_decoder_send(decoder, NULL);
		status = media_decoder_receive(decoder, &time_us);
		if (status == 1)
			frame = media_decoder_picture(decoder);
	}

	/* The picture outlives its decoder. */
	media_decoder_close(decoder);
	media_file_close(file);
	return frame;
}

/* Checks the size, planes and scaled pixels of a rotation's first picture. */
static void
check_picture(
	const char *directory,
	const struct test_rotation *rotation)
{
	struct media_frame_planes planes;
	struct media_frame *frame;
	struct media_scaler *scaler;
	uint32_t pixel;
	char name[64];
	int shown_width;
	int shown_height;
	int width;
	int height;
	int status;

	/* The picture. */
	(void)snprintf(name, sizeof(name), "r%d.mp4", rotation->degrees);
	frame = first_picture(directory, name);
	check(frame != NULL, "a picture is decoded", rotation->degrees);
	if (frame == NULL)
		return;

	/* Its size is the shown one. */
	shown_width = TEST_WIDTH;
	shown_height = TEST_HEIGHT;
	if ((rotation->turn & 1U) != 0U) {
		shown_width = TEST_HEIGHT;
		shown_height = TEST_WIDTH;
	}
	media_frame_size(frame, &width, &height);
	check(width == shown_width && height == shown_height, "the picture's shown size", rotation->degrees);

	/* Its planes are the stored picture's, with the turn. */
	memset(&planes, 0, sizeof(planes));
	status = media_frame_planes(frame, &planes);
	check(status == 0, "the picture has planes", rotation->degrees);
	check(planes.turn == rotation->turn, "the planes' turn", rotation->degrees);
	check(planes.width == TEST_WIDTH && planes.height == TEST_HEIGHT, "the planes' stored size", rotation->degrees);

	/* Scaled to the shown size, to half of it and to odd sizes, rows longer than the picture. */
	check_scaled(frame, shown_width, shown_height, rotation->corners, rotation->degrees);
	check_scaled(frame, shown_width / 2, shown_height / 2, rotation->corners, rotation->degrees);
	check_scaled(frame, shown_width / 2 + 1, shown_height / 2 + 1, rotation->corners, rotation->degrees);

	/* A turned picture refuses a row too short and a size too large, and writes nothing. */
	if (rotation->turn != 0U) {
		scaler = NULL;
		pixel = TEST_GUARD;
		status = media_frame_scale(frame, &scaler, &pixel, 4U, 2, 1);
		check(status == EINVAL && pixel == TEST_GUARD, "a short row is refused", rotation->degrees);
		status = media_frame_scale(frame, &scaler, &pixel, 40000U, 9000, 1);
		check(status == EINVAL && pixel == TEST_GUARD, "a large width is refused", rotation->degrees);
		media_scaler_free(scaler);
	}
	media_frame_free(&frame);
}

/* Scales a picture into rows longer than it and checks its corners and the guard past each row. */
static void
check_scaled(
	const struct media_frame *frame,
	int width,
	int height,
	const char *corners,
	int degrees)
{
	struct media_scaler *scaler;
	uint32_t *pixels;
	char text[32];
	size_t pitch;
	size_t count;
	size_t index;
	int row;
	int kept;
	int status;

	/* The rows, with seven guard pixels past each. */
	pitch = (size_t)width + 7U;
	count = pitch * (size_t)height;
	pixels = malloc(count * sizeof(pixels[0]));
	if (pixels == NULL) {
		check(0, "memory", degrees);
		return;
	}
	for (index = 0U; index < count; index++)
		pixels[index] = TEST_GUARD;

	/* The picture and what its corners hold. */
	scaler = NULL;
	status = media_frame_scale(frame, &scaler, pixels, pitch * sizeof(pixels[0]), width, height);
	check(status == 0, "the picture scales", degrees);
	if (status == 0) {
		corners_of(pixels, pitch, width, height, text);
		check(strcmp(text, corners) == 0, "the corners shown", degrees);
		if (strcmp(text, corners) != 0)
			printf("  %dx%d: %s, expected %s\n", width, height, text, corners);
	}

	/* Nothing past a row is written. */
	kept = 1;
	for (row = 0; row < height; row++) {
		for (index = (size_t)width; index < pitch; index++) {
			if (pixels[(size_t)row * pitch + index] != TEST_GUARD)
				kept = 0;
		}
	}
	check(kept, "nothing is written past a row", degrees);
	media_scaler_free(scaler);
	free(pixels);
}

/* Writes the channels above 200 of the pixels five inside each corner, clockwise from the top left. */
static void
corners_of(
	const uint32_t *pixels,
	size_t pitch,
	int width,
	int height,
	char *text)
{
	int columns[4];
	int rows[4];
	uint32_t pixel;
	int index;

	/* The four places. */
	columns[0] = 5;
	rows[0] = 5;
	columns[1] = width - 6;
	rows[1] = 5;
	columns[2] = width - 6;
	rows[2] = height - 6;
	columns[3] = 5;
	rows[3] = height - 6;

	/* The channels of each. */
	for (index = 0; index < 4; index++) {
		pixel = pixels[(size_t)rows[index] * pitch + (size_t)columns[index]];
		text[index * 4] = ((pixel >> 16) & 0xffU) > 200U ? '1' : '0';
		text[index * 4 + 1] = ((pixel >> 8) & 0xffU) > 200U ? '1' : '0';
		text[index * 4 + 2] = (pixel & 0xffU) > 200U ? '1' : '0';
		text[index * 4 + 3] = ' ';
	}
	text[15] = '\0';
}

/* Checks the aspect of a file's first picture. */
static void
check_aspect(
	const char *directory,
	const char *name,
	int num,
	int den)
{
	struct media_frame *frame;
	int aspect_num;
	int aspect_den;

	/* The picture. */
	frame = first_picture(directory, name);
	check(frame != NULL, "a picture with a 4:3 aspect is decoded", 0);
	if (frame == NULL)
		return;

	/* Its aspect. */
	media_frame_aspect(frame, &aspect_num, &aspect_den);
	check(aspect_num * den == aspect_den * num, "the aspect shown", 0);
	if (aspect_num * den != aspect_den * num)
		printf("  %s: %d:%d, expected %d:%d\n", name, aspect_num, aspect_den, num, den);
	media_frame_free(&frame);
}

/* Checks media_frame_turn_pixels against the place each pixel goes, on sizes across its blocks. */
static void
check_turn_pixels(
	unsigned turn)
{
	enum { COLUMNS = 35, ROWS = 19, PITCH = 40 };
	uint32_t source[COLUMNS * ROWS];
	uint32_t pixels[PITCH * PITCH];
	int x;
	int y;
	int to_x;
	int to_y;
	int index;
	int matched;
	int width;
	int height;

	/* Each stored pixel names its place; the guard is elsewhere. */
	for (index = 0; index < COLUMNS * ROWS; index++)
		source[index] = (uint32_t)index;
	for (index = 0; index < PITCH * PITCH; index++)
		pixels[index] = TEST_GUARD;
	media_frame_turn_pixels(source, COLUMNS, ROWS, turn, pixels, PITCH * sizeof(pixels[0]));

	/* The size shown. */
	width = COLUMNS;
	height = ROWS;
	if ((turn & 1U) != 0U) {
		width = ROWS;
		height = COLUMNS;
	}

	/* Where each stored pixel went. */
	matched = 1;
	for (y = 0; y < ROWS; y++) {
		for (x = 0; x < COLUMNS; x++) {
			to_x = x;
			to_y = y;
			if (turn == 1U) {
				to_x = ROWS - 1 - y;
				to_y = x;
			} else if (turn == 2U) {
				to_x = COLUMNS - 1 - x;
				to_y = ROWS - 1 - y;
			} else if (turn == 3U) {
				to_x = y;
				to_y = COLUMNS - 1 - x;
			}
			if (pixels[to_y * PITCH + to_x] != source[y * COLUMNS + x])
				matched = 0;
		}
	}
	check(matched, "the pixels turned", (int)turn * 90);

	/* Nothing outside the picture shown. */
	matched = 1;
	for (y = 0; y < PITCH; y++) {
		for (x = 0; x < PITCH; x++) {
			if (x < width && y < height)
				continue;
			if (pixels[y * PITCH + x] != TEST_GUARD)
				matched = 0;
		}
	}
	check(matched, "nothing turned outside the picture", (int)turn * 90);
}

/* Checks the places media_frame_corners gives for a picture inside a larger image. */
static void
check_corners(
	unsigned turn)
{
	struct media_gpu_picture gpu;
	float places[4][2];
	float stored[4][2];
	int index;
	int from;
	int matched;

	/* A window of 320x180 at 16, 8 of an image of 640x400. */
	memset(&gpu, 0, sizeof(gpu));
	gpu.image_width = 640U;
	gpu.image_height = 400U;
	gpu.x = 16U;
	gpu.y = 8U;
	gpu.width = 320U;
	gpu.height = 180U;
	gpu.turn = turn;

	/* The stored corners, clockwise from the top left. */
	stored[0][0] = 16.0f / 640.0f;
	stored[0][1] = 8.0f / 400.0f;
	stored[1][0] = 336.0f / 640.0f;
	stored[1][1] = 8.0f / 400.0f;
	stored[2][0] = 336.0f / 640.0f;
	stored[2][1] = 188.0f / 400.0f;
	stored[3][0] = 16.0f / 640.0f;
	stored[3][1] = 188.0f / 400.0f;

	/* Each corner shown reads the stored one turn places before it. */
	media_frame_corners(&gpu, places);
	matched = 1;
	for (index = 0; index < 4; index++) {
		from = (index + 4 - (int)turn) & 3;
		if (places[index][0] != stored[from][0])
			matched = 0;
		if (places[index][1] != stored[from][1])
			matched = 0;
	}
	check(matched, "the corners' places", (int)turn * 90);
}

/* Checks that the engine of a file reports the shown size and the turn, and draws the picture shown. */
static void
check_engine(
	const char *directory,
	const struct test_rotation *rotation)
{
	struct media_engine *engine;
	struct media_status status;
	struct timespec wait;
	uint32_t *pixels;
	char path[512];
	char text[32];
	double next;
	int width;
	int height;
	int round;
	int drawn;
	int error;

	/* The engine, waited for until it has opened. */
	(void)snprintf(path, sizeof(path), "%s/r%d.mp4", directory, rotation->degrees);
	error = media_engine_open(path, NULL, NULL, 0U, NULL, NULL, NULL, &engine);
	check(error == 0, "the engine opens", rotation->degrees);
	if (error != 0)
		return;
	wait.tv_sec = 0;
	wait.tv_nsec = 10000000L;
	for (round = 0; round < 1000; round++) {
		media_engine_status(engine, &status);
		if (status.state != MEDIA_OPENING)
			break;
		(void)nanosleep(&wait, NULL);
	}

	/* Its status. */
	width = TEST_WIDTH;
	height = TEST_HEIGHT;
	if ((rotation->turn & 1U) != 0U) {
		width = TEST_HEIGHT;
		height = TEST_WIDTH;
	}
	check(status.width == width && status.height == height, "the engine's shown size", rotation->degrees);
	check(status.turn == rotation->turn, "the engine's turn", rotation->degrees);

	/* The first picture it shows. */
	pixels = calloc((size_t)width * (size_t)height, sizeof(pixels[0]));
	drawn = 0;
	for (round = 0; round < 1000 && pixels != NULL && !drawn; round++) {
		drawn = media_engine_picture(engine, pixels, (size_t)width, width, height, &next) == 1;
		if (!drawn)
			(void)nanosleep(&wait, NULL);
	}
	check(drawn, "the engine gives a picture", rotation->degrees);
	if (drawn) {
		corners_of(pixels, (size_t)width, width, height, text);
		check(strcmp(text, rotation->corners) == 0, "the engine's picture is turned", rotation->degrees);
	}
	free(pixels);
	media_engine_close(engine);
}

/* Checks the size and pixels of a turned track decoded by the applications' software decoder. */
static void
check_fallback(
	const struct test_rotation *rotation)
{
	struct media_track track;
	struct media_packet packet;
	struct app_decoder *decoder;
	struct app_frame *frame;
	int64_t time_us;
	int width;
	int height;
	int shown_width;
	int shown_height;
	int status;

	/* A VP9 track, which libmedia leaves to the application's decoder. */
	memset(&track, 0, sizeof(track));
	track.kind = MEDIA_TRACK_VIDEO;
	track.codec = MEDIA_CODEC_VP9;
	track.width = TEST_WIDTH;
	track.height = TEST_HEIGHT;
	track.turn = rotation->turn;
	status = app_decoder_open(&track, &decoder);
	check(status == 0, "the application's decoder opens", rotation->degrees);
	if (status != 0)
		return;

	/* Its picture. */
	memset(&packet, 0, sizeof(packet));
	status = app_decoder_send(decoder, &packet);
	check(status == 0, "a packet is sent", rotation->degrees);
	status = app_decoder_receive(decoder, &time_us);
	frame = NULL;
	if (status == 1)
		frame = app_decoder_picture(decoder);
	check(frame != NULL, "the application's decoder gives a picture", rotation->degrees);
	app_decoder_close(decoder);
	if (frame == NULL)
		return;

	/* Its shown size and pixels, at that size and at half of it. */
	shown_width = TEST_WIDTH;
	shown_height = TEST_HEIGHT;
	if ((rotation->turn & 1U) != 0U) {
		shown_width = TEST_HEIGHT;
		shown_height = TEST_WIDTH;
	}
	app_frame_size(frame, &width, &height);
	check(width == shown_width && height == shown_height, "the software picture's shown size", rotation->degrees);
	check_fallback_scaled(frame, shown_width, shown_height, rotation);
	check_fallback_scaled(frame, shown_width / 2 + 1, shown_height / 2 + 1, rotation);
	app_frame_free(&frame);
}

/* Scales a software picture into rows longer than it and checks its corners and the guard past each row. */
static void
check_fallback_scaled(
	const struct app_frame *frame,
	int width,
	int height,
	const struct test_rotation *rotation)
{
	struct app_scaler *scaler;
	uint32_t *pixels;
	char text[32];
	size_t pitch;
	size_t index;
	int kept;
	int row;
	int status;

	/* The rows, with three guard pixels past each. */
	pitch = (size_t)width + 3U;
	pixels = malloc(pitch * (size_t)height * sizeof(pixels[0]));
	if (pixels == NULL) {
		check(0, "memory", rotation->degrees);
		return;
	}
	for (index = 0U; index < pitch * (size_t)height; index++)
		pixels[index] = TEST_GUARD;

	/* The picture and its corners. */
	scaler = NULL;
	status = app_frame_scale(frame, &scaler, pixels, pitch * sizeof(pixels[0]), width, height);
	check(status == 0, "the software picture scales", rotation->degrees);
	if (status == 0) {
		corners_of(pixels, pitch, width, height, text);
		check(strcmp(text, rotation->corners) == 0, "the software picture's corners", rotation->degrees);
		if (strcmp(text, rotation->corners) != 0)
			printf("  %dx%d: %s, expected %s\n", width, height, text, rotation->corners);
	}

	/* Nothing past a row is written. */
	kept = 1;
	for (row = 0; row < height; row++) {
		for (index = (size_t)width; index < pitch; index++) {
			if (pixels[(size_t)row * pitch + index] != TEST_GUARD)
				kept = 0;
		}
	}
	check(kept, "nothing is written past a software picture's row", rotation->degrees);
	app_scaler_free(scaler);
	free(pixels);
}

/* The software decoder needs nothing loaded. */
static int
fallback_load(void)
{
	/* Succeeded: it is ready. */
	return 0;
}

/* The software decoder refuses nothing. */
static const char *
fallback_reason(void)
{
	/* No reason to give. */
	return "";
}

/* Opens the software decoder for VP9. */
static int
fallback_open(
	const struct media_track *track,
	void **state)
{
	struct test_fallback *fallback;

	/* Only VP9. */
	if (track->codec != MEDIA_CODEC_VP9)
		return MEDIA_PROBLEM_FORMAT;

	/* Its one picture to come. */
	fallback = calloc(1U, sizeof(*fallback));
	if (fallback == NULL)
		return ENOMEM;
	fallback->waiting = 1;
	*state = fallback;

	/* Succeeded: the decoder. */
	return 0;
}

/* The software decoder's codec name. */
static const char *
fallback_name(
	const void *state)
{
	(void)state;

	/* The codec it takes. */
	return "vp9";
}

/* Takes any packet. */
static int
fallback_send(
	void *state,
	const struct media_packet *packet)
{
	(void)state;
	(void)packet;

	/* Succeeded: it is taken. */
	return 0;
}

/* Receives the one picture. */
static int
fallback_receive(
	void *state,
	int64_t *time_us)
{
	struct test_fallback *fallback;

	/* One picture at the start, then nothing. */
	fallback = state;
	if (!fallback->waiting)
		return 0;
	fallback->waiting = 0;
	*time_us = 0;

	/* Succeeded: a picture. */
	return 1;
}

/* Gives the picture, which needs nothing kept. */
static void *
fallback_picture(
	void *state)
{
	int *picture;

	(void)state;
	picture = malloc(sizeof(*picture));

	/* Succeeded: the picture, or NULL when it cannot be kept. */
	return picture;
}

/* The software decoder has no sound. */
static size_t
fallback_sound(
	void *state,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	(void)state;
	(void)samples;
	(void)capacity;
	(void)rate;

	/* Nothing. */
	return 0U;
}

/* Nothing to flush. */
static void
fallback_flush(
	void *state)
{
	(void)state;
}

/* Frees the decoder's state. */
static void
fallback_close(
	void *state)
{
	free(state);
}

/* Frees the picture. */
static void
fallback_picture_free(
	void *picture)
{
	free(picture);
}

/* The picture's stored size. */
static void
fallback_picture_size(
	const void *picture,
	int *width,
	int *height)
{
	(void)picture;
	*width = TEST_WIDTH;
	*height = TEST_HEIGHT;
}

/* Paints the stored picture's corners at a size: red top left, green top right, blue bottom right, white bottom left. */
static int
fallback_picture_scale(
	const void *picture,
	void **scaler,
	uint32_t *pixels,
	size_t stride,
	int width,
	int height)
{
	uint32_t *row;
	uint32_t colour;
	int stored_x;
	int stored_y;
	int x;
	int y;

	(void)picture;
	(void)scaler;

	/* Each pixel from the stored picture's place it covers. */
	for (y = 0; y < height; y++) {
		row = (uint32_t *)((unsigned char *)pixels + (size_t)y * stride);
		for (x = 0; x < width; x++) {
			stored_x = x * TEST_WIDTH / width;
			stored_y = y * TEST_HEIGHT / height;
			colour = 0xff000000U;
			if (stored_x < 80 && stored_y < 45)
				colour = 0xffff0000U;
			if (stored_x >= 240 && stored_y < 45)
				colour = 0xff008000U;
			if (stored_x >= 240 && stored_y >= 135)
				colour = 0xff0000ffU;
			if (stored_x < 80 && stored_y >= 135)
				colour = 0xffffffffU;
			row[x] = colour;
		}
	}

	/* Succeeded: the picture is painted. */
	return 0;
}

/* The software decoder keeps no scaler. */
static void
fallback_scaler_free(
	void *scaler)
{
	(void)scaler;
}

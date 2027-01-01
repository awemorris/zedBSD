/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The program of tests/preview-view-client-host-test.sh: the callers' side of
 * keiland-preview (client.c, view-read.c and Linux's spawn.c) asking for every
 * pixel of a picture and reading it back.
 *
 *   test real DIR      with the real helper, on the pictures in DIR
 *   test fake DIR      with the fake helper, on the inputs in DIR
 *   test missing DIR   with no helper where the program looks for one
 *
 * The three are built apart, each with the place of its helper.  Exits 0 when
 * every check holds.
 */

#include "userland/desktop/preview/client.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest path built here. */
#define TEST_PATH_MAX	4096

/* A check that reports its line and is counted when it does not hold. */
#define CHECK(condition) test_check((condition), #condition, __LINE__)

/*
 * One picture asked for and followed to its end: the reason there is none (0
 * for a view), the child's exit status, and the view.
 */
struct test_load {
	struct preview_pending pending;
	struct preview_view view;
	int error;
};

/* The checks that did not hold so far; the program's exit status tells them. */
static int test_failures;

/* The directory of the pictures or inputs, given on the command line. */
static const char *test_directory;

int main(int argc, char **argv);
static void test_real(void);
static void test_still(void);
static void test_animation(void);
static void test_refused(void);
static void test_stopped(void);
static void test_large(void);
static void test_picture(void);
static void test_fake(void);
static void test_fake_refused(const char *name, int expected);
static void test_fake_delays(void);
static void test_fake_arguments(void);
static void test_fake_sleep(void);
static void test_missing(void);
static void test_check(int holds, const char *text, int line);
static int test_begin(struct test_load *load, const char *name, int side);
static void test_follow(struct test_load *load);
static void test_load_picture(struct test_load *load, const char *name, int side);
static void test_end(struct test_load *load);
static void test_same_file(const struct preview_view *view, const char *name);
static unsigned char *test_read(const char *name, size_t *size);
static uint32_t test_pixel(const struct preview_view *view, unsigned index, int x, int y);
static int test_descriptors(void);
static void test_same_descriptors(int before);
static void test_no_child(void);
static void test_sleep_ms(long milliseconds);
static uint64_t test_clock_ms(void);

/*
 * Runs the checks of one build.
 */
int
main(
	int argc,
	char **argv)
{
	int real;
	int fake;

	/* The build's checks and the directory. */
	if (argc != 3)
		return 2;
	test_directory = argv[2];

	/* A hang is a failure, not a wait without an end. */
	(void)alarm(120U);

	/* The checks of the helper this build looks for. */
	real = strcmp(argv[1], "real");
	fake = strcmp(argv[1], "fake");
	if (real == 0) {
		test_real();
	} else if (fake == 0) {
		test_fake();
	} else {
		test_missing();
	}

	/* Reports whether every check held. */
	if (test_failures != 0) {
		fprintf(stderr, "%d check(s) did not hold\n", test_failures);
		return 1;
	}

	/* Succeeded: all held. */
	return 0;
}

/* The checks with the real helper. */
static void
test_real(void)
{
	/* Still pictures, an animation, refusals, the endings and a large picture. */
	test_still();
	test_animation();
	test_refused();
	test_stopped();
	test_large();

	/* The small picture the programs of today ask for. */
	test_picture();
}

/* Still pictures: their sizes, levels, pixels and every byte of the view. */
static void
test_still(void)
{
	struct test_load load;
	const uint32_t *pixels;
	uint32_t pixel;
	unsigned delay;
	int width;
	int height;

	/* Transparent on the left, half transparent red on the right; 64 and 4 bytes a pixel of 300x200 and 150x100. */
	test_load_picture(&load, "alpha.png", 0);
	CHECK(load.error == 0);
	CHECK(load.view.head.width == 300 && load.view.head.height == 200);
	CHECK(load.view.head.file_width == 300 && load.view.head.file_height == 200);
	CHECK(load.view.head.frames == 0U);
	CHECK(load.view.size == 300064U);
	CHECK(load.view.fd == -1);
	pixel = test_pixel(&load.view, 0U, 10, 10);
	CHECK(pixel == 0x00000000U);
	pixel = test_pixel(&load.view, 0U, 200, 100);
	CHECK(pixel == 0x80800000U);
	pixel = test_pixel(&load.view, 1U, 74, 50);
	CHECK(pixel == 0x00000000U);
	pixel = test_pixel(&load.view, 1U, 75, 50);
	CHECK(pixel == 0x80800000U);
	pixels = preview_view_pixels(&load.view, 1U, &width, &height);
	CHECK(pixels != NULL && width == 150 && height == 100);
	pixels = preview_view_pixels(&load.view, 2U, &width, &height);
	CHECK(pixels == NULL && width == 0 && height == 0);
	delay = preview_view_delay(&load.view, 0U);
	CHECK(delay == 0U);
	test_same_file(&load.view, "alpha.png.view");

	/* A look past the end reports it and keeps the view. */
	test_follow(&load);
	CHECK(load.error == EINVAL);
	CHECK(load.view.bytes != NULL && load.view.done == load.view.size);
	test_end(&load);

	/* A photograph: 1200x800, 600x400, 300x200 and 150x100. */
	test_load_picture(&load, "photo.jpg", 0);
	CHECK(load.error == 0);
	CHECK(load.view.head.width == 1200 && load.view.head.height == 800);
	CHECK(load.view.size == 5100064U);
	test_same_file(&load.view, "photo.jpg.view");
	test_end(&load);

	/* A longest side of 500: halved twice, the file's size kept. */
	test_load_picture(&load, "photo.jpg", 500);
	CHECK(load.error == 0);
	CHECK(load.view.head.width == 300 && load.view.head.height == 200);
	CHECK(load.view.head.file_width == 1200 && load.view.head.file_height == 800);
	CHECK(load.view.size == 300064U);
	test_end(&load);

	/* Interlaced PNG is read. */
	test_load_picture(&load, "interlaced.png", 0);
	CHECK(load.error == 0);
	CHECK(load.view.head.width == 301 && load.view.head.height == 203);
	test_same_file(&load.view, "interlaced.png.view");
	test_end(&load);
}

/* An animation: its frames, delays and pixels. */
static void
test_animation(void)
{
	struct test_load load;
	const uint32_t *pixels;
	uint32_t pixel;
	unsigned index;
	unsigned delay;
	int width;
	int height;

	/* Sixty frames of 640x360, 100 ms each. */
	test_load_picture(&load, "anim.gif", 0);
	CHECK(load.error == 0);
	CHECK(load.view.head.frames == 60U);
	CHECK(load.view.head.width == 640 && load.view.head.height == 360);
	CHECK(load.view.size == 55296304U);

	/* Each frame has its own square of (220,40,30) and the bar of (40,60,210). */
	for (index = 0U; index < 60U; index++) {
		delay = preview_view_delay(&load.view, index);
		CHECK(delay == 100U);
		pixel = test_pixel(&load.view, index, (int)index * 10 + 20, 120);
		CHECK(pixel == 0xffdc281eU);
		pixel = test_pixel(&load.view, index, 320, 20);
		CHECK(pixel == 0xff283cd2U);
	}

	/* No frame past the last one. */
	pixels = preview_view_pixels(&load.view, 60U, &width, &height);
	CHECK(pixels == NULL);
	delay = preview_view_delay(&load.view, 60U);
	CHECK(delay == 0U);
	test_same_file(&load.view, "anim.gif.view");
	test_end(&load);
}

/* Inputs the helper refuses and paths that are no file. */
static void
test_refused(void)
{
	static const struct {
		const char *name;
		int error;
		int status;
	} refusals[] = {
		{"words.txt", EINVAL, PREVIEW_UNKNOWN},
		{"page.pdf", EINVAL, PREVIEW_UNKNOWN},
		{"unknown-interlace.png", ENOTSUP, PREVIEW_UNSUPPORTED},
	};
	static const struct {
		const char *name;
		int error;
	} no_files[] = {
		{"folder", EINVAL},
		{"fifo", EINVAL},
		{"absent", ENOENT},
	};
	struct test_load load;
	size_t index;
	int descriptors;
	int error;

	/* What the helper does not make: no view, no memory and no descriptor left. */
	descriptors = test_descriptors();
	for (index = 0U; index < sizeof(refusals) / sizeof(refusals[0]); index++) {
		test_load_picture(&load, refusals[index].name, 0);
		CHECK(load.error == refusals[index].error);
		CHECK(load.pending.job.status == refusals[index].status);
		CHECK(load.view.bytes == NULL && load.view.fd == -1);
		test_end(&load);
	}

	/* What is no regular file fails at the start, without waiting; giving up then does nothing. */
	for (index = 0U; index < sizeof(no_files) / sizeof(no_files[0]); index++) {
		error = test_begin(&load, no_files[index].name, 0);
		CHECK(error == no_files[index].error);
		test_follow(&load);
		CHECK(load.error == EINVAL);
		test_end(&load);
	}

	/* Nothing of any of them is left open. */
	test_same_descriptors(descriptors);
	test_no_child();
}

/* Pictures given up, and many made one after another. */
static void
test_stopped(void)
{
	struct test_load load;
	uint64_t started;
	uint64_t elapsed;
	int descriptors;
	int round;
	int error;

	/* Given up while the child runs: back at once, no child and no descriptor. */
	descriptors = test_descriptors();
	error = test_begin(&load, "big12.png", 0);
	CHECK(error == 0);
	started = test_clock_ms();
	preview_picture_cancel(&load.pending);
	preview_view_release(&load.view);
	elapsed = test_clock_ms() - started;
	CHECK(elapsed < 100U);
	test_same_descriptors(descriptors);
	test_no_child();

	/* Giving up twice, and in the other order, does nothing more. */
	preview_view_release(&load.view);
	preview_picture_cancel(&load.pending);
	test_same_descriptors(descriptors);

	/* Fifty in a row leave as many descriptors as before. */
	for (round = 0; round < 50; round++) {
		test_load_picture(&load, "alpha.png", 0);
		CHECK(load.error == 0);
		test_end(&load);
	}

	/* None more. */
	test_same_descriptors(descriptors);
	test_no_child();
}

/* A picture of 12 million pixels, copied a piece at a look. */
static void
test_large(void)
{
	struct test_load load;
	unsigned delay;
	int descriptors;
	int finished;
	int looks;
	int round;
	int error;

	/* Once whole and once given up half copied. */
	descriptors = test_descriptors();
	for (round = 0; round < 2; round++) {
		error = test_begin(&load, "big12.png", 0);
		CHECK(error == 0);

		/* The child ends first, so that the looks counted after are the copy's. */
		for (;;) {
			finished = preview_poll(&load.pending.job);
			if (finished)
				break;
			test_sleep_ms(1L);
		}

		/* Half way: three looks of 8 MiB, then given up. */
		if (round == 1) {
			for (looks = 0; looks < 3; looks++) {
				finished = preview_view_follow(&load.pending, &load.view, &load.error);
				CHECK(finished == 0);
			}

			/* Copied so far, and not yet a view to read. */
			CHECK(load.view.done == 3U * PREVIEW_VIEW_STEP);
			delay = preview_view_delay(&load.view, 0U);
			CHECK(delay == 0U);
			preview_picture_cancel(&load.pending);
			preview_view_release(&load.view);
			continue;
		}

		/* The whole of it: 64964656 bytes in eight pieces of 8 MiB at most. */
		looks = 0;
		for (;;) {
			looks++;
			finished = preview_view_follow(&load.pending, &load.view, &load.error);
			if (finished)
				break;
		}
		CHECK(looks == 8);
		CHECK(load.error == 0);
		CHECK(load.view.size == 64964656U);
		CHECK(load.view.head.width == 4032 && load.view.head.height == 3024);
		test_same_file(&load.view, "big12.png.view");
		test_end(&load);
	}

	/* Nothing is left. */
	test_same_descriptors(descriptors);
	test_no_child();
}

/* preview_picture gives what the helper writes for a picture of 512x512. */
static void
test_picture(void)
{
	struct preview_request request;
	struct preview_picture picture;
	unsigned char *bytes;
	char path[TEST_PATH_MAX];
	const char *header = "P6\n300 200\n255\n";
	uint32_t expected;
	size_t size;
	size_t at;
	size_t index;
	int error;
	int differs;

	/* Asks as the programs of today do. */
	memset(&request, 0, sizeof(request));
	request.width = 512;
	request.height = 512;
	(void)snprintf(path, sizeof(path), "%s/alpha.png", test_directory);
	error = preview_picture(path, &request, &picture);
	CHECK(error == 0);
	if (error != 0)
		return;

	/* Never larger than the file; what is transparent is laid on white. */
	CHECK(picture.width == 300 && picture.height == 200);
	CHECK(picture.pixels[10U * 300U + 10U] == 0xffffffffU);
	CHECK(picture.pixels[100U * 300U + 200U] == 0xffff7f7fU);

	/* Every pixel is the helper's own output's. */
	bytes = test_read("alpha.png.ppm", &size);
	at = strlen(header);
	CHECK(size == at + 300U * 200U * 3U);
	differs = memcmp(bytes, header, at);
	CHECK(differs == 0);
	for (index = 0U; index < 300U * 200U; index++) {
		expected = 0xff000000U;
		expected |= (uint32_t)bytes[at + index * 3U] << 16;
		expected |= (uint32_t)bytes[at + index * 3U + 1U] << 8;
		expected |= (uint32_t)bytes[at + index * 3U + 2U];
		if (picture.pixels[index] != expected)
			break;
	}
	CHECK(index == 300U * 200U);

	/* The memory goes. */
	free(bytes);
	preview_picture_release(&picture);
}

/* The checks with the fake helper, which does what its input says. */
static void
test_fake(void)
{
	/* Outputs that are no view, each refused before or without its memory. */
	test_fake_refused("nothing", EPROTO);
	test_fake_refused("tiny", EPROTO);
	test_fake_refused("header", EPROTO);
	test_fake_refused("short", EPROTO);
	test_fake_refused("long", EPROTO);
	test_fake_refused("magic", EPROTO);
	test_fake_refused("size", EPROTO);
	test_fake_refused("frames", EPROTO);

	/* Delays out of range, the arguments and limits a child gets, and a child that says nothing. */
	test_fake_delays();
	test_fake_arguments();
	test_fake_sleep();
}

/* One wrong output: the error, and nothing left. */
static void
test_fake_refused(
	const char *name,
	int expected)
{
	struct test_load load;
	int descriptors;

	/* Asked and followed to its end. */
	descriptors = test_descriptors();
	test_load_picture(&load, name, 0);
	if (load.error != expected)
		fprintf(stderr, "%s: error %d\n", name, load.error);
	CHECK(load.error == expected);
	CHECK(load.view.bytes == NULL && load.view.fd == -1);
	test_end(&load);

	/* No descriptor and no child left. */
	test_same_descriptors(descriptors);
	test_no_child();
}

/* Delays the writer chose out of range are held within a view's. */
static void
test_fake_delays(void)
{
	struct test_load load;
	unsigned delay;

	/* Two frames, of 0 ms and of 2^32 - 1. */
	test_load_picture(&load, "delays", 0);
	CHECK(load.error == 0);
	delay = preview_view_delay(&load.view, 0U);
	CHECK(delay == PREVIEW_VIEW_DELAY_MIN);
	delay = preview_view_delay(&load.view, 1U);
	CHECK(delay == PREVIEW_VIEW_DELAY_MAX);
	test_end(&load);
}

/* The child's arguments and limits: the fake ends with 64 when they are not these. */
static void
test_fake_arguments(void)
{
	struct test_load load;
	struct preview_request request;
	struct preview_picture picture;
	char path[TEST_PATH_MAX];
	int error;

	/* A view with a longest side, and one with none. */
	test_load_picture(&load, "view-side", 500);
	CHECK(load.error == 0);
	CHECK(load.pending.job.limit_ms == PREVIEW_LIMIT_VIEW_MS);
	test_end(&load);
	test_load_picture(&load, "view-all", 0);
	CHECK(load.error == 0);
	test_end(&load);

	/* A small picture keeps its own arguments and limits. */
	memset(&request, 0, sizeof(request));
	request.width = 512;
	request.height = 256;
	(void)snprintf(path, sizeof(path), "%s/picture", test_directory);
	error = preview_picture(path, &request, &picture);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(picture.width == 1 && picture.height == 1);
	CHECK(picture.pixels[0] == 0xff010203U);
	preview_picture_release(&picture);
}

/* A child that says nothing is ended when its time is up. */
static void
test_fake_sleep(void)
{
	struct test_load load;
	uint64_t started;
	uint64_t elapsed;
	int descriptors;
	int error;

	/* A time of 200 ms instead of a view's own. */
	descriptors = test_descriptors();
	started = test_clock_ms();
	error = test_begin(&load, "sleep", 0);
	CHECK(error == 0);
	load.pending.job.limit_ms = 200U;
	test_follow(&load);
	elapsed = test_clock_ms() - started;
	CHECK(load.error == ETIMEDOUT);
	CHECK(elapsed >= 200U && elapsed < 400U);
	test_end(&load);

	/* Collected. */
	test_same_descriptors(descriptors);
	test_no_child();
}

/* With no helper to start, Linux's child ends with 127. */
static void
test_missing(void)
{
	struct test_load load;
	int descriptors;

	/* The start succeeds and the end reports it. */
	descriptors = test_descriptors();
	test_load_picture(&load, "alpha.png", 0);
	CHECK(load.error == EIO);
	CHECK(load.pending.job.status == 127);
	test_end(&load);
	test_same_descriptors(descriptors);
	test_no_child();
}

/* Counts and reports a check that does not hold. */
static void
test_check(
	int holds,
	const char *text,
	int line)
{
	/* Holds. */
	if (holds)
		return;

	/* Reported with its place. */
	fprintf(stderr, "line %d: %s\n", line, text);
	test_failures++;
}

/* Starts a picture of every pixel of one file of the directory; preview_picture_begin's answer. */
static int
test_begin(
	struct test_load *load,
	const char *name,
	int side)
{
	struct preview_request request;
	char path[TEST_PATH_MAX];
	int error;

	/* Nothing read yet. */
	memset(load, 0, sizeof(*load));
	preview_view_init(&load->view);

	/* Every pixel, with the longest side asked. */
	memset(&request, 0, sizeof(request));
	request.view = 1;
	request.side = side;
	(void)snprintf(path, sizeof(path), "%s/%s", test_directory, name);
	error = preview_picture_begin(path, &request, &load->pending);
	return error;
}

/* Looks every millisecond until the picture is done. */
static void
test_follow(
	struct test_load *load)
{
	int finished;

	/* A look, then a sleep. */
	for (;;) {
		finished = preview_view_follow(&load->pending, &load->view, &load->error);
		if (finished)
			break;
		test_sleep_ms(1L);
	}
}

/* Starts a picture and follows it to its end. */
static void
test_load_picture(
	struct test_load *load,
	const char *name,
	int side)
{
	int error;

	/* Started; a start that fails is the load's error. */
	error = test_begin(load, name, side);
	CHECK(error == 0);
	if (error != 0) {
		load->error = error;
		return;
	}

	/* To its end. */
	test_follow(load);
}

/* Gives up whatever a load still holds. */
static void
test_end(
	struct test_load *load)
{
	/* Both may be called at any stage. */
	preview_picture_cancel(&load->pending);
	preview_view_release(&load->view);
}

/* The view's bytes are those the helper wrote when run by itself. */
static void
test_same_file(
	const struct preview_view *view,
	const char *name)
{
	unsigned char *bytes;
	size_t size;
	int differs;

	/* Nothing to compare for a view that is not there. */
	CHECK(view->bytes != NULL);
	if (view->bytes == NULL)
		return;

	/* The same length and bytes. */
	bytes = test_read(name, &size);
	CHECK(size == view->size);
	if (size == view->size) {
		differs = memcmp(bytes, view->bytes, size);
		CHECK(differs == 0);
	}

	/* The read file goes. */
	free(bytes);
}

/* Reads a file of the directory whole; ends the program when it cannot. */
static unsigned char *
test_read(
	const char *name,
	size_t *size)
{
	unsigned char *bytes;
	char path[TEST_PATH_MAX];
	FILE *file;
	long length;
	size_t got;
	int error;

	/* The file and its length. */
	(void)snprintf(path, sizeof(path), "%s/%s", test_directory, name);
	file = fopen(path, "rb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* Its length, by its end. */
	error = fseek(file, 0L, SEEK_END);
	length = ftell(file);
	if (error != 0 || length <= 0) {
		fprintf(stderr, "%s: no length\n", path);
		exit(2);
	}

	/* Its bytes, from its start. */
	error = fseek(file, 0L, SEEK_SET);
	bytes = malloc((size_t)length);
	if (error != 0 || bytes == NULL) {
		fprintf(stderr, "%s: not read\n", path);
		exit(2);
	}

	/* All of them. */
	got = fread(bytes, 1U, (size_t)length, file);
	(void)fclose(file);
	if (got != (size_t)length) {
		fprintf(stderr, "%s: short read\n", path);
		exit(2);
	}

	/* Succeeded: the caller's bytes. */
	*size = (size_t)length;
	return bytes;
}

/* One pixel of one level or frame; 1 (no premultiplied pixel) when there is none there. */
static uint32_t
test_pixel(
	const struct preview_view *view,
	unsigned index,
	int x,
	int y)
{
	const uint32_t *pixels;
	int width;
	int height;

	/* The part, and the place within it. */
	pixels = preview_view_pixels(view, index, &width, &height);
	if (pixels == NULL || x >= width || y >= height)
		return 1U;

	/* The pixel. */
	return pixels[(size_t)y * (size_t)width + (size_t)x];
}

/* The number of descriptors this process has open (the directory's own among them). */
static int
test_descriptors(void)
{
	struct dirent *entry;
	DIR *directory;
	int count;

	/* The kernel's list of them. */
	directory = opendir("/proc/self/fd");
	if (directory == NULL) {
		perror("/proc/self/fd");
		exit(2);
	}

	/* Each name of it. */
	count = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		count++;
	}

	/* The list goes. */
	(void)closedir(directory);
	return count;
}

/* As many descriptors are open as there were before. */
static void
test_same_descriptors(
	int before)
{
	int now;

	/* Counted again. */
	now = test_descriptors();
	CHECK(now == before);
}

/* No child of this process is left, running or not collected. */
static void
test_no_child(void)
{
	pid_t child;
	int status;

	/* Nothing to wait for. */
	child = waitpid(-1, &status, WNOHANG);
	CHECK(child == -1 && errno == ECHILD);
}

/* Sleeps for a few milliseconds. */
static void
test_sleep_ms(
	long milliseconds)
{
	struct timespec step;

	/* One short sleep. */
	step.tv_sec = 0;
	step.tv_nsec = milliseconds * 1000000L;
	(void)nanosleep(&step, NULL);
}

/* The time in milliseconds (the monotonic clock). */
static uint64_t
test_clock_ms(void)
{
	struct timespec now;

	/* Monotonic. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

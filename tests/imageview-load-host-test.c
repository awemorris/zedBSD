/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of Image Viewer's loading through keiland-preview
 * (tests/imageview-load-host-test.sh): what it says of a file it cannot show,
 * that it does not wait on what is not a file, that an image read and freed
 * leaves nothing behind, and that a helper that does not answer is ended.
 * The three are built apart, each with the place of its helper.
 *
 *   test real DIR	with the real helper, on the pictures in DIR
 *   test fake DIR	with the fake helper, on inputs made in DIR
 *   test missing DIR	with no helper where the program looks for one
 */

#include "userland/desktop/imageview/imageview.h"
#include "tests/imageview-load-sync.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The longest path built here. */
#define TEST_PATH_MAX	4096

/* How many images are read and freed in a row. */
#define TEST_ROUNDS	100

/* The words Image Viewer says of a file it cannot show. */
#define WORDS_UNREADABLE	"The file cannot be read"
#define WORDS_OTHER		"This is not a PNG, JPEG or GIF image"
#define WORDS_PNG		"The PNG image is damaged"
#define WORDS_JPEG		"The JPEG image is damaged or of a kind not supported"
#define WORDS_GIF		"The GIF image is damaged"
#define WORDS_INTERLACED	"Interlaced PNG images are not supported"
#define WORDS_LARGE		"The image is too large"
#define WORDS_MEMORY		"There is not enough memory for this image"
#define WORDS_FAILED		"The image could not be read"

/* A check that reports its line and is counted when it does not hold. */
#define CHECK(condition) test_check((condition), #condition, __LINE__)

/* The eight bytes a fake input starts with, for each kind the viewer knows. */
static const unsigned char test_png_head[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
static const unsigned char test_jpeg_head[8] = { 0xff, 0xd8, 0xff, 0xe0, 0, 0, 0, 0 };
static const unsigned char test_gif_head[8] = { 'G', 'I', 'F', '8', '9', 'a', 0, 0 };

/* The checks that did not hold so far. */
static int test_failures;

/* The directory of the pictures or inputs. */
static const char *test_directory;

/* The last line the viewer logged. */
static char test_line[1024];

static void test_real(void);
static void test_fake(void);
static void test_fake_word(const unsigned char *head, const char *word, int expected, const char *words);
static void test_fake_sleep(void);
static void test_missing(void);
static void test_refused(const char *name, int expected, const char *words);
static void test_rounds(void);
static void test_expect_refused(const struct iv_image *image, int error, int expected, const char *words);
static void test_check(int holds, const char *text, int line);
static void test_path(char *path, size_t size, const char *name);
static void test_input(const unsigned char *head, const char *word, char *path, size_t size);
static int test_descriptors(void);
static void test_no_child(void);
static uint64_t test_clock_ms(void);

/*
 * Keeps the viewer's log line.
 */
void
iv_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line as it would be written. */
	va_start(arguments, format);
	(void)vsnprintf(test_line, sizeof(test_line), format, arguments);
	va_end(arguments);
}

/*
 * The monotonic clock in milliseconds.
 */
uint64_t
iv_clock(void)
{
	uint64_t now;

	/* The test's own clock. */
	now = test_clock_ms();

	/* The milliseconds. */
	return now;
}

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
	/* What is not a file that can be read: none of them is waited on. */
	test_refused("absent.png", ENOENT, WORDS_UNREADABLE);
	test_refused("locked.png", EACCES, WORDS_UNREADABLE);
	test_refused("folder", EINVAL, WORDS_UNREADABLE);
	test_refused("fifo", EINVAL, WORDS_UNREADABLE);

	/* Files of other kinds and damaged files. */
	test_refused("words.txt", EINVAL, WORDS_OTHER);
	test_refused("gif8.gif", EINVAL, WORDS_OTHER);
	test_refused("damaged.png", EINVAL, WORDS_PNG);
	test_refused("damaged.jpg", EINVAL, WORDS_JPEG);
	test_refused("damaged.gif", EINVAL, WORDS_GIF);
	test_refused("unknown-interlace.png", ENOTSUP, WORDS_INTERLACED);
	test_refused("huge-side.png", E2BIG, WORDS_LARGE);

	/* Nothing stays behind after many images. */
	test_rounds();
}

/* The refusals of each way a helper can end. */
static void
test_fake(void)
{
	/* How the helper ended says what is wrong with the file. */
	test_fake_word(test_png_head, "unknown", EINVAL, WORDS_OTHER);
	test_fake_word(test_png_head, "damaged", EINVAL, WORDS_PNG);
	test_fake_word(test_jpeg_head, "damaged", EINVAL, WORDS_JPEG);
	test_fake_word(test_gif_head, "damaged", EINVAL, WORDS_GIF);
	test_fake_word(test_png_head, "unsupported", ENOTSUP, WORDS_INTERLACED);
	test_fake_word(test_png_head, "large", E2BIG, WORDS_LARGE);
	test_fake_word(test_png_head, "memory", ENOMEM, WORDS_MEMORY);
	test_fake_word(test_png_head, "output", ENOMEM, WORDS_MEMORY);

	/* A helper that crashed, or could not be what it should. */
	test_fake_word(test_png_head, "signal", ETIMEDOUT, WORDS_FAILED);
	test_fake_word(test_png_head, "killed", ETIMEDOUT, WORDS_FAILED);
	test_fake_word(test_png_head, "usage", EIO, WORDS_FAILED);
	test_fake_word(test_png_head, "nosandbox", EIO, WORDS_FAILED);

	/* Outputs that are not what it says. */
	test_fake_word(test_png_head, "nothing", EPROTO, WORDS_FAILED);
	test_fake_word(test_jpeg_head, "garbage", EPROTO, WORDS_FAILED);

	/* One that does not answer is ended at its time. */
	test_fake_sleep();
}

/* One way of ending: the words and an error that is not 0. */
static void
test_fake_word(
	const unsigned char *head,
	const char *word,
	int expected,
	const char *words)
{
	struct iv_image image;
	char path[TEST_PATH_MAX];
	int error;

	/* The input, then the image asked for. */
	test_input(head, word, path, sizeof(path));
	error = test_image_load(&image, path, 0);
	test_expect_refused(&image, error, expected, words);
	iv_image_free(&image);
	test_no_child();
}

/* A helper that does not answer: ended when its time is up, and no child stays. */
static void
test_fake_sleep(void)
{
	struct preview_pending pending;
	struct iv_image image;
	struct timespec step;
	char path[TEST_PATH_MAX];
	uint64_t started;
	uint64_t elapsed;
	int before;
	int after;
	int error;
	int done;

	/* A time of a fifth of a second instead of the view's own. */
	before = test_descriptors();
	test_input(test_png_head, "sleep", path, sizeof(path));
	started = test_clock_ms();
	error = iv_image_begin(&image, path, 0, &pending);
	CHECK(error == 0);
	elapsed = test_clock_ms() - started;
	CHECK(elapsed < 1000U);
	pending.job.limit_ms = 200U;

	/* Followed without waiting on it. */
	for (;;) {
		done = iv_image_follow(&image, &pending);
		if (done)
			break;
		step.tv_sec = 0;
		step.tv_nsec = 1000000L;
		(void)nanosleep(&step, NULL);
	}

	/* Ended at its time, with nothing left. */
	elapsed = test_clock_ms() - started;
	CHECK(elapsed >= 200U);
	CHECK(elapsed < 2000U);
	test_expect_refused(&image, image.error, ETIMEDOUT, WORDS_FAILED);
	iv_image_free(&image);
	preview_picture_cancel(&pending);
	test_no_child();
	after = test_descriptors();
	CHECK(before == after);

	/* Given up while it runs: it is ended at once. */
	test_input(test_png_head, "sleep", path, sizeof(path));
	error = iv_image_begin(&image, path, 0, &pending);
	CHECK(error == 0);
	done = iv_image_follow(&image, &pending);
	CHECK(done == 0);
	started = test_clock_ms();
	preview_picture_cancel(&pending);
	iv_image_free(&image);
	elapsed = test_clock_ms() - started;
	CHECK(elapsed < 100U);
	test_no_child();
	after = test_descriptors();
	CHECK(before == after);
}

/* No helper to start, and no folder to make its output in. */
static void
test_missing(void)
{
	struct iv_image image;
	char path[TEST_PATH_MAX];
	int error;

	/* On Linux the child ends 127 when its program is not there. */
	test_path(path, sizeof(path), "alpha.png");
	error = test_image_load(&image, path, 0);
	test_expect_refused(&image, error, EIO, WORDS_FAILED);
	iv_image_free(&image);
	test_no_child();

	/* The start itself fails where its output cannot be made. */
	(void)setenv("XDG_RUNTIME_DIR", "/nonexistent-folder", 1);
	error = test_image_load(&image, path, 0);
	test_expect_refused(&image, error, ENOENT, WORDS_FAILED);
	iv_image_free(&image);
	test_no_child();
}

/* One file of the pictures that is refused. */
static void
test_refused(
	const char *name,
	int expected,
	const char *words)
{
	struct iv_image image;
	char path[TEST_PATH_MAX];
	int error;

	/* The image asked for. */
	test_path(path, sizeof(path), name);
	error = test_image_load(&image, path, 0);
	if (error != expected)
		fprintf(stderr, "%s: error %d (%s)\n", name, error, image.reason);
	test_expect_refused(&image, error, expected, words);
	iv_image_free(&image);
	test_no_child();
}

/* Many images read and freed: no descriptor stays (and the sanitizer sees that no memory does). */
static void
test_rounds(void)
{
	static const char *const names[] = { "alpha.png", "photo.jpg", "anim.gif" };
	struct iv_image image;
	char path[TEST_PATH_MAX];
	int before;
	int after;
	int round;
	int error;
	int found;

	/* The descriptors before; each image of the three kinds, read, logged and freed. */
	before = test_descriptors();
	for (round = 0; round < TEST_ROUNDS; round++) {
		test_path(path, sizeof(path), names[round % 3]);
		error = test_image_load(&image, path, 0);
		CHECK(error == 0);
		found = strncmp(test_line, "IMAGE path=", 11U);
		CHECK(found == 0);
		iv_image_free(&image);
		CHECK(image.level_count == 0U);
		CHECK(image.frames == NULL);
	}

	/* No descriptor stayed. */
	after = test_descriptors();
	CHECK(before == after);
}

/* A refusal: the error and the words, an empty image, and the log line. */
static void
test_expect_refused(
	const struct iv_image *image,
	int error,
	int expected,
	const char *words)
{
	int differs;

	/* The error, the same one in the image, and the words. */
	CHECK(error == expected);
	CHECK(image->error == expected);
	differs = strcmp(image->reason, words);
	if (differs != 0)
		fprintf(stderr, "said \"%s\", expected \"%s\"\n", image->reason, words);
	CHECK(differs == 0);

	/* Nothing to show, and the line the tools read. */
	CHECK(image->level_count == 0U);
	CHECK(image->width == 0);
	CHECK(image->frames == NULL);
	differs = strncmp(test_line, "IMAGE refused path=", 19U);
	CHECK(differs == 0);
}

/* Counts a check that failed. */
static void
test_check(
	int holds,
	const char *text,
	int line)
{
	/* A check that holds says nothing. */
	if (holds)
		return;

	/* One that does not is told and counted. */
	test_failures++;
	fprintf(stderr, "line %d: %s\n", line, text);
}

/* The path of a file of the directory. */
static void
test_path(
	char *path,
	size_t size,
	const char *name)
{
	(void)snprintf(path, size, "%s/%s", test_directory, name);
}

/* Makes a fake input: the kind's first bytes, then the word. */
static void
test_input(
	const unsigned char *head,
	const char *word,
	char *path,
	size_t size)
{
	FILE *file;

	/* The file, named after its word. */
	test_path(path, size, word);
	file = fopen(path, "wb");
	if (file == NULL) {
		perror(path);
		exit(2);
	}

	/* The kind's bytes and the word. */
	(void)fwrite(head, 1U, 8U, file);
	(void)fprintf(file, "%s\n", word);
	(void)fclose(file);
}

/* The number of descriptors open. */
static int
test_descriptors(void)
{
	struct dirent *entry;
	DIR *folder;
	int count;

	/* The folder of this process's descriptors. */
	folder = opendir("/proc/self/fd");
	if (folder == NULL)
		return -1;

	/* One entry for each descriptor (and the two of the folder itself). */
	count = 0;
	for (;;) {
		entry = readdir(folder);
		if (entry == NULL)
			break;
		count++;
	}

	/* The folder is done with. */
	(void)closedir(folder);

	/* The count. */
	return count;
}

/* No child of this process is left. */
static void
test_no_child(void)
{
	pid_t left;

	/* Nothing to collect and nothing running. */
	left = waitpid(-1, NULL, WNOHANG);
	CHECK(left < 0 && errno == ECHILD);
}

/* The monotonic clock in milliseconds. */
static uint64_t
test_clock_ms(void)
{
	struct timespec now;

	/* Monotonic. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* In milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

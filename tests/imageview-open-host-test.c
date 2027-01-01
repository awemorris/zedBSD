/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of opening, reading ahead and going through images in Image
 * Viewer without waiting (tests/imageview-open-host-test.sh).  Built twice:
 * as the test, which drives the viewer's view.c and load.c with its own clock
 * and the log of the viewer, and with -DOPEN_FAKE as the helper it runs,
 * which counts its starts in the file OPEN_STARTS, does not answer a file
 * whose ninth byte on says "sleep", answers one whose name ends in -N.png
 * after N milliseconds, and otherwise runs the real keiland-preview.
 *
 *   test DIR	with the pictures the script made in DIR
 */

#ifdef OPEN_FAKE

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The bytes of the input looked at: a picture's first eight, then a word. */
#define FAKE_LOOKED	13

static void fake_count(void);
static void fake_delay(void);

/*
 * Counts the start, then sleeps for good on an input that says so, or waits
 * as its name asks and becomes the real helper.
 */
int
main(
	int argc,
	char **argv)
{
	char head[FAKE_LOOKED];
	ssize_t got;
	int differs;

	(void)argc;

	/* One more helper was started. */
	fake_count();

	/* The first bytes, read without moving the input's place. */
	got = pread(0, head, sizeof(head), 0);
	if (got == (ssize_t)sizeof(head)) {
		differs = memcmp(head + 8, "sleep", 5U);
		if (differs == 0) {
			for (;;)
				(void)sleep(100U);
		}
	}

	/* Any other input is the real helper's, once the time its name asks for is over. */
	fake_delay();
	(void)execv(OPEN_REAL, argv);

	/* Succeeded only as the other program; reaching here is a failure. */
	return 127;
}

/* Adds one byte to the file of starts. */
static void
fake_count(
	void)
{
	int fd;

	/* The file grows by one byte for each helper. */
	fd = open(OPEN_STARTS, O_WRONLY | O_APPEND | O_CREAT, 0600);
	if (fd < 0)
		return;
	(void)write(fd, "s", 1U);
	(void)close(fd);
}

/* Sleeps the milliseconds the input's name ends in: -N before .png. */
static void
fake_delay(
	void)
{
	struct timespec step;
	char path[1024];
	char *dash;
	long milliseconds;
	ssize_t length;

	/* The input's own name. */
	length = readlink("/proc/self/fd/0", path, sizeof(path) - 1U);
	if (length <= 0)
		return;
	path[length] = '\0';

	/* A name without a dash waits nothing. */
	dash = strrchr(path, '-');
	if (dash == NULL || strchr(dash, '/') != NULL)
		return;

	/* The number after the dash. */
	milliseconds = strtol(dash + 1, NULL, 10);
	if (milliseconds <= 0)
		return;
	step.tv_sec = milliseconds / 1000L;
	step.tv_nsec = (milliseconds % 1000L) * 1000000L;
	(void)nanosleep(&step, NULL);
}

#else

#include "userland/desktop/imageview/imageview.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

/* The longest path built here. */
#define TEST_PATH_MAX	1024

/* How long a wait for something may take, in real milliseconds, before it is a failure. */
#define TEST_PATIENCE_MS	25000U

/* A check that reports its line and is counted when it does not hold. */
#define CHECK(condition) test_check((condition), #condition, __LINE__)

/* The checks that did not hold so far. */
static int test_failures;

/* The directory of the pictures. */
static const char *test_directory;

/* The viewer's clock, moved by the test only. */
static uint64_t test_now = 1000U;

/* The paths image.c logged as read, one line each, and how many. */
static char test_read[64][TEST_PATH_MAX];
static unsigned test_read_count;

/* The longest tick seen, in real milliseconds. */
static uint64_t test_longest_tick;

static void test_open(void);
static void test_open_other(void);
static void test_open_ignores(void);
static void test_silent_replaced(void);
static void test_silent_closed(void);
static void test_slow_words(void);
static void test_prefetch(void);
static void test_prefetch_next(void);
static void test_refused(void);
static void test_hold_next(void);
static void test_silent_next(void);
static void test_next_previous(void);
static void test_changing_ignores(void);
static void test_trash(void);
static void test_trash_grow(void);
static void test_swipe(void);
static void test_slideshow(void);
static void test_grow(void);
static void test_run(struct iv_app *app, unsigned milliseconds);
static void test_read_ahead(struct iv_app *app);
static void test_act(struct iv_app *app, enum iv_action action);
static void test_move(const char *from, const char *to);
static void test_copy_file(const char *from, const char *to);
static void test_newer_folder(struct iv_app *app);
static long test_starts(void);
static void test_check(int holds, const char *text, int line);
static void test_path(char *path, size_t size, const char *name);
static void test_wait(struct iv_app *app);
static void test_tick(struct iv_app *app);
static void test_show(struct iv_app *app, const char *name);
static int test_children(void);
static int test_descriptors(void);
static int test_current_is(const struct iv_app *app, const char *name);
static unsigned test_reads(const char *name);
static uint64_t test_real_ms(void);

/*
 * Keeps the paths of the images image.c says it read.
 */
void
iv_log(
	const char *format,
	...)
{
	va_list arguments;
	char line[2048];
	char *start;
	char *end;
	int differs;

	/* The line as it would be written. */
	va_start(arguments, format);
	(void)vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);

	/* Only a line that says an image was read is kept. */
	differs = strncmp(line, "IMAGE path=", 11U);
	if (differs != 0 || test_read_count >= 64U)
		return;

	/* Its path, up to the next field. */
	start = line + 11;
	end = strstr(start, " format=");
	if (end != NULL)
		*end = '\0';
	snprintf(test_read[test_read_count], TEST_PATH_MAX, "%s", start);
	test_read_count++;
}

/*
 * The viewer's clock: the test's.
 */
uint64_t
iv_clock(void)
{
	return test_now;
}

/*
 * The words as they are: the test reads them in English.
 */
const char *
kl_tr(
	const char *english)
{
	return english;
}

/*
 * Runs the checks.
 */
int
main(
	int argc,
	char **argv)
{
	/* The directory of the pictures. */
	if (argc != 2)
		return 2;
	test_directory = argv[1];

	/* A hang is a failure, not a wait without an end. */
	(void)alarm(150U);

	/* Each part of opening and reading ahead. */
	test_open();
	test_open_other();
	test_open_ignores();
	test_silent_replaced();
	test_silent_closed();
	test_slow_words();
	test_prefetch();
	test_prefetch_next();
	test_refused();

	/* Each part of going through images faster than they are read. */
	test_hold_next();
	test_silent_next();
	test_next_previous();
	test_changing_ignores();
	test_trash();
	test_trash_grow();
	test_swipe();
	test_slideshow();
	test_grow();

	/* The longest tick of all, and whether every check held. */
	printf("longest tick: %llu ms\n", (unsigned long long)test_longest_tick);
	if (test_failures != 0) {
		printf("%d checks failed\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	return 0;
}

/* An open returns at once, shows nothing until the image is read, then shows it at its place in the folder. */
static void
test_open(void)
{
	static struct iv_app app;
	char path[TEST_PATH_MAX];
	uint64_t started;
	uint64_t took;
	int before;
	int after;
	int children;
	int error;
	int same;

	/* A large picture: the open returns before its helper has read it. */
	before = test_descriptors();
	iv_app_init(&app, NULL, 1000, 720);
	test_path(path, sizeof(path), "seven/s3.jpg");
	started = test_real_ms();
	error = iv_app_open(&app, path);
	took = test_real_ms() - started;
	CHECK(error == 0);
	CHECK(took <= 20U);
	CHECK(app.has_image == 0);
	CHECK(app.load.use == IV_LOAD_OPEN);
	printf("open returned in %llu ms\n", (unsigned long long)took);

	/* Once read, it is shown at its place. */
	test_wait(&app);
	CHECK(app.has_image == 1);
	CHECK(app.current->error == 0);
	CHECK(app.folder.index == 2U);
	CHECK(app.folder.count == 7U);
	same = test_current_is(&app, "seven/s3.jpg");
	CHECK(same);

	/* A folder shows its first image. */
	test_path(path, sizeof(path), "a");
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	test_wait(&app);
	same = test_current_is(&app, "a/a1.png");
	CHECK(same);

	/* A folder that cannot be read leaves what is shown. */
	test_path(path, sizeof(path), "absent/x.png");
	error = iv_app_open(&app, path);
	CHECK(error != 0);
	CHECK(app.load.use == IV_LOAD_NONE);
	same = test_current_is(&app, "a/a1.png");
	CHECK(same);

	/* Nothing stays. */
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
	after = test_descriptors();
	CHECK(after == before);
}

/* Opening a file of another folder keeps the image and the folder shown until the new one is read. */
static void
test_open_other(void)
{
	static struct iv_app app;
	char a[TEST_PATH_MAX];
	char b[TEST_PATH_MAX];
	uint64_t until;
	uint64_t now;
	int same;
	int folder;
	int rounds;
	int error;

	/* One image shown, then a file of another folder asked for. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "a/a1.png");
	test_path(b, sizeof(b), "b/b1.png");
	test_path(a, sizeof(a), "a");
	error = iv_app_open(&app, b);
	CHECK(error == 0);

	/* At every tick before it is read, the image and the folder are the old ones. */
	rounds = 0;
	until = test_real_ms() + TEST_PATIENCE_MS;
	for (;;) {
		now = test_real_ms();
		if (app.load.use == IV_LOAD_NONE || now >= until)
			break;

		/* Both are A's. */
		same = test_current_is(&app, "a/a1.png");
		folder = strcmp(app.folder.directory, a);
		CHECK(same);
		CHECK(folder == 0);
		test_tick(&app);
		rounds++;
	}

	/* And once it is read, both are B's. */
	same = test_current_is(&app, "b/b1.png");
	folder = strcmp(app.folder.directory, a);
	CHECK(same);
	CHECK(folder != 0);
	CHECK(app.folder.count == 1U);
	CHECK(rounds > 0);
	iv_app_release(&app);
}

/* While a file is opened, going through the images, swiping and starting a slideshow do nothing; Close ends the opening. */
static void
test_open_ignores(void)
{
	static struct iv_app app;
	char path[TEST_PATH_MAX];
	int children;
	int error;
	int same;

	/* An opening that stays open, over an image shown. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "a/a1.png");
	test_path(path, sizeof(path), "silent/s1.png");
	error = iv_app_open(&app, path);
	CHECK(error == 0);

	/* The ways through the images do nothing. */
	iv_app_action(&app, IV_ACTION_NEXT);
	iv_app_action(&app, IV_ACTION_PREVIOUS);
	iv_app_action(&app, IV_ACTION_FIRST);
	iv_app_action(&app, IV_ACTION_LAST);
	iv_app_action(&app, IV_ACTION_SLIDESHOW);
	iv_app_action(&app, IV_ACTION_TRASH);
	iv_app_action(&app, IV_ACTION_COPY);
	CHECK(app.want_trash == 0 && app.want_copy == 0);
	app.swipe = -900.0;
	iv_app_swipe_end(&app, -3.0, 1);
	test_tick(&app);
	CHECK(app.load.use == IV_LOAD_OPEN);
	CHECK(app.folder.index == 0U);
	CHECK(app.slideshow == 0);
	same = test_current_is(&app, "a/a1.png");
	CHECK(same);

	/* Close ends the opening and shows nothing. */
	iv_app_action(&app, IV_ACTION_CLOSE);
	CHECK(app.has_image == 0);
	CHECK(app.load.use == IV_LOAD_NONE);
	children = test_children();
	CHECK(children == 0);

	/* On the empty window, Close during an opening keeps the window. */
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	iv_app_action(&app, IV_ACTION_CLOSE);
	CHECK(app.want_close == 0);
	CHECK(app.load.use == IV_LOAD_NONE);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
}

/* An opening that does not answer is given up for the next one, without leaving its helper. */
static void
test_silent_replaced(void)
{
	static struct iv_app app;
	char path[TEST_PATH_MAX];
	int before;
	int after;
	int children;
	int error;
	int same;

	/* The silent helper runs. */
	before = test_descriptors();
	iv_app_init(&app, NULL, 1000, 720);
	test_path(path, sizeof(path), "silent/s1.png");
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	test_tick(&app);
	children = test_children();
	CHECK(children == 1);

	/* Another file: the first helper goes, and the file is shown. */
	test_path(path, sizeof(path), "a/a1.png");
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	children = test_children();
	CHECK(children <= 1);
	test_wait(&app);
	same = test_current_is(&app, "a/a1.png");
	CHECK(same);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
	after = test_descriptors();
	CHECK(after == before);
}

/* Closing and releasing during an opening that does not answer return at once and leave nothing. */
static void
test_silent_closed(void)
{
	static struct iv_app app;
	char path[TEST_PATH_MAX];
	uint64_t started;
	uint64_t took;
	int before;
	int after;
	int children;
	int release;
	int error;

	/* Once by closing the image, once by releasing the viewer. */
	test_path(path, sizeof(path), "silent/s1.png");
	for (release = 0; release < 2; release++) {
		before = test_descriptors();
		iv_app_init(&app, NULL, 1000, 720);
		error = iv_app_open(&app, path);
		CHECK(error == 0);
		test_tick(&app);
		started = test_real_ms();
		if (release) {
			iv_app_release(&app);
		} else {
			iv_app_close_image(&app);
		}

		/* At once, with no helper and no descriptor left. */
		took = test_real_ms() - started;
		CHECK(took <= 100U);
		children = test_children();
		CHECK(children == 0);
		after = test_descriptors();
		CHECK(after == before);
		iv_app_release(&app);
	}
}

/* The window says it is opening once the opening has taken IV_LOADING_MS, and no sooner; the look is soon. */
static void
test_slow_words(void)
{
	static struct iv_app app;
	char path[TEST_PATH_MAX];
	uint64_t started;
	int children;
	int error;
	int due;

	/* An opening that never ends. */
	iv_app_init(&app, NULL, 1000, 720);
	test_path(path, sizeof(path), "silent/s1.png");
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	started = test_now;

	/* Before the time, nothing is said. */
	test_now = started + IV_LOADING_MS - 1U;
	app.ui_dirty = 0;
	due = iv_app_tick(&app, test_now);
	CHECK(app.load.slow == 0);
	CHECK(app.ui_dirty == 0);
	CHECK(due >= 0 && due <= IV_LOAD_LOOK_MS);

	/* At the time, the words are drawn again. */
	test_now = started + IV_LOADING_MS;
	(void)iv_app_tick(&app, test_now);
	CHECK(app.load.slow == 1);
	CHECK(app.ui_dirty == 1);

	/* A tick whose time was taken before the opening began says nothing yet. */
	error = iv_app_open(&app, path);
	CHECK(error == 0);
	(void)iv_app_tick(&app, test_now - 5U);
	CHECK(app.load.slow == 0);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* Reading ahead: one helper at a time, the next image first, then the previous one, no tick long. */
static void
test_prefetch(void)
{
	static struct iv_app app;
	enum iv_load_use uses[8];
	uint64_t until;
	uint64_t now;
	unsigned count;
	int most;
	int children;
	int started;
	int same;

	/* The middle of seven large pictures, whose two neighbours are read ahead. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seven/s4.jpg");
	test_longest_tick = 0U;
	count = 0U;
	most = 0;
	until = test_real_ms() + TEST_PATIENCE_MS;
	for (;;) {
		now = test_real_ms();
		if (now >= until)
			break;

		/* Starts the next read when there is none, and counts the helpers. */
		started = iv_app_prefetch(&app);
		if (started && count < 8U) {
			uses[count] = app.load.use;
			count++;
		}

		/* The most helpers seen at once. */
		children = test_children();
		if (children > most)
			most = children;

		/* Done when nothing is read and nothing was left to start. */
		if (app.load.use == IV_LOAD_NONE && !started)
			break;
		test_tick(&app);
	}

	/* The next first, then the previous, one at a time, with no long tick. */
	CHECK(count == 2U);
	CHECK(count == 2U && uses[0] == IV_LOAD_NEXT && uses[1] == IV_LOAD_PREVIOUS);
	CHECK(most == 1);
	CHECK(app.next != NULL && app.previous != NULL);
	CHECK(app.next != NULL && app.next->error == 0);
	same = test_current_is(&app, "seven/s4.jpg");
	CHECK(same);
	CHECK(test_longest_tick <= 30U);
	printf("longest tick while reading ahead: %llu ms\n", (unsigned long long)test_longest_tick);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* Going on while the next image is being read shows that read's image instead of reading it again. */
static void
test_prefetch_next(void)
{
	static struct iv_app app;
	unsigned reads;
	int children;
	int started;
	int same;

	/* The next image asked for while it is read: the same read goes on, to be shown. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seven/s4.jpg");
	test_read_count = 0U;
	started = iv_app_prefetch(&app);
	CHECK(started == 1);
	CHECK(app.load.use == IV_LOAD_NEXT);
	iv_app_action(&app, IV_ACTION_NEXT);
	CHECK(app.load.use == IV_LOAD_SHOW);
	CHECK(app.wanting == 1 && app.wanted == 4U);
	test_wait(&app);
	same = test_current_is(&app, "seven/s5.jpg");
	CHECK(same);
	CHECK(app.folder.index == 4U);
	CHECK(app.wanting == 0);
	CHECK(app.previous == NULL && app.next == NULL);
	reads = test_reads("seven/s5.jpg");
	CHECK(reads == 1U);

	/* With both neighbours held, going back is at once, and the one left is held as the next. */
	test_read_ahead(&app);
	CHECK(app.previous != NULL && app.next != NULL);
	iv_app_action(&app, IV_ACTION_PREVIOUS);
	same = test_current_is(&app, "seven/s4.jpg");
	CHECK(same);
	CHECK(app.folder.index == 3U);
	CHECK(app.load.use == IV_LOAD_NONE);
	CHECK(app.previous == NULL && app.next != NULL);

	/* Going on while the other neighbour is read takes the one held and ends the read. */
	started = iv_app_prefetch(&app);
	CHECK(started == 1);
	CHECK(app.load.use == IV_LOAD_PREVIOUS);
	iv_app_action(&app, IV_ACTION_NEXT);
	same = test_current_is(&app, "seven/s5.jpg");
	CHECK(same);
	CHECK(app.load.use == IV_LOAD_NONE);
	children = test_children();
	CHECK(children == 0);

	/* A place that is not a neighbour ends the read ahead and reads that image. */
	started = iv_app_prefetch(&app);
	CHECK(started == 1);
	iv_app_action(&app, IV_ACTION_LAST);
	CHECK(app.load.use == IV_LOAD_SHOW);
	test_wait(&app);
	same = test_current_is(&app, "seven/s7.jpg");
	CHECK(same);
	CHECK(app.folder.index == 6U);
	CHECK(app.load.use == IV_LOAD_NONE);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
}

/* A file that cannot be shown says why, as it was refused, and the window goes on. */
static void
test_refused(void)
{
	static struct iv_app app;
	static const struct {
		const char *name;
		const char *reason;
	} cases[] = {
		{ "refused/words.png", "This is not a PNG, JPEG or GIF image" },
		{ "refused/damaged.png", "The PNG image is damaged" },
		{ "refused/missing.png", "The file cannot be read" }
	};
	char path[TEST_PATH_MAX];
	size_t index;
	int children;
	int error;
	int same;

	/* Each file: refused at its start or by the helper, with its own words. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		iv_app_init(&app, NULL, 1000, 720);
		test_path(path, sizeof(path), cases[index].name);
		error = iv_app_open(&app, path);
		CHECK(error == 0);
		test_wait(&app);
		CHECK(app.has_image == 1);
		CHECK(app.current != NULL && app.current->error != 0);
		same = -1;
		if (app.current != NULL)
			same = strcmp(app.current->reason, cases[index].reason);
		CHECK(same == 0);
		iv_app_release(&app);
	}

	/* A refused image leaves the viewer going: the next one is shown. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "refused/damaged.png");
	iv_app_action(&app, IV_ACTION_NEXT);
	test_wait(&app);
	same = test_current_is(&app, "refused/words.png");
	CHECK(same);
	CHECK(app.current->error != 0);
	same = strcmp(app.current->reason, "This is not a PNG, JPEG or GIF image");
	CHECK(same == 0);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* Holding the next key: images are shown on the way, and the one asked for last is where it ends. */
static void
test_hold_next(void)
{
	static struct iv_app app;
	uint64_t started;
	uint64_t took;
	uint64_t longest;
	long before;
	long after;
	unsigned serial;
	unsigned shows;
	int children;
	int same;
	int press;

	/* Twelve pictures, each 100 ms to read; the next one asked for eight times, 30 ms apart. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seq/f01-100.png");
	before = test_starts();
	serial = app.image_serial;
	longest = 0U;
	for (press = 0; press < 8; press++) {
		started = test_real_ms();
		test_act(&app, IV_ACTION_NEXT);
		took = test_real_ms() - started;
		if (took > longest)
			longest = took;
		test_run(&app, 30U);
	}

	/* No press waits for a picture. */
	CHECK(longest <= 20U);

	/* Then it comes to the ninth, having shown some on the way and started fewer than it was asked. */
	test_wait(&app);
	same = test_current_is(&app, "seq/f09-100.png");
	CHECK(same);
	CHECK(app.folder.index == 8U);
	CHECK(app.wanting == 0);
	shows = app.image_serial - serial;
	CHECK(shows >= 2U);
	after = test_starts();
	CHECK(after - before < 8);
	printf("eight presses: %u images shown, %ld helpers started, longest press %llu ms\n", shows, after - before, (unsigned long long)longest);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
}

/* One that does not answer is given up after IV_LOADING_MS when another is wanted, and the words stay until it comes. */
static void
test_silent_next(void)
{
	static struct iv_app app;
	uint64_t started;
	int children;
	int same;

	/* Gone to the silent one, and on at once: it goes on being read until its time is up. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "stuck/q1.png");
	test_act(&app, IV_ACTION_NEXT);
	started = app.load.started;
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.load.place == 1U && app.wanted == 2U);
	test_now = started + IV_LOADING_MS - 1U;
	(void)iv_app_tick(&app, test_now);
	CHECK(app.load.place == 1U);
	CHECK(app.wanted_slow == 0);
	test_now = started + IV_LOADING_MS;
	app.ui_dirty = 0;
	(void)iv_app_tick(&app, test_now);
	CHECK(app.load.place == 2U);
	CHECK(app.wanted_slow == 1);
	CHECK(app.ui_dirty == 1);
	children = test_children();
	CHECK(children == 1);

	/* The one after it is shown, and the wait is over. */
	test_wait(&app);
	same = test_current_is(&app, "stuck/q3.png");
	CHECK(same);
	CHECK(app.folder.index == 2U);
	CHECK(app.wanting == 0 && app.wanted_slow == 0);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);

	/* Asked to go on after it has taken long, it gives way at once. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "stuck/q1.png");
	test_act(&app, IV_ACTION_NEXT);
	test_now += IV_LOADING_MS + 100U;
	(void)iv_app_tick(&app, test_now);
	CHECK(app.load.place == 1U && app.wanted_slow == 1);
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.load.place == 2U);
	test_wait(&app);
	same = test_current_is(&app, "stuck/q3.png");
	CHECK(same);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* Next and at once previous: the image shown stays, and no helper is left. */
static void
test_next_previous(void)
{
	static struct iv_app app;
	int children;
	int before;
	int after;
	int same;

	/* Asked on, and back before it is read. */
	before = test_descriptors();
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seq/f01-100.png");
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.wanting == 1);
	test_act(&app, IV_ACTION_PREVIOUS);
	CHECK(app.wanting == 0);
	CHECK(app.load.use == IV_LOAD_NONE);
	CHECK(app.folder.index == 0U);
	same = test_current_is(&app, "seq/f01-100.png");
	CHECK(same);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
	after = test_descriptors();
	CHECK(after == before);
}

/* While an image is on its way, what would act on the image shown does nothing. */
static void
test_changing_ignores(void)
{
	static struct iv_app app;
	int children;

	/* Trash, wallpaper, Open With and copy, asked while the next one is read. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seq/f01-100.png");
	test_act(&app, IV_ACTION_NEXT);
	test_act(&app, IV_ACTION_TRASH);
	test_act(&app, IV_ACTION_WALLPAPER);
	test_act(&app, (enum iv_action)IV_ACTION_OPEN_WITH_FIRST);
	test_act(&app, IV_ACTION_COPY);
	CHECK(app.want_trash == 0);
	CHECK(app.want_wallpaper == 0);
	CHECK(app.want_open_with == -1);
	CHECK(app.want_copy == 0);

	/* Once it is shown they act again. */
	test_wait(&app);
	test_act(&app, IV_ACTION_TRASH);
	test_act(&app, IV_ACTION_COPY);
	CHECK(app.want_trash == 1 && app.want_copy == 1);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* After the image shown goes to the trash, the one in its place comes: at once when it was read ahead. */
static void
test_trash(void)
{
	static struct iv_app app;
	int children;
	int same;

	/* The next one held: it is shown by the same call. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "trash/t1.png");
	test_read_ahead(&app);
	CHECK(app.next != NULL);
	test_move("trash/t1.png", "gone/t1.png");
	iv_app_removed(&app);
	same = test_current_is(&app, "trash/t2.png");
	CHECK(same);
	CHECK(app.folder.index == 0U && app.folder.count == 3U);
	CHECK(app.wanting == 0 && app.load.use == IV_LOAD_NONE);
	CHECK(app.departed == 0);
	children = test_children();
	CHECK(children == 0);

	/* Not read ahead: it is read, and what would act on the one that left does nothing. */
	iv_app_release(&app);
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "trash/t2.png");
	test_move("trash/t2.png", "gone/t2.png");
	iv_app_removed(&app);
	CHECK(app.wanting == 1 && app.departed == 1);
	test_act(&app, IV_ACTION_TRASH);
	CHECK(app.want_trash == 0);

	/* On and back again still wants the one in its place, not the one that left. */
	test_act(&app, IV_ACTION_NEXT);
	test_act(&app, IV_ACTION_PREVIOUS);
	CHECK(app.wanting == 1 && app.wanted == 0U);
	test_wait(&app);
	same = test_current_is(&app, "trash/t3.png");
	CHECK(same);
	CHECK(app.folder.index == 0U && app.departed == 0);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* A file added while the replacement of one moved to the trash is read: the replacement still comes. */
static void
test_trash_grow(void)
{
	static struct iv_app app;
	int children;
	int same;

	/* The first one goes; before its replacement is read, a file is added and the next asked for. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "trash2/u1.png");
	test_move("trash2/u1.png", "gone/u1.png");
	iv_app_removed(&app);
	CHECK(app.wanting == 1);
	test_copy_file("trash2/u2.png", "trash2/u4.png");
	test_newer_folder(&app);
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.wanting == 1 && app.wanted == 1U);
	CHECK(app.folder.count == 3U);
	test_wait(&app);
	same = test_current_is(&app, "trash2/u3.png");
	CHECK(same);
	CHECK(app.folder.index == 1U && app.departed == 0);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* A swipe to an image not read ahead slides the one shown back, and the next comes later. */
static void
test_swipe(void)
{
	static struct iv_app app;
	int children;
	int same;

	/* Far and fast to the left, with nothing held. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "seq/f01-100.png");
	app.swipe = -900.0;
	iv_app_swipe_end(&app, -3.0, 1);
	CHECK(app.sliding == 1);
	CHECK(app.slide_from < -899.0 && app.slide_from > -901.0);
	CHECK(app.wanting == 1);
	same = test_current_is(&app, "seq/f01-100.png");
	CHECK(same);
	test_wait(&app);
	same = test_current_is(&app, "seq/f02-100.png");
	CHECK(same);

	/* With the next one held, it comes in from the right at once. */
	test_read_ahead(&app);
	app.swipe = -900.0;
	iv_app_swipe_end(&app, -3.0, 1);
	same = test_current_is(&app, "seq/f03-100.png");
	CHECK(same);
	CHECK(app.sliding == 1 && app.slide_from > 0.0);
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* A slideshow of slow images waits while one is read, and shows each for its time from when it appears. */
static void
test_slideshow(void)
{
	static struct iv_app app;
	static const char *const names[] = { "show/m2-500.png", "show/m3-500.png", "show/m1-500.png" };
	size_t step;
	int children;
	int same;

	/* Each step, round to the first again. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "show/m1-500.png");
	test_act(&app, IV_ACTION_SLIDESHOW);
	CHECK(app.slideshow == 1);
	for (step = 0U; step < 3U; step++) {
		/* Not a moment before its time. */
		test_now = app.slideshow_due - 1U;
		(void)iv_app_tick(&app, test_now);
		CHECK(app.wanting == 0);
		test_now = app.slideshow_due;
		(void)iv_app_tick(&app, test_now);
		CHECK(app.wanting == 1);

		/* However long the read takes, the show does not go on past it. */
		test_now += 10000U;
		(void)iv_app_tick(&app, test_now);
		CHECK(app.wanting == 1 && app.load.place == app.wanted);

		/* Shown, its whole time begins. */
		test_wait(&app);
		same = test_current_is(&app, names[step]);
		CHECK(same);
		CHECK(app.slideshow_due == app.now + IV_SLIDESHOW_MS);
	}

	/* Stopped, and nothing left. */
	iv_app_release(&app);
	children = test_children();
	CHECK(children == 0);
}

/* A file added while an image is read: the next step counts in the new list, and no helper is left. */
static void
test_grow(void)
{
	static struct iv_app app;
	int children;
	int same;

	/* The next one being read when a file that sorts first appears. */
	iv_app_init(&app, NULL, 1000, 720);
	test_show(&app, "grow/g1.png");
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.wanting == 1);
	test_copy_file("grow/g1.png", "grow/a0.png");
	test_newer_folder(&app);
	test_act(&app, IV_ACTION_NEXT);
	CHECK(app.folder.count == 4U);
	CHECK(app.folder.index == 1U);
	CHECK(app.wanting == 1 && app.wanted == 2U);
	test_wait(&app);
	same = test_current_is(&app, "grow/g2-300.png");
	CHECK(same);
	CHECK(app.folder.index == 2U && app.folder.count == 4U);
	children = test_children();
	CHECK(children == 0);
	iv_app_release(&app);
}

/* Ticks for some real time, the viewer's clock going with the real one. */
static void
test_run(
	struct iv_app *app,
	unsigned milliseconds)
{
	struct timespec step;
	uint64_t started;
	uint64_t last;
	uint64_t now;

	/* Each tick until the time is over. */
	started = test_real_ms();
	last = started;
	for (;;) {
		now = test_real_ms();
		test_now += now - last;
		last = now;
		(void)iv_app_tick(app, test_now);
		if (now - started >= (uint64_t)milliseconds)
			break;

		/* The helper works meanwhile. */
		step.tv_sec = 0;
		step.tv_nsec = 2000000L;
		(void)nanosleep(&step, NULL);
	}
}

/* Reads both neighbours ahead, as an idle window would. */
static void
test_read_ahead(
	struct iv_app *app)
{
	int started;

	/* Each read started, until none is left to. */
	for (;;) {
		started = iv_app_prefetch(app);
		if (!started)
			break;
		test_wait(app);
	}
}

/* Does an action at the viewer's time, as the window's loop does. */
static void
test_act(
	struct iv_app *app,
	enum iv_action action)
{
	/* The loop sets the time of the inputs it takes. */
	app->now = test_now;
	iv_app_action(app, action);
}

/* Moves a file of the pictures to another name among them. */
static void
test_move(
	const char *from,
	const char *to)
{
	char from_path[TEST_PATH_MAX];
	char to_path[TEST_PATH_MAX];
	int error;

	/* The file leaves its folder. */
	test_path(from_path, sizeof(from_path), from);
	test_path(to_path, sizeof(to_path), to);
	error = rename(from_path, to_path);
	CHECK(error == 0);
}

/* Copies a picture to another name among them. */
static void
test_copy_file(
	const char *from,
	const char *to)
{
	char path[TEST_PATH_MAX];
	unsigned char bytes[65536];
	size_t length;
	size_t written;
	FILE *file;

	/* The whole of a small picture. */
	test_path(path, sizeof(path), from);
	file = fopen(path, "rb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(bytes, 1U, sizeof(bytes), file);
	(void)fclose(file);

	/* Written under the other name. */
	test_path(path, sizeof(path), to);
	file = fopen(path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	written = fwrite(bytes, 1U, length, file);
	CHECK(written == length);
	(void)fclose(file);
}

/* Gives the viewer's folder a later time than the one it read, as a change seconds later would. */
static void
test_newer_folder(
	struct iv_app *app)
{
	struct utimbuf times;
	int error;

	/* Ten seconds after the time read. */
	times.actime = app->folder.modified + 10;
	times.modtime = app->folder.modified + 10;
	error = utime(app->folder.directory, &times);
	CHECK(error == 0);
}

/* How many helpers have been started. */
static long
test_starts(void)
{
	struct stat status;
	int error;

	/* One byte for each. */
	error = stat(OPEN_STARTS, &status);
	if (error != 0)
		return 0;

	/* Reports them. */
	return (long)status.st_size;
}

/* Reports a check that did not hold. */
static void
test_check(
	int holds,
	const char *text,
	int line)
{
	/* A check that holds says nothing. */
	if (holds)
		return;

	/* One that does not is reported and counted. */
	printf("NG line %d: %s\n", line, text);
	test_failures++;
}

/* The path of a picture. */
static void
test_path(
	char *path,
	size_t size,
	const char *name)
{
	/* Under the directory of the pictures. */
	(void)snprintf(path, size, "%s/%s", test_directory, name);
}

/* Ticks until nothing is being read, or the patience ends. */
static void
test_wait(
	struct iv_app *app)
{
	uint64_t until;
	uint64_t now;

	/* Each tick until the read ends, within the patience. */
	until = test_real_ms() + TEST_PATIENCE_MS;
	for (;;) {
		now = test_real_ms();
		if (app->load.use == IV_LOAD_NONE || now >= until)
			break;
		test_tick(app);
	}

	/* A read still going is a failure. */
	CHECK(app->load.use == IV_LOAD_NONE);
}

/* One tick, timed, then a short real wait in which the helper works. */
static void
test_tick(
	struct iv_app *app)
{
	struct timespec step;
	uint64_t started;
	uint64_t took;

	/* The viewer's time moves on, and the tick is timed. */
	test_now += 4U;
	started = test_real_ms();
	(void)iv_app_tick(app, test_now);
	took = test_real_ms() - started;
	if (took > test_longest_tick)
		test_longest_tick = took;

	/* The helper works meanwhile. */
	step.tv_sec = 0;
	step.tv_nsec = 2000000L;
	(void)nanosleep(&step, NULL);
}

/* Opens a picture and waits until it is shown. */
static void
test_show(
	struct iv_app *app,
	const char *name)
{
	char path[TEST_PATH_MAX];
	int error;

	/* Asked for, then waited for. */
	test_path(path, sizeof(path), name);
	error = iv_app_open(app, path);
	CHECK(error == 0);
	test_wait(app);
	CHECK(app->has_image == 1);
}

/* How many processes are children of this one (running or not collected). */
static int
test_children(void)
{
	struct dirent *entry;
	char path[64];
	char line[512];
	char *after;
	char *read_line;
	DIR *stream;
	FILE *file;
	long parent;
	long self;
	char state;
	int fields;
	int count;

	/* Every process whose parent is this one. */
	count = 0;
	stream = opendir("/proc");
	if (stream == NULL)
		return -1;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		if (entry->d_name[0] < '0' || entry->d_name[0] > '9')
			continue;

		/* Its state line, when it is still there. */
		snprintf(path, sizeof(path), "/proc/%.20s/stat", entry->d_name);
		file = fopen(path, "r");
		if (file == NULL)
			continue;

		/* The state and the parent follow the name in parentheses. */
		read_line = fgets(line, sizeof(line), file);
		fclose(file);
		if (read_line == NULL)
			continue;
		after = strrchr(line, ')');
		if (after == NULL)
			continue;
		fields = sscanf(after + 1, " %c %ld", &state, &parent);
		self = (long)getpid();
		if (fields == 2 && parent == self)
			count++;
	}

	closedir(stream);

	/* Reports how many there are. */
	return count;
}

/* How many descriptors are open. */
static int
test_descriptors(void)
{
	struct dirent *entry;
	DIR *stream;
	int count;

	/* Every entry of the process's descriptor folder (the folder's own among them, the same each time). */
	count = 0;
	stream = opendir("/proc/self/fd");
	if (stream == NULL)
		return -1;
	for (;;) {
		entry = readdir(stream);
		if (entry == NULL)
			break;
		count++;
	}

	closedir(stream);

	/* Reports how many there are. */
	return count;
}

/* Whether the image shown is a picture's. */
static int
test_current_is(
	const struct iv_app *app,
	const char *name)
{
	char path[TEST_PATH_MAX];
	int differs;

	/* Nothing shown is no picture. */
	test_path(path, sizeof(path), name);
	if (app->current == NULL)
		return 0;

	/* The same path. */
	differs = strcmp(app->current->path, path);
	if (differs != 0)
		return 0;

	/* It is that picture. */
	return 1;
}

/* How many times image.c said it read a picture. */
static unsigned
test_reads(
	const char *name)
{
	char path[TEST_PATH_MAX];
	unsigned index;
	unsigned count;
	int differs;

	/* Each path kept. */
	test_path(path, sizeof(path), name);
	count = 0U;
	for (index = 0U; index < test_read_count; index++) {
		differs = strcmp(test_read[index], path);
		if (differs == 0)
			count++;
	}

	/* Reports how many were that picture's. */
	return count;
}

/* The real monotonic clock, in milliseconds. */
static uint64_t
test_real_ms(void)
{
	struct timespec now;

	/* The clock that only goes on. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	/* In milliseconds. */
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

#endif

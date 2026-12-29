/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a PDF with a password (the view's public calls, documents served on 127.0.0.1 by the shell script,
 * which also checks that no password reaches any output or file).  The documents' pages are painted red.
 *
 *   host-pdf-password HELPER PORT MODE     MODE: caller (the view on the caller's thread) or threads
 *
 * Nothing printed here may hold a password.
 */

#include "browser/browser.h"
#include "pdf/pdf-client.h"
#include "shell/shell.h"
#include "userland/desktop/portable.h"

#include <dirent.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEW_WIDTH	800
#define VIEW_HEIGHT	600
#define RED		0xff0000U
#define BULLET		"\xe2\x80\xa2"

static int failures;
static unsigned long checks;
static char console[65536];
static size_t console_length;
static const char *stack_base;
static char base[64];
static int threads;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];

#define CHECK(ok, ...) do { checks++; if (!(ok)) { failures++; printf("  FAIL %s:%d ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void
pause_ms(long milliseconds)
{
	struct timespec time;

	time.tv_sec = milliseconds / 1000;
	time.tv_nsec = (milliseconds % 1000) * 1000000L;
	nanosleep(&time, NULL);
}

static double
now_s(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static void
on_console(void *context, struct browser_view *view, int level, const char *text, size_t length)
{
	(void)context;
	(void)view;
	(void)level;
	if (console_length + length + 2 >= sizeof(console))
		return;
	memcpy(console + console_length, text, length);
	console_length += length;
	console[console_length++] = '\n';
	console[console_length] = '\0';
}

static void
on_wake(void *context)
{
	(void)context;
}

static struct browser_view *
view_new(void)
{
	static struct browser_callbacks callbacks;
	struct browser_view_options options;
	static struct browser_fonts fonts;
	struct browser_view *view;
	int error;

	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = on_console;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.threading = threads ? BROWSER_THREADING_OWN : BROWSER_THREADING_CALLER;
	options.wake = on_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("view %d\n", error);
		exit(2);
	}
	return view;
}

static void
run_for(struct browser_view *view, double seconds)
{
	double end;

	end = now_s() + seconds;
	do {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, VIEW_WIDTH * 4);
		pause_ms(10);
	} while (now_s() < end);
}

static unsigned
pixel(int x, int y)
{
	return pixels[y * VIEW_WIDTH + x] & 0xffffffU;
}

static int
painted(struct browser_view *view, const char *words)
{
	char *dump;
	size_t length;
	int found;

	dump = NULL;
	if (browser_view_dump(view, BROWSER_DUMP_PAINT, &dump, &length) != 0 || dump == NULL)
		return 0;
	found = strstr(dump, words) != NULL;
	browser_free(dump);
	return found;
}

static int
wait_painted(struct browser_view *view, const char *words)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		if (painted(view, words))
			return 1;
		run_for(view, 0.05);
	}
	return 0;
}

static int
wait_red(struct browser_view *view)
{
	double end;

	end = now_s() + 20.0;
	while (now_s() < end) {
		run_for(view, 0.05);
		if (pixel(400, 300) == RED)
			return 1;
	}
	return 0;
}

static void
load(struct browser_view *view, const char *path)
{
	char url[256];
	int error;

	snprintf(url, sizeof(url), "%s%s", base, path);
	error = browser_view_load(view, url);
	CHECK(error == 0, "load %s: %d", path, error);
}

/* A key pressed and let go. */
static void
key(struct browser_view *view, const char *name, const char *text)
{
	(void)browser_view_key(view, name, name, text, 1, 0, 0);
	(void)browser_view_key(view, name, name, NULL, 0, 0, 0);
}

/* Types the characters of a string, one key each (UTF-8). */
static void
type(struct browser_view *view, const char *text)
{
	char character[5];
	size_t at;
	size_t size;

	for (at = 0; text[at] != '\0'; at += size) {
		size = 1;
		while ((text[at + size] & 0xc0) == 0x80)
			size++;
		memcpy(character, text + at, size);
		character[size] = '\0';
		key(view, character, character);
	}
	run_for(view, 0.2);
}

static void
submit(struct browser_view *view, const char *text)
{
	type(view, text);
	key(view, "Enter", NULL);
}

/* Opens a locked document and waits for its question. */
static void
open_locked(struct browser_view *view, const char *path)
{
	load(view, path);
	CHECK(wait_painted(view, "protected"), "%s: no question", path);
}

/* Counts the bytes of the console, the dumps and the address that hold a password's marker. */
static void
expect_unseen(struct browser_view *view, const char *what)
{
	static const enum browser_dump kinds[] = { BROWSER_DUMP_DOM, BROWSER_DUMP_STYLE, BROWSER_DUMP_LAYOUT, BROWSER_DUMP_PAINT };
	const char *url;
	char *dump;
	size_t length;
	size_t index;
	int found;

	found = strstr(console, "zq-mark") != NULL;
	url = browser_view_url(view);
	found |= url != NULL && strstr(url, "zq-mark") != NULL;
	for (index = 0; index < sizeof(kinds) / sizeof(kinds[0]); index++) {
		dump = NULL;
		if (browser_view_dump(view, kinds[index], &dump, &length) == 0 && dump != NULL) {
			found |= strstr(dump, "zq-mark") != NULL;
			browser_free(dump);
		}
	}
	CHECK(!found, "%s: the password shows", what);
}

static unsigned
helpers(void)
{
	struct wb_pdf_statistics statistics;

	wb_pdf_client_statistics(&statistics);
	return statistics.children;
}

static unsigned long
spawns(void)
{
	struct wb_pdf_statistics statistics;

	wb_pdf_client_statistics(&statistics);
	return statistics.spawns;
}

static int
descriptors(void)
{
	DIR *directory;
	struct dirent *entry;
	int count;

	count = 0;
	directory = opendir("/proc/self/fd");
	if (directory == NULL)
		return -1;
	while ((entry = readdir(directory)) != NULL)
		count++;
	closedir(directory);
	return count;
}

/* Kills the helpers this process started (the children of its threads). */
static int
kill_helpers(void)
{
	char path[512];
	DIR *directory;
	struct dirent *entry;
	FILE *file;
	int child;
	int count;

	count = 0;
	directory = opendir("/proc/self/task");
	if (directory == NULL)
		return 0;
	while ((entry = readdir(directory)) != NULL) {
		if (entry->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/proc/self/task/%s/children", entry->d_name);
		file = fopen(path, "r");
		if (file == NULL)
			continue;
		while (fscanf(file, "%d", &child) == 1) {
			if (kill((pid_t)child, SIGKILL) == 0)
				count++;
		}
		fclose(file);
	}
	closedir(directory);
	return count;
}

/* The user's and the owner's passwords, a wrong one and an empty one, with both encryptions. */
static void
test_open(struct browser_view *view, const char *path, const char *user, const char *owner)
{
	char url[256];

	printf("open %s\n", path);
	open_locked(view, path);
	snprintf(url, sizeof(url), "%s%s", base, path);
	key(view, "Enter", NULL);
	run_for(view, 0.3);
	CHECK(painted(view, "protected") && !painted(view, "wrong"), "%s: an empty one", path);
	type(view, "zq-mark-nope");
	CHECK(painted(view, BULLET), "%s: no bullets", path);
	expect_unseen(view, "typed");
	key(view, "Enter", NULL);
	CHECK(wait_painted(view, "wrong"), "%s: not told wrong", path);
	CHECK(!painted(view, BULLET), "%s: the field is not emptied", path);
	expect_unseen(view, "wrong");
	CHECK(strcmp(browser_view_url(view), url) == 0, "%s: the address moved", path);
	submit(view, user);
	CHECK(wait_red(view), "%s: user's: %06x", path, pixel(400, 300));
	CHECK(!painted(view, "protected") && !painted(view, "wrong"), "%s: still asking", path);
	expect_unseen(view, "open");
	CHECK(strcmp(browser_view_url(view), url) == 0, "%s: the address moved after", path);
	open_locked(view, path);
	submit(view, owner);
	CHECK(wait_red(view), "%s: owner's: %06x", path, pixel(400, 300));
	expect_unseen(view, "owner");
}

/* A Japanese password, and the longest: a byte past 127 is left out. */
static void
test_long_and_japanese(struct browser_view *view)
{
	char password[160];
	size_t length;

	printf("japanese\n");
	open_locked(view, "/japanese.pdf");
	submit(view, "zq-mark-\xe9\x8d\xb5\xe3\x81\xae\xe3\x81\x93\xe3\x81\xa8\xe3\x81\xb0");
	CHECK(wait_red(view), "japanese: %06x", pixel(400, 300));
	expect_unseen(view, "japanese");

	printf("long\n");
	strcpy(password, "zq-mark-");
	length = strlen(password);
	memset(password + length, 'a', 119);
	password[127] = '\0';
	open_locked(view, "/long.pdf");
	submit(view, password);
	CHECK(wait_red(view), "127: %06x", pixel(400, 300));
	password[127] = 'b';
	password[128] = '\0';
	open_locked(view, "/long.pdf");
	submit(view, password);
	CHECK(wait_red(view), "128: %06x", pixel(400, 300));
	password[126] = 'b';
	password[127] = '\0';
	open_locked(view, "/long.pdf");
	submit(view, password);
	CHECK(wait_painted(view, "wrong"), "a wrong last byte");
}

/* Wrong five times: each time asked again, with no helper left and no descriptor lost. */
static void
test_wrong_often(struct browser_view *view)
{
	unsigned long started;
	int before;
	int index;

	printf("wrong often\n");
	open_locked(view, "/r6.pdf");
	run_for(view, 1.0);
	CHECK(helpers() == 0, "helpers while asking: %u", helpers());
	before = descriptors();
	for (index = 0; index < 5; index++) {
		started = spawns();
		submit(view, "zq-mark-nope");
		CHECK(wait_painted(view, "wrong"), "%d: not asked again", index);
		run_for(view, 0.5);
		CHECK(helpers() == 0, "%d: helpers %u", index, helpers());
		CHECK(spawns() == started + 1, "%d: %lu helpers started", index, spawns() - started);
	}
	CHECK(descriptors() == before, "descriptors %d from %d", descriptors(), before);
}

/* A helper killed: the password is asked again when a tile is wanted, and opens again. */
static void
test_killed(struct browser_view *view)
{
	printf("killed\n");
	open_locked(view, "/r6.pdf");
	submit(view, "zq-mark-user");
	CHECK(wait_red(view), "open: %06x", pixel(400, 300));
	run_for(view, 1.0);
	CHECK(kill_helpers() == 1, "no helper to kill");
	run_for(view, 0.5);
	(void)browser_view_scroll_to(view, 0.0, 1e7);
	CHECK(wait_painted(view, "protected"), "not asked again");
	submit(view, "zq-mark-user");
	CHECK(wait_red(view), "again: %06x", pixel(400, 300));
	expect_unseen(view, "again");
}

/* What was typed and not sent is gone after going back and forward. */
static void
test_back(struct browser_view *view)
{
	printf("back\n");
	open_locked(view, "/r6.pdf");
	type(view, "zq-mark-part");
	CHECK(painted(view, BULLET), "typed");
	load(view, "/normal");
	run_for(view, 1.0);
	CHECK(browser_view_go(view, -1) == 0, "back");
	CHECK(wait_painted(view, "protected"), "back: no question");
	run_for(view, 1.0);
	CHECK(!painted(view, BULLET), "back: the field kept what was typed");
	CHECK(browser_view_go(view, 1) == 0, "forward");
	run_for(view, 1.0);
	CHECK(browser_view_go(view, -1) == 0, "back again");
	CHECK(wait_painted(view, "protected"), "back again: no question");
	run_for(view, 1.0);
	CHECK(!painted(view, BULLET), "back again: the field kept what was typed");
}

int
main(int argc, char **argv)
{
	const char *stack = (const char *)PORTABLE_FRAME_ADDRESS();
	struct browser_view *view;
	struct wb_pdf_limits limits;
	static char helper[1024];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 4)
		return 2;
	stack_base = stack;
	snprintf(helper, sizeof(helper), "%s", argv[1]);
	snprintf(base, sizeof(base), "http://127.0.0.1:%s", argv[2]);
	threads = strcmp(argv[3], "threads") == 0;
	if (browser_threads_set(shell_threads()) != 0)
		return 2;
	wb_pdf_client_limits(&limits);
	limits.helper = helper;
	wb_pdf_client_set_limits(&limits);

	view = view_new();
	test_open(view, "/r6.pdf", "zq-mark-user", "zq-mark-owner");
	test_open(view, "/r4.pdf", "zq-mark-r4u", "zq-mark-r4o");
	test_long_and_japanese(view);
	test_wrong_often(view);
	test_killed(view);
	test_back(view);
	browser_view_destroy(view);
	printf("%s: %lu checks, %d failed\n", argv[3], checks, failures);
	return failures == 0 ? 0 : 1;
}

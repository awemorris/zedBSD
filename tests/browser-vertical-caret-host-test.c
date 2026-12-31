/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for the caret an editing host draws in lines that run up or down:
 * a bar across the line, a pixel thick, at the place between two characters.
 * The page shows one case each time F2 is pressed and names it on the console;
 * the wanted places are those Chromium draws, read from a file with a line
 * "name | x y width height" for each case.
 *
 *   browser-vertical-caret-host-test WORK_DIR WANT
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Settle duration in milliseconds, and buffer capacities. */
#define SETTLE_MS	1000.0
#define LINE_MAX_LEN	256
#define PATH_MAX_LEN	512

/* How far a side may be from Chromium's, in pixels: the glyphs' measures are rounded otherwise. */
#define SLACK		1.05f

/* The caret's color in the dump of the display list. */
#define CARET_COLOR	"#ffff0000"

/* The console line written last. */
static char said[LINE_MAX_LEN];

/* The view under test. */
static struct browser_view *view;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int create_view(void *stack_base);
static void press(const char *key);
static int read_caret(float *caret);
static int same(const float *caret, const float *want);

int
main(
	int argc,
	char **argv)
{
	char url[PATH_MAX_LEN];
	char line[LINE_MAX_LEN];
	char *bar;
	float want[4];
	float caret[4];
	FILE *file;
	void *stack_base;
	unsigned checks;
	unsigned failures;
	int differs;
	int error;
	int found;

	/* Captures the real stack frame base before entering helpers. */
	stack_base = PORTABLE_FRAME_ADDRESS();

	/* Requires the directory of the page and the wanted places. */
	if (argc < 3) {
		fprintf(stderr, "usage: browser-vertical-caret-host-test WORK_DIR WANT\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* Loads the page in a view. */
	error = browser_threads_set(browser_threads_posix());
	if (error == 0)
		error = create_view(stack_base);
	if (error == 0) {
		snprintf(url, sizeof(url), "file://%s/page.html", argv[1]);
		error = browser_view_load(view, url);
	}
	if (error != 0) {
		printf("FAIL: view (%d)\n", error);
		return 2;
	}
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);

	/* The wanted places, one line a case. */
	file = fopen(argv[2], "r");
	if (file == NULL) {
		printf("FAIL: %s\n", argv[2]);
		return 2;
	}
	checks = 0;
	failures = 0;
	while (fgets(line, sizeof(line), file) != NULL) {
		/* The case's name and its caret's place. */
		bar = strstr(line, " | ");
		if (bar == NULL || sscanf(bar + 3, "%f %f %f %f", &want[0], &want[1], &want[2], &want[3]) != 4)
			continue;
		*bar = '\0';

		/* The page goes on to the case, and its caret is drawn there. */
		said[0] = '\0';
		press("F2");
		checks++;
		differs = strcmp(said, line);
		found = read_caret(caret);
		if (differs == 0 && found == 1 && same(caret, want))
			continue;
		failures++;
		printf("FAIL %s: page [%s] carets %d at %.2f %.2f %.2f %.2f, wanted %.0f %.0f %.0f %.0f\n",
		       line, said, found, caret[0], caret[1], caret[2], caret[3], want[0], want[1], want[2], want[3]);
	}
	(void)fclose(file);
	browser_view_destroy(view);

	/* Reports summary and exit status. */
	printf("browser-vertical-caret-host-test: %s (%u of %u failed)\n", failures == 0 && checks != 0 ? "PASS" : "FAIL", failures, checks);
	if (failures != 0 || checks == 0)
		return 1;

	/* Succeeded: every caret is where it is wanted. */
	return 0;
}

/* Keeps the last console line of the page. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	/* Cut to the buffer. */
	if (length >= sizeof(said))
		length = sizeof(said) - 1;
	memcpy(said, text, length);
	said[length] = '\0';
}

/* Creates a focused headless view. */
static int
create_view(
	void *stack_base)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	int error;

	/* Names the fonts of the tree. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* The console names the case shown. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;

	/* A small window with its fetches done at once. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = 400;
	options.height = 300;
	options.fetch = BROWSER_FETCH_AT_ONCE;

	/* Creates the view and gives it the focus the caret needs. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;
	browser_view_focus(view, 1);

	/* Succeeded: the view is ready. */
	return 0;
}

/* Presses a key that has a name and writes no text. */
static void
press(
	const char *key)
{
	/* The name is also the key's code. */
	(void)browser_view_key(view, key, key, NULL, 1, 0, 0U);
	(void)browser_view_key(view, key, key, NULL, 0, 0, 0U);
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Reads the caret (x, y, width, height) out of what is painted now, and gives how many rectangles have its color. */
static int
read_caret(
	float *caret)
{
	char color[16];
	float rect[4];
	char *text;
	char *line;
	char *next;
	size_t length;
	int fields;
	int found;
	int error;

	/* The dump of the display list. */
	memset(caret, 0, 4 * sizeof(*caret));
	text = NULL;
	error = browser_view_dump(view, BROWSER_DUMP_PAINT, &text, &length);
	if (error != 0 || text == NULL)
		return 0;

	/* Each rectangle of the caret's color. */
	found = 0;
	for (line = text; line != NULL; line = next) {
		next = strchr(line, '\n');
		if (next != NULL)
			*next++ = '\0';
		fields = sscanf(line, "rect %f %f %f %f %15s", &rect[0], &rect[1], &rect[2], &rect[3], color);
		if (fields != 5 || strncmp(color, CARET_COLOR, 9) != 0)
			continue;
		memcpy(caret, rect, sizeof(rect));
		found++;
	}
	browser_free(text);

	/* How many there are. */
	return found;
}

/* Tells whether two rectangles are the same to the slack. */
static int
same(
	const float *caret,
	const float *want)
{
	int side;

	/* Each side of the rectangle. */
	for (side = 0; side < 4; side++) {
		if (caret[side] < want[side] - SLACK || caret[side] > want[side] + SLACK)
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

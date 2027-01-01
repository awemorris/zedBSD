/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the image a press would drag out of the window
 * (browser_view_request_image): an <img> under the point is given with its
 * size and its source, also through a link, scaled and of an SVG file.  What
 * covers an image, an image that is not draggable or takes no pointer, an
 * inline svg and a canvas are not.  While the mouse's button is held, an image
 * whose pointerdown or mousedown the page canceled is not either, as a map that
 * pans its pictures does.
 *
 * Run from the repository's root by tests/browser-image-drag-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page.
 * Prints one line per check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The picture of one pixel. */
#define PIXEL		"data:image/gif;base64,R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw=="

/* An SVG file of 40 by 20. */
#define VECTOR		"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='20'%3E%3Crect width='40' height='20' fill='red'/%3E%3C/svg%3E"

/* The page: one thing on each line, 40 pixels apart. */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"*{margin:0;padding:0}body{font:16px/20px monospace}"
	".row{position:absolute;left:0;height:20px;width:200px}img,canvas,svg{display:block;width:200px;height:20px}"
	".over{position:absolute;left:0;top:0;width:200px;height:20px}"
	"</style></head><body>"
	"<div class=row style=\"top:0\"><img src=\"" PIXEL "\"></div>"
	"<div class=row style=\"top:40px\"><a href=\"#x\"><img src=\"" PIXEL "\"></a></div>"
	"<div class=row style=\"top:80px;transform:translateX(300px)\"><img src=\"" PIXEL "\"></div>"
	"<div class=row style=\"top:120px\"><img src=\"" VECTOR "\"></div>"
	"<div class=row style=\"top:160px\"><img src=\"" PIXEL "\"><p class=over>a label over it</p></div>"
	"<div class=row style=\"top:200px\"><img draggable=false src=\"" PIXEL "\"></div>"
	"<div class=row style=\"top:240px\"><img style=\"pointer-events:none\" src=\"" PIXEL "\"></div>"
	"<div class=row style=\"top:280px\"><svg viewBox=\"0 0 200 20\"><text x=0 y=15>alpha beta gamma</text></svg></div>"
	"<div class=row style=\"top:320px\"><canvas id=c width=200 height=20></canvas></div>"
	"<div class=row style=\"top:360px\"><p>plain words</p></div>"
	"<div class=row style=\"top:400px\" onmousedown=\"event.preventDefault()\"><img src=\"" PIXEL "\"></div>"
	"<div class=row style=\"top:440px\" onpointerdown=\"event.preventDefault()\"><img src=\"" PIXEL "\"></div>"
	"<script>document.getElementById('c').getContext('2d').fillRect(0,0,200,20)</script>"
	"</body></html>";

/* One place, whether the button goes down there first, and whether an image is dragged from it: its size (0: none) and how its source starts. */
struct image_case {
	const char *name;
	int pressed;
	float x;
	float y;
	int width;
	int height;
	const char *source;
};

/* The places. */
static const struct image_case image_cases[] = {
	{ "an image", 0, 50.0f, 10.0f, 1, 1, "data:image/gif" },
	{ "an image in a link", 0, 50.0f, 50.0f, 1, 1, "data:image/gif" },
	{ "an image moved by a transform", 0, 350.0f, 90.0f, 1, 1, "data:image/gif" },
	{ "the place it was moved from", 0, 50.0f, 90.0f, 0, 0, "" },
	{ "an image of an SVG file", 0, 50.0f, 130.0f, 40, 20, "data:image/svg+xml" },
	{ "a label over an image", 0, 50.0f, 170.0f, 0, 0, "" },
	{ "an image that is not draggable", 0, 50.0f, 210.0f, 0, 0, "" },
	{ "an image that takes no pointer", 0, 50.0f, 250.0f, 0, 0, "" },
	{ "an inline svg", 0, 20.0f, 290.0f, 0, 0, "" },
	{ "a canvas", 0, 50.0f, 330.0f, 0, 0, "" },
	{ "a paragraph", 0, 20.0f, 370.0f, 0, 0, "" },
	{ "nothing", 0, 600.0f, 500.0f, 0, 0, "" },
	{ "a press on an image", 1, 50.0f, 10.0f, 1, 1, "data:image/gif" },
	{ "a press whose mousedown the page canceled", 1, 50.0f, 410.0f, 0, 0, "" },
	{ "the same image with no press", 0, 50.0f, 410.0f, 1, 1, "data:image/gif" },
	{ "a press whose pointerdown the page canceled", 1, 50.0f, 450.0f, 0, 0, "" }
};

/* The last answer: how many came, its error, its size and its source. */
static int answers;
static int answer_error;
static int answer_width;
static int answer_height;
static char answer_source[64];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void image_given(void *context, struct browser_view *view, int error, struct browser_image *image);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static void ask_one(struct browser_view *view, const struct image_case *one);
static int make(const char *path, void *stack_base, struct browser_view **out);

/* Keeps the answer to a request for an image. */
static void
image_given(
	void *context,
	struct browser_view *view,
	int error,
	struct browser_image *image)
{
	(void)context;
	(void)view;

	/* No image. */
	answers++;
	answer_error = error;
	answer_width = 0;
	answer_height = 0;
	answer_source[0] = '\0';
	if (error != 0 || image == NULL)
		return;

	/* The image's size and the start of its source. */
	answer_width = image->width;
	answer_height = image->height;
	snprintf(answer_source, sizeof(answer_source), "%.60s", image->url);
}

/* Lets the page's tasks run, as the program's loop does over a short time, and draws it. */
static void
turn(
	struct browser_view *view)
{
	int round;

	for (round = 0; round < 4; round++) {
		(void)browser_view_settle(view, 30, BROWSER_SETTLE_LAYOUT);
		usleep(10000);
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
	}
}

/* Runs the view's timers and draws it for a while. */
static void
wait_ms(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 20) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		usleep(20000);
	}
	turn(view);
}

/* Asks for the image at a place and checks the answer. */
static void
ask_one(
	struct browser_view *view,
	const struct image_case *one)
{
	int error;
	int wanted;
	int same;
	int ok;

	/* The press the image would be dragged from. */
	if (one->pressed) {
		(void)browser_view_pointer_move(view, one->x, one->y, 0);
		(void)browser_view_pointer_button(view, one->x, one->y, BROWSER_BUTTON_PRIMARY, 1, 0);
		turn(view);
	}

	/* One answer comes. */
	answers = 0;
	error = browser_view_request_image(view, one->x, one->y);
	turn(view);

	/* The button goes up again. */
	if (one->pressed) {
		(void)browser_view_pointer_button(view, one->x, one->y, BROWSER_BUTTON_PRIMARY, 0, 0);
		turn(view);
	}

	/* An image as the case says, or ENOENT. */
	wanted = ENOENT;
	if (one->width != 0)
		wanted = 0;
	same = strncmp(answer_source, one->source, strlen(one->source));
	ok = 0;
	if (error == 0 && answers == 1 && answer_error == wanted && answer_width == one->width && answer_height == one->height && same == 0)
		ok = 1;

	/* The result. */
	checks++;
	if (ok) {
		printf("ok: %s\n", one->name);
		return;
	}
	failures++;
	printf("FAIL: %s (error %d, answers %d, answer %d, %dx%d, \"%s\")\n", one->name, error, answers, answer_error, answer_width, answer_height, answer_source);
}

/* Makes a view of the page. */
static int
make(
	const char *path,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks, which the view keeps a copy of. */
	callbacks.image = image_given;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, out);
	if (error != 0)
		return error;
	(void)browser_view_focus(*out, 1);
	error = browser_view_load(*out, path);
	if (error != 0)
		return error;
	wait_ms(*out, 800);

	/* Succeeded: the page is shown. */
	return 0;
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char path[1024];
	FILE *page;
	size_t index;
	int error;

	/* The page. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
	snprintf(path, sizeof(path), "%s/page.html", argv[1]);
	page = fopen(path, "w");
	if (page == NULL || fwrite(page_text, 1, sizeof(page_text) - 1, page) != sizeof(page_text) - 1 || fclose(page) != 0) {
		printf("FAIL (the page)\n");
		return 1;
	}
	browser_threads_set(browser_threads_posix());
	error = make(path, __builtin_frame_address(0), &view);
	if (error != 0) {
		printf("FAIL (view %d)\n", error);
		return 1;
	}

	/* Each place. */
	for (index = 0; index < sizeof(image_cases) / sizeof(image_cases[0]); index++)
		ask_one(view, &image_cases[index]);
	browser_view_destroy(view);

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

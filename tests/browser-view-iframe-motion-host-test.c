/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check that what moves in an iframe's document reaches the drawn
 * view (libbrowser): a @keyframes animation of a color and of a transform, a
 * transition and element.animate(), each in its own page, started by the
 * frame's own timer after the page is idle, with no input and no change of the
 * page around it.  The view is drawn only when it asks (a view of its own
 * threads wakes the drawing thread, frame_wake; a view of the caller's thread
 * calls redraw), and the pictures must show the movement on its way and at its
 * end; once it ends, and on a page whose frame moves nothing, the view asks
 * for no more drawings.
 *
 *   browser-view-iframe-motion-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-view-iframe-motion-host-
 * test.sh, which builds libbrowser first and passes it a directory for its
 * pages and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include <vulkan/vulkan.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WIDTH		400U
#define HEIGHT		240U
#define PIXELS		(WIDTH * HEIGHT)
#define SHOWN_LIMIT_MS	15000.0
#define MOTION_LIMIT_MS	10000.0
#define SETTLED_MS	400.0
#define QUIET_MS	1000.0
#define VALUES		512

/* The start of the movement, after the page has settled. */
#define START_MS	600

static unsigned checks;
static unsigned failures;

/* How many times the view asked for a drawing. */
static volatile unsigned asked;

static void
check(int condition, const char *what)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", what);
	}
}

static double
now_ms(void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1000000.0;
}

static void
frame_wake(void *context)
{
	(void)context;
	__atomic_fetch_add(&asked, 1U, __ATOMIC_SEQ_CST);
}

static void
redraw(void *context, struct browser_view *view)
{
	(void)context;
	(void)view;
	__atomic_fetch_add(&asked, 1U, __ATOMIC_SEQ_CST);
}

static unsigned
asks(void)
{
	return __atomic_load_n(&asked, __ATOMIC_SEQ_CST);
}

/* A movement: its name, the frame's page, and how its picture is read (-1: not seen). */
struct motion {
	const char *name;
	const char *style;
	const char *script;
	long (*read)(const uint32_t *picture);
	long start;
	long end;
};

static uint32_t
pixel_at(const uint32_t *picture, unsigned x, unsigned y)
{
	return picture[(size_t)y * WIDTH + x] & 0xffffffU;
}

/* The color of the box. */
static long
read_color(const uint32_t *picture)
{
	uint32_t color;

	color = pixel_at(picture, 20U, 20U);
	return color == 0xffffffU ? -1 : (long)color;
}

/* Where the box's left edge is, along the middle of it. */
static long
read_left(const uint32_t *picture)
{
	unsigned x;

	for (x = 0; x < WIDTH; x++)
		if (pixel_at(picture, x, 20U) == 0x00aa00U)
			return (long)x;
	return -1;
}

/* How wide the box is, along the middle of it. */
static long
read_width(const uint32_t *picture)
{
	unsigned x;
	long count;

	count = 0;
	for (x = 0; x < WIDTH; x++)
		if (pixel_at(picture, x, 20U) == 0x00aa00U)
			count++;
	return count == 0 ? -1 : count;
}

static const struct motion motions[] = {
	{ "color @keyframes",
	  "#a{background:#ff0000} @keyframes k{from{background-color:#ff0000}to{background-color:#0000ff}} #a.go{animation:k 1s linear forwards}",
	  "a.className='go';", read_color, 0xff0000L, 0x0000ffL },
	{ "transform @keyframes",
	  "#a{background:#00aa00} @keyframes k{from{transform:translateX(0)}to{transform:translateX(200px)}} #a.go{animation:k 1s linear forwards}",
	  "a.className='go';", read_left, 0L, 200L },
	{ "transition",
	  "#a{background:#00aa00;transition:width 1s linear} #a.go{width:240px}",
	  "a.className='go';", read_width, 40L, 240L },
	{ "element.animate",
	  "#a{background:#00aa00}",
	  "a.animate([{transform:'translateX(0)'},{transform:'translateX(200px)'}],{duration:1000,fill:'forwards'});", read_left, 0L, 200L },
};

/* Writes the page and its frame's: the frame's movement (NULL: none) starts START_MS after its load. */
static int
write_pages(const char *directory, const char *name, const struct motion *motion, char *page, size_t page_length)
{
	char path[1024];
	FILE *file;

	snprintf(path, sizeof(path), "%s/%s-frame.html", directory, name);
	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff} #a{position:absolute;left:0;top:0;width:40px;height:40px}%s</style><div id=a></div>",
	    motion != NULL ? motion->style : "#a{background:#00aa00}");
	if (motion != NULL)
		fprintf(file, "<script>setTimeout(function(){var a=document.getElementById('a');%s},%d);</script>", motion->script, START_MS);
	if (fclose(file) != 0)
		return EIO;

	snprintf(page, page_length, "%s/%s.html", directory, name);
	file = fopen(page, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html><meta charset=utf-8><body style=\"margin:0;background:#fff\">"
	    "<iframe src=\"%s-frame.html\" style=\"position:absolute;left:0;top:0;width:300px;height:200px;border:0\"></iframe>", name);
	return fclose(file) == 0 ? 0 : EIO;
}

/* Draws the view as its drawing thread (own) or its caller does, and tells it was presented. */
static int
draw(struct browser_view *view, int own, uint32_t *picture)
{
	int error;

	if (own) {
		error = browser_view_render_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
		if (error == 0)
			browser_view_presented(view, 0U);
		return error;
	}
	return browser_view_draw_pixels(view, picture, WIDTH, HEIGHT, (size_t)WIDTH * sizeof(uint32_t));
}

static struct browser_view *
make_view(const struct browser_fonts *fonts, int own, const struct browser_callbacks *callbacks)
{
	struct browser_view_options options;
	struct browser_view *view;
	int error;

	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = fonts;
	options.stack_base = __builtin_frame_address(0);
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	if (own) {
		options.threading = BROWSER_THREADING_OWN;
		options.frame_wake = frame_wake;
	} else {
		options.callbacks = callbacks;
	}
	error = browser_view_create(&options, &view);
	return error == 0 ? view : NULL;
}

/*
 * Runs a page's view, drawing it when it asks, until the movement (NULL:
 * none) has been at its end for a while, then counts the drawings asked for in
 * a quiet time.
 */
static void
run_case(const struct browser_fonts *fonts, int own, const char *page, const char *name, const struct motion *motion, uint32_t *picture)
{
	static long values[VALUES];
	struct browser_callbacks callbacks;
	struct browser_view *view;
	const char *kind;
	char what[256];
	unsigned value_count;
	unsigned between;
	unsigned seen;
	unsigned drawn;
	unsigned index;
	unsigned other;
	unsigned before;
	double limit;
	double ended;
	double end;
	long value;
	long last;
	int error;

	kind = own ? "own threads" : "caller's thread";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.redraw = redraw;
	view = make_view(fonts, own, &callbacks);
	snprintf(what, sizeof(what), "%s, %s: the view is made", kind, name);
	check(view != NULL, what);
	if (view == NULL)
		return;
	error = browser_view_load(view, page);
	snprintf(what, sizeof(what), "%s, %s: the page loads", kind, name);
	check(error == 0, what);

	/* Draws when asked, until the movement has stayed at its end, or for a frame that moves nothing until quiet. */
	value_count = 0;
	drawn = 0;
	last = -1;
	ended = 0.0;
	seen = asks();
	limit = now_ms() + MOTION_LIMIT_MS;
	end = 0.0;
	while (now_ms() < limit) {
		browser_view_process(view);
		if (asks() != seen) {
			seen = asks();
			ended = now_ms();
			error = draw(view, own, picture);
			if (error == 0 && motion != NULL) {
				drawn++;
				value = motion->read(picture);
				if (value >= 0)
					last = value;
				if (value >= 0 && value_count < VALUES)
					values[value_count++] = value;
			}
		}
		if (motion != NULL && last == motion->end && end == 0.0)
			end = now_ms();
		if (motion != NULL && end != 0.0 && now_ms() - end > SETTLED_MS)
			break;
		if (motion == NULL && browser_view_url(view) != NULL && ended != 0.0 && now_ms() - ended > SETTLED_MS + START_MS)
			break;
		usleep(4000);
	}

	/* The movement was drawn on its way and at its end. */
	if (motion != NULL) {
		between = 0;
		for (index = 0; index < value_count; index++) {
			if (values[index] == motion->start || values[index] == motion->end)
				continue;
			for (other = 0; other < index; other++)
				if (values[other] == values[index])
					break;
			if (other == index)
				between++;
		}
		printf("%s, %s: %u drawings, %u values on the way, last %ld\n", kind, name, drawn, between, last);
		snprintf(what, sizeof(what), "%s, %s: the movement is drawn on its way (%u values)", kind, name, between);
		check(between >= 3U, what);
		snprintf(what, sizeof(what), "%s, %s: its end is drawn (%ld)", kind, name, last);
		check(last == motion->end, what);
	}

	/* Then the view asks for nothing. */
	before = asks();
	limit = now_ms() + QUIET_MS;
	while (now_ms() < limit) {
		browser_view_process(view);
		usleep(4000);
	}
	printf("%s, %s: %u drawings asked in the quiet time\n", kind, name, asks() - before);
	snprintf(what, sizeof(what), "%s, %s: no more drawings are asked for (%u)", kind, name, asks() - before);
	check(asks() - before <= 1U, what);
	browser_view_destroy(view);
}

int
main(int argc, char **argv)
{
	struct browser_fonts fonts;
	char page[1024];
	char name[64];
	uint32_t *picture;
	double start;
	size_t index;
	int error;
	int own;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-view-iframe-motion-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	picture = calloc(PIXELS, sizeof(uint32_t));
	if (picture == NULL) {
		printf("FAIL: no memory for the picture\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	start = now_ms();
	for (own = 1; own >= 0; own--) {
		for (index = 0; index < sizeof(motions) / sizeof(motions[0]); index++) {
			snprintf(name, sizeof(name), "motion%zu-%d", index, own);
			if (write_pages(argv[1], name, &motions[index], page, sizeof(page)) != 0) {
				printf("FAIL: the pages were not written\n");
				return 2;
			}
			run_case(&fonts, own, page, motions[index].name, &motions[index], picture);
		}
		snprintf(name, sizeof(name), "still-%d", own);
		if (write_pages(argv[1], name, NULL, page, sizeof(page)) != 0) {
			printf("FAIL: the pages were not written\n");
			return 2;
		}
		run_case(&fonts, own, page, "a still frame", NULL, picture);
	}

	free(picture);
	printf("browser-view-iframe-motion-host-test: %u checks, %u failed, %.0f ms\n", checks, failures, now_ms() - start);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

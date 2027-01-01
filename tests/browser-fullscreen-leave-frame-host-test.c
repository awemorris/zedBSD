/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the frames a view of its own threads commits when its
 * window leaves the page's full screen (libbrowser): the program gives the
 * view the window's size and tells it that the full screen ended at once,
 * and the first frame of the new size is the element that was fullscreen,
 * laid out by the page's resize listener in that size; only then does the
 * page hear of the end and is laid out without it.  The end with no new
 * size, and the end before a call the program waits in, are told at once.
 *
 *   browser-fullscreen-leave-frame-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-fullscreen-leave-frame-
 * host-test.sh, which builds libbrowser first and passes it a directory for
 * its page and data.  Prints one line per failed check and a summary.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WINDOW_WIDTH	400U
#define WINDOW_HEIGHT	300U
#define SCREEN_WIDTH	800U
#define SCREEN_HEIGHT	600U
#define FRAMES_MOST	32U
#define LIMIT_MS	20000.0

/* What a committed frame shows at the top left of the window's size. */
enum picture {
	PICTURE_OTHER,
	PICTURE_PAGE,
	PICTURE_ELEMENT,
	PICTURE_ELEMENT_CUT
};

static unsigned checks;
static unsigned failures;

/* The frames committed while recording, drawn by the thread that commits them, and the gate it waits at. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct browser_view *shown;
static enum picture frames[FRAMES_MOST];
static unsigned frame_count;
static int recording;
static int gate_asked;
static int gate_waiting;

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

/* The latest committed frame, by three of its pixels: the page is green; the element is blue with a red part 100 pixels narrower than it. */
static enum picture
picture_now(struct browser_view *view)
{
	static uint32_t pixels[WINDOW_WIDTH * WINDOW_HEIGHT];
	uint32_t left;
	uint32_t right;
	int error;

	error = browser_view_render_pixels(view, pixels, WINDOW_WIDTH, WINDOW_HEIGHT, (size_t)WINDOW_WIDTH * sizeof(uint32_t));
	if (error != 0)
		return PICTURE_OTHER;
	left = pixels[(size_t)20 * WINDOW_WIDTH + 200U] & 0xffffffU;
	right = pixels[(size_t)20 * WINDOW_WIDTH + 350U] & 0xffffffU;
	if (left == 0x008000U && right == 0x008000U)
		return PICTURE_PAGE;
	if (left == 0xff0000U && right == 0x0000ffU)
		return PICTURE_ELEMENT;
	if (left == 0xff0000U && right == 0xff0000U)
		return PICTURE_ELEMENT_CUT;
	return PICTURE_OTHER;
}

/* The view's thread committed a frame: it is noted, and the thread waits while the program queues what comes together. */
static void
frame_wake(void *context)
{
	enum picture picture;

	(void)context;
	pthread_mutex_lock(&lock);

	if (gate_asked) {
		gate_waiting = 1;
		pthread_cond_broadcast(&changed);
		while (gate_asked)
			pthread_cond_wait(&changed, &lock);
		gate_waiting = 0;
	} else if (recording) {
		picture = picture_now(shown);
		if (frame_count < FRAMES_MOST)
			frames[frame_count] = picture;
		frame_count++;
	}

	pthread_mutex_unlock(&lock);
}

/* The page asks for the full screen: the window has the screen's size at once. */
static int
fullscreen(void *context, struct browser_view *view, int on)
{
	(void)context;
	if (on) {
		(void)browser_view_resize(view, SCREEN_WIDTH, SCREEN_HEIGHT);
		browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_PAGE);
	}
	return 0;
}

/* Runs the view's work until its title is the one named: 1, or 0 when the time is out. */
static int
wait_title(struct browser_view *view, const char *title)
{
	const char *now;
	double end;

	end = now_ms() + LIMIT_MS;
	for (;;) {
		browser_view_process(view);
		now = browser_view_title(view);
		if (now != NULL && strcmp(now, title) == 0)
			return 1;
		if (now_ms() > end) {
			printf("  the title is '%s', not '%s'\n", now != NULL ? now : "(none)", title);
			return 0;
		}
		browser_view_presented(view, 0U);
		usleep(2000);
	}
}

static void
click(struct browser_view *view)
{
	(void)browser_view_pointer_move(view, 50.0f, 50.0f, 0);
	(void)browser_view_pointer_button(view, 50.0f, 50.0f, 0, 1, 0);
	(void)browser_view_pointer_button(view, 50.0f, 50.0f, 0, 0, 0);
}

/* Holds the view's thread in the frame a click brings: 1, or 0 when none came. */
static int
gate_close(struct browser_view *view)
{
	struct timespec end;
	int waiting;

	pthread_mutex_lock(&lock);

	gate_asked = 1;

	pthread_mutex_unlock(&lock);
	browser_view_presented(view, 0U);
	click(view);
	clock_gettime(CLOCK_REALTIME, &end);
	end.tv_sec += 20;
	pthread_mutex_lock(&lock);

	while (!gate_waiting) {
		if (pthread_cond_timedwait(&changed, &lock, &end) == ETIMEDOUT)
			break;
	}
	waiting = gate_waiting;
	frame_count = 0;
	recording = 1;

	pthread_mutex_unlock(&lock);
	return waiting;
}

static void
gate_open(void)
{
	pthread_mutex_lock(&lock);

	gate_asked = 0;
	pthread_cond_broadcast(&changed);

	pthread_mutex_unlock(&lock);
}

/* Runs the view's work until the frame committed last is the page: 1, or 0 when the time is out. */
static int
wait_page(struct browser_view *view)
{
	double end;
	int page;

	end = now_ms() + LIMIT_MS;
	for (;;) {
		browser_view_process(view);
		pthread_mutex_lock(&lock);

		page = frame_count > 0U && frame_count <= FRAMES_MOST && frames[frame_count - 1U] == PICTURE_PAGE;

		pthread_mutex_unlock(&lock);
		if (page)
			return 1;
		if (now_ms() > end)
			return 0;
		usleep(2000);
	}
}

/* Stops the recording and prints what was recorded; reports how many frames. */
static unsigned
recorded(const char *what)
{
	unsigned count;
	unsigned index;

	pthread_mutex_lock(&lock);

	recording = 0;
	count = frame_count;
	printf("%s:", what);
	for (index = 0; index < count && index < FRAMES_MOST; index++)
		printf(" %d", (int)frames[index]);
	printf("\n");

	pthread_mutex_unlock(&lock);
	return count;
}

static int
write_page(const char *path)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL)
		return errno;
	fprintf(file, "<!DOCTYPE html>\n<meta charset=\"utf-8\">\n<title>start</title>\n"
	    "<style>html, body { margin: 0; height: 100%%; background: #008000; overflow: hidden }\n"
	    "#v { position: absolute; left: 0; top: 0; width: 100px; height: 100px; background: #00f }\n"
	    "#p { position: absolute; left: 0; top: 0; width: 20px; height: 20px; background: #f00 }\n"
	    "#n { position: absolute; left: 0; bottom: 0; width: 20px; height: 20px; background: #f00 }</style>\n"
	    "<div id=v><div id=p></div><div id=n></div></div>\n<script>\n"
	    "var changes = 0, clicks = 0;\n"
	    "function fit() { var on = document.fullscreenElement; p.style.width = on ? innerWidth - 100 + 'px' : '20px';\n"
	    "	p.style.height = on ? '200px' : '20px'; }\n"
	    "addEventListener('resize', fit);\n"
	    "document.onfullscreenchange = function () { fit(); changes++; document.title = (document.fullscreenElement ? 'on ' : 'off ') + changes; };\n"
	    "v.onclick = function () { if (!document.fullscreenElement) v.requestFullscreen(); else {\n"
	    "	clicks++; n.style.background = clicks %% 2 ? '#ff0' : '#f0f'; } };\n</script>\n");
	if (fclose(file) != 0)
		return EIO;
	return 0;
}

int
main(int argc, char **argv)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	struct browser_view *view;
	char path[1024];
	const char *title;
	unsigned count;
	int error;

	if (argc < 2) {
		fprintf(stderr, "usage: browser-fullscreen-leave-frame-host-test BUILD_DIR\n");
		return 2;
	}
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: the engine refused the threads (%d)\n", error);
		return 2;
	}
	setenv("XDG_DATA_HOME", argv[1], 1);
	snprintf(path, sizeof(path), "%s/page.html", argv[1]);
	if (write_page(path) != 0) {
		printf("FAIL: the page was not written\n");
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.fullscreen = fullscreen;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = WINDOW_WIDTH;
	options.height = WINDOW_HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	options.threading = BROWSER_THREADING_OWN;
	options.frame_wake = frame_wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: the view is not made (%d)\n", error);
		return 2;
	}
	shown = view;
	check(browser_view_load(view, path) == 0 && wait_title(view, "start"), "the page is shown");

	/* The size and the end of the full screen together: the element in the new size, then the page. */
	click(view);
	check(wait_title(view, "on 1"), "the page enters the full screen");
	check(gate_close(view), "the view's thread is held");
	(void)browser_view_resize(view, WINDOW_WIDTH, WINDOW_HEIGHT);
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_NONE);
	gate_open();
	check(wait_title(view, "off 2"), "the page leaves the full screen, told once");
	check(wait_page(view), "the last frame is the page");
	count = recorded("with a new size");
	check(count >= 2U && frames[0] == PICTURE_ELEMENT, "the first frame is the element in the window's size");

	/* The end alone: no frame of the element before it. */
	click(view);
	check(wait_title(view, "on 3"), "the page enters the full screen again");
	check(gate_close(view), "the view's thread is held again");
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_NONE);
	gate_open();
	check(wait_title(view, "off 4"), "the page leaves the full screen with no new size");
	check(wait_page(view), "the last frame is the page again");
	count = recorded("without a new size");
	check(count >= 1U && frames[0] == PICTURE_PAGE, "the first frame is the page");

	/* A call the program waits in, after both: the page has heard when it answers. */
	(void)browser_view_resize(view, WINDOW_WIDTH, WINDOW_HEIGHT);
	click(view);
	check(wait_title(view, "on 5"), "the page enters the full screen a third time");
	(void)browser_view_resize(view, WINDOW_WIDTH, WINDOW_HEIGHT);
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_NONE);
	error = browser_view_settle(view, 2000.0, 0U);
	title = browser_view_title(view);
	check(error == 0 && title != NULL && strcmp(title, "off 6") == 0, "a settle after both answers with the page out of the full screen");
	check(picture_now(view) == PICTURE_PAGE, "the page is shown then");

	/* The end of the view while the page has yet to hear. */
	click(view);
	check(wait_title(view, "on 7"), "the page enters the full screen a last time");
	(void)browser_view_resize(view, WINDOW_WIDTH, WINDOW_HEIGHT);
	browser_view_set_fullscreen(view, BROWSER_FULLSCREEN_NONE);
	browser_view_destroy(view);

	printf("browser-fullscreen-leave-frame-host-test: %u checks, %u failed\n", checks, failures);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

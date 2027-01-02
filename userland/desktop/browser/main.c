/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * browser: the Web browser of the zedBSD desktop.
 *
 *   browser [--display=NAME] [--width=N] [--height=N] [--ca-file=PEM] [--no-gpu] [--no-video-layer] [URL]
 *   browser --dump=dom|style|layout|paint [--width=N] [--height=N] [--font=PATH] FILE
 *   browser --run [--width=N] [--height=N] [--screen=WxH] [--device-scale=S] [--rescale=S] [--color-scheme=light|dark] [--click=X,Y] [--wheel=X,Y,DY[,DY...]] [--drag=X,Y,DY[,DY...]] [--fling=X,Y,VY,DY[,DY...]] [--pad=X,Y,DY[,DY...]] [--key=K[,K...]] [--steps=S[;S...]] [--output=OUT.ppm] [--no-fullscreen] FILE
 *   browser --dump=ast [--module] [--strict] FILE.js
 *   browser --dump=tokens [--module] FILE.js
 *   browser --dump=ast-positions [--module] [--strict] FILE.js
 *   browser --dump=ast-functions [--strict] FILE.js
 *   browser --js [--strict] [--lazy-all] FILE.js
 *   browser --dump=code|code-full [--strict] [--lazy-all] FILE.js
 *   browser --render|--render-gpu --output=OUT.ppm [--width=N] [--height=N] [--font=PATH] FILE
 *   browser --version | --help
 *
 * Without a headless mode it opens a compositor window on URL, or on the home
 * page (MAIN_HOME_PAGE, https://www.google.com/); --no-gpu draws the window
 * with the CPU (as it does when Vulkan cannot show the window), and
 * --no-video-layer keeps a video in the page's frame where it could be shown
 * under the window.  The headless modes (added with the engine, one per
 * phase) draw or dump a page, or run a script, without a window; the tests
 * use them on the host and in the guest.  The modes that load a page do it
 * through a view (<browser/browser.h>), as the window does: the page's
 * scripts run, its timers run on a virtual clock up to --settle-ms past its
 * load (5000 by default, browser_view_settle), and the page is drawn with the
 * CPU (browser_view_draw_pixels), with the GPU into an offscreen image read
 * back (browser_offscreen, --render-gpu), or dumped (browser_view_dump).
 * --run writes the page's console to standard output (the other modes write
 * it to standard error).  Every mode reports failure with a non-zero exit
 * status and one line on standard error.
 *
 * --async fetches the page and its images without blocking, through the
 * view's loader, and waits for them; without it they are read at once, and
 * the iframes of an http or https page, which only the loader fetches, stay
 * empty.
 *
 * --stats (in the modes that load a page) writes the counters of the view
 * to standard error as the window writes them with BROWSER_STATS: a MARK
 * line for each mark of a navigation after its page settled, and one STATS
 * line (final) when the last page settled.
 *
 * --follow=N carries out up to N navigations the page's scripts ask for
 * (a location set, a reload, a form's submit) as the window does, each
 * page settled in turn; without it the first page is the one used.
 *
 * --downloads=DIR (the modes that load a page) saves into DIR the responses
 * the page brings that are files to save, waits for them (30 s at the most)
 * once the page is done with, and writes one line for each to standard
 * output: DOWNLOAD state=done|failed|canceled bytes=N error=TEXT name=NAME
 * (error is "-" for one that did not fail).
 *
 * --threads runs the page on the view's own threads (BROWSER_THREADING_OWN),
 * as the window does, instead of in the program's calls, and fetches as
 * the window does (as with --async): the settle runs
 * the page on its own clock until it is at rest, a thread of the
 * program's stands in for the window's drawing (it draws each committed
 * frame and tells of its present, when the page's animation frames run),
 * and the picture is drawn from the committed frame.
 *
 * --gpu-first (the modes that load a page) gives the view a GPU, an
 * offscreen image of the engine's own, before the page loads, as a window
 * that opened before the page did: its scripts may then ask for a context
 * that draws with the GPU, and --render-gpu draws into that image.
 *
 * The engine is libbrowser.so and the program uses it through
 * <browser/browser.h> only: the headless modes through a view, the script
 * modes (--js, --dump=ast, --dump=code, --dump=code-full) through the
 * library's script tools, and the window through shell/.  --ca-file (in any
 * mode that loads a page) trusts the CA certificates of a PEM file besides
 * the system's roots for https (the tests' own CA).
 *
 * --rescale=S (--run) shows the page in S device pixels for a CSS pixel
 * once it settled, as a window moved to an output of another scale is:
 * the view's size in CSS pixels stays, its device pixels change, and the
 * page settles again for the same budget (before the --click, whose place
 * is in the new device pixels).
 *
 * A page's request for full screen (the modes that load a page) is granted
 * once the page settled: with --screen the view takes the screen's size,
 * and leaving gives it its own size back, and the page settles again.
 * --no-fullscreen makes a view whose program has no full screen.
 *
 * --wheel=X,Y,DY[,DY...] (--run) turns the wheel at a place of the view by
 * each distance in turn, 50 ms apart; --drag=X,Y,DY[,DY...] takes a scroll
 * gesture there (a finger on the screen), moving by each distance 50 ms apart
 * and then letting go; --fling=X,Y,VY,DY[,DY...] is a --drag whose finger lets
 * go while it moves the scroll at VY pixels a second; --pad=X,Y,DY[,DY...] is a
 * --drag of a touch pad's two fingers, which the page hears as a wheel.  Each is
 * carried out in the order given, after the --click, with the page settling
 * after each.
 *
 * --key=K[,K...] (--run) presses and lets go of each key in turn at the
 * focused element (after the --click), the page settling after each: a name
 * of main_key_names (a modifier key named there comes without its bit, as the
 * seat tells the modifiers after the key), Space, or one printable character,
 * after any of shift+, ctrl+, alt+ and meta+, and hold+ for a key held down,
 * which repeats MAIN_KEY_REPEATS times, 50 ms apart, before it is let go.  A
 * word press@X:Y in the list presses and lets go of the mouse's button at
 * that place of the view instead, so that presses and keys can follow one
 * another.
 *
 * --steps=S[;S...] (--run) carries out each step in turn, after the --key,
 * the page settling after each: click:X,Y; down:X,Y[,B] and up:X,Y[,B] (B is
 * l, m, r, b or f, the left button unless named); move:X,Y; wheel:X,Y,DY[,DX]
 * (DX turns across); gesture:X,Y,DY[,BY] (a scroll gesture that begins and ends
 * there, its answer written as "ZRUN scroll-target N kind=page|inner|held";
 * with BY, the gesture's scroller is then moved BY pixels down and the answer
 * written again as "ZRUN scroll-place N kind=... y=... high=...");
 * touch:C,X,Y,K (the finger C, K is down, move, up or cancel; a down's answer
 * is written as "ZRUN touch-action C actions=0x.."); tap:C,X,Y; show:B (B is 0
 * when the view's user cannot see it from then on, or 1); wait:MS (the view
 * goes on for so many milliseconds of the real time, at most 10000); and key:K
 * (a word of --key).
 *
 * --output=OUT.ppm (--run) draws the view as it is after the input, with the
 * CPU, and writes it as a PPM file.
 */

#include "browser-main.h"
#include "shell/shell.h"
#include "shell/version.h"
#include "stats-line.h"
#include "../libbrowser/base/os-error.h"

#include <browser/browser.h>
#include <keiland/keiland.h>

#include "userland/desktop/paths.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The window size used unless told otherwise, in pixels. */
#define MAIN_DEFAULT_WIDTH	1024U
#define MAIN_DEFAULT_HEIGHT	768U

/* The largest window size accepted on the command line, in pixels. */
#define MAIN_MAX_SIZE		16384UL

/* The page the window opens on when none is named. */
#define MAIN_HOME_PAGE		"https://www.google.com/"

/* The search for words typed into the location: the URL the encoded words are appended to. */
#define MAIN_SEARCH_PAGE	"https://www.google.com/search?q="

/*
 * How long the headless modes let a page's timers run, in virtual
 * milliseconds (the budget the Chromium references are made with).
 */
#define MAIN_SETTLE_BUDGET	5000.0

/* The largest explicit headless virtual-time budget, in milliseconds. */
#define MAIN_MAX_SETTLE_BUDGET	60000UL

/* How many times a headless mode answers a page's requests for full screen after one settle. */
#define MAIN_FULLSCREEN_ANSWERS	8U

/* The most --wheel, --drag and --fling a run takes, and the time between the steps of one, in milliseconds. */
#define MAIN_GESTURES		8U
#define MAIN_GESTURE_STEP_MS	50U

/* How many times a --key held down (hold+) repeats, a gesture's step apart. */
#define MAIN_KEY_REPEATS	12U

/* The longest --downloads waits for the downloads under way, and the time between two looks, in milliseconds. */
#define MAIN_DOWNLOAD_WAIT_MS	30000U
#define MAIN_DOWNLOAD_POLL_MS	50U

/* The time of a frame of the display the stand-in for the window's drawing keeps the pace of (60 frames a second), in microseconds. */
#define MAIN_FRAME_US		16667U

/* What one of them is. */
#define MAIN_GESTURE_WHEEL	0
#define MAIN_GESTURE_DRAG	1
#define MAIN_GESTURE_FLING	2
#define MAIN_GESTURE_PAD	3

/*
 * What the program was asked to do.
 */
enum main_mode {
	MAIN_MODE_WINDOW,
	MAIN_MODE_VERSION,
	MAIN_MODE_HELP,
	MAIN_MODE_DUMP_DOM,
	MAIN_MODE_DUMP_STYLE,
	MAIN_MODE_DUMP_LAYOUT,
	MAIN_MODE_DUMP_PAINT,
	MAIN_MODE_DUMP_AST,
	MAIN_MODE_RUN_JS,
	MAIN_MODE_DUMP_CODE,
	MAIN_MODE_DUMP_TOKENS,
	MAIN_MODE_DUMP_CODE_FULL,
	MAIN_MODE_DUMP_AST_POSITIONS,
	MAIN_MODE_DUMP_AST_FUNCTIONS,
	MAIN_MODE_RENDER,
	MAIN_MODE_RENDER_GPU,
	MAIN_MODE_RUN_PAGE
};

/*
 * What the command line asked for.
 */
#define MAIN_CLICKS 16U

struct main_options {
	enum main_mode mode;
	struct shell_options shell;
	struct browser_fonts fonts;
	const char *output;
	unsigned parse;
	double settle_budget;
	int async;
	int threads;
	int gpu_first;
	int stats;
	unsigned follow;
	unsigned frames;
	unsigned screen_width;
	unsigned screen_height;
	int no_fullscreen;
	int dark;
	double device_scale;
	double rescale;
	unsigned click_count;
	float click_x[MAIN_CLICKS];
	float click_y[MAIN_CLICKS];
	uint32_t click_modifiers[MAIN_CLICKS];
	const char *keys;
	const char *steps;
	const char *gestures[MAIN_GESTURES];
	int gesture_kind[MAIN_GESTURES];
	unsigned gesture_count;
	const char *downloads;
};

/* The keys --key knows by name, whose DOM key and code are the name and which type nothing. */
static const char *const main_key_names[] = {
	"Enter", "Tab", "Escape", "Backspace", "Delete", "ArrowUp", "ArrowDown", "ArrowLeft",
	"ArrowRight", "Home", "End", "PageUp", "PageDown", "Control", "Alt", "Meta", "Shift", NULL
};

/*
 * The page of a headless mode: the command line, the view that holds the
 * page, and whether the load failed (the load callback said why).  It
 * lives in the mode's function for as long as the view.
 *
 * With --threads: the program's threads (table), the stand-in for the
 * window's drawing thread (drawer, NULL when it does not run) with its
 * lock and condition, and under the lock whether a new frame was committed
 * (woken) and whether the drawer is to end (ending); allowed counts the
 * navigations of the page's scripts the link callback let through (on the
 * view's script thread, atomically), settled those a settle followed.
 *
 * fullscreen_asked says the page asked to enter or leave full screen and
 * awaits the answer, fullscreen_on which; fullscreen_held that the page was
 * last told it is fullscreen (Escape then leaves it); scale is the view's
 * device pixels in a CSS pixel.
 *
 * With --gpu-first: the offscreen image and device the view was given before
 * the page loaded (offscreen, NULL without it).
 *
 * With --stats: the view's counters as last read (stats, NULL without
 * --stats or when there was no memory for it), the engine's clock when the
 * view was made (stats_start_us, which the STATS line's time counts from),
 * and what was written of the marks (stats_nav, stats_written).
 */
struct main_page {
	const struct main_options *options;
	struct browser_instance *instance;
	struct browser_view *view;
	struct browser_offscreen *offscreen;
	int failed;
	int output_failed;
	unsigned started;
	const struct browser_threads *table;
	void *drawer;
	void *lock;
	void *cond;
	int woken;
	int ending;
	unsigned allowed;
	unsigned settled;
	int fullscreen_asked;
	int fullscreen_on;
	int fullscreen_held;
	double scale;
	struct browser_stats *stats;
	int64_t stats_start_us;
	int64_t stats_nav;
	int stats_written[STATS_MARKS];
};

/*
 * What a look at the downloads found: how many are still under way.
 */
struct main_downloads {
	unsigned going;
};

/*
 * One headless dump: the name --dump= takes and the mode it selects.
 */
struct main_dump_name {
	const char *name;
	enum main_mode mode;
};

/*
 * The dumps --dump= knows, ending with a NULL name.  The table is constant
 * for the life of the program.
 */
static const struct main_dump_name main_dumps[] = {
	{ "dom", MAIN_MODE_DUMP_DOM },
	{ "style", MAIN_MODE_DUMP_STYLE },
	{ "layout", MAIN_MODE_DUMP_LAYOUT },
	{ "paint", MAIN_MODE_DUMP_PAINT },
	{ "ast", MAIN_MODE_DUMP_AST },
	{ "code", MAIN_MODE_DUMP_CODE },
	{ "tokens", MAIN_MODE_DUMP_TOKENS },
	{ "code-full", MAIN_MODE_DUMP_CODE_FULL },
	{ "ast-positions", MAIN_MODE_DUMP_AST_POSITIONS },
	{ "ast-functions", MAIN_MODE_DUMP_AST_FUNCTIONS },
	{ NULL, MAIN_MODE_WINDOW }
};

static int main_parse(int argc, char **argv, struct main_options *options);
static int main_dump(const struct main_options *options);
static int main_render(const struct main_options *options);
static int main_write_view(const struct main_options *options, struct main_page *page);
static int main_run_page(const struct main_options *options);
static int main_rescale(struct main_page *page);
static int main_keys(struct main_page *page, const char *list);
static int main_steps(struct main_page *page, const char *list);
static int main_step(struct main_page *page, const char *step, uint32_t number);
static int main_step_numbers(const char **at, double *values, unsigned wanted);
static int main_gesture(struct main_page *page, const char *text, int kind, uint32_t number);
static void main_pause(struct main_page *page, unsigned milliseconds);
static int main_gpu_first(struct main_page *page);
static int main_open(const struct main_options *options, const void *stack_base, unsigned flags, struct main_page *page);
static int main_settle(struct main_page *page, unsigned flags);
static int main_settle_view(struct main_page *page, double budget, unsigned flags);
static int main_settle_once(struct main_page *page, unsigned flags);
static int main_fullscreen(void *context, struct browser_view *view, int on);
static int main_fullscreen_answer(struct main_page *page);
static void main_close(struct main_page *page);
static void main_downloads_report(struct main_page *page);
static void main_downloads_count(void *context, const struct browser_download *download);
static void main_downloads_print(void *context, const struct browser_download *download);
static void main_stats_start(struct main_page *page);
static void main_stats_marks(struct main_page *page);
static void main_stats_final(struct main_page *page);
static void main_stats_drawn(struct main_page *page);
static int main_drawer_start(struct main_page *page);
static void main_drawer_stop(struct main_page *page);
static void main_drawer_run(void *argument);
static void main_drawer_pace(struct main_page *page, uint64_t *due);
static void main_frame_wake(void *context);
static enum browser_policy main_link(void *context, struct browser_view *view, const char *href);
static int main_draw_gpu_frame(struct browser_view *view, const struct browser_gpu *gpu, const struct browser_target *target);
static void main_committed(void *context, struct browser_view *view);
static void main_loaded(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error, const char *reason);
static void main_console_out(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void main_console_err(void *context, struct browser_view *view, int level, const char *text, size_t length);
static int main_draw_gpu(struct browser_view *view, struct browser_offscreen *given, int threads, unsigned frames, uint32_t *pixels, unsigned width, unsigned height);
static int main_parse_frames(const char *text, unsigned *frames);
static int main_write_ppm(const char *path, const uint32_t *pixels, unsigned width, unsigned height);
static int main_parse_size(const char *text, unsigned *size);
static int main_parse_screen(const char *text, unsigned *width, unsigned *height);
static int main_parse_click(const char *text, struct main_options *options);
static int main_parse_scale(const char *text, const char *option, double *scale);
static int main_parse_budget(const char *text, double *budget);
static const char *main_value(const char *argument, const char *name);
static void main_usage(FILE *stream);

/*
 * Runs the mode the command line names.
 */
int
browser_main(
	int argc,
	char **argv)
{
	struct main_options options;
	int error;
	int status;

	/* Reads the command line. */
	error = main_parse(argc, argv, &options);
	if (error != 0) {
		main_usage(stderr);
		return 2;
	}

	/* The engine makes its threads through the program's, whatever the mode. */
	error = browser_threads_set(shell_threads());
	if (error != 0) {
		fprintf(stderr, "browser: cannot give the engine its threads: %s\n", wb_os_error_text(error));
		return 1;
	}

	/* Runs the mode. */
	switch (options.mode) {
	case MAIN_MODE_VERSION:
		printf("browser %s\n", SHELL_VERSION);
		return 0;
	case MAIN_MODE_HELP:
		main_usage(stdout);
		return 0;
	case MAIN_MODE_DUMP_DOM:
	case MAIN_MODE_DUMP_STYLE:
	case MAIN_MODE_DUMP_LAYOUT:
	case MAIN_MODE_DUMP_PAINT:
		status = main_dump(&options);
		return status;
	case MAIN_MODE_RENDER:
	case MAIN_MODE_RENDER_GPU:
		status = main_render(&options);
		return status;
	case MAIN_MODE_DUMP_AST:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_AST, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_RUN_JS:
		status = browser_script_tool(BROWSER_SCRIPT_RUN, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_DUMP_CODE:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_CODE, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_DUMP_TOKENS:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_TOKENS, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_DUMP_CODE_FULL:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_CODE_FULL, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_DUMP_AST_POSITIONS:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_AST_POSITIONS, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_DUMP_AST_FUNCTIONS:
		status = browser_script_tool(BROWSER_SCRIPT_DUMP_AST_FUNCTIONS, options.shell.start, options.parse, PORTABLE_FRAME_ADDRESS());
		return status;
	case MAIN_MODE_RUN_PAGE:
		status = main_run_page(&options);
		return status;
	case MAIN_MODE_WINDOW:
		break;
	}

	/* Opens the window (on the start page when no page is named) and stays in it until it closes. */
	if (options.shell.start == NULL)
		options.shell.start = MAIN_HOME_PAGE;
	options.shell.search = MAIN_SEARCH_PAGE;
	options.shell.fonts = &options.fonts;
	status = shell_run(&options.shell);
	if (status != 0)
		return status;

	/* Succeeded: the window was closed. */
	return 0;
}

/* Loads the page the command line names and writes one of its dumps to standard output. */
static int
main_dump(
	const struct main_options *options)
{
	struct main_page page;
	enum browser_dump kind;
	unsigned flags;
	size_t length;
	size_t written;
	char *text;
	int status;
	int error;
	int flushed;

	/* The dump the mode names; the layout and the display list need the page laid out with its images. */
	flags = BROWSER_SETTLE_LAYOUT;
	if (options->mode == MAIN_MODE_DUMP_DOM) {
		kind = BROWSER_DUMP_DOM;
		flags = 0;
	} else if (options->mode == MAIN_MODE_DUMP_STYLE) {
		kind = BROWSER_DUMP_STYLE;
		flags = 0;
	} else if (options->mode == MAIN_MODE_DUMP_LAYOUT) {
		kind = BROWSER_DUMP_LAYOUT;
	} else {
		kind = BROWSER_DUMP_PAINT;
	}

	/* Loads the page and lets it settle. */
	status = main_open(options, PORTABLE_FRAME_ADDRESS(), flags, &page);
	if (status != 0)
		return status;

	/* The dump, written out. */
	error = browser_view_dump(page.view, kind, &text, &length);
	if (error == 0) {
		written = fwrite(text, 1, length, stdout);
		if (written != length)
			error = EIO;
		flushed = fflush(stdout);
		if (flushed != 0)
			error = EIO;
	}

	/* Releases the owned dump and view on either write outcome. */
	browser_free(text);
	main_close(&page);
	if (error != 0) {
		fprintf(stderr, "browser: cannot dump %s: %s\n", options->shell.start, wb_os_error_text(error));
		return 1;
	}

	/* Succeeded: the dump is written. */
	return 0;
}

/* Draws the page the command line names with the CPU or the GPU renderer and writes it as a PPM file. */
static int
main_render(
	const struct main_options *options)
{
	struct main_page page;
	uint32_t *pixels;
	unsigned width;
	unsigned height;
	int status;
	int error;

	/* A picture needs a file to go to. */
	if (options->output == NULL) {
		fprintf(stderr, "browser: --render needs --output=FILE\n");
		return 2;
	}

	/* Loads the page and lets it settle, laid out with its images. */
	status = main_open(options, PORTABLE_FRAME_ADDRESS(), BROWSER_SETTLE_LAYOUT, &page);
	if (status != 0)
		return status;

	/* The picture: the viewport's worth of the page from its top. */
	width = options->shell.width;
	height = options->shell.height;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL) {
		fprintf(stderr, "browser: cannot draw %s: %s\n", options->shell.start, wb_os_error_text(ENOMEM));
		main_close(&page);
		return 1;
	}

	/* Draws the page with the GPU renderer (which says why it failed), or with the CPU renderer. */
	if (options->mode == MAIN_MODE_RENDER_GPU) {
		error = main_draw_gpu(page.view, page.offscreen, options->threads, options->frames, pixels, width, height);
	} else {
		error = browser_view_draw_pixels(page.view, pixels, width, height, (size_t)width * sizeof(uint32_t));
		if (error != 0)
			fprintf(stderr, "browser: cannot draw %s: %s\n", options->shell.start, wb_os_error_text(error));
	}

	/* The counters the drawing moved (with --stats), as a line apart from the one before the drawing. */
	main_stats_drawn(&page);

	/* The view is no longer needed; a picture that could not be drawn is not written. */
	main_close(&page);
	if (error != 0) {
		free(pixels);
		return 1;
	}

	/* Writes the picture. */
	error = main_write_ppm(options->output, pixels, width, height);
	free(pixels);
	if (error != 0) {
		fprintf(stderr, "browser: cannot write %s: %s\n", options->output, wb_os_error_text(error));
		return 1;
	}

	/* Succeeded: the picture is written. */
	return 0;
}

/* Draws a --run view with the CPU and writes it as a PPM file.  Reports 0, or 1 after saying why it failed. */
static int
main_write_view(
	const struct main_options *options,
	struct main_page *page)
{
	uint32_t *pixels;
	unsigned width;
	unsigned height;
	int error;

	/* The picture is the viewport's. */
	width = options->shell.width;
	height = options->shell.height;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	if (pixels == NULL) {
		fprintf(stderr, "browser: cannot draw %s: %s\n", options->shell.start, wb_os_error_text(ENOMEM));
		return 1;
	}
	error = browser_view_draw_pixels(page->view, pixels, width, height, (size_t)width * sizeof(uint32_t));
	if (error != 0) {
		fprintf(stderr, "browser: cannot draw %s: %s\n", options->shell.start, wb_os_error_text(error));
		free(pixels);
		return 1;
	}

	/* Writes the picture. */
	error = main_write_ppm(options->output, pixels, width, height);
	free(pixels);
	if (error != 0) {
		fprintf(stderr, "browser: cannot write %s: %s\n", options->output, wb_os_error_text(error));
		return 1;
	}

	/* Succeeded: the picture is written. */
	return 0;
}

/*
 * Shows a settled page at the scale --rescale gave: the view's size in device
 * pixels changes with the scale, so that its size in CSS pixels stays, and
 * the page settles again for as long once more (its timers run on to twice
 * the budget past the time it was first settled at).  Reports 0, or 1 after
 * saying why it failed.
 */
static int
main_rescale(
	struct main_page *page)
{
	const struct main_options *options;
	double width;
	double height;
	int error;

	options = page->options;
	width = (double)options->shell.width * options->rescale / options->device_scale;
	height = (double)options->shell.height * options->rescale / options->device_scale;
	if (width < 1.0)
		width = 1.0;
	if (height < 1.0)
		height = 1.0;
	error = 0;
	if (options->threads)
		error = main_drawer_start(page);

	/* The page's animation frames go on while it settles at the new scale (the drawing stands still again after). */
	if (error == 0)
		error = browser_view_resize_scaled(page->view, (unsigned)(width + 0.5), (unsigned)(height + 0.5), options->rescale);
	if (error == 0) {
		page->scale = options->rescale;
		error = main_settle_view(page, options->settle_budget * 2.0, 0U);
	}
	main_drawer_stop(page);
	if (error != 0) {
		fprintf(stderr, "browser: cannot rescale %s: %s\n", options->shell.start, wb_os_error_text(error));
		return 1;
	}

	/* Succeeded: the page settled at the new scale. */
	return 0;
}

/* Loads a page, runs its scripts and timers, and writes its console to standard output. */
static int
main_run_page(
	const struct main_options *options)
{
	struct main_page page;
	unsigned index;
	int status;

	/* The page, loaded and settled with its console on standard output. */
	status = main_open(options, PORTABLE_FRAME_ADDRESS(), 0, &page);
	if (status != 0)
		return status;

	/* The page shown at the scale --rescale gave, with the view's size in CSS pixels kept, then settled again. */
	if (options->rescale > 0.0) {
		status = main_rescale(&page);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The input that follows may move the page over several frames: a view of its own threads goes on being drawn. */
	if (options->threads && (options->click_count != 0U || options->gesture_count != 0U || options->keys != NULL || options->steps != NULL)) {
		status = main_drawer_start(&page);
		if (status != 0) {
			fprintf(stderr, "browser: cannot start the drawing: %s\n", wb_os_error_text(status));
			main_close(&page);
			return 1;
		}
	}

	/* The pointer, pressed and let go at each place --click gave, with the page settling after each. */
	for (index = 0U; index < options->click_count; index++) {
		(void)browser_view_pointer_move(page.view, options->click_x[index], options->click_y[index], options->click_modifiers[index]);
		(void)browser_view_pointer_button(page.view, options->click_x[index], options->click_y[index], BROWSER_BUTTON_PRIMARY, 1, options->click_modifiers[index]);
		(void)browser_view_pointer_button(page.view, options->click_x[index], options->click_y[index], BROWSER_BUTTON_PRIMARY, 0, options->click_modifiers[index]);
		status = main_settle(&page, 0U);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The wheel turns and gestures --wheel, --drag and --fling named, the page settled after each. */
	for (index = 0U; index < options->gesture_count; index++) {
		status = main_gesture(&page, options->gestures[index], options->gesture_kind[index], index + 1U);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The keys --key named, each pressed and let go with the page settled after it. */
	if (options->keys != NULL) {
		status = main_keys(&page, options->keys);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The steps --steps named, the page settled after each. */
	if (options->steps != NULL) {
		status = main_steps(&page, options->steps);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The view as the input left it, drawn into the file --output named. */
	if (options->output != NULL) {
		status = main_write_view(options, &page);
		if (status != 0) {
			main_close(&page);
			return 1;
		}
	}

	/* The page is no longer needed. */
	main_close(&page);
	if (page.output_failed) {
		fprintf(stderr, "browser: cannot write page console: %s\n", wb_os_error_text(EIO));
		return 1;
	}

	/* Succeeded: the page ran. */
	return 0;
}

/*
 * Presses and lets go of each key of a --key list (as the header comment
 * says), the page settling after each, or with page NULL only checks the
 * list.  Reports 0, EINVAL for a key it does not know (after saying which),
 * or 1 when a settle failed.
 */
static int
main_keys(
	struct main_page *page,
	const char *list)
{
	static const char *const prefixes[] = { "shift+", "ctrl+", "alt+", "meta+" };
	static const uint32_t bits[] = { BROWSER_MOD_SHIFT, BROWSER_MOD_CTRL, BROWSER_MOD_ALT, BROWSER_MOD_META };
	char key[16];
	char code[16];
	const char *text;
	char *end;
	double x;
	double y;
	size_t length;
	uint32_t modifiers;
	unsigned index;
	unsigned repeat;
	int named;
	int held;
	int differs;

	for (;;) {
		/* A key held down, then the modifiers at the start of the word, each prefix taken while one is there. */
		held = 0;
		differs = strncmp(list, "hold+", 5U);
		if (differs == 0 && list[5] != '\0' && list[5] != ',') {
			held = 1;
			list += 5;
		}
		modifiers = 0U;
		index = 0U;
		while (index < 4U) {
			length = strlen(prefixes[index]);
			if (strncmp(list, prefixes[index], length) != 0 || list[length] == '\0' || list[length] == ',') {
				index++;
				continue;
			}
			modifiers |= bits[index];
			list += length;
			index = 0U;
		}

		/* A press of the mouse at a place of the view among the keys, let go at once, then the page settles. */
		differs = strncmp(list, "press@", 6U);
		if (differs == 0 && !held) {
			length = strcspn(list, ",");
			x = strtod(list + 6, &end);
			y = -1.0;
			if (end != list + 6 && *end == ':' && end[1] != ',' && end[1] != '\0')
				y = strtod(end + 1, &end);
			if (end != list + length || !(x >= 0.0 && x <= 65536.0 && y >= 0.0 && y <= 65536.0)) {
				fprintf(stderr, "browser: %.*s is not a press\n", (int)length, list);
				return EINVAL;
			}
			if (page != NULL) {
				(void)browser_view_pointer_move(page->view, (float)x, (float)y, modifiers);
				(void)browser_view_pointer_button(page->view, (float)x, (float)y, BROWSER_BUTTON_PRIMARY, 1, modifiers);
				(void)browser_view_pointer_button(page->view, (float)x, (float)y, BROWSER_BUTTON_PRIMARY, 0, modifiers);
				if (main_settle(page, 0U) != 0)
					return 1;
			}
			if (list[length] == '\0')
				return 0;
			list += length + 1U;
			continue;
		}

		/* The key, up to the next comma. */
		length = strcspn(list, ",");
		if (length == 0U || length >= sizeof(key)) {
			fprintf(stderr, "browser: %.*s is not a key\n", (int)length, list);
			return EINVAL;
		}
		memcpy(key, list, length);
		key[length] = '\0';

		/* A name is its own key and code and types nothing. */
		named = 0;
		for (index = 0U; main_key_names[index] != NULL; index++) {
			if (strcmp(main_key_names[index], key) == 0)
				named = 1;
		}
		text = "";
		snprintf(code, sizeof(code), "%s", key);

		/* Space, or one printable character, types itself (its code KeyX, DigitN or Unidentified). */
		if (strcmp(key, "Space") == 0 || strcmp(key, " ") == 0) {
			snprintf(key, sizeof(key), " ");
			snprintf(code, sizeof(code), "Space");
			text = key;
		} else if (!named && length == 1U && key[0] > ' ' && key[0] <= '~') {
			text = key;
			snprintf(code, sizeof(code), "Unidentified");
			if (key[0] >= 'a' && key[0] <= 'z')
				snprintf(code, sizeof(code), "Key%c", key[0] - 'a' + 'A');
			else if (key[0] >= 'A' && key[0] <= 'Z')
				snprintf(code, sizeof(code), "Key%c", key[0]);
			else if (key[0] >= '0' && key[0] <= '9')
				snprintf(code, sizeof(code), "Digit%c", key[0]);
		} else if (!named) {
			fprintf(stderr, "browser: %s is not a key\n", key);
			return EINVAL;
		}

		/* Escape leaves a full screen the page holds, as a window's own shell takes it: the page does not hear the key. */
		differs = strcmp(key, "Escape");
		if (page != NULL && differs == 0 && modifiers == 0U && page->fullscreen_held) {
			page->fullscreen_asked = 1;
			page->fullscreen_on = 0;
			if (main_settle(page, 0U) != 0)
				return 1;
		} else if (page != NULL) {
			/* Pressed (and repeated while held) and let go at the focused element, then the page settles. */
			(void)browser_view_key(page->view, key, code, text, 1, 0, modifiers);
			for (repeat = 0U; held && repeat < MAIN_KEY_REPEATS; repeat++) {
				main_pause(page, MAIN_GESTURE_STEP_MS);
				(void)browser_view_key(page->view, key, code, text, 1, 1, modifiers);
			}
			(void)browser_view_key(page->view, key, code, text, 0, 0, modifiers);
			if (main_settle(page, 0U) != 0)
				return 1;
		}

		/* The list ends at its last word. */
		if (list[length] == '\0')
			return 0;
		list += length + 1U;
	}
}

/*
 * Carries out each step of a --steps list (as the header comment says), or
 * with page NULL only checks it.  Reports 0, EINVAL for a step it cannot read
 * (after saying so), or 1 when a settle failed.
 */
static int
main_steps(
	struct main_page *page,
	const char *list)
{
	char step[128];
	size_t length;
	uint32_t number;
	int error;

	/* The steps between the semicolons; a gesture takes the number of its step. */
	number = 0U;
	for (;;) {
		length = strcspn(list, ";");
		if (length == 0U || length >= sizeof(step)) {
			fprintf(stderr, "browser: %.*s is not a step\n", (int)length, list);
			return EINVAL;
		}
		memcpy(step, list, length);
		step[length] = '\0';
		number++;
		error = main_step(page, step, number);
		if (error != 0)
			return error;
		if (list[length] == '\0')
			return 0;
		list += length + 1U;
	}
}

/* Carries out one step (or with page NULL checks it); number counts the steps. */
static int
main_step(
	struct main_page *page,
	const char *step,
	uint32_t number)
{
	static const char *const kinds[] = { "down", "move", "up", "cancel" };
	static const char *const targets[] = { "page", "inner", "held" };
	static const char buttons[] = "lmrbf";
	struct browser_scroll_target target;
	const char *at;
	const char *found;
	double values[4];
	unsigned actions;
	unsigned contact;
	int button;
	int kind;
	int answered;
	int moved_by;

	/* A key is a word of --key. */
	at = strchr(step, ':');
	if (at == NULL) {
		fprintf(stderr, "browser: %s is not a step\n", step);
		return EINVAL;
	}
	at++;
	if (strncmp(step, "key:", 4U) == 0)
		return main_keys(page, at);

	/* A press or release at a place, with the button named after it (the left one unless named). */
	button = BROWSER_BUTTON_PRIMARY;
	if (strncmp(step, "click:", 6U) == 0 || strncmp(step, "move:", 5U) == 0) {
		if (!main_step_numbers(&at, values, 2U) || *at != '\0')
			goto bad;
		if (page == NULL)
			return 0;
		(void)browser_view_pointer_move(page->view, (float)values[0], (float)values[1], 0U);
		if (step[0] == 'c') {
			(void)browser_view_pointer_button(page->view, (float)values[0], (float)values[1], button, 1, 0U);
			(void)browser_view_pointer_button(page->view, (float)values[0], (float)values[1], button, 0, 0U);
		}
	} else if (strncmp(step, "down:", 5U) == 0 || strncmp(step, "up:", 3U) == 0) {
		if (!main_step_numbers(&at, values, 2U))
			goto bad;
		if (*at == ',') {
			found = at[1] == '\0' || at[2] != '\0' ? NULL : strchr(buttons, at[1]);
			if (found == NULL)
				goto bad;
			button = (int)(found - buttons);
		} else if (*at != '\0') {
			goto bad;
		}
		if (page == NULL)
			return 0;
		(void)browser_view_pointer_button(page->view, (float)values[0], (float)values[1], button, step[0] == 'd', 0U);
	} else if (strncmp(step, "wheel:", 6U) == 0) {
		if (!main_step_numbers(&at, values, 3U))
			goto bad;

		/* The distance across follows the one down when it is named. */
		values[3] = 0.0;
		if (*at == ',') {
			at++;
			if (!main_step_numbers(&at, values + 3, 1U))
				goto bad;
		}
		if (*at != '\0')
			goto bad;
		if (page == NULL)
			return 0;
		(void)browser_view_wheel(page->view, (float)values[0], (float)values[1], (float)values[3], (float)values[2], 0U);
	} else if (strncmp(step, "gesture:", 8U) == 0) {
		if (!main_step_numbers(&at, values, 3U))
			goto bad;

		/* The distance the scroller is moved by follows when it is named. */
		moved_by = 0;
		if (*at == ',') {
			at++;
			if (!main_step_numbers(&at, values + 3, 1U))
				goto bad;
			moved_by = 1;
		}
		if (*at != '\0')
			goto bad;
		if (page == NULL)
			return 0;
		(void)browser_view_scroll_begin(page->view, number, (float)values[0], (float)values[1], 0.0f, (float)values[2]);
		if (main_settle(page, 0U) != 0)
			return 1;
		answered = browser_view_scroll_target(page->view, number, &target);
		if (answered && target.kind >= 0 && target.kind < 3)
			printf("ZRUN scroll-target %u kind=%s\n", (unsigned)number, targets[target.kind]);
		else
			printf("ZRUN scroll-target %u kind=none\n", (unsigned)number);
		fflush(stdout);
		if (moved_by) {
			(void)browser_view_scroll_by(page->view, number, 0.0f, (float)values[3]);
			if (main_settle(page, 0U) != 0)
				return 1;
			answered = browser_view_scroll_target(page->view, number, &target);
			if (answered && target.kind >= 0 && target.kind < 3) {
				printf("ZRUN scroll-place %u kind=%s y=%g high=%g\n", (unsigned)number, targets[target.kind], target.y,
				    target.high_y);
			} else {
				printf("ZRUN scroll-place %u kind=none\n", (unsigned)number);
			}
			fflush(stdout);
		}
		(void)browser_view_scroll_end(page->view, number);
	} else if (strncmp(step, "tap:", 4U) == 0) {
		if (!main_step_numbers(&at, values, 3U) || *at != '\0' || values[0] < 1.0)
			goto bad;
		if (page == NULL)
			return 0;
		(void)browser_view_touch_tap(page->view, (uint32_t)values[0], (float)values[1], (float)values[2], BROWSER_BUTTON_PRIMARY, 0U);
	} else if (strncmp(step, "show:", 5U) == 0) {
		if (!main_step_numbers(&at, values, 1U) || *at != '\0' || (values[0] != 0.0 && values[0] != 1.0))
			goto bad;
		if (page == NULL)
			return 0;
		browser_view_set_visible(page->view, values[0] != 0.0);
	} else if (strncmp(step, "wait:", 5U) == 0) {
		if (!main_step_numbers(&at, values, 1U) || *at != '\0' || values[0] < 0.0 || values[0] > 10000.0)
			goto bad;
		if (page == NULL)
			return 0;
		main_pause(page, (unsigned)values[0]);
	} else if (strncmp(step, "touch:", 6U) == 0) {
		if (!main_step_numbers(&at, values, 3U) || *at != ',' || values[0] < 1.0)
			goto bad;
		for (kind = 0; kind < 4; kind++) {
			if (strcmp(at + 1, kinds[kind]) == 0)
				break;
		}
		if (kind == 4)
			goto bad;
		if (page == NULL)
			return 0;
		contact = (unsigned)values[0];
		(void)browser_view_touch(page->view, kind, contact, (float)values[1], (float)values[2], 0U);
		if (kind == BROWSER_TOUCH_DOWN) {
			if (main_settle(page, 0U) != 0)
				return 1;
			actions = 0U;
			answered = browser_view_touch_action(page->view, contact, &actions);
			if (answered)
				printf("ZRUN touch-action %u actions=0x%x\n", contact, actions);
			else
				printf("ZRUN touch-action %u actions=none\n", contact);
			fflush(stdout);
		}
	} else {
		goto bad;
	}
	if (main_settle(page, 0U) != 0)
		return 1;

	/* Succeeded: carried out. */
	return 0;

bad:
	fprintf(stderr, "browser: %s is not a step\n", step);
	return EINVAL;
}

/* Reads wanted numbers with commas between from *at, which is left after the last; 0 when they are not there. */
static int
main_step_numbers(
	const char **at,
	double *values,
	unsigned wanted)
{
	char *end;
	unsigned index;

	for (index = 0U; index < wanted; index++) {
		if (index != 0U) {
			if (**at != ',')
				return 0;
			(*at)++;
		}
		errno = 0;
		values[index] = strtod(*at, &end);
		if (errno != 0 || end == *at || !(values[index] >= -65536.0 && values[index] <= 65536.0))
			return 0;
		*at = end;
	}
	return 1;
}

/*
 * Carries out a --wheel, --drag or --fling (MAIN_GESTURE_*; a gesture's
 * number: number) of X,Y[,VY],DY[,DY...] and lets the page settle, or with
 * page NULL only checks it.  Reports 0, EINVAL for a list it cannot read
 * (after saying so), or 1 when a settle failed.
 */
static int
main_gesture(
	struct main_page *page,
	const char *text,
	int kind,
	uint32_t number)
{
	const char *at;
	char *end;
	double value;
	double x;
	double y;
	double velocity;
	unsigned first;
	unsigned count;
	unsigned index;
	int gesture;

	/* The place (and a fling's velocity), then each distance: every word a number, with a comma between. */
	at = text;
	x = 0.0;
	y = 0.0;
	count = 0U;
	for (;;) {
		errno = 0;
		value = strtod(at, &end);
		if (errno != 0 || end == at || (*end != ',' && *end != '\0') || !(value >= -65536.0 && value <= 65536.0)) {
			fprintf(stderr, "browser: %s is not a wheel, a drag or a fling\n", text);
			return EINVAL;
		}
		count++;
		if (*end == '\0')
			break;
		at = end + 1;
	}
	first = kind == MAIN_GESTURE_FLING ? 3U : 2U;
	if (count <= first) {
		fprintf(stderr, "browser: %s has no distance\n", text);
		return EINVAL;
	}
	if (page == NULL)
		return 0;

	/* The words again, turning the wheel or moving the gesture as each distance is read. */
	at = text;
	gesture = kind != MAIN_GESTURE_WHEEL;
	velocity = 0.0;
	for (index = 0U; index < count; index++) {
		value = strtod(at, &end);
		at = end + 1;
		if (index == 0U) {
			x = value;
			continue;
		}
		if (index == 1U) {
			y = value;
			continue;
		}
		if (index < first) {
			velocity = value;
			continue;
		}
		if (kind == MAIN_GESTURE_PAD && index == first) {
			/* A touch pad's moves wait for the view's answer, as the window's do. */
			(void)browser_view_scroll_begin_pad(page->view, number, (float)x, (float)y, 0.0f, (float)value);
			main_pause(page, MAIN_GESTURE_STEP_MS);
		} else if (gesture && index == first) {
			(void)browser_view_scroll_begin(page->view, number, (float)x, (float)y, 0.0f, (float)value);
		}

		/* The distance. */
		if (gesture)
			(void)browser_view_scroll_by(page->view, number, 0.0f, (float)value);
		else
			(void)browser_view_wheel(page->view, (float)x, (float)y, 0.0f, (float)value, 0U);
		main_pause(page, MAIN_GESTURE_STEP_MS);
	}

	/* The finger is let go. */
	if (kind == MAIN_GESTURE_DRAG || kind == MAIN_GESTURE_PAD)
		(void)browser_view_scroll_end(page->view, number);
	if (kind == MAIN_GESTURE_FLING)
		(void)browser_view_scroll_release(page->view, number, 0.0f, (float)velocity);
	if (main_settle(page, 0U) != 0)
		return 1;

	/* Succeeded: carried out. */
	return 0;
}

/* Waits a time, such as that between two steps of a wheel or a drag, doing the view's work meanwhile. */
static void
main_pause(
	struct main_page *page,
	unsigned milliseconds)
{
	uint64_t begin;
	uint64_t now;
	uint64_t passed;

	/* The view runs until the time has passed. */
	begin = kl_clock_us();
	do {
		browser_view_process(page->view);
		now = kl_clock_us();
		passed = (now - begin) / 1000U;
	} while (passed < milliseconds);
}

/*
 * Gives the view an offscreen image and its device of the engine's own, at
 * the viewport's size, before its page loads.  Reports 0, or the error after
 * saying why.
 */
static int
main_gpu_first(
	struct main_page *page)
{
	struct browser_gpu_failure failure;
	struct browser_target target;
	struct browser_gpu gpu;
	const struct main_options *options;
	int error;

	/* The offscreen image and its device; a Vulkan call that failed is named. */
	options = page->options;
	error = browser_offscreen_create(options->shell.width, options->shell.height, &page->offscreen, &failure);
	if (error == EIO) {
		fprintf(stderr, "browser: cannot draw on the GPU: %s failed (%d)\n", failure.operation, (int)failure.result);
		return error;
	} else if (error != 0) {
		fprintf(stderr, "browser: cannot draw on the GPU: %s\n", wb_os_error_text(error));
		return error;
	}

	/* The view draws with that device from here. */
	browser_offscreen_target(page->offscreen, &gpu, &target);
	browser_view_set_gpu(page->view, &gpu);

	/* Succeeded: the view has its GPU. */
	return 0;
}

/*
 * Makes the view of a headless mode and loads the page the command line
 * names into it, then lets it settle: its timers run on the virtual clock
 * (with --threads, on its own clock in the view's threads) and, with
 * BROWSER_SETTLE_LAYOUT in flags, it is laid out with its images.
 * Reports the exit status of a failure after saying why, or 0 with the
 * view in page->view (main_close ends it).
 *
 * stack_base is the caller's frame: the pages' heaps scan the stack up to
 * it, and the caller goes on using the view after this returns.
 */
static int
main_open(
	const struct main_options *options,
	const void *stack_base,
	unsigned flags,
	struct main_page *page)
{
	struct browser_callbacks callbacks;
	struct browser_view_options view_options;
	struct browser_instance_options instance_options;
	int error;

	/* Every headless mode needs a page. */
	memset(page, 0, sizeof(*page));
	page->options = options;
	page->scale = options->device_scale;
	page->table = shell_threads();
	if (options->shell.start == NULL) {
		fprintf(stderr, "browser: a file to load is needed\n");
		return 2;
	}

	/* The callbacks: a failed load is said, and the console goes to standard error (--run's to standard output). */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.committed = main_committed;
	callbacks.load = main_loaded;
	callbacks.console = main_console_err;
	if (options->mode == MAIN_MODE_RUN_PAGE)
		callbacks.console = main_console_out;
	callbacks.context = page;

	/* A page may make the view full screen, unless --no-fullscreen asks for a program that cannot. */
	if (!options->no_fullscreen)
		callbacks.fullscreen = main_fullscreen;

	/* The view at the viewport's size, reading at once or, with --async, fetching the page and its images in the background. */
	memset(&view_options, 0, sizeof(view_options));
	view_options.version = BROWSER_API_VERSION;
	view_options.fonts = &options->fonts;
	view_options.callbacks = &callbacks;
	view_options.stack_base = stack_base;
	view_options.width = options->shell.width;
	view_options.height = options->shell.height;
	view_options.fetch = BROWSER_FETCH_AT_ONCE;
	if (options->async)
		view_options.fetch = BROWSER_FETCH_BACKGROUND;

	/*
	 * With --threads, a view of its own threads, as the window's: it
	 * fetches as the window does, every http and https page without
	 * blocking (as with --async; its iframes' threads fetch through the
	 * loader, which a view that reads every page at once has not), its
	 * scripts' navigations are let through by the link callback and its
	 * frames are drawn by the stand-in for the window's drawing.
	 */
	if (options->threads) {
		view_options.fetch = BROWSER_FETCH_BACKGROUND;
		callbacks.link = main_link;
		view_options.threading = BROWSER_THREADING_OWN;
		view_options.frame_wake = main_frame_wake;
		view_options.frame_wake_context = page;
		error = page->table->mutex_create(page->table->context, &page->lock);
		if (error == 0)
			error = page->table->cond_create(page->table->context, &page->cond);
		if (error != 0) {
			fprintf(stderr, "browser: cannot make a view: %s\n", wb_os_error_text(error));
			main_close(page);
			return 1;
		}
	}

	/* An instance of the page's own, destroyed after the view, so that requests kept alive as the page closes are waited for. */
	memset(&instance_options, 0, sizeof(instance_options));
	instance_options.version = BROWSER_API_VERSION;
	instance_options.download_folder = options->downloads;
	error = browser_instance_create(&instance_options, &page->instance);
	if (error != 0) {
		fprintf(stderr, "browser: cannot make a view: %s\n", wb_os_error_text(error));
		main_close(page);
		return 1;
	}
	view_options.instance = page->instance;

	/* The view. */
	error = browser_view_create(&view_options, &page->view);
	if (error != 0) {
		fprintf(stderr, "browser: cannot make a view: %s\n", wb_os_error_text(error));
		main_close(page);
		return 1;
	}

	/* The device pixels in a CSS pixel, when --device-scale gave it (the size is the view's, in device pixels). */
	if (options->device_scale != 1.0) {
		error = browser_view_resize_scaled(page->view, options->shell.width, options->shell.height, options->device_scale);
		if (error != 0) {
			fprintf(stderr, "browser: cannot set the scale: %s\n", wb_os_error_text(error));
			main_close(page);
			return 1;
		}
	}

	/* The screen's size the pages see, when --screen gave it. */
	if (options->screen_width != 0U)
		browser_view_set_screen(page->view, options->screen_width, options->screen_height);

	/* The color scheme the pages see (prefers-color-scheme), when --color-scheme gave the dark one. */
	if (options->dark)
		browser_view_set_color_scheme(page->view, BROWSER_COLOR_SCHEME_DARK);

	/* The counters of the view, when asked for. */
	if (options->stats)
		main_stats_start(page);

	/* With --gpu-first the view has its GPU before the page loads, as a window has. */
	if (options->gpu_first) {
		error = main_gpu_first(page);
		if (error != 0) {
			main_close(page);
			return 1;
		}
	}

	/* The stand-in for the window's drawing, while the page settles. */
	if (options->threads) {
		error = main_drawer_start(page);
		if (error != 0) {
			fprintf(stderr, "browser: cannot start the drawing: %s\n", wb_os_error_text(error));
			main_close(page);
			return 1;
		}
	}

	/* The page, running its scripts (a load that failed was said by the callback). */
	error = browser_view_load(page->view, options->shell.start);
	if (error != 0) {
		if (!page->failed)
			fprintf(stderr, "browser: cannot load %s: %s\n", options->shell.start, wb_os_error_text(error));
		main_close(page);
		return 1;
	}

	/* The page settled: fetched, its timers run, and laid out with its images when the mode needs that. */
	error = main_settle(page, flags);

	/* The drawing stands still from here (the mode draws or dumps the page at rest). */
	main_drawer_stop(page);
	if (error != 0) {
		if (!page->failed)
			fprintf(stderr, "browser: cannot run %s: %s\n", options->shell.start, wb_os_error_text(error));
		main_close(page);
		return 1;
	}

	/* The counters of the view after its last page settled (the drawing is still, so that none moves under the line). */
	main_stats_final(page);

	/* Succeeded: the page is ready for the mode. */
	return 0;
}

/*
 * Settles the page, and with --follow the navigations its scripts asked
 * for, each page settled in turn: the program's round carries out one in
 * a view of the caller's thread; in a view of its own threads they happen
 * as the page runs, as many as the link callback lets through.  Reports 0
 * or the settle's error.
 */
static int
main_settle(
	struct main_page *page,
	unsigned flags)
{
	const struct main_options *options;
	unsigned followed;
	unsigned started;
	unsigned allowed;
	int error;

	/* The first page. */
	options = page->options;
	error = main_settle_once(page, flags);

	/* The marks the first page reached. */
	main_stats_marks(page);

	/* Each navigation the scripts asked for, while --follow allows. */
	for (followed = 0; error == 0 && followed < options->follow; followed++) {
		/* A view of its own threads followed it already: a page that came since the last settle is settled again. */
		if (options->threads) {
			allowed = portable_atomic_load(&page->allowed, PORTABLE_ACQUIRE);
			if (allowed == page->settled)
				break;
			page->settled = allowed;
			error = main_settle_once(page, flags);
			main_stats_marks(page);
			continue;
		}

		/* A view of the caller's thread follows it in the program's round. */
		started = page->started;
		browser_view_process(page->view);
		if (page->started == started)
			break;
		error = main_settle_once(page, flags);
		main_stats_marks(page);
	}

	/* A settle that failed. */
	if (error != 0)
		return error;

	/* Succeeded: the page is at rest. */
	return 0;
}

/*
 * Settles the view for the budget.  A page that did not come to rest in
 * time (a request that never ends) is told to standard error, and the mode
 * goes on with the page as it is.  Reports 0 or the settle's error.
 */
static int
main_settle_view(
	struct main_page *page,
	double budget,
	unsigned flags)
{
	int error;

	/* The settle. */
	error = browser_view_settle(page->view, budget, flags);

	/* The page as it is now is what the mode shows. */
	if (error == ETIMEDOUT) {
		fprintf(stderr, "browser: the page did not come to rest; it goes on as it is\n");
		return 0;
	}
	if (error != 0)
		return error;

	/* Succeeded: the page is at rest. */
	return 0;
}

/*
 * Settles the page shown once, answering the full screen it asked for
 * meanwhile and settling it again after each answer (a bounded number of
 * times, as it may ask again from its events).  Reports 0 or the settle's or
 * the answer's error.
 */
static int
main_settle_once(
	struct main_page *page,
	unsigned flags)
{
	unsigned answered;
	int error;

	/* The settle. */
	error = main_settle_view(page, page->options->settle_budget, flags);
	if (error != 0)
		return error;

	/* Each request answered, then the page settled again. */
	for (answered = 0; page->fullscreen_asked && answered < MAIN_FULLSCREEN_ANSWERS; answered++) {
		error = main_fullscreen_answer(page);
		if (error != 0)
			return error;
		error = main_settle_view(page, page->options->settle_budget, flags);
		if (error != 0)
			return error;
	}

	/* Succeeded: the page is at rest. */
	return 0;
}

/* The fullscreen callback: the request is marked, and answered once the page settled (not from inside the view's call). */
static int
main_fullscreen(
	void *context,
	struct browser_view *view,
	int on)
{
	struct main_page *page;

	UNUSED_PARAMETER(view);

	/* Marked for the settle to answer. */
	page = context;
	page->fullscreen_asked = 1;
	page->fullscreen_on = on;

	/* Succeeded: the program can. */
	return 0;
}

/*
 * Answers the page's request as a window that grants at once does: with
 * --screen the view takes the screen's size for the full screen and its own
 * size back on leaving, then it is told the state.  Reports 0 or the resize's
 * error.
 */
static int
main_fullscreen_answer(
	struct main_page *page)
{
	const struct main_options *options;
	enum browser_fullscreen state;
	double width;
	double height;
	int error;

	/* The view's own size in device pixels at its scale, unless the screen's takes its place. */
	options = page->options;
	page->fullscreen_asked = 0;
	width = (double)options->shell.width * page->scale / options->device_scale;
	height = (double)options->shell.height * page->scale / options->device_scale;
	state = BROWSER_FULLSCREEN_NONE;
	if (page->fullscreen_on) {
		state = BROWSER_FULLSCREEN_PAGE;
		if (options->screen_width != 0U) {
			width = (double)options->screen_width * page->scale;
			height = (double)options->screen_height * page->scale;
		}
	}

	/* A view has a pixel at least. */
	if (width < 1.0)
		width = 1.0;
	if (height < 1.0)
		height = 1.0;

	/* Only a screen given changes the size; the state follows it. */
	if (options->screen_width != 0U) {
		error = browser_view_resize_scaled(page->view, (unsigned)(width + 0.5), (unsigned)(height + 0.5), page->scale);
		if (error != 0)
			return error;
	}
	browser_view_set_fullscreen(page->view, state);
	page->fullscreen_held = state == BROWSER_FULLSCREEN_PAGE;

	/* Succeeded: the page is answered. */
	return 0;
}

/* Ends the page of a headless mode: the stand-in drawing, the view, and the drawing's lock and condition. */
static void
main_close(
	struct main_page *page)
{
	/* The drawing first, which draws from the view. */
	main_drawer_stop(page);

	/* The view lets go of the GPU --gpu-first gave it before its image and device end. */
	if (page->offscreen != NULL) {
		if (page->view != NULL)
			browser_view_set_gpu(page->view, NULL);
		browser_offscreen_destroy(page->offscreen);
		page->offscreen = NULL;
	}

	/* The view, after which nothing wakes the drawing. */
	if (page->view != NULL)
		browser_view_destroy(page->view);
	page->view = NULL;

	/* The downloads asked for, waited for and told before the instance, which would cancel them, goes. */
	if (page->instance != NULL && page->options->downloads != NULL)
		main_downloads_report(page);

	/* Its instance, which gives the requests kept alive a second to end. */
	if (page->instance != NULL)
		(void)browser_instance_destroy(page->instance);
	page->instance = NULL;

	/* The counters read last. */
	free(page->stats);
	page->stats = NULL;

	/* The drawing's lock and condition. */
	if (page->cond != NULL)
		page->table->cond_destroy(page->table->context, page->cond);
	if (page->lock != NULL)
		page->table->mutex_destroy(page->table->context, page->lock);
	page->cond = NULL;
	page->lock = NULL;
}

/* Waits for the downloads under way, then writes a line for each. */
static void
main_downloads_report(
	struct main_page *page)
{
	struct main_downloads seen;
	void *lock;
	void *cond;
	uint64_t begin;
	uint64_t now;
	uint64_t passed;
	int error;

	/* A lock and a condition of the program's, to wait on between two looks. */
	lock = NULL;
	cond = NULL;
	error = page->table->mutex_create(page->table->context, &lock);
	if (error == 0)
		error = page->table->cond_create(page->table->context, &cond);

	/* Looks until none is under way, or the wait has been long enough. */
	begin = kl_clock_us();
	passed = 0;
	while (error == 0 && passed < MAIN_DOWNLOAD_WAIT_MS) {
		seen.going = 0;
		(void)browser_downloads_read(page->instance, main_downloads_count, &seen);
		if (seen.going == 0)
			break;
		page->table->mutex_lock(page->table->context, lock);

		(void)page->table->cond_wait_for(page->table->context, cond, lock, MAIN_DOWNLOAD_POLL_MS);

		page->table->mutex_unlock(page->table->context, lock);
		now = kl_clock_us();
		passed = (now - begin) / 1000U;
	}

	/* A line for each, as they stand. */
	(void)browser_downloads_read(page->instance, main_downloads_print, NULL);
	fflush(stdout);

	/* The wait's lock and condition. */
	if (cond != NULL)
		page->table->cond_destroy(page->table->context, cond);
	if (lock != NULL)
		page->table->mutex_destroy(page->table->context, lock);
}

/* Counts a download still under way. */
static void
main_downloads_count(
	void *context,
	const struct browser_download *download)
{
	struct main_downloads *seen;

	/* Only those under way are waited for. */
	seen = context;
	if (download->state == BROWSER_DOWNLOAD_GOING)
		seen->going++;
}

/* Writes the line of one download. */
static void
main_downloads_print(
	void *context,
	const struct browser_download *download)
{
	const char *state;
	const char *error;

	UNUSED_PARAMETER(context);

	/* Its state in a word. */
	state = "going";
	if (download->state == BROWSER_DOWNLOAD_DONE)
		state = "done";
	else if (download->state == BROWSER_DOWNLOAD_FAILED)
		state = "failed";
	else if (download->state == BROWSER_DOWNLOAD_CANCELED)
		state = "canceled";

	/* Why it failed, when it did. */
	error = "-";
	if (download->state == BROWSER_DOWNLOAD_FAILED)
		error = wb_os_error_text(download->error);

	/* The line; the URL is not told. */
	printf("DOWNLOAD state=%s bytes=%llu error=%s name=%s\n", state, (unsigned long long)download->received, error, download->name);
}

/* Makes the place the counters are read into (they are large) and notes the engine's clock, which the STATS line counts from. */
static void
main_stats_start(
	struct main_page *page)
{
	int error;

	/* The place for a reading. */
	page->stats = calloc(1U, sizeof(*page->stats));
	if (page->stats == NULL) {
		fprintf(stderr, "browser: no memory for the statistics: %s\n", wb_os_error_text(ENOMEM));
		return;
	}

	/* The engine's clock now. */
	page->stats->version = BROWSER_STATS_VERSION;
	error = browser_view_stats(page->view, page->stats);
	if (error != 0)
		return;
	page->stats_start_us = stats_value(page->stats, "clock.now.us", 0);
}

/* Writes the MARK lines of the marks the page reached that were not written, after a settle (with --stats). */
static void
main_stats_marks(
	struct main_page *page)
{
	int error;

	/* Nothing is written without --stats. */
	if (page->stats == NULL)
		return;

	/* The counters now. */
	page->stats->version = BROWSER_STATS_VERSION;
	error = browser_view_stats(page->view, page->stats);
	if (error != 0)
		return;

	/* The marks. */
	stats_marks_write(stderr, page->stats, &page->stats_nav, page->stats_written);
}

/* Writes the marks not written yet and the STATS line (final) of the counters, after the last page settled (with --stats). */
static void
main_stats_final(
	struct main_page *page)
{
	int64_t now;
	int error;

	/* Nothing is written without --stats. */
	if (page->stats == NULL)
		return;

	/* The counters now. */
	page->stats->version = BROWSER_STATS_VERSION;
	error = browser_view_stats(page->view, page->stats);
	if (error != 0)
		return;

	/* The marks that came after the last settle, then the line. */
	stats_marks_write(stderr, page->stats, &page->stats_nav, page->stats_written);
	now = stats_value(page->stats, "clock.now.us", page->stats_start_us);
	stats_line_write(stderr, page->stats, "final", (uint64_t)(now - page->stats_start_us), NULL, 0U);
}

/* Writes the STATS line (drawn) of the counters after the page was drawn in a render mode, which the line before the drawing lacks (with --stats). */
static void
main_stats_drawn(
	struct main_page *page)
{
	int64_t now;
	int error;

	/* Nothing is written without --stats. */
	if (page->stats == NULL)
		return;

	/* The counters now. */
	page->stats->version = BROWSER_STATS_VERSION;
	error = browser_view_stats(page->view, page->stats);
	if (error != 0)
		return;

	/* The line. */
	now = stats_value(page->stats, "clock.now.us", page->stats_start_us);
	stats_line_write(stderr, page->stats, "drawn", (uint64_t)(now - page->stats_start_us), NULL, 0U);
}

/* Starts the stand-in for the window's drawing thread of a view of its own threads; reports 0 or why not. */
static int
main_drawer_start(
	struct main_page *page)
{
	int error;

	/* The thread, by the program's table as the window's is. */
	page->ending = 0;
	error = page->table->start(page->table->context, "browser-draw", 0, main_drawer_run, page, &page->drawer);
	if (error != 0) {
		page->drawer = NULL;
		return error;
	}

	/* Succeeded: it draws each committed frame. */
	return 0;
}

/* Stops the stand-in drawing (when it runs) and joins it. */
static void
main_drawer_stop(
	struct main_page *page)
{
	/* Nothing runs. */
	if (page->drawer == NULL)
		return;

	/* The end, told. */
	page->table->mutex_lock(page->table->context, page->lock);

	page->ending = 1;
	page->table->cond_signal(page->table->context, page->cond);

	page->table->mutex_unlock(page->table->context, page->lock);

	/* Joined. */
	page->table->join(page->table->context, page->drawer);
	page->drawer = NULL;
}

/*
 * The stand-in for the window's drawing thread: waits for a committed
 * frame, draws it with the CPU as the window does without the GPU, and
 * tells the view of its present (the chance for the page's animation
 * frames) at the pace of a display, until it is told to end.
 */
static void
main_drawer_run(
	void *argument)
{
	struct main_page *page;
	uint32_t *pixels;
	uint64_t due;
	unsigned width;
	unsigned height;
	int ending;
	int error;

	/* The picture, at the viewport's size. */
	page = argument;
	width = page->options->shell.width;
	height = page->options->shell.height;
	pixels = calloc((size_t)width * (size_t)height, sizeof(uint32_t));
	due = 0;

	/* Each frame committed, until the end. */
	for (;;) {
		/* The wait. */
		page->table->mutex_lock(page->table->context, page->lock);

		while (!page->woken && !page->ending)
			page->table->cond_wait(page->table->context, page->cond, page->lock);
		page->woken = 0;
		ending = page->ending;

		page->table->mutex_unlock(page->table->context, page->lock);

		/* The end. */
		if (ending)
			break;

		/* The frame drawn and presented (without a picture, only presented). */
		error = 0;
		if (pixels != NULL)
			error = browser_view_render_pixels(page->view, pixels, width, height, (size_t)width * sizeof(uint32_t));
		if (error != 0)
			continue;

		/* Shown when the display would take it. */
		main_drawer_pace(page, &due);
		browser_view_presented(page->view, 0);
	}

	/* The picture goes. */
	free(pixels);
}

/*
 * Waits until a display of 60 frames a second would show the next frame, or
 * the drawing is to end.  *due is when that is (0 before the first frame);
 * it becomes the time of the frame after.
 */
static void
main_drawer_pace(
	struct main_page *page,
	uint64_t *due)
{
	uint64_t now;
	uint32_t left;

	/* The rest of the last frame's time (a wake for a newer frame does not end it). */
	page->table->mutex_lock(page->table->context, page->lock);

	now = kl_clock_us();
	while (now < *due && !page->ending) {
		left = (uint32_t)((*due - now + 999U) / 1000U);
		(void)page->table->cond_wait_for(page->table->context, page->cond, page->lock, left);
		now = kl_clock_us();
	}

	page->table->mutex_unlock(page->table->context, page->lock);

	/* The next frame's time: one frame on, or from now after a pause. */
	if (now >= *due + MAIN_FRAME_US)
		*due = now;
	*due += MAIN_FRAME_US;
}

/* The view's frame wake (on its thread): the stand-in drawing has a committed frame to draw. */
static void
main_frame_wake(
	void *context)
{
	struct main_page *page;

	/* The news, under the drawing's lock. */
	page = context;
	page->table->mutex_lock(page->table->context, page->lock);

	page->woken = 1;
	page->table->cond_signal(page->table->context, page->cond);

	page->table->mutex_unlock(page->table->context, page->lock);
}

/*
 * The link callback of a view of its own threads (on its script thread):
 * a navigation of the page's scripts is let through while --follow
 * allows more, as the program's round of a view of the caller's thread
 * carries them out.
 */
static enum browser_policy
main_link(
	void *context,
	struct browser_view *view,
	const char *href)
{
	struct main_page *page;
	unsigned allowed;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(href);

	/* One more, while --follow allows. */
	page = context;
	allowed = portable_atomic_load(&page->allowed, PORTABLE_ACQUIRE);
	if (allowed >= page->options->follow)
		return BROWSER_POLICY_DENY;
	portable_atomic_store(&page->allowed, allowed + 1U, PORTABLE_RELEASE);

	/* Followed. */
	return BROWSER_POLICY_ALLOW;
}

/*
 * The view's committed callback: a page that came is counted, as --follow
 * sees by it a navigation to a page read at once, whose load is not told.
 */
static void
main_committed(
	void *context,
	struct browser_view *view)
{
	struct main_page *page;

	UNUSED_PARAMETER(view);

	/* A view of its own threads counts its navigations in the link callback. */
	page = context;
	if (page->options->threads)
		return;
	page->started++;
}

/* The view's load callback: a load that failed, and why (the TLS reason for an https page). */
static void
main_loaded(
	void *context,
	struct browser_view *view,
	enum browser_load_state state,
	const char *url,
	int error,
	const char *reason)
{
	struct main_page *page;
	const char *location;

	UNUSED_PARAMETER(view);

	/* A load that starts is counted (--follow sees whether a navigation was carried out). */
	page = context;
	if (state == BROWSER_LOAD_STARTED)
		page->started++;

	/* Only a failure is said. */
	if (state != BROWSER_LOAD_FAILED)
		return;

	/*
	 * The line, by the location that failed (a navigation of the page's
	 * scripts, or the command line's); a failure that names none (a step
	 * in the history) is said by the command line's.
	 */
	location = url;
	if (location == NULL || location[0] == '\0')
		location = page->options->shell.start;
	fprintf(stderr, "browser: cannot load %s: %s", location, wb_os_error_text(error));
	if (reason[0] != '\0')
		fprintf(stderr, " (%s)", reason);
	fputc('\n', stderr);

	/* The mode ends without saying it again. */
	page->failed = 1;
}

/* The view's console callback of --run: the line as it is, on standard output. */
static void
main_console_out(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	struct main_page *page;
	size_t written;
	int newline;
	int flushed;

	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(level);

	/* A failed write is retained until the enclosing --run call returns. */
	page = context;
	written = fwrite(text, 1, length, stdout);
	newline = fputc('\n', stdout);
	flushed = fflush(stdout);
	if (written != length || newline == EOF || flushed != 0)
		page->output_failed = 1;
}

/* The view's console callback of the other modes: the line on standard error, marked as the console's. */
static void
main_console_err(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(view);
	UNUSED_PARAMETER(level);

	/* The line. */
	fprintf(stderr, "console: %.*s\n", (int)length, text);
}

/*
 * Draws the view with the GPU renderer into an offscreen image (a device
 * of the engine's own: given, which --gpu-first made and keeps, or one made
 * here) and reads it back into pixels (width by height, packed rows); says
 * why on standard error when it cannot.  A view of its own threads (threads)
 * draws its latest committed frame, as the window's drawing thread does.
 */
static int
main_draw_gpu(
	struct browser_view *view,
	struct browser_offscreen *given,
	int threads,
	unsigned frames,
	uint32_t *pixels,
	unsigned width,
	unsigned height)
{
	struct browser_offscreen *offscreen;
	struct browser_gpu_failure failure;
	struct browser_target target;
	struct browser_gpu gpu;
	unsigned frame;
	int error;

	/* The offscreen image and its device, unless given; a Vulkan call that failed is named. */
	offscreen = given;
	error = 0;
	if (offscreen == NULL)
		error = browser_offscreen_create(width, height, &offscreen, &failure);
	if (error == EIO) {
		fprintf(stderr, "browser: cannot draw on the GPU: %s failed (%d)\n", failure.operation, (int)failure.result);
		return error;
	} else if (error != 0) {
		fprintf(stderr, "browser: cannot draw on the GPU: %s\n", wb_os_error_text(error));
		return error;
	}

	/* The view draws into it with its device (which a given one has already), and waits for the drawing. */
	browser_offscreen_target(offscreen, &gpu, &target);
	if (given == NULL)
		browser_view_set_gpu(view, &gpu);
	for (frame = 0; error == 0 && frame < frames; frame++) {
		/* The groups the page turns are turned a further ten degrees in each frame after the first (the page is the same, so what the first drew of them is kept). */
		browser_view_turn_groups(view, 10.0f * (float)frame);
		if (threads) {
			error = main_draw_gpu_frame(view, &gpu, &target);
		} else {
			error = browser_view_draw(view, &target, VK_NULL_HANDLE, VK_NULL_HANDLE);
		}
	}
	browser_view_turn_groups(view, 0.0f);
	if (error == EIO) {
		browser_view_gpu_failure(view, &failure);
		fprintf(stderr, "browser: cannot draw on the GPU: %s failed (%d)\n", failure.operation, (int)failure.result);
	} else if (error != 0) {
		fprintf(stderr, "browser: cannot draw on the GPU: %s\n", wb_os_error_text(error));
	}

	/* The picture read back. */
	if (error == 0) {
		error = browser_offscreen_read(offscreen, pixels, (size_t)width * sizeof(uint32_t), &failure);
		if (error != 0)
			fprintf(stderr, "browser: cannot read the GPU's picture: %s failed (%d)\n", failure.operation, (int)failure.result);
	}

	/* The view lets the device go before the offscreen image and its device end; a given one is closed with the page. */
	if (given == NULL) {
		browser_view_set_gpu(view, NULL);
		browser_offscreen_destroy(offscreen);
	}
	if (error != 0)
		return error;

	/* Succeeded: the pixels hold the picture. */
	return 0;
}

/*
 * Draws the latest committed frame of a view of its own threads into an
 * image on the GPU: records it into a command buffer of the program's,
 * submits it on the device's queue and waits for it, as the window's
 * drawing thread does.  Reports 0, the view's error, or EIO when a Vulkan
 * call failed.
 */
static int
main_draw_gpu_frame(
	struct browser_view *view,
	const struct browser_gpu *gpu,
	const struct browser_target *target)
{
	VkCommandPoolCreateInfo pool_info;
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkFenceCreateInfo fence_info;
	VkSubmitInfo submit;
	VkCommandPool pool;
	VkCommandBuffer commands;
	VkFence fence;
	VkQueue queue;
	VkResult result;
	uint64_t serial;
	int error;

	/* The commands, from the queue family the view draws with. */
	memset(&pool_info, 0, sizeof(pool_info));
	pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_info.queueFamilyIndex = gpu->queue_family;
	result = vkCreateCommandPool(gpu->device, &pool_info, NULL, &pool);
	if (result != VK_SUCCESS)
		return EIO;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;
	result = vkAllocateCommandBuffers(gpu->device, &allocate, &commands);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}

	/* The frame recorded between the program's begin and end. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(commands, &begin);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}

	/* Records the frame's commands, then ends the recording. */
	error = browser_view_render(view, target, commands, &serial);
	result = vkEndCommandBuffer(commands);
	if (error == 0 && result != VK_SUCCESS)
		error = EIO;
	if (error != 0) {
		browser_view_submitted(view, 0);
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return error;
	}

	/* Submitted on the device's queue and waited for. */
	memset(&fence_info, 0, sizeof(fence_info));
	fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(gpu->device, &fence_info, NULL, &fence);
	if (result != VK_SUCCESS) {
		vkDestroyCommandPool(gpu->device, pool, NULL);
		return EIO;
	}

	/* Takes the queue the work is submitted to. */
	vkGetDeviceQueue(gpu->device, gpu->queue_family, 0, &queue);
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &commands;
	result = vkQueueSubmit(queue, 1, &submit, fence);
	browser_view_submitted(view, result == VK_SUCCESS);
	if (result == VK_SUCCESS)
		result = vkWaitForFences(gpu->device, 1, &fence, VK_TRUE, UINT64_MAX);

	/* The finished commands and their fence go. */
	vkDestroyFence(gpu->device, fence, NULL);
	vkDestroyCommandPool(gpu->device, pool, NULL);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the image holds the frame. */
	return 0;
}

/* Writes pixels (0xAARRGGBB, packed rows) as a binary PPM file. */
static int
main_write_ppm(
	const char *path,
	const uint32_t *pixels,
	unsigned width,
	unsigned height)
{
	unsigned char sample[3];
	size_t count;
	size_t index;
	size_t written;
	FILE *file;
	int header;
	int failed;
	int closed;
	int error;

	/* The file. */
	file = fopen(path, "wb");
	if (file == NULL)
		return errno;

	/* The header: the magic, the size and the largest sample. */
	header = fprintf(file, "P6\n%u %u\n255\n", width, height);
	error = 0;
	if (header < 0)
		error = EIO;

	/* Each pixel's red, green and blue, while the writes go through. */
	count = (size_t)width * (size_t)height;
	for (index = 0; index < count && error == 0; index++) {
		sample[0] = (unsigned char)(pixels[index] >> 16);
		sample[1] = (unsigned char)(pixels[index] >> 8);
		sample[2] = (unsigned char)pixels[index];
		written = fwrite(sample, 1, sizeof(sample), file);
		if (written != sizeof(sample))
			error = EIO;
	}

	/* A write that failed, or a close that did. */
	failed = ferror(file);
	if (failed && error == 0)
		error = EIO;
	closed = fclose(file);
	if (closed != 0 && error == 0)
		error = errno;
	if (error != 0)
		return error;

	/* Succeeded: the file holds the picture. */
	return 0;
}

/* Reads the command line into options; returns EINVAL for a word it does not know. */
static int
main_parse(
	int argc,
	char **argv,
	struct main_options *options)
{
	const char *value;
	int differs;
	int index;
	int kind;
	int dump;
	int error;

	/* Starts from the window mode with the default size, and the system's fonts. */
	memset(options, 0, sizeof(*options));
	options->mode = MAIN_MODE_WINDOW;
	options->shell.width = MAIN_DEFAULT_WIDTH;
	options->shell.height = MAIN_DEFAULT_HEIGHT;
	options->settle_budget = MAIN_SETTLE_BUDGET;
	options->frames = 1U;
	options->device_scale = 1.0;

	/* Takes each word in turn. */
	for (index = 1; index < argc; index++) {
		/* The informational modes. */
		differs = strcmp(argv[index], "--version");
		if (differs == 0) {
			options->mode = MAIN_MODE_VERSION;
			continue;
		}

		/* The help. */
		differs = strcmp(argv[index], "--help");
		if (differs == 0) {
			options->mode = MAIN_MODE_HELP;
			continue;
		}

		/* Running a page for its console. */
		differs = strcmp(argv[index], "--run");
		if (differs == 0) {
			options->mode = MAIN_MODE_RUN_PAGE;
			continue;
		}

		/* The headless dumps of a page. */
		value = main_value(argv[index], "--dump=");
		if (value != NULL) {
			/* Finds the dump's name among the known ones. */
			for (dump = 0; main_dumps[dump].name != NULL; dump++) {
				differs = strcmp(value, main_dumps[dump].name);
				if (differs == 0)
					break;
			}

			/* A name that is not known is refused. */
			if (main_dumps[dump].name == NULL) {
				fprintf(stderr, "browser: unknown dump %s\n", value);
				return EINVAL;
			}

			/* The dump's mode. */
			options->mode = main_dumps[dump].mode;
			continue;
		}

		/* The headless drawing of a page. */
		differs = strcmp(argv[index], "--render");
		if (differs == 0) {
			options->mode = MAIN_MODE_RENDER;
			continue;
		}

		/* The same with the GPU renderer. */
		differs = strcmp(argv[index], "--render-gpu");
		if (differs == 0) {
			options->mode = MAIN_MODE_RENDER_GPU;
			continue;
		}

		/* The headless run of a script. */
		differs = strcmp(argv[index], "--js");
		if (differs == 0) {
			options->mode = MAIN_MODE_RUN_JS;
			continue;
		}

		/* How a script is parsed: as a module, or as strict code. */
		differs = strcmp(argv[index], "--module");
		if (differs == 0) {
			options->parse |= BROWSER_SCRIPT_MODULE;
			continue;
		}

		/* As strict code. */
		differs = strcmp(argv[index], "--strict");
		if (differs == 0) {
			options->parse |= BROWSER_SCRIPT_STRICT;
			continue;
		}

		/* Every function that can be is compiled when it is first called (and, for a dump of the code, all of them before it is written). */
		differs = strcmp(argv[index], "--lazy-all");
		if (differs == 0) {
			options->parse |= BROWSER_SCRIPT_LAZY_ALL;
			continue;
		}

		/* The headless modes run the page on the view's own threads, as the window does. */
		differs = strcmp(argv[index], "--threads");
		if (differs == 0) {
			options->threads = 1;
			continue;
		}

		/* The headless modes give the view its GPU before the page loads. */
		differs = strcmp(argv[index], "--gpu-first");
		if (differs == 0) {
			options->gpu_first = 1;
			continue;
		}

		/* The headless modes fetch the page and its images with the asynchronous loader. */
		differs = strcmp(argv[index], "--async");
		if (differs == 0) {
			options->async = 1;
			continue;
		}

		/* The headless modes write the counters of the view to standard error. */
		differs = strcmp(argv[index], "--stats");
		if (differs == 0) {
			options->stats = 1;
			continue;
		}

		/* How many navigations of the page's scripts a headless mode carries out. */
		value = main_value(argv[index], "--follow=");
		if (value != NULL) {
			if (value[0] < '0' || value[0] > '9' || value[1] != '\0') {
				fprintf(stderr, "browser: --follow takes 0 to 9\n");
				return EINVAL;
			}

			/* Keeps the number of links to follow. */
			options->follow = (unsigned)(value[0] - '0');
			continue;
		}

		/* The folder the page's files are saved into. */
		value = main_value(argv[index], "--downloads=");
		if (value != NULL) {
			options->downloads = value;
			continue;
		}

		/* How many times --render-gpu draws the page (a test of the pictures of its turned groups). */
		value = main_value(argv[index], "--render-frames=");
		if (value != NULL) {
			error = main_parse_frames(value, &options->frames);
			if (error != 0)
				return error;
			continue;
		}

		/* The virtual clock budget for headless page tasks. */
		value = main_value(argv[index], "--settle-ms=");
		if (value != NULL) {
			error = main_parse_budget(value, &options->settle_budget);
			if (error != 0)
				return error;

			continue;
		}

		/* The file a drawing goes to. */
		value = main_value(argv[index], "--output=");
		if (value != NULL) {
			options->output = value;
			continue;
		}

		/* The fonts. */
		value = main_value(argv[index], "--font=");
		if (value != NULL) {
			options->fonts.sans = value;
			continue;
		}

		/* The monospace font. */
		value = main_value(argv[index], "--mono-font=");
		if (value != NULL) {
			options->fonts.mono = value;
			continue;
		}

		/* The fallback font. */
		value = main_value(argv[index], "--fallback-font=");
		if (value != NULL) {
			options->fonts.fallback = value;
			continue;
		}

		/* A CA file for https besides the system's roots. */
		value = main_value(argv[index], "--ca-file=");
		if (value != NULL) {
			error = browser_add_ca_file(value);
			if (error != 0)
				return error;

			continue;
		}

		/* The window drawn with the CPU, without trying the GPU. */
		differs = strcmp(argv[index], "--no-gpu");
		if (differs == 0) {
			options->shell.no_gpu = 1;
			continue;
		}

		/* A video kept in the page's frame, never shown under the window. */
		differs = strcmp(argv[index], "--no-video-layer");
		if (differs == 0) {
			options->shell.no_video_layer = 1;
			continue;
		}

		/* A program with no full screen, for a page's requests (the headless modes). */
		differs = strcmp(argv[index], "--no-fullscreen");
		if (differs == 0) {
			options->no_fullscreen = 1;
			continue;
		}

		/* The Wayland display to connect to. */
		value = main_value(argv[index], "--display=");
		if (value != NULL) {
			options->shell.display = value;
			continue;
		}

		/* The window's width. */
		value = main_value(argv[index], "--width=");
		if (value != NULL) {
			error = main_parse_size(value, &options->shell.width);
			if (error != 0)
				return error;

			continue;
		}

		/* The window's height. */
		value = main_value(argv[index], "--height=");
		if (value != NULL) {
			error = main_parse_size(value, &options->shell.height);
			if (error != 0)
				return error;

			continue;
		}

		/* The screen's size in CSS pixels (device-width, screen). */
		value = main_value(argv[index], "--screen=");
		if (value != NULL) {
			error = main_parse_screen(value, &options->screen_width, &options->screen_height);
			if (error != 0)
				return error;

			continue;
		}

		/* The color scheme of the view the headless pages are shown in. */
		value = main_value(argv[index], "--color-scheme=");
		if (value != NULL) {
			if (strcmp(value, "dark") == 0)
				options->dark = 1;
			else if (strcmp(value, "light") == 0)
				options->dark = 0;
			else {
				fprintf(stderr, "browser: --color-scheme takes light or dark\n");
				return EINVAL;
			}
			continue;
		}

		/* The device pixels in a CSS pixel the headless pages are shown in. */
		value = main_value(argv[index], "--device-scale=");
		if (value != NULL) {
			error = main_parse_scale(value, "--device-scale", &options->device_scale);
			if (error != 0)
				return error;

			continue;
		}

		/* The device pixels in a CSS pixel the page is shown in once it settled (--run). */
		value = main_value(argv[index], "--rescale=");
		if (value != NULL) {
			error = main_parse_scale(value, "--rescale", &options->rescale);
			if (error != 0)
				return error;

			continue;
		}

		/* A click at a place of the view (--run). */
		value = main_value(argv[index], "--click=");
		if (value != NULL) {
			error = main_parse_click(value, options);
			if (error != 0)
				return error;

			continue;
		}

		/* A turn of the wheel or a scroll gesture (--run), checked now and carried out in the order given. */
		value = main_value(argv[index], "--wheel=");
		kind = MAIN_GESTURE_WHEEL;
		if (value == NULL) {
			value = main_value(argv[index], "--drag=");
			kind = MAIN_GESTURE_DRAG;
		}
		if (value == NULL) {
			value = main_value(argv[index], "--fling=");
			kind = MAIN_GESTURE_FLING;
		}
		if (value == NULL) {
			value = main_value(argv[index], "--pad=");
			kind = MAIN_GESTURE_PAD;
		}
		if (value != NULL) {
			error = main_gesture(NULL, value, kind, 0U);
			if (error != 0)
				return error;
			if (options->gesture_count == MAIN_GESTURES) {
				fprintf(stderr, "browser: too many --wheel, --drag, --fling and --pad\n");
				return EINVAL;
			}

			options->gestures[options->gesture_count] = value;
			options->gesture_kind[options->gesture_count] = kind;
			options->gesture_count++;
			continue;
		}

		/* Keys pressed and let go at the focused element (--run), checked now. */
		value = main_value(argv[index], "--key=");
		if (value != NULL) {
			error = main_keys(NULL, value);
			if (error != 0)
				return error;

			options->keys = value;
			continue;
		}

		/* Steps of the pointer, the fingers and the keys (--run), checked now. */
		value = main_value(argv[index], "--steps=");
		if (value != NULL) {
			error = main_steps(NULL, value);
			if (error != 0)
				return error;

			options->steps = value;
			continue;
		}

		/* An unknown option is refused. */
		if (argv[index][0] == '-') {
			fprintf(stderr, "browser: unknown option %s\n", argv[index]);
			return EINVAL;
		}

		/* The one word that is not an option is the page to open. */
		if (options->shell.start != NULL) {
			fprintf(stderr, "browser: more than one page given\n");
			return EINVAL;
		}

		/* Remembers the page. */
		options->shell.start = argv[index];
	}

	/* Succeeded: options holds the request. */
	return 0;
}

/* Reads a bounded virtual-time budget in milliseconds. */
static int
main_parse_budget(
	const char *text,
	double *budget)
{
	unsigned long milliseconds;
	const char *digit;
	char *end;

	/* Accepts only decimal digits, including zero for tasks already due. */
	if (text[0] == '\0')
		return EINVAL;

	/* Refuses signs, whitespace and fractional or non-finite input. */
	for (digit = text; *digit != '\0'; digit++) {
		/* Each character must belong to the decimal representation. */
		if (*digit < '0' || *digit > '9')
			return EINVAL;
	}

	/* Reads the complete budget without allowing overflow. */
	errno = 0;
	milliseconds = strtoul(text, &end, 10);
	if (errno != 0 || *end != '\0')
		return EINVAL;

	/* Keeps caller-selected execution finite. */
	if (milliseconds > MAIN_MAX_SETTLE_BUDGET)
		return EINVAL;

	/* Publishes the validated clock limit. */
	*budget = (double)milliseconds;

	/* Succeeded: the caller has a finite headless clock budget. */
	return 0;
}

/* Reads a window size in pixels. */
static int
main_parse_size(
	const char *text,
	unsigned *size)
{
	unsigned long value;
	char *end;

	/* Reads the decimal number, which must be the whole word. */
	errno = 0;
	value = strtoul(text, &end, 10);
	if (errno != 0 ||
	    end == text ||
	    *end != '\0') {
		fprintf(stderr, "browser: %s is not a size\n", text);
		return EINVAL;
	}

	/* Refuses a size of nothing or past what a window can be. */
	if (value == 0 || value > MAIN_MAX_SIZE) {
		fprintf(stderr, "browser: size %s is out of range\n", text);
		return EINVAL;
	}

	/* Succeeded: the size fits. */
	*size = (unsigned)value;
	return 0;
}

/* Reads a device scale, a number from 0.25 to 8 (option is the name the error names). */
static int
main_parse_scale(
	const char *text,
	const char *option,
	double *scale)
{
	double value;
	char *end;

	/* A number that ends the word, in the range a view takes. */
	errno = 0;
	value = strtod(text, &end);
	if (errno != 0 || end == text || *end != '\0' || !(value >= 0.25 && value <= 8.0)) {
		fprintf(stderr, "browser: %s takes 0.25 to 8\n", option);
		return EINVAL;
	}

	/* Succeeded: the scale fits. */
	*scale = value;
	return 0;
}

/* Reads the place of a click, X,Y in the view's pixels. */
static int
main_parse_click(
	const char *text,
	struct main_options *options)
{
	static const char *const names[] = { "shift", "ctrl", "alt", "meta" };
	static const uint32_t bits[] = { BROWSER_MOD_SHIFT, BROWSER_MOD_CTRL, BROWSER_MOD_ALT, BROWSER_MOD_META };
	const char *plus;
	double x;
	double y;
	char *end;
	uint32_t modifiers;
	size_t length;
	unsigned index;
	int matched;

	if (options->click_count >= MAIN_CLICKS) {
		fprintf(stderr, "browser: too many --click options\n");
		return EINVAL;
	}

	/* Optional modifier prefixes separated by '+', before X,Y. */
	modifiers = 0U;
	for (;;) {
		plus = strchr(text, '+');
		if (plus == NULL)
			break;
		length = (size_t)(plus - text);
		matched = 0;
		for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
			if (strlen(names[index]) == length && strncmp(text, names[index], length) == 0) {
				modifiers |= bits[index];
				matched = 1;
				break;
			}
		}
		if (!matched) {
			fprintf(stderr, "browser: %s is not a click modifier\n", text);
			return EINVAL;
		}
		text = plus + 1;
	}

	/* Two numbers with a comma between. */
	errno = 0;
	x = strtod(text, &end);
	if (errno != 0 || end == text || *end != ',') {
		fprintf(stderr, "browser: %s is not a place\n", text);
		return EINVAL;
	}
	text = end + 1;
	y = strtod(text, &end);
	if (errno != 0 || end == text || *end != '\0' || !(x >= 0.0 && x <= 65536.0 && y >= 0.0 && y <= 65536.0)) {
		fprintf(stderr, "browser: %s is not a place\n", text);
		return EINVAL;
	}

	/* Succeeded: the place and modifiers. */
	options->click_x[options->click_count] = (float)x;
	options->click_y[options->click_count] = (float)y;
	options->click_modifiers[options->click_count] = modifiers;
	options->click_count++;
	return 0;
}

/* Reads a screen size, WIDTHxHEIGHT in pixels. */
static int
main_parse_screen(
	const char *text,
	unsigned *width,
	unsigned *height)
{
	unsigned long first;
	unsigned long second;
	char *end;

	/* The width, then the x, then the height, which must end the word. */
	errno = 0;
	first = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != 'x') {
		fprintf(stderr, "browser: %s is not a screen size\n", text);
		return EINVAL;
	}
	text = end + 1;
	second = strtoul(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0') {
		fprintf(stderr, "browser: %s is not a screen size\n", text);
		return EINVAL;
	}

	/* Refuses a size of nothing or past what a window can be. */
	if (first == 0 || second == 0 || first > MAIN_MAX_SIZE || second > MAIN_MAX_SIZE) {
		fprintf(stderr, "browser: screen size is out of range\n");
		return EINVAL;
	}

	/* Succeeded: the size fits. */
	*width = (unsigned)first;
	*height = (unsigned)second;
	return 0;
}


/* Reads the number of frames --render-frames draws: a whole number from 1 to 360. */
static int
main_parse_frames(
	const char *text,
	unsigned *frames)
{
	unsigned long value;
	char *end;

	/* Digits only, and not empty. */
	if (text[0] < '0' || text[0] > '9') {
		fprintf(stderr, "browser: --render-frames takes 1 to 360\n");
		return EINVAL;
	}
	value = strtoul(text, &end, 10);
	if (*end != '\0' || value < 1UL || value > 360UL) {
		fprintf(stderr, "browser: --render-frames takes 1 to 360\n");
		return EINVAL;
	}

	/* Keeps the number. */
	*frames = (unsigned)value;
	return 0;
}

/* Finds the value after name= in an argument, or NULL when the argument is another option. */
static const char *
main_value(
	const char *argument,
	const char *name)
{
	size_t length;
	int differs;

	/* Compares the option's name with the start of the argument. */
	length = strlen(name);
	differs = strncmp(argument, name, length);
	if (differs != 0)
		return NULL;

	/* Reports what follows the name. */
	return argument + length;
}

/* Prints how to run the program. */
static void
main_usage(
	FILE *stream)
{
	/* Lists the forms of the command line. */
	fprintf(stream,
		"usage: browser [--display=NAME] [--width=N] [--height=N] [--ca-file=PEM] [--no-gpu] [--no-video-layer] [URL]\n"
		"       browser --dump=dom|style|layout|paint [--width=N] [--height=N] [--device-scale=S] [--font=PATH]\n"
		"                        [--mono-font=PATH] [--fallback-font=PATH] FILE\n"
		"       browser --run [--width=N] [--height=N] [--screen=WxH] [--device-scale=S] [--rescale=S] [--color-scheme=light|dark]\n"
		"                        [--click=X,Y] [--wheel=X,Y,DY[,DY...]] [--drag=X,Y,DY[,DY...]]\n"
		"                        [--fling=X,Y,VY,DY[,DY...]] [--pad=X,Y,DY[,DY...]]\n"
		"                        [--key=K[,K...]] [--steps=S[;S...]]\n"
		"                        [--output=OUT.ppm] [--no-fullscreen] FILE\n"
		"       browser --render|--render-gpu --output=OUT.ppm [--width=N] [--height=N] [--font=PATH] [--async]\n"
		"                        [--mono-font=PATH] [--fallback-font=PATH] [--render-frames=1..360] FILE\n"
		"       browser --dump=ast [--module] [--strict] FILE.js\n"
		"       browser --dump=tokens [--module] FILE.js\n"
		"       browser --dump=ast-positions [--module] [--strict] FILE.js\n"
		"       browser --dump=ast-functions [--strict] FILE.js\n"
		"       browser --js [--strict] [--lazy-all] FILE.js\n"
		"       browser --dump=code|code-full [--strict] [--lazy-all] FILE.js\n"
		"       browser --version | --help\n"
		"       headless page modes: [--settle-ms=0..60000] (default 5000) [--follow=0..9] (default 0) [--threads] [--stats]\n"
		"                            [--downloads=DIR] [--gpu-first]\n");
}

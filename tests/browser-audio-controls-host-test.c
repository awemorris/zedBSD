/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for HTML <audio controls> sizing, painting, dark colour scheme,
 * focus, tabIndex, pointer interaction, keyboard shortcuts, and iframe play
 * in libbrowser.  Uses a two-second silent WAVE file generated in WORK_DIR
 * by tests/browser-audio-controls-host-test.sh.
 *
 *   browser-audio-controls-host-test WORK_DIR [PORT_A PORT_B]
 */

#include <browser/browser.h>
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Viewport dimensions, settle limit, and media wait rounds. */
#define VIEW_WIDTH	700U
#define VIEW_HEIGHT	400U
#define SETTLE_MS	500.0
#define MEDIA_ROUNDS	300
#define OUTPUT_MAX	8192
#define PATH_MAX_LEN	1024

/* Console output captured from the page since the last clear. */
static char output[OUTPUT_MAX];
static size_t output_used;

/* The view, pixel buffer, scratch directory, and optional cross-origin ports. */
static struct browser_view *view;
static uint32_t pixels[VIEW_WIDTH * VIEW_HEIGHT];
static const char *work_dir;
static const char *port_a;
static const char *port_b;

/* Counts of executed checks, failed checks, and generated pages. */
static unsigned checks;
static unsigned failures;
static unsigned pages;

static void console_cb(void *context, struct browser_view *source, int level, const char *text, size_t length);
static int create_view(void *stack_base, int fetch_mode);
static void clear_output(void);
static void check(int condition, const char *label, const char *detail);
static void load_html(const char *name, const char *html);
static void pump_until_output(const char *needle);
static void draw_view(void);
static uint32_t pixel_at(unsigned x, unsigned y);
static int color_near(uint32_t pixel, uint32_t wanted, int tolerance);
static unsigned count_dark_pixels(unsigned x0, unsigned y0, unsigned x1, unsigned y1);
static void click_at(float x, float y);
static void press_key(const char *key, const char *code, const char *text);
static void query_state(void);
static void test_sizing(void);
static void test_pixels(void);
static void test_dark_scheme(void);
static void test_clicks(void);
static void test_focus_and_keys(void);
static void test_iframe(void);
static void test_remote_iframe(void *stack_base);

int
main(
	int argc,
	char **argv)
{
	void *stack_base;
	int error;

	/* Captures the stack base before creating any JS-bearing view. */
	stack_base = PORTABLE_FRAME_ADDRESS();
	if (argc < 2) {
		fprintf(stderr, "usage: browser-audio-controls-host-test WORK_DIR [PORT_A PORT_B]\n");
		return 2;
	}
	work_dir = argv[1];
	if (argc >= 4) {
		port_a = argv[2];
		port_b = argv[3];
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	setenv("XDG_DATA_HOME", work_dir, 1);

	/* Installs POSIX thread hooks for libbrowser and media threads. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}

	/* Creates the headless view used across the local file suites. */
	error = create_view(stack_base, BROWSER_FETCH_AT_ONCE);
	if (error != 0) {
		printf("FAIL: create_view (%d)\n", error);
		return 2;
	}

	/* Runs sizing, painting, dark scheme, clicks, focus/keys, and same-agent iframe suites. */
	test_sizing();
	test_pixels();
	test_dark_scheme();
	test_clicks();
	test_focus_and_keys();
	test_iframe();
	browser_view_destroy(view);
	view = NULL;

	/* Runs cross-origin iframe audio test when local loopback ports were provided. */
	if (port_a != NULL && port_b != NULL)
		test_remote_iframe(stack_base);

	/* Reports the final summary line. */
	printf("browser-audio-controls-host-test: %s (%u of %u failed)\n",
	       failures == 0 ? "PASS" : "FAIL",
	       failures,
	       checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Appends one console message line into the captured buffer. */
static void
console_cb(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	size_t room;

	(void)context;
	(void)source;
	(void)level;

	/* Joins lines with '|' so scripts can emit structured records. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '|';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Creates a focused headless view backed by the bundled fonts. */
static int
create_view(
	void *stack_base,
	int fetch_mode)
{
	struct browser_view_options options;
	struct browser_callbacks callbacks;
	struct browser_fonts fonts;
	int error;

	/* Configures the tree's default fonts. */
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";

	/* Captures console output from test pages. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_cb;

	/* Creates the view with the requested fetch mode. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = VIEW_WIDTH;
	options.height = VIEW_HEIGHT;
	options.fetch = fetch_mode;

	/* Creates the view and focuses it for keyboard and pointer tests. */
	error = browser_view_create(&options, &view);
	if (error != 0)
		return error;
	browser_view_focus(view, 1);

	/* Succeeded: view is ready. */
	return 0;
}

/* Empties the captured console buffer. */
static void
clear_output(void)
{
	output_used = 0;
	output[0] = '\0';
}

/* Records one assertion and prints a failure diagnostic when false. */
static void
check(
	int condition,
	const char *label,
	const char *detail)
{
	checks++;
	if (condition)
		return;
	failures++;
	printf("FAIL: %s: %s\n", label, detail);
}

/* Writes an HTML document into work_dir and loads it via file://. */
static void
load_html(
	const char *name,
	const char *html)
{
	char path[PATH_MAX_LEN];
	char url[PATH_MAX_LEN + 16];
	FILE *file;
	int error;

	/* Writes the page file under the scratch directory. */
	pages++;
	snprintf(path, sizeof(path), "%s/%s", work_dir, name);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL: write %s\n", path);
		return;
	}
	(void)fputs(html, file);
	(void)fclose(file);

	/* Loads the page and settles initial layout. */
	clear_output();
	snprintf(url, sizeof(url), "file://%s", path);
	error = browser_view_load(view, url);
	if (error != 0) {
		failures++;
		printf("FAIL: load %s (%d)\n", url, error);
		return;
	}
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Pumps view events and timers until the captured console contains needle. */
static void
pump_until_output(
	const char *needle)
{
	int round;

	/* Polls the view while background media or frame threads complete. */
	for (round = 0; round < MEDIA_ROUNDS; round++) {
		browser_view_process(view);
		(void)browser_view_settle(view, 20.0, BROWSER_SETTLE_LAYOUT);
		if (strstr(output, needle) != NULL)
			return;
		usleep(10000);
	}
}

/* Renders the current page into the shared pixel buffer. */
static void
draw_view(void)
{
	int error;

	/* Processes pending media updates and renders into pixels[]. */
	browser_view_process(view);
	(void)browser_view_settle(view, 20.0, BROWSER_SETTLE_LAYOUT);
	memset(pixels, 0, sizeof(pixels));
	error = browser_view_draw_pixels(view, pixels, VIEW_WIDTH, VIEW_HEIGHT, (size_t)VIEW_WIDTH * sizeof(uint32_t));
	check(error == 0, "browser_view_draw_pixels succeeds", error == 0 ? "ok" : "error");
}

/* Returns the 0x00RRGGBB pixel value at (x, y). */
static uint32_t
pixel_at(
	unsigned x,
	unsigned y)
{
	return pixels[y * VIEW_WIDTH + x] & 0x00ffffffU;
}

/* Checks whether each RGB channel of pixel is within tolerance of wanted. */
static int
color_near(
	uint32_t pixel,
	uint32_t wanted,
	int tolerance)
{
	int shift;
	int delta;

	/* Compares R, G, and B independently. */
	for (shift = 0; shift <= 16; shift += 8) {
		delta = (int)((pixel >> shift) & 0xffU) - (int)((wanted >> shift) & 0xffU);
		if (delta < -tolerance || delta > tolerance)
			return 0;
	}
	return 1;
}

/* Counts dark ink pixels (all RGB channels < 120) inside [x0, x1) x [y0, y1). */
static unsigned
count_dark_pixels(
	unsigned x0,
	unsigned y0,
	unsigned x1,
	unsigned y1)
{
	unsigned x;
	unsigned y;
	unsigned count;
	uint32_t px;

	/* Scans the rectangle for glyph or icon ink darker than the light pill ground. */
	count = 0;
	for (y = y0; y < y1; y++) {
		for (x = x0; x < x1; x++) {
			px = pixel_at(x, y);
			if (((px >> 16) & 0xffU) < 120U &&
			    ((px >> 8) & 0xffU) < 120U &&
			    (px & 0xffU) < 120U)
				count++;
		}
	}

	/* Succeeded: reports the ink pixel count. */
	return count;
}

/* Sends a primary mouse press and release at (x, y) and pumps the view. */
static void
click_at(
	float x,
	float y)
{
	(void)browser_view_pointer_button(view, x, y, 0, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, 0, 0, 0U);
	browser_view_process(view);
	(void)browser_view_settle(view, 50.0, BROWSER_SETTLE_LAYOUT);
}

/* Sends a key press and release and pumps the view. */
static void
press_key(
	const char *key,
	const char *code,
	const char *text)
{
	(void)browser_view_key(view, key, code, text, 1, 0, 0U);
	(void)browser_view_key(view, key, code, NULL, 0, 0, 0U);
	browser_view_process(view);
	(void)browser_view_settle(view, 50.0, BROWSER_SETTLE_LAYOUT);
}

/* Triggers the page's F2 key listener to print current media state to console. */
static void
query_state(void)
{
	clear_output();
	press_key("F2", "F2", NULL);
}

/* Checks layout dimensions, attributes, CSS overrides, zoom, flex, controls toggling, and fallback hiding. */
static void
test_sizing(void)
{
	static const char html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;width:460px;background:#fff;font:16px/24px sans-serif}</style>"
		"<body>"
		"<audio id=a1 controls src='silence.wav'></audio>"
		"<audio id=a2 controls></audio>"
		"<audio id=a3 controls>fallback<b>text</b></audio>"
		"<audio id=a4 controls width=500 height=200></audio>"
		"<audio id=a5 controls style='width:100%'></audio>"
		"<audio id=a6 controls style='width:120px;height:30px'></audio>"
		"<audio id=a7 src='silence.wav'></audio>"
		"<audio id=a8 controls style='zoom:2'></audio>"
		"<div style='display:flex;width:460px'><audio id=a9 controls style='flex:1'></audio></div>"
		"<div style='display:flex;width:460px'><audio id=a10 controls></audio><audio id=a13 controls style='flex:1;min-width:0'></audio></div>"
		"<audio id=a11 controls style='max-width:200px'></audio>"
		"<audio id=a12 controls style='width:auto;height:20px'></audio>"
		"<script>"
		"function sz(id){var e=document.getElementById(id),r=e.getBoundingClientRect(),c=getComputedStyle(e);"
		"return id+'='+Math.round(r.width)+'x'+Math.round(r.height)+':'+c.display;}"
		"var out=[sz('a1'),sz('a2'),sz('a3'),sz('a4'),sz('a5'),sz('a6'),sz('a7'),sz('a8'),sz('a9'),sz('a10'),sz('a13'),sz('a11'),sz('a12')];"
		"var t=document.getElementById('a7');"
		"t.controls=true; var r1=t.getBoundingClientRect();"
		"out.push('on='+Math.round(r1.width)+'x'+Math.round(r1.height));"
		"t.controls=false; var r2=t.getBoundingClientRect();"
		"out.push('off='+Math.round(r2.width)+'x'+Math.round(r2.height));"
		"console.log(out.join(' '));"
		"</script></body>";

	load_html("sizing.html", html);
	check(strstr(output, "a1=300x54:inline") != NULL, "audio with src is 300x54 inline", output);
	check(strstr(output, "a2=300x54:inline") != NULL, "audio without src is 300x54 inline", output);
	check(strstr(output, "a3=300x54:inline") != NULL, "audio with fallback text is 300x54 inline", output);
	check(strstr(output, "a4=300x54:inline") != NULL, "audio ignores width and height attributes", output);
	check(strstr(output, "a5=460x54:inline") != NULL, "audio width:100% fills 460px parent", output);
	check(strstr(output, "a6=120x30:inline") != NULL, "audio explicit CSS width and height", output);
	check(strstr(output, "a7=0x0:none") != NULL, "audio without controls is 0x0", output);
	check(strstr(output, "a8=600x108:inline") != NULL, "audio with zoom:2 is 600x108", output);
	check(strstr(output, "a9=460x54:block") != NULL, "audio flex:1 grows to 460x54 block", output);
	check(strstr(output, "a10=300x54:block") != NULL, "audio flex item default is 300x54 block", output);
	check(strstr(output, "a13=160x54:block") != NULL, "audio flex:1 min-width:0 shrinks to 160x54", output);
	check(strstr(output, "a11=200x54:inline") != NULL, "audio max-width:200px keeps height 54", output);
	check(strstr(output, "a12=300x20:inline") != NULL, "audio height:20px keeps width 300", output);
	check(strstr(output, "on=300x54") != NULL, "enabling controls via script gives 300x54", output);
	check(strstr(output, "off=0x0") != NULL, "disabling controls via script gives 0x0", output);
}

/* Checks painted pixels for playable audio, time text, track, speaker, empty audio, tall and narrow audio. */
static void
test_pixels(void)
{
	static const char html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;background:#ffffff}audio{display:block}</style>"
		"<body>"
		"<audio id=ok controls src='silence.wav'>FALLBACK TEXT SHOULD NOT SHOW</audio>"
		"<audio id=empty controls></audio>"
		"<audio id=tall controls style='height:100px'></audio>"
		"<audio id=narrow controls src='silence.wav' style='width:160px'></audio>"
		"<script>"
		"var a=document.getElementById('ok'),n=document.getElementById('narrow');"
		"function report(){if(a.readyState>=1&&n.readyState>=1)console.log('READY');}"
		"a.addEventListener('loadedmetadata',report);"
		"n.addEventListener('loadedmetadata',report);"
		"setInterval(report,50);"
		"</script></body>";
	char detail[64];
	unsigned ink;
	uint32_t px;

	load_html("pixels.html", html);
	pump_until_output("READY");
	check(strstr(output, "READY") != NULL, "playable audio loads metadata for pixel test", output);
	draw_view();

	/* Playable audio at y=0..54: ground #f1f3f4 at (150,2), rounded corner at (0,0), black triangle at (25,27). */
	px = pixel_at(150, 2);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xf1f3f4U, 2), "playable audio ground (150,2) is #f1f3f4", detail);

	px = pixel_at(0, 0);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xffffffU, 2), "playable audio outer corner (0,0) is page background", detail);

	px = pixel_at(25, 27);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0x000000U, 2), "playable audio play triangle (25,27) is black", detail);

	/* Time text "0:00 / 0:02" renders dark glyph pixels in x=47..115, y=18..36. */
	ink = count_dark_pixels(47, 18, 115, 36);
	snprintf(detail, sizeof(detail), "ink=%u", ink);
	check(ink >= 40U, "playable audio renders time readout text", detail);

	/* Track at x=129..210, y=25..29 is #585959 and speaker body at (236,27) is black. */
	px = pixel_at(170, 27);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0x585959U, 2), "playable audio track (170,27) is #585959", detail);

	px = pixel_at(236, 27);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0x000000U, 2), "playable audio speaker icon (236,27) is black", detail);

	/* Empty audio at y=54..108: ground #f1f3f4, disabled gray triangle #a8a9aa and track #c0c2c3. */
	px = pixel_at(150, 56);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xf1f3f4U, 2), "empty audio ground (150,56) is #f1f3f4", detail);

	px = pixel_at(25, 81);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xa8a9aaU, 2), "empty audio play triangle (25,81) is disabled gray", detail);

	px = pixel_at(170, 81);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xc0c2c3U, 2), "empty audio track (170,81) is disabled gray", detail);

	/* Tall audio (height:100px) at y=108..208: top stays background, bottom 54px pill starts at y=154. */
	px = pixel_at(150, 118);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xffffffU, 2), "tall audio top above 54px bar stays background", detail);

	px = pixel_at(150, 158);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xf1f3f4U, 2), "tall audio bottom 54px bar is #f1f3f4", detail);

	/* Narrow 160px audio at y=208..262 omits time text above the track (y=226..232). */
	ink = count_dark_pixels(47, 226, 90, 232);
	snprintf(detail, sizeof(detail), "ink=%u", ink);
	check(ink == 0U, "160px audio omits time text", detail);
}

/* Checks color-scheme: dark pill ground and light foreground marks. */
static void
test_dark_scheme(void)
{
	static const char html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;background:#121212;color-scheme:dark}audio{display:block}</style>"
		"<body>"
		"<audio id=d controls src='silence.wav'></audio>"
		"<script>"
		"var d=document.getElementById('d');"
		"function report(){if(d.readyState>=1)console.log('DARK_READY');}"
		"d.addEventListener('loadedmetadata',report);"
		"setInterval(report,50);"
		"</script></body>";
	char detail[64];
	uint32_t px;

	load_html("dark.html", html);
	pump_until_output("DARK_READY");
	check(strstr(output, "DARK_READY") != NULL, "dark scheme audio loads metadata", output);
	draw_view();

	px = pixel_at(150, 2);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0x3b3b3bU, 2), "dark scheme pill ground (150,2) is dark gray", detail);

	px = pixel_at(25, 27);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xffffffU, 2), "dark scheme play triangle (25,27) is white", detail);

	px = pixel_at(236, 27);
	snprintf(detail, sizeof(detail), "0x%06x", px);
	check(color_near(px, 0xffffffU, 2), "dark scheme speaker icon (236,27) is white", detail);
}

/* Checks clicking play/pause, timeline seeking, mute toggle, inert area, and unusable audio controls. */
static void
test_clicks(void)
{
	static const char html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;background:#ffffff}audio{display:block}</style>"
		"<body>"
		"<audio id=ok controls src='silence.wav'></audio>"
		"<audio id=empty controls></audio>"
		"<script>"
		"var ok=document.getElementById('ok'),empty=document.getElementById('empty');"
		"function report(){if(ok.readyState>=1)console.log('READY dur='+ok.duration.toFixed(2));}"
		"ok.addEventListener('loadedmetadata',report);"
		"setInterval(report,50);"
		"addEventListener('keydown',function(e){"
		"if(e.key==='F2'){e.preventDefault();console.log('STATE paused='+ok.paused+' muted='+ok.muted+' time='+ok.currentTime.toFixed(3)+' ep='+empty.paused);}"
		"});"
		"</script></body>";
	const char *pos;
	double current_time;

	load_html("clicks.html", html);
	pump_until_output("READY");
	check(strstr(output, "READY") != NULL, "playable audio loads metadata for click test", output);
	draw_view();

	/* Clicking play button (26,27) starts playback. */
	click_at(26.0f, 27.0f);
	query_state();
	check(strstr(output, "paused=false") != NULL, "click play button starts playback", output);

	/* Clicking play button (26,27) again pauses playback. */
	click_at(26.0f, 27.0f);
	query_state();
	check(strstr(output, "paused=true") != NULL, "second click play button pauses playback", output);

	/* Clicking the middle of the timeline (x=129..210 -> x=169) seeks near half duration (1.0s +/- 0.1s). */
	click_at(169.0f, 27.0f);
	query_state();
	current_time = -1.0;
	pos = strstr(output, "time=");
	if (pos != NULL)
		current_time = strtod(pos + 5, NULL);
	check(fabs(current_time - 1.0) <= 0.1, "click timeline middle seeks near half duration", output);

	/* Clicking the volume icon (242,27) mutes and unmutes audio. */
	click_at(242.0f, 27.0f);
	query_state();
	check(strstr(output, "muted=true") != NULL, "click volume icon mutes audio", output);

	click_at(242.0f, 27.0f);
	query_state();
	check(strstr(output, "muted=false") != NULL, "second click volume icon unmutes audio", output);

	/* Clicking inert area (285,27) changes neither paused, muted, nor currentTime. */
	click_at(285.0f, 27.0f);
	query_state();
	check(strstr(output, "paused=true muted=false") != NULL, "click inert area (285,27) does not toggle play or mute", output);
	current_time = -1.0;
	pos = strstr(output, "time=");
	if (pos != NULL)
		current_time = strtod(pos + 5, NULL);
	check(fabs(current_time - 1.0) <= 0.1, "click inert area (285,27) preserves currentTime", output);

	/* Clicking unusable audio without src at (26,81) does nothing. */
	click_at(26.0f, 81.0f);
	query_state();
	check(strstr(output, "ep=true") != NULL, "click empty audio play button does nothing", output);
}

/* Checks tabIndex, focus(), Space play/pause without scrolling, and ArrowLeft/ArrowRight seeking. */
static void
test_focus_and_keys(void)
{
	static const char html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;height:2000px;background:#ffffff}audio{display:block}</style>"
		"<body>"
		"<audio id=a controls src='silence.wav'></audio>"
		"<audio id=an src='silence.wav'></audio>"
		"<video id=v controls></video>"
		"<video id=vn></video>"
		"<script>"
		"var a=document.getElementById('a'),an=document.getElementById('an'),v=document.getElementById('v'),vn=document.getElementById('vn');"
		"a.focus();"
		"console.log('TAB a='+a.tabIndex+' an='+an.tabIndex+' v='+v.tabIndex+' vn='+vn.tabIndex+' act='+(document.activeElement===a));"
		"function report(){if(a.readyState>=1)console.log('KEY_READY');}"
		"a.addEventListener('loadedmetadata',report);"
		"setInterval(report,50);"
		"addEventListener('keydown',function(e){"
		"if(e.key==='F2'){e.preventDefault();console.log('KSTATE paused='+a.paused+' time='+a.currentTime.toFixed(2)+' sy='+Math.round(window.scrollY));}"
		"});"
		"</script></body>";
	const char *pos;
	double t_right;
	double t_left;

	load_html("keys.html", html);
	check(strstr(output, "TAB a=0 an=-1 v=0 vn=-1 act=true") != NULL, "controls media tabIndex is 0 and focusable", output);
	pump_until_output("KEY_READY");
	check(strstr(output, "KEY_READY") != NULL, "audio loads metadata for keyboard test", output);

	/* Space toggles playback to playing without scrolling the 2000px page. */
	press_key(" ", "Space", " ");
	query_state();
	check(strstr(output, "paused=false") != NULL, "Space starts playback on focused audio", output);
	check(strstr(output, "sy=0") != NULL, "Space on focused audio does not scroll page", output);

	/* Second Space pauses playback. */
	press_key(" ", "Space", " ");
	query_state();
	check(strstr(output, "paused=true") != NULL, "second Space pauses focused audio", output);

	/* Space held down is one press: its repeats toggle nothing and scroll nothing. */
	(void)browser_view_key(view, " ", "Space", " ", 1, 0, 0U);
	(void)browser_view_key(view, " ", "Space", " ", 1, 1, 0U);
	query_state();
	check(strstr(output, "paused=false") != NULL, "one repeat of a held Space leaves the playback on", output);
	(void)browser_view_key(view, " ", "Space", " ", 1, 1, 0U);
	query_state();
	check(strstr(output, "paused=false") != NULL, "a second repeat of a held Space leaves the playback on", output);
	check(strstr(output, "sy=0") != NULL, "a held Space on focused audio does not scroll page", output);
	(void)browser_view_key(view, " ", "Space", NULL, 0, 0, 0U);

	/* The next press toggles again, and the seeks below start at the beginning. */
	press_key(" ", "Space", " ");
	query_state();
	check(strstr(output, "paused=true") != NULL, "Space after a held one pauses focused audio", output);
	press_key("ArrowLeft", "ArrowLeft", NULL);

	/* ArrowRight seeks forward and ArrowLeft seeks back toward zero. */
	press_key("ArrowRight", "ArrowRight", NULL);
	query_state();
	t_right = -1.0;
	pos = strstr(output, "time=");
	if (pos != NULL)
		t_right = strtod(pos + 5, NULL);
	check(t_right > 0.5, "ArrowRight seeks forward on focused audio", output);

	press_key("ArrowLeft", "ArrowLeft", NULL);
	query_state();
	t_left = 99.0;
	pos = strstr(output, "time=");
	if (pos != NULL)
		t_left = strtod(pos + 5, NULL);
	check(t_left < 0.1, "ArrowLeft seeks backward on focused audio", output);

	/* An arrow held down goes on seeking with every repeat. */
	(void)browser_view_key(view, "ArrowRight", "ArrowRight", NULL, 1, 1, 0U);
	query_state();
	t_right = -1.0;
	pos = strstr(output, "time=");
	if (pos != NULL)
		t_right = strtod(pos + 5, NULL);
	check(t_right > 0.5, "a repeat of a held ArrowRight seeks on focused audio", output);
	(void)browser_view_key(view, "ArrowRight", "ArrowRight", NULL, 0, 0, 0U);
}

/* Checks audio controls inside a same-agent iframe (sizing, painting, and play click). */
static void
test_iframe(void)
{
	static const char child_html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;background:#ffffff}</style>"
		"<body><audio id=a controls src='silence.wav'></audio>"
		"<script>"
		"var a=document.getElementById('a');"
		"function report(){if(a.readyState>=1){var r=a.getBoundingClientRect();console.log('IFRAME_READY '+Math.round(r.width)+'x'+Math.round(r.height));}}"
		"a.addEventListener('loadedmetadata',report);"
		"setInterval(report,50);"
		"addEventListener('keydown',function(e){"
		"if(e.key==='F2'){e.preventDefault();console.log('IFRAME_STATE paused='+a.paused);}"
		"});"
		"</script></body>";
	static const char parent_html[] =
		"<!DOCTYPE html><meta charset=utf-8>"
		"<style>body{margin:0;background:#ffffff}iframe{display:block;border:0;width:360px;height:100px}</style>"
		"<body><iframe id=f src='iframe-child.html'></iframe>"
		"<script>"
		"addEventListener('keydown',function(e){"
		"if(e.key==='F2'){e.preventDefault();var a=document.getElementById('f').contentDocument.getElementById('a');"
		"console.log('IFRAME_STATE paused='+a.paused);}"
		"});"
		"</script></body>";
	char path[PATH_MAX_LEN];
	FILE *file;

	/* Writes the iframe document beside the parent page. */
	snprintf(path, sizeof(path), "%s/iframe-child.html", work_dir);
	file = fopen(path, "wb");
	if (file == NULL) {
		failures++;
		printf("FAIL: write %s\n", path);
		return;
	}
	(void)fputs(child_html, file);
	(void)fclose(file);

	load_html("iframe-parent.html", parent_html);
	pump_until_output("IFRAME_READY");
	check(strstr(output, "IFRAME_READY 300x54") != NULL, "audio inside iframe is 300x54", output);
	draw_view();

	/* Clicks the play button inside the iframe at (26,27). */
	click_at(26.0f, 27.0f);
	query_state();
	check(strstr(output, "IFRAME_STATE paused=false") != NULL, "click play button inside iframe starts playback", output);
}

/* Checks audio controls inside a cross-origin (separate-agent) iframe served on 127.0.0.1. */
static void
test_remote_iframe(
	void *stack_base)
{
	char url[256];
	int error;

	/* Uses background fetching so the remote cross-origin iframe loads over loopback HTTP. */
	error = create_view(stack_base, BROWSER_FETCH_BACKGROUND);
	if (error != 0) {
		failures++;
		printf("FAIL: remote create_view (%d)\n", error);
		return;
	}
	clear_output();
	snprintf(url, sizeof(url), "http://127.0.0.1:%s/parent.html", port_a);
	error = browser_view_load(view, url);
	check(error == 0, "remote iframe parent page loads", url);
	pump_until_output("REMOTE_READY");
	check(strstr(output, "REMOTE_READY 300x54") != NULL, "audio inside cross-origin iframe is 300x54", output);
	draw_view();

	/* Clicks the play button inside the cross-origin iframe and waits for its play event report. */
	clear_output();
	click_at(26.0f, 27.0f);
	pump_until_output("REMOTE_PLAYED");
	check(strstr(output, "REMOTE_PLAYED") != NULL, "click play button inside cross-origin iframe starts playback", output);
	browser_view_destroy(view);
	view = NULL;
}

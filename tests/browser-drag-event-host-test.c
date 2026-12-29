/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the DragEvent a page's scripts make: its constructor and
 * what it refuses, createEvent's old names, its dataTransfer, the members it
 * has as a MouseEvent, a dispatch of one, and that it and ClipboardEvent do
 * not take each other's members.
 *
 * Run from the repository's root by tests/browser-drag-event-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page
 * (with the font web.ttf in it).  Prints one line per check and a summary;
 * the last line is PASS or FAIL.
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

/*
 * The page.  A keyup of "eval:..." tells what the script evaluates to.  run
 * gives what a function throws, as a string, or what it returns.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"></head><body>"
	"<div id=a>alpha</div>"
	"<script>function run(f){try{return String(f())}catch(e){return String(e)}}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The last value ("R ...") the page told. */
static char result_line[512];

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void keep(char *to, size_t size, const void *data, size_t length);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view);

/* Keeps what the page writes to its console. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)view;
	(void)level;

	if (length >= 2 && text[0] == 'R' && text[1] == ' ')
		keep(result_line, sizeof(result_line), text + 2, length - 2);
}

/* Copies bytes into a string, cut to its size. */
static void
keep(
	char *to,
	size_t size,
	const void *data,
	size_t length)
{
	if (length >= size)
		length = size - 1;
	memcpy(to, data, length);
	to[length] = '\0';
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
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

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	turn(view);
	return result_line;
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what,
	const char *got,
	const char *wanted)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s (got \"%s\", expected \"%s\")\n", what, got, wanted);
}

/* Checks the value of an expression. */
static void
expect_value(
	struct browser_view *view,
	const char *what,
	const char *script,
	const char *wanted)
{
	const char *got;

	got = value_of(view, script);
	check(strcmp(got, wanted) == 0, what, got, wanted);
}

/* Makes a view of the page. */
static int
make(
	int threaded,
	const char *path,
	void *stack_base,
	struct browser_view **out)
{
	static struct browser_callbacks callbacks;
	static struct browser_fonts fonts;
	struct browser_view_options options;
	int error;

	/* The callbacks, which the view keeps a copy of. */
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_line;

	/* The view. */
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = stack_base;
	options.width = WIDTH;
	options.height = HEIGHT;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	if (threaded) {
		options.threading = BROWSER_THREADING_OWN;
		options.fetch = BROWSER_FETCH_BACKGROUND;
		options.wake = wake;
		options.frame_wake = wake;
	}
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

/* The cases of a view. */
static void
cases(
	struct browser_view *view)
{
	/* What the constructor refuses. */
	expect_value(view, "no argument", "run(function(){new DragEvent()})",
	    "TypeError: Failed to construct 'DragEvent': 1 argument required, but only 0 present.");
	expect_value(view, "a dataTransfer that is none", "run(function(){new DragEvent('x',{dataTransfer:{}})})",
	    "TypeError: Failed to construct 'DragEvent': Failed to read the 'dataTransfer' property from 'DragEventInit': Failed to convert value to 'DataTransfer'.");

	/* What one without data has, and the interface's shape. */
	expect_value(view, "no dataTransfer", "String(new DragEvent('x').dataTransfer)", "null");
	expect_value(view, "a null dataTransfer", "String(new DragEvent('x',{dataTransfer:null}).dataTransfer)", "null");
	expect_value(view, "the constructor's length", "DragEvent.length", "1");
	expect_value(view, "its class string", "Object.prototype.toString.call(new DragEvent('x'))", "[object DragEvent]");
	expect_value(view, "createEvent gives one", "String(document.createEvent('DragEvent') instanceof DragEvent)", "true");
	expect_value(view, "createEvent in lower case, without data", "String(document.createEvent('dragevent').dataTransfer)", "null");
	expect_value(view, "the getter needs a DragEvent", "run(function(){return DragEvent.prototype.dataTransfer})",
	    "TypeError: Illegal invocation");

	/* One a script makes with data and a pointer. */
	(void)value_of(view, "window.d=new DataTransfer();d.setData('text','a');window.e=new DragEvent('drop',{dataTransfer:d,clientX:5,button:1})");
	expect_value(view, "clientX", "e.clientX", "5");
	expect_value(view, "button", "e.button", "1");
	expect_value(view, "the dataTransfer given", "String(e.dataTransfer===d)", "true");
	expect_value(view, "a MouseEvent", "String(e instanceof MouseEvent)", "true");
	expect_value(view, "its data", "e.dataTransfer.getData('text/plain')", "a");
	expect_value(view, "not trusted", "String(e.isTrusted)", "false");
	expect_value(view, "relatedTarget", "String(new DragEvent('x',{relatedTarget:a}).relatedTarget===a)", "true");

	/* The two interfaces keep their own members. */
	expect_value(view, "a ClipboardEvent has no dataTransfer", "String(new ClipboardEvent('x').dataTransfer)", "undefined");
	expect_value(view, "clipboardData needs a ClipboardEvent",
	    "run(function(){Object.getOwnPropertyDescriptor(ClipboardEvent.prototype,'clipboardData').get.call(new DragEvent('x'))})",
	    "TypeError: Illegal invocation");

	/* A script's dispatch: the data stays after it. */
	(void)value_of(view, "a.addEventListener('drop',function(ev){window.heard=ev.dataTransfer.getData('text')});"
	    "a.dispatchEvent(new DragEvent('drop',{bubbles:true,dataTransfer:d}))");
	expect_value(view, "the listener reads it", "heard", "a");
	expect_value(view, "and it can be read after", "d.getData('text')", "a");
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char path[1024];
	FILE *page;
	int error;
	int threaded;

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

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases(view);
		browser_view_destroy(view);
	}

	/* The summary. */
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}

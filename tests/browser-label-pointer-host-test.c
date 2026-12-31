/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what the mouse over a label and its click do to the
 * labeled control: the control matches :hover while the pointer is over the
 * label (not what is around the control), stops matching when the pointer
 * leaves, is listed once when it is in the label, and the click the label
 * gives it carries the count of the clicks in a row, none for a script's
 * click().  The elements hovered and the events expected are what Chromium
 * does with the same moves.
 *
 *   browser-label-pointer-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-label-pointer-host-test.sh,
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

/* The longest a settle of the view takes, in ms. */
#define SETTLE_MS	200

/*
 * The page.  A keyup of "h" writes the elements that match :hover, each click
 * is written with its target, its detail and its trust, and a keyup of "d"
 * writes the double clicks heard.  Each element is where its style says.
 */
static const char page_text[] =
	"<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;font:16px/20px monospace}"
	"div,label,input,span{position:absolute;margin:0;padding:0}"
	"#l1{left:0;top:0;width:100px;height:20px}#wrap{left:300px;top:0;width:100px;height:20px}"
	"#l2{left:0;top:40px;width:200px;height:20px}#s2{left:0;top:0;width:60px;height:20px}#cb2{left:100px;top:0}"
	"#la{left:0;top:80px;width:200px;height:20px}#lb{left:0;top:0;width:100px;height:20px}"
	"#ca{left:300px;top:80px}#cbb{left:300px;top:110px}"
	"#no,#gone{left:500px;width:60px;height:20px}#no{top:0}#gone{top:40px}</style>"
	"<label id=no for=cb onclick='event.preventDefault()'>no</label>"
	"<div id=gone onclick='if(event.detail==2)this.remove()'>gone</div>"
	"<label id=l1 for=cb>outside</label><div id=wrap><input type=checkbox id=cb></div>"
	"<label id=l2><span id=s2>in</span><input type=checkbox id=cb2></label>"
	"<label id=la for=ca><label id=lb for=cbb>nest</label></label><input type=checkbox id=ca><input type=checkbox id=cbb>"
	"<script>"
	"function hovered(){return ['cb','cb2','ca','cbb','wrap','l1','l2','la','lb','s2'].filter(function(k){"
	"return document.getElementById(k).matches(':hover')}).join(' ')}"
	"var doubles=[];"
	"document.addEventListener('click',function(e){console.log('click '+e.target.id+' '+e.detail+' '+e.isTrusted)},true);"
	"document.addEventListener('dblclick',function(e){doubles.push(e.target.id+' '+e.detail);console.log('double '+e.target.id)},true);"
	"addEventListener('keyup',function(e){if(e.key==='h')console.log('hover '+hovered());"
	"if(e.key==='d')console.log('dblclick '+doubles.join(' '));"
	"if(e.key==='s')document.getElementById('l1').click()});"
	"</script>";

/* What the page has written since the last check. */
static char output[4096];
static size_t output_used;

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

/* The view the page is in. */
static struct browser_view *view;

static void console_line(void *context, struct browser_view *source, int level, const char *text, size_t length);
static void settle(void);
static void move(float x, float y);
static void click(float x, float y);
static void key(const char *name);
static void expect(const char *what, const char *expected);
static void expect_hover(const char *what, float x, float y, const char *expected);

/* Runs the checks and prints the summary. */
int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	char path[1024];
	char url[1100];
	FILE *file;
	size_t written;
	int error;

	/* Needs a directory for the page. */
	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	setenv("XDG_DATA_HOME", argv[1], 1);

	/* Writes the page. */
	snprintf(path, sizeof(path), "%s/label.html", argv[1]);
	file = fopen(path, "wb");
	if (file == NULL) {
		printf("FAIL: cannot write %s\n", path);
		return 2;
	}
	written = fwrite(page_text, 1, sizeof(page_text) - 1, file);
	(void)fclose(file);
	if (written != sizeof(page_text) - 1) {
		printf("FAIL: cannot write %s\n", path);
		return 2;
	}

	/* A focused view of 800 by 600 that fetches at once. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: browser_threads_set (%d)\n", error);
		return 2;
	}
	memset(&fonts, 0, sizeof(fonts));
	fonts.sans = "userland/desktop/fonts/mahora/Mahora-Regular.ttf";
	fonts.mono = "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf";
	fonts.fallback = "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf";
	memset(&callbacks, 0, sizeof(callbacks));
	callbacks.console = console_line;
	memset(&options, 0, sizeof(options));
	options.version = BROWSER_API_VERSION;
	options.fonts = &fonts;
	options.callbacks = &callbacks;
	options.stack_base = __builtin_frame_address(0);
	options.width = 800;
	options.height = 600;
	options.fetch = BROWSER_FETCH_AT_ONCE;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		return 2;
	}
	(void)browser_view_focus(view, 1);
	snprintf(url, sizeof(url), "file://%s", path);
	(void)browser_view_load(view, url);
	settle();
	output_used = 0;
	output[0] = '\0';

	/* The pointer over a label hovers its control, and nothing around the control. */
	expect_hover("a label's control that is apart from it", 10, 10, "hover cb l1");
	expect_hover("the pointer off the label", 600, 300, "hover ");
	expect_hover("a part of a label that holds its control", 10, 50, "hover cb2 l2 s2");
	expect_hover("the control in its label", 105, 50, "hover cb2 l2");
	expect_hover("a label in a label, each with its own control", 10, 90, "hover ca cbb la lb");
	expect_hover("off them again", 600, 300, "hover ");

	/* The click the label gives its control is one of the user's, counting. */
	click(10, 10);
	expect("a click on a label", "click l1 1 true|click cb 1 true");
	usleep(700000);
	click(10, 10);
	click(10, 10);
	expect("a double click on a label", "click l1 1 true|click cb 1 true|click l1 2 true|click cb 2 true|double l1");
	key("d");
	expect("the double click is the label's alone", "dblclick l1 2");
	usleep(700000);
	click(10, 90);
	expect("a click on a label in a label", "click lb 1 true|click cbb 1 true");
	key("s");
	expect("a script's click() of a label", "click l1 0 false|click cb 0 false");

	/* The dblclick of a control's own click, of a canceled one, and of an element its click took out of the document. */
	usleep(700000);
	click(306, 88);
	click(306, 88);
	expect("a double click on a checkbox", "click ca 1 true|click ca 2 true|double ca");
	usleep(700000);
	click(510, 10);
	click(510, 10);
	expect("a canceled double click on a label", "click no 1 true|click no 2 true|double no");
	usleep(700000);
	click(510, 50);
	click(510, 50);
	expect("a double click on an element that goes", "click gone 1 true|click gone 2 true");

	/* Reports the summary. */
	browser_view_destroy(view);
	printf("browser-label-pointer-host-test: %s (%u of %u failed)\n", failures == 0 ? "PASS" : "FAIL", failures, checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Keeps what the page writes to its console, each line after the last. */
static void
console_line(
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

	/* Appends the line, separated from what is already there. */
	if (output_used != 0 && output_used + 1 < sizeof(output))
		output[output_used++] = '|';
	room = sizeof(output) - 1 - output_used;
	if (length > room)
		length = room;
	memcpy(output + output_used, text, length);
	output_used += length;
	output[output_used] = '\0';
}

/* Runs the page's timers and layout until it is quiet. */
static void
settle(void)
{
	(void)browser_view_settle(view, SETTLE_MS, BROWSER_SETTLE_LAYOUT);
}

/* Moves the pointer. */
static void
move(
	float x,
	float y)
{
	(void)browser_view_pointer_move(view, x, y, 0U);
	settle();
}

/* Presses and releases the main button at a place. */
static void
click(
	float x,
	float y)
{
	move(x, y);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 1, 0U);
	(void)browser_view_pointer_button(view, x, y, BROWSER_BUTTON_PRIMARY, 0, 0U);
	settle();
}

/* Presses and releases a key that writes its name. */
static void
key(
	const char *name)
{
	(void)browser_view_key(view, name, name, name, 1, 0, 0U);
	(void)browser_view_key(view, name, name, NULL, 0, 0, 0U);
	settle();
}

/* Compares what the page wrote since the last check with what is expected. */
static void
expect(
	const char *what,
	const char *expected)
{
	int differs;

	/* Reports the check. */
	checks++;
	differs = strcmp(output, expected);
	if (differs == 0) {
		printf("ok: %s\n", what);
	} else {
		failures++;
		printf("FAIL: %s (got \"%s\", expected \"%s\")\n", what, output, expected);
	}
	output_used = 0;
	output[0] = '\0';
}

/* Moves the pointer to a place and checks the elements that match :hover there. */
static void
expect_hover(
	const char *what,
	float x,
	float y,
	const char *expected)
{
	move(x, y);
	output_used = 0;
	output[0] = '\0';
	key("h");
	expect(what, expected);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the timeStamp of the pointer's, the keys' and the
 * wheel's events when the page keeps them waiting: a script is busy while
 * they are made, and each carries the time it was made, not the time the
 * page heard of it, as Chromium gives it.  Moves that were merged carry the
 * time of the last of them, and getCoalescedEvents gives the movements they
 * merged, each with its own place, movement and time.  A move alone gives
 * itself as another event, a press gives none, and a constructed event gives
 * what its init listed.
 *
 *   browser-input-time-host-test BUILD_DIR
 *
 * Run from the repository's root by tests/browser-input-time-host-test.sh,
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

/* How long a step of the program between two inputs is, and how long the page is waited for, in ms. */
#define STEP_MS		40
#define WAIT_MS		5000

/*
 * The page.  The key "b" keeps it busy for 600 ms.  Every event heard after
 * that is written with its type and where its time lies in the busy time; the
 * key "e" ends the line.  The key "c" writes what the moves to x=100 and
 * x=235 stand for (getCoalescedEvents).
 */
static const char page_text[] =
	"<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;height:600px}</style>"
	"<script>var began=Infinity,line=[];"
	"function note(e){var at=e.timeStamp-began;line.push(e.type+' '+(at<0?'before':at>=600?'after':at<200?'early':'late'))}"
	"addEventListener('keydown',function(e){"
	"if(e.key==='b'){began=performance.now();while(performance.now()-began<600);return}"
	"if(e.key==='c'){console.log(report());return}"
	"note(e);if(e.key==='e'){console.log(line.join(', '));line=[]}});"
	"['pointermove','mousemove','pointerdown','mousedown','pointerup','mouseup','click'].forEach(function(t){addEventListener(t,note)});"
	"addEventListener('wheel',note,{passive:false});"
	"addEventListener('load',function(){console.log('ready')});"
	"var saved=null,lines=[];"
	"function stands(p,e){return p.clientX+'/'+p.movementX+'/'+(p.type==='pointermove'&&p.isTrusted&&!p.bubbles&&!p.cancelable&&!p.composed&&"
	"p.target===e.target&&p.pressure===e.pressure&&p.buttons===e.buttons&&p.button===-1&&p.pointerId===e.pointerId&&p.pointerType==='mouse'&&"
	"p.isPrimary&&p.pageX===p.clientX&&p.clientY===50&&p.getCoalescedEvents().length===0)}"
	"function movement(e){var c=e.getCoalescedEvents(),o=true,i;for(i=1;i<c.length;i++)if(!(c[i].timeStamp>c[i-1].timeStamp))o=false;"
	"return 'move '+e.clientX+'/'+e.movementX+': '+c.map(function(p){return stands(p,e)}).join(' ')+' fresh='+(e.getCoalescedEvents()!==c)+"
	"' same='+(e.getCoalescedEvents()[0]===c[0])+' self='+(c[0]===e)+' last='+(c[c.length-1].timeStamp===e.timeStamp)+' ordered='+o+"
	"' spread='+(c[c.length-1].timeStamp-c[0].timeStamp>150)}"
	"function made(){var a=new PointerEvent('pointermove'),b=new PointerEvent('pointermove',{coalescedEvents:[a]}),"
	"r='made '+b.getCoalescedEvents().length+' '+(b.getCoalescedEvents()[0]===a)+' '+(b.getCoalescedEvents()!==b.getCoalescedEvents())+' '+a.getCoalescedEvents().length;"
	"[[1],5].forEach(function(v){try{new PointerEvent('x',{coalescedEvents:v});r+=' none'}catch(x){r+=' '+x.name}});return r}"
	"function report(){var r,c;if(saved){c=saved.getCoalescedEvents();r='alone '+c.length+' '+stands(c[0],saved)+' self='+(c[0]===saved);saved=null}"
	"else{lines.push(made());r=lines.join('; ');lines=[]}return r}"
	"addEventListener('pointermove',function(e){if(e.clientX===100)saved=e;else if(e.clientX===235)lines.push(movement(e))});"
	"addEventListener('pointerdown',function(e){if(e.clientX===235)lines.push('down '+e.getCoalescedEvents().length)})"
	"</script>";

/* What the page has written since the last check. */
static char output[4096];

/* The checks made and failed. */
static unsigned checks;
static unsigned failures;

static void console_line(void *context, struct browser_view *source, int level, const char *text, size_t length);
static void wake(void *context);
static void wait_line(struct browser_view *view);
static void expect(const char *what, const char *expected);
static void step(int count);

/* Runs the checks and prints the summary. */
int
main(
	int argc,
	char **argv)
{
	struct browser_callbacks callbacks;
	struct browser_view_options options;
	struct browser_fonts fonts;
	struct browser_view *view;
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
	snprintf(path, sizeof(path), "%s/time.html", argv[1]);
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

	/* A focused view of 800 by 600 with threads of its own, whose program's calls do not wait for the page. */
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
	options.threading = BROWSER_THREADING_OWN;
	options.fetch = BROWSER_FETCH_BACKGROUND;
	options.wake = wake;
	options.frame_wake = wake;
	error = browser_view_create(&options, &view);
	if (error != 0) {
		printf("FAIL: no view (%d)\n", error);
		return 2;
	}
	(void)browser_view_focus(view, 1);
	snprintf(url, sizeof(url), "file://%s", path);
	(void)browser_view_load(view, url);
	wait_line(view);
	expect("the page is loaded", "ready");

	/* Moves that merge, then a press and a release, all while the page is busy. */
	(void)browser_view_pointer_move(view, 10.0f, 50.0f, 0U);
	step(3);
	(void)browser_view_key(view, "b", "KeyB", NULL, 1, 0, 0U);
	step(1);
	(void)browser_view_pointer_move(view, 20.0f, 50.0f, 0U);
	step(3);
	(void)browser_view_pointer_move(view, 30.0f, 50.0f, 0U);
	step(3);
	(void)browser_view_pointer_move(view, 40.0f, 50.0f, 0U);
	(void)browser_view_pointer_button(view, 40.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	(void)browser_view_pointer_button(view, 40.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	(void)browser_view_key(view, "e", "KeyE", NULL, 1, 0, 0U);
	wait_line(view);
	expect("the events carry the times of their inputs",
	    "pointermove before, mousemove before, pointermove late, mousemove late, pointerdown late, mousedown late, pointerup late, mouseup late, click late, keydown late");

	/* A turn of the wheel early in the busy time. */
	(void)browser_view_key(view, "b", "KeyB", NULL, 1, 0, 0U);
	step(1);
	(void)browser_view_wheel(view, 40.0f, 50.0f, 0.0f, 10.0f, 0U);
	(void)browser_view_key(view, "e", "KeyE", NULL, 1, 0, 0U);
	wait_line(view);
	expect("a turn of the wheel carries its time", "wheel early, keydown early");

	/* A move alone, asked what it stands for after its dispatch. */
	(void)browser_view_pointer_move(view, 100.0f, 50.0f, 0U);
	(void)browser_view_key(view, "c", "KeyC", NULL, 1, 0, 0U);
	wait_line(view);
	expect("a move alone stands for itself, as another event", "alone 1 100/60/true self=false");

	/* Three moves that merge while the page is busy, then a press and a release. */
	(void)browser_view_key(view, "b", "KeyB", NULL, 1, 0, 0U);
	step(1);
	(void)browser_view_pointer_move(view, 215.0f, 50.0f, 0U);
	step(3);
	(void)browser_view_pointer_move(view, 225.0f, 50.0f, 0U);
	step(3);
	(void)browser_view_pointer_move(view, 235.0f, 50.0f, 0U);
	(void)browser_view_pointer_button(view, 235.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 1, 0U);
	(void)browser_view_pointer_button(view, 235.0f, 50.0f, BROWSER_BUTTON_PRIMARY, 0, 0U);
	(void)browser_view_key(view, "c", "KeyC", NULL, 1, 0, 0U);
	wait_line(view);
	expect("a merged move stands for the movements it merged",
	    "move 235/135: 215/115/true 225/10/true 235/10/true fresh=true same=true self=false last=true ordered=true spread=true; down 0; made 1 true true 0 TypeError TypeError");

	/* Reports the summary. */
	browser_view_destroy(view);
	printf("browser-input-time-host-test: %s (%u of %u failed)\n", failures == 0 ? "PASS" : "FAIL", failures, checks);
	if (failures != 0)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* Keeps the last line the page wrote to its console. */
static void
console_line(
	void *context,
	struct browser_view *source,
	int level,
	const char *text,
	size_t length)
{
	(void)context;
	(void)source;
	(void)level;

	/* Cuts a line longer than the room. */
	if (length > sizeof(output) - 1)
		length = sizeof(output) - 1;
	memcpy(output, text, length);
	output[length] = '\0';
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* Serves the view until the page writes a line. */
static void
wait_line(
	struct browser_view *view)
{
	int waited;

	/* Without a settle: that would make the page's clock leap. */
	for (waited = 0; waited < WAIT_MS && output[0] == '\0'; waited += 5) {
		browser_view_process(view);
		usleep(5000);
	}
}

/* Compares the line the page wrote with what is expected, and forgets it. */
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
	output[0] = '\0';
}

/* Lets time pass between two inputs. */
static void
step(
	int count)
{
	usleep((useconds_t)(count * STEP_MS * 1000));
}

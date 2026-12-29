/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of files dropped into a page: the types seen while the drag
 * is over it, the Files the drop reads (names, sizes, types, bytes), a file
 * input that takes them, what a textarea and an editing host get, the paths
 * that cannot be read, and what happens while the files are being read.  The
 * test is the program: it gives the view what another program's drag brings
 * (browser_view_drag_offer) and where it is (browser_view_drag_*).
 *
 * Run from the repository's root by tests/browser-file-drop-host-test.sh,
 * which builds libbrowser first and passes it the directory for the page
 * (with the font web.ttf in it) and the files it drops.  Prints one line per
 * check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The places of the page's blocks, a point in each. */
#define TA_Y		110
#define HOST_Y		210
#define ZONE_Y		310
#define ONE_Y		410
#define MANY_Y		440
#define STOP_Y		470
#define OFF_Y		500
#define LABEL_Y		530

/* The most bytes of a path the test makes. */
#define PATH_BYTES	1200

/* The warnings of files that are not given to the page. */
#define NOT_READ	"The chosen files could not be read."
#define TOO_LARGE	"The chosen files are too large for a page."

/* A directory the files are in, whose name no page may see. */
#define SECRET		"secretdir"

/* The bytes of a PNG's signature, then a few more. */
static const unsigned char png_bytes[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 1, 2 };

/*
 * The page.  L lists each event of a drag, input and change with its target,
 * V what a dragover saw, G what the zone's drop read, T the files' bytes.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"div,textarea,input,label{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden;resize:none}"
	"</style></head><body>"
	"<textarea id=ta style=\"top:100px\"></textarea>"
	"<div id=k contenteditable style=\"top:200px\">start</div>"
	"<div id=zone style=\"top:300px;height:40px\">zone here</div>"
	"<input type=file id=one style=\"top:400px\">"
	"<input type=file multiple id=many style=\"top:430px\">"
	"<input type=file id=stop style=\"top:460px\">"
	"<input type=file id=off disabled style=\"top:490px\">"
	"<label id=l for=one style=\"top:520px\">label of one</label>"
	"<script>var L=[],V='',G='',T='',takes=false;"
	"function $(i){return document.getElementById(i)}"
	"var Z=$('zone'),A=$('ta'),K=$('k'),ONE=$('one'),MANY=$('many'),STOP=$('stop');"
	"function nm(n){return n?(n.id||n.nodeName):'null'}"
	"function rec(e){L.push(e.type+':'+nm(e.target))}"
	"['dragenter','dragleave','dragover','drop','input','change','cancel','beforeinput']"
	".forEach(function(t){addEventListener(t,rec,true)});"
	"addEventListener('dragover',function(e){var d=e.dataTransfer,i=d.items.length;"
	"V=[d.types.join(),d.files.length,i?d.items[i-1].kind+':'+d.items[i-1].type:'',"
	"i?d.items[i-1].getAsFile()===null:''].join('|')},true);"
	"Z.addEventListener('dragover',function(e){e.preventDefault()});"
	"Z.addEventListener('drop',function(e){e.preventDefault();var d=e.dataTransfer,f=d.files,i,n=[],same=true;"
	"for(i=0;i<f.length;i++){n.push(f[i].name+'/'+f[i].size+'/'+f[i].type);"
	"same=same&&d.items[d.items.length-f.length+i].getAsFile()===f[i]}"
	"G=[d.types.join(),n.join(),same,e.clientX,e.clientY,d.getData('text/plain'),d.getData('text/uri-list')].join('|');"
	"Promise.all(Array.from(f).map(function(x){return x.arrayBuffer()}))"
	".then(function(a){T=a.map(function(b){return Array.from(new Uint8Array(b)).join('.')}).join(' ')})});"
	"STOP.addEventListener('drop',function(e){e.preventDefault()});"
	"A.addEventListener('dragover',function(e){if(takes)e.preventDefault()});"
	"function s(){return L.filter(function(t){return !/^(dragenter|dragover|beforeinput):/.test(t)}).join(' ')}"
	"function count(n){return L.filter(function(t){return t.indexOf(n+':')===0}).length}"
	"function reset(){L.length=0;V=G=T='';takes=false;A.value='';K.textContent='start';"
	"ONE.value='';MANY.value='';STOP.value='';getSelection().removeAllRanges()}"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script>"
	"</body></html>";

/* The types a program offers a drag of files with, and of a URL. */
static const char *const file_types[] = { "text/plain", "text/uri-list" };
static const char *const text_types[] = { "text/plain" };

/* The last value ("R ...") the page told, and the warnings it wrote. */
static char result_line[4096];
static char warnings[2048];

/* The last answer about a drag. */
static unsigned last_answer;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

/* The files the test drops. */
static char hello_path[PATH_BYTES];
static char image_path[PATH_BYTES];
static char big_path[PATH_BYTES];
static char directory_path[PATH_BYTES];
static char fifo_path[PATH_BYTES];
static char missing_path[PATH_BYTES];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void drag_answer(void *context, struct browser_view *view, unsigned action);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void wait_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void expect_answer(const char *what, unsigned wanted);
static void prepare(struct browser_view *view, const char *script);
static void offer_types(struct browser_view *view, const char *const *types, size_t count);
static void offer_files(struct browser_view *view, const char *const *paths, size_t count);
static void over(struct browser_view *view, float x, float y);
static void drop(struct browser_view *view, float x, float y);
static void drag_files(struct browser_view *view, float y, const char *const *paths, size_t count);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void make_file(const char *path, const void *bytes, size_t length);
static void make_files(const char *directory);
static void cases_types(struct browser_view *view);
static void cases_zone(struct browser_view *view);
static void cases_inputs(struct browser_view *view);
static void cases_text(struct browser_view *view);
static void cases_refused(struct browser_view *view);
static void cases_reading(struct browser_view *view, const char *page);
static void case_destroy(int threaded, const char *page, void *stack_base);

/* Keeps what the page writes to its console: an answer to an eval, or a warning. */
static void
console_line(
	void *context,
	struct browser_view *view,
	int level,
	const char *text,
	size_t length)
{
	size_t used;

	(void)context;
	(void)view;

	if (length >= 2 && text[0] == 'R' && text[1] == ' ') {
		length -= 2;
		if (length >= sizeof(result_line))
			length = sizeof(result_line) - 1;
		memcpy(result_line, text + 2, length);
		result_line[length] = '\0';
		return;
	}

	/* A warning (any level above the log's) is kept with those before it. */
	if (level == 0)
		return;
	used = strlen(warnings);
	if (used + length + 2 > sizeof(warnings))
		return;
	memcpy(warnings + used, text, length);
	warnings[used + length] = '\n';
	warnings[used + length + 1] = '\0';
}

/* Keeps the answer about the drag. */
static void
drag_answer(
	void *context,
	struct browser_view *view,
	unsigned action)
{
	(void)context;
	(void)view;

	last_answer = action;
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

/* Checks the value of an expression, giving it 5 seconds to come. */
static void
wait_value(
	struct browser_view *view,
	const char *what,
	const char *script,
	const char *wanted)
{
	const char *got;
	int round;
	int same;

	same = 0;
	got = "";
	for (round = 0; round < 25 && !same; round++) {
		got = value_of(view, script);
		same = strcmp(got, wanted) == 0;
		if (!same)
			wait_ms(view, 40);
	}
	check(same, what, got, wanted);
}

/* Checks the operation last answered to the program. */
static void
expect_answer(
	const char *what,
	unsigned wanted)
{
	char got[32];
	char expected[32];

	snprintf(got, sizeof(got), "%u", last_answer);
	snprintf(expected, sizeof(expected), "%u", wanted);
	check(last_answer == wanted, what, got, expected);
}

/* Resets the page and the warnings, and runs a script. */
static void
prepare(
	struct browser_view *view,
	const char *script)
{
	(void)value_of(view, "reset()");
	warnings[0] = '\0';
	(void)value_of(view, script);
}

/* Gives the view the names of the types of a drag that comes over it. */
static void
offer_types(
	struct browser_view *view,
	const char *const *types,
	size_t count)
{
	struct browser_drop offer;
	int error;

	memset(&offer, 0, sizeof(offer));
	offer.types = types;
	offer.type_count = count;
	error = browser_view_drag_offer(view, &offer);
	check(error == 0, "the types are told", error == 0 ? "0" : "an error", "0");
	turn(view);
}

/* Gives the view the paths dropped, without letting the page's tasks run. */
static void
offer_files(
	struct browser_view *view,
	const char *const *paths,
	size_t count)
{
	struct browser_drop offer;
	int error;

	memset(&offer, 0, sizeof(offer));
	offer.files = paths;
	offer.file_count = count;
	error = browser_view_drag_offer(view, &offer);
	check(error == 0, "the files are told", error == 0 ? "0" : "an error", "0");
}

/* The drag from outside is over a place. */
static void
over(
	struct browser_view *view,
	float x,
	float y)
{
	last_answer = 99;
	(void)browser_view_drag_over(view, x, y, 0, 0);
	turn(view);
}

/* The drag from outside is dropped at a place, without letting the page's tasks run. */
static void
drop(
	struct browser_view *view,
	float x,
	float y)
{
	(void)browser_view_drag_drop(view, x, y, 0, 0);
}

/* A whole drag of files to a place: the types, a move over it, then the files and the drop. */
static void
drag_files(
	struct browser_view *view,
	float y,
	const char *const *paths,
	size_t count)
{
	offer_types(view, file_types, 2U);
	over(view, 20, y);
	offer_files(view, paths, count);
	drop(view, 20, y);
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
	callbacks.drag_answer = drag_answer;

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

/* Makes a file of the bytes given. */
static void
make_file(
	const char *path,
	const void *bytes,
	size_t length)
{
	FILE *file;

	file = fopen(path, "w");
	if (file == NULL || fwrite(bytes, 1, length, file) != length || fclose(file) != 0) {
		printf("FAIL (a file)\n");
		exit(1);
	}
}

/* Makes the files, the directory and the pipe the test drops. */
static void
make_files(
	const char *directory)
{
	char base[PATH_BYTES - 64];
	int file;

	snprintf(base, sizeof(base), "%s/" SECRET, directory);
	(void)mkdir(base, 0755);
	snprintf(hello_path, sizeof(hello_path), "%s/\xe3\x81\x82 b.txt", base);
	make_file(hello_path, "hello", 5);
	snprintf(image_path, sizeof(image_path), "%s/p.png", base);
	make_file(image_path, png_bytes, sizeof(png_bytes));

	/* A file of a hole, long to read and short to make. */
	snprintf(big_path, sizeof(big_path), "%s/big.bin", base);
	file = open(big_path, O_WRONLY | O_CREAT, 0644);
	if (file < 0 || ftruncate(file, 200L * 1024L * 1024L) != 0 || close(file) != 0) {
		printf("FAIL (a big file)\n");
		exit(1);
	}

	snprintf(directory_path, sizeof(directory_path), "%s/sub", base);
	(void)mkdir(directory_path, 0755);
	snprintf(fifo_path, sizeof(fifo_path), "%s/pipe", base);
	(void)mkfifo(fifo_path, 0644);
	snprintf(missing_path, sizeof(missing_path), "%s/none", base);
}

/* T1: the types seen while files may be over the page. */
static void
cases_types(
	struct browser_view *view)
{
	prepare(view, "0");
	offer_types(view, file_types, 2U);
	over(view, 20, ZONE_Y);
	expect_answer("the zone takes a copy", BROWSER_DRAG_COPY);
	expect_value(view, "Files comes last, with no file yet", "V", "text/plain,text/uri-list,Files|0|file:|true");
	(void)browser_view_drag_leave(view);
	turn(view);

	prepare(view, "0");
	offer_types(view, text_types, 1U);
	over(view, 20, ZONE_Y);
	expect_value(view, "text alone has no Files", "V", "text/plain|0|string:text/plain|true");
	(void)browser_view_drag_leave(view);
	turn(view);
}

/* T2: two files dropped on the zone, and a drop of a URL alone. */
static void
cases_zone(
	struct browser_view *view)
{
	static const char *const links[] = { "text/uri-list" };
	static const struct browser_clipboard_item urls[] = { { "text/uri-list", "https://u/", 10U } };
	const char *paths[2];
	struct browser_drop offer;

	paths[0] = hello_path;
	paths[1] = image_path;
	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 2U);
	wait_value(view, "the drop comes with the files", "G",
	    "Files|\xe3\x81\x82 b.txt/5/text/plain,p.png/10/image/png|true|20|310||");
	wait_value(view, "and their bytes", "T", "104.101.108.108.111 137.80.78.71.13.10.26.10.1.2");
	expect_value(view, "one drop", "count('drop')", "1");
	expect_value(view, "no directory shown", "(G+V+L.join()).indexOf('" SECRET "')", "-1");

	prepare(view, "0");
	offer_types(view, links, 1U);
	over(view, 20, ZONE_Y);
	memset(&offer, 0, sizeof(offer));
	offer.items = urls;
	offer.count = 1U;
	(void)browser_view_drag_offer(view, &offer);
	drop(view, 20, ZONE_Y);
	turn(view);
	expect_value(view, "a URL's drop has no Files", "G", "text/uri-list||true|20|310||https://u/");
}

/* T3: the file inputs. */
static void
cases_inputs(
	struct browser_view *view)
{
	const char *paths[2];

	paths[0] = hello_path;
	paths[1] = image_path;

	prepare(view, "0");
	offer_types(view, file_types, 2U);
	over(view, 20, ONE_Y);
	expect_answer("an empty file input takes a copy", BROWSER_DRAG_COPY);
	offer_files(view, paths, 1U);
	drop(view, 20, ONE_Y);
	wait_value(view, "drop, input, change", "s()", "drop:one input:one change:one");
	expect_value(view, "and the file is in it", "ONE.value+','+ONE.files.length", "C:\\fakepath\\\xe3\x81\x82 b.txt,1");

	prepare(view, "0");
	drag_files(view, STOP_Y, paths, 1U);
	wait_value(view, "a canceled drop stops", "s()", "drop:stop");
	expect_value(view, "and the input keeps nothing", "STOP.value", "");

	prepare(view, "0");
	drag_files(view, MANY_Y, paths, 2U);
	wait_value(view, "a multiple input takes two", "s()", "drop:many input:many change:many");
	expect_value(view, "both of them", "MANY.files.length+MANY.files[1].name", "2p.png");

	prepare(view, "0");
	drag_files(view, ONE_Y, paths, 2U);
	wait_value(view, "two on an input of one change nothing", "s()", "drop:one");
	wait_ms(view, 200);
	expect_value(view, "and it stays empty", "s()+','+ONE.files.length", "drop:one,0");

	prepare(view, "0");
	offer_types(view, file_types, 2U);
	over(view, 20, OFF_Y);
	expect_answer("a disabled input takes nothing", BROWSER_DRAG_NONE);
	(void)browser_view_drag_leave(view);
	turn(view);

	prepare(view, "0");
	offer_types(view, file_types, 2U);
	over(view, 20, LABEL_Y);
	expect_answer("a label takes nothing", BROWSER_DRAG_NONE);
	(void)browser_view_drag_leave(view);
	turn(view);

	prepare(view, "0");
	offer_types(view, text_types, 1U);
	over(view, 20, ONE_Y);
	expect_answer("a text drag is not for an input", BROWSER_DRAG_NONE);
	(void)browser_view_drag_leave(view);
	turn(view);
}

/* T4: a textarea and an editing host. */
static void
cases_text(
	struct browser_view *view)
{
	const char *paths[1];

	paths[0] = hello_path;

	prepare(view, "0");
	drag_files(view, TA_Y, paths, 1U);
	wait_ms(view, 400);
	expect_value(view, "a textarea that did not take the drag hears no drop", "count('drop')+','+A.value", "0,");
	expect_value(view, "but that it left", "s()", "dragleave:ta");

	prepare(view, "takes=true");
	drag_files(view, TA_Y, paths, 1U);
	wait_value(view, "one that took it hears the drop", "count('drop')", "1");
	wait_ms(view, 200);
	expect_value(view, "and nothing goes in", "A.value+','+count('input')", ",0");

	prepare(view, "0");
	drag_files(view, HOST_Y, paths, 1U);
	wait_ms(view, 400);
	expect_value(view, "an editing host gets nothing", "count('drop')+','+K.textContent", "0,start");
}

/* T5: paths that cannot be read, and too many of them. */
static void
cases_refused(
	struct browser_view *view)
{
	static const char *many[1001];
	const char *paths[2];
	const char *bad[3];
	size_t index;

	bad[0] = missing_path;
	bad[1] = directory_path;
	bad[2] = fifo_path;
	paths[0] = hello_path;
	for (index = 0; index < 3U; index++) {
		paths[1] = bad[index];
		prepare(view, "0");
		drag_files(view, ZONE_Y, paths, 2U);
		wait_value(view, "a path not read: the drag leaves", "s()", "dragleave:zone");
		check(strstr(warnings, NOT_READ) != NULL, "with the warning", warnings, NOT_READ);
	}

	for (index = 0; index < 1001U; index++)
		many[index] = hello_path;
	prepare(view, "0");
	drag_files(view, ZONE_Y, many, 1001U);
	wait_value(view, "1001 files: the drag leaves", "s()", "dragleave:zone");
	check(strstr(warnings, TOO_LARGE) != NULL, "with the other warning", warnings, TOO_LARGE);
}

/* T6: what happens while the files are being read. */
static void
cases_reading(
	struct browser_view *view,
	const char *page)
{
	const char *paths[1];

	paths[0] = big_path;

	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 1U);
	(void)browser_view_drag_leave(view);
	last_answer = 99;
	(void)browser_view_drag_over(view, 20, TA_Y, 0, 0);
	turn(view);
	expect_answer("an over while reading takes nothing", BROWSER_DRAG_NONE);
	wait_value(view, "and the drop still comes, once", "count('drop')+','+count('dragleave')", "1,0");

	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 1U);
	offer_types(view, text_types, 1U);
	wait_ms(view, 1500);
	expect_value(view, "a new drag drops the old files", "count('drop')", "0");
	(void)browser_view_drag_leave(view);
	turn(view);

	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 1U);
	(void)value_of(view, "Z.remove()");
	wait_ms(view, 1500);
	expect_value(view, "a target taken out hears no drop", "count('drop')", "0");

	(void)browser_view_load(view, page);
	wait_ms(view, 800);
	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 1U);
	(void)browser_view_load(view, page);
	wait_ms(view, 1500);
	expect_value(view, "a page shown since hears nothing", "L.length+','+G", "0,");
}

/* T6: a view destroyed while the files are being read. */
static void
case_destroy(
	int threaded,
	const char *page,
	void *stack_base)
{
	struct browser_view *view;
	const char *paths[1];
	int error;

	paths[0] = big_path;
	error = make(threaded, page, stack_base, &view);
	if (error != 0) {
		check(0, "a view to destroy", "none", "one");
		return;
	}
	prepare(view, "0");
	drag_files(view, ZONE_Y, paths, 1U);
	browser_view_destroy(view);
	usleep(300000);
	check(1, "a view destroyed while reading", "", "");
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	struct browser_drop offer;
	const char *relative[1];
	char path[1024];
	FILE *page;
	int error;
	int threaded;

	/* The page and the files. */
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
	make_files(argv[1]);
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}

		/* A path that is not absolute is refused. */
		relative[0] = "a.txt";
		memset(&offer, 0, sizeof(offer));
		offer.files = relative;
		offer.file_count = 1U;
		error = browser_view_drag_offer(view, &offer);
		check(error == EINVAL, "a relative path is refused", error == EINVAL ? "EINVAL" : "other", "EINVAL");

		cases_types(view);
		cases_zone(view);
		cases_inputs(view);
		cases_text(view);
		cases_refused(view);
		cases_reading(view, path);
		browser_view_destroy(view);
		case_destroy(threaded, path, __builtin_frame_address(0));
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

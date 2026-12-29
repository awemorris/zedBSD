/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of asking the program for files: a press of an <input
 * type=file> (the pointer, its label, Space, Enter, input.click() from a
 * listener, showPicker()) calls choose_file once, with multiple and the
 * extensions accept names; a disabled input, a canceled click, a click() with
 * no action of the person's and a second press while one waits call nothing;
 * a cancel answers with a cancel event, in a later turn than the click's
 * listeners, and keeps the files; a wrong number or path is refused; and a
 * page left while it waits tells BROWSER_FILE_CANCEL.  A chosen path is read:
 * the input gets the files with their names, sizes, times, types and bytes,
 * with input and change (cancel when they are the ones it had), and a path
 * that cannot be read or files over the limits end with a warning and cancel.
 * A webkitdirectory input asks for a folder and gets every file in it, with
 * its path from the folder.
 *
 * Run from the repository's root by tests/browser-file-picker-host-test.sh,
 * which builds libbrowser first and passes it the directory for the pages
 * (with the font web.ttf in it).  Each input's top is written out.  Prints one
 * line per check and a summary; the last line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* The warning a click() with no action of the person's writes. */
#define NO_ACTION	"A file chooser opens only after the user's action."

/* The warnings of files that are not put into the input. */
#define NOT_READ	"The chosen files could not be read."
#define TOO_LARGE	"The chosen files are too large for a page."

/* The time of the files the cases make, in milliseconds since 1970. */
#define MADE_MS		1700000000123LL

/*
 * The page.  A keyup of "eval:..." tells what the script evaluates to.  L
 * lists the clicks the window heard and the cancel, input and change events,
 * and C whether each input and change was composed.
 */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
	"@font-face{font-family:W;src:url(web.ttf)}"
	"*{margin:0;padding:0}body{font:16px/20px W}"
	"input,label,button{position:absolute;left:0;width:400px;height:20px;border:0;white-space:nowrap;"
	"font:16px/20px W;outline:0;overflow:hidden}"
	"</style></head><body>"
	"<input type=file id=f1 style=\"top:0\">"
	"<label id=l for=f1 style=\"top:30px\">label of the first</label>"
	"<input type=file id=f2 multiple accept=\".PNG, .tar.gz\" style=\"top:60px\">"
	"<button id=b style=\"top:90px\" onclick=\"f1.click();L.push('after')\">click</button>"
	"<button id=s style=\"top:120px\" onclick=\"f1.showPicker()\">picker</button>"
	"<input type=file id=d disabled style=\"top:150px\">"
	"<input type=file id=p style=\"top:180px\" onclick=\"event.preventDefault()\">"
	"<a id=a href=\"other.html\"><input type=file id=fa style=\"top:210px\"></a>"
	"<input type=file id=c1 accept=\"image/png\" style=\"top:240px\">"
	"<input type=file id=c2 accept=\"image/*\" style=\"top:270px\">"
	"<input type=file id=c3 accept=\"text/plain,.txt\" style=\"top:300px\">"
	"<input type=file id=c4 accept=\"foo/bar\" style=\"top:330px\">"
	"<input type=file id=c5 accept=\"\" style=\"top:360px\">"
	"<input type=file id=c6 accept=\".a$b, Audio/MPEG, .jpg , image/jpeg\" style=\"top:390px\">"
	"<form id=fm><input type=file id=s1 name=up style=\"top:420px\"></form>"
	"<form id=fw><input type=file webkitdirectory accept=\".png\" id=w1 name=dir style=\"top:450px\"></form>"
	"<input type=file webkitdirectory id=w2 style=\"top:480px\">"
	"<script>var L=[],C=[],marker=1;"
	"function composed(e){C.push(e.type+':'+e.composed)}"
	"addEventListener('input',composed,true);addEventListener('change',composed,true);"
	"function heard(e){L.push(e.type+':'+e.target.id+':'+e.bubbles+':'+e.cancelable)}"
	"addEventListener('cancel',heard,true);addEventListener('input',heard,true);addEventListener('change',heard,true);"
	"addEventListener('click',function(e){L.push('click:'+e.target.id)});"
	"addEventListener('keyup',function(kev){"
	"if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);"
	"</script></body></html>";

/* The page a waiting request's page goes to. */
static const char other_text[] = "<!DOCTYPE html><title>other</title><p>other";

/* The last value ("R ...") the page told, and the warnings it wrote. */
static char result_line[512];
static char warnings[2048];

/* What choose_file was asked: the requests and the cancels, and the last one's. */
static int opened;
static int cancels;
static uint64_t last_id;
static uint64_t previous_id;
static uint64_t cancel_id;
static int last_operation;
static int last_multiple;
static char last_extensions[512];
static int answer_inside;
static int answer_inside_error;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void choose_file(void *context, struct browser_view *view, const struct browser_file_request *request);
static void wake(void *context);
static void turn(struct browser_view *view);
static void wait_ms(struct browser_view *view, int ms);
static const char *value_of(struct browser_view *view, const char *script);
static void check(int ok, const char *what, const char *got, const char *wanted);
static void check_number(const char *what, long got, long wanted);
static void expect_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void forget(struct browser_view *view);
static void click(struct browser_view *view, float y);
static void press_key(struct browser_view *view, const char *key, const char *code, const char *text);
static int answer(struct browser_view *view, uint64_t id, const char *const *paths, size_t count);
static void expect_opened(const char *what, int wanted);
static void expect_extensions(struct browser_view *view, float y, const char *what, const char *wanted);
static int make(int threaded, int chooser, const char *path, void *stack_base, struct browser_view **out);
static void press_cases(struct browser_view *view);
static void refusal_cases(struct browser_view *view);
static void accept_cases(struct browser_view *view);
static void cancel_cases(struct browser_view *view);
static void wait_cases(struct browser_view *view, int threaded);
static void leave_cases(struct browser_view *view, int threaded, const char *other);
static void other_views(int threaded, const char *path, void *stack_base, const char *directory);
static void wait_value(struct browser_view *view, const char *what, const char *script, const char *wanted);
static void pick(struct browser_view *view, float y, const char *const *paths, size_t count);
static void path_in(char *path, size_t size, const char *directory, const char *name);
static void make_file(const char *path, const void *bytes, size_t length, long long modified_ms);
static void make_sparse(const char *path, off_t size);
static void read_cases(struct browser_view *view, const char *directory);
static void same_cases(struct browser_view *view, const char *directory);
static void failure_cases(struct browser_view *view, const char *directory);
static void limit_cases(struct browser_view *view, const char *directory);
static void slow_cases(struct browser_view *view, const char *directory, const char *path, const char *other);
static void folder_cases(struct browser_view *view, const char *directory);
static void make_folder(const char *path);
static void make_deep(const char *directory, const char *name, int levels);
static void deep_cases(struct browser_view *view, const char *directory);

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

/* Keeps the request, and answers it at once when the case asks for that. */
static void
choose_file(
	void *context,
	struct browser_view *view,
	const struct browser_file_request *request)
{
	(void)context;

	if (request->operation == BROWSER_FILE_CANCEL) {
		cancels++;
		cancel_id = request->id;
		return;
	}
	opened++;
	previous_id = last_id;
	last_id = request->id;
	last_operation = (int)request->operation;
	last_multiple = request->multiple;
	snprintf(last_extensions, sizeof(last_extensions), "%s", request->extensions == NULL ? "(null)" : request->extensions);
	if (answer_inside)
		answer_inside_error = browser_view_files_answer(view, request->id, NULL, 0);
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

/* Asks the page for the value of an expression (a keyup, which gives the page no action of the person's). */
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

/* Checks a number. */
static void
check_number(
	const char *what,
	long got,
	long wanted)
{
	char got_text[32];
	char wanted_text[32];

	snprintf(got_text, sizeof(got_text), "%ld", got);
	snprintf(wanted_text, sizeof(wanted_text), "%ld", wanted);
	check(got == wanted, what, got_text, wanted_text);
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

/* Forgets the calls, the warnings and the events heard. */
static void
forget(
	struct browser_view *view)
{
	(void)value_of(view, "L.length=0;C.length=0");
	opened = 0;
	cancels = 0;
	warnings[0] = '\0';
	answer_inside = 0;
	answer_inside_error = -1;
}

/* Clicks the main button at the left of the row at y. */
static void
click(
	struct browser_view *view,
	float y)
{
	(void)browser_view_pointer_move(view, 5, y, 0);
	(void)browser_view_pointer_button(view, 5, y, BROWSER_BUTTON_PRIMARY, 1, 0);
	(void)browser_view_pointer_button(view, 5, y, BROWSER_BUTTON_PRIMARY, 0, 0);
	turn(view);
}

/* Presses and lets go a key. */
static void
press_key(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text)
{
	(void)browser_view_key(view, key, code, text, 1, 0, 0);
	(void)browser_view_key(view, key, code, text, 0, 0, 0);
	turn(view);
}

/* Answers a request and lets the page hear of it. */
static int
answer(
	struct browser_view *view,
	uint64_t id,
	const char *const *paths,
	size_t count)
{
	int error;

	error = browser_view_files_answer(view, id, paths, count);
	turn(view);
	return error;
}

/* Checks the number of requests. */
static void
expect_opened(
	const char *what,
	int wanted)
{
	check_number(what, opened, wanted);
}

/* Presses the input of a row and checks the extensions its request names, then cancels it. */
static void
expect_extensions(
	struct browser_view *view,
	float y,
	const char *what,
	const char *wanted)
{
	forget(view);
	click(view, y);
	check(opened == 1 && strcmp(last_extensions, wanted) == 0, what, opened == 1 ? last_extensions : "no request", wanted);
	(void)answer(view, last_id, NULL, 0);
}

/* Makes a view of the page, with or without a file chooser of the program's. */
static int
make(
	int threaded,
	int chooser,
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
	if (chooser)
		callbacks.choose_file = choose_file;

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

/* T1: each way of pressing the input asks once. */
static void
press_cases(
	struct browser_view *view)
{
	forget(view);
	click(view, 10);
	expect_opened("T1 a click asks once", 1);
	check_number("T1 the operation is OPEN", last_operation, BROWSER_FILE_OPEN);
	check(last_id != 0, "T1 the number is not 0", "0", "not 0");
	check_number("T1 one file only", last_multiple, 0);
	check(strcmp(last_extensions, "(null)") == 0, "T1 any file", last_extensions, "(null)");
	check_number("T1 the cancel is taken", answer(view, last_id, NULL, 0), 0);

	forget(view);
	click(view, 40);
	expect_opened("T1 a label's click asks once", 1);
	check(last_id != previous_id, "T1 a new number", "same", "new");
	(void)answer(view, last_id, NULL, 0);

	forget(view);
	(void)value_of(view, "f1.focus()");
	press_key(view, " ", "Space", " ");
	expect_opened("T1 Space asks once", 1);
	(void)answer(view, last_id, NULL, 0);

	forget(view);
	(void)value_of(view, "f1.focus()");
	press_key(view, "Enter", "Enter", "");
	expect_opened("T1 Enter asks once", 1);
	(void)answer(view, last_id, NULL, 0);

	forget(view);
	click(view, 100);
	expect_opened("T1 click() from a button's listener asks once", 1);
	(void)answer(view, last_id, NULL, 0);

	forget(view);
	click(view, 130);
	expect_opened("T1 showPicker() asks once", 1);
	(void)answer(view, last_id, NULL, 0);

	forget(view);
	click(view, 70);
	expect_opened("T1 a multiple input asks once", 1);
	check_number("T1 more than one file", last_multiple, 1);
	(void)answer(view, last_id, NULL, 0);
}

/* T2: what asks nothing, and a link around an input. */
static void
refusal_cases(
	struct browser_view *view)
{
	forget(view);
	click(view, 160);
	expect_opened("T2 a disabled input asks nothing", 0);

	forget(view);
	click(view, 190);
	expect_opened("T2 a canceled click asks nothing", 0);

	forget(view);
	click(view, 220);
	expect_opened("T2 an input in a link asks once", 1);
	(void)answer(view, last_id, NULL, 0);
	wait_ms(view, 600);
	expect_value(view, "T2 and the page stays", "String(window.marker)+location.href.slice(-9)", "1page.html");
}

/* T3: the extensions of accept. */
static void
accept_cases(
	struct browser_view *view)
{
	const char *found;
	char spaced[600];
	int ok;

	expect_extensions(view, 70, "T3 .PNG, .tar.gz", "png gz");
	expect_extensions(view, 250, "T3 image/png", "png");
	expect_extensions(view, 310, "T3 text/plain,.txt", "txt");
	expect_extensions(view, 340, "T3 foo/bar", "(null)");
	expect_extensions(view, 370, "T3 empty", "(null)");
	expect_extensions(view, 400, "T3 a bad extension dropped, a type, a repeat once", "mp3 jpg jpeg");

	/* Every picture of the table, and no video. */
	forget(view);
	click(view, 280);
	snprintf(spaced, sizeof(spaced), " %s ", last_extensions);
	found = strstr(spaced, " png jpg ");
	ok = found == spaced;
	ok = ok && strstr(spaced, " gif ") != NULL;
	ok = ok && strstr(spaced, " webp ") != NULL;
	ok = ok && strstr(spaced, " svg ") != NULL;
	ok = ok && strstr(spaced, " mp4 ") == NULL;
	check(opened == 1 && ok, "T3 image/*", last_extensions, "png jpg ... gif webp svg, no mp4");
	(void)answer(view, last_id, NULL, 0);
}

/* T4: a cancel's event, and the files it keeps. */
static void
cancel_cases(
	struct browser_view *view)
{
	(void)value_of(view, "var dt=new DataTransfer();dt.items.add(new File(['x'],'kept.txt'));f1.files=dt.files");
	forget(view);
	click(view, 10);
	expect_value(view, "T4 no event before the answer", "L.join()", "click:f1");
	(void)answer(view, last_id, NULL, 0);
	expect_value(view, "T4 one cancel, which bubbles and cannot be canceled, and no input or change", "L.join()",
	    "click:f1,cancel:f1:true:false");
	expect_value(view, "T4 the files stay", "f1.files.length+':'+f1.files[0].name", "1:kept.txt");

	/* Answered from inside the callback: still after the listeners of the clicks. */
	forget(view);
	answer_inside = 1;
	click(view, 100);
	expect_opened("T4 the callback answers", 1);
	check_number("T4 the answer from inside is taken", answer_inside_error, 0);
	wait_ms(view, 200);
	expect_value(view, "T4 the cancel comes after the click's listeners", "L.join()",
	    "click:f1,after,click:b,cancel:f1:true:false");

	/* The request used the click up: a click() of the cancel's listener asks nothing and is told why. */
	forget(view);
	click(view, 10);
	(void)value_of(view, "f1.addEventListener('cancel',function(){f2.click()},{once:true})");
	(void)answer(view, last_id, NULL, 0);
	expect_opened("T4 the request used the action up", 1);
	check(strstr(warnings, NO_ACTION) != NULL, "T4 and the console says so", warnings, NO_ACTION);
}

/* T5: a second press, wrong answers, and an input taken out while it waits. */
static void
wait_cases(
	struct browser_view *view,
	int threaded)
{
	static const char *const relative[] = {"a.txt"};
	static const char *const nothing[] = {NULL};
	uint64_t first;

	forget(view);
	click(view, 10);
	first = last_id;
	click(view, 10);
	click(view, 70);
	expect_opened("T5 a second press while one waits asks nothing", 1);
	check_number("T5 a number never asked", answer(view, first + 100U, NULL, 0), threaded ? 0 : ENOENT);
	check_number("T5 a relative path", answer(view, first, relative, 1), EINVAL);
	check_number("T5 a NULL path", answer(view, first, nothing, 1), EINVAL);
	check_number("T5 no paths with a count", answer(view, first, NULL, 1), EINVAL);
	expect_value(view, "T5 none of them fires an event", "L.join()", "click:f1,click:f1,click:f2");

	/* The presses while it waited left their action, which the cancel's listener may use. */
	(void)value_of(view, "L.length=0;f1.addEventListener('cancel',function(){f2.click()},{once:true})");
	check_number("T5 the right number", answer(view, first, NULL, 0), 0);
	wait_ms(view, 200);
	expect_opened("T5 the cancel's listener asks again", 2);
	check(last_id != first, "T5 with a new number", "same", "new");
	check_number("T5 an answered number", answer(view, first, NULL, 0), threaded ? 0 : ENOENT);
	(void)answer(view, last_id, NULL, 0);

	/* An input out of the document still hears its cancel. */
	forget(view);
	click(view, 10);
	(void)value_of(view, "window.out=f1;out.addEventListener('cancel',function(){L.push('own')});out.remove();L.length=0");
	(void)answer(view, last_id, NULL, 0);
	expect_value(view, "T5 an input taken out hears the cancel", "L.join()", "own");
	(void)value_of(view, "document.body.appendChild(out)");
	turn(view);
}

/* T6: a page left while a request waits. */
static void
leave_cases(
	struct browser_view *view,
	int threaded,
	const char *other)
{
	uint64_t first;

	forget(view);
	click(view, 10);
	expect_opened("T6 a request waits", 1);
	first = last_id;
	(void)browser_view_load(view, other);
	wait_ms(view, 800);
	check_number("T6 leaving the page cancels it once", cancels, 1);
	check(cancel_id == first, "T6 with its number", "other", "same");
	check_number("T6 a late answer", answer(view, first, NULL, 0), threaded ? 0 : ENOENT);
	check_number("T6 one cancel still", cancels, 1);
}

/* Asks for the value of an expression until it is the wanted one, for five seconds at most. */
static void
wait_value(
	struct browser_view *view,
	const char *what,
	const char *script,
	const char *wanted)
{
	struct timespec start;
	struct timespec now;
	const char *got;
	long long passed;

	clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		got = value_of(view, script);
		if (strcmp(got, wanted) == 0)
			break;
		clock_gettime(CLOCK_MONOTONIC, &now);
		passed = (long long)(now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
		if (passed > 5000)
			break;
		wait_ms(view, 100);
	}
	check(strcmp(got, wanted) == 0, what, got, wanted);
}

/* Presses the input of a row and answers with paths. */
static void
pick(
	struct browser_view *view,
	float y,
	const char *const *paths,
	size_t count)
{
	forget(view);
	click(view, y);
	(void)answer(view, last_id, paths, count);
}

/* Writes the path of a name in the directory of the pages. */
static void
path_in(
	char *path,
	size_t size,
	const char *directory,
	const char *name)
{
	snprintf(path, size, "%s/%s", directory, name);
}

/* Makes a file of bytes, changed at a time. */
static void
make_file(
	const char *path,
	const void *bytes,
	size_t length,
	long long modified_ms)
{
	struct timespec times[2];
	int descriptor;
	ssize_t written;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (descriptor < 0) {
		check(0, "a file of the cases", path, "made");
		return;
	}
	written = length == 0 ? 0 : write(descriptor, bytes, length);
	times[0].tv_sec = (time_t)(modified_ms / 1000);
	times[0].tv_nsec = (long)(modified_ms % 1000) * 1000000L;
	times[1] = times[0];
	if (written != (ssize_t)length || futimens(descriptor, times) != 0)
		check(0, "a file of the cases", path, "written");
	close(descriptor);
}

/* Makes a file that is one hole of a size. */
static void
make_sparse(
	const char *path,
	off_t size)
{
	int descriptor;

	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (descriptor < 0 || ftruncate(descriptor, size) != 0)
		check(0, "a sparse file of the cases", path, "made");
	if (descriptor >= 0)
		close(descriptor);
}

/* T7 and T8: chosen files are read into the input, with their names, sizes, times, types and bytes. */
static void
read_cases(
	struct browser_view *view,
	const char *directory)
{
	static const char words[] = "hello, world";
	char text[1024];
	char one[1024];
	char empty[1024];
	char odd[1024];
	const char *chosen[3];

	/* One file into an input of a form. */
	path_in(text, sizeof(text), directory, "\xe3\x81\x82 b.txt");
	make_file(text, words, sizeof(words) - 1, MADE_MS);
	chosen[0] = text;
	pick(view, 430, chosen, 1);
	wait_value(view, "T7 input then change, not cancelable", "L.join()",
	    "click:s1,input:s1:true:false,change:s1:true:false");
	expect_value(view, "T7 input is composed and change is not", "C.join()", "input:true,change:false");
	expect_value(view, "T7 one file, its name and size", "s1.files.length+':'+s1.files[0].name+':'+s1.files[0].size",
	    "1:\xe3\x81\x82 b.txt:12");
	expect_value(view, "T7 its time", "String(s1.files[0].lastModified)", "1700000000123");
	expect_value(view, "T7 its type", "s1.files[0].type", "text/plain");
	(void)value_of(view, "window.read='';s1.files[0].text().then(function(t){window.read=t})");
	wait_value(view, "T7 its bytes", "read", "hello, world");
	expect_value(view, "T7 the value", "s1.value", "C:\\fakepath\\\xe3\x81\x82 b.txt");
	(void)value_of(view, "window.body='';new Response(new FormData(fm)).text().then(function(t){window.body=t})");
	wait_value(view, "T7 the form sends it", "String(body.indexOf('hello, world')>0&&body.indexOf('filename=\"\xe3\x81\x82 b.txt\"')>0)", "true");

	/* Three files, one of them empty and one with a name that is not UTF-8, into a multiple input. */
	path_in(one, sizeof(one), directory, "one.txt");
	path_in(empty, sizeof(empty), directory, "empty.bin");
	path_in(odd, sizeof(odd), directory, "b\xff" "c.txt");
	make_file(one, "1", 1, MADE_MS);
	make_file(empty, "", 0, MADE_MS);
	make_file(odd, "22", 2, MADE_MS);
	chosen[0] = one;
	chosen[1] = empty;
	chosen[2] = odd;
	pick(view, 70, chosen, 3);
	wait_value(view, "T8 three files, in the paths' order", "String(f2.files.length+':'+f2.files[0].name+':'+f2.files[1].name+':'+f2.files[1].size+':'+f2.files[1].type)",
	    "3:one.txt:empty.bin:0:");
	expect_value(view, "T8 a byte that is not UTF-8 is U+FFFD", "String(f2.files[2].name.charCodeAt(1))+':'+f2.files[2].size", "65533:2");

	/* Two into an input that takes one. */
	chosen[0] = empty;
	chosen[1] = one;
	pick(view, 430, chosen, 2);
	wait_value(view, "T8 an input that takes one takes the first", "s1.files.length+':'+s1.files[0].name", "1:empty.bin");
}

/* T9: the files an input has already end with cancel and stay the same list. */
static void
same_cases(
	struct browser_view *view,
	const char *directory)
{
	char path[1024];
	const char *chosen[1];

	path_in(path, sizeof(path), directory, "same.txt");
	make_file(path, "first", 5, MADE_MS);
	chosen[0] = path;
	pick(view, 10, chosen, 1);
	wait_value(view, "T9 the first choice", "f1.files.length+':'+f1.files[0].name", "1:same.txt");
	(void)value_of(view, "window.before=f1.files");

	pick(view, 10, chosen, 1);
	wait_value(view, "T9 the same file again is a cancel", "L.join()", "click:f1,cancel:f1:true:false");
	expect_value(view, "T9 and the list is the same object", "String(f1.files===before)", "true");

	make_file(path, "another", 7, MADE_MS + 1000);
	pick(view, 10, chosen, 1);
	wait_value(view, "T9 a changed file is a change", "L.join()", "click:f1,input:f1:true:false,change:f1:true:false");
	expect_value(view, "T9 and a new list", "String(f1.files!==before)+':'+f1.files[0].size", "true:7");
}

/* T10: a path that cannot be read ends with a warning and cancel, keeping the files. */
static void
failure_cases(
	struct browser_view *view,
	const char *directory)
{
	static const char *const names[] = {"zzmissing", "zzfolder", "zzpipe"};
	static const char *const what[] = {"T10 a missing path", "T10 a directory", "T10 a pipe"};
	char path[1024];
	char readable[1024];
	char label[128];
	const char *chosen[2];
	size_t index;

	path_in(path, sizeof(path), directory, "zzfolder");
	(void)mkdir(path, 0755);
	path_in(path, sizeof(path), directory, "zzpipe");
	if (mkfifo(path, 0644) != 0 && errno != EEXIST)
		check(0, "a pipe of the cases", path, "made");

	for (index = 0; index < 3; index++) {
		path_in(path, sizeof(path), directory, names[index]);
		chosen[0] = path;
		pick(view, 10, chosen, 1);
		wait_value(view, what[index], "L.join()", "click:f1,cancel:f1:true:false");
		snprintf(label, sizeof(label), "%s warns without the name", what[index]);
		check(strstr(warnings, NOT_READ) != NULL && strstr(warnings, "zz") == NULL, label, warnings, NOT_READ);
	}

	/* One that can be read and one that cannot. */
	path_in(readable, sizeof(readable), directory, "one.txt");
	path_in(path, sizeof(path), directory, "zzmissing");
	chosen[0] = readable;
	chosen[1] = path;
	pick(view, 70, chosen, 2);
	wait_value(view, "T10 one unreadable of two", "L.join()", "click:f2,cancel:f2:true:false");
	expect_value(view, "T10 which keeps the files", "String(f2.files.length)", "3");
}

/* T11: too many files or too many bytes end with a warning and cancel. */
static void
limit_cases(
	struct browser_view *view,
	const char *directory)
{
	static const char *many[1001];
	char one[1024];
	char huge[1024];
	char half[1024];
	const char *chosen[2];
	size_t index;

	path_in(one, sizeof(one), directory, "one.txt");
	for (index = 0; index < 1001; index++)
		many[index] = one;
	pick(view, 70, many, 1001);
	wait_value(view, "T11 1001 files", "L.join()", "click:f2,cancel:f2:true:false");
	check(strstr(warnings, TOO_LARGE) != NULL, "T11 too many is told", warnings, TOO_LARGE);

	path_in(huge, sizeof(huge), directory, "huge.bin");
	make_sparse(huge, (off_t)300 * 1024 * 1024);
	chosen[0] = huge;
	pick(view, 10, chosen, 1);
	wait_value(view, "T11 a file of 300 MiB", "L.join()", "click:f1,cancel:f1:true:false");
	check(strstr(warnings, TOO_LARGE) != NULL, "T11 too large is told", warnings, TOO_LARGE);

	path_in(half, sizeof(half), directory, "half.bin");
	make_sparse(half, (off_t)150 * 1024 * 1024);
	chosen[0] = half;
	chosen[1] = half;
	pick(view, 70, chosen, 2);
	wait_value(view, "T11 two files over the limit together", "L.join()", "click:f2,cancel:f2:true:false");
	check(strstr(warnings, TOO_LARGE) != NULL, "T11 the total is told", warnings, TOO_LARGE);
}

/* T12: a page left while a large file is read hears nothing, and the next page takes files. */
static void
slow_cases(
	struct browser_view *view,
	const char *directory,
	const char *path,
	const char *other)
{
	char big[1024];
	char one[1024];
	const char *chosen[1];

	path_in(big, sizeof(big), directory, "big.bin");
	make_sparse(big, (off_t)200 * 1024 * 1024);
	chosen[0] = big;
	forget(view);
	click(view, 10);
	check_number("T12 the answer of a large file", browser_view_files_answer(view, last_id, chosen, 1), 0);
	(void)browser_view_load(view, other);
	wait_ms(view, 800);
	check_number("T12 no cancel to the program after its answer", cancels, 0);

	/* The next page takes files. */
	(void)browser_view_load(view, path);
	wait_ms(view, 800);
	path_in(one, sizeof(one), directory, "one.txt");
	chosen[0] = one;
	pick(view, 10, chosen, 1);
	wait_value(view, "T12 the next page takes files", "L.join()", "click:f1,input:f1:true:false,change:f1:true:false");
}

/* Makes a folder of the cases, one there already kept. */
static void
make_folder(
	const char *path)
{
	if (mkdir(path, 0755) != 0 && errno != EEXIST)
		check(0, "a folder of the cases", path, "made");
}

/* Makes a folder with folders nested in it, a file in the deepest. */
static void
make_deep(
	const char *directory,
	const char *name,
	int levels)
{
	char path[2048];
	size_t used;
	int level;

	path_in(path, sizeof(path), directory, name);
	make_folder(path);
	for (level = 0; level < levels; level++) {
		used = strlen(path);
		snprintf(path + used, sizeof(path) - used, "/d");
		make_folder(path);
	}
	used = strlen(path);
	snprintf(path + used, sizeof(path) - used, "/f.txt");
	make_file(path, "f", 1, MADE_MS);
}

/* T13, T14 and T16: a folder gives every file in it, in the order of the names, with its path from the folder. */
static void
folder_cases(
	struct browser_view *view,
	const char *directory)
{
	static const char names[] = "Array.from(w1.files).map(function(f){return f.name+'|'+f.webkitRelativePath}).join()";
	static const char trip[] = ".note|Trip/.note,a.txt|Trip/a.txt,b.png|Trip/sub/b.png";
	char path[1024];
	char folder[1024];
	const char *chosen[1];

	/* The folder of the example, its path ended with a slash. */
	path_in(folder, sizeof(folder), directory, "Trip");
	make_folder(folder);
	path_in(path, sizeof(path), folder, "a.txt");
	make_file(path, "a", 1, MADE_MS);
	path_in(path, sizeof(path), folder, ".note");
	make_file(path, "n", 1, MADE_MS);
	path_in(path, sizeof(path), folder, "sub");
	make_folder(path);
	path_in(path, sizeof(path), folder, "sub/b.png");
	make_file(path, "png", 3, MADE_MS);
	path_in(path, sizeof(path), folder, "sub/empty");
	make_folder(path);
	path_in(path, sizeof(path), directory, "Trip/");
	chosen[0] = path;
	pick(view, 460, chosen, 1);
	check_number("T13 a folder is asked for", last_operation, (long)BROWSER_FILE_FOLDER);
	check(last_multiple != 0 && strcmp(last_extensions, "(null)") == 0, "T13 for every file", last_extensions, "(null)");
	wait_value(view, "T13 input and change", "L.join()", "click:w1,input:w1:true:false,change:w1:true:false");
	expect_value(view, "T13 the names and paths", names, trip);
	expect_value(view, "T13 the type from the name", "w1.files[2].type+':'+w1.files[2].size", "image/png:3");

	/* The same folder without the slash is the same choice. */
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T13 the same folder again is a cancel", "L.join()", "click:w1,cancel:w1:true:false");

	/* A file chosen by itself, for T16. */
	path_in(path, sizeof(path), directory, "one.txt");
	chosen[0] = path;
	pick(view, 430, chosen, 1);
	wait_value(view, "T16 a file of its own", "String(s1.files.length)", "1");

	/* T16: the form sends each file under its path, and only a folder's files have one. */
	(void)value_of(view, "window.body='';new Response(new FormData(fw)).text().then(function(t){window.body=t})");
	wait_value(view, "T16 the form sends the path", "String(body.indexOf('filename=\"Trip/sub/b.png\"')>0)", "true");
	expect_value(view, "T16 a file chosen by itself has none", "'['+s1.files[0].webkitRelativePath+new File([],'n').webkitRelativePath+']'", "[]");
	expect_value(view, "T16 the attribute reflects", "[w1.webkitdirectory,f1.webkitdirectory].join()", "true,false");
	expect_value(view, "T16 and is set and taken off",
	    "f1.webkitdirectory=true;var had=f1.hasAttribute('webkitdirectory');f1.webkitdirectory=false;[had,f1.hasAttribute('webkitdirectory')].join()",
	    "true,false");

	/* T14: links to folders, pipes and empty folders do not stop the walk; a link to a file is read. */
	path_in(folder, sizeof(folder), directory, "Links");
	make_folder(folder);
	path_in(path, sizeof(path), folder, "r.txt");
	make_file(path, "r", 1, MADE_MS);
	path_in(path, sizeof(path), folder, "self");
	if (symlink(".", path) != 0 && errno != EEXIST)
		check(0, "a link of the cases", path, "made");
	path_in(path, sizeof(path), folder, "f");
	if (symlink("r.txt", path) != 0 && errno != EEXIST)
		check(0, "a link of the cases", path, "made");
	path_in(path, sizeof(path), folder, "gone");
	if (symlink("nothing", path) != 0 && errno != EEXIST)
		check(0, "a link of the cases", path, "made");
	path_in(path, sizeof(path), folder, "p");
	if (mkfifo(path, 0644) != 0 && errno != EEXIST)
		check(0, "a pipe of the cases", path, "made");
	path_in(path, sizeof(path), folder, "e");
	make_folder(path);
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T14 input and change", "L.join()", "click:w1,input:w1:true:false,change:w1:true:false");
	expect_value(view, "T14 the file and the link to it", names, "f|Links/f,r.txt|Links/r.txt");

	chosen[0] = path;
	pick(view, 460, chosen, 1);
	wait_value(view, "T14 an empty folder empties the input", "L.join()", "click:w1,input:w1:true:false,change:w1:true:false");
	expect_value(view, "T14 which holds nothing", "String(w1.files.length)", "0");
	pick(view, 490, chosen, 1);
	wait_value(view, "T14 an empty folder into an empty input is a cancel", "L.join()", "click:w2,cancel:w2:true:false");
}

/* T15: too many files, folders too deep and what cannot be read end with a warning and cancel. */
static void
deep_cases(
	struct browser_view *view,
	const char *directory)
{
	char path[1024];
	char folder[1024];
	char name[32];
	const char *chosen[1];
	int index;

	/* 1001 files. */
	path_in(folder, sizeof(folder), directory, "Many");
	make_folder(folder);
	for (index = 0; index < 1001; index++) {
		snprintf(name, sizeof(name), "m%04d", index);
		path_in(path, sizeof(path), folder, name);
		make_file(path, "", 0, MADE_MS);
	}
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T15 1001 files", "L.join()", "click:w1,cancel:w1:true:false");
	check(strstr(warnings, TOO_LARGE) != NULL, "T15 too many is told", warnings, TOO_LARGE);

	/* 64 folders deep is taken, 65 is not. */
	make_deep(directory, "Deep64", 64);
	path_in(folder, sizeof(folder), directory, "Deep64");
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T15 64 folders deep", "String(w1.files.length)+':'+(w1.files.length?w1.files[0].name:'')", "1:f.txt");
	make_deep(directory, "Deep65", 65);
	path_in(folder, sizeof(folder), directory, "Deep65");
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T15 65 folders deep", "L.join()", "click:w1,cancel:w1:true:false");
	check(strstr(warnings, TOO_LARGE) != NULL, "T15 too deep is told", warnings, TOO_LARGE);

	/* A folder or a file that cannot be read (the root reads everything). */
	if (geteuid() == 0) {
		printf("skipped: what cannot be read (run as root)\n");
		return;
	}
	path_in(folder, sizeof(folder), directory, "Locked");
	make_folder(folder);
	path_in(path, sizeof(path), folder, "zzlocked");
	make_folder(path);
	(void)chmod(path, 0);
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T15 a folder that cannot be read", "L.join()", "click:w1,cancel:w1:true:false");
	check(strstr(warnings, NOT_READ) != NULL && strstr(warnings, "zz") == NULL, "T15 the folder is told without names", warnings, NOT_READ);
	(void)chmod(path, 0755);

	path_in(folder, sizeof(folder), directory, "Hidden");
	make_folder(folder);
	path_in(path, sizeof(path), folder, "zzfile");
	(void)chmod(path, 0644);
	make_file(path, "h", 1, MADE_MS);
	(void)chmod(path, 0);
	chosen[0] = folder;
	pick(view, 460, chosen, 1);
	wait_value(view, "T15 a file that cannot be read", "L.join()", "click:w1,cancel:w1:true:false");
	check(strstr(warnings, NOT_READ) != NULL && strstr(warnings, "zz") == NULL, "T15 the file is told without names", warnings, NOT_READ);
	(void)chmod(path, 0644);
}

/* A view just made (no action of the person's yet), a view with no chooser, and views destroyed while one waits or reads. */
static void
other_views(
	int threaded,
	const char *path,
	void *stack_base,
	const char *directory)
{
	struct browser_view *view;
	const char *chosen[1];
	char big[1024];
	int error;

	/* A click() from a timer before the person did anything. */
	error = make(threaded, 1, path, stack_base, &view);
	if (error != 0) {
		check(0, "T2 a view", "error", "0");
		return;
	}
	forget(view);
	(void)value_of(view, "setTimeout(function(){f1.click()},20)");
	wait_ms(view, 400);
	expect_opened("T2 click() with no action asks nothing", 0);
	check(strstr(warnings, NO_ACTION) != NULL, "T2 and the console says so", warnings, NO_ACTION);

	/* A request the view still waits for when it goes. */
	click(view, 10);
	expect_opened("a press then asks", 1);
	browser_view_destroy(view);

	/* A view destroyed while a large file is read. */
	error = make(threaded, 1, path, stack_base, &view);
	if (error != 0) {
		check(0, "T12 a view", "error", "0");
		return;
	}
	forget(view);
	click(view, 10);
	path_in(big, sizeof(big), directory, "big.bin");
	chosen[0] = big;
	check_number("T12 a view destroyed while it reads", browser_view_files_answer(view, last_id, chosen, 1), 0);
	browser_view_destroy(view);

	/* A program with no chooser: nothing happens, and nothing is told. */
	error = make(threaded, 0, path, stack_base, &view);
	if (error != 0) {
		check(0, "a view with no chooser", "error", "0");
		return;
	}
	forget(view);
	click(view, 10);
	expect_value(view, "with no chooser a press does nothing", "L.join()", "click:f1");
	check(warnings[0] == '\0', "with no chooser nothing is warned", warnings, "");
	browser_view_destroy(view);
}

int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char path[1024];
	char other[1024];
	FILE *page;
	int error;
	int threaded;

	/* The pages. */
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
	snprintf(other, sizeof(other), "%s/other.html", argv[1]);
	page = fopen(other, "w");
	if (page == NULL || fwrite(other_text, 1, sizeof(other_text) - 1, page) != sizeof(other_text) - 1 || fclose(page) != 0) {
		printf("FAIL (the other page)\n");
		return 1;
	}
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, 1, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		press_cases(view);
		refusal_cases(view);
		accept_cases(view);
		cancel_cases(view);
		wait_cases(view, threaded);
		leave_cases(view, threaded, other);
		browser_view_destroy(view);

		/* The files are read on a page shown afresh. */
		error = make(threaded, 1, path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		read_cases(view, argv[1]);
		same_cases(view, argv[1]);
		failure_cases(view, argv[1]);
		limit_cases(view, argv[1]);
		slow_cases(view, argv[1], path, other);
		folder_cases(view, argv[1]);
		deep_cases(view, argv[1]);
		browser_view_destroy(view);
		other_views(threaded, path, __builtin_frame_address(0), argv[1]);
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

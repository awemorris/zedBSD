/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the search in a page (browser_view_find): which text of
 * a page is found (across elements and soft breaks, in shadow trees, frames
 * and buttons, ruby base and annotation, not across blocks, not in hidden,
 * inert, generated or control text), the words typed one at a time, the
 * flags and the errors, a page a script changes, another page and the way
 * back, the end of the search, a view that is not seen, and a long page
 * searched a little at a time.
 *
 * Run from the repository's root by tests/browser-find-host-test.sh, which
 * builds libbrowser first and passes it the directory for the pages (with the
 * font web.ttf in it).  Prints one line per check and a summary; the last
 * line is PASS or FAIL.
 */

#include <browser/browser.h>
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The view's size. */
#define WIDTH		800
#define HEIGHT		600

/* How many paragraphs the long page has. */
#define LONG_PARAGRAPHS	100000

/* The longest one round of the search may take on the long page, in milliseconds. */
#define ROUND_MS	100.0

/* The font every page declares. */
#define STYLE		"<style>@font-face{font-family:W;src:url(web.ttf)}*{margin:0;padding:0;border:0}body,button{font:16px/20px W}</style>"

/* The script that tells what a key "eval:..." evaluates to. */
#define EVAL		"<script>addEventListener('keyup',function(kev){if(kev.key.indexOf('eval:')===0)console.log('R '+eval(kev.key.substring(5)))},true);</script>"

/* The page of the cases: each word looked for stands once, where the case says. */
static const char page_text[] =
	"<!DOCTYPE html><html><head><meta charset=\"utf-8\">" STYLE
	"<style>.b::before{content:\"zbefore\"}</style></head><body>"
	"<p>za<b>pp</b>a</p>"
	"<p>zblo</p><p>ck</p>"
	"<p>zli<br>ne</p>"
	"<p>zw<wbr>b&shy;r</p>"
	"<p>zh<span style=\"visibility:hidden\">x</span>id</p>"
	"<p style=\"display:none\">zgone</p>"
	"<p style=\"text-transform:uppercase\">zstra\xc3\x9f" "e</p>"
	"<p>\xe6\xbc\xa2\xe5\xad\x97\n\xe6\xa4\x9c\xe7\xb4\xa2</p>"
	"<p><ruby>\xe6\x9d\xb1<rt>\xe3\x81\xa8\xe3\x81\x86</rt>\xe4\xba\xac<rt>\xe3\x81\x8d\xe3\x82\x87\xe3\x81\x86</rt></ruby></p>"
	"<div id=host></div><script>host.attachShadow({mode:'open'}).innerHTML='<p>zshadow</p>'</script>"
	"<iframe srcdoc=\"<p>zframe</p>\"></iframe>"
	"<iframe style=\"display:none\" srcdoc=\"<p>zhiddenframe</p>\"></iframe>"
	"<p><input value=zvalue></p>"
	"<p><button>zbutton</button></p>"
	"<p class=b>x</p>"
	"<p inert>zinert</p>"
	"<p><img alt=zalt></p>"
	"<p><select><option>zoption</option></select></p>"
	"<details><summary>s</summary><p>zclosed</p></details>"
	"<p>in<span style=\"display:inline-block\">block</span></p>"
	"<p>zfl<span style=\"float:left\">oat</span></p>"
	"<table><tr><td>zce</td><td>ll</td></tr></table>"
	"<p style=\"content-visibility:hidden\">zskipped</p>"
	"<p style=\"opacity:0\">zclear</p>"
	"<p style=\"user-select:none\">znoselect</p>"
	"<div id=added></div>"
	EVAL
	"</body></html>";

/* The page of the typing, and the second page of the way back. */
static const char small_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE "<p>zappa</p>" EVAL;
static const char other_text[] =
	"<!DOCTYPE html><meta charset=\"utf-8\">" STYLE "<p>zappa zappa</p>" EVAL;

/* The last value ("R ...") the page told. */
static char result_line[512];

/* What the find_told callback was told last, and how many times since a case began. */
static int told_count;
static struct browser_find told_last;

/* The pixels the view is drawn into. */
static uint32_t pixels[WIDTH * HEIGHT];

static int failures;
static int checks;

static void console_line(void *context, struct browser_view *view, int level, const char *text, size_t length);
static void find_told(void *context, struct browser_view *view, const struct browser_find *found);
static void wake(void *context);
static double now_ms(void);
static void wait_ms(struct browser_view *view, int ms);
static int wait_done(struct browser_view *view, int ms);
static void check(int ok, const char *what);
static void expect(struct browser_view *view, const char *what, const char *words, unsigned flags, unsigned count, int capped);
static void expect_told(const char *what, unsigned count, int done);
static const char *value_of(struct browser_view *view, const char *script);
static void write_page(const char *path, const char *text);
static void write_long(const char *path);
static int make(int threaded, const char *path, void *stack_base, struct browser_view **out);
static void cases(struct browser_view *view);
static void changes(struct browser_view *view, const char *directory);
static void long_page(struct browser_view *view, const char *path);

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

	if (length >= 2 && text[0] == 'R' && text[1] == ' ') {
		length -= 2;
		if (length >= sizeof(result_line))
			length = sizeof(result_line) - 1;
		memcpy(result_line, text + 2, length);
		result_line[length] = '\0';
	}
}

/* Keeps what the search has found. */
static void
find_told(
	void *context,
	struct browser_view *view,
	const struct browser_find *found)
{
	(void)context;
	(void)view;

	told_count++;
	told_last = *found;
}

/* The wake of a view of its own threads: the loop polls anyway. */
static void
wake(
	void *context)
{
	(void)context;
}

/* The monotonic clock in milliseconds. */
static double
now_ms(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
}

/* Runs the view's work and draws it for a while. */
static void
wait_ms(
	struct browser_view *view,
	int ms)
{
	int passed;

	for (passed = 0; passed < ms; passed += 10) {
		browser_view_process(view);
		(void)browser_view_draw_pixels(view, pixels, WIDTH, HEIGHT, WIDTH * 4);
		usleep(10000);
	}
}

/* Runs the view until the search told it is done; reports whether it did within ms. */
static int
wait_done(
	struct browser_view *view,
	int ms)
{
	double end;

	end = now_ms() + ms;
	while (now_ms() < end) {
		browser_view_process(view);
		if (told_count > 0 && told_last.done)
			return 1;
		usleep(2000);
	}
	return 0;
}

/* Counts one check. */
static void
check(
	int ok,
	const char *what)
{
	checks++;
	if (ok) {
		printf("ok: %s\n", what);
		return;
	}
	failures++;
	printf("FAIL: %s\n", what);
}

/* Looks for words and checks the count told when the search is done. */
static void
expect(
	struct browser_view *view,
	const char *what,
	const char *words,
	unsigned flags,
	unsigned count,
	int capped)
{
	char name[512];
	int done;
	int error;

	told_count = 0;
	memset(&told_last, 0, sizeof(told_last));
	error = browser_view_find(view, words, flags);
	done = wait_done(view, 5000);
	snprintf(name, sizeof(name), "%s (count %u, capped %d; told %d times: count %u current %u done %d capped %d)", what, count,
	    capped, told_count, told_last.count, told_last.current, told_last.done, told_last.capped);
	/* With places the first one is marked: each search here starts before or at it. */
	check(error == 0 && done && told_last.count == count && told_last.current == (count != 0 ? 1U : 0U) &&
	    told_last.capped == capped, name);
}

/* Runs a while and checks what the last report said. */
static void
expect_told(
	const char *what,
	unsigned count,
	int done)
{
	char name[512];

	snprintf(name, sizeof(name), "%s (count %u done %d; told %d times: count %u done %d)", what, count, done, told_count,
	    told_last.count, told_last.done);
	check(told_count > 0 && told_last.count == count && told_last.done == done, name);
}

/* Asks the page for the value of an expression. */
static const char *
value_of(
	struct browser_view *view,
	const char *script)
{
	char name[1024];
	int round;

	result_line[0] = '\0';
	snprintf(name, sizeof(name), "eval:%s", script);
	(void)browser_view_key(view, name, "KeyQ", "", 0, 0, 0);
	for (round = 0; round < 200 && result_line[0] == '\0'; round++) {
		browser_view_process(view);
		usleep(2000);
	}
	return result_line;
}

/* Writes a page's file. */
static void
write_page(
	const char *path,
	const char *text)
{
	FILE *page;

	page = fopen(path, "w");
	if (page == NULL || fputs(text, page) < 0 || fclose(page) != 0) {
		printf("FAIL (the page %s)\n", path);
		exit(1);
	}
}

/* Writes the long page: many paragraphs, and a word only the last one has. */
static void
write_long(
	const char *path)
{
	FILE *page;
	int i;

	page = fopen(path, "w");
	if (page == NULL) {
		printf("FAIL (the long page)\n");
		exit(1);
	}
	fputs("<!DOCTYPE html><meta charset=\"utf-8\">" STYLE, page);
	for (i = 0; i < LONG_PARAGRAPHS; i++)
		fprintf(page, "<p>paragraph number %d of the long page</p>", i);
	fputs("<p>zneedle</p>", page);
	if (fclose(page) != 0) {
		printf("FAIL (the long page)\n");
		exit(1);
	}
}

/* Makes a view of a page. */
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
	callbacks.find_told = find_told;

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
	wait_ms(*out, 1000);

	/* Succeeded: the page is shown. */
	return 0;
}

/* Which text of a page is found, the flags and the errors. */
static void
cases(
	struct browser_view *view)
{
	static char long_words[1100];
	int error;

	/* What is found. */
	expect(view, "across elements", "zappa", 0, 1, 0);
	expect(view, "not across paragraphs", "zblock", 0, 0, 0);
	expect(view, "not across br", "zline", 0, 0, 0);
	expect(view, "across wbr and soft hyphen", "zwbr", 0, 1, 0);
	expect(view, "around hidden text", "zhid", 0, 1, 0);
	expect(view, "not display none", "zgone", 0, 0, 0);
	expect(view, "text-transform result", "zstrasse", 0, 1, 0);
	expect(view, "a line break between kanji", "\xe6\xbc\xa2\xe5\xad\x97\xe6\xa4\x9c\xe7\xb4\xa2", 0, 1, 0);
	expect(view, "ruby base", "\xe6\x9d\xb1\xe4\xba\xac", 0, 1, 0);
	expect(view, "ruby annotation", "\xe3\x81\xa8\xe3\x81\x86\xe3\x81\x8d\xe3\x82\x87\xe3\x81\x86", 0, 1, 0);
	expect(view, "not across base and annotation", "\xe6\x9d\xb1\xe3\x81\xa8\xe3\x81\x86", 0, 0, 0);
	expect(view, "a shadow tree", "zshadow", 0, 1, 0);
	expect(view, "a frame", "zframe", 0, 1, 0);
	expect(view, "not a hidden frame", "zhiddenframe", 0, 0, 0);
	expect(view, "not an input value", "zvalue", 0, 0, 0);
	expect(view, "a button", "zbutton", 0, 1, 0);
	expect(view, "not a before pseudo-element", "zbefore", 0, 0, 0);
	expect(view, "not inert text", "zinert", 0, 0, 0);
	expect(view, "not an alt", "zalt", 0, 0, 0);
	expect(view, "not an option", "zoption", 0, 0, 0);
	expect(view, "not a closed details", "zclosed", 0, 0, 0);
	expect(view, "not across inline-block", "inblock", 0, 0, 0);
	expect(view, "not across a float", "zfloat", 0, 0, 0);
	expect(view, "not across table cells", "zcell", 0, 0, 0);
	expect(view, "not content-visibility hidden", "zskipped", 0, 0, 0);
	expect(view, "opacity 0", "zclear", 0, 1, 0);
	expect(view, "user-select none", "znoselect", 0, 1, 0);

	/* The flags. */
	expect(view, "any case", "ZAPPA", 0, 1, 0);
	expect(view, "match case, the other case", "ZAPPA", BROWSER_FIND_MATCH_CASE, 0, 0);
	expect(view, "match case, the same case", "zappa", BROWSER_FIND_MATCH_CASE, 1, 0);

	/* No words, and the errors. */
	expect(view, "no words", "", 0, 0, 0);
	memset(long_words, 'a', 1025);
	long_words[1025] = '\0';
	error = browser_view_find(view, long_words, 0);
	check(error == E2BIG, "1025 units are too many");
	long_words[1024] = '\0';
	error = browser_view_find(view, long_words, 0);
	check(error == 0, "1024 units are taken");
	error = browser_view_find(view, NULL, 0);
	check(error == EINVAL, "no text is EINVAL");
	error = browser_view_find_end(view);
	check(error == 0, "the search ends");
	error = browser_view_find_end(view);
	check(error == 0, "ending again is nothing");
}

/* The words typed, a page that changes, another page and the way back, the end and a view not seen. */
static void
changes(
	struct browser_view *view,
	const char *directory)
{
	char path[1024];
	char other[1024];
	int told;

	/* The words typed one at a time on a small page. */
	snprintf(path, sizeof(path), "%s/small.html", directory);
	snprintf(other, sizeof(other), "%s/other.html", directory);
	(void)browser_view_load(view, path);
	wait_ms(view, 800);
	expect(view, "typed z", "z", 0, 1, 0);
	expect(view, "typed za", "za", 0, 1, 0);
	expect(view, "typed zap", "zap", 0, 1, 0);

	/* A script adds paragraphs, and takes them out again: the count follows within two seconds. */
	expect(view, "before the script", "zadd", 0, 0, 0);
	told_count = 0;
	(void)value_of(view, "window.zp=document.createElement('p');zp.textContent='zadd';document.body.appendChild(zp);1");
	wait_ms(view, 2000);
	expect_told("a paragraph added is found", 1, 1);
	told_count = 0;
	(void)value_of(view, "document.body.removeChild(zp);window.zp=null;1");
	wait_ms(view, 2000);
	expect_told("a paragraph removed is not found", 0, 1);
	(void)value_of(view, "for(var i=0;i<200000;i++){var x={a:i,b:[i]}};1");
	wait_ms(view, 500);
	expect(view, "after many objects", "zappa", 0, 1, 0);

	/* Another page is searched for the same words, and the one gone back to. */
	told_count = 0;
	(void)browser_view_load(view, other);
	wait_ms(view, 1500);
	expect_told("another page is searched", 2, 1);
	told_count = 0;
	(void)browser_view_go(view, -1);
	wait_ms(view, 1500);
	expect_told("the page gone back to is told", 1, 1);
	told_count = 0;
	(void)browser_view_go(view, 0);
	wait_ms(view, 1500);
	expect_told("a reload is told", 1, 1);

	/* After the end nothing is told. */
	(void)browser_view_find_end(view);
	wait_ms(view, 300);
	told_count = 0;
	(void)value_of(view, "document.body.appendChild(document.createTextNode(' zappa'));1");
	wait_ms(view, 1000);
	check(told_count == 0, "nothing told after the end");

	/* A view that is not seen is not searched until it is. */
	(void)browser_view_set_visible(view, 0);
	wait_ms(view, 300);
	told_count = 0;
	(void)browser_view_find(view, "zappa", 0);
	wait_ms(view, 800);
	check(told_count == 0, "nothing told while not seen");
	browser_view_set_visible(view, 1);
	told = wait_done(view, 3000);
	check(told && told_last.count >= 1, "told once it is seen");
	(void)browser_view_find_end(view);
}

/* The long page: the search goes on a little at a time and no round takes long. */
static void
long_page(
	struct browser_view *view,
	const char *path)
{
	double start;
	double before;
	double spent;
	double longest;
	char name[256];
	int rounds;
	int done;

	/* The first search reads the page. */
	(void)browser_view_load(view, path);
	wait_ms(view, 3000);
	told_count = 0;
	start = now_ms();
	(void)browser_view_find(view, "zneedle", 0);
	done = wait_done(view, 120000);
	printf("long page: first search %.0f ms (count %u)\n", now_ms() - start, told_last.count);
	check(done && told_last.count == 1, "the word at the end of the long page");

	/* The second word's search, a round at a time. */
	told_count = 0;
	(void)browser_view_find(view, "znotthere", 0);
	longest = 0.0;
	rounds = 0;
	start = now_ms();
	while (now_ms() - start < 60000.0) {
		before = now_ms();
		browser_view_process(view);
		spent = now_ms() - before;
		rounds++;
		if (spent > longest)
			longest = spent;
		if (told_count > 0 && told_last.done)
			break;
	}
	snprintf(name, sizeof(name), "the longest round of the second search is %.1f ms in %d rounds (%.0f ms in all)", longest, rounds,
	    now_ms() - start);
	check(longest < ROUND_MS && told_last.done && told_last.count == 0, name);

	/* A word on every line stops at the cap. */
	expect(view, "the cap", "paragraph", 0, 20000, 1);
	(void)browser_view_find_end(view);
}

/* The test: the cases in both threadings, the changes, and the long page. */
int
main(
	int argc,
	char **argv)
{
	struct browser_view *view;
	char page_path[1024];
	char path[1024];
	int error;
	int threaded;

	if (argc < 2) {
		fprintf(stderr, "usage: %s BUILD_DIR\n", argv[0]);
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	snprintf(page_path, sizeof(page_path), "%s/page.html", argv[1]);
	write_page(page_path, page_text);
	snprintf(path, sizeof(path), "%s/small.html", argv[1]);
	write_page(path, small_text);
	snprintf(path, sizeof(path), "%s/other.html", argv[1]);
	write_page(path, other_text);
	snprintf(path, sizeof(path), "%s/long.html", argv[1]);
	write_long(path);
	browser_threads_set(browser_threads_posix());

	/* A view on the caller's thread, then one of its own threads. */
	for (threaded = 0; threaded < 2; threaded++) {
		printf("-- %s\n", threaded ? "own threads" : "caller's thread");
		error = make(threaded, page_path, __builtin_frame_address(0), &view);
		if (error != 0) {
			printf("FAIL (view %d)\n", error);
			return 1;
		}
		cases(view);
		changes(view, argv[1]);
		if (!threaded) {
			snprintf(path, sizeof(path), "%s/long.html", argv[1]);
			long_page(view, path);
		}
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

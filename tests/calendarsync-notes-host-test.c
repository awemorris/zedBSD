/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the words of an event's HTML body (calendarsync/notes.c).
 *
 * The expected words and the mark of decoration are written by hand from what
 * a reader of the body sees.  Bodies of the shapes Outlook sends are also cut
 * at every length and put right before a page that cannot be read, so a read
 * past the given length stops the test.
 */

#include "userland/desktop/calendarsync/notes.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* One body, its words and whether writing plain text back would lose something. */
struct test_body {
	const char *html;
	const char *words;
	int rich;
};

/* How many checks failed so far. */
static int failures;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

static void test_check(int ok, int line, const char *text);
static void test_one(const struct test_body *body, int number);
static void test_table(const struct test_body *bodies, size_t count);
static int test_utf8_valid(const char *text);
static void test_cuts(const struct test_body *bodies, size_t count);
static void test_large(const char *unit);

/* The rows of the table of the description. */
static const struct test_body test_rows[] = {
	{ "a<br>b", "a\nb", 0 },
	{ "a<br/>b<BR />c", "a\nb\nc", 0 },
	{ "a<p>b</p>c", "a\nb\nc", 0 },
	{ "<div>a</div><div>b</div>", "a\nb", 0 },
	{ "<DIV>a</DIV><BR>b", "a\n\nb", 0 },
	{ "<h1>T</h1>x", "T\nx", 1 },
	{ "<h6>T</h6>x", "T\nx", 1 },
	{ "<ul><li>one</li><li>two</li></ul>", "one\ntwo", 1 },
	{ "<table><tr><td>a</td></tr><tr><td>b</td></tr></table>", "a\nb", 1 },
	{ "<p>a</p><p>&nbsp;</p><p>b</p>", "a\n\nb", 0 },
	{ "<p>a</p><p> </p><p>b</p>", "a\nb", 0 },
	{ "<div>a</div><div><br></div><div>b</div>", "a\n\nb", 0 },
	{ "<p>&nbsp;</p><p>a</p><p>&nbsp;</p>", "a", 0 },
	{ "<br><br>a<br><br>", "a", 0 },
	{ "a<br><br><br><br><br>b", "a\n\n\nb", 0 },
	{ "x<script>var p = '<p></p>';</script>y", "xy", 1 },
	{ "<style>p { color: red; }</style>y", "y", 0 },
	{ "<head><title>T</title></head><body>y</body>", "y", 0 },
	{ "<SCRIPT>a</scripts>b</SCRIPT >y", "y", 1 },
	{ "x<style>p {}", "x", 0 },
	{ "<!-- c <p> -->y", "y", 0 },
	{ "<!DOCTYPE html><?xml version=\"1.0\"?><![if !supportLists]>y<![endif]>", "y", 0 },
	{ "a<!-- not closed <b>", "a", 0 },
	{ "&amp;&lt;&gt;&quot;&apos;", "&<>\"'", 0 },
	{ "a&nbsp;b", "a b", 0 },
	{ "a\xc2\xa0 b", "a b", 0 },
	{ "&#39;&#x3042;&#X41;&#66;", "'\xe3\x81\x82" "AB", 0 },
	{ "&#0;&#xD800;&#x110000;&#99999999999;&#1;&#x7f;&#x9b;x", "x", 0 },
	{ "a&#10;b&#9;c", "a b c", 0 },
	{ "&foo; AT&T &; &#; &#x;", "&foo; AT&T &; &#; &#x;", 0 },
	{ "a&#x30", "a&#x30", 0 },
	{ "a&am", "a&am", 0 },
	{ "a  \n\t\r\n b", "a b", 0 },
	{ "  a  ", "a", 0 },
	{ "<p>  x  </p>  <p>  y </p>", "x\ny", 0 },
	{ "a<span> b </span>c", "a b c", 0 },
	{ "a<b", "a", 0 },
	{ "a < b <= c <> d", "a < b <= c <> d", 0 },
	{ "a<div class=\"x", "a", 0 },
	{ "<div title=\"a>b\">x</div>", "x", 0 },
	{ "<div title='a>b' data=c>x</div>", "x", 0 },
	{ "a</ >b</3>c", "abc", 0 },
	{ "a\001b\x7f" "c", "abc", 0 },
	{ "\xef\xbb\xbf" "a", "a", 0 },
	{ "a\xff" "b\xc3" "c\xe3\x81", "abc", 0 },
	{ "<div style=\"\">a</div>", "a", 0 },
	{ "<div style=\"color:red\">a</div>", "a", 1 },
	{ "<p STYLE='x'>a</p>", "a", 1 },
	{ "<body style=x>a</body>", "a", 1 },
	{ "<html style=x><head></head></html>a", "a", 1 },
	{ "<span data-style=\"x\">a</span>", "a", 0 },
	{ "<meta style=\"x\">a", "a", 0 },
	{ "<a href=x>a</a>", "a", 1 },
	{ "<font>a</font>", "a", 1 },
	{ "<o:p></o:p>a", "a", 1 },
	{ "<br style=\"a\">", "", 0 },
	{ "<b></b>", "", 0 },
	{ "<div style=x></div>", "", 0 },
	{ "<img src=a>x", "x", 1 },
	{ "", "", 0 }
};

/* Bodies of the shapes Outlook sends: words, a colour, a table, a picture and a reply. */
static const struct test_body test_outlook[] = {
	{ "<html><head>\r\n<meta http-equiv=\"Content-Type\" content=\"text/html; charset=utf-8\"></head><body>\r\n"
	  "<div>Agenda for Monday</div>\r\n<div>Bring the numbers.</div>\r\n</body></html>\r\n",
	  "Agenda for Monday\nBring the numbers.", 0 },
	{ "<html><body>\r\n<p>Please <span style=\"color:red\">read</span> the draft.</p>\r\n</body></html>",
	  "Please read the draft.", 1 },
	{ "<html><body>\r\n<table>\r\n<tr>\r\n<td>Name</td>\r\n<td>Room</td>\r\n</tr>\r\n<tr>\r\n<td>Ann</td>\r\n<td>4</td>\r\n</tr>\r\n</table>\r\n</body></html>",
	  "Name Room\nAnn 4", 1 },
	{ "<html><head></head><body><img src=\"cid:a\" alt=\"\"></body></html>", "", 1 },
	{ "<html><body><div>OK, see you. \xe3\x81\x82</div><div><br></div><hr><div><b>From:</b> Ann<br><b>Sent:</b> Monday</div>"
	  "<blockquote><p>Can we meet&#x3F;&nbsp;</p></blockquote></body></html>",
	  "OK, see you. \xe3\x81\x82\n\nFrom: Ann\nSent: Monday\nCan we meet?", 1 }
};

/* Runs every part and tells how many checks failed. */
int
main(void)
{
	test_table(test_rows, sizeof(test_rows) / sizeof(test_rows[0]));
	test_table(test_outlook, sizeof(test_outlook) / sizeof(test_outlook[0]));
	test_cuts(test_outlook, sizeof(test_outlook) / sizeof(test_outlook[0]));
	test_cuts(test_rows, sizeof(test_rows) / sizeof(test_rows[0]));
	test_large("<div>");
	test_large("<div>x</div>");

	/* Tells how the run went. */
	if (failures != 0) {
		printf("calendarsync-notes: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("calendarsync-notes: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	/* Says only the failures. */
	if (ok == 0) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

/* Checks the words and the mark of one body. */
static void
test_one(
	const struct test_body *body,
	int number)
{
	char *words;
	int rich;
	int error;
	int same;

	words = NULL;
	rich = -1;
	error = cs_notes_from_html(body->html, strlen(body->html), &words, &rich);
	CHECK(error == 0);
	if (error != 0)
		return;

	same = strcmp(words, body->words);
	if (same != 0 || rich != body->rich)
		printf("  body %d: got \"%s\" rich %d, want \"%s\" rich %d\n", number, words, rich, body->words, body->rich);
	CHECK(same == 0);
	CHECK(rich == body->rich);
	free(words);
}

/* Checks every body of a table. */
static void
test_table(
	const struct test_body *bodies,
	size_t count)
{
	size_t i;

	/* Each body alone. */
	for (i = 0; i < count; i++)
		test_one(&bodies[i], (int)i);
}

/* Tells whether a text is well formed UTF-8. */
static int
test_utf8_valid(
	const char *text)
{
	const unsigned char *at;
	unsigned more;
	unsigned long value;
	unsigned long low;

	/* Reads one sequence after another. */
	at = (const unsigned char *)text;
	while (*at != 0U) {
		if (*at < 0x80U) {
			at++;
			continue;
		}
		if (*at >= 0xc2U && *at <= 0xdfU) {
			more = 1U;
			value = *at & 0x1fU;
			low = 0x80UL;
		} else if (*at >= 0xe0U && *at <= 0xefU) {
			more = 2U;
			value = *at & 0x0fU;
			low = 0x800UL;
		} else if (*at >= 0xf0U && *at <= 0xf4U) {
			more = 3U;
			value = *at & 0x07U;
			low = 0x10000UL;
		} else {
			return 0;
		}

		/* Takes the bytes that follow. */
		at++;
		while (more != 0U) {
			if ((*at & 0xc0U) != 0x80U)
				return 0;
			value = value << 6 | (unsigned long)(*at & 0x3fU);
			at++;
			more--;
		}
		if (value < low || value > 0x10ffffUL)
			return 0;
		if (value >= 0xd800UL && value <= 0xdfffUL)
			return 0;
	}

	/* Succeeded: every sequence is good. */
	return 1;
}

/* Cuts each body at every length, ending the bytes right before a page that cannot be read. */
static void
test_cuts(
	const struct test_body *bodies,
	size_t count)
{
	unsigned char *pages;
	unsigned char *end;
	char *words;
	long page;
	size_t length;
	size_t cut;
	size_t i;
	int rich;
	int error;
	int valid;

	page = sysconf(_SC_PAGESIZE);
	pages = mmap(NULL, (size_t)page * 3U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(pages != MAP_FAILED);
	if (pages == MAP_FAILED)
		return;
	error = mprotect(pages + page * 2, (size_t)page, PROT_NONE);
	CHECK(error == 0);
	end = pages + page * 2;

	/* Every length of every body. */
	for (i = 0; i < count; i++) {
		length = strlen(bodies[i].html);
		for (cut = 0; cut <= length; cut++) {
			memcpy(end - cut, bodies[i].html, cut);
			words = NULL;
			error = cs_notes_from_html((const char *)(end - cut), cut, &words, &rich);
			CHECK(error == 0);
			if (error != 0)
				continue;
			valid = test_utf8_valid(words);
			CHECK(valid == 1);
			free(words);
		}
	}
	(void)munmap(pages, (size_t)page * 3U);
}

/* Reads 1 MiB of one unit and holds it to a second. */
static void
test_large(
	const char *unit)
{
	struct timespec before;
	struct timespec after;
	char *html;
	char *words;
	size_t size;
	size_t used;
	size_t step;
	double seconds;
	int rich;
	int error;

	size = 1024U * 1024U;
	step = strlen(unit);
	html = malloc(size);
	CHECK(html != NULL);
	if (html == NULL)
		return;
	for (used = 0; used + step <= size; used += step)
		memcpy(html + used, unit, step);

	(void)clock_gettime(CLOCK_MONOTONIC, &before);
	words = NULL;
	error = cs_notes_from_html(html, used, &words, &rich);
	(void)clock_gettime(CLOCK_MONOTONIC, &after);
	CHECK(error == 0);
	seconds = (double)(after.tv_sec - before.tv_sec) + (double)(after.tv_nsec - before.tv_nsec) / 1e9;
	CHECK(seconds < 1.0);
	free(words);
	free(html);
}

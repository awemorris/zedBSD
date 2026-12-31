/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The form of the browser's history (history.c): which URLs are kept and how,
 * the titles, the lines, the header, reading a file's bytes into a list and
 * writing it back, pruning and erasing.  The expected values are written out
 * by hand from the form's description.
 */

#include "shell/history.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A moment used by the cases, and one day, in ms. */
#define TEST_NOW	1767052800000LL
#define TEST_DAY	(24LL * 60LL * 60LL * 1000LL)

/* The number of failed checks. */
static int failures;

static void check(int ok, const char *what);
static void check_kept(const char *url, const char *expected, const char *what);
static void check_refused(const char *url, const char *what);
static int parse_text(struct history_list *list, const char *text);
static char *many_lines(size_t count, size_t tied, size_t *length);
static void test_schemes(void);
static void test_userinfo(void);
static void test_length(void);
static void test_title(void);
static void test_retitle(void);
static void test_unreadable(void);
static void test_version(void);
static void test_prune(void);
static void test_erase(void);
static void test_round_trip(void);
static void test_many(void);
static void test_lines(void);

/* Records one check's outcome and says it. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
		return;
	}
	printf("FAIL %s\n", what);
	failures++;
}

/* Checks that a URL is kept as expected. */
static void
check_kept(
	const char *url,
	const char *expected,
	const char *what)
{
	char *kept;
	int error;
	int same;

	kept = NULL;
	error = history_url_keep(url, &kept);
	same = 0;
	if (error == 0 && kept != NULL && strcmp(kept, expected) == 0)
		same = 1;
	check(same, what);
	free(kept);
}

/* Checks that a URL is not kept. */
static void
check_refused(
	const char *url,
	const char *what)
{
	char *kept;
	int error;

	kept = NULL;
	error = history_url_keep(url, &kept);
	check(error == ENOTSUP && kept == NULL, what);
	free(kept);
}

/* Reads a text into a list set to zero; returns what the reading returned. */
static int
parse_text(
	struct history_list *list,
	const char *text)
{
	int error;

	memset(list, 0, sizeof(*list));
	error = history_parse(list, text, strlen(text));
	return error;
}

/* Builds a file of count visits, of which the first tied share one older moment. */
static char *
many_lines(
	size_t count,
	size_t tied,
	size_t *length)
{
	char *text;
	size_t used;
	size_t i;
	long long when;
	int written;

	text = malloc(count * 96U + 64U);
	if (text == NULL)
		exit(1);
	written = sprintf(text, "keiland-history 1 1 0\n");
	used = (size_t)written;

	/* The tied ones are older than all the others. */
	for (i = 0U; i < count; i++) {
		if (i < tied)
			when = TEST_NOW - TEST_DAY;
		else
			when = TEST_NOW - TEST_DAY + (long long)i + 1;
		written = sprintf(text + used, "V\t%lld\thttps://e.org/%zu\tT%zu\n", when, i, i);
		used += (size_t)written;
	}
	*length = used;
	return text;
}

/* Cases 1 and 2: which schemes are kept. */
static void
test_schemes(void)
{
	check_kept("http://example.org/a", "http://example.org/a", "1 http is kept");
	check_kept("HTTPS://example.org/a", "HTTPS://example.org/a", "1 the scheme's case does not matter");
	check_kept("file:///home/a/x.html", "file:///home/a/x.html", "1 file is kept unchanged");
	check_kept("/home/u/a.html", "file:///home/u/a.html", "2 a local page's path is kept as a file: URL");
	check_kept("/tmp/a b#1?%.html", "file:///tmp/a%20b%231%3F%25.html", "2 a path's space, hash, question mark and percent are encoded");
	check_kept("/tmp/\xc3\xa9.html", "file:///tmp/%C3%A9.html", "2 a path's bytes past ASCII are encoded");
	check_refused("ftp://example.org/", "2 ftp is not kept");
	check_refused("data:text/plain,x", "2 data is not kept");
	check_refused("about:blank", "2 about is not kept");
	check_refused("javascript:alert(1)", "2 javascript is not kept");
	check_refused("blob:https://e.org/1", "2 blob is not kept");
	check_refused("", "2 empty is not kept");
	check_refused(NULL, "2 NULL is not kept");
}

/* Case 3: the user's name and password are taken out of the authority alone. */
static void
test_userinfo(void)
{
	check_kept("https://a:b@example.org/x?q=1", "https://example.org/x?q=1", "3 name and password are taken out");
	check_kept("http://u@v@host/p", "http://host/p", "3 all up to the last @ is taken out");
	check_kept("https://e.org/?m=a@b", "https://e.org/?m=a@b", "3 an @ in the query stays");
	check_kept("https://e.org#a@b", "https://e.org#a@b", "3 an @ in the fragment stays");
	check_kept("https://e.org/a@b", "https://e.org/a@b", "3 an @ in the path stays");
	check_kept("file:///home/a@b/x", "file:///home/a@b/x", "3 a file's @ stays");
	check_kept("http:x?u=http://a@b/", "http:x?u=http://a@b/", "3 an @ with no authority stays");
}

/* Case 4: long URLs and control bytes are not kept. */
static void
test_length(void)
{
	char url[HISTORY_URL_MAX + 3U];

	memset(url, 'a', sizeof(url));
	memcpy(url, "https://e/", 10U);
	url[HISTORY_URL_MAX] = '\0';
	check_kept(url, url, "4 8191 bytes are kept");

	url[HISTORY_URL_MAX] = 'a';
	url[HISTORY_URL_MAX + 1U] = '\0';
	check_refused(url, "4 8192 bytes are not kept");

	check_refused("https://e.org/a b", "4 a space is refused");
	check_refused("https://e.org/a\tb", "4 a tab is refused");
	check_refused("https://e.org/a\nb", "4 a newline is refused");
	check_refused("https://e.org/a\x7f", "4 DEL is refused");
}

/* Case 5: the titles. */
static void
test_title(void)
{
	char title[HISTORY_TITLE_MAX];
	char longer[600];

	history_title_clean("a\tb\nc\x7f" "d\x01", title, sizeof(title));
	check(strcmp(title, "a b c d ") == 0, "5 control bytes become spaces");

	history_title_clean(NULL, title, sizeof(title));
	check(strcmp(title, "") == 0, "5 NULL is empty");

	/* 510 ASCII and then a character of two bytes: the cut is before it. */
	memset(longer, 'a', 510U);
	memcpy(longer + 510, "\xc3\xa9tail", 7U);
	history_title_clean(longer, title, sizeof(title));
	check(strlen(title) == 510U, "5 a long title is cut at a character's boundary");

	/* A character that ends exactly at 511 bytes stays. */
	memset(longer, 'a', 509U);
	memcpy(longer + 509, "\xc3\xa9tail", 7U);
	history_title_clean(longer, title, sizeof(title));
	check(strlen(title) == 511U, "5 a character that fits stays");
}

/* Case 6: the later title of a visit. */
static void
test_retitle(void)
{
	struct history_list list;
	char *text;
	char *edited;
	size_t length;
	size_t used;
	int written;
	int error;

	error = parse_text(&list,
			   "keiland-history 1 1 0\n"
			   "V\t10\thttps://e.org/\tOld\n"
			   "V\t20\thttps://e.org/\tOld\n"
			   "T\t10\thttps://e.org/\tNew\n"
			   "T\t30\thttps://e.org/\tNone\n"
			   "T\t20\thttps://other.org/\tNone\n");
	check(error == 0 && list.count == 2U, "6 two visits are read");
	check(list.count == 2U && strcmp(list.visits[0].title, "New") == 0, "6 the title of the same moment and URL is replaced");
	check(list.count == 2U && strcmp(list.visits[1].title, "Old") == 0, "6 another visit keeps its title");
	check(list.skipped == 0U, "6 a title with no visit is not an unreadable line");
	history_release(&list);

	/* A visit more than 256 from the end keeps its title. */
	text = many_lines(300U, 0U, &length);
	edited = malloc(length + 256U);
	if (edited == NULL)
		exit(1);
	memcpy(edited, text, length);
	used = length;
	written = sprintf(edited + used, "T\t%lld\thttps://e.org/43\tFar\n", TEST_NOW - TEST_DAY + 44);
	used += (size_t)written;
	written = sprintf(edited + used, "T\t%lld\thttps://e.org/44\tNear\n", TEST_NOW - TEST_DAY + 45);
	used += (size_t)written;
	memset(&list, 0, sizeof(list));
	error = history_parse(&list, edited, used);
	check(error == 0 && list.count == 300U, "6 300 visits are read");
	check(list.count == 300U && strcmp(list.visits[43].title, "T43") == 0, "6 the 257th from the end is not retitled");
	check(list.count == 300U && strcmp(list.visits[44].title, "Near") == 0, "6 the 256th from the end is retitled");
	history_release(&list);
	free(edited);
	free(text);
}

/* Case 7: lines that cannot be read are skipped alone. */
static void
test_unreadable(void)
{
	struct history_list list;
	int error;

	error = parse_text(&list,
			   "keiland-history 1 4 7\n"
			   "V\t10\thttps://e.org/1\tA\n"
			   "V\t20\thttps://e.org/2\n"
			   "X\t30\thttps://e.org/3\tC\n"
			   "V\tten\thttps://e.org/4\tD\n"
			   "V\t\thttps://e.org/5\tE\n"
			   "V\t-5\thttps://e.org/6\tF\n"
			   "V\t12x\thttps://e.org/7\tG\n"
			   "V\t40\t\tH\n"
			   "\n"
			   "V\t50\thttps://e.org/8\t\n"
			   "V\t60\thttps://e.org/9\tI");
	check(error == 0, "7 reading goes on past bad lines");
	check(list.count == 2U, "7 only the good lines are read");
	check(list.count == 2U && strcmp(list.visits[0].url, "https://e.org/1") == 0 && list.visits[0].when_ms == 10, "7 the first is the first");
	check(list.count == 2U && strcmp(list.visits[1].url, "https://e.org/8") == 0 && strcmp(list.visits[1].title, "") == 0, "7 an empty title is read");
	check(list.skipped == 9U, "7 the bad lines are counted");
	check(list.generation == 4U && list.pruned_ms == 7, "7 the header is read");
	history_release(&list);
}

/* Cases 8 and 9: the header. */
static void
test_version(void)
{
	struct history_list list;
	uint64_t generation;
	int64_t pruned;
	size_t used;
	int error;

	error = parse_text(&list, "keiland-history 2 1 0\nV\t10\thttps://e.org/\tA\n");
	check(error == ENOTSUP && list.count == 0U, "8 another version is not read");
	history_release(&list);

	error = history_read_header("keiland-history 2 1 0\n", 22U, &generation, &pruned, &used);
	check(error == ENOTSUP, "8 the header of another version is ENOTSUP");

	generation = 9U;
	error = history_read_header("", 0U, &generation, &pruned, &used);
	check(error == 0 && generation == 0U && pruned == 0 && used == 0U, "9 an empty file is an empty history");

	error = parse_text(&list, "not a history\nV\t10\thttps://e.org/\tA\n");
	check(error == 0 && list.count == 0U && list.generation == 0U, "9 another file is an empty history");
	history_release(&list);

	error = parse_text(&list, "keiland-history 1 1 0");
	check(error == 0 && list.count == 0U && list.generation == 0U, "9 a header with no end is an empty history");
	history_release(&list);
}

/* Case 10: the old ones and those beyond the most kept are taken out. */
static void
test_prune(void)
{
	struct history_list list;
	char *text;
	size_t length;
	size_t removed;
	int written;
	char lines[256];
	long long limit;
	int error;

	limit = TEST_NOW - HISTORY_KEPT_MS;
	written = sprintf(lines, "keiland-history 1 1 0\nV\t%lld\thttps://e.org/a\t\nV\t%lld\thttps://e.org/b\t\nV\t%lld\thttps://e.org/c\t\n",
			  limit - 1, limit, TEST_NOW);
	check(written > 0, "10 the lines are built");
	error = parse_text(&list, lines);
	check(error == 0 && list.count == 3U, "10 three visits are read");
	removed = history_prune(&list, TEST_NOW);
	check(removed == 1U && list.count == 2U, "10 only what is older than 90 days goes");
	check(list.count == 2U && strcmp(list.visits[0].url, "https://e.org/b") == 0, "10 the limit itself stays");
	history_release(&list);

	/* 50,002 visits, the first three of one older moment: two of them go. */
	text = many_lines(HISTORY_KEPT_VISITS + 2U, 3U, &length);
	memset(&list, 0, sizeof(list));
	error = history_parse(&list, text, length);
	check(error == 0 && list.count == HISTORY_KEPT_VISITS + 2U, "10 50,002 visits are read");
	removed = history_prune(&list, TEST_NOW);
	check(removed == 2U && list.count == HISTORY_KEPT_VISITS, "10 the count is brought down to 50,000");
	check(list.count > 1U && strcmp(list.visits[0].url, "https://e.org/2") == 0, "10 of one moment, the first in the list go");
	check(list.count > 1U && strcmp(list.visits[1].url, "https://e.org/3") == 0, "10 the rest keep their order");
	history_release(&list);
	free(text);

	/* A clock before 1970 takes out nothing by age. */
	error = parse_text(&list, "keiland-history 1 1 0\nV\t10\thttps://e.org/\t\n");
	removed = history_prune(&list, 0);
	check(error == 0 && removed == 0U && list.count == 1U, "10 a clock at 0 takes out nothing");
	history_release(&list);
}

/* Case 11: what is erased. */
static void
test_erase(void)
{
	static const char lines[] =
		"keiland-history 1 1 0\n"
		"V\t10\thttps://example.org/a\t\n"
		"V\t20\thttps://Example.ORG:8080/b\t\n"
		"V\t30\thttps://example.org.evil/c\t\n"
		"V\t40\tfile:///tmp/x\t\n"
		"V\t50\thttps://example.org/a\t\n"
		"V\t60\thttp://[::1]:80/\t\n";
	struct history_list list;
	struct history_erase erase;
	const char *host;
	size_t length;
	size_t removed;
	int error;

	length = history_host("https://user@Example.ORG:8080/p", &host);
	check(length == 11U && memcmp(host, "Example.ORG", 11U) == 0, "11 the host without the port");
	length = history_host("http://[::1]:80/", &host);
	check(length == 3U && memcmp(host, "::1", 3U) == 0, "11 the host without the brackets");
	length = history_host("file:///tmp/x", &host);
	check(length == 0U, "11 a file has no host");

	/* A range: from is taken, to is not. */
	error = parse_text(&list, lines);
	erase.from_ms = 20;
	erase.to_ms = 40;
	erase.url = NULL;
	erase.host = NULL;
	removed = history_remove(&list, &erase);
	check(error == 0 && removed == 2U && list.count == 4U, "11 from is taken and to is not");
	check(list.count == 4U && list.visits[1].when_ms == 40, "11 the order is kept");
	history_release(&list);

	/* A page: exactly the same URL. */
	error = parse_text(&list, lines);
	erase.from_ms = INT64_MIN;
	erase.to_ms = INT64_MAX;
	erase.url = "https://example.org/a";
	removed = history_remove(&list, &erase);
	check(error == 0 && removed == 2U && list.count == 4U, "11 the page is the same URL");
	history_release(&list);

	/* A host: ASCII case does not matter, and another host stays. */
	error = parse_text(&list, lines);
	erase.url = NULL;
	erase.host = "EXAMPLE.org";
	removed = history_remove(&list, &erase);
	check(error == 0 && removed == 3U && list.count == 3U, "11 the host matches in either case");
	history_release(&list);

	/* All of the parts together. */
	error = parse_text(&list, lines);
	erase.from_ms = 15;
	erase.to_ms = INT64_MAX;
	removed = history_remove(&list, &erase);
	check(error == 0 && removed == 2U && list.count == 4U, "11 all the parts have to match");
	history_release(&list);

	/* No part given: all of it. */
	error = parse_text(&list, lines);
	erase.from_ms = INT64_MIN;
	erase.host = NULL;
	removed = history_remove(&list, &erase);
	check(error == 0 && removed == 6U && list.count == 0U, "11 no part takes out all");
	history_release(&list);
}

/* The written bytes read back are the same bytes. */
static void
test_round_trip(void)
{
	struct history_list list;
	struct history_list again;
	char *first;
	char *second;
	size_t first_length;
	size_t second_length;
	int error;
	int same;

	error = parse_text(&list,
			   "keiland-history 1 7 123\n"
			   "V\t10\thttps://e.org/\tCats and dogs\n"
			   "V\t20\tfile:///tmp/x\t\n"
			   "T\t20\tfile:///tmp/x\tLater\n");
	check(error == 0 && list.count == 2U, "2 the lines are read");
	first = NULL;
	second = NULL;
	error = history_text(&list, &first, &first_length);
	check(error == 0, "2 the list is written");
	if (error != 0) {
		history_release(&list);
		return;
	}
	check(strcmp(first, "keiland-history 1 7 123\nV\t10\thttps://e.org/\tCats and dogs\nV\t20\tfile:///tmp/x\tLater\n") == 0, "2 the written bytes");

	memset(&again, 0, sizeof(again));
	error = history_parse(&again, first, first_length);
	check(error == 0 && again.count == 2U, "2 the written bytes are read");
	error = history_text(&again, &second, &second_length);
	same = 0;
	if (error == 0 && first_length == second_length && memcmp(first, second, first_length) == 0)
		same = 1;
	check(same, "2 text, parse, text gives the same bytes");

	free(first);
	free(second);
	history_release(&list);
	history_release(&again);
}

/* Case 12: more than the most kept can be held and freed. */
static void
test_many(void)
{
	struct history_list list;
	char *text;
	size_t length;
	int error;

	text = many_lines(HISTORY_KEPT_VISITS + 1U, 0U, &length);
	memset(&list, 0, sizeof(list));
	error = history_parse(&list, text, length);
	check(error == 0 && list.count == HISTORY_KEPT_VISITS + 1U, "12 50,001 visits are held");
	history_release(&list);
	check(list.count == 0U && list.visits == NULL, "12 release sets the list to zero");
	free(text);
}

/* The lines and the header as they are written. */
static void
test_lines(void)
{
	struct history_list list;
	char header[HISTORY_HEADER_MAX];
	char *line;
	size_t length;
	int error;

	line = NULL;
	error = history_line('V', TEST_NOW, "https://a:b@example.org/x?q=1", "Cats", &line, &length);
	check(error == 0 && strcmp(line, "V\t1767052800000\thttps://example.org/x?q=1\tCats\n") == 0 && length == strlen(line), "1 the line of a visit");
	free(line);

	line = NULL;
	error = history_line('T', 5, "https://e.org/", NULL, &line, &length);
	check(error == 0 && strcmp(line, "T\t5\thttps://e.org/\t\n") == 0, "1 the line of a later title");
	free(line);

	line = NULL;
	error = history_line('Q', 5, "https://e.org/", "x", &line, &length);
	check(error == EINVAL && line == NULL, "1 another kind is refused");
	error = history_line('V', 5, "about:blank", "x", &line, &length);
	check(error == ENOTSUP && line == NULL, "2 a URL that is not kept has no line");

	memset(&list, 0, sizeof(list));
	list.generation = 3U;
	list.pruned_ms = 5;
	error = history_header(&list, header, sizeof(header));
	check(error == 0 && strcmp(header, "keiland-history 1 3 5\n") == 0, "1 the header");
	error = history_header(&list, header, 10U);
	check(error == EOVERFLOW, "1 a header that does not fit");
}

int
main(void)
{
	test_schemes();
	test_userinfo();
	test_length();
	test_title();
	test_lines();
	test_retitle();
	test_unreadable();
	test_version();
	test_prune();
	test_erase();
	test_round_trip();
	test_many();
	if (failures != 0) {
		printf("browser-history-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("browser-history-host-test: PASS\n");
	return 0;
}

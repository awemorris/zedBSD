/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the history's list (library-rows.c): the order, a page shown
 * once a day, the local days (in the zone TZ names, given as the argument:
 * tokyo or newyork), the headings, the search, and 50,000 visits (speed).
 * The expected moments are written out from the calendar.
 */

#include "shell/library-rows.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The number of failed checks. */
static int failures;

static void check(int ok, const char *what);
static void add(struct history_list *list, int64_t when_ms, const char *url, const char *title);
static int row_is(const struct library_rows *rows, const struct history_list *list, size_t at, int heading, const char *url, size_t count);
static void test_tokyo(void);
static void test_search(void);
static void test_newyork(void);
static void test_speed(void);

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

/* Puts one visit at the end of a list built by the test. */
static void
add(
	struct history_list *list,
	int64_t when_ms,
	const char *url,
	const char *title)
{
	if (list->count == list->room) {
		list->room = list->room * 2U + 16U;
		list->visits = realloc(list->visits, list->room * sizeof(*list->visits));
		if (list->visits == NULL)
			exit(1);
	}
	list->visits[list->count].when_ms = when_ms;
	list->visits[list->count].url = strdup(url);
	list->visits[list->count].title = strdup(title);
	list->count++;
}

/* Tells whether a row is a heading or not, of a visit of a URL, with a count of a heading. */
static int
row_is(
	const struct library_rows *rows,
	const struct history_list *list,
	size_t at,
	int heading,
	const char *url,
	size_t count)
{
	const struct library_row *row;

	if (at >= rows->count)
		return 0;
	row = &rows->rows[at];
	if (row->heading != heading || row->count != count)
		return 0;
	if (strcmp(list->visits[row->visit].url, url) != 0)
		return 0;
	return 1;
}

/* Cases 1 to 4 and 7, in Tokyo (UTC+9 all year). */
static void
test_tokyo(void)
{
	struct history_list list;
	struct library_rows rows;
	int64_t from;
	int64_t to;
	int error;

	/* 2026-12-30 14:02, 13:00, 12:00 and 2026-12-29 09:00, out of the order of time. */
	memset(&list, 0, sizeof(list));
	memset(&rows, 0, sizeof(rows));
	add(&list, 1798599600000LL, "https://a.example/", "A");
	add(&list, 1798502400000LL, "https://a.example/", "A");
	add(&list, 1798606920000LL, "https://a.example/", "A");
	add(&list, 1798603200000LL, "https://b.example/", "B");
	error = library_rows_build(&rows, &list, NULL);
	check(error == 0 && rows.count == 5U, "1 five rows");
	check(row_is(&rows, &list, 0, 1, "https://a.example/", 2U), "4 the first day's heading counts two pages");
	check(row_is(&rows, &list, 1, 0, "https://a.example/", 0U) && list.visits[rows.rows[1].visit].when_ms == 1798606920000LL, "2 A by its newest visit of the day");
	check(row_is(&rows, &list, 2, 0, "https://b.example/", 0U), "1 then B, newer than A's older visit");
	check(row_is(&rows, &list, 3, 1, "https://a.example/", 1U), "4 the second day's heading counts one");
	check(row_is(&rows, &list, 4, 0, "https://a.example/", 0U) && list.visits[rows.rows[4].visit].when_ms == 1798502400000LL, "2 A again on another day");
	check(rows.rows[0].from_ms == 1798556400000LL && rows.rows[0].to_ms == 1798642800000LL, "3 the first day is from midnight to midnight");
	check(rows.rows[3].from_ms == 1798470000000LL && rows.rows[3].to_ms == 1798556400000LL, "3 the second day");
	check(rows.rows[1].from_ms == rows.rows[0].from_ms && rows.rows[4].to_ms == rows.rows[3].to_ms, "4 a page has its day's moments");

	library_day(1798556400000LL, &from, &to);
	check(from == 1798556400000LL && to == 1798642800000LL, "3 midnight begins its day");
	library_day(1798556399999LL, &from, &to);
	check(from == 1798470000000LL && to == 1798556400000LL, "3 the moment before is the day before");

	/* Of one moment, the later in the list comes first; a future visit keeps its day. */
	add(&list, 1798606920000LL, "https://c.example/", "C");
	add(&list, 1798642800000LL + 100000000000LL, "https://d.example/", "D");
	error = library_rows_build(&rows, &list, "");
	check(error == 0 && row_is(&rows, &list, 0, 1, "https://d.example/", 1U), "1 a future visit is first under its day");
	check(row_is(&rows, &list, 3, 0, "https://c.example/", 0U) && row_is(&rows, &list, 4, 0, "https://a.example/", 0U), "1 of one moment the later in the list first");

	library_rows_release(&rows);
	history_release(&list);

	/* An empty list has no rows, and the rows before are freed. */
	memset(&list, 0, sizeof(list));
	add(&list, 1798599600000LL, "https://a.example/", "A");
	error = library_rows_build(&rows, &list, NULL);
	check(error == 0 && rows.count == 2U, "7 rows of one visit");
	history_release(&list);
	error = library_rows_build(&rows, &list, NULL);
	check(error == 0 && rows.count == 0U && rows.rows == NULL, "7 an empty list has no rows");
	library_rows_release(&rows);
}

/* Cases 5, 6, 7 and 8: the search. */
static void
test_search(void)
{
	struct history_list list;
	struct library_rows rows;
	int error;

	check(library_words_match("cat", "Cats", "https://e.org/") == 1, "5 a word in the title");
	check(library_words_match("CATS e.org", "cats", "https://E.ORG/") == 1, "5 ASCII case does not matter");
	check(library_words_match("cats dogs", "Cats", "https://e.org/") == 0, "5 all the words have to be there");
	check(library_words_match("e.org cats", "Cats", "https://e.org/") == 1, "5 one in the title and one in the URL");
	check(library_words_match("\xe7\x8c\xab", "\xe7\x8c\xab\xe3\x81\xae", "x") == 1, "5 other characters by their bytes");
	check(library_words_match("\xe7\x8a\xac", "\xe7\x8c\xab", "x") == 0, "5 another character is not found");
	check(library_words_match("", "x", "y") == 1 && library_words_match("   ", "x", "y") == 1 && library_words_match(NULL, "x", "y") == 1, "8 no words search for all");

	memset(&list, 0, sizeof(list));
	memset(&rows, 0, sizeof(rows));
	add(&list, 1798606920000LL, "https://a.example/", "Apple");
	add(&list, 1798502400000LL, "https://b.example/", "Banana");
	error = library_rows_build(&rows, &list, "banana");
	check(error == 0 && rows.count == 2U && row_is(&rows, &list, 0, 1, "https://b.example/", 1U), "6 a day with nothing found has no heading");
	error = library_rows_build(&rows, &list, "cherry");
	check(error == 0 && rows.count == 0U, "7 nothing found gives no rows");
	error = library_rows_build(&rows, &list, " ");
	check(error == 0 && rows.count == 4U, "8 blank words give all");
	library_rows_release(&rows);
	history_release(&list);
}

/* Case 3 in New York: a day of 23 hours and one of 25. */
static void
test_newyork(void)
{
	int64_t from;
	int64_t to;

	/* 2026-03-08 12:00, the day the clock goes forward. */
	library_day(1772985600000LL, &from, &to);
	check(from == 1772946000000LL && to == 1773028800000LL, "3 a day of 23 hours");
	check(to - from == 23LL * 3600000LL, "3 which is 23 hours long");

	/* 2026-11-01 12:00, the day it goes back. */
	library_day(1793552400000LL, &from, &to);
	check(from == 1793505600000LL && to == 1793595600000LL, "3 a day of 25 hours");
	check(to - from == 25LL * 3600000LL, "3 which is 25 hours long");
}

/* Case 9: 50,000 visits of 5,000 pages over 90 days within 100 ms. */
static void
test_speed(void)
{
	struct history_list list;
	struct library_rows rows;
	struct timespec before;
	struct timespec after;
	char url[64];
	long long spent;
	int error;
	int i;

	memset(&list, 0, sizeof(list));
	memset(&rows, 0, sizeof(rows));
	for (i = 0; i < 50000; i++) {
		snprintf(url, sizeof(url), "https://example.org/page/%d", (i * 7919) % 5000);
		add(&list, 1798606920000LL - (long long)i * 155520LL, url, "A title of a page");
	}
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = library_rows_build(&rows, &list, NULL);
	clock_gettime(CLOCK_MONOTONIC, &after);
	spent = (after.tv_sec - before.tv_sec) * 1000LL + (after.tv_nsec - before.tv_nsec) / 1000000LL;
	printf("     50,000 visits: %lld ms, %zu rows\n", spent, rows.count);
	check(error == 0 && rows.count > 5000U, "9 the rows of 50,000 visits");
	check(spent < 100, "9 within 100 ms");
	clock_gettime(CLOCK_MONOTONIC, &before);
	error = library_rows_build(&rows, &list, "title page/49");
	clock_gettime(CLOCK_MONOTONIC, &after);
	spent = (after.tv_sec - before.tv_sec) * 1000LL + (after.tv_nsec - before.tv_nsec) / 1000000LL;
	printf("     searched: %lld ms, %zu rows\n", spent, rows.count);
	check(error == 0 && spent < 100, "9 a search within 100 ms");
	library_rows_release(&rows);
	history_release(&list);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 2)
		return 2;
	if (strcmp(argv[1], "tokyo") == 0) {
		test_tokyo();
		test_search();
	} else if (strcmp(argv[1], "newyork") == 0) {
		test_newyork();
	} else {
		test_speed();
	}
	if (failures != 0) {
		printf("%s: %d failed\n", argv[1], failures);
		return 1;
	}
	return 0;
}

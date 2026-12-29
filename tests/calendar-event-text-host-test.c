/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what Calendar takes from a piece of text (event-text.c): the
 * text kept, its title, the day and the times read in it and the order of
 * the day and the month.  The expected values are written from the rules of
 * reading, not from what the code reports.  Built and run by
 * tests/calendar-event-text-host-test.sh, over the host's regular
 * expressions and over those of zedBSD's libc (TEST_ZED).
 */

#include "event-text.h"

#include <errno.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest one reading of a repeated text may take, in milliseconds; the script sets it for each build. */
#ifndef TEST_LIMIT_MS
#define TEST_LIMIT_MS	3000L
#endif

/* The host's side of the test: a clock, and for zedBSD's expressions the parts of the shim. */
long test_now_ms(void);
#ifdef TEST_ZED
int test_use_utf8(void);
long test_fail_after(long count);
int __zed_collate_symbol(void *locale, const char *name, size_t length, uint32_t *sequence, size_t *count);
int __zed_collate_equiv(void *locale, uint32_t character, uint32_t *out, size_t capacity);
#endif
#ifdef TEST_NO_ASAN
size_t __sanitizer_get_allocated_size(const volatile void *memory);
#endif

/* One row of the reading: its number, the day it is read on (year 0: 2026-12-29), whether the day is first, the text, and the answer. */
struct test_row {
	int number;
	int year;
	int month;
	int day;
	int day_first;
	const char *text;
	const char *wanted;
};

/* The rows. */
static const struct test_row test_rows[] = {
	{ 1, 0, 0, 0, 0, "2026-12-29", "2026-12-29 -" },
	{ 2, 0, 0, 0, 0, "2027/01/05 定例", "2027-01-05 -" },
	{ 3, 0, 0, 0, 0, "2027.01.05", "2027-01-05 -" },
	{ 4, 0, 0, 0, 0, "12/29 打ち合わせ", "2026-12-29 -" },
	{ 5, 0, 0, 0, 0, "12/28", "2027-12-28 -" },
	{ 6, 0, 0, 0, 0, "1月5日(火) 14:00〜15:30 会議室A", "2027-01-05 14:00-15:30" },
	{ 7, 0, 0, 0, 0, "2027年1月5日", "2027-01-05 -" },
	{ 8, 0, 0, 0, 0, "令和9年3月3日 午後2時", "2027-03-03 14:00-15:00" },
	{ 9, 0, 0, 0, 0, "令和元年5月1日", "2019-05-01 -" },
	{ 10, 0, 0, 0, 0, "平成30年12月29日", "- -" },
	{ 11, 0, 0, 0, 0, "２０２７年１月５日　１４：００", "2027-01-05 14:00-15:00" },
	{ 12, 0, 0, 0, 0, "明日 10時", "2026-12-30 10:00-11:00" },
	{ 13, 0, 0, 0, 0, "明後日の午前9時半から11時まで", "2026-12-31 09:30-11:00" },
	{ 14, 0, 0, 0, 0, "今日 18時30分", "2026-12-29 18:30-19:30" },
	{ 15, 0, 0, 0, 0, "来週の月曜", "2027-01-04 -" },
	{ 16, 0, 0, 0, 0, "来週の日曜日", "2027-01-03 -" },
	{ 17, 0, 0, 0, 0, "今週の土曜日", "2027-01-02 -" },
	{ 18, 0, 0, 0, 0, "再来週の金曜日", "2027-01-15 -" },
	{ 19, 0, 0, 0, 0, "火曜日 13:00", "2026-12-29 13:00-14:00" },
	{ 20, 0, 0, 0, 0, "金曜の夜", "2027-01-01 -" },
	{ 21, 0, 0, 0, 0, "明日(12/31)の件", "2026-12-31 -" },
	{ 22, 0, 0, 0, 0, "Dec 29", "2026-12-29 -" },
	{ 23, 0, 0, 0, 0, "29 December", "2026-12-29 -" },
	{ 24, 0, 0, 0, 0, "January 5th, 2027 at 2pm", "2027-01-05 14:00-15:00" },
	{ 25, 0, 0, 0, 0, "5 Jan 2027, 2-3pm", "2027-01-05 14:00-15:00" },
	{ 26, 0, 0, 0, 0, "Tuesday, Jan 12, 9:30 AM - 11:00 AM", "2027-01-12 09:30-11:00" },
	{ 27, 0, 0, 0, 0, "tomorrow at noon", "2026-12-30 12:00-13:00" },
	{ 28, 0, 0, 0, 0, "the day after tomorrow, 11am to 1pm", "2026-12-31 11:00-13:00" },
	{ 29, 0, 0, 0, 0, "next Friday 5 p.m.", "2027-01-08 17:00-18:00" },
	{ 30, 0, 0, 0, 0, "Let's meet on Monday", "2027-01-04 -" },
	{ 31, 0, 0, 0, 0, "01/05/2027", "2027-01-05 -" },
	{ 32, 0, 0, 0, 1, "01/05/2027", "2027-05-01 -" },
	{ 33, 0, 0, 0, 0, "25/12/2027", "2027-12-25 -" },
	{ 34, 0, 0, 0, 1, "5/1 10:00", "2027-01-05 10:00-11:00" },
	{ 35, 0, 0, 0, 0, "29.12.2027", "2027-12-29 -" },
	{ 36, 0, 0, 0, 0, "2/29", "2028-02-29 -" },
	{ 37, 0, 0, 0, 0, "2026-02-30", "- -" },
	{ 38, 0, 0, 0, 0, "13/45 と 2/3", "2027-02-03 -" },
	{ 39, 0, 0, 0, 0, "2027-01-05T14:00:00", "2027-01-05 14:00-15:00" },
	{ 40, 0, 0, 0, 0, "2027-01-05T05:00:00Z", "2027-01-05 -" },
	{ 41, 0, 0, 0, 0, "日時：1/8 午後2時〜3時", "2027-01-08 14:00-15:00" },
	{ 42, 0, 0, 0, 0, "1/8\n場所: 本社\n時間: 14:00-15:30", "2027-01-08 14:00-15:30" },
	{ 43, 0, 0, 0, 0, "1/8 集合\n1/9 14:00 解散", "2027-01-08 -" },
	{ 44, 0, 0, 0, 0, "14:00 開始、1/8", "2027-01-08 14:00-15:00" },
	{ 45, 0, 0, 0, 0, "1/8 23:30", "2027-01-08 23:30-23:59" },
	{ 46, 0, 0, 0, 0, "1/8 10時〜2時", "2027-01-08 10:00-14:00" },
	{ 47, 0, 0, 0, 0, "1/8 25:00", "2027-01-08 -" },
	{ 48, 0, 0, 0, 0, "1/8 2時間の会議", "2027-01-08 -" },
	{ 49, 0, 0, 0, 0, "1/8-1/10 合宿", "2027-01-08 -" },
	{ 50, 0, 0, 0, 0, "15:00〜 説明会", "- 15:00-16:00" },
	{ 51, 0, 0, 0, 0, "電話 03-1234-5678", "- -" },
	{ 52, 0, 0, 0, 0, "090-2026-1229 まで", "- -" },
	{ 53, 0, 0, 0, 0, "¥1,229/12 と $12/29", "- -" },
	{ 54, 0, 0, 0, 0, "zedbsd 27.01 と v1.12.29、10.15.7、2026.1.2", "- -" },
	{ 55, 0, 0, 0, 0, "192.168.12.29", "- -" },
	{ 56, 0, 0, 0, 0, "https://example.com/2026/12/29/news", "- -" },
	{ 57, 0, 0, 0, 0, "24/7 サポート", "- -" },
	{ 58, 0, 0, 0, 0, "20261229", "- -" },
	{ 59, 0, 0, 0, 0, "may be late, 5 marbles, 12 decades", "- -" },
	{ 60, 0, 0, 0, 0, "買い物リスト", "- -" },
	{ 61, 2027, 1, 1, 0, "12/31 と 1/1", "2027-12-31 -" },
	{ 62, 2028, 2, 28, 0, "明後日", "2028-03-01 -" },
	{ 63, 0, 0, 0, 0, "今年12月30日", "- -" },
	{ 64, 0, 0, 0, 0, "Dec 30 14:00", "2026-12-30 14:00-15:00" },
	{ 65, 0, 0, 0, 0, "Dec 30 2026 14:00", "2026-12-30 14:00-15:00" },
	{ 66, 0, 0, 0, 0, "1/8 正午〜午後1時半", "2027-01-08 12:00-13:30" },
	{ 67, 0, 0, 0, 0, "1/8 11:00-1:00pm", "2027-01-08 11:00-13:00" },
	{ 68, 0, 0, 0, 0, "1/8 7:00-9:00pm", "2027-01-08 19:00-21:00" },
	{ 69, 0, 0, 0, 0, "10:00 まで。1/8 提出", "2027-01-08 10:00-11:00" },
	{ 70, 0, 0, 0, 0, "1月8日14時", "2027-01-08 14:00-15:00" },
	{ 71, 0, 0, 0, 0, "2027年1月8日14:00〜15:30", "2027-01-08 14:00-15:30" },
	{ 72, 0, 0, 0, 0, "1/8 14:00-24:00", "2027-01-08 14:00-23:59" },
	{ 73, 0, 0, 0, 0, "1/8 23:59", "2027-01-08 23:59-23:59" },
	{ 74, 0, 0, 0, 0, "明日香さんと1/8", "2027-01-08 -" },
	{ 75, 0, 0, 0, 0, "1/8 AM10:00", "2027-01-08 -" },
	{ 76, 0, 0, 0, 0, "2-3 Dec", "- -" },
	{ 77, 0, 0, 0, 0, "Jan 5-7, 2027", "- -" },
	{ 78, 0, 0, 0, 0, "1/8 10:00 amazing talk", "2027-01-08 10:00-11:00" },
	{ 79, 0, 0, 0, 0, "1/8 10:00 amount", "2027-01-08 10:00-11:00" },
	{ 80, 0, 0, 0, 0, "1/8 14:00-16:00 amazing", "2027-01-08 14:00-16:00" },
	{ 81, 0, 0, 0, 0, "1/8 14:00to15:00", "2027-01-08 -" }
};

/* The units repeated to make the longest texts. */
static const char *const test_units[] = {
	"1/", "1 ", "1/8 ", "12/29 ", "13/45 ", "明日", "1:"
};

/* How many checks failed. */
static int test_failures;

static void test_expect(const char *name, int holds);
static void test_reading(const struct test_row *row);
static void test_answer(char *answer, int error, const struct cal_text_when *when);
static void test_long_texts(void);
static void test_cleaning(void);
static void test_clean_case(const char *name, const char *text, size_t length, const char *wanted, int wanted_cut);
static void test_titles(void);
static void test_title_case(const char *name, const char *clean, size_t size, const char *wanted);
static void test_day_first(void);
static void test_order_case(const char *format, const char *locale, int wanted);
#ifdef TEST_ZED
static void test_no_memory(void);
#endif

#ifdef TEST_ZED
/* The collation lookups a bracket expression makes; no expression here uses them. */
int
__zed_collate_symbol(
	void *locale,
	const char *name,
	size_t length,
	uint32_t *sequence,
	size_t *count)
{
	(void)locale;
	(void)name;
	(void)length;
	(void)sequence;
	(void)count;
	return -1;
}

/* The equivalence classes, which no expression here uses either. */
int
__zed_collate_equiv(
	void *locale,
	uint32_t character,
	uint32_t *out,
	size_t capacity)
{
	(void)locale;
	(void)character;
	(void)out;
	(void)capacity;
	return -1;
}
#endif

#ifdef TEST_NO_ASAN
/* The shim asks AddressSanitizer a block's size; without it the answer is that of an unknown block. */
size_t
__sanitizer_get_allocated_size(
	const volatile void *memory)
{
	(void)memory;
	return 0U;
}
#endif

/*
 * Runs every part; the last line says PASS or FAIL.
 */
int
main(
	void)
{
	size_t i;
#ifdef TEST_ZED
	int selected;
#endif

#ifdef TEST_ZED
	/* Characters of several bytes, as on the target. */
	selected = test_use_utf8();
	if (!selected) {
		printf("FAIL: the host has no UTF-8 locale\n");
		return 1;
	}
#else
	setlocale(LC_ALL, "C.UTF-8");
#endif

	/* The table of readings. */
	for (i = 0U; i < sizeof(test_rows) / sizeof(test_rows[0]); i++)
		test_reading(&test_rows[i]);
	printf("rows %d\n", (int)(sizeof(test_rows) / sizeof(test_rows[0])));

	/* The other parts. */
	test_long_texts();
	test_cleaning();
	test_titles();
	test_day_first();
#ifdef TEST_ZED
	test_no_memory();
#endif

	/* The verdict. */
	if (test_failures != 0) {
		printf("FAIL (%d)\n", test_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
test_expect(
	const char *name,
	int holds)
{
	if (holds)
		return;
	printf("FAIL %s\n", name);
	test_failures++;
}

/* Reads one row and compares the answer with the wanted one. */
static void
test_reading(
	const struct test_row *row)
{
	struct cal_date today;
	struct cal_text_when when;
	char clean[512];
	char answer[64];
	int cut;
	int error;
	int differs;

	/* The day the row is read on. */
	today.year = 2026;
	today.month = 12;
	today.day = 29;
	if (row->year != 0) {
		today.year = row->year;
		today.month = row->month;
		today.day = row->day;
	}

	/* As the program reads it: the text kept first. */
	cal_text_clean(clean, sizeof(clean), row->text, strlen(row->text), &cut);
	error = cal_text_when(clean, &today, row->day_first, &when);
	test_answer(answer, error, &when);
	differs = strcmp(answer, row->wanted);
	if (differs) {
		printf("FAIL row %d: \"%s\": wanted \"%s\", got \"%s\"\n", row->number, row->text, row->wanted, answer);
		test_failures++;
	}
}

/* Writes a reading as "date time", "-" for what it has not. */
static void
test_answer(
	char *answer,
	int error,
	const struct cal_text_when *when)
{
	char date[32];
	char time[32];

	/* A reading that failed. */
	if (error != 0) {
		strcpy(answer, "error");
		return;
	}

	/* The day. */
	strcpy(date, "-");
	if (when->has_date)
		sprintf(date, "%04d-%02d-%02d", when->date.year, when->date.month, when->date.day);

	/* The times. */
	strcpy(time, "-");
	if (when->has_time)
		sprintf(time, "%02d:%02d-%02d:%02d", when->start / 60, when->start % 60, when->end / 60, when->end % 60);

	/* Both. */
	sprintf(answer, "%s %s", date, time);
}

/* Reads the longest texts of each repeated unit, and times each. */
static void
test_long_texts(
	void)
{
	static char text[CAL_TEXT_MAX];
	static char clean[CAL_TEXT_MAX];
	struct cal_date today;
	struct cal_text_when when;
	size_t length;
	size_t unit;
	size_t used;
	size_t i;
	long before;
	long took;
	long longest;
	int cut;
	int error;

	today.year = 2026;
	today.month = 12;
	today.day = 29;
	longest = 0L;
	for (i = 0U; i < sizeof(test_units) / sizeof(test_units[0]); i++) {
		/* 8,191 bytes of the unit: whole units, then as much of one as fits (never part of a character). */
		unit = strlen(test_units[i]);
		for (used = 0U; used + unit <= CAL_TEXT_MAX - 1U; used += unit)
			memcpy(text + used, test_units[i], unit);
		if ((unsigned char)test_units[i][0] < 0x80U) {
			memcpy(text + used, test_units[i], CAL_TEXT_MAX - 1U - used);
			used = CAL_TEXT_MAX - 1U;
		}

		/* The reading, timed. */
		length = cal_text_clean(clean, sizeof(clean), text, used, &cut);
		test_expect("long text length", length == used);
		before = test_now_ms();
		error = cal_text_when(clean, &today, 0, &when);
		took = test_now_ms() - before;
		test_expect("long text read", error == 0);
		if (took > longest)
			longest = took;
		printf("long \"%s\" x %lu bytes: %ld ms\n", test_units[i], (unsigned long)used, took);
		test_expect("long text in time", took <= TEST_LIMIT_MS);
	}
	printf("longest %ld ms (limit %ld ms)\n", longest, (long)TEST_LIMIT_MS);
}

/* Checks the text kept. */
static void
test_cleaning(
	void)
{
	static char text[CAL_TEXT_MAX + 8U];
	static char clean[CAL_TEXT_MAX];
	size_t length;
	int cut;

	/* Ends of lines, controls and bytes that are not UTF-8. */
	test_clean_case("clean CR LF and CR", "a\r\nb\rc\nd", 8U, "a\nb\nc\nd", 0);
	test_clean_case("clean controls", "a\000b\001c\177d\te", 9U, "a b c d\te", 0);
	test_clean_case("clean bad bytes", "a\377b\303(c\343\201", 8U, "a?b?(c??", 0);
	test_clean_case("clean overlong and surrogate", "\300\257\355\240\200", 5U, "?????", 0);
	test_clean_case("clean Japanese", "予定\n", 7U, "予定\n", 0);
	test_clean_case("clean empty", "", 0U, "", 0);

	/* A three-byte character that does not fit whole is left out whole. */
	memset(text, 'a', sizeof(text));
	memcpy(text + 8190, "\343\201\202", 3U);
	length = cal_text_clean(clean, sizeof(clean), text, 8193U, &cut);
	test_expect("clean cut at a character", length == 8190U && cut == 1 && clean[8190] == '\0');

	/* One that just fits stays. */
	memset(text, 'a', sizeof(text));
	memcpy(text + 8188, "\343\201\202", 3U);
	length = cal_text_clean(clean, sizeof(clean), text, 8191U, &cut);
	test_expect("clean just fits", length == 8191U && cut == 0 && memcmp(clean + 8188, "\343\201\202", 3U) == 0);
}

/* Checks one text kept. */
static void
test_clean_case(
	const char *name,
	const char *text,
	size_t length,
	const char *wanted,
	int wanted_cut)
{
	char clean[64];
	size_t kept;
	int cut;

	kept = cal_text_clean(clean, sizeof(clean), text, length, &cut);
	test_expect(name, kept == strlen(wanted) && strcmp(clean, wanted) == 0 && cut == wanted_cut);
}

/* Checks the titles. */
static void
test_titles(
	void)
{
	char clean[256];
	char wanted[256];

	test_title_case("title of nothing", "", 128U, "");
	test_title_case("title of blanks", "  \t\343\200\200\n \n", 128U, "");
	test_title_case("title after empty lines", "\n\343\200\200\n \343\200\200Lunch\tmeeting\343\200\200 \nmore", 128U, "Lunch meeting");
	test_title_case("title of Japanese", "打ち合わせ\n場所", 128U, "打ち合わせ");

	/* 127 bytes of room: a three-byte character at 126 does not fit. */
	memset(clean, 'a', 126U);
	strcpy(clean + 126, "\343\201\202");
	memset(wanted, 'a', 126U);
	wanted[126] = '\0';
	test_title_case("title cut at a character", clean, 128U, wanted);

	/* One that ends at 127 bytes fits, and what follows does not. */
	memset(clean, 'a', 124U);
	strcpy(clean + 124, "\343\201\202b");
	memset(wanted, 'a', 124U);
	strcpy(wanted + 124, "\343\201\202");
	test_title_case("title of 127 bytes", clean, 128U, wanted);
}

/* Checks one title. */
static void
test_title_case(
	const char *name,
	const char *clean,
	size_t size,
	const char *wanted)
{
	char title[256];

	cal_text_title(title, size, clean);
	test_expect(name, strcmp(title, wanted) == 0);
}

/* Checks the order of the day and the month. */
static void
test_day_first(
	void)
{
	test_order_case("%m/%d/%y", "de_DE.UTF-8", 0);
	test_order_case("%d.%m.%Y", "en_US.UTF-8", 1);
	test_order_case("%Y年%m月%d日", "ja_JP.UTF-8", 0);
	test_order_case("%D", "de_DE.UTF-8", 0);
	test_order_case("%F", "de_DE.UTF-8", 0);
	test_order_case("%e-%m-%Y", "C", 1);
	test_order_case("%d %b %Y", "C", 1);
	test_order_case("%b %d %Y", "C", 0);
	test_order_case("", "ja_JP.UTF-8", 0);
	test_order_case("", "de_DE.UTF-8", 1);
	test_order_case("", "en_GB.UTF-8", 1);
	test_order_case("", "en_US.UTF-8", 0);
	test_order_case("", "C", 0);
	test_order_case(NULL, "fr_FR", 1);
	test_order_case(NULL, "en_IN.UTF-8", 1);
	test_order_case(NULL, "en", 0);
	test_order_case(NULL, "POSIX", 0);
	test_order_case(NULL, NULL, 0);
}

/* Checks one order. */
static void
test_order_case(
	const char *format,
	const char *locale,
	int wanted)
{
	int first;

	first = cal_text_day_first(format, locale);
	if (first != wanted) {
		printf("FAIL day first: format \"%s\" locale \"%s\": wanted %d, got %d\n", format == NULL ? "(none)" : format, locale == NULL ? "(none)" : locale, wanted, first);
		test_failures++;
	}
}

#ifdef TEST_ZED
/* Makes each allocation of one reading fail in turn: it reports ENOMEM, or the right answer still. */
static void
test_no_memory(
	void)
{
	struct cal_date today;
	struct cal_text_when when;
	char answer[64];
	long nth;
	long left;
	long reported;
	int error;
	int differs;

	today.year = 2026;
	today.month = 12;
	today.day = 29;
	reported = 0L;
	for (nth = 0L; nth < 100000L; nth++) {
		/* The allocation after nth more fails. */
		test_fail_after(nth);
		error = cal_text_when("1/8 14:00-15:30", &today, 0, &when);
		left = test_fail_after(-1L);
		test_answer(answer, error, &when);

		/* ENOMEM with nothing read, or all of it. */
		if (error == ENOMEM) {
			reported++;
			test_expect("no memory reads nothing", when.has_date == 0 && when.has_time == 0);
		} else {
			differs = strcmp(answer, "2027-01-08 14:00-15:30");
			test_expect("no memory answer", differs == 0);
		}

		/* The reading made fewer allocations than that: all were tried. */
		if (left >= 0L)
			break;
	}
	printf("no memory: %ld allocations tried, %ld reported ENOMEM\n", nth, reported);
	test_expect("no memory reported", reported > 0L);
}
#endif

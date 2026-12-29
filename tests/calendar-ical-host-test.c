/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's byte-preserving iCalendar reader, writer, tree
 * editor and text helpers (userland/desktop/calendar/core/ical.[ch]).
 *
 * Covers:
 *   1. Byte-identical round-trips of 25 hand-crafted inputs, all calendar-store
 *      test inputs, and 6 malformed nesting cases.
 *   2. Single-line edits, ce_part_set deduplication, ce_part_add placement,
 *      ce_line_replace parameter handling, ce_part_new/copy/remove,
 *      ce_text_read/write escapes & UTF-8 sanitization, and ce_list_next.
 *   3. 5,000 randomized edit sequences checking write-read-write stability and
 *      untouched line order preservation.
 *   4. 20,000 1-byte mutations and truncations of valid documents.
 *   5. Boundary checks at max-1, max and max+1 for all four limits, plus
 *      n-th allocation failure injection preserving the original tree.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef TEST_OOM_MODE

/* Allocation failure injector active only in the OOM test build. */
static size_t oom_count;
static size_t oom_fail_at;

static void *
test_oom_malloc(
	size_t size)
{
	if (oom_fail_at > 0U) {
		oom_count++;
		if (oom_count == oom_fail_at)
			return NULL;
	}
	return malloc(size);
}

static void *
test_oom_calloc(
	size_t nmemb,
	size_t size)
{
	if (oom_fail_at > 0U) {
		oom_count++;
		if (oom_count == oom_fail_at)
			return NULL;
	}
	return calloc(nmemb, size);
}

#define malloc test_oom_malloc
#define calloc test_oom_calloc
#include "userland/desktop/calendar/core/ical.c"
#undef malloc
#undef calloc

#else

#include "userland/desktop/calendar/core/ical.h"

#endif

/* Count of failed assertions across all tests. */
static unsigned test_failures;

static void test_check(int held, const char *what, int line);

#ifdef TEST_OOM_MODE
static void test_oom_verify_intact(const struct ce_ics *ics, const char *expected, size_t expected_len);
static void test_5_oom(void);
#else
/* Deterministic PRNG state for randomized edit and fuzz tests. */
static uint32_t test_rng_state;

static uint32_t test_rng_next(void);
static void test_roundtrip_one(const char *label, const void *bytes, size_t length, int expect_whole);
static void test_1_roundtrips_and_broken(void);
static void test_2_edits_text_and_lists(void);
static void test_3_random_mutations(void);
static void test_fuzz_walk(struct ce_part *part);
static void test_fuzz_one(const char *buf, size_t len);
static void test_4_fuzz_mutations(void);
static void test_5_limits(void);
static void test_benchmark_4mib_100k(void);
#endif

/* Records one failed assertion with its source line. */
static void
test_check(
	int held,
	const char *what,
	int line)
{
	if (held != 0)
		return;

	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(held)	test_check((held) != 0, #held, __LINE__)

#ifndef TEST_OOM_MODE

/* Advances the deterministic xorshift32 PRNG. */
static uint32_t
test_rng_next(void)
{
	uint32_t x;

	x = test_rng_state;
	x ^= x << 13U;
	x ^= x >> 17U;
	x ^= x << 5U;
	test_rng_state = x;
	return x;
}

/* Verifies byte-identical read-write round-trip and expected wholeness. */
static void
test_roundtrip_one(
	const char *label,
	const void *bytes,
	size_t length,
	int expect_whole)
{
	struct ce_ics *ics;
	char *written;
	size_t written_len;
	int error;
	int whole;

	ics = NULL;
	error = ce_ics_read(bytes, length, &ics);
	if (error != 0) {
		printf("FAIL roundtrip read (%s): err=%d\n", label, error);
		test_failures++;
		return;
	}
	whole = ce_ics_whole(ics);
	if (whole != expect_whole) {
		printf("FAIL roundtrip whole (%s): got=%d want=%d\n", label, whole, expect_whole);
		test_failures++;
	}
	written = NULL;
	written_len = 0U;
	error = ce_ics_write(ics, &written, &written_len);
	if (error != 0) {
		printf("FAIL roundtrip write (%s): err=%d\n", label, error);
		test_failures++;
		ce_ics_free(ics);
		return;
	}
	if (written_len != length || memcmp(written, bytes, length) != 0) {
		printf("FAIL roundtrip bytes (%s): len %zu vs %zu\n", label, written_len, length);
		test_failures++;
	}
	free(written);
	ce_ics_free(ics);
}

/* Test 1: 25 hand-crafted inputs, all calendar-store texts, and 6 broken forms. */
static void
test_1_roundtrips_and_broken(void)
{
	static const char *const hand_cases[25] = {
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:1\r\nSUMMARY:Basic\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nSUMMARY:Folded\r\n  with space\r\n\tand tab\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VEVENT\nUID:lf\nSUMMARY:Bare LF\nLOCATION:a\n b\nEND:VEVENT\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\nBEGIN:VEVENT\r\nUID:mix\nSUMMARY:Mixed\r\nEND:VEVENT\nEND:VCALENDAR\r\n",
		"\r\nBEGIN:VCALENDAR\r\n\r\nBEGIN:VEVENT\r\n\r\nUID:blank\r\n\r\nEND:VEVENT\r\n\r\nEND:VCALENDAR\r\n\r\n",
		"BEGIN:VEVENT\r\nUID:noeol\r\nSUMMARY:No final newline\r\nEND:VEVENT",
		"\xef\xbb\xbf" "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:bom\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nA.SUMMARY;LANGUAGE=ja:Grouped\r\nitem1.X-ABLabel:Home\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:al\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nTRIGGER:-PT10M\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VTIMEZONE\r\nTZID:Asia/Tokyo\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:+0900\r\nTZOFFSETTO:+0900\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:X-CUSTOM\r\nX-PROP:val\r\nEND:X-CUSTOM\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:c1\r\nEND:VEVENT\r\nEND:VCALENDAR\r\nBEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:c2\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VEVENT\r\nUID:ja\r\nSUMMARY:\xe4\xbc\x9a\xe8\xad\xb0\xe3\x81\xae\xe4\xba\x88\xe5\xae\x9a\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:badutf8\r\nSUMMARY:\xff\xfe\x80\xc0\xaf\xed\xa0\x80\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:midutf8\r\nSUMMARY:\xe3\x81\r\n \x82\xe3\x81\x84\r\nEND:VEVENT\r\n",
		"leading garbage without colon\r\nBEGIN:VEVENT\r\nNOCOLON\r\nUID:g\r\nEND:VEVENT\r\ntrailing garbage",
		"begin:vcalendar\r\nbegin:vevent\r\nuid:lower\r\nsummary:Low\r\nend:vevent\r\nend:vcalendar\r\n",
		"BEG\r\n IN:VEVENT\r\nUID:folded-begin\r\nE\r\n ND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:empty-val\r\nSUMMARY:\r\nDESCRIPTION:\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:empty-cont\r\nSUMMARY:a\r\n \r\n\tb\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nATTENDEE;CN=\"A: B; C, D\";X-Q=^'hi^':mailto:a@b\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nDTSTART;TZID=Asia/\r\n Tokyo:20270108T140000\r\nEND:VEVENT\r\n",
		"BEGIN:VCALENDAR\r\nBEGIN:VJOURNAL\r\nUID:j\r\nSUMMARY:Note\r\nEND:VJOURNAL\r\nEND:VCALENDAR\r\n",
		"BEGIN:VEVENT\r\nUID:bare\r\nDTSTART:20270108\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:rfc6868\r\nATTENDEE;CN=George ^'Babe^' Ruth^nLine2^^End:mailto:babe@example.com\r\nEND:VEVENT\r\n"
	};
	static const char *const store_cases[] = {
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:real-uid\r\nDTSTART:20270108T140000\r\nSUMMARY:Lunch\r\n"
		"DESCRIPTION:real details\r\nBEGIN:VALARM\r\nUID:alarm-uid\r\nDESCRIPTION:Reminder\r\nSUMMARY:Alarm title\r\n"
		"DTSTART:19990101T000000\r\nBEGIN:X-INNER\r\nSUMMARY:Inner\r\nEND:X-INNER\r\nUID:alarm-uid-2\r\nEND:VALARM\r\n"
		"DTEND:20270108T153000\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:abc@example\r\nDTSTART:20270108T140000\r\n"
		"DTEND:20270108T150000\r\nSUMMARY:Invite\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VEVENT\r\nDTSTART:20270108\r\nSUMMARY:First\r\nEND:VEVENT\r\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Asia/Tokyo\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\n"
		"TZOFFSETFROM:+0900\r\nTZOFFSETTO:+0900\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:kept\r\nDTSTAMP:20000101T000000Z\r\nDTSTART;TZID=Asia/Tokyo:20270108T140000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270108T150000\r\nSUMMARY;LANGUAGE=ja:Old\r\nCATEGORIES:Work,Project\r\n"
		"DESCRIPTION:A long line that another program folded in two so that it\r\n  stays short\r\n"
		"LOCATION:Room 1\r\nATTENDEE;CN=\"A: B\":mailto:a@example.org\r\nX-EXTRA:1\r\nSEQUENCE:3\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:Reminder\r\nSUMMARY:Alarm\r\nTRIGGER:-PT10M\r\nEND:VALARM\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n",
		"BEGIN:VEVENT\r\nUID:utc\r\nDTSTART:20270108T050000Z\r\nDTEND:20270108T060000Z\r\nSUMMARY:U\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRRULE:FREQ=WEEKLY\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRDATE:20270120T140000\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nEXDATE:20270115T140000\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDTEND:20270108T150000\r\nRECURRENCE-ID:20270108T100000\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDURATION:PT2H\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:r\r\nDTSTART:20270108T140000\r\nDTEND:20270110T100000\r\nSUMMARY:R\r\nEND:VEVENT\r\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Asia/Tokyo\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\n"
		"TZOFFSETFROM:+0900\r\nTZOFFSETTO:+0900\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:series\r\nDTSTART:20270108T100000\r\nRRULE:FREQ=WEEKLY\r\nSUMMARY:Weekly\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:apart\r\nDTSTART:20270120\r\nSUMMARY:Apart\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:series\r\nRECURRENCE-ID:20270115T100000\r\nDTSTART:20270115T110000\r\nSUMMARY:Later\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n",
		"BEGIN:VEVENT\nUID:lf\nDTSTART:20270108T140000\nDTEND:20270108T150000\nSUMMARY:L\nLOCATION:a\n b\nEND:VEVENT\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n"
		"BEGIN:VTODO\r\nUID:todo\r\nSUMMARY:Buy\r\nEND:VTODO\r\n"
		"BEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:two\r\nDTSTART:20270109\r\nSUMMARY:Two\r\nX-B:2\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n",
		"BEGIN:VJOURNAL\r\nUID:m\r\nDTSTART;VALUE=DATE:20270108\r\nSUMMARY:M\r\nDESCRIPTION:Words\r\nCATEGORIES:x\r\nEND:VJOURNAL\r\n",
		"BEGIN:VEVENT\r\nUID:leapsec\r\nDTSTART:20270108T050060Z\r\nSUMMARY:LeapSec\r\nEND:VEVENT\r\n",
		"BEGIN:VEVENT\r\nUID:year1\r\nDTSTART:00010101\r\nSUMMARY:Year1\r\nEND:VEVENT\r\n",
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n"
		"BEGIN:VEVENT\r\nUID:good\r\nDTSTART:20270108T140000\r\nSUMMARY:Good\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:bad1\r\nDTSTART:1-1-1\r\nSUMMARY:Bad1\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:bad2\r\nDTSTART:20261301\r\nSUMMARY:Bad2\r\nEND:VEVENT\r\n"
		"END:VCALENDAR\r\n"
	};
	static const char open_alarm[] =
		"BEGIN:VEVENT\r\nUID:broken\r\nDTSTART:20270108\r\n"
		"BEGIN:VALARM\r\nSUMMARY:Hidden\r\nEND:VEVENT\r\n";
	static const char open_later[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Other//EN\r\n"
		"BEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:two\r\nEND:VCALENDAR\r\n";
	static const char cut_calendar[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:one\r\nDTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n";
	static const char wrong_end[] =
		"BEGIN:VEVENT\r\nUID:wrong\r\nEND:VTODO\r\nSUMMARY:Kept\r\nEND:VEVENT\r\n";
	static const char mismatch_end[] =
		"BEGIN:VEVENT\r\nUID:mismatch\r\nEND:VTODO\r\n";
	static const char extra_end[] =
		"BEGIN:VEVENT\r\nUID:extra\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char cut_begin[] =
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:first\r\nEND:VEVENT\r\nBEGIN:VEV";
	struct {
		const char *label;
		const char *text;
		const char *expected_uid;
		int in_vcal;
	} broken_cases[7];
	char *big;
	char label[32];
	struct ce_ics *ics;
	struct ce_part *parent;
	struct ce_part *ev;
	struct ce_part *alarm;
	struct ce_line *line;
	const char *val;
	size_t at;
	size_t i;
	int error;

	/* Checks all 25 hand-crafted valid round-trips. */
	for (i = 0U; i < 25U; i++) {
		(void)snprintf(label, sizeof(label), "hand-%zu", i);
		test_roundtrip_one(label, hand_cases[i], strlen(hand_cases[i]), 1);
	}

	/* Checks all calendar-store host test texts. */
	for (i = 0U; i < sizeof(store_cases) / sizeof(store_cases[0]); i++) {
		(void)snprintf(label, sizeof(label), "store-%zu", i);
		test_roundtrip_one(label, store_cases[i], strlen(store_cases[i]), 1);
	}

	/* Checks the 70 KB long file and 65 KB short-eof file from calendar-store. */
	big = malloc(80000U);
	CHECK(big != NULL);
	if (big != NULL) {
		at = (size_t)snprintf(big, 80000U, "BEGIN:VEVENT\r\nUID:long\r\nDTSTART:20270108\r\nSUMMARY:Long\r\n");
		while (at < 70000U)
			at += (size_t)snprintf(big + at, 80000U - at, "ATTACH:0123456789012345678901234567890123456789\r\n");
		at += (size_t)snprintf(big + at, 80000U - at, "END:VEVENT\r\n");
		test_roundtrip_one("store-long", big, at, 1);

		at = (size_t)snprintf(big, 80000U, "BEGIN:VEVENT\r\nUID:short\r\nSUMMARY:S\r\nX-P:");
		while (at + 17U < 65535U) {
			big[at] = 'a';
			at++;
		}
		at += (size_t)snprintf(big + at, 80000U - at, "\r\nDTSTART:1-1-1");
		test_roundtrip_one("store-short-eof", big, at, 0);
		free(big);
	}

	/* Checks all 6 broken forms: readable first VEVENT UID, whole == 0, ENOTSUP, byte-exact write. */
	broken_cases[0].label = "open-alarm";
	broken_cases[0].text = open_alarm;
	broken_cases[0].expected_uid = "broken";
	broken_cases[0].in_vcal = 0;
	broken_cases[1].label = "open-later";
	broken_cases[1].text = open_later;
	broken_cases[1].expected_uid = "one";
	broken_cases[1].in_vcal = 1;
	broken_cases[2].label = "cut-calendar";
	broken_cases[2].text = cut_calendar;
	broken_cases[2].expected_uid = "one";
	broken_cases[2].in_vcal = 1;
	broken_cases[3].label = "wrong-end";
	broken_cases[3].text = wrong_end;
	broken_cases[3].expected_uid = "wrong";
	broken_cases[3].in_vcal = 0;
	broken_cases[4].label = "extra-end";
	broken_cases[4].text = extra_end;
	broken_cases[4].expected_uid = "extra";
	broken_cases[4].in_vcal = 0;
	broken_cases[5].label = "cut-begin";
	broken_cases[5].text = cut_begin;
	broken_cases[5].expected_uid = "first";
	broken_cases[5].in_vcal = 1;
	broken_cases[6].label = "mismatch-end";
	broken_cases[6].text = mismatch_end;
	broken_cases[6].expected_uid = "mismatch";
	broken_cases[6].in_vcal = 0;

	for (i = 0U; i < 7U; i++) {
		test_roundtrip_one(broken_cases[i].label,
				   broken_cases[i].text,
				   strlen(broken_cases[i].text),
				   0);
		error = ce_ics_read(broken_cases[i].text, strlen(broken_cases[i].text), &ics);
		CHECK(error == 0);
		if (error != 0)
			continue;
		CHECK(ce_ics_whole(ics) == 0);
		parent = ce_ics_root(ics);
		if (broken_cases[i].in_vcal != 0)
			parent = ce_part_next(parent, "VCALENDAR", NULL);
		ev = ce_part_next(parent, "VEVENT", NULL);
		CHECK(ev != NULL);
		line = ce_line_next(ev, "UID", NULL);
		CHECK(line != NULL);
		val = ce_line_value(line);
		CHECK(val != NULL && strcmp(val, broken_cases[i].expected_uid) == 0);
		CHECK(ce_part_set(ev, "SUMMARY", NULL, "Denied") == ENOTSUP);
		CHECK(ce_part_add(ev, "SUMMARY", NULL, "Denied", NULL) == ENOTSUP);
		CHECK(ce_line_replace(line, NULL, "Denied") == ENOTSUP);
		CHECK(ce_part_new(ev, "VALARM", NULL, NULL) == ENOTSUP);
		CHECK(ce_part_copy(ce_ics_root(ics), ev, NULL) == ENOTSUP);
		ce_line_remove(line);
		ce_part_remove(ev);
		if (i == 0U) {
			CHECK(ce_line_next(ev, "SUMMARY", NULL) == NULL);
			alarm = ce_part_next(ev, "VALARM", NULL);
			CHECK(alarm != NULL);
			line = ce_line_next(alarm, "SUMMARY", NULL);
			CHECK(line != NULL && strcmp(ce_line_value(line), "Hidden") == 0);
		}
		if (i == 3U) {
			line = ce_line_next(ev, "SUMMARY", NULL);
			CHECK(line != NULL && strcmp(ce_line_value(line), "Kept") == 0);
		}
		ce_ics_free(ics);
	}

	/* Checks EINVAL for empty input, embedded NUL, BOM-only, and files with no BEGIN. */
	CHECK(ce_ics_read(NULL, 1U, &ics) == EINVAL);
	CHECK(ce_ics_read("", 0U, &ics) == EINVAL);
	CHECK(ce_ics_read("BEGIN:VEVENT\0END:VEVENT", 23U, &ics) == EINVAL);
	CHECK(ce_ics_read("\xef\xbb\xbf", 3U, &ics) == EINVAL);
	CHECK(ce_ics_read("SUMMARY:OnlyLine\r\n", 18U, &ics) == EINVAL);
}

/* Test 2: Single-line edits, dedup, folding, cross-file copy, text escapes and lists. */
static void
test_2_edits_text_and_lists(void)
{
	static const char orig[] =
		"\xef\xbb\xbf"
		"BEGIN:VCALENDAR\r\n"
		"VERSION:2.0\r\n"
		"BEGIN:VEVENT\r\n"
		"UID:e1\r\n"
		"A.summary;LANGUAGE=ja:First\r\n"
		"DESCRIPTION:Folded\r\n  untouched\r\n"
		"SUMMARY:Second\r\n"
		"SUMMARY:Third\r\n"
		"DTSTART;TZID=\"Asia/\r\n Tokyo\":20270108T140000\r\n"
		"ATTENDEE;CN=\"George ^'Babe^' Ruth^nLine2^^End^X^\";ROLE=REQ-PARTICIPANT:mailto:a@b\r\n"
		"BEGIN:VALARM\r\n"
		"ACTION:DISPLAY\r\n"
		"END:VALARM\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char expected_after_set[] =
		"\xef\xbb\xbf"
		"BEGIN:VCALENDAR\r\n"
		"VERSION:2.0\r\n"
		"BEGIN:VEVENT\r\n"
		"UID:e1\r\n"
		"SUMMARY:Changed\r\n"
		"DESCRIPTION:Folded\r\n  untouched\r\n"
		"DTSTART;TZID=\"Asia/\r\n Tokyo\":20270108T140000\r\n"
		"ATTENDEE;CN=\"George ^'Babe^' Ruth^nLine2^^End^X^\";ROLE=REQ-PARTICIPANT:mailto:a@b\r\n"
		"BEGIN:VALARM\r\n"
		"ACTION:DISPLAY\r\n"
		"END:VALARM\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const char lf_doc[] =
		"BEGIN:VCALENDAR\nBEGIN:VEVENT\nUID:lf1\nEND:VEVENT\nEND:VCALENDAR\n";
	struct ce_ics *ics;
	struct ce_ics *src;
	struct ce_ics *re;
	struct ce_part *vcal;
	struct ce_part *ev;
	struct ce_part *alarm;
	struct ce_part *added_part;
	struct ce_part *copied;
	struct ce_line *line;
	char *written;
	char *text;
	char *escaped;
	const char *item;
	const char *p;
	char pbuf[128];
	char jp[128];
	size_t written_len;
	size_t item_len;
	size_t at;
	size_t count;
	size_t i;
	size_t phys_len;
	unsigned char b0;
	int error;

	/* Verifies ce_part_set collapses 3 SUMMARY lines into 1 in place while preserving all other bytes. */
	error = ce_ics_read(orig, sizeof(orig) - 1U, &ics);
	CHECK(error == 0);
	vcal = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
	ev = ce_part_next(vcal, "VEVENT", NULL);
	line = ce_line_next(ev, "ATTENDEE", NULL);
	CHECK(line != NULL);
	CHECK(ce_line_parameter(line, "cn", pbuf, sizeof(pbuf)) == 0);
	CHECK(strcmp(pbuf, "George \"Babe\" Ruth\nLine2^End^X^") == 0);
	CHECK(ce_line_parameter(line, "cn", pbuf, 10U) == EMSGSIZE);
	CHECK(ce_line_parameter(line, "missing", pbuf, sizeof(pbuf)) == ENOENT);
	CHECK(ce_part_set(ev, "SUMMARY", NULL, "Changed") == 0);
	CHECK(ce_ics_write(ics, &written, &written_len) == 0);
	CHECK(written_len == sizeof(expected_after_set) - 1U);
	CHECK(memcmp(written, expected_after_set, written_len) == 0);
	free(written);

	/* Verifies ce_line_replace preserves folded parameters when parameters == NULL. */
	line = ce_line_next(ev, "DTSTART", NULL);
	CHECK(line != NULL);
	CHECK(ce_line_replace(line, NULL, "20270108T160000") == 0);
	CHECK(strcmp(ce_line_value(line), "20270108T160000") == 0);
	CHECK(ce_line_parameter(line, "TZID", pbuf, sizeof(pbuf)) == 0);
	CHECK(strcmp(pbuf, "Asia/Tokyo") == 0);
	CHECK(ce_line_replace(line, "", "20270108T170000") == 0);
	CHECK(ce_line_parameter(line, "TZID", pbuf, sizeof(pbuf)) == ENOENT);

	/* Verifies ce_part_add placement before child part and after same-named lines. */
	CHECK(ce_part_add(ev, "EXDATE", ";VALUE=DATE", "20270115", NULL) == 0);
	CHECK(ce_part_add(ev, "EXDATE", ";VALUE=DATE", "20270122", NULL) == 0);
	CHECK(ce_ics_write(ics, &written, &written_len) == 0);
	CHECK(strstr(written,
		     "EXDATE;VALUE=DATE:20270115\r\n"
		     "EXDATE;VALUE=DATE:20270122\r\n"
		     "BEGIN:VALARM\r\n") != NULL);
	free(written);

	/* Verifies ce_part_new before child and ce_part_copy across files. */
	alarm = ce_part_next(ev, "VALARM", NULL);
	CHECK(ce_part_new(ev, "X-BEFORE", alarm, &added_part) == 0);
	CHECK(ce_part_add(added_part, "X-K", NULL, "V", NULL) == 0);
	CHECK(ce_ics_read(lf_doc, sizeof(lf_doc) - 1U, &src) == 0);
	CHECK(ce_part_copy(vcal, ce_part_next(ce_part_next(ce_ics_root(src), "VCALENDAR", NULL), "VEVENT", NULL), &copied) == 0);
	ce_ics_free(src);
	CHECK(ce_ics_write(ics, &written, &written_len) == 0);
	CHECK(strstr(written, "BEGIN:VEVENT\nUID:lf1\nEND:VEVENT\n") != NULL);
	free(written);
	ce_part_remove(copied);
	ce_part_remove(added_part);
	ce_ics_free(ics);

	/* Verifies LF inheritance and 75-byte UTF-8-safe folding (3-byte and 4-byte). */
	for (i = 0U; i < 28U; i++) {
		jp[i * 3U + 0U] = (char)0xe3;
		jp[i * 3U + 1U] = (char)0x81;
		jp[i * 3U + 2U] = (char)0x82;
	}
	jp[84] = (char)0xf0;
	jp[85] = (char)0x9f;
	jp[86] = (char)0x93;
	jp[87] = (char)0x85;
	jp[88] = '\0';
	CHECK(ce_ics_read(lf_doc, sizeof(lf_doc) - 1U, &ics) == 0);
	ev = ce_part_next(ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL), "VEVENT", NULL);
	CHECK(ce_part_set(ev, "SUMMARY", NULL, jp) == 0);
	CHECK(ce_ics_write(ics, &written, &written_len) == 0);
	CHECK(memchr(written, '\r', written_len) == NULL);
	p = written;
	while (*p != '\0') {
		phys_len = strcspn(p, "\n");
		CHECK(phys_len <= 75U);
		for (i = 0U; i < phys_len; ) {
			b0 = (unsigned char)p[i];
			if (b0 < 0x80U) {
				i += 1U;
			} else if (b0 == 0xe3U) {
				CHECK(i + 2U < phys_len);
				i += 3U;
			} else {
				CHECK(b0 == 0xf0U && i + 3U < phys_len);
				i += 4U;
			}
		}
		p += phys_len;
		if (*p == '\n')
			p++;
	}
	CHECK(ce_ics_read(written, written_len, &re) == 0);
	ev = ce_part_next(ce_part_next(ce_ics_root(re), "VCALENDAR", NULL), "VEVENT", NULL);
	CHECK(strcmp(ce_line_value(ce_line_next(ev, "SUMMARY", NULL)), jp) == 0);
	ce_ics_free(re);
	free(written);
	ce_ics_free(ics);

	/* Verifies ce_text_read and ce_text_write escapes and UTF-8 sanitization. */
	CHECK(ce_text_read("a\\,b\\;c\\\\d\\ne\\Nf\\xg\\", &text) == 0);
	CHECK(strcmp(text, "a,b;c\\d\ne\nf\\xg\\") == 0);
	free(text);

	CHECK(ce_text_write("a,b;c\\d\r\ne\nf:g\rh", &escaped) == 0);
	CHECK(strcmp(escaped, "a\\,b\\;c\\\\d\\ne\\nf:gh") == 0);
	CHECK(ce_text_read(escaped, &text) == 0);
	CHECK(strcmp(text, "a,b;c\\d\ne\nf:gh") == 0);
	free(escaped);
	free(text);

	/* Verifies ill-formed UTF-8 sequences become U+FFFD while valid UTF-8 stays intact. */
	CHECK(ce_text_read("\xe3\x81\x82\xff\xc0\xaf\xed\xa0\x80\xf4\x90\x80\x80\xe3\x81""A", &text) == 0);
	CHECK(strcmp(text,
		     "\xe3\x81\x82"
		     "\xef\xbf\xbd"
		     "\xef\xbf\xbd\xef\xbf\xbd"
		     "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd"
		     "\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd"
		     "\xef\xbf\xbd""A") == 0);
	free(text);
	CHECK(ce_text_read(NULL, &text) == EINVAL);
	CHECK(ce_text_write(NULL, &escaped) == EINVAL);

	/* Verifies ce_list_next across empty, single, multi, trailing, quoted and unclosed cases. */
	at = ce_list_next("", 0U, ',', &item, &item_len);
	CHECK(at == 0U && item == NULL && item_len == 0U);

	at = 0U;
	count = 0U;
	while ((at = ce_list_next("a,\"b,c\",,d,", at, ',', &item, &item_len)) != 0U) {
		if (count == 0U)
			CHECK(item_len == 1U && memcmp(item, "a", 1U) == 0);
		else if (count == 1U)
			CHECK(item_len == 5U && memcmp(item, "\"b,c\"", 5U) == 0);
		else if (count == 2U)
			CHECK(item_len == 0U);
		else if (count == 3U)
			CHECK(item_len == 1U && memcmp(item, "d", 1U) == 0);
		else if (count == 4U)
			CHECK(item_len == 0U);
		count++;
	}
	CHECK(count == 5U && item == NULL && item_len == 0U);

	at = 0U;
	count = 0U;
	while ((at = ce_list_next("FREQ=WEEKLY;BYDAY=MO,TU;X=\"a;b", at, ';', &item, &item_len)) != 0U)
		count++;
	CHECK(count == 3U && item == NULL);
}

/* Test 3: 5,000 randomized mutations verifying write-read-write and untouched order. */
static void
test_3_random_mutations(void)
{
	static const char *const bases[4] = {
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:r1\r\n"
		"X-KEEP-0:alpha\r\n  folded\r\n"
		"SUMMARY:Init\r\n"
		"X-KEEP-1:beta\r\n"
		"DTSTART;TZID=Asia/Tokyo:20270108T140000\r\n"
		"X-KEEP-2:gamma\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nEND:VALARM\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n",
		"\xef\xbb\xbf" "BEGIN:VCALENDAR\n"
		"BEGIN:VEVENT\nUID:r2\n"
		"X-KEEP-0:one\n two\n"
		"SUMMARY:Init\n"
		"X-KEEP-1:two\n"
		"X-KEEP-2:three\n"
		"END:VEVENT\nEND:VCALENDAR\n",
		"BEGIN:VEVENT\r\nUID:r3\r\n"
		"X-KEEP-0:k0\r\n"
		"A.SUMMARY:Grouped\r\n"
		"X-KEEP-1:k1\r\n"
		"X-KEEP-2:k2\r\n"
		"END:VEVENT",
		"BEGIN:VCALENDAR\r\n"
		"BEGIN:VEVENT\r\nUID:r4\r\n"
		"\r\nX-KEEP-0:a\r\n\tcontinue\r\n"
		"X-KEEP-1:b\r\n"
		"X-KEEP-2:c\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n"
	};
	static const char *const props[5] = { "SUMMARY", "LOCATION", "X-MUT", "EXDATE", "CATEGORIES" };
	static const char *const params_list[4] = { NULL, "", ";LANGUAGE=ja", ";X-A=\"1:2;3\"" };
	static const char *const vals[5] = {
		"",
		"Short",
		"A much longer value with Japanese \xe4\xbc\x9a\xe8\xad\xb0\xe3\x81\xae\xe4\xba\x88\xe5\xae\x9a to trigger 75-byte UTF-8 folding cleanly!",
		"20270115T100000",
		"plain:text\\,with\\;escapes"
	};
	const uint32_t seed = 0x505b0001U;
	struct ce_ics *ics;
	struct ce_ics *re;
	struct ce_part *root;
	struct ce_part *container;
	struct ce_part *ev;
	struct ce_part *extra;
	struct ce_line *line;
	char *w1;
	char *w2;
	const char *k0;
	const char *k1;
	const char *k2;
	const char *base;
	size_t l1;
	size_t l2;
	unsigned iter;
	unsigned steps;
	unsigned s;
	unsigned op;
	int error;

	test_rng_state = seed;
	printf("calendar-ical: random-mutations seed=0x%08x\n", seed);

	for (iter = 0U; iter < 5000U; iter++) {
		base = bases[test_rng_next() % 4U];
		error = ce_ics_read(base, strlen(base), &ics);
		CHECK(error == 0);
		if (error != 0)
			break;
		root = ce_ics_root(ics);
		container = ce_part_next(root, "VCALENDAR", NULL);
		if (container == NULL)
			container = root;
		ev = ce_part_next(container, "VEVENT", NULL);
		CHECK(ev != NULL);

		steps = 1U + (test_rng_next() % 6U);
		for (s = 0U; s < steps; s++) {
			op = test_rng_next() % 7U;
			if (op == 0U) {
				error = ce_part_set(ev,
						    props[test_rng_next() % 5U],
						    params_list[test_rng_next() % 4U],
						    vals[test_rng_next() % 5U]);
				CHECK(error == 0);
			} else if (op == 1U) {
				error = ce_part_add(ev,
						    props[test_rng_next() % 5U],
						    params_list[test_rng_next() % 4U],
						    vals[test_rng_next() % 5U],
						    NULL);
				CHECK(error == 0);
			} else if (op == 2U) {
				line = ce_line_next(ev, props[test_rng_next() % 5U], NULL);
				if (line != NULL) {
					error = ce_line_replace(line,
								params_list[test_rng_next() % 4U],
								vals[test_rng_next() % 5U]);
					CHECK(error == 0);
				}
			} else if (op == 3U) {
				line = ce_line_next(ev, props[test_rng_next() % 5U], NULL);
				if (line != NULL)
					ce_line_remove(line);
			} else if (op == 4U) {
				error = ce_part_new(ev, "X-SUB", NULL, &extra);
				CHECK(error == 0);
				if (error == 0)
					CHECK(ce_part_add(extra, "X-IN", NULL, vals[test_rng_next() % 5U], NULL) == 0);
			} else if (op == 5U) {
				extra = ce_part_next(ev, "X-SUB", NULL);
				if (extra != NULL)
					CHECK(ce_part_copy(ev, extra, NULL) == 0);
			} else {
				extra = ce_part_next(ev, "X-SUB", NULL);
				if (extra != NULL)
					ce_part_remove(extra);
			}
		}

		/* Verifies write -> read -> write produces identical bytes. */
		w1 = NULL;
		l1 = 0U;
		error = ce_ics_write(ics, &w1, &l1);
		CHECK(error == 0);
		if (error == 0) {
			/* Verifies untouched X-KEEP sentinel lines kept exact relative order. */
			k0 = strstr(w1, "X-KEEP-0:");
			k1 = strstr(w1, "X-KEEP-1:");
			k2 = strstr(w1, "X-KEEP-2:");
			CHECK(k0 != NULL && k1 != NULL && k2 != NULL && k0 < k1 && k1 < k2);

			re = NULL;
			error = ce_ics_read(w1, l1, &re);
			CHECK(error == 0 && ce_ics_whole(re) == 1);
			if (error == 0) {
				w2 = NULL;
				l2 = 0U;
				CHECK(ce_ics_write(re, &w2, &l2) == 0);
				CHECK(l1 == l2 && memcmp(w1, w2, l1) == 0);
				free(w2);
				ce_ics_free(re);
			}
			free(w1);
		}
		ce_ics_free(ics);
		if (test_failures > 20U)
			break;
	}
}

/* Recursively inspects every line and child component in a parsed tree. */
static void
test_fuzz_walk(
	struct ce_part *part)
{
	struct ce_part *child;
	struct ce_line *line;
	char *decoded;
	const char *val;
	char pbuf[32];
	int error;

	(void)ce_part_name(part);
	line = ce_line_next(part, NULL, NULL);
	while (line != NULL) {
		(void)ce_line_name(line);
		val = ce_line_value(line);
		CHECK(val != NULL);
		if (val != NULL) {
			decoded = NULL;
			error = ce_text_read(val, &decoded);
			CHECK(error == 0);
			free(decoded);
		}
		(void)ce_line_parameter(line, "TZID", pbuf, sizeof(pbuf));
		(void)ce_line_parameter(line, "CN", pbuf, sizeof(pbuf));
		line = ce_line_next(part, NULL, line);
	}
	child = ce_part_next(part, NULL, NULL);
	while (child != NULL) {
		test_fuzz_walk(child);
		child = ce_part_next(part, NULL, child);
	}
}

/* Exercises read, full tree walk, value/param extraction and write on one mutated buffer. */
static void
test_fuzz_one(
	const char *buf,
	size_t len)
{
	struct ce_ics *ics;
	char *written;
	size_t written_len;
	int error;

	ics = NULL;
	error = ce_ics_read(buf, len, &ics);
	if (error != 0) {
		CHECK(ics == NULL);
		return;
	}
	test_fuzz_walk(ce_ics_root(ics));
	written = NULL;
	written_len = 0U;
	error = ce_ics_write(ics, &written, &written_len);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(written_len == len && memcmp(written, buf, len) == 0);
		free(written);
	}
	ce_ics_free(ics);
}

/* Test 4: 20,000 1-byte mutations and truncations of valid documents. */
static void
test_4_fuzz_mutations(void)
{
	static const char corpus[] =
		"\xef\xbb\xbf"
		"BEGIN:VCALENDAR\r\n"
		"VERSION:2.0\r\n"
		"BEGIN:VEVENT\r\n"
		"A.UID:1\r\n"
		"DTSTART;TZID=\"Asia/\r\n Tokyo\":20270108T140000\r\n"
		"ATTENDEE;CN=\"^'Bob^'^n^^\":mailto:b@x\r\n"
		"SUMMARY:\xe4\xbc\x9a\xe8\xad\xb0\\,1\\n2\r\n"
		"BEGIN:VALARM\r\n"
		"ACTION:DISPLAY\r\n"
		"END:VALARM\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	static const unsigned char hot_bytes[] = {
		0x00U, '\r', '\n', ' ', '\t', ':', ';', '"', '.', '^', '\\', 'n', '\'', 'A', 0x80U, 0xffU
	};
	char mut[sizeof(corpus) + 4U];
	const size_t base_len = sizeof(corpus) - 1U;
	size_t count;
	size_t pos;
	size_t hb;
	size_t cut;
	unsigned kind;

	count = 0U;

	/* Every truncation from 0 to base_len. */
	for (cut = 0U; cut <= base_len; cut++) {
		test_fuzz_one(corpus, cut);
		count++;
	}

	/* Systematic single-byte substitutions with delimiter and control bytes. */
	for (pos = 0U; pos < base_len && count < 10000U; pos++) {
		for (hb = 0U; hb < sizeof(hot_bytes) && count < 10000U; hb++) {
			memcpy(mut, corpus, base_len);
			mut[pos] = (char)hot_bytes[hb];
			test_fuzz_one(mut, base_len);
			count++;
		}
	}

	/* Random 1-byte mutations, deletions, insertions and truncations up to 20,000 total. */
	while (count < 20000U) {
		kind = test_rng_next() % 4U;
		if (kind == 0U) {
			memcpy(mut, corpus, base_len);
			pos = test_rng_next() % base_len;
			mut[pos] = (char)(test_rng_next() & 0xffU);
			test_fuzz_one(mut, base_len);
		} else if (kind == 1U) {
			pos = test_rng_next() % base_len;
			memcpy(mut, corpus, pos);
			memcpy(mut + pos, corpus + pos + 1U, base_len - pos - 1U);
			test_fuzz_one(mut, base_len - 1U);
		} else if (kind == 2U) {
			pos = test_rng_next() % (base_len + 1U);
			memcpy(mut, corpus, pos);
			mut[pos] = (char)(test_rng_next() & 0xffU);
			memcpy(mut + pos + 1U, corpus + pos, base_len - pos);
			test_fuzz_one(mut, base_len + 1U);
		} else {
			cut = test_rng_next() % (base_len + 1U);
			memcpy(mut, corpus, cut);
			if (cut > 0U)
				mut[test_rng_next() % cut] = (char)hot_bytes[test_rng_next() % sizeof(hot_bytes)];
			test_fuzz_one(mut, cut);
		}
		count++;
		if (test_failures > 20U)
			break;
	}
	CHECK(count == 20000U);
}

/* Test 5 (limits): 1 below, at, and 1 above CE_ICS_DEPTH, CE_ICS_LINE_MAX, CE_ICS_LINES, CE_ICS_MAX. */
static void
test_5_limits(void)
{
	struct ce_ics *ics;
	struct ce_part *cur;
	struct ce_part *child;
	char *buf;
	char *written;
	size_t written_len;
	size_t at;
	size_t i;
	size_t pad;
	size_t ulen;
	int error;

	/* Depth limit: 8 succeeds, 9 fails with EMSGSIZE; ce_part_new at depth 8 fails. */
	buf = malloc(1024U);
	CHECK(buf != NULL);
	if (buf != NULL) {
		at = 0U;
		for (i = 0U; i < CE_ICS_DEPTH; i++)
			at += (size_t)snprintf(buf + at, 1024U - at, "BEGIN:P%zu\r\n", i);
		for (i = CE_ICS_DEPTH; i > 0U; i--)
			at += (size_t)snprintf(buf + at, 1024U - at, "END:P%zu\r\n", i - 1U);
		CHECK(ce_ics_read(buf, at, &ics) == 0);
		CHECK(ce_ics_whole(ics) == 1);
		cur = ce_ics_root(ics);
		for (i = 0U; i < CE_ICS_DEPTH; i++)
			cur = ce_part_next(cur, NULL, NULL);
		CHECK(cur != NULL);
		CHECK(ce_part_new(cur, "TOO-DEEP", NULL, &child) == EMSGSIZE);
		CHECK(ce_part_copy(cur, cur, &child) == EMSGSIZE);
		ce_ics_free(ics);

		at = 0U;
		for (i = 0U; i < CE_ICS_DEPTH + 1U; i++)
			at += (size_t)snprintf(buf + at, 1024U - at, "BEGIN:P%zu\r\n", i);
		for (i = CE_ICS_DEPTH + 1U; i > 0U; i--)
			at += (size_t)snprintf(buf + at, 1024U - at, "END:P%zu\r\n", i - 1U);
		CHECK(ce_ics_read(buf, at, &ics) == EMSGSIZE);
		free(buf);
	}

	/* Single line unfolded limit: CE_ICS_LINE_MAX passes (unfolded & folded), +1 fails with EMSGSIZE. */
	buf = malloc(CE_ICS_LINE_MAX + 64U);
	CHECK(buf != NULL);
	if (buf != NULL) {
		at = (size_t)snprintf(buf, 64U, "BEGIN:VEVENT\r\nX:");
		pad = CE_ICS_LINE_MAX - 2U;
		memset(buf + at, 'a', pad);
		at += pad;
		memcpy(buf + at, "\r\nEND:VEVENT\r\n", 14U);
		at += 14U;
		CHECK(ce_ics_read(buf, at, &ics) == 0);
		ce_ics_free(ics);

		at = (size_t)snprintf(buf, 64U, "BEGIN:VEVENT\r\nX:");
		pad = CE_ICS_LINE_MAX - 1U;
		memset(buf + at, 'a', pad);
		at += pad;
		memcpy(buf + at, "\r\nEND:VEVENT\r\n", 14U);
		at += 14U;
		CHECK(ce_ics_read(buf, at, &ics) == EMSGSIZE);

		/* Folded line with unfolded length == CE_ICS_LINE_MAX passes; +1 fails. */
		free(buf);
		buf = malloc(CE_ICS_LINE_MAX + 65536U);
		CHECK(buf != NULL);
		if (buf != NULL) {
			at = (size_t)snprintf(buf, 64U, "BEGIN:VEVENT\r\nX:");
			ulen = 2U;
			while (ulen + 70U <= CE_ICS_LINE_MAX) {
				memset(buf + at, 'f', 70U);
				at += 70U;
				ulen += 70U;
				if (ulen < CE_ICS_LINE_MAX) {
					memcpy(buf + at, "\r\n ", 3U);
					at += 3U;
				}
			}
			while (ulen < CE_ICS_LINE_MAX) {
				buf[at] = 'f';
				at++;
				ulen++;
			}
			memcpy(buf + at, "\r\nEND:VEVENT\r\n", 14U);
			at += 14U;
			CHECK(ce_ics_read(buf, at, &ics) == 0);
			ce_ics_free(ics);

			/* One extra folded byte pushes unfolded length to CE_ICS_LINE_MAX + 1. */
			at -= 14U;
			memcpy(buf + at, "\r\n f\r\nEND:VEVENT\r\n", 18U);
			at += 18U;
			CHECK(ce_ics_read(buf, at, &ics) == EMSGSIZE);
		}

		/* Mutator line length boundary check. */
		CHECK(ce_ics_read("BEGIN:VEVENT\r\nEND:VEVENT\r\n", 26U, &ics) == 0);
		cur = ce_part_next(ce_ics_root(ics), "VEVENT", NULL);
		if (buf != NULL) {
			memset(buf, 'b', CE_ICS_LINE_MAX - 2U);
			buf[CE_ICS_LINE_MAX - 2U] = '\0';
			CHECK(ce_part_set(cur, "X", NULL, buf) == 0);
			buf[CE_ICS_LINE_MAX - 2U] = 'b';
			buf[CE_ICS_LINE_MAX - 1U] = '\0';
			CHECK(ce_part_set(cur, "X", NULL, buf) == EMSGSIZE);
		}
		ce_ics_free(ics);
		free(buf);
	}

	/* Line count limit: 100,000 lines passes, 100,001 fails with EMSGSIZE. */
	buf = malloc(CE_ICS_LINES * 6U + 64U);
	CHECK(buf != NULL);
	if (buf != NULL) {
		at = 0U;
		memcpy(buf + at, "BEGIN:VEVENT\r\n", 14U);
		at += 14U;
		for (i = 0U; i < CE_ICS_LINES - 2U; i++) {
			memcpy(buf + at, "X:1\r\n", 5U);
			at += 5U;
		}
		memcpy(buf + at, "END:VEVENT\r\n", 12U);
		at += 12U;
		CHECK(ce_ics_read(buf, at, &ics) == 0);
		cur = ce_part_next(ce_ics_root(ics), "VEVENT", NULL);
		CHECK(ce_part_add(cur, "Y", NULL, "1", NULL) == EMSGSIZE);
		ce_ics_free(ics);

		at = 0U;
		memcpy(buf + at, "BEGIN:VEVENT\r\n", 14U);
		at += 14U;
		for (i = 0U; i < CE_ICS_LINES - 1U; i++) {
			memcpy(buf + at, "X:1\r\n", 5U);
			at += 5U;
		}
		memcpy(buf + at, "END:VEVENT\r\n", 12U);
		at += 12U;
		CHECK(ce_ics_read(buf, at, &ics) == EMSGSIZE);
		free(buf);
	}

	/* Total byte limit: CE_ICS_MAX passes and round-trips, CE_ICS_MAX + 1 fails with EMSGSIZE. */
	buf = malloc(CE_ICS_MAX + 2U);
	CHECK(buf != NULL);
	if (buf != NULL) {
		at = 0U;
		memcpy(buf + at, "BEGIN:VEVENT\r\n", 14U);
		at += 14U;
		while (at + 1000U + 12U <= CE_ICS_MAX) {
			buf[at] = 'X';
			buf[at + 1U] = ':';
			memset(buf + at + 2U, 'z', 996U);
			buf[at + 998U] = '\r';
			buf[at + 999U] = '\n';
			at += 1000U;
		}
		pad = CE_ICS_MAX - at - 12U;
		if (pad >= 4U) {
			buf[at] = 'Y';
			buf[at + 1U] = ':';
			memset(buf + at + 2U, 'y', pad - 4U);
			buf[at + pad - 2U] = '\r';
			buf[at + pad - 1U] = '\n';
			at += pad;
		}
		memcpy(buf + at, "END:VEVENT\r\n", 12U);
		at += 12U;
		CHECK(at == CE_ICS_MAX);
		error = ce_ics_read(buf, at, &ics);
		CHECK(error == 0);
		if (error == 0) {
			CHECK(ce_ics_write(ics, &written, &written_len) == 0);
			CHECK(written_len == at && memcmp(written, buf, at) == 0);
			free(written);
			cur = ce_part_next(ce_ics_root(ics), "VEVENT", NULL);
			CHECK(ce_part_add(cur, "Z", NULL, "overflow", NULL) == 0);
			CHECK(ce_ics_write(ics, &written, &written_len) == EMSGSIZE);
			ce_ics_free(ics);
		}
		buf[at] = '\n';
		CHECK(ce_ics_read(buf, CE_ICS_MAX + 1U, &ics) == EMSGSIZE);
		free(buf);
	}
}

/* Measures ce_ics_read time on a 4 MiB, 100,000-line iCalendar file. */
static void
test_benchmark_4mib_100k(void)
{
	struct timespec t0;
	struct timespec t1;
	struct ce_ics *ics;
	char *buf;
	size_t at;
	size_t i;
	double ms;
	int error;

	/* Builds a valid 4,194,304-byte file with exactly 100,000 content lines. */
	buf = malloc(CE_ICS_MAX + 1U);
	CHECK(buf != NULL);
	if (buf == NULL)
		return;
	at = 0U;
	memcpy(buf + at, "BEGIN:VCALENDAR\r\n", 17U);
	at += 17U;
	for (i = 0U; i < 99997U; i++) {
		memcpy(buf + at, "X-BENCH:0123456789012345678901234567890\r\n", 41U);
		at += 41U;
	}
	/* Last property line pads total size up to exactly CE_ICS_MAX (4 MiB). */
	buf[at] = 'X';
	buf[at + 1U] = ':';
	at += 2U;
	while (at + 17U < CE_ICS_MAX) {
		buf[at] = 'p';
		at++;
	}
	buf[at] = '\r';
	buf[at + 1U] = '\n';
	at += 2U;
	memcpy(buf + at, "END:VCALENDAR\r\n", 15U);
	at += 15U;
	CHECK(at == CE_ICS_MAX);

	/* Times ce_ics_read on the 4 MiB / 100,000-line buffer. */
	(void)clock_gettime(CLOCK_MONOTONIC, &t0);
	error = ce_ics_read(buf, at, &ics);
	(void)clock_gettime(CLOCK_MONOTONIC, &t1);
	CHECK(error == 0 && ce_ics_whole(ics) == 1);
	ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 +
	     (double)(t1.tv_nsec - t0.tv_nsec) / 1000000.0;
	printf("calendar-ical: bench 4MiB 100000 lines read=%.2f ms\n", ms);
	ce_ics_free(ics);
	free(buf);
}

#else

/* Verifies that a document still serializes identically to expected after a failed mutation. */
static void
test_oom_verify_intact(
	const struct ce_ics *ics,
	const char *expected,
	size_t expected_len)
{
	char *written;
	size_t written_len;
	int error;

	oom_fail_at = 0U;
	written = NULL;
	written_len = 0U;
	error = ce_ics_write(ics, &written, &written_len);
	CHECK(error == 0);
	if (error == 0) {
		CHECK(written_len == expected_len && memcmp(written, expected, expected_len) == 0);
		free(written);
	}
}

/* Test 5 (OOM): fails every n-th allocation across all fallible APIs and checks tree integrity. */
static void
test_5_oom(void)
{
	static const char sample[] =
		"BEGIN:VCALENDAR\r\n"
		"BEGIN:VEVENT\r\n"
		"UID:oom-1\r\n"
		"SUMMARY:First\r\n"
		"SUMMARY:Second\r\n"
		"DTSTART;TZID=Asia/Tokyo:20270108T140000\r\n"
		"X-VERY-LONG-PROPERTY-NAME-EXCEEDING-INLINE-BUFFER:longval\r\n"
		"BEGIN:VALARM\r\n"
		"ACTION:DISPLAY\r\n"
		"END:VALARM\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct ce_ics *ics;
	struct ce_ics *src;
	struct ce_part *vcal;
	struct ce_part *ev;
	struct ce_part *src_ev;
	struct ce_part *part_out;
	struct ce_line *line;
	struct ce_line *line_out;
	char *written;
	char *text;
	const char *val;
	size_t written_len;
	size_t n;
	int error;

	/* ce_ics_read OOM at every allocation step. */
	for (n = 1U; n < 200U; n++) {
		oom_count = 0U;
		oom_fail_at = n;
		ics = NULL;
		error = ce_ics_read(sample, sizeof(sample) - 1U, &ics);
		oom_fail_at = 0U;
		if (error == 0) {
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM && ics == NULL);
	}
	CHECK(n > 5U && n < 200U);

	/* ce_ics_write OOM. */
	CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
	oom_count = 0U;
	oom_fail_at = 1U;
	CHECK(ce_ics_write(ics, &written, &written_len) == ENOMEM && written == NULL);
	oom_fail_at = 0U;

	/* ce_line_value OOM returns NULL, then succeeds on retry. */
	vcal = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
	ev = ce_part_next(vcal, "VEVENT", NULL);
	line = ce_line_next(ev, "UID", NULL);
	oom_count = 0U;
	oom_fail_at = 1U;
	val = ce_line_value(line);
	oom_fail_at = 0U;
	CHECK(val == NULL);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "oom-1") == 0);
	ce_ics_free(ics);

	/* ce_part_set (replacing existing duplicates) OOM leaves original tree untouched. */
	for (n = 1U; n < 30U; n++) {
		CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
		ev = ce_part_next(ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL), "VEVENT", NULL);
		oom_count = 0U;
		oom_fail_at = n;
		error = ce_part_set(ev, "SUMMARY", ";LANGUAGE=en", "Replaced");
		oom_fail_at = 0U;
		if (error == 0) {
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM);
		test_oom_verify_intact(ics, sample, sizeof(sample) - 1U);
		ce_ics_free(ics);
	}
	CHECK(n > 1U && n < 30U);

	/* ce_part_add OOM leaves original tree untouched. */
	for (n = 1U; n < 30U; n++) {
		CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
		ev = ce_part_next(ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL), "VEVENT", NULL);
		oom_count = 0U;
		oom_fail_at = n;
		error = ce_part_add(ev, "X-LONG-ADDED-PROPERTY-NAME-OVER-32-BYTES", ";P=1", "Value", &line_out);
		oom_fail_at = 0U;
		if (error == 0) {
			CHECK(line_out != NULL);
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM && line_out == NULL);
		test_oom_verify_intact(ics, sample, sizeof(sample) - 1U);
		ce_ics_free(ics);
	}
	CHECK(n > 2U && n < 30U);

	/* ce_line_replace OOM leaves original tree untouched. */
	for (n = 1U; n < 30U; n++) {
		CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
		ev = ce_part_next(ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL), "VEVENT", NULL);
		line = ce_line_next(ev, "DTSTART", NULL);
		oom_count = 0U;
		oom_fail_at = n;
		error = ce_line_replace(line, NULL, "20270108T160000");
		oom_fail_at = 0U;
		if (error == 0) {
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM);
		test_oom_verify_intact(ics, sample, sizeof(sample) - 1U);
		ce_ics_free(ics);
	}
	CHECK(n > 2U && n < 30U);

	/* ce_part_new OOM leaves original tree untouched. */
	for (n = 1U; n < 30U; n++) {
		CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
		vcal = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
		oom_count = 0U;
		oom_fail_at = n;
		error = ce_part_new(vcal, "X-VERY-LONG-COMPONENT-NAME-OVER-32-BYTES", NULL, &part_out);
		oom_fail_at = 0U;
		if (error == 0) {
			CHECK(part_out != NULL);
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM && part_out == NULL);
		test_oom_verify_intact(ics, sample, sizeof(sample) - 1U);
		ce_ics_free(ics);
	}
	CHECK(n > 3U && n < 30U);

	/* ce_part_copy OOM leaves both destination and source trees untouched. */
	CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &src) == 0);
	src_ev = ce_part_next(ce_part_next(ce_ics_root(src), "VCALENDAR", NULL), "VEVENT", NULL);
	for (n = 1U; n < 100U; n++) {
		CHECK(ce_ics_read(sample, sizeof(sample) - 1U, &ics) == 0);
		vcal = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
		oom_count = 0U;
		oom_fail_at = n;
		error = ce_part_copy(vcal, src_ev, &part_out);
		oom_fail_at = 0U;
		if (error == 0) {
			CHECK(part_out != NULL);
			ce_ics_free(ics);
			break;
		}
		CHECK(error == ENOMEM && part_out == NULL);
		test_oom_verify_intact(ics, sample, sizeof(sample) - 1U);
		ce_ics_free(ics);
	}
	CHECK(n > 5U && n < 100U);
	ce_ics_free(src);

	/* ce_text_read and ce_text_write OOM. */
	oom_count = 0U;
	oom_fail_at = 1U;
	CHECK(ce_text_read("hello\\nworld", &text) == ENOMEM && text == NULL);
	oom_count = 0U;
	oom_fail_at = 1U;
	CHECK(ce_text_write("hello\nworld", &text) == ENOMEM && text == NULL);
	oom_fail_at = 0U;
}
#endif

/* Runs the full iCalendar host test suite (or OOM / benchmark mode). */
int
main(
	int argc,
	char **argv)
{
#ifdef TEST_OOM_MODE
	(void)argc;
	(void)argv;
	test_5_oom();
#else
	if (argc == 2 && strcmp(argv[1], "--bench") == 0) {
		test_benchmark_4mib_100k();
		if (test_failures != 0U) {
			printf("calendar-ical: FAIL (%u)\n", test_failures);
			return 1;
		}
		printf("calendar-ical: PASS\n");
		return 0;
	}

	test_1_roundtrips_and_broken();
	test_2_edits_text_and_lists();
	test_3_random_mutations();
	test_4_fuzz_mutations();
	test_5_limits();
	test_benchmark_4mib_100k();
#endif

	if (test_failures != 0U) {
		printf("calendar-ical: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("calendar-ical: PASS\n");
	return 0;
}

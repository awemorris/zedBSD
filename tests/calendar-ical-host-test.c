/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's byte-preserving iCalendar reader, writer, tree
 * editor and text helpers (userland/desktop/calendar/core/ical.[ch]).
 */

#include "userland/desktop/calendar/core/ical.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Count of failed assertions across all test cases. */
static unsigned test_failures;

static void test_check(int held, const char *what, int line);
static void test_roundtrip_one(const char *label, const void *bytes, size_t length, int expect_whole);
static void test_stage1_roundtrips(void);
static void test_stage1_broken(void);
static void test_stage1_params_and_traversal(void);

/* Records one failed check with its source line. */
static void
test_check(
	int held,
	const char *what,
	int line)
{
	/* A passing check prints nothing. */
	if (held != 0)
		return;

	/* Counts and prints the failing expression. */
	test_failures++;
	printf("FAIL line %d: %s\n", line, what);
}

#define CHECK(held)	test_check((held) != 0, #held, __LINE__)

/* Verifies byte-identical read-then-write round-trip and expected wholeness. */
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
	int same;

	/* Reads the input bytes into a tree. */
	ics = NULL;
	error = ce_ics_read(bytes, length, &ics);
	if (error != 0) {
		printf("FAIL roundtrip read (%s): err=%d\n", label, error);
		test_failures++;
		return;
	}

	/* Verifies the wholeness flag matches expectation. */
	whole = ce_ics_whole(ics);
	if (whole != expect_whole) {
		printf("FAIL roundtrip whole (%s): got=%d want=%d\n", label, whole, expect_whole);
		test_failures++;
	}

	/* Writes back and compares byte for byte. */
	written = NULL;
	written_len = 0U;
	error = ce_ics_write(ics, &written, &written_len);
	if (error != 0) {
		printf("FAIL roundtrip write (%s): err=%d\n", label, error);
		test_failures++;
		ce_ics_free(ics);
		return;
	}
	same = 0;
	if (written_len == length && memcmp(written, bytes, length) == 0)
		same = 1;
	if (same == 0) {
		printf("FAIL roundtrip bytes (%s): len %zu vs %zu\n", label, written_len, length);
		test_failures++;
	}
	free(written);
	ce_ics_free(ics);
}

/* Exercises 25 hand-crafted round-trip cases covering folding, BOM, groups and UTF-8. */
static void
test_stage1_roundtrips(void)
{
	static const char *const cases[] = {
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
	size_t i;
	char label[32];

	/* Verifies every hand-crafted valid file round-trips byte for byte. */
	for (i = 0U; i < sizeof(cases) / sizeof(cases[0]); i++) {
		(void)snprintf(label, sizeof(label), "hand-%zu", i);
		test_roundtrip_one(label, cases[i], strlen(cases[i]), 1);
	}
}

/* Exercises broken nesting files and verifies readable UIDs, whole == 0, and byte-exact write. */
static void
test_stage1_broken(void)
{
	static const char open_alarm[] =
		"BEGIN:VEVENT\r\nUID:broken\r\nDTSTART:20270108\r\n"
		"BEGIN:VALARM\r\nSUMMARY:Hidden\r\nEND:VEVENT\r\n";
	static const char open_later[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:one\r\n"
		"DTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:two\r\nEND:VCALENDAR\r\n";
	static const char cut_calendar[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:one\r\n"
		"DTSTART:20270108\r\nSUMMARY:One\r\nEND:VEVENT\r\n";
	static const char wrong_end[] =
		"BEGIN:VEVENT\r\nUID:wrong\r\nEND:VTODO\r\nSUMMARY:Kept\r\nEND:VEVENT\r\n";
	static const char extra_end[] =
		"BEGIN:VEVENT\r\nUID:extra\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char cut_begin[] =
		"BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nUID:first\r\nEND:VEVENT\r\nBEGIN:VEV";
	struct ce_ics *ics;
	struct ce_part *root;
	struct ce_part *vcal;
	struct ce_part *ev;
	struct ce_part *alarm;
	struct ce_line *line;
	const char *val;
	int error;

	/* Verifies all 6 broken forms round-trip identically with whole == 0. */
	test_roundtrip_one("open-alarm", open_alarm, sizeof(open_alarm) - 1U, 0);
	test_roundtrip_one("open-later", open_later, sizeof(open_later) - 1U, 0);
	test_roundtrip_one("cut-calendar", cut_calendar, sizeof(cut_calendar) - 1U, 0);
	test_roundtrip_one("wrong-end", wrong_end, sizeof(wrong_end) - 1U, 0);
	test_roundtrip_one("extra-end", extra_end, sizeof(extra_end) - 1U, 0);
	test_roundtrip_one("cut-begin", cut_begin, sizeof(cut_begin) - 1U, 0);

	/* Verifies open-alarm keeps SUMMARY inside VALARM rather than on VEVENT. */
	error = ce_ics_read(open_alarm, sizeof(open_alarm) - 1U, &ics);
	CHECK(error == 0);
	CHECK(ce_ics_whole(ics) == 0);
	root = ce_ics_root(ics);
	ev = ce_part_next(root, "VEVENT", NULL);
	CHECK(ev != NULL);
	line = ce_line_next(ev, "UID", NULL);
	CHECK(line != NULL);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "broken") == 0);
	CHECK(ce_line_next(ev, "SUMMARY", NULL) == NULL);
	alarm = ce_part_next(ev, "VALARM", NULL);
	CHECK(alarm != NULL);
	line = ce_line_next(alarm, "SUMMARY", NULL);
	CHECK(line != NULL);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "Hidden") == 0);
	ce_ics_free(ics);

	/* Verifies cut-begin still exposes the first intact VEVENT's UID. */
	error = ce_ics_read(cut_begin, sizeof(cut_begin) - 1U, &ics);
	CHECK(error == 0);
	CHECK(ce_ics_whole(ics) == 0);
	vcal = ce_part_next(ce_ics_root(ics), "VCALENDAR", NULL);
	CHECK(vcal != NULL);
	ev = ce_part_next(vcal, "VEVENT", NULL);
	CHECK(ev != NULL);
	line = ce_line_next(ev, "UID", NULL);
	CHECK(line != NULL);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "first") == 0);
	ce_ics_free(ics);
}

/* Exercises case-insensitive lookup, group stripping, folding, and RFC 6868 parameters. */
static void
test_stage1_params_and_traversal(void)
{
	static const char sample[] =
		"\xef\xbb\xbf" "BEGIN:VCALENDAR\r\n"
		"BEGIN:VEVENT\r\n"
		"A.summary;LANGUAGE=ja:Hello\r\n"
		"DTSTART;tzid=\"Asia/\r\n Tokyo\";VALUE=DATE-TIME:20270108T140000\r\n"
		"ATTENDEE;CN=\"George ^'Babe^' Ruth^nLine2^^End^X^\";ROLE=REQ-PARTICIPANT:mailto:a@b\r\n"
		"SUMMARY:\xe3\x81\r\n \x82\r\n"
		"END:VEVENT\r\n"
		"END:VCALENDAR\r\n";
	struct ce_ics *ics;
	struct ce_part *vcal;
	struct ce_part *ev;
	struct ce_line *line;
	char buf[128];
	const char *val;
	int error;

	/* Reads the sample and locates VCALENDAR and VEVENT case-insensitively. */
	error = ce_ics_read(sample, sizeof(sample) - 1U, &ics);
	CHECK(error == 0);
	CHECK(ce_ics_whole(ics) == 1);
	vcal = ce_part_next(ce_ics_root(ics), "vcalendar", NULL);
	CHECK(vcal != NULL && strcmp(ce_part_name(vcal), "VCALENDAR") == 0);
	ev = ce_part_next(vcal, "vevent", NULL);
	CHECK(ev != NULL && strcmp(ce_part_name(ev), "VEVENT") == 0);

	/* Verifies group removal and uppercasing on A.summary. */
	line = ce_line_next(ev, "summary", NULL);
	CHECK(line != NULL && strcmp(ce_line_name(line), "SUMMARY") == 0);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "Hello") == 0);
	error = ce_line_parameter(line, "language", buf, sizeof(buf));
	CHECK(error == 0 && strcmp(buf, "ja") == 0);
	error = ce_line_parameter(line, "missing", buf, sizeof(buf));
	CHECK(error == ENOENT);

	/* Verifies folded UTF-8 value on the second SUMMARY line. */
	line = ce_line_next(ev, "SUMMARY", line);
	CHECK(line != NULL);
	val = ce_line_value(line);
	CHECK(val != NULL && strcmp(val, "\xe3\x81\x82") == 0);

	/* Verifies folded quoted parameter and room boundary checks. */
	line = ce_line_next(ev, "DTSTART", NULL);
	CHECK(line != NULL);
	error = ce_line_parameter(line, "TZID", buf, sizeof(buf));
	CHECK(error == 0 && strcmp(buf, "Asia/Tokyo") == 0);
	error = ce_line_parameter(line, "TZID", buf, 10U);
	CHECK(error == EMSGSIZE);
	error = ce_line_parameter(line, "TZID", buf, 11U);
	CHECK(error == 0 && strcmp(buf, "Asia/Tokyo") == 0);

	/* Verifies RFC 6868 ^', ^n, ^^ and passthrough of unknown ^X and trailing ^. */
	line = ce_line_next(ev, "ATTENDEE", NULL);
	CHECK(line != NULL);
	error = ce_line_parameter(line, "CN", buf, sizeof(buf));
	CHECK(error == 0);
	CHECK(strcmp(buf, "George \"Babe\" Ruth\nLine2^End^X^") == 0);

	/* Verifies EINVAL on empty input, NUL bytes, and no BEGIN lines. */
	ce_ics_free(ics);
	CHECK(ce_ics_read("", 0U, &ics) == EINVAL);
	CHECK(ce_ics_read("BEGIN:VEVENT\0END:VEVENT", 23U, &ics) == EINVAL);
	CHECK(ce_ics_read("SUMMARY:NoPart\r\n", 16U, &ics) == EINVAL);
}

/* Runs Stage 1 iCalendar tests. */
int
main(void)
{
	test_stage1_roundtrips();
	test_stage1_broken();
	test_stage1_params_and_traversal();

	if (test_failures != 0U) {
		printf("calendar-ical: FAIL (%u)\n", test_failures);
		return 1;
	}

	printf("calendar-ical: PASS\n");
	return 0;
}

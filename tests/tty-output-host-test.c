/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the terminal's output processing on the host.
 *
 * It checks, for each output flag, the bytes one written byte becomes, the
 * column after it and the delay it asks for.  Every expected value is
 * worked out by hand from POSIX.1-2024 XBD 11.2.3 and the delay values the
 * design fixes: nothing here is copied from the implementation's output.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *      src/kern/tty/tty-output.c src/kern/tty/tty-column.c \
 *      tests/tty-output-host-test.c \
 *      -o build/tmp/tty-output-host-test
 *   build/tmp/tty-output-host-test
 */

#include <stdio.h>
#include <string.h>

#include <uapi/termios.h>

#include "kern/tty/tty-output.h"

/*
 * The number of checks that failed.
 *
 * Every check adds to it on failure; main reports it at the end and exits
 * with failure when it is not zero.
 */
static unsigned test_failures;

/* The number of checks that ran, reported with a pass. */
static unsigned test_checks;

static void test_expect(int condition, const char *what);
static void test_step(const char *what, unsigned oflag, unsigned column, uint8_t byte, const char *expected, unsigned expected_length, unsigned expected_column, unsigned expected_delay);
static void test_without_opost(void);
static void test_newline(void);
static void test_carriage_return(void);
static void test_tab(void);
static void test_column(void);
static void test_text(const char *what, const char *text, unsigned column, unsigned expected_column);
static void test_characters(void);
static void test_timed_delay(void);
static void test_fill(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_without_opost();
	test_newline();
	test_carriage_return();
	test_tab();
	test_column();
	test_characters();
	test_timed_delay();
	test_fill();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("tty-output-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("tty-output-host-test: PASS %u\n", test_checks);
	return 0;
}

/* Counts a check and names one that did not hold. */
static void
test_expect(
	int condition,
	const char *what)
{
	/* Every check counts, held or not. */
	test_checks++;

	/* A check that holds needs no report. */
	if (condition)
		return;

	/* Names the failed check. */
	printf("FAIL: %s\n", what);
	test_failures++;
}

/*
 * Processes one byte and checks the bytes sent, the column and the delay.
 *
 * The expected bytes are given with their length so that a NUL fill
 * character can be told from the end of a string.
 */
static void
test_step(
	const char *what,
	unsigned oflag,
	unsigned column,
	uint8_t byte,
	const char *expected,
	unsigned expected_length,
	unsigned expected_column,
	unsigned expected_delay)
{
	struct tty_output_step step;
	struct tty_column at;
	unsigned length_matches;
	unsigned bytes_match;
	unsigned i;
	char label[160];

	/* Processes the byte under the flags. */
	memset(&step, 0xaa, sizeof(step));
	memset(&at, 0, sizeof(at));
	at.column = column;
	tty_output_process(oflag, &at, byte, &step);

	/* Checks how many bytes are sent. */
	snprintf(label, sizeof(label), "%s: length", what);
	length_matches = (step.length == expected_length);
	test_expect(length_matches, label);

	/* Checks each byte sent, when the count was right. */
	bytes_match = 1;
	if (length_matches) {
		for (i = 0;
		     i < expected_length;
		     i++) {
			if (step.bytes[i] != (uint8_t)expected[i])
				bytes_match = 0;
		}
	} else {
		bytes_match = 0;
	}

	/* Reports the bytes check under its own name. */
	snprintf(label, sizeof(label), "%s: bytes", what);
	test_expect(bytes_match, label);

	/* Checks the column the cursor is left in. */
	snprintf(label, sizeof(label), "%s: column", what);
	test_expect(at.column == expected_column, label);

	/* Checks the delay the byte asks for. */
	snprintf(label, sizeof(label), "%s: delay", what);
	test_expect(step.delay_milliseconds == expected_delay, label);
}

/* Checks that a byte passes untouched, and the column unkept, without OPOST. */
static void
test_without_opost(
	void)
{
	/* Without OPOST nothing is converted, counted or delayed. */
	test_step("no OPOST newline", 0, 5, '\n', "\n", 1, 5, 0);
	test_step("ONLCR without OPOST", ONLCR, 5, '\n', "\n", 1, 5, 0);
	test_step("delay without OPOST", NL1 | CR3 | TAB3, 5, '\t', "\t", 1, 5, 0);
	test_step("printing byte without OPOST", 0, 5, 'a', "a", 1, 5, 0);
}

/* Checks ONLCR and ONLRET on a newline. */
static void
test_newline(
	void)
{
	/* ONLCR sends a carriage return before the newline. */
	test_step("ONLCR newline", OPOST | ONLCR, 5, '\n', "\r\n", 2, 0, 0);

	/* A newline alone leaves the column, and ONLRET returns it. */
	test_step("plain newline", OPOST, 5, '\n', "\n", 1, 5, 0);
	test_step("ONLRET newline", OPOST | ONLRET, 5, '\n', "\n", 1, 0, 0);
}

/* Checks OCRNL, ONOCR and a plain carriage return. */
static void
test_carriage_return(
	void)
{
	/* A carriage return sent as it is returns the column. */
	test_step("plain return", OPOST, 5, '\r', "\r", 1, 0, 0);

	/* OCRNL sends a newline, which returns the column only under ONLRET. */
	test_step("OCRNL", OPOST | OCRNL, 5, '\r', "\n", 1, 5, 0);
	test_step("OCRNL ONLRET", OPOST | OCRNL | ONLRET, 5, '\r', "\n", 1, 0, 0);

	/* ONOCR sends no carriage return at column 0, and one elsewhere. */
	test_step("ONOCR at column 0", OPOST | ONOCR, 0, '\r', "", 0, 0, 0);
	test_step("ONOCR at column 3", OPOST | ONOCR, 3, '\r', "\r", 1, 0, 0);

	/* ONOCR is decided before OCRNL turns the byte into a newline. */
	test_step("ONOCR OCRNL at column 0", OPOST | ONOCR | OCRNL, 0, '\r', "", 0, 0, 0);
}

/* Checks TAB3 and the column a tab leaves. */
static void
test_tab(
	void)
{
	/* TAB3 sends spaces up to the next stop of eight. */
	test_step("TAB3 at column 0", OPOST | TAB3, 0, '\t', "        ", 8, 8, 0);
	test_step("TAB3 at column 13", OPOST | TAB3, 13, '\t', "   ", 3, 16, 0);

	/* Without TAB3 the tab is sent and the column moves to the next stop. */
	test_step("tab at column 13", OPOST, 13, '\t', "\t", 1, 16, 0);
	test_step("tab at column 16", OPOST, 16, '\t', "\t", 1, 24, 0);
}

/* Checks how each byte moves the column. */
static void
test_column(
	void)
{
	/* A backspace moves back one column, and not before column 0. */
	test_step("backspace at column 0", OPOST, 0, '\b', "\b", 1, 0, 0);
	test_step("backspace at column 4", OPOST, 4, '\b', "\b", 1, 3, 0);

	/* A printing character takes one column, and the ends of the range too. */
	test_step("letter", OPOST, 2, 'a', "a", 1, 3, 0);
	test_step("space", OPOST, 2, ' ', " ", 1, 3, 0);
	test_step("tilde", OPOST, 2, '~', "~", 1, 3, 0);

	/* A UTF-8 character takes its columns at its last byte, so a lead byte alone takes none. */
	test_step("UTF-8 lead byte", OPOST, 2, 0xe3U, "\xe3", 1, 2, 0);

	/* A byte that belongs to no character takes a column. */
	test_step("byte that never leads", OPOST, 2, 0xc0U, "\xc0", 1, 3, 0);
	test_step("byte past UTF-8", OPOST, 2, 0xffU, "\xff", 1, 3, 0);
	test_step("stray continuation", OPOST, 2, 0x81U, "\x81", 1, 3, 0);
	test_step("stray last continuation", OPOST, 2, 0xbfU, "\xbf", 1, 3, 0);
	test_step("stray first continuation", OPOST, 2, 0x80U, "\x80", 1, 3, 0);

	/* Other control characters and DEL leave the column. */
	test_step("bell", OPOST, 2, 0x07U, "\x07", 1, 2, 0);
	test_step("unit separator", OPOST, 2, 0x1fU, "\x1f", 1, 2, 0);
	test_step("DEL", OPOST, 2, 0x7fU, "\x7f", 1, 2, 0);
	test_step("NUL", OPOST, 2, 0x00U, "", 1, 2, 0);

	/* A vertical tab and a form feed leave the column, with no delay set. */
	test_step("vertical tab", OPOST, 7, '\v', "\v", 1, 7, 0);
	test_step("form feed", OPOST, 7, '\f', "\f", 1, 7, 0);
}

/* Sends a text through the output processing and checks the column it ends in. */
static void
test_text(
	const char *what,
	const char *text,
	unsigned column,
	unsigned expected_column)
{
	struct tty_output_step step;
	struct tty_column at;
	size_t i;

	/* Processes each byte of the text from the column. */
	memset(&at, 0, sizeof(at));
	at.column = column;
	for (i = 0;
	     text[i] != '\0';
	     i++)
		tty_output_process(OPOST, &at, (uint8_t)text[i], &step);

	/* Checks where the cursor is left. */
	test_expect(at.column == expected_column, what);
}

/* Checks the columns of whole UTF-8 characters. */
static void
test_characters(
	void)
{
	/* A wide character takes two columns, a narrow one one, and a combining mark none. */
	test_text("a wide character", "\xe3\x81\x82", 2, 4);
	test_text("a narrow character of two bytes", "\xc3\xa9", 2, 3);
	test_text("a combining mark", "\xe3\x82\x99", 2, 2);

	/* A character cut short takes one column, and the byte that cut it its own. */
	test_text("a cut character and a letter", "\xe3\x81" "a", 2, 4);

	/* The spaces of a tab after a wide character stop at the next multiple of eight. */
	test_step("TAB3 after a wide character", OPOST | TAB3, 2, '\t', "      ", 6, 8, 0);
}

/* Checks the time each delay type asks for when OFILL is clear. */
static void
test_timed_delay(
	void)
{
	/* NL1 asks for 100 ms. */
	test_step("NL1", OPOST | NL1, 5, '\n', "\n", 1, 5, 100);

	/* ONLCR sends the carriage return and still asks for the newline's delay. */
	test_step("NL1 ONLCR", OPOST | ONLCR | NL1, 5, '\n', "\r\n", 2, 0, 100);

	/* ONLRET makes the newline a carriage return, so CRDLY is what counts. */
	test_step("ONLRET CR2", OPOST | ONLRET | CR2, 5, '\n', "\n", 1, 0, 100);
	test_step("ONLRET NL1 without CR", OPOST | ONLRET | NL1, 5, '\n', "\n", 1, 0, 0);
	test_step("ONLCR ONLRET CR3", OPOST | ONLCR | ONLRET | CR3, 5, '\n', "\r\n", 2, 0, 150);

	/* OCRNL sends a newline, so a carriage return asks for the newline's delay. */
	test_step("OCRNL NL1", OPOST | OCRNL | NL1, 5, '\r', "\n", 1, 5, 100);
	test_step("OCRNL ONLRET CR3", OPOST | OCRNL | ONLRET | CR3, 5, '\r', "\n", 1, 0, 150);

	/* CR1 is 50 ms plus the column, to a limit of 150 ms. */
	test_step("CR1 at column 0", OPOST | CR1, 0, '\r', "\r", 1, 0, 50);
	test_step("CR1 at column 40", OPOST | CR1, 40, '\r', "\r", 1, 0, 90);
	test_step("CR1 at column 99", OPOST | CR1, 99, '\r', "\r", 1, 0, 149);
	test_step("CR1 at column 100", OPOST | CR1, 100, '\r', "\r", 1, 0, 150);
	test_step("CR1 at column 200", OPOST | CR1, 200, '\r', "\r", 1, 0, 150);

	/* CR2 and CR3 ask for a fixed time. */
	test_step("CR2", OPOST | CR2, 5, '\r', "\r", 1, 0, 100);
	test_step("CR3", OPOST | CR3, 5, '\r', "\r", 1, 0, 150);

	/* TAB1 is 5 ms for each group of eight columns the tab starts after, to 100 ms. */
	test_step("TAB1 at column 0", OPOST | TAB1, 0, '\t', "\t", 1, 8, 5);
	test_step("TAB1 at column 7", OPOST | TAB1, 7, '\t', "\t", 1, 8, 5);
	test_step("TAB1 at column 8", OPOST | TAB1, 8, '\t', "\t", 1, 16, 10);
	test_step("TAB1 at column 159", OPOST | TAB1, 159, '\t', "\t", 1, 160, 100);
	test_step("TAB1 at column 160", OPOST | TAB1, 160, '\t', "\t", 1, 168, 100);

	/* TAB2 asks for a fixed time. */
	test_step("TAB2", OPOST | TAB2, 3, '\t', "\t", 1, 8, 100);

	/* BS1 asks for 50 ms. */
	test_step("BS1", OPOST | BS1, 3, '\b', "\b", 1, 2, 50);

	/* VT1 and FF1 ask for 2 s. */
	test_step("VT1", OPOST | VT1, 3, '\v', "\v", 1, 3, 2000);
	test_step("FF1", OPOST | FF1, 3, '\f', "\f", 1, 3, 2000);

	/* A field of zero asks for no delay. */
	test_step("NL0", OPOST | NL0, 3, '\n', "\n", 1, 3, 0);
	test_step("BS0", OPOST | BS0, 3, '\b', "\b", 1, 2, 0);
}

/* Checks the fill characters OFILL sends in place of a delay. */
static void
test_fill(
	void)
{
	/* NL1 sends two NUL characters and asks the caller for no time. */
	test_step("OFILL NL1", OPOST | OFILL | NL1, 5, '\n', "\n\0\0", 3, 5, 0);

	/* OFDEL makes the fill DEL; CR2 sends four. */
	test_step("OFILL OFDEL CR2", OPOST | OFILL | OFDEL | CR2, 5, '\r', "\r\x7f\x7f\x7f\x7f", 5, 0, 0);

	/* CR3 sends six, and CR1 two. */
	test_step("OFILL CR3", OPOST | OFILL | CR3, 5, '\r', "\r\0\0\0\0\0\0", 7, 0, 0);
	test_step("OFILL CR1", OPOST | OFILL | CR1, 5, '\r', "\r\0\0", 3, 0, 0);

	/* The longest step: a carriage return, a newline and six fill characters. */
	test_step("OFILL ONLCR ONLRET CR3", OPOST | ONLCR | ONLRET | OFILL | CR3, 5, '\n', "\r\n\0\0\0\0\0\0", 8, 0, 0);

	/* A backspace sends one, a tab two, a vertical tab and a form feed two. */
	test_step("OFILL BS1", OPOST | OFILL | BS1, 3, '\b', "\b\0", 2, 2, 0);
	test_step("OFILL TAB1", OPOST | OFILL | TAB1, 3, '\t', "\t\0\0", 3, 8, 0);
	test_step("OFILL TAB2", OPOST | OFILL | TAB2, 3, '\t', "\t\0\0", 3, 8, 0);
	test_step("OFILL VT1", OPOST | OFILL | VT1, 3, '\v', "\v\0\0", 3, 3, 0);
	test_step("OFILL FF1", OPOST | OFILL | FF1, 3, '\f', "\f\0\0", 3, 3, 0);

	/* A field of zero sends no fill. */
	test_step("OFILL NL0", OPOST | OFILL | NL0, 5, '\n', "\n", 1, 5, 0);

	/* TAB3 is not a delay: the spaces stand alone even under OFILL. */
	test_step("OFILL TAB3", OPOST | TAB3 | OFILL, 5, '\t', "   ", 3, 8, 0);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the translation between a terminal's control modes and its serial
 * line's settings on the host.
 *
 * Every expected value is worked out by hand from POSIX.1-2024 XBD 11.2.4
 * and XSH tcsetattr and cfsetispeed: nothing here is copied from the
 * implementation's output.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *      src/kern/tty/tty-line.c tests/tty-line-host-test.c \
 *      -o build/tmp/tty-line-host-test
 *   build/tmp/tty-line-host-test
 */

#include <stdio.h>
#include <string.h>

#include <uapi/termios.h>

#include "kern/tty/tty-line.h"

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
static void test_make(const char *what, unsigned cflag, unsigned ispeed, unsigned ospeed, unsigned expected_items, unsigned expected_soft, int expected_hangup, struct tty_line_request *request);
static void test_plain(void);
static void test_shape(void);
static void test_size(void);
static void test_speed(void);
static void test_soft(void);
static void test_fill(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_plain();
	test_shape();
	test_size();
	test_speed();
	test_soft();
	test_fill();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("tty-line-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("tty-line-host-test: PASS %u\n", test_checks);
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
 * Asks what a terminal with the given control modes wants of a line that is
 * 8N1 at 115200, and checks the items, the soft modes and the hangup.
 */
static void
test_make(
	const char *what,
	unsigned cflag,
	unsigned ispeed,
	unsigned ospeed,
	unsigned expected_items,
	unsigned expected_soft,
	int expected_hangup,
	struct tty_line_request *request)
{
	struct termios value;
	struct tty_line_settings current;

	/* Builds a terminal with the given modes. */
	memset(&value, 0, sizeof(value));
	value.c_cflag = cflag;
	value.c_ispeed = ispeed;
	value.c_ospeed = ospeed;

	/* The line the terminal is shown on: 8N1 at 115200. */
	current.char_bits = 8;
	current.stop_bits = 1;
	current.parity = TTY_LINE_PARITY_NONE;
	current.baud = 115200;

	/* Asks what the terminal wants. */
	tty_line_request_make(&value, &current, request);

	/* Checks the items, the soft modes and the hangup. */
	test_expect(request->items == expected_items, what);
	test_expect(request->soft_cflag == expected_soft, what);
	test_expect(request->hangup == expected_hangup, what);
}

/* Checks a terminal that wants the line as it is. */
static void
test_plain(void)
{
	struct tty_line_request request;

	/* CS8 at 115200 both ways asks for no change. */
	test_make("plain 8N1 115200", CS8 | CREAD | CLOCAL, 115200, 115200, 0, CREAD | CLOCAL, 0, &request);
	test_expect(request.wanted.char_bits == 8, "plain char_bits");
	test_expect(request.wanted.stop_bits == 1, "plain stop_bits");
	test_expect(request.wanted.parity == TTY_LINE_PARITY_NONE, "plain parity");
	test_expect(request.wanted.baud == 115200, "plain baud");
}

/* Checks the stop bits and the parity. */
static void
test_shape(void)
{
	struct tty_line_request request;

	/* Seven bits with even parity changes the size and the parity. */
	test_make("7E", CS7 | PARENB, 115200, 115200, TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_PARITY, 0, 0, &request);
	test_expect(request.wanted.char_bits == 7, "7E char_bits");
	test_expect(request.wanted.parity == TTY_LINE_PARITY_EVEN, "7E parity");

	/* PARODD turns the parity odd. */
	test_make("7O", CS7 | PARENB | PARODD, 115200, 115200, TTY_LINE_ITEM_CHAR_BITS | TTY_LINE_ITEM_PARITY, 0, 0, &request);
	test_expect(request.wanted.parity == TTY_LINE_PARITY_ODD, "7O parity");

	/* PARODD without PARENB leaves the parity off, so nothing changes. */
	test_make("PARODD only", CS8 | PARODD, 115200, 115200, 0, 0, 0, &request);
	test_expect(request.wanted.parity == TTY_LINE_PARITY_NONE, "PARODD only parity");

	/* CSTOPB asks for two stop bits. */
	test_make("2 stop bits", CS8 | CSTOPB, 115200, 115200, TTY_LINE_ITEM_STOP_BITS, 0, 0, &request);
	test_expect(request.wanted.stop_bits == 2, "2 stop bits value");
}

/* Checks that only a single size bit names a character size. */
static void
test_size(void)
{
	struct tty_line_request request;
	struct termios value;
	struct tty_line_settings current;

	/* Two size bits name no size, so no size is asked and the line's stays. */
	test_make("CS7 and CS8", CS7 | CS8, 115200, 115200, 0, 0, 0, &request);
	test_expect(request.wanted.char_bits == 8, "CS7 CS8 keeps the line's size");

	/* No size bit names no size either. */
	test_make("no size", 0, 115200, 115200, 0, 0, 0, &request);
	test_expect(request.wanted.char_bits == 8, "no size keeps the line's size");

	/* Two size bits ask for no change even when one of them is CS8 and the line has 7 bits. */
	memset(&value, 0, sizeof(value));
	value.c_cflag = CS7 | CS8;
	value.c_ispeed = 115200;
	value.c_ospeed = 115200;
	current.char_bits = 7;
	current.stop_bits = 1;
	current.parity = TTY_LINE_PARITY_NONE;
	current.baud = 115200;
	tty_line_request_make(&value, &current, &request);
	test_expect(request.items == 0, "CS7 and CS8 on a 7 bit line asks no change");
	test_expect(request.wanted.char_bits == 7, "CS7 and CS8 on a 7 bit line keeps 7");

	/* CS5 and CS6 are sizes. */
	test_make("CS5", CS5, 115200, 115200, TTY_LINE_ITEM_CHAR_BITS, 0, 0, &request);
	test_expect(request.wanted.char_bits == 5, "CS5 value");
	test_make("CS6", CS6, 115200, 115200, TTY_LINE_ITEM_CHAR_BITS, 0, 0, &request);
	test_expect(request.wanted.char_bits == 6, "CS6 value");
}

/* Checks the speed rules. */
static void
test_speed(void)
{
	struct tty_line_request request;

	/* 9600 both ways is the lowest speed taken. */
	test_make("9600", CS8, 9600, 9600, TTY_LINE_ITEM_BAUD, 0, 0, &request);
	test_expect(request.wanted.baud == 9600, "9600 value");

	/* An input speed of 0 means the output speed. */
	test_make("ispeed 0", CS8, 0, 9600, TTY_LINE_ITEM_BAUD, 0, 0, &request);
	test_expect(request.wanted.baud == 9600, "ispeed 0 value");

	/* Different speeds in and out cannot be taken, and the speed stays. */
	test_make("19200 and 9600", CS8, 19200, 9600, 0, 0, 0, &request);
	test_expect(request.wanted.baud == 115200, "19200 and 9600 keeps the speed");

	/* A speed below 9600 is not taken. */
	test_make("4800", CS8, 4800, 4800, 0, 0, 0, &request);
	test_expect(request.wanted.baud == 115200, "4800 keeps the speed");

	/* B0 hangs the line up and leaves the speed alone. */
	test_make("B0", CS8, B0, B0, 0, 0, 1, &request);
	test_expect(request.wanted.baud == 115200, "B0 keeps the speed");

	/* An output speed of B0 hangs up whatever the input speed. */
	test_make("B0 out", CS8, 9600, B0, 0, 0, 1, &request);
}

/* Checks the modes the line keeps for every terminal. */
static void
test_soft(void)
{
	struct tty_line_request request;

	/* HUPCL is one of the soft modes. */
	test_make("HUPCL", CS8 | HUPCL, 115200, 115200, 0, HUPCL, 0, &request);

	/* All three soft modes are kept together. */
	test_make("all soft", CS8 | CREAD | HUPCL | CLOCAL, 115200, 115200, 0, CREAD | HUPCL | CLOCAL, 0, &request);
}

/* Checks the writing of the line's settings into a terminal. */
static void
test_fill(void)
{
	struct termios value;
	struct tty_line_settings current;

	/* A terminal that had CS8 and PARODD, with other flags set. */
	memset(&value, 0, sizeof(value));
	value.c_iflag = ICRNL;
	value.c_oflag = OPOST;
	value.c_lflag = ECHO;
	value.c_cflag = CS8 | PARODD;
	value.c_ispeed = 1;
	value.c_ospeed = 2;

	/* The line is 7E2 at 9600. */
	current.char_bits = 7;
	current.stop_bits = 2;
	current.parity = TTY_LINE_PARITY_EVEN;
	current.baud = 9600;

	/* Fills the terminal from the line, with HUPCL kept. */
	tty_line_fill_termios(&value, &current, HUPCL, 0);

	/* The size, stops and parity come from the line; CS8 and PARODD are gone. */
	test_expect(value.c_cflag == (CS7 | PARENB | CSTOPB | HUPCL), "fill cflag 7E2");
	test_expect((value.c_cflag & CS8) == 0, "fill clears CS8");
	test_expect((value.c_cflag & PARODD) == 0, "fill clears PARODD");

	/* Both speeds are the line's. */
	test_expect(value.c_ispeed == 9600, "fill ispeed");
	test_expect(value.c_ospeed == 9600, "fill ospeed");

	/* The other flag words are untouched. */
	test_expect(value.c_iflag == ICRNL, "fill c_iflag");
	test_expect(value.c_oflag == OPOST, "fill c_oflag");
	test_expect(value.c_lflag == ECHO, "fill c_lflag");

	/* An odd parity line adds PARENB and PARODD. */
	current.parity = TTY_LINE_PARITY_ODD;
	current.char_bits = 5;
	current.stop_bits = 1;
	tty_line_fill_termios(&value, &current, 0, 0);
	test_expect(value.c_cflag == (CS5 | PARENB | PARODD), "fill cflag 5O1");

	/* A size outside 5 to 8 is shown as 8. */
	current.parity = TTY_LINE_PARITY_NONE;
	current.char_bits = 9;
	tty_line_fill_termios(&value, &current, CREAD | CLOCAL, 0);
	test_expect(value.c_cflag == (CS8 | CREAD | CLOCAL), "fill cflag odd size");

	/* A hungup line shows B0 for both speeds. */
	tty_line_fill_termios(&value, &current, 0, 1);
	test_expect(value.c_ispeed == B0, "fill hungup ispeed");
	test_expect(value.c_ospeed == B0, "fill hungup ospeed");
}

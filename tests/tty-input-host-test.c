/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the terminal's input-queue byte shaping on the host.
 *
 * It checks when a received data byte of 0xff is queued twice (PARMRK
 * without IGNPAR and ISTRIP) and when it is not.  Every expected value is
 * worked out by hand from POSIX.1-2024 XBD 11.2.2.
 *
 * Build and run from the top of the tree:
 *   cc -std=c99 -O2 -Wall -Wextra -Werror -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *      src/kern/tty/tty-input.c tests/tty-input-host-test.c \
 *      -o build/tmp/tty-input-host-test
 *   build/tmp/tty-input-host-test
 */

#include <stdio.h>

#include <uapi/termios.h>

#include "kern/tty/tty-input.h"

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
static void test_data(const char *what, unsigned iflag, uint8_t byte, unsigned expected_count);
static void test_parmrk(void);
static void test_other_flags(void);
static void test_error(const char *what, unsigned iflag, uint8_t byte, enum tty_line_error error, enum tty_input_action expected_action, const uint8_t *expected_bytes, unsigned expected_count);
static void test_break(void);
static void test_parity(void);
static void test_framing(void);
static void test_plain_error(void);

/*
 * Runs every check and reports the outcome.
 */
int
main(
	void)
{
	/* Runs each group of checks. */
	test_parmrk();
	test_other_flags();
	test_break();
	test_parity();
	test_framing();
	test_plain_error();

	/* Reports the failed checks. */
	if (test_failures != 0U) {
		printf("tty-input-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("tty-input-host-test: PASS %u\n", test_checks);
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
 * Shapes one byte and checks the count and the bytes.
 *
 * The first byte is always the data byte; a second, when there is one, is
 * the same byte again.
 */
static void
test_data(
	const char *what,
	unsigned iflag,
	uint8_t byte,
	unsigned expected_count)
{
	uint8_t bytes[TTY_INPUT_BYTES_MAX];
	unsigned count;
	unsigned bytes_match;
	unsigned i;

	/* Shapes the byte under the flags. */
	count = tty_input_data_bytes(iflag, byte, bytes);

	/* Checks how many bytes are queued. */
	test_expect(count == expected_count, what);

	/* Checks that every queued byte is the data byte, when the count was right. */
	bytes_match = 1;
	if (count == expected_count) {
		for (i = 0;
		     i < count;
		     i++) {
			if (bytes[i] != byte)
				bytes_match = 0;
		}
	} else {
		bytes_match = 0;
	}

	/* Reports the bytes check under the same name. */
	test_expect(bytes_match, what);
}

/* Checks the doubling of 0xff under PARMRK. */
static void
test_parmrk(
	void)
{
	/* 0xff is doubled so that it cannot be taken for the start of a mark. */
	test_data("PARMRK 0xff", PARMRK, 0xffU, 2);

	/* Any other byte is queued once. */
	test_data("PARMRK 0x41", PARMRK, 0x41U, 1);
	test_data("PARMRK 0x00", PARMRK, 0x00U, 1);
	test_data("PARMRK 0xfe", PARMRK, 0xfeU, 1);

	/* A byte of 0xff with other flags set is still doubled. */
	test_data("PARMRK with IXON", PARMRK | IXON | ICRNL, 0xffU, 2);
}

/* Checks the flags that leave a byte as it is. */
static void
test_other_flags(
	void)
{
	/* IGNPAR drops errors, so no mark exists to tell 0xff apart from. */
	test_data("PARMRK IGNPAR 0xff", PARMRK | IGNPAR, 0xffU, 1);

	/* ISTRIP leaves no 0xff; one that is passed in anyway is not doubled. */
	test_data("PARMRK ISTRIP 0xff", PARMRK | ISTRIP, 0xffU, 1);

	/* Without PARMRK no byte is doubled. */
	test_data("no flags 0xff", 0, 0xffU, 1);
	test_data("IGNPAR only 0xff", IGNPAR, 0xffU, 1);
}

/*
 * Decides one received error and checks the action, and the bytes when the
 * action queues some.
 */
static void
test_error(
	const char *what,
	unsigned iflag,
	uint8_t byte,
	enum tty_line_error error,
	enum tty_input_action expected_action,
	const uint8_t *expected_bytes,
	unsigned expected_count)
{
	uint8_t bytes[TTY_INPUT_BYTES_MAX];
	unsigned count;
	enum tty_input_action action;
	unsigned bytes_match;
	unsigned i;

	/* Decides what becomes of the byte. */
	count = 99;
	action = tty_input_error_bytes(iflag, byte, error, bytes, &count);

	/* Checks the action and the count. */
	test_expect(action == expected_action, what);
	test_expect(count == expected_count, what);

	/* Checks the queued bytes, when the count was right. */
	bytes_match = 1;
	if (count == expected_count) {
		for (i = 0;
		     i < count;
		     i++) {
			if (bytes[i] != expected_bytes[i])
				bytes_match = 0;
		}
	} else {
		bytes_match = 0;
	}

	/* Checks the bytes. */
	test_expect(bytes_match, what);
}

/* Checks the rules for a break (XBD 11.2.2). */
static void
test_break(void)
{
	static const uint8_t null_byte[] = { 0x00 };
	static const uint8_t mark_null[] = { 0xff, 0x00, 0x00 };

	/* IGNBRK drops the break. */
	test_error("break IGNBRK", IGNBRK, 0, TTY_LINE_ERROR_BREAK, TTY_INPUT_ACTION_DROP, NULL, 0);

	/* BRKINT turns it into an interrupt. */
	test_error("break BRKINT", BRKINT, 0, TTY_LINE_ERROR_BREAK, TTY_INPUT_ACTION_INTERRUPT, NULL, 0);

	/* IGNBRK wins over BRKINT. */
	test_error("break IGNBRK BRKINT", IGNBRK | BRKINT, 0, TTY_LINE_ERROR_BREAK, TTY_INPUT_ACTION_DROP, NULL, 0);

	/* PARMRK queues a mark and a null byte. */
	test_error("break PARMRK", PARMRK, 0, TTY_LINE_ERROR_BREAK, TTY_INPUT_ACTION_LITERAL, mark_null, 3);

	/* Otherwise the reader sees a null byte. */
	test_error("break plain", 0, 0, TTY_LINE_ERROR_BREAK, TTY_INPUT_ACTION_LITERAL, null_byte, 1);
}

/* Checks the rules for a parity error, which are in force only under INPCK. */
static void
test_parity(void)
{
	static const uint8_t null_byte[] = { 0x00 };
	static const uint8_t mark_byte[] = { 0xff, 0x00, 0x41 };

	/* Without INPCK parity is not checked, so the byte is data. */
	test_error("parity no INPCK", 0, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_DATA, NULL, 0);
	test_error("parity no INPCK PARMRK", PARMRK | IGNPAR, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_DATA, NULL, 0);

	/* IGNPAR drops the byte. */
	test_error("parity IGNPAR", INPCK | IGNPAR, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_DROP, NULL, 0);

	/* PARMRK queues a mark and the byte as received. */
	test_error("parity PARMRK", INPCK | PARMRK, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_LITERAL, mark_byte, 3);

	/* ISTRIP does not touch the byte of a mark. */
	test_error("parity PARMRK ISTRIP", INPCK | PARMRK | ISTRIP, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_LITERAL, mark_byte, 3);

	/* Otherwise the reader sees a null byte. */
	test_error("parity plain", INPCK, 0x41, TTY_LINE_ERROR_PARITY, TTY_INPUT_ACTION_LITERAL, null_byte, 1);
}

/* Checks the rules for a framing error, which INPCK does not govern. */
static void
test_framing(void)
{
	static const uint8_t null_byte[] = { 0x00 };
	static const uint8_t mark_byte[] = { 0xff, 0x00, 0x41 };

	/* PARMRK queues a mark without INPCK. */
	test_error("framing PARMRK", PARMRK, 0x41, TTY_LINE_ERROR_FRAMING, TTY_INPUT_ACTION_LITERAL, mark_byte, 3);

	/* IGNPAR drops the byte without INPCK. */
	test_error("framing IGNPAR", IGNPAR, 0x41, TTY_LINE_ERROR_FRAMING, TTY_INPUT_ACTION_DROP, NULL, 0);

	/* Otherwise the reader sees a null byte. */
	test_error("framing plain", 0, 0x41, TTY_LINE_ERROR_FRAMING, TTY_INPUT_ACTION_LITERAL, null_byte, 1);
}

/* Checks that no error and an overrun leave the byte as data. */
static void
test_plain_error(void)
{
	/* No error is data under any flags. */
	test_error("none", INPCK | PARMRK | IGNPAR | BRKINT, 0x41, TTY_LINE_ERROR_NONE, TTY_INPUT_ACTION_DATA, NULL, 0);

	/* An overrun reports no state for this byte, so it is data. */
	test_error("overrun", INPCK | PARMRK | IGNPAR | BRKINT, 0x41, TTY_LINE_ERROR_OVERRUN, TTY_INPUT_ACTION_DATA, NULL, 0);
}

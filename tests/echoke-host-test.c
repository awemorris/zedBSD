/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of what the kill character does to a line and to the echo under
 * ECHOKE, run on the functions of src/kern/tty/tty.c themselves.
 *
 * tty.c cannot be built on the host as a whole.  tests/echoke-host-test.sh
 * cuts out of it the functions that take the line back and echo the wiping
 * (tty_kill_line_locked and what it calls) and the two macros that bound the
 * echo, into a header, and this file includes that header over small stand-ins
 * for the terminal's input queue and the echo buffer.  The values of the
 * flags (ECHO, ECHOE, ECHOK, ECHOCTL, ECHOKE, OPOST, ONLCR) are cut out of
 * include/uapi/termios.h the same way, since that header cannot be included
 * beside the host's own.
 *
 * cc -std=c99 -O1 -Wall -Wextra -Werror -DECHOKE_EXTRACTED=\"path\" \
 *    -DKERN_UAPI_NATIVE -Isrc -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/echoke-host-test.c src/kern/tty/tty-output.c \
 *    src/kern/tty/tty-column.c -o <out> && <out>
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kern/tty/tty-output.h"

/* The stand-ins: the terminal's input queue and the echo of one input byte. */
#define TTY_INPUT_MAX 1024U

struct tty_termios_stub {
	unsigned c_lflag;
	unsigned c_oflag;
};

struct tty {
	struct tty_termios_stub termios;
	unsigned input_head;
	unsigned input_tail;
	unsigned input_used;
	unsigned line_used;
	uint8_t input[TTY_INPUT_MAX];
	struct tty_column line_column;
	unsigned line_shown;
};

/* The macros and functions cut out of tty.c come after TTY_ECHO_MAX is known to the struct. */
#define TTY_ECHO_MAX_FOR_RESULT (256U * 6U + 4U)

struct tty_input_result {
	uint8_t echo[TTY_ECHO_MAX_FOR_RESULT];
	size_t echo_length;
};

#ifndef ECHOKE_EXTRACTED
#error "ECHOKE_EXTRACTED names the header cut out of tty.c"
#endif
#include ECHOKE_EXTRACTED

static unsigned failures;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
			failures++; \
		} \
	} while (0)

/*
 * Puts a line in the queue after some completed lines, with the queue's tail
 * where the caller says, so that the line may wrap around the end of it.
 */
static void
load(struct tty *tty, unsigned lflag, unsigned tail, unsigned completed,
    const uint8_t *text, unsigned length)
{
	unsigned index;

	memset(tty, 0, sizeof(*tty));
	tty->termios.c_lflag = lflag;
	tty->termios.c_oflag = OPOST | ONLCR;
	tty->line_shown = 1;
	tty->input_tail = tail;
	for (index = 0; index < completed; index++)
		tty->input[(tail + index) % TTY_INPUT_MAX] = (uint8_t)'A';
	for (index = 0; index < length; index++)
		tty->input[(tail + completed + index) % TTY_INPUT_MAX] = text[index];
	tty->input_used = completed + length;
	tty->line_used = completed;
	tty->input_head = (tail + tty->input_used) % TTY_INPUT_MAX;
}

/* Whether the echo is exactly the given bytes. */
static int
echo_is(const struct tty_input_result *result, const char *expected, size_t length)
{
	return result->echo_length == length &&
	    memcmp(result->echo, expected, length) == 0;
}

/* Whether the queue holds the completed lines and nothing of the line, with the head where the tail says. */
static int
line_taken_back(const struct tty *tty, unsigned completed)
{
	return tty->input_used == completed &&
	    tty->line_used == completed &&
	    tty->input_head == (tty->input_tail + completed) % TTY_INPUT_MAX;
}

/* Whether the echo is the rubbing out of exactly these columns. */
static int
echo_wipes(const struct tty_input_result *result, unsigned columns)
{
	unsigned index;

	if (result->echo_length != columns * 3U)
		return 0;
	for (index = 0; index < columns; index++) {
		if (memcmp(result->echo + index * 3U, "\b \b", 3) != 0)
			return 0;
	}

	return 1;
}

/* (a) Each column of an ordinary line is wiped, and the line goes. */
static void
test_ordinary_line(void)
{
	static const uint8_t text[] = { 'a', 'b', 'c' };
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOKE, 10U, 0, text, 3);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\b \b\b \b\b \b", 9));
	CHECK(line_taken_back(&tty, 0));
}

/* (b) Completed lines before the line stay, and a line that wraps round the queue's end is wiped whole. */
static void
test_completed_lines_stay(void)
{
	static const uint8_t text[] = { 'x', 'y' };
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOKE, TTY_INPUT_MAX - 3U, 4, text, 2);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\b \b\b \b", 6));
	CHECK(line_taken_back(&tty, 4));
	CHECK(tty.input[(tty.input_tail + 3U) % TTY_INPUT_MAX] == 'A');
}

/* (c) A control byte echoed as two columns is wiped from both, and one echoed as it is from none. */
static void
test_control_byte(void)
{
	static const uint8_t text[] = { 0x01 };
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOKE | ECHOCTL, 0, 0, text, 1);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\b \b\b \b", 6));
	CHECK(line_taken_back(&tty, 0));

	/* Without ECHOCTL it was sent as it is, which takes no column. */
	load(&tty, ECHO | ECHOKE, 0, 0, text, 1);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 0);
	CHECK(line_taken_back(&tty, 0));
}

/* (d) A tab is wiped from all its columns, and a wide character from two. */
static void
test_tab_and_multibyte(void)
{
	static const uint8_t tab[] = { '\t' };
	static const uint8_t multibyte[] = { 0xe3, 0x81, 0x82 };
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOKE | ECHOCTL, 0, 0, tab, 1);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_wipes(&result, 8));

	load(&tty, ECHO | ECHOKE | ECHOCTL, 0, 0, multibyte, 3);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_wipes(&result, 2));
	CHECK(line_taken_back(&tty, 0));

	/* A line the screen does not show as typed is killed as ECHOK says. */
	load(&tty, ECHO | ECHOKE | ECHOK, 0, 0, multibyte, 3);
	tty.line_shown = 0;
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\n", 1));
	CHECK(line_taken_back(&tty, 0));
}

/* (e) Without ECHOKE the line goes with a new line under ECHOK, and with nothing otherwise. */
static void
test_without_echoke(void)
{
	static const uint8_t text[] = { 'a', 'b' };
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOK, 0, 0, text, 2);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\n", 1));
	CHECK(line_taken_back(&tty, 0));

	load(&tty, ECHO, 0, 0, text, 2);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 0);
	CHECK(line_taken_back(&tty, 0));

	/* ECHOKE does nothing when the terminal does not echo: nothing is wiped, and ECHOK acts as it did. */
	load(&tty, ECHOKE, 0, 0, text, 2);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 0);
	CHECK(line_taken_back(&tty, 0));
	load(&tty, ECHOKE | ECHOK, 0, 0, text, 2);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\n", 1));
	CHECK(line_taken_back(&tty, 0));
}

/* (f) The most columns the echo can hold are wiped whole; a line of more is killed as ECHOK says. */
static void
test_bound(void)
{
	static uint8_t text[400];
	struct tty tty;
	struct tty_input_result result;
	unsigned index;

	CHECK(TTY_ECHO_RUBOUT_MAX == 512U);
	CHECK(TTY_ECHO_MAX == TTY_ECHO_MAX_FOR_RESULT);

	/* 256 control bytes, two columns each, fill the echo to its reserve. */
	for (index = 0; index < 256U; index++)
		text[index] = 0x01;
	load(&tty, ECHO | ECHOKE | ECHOCTL, 5U, 3, text, 256);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 256U * 6U);
	CHECK(result.echo_length <= TTY_ECHO_MAX - 4U);
	CHECK(line_taken_back(&tty, 3));

	/* One more is too many to wipe: the line goes with a new line instead. */
	for (index = 0; index < 257U; index++)
		text[index] = 0x01;
	load(&tty, ECHO | ECHOKE | ECHOCTL | ECHOK, 5U, 3, text, 257);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(echo_is(&result, "\n", 1));
	CHECK(line_taken_back(&tty, 3));

	/* And without ECHOK it goes with nothing. */
	load(&tty, ECHO | ECHOKE | ECHOCTL, 5U, 3, text, 257);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 0);
	CHECK(line_taken_back(&tty, 3));
}

/* (g) An empty line wipes nothing and keeps what was completed. */
static void
test_empty_line(void)
{
	struct tty tty;
	struct tty_input_result result;

	load(&tty, ECHO | ECHOKE, 7U, 4, NULL, 0);
	memset(&result, 0, sizeof(result));
	tty_kill_line_locked(&tty, &result);
	CHECK(result.echo_length == 0);
	CHECK(line_taken_back(&tty, 4));
}

int
main(void)
{
	test_ordinary_line();
	test_completed_lines_stay();
	test_control_byte();
	test_tab_and_multibyte();
	test_without_echoke();
	test_bound();
	test_empty_line();

	if (failures != 0) {
		printf("echoke-host-test: %u failure(s)\n", failures);
		return 1;
	}
	printf("echoke-host-test: ok\n");
	return 0;
}

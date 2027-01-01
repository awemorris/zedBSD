/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what a control character typed at a login leaves on the screen.
 *
 * The local modes getty sets and the kernel's functions that echo a byte and
 * its erasure are included as they are built (the script beside this file
 * cuts them out).  The echo is drawn on one row of a small screen.  After
 * each byte typed or erased the row must show the line as it stands, and
 * nothing else.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <uapi/termios.h>

#include "kern/tty/tty-output.h"

#define ROW_COLUMNS	64U
#define TTY_INPUT_MAX	64U

/* The local modes getty gives a line. */
struct termios_modes {
	unsigned c_lflag;
	unsigned c_oflag;
};

/* The terminal, with the fields the functions under test use. */
struct tty {
	struct termios_modes termios;
	uint8_t input[TTY_INPUT_MAX];
	unsigned input_head;
	unsigned input_tail;
	unsigned input_used;
	unsigned line_used;
	struct tty_column output_column;
	struct tty_column line_column;
	unsigned line_shown;
};

/* The echo of one byte. */
struct tty_input_result {
	uint8_t echo[256U * 6U + 4U];
	size_t echo_length;
};

static void tty_echo_append(struct tty_input_result *result, uint8_t byte);

#include EXTRACTED

/* The row, blank where nothing is written, and its cursor. */
static char row[ROW_COLUMNS + 1U];
static unsigned column;
static unsigned failures;

/* Draws an echo on the row; a byte the screen gives no meaning leaves a mark no line has. */
static void
draw(
	const struct tty_input_result *result)
{
	size_t index;
	uint8_t byte;

	for (index = 0; index < result->echo_length; index++) {
		byte = result->echo[index];
		if (byte == '\b') {
			if (column != 0)
				column--;
		} else if (column < ROW_COLUMNS) {
			row[column] = (char)byte;
			if (byte < 0x20U || byte > 0x7eU)
				row[column] = '#';
			column++;
		}
	}
}

/* Types text, takes back the last bytes of it, and compares the row and the cursor. */
static void
type(
	struct tty *tty,
	const char *text,
	size_t erased,
	const char *expected)
{
	struct tty_input_result result;
	unsigned before;
	size_t length;
	size_t index;
	int differs;

	/* A blank row, then the echo of every byte. */
	memset(row, ' ', ROW_COLUMNS);
	column = 0;

	/* An empty line that begins at the start of the row. */
	tty->input_head = 0;
	tty->input_tail = 0;
	tty->input_used = 0;
	tty->line_used = 0;
	memset(&tty->line_column, 0, sizeof(tty->line_column));
	tty->line_shown = 1;

	length = strlen(text);
	for (index = 0; index < length; index++) {
		tty->input[tty->input_head] = (uint8_t)text[index];
		tty->input_head++;
		tty->input_used++;
		memset(&result, 0, sizeof(result));
		tty_echo_character(tty, &result, (uint8_t)text[index]);
		draw(&result);
	}

	/* The erase character, once for each character taken back. */
	for (index = 0; index < erased; index++) {
		memset(&result, 0, sizeof(result));
		before = tty_edit_column(tty);
		tty_edit_remove_character_locked(tty);
		tty_edit_show_taken_back_locked(tty, &result, before);
		draw(&result);
	}

	/* The row holds the line, blanks after it, and the cursor at its end. */
	differs = strncmp(row, expected, strlen(expected));
	for (index = strlen(expected); index < ROW_COLUMNS; index++) {
		if (row[index] != ' ')
			differs = 1;
	}
	if (differs != 0 || column != strlen(expected)) {
		printf("row \"%.20s\" cursor %u, expected \"%s\"\n", row, column, expected);
		failures++;
	}
}

int
main(
	void)
{
	struct termios_modes attributes;
	struct tty tty;

	/* The modes are the ones getty sets. */
	memset(&tty, 0, sizeof(tty));
	memset(&attributes, 0, sizeof(attributes));
	GETTY_LOCAL_MODES
	tty.termios = attributes;
	tty.termios.c_oflag = OPOST | ONLCR;

	/* Ctrl+Backspace is text of the line: it shows, and erasing goes back over all of it. */
	type(&tty, "root", 0, "root");
	type(&tty, "root", 1, "roo");
	type(&tty, "roo\b", 0, "roo^H");
	type(&tty, "roo\b", 1, "roo");
	type(&tty, "roo\b", 2, "ro");

	/* The bytes of an arrow key do not move the cursor over the screen. */
	type(&tty, "ro\033[A", 0, "ro^[[A");
	type(&tty, "ro\033[A", 3, "ro");
	type(&tty, "ro\f", 1, "ro");

	/* Reports the outcome. */
	if (failures != 0U) {
		printf("getty-control-echo: FAIL (%u)\n", failures);
		return 1;
	}
	printf("getty-control-echo: ok\n");
	return 0;
}

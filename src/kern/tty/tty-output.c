/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output processing of a terminal.
 *
 * A byte a program writes passes through the output flags before it is
 * sent: a newline can become a carriage return and a newline, a tab can
 * become spaces, and a character that moves the cursor can ask for a
 * delay.  The terminal's column is kept so that a tab, a backspace and a
 * carriage return at column 0 can be told what they do.
 *
 * A delay is either a time to wait (the caller keeps it) or, under OFILL,
 * fill characters that take the time on the line.
 */

#include <uapi/termios.h>

#include "tty-output.h"

/* The character sent as a fill, without OFDEL. */
#define TTY_OUTPUT_FILL_NUL 0x00U

/* The character sent as a fill under OFDEL. */
#define TTY_OUTPUT_FILL_DEL 0x7fU

/* The cursor stops of a tab, the distance between two of them. */
#define TTY_OUTPUT_TAB_WIDTH 8U

/*
 * The kind of cursor movement a delay belongs to.
 *
 * Each kind has its own field in the output flags (NLDLY, CRDLY, TABDLY,
 * BSDLY, VTDLY, FFDLY).
 */
enum tty_output_kind {
	TTY_OUTPUT_KIND_NEWLINE,
	TTY_OUTPUT_KIND_RETURN,
	TTY_OUTPUT_KIND_TAB,
	TTY_OUTPUT_KIND_BACKSPACE,
	TTY_OUTPUT_KIND_VTAB,
	TTY_OUTPUT_KIND_FORMFEED
};

static void tty_output_delay(unsigned oflag, enum tty_output_kind kind, unsigned column, struct tty_output_step *step);
static void tty_output_delay_newline(unsigned oflag, unsigned *milliseconds, unsigned *fill_count);
static void tty_output_delay_return(unsigned oflag, unsigned column, unsigned *milliseconds, unsigned *fill_count);
static void tty_output_delay_tab(unsigned oflag, unsigned column, unsigned *milliseconds, unsigned *fill_count);
static void tty_output_append(struct tty_output_step *step, uint8_t byte);
static void tty_output_newline(unsigned oflag, struct tty_column *column, struct tty_output_step *step);
static void tty_output_return(unsigned oflag, struct tty_column *column, struct tty_output_step *step);
static void tty_output_tab(unsigned oflag, struct tty_column *column, struct tty_output_step *step);

/*
 * Processes one byte under the output flags.
 *
 * The bytes the terminal is sent, the column after them and the delay they
 * ask for are left in the step and the column.
 */
void
tty_output_process(
	unsigned oflag,
	struct tty_column *column,
	uint8_t byte,
	struct tty_output_step *step)
{
	unsigned before;

	/* Starts a step that sends nothing and waits for nothing. */
	step->length = 0;
	step->delay_milliseconds = 0;

	/* Without OPOST the byte passes as it is and the column is not kept. */
	if ((oflag & OPOST) == 0) {
		tty_output_append(step, byte);
		return;
	}

	/* Counts the byte into the characters; a printing one takes its columns here. */
	tty_column_advance(column, byte);

	/* The column before the byte decides the tab, the backspace and some delays. */
	before = column->column;

	/* Applies the rule of the byte; a byte with no rule is sent as it is. */
	switch (byte) {
	case '\n':
		tty_output_newline(oflag, column, step);
		break;
	case '\r':
		tty_output_return(oflag, column, step);
		break;
	case '\t':
		tty_output_tab(oflag, column, step);
		break;
	case '\b':
		/* A backspace moves the cursor back one column unless it is at the edge. */
		tty_output_append(step, byte);
		if (before != 0)
			column->column = before - 1U;

		/* A backspace asks for the delay of its own type. */
		tty_output_delay(oflag, TTY_OUTPUT_KIND_BACKSPACE, before, step);
		break;
	case '\v':
		/* A vertical tab moves down and leaves the column as it is. */
		tty_output_append(step, byte);
		tty_output_delay(oflag, TTY_OUTPUT_KIND_VTAB, before, step);
		break;
	case '\f':
		/* A form feed moves to a new page and leaves the column as it is. */
		tty_output_append(step, byte);
		tty_output_delay(oflag, TTY_OUTPUT_KIND_FORMFEED, before, step);
		break;
	default:
		/*
		 * A printing character has already taken its columns, and the
		 * other control characters do not move the cursor.
		 */
		tty_output_append(step, byte);
		break;
	}
}

/* Adds a byte to the bytes a step sends. */
static void
tty_output_append(
	struct tty_output_step *step,
	uint8_t byte)
{
	/* The caller sizes a step so that it always has room. */
	if (step->length >= TTY_OUTPUT_STEP_MAX)
		return;

	/* Stores the byte after the ones already in the step. */
	step->bytes[step->length] = byte;
	step->length++;
}

/* Processes a newline: ONLCR adds a carriage return, ONLRET returns the column. */
static void
tty_output_newline(
	unsigned oflag,
	struct tty_column *column,
	struct tty_output_step *step)
{
	unsigned before;
	enum tty_output_kind kind;

	/* The column before the newline decides the delay of a carriage return. */
	before = column->column;

	/* A newline sent as a carriage return and a newline. */
	if ((oflag & ONLCR) != 0)
		tty_output_append(step, '\r');

	/* The newline itself is always sent. */
	tty_output_append(step, '\n');

	/* ONLCR and ONLRET both leave the cursor at the start of the line. */
	if ((oflag & (ONLCR | ONLRET)) != 0)
		column->column = 0;

	/* The delay follows the carriage return when the newline returns the cursor. */
	kind = TTY_OUTPUT_KIND_NEWLINE;
	if ((oflag & ONLRET) != 0)
		kind = TTY_OUTPUT_KIND_RETURN;

	/* Asks for the delay of the kind of movement the newline made. */
	tty_output_delay(oflag, kind, before, step);
}

/* Processes a carriage return: ONOCR drops it at column 0, OCRNL makes it a newline. */
static void
tty_output_return(
	unsigned oflag,
	struct tty_column *column,
	struct tty_output_step *step)
{
	unsigned before;
	enum tty_output_kind kind;

	/* The column before the carriage return decides ONOCR and the delay. */
	before = column->column;

	/* No carriage return is sent at column 0 under ONOCR. */
	if ((oflag & ONOCR) != 0 && before == 0)
		return;

	/* Under OCRNL the carriage return is sent as a newline. */
	if ((oflag & OCRNL) != 0) {
		tty_output_append(step, '\n');

		/* The newline returns the cursor only under ONLRET. */
		kind = TTY_OUTPUT_KIND_NEWLINE;
		if ((oflag & ONLRET) != 0) {
			column->column = 0;
			kind = TTY_OUTPUT_KIND_RETURN;
		}

		/* Asks for the delay of the kind of movement the newline made. */
		tty_output_delay(oflag, kind, before, step);
		return;
	}

	/* A carriage return sent as it is returns the cursor. */
	tty_output_append(step, '\r');
	column->column = 0;
	tty_output_delay(oflag, TTY_OUTPUT_KIND_RETURN, before, step);
}

/* Processes a tab: TAB3 expands it to spaces, otherwise it moves to the next stop. */
static void
tty_output_tab(
	unsigned oflag,
	struct tty_column *column,
	struct tty_output_step *step)
{
	unsigned before;
	unsigned spaces;
	unsigned i;

	/* The column before the tab decides how far it goes and its delay. */
	before = column->column;

	/* Under TAB3 the tab is spaces up to the next stop and asks for no delay. */
	if ((oflag & TABDLY) == TAB3) {
		spaces = TTY_OUTPUT_TAB_WIDTH - before % TTY_OUTPUT_TAB_WIDTH;

		/* Sends each space. */
		for (i = 0;
		     i < spaces;
		     i++)
			tty_output_append(step, ' ');

		/* The spaces carry the cursor to the stop. */
		column->column = before + spaces;
		return;
	}

	/* A tab sent as it is moves the cursor to the next stop. */
	tty_output_append(step, '\t');
	column->column = (before | (TTY_OUTPUT_TAB_WIDTH - 1U)) + 1U;
	tty_output_delay(oflag, TTY_OUTPUT_KIND_TAB, before, step);
}

/*
 * Gives the delay a movement of the cursor asks for.
 *
 * Under OFILL the delay is sent as fill characters after the bytes of the
 * step; otherwise it is left in the step as a time for the caller to wait.
 * A field of zero (NL0, CR0, ...) asks for no delay.
 */
static void
tty_output_delay(
	unsigned oflag,
	enum tty_output_kind kind,
	unsigned column,
	struct tty_output_step *step)
{
	unsigned milliseconds;
	unsigned fill_count;
	unsigned i;
	uint8_t fill;

	/* Looks up the time and the fill count of the type the flags select. */
	milliseconds = 0;
	fill_count = 0;
	switch (kind) {
	case TTY_OUTPUT_KIND_NEWLINE:
		tty_output_delay_newline(oflag, &milliseconds, &fill_count);
		break;
	case TTY_OUTPUT_KIND_RETURN:
		tty_output_delay_return(oflag, column, &milliseconds, &fill_count);
		break;
	case TTY_OUTPUT_KIND_TAB:
		tty_output_delay_tab(oflag, column, &milliseconds, &fill_count);
		break;
	case TTY_OUTPUT_KIND_BACKSPACE:
		/* BS1 is the only backspace delay. */
		if ((oflag & BSDLY) == BS1) {
			milliseconds = 50;
			fill_count = 1;
		}

		break;
	case TTY_OUTPUT_KIND_VTAB:
		/* VT1 is the only vertical tab delay. */
		if ((oflag & VTDLY) == VT1) {
			milliseconds = 2000;
			fill_count = 2;
		}

		break;
	case TTY_OUTPUT_KIND_FORMFEED:
		/* FF1 is the only form feed delay. */
		if ((oflag & FFDLY) == FF1) {
			milliseconds = 2000;
			fill_count = 2;
		}

		break;
	default:
		break;
	}

	/* A field of zero asks for no delay. */
	if (milliseconds == 0)
		return;

	/* Without OFILL the caller keeps the time. */
	if ((oflag & OFILL) == 0) {
		step->delay_milliseconds = milliseconds;
		return;
	}

	/* Under OFILL fill characters take the time on the line; OFDEL makes them DEL. */
	fill = TTY_OUTPUT_FILL_NUL;
	if ((oflag & OFDEL) != 0)
		fill = TTY_OUTPUT_FILL_DEL;

	/* Sends the fill characters. */
	for (i = 0;
	     i < fill_count;
	     i++)
		tty_output_append(step, fill);
}

/* Gives the delay NL1 asks for. */
static void
tty_output_delay_newline(
	unsigned oflag,
	unsigned *milliseconds,
	unsigned *fill_count)
{
	/* NL1 is the only newline delay. */
	if ((oflag & NLDLY) != NL1)
		return;

	/* NL1 holds the line for 100 ms or two fill characters. */
	*milliseconds = 100;
	*fill_count = 2;
}

/*
 * Gives the delay a carriage return asks for.
 *
 * CR1 grows with the column the cursor is returned from, to a limit of
 * 150 milliseconds: the further right the cursor, the longer its way back.
 */
static void
tty_output_delay_return(
	unsigned oflag,
	unsigned column,
	unsigned *milliseconds,
	unsigned *fill_count)
{
	unsigned selected;

	/* Takes the type the flags select; CR1 takes longer from a column further right. */
	selected = oflag & CRDLY;
	if (selected == CR1) {
		*milliseconds = 150;
		if (column < 100U)
			*milliseconds = 50U + column;

		/* CR1's fill is two characters whatever the column. */
		*fill_count = 2;
	} else if (selected == CR2) {
		*milliseconds = 100;
		*fill_count = 4;
	} else if (selected == CR3) {
		*milliseconds = 150;
		*fill_count = 6;
	}
}

/*
 * Gives the delay a tab asks for.
 *
 * TAB1 grows with the column the tab starts from, to a limit of 100
 * milliseconds.
 */
static void
tty_output_delay_tab(
	unsigned oflag,
	unsigned column,
	unsigned *milliseconds,
	unsigned *fill_count)
{
	unsigned selected;

	/* Takes the type the flags select; TAB1 takes longer from a column further right. */
	selected = oflag & TABDLY;
	if (selected == TAB1) {
		*milliseconds = 100;
		if (column < 160U)
			*milliseconds = 5U * (column / TTY_OUTPUT_TAB_WIDTH + 1U);

		/* TAB1's fill is two characters whatever the column. */
		*fill_count = 2;
	} else if (selected == TAB2) {
		*milliseconds = 100;
		*fill_count = 2;
	}
}

/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs the commands of the more command: reads the keys and moves the
 * screen over the files.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* What the commands of one file end with. */
#define MORE_RESULT_NEXT 0	/* go on to the next file */
#define MORE_RESULT_QUIT 1	/* end the command */

/* The keys that are named by a control character. */
#define MORE_KEY_CTRL_B 0x02
#define MORE_KEY_CTRL_D 0x04
#define MORE_KEY_CTRL_F 0x06
#define MORE_KEY_CTRL_L 0x0c
#define MORE_KEY_CTRL_U 0x15

static int more_session(struct more_state *state);
static int more_is_continue_key(int key);
static int more_command(struct more_state *state, int key, unsigned long count, int have_count);
static int more_command_colon(struct more_state *state);
static int more_command_zed(struct more_state *state);
static unsigned more_half_rows(struct more_state *state);
static int more_forward_place(struct more_state *state, size_t rows, struct more_place *place);
static int more_back_place(struct more_state *state, size_t rows, struct more_place *place);
static void more_last_screen(struct more_state *state, struct more_place *place);
static void more_line_place(struct more_state *state, unsigned long line, struct more_place *place);
static void more_move(struct more_state *state, struct more_place place, int how);
static int more_finished(struct more_state *state);
static size_t more_count_rows(int have_count, unsigned long count, size_t fallback);
static unsigned long more_count_line(int have_count, unsigned long count);

/*
 * Shows each file in turn.  Gives 0 when it ran to the end, and leaves the
 * status of the command in the state.
 */
int
more_run(
	struct more_state *state)
{
	const char *operand;
	int error;
	int result;
	int stop;

	/* Shows the files one after another until the last, or until a command or a signal ends it. */
	for (state->operand_index = 0;
	     state->operand_index < state->operand_count;
	     state->operand_index++) {
		/* Opens the file, going on to the next when it cannot be read. */
		operand = state->operands[state->operand_index];
		error = more_file_open(&state->file, operand, state->options->squeeze);
		if (error != 0) {
			errno = error;
			command_error("more", operand);
			state->exit_status = 1;
			continue;
		}

		/* Remembers that a file is open while it is shown. */
		state->file_open = 1;

		/* Lets the person read the file. */
		result = more_session(state);
		more_file_close(&state->file);
		state->file_open = 0;
		if (result == MORE_RESULT_QUIT)
			break;

		/* A signal that stops the command ends the loop over the files. */
		stop = more_stop_signal();
		if (stop != 0)
			break;
	}

	/* Succeeded: the files are shown. */
	return 0;
}

/*
 * Shows one file and reads commands until the person goes on or quits.
 */
static int
more_session(
	struct more_state *state)
{
	struct more_place place;
	unsigned long count;
	int have_count;
	int key;
	int last;
	int result;
	int error;
	int at_end;
	int continues;

	/* Starts at the first row, or at the line a +N option named for the first file. */
	state->top.line = 0;
	state->top.row = 0;
	state->cache_valid = 0;
	if (state->operand_index == 0 && state->options->start_line > 0) {
		more_line_place(state, state->options->start_line - 1UL, &place);
		state->top = place;
	}

	/* Tells whether this is the last file. */
	last = (state->operand_index == state->operand_count - 1);

	/* Reads enough of the file for the first screen. */
	error = more_file_need(&state->file, 0);
	if (error != 0) {
		errno = error;
		command_error("more", state->file.name);
		state->exit_status = 1;
		return MORE_RESULT_NEXT;
	}

	/* Writes the first screen. */
	state->clean = 1;
	more_show(state, state->top, MORE_SHOW_REDRAW);

	/* The last file ends at once with -e, without a prompt or a wait. */
	at_end = more_at_end(state);
	if (last && state->options->exit_at_end && at_end)
		return MORE_RESULT_QUIT;

	/* Writes the prompt for the first screen. */
	more_prompt(state);

	/* Reads commands, each with an optional count before it. */
	for (;;) {
		key = more_key_read(state);
		if (key == MORE_KEY_NONE)
			return MORE_RESULT_QUIT;

		/* Collects the digits of a count; they are not shown. */
		count = 0;
		have_count = 0;
		while (key >= '0' && key <= '9') {
			count = count * 10UL + (unsigned long)(key - '0');
			if (count > MORE_COUNT_MAX)
				count = MORE_COUNT_MAX;

			/* A digit makes a count. */
			have_count = 1;
			key = more_key_read(state);
			if (key == MORE_KEY_NONE)
				return MORE_RESULT_QUIT;
		}

		/* A count of zero is no count. */
		if (count == 0)
			have_count = 0;

		/* At the end of a file, a command that goes on moves to the next file, and any command ends the last one. */
		at_end = more_at_end(state);
		if (at_end) {
			continues = more_is_continue_key(key);
			if (continues)
				return MORE_RESULT_NEXT;

			/* Any other command at the end of the last file ends the command. */
			if (last)
				return MORE_RESULT_QUIT;
		}

		/* Runs the command. */
		result = more_command(state, key, count, have_count);
		if (result == MORE_RESULT_QUIT)
			return MORE_RESULT_QUIT;

		/* With -e the last file ends as soon as its last row is written. */
		at_end = more_at_end(state);
		if (last && state->options->exit_at_end && at_end)
			return MORE_RESULT_QUIT;
	}
}

/*
 * Tells whether a key goes on to the next file when the end of a file is
 * shown: the keys that move forward.
 */
static int
more_is_continue_key(
	int key)
{
	/* The keys of the forward commands. */
	switch (key) {
	case 'f':
	case MORE_KEY_CTRL_F:
	case ' ':
	case 'j':
	case '\n':
	case '\r':
	case 'd':
	case MORE_KEY_CTRL_D:
	case 's':
		return 1;
	default:
		break;
	}

	/* Succeeded: the key does not go on. */
	return 0;
}

/*
 * Runs one command.  Gives MORE_RESULT_QUIT to end the command.
 */
static int
more_command(
	struct more_state *state,
	int key,
	unsigned long count,
	int have_count)
{
	struct more_place place;
	size_t rows;
	size_t body;
	int moved;
	int status;

	/* The number of rows a screen shows. */
	body = state->screen.body;

	/* Runs the command the key names. */
	switch (key) {
	case 'f':
	case MORE_KEY_CTRL_F:
		/* Forward a screen, or count rows; a large count writes only the last screen. */
		rows = more_count_rows(have_count, count, body);
		moved = more_forward_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_AUTO);
		break;
	case 'b':
	case MORE_KEY_CTRL_B:
		/* Back a screen, or count rows; a large count writes only the last screen. */
		rows = more_count_rows(have_count, count, body);
		moved = more_back_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_AUTO);
		break;
	case ' ':
		/* Forward a screen, or count rows, writing every row passed over. */
		rows = more_count_rows(have_count, count, body);
		moved = more_forward_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_ALL);
		break;
	case 'j':
	case '\n':
	case '\r':
		/* Forward a row, or count rows. */
		rows = more_count_rows(have_count, count, 1U);
		moved = more_forward_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_ALL);
		break;
	case 'k':
		/* Back a row, or count rows. */
		rows = more_count_rows(have_count, count, 1U);
		moved = more_back_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_ALL);
		break;
	case 'd':
	case MORE_KEY_CTRL_D:
		/* Forward half a screen; a count is how many rows, and is kept for the next d and u. */
		if (have_count) {
			state->half = (unsigned)count;
			state->half_set = 1;
		}

		/* Moves forward half a screen, or as far as the count says. */
		moved = more_forward_place(state, more_half_rows(state), &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_ALL);
		break;
	case 'u':
	case MORE_KEY_CTRL_U:
		/* Back half a screen; a count is how many rows, and is kept for the next d and u. */
		if (have_count) {
			state->half = (unsigned)count;
			state->half_set = 1;
		}

		/* Moves back half a screen, or as far as the count says. */
		moved = more_back_place(state, more_half_rows(state), &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_ALL);
		break;
	case 's':
		/* Skips count rows past the screen, or one row. */
		rows = body + more_count_rows(have_count, count, 1U);
		moved = more_forward_place(state, rows, &place);
		if (!moved) {
			more_bell(state);
			break;
		}

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_AUTO);
		break;
	case 'g':
		/* Goes to a line, the first when there is no count. */
		more_line_place(state, more_count_line(have_count, count), &place);
		more_move(state, place, MORE_SHOW_AUTO);
		break;
	case 'G':
		/* Goes to a line when there is a count, else to the last screen. */
		if (have_count)
			more_line_place(state, count - 1UL, &place);
		else
			more_last_screen(state, &place);

		/* Moves the screen to the new first row. */
		more_move(state, place, MORE_SHOW_AUTO);
		break;
	case 'r':
	case MORE_KEY_CTRL_L:
		/* Draws the screen again. */
		more_move(state, state->top, MORE_SHOW_REDRAW);
		break;
	case 'R':
		/* Reads the file again, then draws the screen again. */
		more_file_reload(&state->file);
		state->cache_valid = 0;
		more_line_place(state, state->top.line, &place);
		more_move(state, place, MORE_SHOW_REDRAW);
		break;
	case 'q':
		/* Quits. */
		return MORE_RESULT_QUIT;
	case ':':
		/* A colon starts a command of two keys. */
		status = more_command_colon(state);
		return status;
	case 'Z':
		/* A Z starts a command of two keys. */
		status = more_command_zed(state);
		return status;
	default:
		/* A key that is no command rings the bell and leaves the screen. */
		more_bell(state);
		break;
	}

	/* Succeeded: the command is done. */
	return MORE_RESULT_NEXT;
}

/*
 * Runs the command that starts with a colon: only :q for now.
 */
static int
more_command_colon(
	struct more_state *state)
{
	int key;

	/* Reads the key after the colon. */
	key = more_key_read(state);
	if (key == MORE_KEY_NONE)
		return MORE_RESULT_QUIT;

	/* :q quits. */
	if (key == 'q')
		return MORE_RESULT_QUIT;

	/* Any other key is not a command. */
	more_bell(state);

	/* Succeeded: nothing more to do. */
	return MORE_RESULT_NEXT;
}

/*
 * Runs the command that starts with Z: ZZ quits.
 */
static int
more_command_zed(
	struct more_state *state)
{
	int key;

	/* Reads the key after the Z. */
	key = more_key_read(state);
	if (key == MORE_KEY_NONE)
		return MORE_RESULT_QUIT;

	/* ZZ quits. */
	if (key == 'Z')
		return MORE_RESULT_QUIT;

	/* Any other key is not a command. */
	more_bell(state);

	/* Succeeded: nothing more to do. */
	return MORE_RESULT_NEXT;
}

/*
 * Gives how many rows d and u move: what a count last set, else half a
 * screen, and at least one row.
 */
static unsigned
more_half_rows(
	struct more_state *state)
{
	unsigned rows;

	/* A count given to d or u stays until another is given. */
	if (state->half_set)
		return state->half;

	/* Half a screen, and never nothing. */
	rows = state->screen.body / 2U;
	if (rows < 1U)
		rows = 1U;

	/* Succeeded: reports the rows. */
	return rows;
}

/*
 * Finds the first row of the screen that is some rows forward, keeping the
 * screen full: near the end it stops at the last screen.  Gives zero when
 * the screen cannot move.
 */
static int
more_forward_place(
	struct more_state *state,
	size_t rows,
	struct more_place *place)
{
	struct more_place bottom;
	size_t moved;
	size_t body;

	/* Moves forward from the first row. */
	body = state->screen.body;
	*place = state->top;
	more_place_forward(state, place, rows);

	/* A screen that would end short of full is moved back to be full. */
	bottom = *place;
	moved = more_place_forward(state, &bottom, body - 1U);
	if (moved < body - 1U)
		more_place_back(state, place, body - 1U - moved);

	/* The screen moved when its first row is another one. */
	if (place->line == state->top.line && place->row == state->top.row)
		return 0;

	/* Succeeded: the screen can move. */
	return 1;
}

/*
 * Finds the first row of the screen that is some rows back.  Gives zero
 * when the screen is already at the start.
 */
static int
more_back_place(
	struct more_state *state,
	size_t rows,
	struct more_place *place)
{
	size_t moved;

	/* Moves back from the first row. */
	*place = state->top;
	moved = more_place_back(state, place, rows);
	if (moved == 0)
		return 0;

	/* Succeeded: the screen can move. */
	return 1;
}

/*
 * Finds the first row of the last screen of the file.
 */
static void
more_last_screen(
	struct more_state *state,
	struct more_place *place)
{
	size_t rows;

	/* Reads the whole file, to find its end. */
	more_file_need(&state->file, SIZE_MAX);
	if (state->file.lines == 0) {
		place->line = 0;
		place->row = 0;
		return;
	}

	/* The last row of the last line, then back up a screen. */
	place->line = state->file.lines - 1U;
	rows = more_line_rows(state, place->line);
	if (rows == 0)
		rows = 1;

	/* The place is the last row of the line. */
	place->row = rows - 1U;
	more_place_back(state, place, state->screen.body - 1U);
}

/*
 * Finds the first row of a line of the file, counted from 0.  A line past
 * the end is the last line.
 */
static void
more_line_place(
	struct more_state *state,
	unsigned long line,
	struct more_place *place)
{
	/* Reads as far as the line, to know whether it is there. */
	more_file_need(&state->file, (size_t)line);
	place->row = 0;
	place->line = (size_t)line;

	/* A line beyond the end is the last one; an empty file has only the first. */
	if (place->line >= state->file.lines) {
		if (state->file.lines == 0)
			place->line = 0;
		else
			place->line = state->file.lines - 1U;
	}
}

/*
 * Moves the screen to a new first row and writes the prompt under it.
 */
static void
more_move(
	struct more_state *state,
	struct more_place place,
	int how)
{
	int finished;

	/* Writes the rows that changed. */
	more_show(state, place, how);

	/* The last file ends at once with -e, so no prompt is written for it. */
	finished = more_finished(state);
	if (finished)
		return;

	/* Writes the prompt. */
	more_prompt(state);
}

/*
 * Tells whether the screen shows the end of the last file with -e, where
 * the command ends without a prompt.
 */
static int
more_finished(
	struct more_state *state)
{
	int at_end;

	/* Only the last file ends this way, and only with -e. */
	if (!state->options->exit_at_end)
		return 0;

	/* Only the last file ends this way. */
	if (state->operand_index != state->operand_count - 1)
		return 0;

	/* It ends when the screen shows the end of the file. */
	at_end = more_at_end(state);
	if (at_end)
		return 1;

	/* Succeeded: it does not end yet. */
	return 0;
}

/*
 * Gives the count a command was given, or what it does without one.
 */
static size_t
more_count_rows(
	int have_count,
	unsigned long count,
	size_t fallback)
{
	/* A command without a count does what it does by default. */
	if (!have_count)
		return fallback;

	/* Succeeded: reports the count. */
	return (size_t)count;
}

/*
 * Gives the line a g or G command goes to, counted from 0: the line of the
 * count, or the first line without one.
 */
static unsigned long
more_count_line(
	int have_count,
	unsigned long count)
{
	/* Without a count the first line is meant. */
	if (!have_count)
		return 0UL;

	/* Succeeded: lines are counted from 1 by the person and from 0 here. */
	return count - 1UL;
}

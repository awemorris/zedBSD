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
#define MORE_RESULT_CONTINUE 2	/* the file is shown and commands are read */

/* The keys that are named by a control character. */
#define MORE_KEY_CTRL_B 0x02
#define MORE_KEY_CTRL_D 0x04
#define MORE_KEY_CTRL_F 0x06
#define MORE_KEY_CTRL_G 0x07
#define MORE_KEY_CTRL_L 0x0c
#define MORE_KEY_CTRL_U 0x15

static int more_session(struct more_state *state);
static int more_start(struct more_state *state);
static int more_run_commands(struct more_state *state, int *failed, size_t *failed_at);
static int more_queue_commands(struct more_state *state);
static int more_command_colon(struct more_state *state, unsigned long count, int have_count);
static int more_command_zed(struct more_state *state);
static int more_is_large_move(struct more_state *state, struct more_place from, struct more_place to);
static void more_note_move(struct more_state *state, struct more_place from, struct more_place to);
static unsigned more_half_rows(struct more_state *state);
static int more_forward_place(struct more_state *state, size_t rows, struct more_place *place);
static int more_back_place(struct more_state *state, size_t rows, struct more_place *place);
static void more_last_screen(struct more_state *state, struct more_place *place);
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

		/* Remembers that a file is open while it is shown, and which name it was opened by. */
		state->file_open = 1;
		more_note_file(state, operand);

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

	/* Frees what the searches kept. */
	more_search_free(state);

	/* Succeeded: the files are shown. */
	return 0;
}

/*
 * Gives the next key: one that was taken back after the help, else one of
 * the -p command being run, else one typed on the terminal.  Gives
 * MORE_KEY_END at the end of the text of a -p command.
 */
int
more_key_next(
	struct more_state *state)
{
	int key;

	/* Keys taken back after the help come first. */
	if (state->replay_at < state->replay_length) {
		key = (int)state->replay[state->replay_at];
		state->replay_at++;
		return key;
	}

	/* The text of a -p command is read until it ends. */
	if (state->queue_active) {
		if (state->queue[state->queue_at] == '\0')
			return MORE_KEY_END;

		/* Takes the next byte of the text. */
		key = (int)(unsigned char)state->queue[state->queue_at];
		state->queue_at++;
		return key;
	}

	/* Succeeded: the key is read from the terminal. */
	return more_key_read(state);
}

/*
 * Remembers which name the file shown was opened by, and the name of the
 * file it replaces, for :e # to go back to.
 */
void
more_note_file(
	struct more_state *state,
	const char *operand)
{
	int same;
	int is_stdin;

	/* The file left is the previous one, unless it is the file that is shown again. */
	if (state->current_operand != NULL) {
		same = (strcmp(state->current_operand, operand) == 0);
		if (!same) {
			snprintf(state->previous_name, sizeof(state->previous_name), "%s", state->current_operand);
			state->previous_name_set = 1;
		}
	}

	/* Remembers the name of the file now shown. */
	state->current_operand = operand;

	/* The standard input can be read as a file only once. */
	is_stdin = (strcmp(operand, "-") == 0);
	if (is_stdin)
		state->stdin_used = 1;
}

/*
 * Shows one file and reads commands until the person goes on or quits.
 */
static int
more_session(
	struct more_state *state)
{
	unsigned long count;
	int have_count;
	int key;
	int last;
	int result;
	int at_end;
	int continues;

	/* Writes the first screen of the file. */
	result = more_start(state);
	if (result != MORE_RESULT_CONTINUE)
		return result;

	/* Reads commands, each with an optional count before it. */
	for (;;) {
		key = more_key_next(state);
		if (key == MORE_KEY_NONE)
			return MORE_RESULT_QUIT;

		/* A message that took the place of the prompt goes away with the next key. */
		if (state->message_shown) {
			state->message_shown = 0;
			more_prompt(state);
		}

		/* Collects the digits of a count; they are not shown. */
		count = 0;
		have_count = 0;
		while (key >= '0' && key <= '9') {
			count = count * 10UL + (unsigned long)(key - '0');
			if (count > MORE_COUNT_MAX)
				count = MORE_COUNT_MAX;

			/* A digit makes a count. */
			have_count = 1;
			key = more_key_next(state);
			if (key == MORE_KEY_NONE)
				return MORE_RESULT_QUIT;
		}

		/* A count of zero is no count. */
		if (count == 0)
			have_count = 0;

		/* The last file is the one that ends the command. */
		last = (state->operand_index == state->operand_count - 1);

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
		if (result == MORE_CMD_QUIT)
			return MORE_RESULT_QUIT;

		/* A command that showed another file starts it. */
		if (result == MORE_CMD_FILE) {
			result = more_start(state);
			if (result != MORE_RESULT_CONTINUE)
				return result;

			continue;
		}

		/* With -e the last file ends as soon as its last row is written. */
		last = (state->operand_index == state->operand_count - 1);
		at_end = more_at_end(state);
		if (last && state->options->exit_at_end && at_end)
			return MORE_RESULT_QUIT;
	}
}

/*
 * Writes the first screen of the file that is shown: from the line the +N
 * option names, after the -p commands, and with the prompt under it.  Gives
 * MORE_RESULT_CONTINUE when commands are to be read.
 */
static int
more_start(
	struct more_state *state)
{
	struct more_place place;
	size_t switches;
	size_t failed_at;
	int failed;
	int error;
	int result;
	int last;
	int at_end;
	char text[MORE_NAME_MAX + 64];

	/* Runs the -p commands of each file that is switched to by them, but not forever. */
	failed = 0;
	failed_at = 0;
	for (switches = 0; ; switches++) {
		/* A new file has no marks and no large move to go back from, and starts at the first row. */
		more_marks_clear(state);
		state->top.line = 0;
		state->top.row = 0;
		state->previous = state->top;
		state->cache_valid = 0;
		state->message_shown = 0;

		/* Starts at the line a +N option named, for the first file only. */
		if (state->operand_index == 0 && !state->plus_done && state->options->start_line > 0) {
			more_line_place(state, state->options->start_line - 1UL, &place);
			state->top = place;
		}

		/* The +N option is used for the first file shown, and for no other. */
		state->plus_done = 1;

		/* Reads enough of the file for the first screen. */
		error = more_file_need(&state->file, 0);
		if (error != 0) {
			errno = error;
			command_error("more", state->file.name);
			state->exit_status = 1;
			return MORE_RESULT_NEXT;
		}

		/* The first screen has not been written yet. */
		state->clean = 1;

		/* Runs the -p commands as if typed after the first screen, writing nothing. */
		result = MORE_CMD_DONE;
		if (state->options->command_count > 0)
			result = more_run_commands(state, &failed, &failed_at);

		/* A command that quits ends the command. */
		if (result == MORE_CMD_QUIT)
			return MORE_RESULT_QUIT;

		/* A command that switched to another file starts that file instead. */
		if (result == MORE_CMD_FILE && switches + 1U < MORE_SWITCH_MAX)
			continue;

		/* Succeeded: the first screen can be written. */
		break;
	}

	/* Writes the first screen, once. */
	more_show(state, state->top, MORE_SHOW_REDRAW);

	/* The last file ends at once with -e, without a prompt or a wait. */
	last = (state->operand_index == state->operand_count - 1);
	at_end = more_at_end(state);
	if (last && state->options->exit_at_end && at_end)
		return MORE_RESULT_QUIT;

	/* A -p command that failed is told in place of the prompt. */
	if (failed) {
		snprintf(text, sizeof(text), "more: -p command failed: %s", state->options->commands[failed_at]);
		more_report(state, text);
		return MORE_RESULT_CONTINUE;
	}

	/* Writes the prompt for the first screen. */
	more_prompt(state);

	/* Succeeded: commands are read next. */
	return MORE_RESULT_CONTINUE;
}

/*
 * Runs the -p commands one after the other, writing nothing.  Gives what the
 * last command asked, and tells whether one failed and which.
 */
static int
more_run_commands(
	struct more_state *state,
	int *failed,
	size_t *failed_at)
{
	size_t index;
	int result;

	/* Nothing has failed yet. */
	*failed = 0;
	result = MORE_CMD_DONE;
	state->quiet = 1;

	/* Runs each command text as if its keys were typed. */
	for (index = 0; index < state->options->command_count; index++) {
		state->failed = 0;
		state->queue = state->options->commands[index];
		state->queue_at = 0;
		state->queue_active = 1;
		result = more_queue_commands(state);
		state->queue_active = 0;

		/* A command that quits or shows another file ends the rest. */
		if (result != MORE_CMD_DONE)
			break;

		/* The first failure ends the rest for this file. */
		if (state->failed) {
			*failed = 1;
			*failed_at = index;
			break;
		}
	}

	/* The commands are over; what is done from here is shown. */
	state->quiet = 0;
	state->failed = 0;
	state->queue_active = 0;

	/* Succeeded: reports what the last command asked. */
	return result;
}

/*
 * Runs the commands of the text of one -p option, each with an optional
 * count.  A text that ends after a count is a move to that line.
 */
static int
more_queue_commands(
	struct more_state *state)
{
	struct more_place place;
	unsigned long count;
	int have_count;
	int key;
	int result;

	/* Reads the commands until the text is used up or one fails. */
	for (;;) {
		key = more_key_next(state);
		if (key == MORE_KEY_END || key == MORE_KEY_NONE)
			return MORE_CMD_DONE;

		/* Collects the digits of a count. */
		count = 0;
		have_count = 0;
		while (key >= '0' && key <= '9') {
			count = count * 10UL + (unsigned long)(key - '0');
			if (count > MORE_COUNT_MAX)
				count = MORE_COUNT_MAX;

			/* A digit makes a count. */
			have_count = 1;
			key = more_key_next(state);
		}

		/* A count of zero is no count. */
		if (count == 0)
			have_count = 0;

		/* A count with no command after it names the line that is to be the current position. */
		if (key == MORE_KEY_END) {
			if (have_count) {
				more_line_place(state, count - 1UL, &place);
				more_current_place(state, place.line, &place);
				more_move(state, place, MORE_SHOW_AUTO);
			}

			/* The text is used up. */
			return MORE_CMD_DONE;
		}

		/* Runs the command. */
		result = more_command(state, key, count, have_count);
		if (result != MORE_CMD_DONE)
			return result;

		/* A command that failed ends the text. */
		if (state->failed)
			return MORE_CMD_DONE;
	}
}

/*
 * Tells whether a key goes on to the next file when the end of a file is
 * shown: the keys that move forward.
 */
int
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
 * Runs one command.  Gives MORE_CMD_QUIT to end the command, and
 * MORE_CMD_FILE when another file is now shown.
 */
int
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
			more_ring(state);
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
		return MORE_CMD_QUIT;
	case '/':
	case '?':
		/* Searches for a pattern that is typed. */
		status = more_search_command(state, key, count, have_count);
		return status;
	case 'n':
		/* Repeats the last search. */
		status = more_search_repeat(state, 0, count, have_count);
		return status;
	case 'N':
		/* Repeats the last search the other way. */
		status = more_search_repeat(state, 1, count, have_count);
		return status;
	case 'm':
		/* Marks the current position with a letter. */
		status = more_mark_set(state);
		return status;
	case '\'':
		/* Goes to a mark, or back to where the last large move came from. */
		status = more_mark_return(state);
		return status;
	case '=':
	case MORE_KEY_CTRL_G:
		/* Tells where in the file the screen is. */
		status = more_position_report(state);
		return status;
	case 'v':
		/* Edits the file. */
		status = more_edit_file(state);
		return status;
	case 'h':
		/* Shows the summary of the commands. */
		status = more_help(state);
		return status;
	case ':':
		/* A colon starts a command of two keys. */
		status = more_command_colon(state, count, have_count);
		return status;
	case 'Z':
		/* A Z starts a command of two keys. */
		status = more_command_zed(state);
		return status;
	default:
		/* A key that is no command rings the bell and leaves the screen. */
		more_ring(state);
		break;
	}

	/* Succeeded: the command is done. */
	return MORE_CMD_DONE;
}

/*
 * Runs the command that starts with a colon: :q, :e, :n, :p and :t.
 */
static int
more_command_colon(
	struct more_state *state,
	unsigned long count,
	int have_count)
{
	int key;
	int status;

	/* Reads the key after the colon. */
	key = more_key_next(state);
	if (key == MORE_KEY_NONE)
		return MORE_CMD_QUIT;

	/* :q quits. */
	if (key == 'q')
		return MORE_CMD_QUIT;

	/* A key that is not there, or that names a command that changes the file, does nothing in the help. */
	if (state->in_help && (key == 'e' || key == 'n' || key == 'p' || key == 't')) {
		more_ring(state);
		return MORE_CMD_DONE;
	}

	/* :e examines a file. */
	if (key == 'e') {
		status = more_examine_command(state);
		return status;
	}

	/* :n examines the next file. */
	if (key == 'n') {
		status = more_examine_step(state, 1, count, have_count);
		return status;
	}

	/* :p examines the previous file. */
	if (key == 'p') {
		status = more_examine_step(state, 0, count, have_count);
		return status;
	}

	/* :t goes to a tag. */
	if (key == 't') {
		status = more_tag_command(state);
		return status;
	}

	/* Any other key is not a command. */
	more_ring(state);

	/* Succeeded: nothing more to do. */
	return MORE_CMD_DONE;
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
	key = more_key_next(state);
	if (key == MORE_KEY_NONE)
		return MORE_CMD_QUIT;

	/* ZZ quits. */
	if (key == 'Z')
		return MORE_CMD_QUIT;

	/* Any other key is not a command. */
	more_ring(state);

	/* Succeeded: nothing more to do. */
	return MORE_CMD_DONE;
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
void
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
 * Moves the screen to a new first row and writes the prompt under it.  A
 * move of more than a screenful is remembered, for '' to go back to.  While
 * the -p commands run only the first row changes, and nothing is written.
 */
void
more_move(
	struct more_state *state,
	struct more_place place,
	int how)
{
	struct more_place old_top;
	struct more_place old_previous;
	int finished;

	/* The first row before the move. */
	old_top = state->top;

	/* Run quietly, a move only sets the first row of the screen that is written at the end. */
	if (state->quiet) {
		more_note_move(state, old_top, place);
		state->top = place;
		return;
	}

	/* Writes the rows that changed; the screen code keeps a place of its own, which the large move rule below replaces. */
	old_previous = state->previous;
	more_show(state, place, how);
	state->previous = old_previous;

	/* Remembers where a large move came from. */
	more_note_move(state, old_top, place);

	/* The last file ends at once with -e, so no prompt is written for it. */
	finished = more_finished(state);
	if (finished)
		return;

	/* Writes the prompt. */
	more_prompt(state);
}

/*
 * Tells whether the screen moves by more than a screenful between two first
 * rows.
 */
static int
more_is_large_move(
	struct more_state *state,
	struct more_place from,
	struct more_place to)
{
	struct more_place low;
	struct more_place high;
	int forward;

	/* The same row is no move. */
	if (from.line == to.line && from.row == to.row)
		return 0;

	/* Walks from the earlier place toward the later. */
	forward = (from.line < to.line || (from.line == to.line && from.row < to.row));
	if (forward) {
		low = from;
		high = to;
	} else {
		low = to;
		high = from;
	}

	/* A screenful of rows from the earlier place covers the later one when the move is not large. */
	more_place_forward(state, &low, state->screen.body);
	if (high.line < low.line)
		return 0;

	/* On the same line, a row that is not after it is covered too. */
	if (high.line == low.line && high.row <= low.row)
		return 0;

	/* Succeeded: the later place is further than a screenful. */
	return 1;
}

/*
 * Remembers the first row before a move when the move is large.
 */
static void
more_note_move(
	struct more_state *state,
	struct more_place from,
	struct more_place to)
{
	int large;

	/* Only a move of more than a screenful counts. */
	large = more_is_large_move(state, from, to);
	if (!large)
		return;

	/* The place the move came from is where '' goes back to. */
	state->previous = from;
	state->previous_valid = 1;
}

/*
 * Rings the bell, or, when the -p commands run, notes that one failed.
 */
void
more_ring(
	struct more_state *state)
{
	/* Run quietly, a command that cannot be done is a command that failed. */
	if (state->quiet) {
		state->failed = 1;
		return;
	}

	/* Rings the bell on the terminal commands are read from. */
	more_bell(state);
}

/*
 * Writes a message on the last row in place of the prompt, until the next
 * key.  When the -p commands run, the command only fails.
 */
void
more_report(
	struct more_state *state,
	const char *text)
{
	/* Run quietly, nothing is written, and the command failed. */
	if (state->quiet) {
		state->failed = 1;
		return;
	}

	/* Writes the message where the prompt is. */
	more_inform(state, text);
}

/*
 * Writes a message on the last row in place of the prompt, until the next
 * key.  When the -p commands run, nothing is written.
 */
void
more_inform(
	struct more_state *state,
	const char *text)
{
	size_t length;
	size_t limit;

	/* Run quietly, nothing is written. */
	if (state->quiet)
		return;

	/* A message wider than the screen would wrap, so it is cut to fit. */
	length = strlen(text);
	limit = state->screen.columns - 1U;
	if (length > limit) {
		length = limit;
		while (length > 0 && (((unsigned char)text[length]) & 0xc0U) == 0x80U)
			length--;
	}

	/* Clears the last row and writes the message there. */
	command_write_all(state->screen.input, "\r\033[K", 4);
	command_write_all(state->screen.input, text, length);
	state->prompt_shown = 1;
	state->message_shown = 1;
}

/*
 * Gives the file line of the current position: the line on the third row of
 * the screen, or the first line on the first screen and on a screen of fewer
 * than three rows, or the last line on the last screen.
 */
size_t
more_current_line(
	struct more_state *state)
{
	struct more_place place;
	size_t body;
	int at_end;

	/* A screen of fewer than three rows has the first row. */
	body = state->screen.body;
	place = state->top;
	if (body < 3U)
		return place.line;

	/* The first screen has the first row. */
	if (place.line == 0 && place.row == 0)
		return 0;

	/* The last screen has the last row. */
	at_end = more_at_end(state);
	if (at_end) {
		more_place_forward(state, &place, body - 1U);
		return place.line;
	}

	/* Any other screen has the third row. */
	more_place_forward(state, &place, 2U);

	/* Succeeded: reports the line of the third row. */
	return place.line;
}

/*
 * Finds the first row of the screen that has a line of the file as its
 * current position, so that the line is on the third row where the screen
 * has room for that, and the screen is full.
 */
void
more_current_place(
	struct more_state *state,
	size_t line,
	struct more_place *place)
{
	struct more_place bottom;
	size_t moved;
	size_t body;

	/* A line past the end is the last line. */
	more_line_place(state, (unsigned long)line, place);

	/* The line goes on the third row, when the screen has three rows. */
	body = state->screen.body;
	if (body >= 3U)
		more_place_back(state, place, 2U);

	/* A screen that would end short of full is moved back to be full. */
	bottom = *place;
	moved = more_place_forward(state, &bottom, body - 1U);
	if (moved < body - 1U)
		more_place_back(state, place, body - 1U - moved);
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

	/* The help is not a file that ends the command. */
	if (state->in_help)
		return 0;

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

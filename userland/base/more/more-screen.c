/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws the screen of the more command and reads its keys from the terminal.
 */

#include "userland/base/more/more.h"
#include "userland/base/common/command.h"
#include "userland/base/common/pager.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* The rows and columns a terminal is taken to have when it does not say. */
#define MORE_DEFAULT_ROWS 24U
#define MORE_DEFAULT_COLUMNS 80U

/* The size the text of one run of drawn bytes may reach before it is written. */
#define MORE_RUN_MAX 512U

/* The largest size, in rows or columns, a variable may name. */
#define MORE_SIZE_MAX 65535L

/*
 * Bytes of one row waiting to be written, so that a row costs a few writes
 * and not one for each character.
 */
struct more_run {
	unsigned char bytes[MORE_RUN_MAX];
	size_t length;
	unsigned drawn_attributes;
};

/*
 * The signal that asks the command to stop, 0 when none has.  It is set by
 * the handler and read by the code that waits for keys and for input.
 */
static volatile sig_atomic_t more_stop_flag;

/* Set when the terminal's size may have changed. */
static volatile sig_atomic_t more_winch_flag;

/* Set when the command has been continued after a stop, so the screen must be drawn again. */
static volatile sig_atomic_t more_cont_flag;

/*
 * The terminal the signal handlers put back when the command stops, and the
 * mode it is put in when the command goes on.  Filled when the terminal is
 * opened and kept until the command ends.
 */
static int more_tty_fd = -1;
static int more_tty_active;
static struct termios more_tty_saved;
static struct termios more_tty_raw;

static void more_stop_handler(int signo);
static void more_winch_handler(int signo);
static void more_cont_handler(int signo);
static void more_tstp_handler(int signo);
static int more_env_size(const char *name, unsigned *value);
static int more_write_out(const void *data, size_t length);
static int more_write_tty(struct more_state *state, const void *data, size_t length);
static int more_run_flush(struct more_run *run);
static int more_run_put(struct more_run *run, const void *data, size_t length);
static int more_line_walk(struct more_state *state, size_t line, size_t want_row, int draw, size_t *rows);
static int more_place_before(struct more_place first, struct more_place second);
static size_t more_distance(struct more_state *state, struct more_place from, struct more_place to, size_t limit);
static int more_row_exists(struct more_state *state, struct more_place place);
static int more_write_rows(struct more_state *state, struct more_place first, size_t count);
static int more_poll(struct more_state *state);
static int more_percent(struct more_state *state);
static unsigned char more_control_letter(unsigned char key);
static void more_walk_put(struct more_run *run, unsigned char key, unsigned attributes, unsigned spaces, const unsigned char *mark, const unsigned char *bytes, size_t used);

/*
 * Opens the terminal commands are read from and puts it in the mode that
 * delivers each key at once.  Gives 0, or -1 when no terminal can be read.
 */
int
more_screen_open(
	struct more_state *state)
{
	int flags;
	int mode;
	int descriptor;
	int status;
	int stderr_is_tty;
	struct termios raw;

	/* Takes the standard error as the source of commands when it is a terminal that can be read. */
	descriptor = -1;
	stderr_is_tty = isatty(STDERR_FILENO);
	if (stderr_is_tty) {
		flags = fcntl(STDERR_FILENO, F_GETFL);
		if (flags >= 0) {
			mode = flags & O_ACCMODE;
			if (mode == O_RDWR || mode == O_RDONLY)
				descriptor = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
		}
	}

	/* Otherwise takes the controlling terminal. */
	if (descriptor < 0)
		descriptor = open("/dev/tty", O_RDWR | O_CLOEXEC);

	/* A terminal that cannot be opened is an error. */
	if (descriptor < 0)
		return -1;

	/* Remembers the mode the terminal has, to put it back at the end. */
	status = tcgetattr(descriptor, &state->screen.saved);
	if (status != 0) {
		close(descriptor);
		return -1;
	}

	/*
	 * Turns off line editing and echo so each key arrives alone.  Signal
	 * keys stay on, so that the interrupt key still interrupts.
	 */
	raw = state->screen.saved;
	raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON);
	raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	status = tcsetattr(descriptor, TCSANOW, &raw);
	if (status != 0) {
		close(descriptor);
		return -1;
	}

	/* Gives the handlers what they need to put the terminal back. */
	state->screen.input = descriptor;
	state->screen.active = 1;
	more_tty_fd = descriptor;
	more_tty_saved = state->screen.saved;
	more_tty_raw = raw;
	more_tty_active = 1;

	/* Finds the size of the screen. */
	more_screen_measure(state);

	/* Succeeded: commands are read from the terminal. */
	return 0;
}

/*
 * Puts the terminal back as it was and closes it.
 */
void
more_screen_close(
	struct more_state *state)
{
	/* Nothing was opened. */
	if (state->screen.input < 0)
		return;

	/* Puts the mode back before anything else can be written. */
	more_tty_active = 0;
	if (state->screen.active)
		tcsetattr(state->screen.input, TCSANOW, &state->screen.saved);

	/* The mode is back. */
	state->screen.active = 0;

	/* Closes the terminal. */
	close(state->screen.input);
	state->screen.input = -1;
	more_tty_fd = -1;
}

/*
 * Finds the size of the screen.  The rows come from -n, else LINES, else
 * the terminal, else 24; the columns from COLUMNS, else the terminal, else
 * 80.  Gives nonzero when the size changed.
 */
int
more_screen_measure(
	struct more_state *state)
{
	struct winsize size;
	unsigned rows;
	unsigned columns;
	unsigned value;
	unsigned physical_rows;
	int status;
	int changed;

	/* Starts from what the terminal reports, or the default. */
	rows = MORE_DEFAULT_ROWS;
	columns = MORE_DEFAULT_COLUMNS;
	physical_rows = 0;
	status = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
	if (status == 0) {
		if (size.ws_row != 0) {
			rows = size.ws_row;
			physical_rows = size.ws_row;
		}

		/* Takes the columns the terminal reports. */
		if (size.ws_col != 0)
			columns = size.ws_col;
	}

	/* The environment, and for the rows the option, take precedence over the terminal. */
	status = more_env_size("LINES", &value);
	if (status != 0) {
		rows = value;
		state->screen.fixed_rows = 1;
	}

	/* -n gives the rows over everything else. */
	if (state->options->lines != 0) {
		rows = (unsigned)state->options->lines;
		state->screen.fixed_rows = 1;
	}

	/* COLUMNS gives the columns. */
	status = more_env_size("COLUMNS", &value);
	if (status != 0) {
		columns = value;
		state->screen.fixed_columns = 1;
	}

	/* A screen needs at least a row of text and a row for the prompt, and two columns for a character and its mark. */
	if (rows < 2U)
		rows = 2U;

	/* The columns have room for a character and its mark. */
	if (columns < 2U)
		columns = 2U;

	/* Tells whether the size is another one than before. */
	changed = 0;
	if (rows != state->screen.rows || columns != state->screen.columns)
		changed = 1;

	/* Takes the new size. */
	state->screen.rows = rows;
	state->screen.columns = columns;
	state->screen.body = rows - 1U;

	/*
	 * The terminal scrolls only when a newline is written on its own last
	 * row, which is the prompt's row only when the screen is as tall as the
	 * terminal.  A shorter screen (-n, LINES) is drawn again instead.
	 */
	state->screen.scrollable = 1;
	if (physical_rows != 0 && physical_rows != rows)
		state->screen.scrollable = 0;

	/* What was counted for the old width does not hold. */
	if (changed)
		state->cache_valid = 0;

	/* Succeeded: reports whether the size changed. */
	return changed;
}

/*
 * Sets the handlers of the signals the command reacts to.  None of them
 * restarts a read, so a signal ends the wait for a key.
 */
void
more_signals_install(void)
{
	struct sigaction action;

	/* A signal that ends the command is noted and ends the wait for a key. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = more_stop_handler;
	sigemptyset(&action.sa_mask);
	sigaction(SIGINT, &action, NULL);
	sigaction(SIGTERM, &action, NULL);
	sigaction(SIGHUP, &action, NULL);

	/* A change of the terminal's size is noted for the next wait for a key. */
#ifdef SIGWINCH
	action.sa_handler = more_winch_handler;
	sigaction(SIGWINCH, &action, NULL);
#endif

	/* A continue after a stop is noted, so the screen is drawn again. */
	action.sa_handler = more_cont_handler;
	sigaction(SIGCONT, &action, NULL);

	/* A stop puts the terminal back before the command stops. */
	action.sa_handler = more_tstp_handler;
	sigaction(SIGTSTP, &action, NULL);
}

/*
 * Tells which signal asked the command to stop, 0 for none.
 */
int
more_stop_signal(void)
{
	/* Succeeded: reports the signal noted by the handler. */
	return (int)more_stop_flag;
}

/*
 * Waits for a key and gives it.  A change of the terminal's size or a
 * continue after a stop is handled first, by drawing the screen again.
 * Gives MORE_KEY_NONE when the input ends or a signal stops the command.
 */
int
more_key_read(
	struct more_state *state)
{
	unsigned char key;
	ssize_t got;
	int redraw;

	/* Reads one byte at a time, going round for signals that only need a redraw. */
	for (;;) {
		/* A signal that stops the command ends the wait. */
		if (more_stop_flag != 0)
			return MORE_KEY_NONE;

		/* Draws the screen again when the terminal changed under it. */
		redraw = more_poll(state);
		if (redraw != 0) {
			more_show(state, state->top, MORE_SHOW_REDRAW);
			more_prompt(state);
		}

		/* Waits for the next byte from the terminal. */
		got = read(state->screen.input, &key, 1);
		if (got == 1)
			return (int)key;

		/* A signal that interrupts the wait goes round again. */
		if (got < 0 && errno == EINTR)
			continue;

		/* The input ended or failed. */
		return MORE_KEY_NONE;
	}
}

/*
 * Counts the rows a line takes on the screen when it is folded at the
 * width of the screen.  A line that is not in the file takes none.
 */
size_t
more_line_rows(
	struct more_state *state,
	size_t line)
{
	size_t rows;
	int error;

	/* Gives the answer remembered for the line asked for last. */
	if (state->cache_valid && state->cache_line == line)
		return state->cache_rows;

	/* Reads far enough to know whether the line is there. */
	error = more_file_need(&state->file, line);
	if (error != 0)
		return 0;

	/* A line past the end of the file is not there. */
	if (line >= state->file.lines)
		return 0;

	/* Counts the rows by folding the line without drawing it. */
	rows = 1;
	error = more_line_walk(state, line, 0, 0, &rows);
	if (error != 0)
		rows = 1;

	/* Remembers the answer, for the rows of a long line are asked about one at a time. */
	state->cache_line = line;
	state->cache_rows = rows;
	state->cache_valid = 1;

	/* Succeeded: reports the number of rows. */
	return rows;
}

/*
 * Writes one row of the screen, ending with a clear to the end of the row
 * and a newline.
 */
int
more_draw_row(
	struct more_state *state,
	struct more_place place)
{
	size_t rows;
	int error;

	/* Folds the line, writing the characters of the row asked for. */
	error = more_line_walk(state, place.line, place.row, 1, &rows);
	if (error != 0)
		return -1;

	/* Succeeded: the row is written. */
	return 0;
}

/*
 * Moves a place forward by a number of screen rows, stopping at the end of
 * the file.  Gives how many rows it moved.
 */
size_t
more_place_forward(
	struct more_state *state,
	struct more_place *place,
	size_t count)
{
	size_t moved;
	size_t rows;
	size_t next_rows;

	/* Steps a row at a time, to the next line when this one is used up. */
	moved = 0;
	while (moved < count) {
		rows = more_line_rows(state, place->line);
		if (rows == 0)
			break;

		/* Moves within the line while it has rows left. */
		if (place->row + 1U < rows) {
			place->row++;
			moved++;
			continue;
		}

		/* The next line has to exist for the place to move into it. */
		next_rows = more_line_rows(state, place->line + 1U);
		if (next_rows == 0)
			break;

		/* Moves into the next line. */
		place->line++;
		place->row = 0;
		moved++;
	}

	/* Succeeded: reports how far the place moved. */
	return moved;
}

/*
 * Moves a place back by a number of screen rows, stopping at the start of
 * the file.  Gives how many rows it moved.
 */
size_t
more_place_back(
	struct more_state *state,
	struct more_place *place,
	size_t count)
{
	size_t moved;
	size_t rows;

	/* Steps a row at a time, into the last row of the line before when this one is used up. */
	moved = 0;
	while (moved < count) {
		if (place->row > 0) {
			place->row--;
			moved++;
			continue;
		}

		/* Moves into the line before when this one is used up. */
		if (place->line == 0)
			break;

		/* Goes to the line before. */
		place->line--;
		rows = more_line_rows(state, place->line);
		if (rows == 0)
			rows = 1;

		/* The place is the last row of that line. */
		place->row = rows - 1U;
		moved++;
	}

	/* Succeeded: reports how far the place moved. */
	return moved;
}

/*
 * Tells whether the screen shows the last row of the file.
 */
int
more_at_end(
	struct more_state *state)
{
	struct more_place place;
	size_t moved;

	/* The screen is at the end when no row follows its last one. */
	place = state->top;
	moved = more_place_forward(state, &place, state->screen.body);
	if (moved < state->screen.body)
		return 1;

	/* Succeeded: more of the file follows. */
	return 0;
}

/*
 * Brings the screen to show the file from a new first row.
 *
 * When the old and the new screen share rows, the terminal is scrolled and
 * only the rows that are new are written; otherwise the whole screen is
 * written.  The prompt is left for the caller.
 */
int
more_show(
	struct more_state *state,
	struct more_place new_top,
	int how)
{
	struct more_place old_top;
	struct more_place place;
	size_t distance;
	size_t limit;
	size_t moved;
	size_t row;
	int first;
	int forward;
	int scroll;
	int ended;
	int status;
	int moved_forward;
	int moved_back;
	char sequence[32];
	int length;

	/* Decides between scrolling and writing the whole screen. */
	old_top = state->top;
	first = state->clean;
	scroll = 0;
	forward = 0;
	distance = 0;
	if (!first && how != MORE_SHOW_REDRAW && !state->options->clear && state->screen.scrollable) {
		forward = more_place_before(old_top, new_top);
		if (forward) {
			limit = state->screen.body - 1U;
			if (how == MORE_SHOW_ALL)
				limit = SIZE_MAX;

			/* Counts the rows the screen moves forward. */
			distance = more_distance(state, old_top, new_top, limit);
		} else {
			distance = more_distance(state, new_top, old_top, state->screen.body - 1U);
		}

		/* A move of at least one row, within the limit, can be scrolled. */
		if (distance != SIZE_MAX && distance > 0)
			scroll = 1;
	}

	/* A large move leaves the place it came from, so a command can go back to it. */
	if (!first && how != MORE_SHOW_REDRAW && !scroll) {
		moved_forward = more_place_before(old_top, new_top);
		moved_back = more_place_before(new_top, old_top);
		if (moved_forward || moved_back)
			state->previous = old_top;
	}

	/* Forward: the rows after the old screen are written below it, and the terminal scrolls. */
	if (scroll && forward) {
		status = more_write_tty(state, "\r\033[K", 4);
		if (status != 0)
			return -1;

		/* The rows that follow the old screen are the ones to write. */
		place = old_top;
		moved = more_place_forward(state, &place, state->screen.body);
		if (moved == state->screen.body) {
			status = more_write_rows(state, place, distance);
			if (status != 0)
				return -1;
		} else {
			/* The file ended inside the old screen: the new rows are blank. */
			for (row = 0; row < distance; row++) {
				status = more_write_out("\033[K\n", 4);
				if (status != 0)
					return -1;
			}
		}

		/* The screen now starts at the new row. */
		state->top = new_top;
		state->clean = 0;

		/* Succeeded: the screen has been scrolled forward. */
		return 0;
	}

	/* Backward: the terminal is scrolled down from the top, and the new rows are written there. */
	if (scroll) {
		status = more_write_out("\033[H", 3);
		if (status != 0)
			return -1;

		/* Scrolls the screen down from its top. */
		for (row = 0; row < distance; row++) {
			status = more_write_out("\033M", 2);
			if (status != 0)
				return -1;
		}

		/* Writes the rows that come into view at the top. */
		status = more_write_rows(state, new_top, distance);
		if (status != 0)
			return -1;

		/* Puts the cursor on the last row, where the prompt goes. */
		length = snprintf(sequence, sizeof(sequence), "\033[%u;1H", state->screen.rows);
		status = more_write_out(sequence, (size_t)length);
		if (status != 0)
			return -1;

		/* The screen now starts at the new row. */
		state->top = new_top;
		state->clean = 0;

		/* Succeeded: the screen has been scrolled back. */
		return 0;
	}

	/* The first screen starts from a cleared screen with -c, else from where the cursor is. */
	if (first) {
		if (state->options->clear)
			status = more_write_out("\033[H\033[J", 6);
		else if (state->prompt_shown)
			status = more_write_tty(state, "\r\033[K", 4);
		else
			status = 0;
	} else {
		status = more_write_out("\033[H", 3);
	}

	/* A failed write ends the drawing. */
	if (status != 0)
		return -1;

	/* Writes every row of the screen; rows after the end of the file are blank. */
	place = new_top;
	ended = (more_line_rows(state, place.line) == 0);
	for (row = 0; row < state->screen.body; row++) {
		if (ended) {
			status = more_write_out("\033[K\n", 4);
			if (status != 0)
				return -1;

			/* Rows after the end of the file are blank. */
			continue;
		}

		/* Writes the row. */
		status = more_draw_row(state, place);
		if (status != 0)
			return -1;

		/* Goes on to the next row, and notes when the file ends. */
		moved = more_place_forward(state, &place, 1);
		if (moved == 0)
			ended = 1;
	}

	/* The screen now starts at the new row. */
	state->top = new_top;
	state->clean = 0;

	/* Succeeded: the whole screen is written. */
	return 0;
}

/*
 * Writes the prompt on the last row: the name of the file, and how far
 * through it the screen is, or that the end has been reached.
 */
void
more_prompt(
	struct more_state *state)
{
	char text[512];
	const char *name;
	const char *next;
	int length;
	int percent;
	int at_end;
	int is_standard_input;
	size_t limit;

	/* The end of the file is announced with what comes next. */
	name = state->file.name;
	at_end = more_at_end(state);
	if (at_end) {
		if (state->operand_index + 1 < state->operand_count) {
			next = state->operands[state->operand_index + 1];
			is_standard_input = (strcmp(next, "-") == 0);
			if (is_standard_input)
				next = "(standard input)";


			/* Names the file that follows. */
			length = snprintf(text, sizeof(text), "%s (END) - Next: %s", name, next);
		} else {
			length = snprintf(text, sizeof(text), "%s (END)", name);
		}
	} else if (state->file.is_stdin || state->file.total < 0) {
		length = snprintf(text, sizeof(text), "%s --More--", name);
	} else {
		percent = more_percent(state);
		length = snprintf(text, sizeof(text), "%s --More--(%d%%)", name, percent);
	}

	/* A prompt wider than the screen would wrap, so it is cut to fit. */
	if (length < 0)
		length = 0;

	/* Keeps the text within the buffer. */
	if ((size_t)length >= sizeof(text))
		length = (int)sizeof(text) - 1;

	/* Cuts the prompt to fit one row. */
	limit = state->screen.columns - 1U;
	if ((size_t)length > limit) {
		length = (int)limit;
		while (length > 0 && (((unsigned char)text[length]) & 0xc0U) == 0x80U)
			length--;
	}

	/* Clears the last row and writes the prompt there. */
	more_write_tty(state, "\r\033[K", 4);
	more_write_tty(state, text, (size_t)length);
	state->prompt_shown = 1;
}

/*
 * Rings the bell, on the terminal commands are read from, not on the
 * screen text goes to.
 */
void
more_bell(
	struct more_state *state)
{
	/* Writes the bell character. */
	more_write_tty(state, "\a", 1);
}

/*
 * Clears the last row, so that the shell's prompt starts clean.
 */
void
more_screen_clear_prompt(
	struct more_state *state)
{
	/* Nothing to clear when no prompt is on the screen. */
	if (!state->prompt_shown)
		return;

	/* Clears the last row. */
	more_write_tty(state, "\r\033[K", 4);
	state->prompt_shown = 0;
}

/*
 * Notes that a signal asks the command to stop.
 */
static void
more_stop_handler(
	int signo)
{
	/* Remembers the signal for the loop that waits for keys. */
	more_stop_flag = (sig_atomic_t)signo;
}

/*
 * Notes that the terminal's size may have changed.
 */
static void
more_winch_handler(
	int signo)
{
	(void)signo;

	/* Remembers that the size has to be taken again. */
	more_winch_flag = 1;
}

/*
 * Notes that the command was continued after a stop.
 */
static void
more_cont_handler(
	int signo)
{
	(void)signo;

	/* Remembers that the screen has to be drawn again. */
	more_cont_flag = 1;
}

/*
 * Stops the command for a stop key, with the terminal as it was found, and
 * takes the terminal again when the command is continued.
 */
static void
more_tstp_handler(
	int signo)
{
	struct sigaction action;
	sigset_t set;

	/* The signal is known by the handler it is set for. */
	(void)signo;

	/* Puts the terminal back so the shell finds it as it left it. */
	if (more_tty_active)
		tcsetattr(more_tty_fd, TCSANOW, &more_tty_saved);

	/* Stops by the default action, which a handler cannot do for itself. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	sigemptyset(&action.sa_mask);
	sigaction(SIGTSTP, &action, NULL);
	sigemptyset(&set);
	sigaddset(&set, SIGTSTP);
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	kill(getpid(), SIGTSTP);

	/* Continued: takes the handler and the terminal again, and asks for a redraw. */
	action.sa_handler = more_tstp_handler;
	sigaction(SIGTSTP, &action, NULL);
	if (more_tty_active)
		tcsetattr(more_tty_fd, TCSANOW, &more_tty_raw);

	/* Asks for the screen to be drawn again. */
	more_cont_flag = 1;
}

/*
 * Reads a screen size from an environment variable.  Only a positive
 * decimal number counts.  Gives nonzero when the variable gave a size.
 */
static int
more_env_size(
	const char *name,
	unsigned *value)
{
	const char *text;
	char *end;
	long number;

	/* An unset variable gives no size. */
	text = getenv(name);
	if (text == NULL)
		return 0;

	/* Only digits count: no sign, no space, no suffix. */
	if (text[0] < '0' || text[0] > '9')
		return 0;

	/* Reads the number, taking nothing but digits. */
	errno = 0;
	number = strtol(text, &end, 10);
	if (errno != 0 || *end != '\0')
		return 0;

	/* Zero and an absurd size give no size. */
	if (number <= 0 || number > MORE_SIZE_MAX)
		return 0;

	/* Succeeded: the variable gave the size. */
	*value = (unsigned)number;
	return 1;
}

/*
 * Writes to the standard output, where the text of the file goes.
 */
static int
more_write_out(
	const void *data,
	size_t length)
{
	int status;

	/* Writes all of it. */
	status = command_write_all(STDOUT_FILENO, data, length);
	if (status != 0)
		return -1;

	/* Succeeded: the bytes are written. */
	return 0;
}

/*
 * Writes to the terminal commands are read from, where the prompt and the
 * bell go.
 */
static int
more_write_tty(
	struct more_state *state,
	const void *data,
	size_t length)
{
	int status;

	/* Writes all of it. */
	status = command_write_all(state->screen.input, data, length);
	if (status != 0)
		return -1;

	/* Succeeded: the bytes are written. */
	return 0;
}

/*
 * Writes the bytes a run has collected.
 */
static int
more_run_flush(
	struct more_run *run)
{
	int status;

	/* Nothing waits. */
	if (run->length == 0)
		return 0;

	/* Writes the collected bytes in one call. */
	status = more_write_out(run->bytes, run->length);
	run->length = 0;
	if (status != 0)
		return -1;

	/* Succeeded: the run is written. */
	return 0;
}

/*
 * Adds bytes to a run, writing it first when they would not fit.
 */
static int
more_run_put(
	struct more_run *run,
	const void *data,
	size_t length)
{
	int status;

	/* Makes room by writing what is collected. */
	if (run->length + length > sizeof(run->bytes)) {
		status = more_run_flush(run);
		if (status != 0)
			return -1;
	}

	/* A piece larger than the whole run is written directly. */
	if (length > sizeof(run->bytes)) {
		status = more_write_out(data, length);
		if (status != 0)
			return -1;

		/* Succeeded: the piece is written. */
		return 0;
	}

	/* Collects the bytes. */
	memcpy(run->bytes + run->length, data, length);
	run->length += length;

	/* Succeeded: the bytes are collected. */
	return 0;
}

/*
 * Folds one line of the file at the width of the screen.  It counts the
 * rows the line takes and, when asked, writes the one row that is wanted
 * together with the clear to the end of the row and the newline.
 *
 * A tab goes to the next stop of eight columns, a control character is
 * shown as ^X, a character that does not fit the end of a row goes to the
 * next, and characters struck over each other with backspaces are shown as
 * bold or underlined unless the raw option is on.
 */
static int
more_line_walk(
	struct more_state *state,
	size_t line,
	size_t want_row,
	int draw,
	size_t *rows)
{
	unsigned char bytes[MORE_LINE_READ_MAX];
	struct more_run run;
	ssize_t got;
	size_t length;
	size_t at;
	size_t used;
	size_t row;
	unsigned width;
	unsigned column;
	unsigned columns;
	unsigned end_column;
	unsigned attributes;
	unsigned spaces;
	unsigned char key;
	unsigned char mark[2] = { 0, 0 };
	int raw;
	int stopped;
	int status;

	/* Reads the line, keeping a carriage return only when raw output is asked for. */
	raw = state->options->raw_control;
	got = more_file_line(&state->file, line, bytes, sizeof(bytes), raw);
	if (got < 0)
		return -1;

	/* Starts at the first column of the first row. */
	length = (size_t)got;
	columns = state->screen.columns;
	at = 0;
	row = 0;
	column = 0;
	end_column = 0;
	stopped = 0;
	run.length = 0;
	run.drawn_attributes = 0;

	/* Places the characters one after another, folding at the end of a row. */
	while (at < length) {
		/* Measures the character, then folds the ones struck over it. */
		pager_measure_character(bytes, length, at, &used, &width);
		attributes = 0;
		if (!raw)
			attributes = pager_fold_overstrike(bytes, length, &at, &used, &width);

		/* The byte that is drawn is the one struck last. */
		key = bytes[at];
		spaces = 0;

		/* A tab fills up to the next stop of eight columns, or to the end of the row. */
		if (key == '\t') {
			/* A row that is full takes the tab on the next row. */
			if (column >= columns) {
				end_column = column;
				row++;
				column = 0;
			}

			/* The tab is as wide as the stop is far, and no wider than the row. */
			width = 8U - (column % 8U);
			if (column + width > columns)
				width = columns - column;

			/* The tab is written as that many spaces, in no attributes. */
			spaces = width;
			attributes = 0;
		} else if (key < 32U || key == 127U) {
			/* A control character is shown as a caret and a letter, without attributes. */
			width = 2U;
			attributes = 0;
			mark[0] = '^';
			mark[1] = more_control_letter(key);
		}

		/* A character that does not fit what is left of the row goes to the next row. */
		if (key != '\t' && column + width > columns && column > 0) {
			end_column = column;
			row++;
			column = 0;
		}

		/* Once the row wanted is passed there is nothing more to write. */
		if (draw && row > want_row) {
			stopped = 1;
			break;
		}

		/* Writes the character when it belongs to the row wanted. */
		if (draw && row == want_row)
			more_walk_put(&run, key, attributes, spaces, mark, bytes + at, used);

		/* Moves past the character. */
		column += width;
		at += used;
	}

	/* Writes the end of the row: no attributes, a clear unless the row is full, and a newline. */
	if (draw) {
		more_run_flush(&run);
		pager_set_attributes(&run.drawn_attributes, 0);
		if (!stopped)
			end_column = column;

		/* A row that is not full is cleared to its end. */
		if (end_column < columns)
			more_run_put(&run, "\033[K", 3);

		/* Ends the row. */
		more_run_put(&run, "\n", 1);
		status = more_run_flush(&run);
		if (status != 0)
			return -1;
	}

	/* Reports how many rows the line takes. */
	*rows = row + 1U;

	/* Succeeded: the line is folded. */
	return 0;
}

/*
 * Tells whether a place is before another.
 */
static int
more_place_before(
	struct more_place first,
	struct more_place second)
{
	/* An earlier line is before. */
	if (first.line < second.line)
		return 1;

	/* On the same line, an earlier row is before. */
	if (first.line == second.line && first.row < second.row)
		return 1;

	/* Succeeded: it is not before. */
	return 0;
}

/*
 * Counts the rows from one place forward to another, giving up beyond a
 * limit.  Gives SIZE_MAX when the second place is not reached.
 */
static size_t
more_distance(
	struct more_state *state,
	struct more_place from,
	struct more_place to,
	size_t limit)
{
	size_t steps;
	size_t moved;

	/* Walks forward a row at a time until the place is reached. */
	steps = 0;
	while (from.line != to.line || from.row != to.row) {
		if (steps >= limit)
			return SIZE_MAX;

		/* Takes one row forward; the place is not there when the file ends first. */
		moved = more_place_forward(state, &from, 1);
		if (moved == 0)
			return SIZE_MAX;

		/* Counts the row. */
		steps++;
	}

	/* Succeeded: reports the distance. */
	return steps;
}

/*
 * Tells whether a place names a row of the file.
 */
static int
more_row_exists(
	struct more_state *state,
	struct more_place place)
{
	size_t rows;

	/* A row exists when its line has that many rows. */
	rows = more_line_rows(state, place.line);
	if (place.row < rows)
		return 1;

	/* Succeeded: there is no such row. */
	return 0;
}

/*
 * Writes a number of rows from a place, one after another.  Rows after the
 * end of the file are blank.
 */
static int
more_write_rows(
	struct more_state *state,
	struct more_place first,
	size_t count)
{
	struct more_place place;
	size_t written;
	size_t moved;
	int ended;
	int status;

	/* Writes the rows that exist, then blank rows for what is left. */
	place = first;
	ended = !more_row_exists(state, place);
	for (written = 0; written < count; written++) {
		if (ended) {
			status = more_write_out("\033[K\n", 4);
			if (status != 0)
				return -1;

			/* Goes on to the next blank row. */
			continue;
		}

		/* Writes the row. */
		status = more_draw_row(state, place);
		if (status != 0)
			return -1;

		/* Goes on to the next row, and notes when the file ends. */
		moved = more_place_forward(state, &place, 1);
		if (moved == 0)
			ended = 1;
	}

	/* Succeeded: the rows are written. */
	return 0;
}

/*
 * Takes in what the signals noted.  Gives nonzero when the screen has to
 * be drawn again.
 */
static int
more_poll(
	struct more_state *state)
{
	int redraw;
	int changed;
	size_t rows;

	/* A change of the terminal's size may need the screen drawn again. */
	redraw = 0;
	if (more_winch_flag != 0) {
		more_winch_flag = 0;
		changed = more_screen_measure(state);
		if (changed)
			redraw = 1;
	}

	/* A continue after a stop takes the size again and draws, whether or not it changed. */
	if (more_cont_flag != 0) {
		more_cont_flag = 0;
		more_screen_measure(state);
		redraw = 1;
	}

	/* A first row that no longer exists at the new width is pulled back into its line. */
	if (redraw) {
		rows = more_line_rows(state, state->top.line);
		if (rows > 0 && state->top.row >= rows)
			state->top.row = rows - 1U;
	}

	/* Succeeded: reports whether to draw. */
	return redraw;
}

/*
 * Gives how far through the file the screen has read, as a percentage: the
 * bytes up to the end of the last line shown over the size of the file.
 */
static int
more_percent(
	struct more_state *state)
{
	struct more_place place;
	off_t end;
	off_t total;
	int percent;

	/* Finds the last line shown. */
	place = state->top;
	more_place_forward(state, &place, state->screen.body - 1U);

	/* The bytes read through that line end where the next line starts. */
	if (place.line + 1U < state->file.lines)
		end = state->file.line[place.line + 1U];
	else
		end = state->file.size;

	/* Turns the bytes into a percentage that never passes 100. */
	total = state->file.total;
	if (total <= 0 || end >= total)
		return 100;

	/* The bytes read over the size of the file. */
	percent = (int)((end * 100) / total);

	/* Succeeded: reports the percentage. */
	return percent;
}

/*
 * Gives the letter that follows the caret for a control character.
 */
static unsigned char
more_control_letter(
	unsigned char key)
{
	/* Delete is shown as ^?. */
	if (key == 127U)
		return '?';

	/* Succeeded: the other control characters are shown as the letter that makes them. */
	return (unsigned char)(key + '@');
}

/*
 * Adds one character of a line to the row being written: spaces for a tab,
 * a caret and a letter for a control character, the bytes otherwise.
 */
static void
more_walk_put(
	struct more_run *run,
	unsigned char key,
	unsigned attributes,
	unsigned spaces,
	const unsigned char *mark,
	const unsigned char *bytes,
	size_t used)
{
	/* Changes the attributes first when the character has others. */
	if (run->drawn_attributes != attributes) {
		more_run_flush(run);
		pager_set_attributes(&run->drawn_attributes, attributes);
	}

	/* A tab is written as the spaces it fills. */
	if (key == '\t') {
		while (spaces > 0) {
			more_run_put(run, " ", 1);
			spaces--;
		}

		/* The tab is written. */
		return;
	}

	/* A control character is written as its caret and letter. */
	if (key < 32U || key == 127U) {
		more_run_put(run, mark, 2);
		return;
	}

	/* Any other character is written as it is. */
	more_run_put(run, bytes, used);
}

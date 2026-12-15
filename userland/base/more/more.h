/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the types and operations the more command is built from.
 */

#ifndef USERLAND_BASE_MORE_MORE_H
#define USERLAND_BASE_MORE_MORE_H

#include <regex.h>
#include <stddef.h>
#include <sys/types.h>
#include <termios.h>

/* The most bytes of one file line that are read; the rest of a longer line is cut. */
#define MORE_LINE_READ_MAX 8192U

/* The largest number a count typed before a command may reach. */
#define MORE_COUNT_MAX 1000000UL

/* How a change of the first row shown is put on the screen. */
#define MORE_SHOW_AUTO 0	/* scroll when the old and new screens share rows */
#define MORE_SHOW_ALL 1		/* write every row passed over, when moving forward */
#define MORE_SHOW_REDRAW 2	/* write the whole screen again */

/* What a key is when no key can be read: the input ended or a signal stops the command. */
#define MORE_KEY_NONE (-1)

/* What a key is when the text of a -p command has no more keys. */
#define MORE_KEY_END (-2)

/* What a command asks of the loop that runs commands. */
#define MORE_CMD_DONE 0		/* the command is done; read the next one */
#define MORE_CMD_QUIT 1		/* end the command */
#define MORE_CMD_FILE 2		/* another file is now shown and its first screen has to be written */

/* The most bytes a line typed after a command key (a pattern, a file name) may hold. */
#define MORE_INPUT_MAX 1024U

/* The most bytes the name of a file examined with :e may hold. */
#define MORE_NAME_MAX 4096U

/* How many marks there are: the lowercase letters. */
#define MORE_MARK_COUNT 26U

/* How many keys a command that was typed after the help ended may be made of. */
#define MORE_REPLAY_MAX 16U

/* How many times the -p commands of one start may switch to another file before they are stopped. */
#define MORE_SWITCH_MAX 64U

/*
 * What the options and the MORE variable asked for.
 *
 * One instance lives for the whole run; the strings it points to are the
 * arguments of the command line or copies made from MORE, which stay valid
 * until the command ends.
 */
struct more_options {
	int clear;			/* -c */
	int exit_at_end;		/* -e */
	int ignore_case;		/* -i */
	unsigned long lines;		/* -n, 0 for none */
	int squeeze;			/* -s */
	int raw_control;		/* -u */
	char **commands;		/* the -p commands, in order */
	size_t command_count;
	const char *tag;		/* -t (a tag is not supported) */
	unsigned long start_line;	/* the old +N form, 0 for none */
};

/*
 * A position on the screen: a line of the file and which of the rows that
 * line wraps into.
 */
struct more_place {
	size_t line;			/* the line of the file, from 0 */
	size_t row;			/* which wrapped row of the line, from 0 */
};

/*
 * One file being shown, with the index of where its lines start.
 *
 * The index grows as the screen needs it, so a file that never ends can be
 * shown from its start.  A file that cannot be read again at will (a pipe,
 * a terminal) is copied into an unlinked temporary file as it is read, and
 * the lines are read back from the copy.
 */
struct more_file {
	const char *name;		/* the name shown: stdin is "(standard input)" */
	int fd;				/* the descriptor the lines are read back from */
	int source;			/* the descriptor the bytes come from when they are copied, else -1 */
	int own_source;			/* nonzero when source is to be closed with the file */
	int is_stdin;			/* the file is the standard input */
	int seekable;
	off_t size;			/* how many bytes have been read */
	off_t total;			/* the size from fstat, -1 when it is not known */
	off_t *line;			/* where each line starts */
	size_t lines;
	size_t capacity;
	int complete;			/* the index reaches the end of the file */
	int squeeze;
	int scan_at_start;		/* the next byte read begins a line */
	int scan_last_empty;		/* the last line indexed was empty */
};

/*
 * What a byte is to the scan that finds the lines of a text.
 */
#define MORE_SCAN_INSIDE 0	/* a byte inside a line */
#define MORE_SCAN_START 1	/* the first byte of a line that is kept */
#define MORE_SCAN_DROP 2	/* the newline of an empty line that squeezing removes */

/*
 * Where the scan that finds lines stands, between one byte and the next.
 */
struct more_scan {
	int at_start;
	int last_empty;
};

/*
 * The terminal the commands are read from and the size of the screen.
 */
struct more_screen {
	int input;			/* the descriptor commands come from, -1 when not open */
	int active;			/* the mode of the input was changed */
	struct termios saved;
	unsigned rows;
	unsigned columns;
	unsigned body;			/* rows - 1: the rows that show the file */
	int fixed_rows;			/* -n or LINES gave the rows */
	int fixed_columns;		/* COLUMNS gave the columns */
	int scrollable;			/* the screen is as tall as the terminal, so its last row is where the terminal scrolls */
};

/*
 * Everything the command knows while it runs.
 */
struct more_state {
	struct more_options *options;
	struct more_screen screen;
	char **operands;
	int operand_count;
	int operand_index;
	struct more_file file;
	int file_open;
	struct more_place top;		/* the first row shown */
	struct more_place previous;	/* where the screen stood before the last large move */
	unsigned half;			/* how many rows d and u move */
	int half_set;			/* a count has set half */
	int clean;			/* nothing has been drawn for the file yet */
	int prompt_shown;		/* a prompt is on the last row */
	int exit_status;
	size_t cache_line;		/* the line whose row count is remembered */
	size_t cache_rows;
	int cache_valid;
	int previous_valid;		/* a large move has been made, so previous is where it came from */
	int plus_done;			/* the file the +N option names has been started */
	int quiet;			/* the -p commands run: nothing is drawn or said */
	int failed;			/* a command run quietly did not succeed */
	int message_shown;		/* a message is on the last row in place of the prompt */
	int in_help;			/* the help is shown in place of the file */
	int stdin_used;			/* the standard input has been taken as a file */
	regex_t pattern;		/* the regular expression of the last search */
	int pattern_valid;
	int search_reverse;		/* the last search went backward */
	int search_invert;		/* the last search looked for lines without the pattern */
	size_t mark_line[MORE_MARK_COUNT];	/* the file line of each mark */
	int mark_set[MORE_MARK_COUNT];
	const char *current_operand;	/* what the file shown was opened by: a name or "-" */
	char name_buffer[2][MORE_NAME_MAX];	/* names of files examined with :e, used in turn */
	int name_slot;			/* the slot of name_buffer the file shown was named by */
	char previous_name[MORE_NAME_MAX];	/* the file examined before the one shown */
	int previous_name_set;
	const char *queue;		/* the text of the -p command being run */
	size_t queue_at;
	int queue_active;
	unsigned char replay[MORE_REPLAY_MAX];	/* keys to be taken again before any typed */
	size_t replay_length;
	size_t replay_at;
};

/* more-options.c */
int more_options_parse(int argc, char **argv, const char *more_variable, struct more_options *options, int *first_operand, char *message, size_t message_size);

/* more-file.c */
void more_scan_start(struct more_scan *scan);
int more_scan_step(struct more_scan *scan, int squeeze, unsigned char byte);
int more_file_open(struct more_file *file, const char *operand, int squeeze);
int more_file_need(struct more_file *file, size_t line);
ssize_t more_file_line(struct more_file *file, size_t line, unsigned char *buffer, size_t size, int keep_cr);
int more_file_reload(struct more_file *file);
void more_file_close(struct more_file *file);

/* more-screen.c */
int more_screen_open(struct more_state *state);
void more_screen_close(struct more_state *state);
int more_screen_measure(struct more_state *state);
void more_signals_install(void);
int more_stop_signal(void);
int more_key_read(struct more_state *state);
size_t more_line_rows(struct more_state *state, size_t line);
int more_draw_row(struct more_state *state, struct more_place place);
size_t more_place_forward(struct more_state *state, struct more_place *place, size_t count);
size_t more_place_back(struct more_state *state, struct more_place *place, size_t count);
int more_at_end(struct more_state *state);
int more_show(struct more_state *state, struct more_place new_top, int how);
void more_prompt(struct more_state *state);
void more_bell(struct more_state *state);
void more_screen_clear_prompt(struct more_state *state);

/* more-command.c */
int more_run(struct more_state *state);
int more_key_next(struct more_state *state);
int more_command(struct more_state *state, int key, unsigned long count, int have_count);
int more_is_continue_key(int key);
void more_move(struct more_state *state, struct more_place place, int how);
void more_ring(struct more_state *state);
void more_report(struct more_state *state, const char *text);
void more_inform(struct more_state *state, const char *text);
void more_line_place(struct more_state *state, unsigned long line, struct more_place *place);
size_t more_current_line(struct more_state *state);
void more_current_place(struct more_state *state, size_t line, struct more_place *place);
void more_note_file(struct more_state *state, const char *operand);

/* more-search.c */
int more_line_input(struct more_state *state, const char *lead, char *buffer, size_t size);
void more_input_cancel(struct more_state *state);
int more_search_command(struct more_state *state, int key, unsigned long count, int have_count);
int more_search_repeat(struct more_state *state, int flip, unsigned long count, int have_count);
int more_mark_set(struct more_state *state);
int more_mark_return(struct more_state *state);
void more_marks_clear(struct more_state *state);
void more_search_free(struct more_state *state);

/* more-examine.c */
int more_examine_command(struct more_state *state);
int more_examine_step(struct more_state *state, int forward, unsigned long count, int have_count);
int more_tag_command(struct more_state *state);
int more_edit_file(struct more_state *state);
int more_position_report(struct more_state *state);
int more_help(struct more_state *state);

#endif

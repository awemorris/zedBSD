/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the parts of the vi editor that its source files share.
 */

#ifndef USERLAND_BASE_VI_VI_H
#define USERLAND_BASE_VI_VI_H

#include <regex.h>
#include <stdarg.h>
#ifndef _WIN32
#include <signal.h>
#include <termios.h>
#endif
#include <stddef.h>

#include "userland/base/common/terminfo.h"

/*
 * The largest file vi opens, in bytes, and the most lines it holds.  A
 * larger file is refused before anything is read, so the editor never
 * runs the machine out of memory on a log or a disk image.
 */
#define VI_FILE_SIZE_LIMIT (64UL * 1024UL * 1024UL)
#define VI_LINE_COUNT_LIMIT 4194304UL

/* Marks a parameter a function must take but does not use. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/* The number of changes u can take back; older ones are forgotten. */
#define VI_UNDO_GROUP_LIMIT 1000U

/*
 * The most bytes the history of changes keeps.  Older changes are
 * forgotten beyond it, so a few large deletions cannot hold many times
 * the size of the file.
 */
#define VI_UNDO_BYTE_LIMIT VI_FILE_SIZE_LIMIT

/*
 * The largest count a command takes; a longer number is cut to it.  The
 * interrupt key is an ordinary key while vi runs, so a count must stay
 * small enough to finish.
 */
#define VI_COUNT_LIMIT 1000000UL

/* The length of a status message and of a typed : or / line. */
#define VI_MESSAGE_LENGTH 256U
#define VI_INPUT_LENGTH 1024U

/* The size of the output that is collected before one write. */
#define VI_OUTPUT_LENGTH 4096U

/* The most keys one command may take and still be repeated by the . command. */
#define VI_RECORD_LENGTH 4096U

/* The width of a tab stop on the screen. */
#define VI_TAB_WIDTH 8U

/* The smallest screen vi draws on; a smaller one is treated as this. */
#define VI_MINIMUM_ROWS 2
#define VI_MINIMUM_COLUMNS 10

/*
 * The keys that have no byte of their own.  A plain byte is its own key
 * value, from 0 to 255; these come after.
 */
#define VI_KEY_UP 0x101
#define VI_KEY_DOWN 0x102
#define VI_KEY_LEFT 0x103
#define VI_KEY_RIGHT 0x104
#define VI_KEY_HOME 0x105
#define VI_KEY_END 0x106
#define VI_KEY_DELETE 0x107
#define VI_KEY_PAGE_UP 0x108
#define VI_KEY_PAGE_DOWN 0x109

/* A key sequence vi does not know, read whole and then ignored. */
#define VI_KEY_UNKNOWN 0x10a

/* Not a key: the editor was told to stop (a hangup or a termination). */
#define VI_KEY_STOP 0x1ff

/* The control keys vi gives a meaning to. */
#define VI_KEY_CONTROL_B 0x02
#define VI_KEY_CONTROL_C 0x03
#define VI_KEY_CONTROL_D 0x04
#define VI_KEY_CONTROL_E 0x05
#define VI_KEY_CONTROL_F 0x06
#define VI_KEY_CONTROL_G 0x07
#define VI_KEY_BACKSPACE 0x08
#define VI_KEY_TAB 0x09
#define VI_KEY_NEWLINE 0x0a
#define VI_KEY_CONTROL_L 0x0c
#define VI_KEY_CONTROL_N 0x0e
#define VI_KEY_CONTROL_P 0x10
#define VI_KEY_RETURN 0x0d
#define VI_KEY_CONTROL_Q 0x11
#define VI_KEY_CONTROL_R 0x12
#define VI_KEY_CONTROL_T 0x14
#define VI_KEY_CONTROL_U 0x15
#define VI_KEY_CONTROL_V 0x16
#define VI_KEY_CONTROL_W 0x17
#define VI_KEY_CONTROL_Y 0x19
#define VI_KEY_CONTROL_Z 0x1a
#define VI_KEY_ESCAPE 0x1b
#define VI_KEY_CONTROL_RBRACKET 0x1d
#define VI_KEY_CONTROL_CARET 0x1e
#define VI_KEY_ERASE 0x7f

/*
 * What the editor is doing, which decides how the cursor may sit and
 * what the bottom line of the screen shows.
 */
enum vi_mode {
	VI_MODE_COMMAND,
	VI_MODE_INSERT,
	VI_MODE_LINE
};

/*
 * The kinds of change the buffer knows.  Every edit is made of these, and
 * each kind has an opposite that takes it back.
 */
enum vi_change_kind {
	VI_CHANGE_INSERT_TEXT,
	VI_CHANGE_DELETE_TEXT,
	VI_CHANGE_SPLIT_LINE,
	VI_CHANGE_JOIN_LINE,
	VI_CHANGE_INSERT_LINE,
	VI_CHANGE_DELETE_LINE
};

/*
 * One line of the file being edited.
 *
 * The text has no newline.  A NUL byte always follows the text, outside
 * its length, so the regular expression functions can read the line.
 */
struct vi_line {
	char *text;
	size_t length;
	size_t capacity;
};

/*
 * The lines of the file being edited.
 *
 * There is always at least one line: an empty file is one empty line.
 * bytes is the size the lines would have in a file, a newline after
 * each, which edits keep within the file size limit.
 */
struct vi_buffer {
	struct vi_line *lines;
	size_t count;
	size_t capacity;
	size_t bytes;
};

/*
 * A place in the buffer: a line and a byte offset in it.
 *
 * In command mode the offset is the start of a character and lies on the
 * line's text; in insert mode it may also be the end of the line.
 */
struct vi_position {
	size_t line;
	size_t offset;
};

/*
 * A named place in the buffer, which follows the text as lines come and
 * go.
 *
 * deleted is set while the line the mark was on is gone but the change
 * that removed it can still be taken back; deleted_serial and
 * deleted_index name that change (the group and the place in it), and
 * deleted_relative says which of the removed lines the mark was on, so
 * that taking the change back puts the mark on its line again.
 */
struct vi_mark {
	struct vi_position at;
	int set;
	int deleted;
	unsigned long deleted_serial;
	size_t deleted_index;
	size_t deleted_relative;
};

/*
 * One change made to the buffer, kept so that u can take it back and
 * CONTROL-R can make it again.
 *
 * The text is what was inserted or deleted.  For the line kinds it holds
 * count whole lines, each ended by a newline, so that many lines move in
 * one step.  A split or a join keeps no text.
 */
struct vi_change {
	enum vi_change_kind kind;
	size_t line;
	size_t offset;
	char *text;
	size_t length;
	size_t count;
};

/*
 * The changes one command made, taken back together by one u.
 *
 * The cursor is where the command started, which is where u puts it.
 * serial names the state of the buffer after the group; no two groups
 * ever share one.  empty_before and empty_after say whether ex saw the
 * buffer as holding no line before and after the group, so that u and
 * CONTROL-R restore that too.
 */
struct vi_undo_group {
	struct vi_change *changes;
	size_t count;
	size_t capacity;
	struct vi_position cursor;
	unsigned long serial;
	int empty_before;
	int empty_after;
};

/*
 * The history of changes.
 *
 * Groups before current are applied to the buffer; groups from current to
 * count were taken back and can be made again.  The state of the buffer
 * is named by the serial of the last applied group, or by base_serial
 * when none is applied (the serial of the last group forgotten, 0 at the
 * start).  saved_serial names the state last read or written, so the
 * buffer is unchanged exactly when its state has that name.  next_serial
 * only grows.  bytes is the text all groups hold, kept within
 * VI_UNDO_BYTE_LIMIT.  open is the group the running command adds to,
 * valid while open_active is set.
 */
struct vi_undo {
	struct vi_undo_group *groups;
	size_t count;
	size_t capacity;
	size_t current;
	unsigned long base_serial;
	unsigned long saved_serial;
	unsigned long next_serial;
	size_t bytes;
	struct vi_undo_group open;
	int open_active;
};

/*
 * The text y, d, c and x leave behind for p and P.
 *
 * A line-wise register holds whole lines, each ended by a newline.  A
 * character-wise register holds text in which a newline joins two lines.
 */
struct vi_register {
	char *text;
	size_t length;
	int linewise;
};

/*
 * The line U puts back: its text as it was when the cursor came to the
 * line, kept with the number of the line.  valid is cleared when the line
 * is gone.
 */
struct vi_line_undo {
	size_t line;
	char *text;
	size_t length;
	int valid;
};

/*
 * The kinds of boundary that ( ) { } [[ and ]] move between: the start of
 * a sentence, of a paragraph, and of a section.
 */
enum vi_boundary {
	VI_BOUNDARY_SENTENCE,
	VI_BOUNDARY_PARAGRAPH,
	VI_BOUNDARY_SECTION
};

/*
 * Where a movement that reads the structure of the text ends, and how an
 * operator treats the text it crosses: whole lines when linewise,
 * otherwise the characters up to the target, with the one at the target
 * when inclusive.
 */
struct vi_text_motion {
	struct vi_position target;
	int linewise;
	int inclusive;
};

/*
 * What follows the closing delimiter of a / or ? search: a number of lines
 * from the line of the match, or a z command to run on that line.
 *
 * present is set when a delimiter ended the pattern, which makes the
 * movement act on whole lines.  z_key is the character after z, or 0 when
 * there is none.
 */
struct vi_search_offset {
	int present;
	long lines;
	int z;
	int z_key;
	int z_has_window;
	unsigned long z_window;
};

/*
 * The terminal vi draws on.
 *
 * The capability strings are the terminal's, or the VT100 ones when the
 * terminal has no description.  Output is collected in the output buffer
 * and written at the end of each screen update.  A byte read while
 * telling ESC from a key sequence, and found to start the next key, waits
 * in pushed_byte.  wait_mask is the signal mask used only while waiting
 * for a key; the editor's signals are blocked at all other times.
 */
struct vi_terminal {
#ifdef _WIN32
	void *input_handle;
	void *output_handle;
	unsigned long saved_input_mode;
	unsigned long saved_output_mode;
	unsigned saved_input_cp;
	unsigned saved_output_cp;
	int pipe_mode;
	int mikuterm_mode;
	int pipe_rows;
	int pipe_columns;
	int resize_pending;
	int stop_pending;
#else
	int input;
	int output;
	struct termios saved_modes;
#endif
	int modes_saved;
	int raw;
	int screen_entered;
	int rows;
	int columns;
	char move_string[TERMINFO_VALUE_LENGTH];
	char clear_line_string[TERMINFO_VALUE_LENGTH];
	char clear_string[TERMINFO_VALUE_LENGTH];
	char enter_string[TERMINFO_VALUE_LENGTH];
	char leave_string[TERMINFO_VALUE_LENGTH];
	char hide_cursor_string[TERMINFO_VALUE_LENGTH];
	char show_cursor_string[TERMINFO_VALUE_LENGTH];
	char normal_string[TERMINFO_VALUE_LENGTH];
	char bell_string[TERMINFO_VALUE_LENGTH];
	char output_buffer[VI_OUTPUT_LENGTH];
	size_t output_length;
	unsigned char pushed_byte;
	int has_pushed_byte;
#ifndef _WIN32
	sigset_t wait_mask;
	int wait_mask_set;
#endif
};

/*
 * One row of the screen as it was last drawn, so that an update rewrites
 * only the rows that changed.  width is how many columns the text fills.
 */
struct vi_screen_row {
	char *text;
	size_t length;
	int width;
	int valid;
};

/*
 * A list of keys: the keys of the running command, the keys of the last
 * change, or the keys . feeds back into the editor.
 *
 * overflow is set when a key did not fit; such a list is never repeated.
 * The keys from count_start to count_end are the command's count; the keys
 * before count_start are the name of a buffer (a quote and a letter) that
 * was typed ahead of it.
 */
struct vi_keys {
	int keys[VI_RECORD_LENGTH];
	size_t length;
	size_t count_start;
	size_t count_end;
	size_t position;
	int overflow;
};

/*
 * The edit options of ex.
 *
 * Every flag holds 0 or 1 and every number is the option's value; the
 * strings end in a NUL.  The defaults are the ones the standard names,
 * and the environment gives the shell, the directory, the terminal name
 * and the size of the window.  multiundo is the zedBSD option that makes u take
 * back one more change at each use, and CONTROL-R make them again.
 */
struct ex_options {
	int autoindent;
	int autoprint;
	int autowrite;
	int beautify;
	int edcompatible;
	int errorbells;
	int exrc;
	int ignorecase;
	int list;
	int magic;
	int mesg;
	int multiundo;
	int number;
	int prompt;
	int readonly;
	int redraw;
	int remap;
	int showmatch;
	int showmode;
	int slowopen;
	int terse;
	int warn;
	int wrapscan;
	int writeany;
	long report;
	long scroll;
	long shiftwidth;
	long tabstop;
	long taglength;
	long window;
	long wrapmargin;
	char directory[256];
	char paragraphs[64];
	char sections[64];
	char shell[256];
	char tags[256];
	char term[64];
};

/* The most mappings, and the most abbreviations, the editor holds. */
#define EX_MAP_LIMIT 64U

/* The deepest chain of maps that map again, and the most levels of source. */
#define EX_MAP_DEPTH_LIMIT 32U
#define EX_SOURCE_DEPTH_LIMIT 10U

/* The most keys that wait to be matched against the maps. */
#define VI_MAP_QUEUE_LENGTH 4096U

/*
 * One map or one abbreviation: what is typed and what it stands for.
 *
 * Both are the bytes the user typed, with each CONTROL-V taken out.  input
 * is set for a mapping made by map! (for the input mode).
 */
struct ex_map {
	char *lhs;
	char *rhs;
	size_t lhs_length;
	size_t rhs_length;
	int input;
};

/*
 * The keys that wait in front of the editor: the keys of a map that are
 * to be matched against the maps again, or handed out as they are.
 *
 * depth says how many maps made the key (0 for a key typed), so that maps
 * that call each other forever are stopped.
 */
struct vi_key_queue {
	int keys[VI_MAP_QUEUE_LENGTH];
	unsigned char depth[VI_MAP_QUEUE_LENGTH];
	size_t length;
};

/*
 * A regular expression of ex, compiled from the text typed.
 *
 * leading_word is set when the expression starts with a word-boundary
 * assertion, which a match found in the middle of a line must be checked
 * against the real previous character.
 */
struct ex_regex {
	regex_t compiled;
	int leading_word;
};

/*
 * A string that grows as text is appended to it, always ended by a NUL.
 */
struct ex_string {
	char *data;
	size_t length;
	size_t capacity;
};

/* The most groups a match reports: the whole match and \1 to \9. */
#define EX_GROUP_LIMIT 10U

/* The most lines of output a typed : line keeps to show. */
#define EX_OUTPUT_LINE_LIMIT 4096U

/* The most addresses one ex command line keeps; earlier ones are dropped. */
#define EX_ADDRESS_LIMIT 2

/* What a table entry of ex commands allows. */
#define EX_FLAG_ADDRESS_ZERO 0x0001U
#define EX_FLAG_DEFAULT_ALL 0x0002U
#define EX_FLAG_DEFAULT_LAST 0x0004U
#define EX_FLAG_NO_ADDRESS 0x0008U
#define EX_FLAG_ONE_ADDRESS 0x0010U
#define EX_FLAG_BANG 0x0020U
#define EX_FLAG_BUFFER 0x0040U
#define EX_FLAG_COUNT 0x0080U
#define EX_FLAG_PRINT 0x0100U
#define EX_FLAG_WHOLE_LINE 0x0200U
#define EX_FLAG_SPECIAL 0x0400U
#define EX_FLAG_MODIFY 0x0800U
#define EX_FLAG_REPEAT 0x1000U

/* The bits of the print flags that follow an ex command. */
#define EX_PRINT_NUMBER 0x1
#define EX_PRINT_LIST 0x2
#define EX_PRINT_PLAIN 0x4

struct vi_editor;
struct ex_command;

/*
 * One entry of the table of ex commands: the full name, the shortest
 * abbreviation, what the command accepts and the function that runs it.
 */
struct ex_definition {
	const char *name;
	size_t shortest;
	unsigned int flags;
	int (*handler)(struct vi_editor *editor, struct ex_command *command);
};

/*
 * One ex command after parsing: where it applies and what was typed
 * after its name.
 *
 * first and last are line numbers, counted from 1; 0 is the place before
 * the first line.  argument is a copy the command owns until the next
 * command is parsed.  rest points after what the command used, for the
 * commands that read their own argument.
 */
struct ex_command {
	const struct ex_definition *definition;
	size_t first;
	size_t last;
	int address_count;
	int bang;
	int buffer;
	int has_count;
	unsigned long count;
	int print_flags;
	int print_offset;
	int repeat;
	char *argument;
	const char *rest;
};

/*
 * What input mode knows of the text being typed.
 *
 * Erasing may take back only what was typed, so the state keeps where this
 * input began (session_start), where the typed text on the cursor's line
 * begins (line_start) and the run of blanks autoindent, or a CONTROL-T typed
 * before anything else, gave the line (from indent_start to indent_end;
 * the run is empty when the two are equal).  lines_made counts the lines this
 * input made.  replace is set for R, which writes over the characters of
 * the line while overwrite holds; saved keeps, for each character written
 * over, the characters it took the place of, so that erasing puts them
 * back.  indent_override is the indent a CONTROL-D after ^ took away, for
 * the next line made.  first_key is set until the first key of the input
 * is taken, and previous_typed is the character the key before was.
 */
struct vi_input_saved {
	char bytes[8];
	unsigned char length;
};

struct vi_input {
	struct vi_position session_start;
	size_t line_start;
	size_t indent_start;
	size_t indent_end;
	size_t lines_made;
	int replace;
	int overwrite;
	struct vi_input_saved *saved;
	size_t saved_count;
	size_t saved_capacity;
	char *indent_override;
	size_t indent_override_length;
	int first_key;
	int previous_typed;
};

/*
 * The whole state of one editing session.
 *
 * changed is set by any edit of the buffer during the running command, so
 * that the main loop knows to keep the command's keys for the . command.
 * unnamed, named and numbered are the buffers p puts back; register_name is
 * the one a quote and a name chose for the running command, 0 for none.
 * execute_text holds the keys an @ command still has to feed to the editor,
 * from execute_position on, execute_last is the buffer @@ runs, and
 * execute_depth counts the @ commands nested in the typed one.  line_undo is
 * the line U puts back.
 *
 * The fields from ex_mode on belong to the ex commands.  ex_mode is set
 * while commands are read a line at a time with no screen; silent is the
 * -s option.  The marks are the named places a to z and context, the place
 * the previous context commands return to.  scroll_count is the count the
 * last CONTROL-D or CONTROL-U was given.  output holds the lines the ex
 * commands of a typed : line wrote, one to a line, output_count of them.
 * empty is set when the buffer, which always holds a line, stands for a
 * file with no line at all.  global_marks has
 * one byte for each line of the buffer while a global command runs, 1 for
 * a line the command still has to visit.  feed points into the text of
 * the commands being run when they carry the lines that an append or an
 * insert takes, and is NULL when those lines come from the standard input.
 *
 * option_defaults holds the options as they started, which set compares
 * with.  maps and abbreviations are the tables map and abbreviate make.
 * map_input holds keys waiting to be matched against the maps, and
 * map_output keys a map made that are handed out as they are;
 * map_disabled turns the maps off while a question is answered.  source_depth
 * counts the files being read by source, and last_buffer is the buffer @@
 * runs again.  open_mode is set while the screen is the one line of the
 * open command.  insert_label names the insert command for the showmode
 * option.  highlight marks, in highlight_line from highlight_start to
 * highlight_end, the text a substitute asks about.  typing is the state of
 * the text being typed in input mode, last_input the text the last input
 * mode took, which a NUL typed first puts in again.  map_bypass makes the
 * next key skip the maps (the key after a CONTROL-V).
 */
struct vi_editor {
	struct vi_buffer buffer;
	struct vi_undo undo;
	struct vi_register unnamed;
	struct vi_register named[26];
	struct vi_register numbered[9];
	int register_name;
	char *execute_text;
	size_t execute_length;
	size_t execute_position;
	int execute_last;
	unsigned execute_depth;
	struct vi_line_undo line_undo;
	struct vi_terminal terminal;
	char *file_name;
	struct vi_position cursor;
	struct vi_input typing;
	char *last_input;
	size_t last_input_length;
	int map_bypass;
	size_t want_column;
	size_t top;
	size_t top_skip;
	size_t bottom;
	enum vi_mode mode;
	char message[VI_MESSAGE_LENGTH];
	char input[VI_INPUT_LENGTH];
	size_t input_length;
	char input_prompt;
	int search_backward;
	struct vi_search_offset search_offset;
	int find_key;
	char find_text[8];
	size_t find_length;
	int pending_key;
	struct vi_keys record;
	struct vi_keys repeat;
	struct vi_keys replay;
	int recording;
	int changed;
	int quit;
	int exit_status;
	int ex_mode;
	int silent;
	int ex_visual;
	int ex_failed;
	int empty;
	struct vi_mark marks[26];
	struct vi_mark context;
	size_t scroll_count;
	struct ex_string output;
	size_t output_count;
	char **args;
	size_t arg_count;
	size_t arg_index;
	char *alternate_file;
	char *last_pattern;
	char *last_subst_pattern;
	char *last_replacement;
	int last_subst_global;
	int last_subst_confirm;
	char *last_bang;
	struct ex_options options;
	struct ex_options option_defaults;
	struct ex_map maps[EX_MAP_LIMIT];
	size_t map_count;
	struct ex_map abbreviations[EX_MAP_LIMIT];
	size_t abbreviation_count;
	struct vi_key_queue map_input;
	struct vi_key_queue map_output;
	int map_disabled;
	int source_depth;
	int last_buffer;
	int open_mode;
	const char *insert_label;
	int highlight;
	size_t highlight_line;
	size_t highlight_start;
	size_t highlight_end;
	unsigned char *global_marks;
	size_t global_length;
	size_t global_hint;
	int in_global;
	const char **feed;
	int undo_forward;
	size_t undo_current;
	size_t undo_count;
	unsigned long undo_serial;
	struct vi_screen_row *screen;
	int screen_rows;
#ifdef _WIN32
	int crlf;
#endif
};

/* buffer.c */
int vi_buffer_init(struct vi_buffer *buffer);
void vi_buffer_free(struct vi_buffer *buffer);
int vi_buffer_append_line(struct vi_buffer *buffer, const char *text, size_t length);
int vi_buffer_apply(struct vi_buffer *buffer, const struct vi_change *change, int reverse);

/* undo.c */
void vi_undo_init(struct vi_undo *undo);
void vi_undo_free(struct vi_undo *undo);
int vi_undo_begin(struct vi_editor *editor);
void vi_undo_end(struct vi_editor *editor);
void vi_undo_mark_saved(struct vi_editor *editor);
int vi_undo_modified(const struct vi_editor *editor);
int vi_undo_back(struct vi_editor *editor);
int vi_undo_forward(struct vi_editor *editor);
int vi_edit(struct vi_editor *editor, enum vi_change_kind kind, size_t line, size_t offset, const char *text, size_t length);

/* file.c */
int vi_file_load(struct vi_editor *editor, const char *path);
int vi_file_write(struct vi_editor *editor, const char *path, int force);
void vi_file_recover(struct vi_editor *editor);
int vi_file_preserve(struct vi_editor *editor, char *path, size_t size);
void vi_file_recover_discard(void);
int vi_file_recover_named(struct vi_editor *editor, const char *name);
int vi_file_recover_list(const struct vi_editor *editor);

/* terminal.c */
int vi_terminal_open(struct vi_terminal *terminal);
int vi_terminal_enter(struct vi_terminal *terminal);
void vi_terminal_leave(struct vi_terminal *terminal);
void vi_terminal_measure(struct vi_terminal *terminal);
void vi_terminal_put(struct vi_terminal *terminal, const char *bytes, size_t length);
void vi_terminal_move(struct vi_terminal *terminal, int row, int column);
void vi_terminal_command(struct vi_terminal *terminal, const char *capability);
void vi_terminal_flush(struct vi_terminal *terminal);
int vi_terminal_read_key(struct vi_terminal *terminal);
int vi_terminal_input_pending(struct vi_terminal *terminal);

/* screen.c */
size_t vi_text_next(const char *text, size_t length, size_t offset);
size_t vi_text_previous(const char *text, size_t length, size_t offset);
unsigned long vi_text_code(const char *text, size_t length, size_t offset);
size_t vi_text_column(const char *text, size_t length, size_t offset);
size_t vi_text_offset_at_column(const char *text, size_t length, size_t column);
void vi_screen_invalidate(struct vi_editor *editor);
void vi_screen_free(struct vi_editor *editor);
void vi_screen_update(struct vi_editor *editor);
void vi_screen_center(struct vi_editor *editor);
size_t vi_screen_bottom_for(struct vi_editor *editor, size_t top);
void vi_screen_configure(const struct vi_editor *editor);

/* command.c */
void vi_command(struct vi_editor *editor, int key);
void vi_command_finish(struct vi_editor *editor);
int vi_editor_key(struct vi_editor *editor);
void vi_message(struct vi_editor *editor, const char *text);
void vi_bell(struct vi_editor *editor);
void vi_cursor_clamp(struct vi_editor *editor);
void vi_cursor_first_nonblank(struct vi_editor *editor);
int vi_read_line(struct vi_editor *editor, char prompt);
int vi_editor_literal_key(struct vi_editor *editor);
int vi_key_is_text(int key);
int vi_key_ends_input(int key);
int vi_read_character(struct vi_editor *editor, int key, char *text, size_t *length);
void vi_report_error(struct vi_editor *editor, int error);
int vi_char_class(struct vi_editor *editor, struct vi_position position);
int vi_input_motion(struct vi_editor *editor, int key, struct vi_position *target);
void vi_open_enter(struct vi_editor *editor);

/* input.c */
void vi_input_start(struct vi_editor *editor, unsigned long count, int replace);
void vi_input_open(struct vi_editor *editor, int above, unsigned long count);
void vi_input_free(struct vi_editor *editor);
int vi_input_erase_char(const struct vi_editor *editor);
int vi_input_kill_char(const struct vi_editor *editor);
size_t vi_indent_bytes(const char *text, size_t length);
size_t vi_indent_columns(const char *text, size_t length, long tabstop);
size_t vi_indent_text(char *out, size_t size, size_t columns, long tabstop);
size_t vi_indent_decrease(size_t columns, long shiftwidth);

/* mark.c */
void vi_mark_set(struct vi_editor *editor, int name, struct vi_position at);
int vi_mark_get(struct vi_editor *editor, int name, struct vi_position *at);
void vi_context_save(struct vi_editor *editor);
void vi_marks_adjust(struct vi_editor *editor, const struct vi_change *change, int reverse, unsigned long serial, size_t index);
void vi_marks_clear(struct vi_editor *editor);
void vi_line_undo_note(struct vi_editor *editor);
void vi_line_undo_free(struct vi_editor *editor);

/* register.c */
int vi_register_store(struct vi_editor *editor, int name, struct vi_register *copy, int numbered_shift);
const struct vi_register *vi_register_get(struct vi_editor *editor, int name);
void vi_registers_free(struct vi_editor *editor);
int vi_execute_start(struct vi_editor *editor, int name, unsigned long count, int has_count);
int vi_execute_key(struct vi_editor *editor);
void vi_execute_drop(struct vi_editor *editor);
int vi_execute_pending(const struct vi_editor *editor);

/* motion-text.c */
int vi_motion_boundary(struct vi_editor *editor, enum vi_boundary kind, int forward, unsigned long count, int for_operator, struct vi_text_motion *result);
int vi_motion_match(struct vi_editor *editor, int for_operator, struct vi_text_motion *result);

/* ex.c */
void vi_ex_command(struct vi_editor *editor, const char *line);
void vi_ex_file_status(struct vi_editor *editor);
void ex_options_init(struct vi_editor *editor);

/* ex-option.c */
int ex_cmd_set(struct vi_editor *editor, struct ex_command *command);
int ex_option_apply(struct vi_editor *editor, const char *text);
size_t ex_option_count(void);

/* ex-init.c */
int ex_init_run(struct vi_editor *editor);
int ex_cmd_source(struct vi_editor *editor, struct ex_command *command);
int ex_source_file(struct vi_editor *editor, const char *path, int check_owner);

/* ex-map.c */
int ex_cmd_map(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_unmap(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_abbreviate(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_unabbreviate(struct vi_editor *editor, struct ex_command *command);
void ex_maps_free(struct vi_editor *editor);
int ex_map_lookup(const struct vi_editor *editor, const int *keys, size_t length, int input, size_t *match, int *longer);
const char *ex_abbreviation_lookup(const struct vi_editor *editor, const char *word, size_t length, size_t *rhs_length);

/* ex-line.c */
int ex_run(struct vi_editor *editor);
int ex_input_text(struct vi_editor *editor, size_t after_line, int count_indent);
void ex_error(struct vi_editor *editor, const char *format, ...);
void ex_info(struct vi_editor *editor, const char *format, ...);
void ex_write_line(struct vi_editor *editor, const char *text, size_t length);
void ex_flush(struct vi_editor *editor);
int ex_interrupted(void);
int ex_read_line(struct vi_editor *editor, struct ex_string *line);
int ex_continue_line(struct vi_editor *editor, struct ex_string *line);
void ex_string_init(struct ex_string *string);
void ex_string_free(struct ex_string *string);
int ex_string_append(struct ex_string *string, const char *text, size_t length);

/* ex-address.c */
int ex_parse_addresses(struct vi_editor *editor, const char **text, struct ex_command *command);
int ex_parse_destination(struct vi_editor *editor, const char **text, size_t *line);
int ex_re_compile(struct vi_editor *editor, const char *pattern, struct ex_regex *regex);
void ex_re_free(struct ex_regex *regex);
int ex_re_match(struct ex_regex *regex, const char *text, size_t length, size_t start, regmatch_t *match, size_t group_count);
int ex_use_pattern(struct vi_editor *editor, const char *pattern, struct ex_regex *regex);

/* ex-parse.c */
int ex_execute(struct vi_editor *editor, const char *line, int depth);
const struct ex_definition *ex_find_definition(const char *name, size_t length);

/* ex-cmd.c */
size_t ex_line_count(const struct vi_editor *editor);
size_t ex_current_line(const struct vi_editor *editor);
void ex_set_current(struct vi_editor *editor, size_t line);
int ex_lines_insert(struct vi_editor *editor, size_t after, const char *text, size_t length);
int ex_lines_delete(struct vi_editor *editor, size_t first, size_t last);
int ex_line_replace(struct vi_editor *editor, size_t line, const char *text, size_t length);
void ex_print_lines(struct vi_editor *editor, size_t first, size_t last, int flags);
void ex_marks_clear(struct vi_editor *editor);
int ex_cmd_append(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_insert(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_change(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_delete(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_yank(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_put(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_copy(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_move(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_join(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_print(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_list(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_number(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_z(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_equals(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_mark(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_undo(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_write(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_wq(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_xit(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_quit(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_edit(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_file(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_read(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_next(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_args(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_rewind(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_shift(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_bang(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_scroll(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_visual(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_goto(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_unsupported(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_chdir(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_shell(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_suspend(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_version(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_execute_buffer(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_open(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_tag(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_preserve(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_recover(struct vi_editor *editor, struct ex_command *command);
int ex_args_set(struct vi_editor *editor, size_t count, char **names);
int ex_start_file(struct vi_editor *editor, const char *name);

/* ex-subst.c */
int ex_cmd_substitute(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_ampersand(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_tilde(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_global(struct vi_editor *editor, struct ex_command *command);
int ex_cmd_vglobal(struct vi_editor *editor, struct ex_command *command);

/* search.c */
int vi_search_parse(const char *input, int delimiter, char *pattern, size_t size, struct vi_search_offset *offset);
int vi_search_set(struct vi_editor *editor, const char *pattern, int backward);
int vi_search_find(struct vi_editor *editor, struct vi_position from, int backward, struct vi_position *found);

/* main.c */
int vi_signal_pending(struct vi_editor *editor);
void vi_suspend(struct vi_editor *editor);

#endif

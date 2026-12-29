/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the zedBSD userland ed editor structures and interfaces.
 */

#ifndef KERN_ED_EDITOR_H
#define KERN_ED_EDITOR_H

#include <regex.h>
#include <stddef.h>
#include <stdio.h>

/*
 * One line stored in an editor buffer.
 *
 * The byte length is kept beside the NUL-terminated copy so embedded NUL bytes
 * survive reading, printing, matching, substitution, and writing.  The id
 * tracks a line across moves and marks.
 */
struct ed_line {
	char *text;
	size_t length;
	unsigned long id;
	unsigned char selected;
};

/*
 * The ordered sequence of lines held by the editor.
 *
 * Line numbers are 1-based (1..count).  current == 0 means the buffer holds
 * no lines; after_line == 0 means before line 1 for insertion commands.
 */
struct ed_buffer {
	struct ed_line *lines;
	size_t count;
	size_t capacity;
	size_t current;
	unsigned long next_id;
};

/*
 * Command and text input source, backed by a FILE stream or an in-memory string.
 */
struct ed_input {
	FILE *stream;
	const char *text;
	size_t offset;
};

/*
 * Parsed 1-based address range (0 is allowed only before line 1).
 */
struct ed_range {
	size_t first;
	size_t last;
	int addressed;
	int count;
};

/*
 * Growable NUL-terminated byte buffer shared across ed modules.
 */
struct ed_text_builder {
	char *text;
	size_t length;
	size_t capacity;
};

/*
 * Top-level editor session state.
 */
struct ed_editor {
	struct ed_buffer buffer;
	struct ed_buffer undo;
	int have_undo;
	int modified;
	int error;
	int verbose;
	int silent;
	int prompt_enabled;
	const char *prompt;
	char *filename;
	regex_t pattern;
	int pattern_valid;
	char *last_replacement;
	int have_replacement;
	char *last_shell;
	char warned_cmd;
	int in_global;
	unsigned long marks[26];
	unsigned long undo_marks[26];
	char last_error[256];
};

void ed_buffer_init(struct ed_buffer *buffer);
void ed_buffer_free(struct ed_buffer *buffer);
int ed_buffer_copy(struct ed_buffer *destination, const struct ed_buffer *source);
void ed_buffer_move(struct ed_buffer *destination, struct ed_buffer *source);
int ed_buffer_insert(struct ed_buffer *buffer, size_t after_line, const char *text, size_t length);
int ed_buffer_delete(struct ed_buffer *buffer, size_t first, size_t last);
int ed_buffer_replace(struct ed_buffer *buffer, size_t line_no, const char *text, size_t length);
int ed_buffer_move_lines(struct ed_buffer *buffer, size_t first, size_t last, size_t dest);
int ed_buffer_copy_lines(struct ed_buffer *buffer, size_t first, size_t last, size_t dest);
size_t ed_buffer_find_id(const struct ed_buffer *buffer, unsigned long id);

int ed_builder_append(struct ed_text_builder *builder, const char *text, size_t length);
char *ed_delimited_copy(const char **cursor, char delimiter, int is_pattern, int may_end);
int ed_compile_pattern(struct ed_editor *editor, const char *text);
int ed_parse_address(struct ed_editor *editor, const char **cursor, size_t *address);
int ed_parse_range(struct ed_editor *editor, const char **cursor, struct ed_range *range);

int ed_substitute_range(struct ed_editor *editor, struct ed_input *input, struct ed_range range, const char *command, int snapshot);
int ed_editor_snapshot(struct ed_editor *editor);
int ed_print_lines(struct ed_editor *editor, size_t first, size_t last, char mode);

void ed_print_byte_count(const struct ed_editor *editor, size_t bytes);
int ed_edit_file(struct ed_editor *editor, const char *path, int is_startup);
int ed_read_file_at(struct ed_editor *editor, const char *path, size_t after_line);
int ed_write_file(struct ed_editor *editor, const char *path, size_t first, size_t last);
int ed_shell_command(struct ed_editor *editor, const char *raw);
int ed_execute_command(struct ed_editor *editor, struct ed_input *input, char *line, int *quit);
int ed_global_command(struct ed_editor *editor, struct ed_input *input, struct ed_range range, const char *command, int invert, int *quit);
int ed_global_interactive(struct ed_editor *editor, struct ed_input *input, struct ed_range range, const char *command, int invert, int *quit);
void ed_save_hup(const struct ed_editor *editor);
void ed_install_signals(void);
void ed_restore_default_signals(void);
int ed_interrupted(void);
int ed_hungup(void);

long ed_input_line(struct ed_input *input, char **line, size_t *capacity);
int ed_editor_fail(struct ed_editor *editor, const char *message);

#endif

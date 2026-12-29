/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements global (g, v) and interactive global (G, V) commands for ed.
 */

#include "userland/base/ed/editor.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void clear_selected(struct ed_buffer *buffer);
static int mark_selected(struct ed_editor *editor, struct ed_range range, int invert, size_t *marked_count);
static int find_next_selected(const struct ed_buffer *buffer, size_t start_index, size_t *found_index);
static int ends_with_unescaped_backslash(const char *text, size_t length);
static char *read_command_list(struct ed_input *input, const char *initial);
static int run_command_list(struct ed_editor *editor, const char *cmd_list, int *quit);
static void delete_selected_lines(struct ed_editor *editor);

/*
 * Executes g or v over range (default 1,$) using per-line selection flags.
 */
int
ed_global_command(
	struct ed_editor *editor,
	struct ed_input *input,
	struct ed_range range,
	const char *command,
	int invert,
	int *quit)
{
	char delimiter;
	char *pattern;
	char *cmd_list;
	size_t marked;
	size_t scan_index;
	size_t found_index;
	int status;

	/* Rejects nested global execution. */
	if (editor->in_global != 0) {
		errno = EINVAL;
		return ed_editor_fail(editor, "cannot nest global commands");
	}

	/* Validates and consumes the pattern delimiter. */
	delimiter = *command++;
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n' ||
	    delimiter == ' ' || delimiter == '\t') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid delimiter");
	}

	/* Extracts and compiles the selection regular expression. */
	pattern = ed_delimited_copy(&command, delimiter, 1, 0);
	if (pattern == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}
	status = ed_compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	/* Reads the possibly multi-line command list before checking buffer state. */
	cmd_list = read_command_list(input, command);
	if (cmd_list == NULL)
		return ed_editor_fail(editor, "invalid command list");

	if (editor->buffer.count == 0) {
		free(cmd_list);

		/* Succeeded: empty buffer has no lines to match. */
		return 0;
	}

	/* Marks matching (or non-matching for v) lines across the target range. */
	status = mark_selected(editor, range, invert, &marked);
	if (status != 0) {
		free(cmd_list);
		return -1;
	}

	if (marked == 0) {
		free(cmd_list);

		/* Succeeded: no lines matched the pattern. */
		return 0;
	}

	/* Takes one undo snapshot covering the entire global command. */
	status = ed_editor_snapshot(editor);
	if (status != 0) {
		clear_selected(&editor->buffer);
		free(cmd_list);
		return -1;
	}

	/* Compacts single-command deletions in one linear pass to avoid quadratic shifts. */
	if (strcmp(cmd_list, "d") == 0) {
		delete_selected_lines(editor);
		free(cmd_list);

		/* Succeeded: all marked lines were deleted. */
		return 0;
	}

	/* Visits each marked line in buffer order, tracking moves and ignoring deletions. */
	editor->in_global = 1;
	scan_index = 0;
	status = 0;
	while (!*quit && !ed_interrupted() &&
	       find_next_selected(&editor->buffer, scan_index, &found_index)) {
		editor->buffer.lines[found_index].selected = 0;
		editor->buffer.current = found_index + 1;
		scan_index = found_index;

		status = run_command_list(editor, cmd_list, quit);
		if (status != 0)
			break;
		if (scan_index > editor->buffer.count)
			scan_index = 0;
	}

	/* Clears any remaining marks so an interrupted or failed g leaves clean state. */
	clear_selected(&editor->buffer);
	editor->in_global = 0;
	free(cmd_list);

	if (status != 0)
		return -1;

	/* Succeeded: all marked lines were processed. */
	return 0;
}

/*
 * Executes interactive global (G or V) over range (default 1,$).
 */
int
ed_global_interactive(
	struct ed_editor *editor,
	struct ed_input *input,
	struct ed_range range,
	const char *command,
	int invert,
	int *quit)
{
	char delimiter;
	char *pattern;
	char *line;
	size_t capacity;
	long length;
	char *last_cmd;
	char *exec_copy;
	size_t marked;
	size_t scan_index;
	size_t found_index;
	int status;

	/* Rejects nested global execution. */
	if (editor->in_global != 0) {
		errno = EINVAL;
		return ed_editor_fail(editor, "cannot nest global commands");
	}

	/* Validates and consumes the pattern delimiter. */
	delimiter = *command++;
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n' ||
	    delimiter == ' ' || delimiter == '\t') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid delimiter");
	}

	/* Extracts the pattern and rejects unexpected trailing characters. */
	pattern = ed_delimited_copy(&command, delimiter, 1, 1);
	if (pattern == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}
	while (*command == ' ' || *command == '\t')
		command++;
	if (*command != '\0') {
		free(pattern);
		errno = EINVAL;
		return ed_editor_fail(editor, "unexpected trailing characters");
	}

	status = ed_compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	if (editor->buffer.count == 0) {
		/* Succeeded: empty buffer has no lines to match. */
		return 0;
	}

	/* Marks matching (or non-matching for V) lines across the target range. */
	status = mark_selected(editor, range, invert, &marked);
	if (status != 0)
		return -1;
	if (marked == 0) {
		/* Succeeded: no lines matched the pattern. */
		return 0;
	}

	/* Takes one undo snapshot covering the interactive global session. */
	status = ed_editor_snapshot(editor);
	if (status != 0) {
		clear_selected(&editor->buffer);
		return -1;
	}

	/* Prompts stdin with each marked line and executes one command per line. */
	editor->in_global = 2;
	scan_index = 0;
	line = NULL;
	capacity = 0;
	last_cmd = NULL;
	status = 0;
	while (!*quit && !ed_interrupted() &&
	       find_next_selected(&editor->buffer, scan_index, &found_index)) {
		editor->buffer.lines[found_index].selected = 0;
		editor->buffer.current = found_index + 1;
		scan_index = found_index;

		status = ed_print_lines(editor, found_index + 1, found_index + 1, 'p');
		if (status != 0)
			break;
		(void)fflush(stdout);

		length = ed_input_line(input, &line, &capacity);
		if (length < 0) {
			status = -1;
			break;
		}
		if (length == 0)
			break;
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		/* An empty line leaves the marked line unchanged and moves to the next. */
		if (line[0] == '\0')
			continue;

		if (strcmp(line, "&") == 0) {
			if (last_cmd == NULL) {
				status = ed_editor_fail(editor, "no previous command");
				break;
			}
			exec_copy = strdup(last_cmd);
		} else {
			free(last_cmd);
			last_cmd = strdup(line);
			if (last_cmd == NULL) {
				status = ed_editor_fail(editor, "out of memory");
				break;
			}
			exec_copy = strdup(line);
		}
		if (exec_copy == NULL) {
			status = ed_editor_fail(editor, "out of memory");
			break;
		}

		status = ed_execute_command(editor, input, exec_copy, quit);
		free(exec_copy);
		if (status != 0)
			break;

		if (scan_index > editor->buffer.count)
			scan_index = 0;
	}

	/* Releases temporary state and clears any remaining selection flags. */
	free(line);
	free(last_cmd);
	clear_selected(&editor->buffer);
	editor->in_global = 0;

	if (status != 0)
		return -1;

	/* Succeeded: interactive global command finished. */
	return 0;
}

/* Clears the selected flag on every line in buffer. */
static void
clear_selected(
	struct ed_buffer *buffer)
{
	size_t index;

	/* Resets each line's selection mark. */
	for (index = 0; index < buffer->count; index++)
		buffer->lines[index].selected = 0;
}

/* Marks matching (or non-matching) lines in range using REG_STARTEND for NUL safety. */
static int
mark_selected(
	struct ed_editor *editor,
	struct ed_range range,
	int invert,
	size_t *marked_count)
{
	regmatch_t match;
	size_t first;
	size_t last;
	size_t line_no;
	size_t count;
	int status;
	int matched;

	first = range.addressed ? range.first : 1;
	last = range.addressed ? range.last : editor->buffer.count;
	if (first == 0 || first > last || last > editor->buffer.count) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid address");
	}

	clear_selected(&editor->buffer);
	count = 0;

	/* Evaluates the compiled BRE across the full byte length of each line. */
	for (line_no = first; line_no <= last; line_no++) {
		match.rm_so = 0;
		match.rm_eo = (regoff_t)editor->buffer.lines[line_no - 1].length;
		status = regexec(&editor->pattern,
				 editor->buffer.lines[line_no - 1].text,
				 1,
				 &match,
				 REG_STARTEND);
		matched = 0;
		if (status == 0)
			matched = 1;
		if (matched != invert) {
			editor->buffer.lines[line_no - 1].selected = 1;
			count++;
		}
	}

	*marked_count = count;

	/* Succeeded: marked lines counted. */
	return 0;
}

/* Finds the next marked line from start_index, wrapping around once. */
static int
find_next_selected(
	const struct ed_buffer *buffer,
	size_t start_index,
	size_t *found_index)
{
	size_t index;
	size_t limit;

	if (buffer->count == 0)
		return 0;

	if (start_index > buffer->count)
		start_index = 0;

	/* Scans forward from start_index to the end of the buffer. */
	for (index = start_index; index < buffer->count; index++) {
		if (buffer->lines[index].selected != 0) {
			*found_index = index;

			/* Succeeded: found next marked line ahead. */
			return 1;
		}
	}

	/* Wraps around to lines moved earlier than start_index. */
	limit = start_index < buffer->count ? start_index : buffer->count;
	for (index = 0; index < limit; index++) {
		if (buffer->lines[index].selected != 0) {
			*found_index = index;

			/* Succeeded: found next marked line after wrap. */
			return 1;
		}
	}

	/* Reports that no marked lines remain. */
	return 0;
}

/* Reports whether text ends with an odd number of consecutive backslashes. */
static int
ends_with_unescaped_backslash(
	const char *text,
	size_t length)
{
	size_t count;

	count = 0;

	/* Counts trailing backslashes backwards from the end of the line. */
	while (length > 0 && text[length - 1] == '\\') {
		count++;
		length--;
	}

	if ((count & 1U) != 0)
		return 1;

	/* Reports an even number of trailing backslashes. */
	return 0;
}

/* Reads a possibly \-continued command list for g or v. */
static char *
read_command_list(
	struct ed_input *input,
	const char *initial)
{
	struct ed_text_builder builder;
	char *extra;
	size_t extra_cap;
	long extra_len;
	const char *piece;
	size_t length;

	memset(&builder, 0, sizeof(builder));
	extra = NULL;
	extra_cap = 0;
	piece = initial;
	length = strlen(piece);

	/* Joins lines ending in an unescaped backslash into one command list. */
	for (;;) {
		if (ends_with_unescaped_backslash(piece, length)) {
			if (ed_builder_append(&builder, piece, length - 1) != 0 ||
			    ed_builder_append(&builder, "\n", 1) != 0)
				goto fail;

			extra_len = ed_input_line(input, &extra, &extra_cap);
			if (extra_len < 0)
				goto fail;
			if (extra_len == 0)
				break;
			if (extra[extra_len - 1] == '\n')
				extra[--extra_len] = '\0';
			piece = extra;
			length = (size_t)extra_len;
		} else {
			if (ed_builder_append(&builder, piece, length) != 0)
				goto fail;
			break;
		}
	}

	free(extra);

	/* An empty command list defaults to printing the current line. */
	if (builder.text == NULL || builder.text[0] == '\0') {
		free(builder.text);
		return strdup("p");
	}

	/* Succeeded: returns the assembled command list. */
	return builder.text;

fail:
	free(extra);
	free(builder.text);

	/* Reports a memory or read error while collecting the command list. */
	return NULL;
}

/* Executes every command in cmd_list sequentially for the current marked line. */
static int
run_command_list(
	struct ed_editor *editor,
	const char *cmd_list,
	int *quit)
{
	struct ed_input list_input;
	char *line;
	size_t capacity;
	long length;
	int status;

	memset(&list_input, 0, sizeof(list_input));
	list_input.text = cmd_list;
	line = NULL;
	capacity = 0;
	status = 0;

	/* Reads and runs each line of cmd_list until exhausted, quit, or interrupted. */
	while (!*quit && !ed_interrupted() &&
	       (length = ed_input_line(&list_input, &line, &capacity)) > 0) {
		if (line[length - 1] == '\n')
			line[--length] = '\0';
		status = ed_execute_command(editor, &list_input, line, quit);
		if (status != 0)
			break;
	}

	free(line);

	if (length < 0 || status != 0)
		return -1;

	/* Succeeded: command list finished for this marked line. */
	return 0;
}

/* Deletes every marked line in one linear compaction pass. */
static void
delete_selected_lines(
	struct ed_editor *editor)
{
	size_t read_idx;
	size_t write_idx;
	size_t last_deleted_pos;

	write_idx = 0;
	last_deleted_pos = 0;

	/* Frees marked lines and slides unmarked lines down without repeated shifts. */
	for (read_idx = 0; read_idx < editor->buffer.count; read_idx++) {
		if (editor->buffer.lines[read_idx].selected != 0) {
			free(editor->buffer.lines[read_idx].text);
			last_deleted_pos = write_idx;
		} else {
			editor->buffer.lines[read_idx].selected = 0;
			if (write_idx != read_idx)
				editor->buffer.lines[write_idx] = editor->buffer.lines[read_idx];
			write_idx++;
		}
	}

	editor->buffer.count = write_idx;
	if (write_idx == 0)
		editor->buffer.current = 0;
	else if (last_deleted_pos < write_idx)
		editor->buffer.current = last_deleted_pos + 1;
	else
		editor->buffer.current = write_idx;
	editor->modified = 1;
}

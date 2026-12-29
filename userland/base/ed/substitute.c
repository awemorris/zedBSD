/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the ed substitute (s) command, including count/g/p/l/n flags,
 * omitted closing delimiter, % previous replacement, and \-newline splitting.
 */

#include "userland/base/common/multibyte.h"
#include "userland/base/ed/editor.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static char *read_replacement(struct ed_input *input, const char **cursor, char delimiter, int *closed, char **extra_flags);
static int substitute_line(struct ed_editor *editor, size_t line_no, const char *replacement, unsigned long nth, int global, size_t *added_lines);
static int append_replacement(struct ed_text_builder *builder, const char *replacement, const char *source, const regmatch_t matches[10]);

/*
 * Applies a substitution over the 1-based range.
 *
 * Returns 1 if any line changed, 0 if no line matched, or -1 on error.
 */
int
ed_substitute_range(
	struct ed_editor *editor,
	struct ed_input *input,
	struct ed_range range,
	const char *command,
	int snapshot)
{
	char delimiter;
	char *pattern;
	char *replacement;
	char *extra_flags;
	char *saved_copy;
	const char *effective;
	const char *flags_cursor;
	int closed;
	int global;
	char print_mode;
	unsigned long nth;
	unsigned long value;
	unsigned digit;
	int status;
	size_t line_no;
	size_t last_line;
	size_t last_changed;
	size_t added;
	int changed;

	/* Rejects missing or disallowed delimiter characters. */
	delimiter = *command++;
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '\n' ||
	    delimiter == ' ' || delimiter == '\t') {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid delimiter");
	}

	/* Parses pattern and replacement (replacement may span lines via \-newline). */
	pattern = ed_delimited_copy(&command, delimiter, 1, 0);
	if (pattern == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}

	closed = 0;
	extra_flags = NULL;
	replacement = read_replacement(input, &command, delimiter, &closed, &extra_flags);
	if (replacement == NULL) {
		free(pattern);
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid replacement");
	}

	/* Parses optional flags in any order: count, g, p, l, n. */
	global = 0;
	print_mode = closed ? '\0' : 'p';
	nth = 0;
	flags_cursor = extra_flags != NULL ? extra_flags : command;
	while (*flags_cursor != '\0') {
		if (*flags_cursor == ' ' || *flags_cursor == '\t') {
			flags_cursor++;
		} else if (*flags_cursor == 'g') {
			global = 1;
			flags_cursor++;
		} else if (*flags_cursor == 'p' || *flags_cursor == 'l' ||
			   *flags_cursor == 'n') {
			print_mode = *flags_cursor++;
		} else if (*flags_cursor >= '1' && *flags_cursor <= '9') {
			if (nth != 0) {
				free(pattern);
				free(replacement);
				free(extra_flags);
				errno = EINVAL;
				return ed_editor_fail(editor, "duplicate count flag");
			}
			value = 0;
			while (*flags_cursor >= '0' && *flags_cursor <= '9') {
				digit = (unsigned)(*flags_cursor - '0');
				if (value > (ULONG_MAX - digit) / 10UL) {
					free(pattern);
					free(replacement);
					free(extra_flags);
					errno = EINVAL;
					return ed_editor_fail(editor, "count overflow");
				}
				value = value * 10UL + digit;
				flags_cursor++;
			}
			nth = value;
		} else {
			free(pattern);
			free(replacement);
			free(extra_flags);
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid flag");
		}
	}
	free(extra_flags);

	/* Handles % (reuse previous replacement) or remembers this replacement. */
	if (strcmp(replacement, "%") == 0) {
		if (!editor->have_replacement) {
			free(pattern);
			free(replacement);
			errno = EINVAL;
			return ed_editor_fail(editor, "no previous replacement");
		}
		effective = editor->last_replacement;
	} else {
		saved_copy = strdup(replacement);
		if (saved_copy == NULL) {
			free(pattern);
			free(replacement);
			return ed_editor_fail(editor, "out of memory");
		}
		free(editor->last_replacement);
		editor->last_replacement = saved_copy;
		editor->have_replacement = 1;
		effective = editor->last_replacement;
	}
	free(replacement);

	/* Compiles or reuses the remembered regular expression. */
	status = ed_compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	/* Snapshots buffer and marks before modifying any line. */
	if (snapshot && ed_editor_snapshot(editor) != 0)
		return -1;

	changed = 0;
	last_changed = 0;
	last_line = range.last;
	status = 0;

	/* Applies substitution to every line in the range, tracking split lines. */
	for (line_no = range.first; line_no <= last_line; line_no++) {
		added = 0;
		status = substitute_line(editor, line_no, effective, nth, global, &added);
		if (status < 0)
			break;
		if (status > 0) {
			changed = 1;
			editor->modified = 1;
			line_no += added;
			last_line += added;
			last_changed = line_no;
		}
	}

	if (status < 0)
		return -1;
	if (!changed)
		return 0;

	editor->modified = 1;
	editor->buffer.current = last_changed;

	/* Prints the last modified line when requested or closing delimiter was omitted. */
	if (print_mode != '\0') {
		if (ed_print_lines(editor, last_changed, last_changed, print_mode) != 0)
			return -1;
	}

	/* Succeeded: one or more substitutions were applied. */
	return 1;
}

/*
 * Reads a replacement string up to delimiter or end of line, joining
 * backslash-newline continuations into embedded '\n' characters.
 */
static char *
read_replacement(
	struct ed_input *input,
	const char **cursor,
	char delimiter,
	int *closed,
	char **extra_flags)
{
	struct ed_text_builder builder;
	const char *text;
	char *extra;
	size_t extra_cap;
	long extra_len;

	memset(&builder, 0, sizeof(builder));
	text = *cursor;
	extra = NULL;
	extra_cap = 0;
	*closed = 0;
	*extra_flags = NULL;

	/* Accumulates characters until delimiter, expanding trailing \-newline. */
	while (*text != '\0' && *text != delimiter) {
		if (*text == '\\' && text[1] == '\0') {
			if (ed_builder_append(&builder, "\n", 1) != 0)
				goto fail;
			extra_len = ed_input_line(input, &extra, &extra_cap);
			if (extra_len <= 0)
				goto fail;
			if (extra[extra_len - 1] == '\n')
				extra[extra_len - 1] = '\0';
			text = extra;
		} else if (*text == '\\' && text[1] != '\0') {
			if (ed_builder_append(&builder, text, 2) != 0)
				goto fail;
			text += 2;
		} else {
			if (ed_builder_append(&builder, text, 1) != 0)
				goto fail;
			text++;
		}
	}

	/* Records whether the closing delimiter appeared and captures trailing flags. */
	if (*text == delimiter) {
		*closed = 1;
		text++;
		if (extra == NULL) {
			*cursor = text;
		} else {
			*cursor = "";
			if (*text != '\0') {
				*extra_flags = strdup(text);
				if (*extra_flags == NULL)
					goto fail;
			}
		}
	} else {
		*closed = 0;
		*cursor = extra == NULL ? text : "";
	}

	free(extra);
	if (builder.text == NULL)
		builder.text = strdup("");

	/* Succeeded: replacement template parsed. */
	return builder.text;

fail:
	free(extra);
	free(builder.text);

	/* Reports a malformed replacement or unexpected EOF. */
	return NULL;
}

/*
 * Substitutes matches on 1-based line_no, splitting the line on any embedded
 * '\n' produced by the replacement while preserving embedded NUL bytes.
 */
static int
substitute_line(
	struct ed_editor *editor,
	size_t line_no,
	const char *replacement,
	unsigned long nth,
	int global,
	size_t *added_lines)
{
	int flags;
	regmatch_t matches[10];
	int status;
	const char *line;
	size_t offset;
	size_t length;
	size_t match_start;
	size_t match_end;
	size_t previous_end;
	size_t next;
	unsigned long occurrence;
	struct ed_text_builder output;
	int have_previous;
	int changed;
	int do_replace;
	const char *seg_start;
	const char *nl;
	size_t remaining;
	size_t seg_len;
	size_t insert_at;

	line = editor->buffer.lines[line_no - 1].text;
	length = editor->buffer.lines[line_no - 1].length;
	offset = 0;
	previous_end = 0;
	occurrence = 0;
	memset(&output, 0, sizeof(output));
	have_previous = 0;
	changed = 0;
	*added_lines = 0;

	/* Matches from left to right across the full byte span (preserving NULs). */
	for (;;) {
		flags = REG_STARTEND;
		if (offset > 0)
			flags |= REG_NOTBOL;
		matches[0].rm_so = (regoff_t)offset;
		matches[0].rm_eo = (regoff_t)length;
		status = regexec(&editor->pattern, line, 10, matches, flags);

		if (status == REG_NOMATCH)
			break;
		if (status != 0)
			goto fail;

		match_start = (size_t)matches[0].rm_so;
		match_end = (size_t)matches[0].rm_eo;

		/* Skips an empty match immediately following the previous match. */
		if (match_start == match_end && have_previous &&
		    match_start == previous_end) {
			if (match_start >= length)
				break;
			next = multibyte_next(line, length, match_start, NULL);
			if (ed_builder_append(&output, line + match_start,
					      next - match_start) != 0)
				goto fail;
			offset = next;
			continue;
		}

		/* Determines whether this occurrence should be replaced. */
		occurrence++;
		do_replace = 0;
		if (nth == 0) {
			do_replace = 1;
		} else if (global) {
			if (occurrence >= nth)
				do_replace = 1;
		} else {
			if (occurrence == nth)
				do_replace = 1;
		}

		if (ed_builder_append(&output, line + offset,
				      match_start - offset) != 0)
			goto fail;

		if (do_replace) {
			if (append_replacement(&output, replacement, line, matches) != 0)
				goto fail;
			changed = 1;
		} else {
			if (ed_builder_append(&output, line + match_start,
					      match_end - match_start) != 0)
				goto fail;
		}

		offset = match_end;
		have_previous = 1;
		previous_end = match_end;

		if (!global && ((nth == 0 && changed) || (nth != 0 && occurrence >= nth)))
			break;

		/* Advances past one character after a zero-length match. */
		if (match_start == match_end) {
			if (offset >= length)
				break;
			next = multibyte_next(line, length, offset, NULL);
			if (ed_builder_append(&output, line + offset,
					      next - offset) != 0)
				goto fail;
			offset = next;
		}
	}

	/* Leaves the line untouched if no occurrence was replaced. */
	if (!changed) {
		free(output.text);
		return 0;
	}

	/* Appends the remaining bytes after the last match. */
	if (ed_builder_append(&output, line + offset, length - offset) != 0)
		goto fail;

	/* Splits on embedded '\n' bytes while preserving any embedded NUL bytes. */
	seg_start = output.text;
	remaining = output.length;
	nl = memchr(seg_start, '\n', remaining);
	if (nl == NULL) {
		if (ed_buffer_replace(&editor->buffer, line_no,
				      seg_start, remaining) != 0)
			goto fail;
	} else {
		seg_len = (size_t)(nl - seg_start);
		if (ed_buffer_replace(&editor->buffer, line_no,
				      seg_start, seg_len) != 0)
			goto fail;
		insert_at = line_no;
		remaining -= seg_len + 1;
		seg_start = nl + 1;
		while ((nl = memchr(seg_start, '\n', remaining)) != NULL) {
			seg_len = (size_t)(nl - seg_start);
			if (ed_buffer_insert(&editor->buffer, insert_at++,
					     seg_start, seg_len) != 0)
				goto fail;
			(*added_lines)++;
			remaining -= seg_len + 1;
			seg_start = nl + 1;
		}
		if (ed_buffer_insert(&editor->buffer, insert_at,
				     seg_start, remaining) != 0)
			goto fail;
		(*added_lines)++;
	}

	free(output.text);

	/* Succeeded: substitution applied to line_no. */
	return 1;

fail:
	free(output.text);

	/* Reports substitution failure. */
	return -1;
}

/* Appends an expanded replacement string to builder. */
static int
append_replacement(
	struct ed_text_builder *builder,
	const char *replacement,
	const char *source,
	const regmatch_t matches[10])
{
	int group;
	const char *cursor;

	cursor = replacement;

	/* Expands &, \0..\9, and escaped literal characters. */
	while (*cursor != '\0') {
		group = -1;
		if (*cursor == '&') {
			group = 0;
		} else if (*cursor == '\\' && cursor[1] >= '0' &&
			   cursor[1] <= '9') {
			group = cursor[1] - '0';
			cursor++;
		} else if (*cursor == '\\' && cursor[1] != '\0') {
			cursor++;
			if (ed_builder_append(builder, cursor++, 1) != 0)
				return -1;
			continue;
		}

		if (group >= 0) {
			if (matches[group].rm_so >= 0 &&
			    ed_builder_append(builder,
					      source + matches[group].rm_so,
					      (size_t)(matches[group].rm_eo -
						       matches[group].rm_so)) != 0)
				return -1;
			cursor++;
		} else if (ed_builder_append(builder, cursor++, 1) != 0) {
			return -1;
		}
	}

	/* Succeeded: replacement expanded. */
	return 0;
}

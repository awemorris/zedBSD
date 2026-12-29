/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements address parsing, regex search, and pattern compilation for ed.
 */

#include "userland/base/ed/editor.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int parse_decimal(const char **cursor, long long *value);
static int search_address(struct ed_editor *editor, const char **cursor, size_t *address);
static int apply_offset(long long *value, long long delta);

/*
 * Appends length bytes from text to builder.
 */
int
ed_builder_append(
	struct ed_text_builder *builder,
	const char *text,
	size_t length)
{
	size_t capacity;
	size_t needed;
	char *grown;

	/* Guards against overflow when adding payload and NUL terminator. */
	if (length > SIZE_MAX - builder->length - 1) {
		errno = EOVERFLOW;
		return -1;
	}
	needed = builder->length + length + 1;

	/* Grows builder->text exponentially to fit needed bytes. */
	if (needed > builder->capacity) {
		capacity = builder->capacity == 0 ? 128 : builder->capacity;
		while (capacity < needed) {
			if (capacity > SIZE_MAX / 2) {
				capacity = needed;
				break;
			}
			capacity *= 2;
		}
		grown = realloc(builder->text, capacity);
		if (grown == NULL)
			return -1;
		builder->text = grown;
		builder->capacity = capacity;
	}

	memcpy(builder->text + builder->length, text, length);
	builder->length += length;
	builder->text[builder->length] = '\0';

	/* Succeeded: the bytes are appended. */
	return 0;
}

/*
 * Copies a delimited field from *cursor and advances *cursor past the delimiter.
 *
 * When is_pattern is nonzero, an escaped delimiter is unescaped unless the
 * delimiter itself is a BRE metacharacter.  When may_end is nonzero, end of
 * line may terminate the field without a closing delimiter.
 */
char *
ed_delimited_copy(
	const char **cursor,
	char delimiter,
	int is_pattern,
	int may_end)
{
	struct ed_text_builder builder;
	const char *text;
	int bre_special;
	int status;

	memset(&builder, 0, sizeof(builder));
	text = *cursor;
	bre_special = (strchr(".[]*^$\\", delimiter) != NULL);

	/* Copies characters until the closing delimiter or end of line. */
	while (*text != '\0' && *text != delimiter) {
		if (*text == '\\' && text[1] != '\0') {
			/* Strips the escape before a non-special BRE delimiter. */
			if (is_pattern && text[1] == delimiter && !bre_special)
				status = ed_builder_append(&builder, text + 1, 1);
			else
				status = ed_builder_append(&builder, text, 2);
			if (status != 0)
				goto fail;
			text += 2;
		} else {
			status = ed_builder_append(&builder, text, 1);
			if (status != 0)
				goto fail;
			text++;
		}
	}

	/* Consumes the delimiter, or accepts end of line when permitted. */
	if (*text == delimiter) {
		*cursor = text + 1;
	} else if (may_end && *text == '\0') {
		*cursor = text;
	} else {
		errno = EINVAL;
		goto fail;
	}

	/* Returns an empty string when nothing lay between the delimiters. */
	if (builder.text == NULL)
		builder.text = strdup("");

	/* Succeeded: returns the allocated copy. */
	return builder.text;

fail:
	free(builder.text);

	/* Reports that no delimited string could be copied. */
	return NULL;
}

/*
 * Compiles text as the editor's remembered BRE, or reuses the previous one
 * when text is empty.  A compilation error preserves the previous BRE.
 */
int
ed_compile_pattern(
	struct ed_editor *editor,
	const char *text)
{
	regex_t compiled;
	int status;

	/* Reuses the last successfully compiled BRE when text is empty. */
	if (text[0] == '\0') {
		if (!editor->pattern_valid) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no previous pattern");
		}

		/* Succeeded: the previously compiled BRE remains active. */
		return 0;
	}

	/* Compiles into a temporary regex_t so failure leaves the old pattern intact. */
	status = regcomp(&compiled, text, 0);
	if (status != 0) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}

	/* Replaces the remembered BRE only after clean compilation. */
	if (editor->pattern_valid)
		regfree(&editor->pattern);
	editor->pattern = compiled;
	editor->pattern_valid = 1;

	/* Succeeded: the new BRE is active. */
	return 0;
}

/*
 * Parses one 1-based address with optional offsets.
 *
 * Returns 1 if an address was parsed, 0 if none was present, or -1 on error.
 */
int
ed_parse_address(
	struct ed_editor *editor,
	const char **cursor,
	size_t *address)
{
	const char *text;
	long long value;
	long long step;
	int have_base;
	int sign;
	int had_space;
	size_t found;
	unsigned char mark_ch;

	/* Skips leading blanks before checking for an address. */
	text = *cursor;
	while (*text == ' ' || *text == '\t')
		text++;

	have_base = 0;
	value = 0;

	/* Parses the optional address base: ., $, number, /re/, ?re?, or 'x. */
	if (*text == '.') {
		if (editor->buffer.current == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		value = (long long)editor->buffer.current;
		text++;
		have_base = 1;
	} else if (*text == '$') {
		if (editor->buffer.count == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		value = (long long)editor->buffer.count;
		text++;
		have_base = 1;
	} else if (*text >= '0' && *text <= '9') {
		if (parse_decimal(&text, &value) != 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		have_base = 1;
	} else if (*text == '/' || *text == '?') {
		if (search_address(editor, &text, &found) != 0)
			return -1;
		value = (long long)found;
		have_base = 1;
	} else if (*text == '\'') {
		mark_ch = (unsigned char)text[1];
		if (mark_ch < 'a' || mark_ch > 'z') {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid mark");
		}
		found = ed_buffer_find_id(&editor->buffer, editor->marks[mark_ch - 'a']);
		if (found == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		value = (long long)found;
		text += 2;
		have_base = 1;
	}

	/* Parses zero or more signed offsets (+n, -n, +, -, or blank-separated n). */
	for (;;) {
		had_space = 0;
		while (*text == ' ' || *text == '\t') {
			had_space = 1;
			text++;
		}

		/* Applies an explicit +/- offset or a bare number after whitespace. */
		if (*text == '+' || *text == '-') {
			sign = *text == '+' ? 1 : -1;
			text++;
			if (!have_base) {
				if (editor->buffer.current == 0) {
					errno = EINVAL;
					return ed_editor_fail(editor, "invalid address");
				}
				value = (long long)editor->buffer.current;
				have_base = 1;
			}
			if (*text >= '0' && *text <= '9') {
				if (parse_decimal(&text, &step) != 0) {
					errno = EINVAL;
					return ed_editor_fail(editor, "invalid address");
				}
			} else {
				step = 1;
			}
			if (apply_offset(&value, sign > 0 ? step : -step) != 0) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
		} else if (have_base && had_space && *text >= '0' && *text <= '9') {
			if (parse_decimal(&text, &step) != 0) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
			if (apply_offset(&value, step) != 0) {
				errno = EINVAL;
				return ed_editor_fail(editor, "invalid address");
			}
		} else {
			break;
		}
	}

	/* Reports absence of an address without advancing *cursor. */
	if (!have_base)
		return 0;

	/* Rejects addresses outside 0..count (callers validate whether 0 is allowed). */
	if (value < 0 || (uint64_t)value > (uint64_t)editor->buffer.count) {
		errno = EINVAL;
		return ed_editor_fail(editor, "address out of range");
	}

	*address = (size_t)value;
	*cursor = text;

	/* Succeeded: one address was parsed. */
	return 1;
}

/*
 * Parses an optional address range (including %, , and ; chains).
 *
 * Restores editor->buffer.current on error.
 */
int
ed_parse_range(
	struct ed_editor *editor,
	const char **cursor,
	struct ed_range *range)
{
	const char *text;
	size_t saved_current;
	size_t first;
	size_t second;
	size_t address;
	int have_first;
	int have_second;
	int parsed;
	char separator;

	text = *cursor;
	saved_current = editor->buffer.current;
	memset(range, 0, sizeof(*range));

	/* Skips leading blanks before checking for % or an address list. */
	while (*text == ' ' || *text == '\t')
		text++;

	/* Accepts % as shorthand for 1,$ on a non-empty buffer. */
	if (*text == '%') {
		if (editor->buffer.count == 0) {
			errno = EINVAL;
			return ed_editor_fail(editor, "invalid address");
		}
		range->first = 1;
		range->last = editor->buffer.count;
		range->addressed = 1;
		range->count = 2;
		text++;
		while (*text == ' ' || *text == '\t')
			text++;
		*cursor = text;

		/* Succeeded: whole buffer addressed. */
		return 0;
	}

	have_first = 0;
	have_second = 0;
	first = 0;
	second = 0;

	/* Parses an optional leading address before any separator. */
	parsed = ed_parse_address(editor, &text, &address);
	if (parsed < 0)
		goto fail;
	if (parsed > 0) {
		first = address;
		second = address;
		have_first = 1;
		range->count = 1;
	}

	/* Loops over , and ; separators, retaining the final pair. */
	for (;;) {
		while (*text == ' ' || *text == '\t')
			text++;
		if (*text != ',' && *text != ';')
			break;
		separator = *text++;

		/* Supplies the omitted left side or shifts the previous second address. */
		if (!have_first) {
			if (separator == ',') {
				if (editor->buffer.count == 0) {
					errno = EINVAL;
					(void)ed_editor_fail(editor, "invalid address");
					goto fail;
				}
				first = 1;
			} else {
				if (editor->buffer.current == 0) {
					errno = EINVAL;
					(void)ed_editor_fail(editor, "invalid address");
					goto fail;
				}
				first = editor->buffer.current;
			}
			have_first = 1;
		} else if (have_second) {
			first = second;
		}

		/* Updates current line before evaluating the right side of a semicolon. */
		if (separator == ';')
			editor->buffer.current = first;

		/* Parses the right-hand address, or fills in the separator default. */
		parsed = ed_parse_address(editor, &text, &address);
		if (parsed < 0)
			goto fail;
		if (parsed > 0) {
			second = address;
			have_second = 1;
			range->count = 2;
		} else {
			if (range->count == 0) {
				if (editor->buffer.count == 0) {
					errno = EINVAL;
					(void)ed_editor_fail(editor, "invalid address");
					goto fail;
				}
				second = editor->buffer.count;
			} else {
				second = first;
			}
			have_second = 1;
			range->count = 2;
		}
	}

	/* Returns the unaddressed default when no address or separator appeared. */
	if (!have_first) {
		range->first = editor->buffer.current;
		range->last = editor->buffer.current;
		range->addressed = 0;
		range->count = 0;
		*cursor = text;

		/* Succeeded: no address was present. */
		return 0;
	}

	if (!have_second)
		second = first;

	/* Rejects a reversed range. */
	if (first > second) {
		errno = EINVAL;
		(void)ed_editor_fail(editor, "invalid address");
		goto fail;
	}

	range->first = first;
	range->last = second;
	range->addressed = 1;
	*cursor = text;

	/* Succeeded: address range parsed. */
	return 0;

fail:
	editor->buffer.current = saved_current;

	/* Reports a malformed or out-of-range address list. */
	return -1;
}

/* Parses an unsigned decimal integer into a non-negative long long. */
static int
parse_decimal(
	const char **cursor,
	long long *value)
{
	const char *text;
	long long result;
	unsigned digit;

	text = *cursor;
	result = 0;

	/* Accumulates ASCII digits while guarding against LLONG_MAX overflow. */
	while (*text >= '0' && *text <= '9') {
		digit = (unsigned)(*text - '0');
		if (result > (LLONG_MAX - (long long)digit) / 10)
			return -1;
		result = result * 10 + (long long)digit;
		text++;
	}

	*value = result;
	*cursor = text;

	/* Succeeded: parsed decimal integer. */
	return 0;
}

/* Searches forward (/) or backward (?) with wraparound for a BRE match. */
static int
search_address(
	struct ed_editor *editor,
	const char **cursor,
	size_t *address)
{
	regmatch_t match;
	char delimiter;
	char *pattern;
	size_t count;
	size_t step;
	size_t line_no;
	int status;

	delimiter = **cursor;
	(*cursor)++;

	/* Extracts and compiles the delimited search pattern. */
	pattern = ed_delimited_copy(cursor, delimiter, 1, 1);
	if (pattern == NULL) {
		errno = EINVAL;
		return ed_editor_fail(editor, "invalid pattern");
	}
	status = ed_compile_pattern(editor, pattern);
	free(pattern);
	if (status != 0)
		return -1;

	/* Refuses a search when the buffer is empty. */
	count = editor->buffer.count;
	if (count == 0 || editor->buffer.current == 0) {
		errno = EINVAL;
		return ed_editor_fail(editor, "no match");
	}

	/* Probes up to count lines, wrapping around and checking current last. */
	line_no = editor->buffer.current;
	for (step = 0; step < count; step++) {
		if (delimiter == '/')
			line_no = (line_no < count) ? line_no + 1 : 1;
		else
			line_no = (line_no > 1) ? line_no - 1 : count;

		/* Passes the full byte span so embedded NULs do not truncate matching. */
		match.rm_so = 0;
		match.rm_eo = (regoff_t)editor->buffer.lines[line_no - 1].length;
		status = regexec(&editor->pattern,
				 editor->buffer.lines[line_no - 1].text,
				 1,
				 &match,
				 REG_STARTEND);
		if (status == 0) {
			*address = line_no;

			/* Succeeded: found a matching line. */
			return 0;
		}
	}

	/* Reports that no line matched the search pattern. */
	errno = EINVAL;
	return ed_editor_fail(editor, "no match");
}

/* Adds delta to *value with signed 64-bit overflow checking. */
static int
apply_offset(
	long long *value,
	long long delta)
{
	if (delta > 0 && *value > LLONG_MAX - delta)
		return -1;
	if (delta < 0 && *value < LLONG_MIN - delta)
		return -1;
	*value += delta;

	/* Succeeded: offset applied without overflow. */
	return 0;
}

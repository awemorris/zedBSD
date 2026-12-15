/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The addresses in front of an ex command, and the regular expressions
 * that addresses, substitution and global commands search with.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int parse_one(struct vi_editor *editor, const char **text, size_t current, size_t *line, int *found);
static int parse_search(struct vi_editor *editor, const char **text, size_t current, size_t *line);
static int search_lines(struct vi_editor *editor, const char *pattern, int backward, size_t current, size_t *line);
static int translate(struct vi_editor *editor, const char *pattern, struct ex_string *out);
static int copy_bracket(const char *pattern, size_t *index, struct ex_string *out);
static int append_literal(struct ex_string *out, const char *text);
static int is_word_byte(unsigned char byte);

/*
 * Reads the addresses typed before a command's name and moves the text
 * past them.
 *
 * At most two addresses are kept: the last two typed.  The command gets
 * address_count 0, 1 or 2 and the line numbers in first and last, where
 * 0 is the place before the first line.  A % stands for the whole buffer
 * and a ; makes the address before it the current line.  Returns 0, or -1
 * after an error was reported.
 */
int
ex_parse_addresses(
	struct vi_editor *editor,
	const char **text,
	struct ex_command *command)
{
	const char *position;
	size_t values[EX_ADDRESS_LIMIT];
	size_t current;
	size_t line;
	size_t last_line;
	int pushed;
	int found;
	int pending;
	int error;

	/* Starts with no address read; the current line is the first base. */
	position = *text;
	pushed = 0;
	pending = 0;
	values[0] = 0;
	values[1] = 0;
	current = ex_current_line(editor);
	last_line = ex_line_count(editor);

	/* Reads one address after another, separated by , or ;. */
	for (;;) {
		/* Skips the blanks before the address. */
		while (*position == ' ' || *position == '\t') {
			position++;
		}

		/* A % is the first and the last line together. */
		if (*position == '%') {
			values[0] = 1;
			values[1] = last_line;
			if (last_line == 0) {
				values[0] = 0;
			}
			pushed = 2;
			position++;
			break;
		}

		/* Reads the address, if there is one. */
		found = 0;
		line = 0;
		error = parse_one(editor, &position, current, &line, &found);
		if (error != 0) {
			return -1;
		}

		/* Skips the blanks after the address. */
		while (*position == ' ' || *position == '\t') {
			position++;
		}

		/* A separator follows: a missing address before it is the current line. */
		if (*position == ',' || *position == ';') {
			if (!found) {
				line = current;
			}

			/* Keeps the address; the first one is dropped when a third comes. */
			values[0] = values[1];
			values[1] = line;
			if (pushed < EX_ADDRESS_LIMIT) {
				pushed++;
			}

			/* A semicolon makes the address the current line for what follows. */
			if (*position == ';') {
				if (line > last_line) {
					ex_error(editor, "Address out of range");
					return -1;
				}

				current = line;
				ex_set_current(editor, line);
			}

			position++;
			pending = 1;
			continue;
		}

		/* The last address ends the list. */
		if (found) {
			values[0] = values[1];
			values[1] = line;
			if (pushed < EX_ADDRESS_LIMIT) {
				pushed++;
			}
			pending = 0;
		}

		break;
	}

	/* An address list that ends with a separator has the current line after it. */
	if (pending) {
		values[0] = values[1];
		values[1] = current;
		if (pushed < EX_ADDRESS_LIMIT) {
			pushed++;
		}
	}

	/* Hands the last two addresses to the command. */
	command->address_count = pushed;
	if (pushed == 1) {
		command->first = values[1];
		command->last = values[1];
	} else if (pushed == 2) {
		command->first = values[0];
		command->last = values[1];
	}

	/* Moves the text past what was read. */
	*text = position;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the address that says where a copy or a move goes.
 *
 * The text moves past it.  Line 0, the place before the first line, is
 * allowed.  Returns 0, or -1 after an error was reported.
 */
int
ex_parse_destination(
	struct vi_editor *editor,
	const char **text,
	size_t *line)
{
	size_t current;
	size_t last_line;
	int found;
	int error;

	/* Reads the address. */
	current = ex_current_line(editor);
	found = 0;
	*line = 0;
	error = parse_one(editor, text, current, line, &found);
	if (error != 0) {
		return -1;
	}

	/* The command needs the address. */
	if (!found) {
		ex_error(editor, "Missing destination address");
		return -1;
	}

	/* The place must exist. */
	last_line = ex_line_count(editor);
	if (*line > last_line) {
		ex_error(editor, "Address out of range");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Compiles the regular expression an ex command was given.
 *
 * The text is a basic regular expression.  With the magic option off the
 * characters . [ and * are ordinary unless a backslash is in front of
 * them, and a ~ matches the text of the last replacement.  The ignorecase
 * option makes the match ignore case.  Returns 0, or -1 after an error
 * was reported.
 */
int
ex_re_compile(
	struct vi_editor *editor,
	const char *pattern,
	struct ex_regex *regex)
{
	struct ex_string translated;
	char reason[128];
	int flags;
	int status;
	int error;

	/* Rewrites the pattern as a plain basic regular expression. */
	ex_string_init(&translated);
	error = translate(editor, pattern, &translated);
	if (error != 0) {
		ex_string_free(&translated);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* An expression that starts with a word boundary needs the context check when matching later. */
	regex->leading_word = 0;
	if (translated.length >= 2 && translated.data[0] == '\\') {
		if (translated.data[1] == '<' || translated.data[1] == 'b') {
			regex->leading_word = 1;
		}
	}

	/* Compiles it. */
	flags = 0;
	if (editor->options.ignorecase) {
		flags = REG_ICASE;
	}
	status = regcomp(&regex->compiled, translated.data, flags);
	ex_string_free(&translated);
	if (status != 0) {
		(void)regerror(status, &regex->compiled, reason, sizeof(reason));
		ex_error(editor, "Bad regular expression: %s", reason);
		return -1;
	}

	/* Succeeded: the caller releases the expression with ex_re_free. */
	return 0;
}

/*
 * Releases a compiled regular expression.
 */
void
ex_re_free(
	struct ex_regex *regex)
{
	/* Gives back what regcomp allocated. */
	regfree(&regex->compiled);
}

/*
 * Finds the first match of an expression in a line at or after an offset.
 *
 * The text must be ended by a NUL.  The match and up to group_count - 1
 * groups are given as offsets into the whole text, -1 for a group that
 * took no part.  Returns 0 for a match, or -1 when there is none.
 */
int
ex_re_match(
	struct ex_regex *regex,
	const char *text,
	size_t length,
	size_t start,
	regmatch_t *match,
	size_t group_count)
{
	regmatch_t found[EX_GROUP_LIMIT];
	size_t position;
	size_t index;
	int flags;
	int status;
	int previous_is_word;
	int current_is_word;

	/* Looks at the text from the start offset on. */
	position = start;
	while (position <= length) {
		/* The start of the text is the start of a line only when the search begins there. */
		flags = 0;
		if (position > 0) {
			flags = REG_NOTBOL;
		}

		/* Matches the rest of the text. */
		status = regexec(&regex->compiled, text + position, group_count, found, flags);
		if (status != 0) {
			return -1;
		}

		/*
		 * A word-boundary assertion at the very start of the part looked at has
		 * lost the character before it, so the real context decides.
		 */
		if (regex->leading_word && position > 0 && found[0].rm_so == 0) {
			previous_is_word = is_word_byte((unsigned char)text[position - 1]);
			current_is_word = is_word_byte((unsigned char)text[position]);
			if (previous_is_word && current_is_word) {
				/* Not a word start: looks again from the next byte. */
				position++;
				continue;
			}
		}

		/* Gives the match as offsets into the whole text. */
		for (index = 0; index < group_count; index++) {
			match[index].rm_so = found[index].rm_so;
			match[index].rm_eo = found[index].rm_eo;
			if (found[index].rm_so >= 0) {
				match[index].rm_so += (regoff_t)position;
				match[index].rm_eo += (regoff_t)position;
			}
		}

		/* Succeeded. */
		return 0;
	}

	/* No match in what was left. */
	return -1;
}

/*
 * Compiles the expression typed in a command, or the last one when none
 * is typed, and remembers it as the last one.
 *
 * Returns 0, or -1 after an error was reported.
 */
int
ex_use_pattern(
	struct vi_editor *editor,
	const char *pattern,
	struct ex_regex *regex)
{
	char *copy;
	int error;

	/* An empty expression stands for the last one used. */
	if (pattern[0] == '\0') {
		if (editor->last_pattern == NULL) {
			ex_error(editor, "No previous regular expression");
			return -1;
		}

		/* Compiles the last expression again. */
		error = ex_re_compile(editor, editor->last_pattern, regex);
		if (error != 0) {
			return -1;
		}

		/* Succeeded: the last expression stays the last one. */
		return 0;
	}

	/* Compiles the new one before it replaces the last one. */
	error = ex_re_compile(editor, pattern, regex);
	if (error != 0) {
		return -1;
	}

	/* Remembers it as the last expression used. */
	copy = strdup(pattern);
	if (copy == NULL) {
		ex_re_free(regex);
		ex_error(editor, "Out of memory");
		return -1;
	}

	free(editor->last_pattern);
	editor->last_pattern = copy;

	/* Succeeded. */
	return 0;
}

/*
 * Reads one address with its offsets.
 *
 * An address is a base (a number, ., $, a mark or a search) followed by
 * any number of offsets: + and - with an optional number, or a number
 * after a blank, which is added.  An offset with no base counts from the
 * current line.  found says whether there was any address.
 */
static int
parse_one(
	struct vi_editor *editor,
	const char **text,
	size_t current,
	size_t *line,
	int *found)
{
	const char *position;
	char *end;
	size_t base;
	size_t last_line;
	unsigned long number;
	struct vi_position at;
	int status;
	int sign;
	int error;
	char name;

	/* Starts with no base. */
	position = *text;
	base = current;
	last_line = ex_line_count(editor);
	*found = 0;

	/* Skips the blanks before the address. */
	while (*position == ' ' || *position == '\t') {
		position++;
	}

	/* Reads the base. */
	if (*position == '.') {
		position++;
		*found = 1;
	} else if (*position == '$') {
		base = last_line;
		position++;
		*found = 1;
	} else if (*position >= '0' && *position <= '9') {
		number = strtoul(position, &end, 10);
		base = (size_t)number;
		position = end;
		*found = 1;
	} else if (*position == '\'') {
		/* A mark: '' is the previous context, a letter a named mark. */
		name = position[1];
		position += 2;
		if (name == '\'' || name == '`') {
			status = vi_mark_get(editor, '\'', &at);
			if (status != 0) {
				ex_error(editor, "Previous context not set");
				return -1;
			}

			base = at.line + 1;
		} else if (name >= 'a' && name <= 'z') {
			status = vi_mark_get(editor, name, &at);
			if (status != 0) {
				ex_error(editor, "Mark %c not set", name);
				return -1;
			}

			base = at.line + 1;
		} else {
			ex_error(editor, "Invalid mark name");
			return -1;
		}

		*found = 1;
	} else if (*position == '/' || *position == '?') {
		error = parse_search(editor, &position, current, &base);
		if (error != 0) {
			return -1;
		}
		*found = 1;
	}

	/* Reads the offsets that follow. */
	for (;;) {
		/* Skips the blanks between the offsets. */
		while (*position == ' ' || *position == '\t') {
			position++;
		}

		/* + and - move by a number, or by one; ^ is the same as -. */
		if (*position == '+' || *position == '-' || *position == '^') {
			sign = 1;
			if (*position != '+') {
				sign = -1;
			}
			position++;

			/* Takes the number after the sign, or one. */
			number = 1;
			if (*position >= '0' && *position <= '9') {
				number = strtoul(position, &end, 10);
				position = end;
			}

			/* An offset alone counts from the current line. */
			*found = 1;

			/* Moves the base; a result before line 0 is out of range. */
			if (sign < 0) {
				if ((size_t)number > base) {
					ex_error(editor, "Address out of range");
					return -1;
				}

				base -= (size_t)number;
			} else {
				base += (size_t)number;
			}

			continue;
		}

		/* A number after a blank is added to what came before. */
		if (*found && *position >= '0' && *position <= '9') {
			number = strtoul(position, &end, 10);
			position = end;
			base += (size_t)number;
			continue;
		}

		/* No more offsets. */
		break;
	}

	/* Hands the address to the caller. */
	*line = base;
	*text = position;

	/* Succeeded. */
	return 0;
}

/*
 * Reads a /re/ or ?re? address and finds the line it names.
 *
 * The closing delimiter may be left out at the end of the line.  An empty
 * expression is the last one used.
 */
static int
parse_search(
	struct vi_editor *editor,
	const char **text,
	size_t current,
	size_t *line)
{
	struct ex_string pattern;
	const char *position;
	char delimiter;
	int backward;
	int error;

	/* Reads the expression up to the delimiter. */
	position = *text;
	delimiter = *position;
	backward = 0;
	if (delimiter == '?') {
		backward = 1;
	}
	position++;
	ex_string_init(&pattern);
	while (*position != '\0' && *position != delimiter) {
		/* A backslash before the delimiter makes it an ordinary character. */
		if (*position == '\\' && position[1] == delimiter) {
			error = ex_string_append(&pattern, &delimiter, 1);
			position += 2;
		} else if (*position == '\\' && position[1] != '\0') {
			error = ex_string_append(&pattern, position, 2);
			position += 2;
		} else {
			error = ex_string_append(&pattern, position, 1);
			position++;
		}

		if (error != 0) {
			ex_string_free(&pattern);
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	/* Moves past the closing delimiter, if it was typed. */
	if (*position == delimiter) {
		position++;
	}
	*text = position;

	/* Searches for it. */
	error = search_lines(editor, pattern.data == NULL ? "" : pattern.data, backward, current, line);
	ex_string_free(&pattern);
	if (error != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Finds the line after or before the current one that the expression matches, going round the ends if wrapscan is set. */
static int
search_lines(
	struct vi_editor *editor,
	const char *pattern,
	int backward,
	size_t current,
	size_t *line)
{
	struct ex_regex regex;
	const struct vi_line *candidate;
	regmatch_t match[1];
	size_t count;
	size_t step;
	size_t number;
	int status;
	int error;

	/* An empty buffer has nothing to search. */
	count = ex_line_count(editor);
	if (count == 0) {
		ex_error(editor, "No lines in the buffer");
		return -1;
	}

	/* Compiles the expression. */
	error = ex_use_pattern(editor, pattern, &regex);
	if (error != 0) {
		return -1;
	}

	/* Looks at the lines one after another, starting next to the current one. */
	number = current;
	for (step = 0; step < count; step++) {
		if (!backward) {
			number++;
			if (number > count) {
				if (!editor->options.wrapscan) {
					break;
				}
				number = 1;
			}
		} else {
			if (number <= 1) {
				if (!editor->options.wrapscan) {
					break;
				}
				number = count + 1;
			}

			number--;
		}

		/* An interrupt stops a long search. */
		if (ex_interrupted()) {
			break;
		}

		/* Tries the line. */
		candidate = &editor->buffer.lines[number - 1];
		status = ex_re_match(&regex, candidate->text, candidate->length, 0, match, 1);
		if (status == 0) {
			ex_re_free(&regex);
			*line = number;
			return 0;
		}
	}

	/* No line matches. */
	ex_re_free(&regex);
	ex_error(editor, "Pattern not found");
	return -1;
}

/*
 * Rewrites an ex regular expression as a plain basic regular expression.
 *
 * With magic on only a ~ needs rewriting; with magic off the characters
 * . [ * and their backslashed forms trade places.
 */
static int
translate(
	struct vi_editor *editor,
	const char *pattern,
	struct ex_string *out)
{
	size_t index;
	char next;
	char current;
	int magic;
	int error;

	/* Walks the pattern one character at a time. */
	magic = editor->options.magic;
	index = 0;
	while (pattern[index] != '\0') {
		current = pattern[index];

		/* A backslash and the character after it. */
		if (current == '\\') {
			next = pattern[index + 1];
			if (next == '\0') {
				error = ex_string_append(out, "\\", 1);
				if (error != 0) {
					return error;
				}
				index++;
				continue;
			}

			index += 2;

			/* \~ is the text of the last replacement when magic is off, and a plain ~ when it is on. */
			if (next == '~') {
				if (magic) {
					error = ex_string_append(out, "~", 1);
				} else {
					error = append_literal(out, editor->last_replacement);
				}
			} else if (!magic && (next == '.' || next == '*')) {
				/* Without magic a backslash makes these special. */
				error = ex_string_append(out, &next, 1);
			} else if (!magic && next == '[') {
				error = ex_string_append(out, "[", 1);
				if (error == 0) {
					error = copy_bracket(pattern, &index, out);
				}
			} else {
				error = ex_string_append(out, "\\", 1);
				if (error == 0) {
					error = ex_string_append(out, &next, 1);
				}
			}

			if (error != 0) {
				return error;
			}
			continue;
		}

		/* A bracket expression is copied whole when magic is on. */
		if (current == '[' && magic) {
			error = ex_string_append(out, "[", 1);
			index++;
			if (error == 0) {
				error = copy_bracket(pattern, &index, out);
			}
			if (error != 0) {
				return error;
			}
			continue;
		}

		/* Without magic these are ordinary characters. */
		if (!magic && (current == '.' || current == '*' || current == '[')) {
			error = ex_string_append(out, "\\", 1);
			if (error == 0) {
				error = ex_string_append(out, &current, 1);
			}
			if (error != 0) {
				return error;
			}
			index++;
			continue;
		}

		/* A ~ with magic on is the text of the last replacement. */
		if (current == '~' && magic) {
			error = append_literal(out, editor->last_replacement);
			if (error != 0) {
				return error;
			}
			index++;
			continue;
		}

		/* Any other character is copied. */
		error = ex_string_append(out, &current, 1);
		if (error != 0) {
			return error;
		}
		index++;
	}

	/* Succeeded. */
	return 0;
}

/* Copies a bracket expression, after its [, up to and including the ]. */
static int
copy_bracket(
	const char *pattern,
	size_t *index,
	struct ex_string *out)
{
	size_t position;
	char close;
	int error;

	/* A ^ and then a ] right after the opening are part of the set. */
	position = *index;
	if (pattern[position] == '^') {
		error = ex_string_append(out, "^", 1);
		if (error != 0) {
			return error;
		}
		position++;
	}

	if (pattern[position] == ']') {
		error = ex_string_append(out, "]", 1);
		if (error != 0) {
			return error;
		}
		position++;
	}

	/* Copies up to the closing bracket; a [: [. or [= class has its own closing pair. */
	while (pattern[position] != '\0' && pattern[position] != ']') {
		if (pattern[position] == '[' && (pattern[position + 1] == ':' || pattern[position + 1] == '.' || pattern[position + 1] == '=')) {
			close = pattern[position + 1];
			error = ex_string_append(out, pattern + position, 2);
			if (error != 0) {
				return error;
			}
			position += 2;
			while (pattern[position] != '\0' && !(pattern[position] == close && pattern[position + 1] == ']')) {
				error = ex_string_append(out, pattern + position, 1);
				if (error != 0) {
					return error;
				}
				position++;
			}

			if (pattern[position] != '\0') {
				error = ex_string_append(out, pattern + position, 2);
				if (error != 0) {
					return error;
				}
				position += 2;
			}

			continue;
		}

		error = ex_string_append(out, pattern + position, 1);
		if (error != 0) {
			return error;
		}
		position++;
	}

	/* The closing bracket. */
	if (pattern[position] == ']') {
		error = ex_string_append(out, "]", 1);
		if (error != 0) {
			return error;
		}
		position++;
	}

	/* Tells the caller where the expression goes on. */
	*index = position;

	/* Succeeded. */
	return 0;
}

/* Adds text so that every character in it matches only itself. */
static int
append_literal(
	struct ex_string *out,
	const char *text)
{
	int error;

	/* Without a last replacement the ~ matches nothing. */
	if (text == NULL) {
		return 0;
	}

	/* Puts a backslash before each character that is special. */
	while (*text != '\0') {
		if (*text == '.' || *text == '[' || *text == ']' || *text == '*' || *text == '^' || *text == '$' || *text == '\\') {
			error = ex_string_append(out, "\\", 1);
			if (error != 0) {
				return error;
			}
		}

		error = ex_string_append(out, text, 1);
		if (error != 0) {
			return error;
		}
		text++;
	}

	/* Succeeded. */
	return 0;
}

/* Tells whether a byte can be part of a word: a letter, a digit, an underscore or a byte of a multibyte character. */
static int
is_word_byte(
	unsigned char byte)
{
	/* Letters, digits and the underscore. */
	if (byte >= 'a' && byte <= 'z') {
		return 1;
	}
	if (byte >= 'A' && byte <= 'Z') {
		return 1;
	}
	if (byte >= '0' && byte <= '9') {
		return 1;
	}
	if (byte == '_') {
		return 1;
	}

	/* The bytes of a multibyte character are part of a word. */
	if (byte >= 0x80) {
		return 1;
	}

	/* Anything else separates words. */
	return 0;
}

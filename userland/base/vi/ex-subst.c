/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ex commands that work on the text a pattern finds: substitute and
 * its repeats, and global and v, which run commands on the lines a
 * pattern matches.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * How the case of the text added to a replacement is being changed.
 *
 * once is 'u' or 'l' for the next byte only, or 0; until is 'U' or 'L'
 * while a run of text is changed, or 0.
 */
struct case_state {
	char once;
	char until;
};

/*
 * What a substitute command was asked to do.
 */
struct substitution {
	char *pattern;
	char *replacement;
	int global;
	int confirm;
	int use_last_pattern;
	int has_count;
	unsigned long count;
};

static int extend_argument(struct vi_editor *editor, struct ex_command *command);
static int read_delimited(const char **text, char delimiter, struct ex_string *out, int keep_escapes);
static int parse_flags(struct vi_editor *editor, const char **text, struct substitution *request, struct ex_command *command, int allow_ampersand);
static int prepare_replacement(struct vi_editor *editor, const char *text, struct ex_string *template);
static int run_substitution(struct vi_editor *editor, struct ex_command *command, struct substitution *request);
static int substitute_line(struct vi_editor *editor, struct ex_regex *regex, const char *template, struct substitution *request, size_t number, size_t *added, size_t *matched, int *stop);
static int build_replacement(struct ex_string *out, const char *template, const char *text, const regmatch_t *groups, struct case_state *state);
static int emit_text(struct ex_string *out, const char *text, size_t length, struct case_state *state);
static int confirm_match(struct vi_editor *editor, size_t number, const char *text, size_t length, const regmatch_t *match, int *answer);
static int confirm_on_screen(struct vi_editor *editor, size_t number, const char *text, size_t length, const regmatch_t *match, int *answer);
static int do_global(struct vi_editor *editor, struct ex_command *command, int invert);
static void free_substitution(struct substitution *request);
static int global_next(struct vi_editor *editor, size_t *index);

/*
 * Replaces text that a pattern matches: substitute.
 *
 * The argument is the pattern, the replacement and the flags, between the
 * delimiter that follows the name.  An argument that starts with anything
 * else repeats the last substitution.
 */
int
ex_cmd_substitute(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct substitution request;
	struct ex_string pattern;
	struct ex_string replacement;
	struct ex_string template;
	const char *position;
	char delimiter;
	int error;
	int result;

	/* A replacement that ends with a backslash goes on in the next line. */
	error = extend_argument(editor, command);
	if (error != 0) {
		return -1;
	}

	/* A substitute with no pattern and replacement repeats the last one. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	delimiter = *position;
	if (delimiter == '\0' || delimiter == '|' || delimiter == '\\' || delimiter == '"' || delimiter == ' ' || delimiter == '\t' || (delimiter >= '0' && delimiter <= '9') || (delimiter >= 'a' && delimiter <= 'z') || (delimiter >= 'A' && delimiter <= 'Z') || delimiter == '&') {
		result = ex_cmd_ampersand(editor, command);
		if (result != 0) {
			return -1;
		}
		return 0;
	}

	/* Reads the pattern and the replacement between the delimiters. */
	memset(&request, 0, sizeof(request));
	position++;
	ex_string_init(&pattern);
	ex_string_init(&replacement);
	ex_string_init(&template);
	error = read_delimited(&position, delimiter, &pattern, 0);
	if (error == 0) {
		error = read_delimited(&position, delimiter, &replacement, 1);
	}
	if (error != 0) {
		ex_string_free(&pattern);
		ex_string_free(&replacement);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Reads the flags and the count. */
	result = parse_flags(editor, &position, &request, command, 1);
	if (result != 0) {
		ex_string_free(&pattern);
		ex_string_free(&replacement);
		return -1;
	}

	/* The replacement is made ready: ~ is the last replacement and & the match. */
	result = prepare_replacement(editor, replacement.data == NULL ? "" : replacement.data, &template);
	ex_string_free(&replacement);
	if (result != 0) {
		ex_string_free(&pattern);
		ex_string_free(&template);
		return -1;
	}

	/* The pattern and the replacement are what & and ~ repeat. */
	request.pattern = pattern.data;
	request.replacement = template.data;
	pattern.data = NULL;
	template.data = NULL;
	result = run_substitution(editor, command, &request);
	free_substitution(&request);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Repeats the last substitution with its pattern and replacement: &.
 *
 * The flags that follow may add to or, with an & first, keep those the
 * last substitution had.
 */
int
ex_cmd_ampersand(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct substitution request;
	const char *position;
	int result;

	/* Needs a substitution to repeat. */
	if (editor->last_subst_pattern == NULL || editor->last_replacement == NULL) {
		ex_error(editor, "There is no previous substitution to repeat");
		return -1;
	}

	/* Takes the flags. */
	memset(&request, 0, sizeof(request));
	position = command->argument;
	result = parse_flags(editor, &position, &request, command, 1);
	if (result != 0) {
		return -1;
	}

	/* Uses the last pattern and replacement. */
	request.pattern = strdup(request.use_last_pattern && editor->last_pattern != NULL ? editor->last_pattern : editor->last_subst_pattern);
	request.replacement = strdup(editor->last_replacement);
	if (request.pattern == NULL || request.replacement == NULL) {
		free_substitution(&request);
		ex_error(editor, "Out of memory");
		return -1;
	}

	result = run_substitution(editor, command, &request);
	free_substitution(&request);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Repeats the last replacement with the last regular expression used,
 * which may have been a search: ~.
 */
int
ex_cmd_tilde(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct substitution request;
	const char *position;
	int result;

	/* Needs a replacement and a pattern. */
	if (editor->last_replacement == NULL || editor->last_pattern == NULL) {
		ex_error(editor, "There is no previous substitution to repeat");
		return -1;
	}

	/* Takes the flags. */
	memset(&request, 0, sizeof(request));
	position = command->argument;
	result = parse_flags(editor, &position, &request, command, 1);
	if (result != 0) {
		return -1;
	}

	/* Uses the last pattern of any kind and the last replacement. */
	request.pattern = strdup(editor->last_pattern);
	request.replacement = strdup(editor->last_replacement);
	if (request.pattern == NULL || request.replacement == NULL) {
		free_substitution(&request);
		ex_error(editor, "Out of memory");
		return -1;
	}

	result = run_substitution(editor, command, &request);
	free_substitution(&request);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Runs commands on the lines that match a pattern: global. */
int
ex_cmd_global(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int invert;
	int result;

	/* A bang turns it into v. */
	invert = command->bang;
	result = do_global(editor, command, invert);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Runs commands on the lines that do not match a pattern: v. */
int
ex_cmd_vglobal(
	struct vi_editor *editor,
	struct ex_command *command)
{
	int result;

	/* The lines that do not match. */
	result = do_global(editor, command, 1);
	if (result != 0) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Joins the next line to the argument while it ends with a backslash that
 * is not itself escaped, keeping the backslash and the newline: in a
 * replacement they split the line.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
extend_argument(
	struct vi_editor *editor,
	struct ex_command *command)
{
	struct ex_string joined;
	struct ex_string next;
	size_t length;
	size_t slashes;
	int status;
	int error;

	/* Looks at the end of the argument. */
	for (;;) {
		length = strlen(command->argument);
		slashes = 0;
		while (slashes < length && command->argument[length - 1 - slashes] == '\\') {
			slashes++;
		}
		if (slashes % 2 == 0) {
			return 0;
		}

		/* Takes the next line, if there is one. */
		ex_string_init(&next);
		status = ex_continue_line(editor, &next);
		if (status != 0) {
			ex_string_free(&next);
			return 0;
		}

		/* The line goes after the argument, separated by the newline. */
		ex_string_init(&joined);
		error = ex_string_append(&joined, command->argument, length);
		if (error == 0) {
			error = ex_string_append(&joined, "\n", 1);
		}
		if (error == 0) {
			error = ex_string_append(&joined, next.data == NULL ? "" : next.data, next.length);
		}
		ex_string_free(&next);
		if (error != 0) {
			ex_string_free(&joined);
			ex_error(editor, "Out of memory");
			return -1;
		}

		free(command->argument);
		command->argument = joined.data;
	}
}

/*
 * Reads text up to the delimiter, moving past it.
 *
 * A backslash before the delimiter is dropped, so the delimiter is an
 * ordinary character; any other backslash pair is kept whole.  With
 * keep_escapes a backslash before a newline stays too.  The text ends at
 * the end of the line when the delimiter is missing.
 */
static int
read_delimited(
	const char **text,
	char delimiter,
	struct ex_string *out,
	int keep_escapes)
{
	const char *position;
	int error;

	UNUSED_PARAMETER(keep_escapes);

	/* Starts with an empty text so that the result is never NULL. */
	error = ex_string_append(out, "", 0);
	if (error != 0) {
		return error;
	}

	/* Copies until the delimiter. */
	position = *text;
	while (*position != '\0' && *position != delimiter) {
		if (*position == '\\' && position[1] == delimiter) {
			error = ex_string_append(out, position + 1, 1);
			position += 2;
		} else if (*position == '\\' && position[1] != '\0') {
			error = ex_string_append(out, position, 2);
			position += 2;
		} else {
			error = ex_string_append(out, position, 1);
			position++;
		}

		if (error != 0) {
			return error;
		}
	}

	/* Moves past the delimiter. */
	if (*position == delimiter) {
		position++;
	}
	*text = position;

	/* Succeeded. */
	return 0;
}

/*
 * Reads the flags that end a substitute: g, c, r, & (keep the flags of
 * the last one), a count, and the print flags p, l and #.
 *
 * The text left after them must be empty or start with a bar, which ends
 * the command, and the command is told where.
 */
static int
parse_flags(
	struct vi_editor *editor,
	const char **text,
	struct substitution *request,
	struct ex_command *command,
	int allow_ampersand)
{
	const char *position;
	char *end;
	int first_flag;

	/* With the edcompatible option the flags of the last substitution are kept, and the letters toggle them. */
	if (editor->options.edcompatible) {
		request->global = editor->last_subst_global;
		request->confirm = editor->last_subst_confirm;
	}

	/* Starts with the flags of the last substitution when an & comes first. */
	position = *text;
	first_flag = 1;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	while (*position != '\0' && *position != '|') {
		if (*position == '&' && first_flag && allow_ampersand) {
			request->global = editor->last_subst_global;
			request->confirm = editor->last_subst_confirm;
		} else if (*position == 'g') {
			if (editor->options.edcompatible) {
				request->global = !request->global;
			} else {
				request->global = 1;
			}
		} else if (*position == 'c') {
			if (editor->options.edcompatible) {
				request->confirm = !request->confirm;
			} else {
				request->confirm = 1;
			}
		} else if (*position == 'r') {
			request->use_last_pattern = 1;
		} else if (*position == 'p') {
			command->print_flags |= EX_PRINT_PLAIN;
		} else if (*position == 'l') {
			command->print_flags |= EX_PRINT_LIST;
		} else if (*position == '#') {
			command->print_flags |= EX_PRINT_NUMBER;
		} else if (*position >= '0' && *position <= '9') {
			request->count = strtoul(position, &end, 10);
			request->has_count = 1;
			position = end;
			first_flag = 0;
			while (*position == ' ' || *position == '\t') {
				position++;
			}
			continue;
		} else if (*position == ' ' || *position == '\t') {
			position++;
			continue;
		} else {
			ex_error(editor, "Unknown flag after the substitute: %c", *position);
			return -1;
		}

		first_flag = 0;
		position++;
	}

	/* Tells the parser where the command ended. */
	command->rest = command->argument + (position - command->argument);
	*text = position;

	/* Succeeded. */
	return 0;
}

/*
 * Makes a replacement ready: ~ becomes the text of the last replacement
 * (a \~ stays a plain tilde), and the & that stands for the match is
 * written as & whatever the magic option says, with a literal one as \&.
 */
static int
prepare_replacement(
	struct vi_editor *editor,
	const char *text,
	struct ex_string *template)
{
	const char *previous;
	int magic;
	int error;

	/* Walks the replacement. */
	magic = editor->options.magic;
	previous = editor->last_replacement;
	if (previous == NULL) {
		previous = "";
	}
	error = ex_string_append(template, "", 0);
	while (error == 0 && *text != '\0') {
		if (*text == '\\' && text[1] != '\0') {
			/* \~ and \& swap meaning with the plain character when magic is off. */
			if (text[1] == '~' && !magic) {
				error = ex_string_append(template, previous, strlen(previous));
			} else if (text[1] == '~') {
				error = ex_string_append(template, "\\~", 2);
			} else if (text[1] == '&' && !magic) {
				error = ex_string_append(template, "&", 1);
			} else {
				error = ex_string_append(template, text, 2);
			}

			text += 2;
		} else if (*text == '~' && magic) {
			error = ex_string_append(template, previous, strlen(previous));
			text++;
		} else if (*text == '&' && !magic) {
			error = ex_string_append(template, "\\&", 2);
			text++;
		} else {
			error = ex_string_append(template, text, 1);
			text++;
		}
	}

	if (error != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Replaces in every line of the range, remembering the pattern and the
 * replacement for & and ~.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
run_substitution(
	struct vi_editor *editor,
	struct ex_command *command,
	struct substitution *request)
{
	struct ex_regex regex;
	size_t first;
	size_t last;
	size_t number;
	size_t line_count;
	size_t added;
	size_t matched;
	size_t total;
	size_t changed_lines;
	size_t final_line;
	char *copy;
	int stop;
	int error;
	int result;

	/* Compiles the pattern; an empty one is the last one used. */
	result = ex_use_pattern(editor, request->use_last_pattern ? "" : request->pattern, &regex);
	if (result != 0) {
		return -1;
	}

	/* Remembers what & and ~ repeat. */
	copy = strdup(editor->last_pattern == NULL ? "" : editor->last_pattern);
	if (copy == NULL) {
		ex_re_free(&regex);
		ex_error(editor, "Out of memory");
		return -1;
	}

	free(editor->last_subst_pattern);
	editor->last_subst_pattern = copy;
	copy = strdup(request->replacement);
	if (copy == NULL) {
		ex_re_free(&regex);
		ex_error(editor, "Out of memory");
		return -1;
	}

	free(editor->last_replacement);
	editor->last_replacement = copy;
	editor->last_subst_global = request->global;
	editor->last_subst_confirm = request->confirm;

	/* A count starts at the last address of the range and goes on for that many lines. */
	first = command->first;
	last = command->last;
	line_count = ex_line_count(editor);
	if (request->has_count) {
		if (request->count == 0) {
			ex_re_free(&regex);
			ex_error(editor, "Count must be positive");
			return -1;
		}

		first = last;
		last = first + (size_t)request->count - 1;
		if (last > line_count) {
			last = line_count;
		}
	}

	/* Goes through the lines; lines that the replacement added are not looked at again. */
	total = 0;
	changed_lines = 0;
	final_line = 0;
	stop = 0;
	error = 0;
	for (number = first; number <= last && !stop; number++) {
		if (ex_interrupted()) {
			ex_error(editor, "Interrupt");
			error = -1;
			break;
		}

		added = 0;
		matched = 0;
		result = substitute_line(editor, &regex, request->replacement, request, number, &added, &matched, &stop);
		if (result != 0) {
			error = -1;
			break;
		}

		if (matched > 0) {
			total += matched;
			changed_lines++;
			final_line = number + added;
			number += added;
			last += added;
		}
	}

	ex_re_free(&regex);
	if (error != 0) {
		return -1;
	}

	/* A substitute that found nothing is an error, except inside a global command. */
	if (total == 0) {
		if (!editor->in_global) {
			ex_error(editor, "No match found");
			return -1;
		}

		return 0;
	}

	/* The last line where text was replaced is the current line. */
	ex_set_current(editor, final_line);

	/* Says how much was replaced when it was a lot. */
	if ((long)total > editor->options.report) {
		ex_info(editor, "%lu substitutions on %lu lines", (unsigned long)total, (unsigned long)changed_lines);
	}

	/* Succeeded. */
	return 0;
}


/*
 * Replaces in one line.
 *
 * matched is how many matches were replaced, and added how many lines a
 * replacement with newlines put after the line.  stop is set when the
 * user answered a confirmation with q.  Returns 0, or -1 after an error
 * was reported.
 */
static int
substitute_line(
	struct vi_editor *editor,
	struct ex_regex *regex,
	const char *template,
	struct substitution *request,
	size_t number,
	size_t *added,
	size_t *matched,
	int *stop)
{
	struct ex_string text;
	struct ex_string result;
	struct case_state state;
	regmatch_t groups[EX_GROUP_LIMIT];
	const struct vi_line *line;
	size_t length;
	size_t position;
	size_t last_end;
	size_t previous_end;
	size_t start;
	size_t end;
	size_t next;
	size_t piece;
	int have_previous;
	int answer;
	int status;
	int error;

	/* Works on a copy, since the buffer changes as the lines are replaced. */
	line = &editor->buffer.lines[number - 1];
	ex_string_init(&text);
	ex_string_init(&result);
	error = ex_string_append(&text, line->text, line->length);
	if (error != 0) {
		ex_string_free(&text);
		ex_error(editor, "Out of memory");
		return -1;
	}

	length = text.length;
	position = 0;
	last_end = 0;
	previous_end = 0;
	have_previous = 0;
	error = 0;

	/* Finds the matches from left to right. */
	while (position <= length) {
		status = ex_re_match(regex, text.data, length, position, groups, EX_GROUP_LIMIT);
		if (status != 0) {
			break;
		}
		start = (size_t)groups[0].rm_so;
		end = (size_t)groups[0].rm_eo;

		/* An empty match right after a match that was not empty is not a match of its own. */
		if (start == end && have_previous && start == previous_end) {
			if (start >= length) {
				break;
			}
			position = vi_text_next(text.data, length, start);
			have_previous = 0;
			continue;
		}

		/* With the c flag the user says whether this one is replaced. */
		if (request->confirm) {
			status = confirm_match(editor, number, text.data, length, groups, &answer);
			if (status != 0) {
				error = -1;
				break;
			}

			if (answer == 2) {
				*stop = 1;
				break;
			}

			if (answer == 0) {
				if (start == end) {
					if (start >= length) {
						break;
					}
					position = vi_text_next(text.data, length, start);
				} else {
					position = end;
				}

				continue;
			}
		}

		/* Copies the text before the match and puts the replacement in its place. */
		error = ex_string_append(&result, text.data + last_end, start - last_end);
		if (error == 0) {
			state.once = 0;
			state.until = 0;
			error = build_replacement(&result, template, text.data, groups, &state);
		}

		if (error != 0) {
			ex_error(editor, "Out of memory");
			error = -1;
			break;
		}

		last_end = end;
		(*matched)++;
		previous_end = end;
		have_previous = 0;
		if (end > start) {
			have_previous = 1;
		}

		/* Without the g flag only the first match of the line is replaced. */
		if (!request->global) {
			break;
		}

		/* Goes on after the match; an empty match steps over one character. */
		if (start == end) {
			if (end >= length) {
				break;
			}
			position = vi_text_next(text.data, length, end);
		} else {
			position = end;
		}
	}

	/* Nothing was replaced in this line. */
	if (error != 0 || *matched == 0) {
		ex_string_free(&text);
		ex_string_free(&result);
		return error;
	}

	/* Copies what is left after the last match. */
	error = ex_string_append(&result, text.data + last_end, length - last_end);
	ex_string_free(&text);
	if (error != 0) {
		ex_string_free(&result);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* The first line of the result takes the place of the line. */
	piece = 0;
	while (piece < result.length && result.data[piece] != '\n') {
		piece++;
	}
	error = ex_line_replace(editor, number, result.data, piece);
	if (error != 0) {
		ex_string_free(&result);
		return -1;
	}

	/* A newline in the replacement breaks the line: the rest goes in as lines after it. */
	if (piece < result.length) {
		error = ex_string_append(&result, "\n", 1);
		if (error != 0) {
			ex_string_free(&result);
			ex_error(editor, "Out of memory");
			return -1;
		}

		error = ex_lines_insert(editor, number, result.data + piece + 1, result.length - piece - 1);
		if (error != 0) {
			ex_string_free(&result);
			return -1;
		}

		for (next = piece + 1; next < result.length - 1; next++) {
			if (result.data[next] == '\n') {
				(*added)++;
			}
		}

		(*added)++;
	}

	ex_string_free(&result);

	/* Succeeded. */
	return 0;
}

/*
 * Adds the replacement for one match to a string: the text with the
 * match for &, the groups for \1 to \9, and the case changes.
 */
static int
build_replacement(
	struct ex_string *out,
	const char *template,
	const char *text,
	const regmatch_t *groups,
	struct case_state *state)
{
	size_t index;
	size_t group;
	char next;
	int error;

	/* Walks the replacement. */
	error = 0;
	index = 0;
	while (error == 0 && template[index] != '\0') {
		/* A backslash and the character after it. */
		if (template[index] == '\\' && template[index + 1] != '\0') {
			next = template[index + 1];
			index += 2;
			if (next >= '1' && next <= '9') {
				group = (size_t)(next - '0');
				if (groups[group].rm_so >= 0) {
					error = emit_text(out, text + groups[group].rm_so, (size_t)(groups[group].rm_eo - groups[group].rm_so), state);
				}
			} else if (next == 'u' || next == 'l') {
				state->once = next;
			} else if (next == 'U' || next == 'L') {
				state->until = next;
			} else if (next == 'e' || next == 'E') {
				state->until = 0;
				state->once = 0;
			} else {
				error = emit_text(out, &next, 1, state);
			}

			continue;
		}

		/* The & is the whole match. */
		if (template[index] == '&') {
			error = emit_text(out, text + groups[0].rm_so, (size_t)(groups[0].rm_eo - groups[0].rm_so), state);
			index++;
			continue;
		}

		/* Any other character is copied. */
		error = emit_text(out, template + index, 1, state);
		index++;
	}

	/* Reports whether the text was held. */
	if (error != 0) {
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Adds bytes to a string, changing the case of the letters as the state says. */
static int
emit_text(
	struct ex_string *out,
	const char *text,
	size_t length,
	struct case_state *state)
{
	char byte;
	size_t index;
	int error;

	/* Changes each byte as asked, one at a time. */
	for (index = 0; index < length; index++) {
		byte = text[index];
		if (state->once == 'u') {
			if (byte >= 'a' && byte <= 'z') {
				byte = (char)(byte - 'a' + 'A');
			}
			state->once = 0;
		} else if (state->once == 'l') {
			if (byte >= 'A' && byte <= 'Z') {
				byte = (char)(byte - 'A' + 'a');
			}
			state->once = 0;
		} else if (state->until == 'U') {
			if (byte >= 'a' && byte <= 'z') {
				byte = (char)(byte - 'a' + 'A');
			}
		} else if (state->until == 'L') {
			if (byte >= 'A' && byte <= 'Z') {
				byte = (char)(byte - 'A' + 'a');
			}
		}

		error = ex_string_append(out, &byte, 1);
		if (error != 0) {
			return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/*
 * Shows a line with carets under the match and reads the answer: y
 * replaces, q stops, anything else leaves the match alone.
 *
 * answer is 1 for yes, 0 for no and 2 for quit (also at the end of the
 * input).  Returns 0.
 */
static int
confirm_match(
	struct vi_editor *editor,
	size_t number,
	const char *text,
	size_t length,
	const regmatch_t *match,
	int *answer)
{
	struct ex_string marker;
	struct ex_string reply;
	size_t index;
	size_t width;
	int status;
	int error;

	/* The screen shows the match in reverse video and takes the answer from the keyboard. */
	if (!editor->ex_mode) {
		return confirm_on_screen(editor, number, text, length, match, answer);
	}

	/* Shows the line, and the match marked under it. */
	ex_write_line(editor, text, length);
	ex_string_init(&marker);
	error = 0;
	for (index = 0; error == 0 && index < (size_t)match[0].rm_so; index++) {
		error = ex_string_append(&marker, text[index] == '\t' ? "\t" : " ", 1);
	}
	width = (size_t)(match[0].rm_eo - match[0].rm_so);
	if (width == 0) {
		width = 1;
	}
	for (index = 0; error == 0 && index < width; index++) {
		error = ex_string_append(&marker, "^", 1);
	}
	if (error != 0) {
		ex_string_free(&marker);
		ex_error(editor, "Out of memory");
		return -1;
	}

	ex_write_line(editor, marker.data, marker.length);
	ex_string_free(&marker);
	ex_flush(editor);

	/* Reads the answer. */
	ex_string_init(&reply);
	status = ex_read_line(editor, &reply);
	*answer = 0;
	if (status != 0) {
		*answer = 2;
	} else if (reply.length > 0 && reply.data[0] == 'y') {
		*answer = 1;
	} else if (reply.length > 0 && reply.data[0] == 'q') {
		*answer = 2;
	}

	ex_string_free(&reply);

	/* Succeeded. */
	return 0;
}

/*
 * Asks about a match on the screen: the cursor goes to it, the text of
 * the match is shown in reverse video, and one key answers (y replaces, q
 * or ESC stops, any other key leaves the match alone).
 *
 * answer is as in confirm_match.  Returns 0.
 */
static int
confirm_on_screen(
	struct vi_editor *editor,
	size_t number,
	const char *text,
	size_t length,
	const regmatch_t *match,
	int *answer)
{
	size_t start;
	size_t end;
	int key;

	/* The cursor goes to the start of the match. */
	start = (size_t)match[0].rm_so;
	end = (size_t)match[0].rm_eo;
	editor->cursor.line = number - 1;
	editor->cursor.offset = start;
	if (editor->cursor.offset >= length && length > 0) {
		editor->cursor.offset = length - 1;
	}

	/* An empty match is shown as the character it is in front of. */
	if (end == start && end < length) {
		end = vi_text_next(text, length, end);
	}

	/* Marks the match and asks. */
	editor->highlight = 1;
	editor->highlight_line = number - 1;
	editor->highlight_start = start;
	editor->highlight_end = end;
	vi_message(editor, "Replace? (y/n/q)");
	editor->map_disabled = 1;
	key = vi_editor_key(editor);
	editor->map_disabled = 0;
	editor->highlight = 0;
	editor->message[0] = '\0';

	/* y replaces, q and ESC stop, anything else skips. */
	*answer = 0;
	if (key == 'y') {
		*answer = 1;
	} else if (key == 'q' || key == VI_KEY_ESCAPE || key == VI_KEY_CONTROL_C || key == VI_KEY_STOP) {
		*answer = 2;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Does the work of global and v: marks the lines that do (or, inverted,
 * do not) match and runs the commands with each marked line as the
 * current line.
 */
static int
do_global(
	struct vi_editor *editor,
	struct ex_command *command,
	int invert)
{
	struct ex_regex regex;
	struct ex_string pattern;
	struct ex_string commands;
	struct ex_string more;
	const struct vi_line *line;
	regmatch_t match[1];
	unsigned char *marks;
	const char *position;
	char delimiter;
	size_t index;
	size_t number;
	size_t marked;
	size_t length;
	size_t slashes;
	int status;
	int error;
	int failed;

	/* A global command does not run inside another. */
	if (editor->in_global) {
		ex_error(editor, "The global command cannot be nested");
		return -1;
	}

	/* Reads the delimiter, the pattern and the commands. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}
	delimiter = *position;
	if (delimiter == '\0' || delimiter == '\\' || delimiter == '"' || delimiter == '|' || (delimiter >= '0' && delimiter <= '9') || (delimiter >= 'a' && delimiter <= 'z') || (delimiter >= 'A' && delimiter <= 'Z')) {
		ex_error(editor, "The global command needs a pattern between delimiters");
		return -1;
	}

	position++;
	ex_string_init(&pattern);
	ex_string_init(&commands);
	error = read_delimited(&position, delimiter, &pattern, 0);
	if (error == 0) {
		error = ex_string_append(&commands, position, strlen(position));
	}
	if (error != 0) {
		ex_string_free(&pattern);
		ex_string_free(&commands);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* A command list that ends with a backslash goes on in the next line typed. */
	while (error == 0 && commands.length > 0 && commands.data[commands.length - 1] == '\\') {
		slashes = 0;
		length = commands.length;
		while (length > 0 && commands.data[length - 1] == '\\') {
			slashes++;
			length--;
		}

		if (slashes % 2 == 0) {
			break;
		}
		commands.length--;
		commands.data[commands.length] = '\0';
		ex_string_init(&more);
		status = ex_continue_line(editor, &more);
		if (status != 0) {
			ex_string_free(&more);
			break;
		}

		error = ex_string_append(&commands, "\n", 1);
		if (error == 0) {
			error = ex_string_append(&commands, more.data, more.length);
		}
		ex_string_free(&more);
	}

	if (error != 0) {
		ex_string_free(&pattern);
		ex_string_free(&commands);
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* No commands means print. */
	if (commands.length == 0) {
		error = ex_string_append(&commands, "p", 1);
		if (error != 0) {
			ex_string_free(&pattern);
			ex_string_free(&commands);
			ex_error(editor, "Out of memory");
			return -1;
		}
	}

	/* Compiles the pattern. */
	status = ex_use_pattern(editor, pattern.data, &regex);
	ex_string_free(&pattern);
	if (status != 0) {
		ex_string_free(&commands);
		return -1;
	}

	/* Marks the lines of the range that match, or with an inverted test that do not. */
	if (command->last == 0) {
		ex_re_free(&regex);
		ex_string_free(&commands);
		return 0;
	}

	marks = calloc(editor->buffer.count, 1);
	if (marks == NULL) {
		ex_re_free(&regex);
		ex_string_free(&commands);
		ex_error(editor, "Out of memory");
		return -1;
	}

	marked = 0;
	for (number = command->first; number <= command->last; number++) {
		line = &editor->buffer.lines[number - 1];
		status = ex_re_match(&regex, line->text, line->length, 0, match, 1);
		if ((status == 0) != (invert != 0)) {
			marks[number - 1] = 1;
			marked++;
		}
	}

	ex_re_free(&regex);

	/* Without a marked line there is nothing to run. */
	if (marked == 0) {
		free(marks);
		ex_string_free(&commands);
		return 0;
	}

	/* Runs the commands for each marked line; the marks follow the lines as they move. */
	editor->global_marks = marks;
	editor->global_length = editor->buffer.count;
	editor->global_hint = 0;
	editor->in_global = 1;
	editor->previous_context = ex_current_line(editor);
	failed = 0;
	for (;;) {
		status = global_next(editor, &index);
		if (status != 0) {
			break;
		}
		editor->global_marks[index] = 0;
		editor->global_hint = index;
		ex_set_current(editor, index + 1);
		status = ex_execute(editor, commands.data, 1);
		if (status != 0) {
			failed = 1;
			break;
		}

		if (editor->quit || editor->ex_visual) {
			break;
		}
	}

	/* Gives back the marks. */
	free(editor->global_marks);
	editor->global_marks = NULL;
	editor->global_length = 0;
	editor->in_global = 0;
	ex_string_free(&commands);

	/* A failed command ends the global command with its failure. */
	if (failed) {
		editor->ex_failed = 1;
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/* Releases the texts of a substitution request. */
static void
free_substitution(
	struct substitution *request)
{
	/* Gives back the pattern and the replacement. */
	free(request->pattern);
	free(request->replacement);
	request->pattern = NULL;
	request->replacement = NULL;
}

/* Finds the next line a global command has still to visit, from the lowest place that may hold one. */
static int
global_next(
	struct vi_editor *editor,
	size_t *index)
{
	size_t position;

	/* Looks from the hint on. */
	position = editor->global_hint;
	while (position < editor->global_length) {
		if (editor->global_marks[position]) {
			*index = position;
			return 0;
		}

		position++;
	}

	/* No line is left. */
	return -1;
}

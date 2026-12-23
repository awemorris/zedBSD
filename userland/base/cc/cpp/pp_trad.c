/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The traditional mode of the preprocessor (cpp -traditional): a text line
 * is read as text, not as tokens, the way the preprocessors before C90
 * read it.
 *
 * The white space of a line is kept as it was written; a comment is taken
 * out with nothing in its place; a quote that is not closed ends at the end
 * of the line; // is no comment.  A macro is replaced by the text of its
 * replacement list, which is read again for more macros; a parameter is
 * replaced wherever its name stands, inside quotes too, and # and ## are
 * not operators.  A macro is not replaced again while its own replacement
 * is being read.  Directive lines are read by pp_dir.c as in the other
 * modes.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lib/zc.h"
#include "cpp/pp.h"

/*
 * One replacement being read again, over the source or over an older one.
 * Its text has no comment.  Allocated by push_input and freed when used up.
 */
struct trad_input {
	struct trad_input *next;	/* the input below it, NULL for the source */
	char *text;			/* zc_xmalloc, NUL-terminated */
	size_t length;
	size_t position;
	const struct pp_macro *macro;	/* not replaced again while this is read */
};

/*
 * The state of reading one logical line.
 */
struct trad_reader {
	struct pp_state *pp;
	struct pp_source *source;
	struct trad_input *inputs;	/* innermost first */
	unsigned depth;			/* number of inputs */
};

static int is_name_start(int character);
static int is_name_char(int character);
static int is_horizontal_white(int character);
static void drop_used_inputs(struct trad_reader *reader);
static void push_input(struct trad_reader *reader, struct zc_buf *text, const struct pp_macro *macro);
static int macro_disabled(const struct trad_reader *reader, const struct pp_macro *macro);
static size_t number_end(const char *text, size_t length, size_t position);
static size_t comment_end(const char *text, size_t length, size_t position);
static void strip_comments(const char *text, size_t length, struct zc_buf *out);
static int find_open_parenthesis(struct trad_reader *reader);
static int collect_arguments(struct trad_reader *reader, const struct pp_macro *macro, const struct zc_loc *loc, struct zc_vec *arguments);
static void substitute(const struct pp_macro *macro, const struct zc_vec *arguments, struct zc_buf *out);
static void replace_name(struct trad_reader *reader, const char *name, size_t length, struct zc_buf *out);
static void free_arguments(struct zc_vec *arguments);

/*
 * Reads the logical line at source->position as text; see pp.h.
 */
int
pp_trad_read_line(
	struct pp_state *pp,
	struct pp_source *source,
	struct pp_token *token)
{
	struct trad_reader reader;
	struct trad_input *input;
	struct zc_buf out;
	struct zc_loc loc;
	const char *text;
	size_t line_start;
	size_t start;
	size_t end;
	size_t index;
	int quote;
	int character;
	int only_white;

	if (source->position >= source->length)
		return -1;

	reader.pp = pp;
	reader.source = source;
	reader.inputs = NULL;
	reader.depth = 0;
	zc_buf_init(&out);
	line_start = source->position;
	quote = 0;

	for (;;) {
		drop_used_inputs(&reader);
		if (pp->stopped)
			break;

		/* Reads from the innermost replacement, or from the source. */
		input = reader.inputs;
		if (input != NULL) {
			text = input->text;
			end = input->length;
			index = input->position;
		} else {
			text = source->text;
			end = source->length;
			index = source->position;
			if (index >= end)
				break;
		}
		character = (unsigned char)text[index];

		/* The new-line of the source ends the line, and a quote not closed on it. */
		if (input == NULL && character == '\n') {
			source->position = index + 1;
			break;
		}

		/* Inside quotes everything is copied; a backslash keeps the next character in them. */
		if (quote != 0) {
			zc_buf_putc(&out, character);
			index++;
			if (character == '\\' && index < end && text[index] != '\n') {
				zc_buf_putc(&out, text[index]);
				index++;
			} else if (character == quote) {
				quote = 0;
			}
		} else if (character == '/' && index + 1 < end && text[index + 1] == '*') {
			/* A comment goes with nothing in its place, unless -C keeps it. */
			start = index;
			index = comment_end(text, end, index);
			if (index == 0) {
				loc = pp_source_loc(source, start);
				zc_error(pp->diag, &loc, "unterminated comment");
				index = end;
			}
			if (pp->options->keep_comments != 0)
				zc_buf_append(&out, text + start, index - start);
		} else if (character == '\'' || character == '"') {
			quote = character;
			zc_buf_putc(&out, character);
			index++;
		} else if (is_name_start(character)) {
			/* A name may be a macro; the reader moves past it first. */
			start = index;
			while (index < end && is_name_char((unsigned char)text[index]))
				index++;
			if (input != NULL)
				input->position = index;
			else
				source->position = index;
			replace_name(&reader, text + start, index - start, &out);
			continue;
		} else if ((character >= '0' && character <= '9') ||
		    (character == '.' && index + 1 < end && text[index + 1] >= '0' && text[index + 1] <= '9')) {
			/* A number is copied whole, so no name inside it is replaced. */
			start = index;
			index = number_end(text, end, index);
			zc_buf_append(&out, text + start, index - start);
		} else {
			zc_buf_putc(&out, character);
			index++;
		}

		if (input != NULL)
			input->position = index;
		else
			source->position = index;
	}

	/* Frees what an error left unread. */
	while (reader.inputs != NULL) {
		input = reader.inputs;
		reader.inputs = input->next;
		free(input->text);
		free(input);
	}

	source->at_line_start = 1;

	/* A line of only white space gives no text. */
	only_white = 1;
	for (index = 0; index < out.length; index++) {
		if (!is_horizontal_white(out.data[index]))
			only_white = 0;
	}
	if (only_white) {
		zc_buf_free(&out);
		return 0;
	}

	memset(token, 0, sizeof(*token));
	token->kind = PP_TOKEN_TEXT;
	token->spelling = pp_intern(pp, (const char *)out.data, out.length);
	token->length = out.length;
	token->loc = pp_source_loc(source, line_start);
	token->flags = PP_TOKEN_LINE_START;
	if (source->system)
		token->flags |= PP_TOKEN_SYSTEM_HEADER;
	token->depth = source->depth;
	zc_buf_free(&out);
	return 1;
}

/* Replaces a name read from the line, or copies it. */
static void
replace_name(
	struct trad_reader *reader,
	const char *name,
	size_t length,
	struct zc_buf *out)
{
	struct pp_state *pp;
	struct pp_macro *macro;
	struct zc_vec arguments;
	struct zc_buf replaced;
	struct zc_buf stripped;
	struct zc_loc loc;
	const char *interned;
	int found;
	int status;

	pp = reader->pp;
	interned = pp_intern(pp, name, length);
	macro = pp_macro_find(pp, interned);
	loc = pp_source_loc(reader->source, reader->source->position);

	/* A name that is no macro, or whose replacement is being read, stays. */
	if (macro == NULL || macro_disabled(reader, macro)) {
		zc_buf_append(out, name, length);
		return;
	}

	/* A built-in macro is its computed text. */
	if (macro->builtin != 0) {
		pp_builtin_text(pp, macro->builtin, &loc, out);
		return;
	}

	zc_buf_init(&replaced);
	if (macro->function_like != 0) {
		/* A function-like macro is called only by a parenthesis after it, which may be on a later line. */
		found = find_open_parenthesis(reader);
		if (found == 0) {
			zc_buf_append(out, name, length);
			return;
		}

		zc_vec_init(&arguments, sizeof(struct zc_buf));
		status = collect_arguments(reader, macro, &loc, &arguments);
		if (status == 0)
			substitute(macro, &arguments, &replaced);
		free_arguments(&arguments);
		if (status != 0) {
			zc_buf_free(&replaced);
			return;
		}
	} else if (macro->text != NULL) {
		zc_buf_append(&replaced, macro->text, macro->text_length);
	}

	/* -dU writes the definition of a macro the first time it is replaced. */
	pp_echo_use(pp, &loc, macro->name, macro);

	/* The replacement loses its comments, unless -CC keeps them, and is read again. */
	zc_buf_init(&stripped);
	if (pp->options->keep_comments > 1) {
		if (replaced.length != 0)
			zc_buf_append(&stripped, replaced.data, replaced.length);
	} else
		strip_comments(replaced.length != 0 ? (const char *)replaced.data : "", replaced.length, &stripped);
	zc_buf_free(&replaced);
	push_input(reader, &stripped, macro);
}

/* Tells whether the parenthesis of a call comes next, past white space, new-lines and comments; if so, reads up to and past it. */
static int
find_open_parenthesis(
	struct trad_reader *reader)
{
	struct trad_input *input;
	struct trad_input *above;
	struct pp_source *source;
	const char *text;
	size_t end;
	size_t index;
	size_t after;
	int character;

	/* Looks through the replacements still to be read, innermost first. */
	for (input = reader->inputs; input != NULL; input = input->next) {
		index = input->position;
		while (index < input->length && is_horizontal_white((unsigned char)input->text[index]))
			index++;
		if (index < input->length) {
			if (input->text[index] != '(')
				return 0;

			/* Reads everything up to the parenthesis: the inputs above are used up. */
			for (above = reader->inputs; above != input; above = above->next)
				above->position = above->length;
			drop_used_inputs(reader);
			input->position = index + 1;
			return 1;
		}
	}

	/* Then through the source, across lines. */
	source = reader->source;
	text = source->text;
	end = source->length;
	index = source->position;
	for (;;) {
		if (index >= end)
			return 0;
		character = (unsigned char)text[index];
		if (is_horizontal_white(character) || character == '\n') {
			index++;
			continue;
		}
		if (character == '/' && index + 1 < end && text[index + 1] == '*') {
			after = comment_end(text, end, index);
			if (after == 0)
				return 0;
			index = after;
			continue;
		}
		break;
	}
	if (character != '(')
		return 0;

	/* Every replacement above the source is used up. */
	while (reader->inputs != NULL) {
		reader->inputs->position = reader->inputs->length;
		drop_used_inputs(reader);
	}
	source->position = index + 1;
	return 1;
}

/*
 * Reads the arguments of a call, after its '(', as text: comments out, a
 * new-line of the source as a space, a quote keeping its commas and
 * parentheses (and running on to the next line), commas inside parentheses
 * kept.  0, or -1 after a diagnostic (the call is then dropped).
 */
static int
collect_arguments(
	struct trad_reader *reader,
	const struct pp_macro *macro,
	const struct zc_loc *loc,
	struct zc_vec *arguments)
{
	struct pp_state *pp;
	struct pp_source *source;
	struct trad_input *input;
	struct zc_buf *current;
	const char *text;
	size_t end;
	size_t index;
	size_t start;
	unsigned depth;
	int quote;
	int character;
	int done;

	pp = reader->pp;
	source = reader->source;
	current = zc_vec_push(arguments);
	zc_buf_init(current);
	depth = 0;
	quote = 0;
	done = 0;
	while (done == 0) {
		drop_used_inputs(reader);
		input = reader->inputs;
		if (input != NULL) {
			text = input->text;
			end = input->length;
			index = input->position;
		} else {
			text = source->text;
			end = source->length;
			index = source->position;
			if (index >= end) {
				zc_error(pp->diag, loc, "unterminated argument list invoking the macro \"%s\"", macro->name);
				return -1;
			}
		}
		character = (unsigned char)text[index];
		index++;

		if (input == NULL && character == '\n') {
			zc_buf_putc(current, ' ');
		} else if (quote != 0) {
			zc_buf_putc(current, character);
			if (character == '\\' && index < end && text[index] != '\n') {
				zc_buf_putc(current, text[index]);
				index++;
			} else if (character == quote) {
				quote = 0;
			}
		} else if (character == '/' && index < end && text[index] == '*') {
			start = index - 1;
			index = comment_end(text, end, start);
			if (index == 0)
				index = end;
			if (pp->options->keep_comments != 0)
				zc_buf_append(current, text + start, index - start);
		} else if (character == '\'' || character == '"') {
			quote = character;
			zc_buf_putc(current, character);
		} else if (character == '(') {
			depth++;
			zc_buf_putc(current, character);
		} else if (character == ')' && depth == 0) {
			done = 1;
		} else if (character == ')') {
			depth--;
			zc_buf_putc(current, character);
		} else if (character == ',' && depth == 0) {
			current = zc_vec_push(arguments);
			zc_buf_init(current);
		} else {
			zc_buf_putc(current, character);
		}

		if (input != NULL)
			input->position = index;
		else
			source->position = index;
	}

	/* A macro without parameters takes "()" only; any other must get one argument per parameter. */
	current = zc_vec_at(arguments, 0);
	if (macro->param_count == 0 && arguments->count == 1 && current->length == 0)
		return 0;
	if (arguments->count != macro->param_count) {
		zc_error(pp->diag, loc, "the macro \"%s\" takes %lu arguments, but %lu were given", macro->name, (unsigned long)macro->param_count, (unsigned long)arguments->count);
		return -1;
	}
	return 0;
}

/* Puts each argument where the name of its parameter stands in the replacement text, inside quotes too. */
static void
substitute(
	const struct pp_macro *macro,
	const struct zc_vec *arguments,
	struct zc_buf *out)
{
	const struct zc_buf *argument;
	const char *text;
	size_t length;
	size_t index;
	size_t start;
	unsigned param;
	int character;
	int found;

	text = macro->text;
	length = macro->text_length;
	if (text == NULL)
		return;

	index = 0;
	while (index < length) {
		character = (unsigned char)text[index];
		if (is_name_start(character)) {
			start = index;
			while (index < length && is_name_char((unsigned char)text[index]))
				index++;
			found = 0;
			for (param = 0; param < macro->param_count && found == 0; param++) {
				if (strlen(macro->params[param]) == index - start &&
				    memcmp(macro->params[param], text + start, index - start) == 0) {
					argument = zc_vec_at(arguments, param);
					if (argument->length != 0)
						zc_buf_append(out, argument->data, argument->length);
					found = 1;
				}
			}
			if (found == 0)
				zc_buf_append(out, text + start, index - start);
		} else if ((character >= '0' && character <= '9') ||
		    (character == '.' && index + 1 < length && text[index + 1] >= '0' && text[index + 1] <= '9')) {
			start = index;
			index = number_end(text, length, index);
			zc_buf_append(out, text + start, index - start);
		} else {
			zc_buf_putc(out, character);
			index++;
		}
	}
}

/* Copies text without its comments; a comment inside quotes is text. */
static void
strip_comments(
	const char *text,
	size_t length,
	struct zc_buf *out)
{
	size_t index;
	size_t after;
	int quote;
	int character;

	quote = 0;
	index = 0;
	while (index < length) {
		character = (unsigned char)text[index];
		if (quote != 0) {
			zc_buf_putc(out, character);
			index++;
			if (character == '\\' && index < length) {
				zc_buf_putc(out, text[index]);
				index++;
			} else if (character == quote) {
				quote = 0;
			}
			continue;
		}
		if (character == '/' && index + 1 < length && text[index + 1] == '*') {
			after = comment_end(text, length, index);
			if (after == 0)
				after = length;
			index = after;
			continue;
		}
		if (character == '\'' || character == '"')
			quote = character;
		zc_buf_putc(out, character);
		index++;
	}
}

/* Pushes a replacement to be read before what follows; its macro is not replaced while it is read. */
static void
push_input(
	struct trad_reader *reader,
	struct zc_buf *text,
	const struct pp_macro *macro)
{
	struct trad_input *input;

	if (text->length == 0) {
		zc_buf_free(text);
		return;
	}
	if (reader->depth >= PP_EXPANSION_DEPTH_MAX) {
		zc_error(reader->pp->diag, &macro->loc, "macro expansion is nested too deeply");
		reader->pp->stopped = 1;
		zc_buf_free(text);
		return;
	}

	input = zc_xmalloc(sizeof(*input));
	input->text = zc_xmalloc(text->length + 1);
	memcpy(input->text, text->data, text->length);
	input->text[text->length] = '\0';
	input->length = text->length;
	input->position = 0;
	input->macro = macro;
	input->next = reader->inputs;
	reader->inputs = input;
	reader->depth++;
	zc_buf_free(text);
}

/* Frees the replacements that are read to their end. */
static void
drop_used_inputs(
	struct trad_reader *reader)
{
	struct trad_input *input;

	while (reader->inputs != NULL && reader->inputs->position >= reader->inputs->length) {
		input = reader->inputs;
		reader->inputs = input->next;
		reader->depth--;
		free(input->text);
		free(input);
	}
}

/* Tells whether the replacement of a macro is still being read. */
static int
macro_disabled(
	const struct trad_reader *reader,
	const struct pp_macro *macro)
{
	const struct trad_input *input;

	for (input = reader->inputs; input != NULL; input = input->next) {
		if (input->macro == macro)
			return 1;
	}
	return 0;
}

/* Where a preprocessing number that starts at position ends (C90 6.1.8). */
static size_t
number_end(
	const char *text,
	size_t length,
	size_t position)
{
	int character;
	int previous;

	previous = 0;
	while (position < length) {
		character = (unsigned char)text[position];
		if ((character == '+' || character == '-') &&
		    (previous == 'e' || previous == 'E' || previous == 'p' || previous == 'P')) {
			previous = character;
			position++;
			continue;
		}
		if (!is_name_char(character) && character != '.')
			break;
		previous = character;
		position++;
	}
	return position;
}

/* Where the comment that starts at position ends (past its slash), or 0 when it is not closed. */
static size_t
comment_end(
	const char *text,
	size_t length,
	size_t position)
{
	position += 2;
	while (position + 1 < length) {
		if (text[position] == '*' && text[position + 1] == '/')
			return position + 2;
		position++;
	}
	return 0;
}

/* Frees the arguments of a call. */
static void
free_arguments(
	struct zc_vec *arguments)
{
	struct zc_buf *argument;
	size_t index;

	for (index = 0; index < arguments->count; index++) {
		argument = zc_vec_at(arguments, index);
		zc_buf_free(argument);
	}
	zc_vec_free(arguments);
}

/* Tells whether a character may start a name. */
static int
is_name_start(
	int character)
{
	if (character >= 'a' && character <= 'z')
		return 1;
	if (character >= 'A' && character <= 'Z')
		return 1;
	return character == '_';
}

/* Tells whether a character may continue a name. */
static int
is_name_char(
	int character)
{
	if (character >= '0' && character <= '9')
		return 1;
	return is_name_start(character);
}

/* Tells whether a character is white space within a line. */
static int
is_horizontal_white(
	int character)
{
	return character == ' ' || character == '\t' || character == '\v' || character == '\f';
}

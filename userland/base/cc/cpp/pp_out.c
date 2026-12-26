/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text output of preprocessing (cc -E, cpp, and .S files on their way
 * to the assembler).
 *
 * Tokens are written with one space where the source had white space, a
 * space where two tokens would otherwise join into a different one, and a
 * line marker "# line "file" flag" when the file changes or more than a few
 * lines were skipped, so that later diagnostics keep the source positions.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "cpp/pp.h"

/*
 * The most blank lines written to keep line numbers aligned.  A larger gap
 * is shown by a line marker instead.
 */
#define BLANK_LINES_MAX	8

/*
 * What a line marker says about the file it names: nothing special, that a
 * header was just entered, or that the including file was just returned to.
 */
#define MARKER_PLAIN	0
#define MARKER_ENTER	1
#define MARKER_LEAVE	2

/*
 * The single-character punctuators that no token can continue: a token
 * written right after one of them never joins it, so the pair is not
 * lexed again.  Constant for the life of the program.
 */
static const char closed_punctuators[] = "()[]{};,~?";

/*
 * The value of a name in tested_undefined: its #undef line was recorded.
 */
static int echoed_marker;

static int begins_line(const struct pp_state *pp, const struct pp_token *token, const char *file, unsigned long line, unsigned depth, int at_line_start, int after_pragma, int line_markers);
static int same_name(const char *left, const char *right);
static void start_line(struct pp_state *pp, struct zc_buf *out, const struct pp_token *token, int line_markers, const char **file, unsigned long *line, unsigned *depth, int line_system, int *shown_system, int *at_line_start, int written);
static void drain_changes(struct pp_state *pp, size_t count, const struct pp_token *next, struct zc_buf *out, int line_markers, const char **file, unsigned long *line, unsigned *depth, int *system, int *shown_system, int *at_line_start, int *written);
static void write_predefined(struct pp_state *pp, struct zc_buf *out, int line_markers);
static void write_marker(struct zc_buf *out, unsigned long line, const char *file, int flag, int system);
static int needs_separator(struct pp_state *pp, const struct pp_token *previous, const struct pp_token *next);
static unsigned long count_newlines(const char *text, size_t length);

/*
 * Writes the run's tokens as text to out (-E and .S), until the end.
 *
 * Each source line starts a line of the output.  The line numbers of the
 * source are kept by blank lines for a short gap and by a line marker for
 * a long one, a change of file or a return from a header; line_markers 0
 * keeps no line numbers, so it writes neither markers nor blank lines, and
 * a line that holds no token (a blank line, a comment or a directive)
 * leaves nothing.  With line markers, C tokens that a system header's macro
 * put into a line of a user's file stand on lines of their own after a
 * marker with the flag 3, so that the compiler of the text takes them for
 * the system header's as pp_next does.  A #pragma line is copied as it stands; an
 * OpenMP directive (PRAGMA_BEGIN, its tokens and PRAGMA_END) is written as a
 * "#pragma omp" line of the tokens it holds.
 */
int
pp_write_text(
	struct pp_state *pp,
	int line_markers,
	struct zc_buf *out)
{
	struct pp_token token;
	struct pp_token previous;
	const char *file;
	unsigned long line;
	unsigned depth;
	int system;
	int shown_system;
	int token_system;
	int at_line_start;
	int after_pragma;
	int in_pragma;
	int saved_keep_pragmas;
	int saved_text_output;
	int new_line;
	int separate;
	int status;
	int result;
	int written;
	unsigned long pad;
	unsigned long pad_limit;

	written = 0;
	pp->keep_file_changes = line_markers;
	pp->keep_echoes = 0;
	if (pp->options->dump_directives != PP_DUMP_NONE || pp->options->dump_includes != 0)
		pp->keep_echoes = 1;

	/* Starts from an empty output: the main file is the place the output is in, and no text is written yet. */
	file = pp_presumed_file(pp);
	line = 0;
	depth = 0;
	system = 0;
	shown_system = 0;
	at_line_start = 1;
	after_pragma = 0;
	in_pragma = 0;
	result = 0;
	memset(&previous, 0, sizeof(previous));

	/* -dD and -dN start with the macros defined before the first line: the predefined ones and -D. */
	if (pp->options->dump_directives == PP_DUMP_DEFINES || pp->options->dump_directives == PP_DUMP_NAMES)
		write_predefined(pp, out, line_markers);

	/* Asks the reader to hand over #pragma lines, which the text must keep. */
	saved_keep_pragmas = pp->keep_pragmas;
	pp->keep_pragmas = 1;

	/* Tells the reader that the text lines are written, not compiled: an open quote in one is only a warning. */
	saved_text_output = pp->text_output;
	pp->text_output = 1;

	/* Writes every token of the translation unit. */
	for (;;) {
		status = pp_next(pp, &token);

		/* Stops at a run that an error ended; what was read is still written. */
		if (status < 0) {
			result = -1;
			break;
		}

		/* Stops at the end of the translation unit. */
		if (status == 0)
			break;

		/* Writes the changes of file that come before the token; those a lookahead met after it wait for the next token. A line that goes on keeps the -dU lines its macros asked for until it ends. */
		if (pp->file_changes.count != 0 && in_pragma == 0 &&
		    begins_line(pp, &token, file, line, depth, at_line_start, after_pragma, line_markers) != 0)
			drain_changes(pp, pp->file_changes_before, &token, out, line_markers, &file, &line, &depth, &system, &shown_system, &at_line_start, &written);

		/* The end of an OpenMP directive writes nothing; the next token starts a line. */
		if (token.kind == PP_TOKEN_PRAGMA_END) {
			in_pragma = 0;
			after_pragma = 1;
			continue;
		}

		/* Decides whether the token starts an output line of its own; the tokens of a directive stay on its line. */
		new_line = 0;
		if (in_pragma == 0)
			new_line = begins_line(pp, &token, file, line, depth, at_line_start, after_pragma, line_markers);

		/* Tells whether the token is a system header's: every token of its text, and in a user's file those its macros made.  Only a marker can say so, and in assembler text a new line would end the statement. */
		token_system = shown_system;
		if (line_markers != 0 && pp->options->assembler == 0 && in_pragma == 0) {
			token_system = system;
			if ((token.flags & PP_TOKEN_SYSTEM_HEADER) != 0)
				token_system = 1;

			/* A token that is not what the output says of its line goes on a line of its own, after a marker. */
			if (token_system != shown_system)
				new_line = 1;
		}

		/* Starts a line, or separates the token from the one before it. */
		if (new_line != 0) {
			start_line(pp, out, &token, line_markers, &file, &line, &depth, token_system, &shown_system, &at_line_start, written);

			/* Preserves leading indentation of C lines so .i column numbers match .c; a '#' at column 1 still gets a separating space. */
			if (pp->options->assembler == 0 &&
			    (token.flags & PP_TOKEN_LINE_START) != 0 &&
			    token.kind != PP_TOKEN_PRAGMA_BEGIN &&
			    (token.flags & PP_TOKEN_PRAGMA) == 0 &&
			    token.loc.column > 1) {
				pad_limit = token.loc.column - 1;
				if (pad_limit > 1024)
					pad_limit = 1024;

				for (pad = 0; pad < pad_limit; pad++)
					zc_buf_putc(out, ' ');
			} else if (pp->options->assembler == 0 && token.kind == PP_TOKEN_PUNCTUATOR &&
			    ((token.length == 1 && token.spelling[0] == '#') || (token.length == 2 && memcmp(token.spelling, "%:", 2) == 0))) {
				zc_buf_putc(out, ' ');
			}
		} else {
			/* White space of the source stays one space; a pair that would run together gets one. */
			separate = 0;
			if ((token.flags & PP_TOKEN_LEADING_SPACE) != 0)
				separate = 1;
			else if (previous.kind == PP_TOKEN_PRAGMA_BEGIN)
				separate = 1;
			else
				separate = needs_separator(pp, &previous, &token);

			/* Writes the separating space, when there is one. */
			if (separate != 0)
				zc_buf_putc(out, ' ');
		}

		/* An OpenMP directive starts with its name space after "#pragma". */
		if (token.kind == PP_TOKEN_PRAGMA_BEGIN) {
			zc_buf_puts(out, "#pragma ");
			in_pragma = 1;
		}

		/* Writes the token's text as it was spelled. */
		zc_buf_append(out, token.spelling, token.length);

		/* Remembers the token as the one the next token may join. */
		at_line_start = 0;
		written = 1;
		previous = token;

		/* A #pragma line fills its output line, so the next token starts another. */
		after_pragma = 0;
		if ((token.flags & PP_TOKEN_PRAGMA) != 0)
			after_pragma = 1;

		/* Keeps the farthest source line the output line has reached, which a continued assembler statement moves on. */
		if (token.loc.line > line)
			line = token.loc.line;

		/* A kept comment that runs over lines moves the output line on by its new-lines. */
		if (token.kind == PP_TOKEN_COMMENT)
			line += count_newlines(token.spelling, token.length);
	}

	if (result == 0)
		drain_changes(pp, pp->file_changes.count, NULL, out, line_markers, &file, &line, &depth, &system, &shown_system, &at_line_start, &written);
	pp->keep_file_changes = 0;
	pp->keep_echoes = 0;
	pp->file_changes.count = 0;

	/* Ends the last line, so that the text is a whole number of lines. */
	if (at_line_start == 0)
		zc_buf_putc(out, '\n');

	/* Gives the reader its own setting back. */
	pp->keep_pragmas = saved_keep_pragmas;
	pp->text_output = saved_text_output;

	/* Reports whether the run read to its end (0) or was stopped by an error (-1). */
	return result;
}

/*
 * Tells whether a token must start a new output line.
 *
 * The first token of the output, the first token of a source line (or the
 * token after a replacement that began one), any token after a #pragma
 * line (which fills its line), and a token of another file or include
 * depth start one.  In a C text with line markers a token whose source
 * line differs from the line being written also starts one, so that the
 * tokens after a macro call that spans lines keep their line numbers.
 * Without markers no line number is kept, and such a token continues the
 * line, as do the tokens a line continuation joined.  In assembler text a
 * line ends a statement, so tokens that a line continuation joined stay on
 * one line.
 */
static int
begins_line(
	const struct pp_state *pp,
	const struct pp_token *token,
	const char *file,
	unsigned long line,
	unsigned depth,
	int at_line_start,
	int after_pragma,
	int line_markers)
{
	int same_file;

	/* The first token opens the output. */
	if (at_line_start != 0)
		return 1;

	/* A token that begins a source line begins an output line. */
	if ((token->flags & PP_TOKEN_LINE_START) != 0)
		return 1;

	/* A #pragma line is complete in itself. */
	if (after_pragma != 0)
		return 1;

	/* A token of an included file, or back in the including one, is on a line of that file. */
	if (token->depth != depth)
		return 1;

	/* A token of another file than the one being written starts a line. */
	same_file = same_name(file, token->loc.file);
	if (same_file == 0)
		return 1;

	/* A C token on another source line than the one being written moves to its own line, when line numbers are kept. */
	if (line_markers != 0 && pp->options->assembler == 0 && token->loc.line != line)
		return 1;

	/* The token continues the line being written. */
	return 0;
}

/*
 * Tells whether two file names are the same name; a missing name equals a missing name.
 */
static int
same_name(
	const char *left,
	const char *right)
{
	int difference;

	/* Two missing names are the same, one missing name is not. */
	if (left == NULL && right == NULL)
		return 1;
	if (left == NULL || right == NULL)
		return 0;

	/* Compares by text, as the names of two tokens need not share one pointer. */
	difference = strcmp(left, right);
	if (difference != 0)
		return 0;

	/* The names are equal. */
	return 1;
}

/*
 * Starts an output line for a token, with a line marker or blank lines as needed.
 *
 * Ends the line being written, then brings the output to the token's line:
 * blank lines for a short gap in the same file, otherwise a line marker.
 * line_system tells whether the line is a system header's; when the last
 * marker, by *shown_system, said otherwise, a marker is written even without
 * a gap.  Without markers no line number is kept, and neither is written.
 * On return the new line is empty and *file, *line, *depth and *shown_system
 * are the token's.
 */
static void
start_line(
	struct pp_state *pp,
	struct zc_buf *out,
	const struct pp_token *token,
	int line_markers,
	const char **file,
	unsigned long *line,
	unsigned *depth,
	int line_system,
	int *shown_system,
	int *at_line_start,
	int written)
{
	unsigned long wanted;
	unsigned long gap;
	unsigned long index;
	int same_file;
	int same_place;
	int use_blank_lines;
	int flag;

	ZC_UNUSED_PARAMETER(pp);

	wanted = token->loc.line;

	/* The first line has no line before it to end; it only names its place, when markers are wanted. */
	if (written == 0) {
		if (line_markers != 0) {
			/* Output that begins inside a header names the main file first, so that the return to it has a name to follow. */
			flag = MARKER_PLAIN;
			if (token->depth > 0) {
				/* Names the main file, which has no line of its own to show yet. */
				if (*file != NULL)
					write_marker(out, 1, *file, MARKER_PLAIN, 0);

				flag = MARKER_ENTER;
			}

			write_marker(out, wanted, token->loc.file, flag, line_system);

			/* A header entered here, with no change of file recorded for it, still gets the line without a flag that the include asks for. */
			if (flag == MARKER_ENTER)
				write_marker(out, wanted, token->loc.file, MARKER_PLAIN, line_system);
		}
	} else {
		/* Ends the line being written; the next one carries the next line number. */
		if (*at_line_start == 0) {
			zc_buf_putc(out, '\n');
			*line = *line + 1;
		}

		/* Finds out whether the token is in the same file at the same include depth. */
		same_file = same_name(*file, token->loc.file);
		same_place = 0;
		if (same_file != 0 && *depth == token->depth)
			same_place = 1;

		/* A line of the other kind needs a marker to say so, however near it is. */
		if (*shown_system != line_system)
			same_place = 0;

		/* A short gap forward in the same place is kept by blank lines, when line numbers are kept. */
		use_blank_lines = 0;
		gap = 0;
		if (line_markers != 0 && same_place != 0 && wanted >= *line) {
			gap = wanted - *line;

			/* A gap of no more than the limit is kept as blank lines. */
			if (gap <= BLANK_LINES_MAX)
				use_blank_lines = 1;
		}

		/* Brings the output to the token's line. */
		if (use_blank_lines != 0) {
			/* Writes one empty line for each source line that held no token. */
			for (index = 0; index < gap; index++)
				zc_buf_putc(out, '\n');
		} else if (line_markers != 0) {
			/* Tells a reader of the text which file and line the next line is, and whether a header was entered or left. */
			flag = MARKER_PLAIN;
			if (token->depth > *depth)
				flag = MARKER_ENTER;
			else if (token->depth < *depth)
				flag = MARKER_LEAVE;

			write_marker(out, wanted, token->loc.file, flag, line_system);

			/* The same for a header entered here. */
			if (flag == MARKER_ENTER)
				write_marker(out, wanted, token->loc.file, MARKER_PLAIN, line_system);
		}
	}

	/* Records the place the new line stands for. */
	*file = token->loc.file;
	*line = wanted;
	*depth = token->depth;
	*shown_system = line_system;
	*at_line_start = 1;
}

/*
 * Writes one line marker: the line number the next line carries, the file name and a flag.
 */
static void
write_marker(
	struct zc_buf *out,
	unsigned long line,
	const char *file,
	int flag,
	int system)
{
	const char *cursor;

	/* Writes the start of the marker up to the opening quote of the name. */
	zc_buf_printf(out, "# %lu \"", line);

	/* Writes the name, escaping the backslash and the double quote so that a reader finds the name's end. */
	if (file != NULL) {
		for (cursor = file; *cursor != '\0'; cursor++) {
			if (*cursor == '\\' || *cursor == '"')
				zc_buf_putc(out, '\\');

			zc_buf_putc(out, *cursor);
		}
	}

	/* Closes the name and adds the flag: 1 for a header entered, 2 for the including file returned to. */
	zc_buf_putc(out, '"');
	if (flag == MARKER_ENTER)
		zc_buf_puts(out, " 1");
	else if (flag == MARKER_LEAVE)
		zc_buf_puts(out, " 2");

	/* A system header's lines say so with the flag 3. */
	if (system != 0)
		zc_buf_puts(out, " 3");

	zc_buf_putc(out, '\n');
}

/*
 * Tells whether a space must separate two tokens so they do not join.
 *
 * Two tokens written with nothing between them are read back as the
 * tokens of their joined text.  They stay apart only if that text is
 * again exactly two tokens, the first as long as the first of the pair.
 * A text that cannot be read (an unterminated comment, for one) needs the
 * space too, unless what cannot be read is the next token itself, a literal
 * left open to the end of its line: the space would not mend it.  Nothing is
 * diagnosed.
 */
static int
needs_separator(
	struct pp_state *pp,
	const struct pp_token *previous,
	const struct pp_token *next)
{
	struct pp_token tokens[3];
	const char *found;
	char *joined;
	size_t length;
	unsigned count;
	int status;

	/* A kept comment ends where it ends, and starts a new token unless a slash comes right before it. */
	if (previous->kind == PP_TOKEN_COMMENT)
		return 0;
	if (next->kind == PP_TOKEN_COMMENT)
		return previous->length != 0 && previous->spelling[previous->length - 1] == '/';

	/* A string or character constant is complete: no token continues it. */
	if (previous->kind == PP_TOKEN_STRING_LITERAL || previous->kind == PP_TOKEN_CHAR_CONSTANT)
		return 0;

	/* So is a literal left open: it ran to the end of its line, and only a macro's next token can follow it. */
	if (pp_lex_open_literal(pp, previous))
		return 0;

	/* A bracket, a semicolon or a comma is a whole token that no other token continues. */
	if (previous->length == 1) {
		found = strchr(closed_punctuators, previous->spelling[0]);

		/* The search also finds the terminating NUL of the list, which is no punctuator. */
		if (found != NULL && previous->spelling[0] != '\0')
			return 0;
	}

	/* Builds the text the two spellings make when written together. */
	length = previous->length + next->length;
	joined = zc_xmalloc(length);
	memcpy(joined, previous->spelling, previous->length);
	memcpy(joined + previous->length, next->spelling, next->length);

	/* Reads the joined text back, quietly, up to one token more than the pair. */
	count = 0;
	status = pp_lex_spelling(pp, joined, length, 1, tokens, 3, &count);
	free(joined);

	/* A text that cannot be read as tokens must be kept apart, unless only the open literal after the previous token fails. */
	if (status < 0) {
		if (count == 1 && tokens[0].length == previous->length && pp_lex_open_literal(pp, next))
			return 0;
		return 1;
	}

	/* A different number of tokens means the two have run together (or split elsewhere). */
	if (count != 2)
		return 1;

	/* Two tokens, but the first must be the previous token and not a different split. */
	if (tokens[0].length != previous->length)
		return 1;

	/* The pair reads back as it was written. */
	return 0;
}

/*
 * Writes the markers for the first count changes of file that the run recorded since the last
 * token, and records the place they leave the output in: a header entered gets the line with the
 * flag 1 and one without it, a return gets the line with the flag 2, and a line marker of the
 * input that neither entered nor returned gets one line with neither. Every line that goes to a
 * system header also has the flag 3. Output that has not begun first names the main file, and an
 * entry from a file that was renamed since the last text names that file first. The
 * changes after the first count are kept, in order, for a later call. A -dU line is held, with
 * the changes after it, while next is the token that begins the line of the use, so that it comes
 * after that line; next is NULL when everything is written.
 */
static void
drain_changes(
	struct pp_state *pp,
	size_t count,
	const struct pp_token *next,
	struct zc_buf *out,
	int line_markers,
	const char **file,
	unsigned long *line,
	unsigned *depth,
	int *system,
	int *shown_system,
	int *at_line_start,
	int *written)
{
	const struct pp_file_change *change;
	struct pp_token place;
	size_t index;
	int behind;
	int renamed;

	if (count > pp->file_changes.count)
		count = pp->file_changes.count;

	for (index = 0; index < count; index++) {
		change = zc_vec_at(&pp->file_changes, index);

		/* A -dU line goes after the line of the use, which the token that starts the output line is still on. */
		if (change->after_use != 0 && next != NULL && next->depth == change->depth &&
		    same_name(next->loc.file, change->file) != 0 && next->loc.line == change->line)
			break;

		/* A directive line goes on a line of its own: at its source line when the output has not passed it, else where the output is. */
		if (change->text != NULL) {
			if (*written != 0 && *at_line_start == 0) {
				zc_buf_putc(out, '\n');
				*line = *line + 1;
				*at_line_start = 1;
			}
			behind = 0;
			if (*written != 0 && *depth == change->depth && same_name(*file, change->file) != 0 && change->line < *line)
				behind = 1;
			if (behind == 0) {
				memset(&place, 0, sizeof(place));
				place.loc.file = change->file;
				place.loc.line = change->line;
				place.depth = change->depth;
				start_line(pp, out, &place, line_markers, file, line, depth, *system, shown_system, at_line_start, *written);
			}
			zc_buf_append(out, change->text, change->length);
			zc_buf_putc(out, '\n');
			*line = *line + 1 + count_newlines(change->text, change->length);
			*written = 1;
			continue;
		}

		/* The output may still be under another name than the file that entered this one: a #line or a marker renamed that and no text came after. */
		renamed = 0;
		if (change->entered != 0 && change->from_file != NULL && same_name(*file, change->from_file) == 0)
			renamed = 1;

		/* Output that has not begun names the main file first; a preprocessed input is only a carrier, and the name its first marker gave stands for it. */
		if (*written == 0 && (renamed == 0 || pp->options->preprocessed == 0))
			write_marker(out, 1, *file, MARKER_PLAIN, *system);
		else if (*written != 0 && *at_line_start == 0)
			zc_buf_putc(out, '\n');

		/* Names the including file as it was called at the entry, so that the return to it finds that name. */
		if (renamed != 0)
			write_marker(out, change->from_line, change->from_file, MARKER_PLAIN, *system);

		/* Writes the change itself. */
		if (change->plain != 0) {
			write_marker(out, change->line, change->file, MARKER_PLAIN, change->system);
		} else if (change->entered != 0) {
			write_marker(out, change->line, change->file, MARKER_ENTER, change->system);
			write_marker(out, change->line, change->file, MARKER_PLAIN, change->system);
		} else {
			write_marker(out, change->line, change->file, MARKER_LEAVE, change->system);
		}
		*written = 1;
		*file = change->file;
		*line = change->line;
		*depth = change->depth;
		*system = change->system;
		*shown_system = change->system;
		*at_line_start = 1;
	}

	/* Moves the changes not written to the front, to be written before a later token. */
	if (index > 0 && index < pp->file_changes.count)
		memmove(pp->file_changes.items, zc_vec_at(&pp->file_changes, index), (pp->file_changes.count - index) * pp->file_changes.item_size);
	pp->file_changes.count -= index;
}

/*
 * Appends a file name as make reads it in a rule: a space, a '#' and a '$' are escaped.
 */
void
pp_append_make_name(
	struct zc_buf *out,
	const char *name)
{
	size_t index;

	/* Copies the name, escaping the characters that make would take for syntax. */
	for (index = 0; name[index] != '\0'; index++) {
		if (name[index] == ' ')
			zc_buf_puts(out, "\\ ");
		else if (name[index] == '#')
			zc_buf_puts(out, "\\#");
		else if (name[index] == '$')
			zc_buf_puts(out, "$$");
		else
			zc_buf_putc(out, name[index]);
	}
}

/*
 * Appends the make rule of the run's dependencies: the targets, the source
 * and each header on a continued line, then the empty rules of -MP.
 */
void
pp_write_dependencies(
	const struct pp_state *pp,
	const char *targets,
	const char *source,
	int user_only,
	int phony,
	struct zc_buf *out)
{
	const struct zc_vec *dependencies;
	const struct pp_dependency *dependency;
	size_t index;

	/* The first line: the targets, the source and, each on a continued line, the headers. */
	dependencies = pp_dependencies(pp);
	zc_buf_puts(out, targets);
	zc_buf_puts(out, ":");
	if (source != NULL) {
		zc_buf_puts(out, " ");
		pp_append_make_name(out, source);
	}
	for (index = 0; index < dependencies->count; index++) {
		dependency = zc_vec_at(dependencies, index);
		if (user_only != 0 && dependency->system != 0)
			continue;
		zc_buf_puts(out, " \\\n ");
		pp_append_make_name(out, dependency->path);
	}
	zc_buf_puts(out, "\n");

	/* -MP adds an empty rule for every header, so that deleting a header does not stop make. */
	if (phony == 0)
		return;
	for (index = 0; index < dependencies->count; index++) {
		dependency = zc_vec_at(dependencies, index);
		if (user_only != 0 && dependency->system != 0)
			continue;
		pp_append_make_name(out, dependency->path);
		zc_buf_puts(out, ":\n");
	}
}

/*
 * Returns the number of new-lines in the length bytes at text.
 */
static unsigned long
count_newlines(
	const char *text,
	size_t length)
{
	unsigned long count;
	size_t index;

	/* Counts every new-line character. */
	count = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == '\n')
			count++;
	}

	/* The count. */
	return count;
}

/*
 * Appends to out a #define line for every macro defined at the end of the run.
 *
 * The names come in the order they were first defined; one #undef'd and not
 * defined again is left out, and so are the built-in __FILE__, __LINE__,
 * __DATE__ and __TIME__.  A function-like macro lists its parameters
 * separated by commas, the variable ones as "...".  The replacement list is
 * written with one space where the definition had white space.
 */
void
pp_write_macros(
	const struct pp_state *pp,
	struct zc_buf *out)
{
	const struct zc_hash_entry *entry;
	const struct pp_macro *macro;
	size_t count;
	size_t index;

	count = zc_hash_count(&pp->macros);
	for (index = 0; index < count; index++) {
		entry = zc_hash_entry_at(&pp->macros, index);
		macro = entry->value;

		/* Skips a name that is not defined now, and the built-in macros. */
		if (macro == &pp_undefined_marker || macro->builtin != 0)
			continue;

		pp_append_definition(out, macro, 0);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Appends "#define name", the parameters and the replacement list of a macro, or the name alone.
 *
 * A function-like macro lists its parameters separated by commas, the
 * variable ones as "..." or, when the parameter has a name, as the name
 * followed by "...".  The replacement list follows one space, which
 * an empty list also has, with one space where the definition had white
 * space.
 */
void
pp_append_definition(
	struct zc_buf *out,
	const struct pp_macro *macro,
	int names_only)
{
	unsigned item;
	int unnamed;

	/* The name; -dN stops here. */
	zc_buf_puts(out, "#define ");
	zc_buf_puts(out, macro->name);
	if (names_only != 0)
		return;

	/* The parameters of a function-like macro. */
	if (macro->function_like != 0) {
		zc_buf_putc(out, '(');
		for (item = 0; item < macro->param_count; item++) {
			if (item != 0)
				zc_buf_putc(out, ',');
			if (macro->variadic == 0 || item + 1 != macro->param_count) {
				zc_buf_puts(out, macro->params[item]);
				continue;
			}

			/* The variable parameter of "..." has no name of its own; a named one is written with its name before the dots. */
			unnamed = strcmp(macro->params[item], "__VA_ARGS__");
			if (unnamed != 0)
				zc_buf_puts(out, macro->params[item]);
			zc_buf_puts(out, "...");
		}
		zc_buf_putc(out, ')');
	}

	/* The replacement list after one space. */
	zc_buf_putc(out, ' ');

	/* A macro of the traditional mode keeps its list as it was written. */
	if (macro->text != NULL) {
		zc_buf_append(out, macro->text, macro->text_length);
		return;
	}
	for (item = 0; item < macro->body_count; item++) {
		if (item != 0 && (macro->body[item].flags & PP_TOKEN_LEADING_SPACE) != 0)
			zc_buf_putc(out, ' ');
		zc_buf_append(out, macro->body[item].spelling, macro->body[item].length);
	}
}

/*
 * -dD, -dN: writes the macros defined before the first line, in the order they were defined.
 *
 * They come under the name <built-in> when markers are written; the first
 * line of the text then names its file again.
 */
static void
write_predefined(
	struct pp_state *pp,
	struct zc_buf *out,
	int line_markers)
{
	const struct zc_hash_entry *entry;
	const struct pp_macro *macro;
	size_t count;
	size_t index;

	if (line_markers != 0)
		write_marker(out, 1, "<built-in>", MARKER_PLAIN, 0);
	count = zc_hash_count(&pp->macros);
	for (index = 0; index < count; index++) {
		entry = zc_hash_entry_at(&pp->macros, index);
		macro = entry->value;
		if (macro == &pp_undefined_marker || macro->builtin != 0)
			continue;
		pp_append_definition(out, macro, pp->options->dump_directives == PP_DUMP_NAMES);
		zc_buf_putc(out, '\n');
	}
}

/*
 * Records a directive line for pp_write_text to write at loc.
 *
 * Nothing is recorded unless pp_write_text asked for the lines, nor in a
 * file whose text is dropped (-imacros).
 */
void
pp_echo_line(
	struct pp_state *pp,
	const struct zc_loc *loc,
	const struct zc_buf *line)
{
	struct pp_file_change *change;

	if (pp->keep_echoes == 0)
		return;
	if (pp->source != NULL && pp->source->drop_text != 0)
		return;

	change = zc_vec_push(&pp->file_changes);
	memset(change, 0, sizeof(*change));
	change->file = loc->file;
	change->line = loc->line;
	if (pp->source != NULL)
		change->depth = pp->source->depth;
	change->text = pp_intern(pp, (const char *)line->data, line->length);
	change->length = line->length;
}

/*
 * -dD, -dN: records the #define line of a macro, or the #undef line of a name when macro is NULL.
 */
void
pp_echo_definition(
	struct pp_state *pp,
	const struct zc_loc *loc,
	const char *name,
	const struct pp_macro *macro)
{
	struct zc_buf line;
	int names_only;

	if (pp->options->dump_directives != PP_DUMP_DEFINES && pp->options->dump_directives != PP_DUMP_NAMES)
		return;

	names_only = (pp->options->dump_directives == PP_DUMP_NAMES);
	zc_buf_init(&line);
	if (macro != NULL) {
		pp_append_definition(&line, macro, names_only);
	} else {
		zc_buf_puts(&line, "#undef ");
		zc_buf_puts(&line, name);
	}
	pp_echo_line(pp, loc, &line);
	zc_buf_free(&line);
}

/*
 * -dU: records the #define line of a macro the first time it is expanded or tested, or the #undef line of a name tested while undefined (macro NULL) the first time.
 *
 * Each definition is written once, and each undefined name once.  The
 * built-in macros have no definition to write.
 */
void
pp_echo_use(
	struct pp_state *pp,
	const struct zc_loc *loc,
	const char *name,
	struct pp_macro *macro)
{
	struct zc_buf line;
	size_t before;

	if (pp->options->dump_directives != PP_DUMP_USED || pp->keep_echoes == 0)
		return;
	if (pp->source != NULL && pp->source->drop_text != 0)
		return;

	zc_buf_init(&line);
	if (macro != NULL) {
		if (macro->dumped != 0 || macro->builtin != 0) {
			zc_buf_free(&line);
			return;
		}
		macro->dumped = 1;
		pp_append_definition(&line, macro, 0);
	} else {
		if (zc_hash_get(&pp->tested_undefined, name, strlen(name)) != NULL) {
			zc_buf_free(&line);
			return;
		}
		zc_hash_put(&pp->tested_undefined, name, strlen(name), &echoed_marker);
		zc_buf_puts(&line, "#undef ");
		zc_buf_puts(&line, name);
	}
	before = pp->file_changes.count;
	pp_echo_line(pp, loc, &line);
	zc_buf_free(&line);

	/* The line goes after the line of the use. */
	if (pp->file_changes.count > before)
		((struct pp_file_change *)zc_vec_at(&pp->file_changes, before))->after_use = 1;
}

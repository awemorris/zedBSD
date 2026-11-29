/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Formats manual pages written with the man macros.
 *
 * The formatter reads the source of a page line by line.  A line that
 * starts with a period or an apostrophe is a request: one of the man
 * macros, which set the layout, or anything else, which is dropped.  Any
 * other line is text.  Text is cut into words and filled into lines no
 * longer than the page, at the indent the macros set, except between .nf
 * and .fi (or .EX and .EE), where each source line is one output line.
 *
 * The escapes of the text change the font (\fB, \fI, \fR, \fP), name a
 * special character (\(em, \[bu]), or stand for a character the source
 * cannot write directly (\-, \e).  The ones that move the text on a
 * typesetter, such as \h and \v, are skipped with their arguments.
 */

#include "userland/base/man/format.h"

#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

/* The columns between the left edge and the body of a section. */
#define MAN_SECTION_INDENT 7

/* The columns between the left edge and a subsection heading. */
#define MAN_SUBSECTION_INDENT 3

/* The indent of a tagged or indented paragraph when its macro names none. */
#define MAN_DEFAULT_PREVAILING 7

/* How deep .RS may nest; deeper ones keep the deepest indent. */
#define MAN_RS_DEPTH 16

/* How many arguments of a request are read; the rest are ignored. */
#define MAN_ARGUMENT_MAX 9

/* The narrowest page the formatter fills, whatever the terminal says. */
#define MAN_MINIMUM_WIDTH 20

/* The fields of .TH that are kept, each cut to this many bytes. */
#define MAN_TITLE_FIELD 128

/* A cell's font: roman, bold, italic, or bold italic (shown as bold). */
#define MAN_FONT_ROMAN 0
#define MAN_FONT_BOLD 1
#define MAN_FONT_ITALIC 2
#define MAN_FONT_BOLD_ITALIC 3

/*
 * What the next input line that produces text is collected for.
 *
 * .TP takes its tag from the next line, and .SH and .SS without arguments
 * take their heading from it, so that line is held back from the filled
 * text until it ends.
 */
enum man_collect {
	MAN_COLLECT_NONE,
	MAN_COLLECT_TAG,
	MAN_COLLECT_SECTION,
	MAN_COLLECT_SUBSECTION
};

/*
 * The macros the formatter acts on.
 *
 * A request whose name is not among them is dropped with its arguments,
 * so a page that uses a macro of another package still shows its text.
 */
enum man_macro {
	MAN_MACRO_UNKNOWN,
	MAN_MACRO_TH,
	MAN_MACRO_SH,
	MAN_MACRO_SS,
	MAN_MACRO_PP,
	MAN_MACRO_TP,
	MAN_MACRO_IP,
	MAN_MACRO_RS,
	MAN_MACRO_RE,
	MAN_MACRO_B,
	MAN_MACRO_I,
	MAN_MACRO_SB,
	MAN_MACRO_SM,
	MAN_MACRO_BR,
	MAN_MACRO_BI,
	MAN_MACRO_IR,
	MAN_MACRO_RB,
	MAN_MACRO_RI,
	MAN_MACRO_IB,
	MAN_MACRO_NF,
	MAN_MACRO_FI,
	MAN_MACRO_BR_BREAK,
	MAN_MACRO_SP,
	MAN_MACRO_EX,
	MAN_MACRO_EE
};

/*
 * One byte of formatted text with the font it is shown in.
 *
 * A character of several UTF-8 bytes takes several cells of the same font;
 * only its first byte counts as a column.  A space marked unbreakable is
 * part of a word and never ends a line.
 */
struct man_cell {
	unsigned char byte;
	unsigned char font;
	unsigned char unbreakable;
};

/*
 * A growing run of cells: the line being filled, the word being read, or
 * a tag or heading being collected.
 */
struct man_cells {
	struct man_cell *cells;
	size_t count;
	size_t capacity;
	unsigned width;
};

/*
 * The name of a macro and the macro it stands for.
 */
struct man_macro_name {
	const char *name;
	enum man_macro macro;
};

/*
 * The name of a special character or string and the text it is shown as.
 */
struct man_special {
	const char *name;
	const char *text;
};

/*
 * The state of one formatting run, from the first line of the source to
 * the footer.
 *
 * The run owns the cell buffers and frees them at the end.  An error of
 * writing or of memory is kept in error and stops the output; the run
 * still reads to the end so that the caller sees one result.
 */
struct man_formatter {
	FILE *output;
	enum man_format_style style;
	unsigned line_length;
	int error;

	/* The font of the next cell, and the one \fP returns to. */
	int font;
	int previous_font;

	/* A font set by .B or .I without arguments, for the next text line. */
	int next_line_font;

	/* The left margin of paragraphs, which .RS moves, and its saved values. */
	unsigned paragraph_indent;
	unsigned rs_stack[MAN_RS_DEPTH];
	unsigned rs_depth;

	/* The indent of a tagged paragraph's body, and of the lines to come. */
	unsigned prevailing;
	unsigned indent;

	/* Whether text is filled, or each source line is one output line. */
	int fill;

	/* The output line being built, its indent, and whether a word joins it. */
	struct man_cells line;
	unsigned line_indent;
	int line_glue;

	/* The word being read, and a tag or heading being collected. */
	struct man_cells word;
	struct man_cells collected;
	enum man_collect collect;

	/* \c at the end of a line: the next line continues the same word. */
	int join_next;

	/* The blank lines asked for before the next output line. */
	unsigned blank_pending;

	/* After a heading, the paragraph macros add no space until text comes. */
	int no_space;

	/* Whether anything has been written, so leading space is left out. */
	int output_started;

	/* For the plain collection of the NAME line, the buffer filled instead. */
	char *plain;
	size_t plain_size;
	size_t plain_length;

	/* The fields of .TH, for the header and the footer. */
	int have_title;
	char title[MAN_TITLE_FIELD];
	char section[MAN_TITLE_FIELD];
	char date[MAN_TITLE_FIELD];
	char source[MAN_TITLE_FIELD];
	char manual[MAN_TITLE_FIELD];
};

/*
 * The macros by name.
 *
 * The table is read when a request is dispatched; .br is listed under its
 * own value because .BR is the font macro.
 */
static const struct man_macro_name man_macro_names[] = {
	{"TH", MAN_MACRO_TH},
	{"SH", MAN_MACRO_SH},
	{"SS", MAN_MACRO_SS},
	{"PP", MAN_MACRO_PP},
	{"LP", MAN_MACRO_PP},
	{"P", MAN_MACRO_PP},
	{"TP", MAN_MACRO_TP},
	{"IP", MAN_MACRO_IP},
	{"RS", MAN_MACRO_RS},
	{"RE", MAN_MACRO_RE},
	{"B", MAN_MACRO_B},
	{"I", MAN_MACRO_I},
	{"SB", MAN_MACRO_SB},
	{"SM", MAN_MACRO_SM},
	{"BR", MAN_MACRO_BR},
	{"BI", MAN_MACRO_BI},
	{"IR", MAN_MACRO_IR},
	{"RB", MAN_MACRO_RB},
	{"RI", MAN_MACRO_RI},
	{"IB", MAN_MACRO_IB},
	{"nf", MAN_MACRO_NF},
	{"fi", MAN_MACRO_FI},
	{"br", MAN_MACRO_BR_BREAK},
	{"sp", MAN_MACRO_SP},
	{"EX", MAN_MACRO_EX},
	{"EE", MAN_MACRO_EE},
	{NULL, MAN_MACRO_UNKNOWN}
};

/*
 * The special characters, written \(xx or \[name], as plain ASCII.
 *
 * The pages are read on terminals of every kind, so the characters a
 * typesetter would draw are spelled with the ASCII that reads the same.
 */
static const struct man_special man_special_characters[] = {
	{"em", "--"},
	{"en", "-"},
	{"hy", "-"},
	{"mi", "-"},
	{"pl", "+"},
	{"mu", "x"},
	{"di", "/"},
	{"eq", "="},
	{"bu", "*"},
	{"ci", "o"},
	{"lq", "\""},
	{"rq", "\""},
	{"oq", "'"},
	{"cq", "'"},
	{"aq", "'"},
	{"dq", "\""},
	{"ga", "`"},
	{"aa", "'"},
	{"ti", "~"},
	{"ha", "^"},
	{"rs", "\\"},
	{"sl", "/"},
	{"ba", "|"},
	{"or", "|"},
	{"co", "(C)"},
	{"rg", "(R)"},
	{"tm", "(TM)"},
	{"<=", "<="},
	{">=", ">="},
	{"!=", "!="},
	{"->", "->"},
	{"<-", "<-"},
	{"de", "deg"},
	{"sc", "S"},
	{"dg", "+"},
	{"lB", "["},
	{"rB", "]"},
	{"lC", "{"},
	{"rC", "}"},
	{"la", "<"},
	{"ra", ">"},
	{"at", "@"},
	{"sh", "#"},
	{"Do", "$"},
	{"po", "L"},
	{"ct", "c"},
	{NULL, NULL}
};

/*
 * The predefined strings, written \*x, \*(xx or \*[name].
 */
static const struct man_special man_strings[] = {
	{"R", "(R)"},
	{"Tm", "(TM)"},
	{"lq", "\""},
	{"rq", "\""},
	{NULL, NULL}
};

static void formatter_start(struct man_formatter *formatter, FILE *output, const struct man_format_options *options);
static void formatter_finish(struct man_formatter *formatter);
static void process_line(struct man_formatter *formatter, char *line);
static void process_request(struct man_formatter *formatter, char *line);
static void process_text_line(struct man_formatter *formatter, char *line);
static void end_input_line(struct man_formatter *formatter, int produced_text);
static enum man_macro lookup_macro(const char *name);
static int split_arguments(char *text, char **arguments);
static void request_title(struct man_formatter *formatter, char **arguments, int count);
static void request_heading(struct man_formatter *formatter, enum man_collect kind, char **arguments, int count);
static void request_paragraph(struct man_formatter *formatter);
static void request_tagged(struct man_formatter *formatter, char **arguments, int count);
static void request_indented(struct man_formatter *formatter, char **arguments, int count);
static void request_shift_right(struct man_formatter *formatter, char **arguments, int count);
static void request_shift_left(struct man_formatter *formatter);
static void request_font(struct man_formatter *formatter, int font, char **arguments, int count);
static void request_alternate(struct man_formatter *formatter, int first_font, int second_font, char **arguments, int count);
static void request_space(struct man_formatter *formatter, char **arguments, int count);
static void finish_collection(struct man_formatter *formatter);
static void place_tag(struct man_formatter *formatter, unsigned left, unsigned body);
static void process_text(struct man_formatter *formatter, const char *text);
static const char *process_escape(struct man_formatter *formatter, const char *text);
static const char *read_escape_name(const char *text, char *name, size_t size);
static const char *skip_delimited(const char *text);
static void put_font(struct man_formatter *formatter, int font);
static void put_string(struct man_formatter *formatter, const char *text);
static void put_tab(struct man_formatter *formatter);
static void put_cell(struct man_formatter *formatter, unsigned char byte, int unbreakable);
static void end_word(struct man_formatter *formatter);
static void break_line(struct man_formatter *formatter);
static void flush_line(struct man_formatter *formatter, int keep_empty);
static void ask_space(struct man_formatter *formatter, unsigned lines);
static void write_header(struct man_formatter *formatter);
static void write_footer(struct man_formatter *formatter);
static void write_three_parts(struct man_formatter *formatter, const char *left, const char *center, const char *right);
static void write_pending_space(struct man_formatter *formatter);
static void write_cells(struct man_formatter *formatter, const struct man_cells *cells);
static void write_spaces(struct man_formatter *formatter, unsigned count);
static void write_byte(struct man_formatter *formatter, unsigned char byte);
static int cells_append(struct man_formatter *formatter, struct man_cells *cells, unsigned char byte, int font, int unbreakable);
static void cells_append_cells(struct man_formatter *formatter, struct man_cells *cells, const struct man_cells *source);
static void cells_clear(struct man_cells *cells);
static void cells_free(struct man_cells *cells);
static unsigned parse_width(const char *text, unsigned fallback);
static void copy_field(char *field, const char *text);
static const char *section_manual(const char *section);
static int read_source_line(FILE *input, char **line, size_t *capacity);

/*
 * Formats one manual page from its source to the output.
 *
 * Returns 0 when the whole page was written, and -1 when reading the
 * source, writing the output or allocating memory failed.
 */
int
man_format_page(
	FILE *input,
	FILE *output,
	const struct man_format_options *options)
{
	struct man_formatter formatter;
	char *line;
	size_t capacity;
	int got;
	int read_failed;
	int error;

	/* Starts the run with the page's width and style. */
	formatter_start(&formatter, output, options);

	/* Formats each source line in turn. */
	line = NULL;
	capacity = 0;
	for (;;) {
		got = read_source_line(input, &line, &capacity);
		if (got <= 0)
			break;

		process_line(&formatter, line);
	}

	/* A read error is reported like a write error. */
	read_failed = 0;
	if (got < 0)
		read_failed = 1;

	/* Ends the last line and writes the footer. */
	formatter_finish(&formatter);
	free(line);

	/* Reports a failed read, write or allocation. */
	error = formatter.error;
	if (read_failed)
		error = 1;
	if (error != 0)
		return -1;

	/* Succeeded: the whole page is written. */
	return 0;
}

/*
 * Reads the text of a page's NAME section as one plain line.
 *
 * The escapes are turned into the characters they stand for and the fonts
 * are dropped, so the line reads like "man - display manual pages".
 * Returns 0 when the page has a NAME section with text, and -1 otherwise.
 */
int
man_format_name_line(
	FILE *input,
	char *buffer,
	size_t size)
{
	static const struct man_format_options plain_options = {80, MAN_FORMAT_PLAIN};
	struct man_formatter formatter;
	char *line;
	size_t capacity;
	char *arguments[MAN_ARGUMENT_MAX];
	char *name;
	char *rest;
	enum man_macro macro;
	int in_name;
	int count;
	int got;
	int compare;

	/* Refuses a buffer that cannot hold even the terminating byte. */
	if (size == 0)
		return -1;

	/* Starts a run that writes plain text into the buffer. */
	formatter_start(&formatter, NULL, &plain_options);
	formatter.plain = buffer;
	formatter.plain_size = size;
	formatter.plain_length = 0;
	buffer[0] = '\0';

	/* Reads up to the NAME section, then its text up to the next heading. */
	line = NULL;
	capacity = 0;
	in_name = 0;
	for (;;) {
		got = read_source_line(input, &line, &capacity);
		if (got <= 0)
			break;

		/* A text line inside the section is part of the name line. */
		if (line[0] != '.' && line[0] != '\'') {
			if (in_name) {
				process_text(&formatter, line);
				put_cell(&formatter, ' ', 0);
			}
			continue;
		}

		/* A request: its name, then its arguments. */
		name = line + 1;
		while (*name == ' ' || *name == '\t')
			name++;
		rest = name;
		while (*rest != '\0' && *rest != ' ' && *rest != '\t')
			rest++;
		if (*rest != '\0') {
			*rest = '\0';
			rest++;
		}
		macro = lookup_macro(name);
		count = split_arguments(rest, arguments);

		/* A heading starts or ends the NAME section. */
		if (macro == MAN_MACRO_SH || macro == MAN_MACRO_SS) {
			if (in_name)
				break;

			/* Only a section headed NAME is the one looked for. */
			if (count > 0) {
				compare = strcmp(arguments[0], "NAME");
				if (compare == 0)
					in_name = 1;
			}
			continue;
		}

		/* Inside the section, the font macros carry text as well. */
		if (in_name) {
			request_font(&formatter, MAN_FONT_ROMAN, arguments, count);
			put_cell(&formatter, ' ', 0);
		}
	}
	free(line);
	cells_free(&formatter.line);
	cells_free(&formatter.word);
	cells_free(&formatter.collected);

	/* Drops the space left after the last word. */
	while (formatter.plain_length > 0 && buffer[formatter.plain_length - 1] == ' ') {
		formatter.plain_length--;
		buffer[formatter.plain_length] = '\0';
	}

	/* A page without a NAME section, or with an empty one, has no name line. */
	if (formatter.plain_length == 0)
		return -1;

	/* Succeeded: the buffer holds the name line. */
	return 0;
}

/* Sets up a run that writes to the output with the given options. */
static void
formatter_start(
	struct man_formatter *formatter,
	FILE *output,
	const struct man_format_options *options)
{
	unsigned width;

	/* Fills to two columns short of the width, never narrower than a minimum. */
	width = options->width;
	if (width < MAN_MINIMUM_WIDTH)
		width = MAN_MINIMUM_WIDTH;

	/* Starts with an empty page in roman, filled, at the body's indent. */
	memset(formatter, 0, sizeof(*formatter));
	formatter->output = output;
	formatter->style = options->style;
	formatter->line_length = width - 2;
	formatter->font = MAN_FONT_ROMAN;
	formatter->previous_font = MAN_FONT_ROMAN;
	formatter->next_line_font = -1;
	formatter->paragraph_indent = MAN_SECTION_INDENT;
	formatter->prevailing = MAN_DEFAULT_PREVAILING;
	formatter->indent = MAN_SECTION_INDENT;
	formatter->line_indent = MAN_SECTION_INDENT;
	formatter->fill = 1;
	formatter->collect = MAN_COLLECT_NONE;
}

/* Ends the last line, writes the footer and frees the buffers. */
static void
formatter_finish(
	struct man_formatter *formatter)
{
	/* A tag or heading left waiting at the end is shown as it is. */
	if (formatter->collect != MAN_COLLECT_NONE)
		finish_collection(formatter);

	/* Writes what is left of the text, then the footer. */
	break_line(formatter);
	write_footer(formatter);

	/* Frees the cell buffers. */
	cells_free(&formatter->line);
	cells_free(&formatter->word);
	cells_free(&formatter->collected);
}

/* Formats one source line, a request or text. */
static void
process_line(
	struct man_formatter *formatter,
	char *line)
{
	/* A line that starts with the control character is a request. */
	if (line[0] == '.' || line[0] == '\'') {
		process_request(formatter, line);
		return;
	}

	/* Anything else is text. */
	process_text_line(formatter, line);
}

/* Acts on one request line. */
static void
process_request(
	struct man_formatter *formatter,
	char *line)
{
	char *arguments[MAN_ARGUMENT_MAX];
	char *name;
	char *rest;
	enum man_macro macro;
	int count;
	int produced;

	/* The name follows the control character and any blanks. */
	name = line + 1;
	while (*name == ' ' || *name == '\t')
		name++;

	/* A comment, or a line with only the control character, does nothing. */
	if (name[0] == '\0')
		return;
	if (name[0] == '\\' && name[1] == '"')
		return;

	/* Cuts the name off the arguments. */
	rest = name;
	while (*rest != '\0' && *rest != ' ' && *rest != '\t')
		rest++;
	if (*rest != '\0') {
		*rest = '\0';
		rest++;
	}

	/* Finds the macro and its arguments. */
	macro = lookup_macro(name);
	count = split_arguments(rest, arguments);

	/* Runs the macro; only the font macros give text to the line. */
	produced = 0;
	switch (macro) {
	case MAN_MACRO_TH:
		request_title(formatter, arguments, count);
		break;
	case MAN_MACRO_SH:
		request_heading(formatter, MAN_COLLECT_SECTION, arguments, count);
		break;
	case MAN_MACRO_SS:
		request_heading(formatter, MAN_COLLECT_SUBSECTION, arguments, count);
		break;
	case MAN_MACRO_PP:
		request_paragraph(formatter);
		break;
	case MAN_MACRO_TP:
		request_tagged(formatter, arguments, count);
		break;
	case MAN_MACRO_IP:
		request_indented(formatter, arguments, count);
		break;
	case MAN_MACRO_RS:
		request_shift_right(formatter, arguments, count);
		break;
	case MAN_MACRO_RE:
		request_shift_left(formatter);
		break;
	case MAN_MACRO_B:
	case MAN_MACRO_SB:
		request_font(formatter, MAN_FONT_BOLD, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_I:
		request_font(formatter, MAN_FONT_ITALIC, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_SM:
		request_font(formatter, formatter->font, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_BR:
		request_alternate(formatter, MAN_FONT_BOLD, MAN_FONT_ROMAN, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_BI:
		request_alternate(formatter, MAN_FONT_BOLD, MAN_FONT_ITALIC, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_IR:
		request_alternate(formatter, MAN_FONT_ITALIC, MAN_FONT_ROMAN, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_RB:
		request_alternate(formatter, MAN_FONT_ROMAN, MAN_FONT_BOLD, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_RI:
		request_alternate(formatter, MAN_FONT_ROMAN, MAN_FONT_ITALIC, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_IB:
		request_alternate(formatter, MAN_FONT_ITALIC, MAN_FONT_BOLD, arguments, count);
		produced = count;
		break;
	case MAN_MACRO_NF:
	case MAN_MACRO_EX:
		break_line(formatter);
		formatter->fill = 0;
		break;
	case MAN_MACRO_FI:
	case MAN_MACRO_EE:
		break_line(formatter);
		formatter->fill = 1;
		break;
	case MAN_MACRO_BR_BREAK:
		break_line(formatter);
		break;
	case MAN_MACRO_SP:
		request_space(formatter, arguments, count);
		break;
	case MAN_MACRO_UNKNOWN:
		break;
	}

	/* A macro that gave text ends its input line like a text line. */
	if (produced > 0)
		end_input_line(formatter, 1);
}

/* Adds one text line to the page. */
static void
process_text_line(
	struct man_formatter *formatter,
	char *line)
{
	int saved_font;
	int line_font;

	/* An empty line in filled text is a paragraph break with a blank line. */
	if (formatter->fill && line[0] == '\0') {
		break_line(formatter);
		ask_space(formatter, 1);
		return;
	}

	/*
	 * A line that starts with blanks in filled text starts a new output
	 * line, and its leading blanks are kept as unbreakable spaces.
	 */
	if (formatter->fill && (line[0] == ' ' || line[0] == '\t')) {
		if (formatter->collect == MAN_COLLECT_NONE)
			break_line(formatter);
		while (*line == ' ' || *line == '\t') {
			put_cell(formatter, ' ', 1);
			line++;
		}
	}

	/*
	 * A .B or .I without arguments sets the font of this one line; the
	 * font in effect before it comes back at the end.
	 */
	line_font = formatter->next_line_font;
	formatter->next_line_font = -1;
	saved_font = formatter->font;
	if (line_font >= 0)
		put_font(formatter, line_font);

	/* Adds the text with its escapes. */
	process_text(formatter, line);

	/* Restores the font a one-line font macro replaced. */
	if (line_font >= 0)
		put_font(formatter, saved_font);

	/* Ends the input line: a word boundary, or one output line in no-fill. */
	end_input_line(formatter, 1);
}

/*
 * Ends one input line that gave text: the end of a word in filled text,
 * one output line in no-fill text, and the end of a collected tag.
 */
static void
end_input_line(
	struct man_formatter *formatter,
	int produced_text)
{
	/* A tag or heading ends with the line that gave it. */
	if (formatter->collect != MAN_COLLECT_NONE) {
		if (produced_text)
			finish_collection(formatter);
		return;
	}

	/* \c at the end of the line joins the next line to the same word. */
	if (formatter->join_next) {
		formatter->join_next = 0;
		return;
	}

	/* In filled text the end of the line ends the word. */
	if (formatter->fill) {
		end_word(formatter);
		return;
	}

	/* Without fill each source line is one output line, an empty one too. */
	flush_line(formatter, 1);
}

/* Finds the macro a request names. */
static enum man_macro
lookup_macro(
	const char *name)
{
	size_t index;
	int compare;

	/* Looks the name up in the table. */
	for (index = 0; man_macro_names[index].name != NULL; index++) {
		compare = strcmp(man_macro_names[index].name, name);
		if (compare == 0)
			return man_macro_names[index].macro;
	}

	/* Any other request is dropped. */
	return MAN_MACRO_UNKNOWN;
}

/*
 * Splits the arguments of a request in place.
 *
 * Arguments are separated by blanks; a double quote starts an argument
 * that may hold blanks, in which two double quotes stand for one.  A
 * backslash keeps the character after it inside the argument, and \"
 * starts a comment that ends the arguments.  Returns how many there are.
 */
static int
split_arguments(
	char *text,
	char **arguments)
{
	char *read;
	char *write;
	char separator;
	int count;
	int quoted;

	/* Reads arguments until the end of the line or the most kept. */
	count = 0;
	read = text;
	while (count < MAN_ARGUMENT_MAX) {
		/* Skips the blanks before the argument. */
		while (*read == ' ' || *read == '\t')
			read++;
		if (*read == '\0')
			break;
		if (read[0] == '\\' && read[1] == '"')
			break;

		/* The argument starts here, quoted or not. */
		quoted = 0;
		if (*read == '"') {
			quoted = 1;
			read++;
		}
		arguments[count] = read;
		count++;

		/* Copies the argument over itself, dropping the quoting. */
		write = read;
		while (*read != '\0') {
			/* A doubled quote inside quotes is one quote. */
			if (quoted && read[0] == '"' && read[1] == '"') {
				*write++ = '"';
				read += 2;
				continue;
			}

			/* The closing quote ends a quoted argument. */
			if (quoted && read[0] == '"') {
				read++;
				break;
			}

			/* A blank ends an argument without quotes. */
			if (!quoted && (read[0] == ' ' || read[0] == '\t'))
				break;

			/* A backslash keeps the next character in the argument. */
			if (read[0] == '\\' && read[1] != '\0') {
				*write++ = *read++;
				*write++ = *read++;
				continue;
			}

			*write++ = *read++;
		}

		/*
		 * Ends the argument where its copy ends.  The blank that ended it
		 * is read first, since the copy may end on top of it.
		 */
		separator = *read;
		*write = '\0';
		if (separator == ' ' || separator == '\t')
			read++;
	}

	/* Reports how many arguments were read. */
	return count;
}

/* Keeps the title, section, date, source and manual of .TH, and writes the header. */
static void
request_title(
	struct man_formatter *formatter,
	char **arguments,
	int count)
{
	const char *manual;

	/* Keeps each field that is given. */
	formatter->have_title = 1;
	formatter->title[0] = '\0';
	formatter->section[0] = '\0';
	formatter->date[0] = '\0';
	formatter->source[0] = '\0';
	formatter->manual[0] = '\0';
	if (count > 0)
		copy_field(formatter->title, arguments[0]);
	if (count > 1)
		copy_field(formatter->section, arguments[1]);
	if (count > 2)
		copy_field(formatter->date, arguments[2]);
	if (count > 3)
		copy_field(formatter->source, arguments[3]);
	if (count > 4)
		copy_field(formatter->manual, arguments[4]);

	/* A page that names no manual is in the one its section belongs to. */
	if (formatter->manual[0] == '\0') {
		manual = section_manual(formatter->section);
		copy_field(formatter->manual, manual);
	}

	/* The header heads the page, before any text. */
	break_line(formatter);
	write_header(formatter);
}

/* Starts a section or subsection heading. */
static void
request_heading(
	struct man_formatter *formatter,
	enum man_collect kind,
	char **arguments,
	int count)
{
	int index;

	/* A heading ends the paragraph before it, with a blank line between. */
	break_line(formatter);
	formatter->no_space = 0;
	ask_space(formatter, 1);

	/* A heading leaves any relative indent and no-fill text behind. */
	formatter->rs_depth = 0;
	formatter->paragraph_indent = MAN_SECTION_INDENT;
	formatter->prevailing = MAN_DEFAULT_PREVAILING;
	formatter->fill = 1;
	formatter->next_line_font = -1;
	put_font(formatter, MAN_FONT_ROMAN);

	/* The heading's text is collected in bold. */
	cells_clear(&formatter->collected);
	formatter->collect = kind;
	put_font(formatter, MAN_FONT_BOLD);

	/* Without arguments the heading is the next line. */
	if (count == 0)
		return;

	/* The arguments are the heading, separated by spaces. */
	for (index = 0; index < count; index++) {
		if (index > 0)
			put_cell(formatter, ' ', 0);
		process_text(formatter, arguments[index]);
	}
	finish_collection(formatter);
}

/* Starts a plain paragraph at the current left margin. */
static void
request_paragraph(
	struct man_formatter *formatter)
{
	/* Ends the paragraph before, with a blank line between. */
	break_line(formatter);
	ask_space(formatter, 1);

	/* The new paragraph starts at the margin, in roman. */
	formatter->prevailing = MAN_DEFAULT_PREVAILING;
	formatter->indent = formatter->paragraph_indent;
	formatter->line_indent = formatter->paragraph_indent;
	formatter->next_line_font = -1;
	put_font(formatter, MAN_FONT_ROMAN);
}

/* Starts a paragraph whose tag is the next line. */
static void
request_tagged(
	struct man_formatter *formatter,
	char **arguments,
	int count)
{
	/* Ends the paragraph before, with a blank line between. */
	break_line(formatter);
	ask_space(formatter, 1);

	/* An indent given here is kept for the paragraphs that follow. */
	if (count > 0)
		formatter->prevailing = parse_width(arguments[0], formatter->prevailing);

	/* The next line that gives text is the tag. */
	put_font(formatter, MAN_FONT_ROMAN);
	cells_clear(&formatter->collected);
	formatter->collect = MAN_COLLECT_TAG;
}

/* Starts an indented paragraph, with the tag given as the first argument. */
static void
request_indented(
	struct man_formatter *formatter,
	char **arguments,
	int count)
{
	unsigned body;

	/* Ends the paragraph before, with a blank line between. */
	break_line(formatter);
	ask_space(formatter, 1);

	/* An indent given here is kept for the paragraphs that follow. */
	if (count > 1)
		formatter->prevailing = parse_width(arguments[1], formatter->prevailing);
	body = formatter->paragraph_indent + formatter->prevailing;

	/* Without a tag the paragraph is only indented. */
	if (count == 0 || arguments[0][0] == '\0') {
		formatter->indent = body;
		formatter->line_indent = body;
		return;
	}

	/* The tag stands at the margin, and the body at the indent. */
	cells_clear(&formatter->collected);
	formatter->collect = MAN_COLLECT_TAG;
	process_text(formatter, arguments[0]);
	formatter->collect = MAN_COLLECT_NONE;
	place_tag(formatter, formatter->paragraph_indent, body);
}

/* Moves the left margin to the right, keeping the old one for .RE. */
static void
request_shift_right(
	struct man_formatter *formatter,
	char **arguments,
	int count)
{
	unsigned shift;

	/* The margin moves by the given indent, or to the tagged body. */
	break_line(formatter);
	shift = formatter->prevailing;
	if (count > 0)
		shift = parse_width(arguments[0], formatter->prevailing);

	/* Keeps the old margin while there is room for it. */
	if (formatter->rs_depth < MAN_RS_DEPTH) {
		formatter->rs_stack[formatter->rs_depth] = formatter->paragraph_indent;
		formatter->rs_depth++;
	}

	/* The paragraphs inside start at the new margin. */
	formatter->paragraph_indent += shift;
	formatter->prevailing = MAN_DEFAULT_PREVAILING;
	formatter->indent = formatter->paragraph_indent;
	formatter->line_indent = formatter->paragraph_indent;
}

/* Returns the left margin to where the matching .RS found it. */
static void
request_shift_left(
	struct man_formatter *formatter)
{
	/* Ends the indented text. */
	break_line(formatter);

	/* Takes back the kept margin; an unmatched .RE leaves the margin. */
	if (formatter->rs_depth > 0) {
		formatter->rs_depth--;
		formatter->paragraph_indent = formatter->rs_stack[formatter->rs_depth];
	}

	/* The text after it continues at that margin. */
	formatter->prevailing = MAN_DEFAULT_PREVAILING;
	formatter->indent = formatter->paragraph_indent;
	formatter->line_indent = formatter->paragraph_indent;
}

/* Shows the arguments in one font, or sets that font for the next line. */
static void
request_font(
	struct man_formatter *formatter,
	int font,
	char **arguments,
	int count)
{
	int saved_font;
	int index;

	/* Without arguments the font is for the next text line. */
	if (count == 0) {
		formatter->next_line_font = font;
		return;
	}

	/* The arguments are words in the font, separated by spaces. */
	saved_font = formatter->font;
	put_font(formatter, font);
	for (index = 0; index < count; index++) {
		if (index > 0)
			put_cell(formatter, ' ', 0);
		process_text(formatter, arguments[index]);
	}

	/* The font before the macro comes back after it. */
	put_font(formatter, saved_font);
}

/* Shows the arguments joined, in two fonts by turns. */
static void
request_alternate(
	struct man_formatter *formatter,
	int first_font,
	int second_font,
	char **arguments,
	int count)
{
	int saved_font;
	int index;

	/* Each argument takes the font of its turn, with no space between. */
	saved_font = formatter->font;
	for (index = 0; index < count; index++) {
		if (index % 2 == 0) {
			put_font(formatter, first_font);
		} else {
			put_font(formatter, second_font);
		}
		process_text(formatter, arguments[index]);
	}

	/* The font before the macro comes back after it. */
	put_font(formatter, saved_font);
}

/* Ends the line and leaves the given number of blank lines. */
static void
request_space(
	struct man_formatter *formatter,
	char **arguments,
	int count)
{
	unsigned lines;

	/* One blank line unless the request says how many. */
	lines = 1;
	if (count > 0)
		lines = parse_width(arguments[0], 1);

	/* The space follows the text before it. */
	break_line(formatter);
	ask_space(formatter, lines);
}

/* Puts a collected tag or heading on the page. */
static void
finish_collection(
	struct man_formatter *formatter)
{
	enum man_collect kind;
	unsigned body;

	/* Collection ends here; the cells are placed below. */
	kind = formatter->collect;
	formatter->collect = MAN_COLLECT_NONE;

	/* Places the kind of text that was collected. */
	switch (kind) {
	case MAN_COLLECT_TAG:
		body = formatter->paragraph_indent + formatter->prevailing;
		place_tag(formatter, formatter->paragraph_indent, body);
		break;
	case MAN_COLLECT_SECTION:
	case MAN_COLLECT_SUBSECTION:
		/* A heading is a line of its own at its indent. */
		formatter->line_indent = MAN_SECTION_INDENT;
		if (kind == MAN_COLLECT_SECTION) {
			formatter->line_indent = 0;
		} else {
			formatter->line_indent = MAN_SUBSECTION_INDENT;
		}
		formatter->indent = MAN_SECTION_INDENT;
		cells_append_cells(formatter, &formatter->line, &formatter->collected);
		cells_clear(&formatter->collected);
		flush_line(formatter, 0);

		/* The body follows the heading in roman, with no blank line between. */
		put_font(formatter, MAN_FONT_ROMAN);
		formatter->no_space = 1;
		break;
	case MAN_COLLECT_NONE:
		break;
	}
}

/*
 * Puts a tag at the left column and starts the body at the body column.
 *
 * A tag that leaves at least one column before the body shares the first
 * line with it; a longer one has a line of its own.
 */
static void
place_tag(
	struct man_formatter *formatter,
	unsigned left,
	unsigned body)
{
	unsigned room;

	/* The tag starts its own output line at the left column. */
	formatter->line_indent = left;
	formatter->indent = body;

	/* A short tag is padded to the body column, and the body joins it. */
	room = body - left;
	if (formatter->collected.width + 1 <= room) {
		cells_append_cells(formatter, &formatter->line, &formatter->collected);
		while (formatter->line.width < room)
			cells_append(formatter, &formatter->line, ' ', MAN_FONT_ROMAN, 1);
		formatter->line_glue = 1;
		cells_clear(&formatter->collected);
		return;
	}

	/* A long tag is a line of its own; the body starts under it. */
	cells_append_cells(formatter, &formatter->line, &formatter->collected);
	cells_clear(&formatter->collected);
	flush_line(formatter, 0);
}

/* Adds text with its escapes in the current font. */
static void
process_text(
	struct man_formatter *formatter,
	const char *text)
{
	/* Each byte is a cell, unless an escape stands for something else. */
	while (*text != '\0') {
		if (*text == '\\') {
			text = process_escape(formatter, text + 1);
			continue;
		}

		/* A tab in filled text separates words like a space. */
		if (*text == '\t' && formatter->fill) {
			put_cell(formatter, ' ', 0);
			text++;
			continue;
		}

		/* A tab without fill moves to the next stop of eight columns. */
		if (*text == '\t') {
			put_tab(formatter);
			text++;
			continue;
		}

		put_cell(formatter, (unsigned char)*text, 0);
		text++;
	}
}

/*
 * Acts on one escape, whose text starts after the backslash, and returns
 * where the text continues.
 */
static const char *
process_escape(
	struct man_formatter *formatter,
	const char *text)
{
	char name[32];
	const char *next;
	size_t index;
	int compare;
	int font;

	/* A backslash at the end of the line joins the next line. */
	if (*text == '\0') {
		formatter->join_next = 1;
		return text;
	}

	/* Acts on the escape the character after the backslash names. */
	switch (*text) {
	case 'f':
		/* A font change: \fB, \fI, \fR, \fP, the numbers 1 to 4, or \f(BI. */
		next = read_escape_name(text + 1, name, sizeof(name));
		font = MAN_FONT_ROMAN;
		if (name[0] == 'B' && name[1] == '\0')
			font = MAN_FONT_BOLD;
		if (name[0] == '3' && name[1] == '\0')
			font = MAN_FONT_BOLD;
		if (name[0] == 'I' && name[1] == '\0')
			font = MAN_FONT_ITALIC;
		if (name[0] == '2' && name[1] == '\0')
			font = MAN_FONT_ITALIC;
		compare = strcmp(name, "BI");
		if (compare == 0)
			font = MAN_FONT_BOLD_ITALIC;
		if (name[0] == '4' && name[1] == '\0')
			font = MAN_FONT_BOLD_ITALIC;
		if (name[0] == 'P' && name[1] == '\0')
			font = formatter->previous_font;
		put_font(formatter, font);
		return next;
	case '(':
	case '[':
		/* A special character by name. */
		next = read_escape_name(text, name, sizeof(name));
		for (index = 0; man_special_characters[index].name != NULL; index++) {
			compare = strcmp(man_special_characters[index].name, name);
			if (compare == 0) {
				put_string(formatter, man_special_characters[index].text);
				break;
			}
		}
		return next;
	case '*':
		/* A predefined string by name. */
		next = read_escape_name(text + 1, name, sizeof(name));
		for (index = 0; man_strings[index].name != NULL; index++) {
			compare = strcmp(man_strings[index].name, name);
			if (compare == 0) {
				put_string(formatter, man_strings[index].text);
				break;
			}
		}
		return next;
	case '-':
		put_cell(formatter, '-', 0);
		return text + 1;
	case 'e':
	case '\\':
		put_cell(formatter, '\\', 0);
		return text + 1;
	case ' ':
	case '~':
	case '0':
		/* A space that does not break the line. */
		put_cell(formatter, ' ', 1);
		return text + 1;
	case 't':
		put_cell(formatter, ' ', 0);
		return text + 1;
	case 'c':
		/* The next line continues this word. */
		formatter->join_next = 1;
		return text + 1;
	case '"':
		/* A comment runs to the end of the line. */
		return text + strlen(text);
	case '&':
	case '|':
	case '^':
	case '%':
	case ':':
	case ')':
	case '{':
	case '}':
	case 'u':
	case 'd':
	case 'r':
	case 'p':
	case 'a':
	case 'z':
		/* Marks of width, hyphenation and motion, which take no column here. */
		return text + 1;
	case 's':
		/* A size change: \s0, \s+1, \s-2, \s(12 or \s[12]. */
		text++;
		if (*text == '+' || *text == '-')
			text++;
		if (*text == '(' || *text == '[') {
			next = read_escape_name(text, name, sizeof(name));
			return next;
		}
		while (*text >= '0' && *text <= '9')
			text++;
		return text;
	case 'n':
	case 'm':
	case 'F':
	case 'g':
	case 'k':
	case 'V':
	case 'Y':
		/* A register, color or variable by name, which shows nothing here. */
		text++;
		if (*text == '+' || *text == '-')
			text++;
		next = read_escape_name(text, name, sizeof(name));
		return next;
	case 'h':
	case 'v':
	case 'w':
	case 'o':
	case 'l':
	case 'L':
	case 'D':
	case 'X':
	case 'b':
	case 'x':
	case 'N':
	case 'Z':
	case 'A':
	case 'B':
	case 'C':
	case 'R':
	case 'S':
		/* An escape with a quoted argument, which shows nothing here. */
		next = skip_delimited(text + 1);
		return next;
	default:
		/* Any other character stands for itself, as \. and \' do. */
		put_cell(formatter, (unsigned char)*text, 0);
		return text + 1;
	}
}

/*
 * Reads the name of an escape: one character, two after '(', or any number
 * up to ']' after '['.  Returns where the text continues.
 */
static const char *
read_escape_name(
	const char *text,
	char *name,
	size_t size)
{
	size_t length;

	/* Starts with an empty name. */
	length = 0;
	name[0] = '\0';
	if (*text == '\0')
		return text;

	/* Two characters after an opening parenthesis. */
	if (*text == '(') {
		text++;
		while (length < 2 && *text != '\0') {
			if (length + 1 < size)
				name[length] = *text;
			length++;
			text++;
		}
		if (length >= size)
			length = size - 1;
		name[length] = '\0';
		return text;
	}

	/* Any number of characters inside brackets. */
	if (*text == '[') {
		text++;
		while (*text != '\0' && *text != ']') {
			if (length + 1 < size) {
				name[length] = *text;
				length++;
			}
			text++;
		}
		name[length] = '\0';
		if (*text == ']')
			text++;
		return text;
	}

	/* One character otherwise. */
	name[0] = *text;
	name[1] = '\0';
	return text + 1;
}

/* Skips an escape's argument, which runs from a delimiter to the same delimiter. */
static const char *
skip_delimited(
	const char *text)
{
	char delimiter;

	/* An escape at the end of the line has no argument. */
	if (*text == '\0')
		return text;

	/* Skips to the closing delimiter, or to the end of the line. */
	delimiter = *text;
	text++;
	while (*text != '\0' && *text != delimiter)
		text++;
	if (*text == delimiter)
		text++;
	return text;
}

/* Changes the font of the cells that follow. */
static void
put_font(
	struct man_formatter *formatter,
	int font)
{
	/* The font left is the one \fP returns to. */
	formatter->previous_font = formatter->font;
	formatter->font = font;
}

/* Adds each byte of a string as a cell. */
static void
put_string(
	struct man_formatter *formatter,
	const char *text)
{
	/* The bytes keep the current font. */
	while (*text != '\0') {
		put_cell(formatter, (unsigned char)*text, 0);
		text++;
	}
}

/* Pads the no-fill line with spaces to the next tab stop. */
static void
put_tab(
	struct man_formatter *formatter)
{
	struct man_cells *cells;

	/* The stops are counted from the start of the text, past the indent. */
	cells = &formatter->line;
	if (formatter->collect != MAN_COLLECT_NONE)
		cells = &formatter->collected;

	/* Adds one space, then more up to the stop. */
	put_cell(formatter, ' ', 1);
	while (cells->width % 8 != 0)
		put_cell(formatter, ' ', 1);
}

/*
 * Adds one byte of text: to the collected tag or heading, to the plain
 * name line, to the output line without fill, or to the word with fill.
 */
static void
put_cell(
	struct man_formatter *formatter,
	unsigned char byte,
	int unbreakable)
{
	/* The plain name line keeps one space between words. */
	if (formatter->plain != NULL) {
		if (byte == ' ' && formatter->plain_length == 0)
			return;
		if (byte == ' ' && formatter->plain[formatter->plain_length - 1] == ' ')
			return;
		if (formatter->plain_length + 1 < formatter->plain_size) {
			formatter->plain[formatter->plain_length] = (char)byte;
			formatter->plain_length++;
			formatter->plain[formatter->plain_length] = '\0';
		}
		return;
	}

	/* A tag or heading is collected whole, spaces included. */
	if (formatter->collect != MAN_COLLECT_NONE) {
		cells_append(formatter, &formatter->collected, byte, formatter->font, unbreakable);
		return;
	}

	/* Without fill the byte goes straight to the output line. */
	if (!formatter->fill) {
		cells_append(formatter, &formatter->line, byte, formatter->font, unbreakable);
		return;
	}

	/* With fill a breakable space ends the word. */
	if (byte == ' ' && !unbreakable) {
		end_word(formatter);
		return;
	}

	cells_append(formatter, &formatter->word, byte, formatter->font, unbreakable);
}

/*
 * Moves the word just read onto the output line, starting a new output
 * line first when the word would run past the line length.
 */
static void
end_word(
	struct man_formatter *formatter)
{
	unsigned separator;
	unsigned length;

	/* Two spaces in a row make no empty word. */
	if (formatter->word.count == 0)
		return;

	/* A word after another on the line takes a space before it. */
	separator = 0;
	if (formatter->line.count > 0 && !formatter->line_glue)
		separator = 1;

	/* A word that does not fit goes to the next line, unless the line is empty. */
	length = formatter->line_indent + formatter->line.width + separator + formatter->word.width;
	if (formatter->line.count > 0 && length > formatter->line_length) {
		flush_line(formatter, 0);
		separator = 0;
	}

	/* Adds the space and the word. */
	if (separator)
		cells_append(formatter, &formatter->line, ' ', MAN_FONT_ROMAN, 0);
	cells_append_cells(formatter, &formatter->line, &formatter->word);
	formatter->line_glue = 0;
	cells_clear(&formatter->word);
}

/* Ends the output line: the word being read joins it, and it is written. */
static void
break_line(
	struct man_formatter *formatter)
{
	/* The word being read belongs to the line it ends. */
	end_word(formatter);
	flush_line(formatter, 0);
}

/*
 * Writes the output line and starts the next one at the current indent.
 * An empty line is written only when keep_empty asks for it.
 */
static void
flush_line(
	struct man_formatter *formatter,
	int keep_empty)
{
	/* An empty line is nothing to write, except a blank no-fill line. */
	if (formatter->line.count == 0 && !keep_empty) {
		formatter->line_indent = formatter->indent;
		formatter->line_glue = 0;
		return;
	}

	/* Writes the blank lines asked for, then the line at its indent. */
	write_pending_space(formatter);
	if (formatter->line.count > 0)
		write_spaces(formatter, formatter->line_indent);
	write_cells(formatter, &formatter->line);
	write_byte(formatter, '\n');
	formatter->output_started = 1;
	formatter->no_space = 0;

	/* The next line starts empty at the indent of the lines to come. */
	cells_clear(&formatter->line);
	formatter->line_indent = formatter->indent;
	formatter->line_glue = 0;
}

/*
 * Asks for blank lines before the next output line.  Several requests in
 * a row leave the largest, and none is kept right after a heading.
 */
static void
ask_space(
	struct man_formatter *formatter,
	unsigned lines)
{
	/* A paragraph right after its heading follows it without a blank line. */
	if (formatter->no_space)
		return;

	/* Keeps the largest of the requests in a row. */
	if (lines > formatter->blank_pending)
		formatter->blank_pending = lines;
}

/* Writes the header line: the page and section on both sides, the manual between. */
static void
write_header(
	struct man_formatter *formatter)
{
	char name[MAN_TITLE_FIELD * 2 + 4];

	/* The page's name with its section in parentheses. */
	if (formatter->section[0] != '\0') {
		snprintf(name, sizeof(name), "%s(%s)", formatter->title, formatter->section);
	} else {
		snprintf(name, sizeof(name), "%s", formatter->title);
	}

	/* The header, with one blank line before the first heading. */
	write_three_parts(formatter, name, formatter->manual, name);
	formatter->output_started = 1;
	formatter->blank_pending = 1;
	formatter->no_space = 0;
}

/* Writes the footer line: the source, the date and the page's name. */
static void
write_footer(
	struct man_formatter *formatter)
{
	char name[MAN_TITLE_FIELD * 2 + 4];

	/* A page without .TH has no footer. */
	if (!formatter->have_title)
		return;

	/* The page's name with its section in parentheses. */
	if (formatter->section[0] != '\0') {
		snprintf(name, sizeof(name), "%s(%s)", formatter->title, formatter->section);
	} else {
		snprintf(name, sizeof(name), "%s", formatter->title);
	}

	/* The footer follows the text after one blank line. */
	formatter->blank_pending = 1;
	write_three_parts(formatter, formatter->source, formatter->date, name);
}

/*
 * Writes a line of three parts: one at the left edge, one centered and one
 * ending at the line length.  Parts that do not fit are separated by
 * single spaces.
 */
static void
write_three_parts(
	struct man_formatter *formatter,
	const char *left,
	const char *center,
	const char *right)
{
	size_t left_length;
	size_t center_length;
	size_t right_length;
	size_t total;
	size_t center_start;
	size_t center_end;
	size_t gap_before;
	size_t gap_after;

	/* Measures the parts. */
	left_length = strlen(left);
	center_length = strlen(center);
	right_length = strlen(right);
	total = left_length + center_length + right_length;

	/* The center starts where it is centered on the line, if the parts allow. */
	gap_before = 1;
	gap_after = 1;
	if (total + 2 <= formatter->line_length) {
		center_start = (formatter->line_length - center_length) / 2;
		if (center_start < left_length + 1)
			center_start = left_length + 1;
		gap_before = center_start - left_length;

		/* The right part ends at the line length when it still fits there. */
		center_end = center_start + center_length;
		if (center_end + 1 + right_length <= formatter->line_length)
			gap_after = formatter->line_length - center_end - right_length;
	}

	/* Writes the parts with the gaps between them. */
	write_pending_space(formatter);
	fputs(left, formatter->output);
	write_spaces(formatter, (unsigned)gap_before);
	fputs(center, formatter->output);
	write_spaces(formatter, (unsigned)gap_after);
	fputs(right, formatter->output);
	write_byte(formatter, '\n');
}

/* Writes the blank lines asked for, except at the top of the page. */
static void
write_pending_space(
	struct man_formatter *formatter)
{
	/* Nothing is written above the first line of the page. */
	if (!formatter->output_started) {
		formatter->blank_pending = 0;
		return;
	}

	/* Writes each blank line. */
	while (formatter->blank_pending > 0) {
		write_byte(formatter, '\n');
		formatter->blank_pending--;
	}
}

/*
 * Writes cells in the output's style.  A space is written plain, and the
 * bytes of one character are marked together.
 */
static void
write_cells(
	struct man_formatter *formatter,
	const struct man_cells *cells)
{
	size_t index;
	size_t end;
	size_t byte_index;
	unsigned char font;

	/* Writes one character, which may be several bytes, at a time. */
	index = 0;
	while (index < cells->count) {
		/* Finds the bytes that continue the character. */
		end = index + 1;
		while (end < cells->count && (cells->cells[end].byte & 0xc0) == 0x80)
			end++;
		font = cells->cells[index].font;

		/* Plain output, a space, or roman text has no marks. */
		if (formatter->style == MAN_FORMAT_PLAIN ||
		    cells->cells[index].byte == ' ' ||
		    font == MAN_FONT_ROMAN) {
			for (byte_index = index; byte_index < end; byte_index++)
				write_byte(formatter, cells->cells[byte_index].byte);
			index = end;
			continue;
		}

		/* Underline is an underscore struck over by the character. */
		if (font == MAN_FONT_ITALIC) {
			write_byte(formatter, '_');
			write_byte(formatter, '\b');
			for (byte_index = index; byte_index < end; byte_index++)
				write_byte(formatter, cells->cells[byte_index].byte);
			index = end;
			continue;
		}

		/* Bold is the character struck twice. */
		for (byte_index = index; byte_index < end; byte_index++)
			write_byte(formatter, cells->cells[byte_index].byte);
		write_byte(formatter, '\b');
		for (byte_index = index; byte_index < end; byte_index++)
			write_byte(formatter, cells->cells[byte_index].byte);
		index = end;
	}
}

/* Writes a run of spaces. */
static void
write_spaces(
	struct man_formatter *formatter,
	unsigned count)
{
	/* Writes each space. */
	while (count > 0) {
		write_byte(formatter, ' ');
		count--;
	}
}

/* Writes one byte, keeping the first write error. */
static void
write_byte(
	struct man_formatter *formatter,
	unsigned char byte)
{
	int written;

	/* After an error nothing more is written. */
	if (formatter->error != 0)
		return;

	/* Writes the byte and keeps a failure. */
	written = putc(byte, formatter->output);
	if (written == EOF)
		formatter->error = 1;
}

/*
 * Appends one cell to a run, counting a column for each character.
 * Returns 0, or -1 when memory ran out (the error is kept in the run).
 */
static int
cells_append(
	struct man_formatter *formatter,
	struct man_cells *cells,
	unsigned char byte,
	int font,
	int unbreakable)
{
	struct man_cell *grown;
	size_t capacity;

	/* Grows the run when it is full. */
	if (cells->count == cells->capacity) {
		capacity = cells->capacity * 2;
		if (capacity == 0)
			capacity = 128;
		grown = realloc(cells->cells, capacity * sizeof(*grown));
		if (grown == NULL) {
			formatter->error = 1;
			return -1;
		}
		cells->cells = grown;
		cells->capacity = capacity;
	}

	/* Adds the cell; a UTF-8 continuation byte takes no column of its own. */
	cells->cells[cells->count].byte = byte;
	cells->cells[cells->count].font = (unsigned char)font;
	cells->cells[cells->count].unbreakable = (unsigned char)unbreakable;
	cells->count++;
	if ((byte & 0xc0) != 0x80)
		cells->width++;

	/* Succeeded: the cell is in the run. */
	return 0;
}

/* Appends every cell of one run to another. */
static void
cells_append_cells(
	struct man_formatter *formatter,
	struct man_cells *cells,
	const struct man_cells *source)
{
	size_t index;
	int appended;

	/* Appends each cell, stopping when memory runs out. */
	for (index = 0; index < source->count; index++) {
		appended = cells_append(formatter, cells, source->cells[index].byte, source->cells[index].font, source->cells[index].unbreakable);
		if (appended != 0)
			return;
	}
}

/* Empties a run, keeping its memory. */
static void
cells_clear(
	struct man_cells *cells)
{
	/* The run holds nothing and takes no columns. */
	cells->count = 0;
	cells->width = 0;
}

/* Frees a run's memory. */
static void
cells_free(
	struct man_cells *cells)
{
	/* Releases the cells and leaves the run empty. */
	free(cells->cells);
	cells->cells = NULL;
	cells->count = 0;
	cells->capacity = 0;
	cells->width = 0;
}

/*
 * Reads an indent or a count: a number of columns, with an optional unit.
 * An inch counts as ten columns and a centimeter as four; the other units
 * count as columns.  Text that is not a number gives the fallback.
 */
static unsigned
parse_width(
	const char *text,
	unsigned fallback)
{
	unsigned value;
	int digits;

	/* Reads the whole columns; a fraction is dropped. */
	value = 0;
	digits = 0;
	while (*text >= '0' && *text <= '9') {
		value = value * 10 + (unsigned)(*text - '0');
		digits++;
		text++;
		if (value > 1000)
			return fallback;
	}

	/* Text that is not a number keeps the indent as it was. */
	if (digits == 0)
		return fallback;

	/* Skips a fraction, then converts the unit. */
	if (*text == '.') {
		text++;
		while (*text >= '0' && *text <= '9')
			text++;
	}
	if (*text == 'i')
		value *= 10;
	if (*text == 'c')
		value *= 4;

	/* Reports the width in columns. */
	return value;
}

/* Copies a .TH field, with its escapes turned into plain text. */
static void
copy_field(
	char *field,
	const char *text)
{
	size_t length;

	/* Copies the field, dropping the escapes' backslashes and fonts. */
	length = 0;
	while (*text != '\0' && length + 1 < MAN_TITLE_FIELD) {
		/* A font change shows nothing. */
		if (text[0] == '\\' && text[1] == 'f' && text[2] != '\0') {
			text += 3;
			continue;
		}

		/* \- is a hyphen, and other escaped characters stand for themselves. */
		if (text[0] == '\\' && text[1] != '\0') {
			field[length] = text[1];
			length++;
			text += 2;
			continue;
		}

		field[length] = *text;
		length++;
		text++;
	}
	field[length] = '\0';
}

/* Names the manual a section belongs to, for a page whose .TH names none. */
static const char *
section_manual(
	const char *section)
{
	/* Picks the manual by the section's number. */
	switch (section[0]) {
	case '1':
		return "General Commands Manual";
	case '2':
		return "System Calls Manual";
	case '3':
		return "Library Functions Manual";
	case '4':
		return "Kernel Interfaces Manual";
	case '5':
		return "File Formats Manual";
	case '6':
		return "Games Manual";
	case '7':
		return "Miscellaneous Information Manual";
	case '8':
		return "System Manager's Manual";
	case '9':
		return "Kernel Developer's Manual";
	default:
		return "";
	}
}

/*
 * Reads one source line without its newline.  Returns 1 for a line, 0 at
 * the end of the source and -1 when reading failed or memory ran out.
 */
static int
read_source_line(
	FILE *input,
	char **line,
	size_t *capacity)
{
	ssize_t length;
	int failed;

	/* Reads the line. */
	length = getline(line, capacity, input);
	if (length < 0) {
		failed = ferror(input);
		if (failed)
			return -1;
		return 0;
	}

	/* Drops the newline, and the carriage return of a DOS line. */
	if (length > 0 && (*line)[length - 1] == '\n') {
		length--;
		(*line)[length] = '\0';
	}
	if (length > 0 && (*line)[length - 1] == '\r') {
		length--;
		(*line)[length] = '\0';
	}

	/* Succeeded: one line is read. */
	return 1;
}

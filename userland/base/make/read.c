/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of makefiles.
 *
 * A makefile is read a logical line at a time: a line that ends with a
 * backslash goes on on the next.  A line that starts with a tab after a
 * rule is a line of that rule's recipe and is kept as it is.  The CR of
 * a line of a file that ends with CR LF is no part of any.  Any other
 * line loses its comment, which starts at a # outside any $(...) that no
 * backslash escapes, and is a directive (include, the conditionals,
 * define, undefine, export, unexport, override), an assignment, or a rule,
 * told apart by the first : or = outside any $(...).  The word of a
 * directive with an operator or a : after it is a name like any other.
 * What follows the ; of a rule is the first line of its recipe, kept as it
 * is too.  A backslash makes a :, a ;, a | or a blank of a rule a character
 * of a name.  Targets and prerequisites are expanded when the rule is read;
 * recipes when they run.
 */

#include "make.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How deep conditionals may nest in one makefile. */
#define READ_CONDITIONAL_MAX 64

/* The conditional keywords, in the order conditional_keyword() knows them. */
enum condition_keyword {
	CONDITION_IFEQ,
	CONDITION_IFNEQ,
	CONDITION_IFDEF,
	CONDITION_IFNDEF
};

/*
 * One open conditional.  Lines are used only when every open conditional
 * is in a branch that was taken.
 */
struct conditional {
	int taken;			/* the lines of the current branch are used */
	int any_taken;			/* a branch before this one was taken */
	int seen_else;			/* the final else was seen */
	int outer_taken;		/* the lines around the conditional are used */
};

/*
 * The state of reading one makefile: its stream, where the reader is,
 * the rule whose recipe it is reading, and the open conditionals.  It
 * lives on the stack of read_makefile() for one file.
 */
struct reader {
	const char *file;
	FILE *stream;
	const char *text;		/* the built-in rules, read instead of a stream */
	size_t position;
	int builtin;			/* the built-in rules: their variables are defaults */
	long line;			/* the first physical line of the current logical line */
	long next_line;			/* the next physical line to read */
	struct buffer written;		/* the current line as it was written, for the recipe after a ; */
	struct target **rule_targets;	/* the targets of the rule being read, or NULL */
	struct target **rule_firsts;	/* their $< if the rule has a recipe (NULL: the first they have) */
	struct target **rule_marked;	/* the targets as they were before the rule, or NULL for new ones */
	struct dependency ***rule_marks;	/* where their prerequisites from the rule start */
	size_t rule_count;
	struct recipe *recipe;		/* that rule's recipe */
	struct conditional conditionals[READ_CONDITIONAL_MAX];
	int depth;
};

/* How many makefiles (not the built-in rules) were read. */
static size_t makefiles_read;

/*
 * The include files that were not found, for main() to try to make: the
 * names, and whether each came from include (1) or -include (0).
 */
static char **missing_includes;
static int *missing_must_exist;
static size_t missing_count;

/* The directories -I names, searched for an include file that is not found as named. */
static char **include_directories;
static size_t include_directory_count;

static void read_all_lines(struct reader *reader);
static int next_character(struct reader *reader);
static enum variable_origin file_origin(const struct reader *reader);
static int read_logical_line(struct reader *reader, struct buffer *line);
static void process_line(struct reader *reader, char *line);
static void end_rule(struct reader *reader);
static void add_recipe_line(struct reader *reader, const char *line);
static void join_continuations(char *line);
static void strip_comment(char *line);
static size_t reference_length(const char *text);
static size_t backslash_count(const char *text);
static char *skip_blanks(char *text);
static int word_is(const char *text, const char *word, char **rest);
static int is_operator(const char *text);
static void warn_extraneous(const struct reader *reader, const char *text, const char *directive);
static int is_used(const struct reader *reader);
static int conditional_directive(struct reader *reader, char *text);
static int conditional_keyword(const char *text, size_t *length);
static int evaluate_condition(struct reader *reader, int keyword, char *arguments);
static int split_comparison(char *arguments, char **first, char **second, char **after);
static int has_two_words(const char *text);
static int take_private(char *text);
static void read_define(struct reader *reader, char *rest, enum variable_origin origin, int export, int private_word);
static void skip_define(struct reader *reader);
static void process_include(struct reader *reader, char *rest, int must_exist);
static void process_undefine(struct reader *reader, const char *rest, enum variable_origin origin);
static void process_export(struct reader *reader, char *rest, int export, int private_word);
static const char *skip_modifiers(const char *text);
static int find_separator(const char *text, const char **separator, enum assign_kind *kind, size_t *operator_length);
static void process_assignment(struct reader *reader, char *text, const char *separator, enum assign_kind kind, size_t operator_length, enum variable_origin origin, int export, int private_word);
static char *cut_recipe(char *line);
static void process_rule(struct reader *reader, char *text, const char *colon, char *recipe);
static char *find_bar(char *text);
static char **expand_names(const struct expansion *context, const char *text, size_t *count);
static void halve_trailing_backslashes(char *text);
static void process_target_variable(struct reader *reader, char **targets, size_t target_count, char *text);
static void process_vpath(struct reader *reader, char *rest);
static void process_expanded(struct reader *reader, char *line, char *recipe);
static char **split_words(const char *text, size_t *count);
static void free_words(char **words, size_t count);
static void add_to_makefile_list(const char *path);

/*
 * Reads one makefile ("-" is standard input).  Returns 1, or 0 when it
 * does not exist and must_exist is 0; any other failure ends make.
 */
int
read_makefile(
	const char *path,
	int must_exist)
{
	struct reader reader;
	int compare;
	int error;

	/* The stream: standard input for -, or the file. */
	memset(&reader, 0, sizeof(reader));
	reader.file = path;
	reader.next_line = 1;
	compare = strcmp(path, "-");
	if (compare == 0) {
		reader.stream = stdin;
	} else {
		reader.stream = fopen(path, "r");
	}

	/* A makefile that is not there. */
	if (reader.stream == NULL) {
		error = errno;
		if (!must_exist && error == ENOENT)
			return 0;
		make_fatal("%s: %s", path, strerror(error));
	}

	/* $(MAKEFILE_LIST) names every makefile read, in order. */
	add_to_makefile_list(path);
	makefiles_read++;

	/* Every line. */
	read_all_lines(&reader);
	if (reader.stream != stdin)
		fclose(reader.stream);

	/* Succeeded. */
	return 1;
}

/*
 * Reads the built-in rules and variables from a text.  Their variables
 * have the default origin, so that the environment and the makefiles
 * replace them, and their rules never give the default goal.
 */
void
read_builtin(
	const char *text)
{
	struct reader reader;

	/* A reader of the text. */
	memset(&reader, 0, sizeof(reader));
	reader.file = "<builtin>";
	reader.text = text;
	reader.builtin = 1;
	reader.next_line = 1;

	/* Every line, with the rules marked as built in. */
	rule_set_reading_builtin(1);
	read_all_lines(&reader);
	rule_set_reading_builtin(0);
}

/*
 * Reads the text of $(eval) as makefile lines, as if at a line of a
 * makefile.
 */
void
read_eval(
	const char *text,
	const char *file,
	long line)
{
	struct reader reader;

	/* A reader of the text, numbered from the line of the eval. */
	memset(&reader, 0, sizeof(reader));
	reader.file = file;
	if (reader.file == NULL)
		reader.file = "<eval>";
	reader.text = text;
	reader.next_line = line;

	/* Every line. */
	read_all_lines(&reader);
}

/*
 * Gives the include files that were not found: their names, and whether
 * each must exist (include) or may be missing (-include).
 */
void
read_remake_list(
	char ***names,
	int **must_exist,
	size_t *count)
{
	/* The lists process_include() kept. */
	*names = missing_includes;
	*must_exist = missing_must_exist;
	*count = missing_count;
}

/*
 * Returns how many makefiles were read.
 */
size_t
read_makefile_count(
	void)
{
	/* read_makefile() counts them. */
	return makefiles_read;
}

/*
 * Adds a directory (-I) to those searched for an include file.  One that
 * is there already stays where it is: the same -I may come from MAKEFLAGS
 * and from the command line.
 */
void
read_add_include_directory(
	const char *directory)
{
	size_t index;
	int compare;

	/* A directory is searched once. */
	for (index = 0; index < include_directory_count; index++) {
		compare = strcmp(include_directories[index], directory);
		if (compare == 0)
			return;
	}

	/* One more entry in the list. */
	include_directories = make_realloc(include_directories, (include_directory_count + 1U) * sizeof(*include_directories));
	include_directories[include_directory_count] = make_strdup(directory);
	include_directory_count++;
}

/*
 * Returns a directory of -I by its place in the order they are searched,
 * or NULL after the last.
 */
const char *
read_include_directory(
	size_t index)
{
	/* Past the last. */
	if (index >= include_directory_count)
		return NULL;

	/* Succeeded: the directory as it was given. */
	return include_directories[index];
}

/* Reads and handles every logical line of a makefile, then checks that nothing is left open. */
static void
read_all_lines(
	struct reader *reader)
{
	struct buffer line;
	int more;

	/* Each logical line, until the end. */
	memset(&line, 0, sizeof(line));
	for (;;) {
		more = read_logical_line(reader, &line);
		if (!more)
			break;
		process_line(reader, line.text);
	}

	/* The line buffers are done with. */
	free(line.text);
	free(reader->written.text);

	/* A recipe does not go on into the next file, nor does a conditional. */
	end_rule(reader);
	if (reader->depth > 0)
		make_file_fatal(reader->file, reader->next_line - 1, "missing 'endif'");
}

/* Returns the next character of the makefile, or EOF. */
static int
next_character(
	struct reader *reader)
{
	int character;

	/* A stream. */
	if (reader->text == NULL) {
		character = getc(reader->stream);
		return character;
	}

	/* The end of a text. */
	if (reader->text[reader->position] == '\0')
		return EOF;

	/* Succeeded: the next character of the text. */
	character = (unsigned char)reader->text[reader->position];
	reader->position++;
	return character;
}

/* Returns the origin of the variables a makefile defines: the default for the built-in rules. */
static enum variable_origin
file_origin(
	const struct reader *reader)
{
	/* The built-in rules only give defaults. */
	if (reader->builtin)
		return ORIGIN_DEFAULT;

	/* Succeeded: a makefile. */
	return ORIGIN_FILE;
}

/*
 * Reads the next logical line into a buffer, backslash-newlines included;
 * returns 0 at the end of the file.
 */
static int
read_logical_line(
	struct reader *reader,
	struct buffer *line)
{
	size_t backslashes;
	size_t index;
	int character;
	int any;

	/* The buffer starts empty, and the line where the reader is. */
	line->length = 0;
	if (line->text != NULL)
		line->text[0] = '\0';
	reader->line = reader->next_line;
	any = 0;

	/* Physical lines until one does not end with an odd number of backslashes. */
	for (;;) {
		character = next_character(reader);
		if (character == EOF)
			break;
		any = 1;
		if (character != '\n') {
			buffer_add_char(line, (char)character);
			continue;
		}

		/* The CR of a CR LF in a file goes. */
		if (reader->text == NULL && line->length > 0 && line->text[line->length - 1U] == '\r') {
			line->length--;
			line->text[line->length] = '\0';
		}

		/* A newline: the line goes on when a backslash escapes it. */
		reader->next_line++;
		backslashes = 0;
		for (index = line->length; index > 0 && line->text[index - 1U] == '\\'; index--)
			backslashes++;
		if (backslashes % 2U == 0)
			break;
		buffer_add_char(line, '\n');
	}

	/* The end of the file with nothing read. */
	if (!any)
		return 0;

	/* Succeeded: a line, possibly empty. */
	if (line->text == NULL)
		buffer_add(line, "", 0);
	return 1;
}

/*
 * Handles one logical line: a recipe line, a conditional (always, to keep
 * the nesting), or, in a branch that is used, anything else.
 */
static void
process_line(
	struct reader *reader,
	char *line)
{
	const char *separator;
	const char *name;
	enum assign_kind kind;
	size_t operator_length;
	char *text;
	char *rest;
	char *recipe;
	int directive;
	int found;
	int used;
	int is_word;
	int export;
	int private_word;

	/* A tab after a rule starts a recipe line, kept as it is. */
	used = is_used(reader);
	if (line[0] == '\t' && reader->recipe != NULL) {
		if (used)
			add_recipe_line(reader, line + 1);
		return;
	}

	/* Any other line is kept as it was written, for the recipe that may follow a ;. */
	reader->written.length = 0;
	buffer_add_string(&reader->written, line);

	/*
	 * Its backslash-newlines become spaces, its comment goes.  The blanks
	 * before the comment, or at the end, stay: they are part of the value
	 * of a variable, and nothing else counts them.
	 */
	join_continuations(line);
	strip_comment(line);
	text = skip_blanks(line);
	if (text[0] == '\0')
		return;

	/* The conditionals are followed even in a branch that is not used. */
	directive = conditional_directive(reader, text);
	if (directive)
		return;

	/* In a branch that is not used, a define's body is skipped whole, whatever words stand before define. */
	if (!used) {
		name = skip_modifiers(text);
		is_word = word_is(name, "define", NULL);
		if (is_word)
			skip_define(reader);
		return;
	}

	/* Anything else ends the rule before it. */
	end_rule(reader);

	/* include makes a missing file an error; -include and sinclude do not. */
	is_word = word_is(text, "include", &rest);
	if (is_word) {
		process_include(reader, rest, 1);
		return;
	}

	/* -include and sinclude. */
	is_word = word_is(text, "-include", &rest);
	if (!is_word)
		is_word = word_is(text, "sinclude", &rest);
	if (is_word) {
		process_include(reader, rest, 0);
		return;
	}

	/* private may stand among the words before a variable: it goes, and is remembered. */
	private_word = take_private(text);

	/* define reads a variable's lines. */
	is_word = word_is(text, "define", &rest);
	if (is_word) {
		read_define(reader, rest, file_origin(reader), 0, private_word);
		return;
	}

	/* undefine forgets a variable. */
	is_word = word_is(text, "undefine", &rest);
	if (is_word) {
		process_undefine(reader, rest, file_origin(reader));
		return;
	}

	/* override, before undefine, define or an assignment. */
	is_word = word_is(text, "override", &rest);
	if (is_word) {
		/* override undefine, for what the command line set too. */
		is_word = word_is(rest, "undefine", &text);
		if (is_word) {
			process_undefine(reader, text, ORIGIN_OVERRIDE);
			return;
		}

		/* export may come after it as well as before it. */
		export = word_is(rest, "export", &text);
		if (export)
			rest = text;

		/* override define, or override and an assignment. */
		is_word = word_is(rest, "define", &text);
		if (is_word) {
			read_define(reader, text, ORIGIN_OVERRIDE, export, private_word);
			return;
		}

		/* override and an assignment. */
		found = find_separator(rest, &separator, &kind, &operator_length);
		if (found != 1)
			make_file_fatal(reader->file, reader->line, "missing separator");
		process_assignment(reader, rest, separator, kind, operator_length, ORIGIN_OVERRIDE, export, private_word);
		return;
	}

	/* export. */
	is_word = word_is(text, "export", &rest);
	if (is_word) {
		process_export(reader, rest, 1, private_word);
		return;
	}

	/* unexport. */
	is_word = word_is(text, "unexport", &rest);
	if (is_word) {
		process_export(reader, rest, -1, private_word);
		return;
	}

	/* vpath. */
	is_word = word_is(text, "vpath", &rest);
	if (is_word) {
		process_vpath(reader, rest);
		return;
	}

	/* An assignment or a rule, by the first : or = outside $(...). */
	found = find_separator(text, &separator, &kind, &operator_length);
	if (found == 1) {
		process_assignment(reader, text, separator, kind, operator_length, file_origin(reader), 0, private_word);
		return;
	}

	/*
	 * Anything else may have a recipe after a ;.  The recipe is a line for
	 * the shell, so that a # in it is no comment of the makefile: only what
	 * is before the ; is read as the rest of a makefile is.
	 */
	recipe = cut_recipe(reader->written.text);
	join_continuations(reader->written.text);
	strip_comment(reader->written.text);
	text = skip_blanks(reader->written.text);
	if (text[0] == '\0')
		make_file_fatal(reader->file, reader->line, "missing rule before recipe");
	found = find_separator(text, &separator, &kind, &operator_length);

	/* A rule. */
	if (found == 2) {
		process_rule(reader, text, separator, recipe);
		return;
	}

	/* A line of only references (a function such as $(eval ...)) is read after it expands. */
	process_expanded(reader, text, recipe);
}

/*
 * Handles a line with no : or = outside references: it is expanded, and
 * what it becomes is read as a line; nothing (as from $(eval ...) or
 * $(info ...)) is fine, also with a recipe after its ;.
 */
static void
process_expanded(
	struct reader *reader,
	char *line,
	char *recipe)
{
	struct expansion context;
	const char *separator;
	enum assign_kind kind;
	size_t operator_length;
	char *expanded;
	char *text;
	int found;

	/* The expansion, without its blanks around it. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	expanded = expand(&context, line);
	text = skip_blanks(expanded);
	make_trim_trailing(text);
	if (text[0] == '\0') {
		free(expanded);
		return;
	}

	/* What it became must be a rule, or an assignment when no ; followed. */
	found = find_separator(text, &separator, &kind, &operator_length);
	if (found == 1 && recipe == NULL) {
		process_assignment(reader, text, separator, kind, operator_length, file_origin(reader), 0, 0);
		free(expanded);
		return;
	}

	/* A rule, whose recipe may have come with the expansion. */
	if (found == 2) {
		if (recipe == NULL) {
			recipe = strchr(separator, ';');
			if (recipe != NULL) {
				*recipe = '\0';
				recipe++;
			}
		}

		/* The rule and its recipe. */
		process_rule(reader, text, separator, recipe);
		free(expanded);
		return;
	}

	/* Anything else is not make. */
	make_file_fatal(reader->file, reader->line, "missing separator");
}

/*
 * Ends the rule being read: its recipe goes to its targets.
 */
static void
end_rule(
	struct reader *reader)
{
	size_t index;

	/* No rule is open. */
	if (reader->rule_targets == NULL)
		return;

	/*
	 * A rule with a recipe gives its targets their $<: its own first
	 * prerequisite, as GNU make puts the prerequisites of the rule with
	 * the recipe first.
	 */
	if (reader->rule_firsts != NULL &&
	    (reader->recipe->count > 0 || reader->recipe->semicolon)) {
		for (index = 0; index < reader->rule_count; index++)
			reader->rule_targets[index]->implicit_first = reader->rule_firsts[index];
	}

	/* For the same reason, its prerequisites go before those of the rules read before it. */
	if (reader->rule_marks != NULL &&
	    (reader->recipe->count > 0 || reader->recipe->semicolon)) {
		for (index = 0; index < reader->rule_count; index++) {
			if (reader->rule_marked[index] != NULL)
				target_put_first(reader->rule_marked[index], reader->rule_marks[index]);
		}
	}

	/* The recipe, empty or not, and the reader is outside any rule. */
	rule_set_recipe(reader->rule_targets, reader->rule_count, reader->recipe);
	free(reader->rule_targets);
	free(reader->rule_firsts);
	free(reader->rule_marked);
	free(reader->rule_marks);
	reader->rule_targets = NULL;
	reader->rule_firsts = NULL;
	reader->rule_marked = NULL;
	reader->rule_marks = NULL;
	reader->rule_count = 0;
	reader->recipe = NULL;
}

/*
 * Adds a recipe line (after its tab or ;) to the rule being read.  Each
 * backslash-newline stays, and the tab that starts the line after it
 * goes, as POSIX says.
 */
static void
add_recipe_line(
	struct reader *reader,
	const char *line)
{
	struct buffer text;
	const char *cursor;

	/* The characters, less a tab after each newline. */
	memset(&text, 0, sizeof(text));
	for (cursor = line; *cursor != '\0'; cursor++) {
		buffer_add_char(&text, *cursor);
		if (cursor[0] == '\n' && cursor[1] == '\t')
			cursor++;
	}

	/* The line goes to the recipe. */
	recipe_add_line(reader->recipe, buffer_text(&text), text.length, reader->line);
	free(text.text);
}

/*
 * Turns each backslash-newline of a line that is not a recipe line into
 * one space, together with the blanks around it.
 */
static void
join_continuations(
	char *line)
{
	char *read;
	char *write;

	/* Copies the line onto itself, closing up at each backslash-newline. */
	read = line;
	write = line;
	while (*read != '\0') {
		if (read[0] != '\\' || read[1] != '\n') {
			*write = *read;
			write++;
			read++;
			continue;
		}

		/* The blanks before, the backslash-newline and the blanks after become one space. */
		while (write > line && (write[-1] == ' ' || write[-1] == '\t'))
			write--;
		read += 2;
		while (*read == ' ' || *read == '\t' || (read[0] == '\\' && read[1] == '\n')) {
			if (read[0] == '\\')
				read++;
			read++;
		}

		/* One space for all of it. */
		*write = ' ';
		write++;
	}

	/* The copy ends. */
	*write = '\0';
}

/*
 * Cuts a line at its comment: the first # outside $(...) and ${...} that
 * no backslash escapes.  \# is a # (and \\ before a # is a backslash);
 * inside a reference neither # nor a backslash means anything.
 */
static void
strip_comment(
	char *line)
{
	char *read;
	char *write;
	size_t length;

	/* Copies the line onto itself up to the comment. */
	read = line;
	write = line;
	while (*read != '\0') {
		/* A reference is kept as it is, with any # in it. */
		if (*read == '$') {
			length = reference_length(read);
			memmove(write, read, length);
			write += length;
			read += length;
			continue;
		}

		/* Backslashes before any other character than a # stay. */
		length = backslash_count(read);
		if (length > 0 && read[length] != '#') {
			memmove(write, read, length);
			write += length;
			read += length;
			continue;
		}

		/* Of those before a #, each two are one, and an odd one makes the # a character. */
		if (length > 0) {
			memset(write, '\\', length / 2U);
			write += length / 2U;
			read += length;
			if (length % 2U != 0) {
				*write = '#';
				write++;
				read++;
			}

			/* The line goes on after the character, or at the comment. */
			continue;
		}

		/* The comment starts at an unescaped #. */
		if (*read == '#')
			break;
		*write = *read;
		write++;
		read++;
	}

	/* The copy ends. */
	*write = '\0';
}

/*
 * Returns the length of what the $ at the start of a text begins: a
 * reference in $(...) or ${...} up to the bracket that closes it, where
 * only brackets of the same kind nest, as when it is expanded, and the
 * whole text when none closes it; or the $ and the character after it
 * unless that is a backslash.
 */
static size_t
reference_length(
	const char *text)
{
	const char *cursor;
	char open;
	char close;
	int depth;

	/* A $ at the very end, or before a backslash, which may escape what follows. */
	open = text[1];
	if (open == '\0' || open == '\\')
		return 1;

	/* $x or $$. */
	if (open != '(' && open != '{')
		return 2;

	/* The bracket that closes the reference. */
	close = ')';
	if (open == '{')
		close = '}';

	/* Each character after the $ until as many brackets closed as opened. */
	depth = 0;
	for (cursor = text + 1; *cursor != '\0'; cursor++) {
		if (*cursor == open)
			depth++;
		if (*cursor != close)
			continue;
		depth--;
		if (depth == 0)
			return (size_t)(cursor - text) + 1U;
	}

	/* None closes it: the rest of the text. */
	return (size_t)(cursor - text);
}

/*
 * Returns how many backslashes a text starts with.  Whoever copies a line
 * takes all of them at once, whether they escape what follows or not: a
 * long run that is counted again from each of its characters takes a time
 * that grows with its square.
 */
static size_t
backslash_count(
	const char *text)
{
	size_t count;

	/* Up to the first other character. */
	count = 0;
	while (text[count] == '\\')
		count++;

	/* Succeeded. */
	return count;
}

/* Returns the text after its leading blanks. */
static char *
skip_blanks(
	char *text)
{
	/* Past spaces and tabs. */
	while (*text == ' ' || *text == '\t')
		text++;

	/* Succeeded. */
	return text;
}

/*
 * Reports whether a text starts with a directive word followed by a blank
 * (or ends there); *rest, when given, gets the text after the blanks.  With
 * an operator or a : after the blanks the word is the name of a variable or
 * of a target, and no directive.
 */
static int
word_is(
	const char *text,
	const char *word,
	char **rest)
{
	char *after;
	size_t length;
	int compare;
	int operator;

	/* The word, then a blank or the end. */
	length = strlen(word);
	compare = strncmp(text, word, length);
	if (compare != 0)
		return 0;
	if (text[length] != '\0' && text[length] != ' ' && text[length] != '\t')
		return 0;

	/* What is assigned to, or made by a rule, is a name. */
	after = skip_blanks((char *)text + length);
	operator = is_operator(after);
	if (operator || after[0] == ':')
		return 0;

	/* Succeeded: what follows. */
	if (rest != NULL)
		*rest = after;
	return 1;
}

/* Reports whether a text starts with an operator of an assignment. */
static int
is_operator(
	const char *text)
{
	static const char *const operators[] = {"=", ":=", "::=", "+=", "?=", "!="};
	size_t index;
	size_t length;
	int compare;

	/* Each of them. */
	for (index = 0; index < sizeof(operators) / sizeof(operators[0]); index++) {
		length = strlen(operators[index]);
		compare = strncmp(text, operators[index], length);
		if (compare == 0)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Says that the text after a directive means nothing, when there is some.
 * It is a warning: make goes on without the text.
 */
static void
warn_extraneous(
	const struct reader *reader,
	const char *text,
	const char *directive)
{
	/* Nothing is after it. */
	if (text[0] == '\0')
		return;

	/* The place and the directive, after what make wrote so far. */
	fflush(stdout);
	fprintf(stderr, "%s:%ld: extraneous text after '%s' directive\n", reader->file, reader->line, directive);
}

/* Reports whether the lines where the reader is are used (every conditional is in a taken branch). */
static int
is_used(
	const struct reader *reader)
{
	const struct conditional *innermost;

	/* Outside any conditional, every line is used. */
	if (reader->depth == 0)
		return 1;

	/* Succeeded: the innermost conditional knows. */
	innermost = &reader->conditionals[reader->depth - 1];
	if (innermost->taken && innermost->outer_taken)
		return 1;
	return 0;
}

/*
 * Handles ifeq, ifneq, ifdef, ifndef, else and endif; returns 0 when the
 * line is not one of them.
 */
static int
conditional_directive(
	struct reader *reader,
	char *text)
{
	struct conditional *innermost;
	char *rest;
	size_t length;
	int keyword;
	int is_word;
	int outer;
	int result;

	/* endif closes the innermost conditional. */
	is_word = word_is(text, "endif", &rest);
	if (is_word) {
		if (reader->depth == 0)
			make_file_fatal(reader->file, reader->line, "extraneous 'endif'");
		reader->depth--;
		warn_extraneous(reader, rest, "endif");
		return 1;
	}

	/* else starts the next branch, which may be another condition. */
	is_word = word_is(text, "else", &rest);
	if (is_word) {
		if (reader->depth == 0)
			make_file_fatal(reader->file, reader->line, "extraneous 'else'");
		innermost = &reader->conditionals[reader->depth - 1];
		if (innermost->seen_else)
			make_file_fatal(reader->file, reader->line, "only one 'else' per conditional");
		if (innermost->taken)
			innermost->any_taken = 1;

		/* else with no condition after it is the last branch. */
		keyword = conditional_keyword(rest, &length);
		if (keyword < 0) {
			warn_extraneous(reader, rest, "else");
			innermost->seen_else = 1;
			innermost->taken = !innermost->any_taken;
			return 1;
		}

		/* else ifeq ...: taken when nothing was and its condition holds. */
		result = 0;
		if (!innermost->any_taken && innermost->outer_taken)
			result = evaluate_condition(reader, keyword, rest + length);
		innermost->taken = result;
		return 1;
	}

	/* ifeq, ifneq, ifdef and ifndef open a conditional. */
	keyword = conditional_keyword(text, &length);
	if (keyword < 0)
		return 0;

	/* A new conditional, whose condition matters only where lines are used. */
	if (reader->depth == READ_CONDITIONAL_MAX)
		make_file_fatal(reader->file, reader->line, "conditionals nested too deeply");
	outer = is_used(reader);
	result = 0;
	if (outer)
		result = evaluate_condition(reader, keyword, text + length);
	innermost = &reader->conditionals[reader->depth];
	innermost->taken = result;
	innermost->any_taken = 0;
	innermost->seen_else = 0;
	innermost->outer_taken = outer;
	reader->depth++;

	/* Succeeded: the line was a conditional. */
	return 1;
}

/*
 * Returns which conditional keyword a text starts with (CONDITION_IFEQ
 * and the others), with its length, or -1 when it starts with none.  The
 * keyword must be followed by a blank, a parenthesis or a quote; with an
 * operator or a : after the blank it is a name.
 */
static int
conditional_keyword(
	const char *text,
	size_t *length)
{
	static const char *const keywords[] = {"ifeq", "ifneq", "ifdef", "ifndef"};
	const char *argument;
	size_t index;
	size_t keyword_length;
	char after;
	int compare;
	int blank;
	int operator;

	/* Each keyword in turn. */
	for (index = 0; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
		keyword_length = strlen(keywords[index]);
		compare = strncmp(text, keywords[index], keyword_length);
		if (compare != 0)
			continue;

		/* What follows the keyword must end it. */
		after = text[keyword_length];
		blank = make_is_blank(after);
		if (!blank && after != '(' && after != '"' && after != '\'')
			continue;

		/* What is assigned to, or made by a rule, is a name. */
		argument = skip_blanks((char *)text + keyword_length);
		operator = is_operator(argument);
		if (operator || argument[0] == ':')
			continue;

		/* The keyword. */
		*length = keyword_length;
		return (int)index;
	}

	/* None of them. */
	return -1;
}

/* Evaluates the condition of ifeq, ifneq, ifdef or ifndef; returns 1 when it holds. */
static int
evaluate_condition(
	struct reader *reader,
	int keyword,
	char *arguments)
{
	struct expansion context;
	struct variable *variable;
	const char *directive;
	char *first;
	char *second;
	char *after;
	char *name;
	int split;
	int equal;
	int compare;
	int defined;
	int two_words;

	/* The arguments expand in the global scope. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;

	/* ifdef and ifndef: whether the variable has a non-empty value, unexpanded. */
	arguments = skip_blanks(arguments);
	if (keyword == CONDITION_IFDEF || keyword == CONDITION_IFNDEF) {
		two_words = has_two_words(arguments);
		if (two_words)
			make_file_fatal(reader->file, reader->line, "invalid syntax in conditional");
		name = expand(&context, arguments);
		make_trim_trailing(name);
		variable = variable_lookup(&make_global_scope, name, strlen(name));
		free(name);
		defined = 0;
		if (variable != NULL && variable->value[0] != '\0')
			defined = 1;
		if (keyword == CONDITION_IFDEF)
			return defined;
		return !defined;
	}

	/* ifeq and ifneq: the two texts, expanded and compared. */
	first = NULL;
	second = NULL;
	after = NULL;
	split = split_comparison(arguments, &first, &second, &after);
	if (!split)
		make_file_fatal(reader->file, reader->line, "invalid syntax in conditional");

	/* Anything after the two is told. */
	directive = "ifneq";
	if (keyword == CONDITION_IFEQ)
		directive = "ifeq";
	warn_extraneous(reader, after, directive);

	/* The comparison. */
	first = expand(&context, first);
	second = expand(&context, second);
	compare = strcmp(first, second);
	free(first);
	free(second);
	equal = 0;
	if (compare == 0)
		equal = 1;

	/* Succeeded: ifeq holds when they are equal, ifneq when they differ. */
	if (keyword == CONDITION_IFEQ)
		return equal;
	return !equal;
}

/*
 * Splits the arguments of ifeq or ifneq, (a,b) or "a" "b" (either quote),
 * in place, and gives the text after them; returns 0 when they have neither
 * form.  The blanks before each of a and b go, and those after a; those
 * after b are part of it.
 */
static int
split_comparison(
	char *arguments,
	char **first,
	char **second,
	char **after)
{
	char *cursor;
	char *comma;
	char quote;
	int depth;

	/* (a,b): the comma outside any parentheses, and the last parenthesis. */
	if (arguments[0] == '(') {
		depth = 0;
		comma = NULL;
		for (cursor = arguments + 1; *cursor != '\0'; cursor++) {
			if (*cursor == '(') {
				depth++;
			} else if (*cursor == ')') {
				if (depth == 0)
					break;
				depth--;
			} else if (*cursor == ',' && depth == 0 && comma == NULL) {
				comma = cursor;
			}
		}

		/* Both a comma and the closing parenthesis are needed. */
		if (comma == NULL || *cursor != ')')
			return 0;
		*comma = '\0';
		*cursor = '\0';
		*first = skip_blanks(arguments + 1);
		make_trim_trailing(*first);
		*second = skip_blanks(comma + 1);
		*after = skip_blanks(cursor + 1);
		return 1;
	}

	/* "a" "b": each text inside its own quotes. */
	quote = arguments[0];
	if (quote != '"' && quote != '\'')
		return 0;
	cursor = strchr(arguments + 1, quote);
	if (cursor == NULL)
		return 0;
	*cursor = '\0';
	*first = arguments + 1;
	cursor = skip_blanks(cursor + 1);
	quote = cursor[0];
	if (quote != '"' && quote != '\'')
		return 0;
	*second = cursor + 1;
	cursor = strchr(cursor + 1, quote);
	if (cursor == NULL)
		return 0;
	*cursor = '\0';
	*after = skip_blanks(cursor + 1);

	/* Succeeded. */
	return 1;
}

/* Reports whether a text, unexpanded, has a blank between two words outside $(...) and ${...}. */
static int
has_two_words(
	const char *text)
{
	const char *cursor;
	size_t length;
	int blank;
	int after_blank;

	/* Each character outside the references. */
	after_blank = 0;
	cursor = text;
	while (*cursor != '\0') {
		blank = make_is_blank(*cursor);
		if (blank) {
			after_blank = 1;
			cursor++;
			continue;
		}

		/* The first character of a second word. */
		if (after_blank)
			return 1;

		/* A reference is passed over whole. */
		length = 1;
		if (*cursor == '$')
			length = reference_length(cursor);
		cursor += length;
	}

	/* One word, or none. */
	return 0;
}

/*
 * Takes the word private out of the words before the name of a variable,
 * where override, export and unexport may stand before or after it, when a
 * define, an assignment, export or unexport is what remains; returns 1 when
 * it did.  Anything else, as a rule or a variable of that name, stays as it
 * is.  The text is changed in place and does not grow.
 */
static int
take_private(
	char *text)
{
	const char *separator;
	const char *name;
	enum assign_kind kind;
	size_t operator_length;
	size_t length;
	char *copy;
	char *cursor;
	char *rest;
	int taken;
	int is_word;
	int found;
	int is_define;
	int is_export;
	int is_unexport;

	/* Each word before the name, in a copy; a private with nothing after it is a name. */
	copy = make_strdup(text);
	cursor = copy;
	taken = 0;
	for (;;) {
		is_word = word_is(cursor, "private", &rest);
		if (is_word && rest[0] != '\0') {
			length = strlen(rest);
			memmove(cursor, rest, length + 1U);
			taken = 1;
			continue;
		}

		/* The other words may stand before it. */
		is_word = word_is(cursor, "override", &rest);
		if (!is_word)
			is_word = word_is(cursor, "export", &rest);
		if (!is_word)
			is_word = word_is(cursor, "unexport", &rest);
		if (!is_word)
			break;
		cursor = rest;
	}

	/* What the line is without it. */
	found = find_separator(copy, &separator, &kind, &operator_length);
	name = skip_modifiers(copy);
	is_define = word_is(name, "define", NULL);
	is_export = word_is(copy, "export", NULL);
	is_unexport = word_is(copy, "unexport", NULL);

	/* private is a word of a variable only. */
	if (found != 1 && !is_define && !is_export && !is_unexport)
		taken = 0;
	if (taken) {
		length = strlen(copy);
		memcpy(text, copy, length + 1U);
	}
	free(copy);

	/* Succeeded: whether the word went. */
	return taken;
}

/*
 * Reads define NAME [op] ... endef: the lines between are the value,
 * joined by newlines, assigned with the operator (= when there is none).
 */
static void
read_define(
	struct reader *reader,
	char *rest,
	enum variable_origin origin,
	int export,
	int private_word)
{
	struct expansion context;
	struct buffer line;
	struct buffer value;
	struct variable *variable;
	enum assign_kind kind;
	const char *separator;
	const char *nested;
	char *name;
	char *text;
	char *expanded;
	size_t operator_length;
	int depth;
	int found;
	int more;
	int is_word;

	/* The name, and the operator after it if there is one. */
	kind = ASSIGN_RECURSIVE;
	found = find_separator(rest, &separator, &kind, &operator_length);
	if (found == 1) {
		name = make_strndup(rest, (size_t)(separator - rest));
		text = skip_blanks((char *)separator + operator_length);
		warn_extraneous(reader, text, "define");
	} else {
		name = make_strdup(rest);
		kind = ASSIGN_RECURSIVE;
	}

	/* The name without its trailing blanks. */
	make_trim_trailing(name);

	/* The body, up to the endef that matches (a define inside nests). */
	memset(&line, 0, sizeof(line));
	memset(&value, 0, sizeof(value));
	depth = 0;
	for (;;) {
		more = read_logical_line(reader, &line);
		if (!more)
			make_file_fatal(reader->file, reader->line, "missing 'endef', unterminated 'define'");
		text = skip_blanks(line.text);
		is_word = word_is(text, "endef", &rest);
		if (is_word && depth == 0)
			break;
		if (is_word)
			depth--;
		nested = skip_modifiers(text);
		is_word = word_is(nested, "define", NULL);
		if (is_word)
			depth++;
		if (value.text != NULL)
			buffer_add_char(&value, '\n');
		buffer_add_string(&value, line.text);
	}

	/* Only a comment belongs after the endef.  The line buffer is done with. */
	strip_comment(rest);
	warn_extraneous(reader, rest, "endef");
	free(line.text);

	/* The name expands; the value is assigned as the operator says. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	expanded = expand(&context, name);
	make_trim_trailing(expanded);
	variable_assign(&make_global_variables, expanded, buffer_text(&value), kind, origin, &context);
	if (private_word)
		variable_set_private(&make_global_variables, expanded, origin);
	if (export) {
		variable = variable_lookup(&make_global_scope, expanded, strlen(expanded));
		if (variable != NULL)
			variable->export_state = 1;
	}

	/* The texts are done with. */
	free(expanded);
	free(name);
	free(value.text);
}

/* Skips a define's body in a branch that is not used. */
static void
skip_define(
	struct reader *reader)
{
	struct buffer line;
	const char *name;
	char *text;
	int depth;
	int more;
	int is_word;

	/* Lines up to the endef that matches. */
	memset(&line, 0, sizeof(line));
	depth = 0;
	for (;;) {
		more = read_logical_line(reader, &line);
		if (!more)
			make_file_fatal(reader->file, reader->line, "missing 'endef', unterminated 'define'");
		text = skip_blanks(line.text);
		is_word = word_is(text, "endef", NULL);
		if (is_word && depth == 0)
			break;
		if (is_word)
			depth--;
		name = skip_modifiers(text);
		is_word = word_is(name, "define", NULL);
		if (is_word)
			depth++;
	}

	/* The line buffer is done with. */
	free(line.text);
}

/*
 * Reads each file an include directive names, looking in the -I
 * directories for a relative name that is not found as it is.
 */
static void
process_include(
	struct reader *reader,
	char *rest,
	int must_exist)
{
	struct expansion context;
	struct buffer path;
	char **words;
	size_t count;
	size_t index;
	size_t directory;
	int found;

	/* The names, expanded. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	rest = expand(&context, rest);
	words = split_words(rest, &count);
	free(rest);

	/* Each file, as named, then in each -I directory. */
	for (index = 0; index < count; index++) {
		found = read_makefile(words[index], 0);
		for (directory = 0; !found && words[index][0] != '/' && directory < include_directory_count; directory++) {
			memset(&path, 0, sizeof(path));
			buffer_add_string(&path, include_directories[directory]);
			buffer_add_char(&path, '/');
			buffer_add_string(&path, words[index]);
			found = read_makefile(path.text, 0);
			free(path.text);
		}

		/* A file that is nowhere, for include. */
		if (found)
			continue;

		/* A file that is nowhere may be made by a rule: main() tries after reading. */
		missing_includes = make_realloc(missing_includes, (missing_count + 1U) * sizeof(*missing_includes));
		missing_must_exist = make_realloc(missing_must_exist, (missing_count + 1U) * sizeof(*missing_must_exist));
		missing_includes[missing_count] = make_strdup(words[index]);
		missing_must_exist[missing_count] = must_exist;
		missing_count++;
	}

	/* The names are done with. */
	free_words(words, count);
}

/*
 * Handles undefine: the variable of the name after it, which may have a
 * blank in it as after define, is as if it was never set, unless it is from
 * an origin that takes precedence.
 */
static void
process_undefine(
	struct reader *reader,
	const char *rest,
	enum variable_origin origin)
{
	struct expansion context;
	char *expanded;
	char *name;

	/* The name, expanded, without the blanks around it. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	expanded = expand(&context, rest);
	name = skip_blanks(expanded);
	make_trim_trailing(name);
	if (name[0] == '\0')
		make_file_fatal(reader->file, reader->line, "empty variable name");

	/* The variable goes. */
	variable_undefine(name, origin);
	free(expanded);
}

/*
 * Handles export and unexport: alone (export only), every variable;
 * with names, those variables; with an assignment, that assignment and
 * its variable.
 */
static void
process_export(
	struct reader *reader,
	char *rest,
	int export,
	int private_word)
{
	struct expansion context;
	struct variable *variable;
	const char *separator;
	enum assign_kind kind;
	enum variable_origin origin;
	size_t operator_length;
	char **words;
	char *names;
	size_t count;
	size_t index;
	int found;
	int is_word;

	/* export alone exports everything. */
	if (rest[0] == '\0') {
		if (export > 0)
			variable_export_all();
		return;
	}

	/* override after export, before a define or an assignment; elsewhere it is a name. */
	origin = file_origin(reader);
	found = find_separator(rest, &separator, &kind, &operator_length);
	is_word = word_is(rest, "override", &names);
	if (is_word && export > 0) {
		is_word = word_is(names, "define", NULL);
		if (is_word || found == 1) {
			rest = names;
			origin = ORIGIN_OVERRIDE;
		}
	}

	/* export define NAME ... endef. */
	is_word = word_is(rest, "define", &names);
	if (is_word && export > 0) {
		read_define(reader, names, origin, 1, private_word);
		return;
	}

	/* export NAME = value: the assignment, then the export. */
	if (found == 1 && export > 0) {
		process_assignment(reader, rest, separator, kind, operator_length, origin, 1, private_word);
		return;
	}

	/* The names, expanded; a name not yet defined is defined empty to hold the mark. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	names = expand(&context, rest);
	words = split_words(names, &count);
	free(names);
	for (index = 0; index < count; index++) {
		variable = variable_lookup(&make_global_scope, words[index], strlen(words[index]));
		if (variable == NULL)
			variable = variable_set_value(&make_global_variables, words[index], "", FLAVOR_RECURSIVE, ORIGIN_DEFAULT);
		variable->export_state = export;
		if (private_word)
			variable_set_private(&make_global_variables, words[index], variable->origin);
	}

	/* The names are done with. */
	free_words(words, count);
}

/*
 * Returns the text after the words export, unexport, override and private
 * that may come before the name of a variable, and the blanks after them.
 */
static const char *
skip_modifiers(
	const char *text)
{
	static const char *const modifiers[] = {"export", "unexport", "override", "private"};
	char *rest;
	size_t index;
	int is_word;

	/* The blanks before the first word. */
	text = skip_blanks((char *)text);

	/* Each word that is one of them. */
	index = 0;
	while (index < sizeof(modifiers) / sizeof(modifiers[0])) {
		is_word = word_is(text, modifiers[index], &rest);
		if (is_word) {
			text = rest;
			index = 0;
			continue;
		}

		/* The next of them. */
		index++;
	}

	/* Succeeded: the name. */
	return text;
}

/*
 * Finds the first : or = outside $(...) and ${...} in a line.  Returns 1
 * for an assignment (with its kind and the length of its operator, from
 * *separator), 2 for a rule (*separator at the colon), and 0 for neither.
 * A : that a backslash escapes is part of a name and makes no rule.  The
 * name of a variable has no blank in it (one may come from a reference), so
 * that an = after two words is no operator.
 */
static int
find_separator(
	const char *text,
	const char **separator,
	enum assign_kind *kind,
	size_t *operator_length)
{
	const char *cursor;
	const char *name;
	const char *operator;
	size_t length;
	int blank;
	int after_blank;
	int words;

	/* The name starts after the words that may come before it. */
	name = skip_modifiers(text);

	/* Each character outside the references, which are passed over whole. */
	cursor = name;
	after_blank = 0;
	words = 0;
	while (*cursor != '\0') {
		/* A second word, unless it is an operator, is no part of the name of a variable. */
		blank = make_is_blank(*cursor);
		if (blank) {
			if (cursor > name)
				after_blank = 1;
			cursor++;
			continue;
		}

		/* The first character after a blank: +, ? and ! are an operator only with the = after them. */
		if (after_blank) {
			operator = strchr(":=+?!", *cursor);
			if (operator == NULL)
				words = 1;
			if (operator != NULL && *cursor != ':' && *cursor != '=' && cursor[1] != '=')
				words = 1;
		}

		/* The blank is passed. */
		after_blank = 0;

		/* A reference. */
		if (*cursor == '$') {
			length = reference_length(cursor);
			cursor += length;
			continue;
		}

		/* =, and the operators that end in it. */
		if (*cursor == '=' && !words) {
			*kind = ASSIGN_RECURSIVE;
			*separator = cursor;
			*operator_length = 1;
			if (cursor > text && cursor[-1] == '+') {
				*kind = ASSIGN_APPEND;
				*separator = cursor - 1;
				*operator_length = 2;
			} else if (cursor > text && cursor[-1] == '?') {
				*kind = ASSIGN_CONDITIONAL;
				*separator = cursor - 1;
				*operator_length = 2;
			} else if (cursor > text && cursor[-1] == '!') {
				*kind = ASSIGN_SHELL;
				*separator = cursor - 1;
				*operator_length = 2;
			}

			/* Succeeded: an assignment. */
			return 1;
		}

		/* The backslashes before a colon belong to it; what else follows some is looked at by itself. */
		length = backslash_count(cursor);
		cursor += length;
		if (length > 0 && *cursor != ':')
			continue;

		/* := and ::= are assignments, whatever is before them. */
		if (*cursor == ':') {
			if (cursor[1] == '=' && !words) {
				*kind = ASSIGN_SIMPLE;
				*separator = cursor;
				*operator_length = 2;
				return 1;
			}

			/* ::=, as POSIX spells it. */
			if (cursor[1] == ':' && cursor[2] == '=' && !words) {
				*kind = ASSIGN_SIMPLE;
				*separator = cursor;
				*operator_length = 3;
				return 1;
			}

			/* Any other colon that is not escaped: a rule. */
			if (length % 2U == 0) {
				*separator = cursor;
				return 2;
			}
		}

		/* Any other character is part of a name. */
		cursor++;
	}

	/* Neither. */
	return 0;
}

/*
 * Carries out an assignment line: the name before the operator
 * (expanded), the value after it with its leading blanks gone.
 */
static void
process_assignment(
	struct reader *reader,
	char *text,
	const char *separator,
	enum assign_kind kind,
	size_t operator_length,
	enum variable_origin origin,
	int export,
	int private_word)
{
	struct expansion context;
	struct variable *variable;
	char *name;
	char *expanded;
	char *name_start;
	const char *value;
	size_t length;

	/* The name, expanded, without the blanks around it. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	name = make_strndup(text, (size_t)(separator - text));
	make_trim_trailing(name);
	expanded = expand(&context, skip_blanks(name));
	make_trim_trailing(expanded);
	if (expanded[0] == '\0')
		make_file_fatal(reader->file, reader->line, "empty variable name");

	/* The value, and the assignment. */
	value = skip_blanks((char *)separator + operator_length);
	name_start = skip_blanks(expanded);
	variable_assign(&make_global_variables, name_start, value, kind, origin, &context);
	if (private_word)
		variable_set_private(&make_global_variables, name_start, origin);
	if (export) {
		length = strlen(name_start);
		variable = variable_lookup(&make_global_scope, name_start, length);
		if (variable != NULL)
			variable->export_state = 1;
	}

	/* The texts are done with. */
	free(expanded);
	free(name);
}

/*
 * Cuts a line, as it was written, at the ; that starts a rule's recipe:
 * the first one outside $(...) and ${...} and before any comment that no
 * backslash escapes.  An escaped one loses its backslash.  Returns the
 * text after the ;, or NULL when there is none.
 */
static char *
cut_recipe(
	char *line)
{
	char *read;
	char *write;
	size_t length;
	int in_comment;

	/* Copies the line onto itself, less the backslashes that escape a ;. */
	read = line;
	write = line;
	in_comment = 0;
	while (*read != '\0') {
		/* A reference is kept as it is. */
		if (*read == '$') {
			length = reference_length(read);
			memmove(write, read, length);
			write += length;
			read += length;
			continue;
		}

		/* So is a # with the backslashes before it, which strip_comment() reads. */
		length = backslash_count(read);
		if (read[length] == '#') {
			if (length % 2U == 0)
				in_comment = 1;
			memmove(write, read, length + 1U);
			write += length + 1U;
			read += length + 1U;
			continue;
		}

		/* A comment hides the rest of the line, and backslashes before any other character than a ; stay. */
		if (length > 0 && (in_comment || read[length] != ';')) {
			memmove(write, read, length);
			write += length;
			read += length;
			continue;
		}

		/* The characters of a comment. */
		if (in_comment) {
			*write = *read;
			write++;
			read++;
			continue;
		}

		/* Of the backslashes before a ;, each two are one, and an odd one makes the ; a character. */
		if (length > 0) {
			memset(write, '\\', length / 2U);
			write += length / 2U;
			read += length;
		}

		/* The recipe: the line ends before its ;. */
		if (*read == ';' && length % 2U == 0) {
			*write = '\0';
			return read + 1;
		}

		/* Any other character is the line's. */
		*write = *read;
		write++;
		read++;
	}

	/* The line has none. */
	*write = '\0';
	return NULL;
}

/*
 * Reads a rule line: targets, :, or :: for a double-colon rule (&: for a
 * grouped one; &:: is read as :: with a warning), and the prerequisites
 * (those after | are order-only).  A second : after a target pattern makes
 * a static pattern rule (targets: pattern: prerequisites).  recipe is what
 * was written after a ;, or NULL; the recipe lines that follow are added
 * until the rule ends.
 */
static void
process_rule(
	struct reader *reader,
	char *text,
	const char *colon,
	char *recipe)
{
	struct expansion context;
	struct buffer assignment;
	char **targets;
	char **prerequisites;
	char **order_only;
	char *target_text;
	char *prerequisite_text;
	char *bar;
	char *name;
	char *rest;
	char *start;
	char **patterns;
	struct target *first;
	size_t pattern_count;
	size_t target_count;
	size_t index;
	size_t prerequisite_count;
	size_t order_only_count;
	size_t operator_length;
	const char *separator;
	enum assign_kind kind;
	int double_colon;
	int grouped;
	int found;
	int compare;

	/* The targets, expanded; an & just before the colon groups them. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	grouped = 0;
	if (colon > text && colon[-1] == '&')
		grouped = 1;
	target_text = make_strndup(text, (size_t)(colon - text) - (size_t)grouped);
	halve_trailing_backslashes(target_text);
	targets = expand_names(&context, target_text, &target_count);
	free(target_text);

	/*
	 * No targets (a list that expanded to nothing): the line is accepted
	 * and has no effect, as in GNU make, and a recipe after it goes
	 * nowhere.
	 */
	if (target_count == 0) {
		free_words(targets, target_count);
		reader->rule_targets = make_malloc(sizeof(*reader->rule_targets));
		reader->rule_count = 0;
		reader->recipe = recipe_new(reader->file, reader->line);
		return;
	}

	/* :: makes a double-colon rule. */
	double_colon = 0;
	if (colon[1] == ':') {
		double_colon = 1;
		colon++;
	}

	/*
	 * targets: NAME = value is an assignment of those targets' own.  A ;
	 * was then in the value, and what follows it is the rest of the value
	 * as it was written: as in GNU make, a # after a ; starts no comment.
	 */
	prerequisite_text = make_strdup(colon + 1);
	found = find_separator(prerequisite_text, &separator, &kind, &operator_length);
	if (found == 1) {
		memset(&assignment, 0, sizeof(assignment));
		buffer_add_string(&assignment, prerequisite_text);
		if (recipe != NULL) {
			rest = make_strdup(recipe);
			join_continuations(rest);
			buffer_add_char(&assignment, ';');
			buffer_add_string(&assignment, rest);
			free(rest);
		}

		/* The assignment, whole again. */
		process_target_variable(reader, targets, target_count, assignment.text);
		free(assignment.text);
		free(prerequisite_text);
		free_words(targets, target_count);
		return;
	}

	/* targets: pattern: prerequisites is a static pattern rule; the pattern is one word. */
	start = prerequisite_text;
	patterns = NULL;
	pattern_count = 0;
	if (found == 2) {
		start = prerequisite_text + (separator - prerequisite_text) + 1;
		start[-1] = '\0';
		halve_trailing_backslashes(prerequisite_text);
		patterns = expand_names(&context, prerequisite_text, &pattern_count);
		if (pattern_count != 1)
			make_file_fatal(reader->file, reader->line, "multiple target patterns");
	}

	/* The prerequisites, expanded; those after | are order-only. */
	bar = find_bar(start);
	order_only = NULL;
	order_only_count = 0;
	if (bar != NULL) {
		*bar = '\0';
		halve_trailing_backslashes(start);
		order_only = expand_names(&context, bar + 1, &order_only_count);
	}

	/* The ordinary prerequisites, expanded. */
	prerequisites = expand_names(&context, start, &prerequisite_count);

	/*
	 * Where each target's list ends now: the prerequisites the rule adds
	 * after that go first if the rule has a recipe.  A pattern or
	 * double-colon rule adds nothing there.
	 */
	reader->rule_marked = make_malloc(target_count * sizeof(*reader->rule_marked));
	reader->rule_marks = make_malloc(target_count * sizeof(*reader->rule_marks));
	for (index = 0; index < target_count; index++) {
		name = make_strdup(targets[index]);
		(void)make_unquote_pattern(name);
		reader->rule_marked[index] = target_lookup(name);
		free(name);
		reader->rule_marks[index] = NULL;
		if (reader->rule_marked[index] != NULL)
			reader->rule_marks[index] = reader->rule_marked[index]->dependencies_tail;
	}

	/* The rule, and its recipe to come. */
	if (patterns != NULL) {
		reader->rule_targets = rule_define_static(targets, target_count, patterns[0], prerequisites, prerequisite_count, order_only, order_only_count, double_colon, &reader->rule_firsts, reader->file, reader->line);
	} else {
		reader->rule_targets = rule_define(targets, target_count, prerequisites, prerequisite_count, order_only, order_only_count, double_colon);

		/* Each target's $< if the rule has a recipe: its first prerequisite that is not .WAIT. */
		first = NULL;
		for (index = 0; index < prerequisite_count; index++) {
			compare = strcmp(prerequisites[index], ".WAIT");
			if (compare != 0) {
				first = target_lookup(prerequisites[index]);
				break;
			}
		}
		reader->rule_firsts = make_malloc(target_count * sizeof(*reader->rule_firsts));
		for (index = 0; index < target_count; index++)
			reader->rule_firsts[index] = first;
	}
	reader->rule_count = target_count;

	/*
	 * One run of a grouped rule's recipe makes all its targets.  A
	 * double-colon rule is not grouped here, unlike GNU make: each of its
	 * targets runs the recipe.
	 */
	if (grouped && !double_colon)
		rule_group(reader->rule_targets, target_count);
	if (grouped && double_colon) {
		fflush(stdout);
		fprintf(stderr, "%s:%ld: warning: &:: is read as ::; its targets are not grouped\n", reader->file, reader->line);
	}

	/* The recipe starts with what followed the ;, which may be nothing. */
	reader->recipe = recipe_new(reader->file, reader->line);
	if (recipe != NULL) {
		reader->recipe->semicolon = 1;
		recipe = skip_blanks(recipe);
		if (recipe[0] != '\0')
			add_recipe_line(reader, recipe);
	}

	/* The texts are done with. */
	free(prerequisite_text);
	free_words(targets, target_count);
	free_words(prerequisites, prerequisite_count);
	free_words(order_only, order_only_count);
	free_words(patterns, pattern_count);
}

/*
 * Finds the | that starts the order-only prerequisites: the first outside
 * $(...) and ${...} that no backslash escapes.  Returns NULL when there is
 * none.
 */
static char *
find_bar(
	char *text)
{
	char *cursor;
	size_t length;

	/* Each character outside the references. */
	cursor = text;
	while (*cursor != '\0') {
		if (*cursor == '$') {
			length = reference_length(cursor);
			cursor += length;
			continue;
		}

		/* The backslashes before a character, and one that an odd number of them escapes. */
		length = backslash_count(cursor);
		cursor += length;
		if (length % 2U != 0 && *cursor == '|') {
			cursor++;
			continue;
		}

		/* The | itself. */
		if (*cursor == '|')
			return cursor;
		if (length == 0)
			cursor++;
	}

	/* None. */
	return NULL;
}

/*
 * Expands the names of a rule's targets or prerequisites and splits them.
 * A backslash makes a blank, a : or a | after it a character of a name; of
 * several before one, each two are one.  Backslashes before a blank that
 * they do not escape, or before any other character, stay.  A ./ before a
 * name goes, so that a pattern matches the names of the target table.
 */
static char **
expand_names(
	const struct expansion *context,
	const char *text,
	size_t *count)
{
	struct buffer name;
	char **names;
	char *expanded;
	const char *read;
	const char *plain;
	size_t capacity;
	size_t length;
	int blank;

	/* The names as they expand: a character in the value of a variable is escaped too. */
	expanded = expand(context, text);
	names = NULL;
	*count = 0;
	capacity = 0;
	memset(&name, 0, sizeof(name));

	/* Each name. */
	read = expanded;
	for (;;) {
		while (*read == ' ' || *read == '\t' || *read == '\n')
			read++;

		/* The end of the text. */
		if (*read == '\0')
			break;

		/* Its characters, up to a blank. */
		name.length = 0;
		while (*read != '\0' && *read != ' ' && *read != '\t' && *read != '\n') {
			length = backslash_count(read);
			blank = make_is_blank(read[length]);
			if (read[length] == ':' || read[length] == '|' || (blank && length % 2U != 0)) {
				/* The backslashes that stay, and the character. */
				buffer_add(&name, read, length / 2U);
				buffer_add_char(&name, read[length]);
				read += length + 1U;
			} else if (length > 0) {
				/* Backslashes that escape nothing. */
				buffer_add(&name, read, length);
				read += length;
			} else {
				/* Any other character. */
				buffer_add_char(&name, *read);
				read++;
			}
		}

		/* One more in the array. */
		if (*count == capacity) {
			capacity = capacity * 2U + 8U;
			names = make_realloc(names, capacity * sizeof(*names));
		}

		/* The name, without a ./ before it. */
		plain = make_plain_name(name.text);
		names[*count] = make_strdup(plain);
		(*count)++;
	}

	/* The texts are done with. */
	free(name.text);
	free(expanded);

	/* Succeeded. */
	return names;
}

/*
 * Makes each two backslashes at the end of a text one: they stood before
 * the : of a rule, which they did not escape.
 */
static void
halve_trailing_backslashes(
	char *text)
{
	size_t length;
	size_t backslashes;

	/* The backslashes back from the end. */
	length = strlen(text);
	backslashes = 0;
	while (backslashes < length && text[length - backslashes - 1U] == '\\')
		backslashes++;

	/* Half of them go. */
	text[length - backslashes / 2U] = '\0';
}

/*
 * Assigns a variable of some targets' own (targets: NAME op value, with
 * export, unexport, override and private allowed before the name in any
 * order).
 */
static void
process_target_variable(
	struct reader *reader,
	char **targets,
	size_t target_count,
	char *text)
{
	struct expansion context;
	const char *separator;
	enum assign_kind kind;
	enum variable_origin origin;
	size_t operator_length;
	char *name;
	char *expanded;
	char *rest;
	int export;
	int private_word;
	int found;
	int is_word;

	/* export, unexport, override and private before the name. */
	text = skip_blanks(text);
	origin = file_origin(reader);
	export = 0;
	private_word = 0;
	for (;;) {
		/* private keeps it from the prerequisites; with nothing after it, it is the name. */
		is_word = word_is(text, "private", &rest);
		if (is_word && rest[0] != '\0') {
			private_word = 1;
			text = rest;
			continue;
		}

		/* export gives it to the recipes. */
		is_word = word_is(text, "export", &rest);
		if (is_word) {
			export = 1;
			text = rest;
			continue;
		}

		/* unexport keeps it from the recipes. */
		is_word = word_is(text, "unexport", &rest);
		if (is_word) {
			export = -1;
			text = rest;
			continue;
		}

		/* override puts it above the command line; anything else is the name. */
		is_word = word_is(text, "override", &rest);
		if (!is_word)
			break;
		origin = ORIGIN_OVERRIDE;
		text = rest;
	}

	/* The name, expanded, and the value after the operator. */
	found = find_separator(text, &separator, &kind, &operator_length);
	if (found != 1)
		make_file_fatal(reader->file, reader->line, "missing separator");
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	name = make_strndup(text, (size_t)(separator - text));
	make_trim_trailing(name);
	expanded = expand(&context, name);
	make_trim_trailing(expanded);

	/* a b := 1 is read as a rule for a and b too, with nothing before its =. */
	if (expanded[0] == '\0')
		make_file_fatal(reader->file, reader->line, "empty variable name");

	/* Each target gets it. */
	rule_define_variable(targets, target_count, skip_blanks(expanded), skip_blanks((char *)separator + operator_length), kind, origin, export, private_word, &context);
	free(expanded);
	free(name);
}

/*
 * Reads vpath: alone it forgets every search path; with a pattern, it
 * forgets that pattern's; with directories (separated by : or blanks), it
 * adds them for the pattern.
 */
static void
process_vpath(
	struct reader *reader,
	char *rest)
{
	struct expansion context;
	char *expanded;
	char *cursor;
	char **words;
	size_t count;

	/* The words, expanded, with : as a separator too. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = reader->file;
	context.line = reader->line;
	expanded = expand(&context, rest);
	for (cursor = expanded; *cursor != '\0'; cursor++) {
		if (*cursor == ':')
			*cursor = ' ';
	}

	/* The words. */
	words = split_words(expanded, &count);
	free(expanded);

	/* The pattern and its directories, or what to forget. */
	if (count == 0) {
		rule_vpath_set(NULL, NULL, 0);
	} else {
		rule_vpath_set(words[0], words + 1, count - 1U);
	}

	/* The words are done with. */
	free_words(words, count);
}

/* Returns the words of a text as an allocated array of allocated strings. */
static char **
split_words(
	const char *text,
	size_t *count)
{
	const char *cursor;
	const char *word;
	char **words;
	size_t length;
	size_t capacity;

	/* Each word into a growing array. */
	words = NULL;
	*count = 0;
	capacity = 0;
	cursor = text;
	for (;;) {
		word = make_next_word(&cursor, &length);
		if (word == NULL)
			break;
		if (*count == capacity) {
			capacity = capacity * 2U + 8U;
			words = make_realloc(words, capacity * sizeof(*words));
		}

		/* The word. */
		words[*count] = make_strndup(word, length);
		(*count)++;
	}

	/* Succeeded. */
	return words;
}

/* Frees an array from split_words(). */
static void
free_words(
	char **words,
	size_t count)
{
	size_t index;

	/* Each word, then the array. */
	for (index = 0; index < count; index++)
		free(words[index]);
	free(words);
}

/* Appends a makefile's name to $(MAKEFILE_LIST). */
static void
add_to_makefile_list(
	const char *path)
{
	struct expansion context;

	/* An append in the file's origin, as GNU make does. */
	context.scope = &make_global_scope;
	context.automatic = NULL;
	context.file = NULL;
	context.line = 0;
	variable_assign(&make_global_variables, "MAKEFILE_LIST", path, ASSIGN_APPEND, ORIGIN_FILE, &context);
}

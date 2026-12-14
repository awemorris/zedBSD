/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads and runs the commands of the mailx utility.
 *
 * A command line is a command word, which may be shortened down to its
 * abbreviation, and the rest of the line as the arguments.  This file holds
 * the table of commands, the reading of a line, the quoting of arguments, the
 * conditional commands, the reading of command files (the start-up files and
 * the source command), and the commands that need no mailbox.  The commands
 * that read or change a mailbox, or that compose a message, are in the files
 * of Receive Mode.
 */

#include "userland/base/mailx/mailx.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/* The command is not allowed in a start-up file. */
#define CMD_NO_STARTUP 1

/* The command works on the messages of a mailbox, so it needs Receive Mode. */
#define CMD_RECEIVE 2

/* The longest command word that is looked up; a longer word is no command. */
#define MX_WORD_MAX 32

/* How the words of an argument string are read: a backslash that begins a word is kept. */
#define SCAN_KEEP_BACKSLASH 1

/* How the words of an argument string are read: a quoted value may follow an equal sign. */
#define SCAN_ASSIGNMENT 2

/*
 * One command of the table.
 *
 * The command can be typed as its abbreviation, as the full word, or as
 * anything in between.  The same function may serve several words; it is
 * told which word was typed.
 */
struct command {
	const char *abbreviation;
	const char *full;
	mx_command_fn *run;
	unsigned flags;
};

static int cmd_alias(const char *arguments, const char *name);
static int cmd_alternates(const char *arguments, const char *name);
static int cmd_cd(const char *arguments, const char *name);
static int cmd_discard(const char *arguments, const char *name);
static int cmd_echo(const char *arguments, const char *name);
static int cmd_else(const char *arguments, const char *name);
static int cmd_endif(const char *arguments, const char *name);
static int cmd_if(const char *arguments, const char *name);
static int cmd_retain(const char *arguments, const char *name);
static int cmd_set(const char *arguments, const char *name);
static int cmd_source(const char *arguments, const char *name);
static int cmd_unalias(const char *arguments, const char *name);
static int cmd_unset(const char *arguments, const char *name);
static int cmd_comment(const char *arguments, const char *name);

/*
 * The commands, in the order the manual gives them.
 *
 * A word is matched against the rows in this order, and the first row that
 * fits is the command.
 */
static const struct command commands[] = {
	{ "a", "alias", cmd_alias, 0 },
	{ "alt", "alternates", cmd_alternates, 0 },
	{ "cd", "cd", cmd_cd, 0 },
	{ "ch", "chdir", cmd_cd, 0 },
	{ "c", "copy", mx_cmd_copy, CMD_RECEIVE },
	{ "C", "Copy", mx_cmd_copy, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "d", "delete", mx_cmd_delete, CMD_RECEIVE },
	{ "di", "discard", cmd_discard, 0 },
	{ "dp", "dp", mx_cmd_dp, CMD_RECEIVE },
	{ "dt", "dt", mx_cmd_dp, CMD_RECEIVE },
	{ "ec", "echo", cmd_echo, 0 },
	{ "e", "edit", mx_cmd_edit, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "el", "else", cmd_else, 0 },
	{ "en", "endif", cmd_endif, 0 },
	{ "ex", "exit", mx_cmd_exit, CMD_RECEIVE },
	{ "x", "xit", mx_cmd_exit, CMD_RECEIVE },
	{ "fi", "file", mx_cmd_file, CMD_RECEIVE },
	{ "fold", "folder", mx_cmd_file, CMD_RECEIVE },
	{ "folders", "folders", mx_cmd_folders, CMD_RECEIVE },
	{ "fo", "followup", mx_cmd_followup, CMD_NO_STARTUP },
	{ "F", "Followup", mx_cmd_followup, CMD_NO_STARTUP },
	{ "f", "from", mx_cmd_from, CMD_RECEIVE },
	{ "g", "group", cmd_alias, 0 },
	{ "h", "headers", mx_cmd_headers, CMD_RECEIVE },
	{ "hel", "help", mx_cmd_help, 0 },
	{ "?", "?", mx_cmd_help, 0 },
	{ "ho", "hold", mx_cmd_hold, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "pre", "preserve", mx_cmd_hold, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "i", "if", cmd_if, 0 },
	{ "ig", "ignore", cmd_discard, 0 },
	{ "l", "list", mx_cmd_list, 0 },
	{ "m", "mail", mx_cmd_mail, CMD_NO_STARTUP },
	{ "mb", "mbox", mx_cmd_mbox, CMD_RECEIVE },
	{ "n", "next", mx_cmd_next, CMD_RECEIVE },
	{ "pi", "pipe", mx_cmd_pipe, CMD_RECEIVE },
	{ "|", "|", mx_cmd_pipe, CMD_RECEIVE },
	{ "P", "Print", mx_cmd_print, CMD_RECEIVE },
	{ "T", "Type", mx_cmd_print, CMD_RECEIVE },
	{ "p", "print", mx_cmd_print, CMD_RECEIVE },
	{ "t", "type", mx_cmd_print, CMD_RECEIVE },
	{ "q", "quit", mx_cmd_quit, CMD_RECEIVE },
	{ "r", "reply", mx_cmd_reply, CMD_NO_STARTUP },
	{ "r", "respond", mx_cmd_reply, CMD_NO_STARTUP },
	{ "R", "Reply", mx_cmd_reply, CMD_NO_STARTUP },
	{ "R", "Respond", mx_cmd_reply, CMD_NO_STARTUP },
	{ "ret", "retain", cmd_retain, 0 },
	{ "s", "save", mx_cmd_save, CMD_RECEIVE },
	{ "S", "Save", mx_cmd_save, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "se", "set", cmd_set, 0 },
	{ "sh", "shell", mx_cmd_shell, CMD_NO_STARTUP },
	{ "si", "size", mx_cmd_size, CMD_RECEIVE },
	{ "so", "source", cmd_source, 0 },
	{ "to", "top", mx_cmd_top, CMD_RECEIVE },
	{ "tou", "touch", mx_cmd_touch, CMD_RECEIVE },
	{ "una", "unalias", cmd_unalias, 0 },
	{ "u", "undelete", mx_cmd_undelete, CMD_RECEIVE },
	{ "uns", "unset", cmd_unset, 0 },
	{ "v", "visual", mx_cmd_edit, CMD_RECEIVE | CMD_NO_STARTUP },
	{ "w", "write", mx_cmd_write, CMD_RECEIVE },
	{ "z", "z", mx_cmd_scroll, CMD_RECEIVE },
	{ "!", "!", mx_cmd_shell_command, CMD_NO_STARTUP },
	{ "#", "#", cmd_comment, 0 },
	{ "=", "=", mx_cmd_number, CMD_RECEIVE }
};

/*
 * Whether the program runs in Receive Mode.
 *
 * It is set once, by main, before any command is read; if r and if s test it.
 */
int mx_receive_mode;

/*
 * Whether each open if is running its commands.
 *
 * An if runs only if every if around it runs and its own condition holds (or
 * its else branch is the one taken).  Entry n belongs to the n+1st open if.
 */
static int if_running[MX_IF_DEPTH];

/* The condition each open if was given, so that else can take the other branch. */
static int if_condition[MX_IF_DEPTH];

/* Whether each open if has had its else, so that a second else is refused. */
static int if_else_seen[MX_IF_DEPTH];

/* How many ifs are open. */
static int if_depth;

/*
 * How many ifs were open when the file being read began.
 *
 * An else or endif may not close an if that a file around this one opened.
 */
static int if_floor;

/* How many files are being read by source at this moment. */
static int source_depth;

/* Whether the command being run came from a start-up file, which cannot use some commands. */
static int in_startup;

/* Whether quit or exit has been asked for, and whether it was quit (which saves). */
static int quit_pending;
static int quit_save;

static int find_command(const char *word);
static int running_now(void);
static int scan_word(const char **cursor, struct mx_buf *word, int mode);
static int split_with_mode(const char *text, struct mx_list *out, int mode);
static int read_logical_line(FILE *stream, struct mx_buf *line);
static size_t blank_run(const char *text);
static size_t letter_run(const char *text);
static size_t token_run(const char *text);

/*
 * Runs one command line.
 *
 * An empty line gives 0 and does nothing.  A line with a command gives what
 * the command gives: 0 for success and 1 for an error, after a diagnostic.
 * In Receive Mode a line that begins with something other than a word, such
 * as a message number, is the next command with that argument.  startup says
 * the line came from a start-up file.
 */
int
mx_command_line(
	const char *line,
	int startup)
{
	char word[MX_WORD_MAX + 1];
	const char *arguments;
	size_t index;
	size_t length;
	int found;
	int status;
	int was_startup;
	int running;
	int special;
	int is_word;

	/* Skips the blanks the line begins with; a line of blanks is empty. */
	index = blank_run(line);

	/* Does nothing for an empty line. */
	if (line[index] == '\0')
		return 0;

	/* Finds the command word: one special character, or a run of letters, or else the first blank-free token. */
	special = 0;
	if (line[index] == '!' || line[index] == '|' || line[index] == '#' || line[index] == '=' || line[index] == '?')
		special = 1;

	/* Counts the letters that begin the line. */
	length = letter_run(line + index);
	is_word = (length > 0);
	if (special) {
		length = 1;
		is_word = 1;
	} else if (!is_word) {
		length = token_run(line + index);
	}

	/* Takes the word and the arguments, which are what is left after the blanks that follow the word. */
	if (length > MX_WORD_MAX)
		length = MX_WORD_MAX;

	/* Copies the word. */
	memcpy(word, line + index, length);
	word[length] = '\0';
	arguments = line + index + length;
	arguments += blank_run(arguments);

	/* Finds the command. */
	found = -1;
	if (is_word)
		found = find_command(word);

	/* In Receive Mode, a line that begins with something other than a word is a message list for next. */
	if (!is_word && mx_receive_mode && !startup) {
		found = find_command("next");
		arguments = line + index;
	}

	/* Skips a command inside an if that is not running, except the commands that end or switch it. */
	running = running_now();
	if (!running) {
		if (found < 0)
			return 0;

		/* The commands that change the state of the ifs are run whatever the state. */
		if (commands[found].run != cmd_if && commands[found].run != cmd_else && commands[found].run != cmd_endif)
			return 0;
	}

	/* Refuses a word that is no command. */
	if (found < 0) {
		fprintf(stderr, "Unknown command: \"%s\"\n", word);
		return 1;
	}

	/* Refuses a command a start-up file cannot use. */
	if (startup && (commands[found].flags & CMD_NO_STARTUP) != 0) {
		fprintf(stderr, "mailx: %s: not valid in a start-up file\n", word);
		return 1;
	}

	/* Refuses a command that works on messages when there is no mailbox. */
	if (!mx_receive_mode && (commands[found].flags & CMD_RECEIVE) != 0) {
		fprintf(stderr, "mailx: %s: no messages\n", word);
		return 1;
	}

	/* Runs the command, remembering whether it came from a start-up file for source. */
	was_startup = in_startup;
	in_startup = startup;
	status = commands[found].run(arguments, word);
	in_startup = was_startup;

	/* Reports what the command gave. */
	return status;
}

/*
 * Runs the commands of a file.
 *
 * The file is read a line at a time, a backslash at the end of a line
 * joining it to the next.  After an error in a line, the rest of the file is
 * ignored.  A file that does not exist is no error when missing_ok is set.
 * Gives 0, or 1 after a diagnostic.
 */
int
mx_source(
	const char *path,
	int startup,
	int missing_ok)
{
	struct mx_buf line;
	FILE *stream;
	int saved_floor;
	int more;
	int status;
	int error;

	/* Refuses to read files nested more deeply than allowed. */
	if (source_depth >= MX_SOURCE_DEPTH) {
		fprintf(stderr, "mailx: %s: source files nested too deeply\n", path);
		return 1;
	}

	/* Opens the file. */
	stream = fopen(path, "r");
	if (stream == NULL) {
		if (missing_ok && (errno == ENOENT || errno == ENOTDIR))
			return 0;

		/* Reports a file that cannot be read for another reason. */
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));
		return 1;
	}

	/* Notes where this file's ifs start, and that one more file is being read. */
	saved_floor = if_floor;
	if_floor = if_depth;
	source_depth++;
	line.data = NULL;
	line.length = 0;
	line.capacity = 0;
	mx_buf_reset(&line);

	/* Runs the lines up to the end of the file or the first error. */
	error = 0;
	more = read_logical_line(stream, &line);
	while (more && !error) {
		status = mx_command_line(line.data, startup);
		if (status != 0)
			error = 1;

		/* Goes on to the next line unless a command asked to leave. */
		more = 0;
		if (!error)
			more = read_logical_line(stream, &line);
	}

	/* Refuses an if that the file left open. */
	if (if_depth > if_floor) {
		fprintf(stderr, "mailx: %s: missing endif\n", path);
		if_depth = if_floor;
		error = 1;
	}

	/* Closes the file and gives back what was taken. */
	mx_buf_free(&line);
	fclose(stream);
	source_depth--;
	if_floor = saved_floor;

	/* Reports an error. */
	if (error)
		return 1;

	/* Succeeded: every line ran. */
	return 0;
}

/*
 * Reads the system start-up file, unless told not to, and then the user's.
 *
 * The user's file is the one MAILRC names, or .mailrc in the home directory.
 * Neither has to exist.
 */
void
mx_startup(
	int no_system_rc)
{
	const char *named;
	char *path;

	/* Reads the system start-up file. */
	if (!no_system_rc)
		mx_source(MAILX_SYSTEM_RC, 1, 1);

	/* Finds the user's start-up file. */
	named = getenv("MAILRC");
	path = NULL;
	if (named != NULL && named[0] != '\0')
		path = mx_strdup(named);
	else
		path = mx_home_path(".mailrc");

	/* Reads it if there is one to read. */
	if (path != NULL) {
		mx_source(path, 1, 1);
		free(path);
	}
}

/*
 * Splits command arguments by the quoting rules.
 *
 * Blanks separate the arguments.  An argument that begins and ends with the
 * same quote, a double or a single one, is taken as it is, blanks and
 * backslashes included.  Outside of quotes a backslash is dropped and the
 * character after it is taken as it is.  Gives 0, or -1 after a diagnostic
 * when a quote is never closed.
 */
int
mx_split_arguments(
	const char *text,
	struct mx_list *out)
{
	int status;

	/* Splits the text with the plain rules. */
	status = split_with_mode(text, out, 0);
	if (status != 0)
		return -1;

	/* Succeeded: the arguments are in the list. */
	return 0;
}

/*
 * Tells whether quit or exit was asked for.
 */
int
mx_quit_pending(void)
{
	/* Reports the request. */
	return quit_pending;
}

/*
 * Tells whether the request to end was a quit, which saves the mailbox, and
 * not an exit.
 */
int
mx_quit_saves(void)
{
	/* Reports the kind of request. */
	return quit_save;
}

/*
 * Asks for the end of the program.
 *
 * save is 1 for quit, which moves and deletes messages as the rules say, and
 * 0 for exit, which leaves the mailbox as it was.
 */
void
mx_request_quit(
	int save)
{
	/* Notes the request for the loop that reads commands. */
	quit_pending = 1;
	quit_save = save;
}

/* Finds the command a word stands for; gives its row, or -1. */
static int
find_command(
	const char *word)
{
	size_t index;
	size_t length;
	size_t abbreviation_length;
	size_t full_length;
	int different;

	/* Compares the word with the rows in order. */
	length = strlen(word);
	for (index = 0;
	     index < sizeof(commands) / sizeof(commands[0]);
	     index++) {
		abbreviation_length = strlen(commands[index].abbreviation);
		full_length = strlen(commands[index].full);

		/* The word has to begin with the abbreviation and not be longer than the full word. */
		if (length < abbreviation_length || length > full_length)
			continue;

		/* The word has to begin with the abbreviation. */
		different = strncmp(word, commands[index].abbreviation, abbreviation_length);
		if (different != 0)
			continue;

		/* The word has to be the start of the full command word. */
		different = strncmp(word, commands[index].full, length);
		if (different != 0)
			continue;

		/* Succeeded: the first row that fits is the command. */
		return (int)index;
	}

	/* No command fits the word. */
	return -1;
}

/* Tells whether the commands in the innermost open if are to be run. */
static int
running_now(void)
{
	/* Outside of every if, everything runs. */
	if (if_depth == 0)
		return 1;

	/* Inside an if, its state tells. */
	return if_running[if_depth - 1];
}

/*
 * Reads one argument from a string and moves the cursor to the blank after it.
 *
 * Gives 0, or -1 after a diagnostic for a quote that is not closed.
 */
static int
scan_word(
	const char **cursor,
	struct mx_buf *word,
	int mode)
{
	const char *text;
	const char *close;
	const char *quote_end;
	const char *any_close;
	size_t index;
	int at_start;
	int seen_equal;
	int blank;
	char quote;

	/* Starts with an empty argument at a place where a quote may open. */
	text = *cursor;
	mx_buf_reset(word);
	at_start = 1;
	seen_equal = 0;
	index = 0;

	/* Reads characters up to the next blank. */
	for (;;) {
		blank = (text[index] == ' ' || text[index] == '\t');
		if (text[index] == '\0' || blank)
			break;

		/* Takes a quote that opens at the start of the argument and is closed at its end. */
		if (at_start && (text[index] == '"' || text[index] == '\'')) {
			quote = text[index];
			any_close = strchr(text + index + 1, quote);

			/* A quote that has no other quote after it can never be closed. */
			if (any_close == NULL) {
				fprintf(stderr, "mailx: unmatched quote\n");
				return -1;
			}

			/* Finds a closing quote that ends the argument. */
			close = any_close;
			quote_end = NULL;
			while (close != NULL && quote_end == NULL) {
				if (close[1] == '\0' || close[1] == ' ' || close[1] == '\t')
					quote_end = close;
				else
					close = strchr(close + 1, quote);
			}

			/* Takes what is inside the quotes as it is. */
			if (quote_end != NULL) {
				mx_buf_add(word, text + index + 1, (size_t)(quote_end - (text + index + 1)));
				index = (size_t)(quote_end - text) + 1;
				at_start = 0;
				continue;
			}
		}

		/* Drops a backslash and takes the character after it as it is. */
		if (text[index] == '\\') {
			if (at_start && (mode & SCAN_KEEP_BACKSLASH) != 0)
				mx_buf_add(word, "\\", 1);

			/* A backslash at the end of the string is dropped alone. */
			if (text[index + 1] == '\0') {
				index++;
				continue;
			}

			/* Takes the character after the backslash. */
			mx_buf_add(word, text + index + 1, 1);
			index += 2;
			at_start = 0;
			continue;
		}

		/* Takes any other character; in assignments the first equal sign opens a value. */
		mx_buf_add(word, text + index, 1);
		at_start = 0;
		if (text[index] == '=' && !seen_equal && (mode & SCAN_ASSIGNMENT) != 0)
			at_start = 1;

		/* Notes that the equal sign has been seen. */
		if (text[index] == '=')
			seen_equal = 1;

		/* Goes on to the next character. */
		index++;
	}

	/* Moves the cursor past the argument. */
	*cursor = text + index;

	/* Succeeded: the argument is in the buffer. */
	return 0;
}

/* Splits a string into arguments by the rules of the given mode; gives 0, or -1 after a diagnostic. */
static int
split_with_mode(
	const char *text,
	struct mx_list *out,
	int mode)
{
	struct mx_buf word;
	const char *cursor;
	int status;

	/* Starts at the beginning of the text with no argument. */
	cursor = text;
	word.data = NULL;
	word.length = 0;
	word.capacity = 0;
	mx_buf_reset(&word);

	/* Reads an argument at a time. */
	for (;;) {
		cursor += blank_run(cursor);

		/* Stops at the end of the text. */
		if (cursor[0] == '\0')
			break;

		/* Reads the argument and keeps it. */
		status = scan_word(&cursor, &word, mode);
		if (status != 0) {
			mx_buf_free(&word);
			return -1;
		}

		/* Keeps the argument. */
		mx_list_add(out, word.data);
	}

	/* Succeeded: every argument is in the list. */
	mx_buf_free(&word);
	return 0;
}

/*
 * Reads one command line from a file.
 *
 * A backslash at the end of a line is dropped and the next line is joined on.
 * Gives 1 with the line, or 0 at the end of the file.
 */
static int
read_logical_line(
	FILE *stream,
	struct mx_buf *line)
{
	char *buffer;
	size_t capacity;
	ssize_t got;
	size_t length;
	size_t slashes;
	int joined;

	/* Starts with an empty line. */
	mx_buf_reset(line);
	buffer = NULL;
	capacity = 0;
	joined = 0;

	/* Reads physical lines until one does not end in a backslash. */
	for (;;) {
		got = getline(&buffer, &capacity, stream);
		if (got < 0)
			break;

		/* Takes away the end of the line. */
		length = (size_t)got;
		if (length > 0 && buffer[length - 1] == '\n')
			length--;

		/* Takes away a carriage return before the newline. */
		if (length > 0 && buffer[length - 1] == '\r')
			length--;

		/* Counts the backslashes that end the line; an odd number joins it to the next. */
		slashes = 0;
		while (slashes < length && buffer[length - 1 - slashes] == '\\')
			slashes++;

		/* A line that is not joined is the last of the command. */
		if (slashes % 2 == 0) {
			mx_buf_add(line, buffer, length);
			free(buffer);
			return 1;
		}

		/* Joins the next line on, without the backslash. */
		mx_buf_add(line, buffer, length - 1);
		joined = 1;
	}

	/* Ends at the end of the file; text that was being joined is still a command. */
	free(buffer);
	if (joined)
		return 1;

	/* The file has no more lines. */
	return 0;
}

/* Counts the blanks and tabs at the start of a string. */
static size_t
blank_run(
	const char *text)
{
	size_t count;

	/* Counts up to the first character that is not a blank. */
	count = 0;
	while (text[count] == ' ' || text[count] == '\t')
		count++;

	/* Reports the count. */
	return count;
}

/* Counts the ASCII letters at the start of a string. */
static size_t
letter_run(
	const char *text)
{
	size_t count;

	/* Counts up to the first character that is not a letter. */
	count = 0;
	while ((text[count] >= 'a' && text[count] <= 'z') || (text[count] >= 'A' && text[count] <= 'Z'))
		count++;

	/* Reports the count. */
	return count;
}

/* Counts the characters at the start of a string up to the first blank. */
static size_t
token_run(
	const char *text)
{
	size_t count;

	/* Counts up to the first blank or the end. */
	count = 0;
	while (text[count] != '\0' && text[count] != ' ' && text[count] != '\t')
		count++;

	/* Reports the count. */
	return count;
}

/* Declares an alias or lists them: alias [name [address...]]. */
static int
cmd_alias(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	struct mx_list members;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments, keeping a backslash that begins one. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = split_with_mode(arguments, &words, SCAN_KEEP_BACKSLASH);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Without arguments, lists every alias. */
	if (words.count == 0) {
		mx_alias_list(stdout, NULL);
		mx_list_free(&words);
		return 0;
	}

	/* With the name alone, lists that alias. */
	if (words.count == 1) {
		status = mx_alias_list(stdout, words.item[0]);
		if (status != 0)
			fprintf(stderr, "mailx: %s: no such alias\n", words.item[0]);

		/* Gives back the words. */
		mx_list_free(&words);
		return status;
	}

	/* With addresses, adds them to the alias. */
	members.item = NULL;
	members.count = 0;
	members.capacity = 0;
	for (index = 1;
	     index < words.count;
	     index++)
		mx_list_add(&members, words.item[index]);

	/* Declares the alias with its members. */
	mx_alias_add(words.item[0], &members);
	mx_list_free(&members);
	mx_list_free(&words);

	/* Succeeded: the alias holds the addresses. */
	return 0;
}

/* Declares alternate addresses or lists them: alternates [name...]. */
static int
cmd_alternates(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Without arguments, lists the alternates. */
	if (words.count == 0)
		mx_alternates_list(stdout);

	/* With arguments, adds them. */
	for (index = 0;
	     index < words.count;
	     index++)
		mx_alternate_add(words.item[index]);

	/* Gives back the words. */
	mx_list_free(&words);

	/* Succeeded: the alternates are as asked. */
	return 0;
}

/* Changes the current directory: cd [directory]. */
static int
cmd_cd(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	const char *target;
	char *path;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Chooses the directory: the one given, or the home directory. */
	target = NULL;
	if (words.count > 0)
		target = words.item[0];
	else
		target = getenv("HOME");

	/* Refuses a command with no directory to go to. */
	if (target == NULL || target[0] == '\0') {
		fprintf(stderr, "mailx: cd: no directory\n");
		mx_list_free(&words);
		return 1;
	}

	/* Turns the name into a path and goes there. */
	path = mx_expand_file(target);
	if (path == NULL) {
		mx_list_free(&words);
		return 1;
	}

	/* Goes to the directory. */
	status = chdir(path);
	if (status != 0)
		fprintf(stderr, "mailx: %s: %s\n", path, strerror(errno));

	/* Gives back the path and the words. */
	free(path);
	mx_list_free(&words);

	/* Reports whether the directory was changed. */
	if (status != 0)
		return 1;

	/* Succeeded: the current directory is the one asked for. */
	return 0;
}

/* Suppresses header fields or lists the suppressed ones: discard [field-name...]. */
static int
cmd_discard(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Without arguments, lists the suppressed fields. */
	if (words.count == 0)
		mx_field_list(stdout, 0);

	/* With arguments, suppresses them. */
	for (index = 0;
	     index < words.count;
	     index++)
		mx_field_ignore(words.item[index]);

	/* Gives back the words. */
	mx_list_free(&words);

	/* Succeeded: the fields are suppressed as asked. */
	return 0;
}

/* Writes its arguments: echo string... */
static int
cmd_echo(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Writes the words, a blank between them and a newline at the end. */
	for (index = 0;
	     index < words.count;
	     index++) {
		if (index > 0)
			fputc(' ', stdout);

		/* Writes one word. */
		fputs(words.item[index], stdout);
	}

	/* Ends the line. */
	fputc('\n', stdout);
	mx_list_free(&words);

	/* Succeeded: the words are written. */
	return 0;
}

/* Switches an if to its other branch: else. */
static int
cmd_else(
	const char *arguments,
	const char *name)
{
	int parent;

	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Refuses an else with no if in this file. */
	if (if_depth <= if_floor) {
		fprintf(stderr, "mailx: else: no matching if\n");
		return 1;
	}

	/* Refuses a second else for one if. */
	if (if_else_seen[if_depth - 1]) {
		fprintf(stderr, "mailx: else: more than one else\n");
		return 1;
	}

	/* Takes the other branch, which runs only if the ifs around it run. */
	parent = 1;
	if (if_depth > 1)
		parent = if_running[if_depth - 2];

	/* Notes that the if has had its else, and which branch runs. */
	if_else_seen[if_depth - 1] = 1;
	if_running[if_depth - 1] = parent && !if_condition[if_depth - 1];

	/* Succeeded: the other branch is now the one that is taken. */
	return 0;
}

/* Closes an if: endif. */
static int
cmd_endif(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Refuses an endif with no if in this file. */
	if (if_depth <= if_floor) {
		fprintf(stderr, "mailx: endif: no matching if\n");
		return 1;
	}

	/* Closes the innermost if. */
	if_depth--;

	/* Succeeded: the if is closed. */
	return 0;
}

/* Opens an if that runs its commands in Send Mode (s) or in Receive Mode (r): if s|r. */
static int
cmd_if(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	int parent;
	int condition;
	int status;
	int error;
	int send_mode;
	int receive_mode;

	UNUSED_PARAMETER(name);

	/* Refuses an if nested more deeply than allowed. */
	if (if_depth >= MX_IF_DEPTH) {
		fprintf(stderr, "mailx: if: nested too deeply\n");
		return 1;
	}

	/* Reads the condition, unless the ifs around this one are not running and it does not matter. */
	parent = running_now();
	condition = 0;
	error = 0;
	if (parent) {
		words.item = NULL;
		words.count = 0;
		words.capacity = 0;
		status = mx_split_arguments(arguments, &words);
		if (status != 0 || words.count != 1) {
			error = 1;
		} else {
			send_mode = strcmp(words.item[0], "s");
			receive_mode = strcmp(words.item[0], "r");
			if (send_mode == 0)
				condition = !mx_receive_mode;
			else if (receive_mode == 0)
				condition = mx_receive_mode;
			else
				error = 1;
		}

		/* Gives back the words and reports what was wrong. */
		mx_list_free(&words);
		if (error)
			fprintf(stderr, "mailx: if: s or r expected\n");
	}

	/* Opens the if; one with a wrong condition runs nothing so that its else and endif still pair up. */
	if_condition[if_depth] = condition;
	if_else_seen[if_depth] = 0;
	if_running[if_depth] = parent && condition && !error;
	if_depth++;

	/* Reports a condition that could not be read. */
	if (error)
		return 1;

	/* Succeeded: the if is open. */
	return 0;
}

/* Keeps only the named header fields, or lists them: retain [field-name...]. */
static int
cmd_retain(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Without arguments, lists the retained fields. */
	if (words.count == 0)
		mx_field_list(stdout, 1);

	/* With arguments, retains them. */
	for (index = 0;
	     index < words.count;
	     index++)
		mx_field_retain(words.item[index]);

	/* Gives back the words. */
	mx_list_free(&words);

	/* Succeeded: the fields are retained as asked. */
	return 0;
}

/* Sets variables, or lists them: set [name[=[string]]...] [noname...]. */
static int
cmd_set(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	const char *word;
	const char *equal;
	char *variable;
	size_t index;
	size_t length;
	int status;
	int error;
	int negated;
	int different;

	UNUSED_PARAMETER(name);

	/* Splits the arguments; a value may be quoted. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = split_with_mode(arguments, &words, SCAN_ASSIGNMENT);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Without arguments, lists the variables. */
	if (words.count == 0) {
		mx_var_list(stdout);
		mx_list_free(&words);
		return 0;
	}

	/* Handles each argument: name, name=value, or noname. */
	error = 0;
	for (index = 0;
	     index < words.count;
	     index++) {
		word = words.item[index];
		equal = strchr(word, '=');
		length = strlen(word);
		if (equal != NULL)
			length = (size_t)(equal - word);

		/* A bare word that begins with no, and has more after it, unsets the variable. */
		negated = 0;
		if (equal == NULL && length > 2) {
			different = strncmp(word, "no", 2);
			if (different == 0)
				negated = 1;
		}

		/* Refuses the internal marks, which begin with a period. */
		if (word[0] == '.' || (negated && word[2] == '.')) {
			fprintf(stderr, "mailx: %s: invalid variable name\n", word);
			error = 1;
			continue;
		}

		/* name=value sets a string, with the equal sign cut off. */
		if (equal != NULL) {
			variable = mx_alloc(length + 1);
			memcpy(variable, word, length);
			variable[length] = '\0';
			status = mx_var_set(variable, equal + 1);
			free(variable);
			if (status != 0)
				error = 1;

			continue;
		}

		/* noname unsets the variable. */
		if (negated) {
			mx_var_unset(word + 2);
			continue;
		}

		/* A bare name sets a Boolean. */
		status = mx_var_set(word, NULL);
		if (status != 0)
			error = 1;
	}

	/* Gives back the words. */
	mx_list_free(&words);

	/* Reports whether any argument was refused. */
	if (error)
		return 1;

	/* Succeeded: the variables are as asked. */
	return 0;
}

/* Runs the commands of a file: source file. */
static int
cmd_source(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	char *path;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments; there must be one file. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0 || words.count != 1) {
		fprintf(stderr, "mailx: source: one file name expected\n");
		mx_list_free(&words);
		return 1;
	}

	/* Turns the name into a path. */
	path = mx_expand_file(words.item[0]);
	mx_list_free(&words);
	if (path == NULL)
		return 1;

	/* Runs the file as the file around it is run. */
	status = mx_source(path, in_startup, 0);
	free(path);

	/* Reports how the file went. */
	if (status != 0)
		return 1;

	/* Succeeded: the whole file ran. */
	return 0;
}

/* Removes aliases: unalias name... */
static int
cmd_unalias(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Removes each alias named. */
	for (index = 0;
	     index < words.count;
	     index++)
		mx_alias_remove(words.item[index]);

	/* Gives back the words. */
	mx_list_free(&words);

	/* Succeeded: the aliases are gone. */
	return 0;
}

/* Erases variables: unset name... */
static int
cmd_unset(
	const char *arguments,
	const char *name)
{
	struct mx_list words;
	size_t index;
	int status;
	int error;

	UNUSED_PARAMETER(name);

	/* Splits the arguments. */
	words.item = NULL;
	words.count = 0;
	words.capacity = 0;
	status = mx_split_arguments(arguments, &words);
	if (status != 0) {
		mx_list_free(&words);
		return 1;
	}

	/* Erases each variable named, refusing the internal marks. */
	error = 0;
	for (index = 0;
	     index < words.count;
	     index++) {
		if (words.item[index][0] == '.') {
			fprintf(stderr, "mailx: %s: invalid variable name\n", words.item[index]);
			error = 1;
			continue;
		}

		/* Erases the variable. */
		mx_var_unset(words.item[index]);
	}

	/* Gives back the words. */
	mx_list_free(&words);

	/* Reports whether any name was refused. */
	if (error)
		return 1;

	/* Succeeded: the variables are erased. */
	return 0;
}

/* Does nothing, for a line that is only a comment: # comment. */
static int
cmd_comment(
	const char *arguments,
	const char *name)
{
	UNUSED_PARAMETER(arguments);
	UNUSED_PARAMETER(name);

	/* Succeeded: a comment asks for nothing. */
	return 0;
}

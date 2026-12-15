/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a line of ex commands: the table of commands, the pieces of a
 * command line (addresses, name, bang, buffer, count, flags, the bar that
 * separates commands) and the running of each command.
 */

#include "userland/base/vi/vi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The fewest and the most letters a command name has in the table. */
#define EX_NAME_LIMIT 16U

/*
 * The commands, in the order a typed abbreviation is looked up.
 *
 * Each entry gives the full name, how many letters of it are enough, what
 * the command accepts and its handler.  The order matters where one
 * abbreviation is the start of several names: the first entry whose name
 * the typed letters begin wins, so a shorter command comes before a longer
 * one it prefixes (read before recover, undo before unmap).
 */
static const struct ex_definition ex_commands[] = {
	{ "append", 1, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS | EX_FLAG_BANG, ex_cmd_append },
	{ "args", 2, EX_FLAG_NO_ADDRESS, ex_cmd_args },
	{ "abbreviate", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_abbreviate },
	{ "change", 1, EX_FLAG_BANG | EX_FLAG_COUNT, ex_cmd_change },
	{ "chdir", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_chdir },
	{ "cd", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_chdir },
	{ "copy", 2, EX_FLAG_MODIFY, ex_cmd_copy },
	{ "delete", 1, EX_FLAG_BUFFER | EX_FLAG_COUNT | EX_FLAG_PRINT | EX_FLAG_MODIFY, ex_cmd_delete },
	{ "edit", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_edit },
	{ "ex", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_edit },
	{ "file", 1, EX_FLAG_NO_ADDRESS, ex_cmd_file },
	{ "global", 1, EX_FLAG_DEFAULT_ALL | EX_FLAG_BANG | EX_FLAG_WHOLE_LINE, ex_cmd_global },
	{ "insert", 1, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS | EX_FLAG_BANG, ex_cmd_insert },
	{ "join", 1, EX_FLAG_BANG | EX_FLAG_COUNT | EX_FLAG_PRINT | EX_FLAG_MODIFY, ex_cmd_join },
	{ "k", 1, EX_FLAG_ONE_ADDRESS, ex_cmd_mark },
	{ "list", 1, EX_FLAG_COUNT | EX_FLAG_PRINT, ex_cmd_list },
	{ "move", 1, EX_FLAG_MODIFY, ex_cmd_move },
	{ "mark", 2, EX_FLAG_ONE_ADDRESS, ex_cmd_mark },
	{ "map", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG | EX_FLAG_WHOLE_LINE, ex_cmd_map },
	{ "next", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_next },
	{ "number", 2, EX_FLAG_COUNT | EX_FLAG_PRINT, ex_cmd_number },
	{ "open", 1, EX_FLAG_ONE_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_open },
	{ "print", 1, EX_FLAG_COUNT | EX_FLAG_PRINT, ex_cmd_print },
	{ "put", 2, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS | EX_FLAG_BANG | EX_FLAG_BUFFER | EX_FLAG_PRINT | EX_FLAG_MODIFY, ex_cmd_put },
	{ "preserve", 3, EX_FLAG_NO_ADDRESS, ex_cmd_preserve },
	{ "quit", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_quit },
	{ "read", 1, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS, ex_cmd_read },
	{ "recover", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_recover },
	{ "rewind", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_rewind },
	{ "set", 2, EX_FLAG_NO_ADDRESS, ex_cmd_set },
	{ "shell", 2, EX_FLAG_NO_ADDRESS, ex_cmd_shell },
	{ "source", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_source },
	{ "stop", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_suspend },
	{ "suspend", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_suspend },
	{ "substitute", 1, EX_FLAG_SPECIAL | EX_FLAG_MODIFY, ex_cmd_substitute },
	{ "t", 1, EX_FLAG_MODIFY, ex_cmd_copy },
	{ "tag", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_tag },
	{ "undo", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_MODIFY, ex_cmd_undo },
	{ "unabbreviate", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_unabbreviate },
	{ "unmap", 3, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG | EX_FLAG_WHOLE_LINE, ex_cmd_unmap },
	{ "v", 1, EX_FLAG_DEFAULT_ALL | EX_FLAG_WHOLE_LINE, ex_cmd_vglobal },
	{ "version", 2, EX_FLAG_NO_ADDRESS, ex_cmd_version },
	{ "visual", 2, EX_FLAG_NO_ADDRESS | EX_FLAG_BANG, ex_cmd_visual },
	{ "write", 1, EX_FLAG_DEFAULT_ALL | EX_FLAG_BANG, ex_cmd_write },
	{ "wq", 2, EX_FLAG_DEFAULT_ALL | EX_FLAG_BANG, ex_cmd_wq },
	{ "xit", 1, EX_FLAG_DEFAULT_ALL | EX_FLAG_BANG, ex_cmd_xit },
	{ "yank", 1, EX_FLAG_BUFFER | EX_FLAG_COUNT, ex_cmd_yank },
	{ "z", 1, EX_FLAG_ONE_ADDRESS, ex_cmd_z },
	{ "!", 1, EX_FLAG_WHOLE_LINE, ex_cmd_bang },
	{ "#", 1, EX_FLAG_COUNT | EX_FLAG_PRINT, ex_cmd_number },
	{ "&", 1, EX_FLAG_SPECIAL | EX_FLAG_MODIFY, ex_cmd_ampersand },
	{ "*", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_execute_buffer },
	{ "<", 1, EX_FLAG_REPEAT | EX_FLAG_COUNT | EX_FLAG_PRINT | EX_FLAG_MODIFY, ex_cmd_shift },
	{ "=", 1, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS | EX_FLAG_DEFAULT_LAST | EX_FLAG_PRINT, ex_cmd_equals },
	{ ">", 1, EX_FLAG_REPEAT | EX_FLAG_COUNT | EX_FLAG_PRINT | EX_FLAG_MODIFY, ex_cmd_shift },
	{ "@", 1, EX_FLAG_NO_ADDRESS | EX_FLAG_WHOLE_LINE, ex_cmd_execute_buffer },
	{ "~", 1, EX_FLAG_SPECIAL | EX_FLAG_MODIFY, ex_cmd_tilde },
	{ "\004", 1, EX_FLAG_ONE_ADDRESS, ex_cmd_scroll }
};

/*
 * The command a line with only an address stands for: go to that line.
 */
static const struct ex_definition ex_goto_definition = {
	"", 0, EX_FLAG_ADDRESS_ZERO | EX_FLAG_ONE_ADDRESS, ex_cmd_goto
};

static int run_command(struct vi_editor *editor, const char **text, int depth, int *more);
static const char *read_name(const char *text, size_t *length);
static int split_argument(const char *text, int whole_line, char **argument, const char **end);
static void read_modifiers(struct ex_command *command, const struct ex_definition *definition);
static int resolve_addresses(struct vi_editor *editor, struct ex_command *command, const struct ex_definition *definition);
static void skip_blanks(const char **text);
static int is_letter(char byte);

/*
 * Runs a line of ex commands, which may hold several separated by bars
 * and, inside a global command, several lines.
 *
 * depth is 0 for a line typed by the user and more inside a global
 * command.  Returns 0, or -1 when a command failed (the failure was
 * reported when it happened); the commands after a failed one do not run.
 */
int
ex_execute(
	struct vi_editor *editor,
	const char *line,
	int depth)
{
	const char *position;
	const char **old_feed;
	int more;
	int error;

	/* Notes where the lines of an append come from while this text runs. */
	position = line;
	old_feed = editor->feed;
	if (depth > 0 || strchr(line, '\n') != NULL) {
		editor->feed = &position;
	}

	/* Runs the commands one after another until the text ends or one fails. */
	editor->ex_failed = 0;
	more = 1;
	while (more) {
		error = run_command(editor, &position, depth, &more);
		if (error != 0) {
			break;
		}
		if (editor->quit || editor->ex_visual) {
			break;
		}
	}

	/* The text that was run is gone; the lines of an append come from the input again. */
	editor->feed = old_feed;

	/* Reports whether a command failed. */
	if (editor->ex_failed) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Finds the command a typed name stands for.
 *
 * The name is a prefix of a command's full name that is at least as long
 * as the command's shortest abbreviation.  Returns NULL for a name no
 * command has.
 */
const struct ex_definition *
ex_find_definition(
	const char *name,
	size_t length)
{
	const struct ex_definition *definition;
	size_t index;
	size_t count;
	size_t full_length;
	int compare;

	/* Looks at each command in the order of the table. */
	count = sizeof(ex_commands) / sizeof(ex_commands[0]);
	for (index = 0; index < count; index++) {
		definition = &ex_commands[index];
		full_length = strlen(definition->name);

		/* The typed name must be long enough and not longer than the command's name. */
		if (length < definition->shortest) {
			continue;
		}
		if (length > full_length) {
			continue;
		}

		/* The typed letters must start the name. */
		compare = strncmp(name, definition->name, length);
		if (compare != 0) {
			continue;
		}

		/* The command. */
		return definition;
	}

	/* No command has the name. */
	return NULL;
}

/*
 * Reads and runs one command from the text, moving the text past it and
 * past the bar or newline that ends it.
 *
 * more is set when another command may follow in the text.  Returns 0, or
 * -1 after a failure was reported.
 */
static int
run_command(
	struct vi_editor *editor,
	const char **text,
	int depth,
	int *more)
{
	struct ex_command command;
	const struct ex_definition *definition;
	const char *position;
	const char *end;
	const char *name;
	size_t name_length;
	size_t consumed;
	const char *resume;
	size_t current;
	size_t line_count;
	int error;
	int status;
	int interrupted;

	/* Starts with a command that has nothing in it. */
	memset(&command, 0, sizeof(command));
	position = *text;
	*more = 0;

	/* An interrupt stops what is being run. */
	interrupted = ex_interrupted();
	if (interrupted) {
		ex_error(editor, "Interrupt");
		return -1;
	}

	/* Skips the blanks, and the colons the commands of vi start with. */
	while (*position == ' ' || *position == '\t' || *position == ':') {
		position++;
	}

	/* Reads the addresses. */
	error = ex_parse_addresses(editor, &position, &command);
	if (error != 0) {
		return -1;
	}
	skip_blanks(&position);

	/* A comment runs to the end of the line. */
	if (*position == '"') {
		while (*position != '\0' && *position != '\n') {
			position++;
		}
		if (*position == '\n') {
			position++;
		}
		*text = position;
		if (*position != '\0') {
			*more = 1;
		}
		return 0;
	}

	/* Reads the name of the command. */
	definition = NULL;
	name = NULL;
	name_length = 0;
	if (*position == '\0' || *position == '\n' || *position == '|') {
		/* No name: addresses alone go to the last of them. */
		if (command.address_count > 0) {
			definition = &ex_goto_definition;
		} else if (*position == '|' || *position == '\n') {
			/* An empty command between two others. */
			position++;
			*text = position;
			if (*position != '\0') {
				*more = 1;
			}
			return 0;
		} else {
			/* An empty line in line mode shows the next line, as a person at the keyboard expects. */
			if (editor->ex_mode && depth == 0 && !editor->silent) {
				current = ex_current_line(editor);
				line_count = ex_line_count(editor);
				if (current >= line_count) {
					ex_error(editor, "Already at end of file");
					return -1;
				}

				ex_set_current(editor, current + 1);
				ex_print_lines(editor, current + 1, current + 1, EX_PRINT_PLAIN);
			}

			*text = position;
			return 0;
		}
	} else {
		/* Reads the letters of the name, or the one symbol that is the name. */
		name = position;
		position = read_name(position, &name_length);
		definition = ex_find_definition(name, name_length);

		/* k followed by a letter with no blank is the mark command. */
		if (definition == NULL && name[0] == 'k' && name_length == 2) {
			definition = ex_find_definition("k", 1);
			position = name + 1;
		}

		/* A name no command has. */
		if (definition == NULL) {
			ex_error(editor, "Unknown command: %.*s", (int)name_length, name);
			return -1;
		}
	}

	/* The command wants no more addresses than it takes. */
	command.definition = definition;
	if ((definition->flags & EX_FLAG_NO_ADDRESS) != 0 && command.address_count > 0) {
		ex_error(editor, "The command takes no address");
		return -1;
	}

	/* A bang right after the name forces the command. */
	if ((definition->flags & EX_FLAG_BANG) != 0 && *position == '!') {
		command.bang = 1;
		position++;
	}

	/* The symbols < and > repeat to shift further. */
	if ((definition->flags & EX_FLAG_REPEAT) != 0) {
		command.repeat = 1;
		while (*position == name[0]) {
			command.repeat++;
			position++;
		}
	}

	/* Takes the rest of the command: to the bar, or the whole line for the commands that read a bar themselves. */
	status = split_argument(position, (definition->flags & (EX_FLAG_WHOLE_LINE | EX_FLAG_SPECIAL)) != 0, &command.argument, &end);
	if (status != 0) {
		ex_error(editor, "Out of memory");
		return -1;
	}

	/* Reads the buffer name, the count and the print flags from the front of it. */
	command.rest = NULL;
	read_modifiers(&command, definition);

	/* Works out the lines the command applies to. */
	error = resolve_addresses(editor, &command, definition);
	if (error != 0) {
		free(command.argument);
		return -1;
	}

	/*
	 * Moves the text past the command before it runs, so that an append
	 * reads its lines from what follows the command's line.
	 */
	resume = end;
	if (*end == '|' || *end == '\n') {
		resume = end + 1;
	}
	*text = resume;

	/* Runs the command. */
	error = definition->handler(editor, &command);

	/* Where a command read its own argument, the text goes on after what it used. */
	if ((definition->flags & EX_FLAG_SPECIAL) != 0 && command.rest != NULL) {
		consumed = (size_t)(command.rest - command.argument);
		if (consumed > strlen(position)) {
			consumed = strlen(position);
		}
		end = position + consumed;
		while (*end != '\0' && *end != '\n' && *end != '|') {
			end++;
		}
		resume = end;
		if (*end == '|' || *end == '\n') {
			resume = end + 1;
		}
		*text = resume;
	}

	/* Shows the line the print flags ask for, and the current line for commands that change text. */
	if (error == 0 && !editor->ex_failed) {
		if (command.print_flags != 0 || command.print_offset != 0) {
			current = ex_current_line(editor);
			if (command.print_offset < 0 && (size_t)(-command.print_offset) >= current) {
				current = 1;
			} else {
				current = current + (size_t)command.print_offset;
			}
			line_count = ex_line_count(editor);
			if (current > line_count) {
				current = line_count;
			}
			if (current > 0) {
				ex_set_current(editor, current);
				ex_print_lines(editor, current, current, command.print_flags);
			}
		} else if ((definition->flags & EX_FLAG_MODIFY) != 0 && editor->options.autoprint && !editor->silent && editor->ex_mode && !editor->in_global && depth == 0) {
			current = ex_current_line(editor);
			if (current > 0) {
				ex_print_lines(editor, current, current, EX_PRINT_PLAIN);
			}
		}
	}

	/* Another command follows when the text goes on. */
	free(command.argument);
	if (**text != '\0') {
		*more = 1;
	}

	/* Reports whether the command failed. */
	if (error != 0 || editor->ex_failed) {
		return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads a command name: a run of letters, or one symbol.
 *
 * Returns the text after the name and gives its length.  A name that
 * starts with a digit does not occur here, since numbers are addresses.
 */
static const char *
read_name(
	const char *text,
	size_t *length)
{
	const char *position;

	/* A run of letters. */
	position = text;
	if (is_letter(*position)) {
		while (is_letter(*position)) {
			position++;
		}
		*length = (size_t)(position - text);
		return position;
	}

	/* A symbol is a name of one character. */
	*length = 1;
	return text + 1;
}

/*
 * Copies the rest of a command: up to the bar that ends it (a backslash
 * before a bar keeps it) or up to the newline, or, for a command that
 * takes bars as part of its text, up to the newline only.
 *
 * Gives the copy and where the rest of the text goes on.  Returns 0, or
 * ENOMEM.
 */
static int
split_argument(
	const char *text,
	int whole_line,
	char **argument,
	const char **end)
{
	struct ex_string copy;
	const char *position;
	int error;

	/* Copies byte by byte so a backslash before a bar can be taken out. */
	ex_string_init(&copy);
	position = text;
	while (*position != '\0' && *position != '\n') {
		/* An unescaped bar ends the command, except where it is part of the text. */
		if (*position == '|' && !whole_line) {
			break;
		}

		/* A backslash before a bar makes the bar an ordinary character. */
		if (*position == '\\' && position[1] == '|' && !whole_line) {
			error = ex_string_append(&copy, "|", 1);
			position += 2;
		} else {
			error = ex_string_append(&copy, position, 1);
			position++;
		}

		if (error != 0) {
			ex_string_free(&copy);
			return error;
		}
	}

	/* An empty copy still needs its NUL. */
	if (copy.data == NULL) {
		error = ex_string_append(&copy, "", 0);
		if (error != 0) {
			return error;
		}
	}

	/* Hands the copy and the place the text goes on from. */
	*argument = copy.data;
	*end = position;

	/* Succeeded. */
	return 0;
}

/*
 * Takes the buffer name, the count and the print flags off the front of a
 * command's argument, for the commands that accept them.
 *
 * What is left, without the blanks before it, stays as the argument.
 */
static void
read_modifiers(
	struct ex_command *command,
	const struct ex_definition *definition)
{
	char *position;
	char *end;
	size_t used;

	/* The commands that read their own argument keep it whole. */
	if ((definition->flags & (EX_FLAG_SPECIAL | EX_FLAG_WHOLE_LINE)) != 0) {
		command->rest = command->argument;
		return;
	}

	/* Skips the blanks before the argument. */
	position = command->argument;
	while (*position == ' ' || *position == '\t') {
		position++;
	}

	/* A letter that stands alone names a buffer. */
	if ((definition->flags & EX_FLAG_BUFFER) != 0 && is_letter(*position) && !is_letter(position[1])) {
		command->buffer = *position;
		position++;
		while (*position == ' ' || *position == '\t') {
			position++;
		}
	}

	/* A number is a count. */
	if ((definition->flags & EX_FLAG_COUNT) != 0 && *position >= '0' && *position <= '9') {
		command->count = strtoul(position, &end, 10);
		command->has_count = 1;
		position = end;
		while (*position == ' ' || *position == '\t') {
			position++;
		}
	}

	/* The print flags are # p l and runs of + and -. */
	if ((definition->flags & EX_FLAG_PRINT) != 0) {
		while (*position == '#' || *position == 'p' || *position == 'l' || *position == '+' || *position == '-') {
			if (*position == '#') {
				command->print_flags |= EX_PRINT_NUMBER;
			} else if (*position == 'l') {
				command->print_flags |= EX_PRINT_LIST;
			} else if (*position == 'p') {
				command->print_flags |= EX_PRINT_PLAIN;
			} else if (*position == '+') {
				command->print_offset++;
			} else {
				command->print_offset--;
			}
			position++;
			while (*position == ' ' || *position == '\t') {
				position++;
			}
		}
	}

	/* What is left is the argument. */
	used = strlen(position);
	memmove(command->argument, position, used + 1);
}

/*
 * Turns the addresses typed (or not typed) into the lines the command
 * applies to, and refuses lines that are not there.
 *
 * Returns 0, or -1 after an error was reported.
 */
static int
resolve_addresses(
	struct vi_editor *editor,
	struct ex_command *command,
	const struct ex_definition *definition)
{
	size_t line_count;
	size_t current;
	size_t first;
	size_t last;

	/* The lines of the buffer and the one the cursor is on. */
	line_count = ex_line_count(editor);
	current = ex_current_line(editor);

	/* With no address the command has its default. */
	first = command->first;
	last = command->last;
	if (command->address_count == 0) {
		if ((definition->flags & EX_FLAG_DEFAULT_ALL) != 0) {
			first = 1;
			last = line_count;
			if (line_count == 0) {
				first = 0;
			}
		} else if ((definition->flags & EX_FLAG_DEFAULT_LAST) != 0) {
			first = line_count;
			last = line_count;
		} else {
			first = current;
			last = current;
		}
	}

	/* A command that takes one address uses the last typed. */
	if ((definition->flags & EX_FLAG_ONE_ADDRESS) != 0) {
		first = last;
	}

	/* A count starts at the last address and goes on for that many lines. */
	if (command->has_count) {
		if (command->count == 0) {
			ex_error(editor, "Count must be positive");
			return -1;
		}

		first = last;
		last = first + (size_t)command->count - 1;
		if (last > line_count) {
			last = line_count;
		}
	}

	/* A command that takes lines needs lines. */
	if ((definition->flags & EX_FLAG_NO_ADDRESS) == 0 && (definition->flags & EX_FLAG_ADDRESS_ZERO) == 0) {
		if (line_count == 0 && (definition->flags & EX_FLAG_DEFAULT_ALL) == 0) {
			ex_error(editor, "No lines in the buffer");
			return -1;
		}
	}

	/* Lines must be in the buffer; line 0 only where the command allows it. */
	if (first > line_count || last > line_count) {
		ex_error(editor, "Address out of range");
		return -1;
	}

	if ((definition->flags & EX_FLAG_ADDRESS_ZERO) == 0 && (first == 0 || last == 0) && line_count > 0) {
		ex_error(editor, "Address 0 is not allowed here");
		return -1;
	}

	/* The first line may not come after the last. */
	if (first > last) {
		ex_error(editor, "The first address is after the second");
		return -1;
	}

	/* Hands the lines to the command. */
	command->first = first;
	command->last = last;

	/* Succeeded. */
	return 0;
}

/* Moves past blanks and tabs. */
static void
skip_blanks(
	const char **text)
{
	/* Skips the blanks. */
	while (**text == ' ' || **text == '\t') {
		(*text)++;
	}
}

/* Tells whether a byte is an ASCII letter. */
static int
is_letter(
	char byte)
{
	/* Lower case. */
	if (byte >= 'a' && byte <= 'z') {
		return 1;
	}

	/* Upper case. */
	if (byte >= 'A' && byte <= 'Z') {
		return 1;
	}

	/* Not a letter. */
	return 0;
}

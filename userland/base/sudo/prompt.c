/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The texts sudo makes from what it was given: the password's prompt, with the
 * sequences of -p replaced, and the command a shell is given with -c.
 */

#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <string.h>

static void prompt_append(char *text, size_t size, size_t *used, const char *piece, size_t length);
static int shell_append(char *text, size_t size, size_t *used, const char *piece, size_t length);
static int shell_byte_plain(char byte);

/*
 * Writes the prompt that format asks for, cut at the end of the room.
 */
int
prompt_expand(
	const char *format,
	const struct sudo_names *names,
	char *text,
	size_t size)
{
	const char *cursor;
	const char *piece;
	size_t length;
	size_t used;

	/* Without room for the end there is no text to give. */
	if (size == 0U)
		return EINVAL;

	/* The text begins empty. */
	text[0] = '\0';
	used = 0;

	/* Each byte, or each pair that begins with '%'. */
	cursor = format;
	while (*cursor != '\0') {
		/* A byte of its own, a '%' at the very end among them. */
		if (cursor[0] != '%' || cursor[1] == '\0') {
			prompt_append(text, size, &used, cursor, 1U);
			cursor++;
			continue;
		}

		/* What the pair stands for; one with no meaning stands for itself. */
		switch (cursor[1]) {
		case 'u':
		case 'p':
			piece = names->caller;
			length = strlen(piece);
			break;
		case 'U':
			piece = names->target;
			length = strlen(piece);
			break;
		case 'h':
			/* The host name up to its first dot. */
			piece = names->host;
			length = strcspn(piece, ".");
			break;
		case 'H':
			piece = names->host;
			length = strlen(piece);
			break;
		case '%':
			piece = "%";
			length = 1U;
			break;
		default:
			piece = cursor;
			length = 2U;
			break;
		}

		/* The pair is replaced. */
		prompt_append(text, size, &used, piece, length);
		cursor += 2;
	}

	/* Succeeded: the prompt, or as much of it as there is room for. */
	return 0;
}

/*
 * Writes the command that "shell -c" is given for the words of a command.
 */
int
shell_command_text(
	char *const *words,
	char *text,
	size_t size)
{
	const char *word;
	const char *cursor;
	const char *piece;
	char quoted[2];
	size_t length;
	size_t used;
	size_t index;
	int plain;
	int error;

	/* Without room for the end there is no text to give. */
	if (size == 0U)
		return E2BIG;

	/* The text begins empty. */
	text[0] = '\0';
	used = 0;

	/* Each word, one space between. */
	for (index = 0; words[index] != NULL; index++) {
		word = words[index];
		if (index != 0U) {
			error = shell_append(text, size, &used, " ", 1U);
			if (error != 0)
				return error;
		}

		/* An empty word is kept as a pair of quotes. */
		if (word[0] == '\0') {
			error = shell_append(text, size, &used, "''", 2U);
			if (error != 0)
				return error;

			/* The next word. */
			continue;
		}

		/* Each byte, quoted when the shell would take it as more than itself. */
		for (cursor = word; *cursor != '\0'; cursor++) {
			plain = shell_byte_plain(*cursor);
			if (*cursor == '\n') {
				/* A backslash before a newline is a continued line, so quotes keep it. */
				piece = "'\n'";
				length = 3U;
			} else if (*cursor == '$' && cursor[1] == '\n') {
				/* The newline's quotes right after a $ would make $'...' of them. */
				piece = "\\$";
				length = 2U;
			} else if (plain) {
				piece = cursor;
				length = 1U;
			} else {
				quoted[0] = '\\';
				quoted[1] = *cursor;
				piece = quoted;
				length = 2U;
			}

			/* The byte joins the text. */
			error = shell_append(text, size, &used, piece, length);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the whole command is in text. */
	return 0;
}

/* Adds as much of a piece as fits, keeping room for the end. */
static void
prompt_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece,
	size_t length)
{
	size_t room;

	/* What is left before the end. */
	room = size - 1U - *used;
	if (length > room)
		length = room;

	/* The bytes and the end after them. */
	memcpy(text + *used, piece, length);
	*used += length;
	text[*used] = '\0';
}

/* Adds a whole piece; when it does not fit, the text is emptied and E2BIG returned. */
static int
shell_append(
	char *text,
	size_t size,
	size_t *used,
	const char *piece,
	size_t length)
{
	/* A command cut short would be another command, so none is left. */
	if (length > size - 1U - *used) {
		text[0] = '\0';
		return E2BIG;
	}

	/* The bytes and the end after them. */
	memcpy(text + *used, piece, length);
	*used += length;
	text[*used] = '\0';

	/* Succeeded: the piece is added. */
	return 0;
}

/* Tells whether a byte may stand in a shell's command without quoting; $ does, so that it is expanded (but see the newline). */
static int
shell_byte_plain(
	char byte)
{
	/* The letters and digits of ASCII only, whatever the locale says. */
	if (byte >= 'a' && byte <= 'z')
		return 1;

	/* The upper case letters. */
	if (byte >= 'A' && byte <= 'Z')
		return 1;

	/* The digits. */
	if (byte >= '0' && byte <= '9')
		return 1;

	/* The three others. */
	if (byte == '_' || byte == '-' || byte == '$')
		return 1;

	/* Quoted. */
	return 0;
}

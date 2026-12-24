/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The message of a regular expression error.
 */

#include <regex.h>
#include <string.h>

/*
 * The message of each error value of regcomp and regexec, indexed by the value
 * itself (REG_OK is 0 and REG_BADRPT is the last).  Read only.
 */
static const char *const error_message[] = {
	/* REG_OK */
	"Success",
	/* REG_NOMATCH */
	"No match",
	/* REG_BADPAT */
	"Invalid regular expression",
	/* REG_ECOLLATE */
	"Invalid collating element",
	/* REG_ECTYPE */
	"Invalid character class",
	/* REG_EESCAPE */
	"Pattern ends in a backslash",
	/* REG_ESUBREG */
	"No such group to refer back to",
	/* REG_EBRACK */
	"Unmatched bracket",
	/* REG_EPAREN */
	"Unmatched parenthesis",
	/* REG_EBRACE */
	"Unmatched brace",
	/* REG_BADBR */
	"Invalid repetition count",
	/* REG_ERANGE */
	"Invalid range",
	/* REG_ESPACE */
	"Out of memory or too complex",
	/* REG_BADRPT */
	"Repetition without an operand"
};

/* The message of a value that is none of the above.  Read only. */
static const char unlisted_message[] = "Unlisted error code";

/*
 * Writes the message of an error value into a buffer.
 *
 * Returns the size the whole message needs, with its NUL.  A buffer of size 0
 * is not touched, and a smaller one receives the beginning of the message.
 * The compiled expression is not looked at and may be NULL.
 *
 * Procedure referenced: POSIX.1-2024 XSH regcomp (regerror).
 */
size_t
regerror(
	int code,
	const regex_t *regex,
	char *buffer,
	size_t size)
{
	const char *message;
	size_t length;
	size_t copied;

	/* Every message stands for its value alone, so the expression is not needed. */
	(void)regex;

	/* Takes the message of the value, or the one for a value that has none. */
	message = unlisted_message;
	if (code >= REG_OK && code <= REG_BADRPT)
		message = error_message[code];

	/* Copies as much of the message as the buffer holds, keeping room for the NUL. */
	length = strlen(message);
	if (size != 0) {
		copied = length;
		if (copied > size - 1)
			copied = size - 1;

		memcpy(buffer, message, copied);
		buffer[copied] = '\0';
	}

	/* Succeeded: reports the size the whole message needs. */
	return length + 1;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Expansion of the %m conversion of a syslog format.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "syslog-internal.h"

static int syslog_has_errno(const char *format);
static size_t syslog_expand_copy(const char *format, const char *text, char *out);

/*
 * Replaces each %m of a format with the error text.
 *
 * The result is the format with every %m (not the second character of a %%)
 * replaced by TEXT, and a % inside TEXT doubled so that vsnprintf does not
 * read it as a conversion.  The result is written to BUFFER when it fits in
 * SIZE bytes with its terminator, and to a malloc'd area otherwise (the
 * caller frees it).  NULL means the format is to be used as it is: it has no
 * %m, or the memory for a long result was not available.
 */
char *
syslog_expand_errno(
	const char *format,
	const char *text,
	char *buffer,
	size_t size)
{
	size_t length;
	char *result;
	int has_errno;

	/* A format without %m needs no expansion. */
	has_errno = syslog_has_errno(format);
	if (!has_errno)
		return NULL;

	/* Counts the result without its terminator. */
	length = syslog_expand_copy(format, text, NULL);
	if (length == (size_t)-1)
		return NULL;

	/* Uses the caller's buffer when the result and its terminator fit. */
	if (length < size) {
		(void)syslog_expand_copy(format, text, buffer);

		/* Returns the caller's buffer. */
		return buffer;
	}

	/* Allocates room for a result the buffer cannot hold. */
	result = malloc(length + 1U);
	if (result == NULL)
		return NULL;

	/* Writes the result to the allocated area. */
	(void)syslog_expand_copy(format, text, result);

	/* Returns the allocated area. */
	return result;
}

/* Tells whether the format has a %m that is not the tail of a %%. */
static int
syslog_has_errno(
	const char *format)
{
	/* Reads the format, skipping a %% as a whole. */
	while (*format != '\0') {
		/* A percent sign starts a pair that is skipped or is %m. */
		if (*format == '%' && format[1] == 'm')
			return 1;

		/* The second percent sign of a %% does not start a %m. */
		if (*format == '%' && format[1] == '%')
			format++;

		/* Moves past the character examined. */
		format++;
	}

	/* No %m was found. */
	return 0;
}

/*
 * Writes the expansion of the format to OUT, or only measures it.
 *
 * With OUT NULL nothing is written.  The result is the length without the
 * terminator, or (size_t)-1 when the length does not fit in size_t.
 */
static size_t
syslog_expand_copy(
	const char *format,
	const char *text,
	char *out)
{
	size_t length;
	size_t text_index;
	char one;

	/* Reads the format from the left. */
	length = 0;
	while (*format != '\0') {
		/* Refuses a result whose length is about to overflow. */
		if (length > SIZE_MAX - 4U)
			return (size_t)-1;

		/* A %% is copied as the two characters it is. */
		if (format[0] == '%' && format[1] == '%') {
			if (out != NULL) {
				out[length] = '%';
				out[length + 1U] = '%';
			}

			/* Moves past the pair. */
			length += 2U;
			format += 2;
			continue;
		}

		/* A %m is replaced by the text, its own percent signs doubled. */
		if (format[0] == '%' && format[1] == 'm') {
			for (text_index = 0; text[text_index] != '\0'; text_index++) {
				one = text[text_index];
				if (out != NULL)
					out[length] = one;

				/* Counts the character. */
				length++;

				/* A percent sign of the text is written twice. */
				if (one == '%') {
					if (out != NULL)
						out[length] = '%';

					/* Counts the second one. */
					length++;
				}

				/* Refuses a result whose length is about to overflow. */
				if (length > SIZE_MAX - 4U)
					return (size_t)-1;
			}

			/* Moves past the %m. */
			format += 2;
			continue;
		}

		/* Any other character is copied as it is. */
		if (out != NULL)
			out[length] = *format;

		/* Moves past the character. */
		length++;
		format++;
	}

	/* Ends the result. */
	if (out != NULL)
		out[length] = '\0';

	/* Returns the length without the terminator. */
	return length;
}

/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * iconv: converts text from one character set to another.
 *
 * The character sets are the ones the C library converts.  A character that
 * straddles two reads is kept until the rest of it arrives.
 */

#include "userland/base/common/command.h"
#include <errno.h>
#include <iconv.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The longest character set name, with its suffixes. */
#define ICONV_NAME_MAX 128U

static int convert_stream(iconv_t conversion, FILE *stream, const char *name);
static int convert_bytes(iconv_t conversion, char *bytes, size_t *length, const char *name);

/*
 * Runs the iconv command.
 */
int
main(
	int argc,
	char **argv)
{
	char target[ICONV_NAME_MAX];
	const char *from;
	const char *to;
	const char *suffix;
	const char *name;
	iconv_t conversion;
	FILE *stream;
	int option;
	int quiet;
	int status;
	int length;

	/* Both character sets are the one of the locale until an option names another. */
	from = "";
	to = "";
	suffix = "";
	quiet = 0;

	/* Reads the options. */
	while ((option = getopt(argc, argv, "cf:st:")) != -1) {
		switch (option) {
		case 'c':
			suffix = "//IGNORE";
			break;
		case 'f':
			from = optarg;
			break;
		case 's':
			quiet = 1;
			break;
		case 't':
			to = optarg;
			break;
		default:
			fprintf(stderr, "usage: iconv [-cs] [-f fromcode] [-t tocode] [file ...]\n");
			return 2;
		}
	}

	/* Adds the suffix that leaves out what cannot be converted. */
	length = snprintf(target, sizeof(target), "%s%s", to, suffix);
	if (length < 0 || (size_t)length >= sizeof(target)) {
		fprintf(stderr, "iconv: %s: the name is too long\n", to);
		return 2;
	}

	/* Opens the conversion, which refuses a name the library does not know. */
	conversion = iconv_open(target, from);
	if (conversion == (iconv_t)-1) {
		fprintf(stderr, "iconv: cannot convert from %s to %s: %s\n",
			*from == '\0' ? "UTF-8" : from,
			*to == '\0' ? "UTF-8" : to, strerror(errno));
		return 2;
	}

	/* Converts the standard input when no file is named. */
	status = 0;
	if (optind == argc && convert_stream(conversion, stdin, quiet ? NULL : "standard input") != 0)
		status = 1;

	/* Converts each file in turn. */
	for (; optind < argc; optind++) {
		name = argv[optind];
		if (strcmp(name, "-") == 0) {
			if (convert_stream(conversion, stdin, quiet ? NULL : "standard input") != 0)
				status = 1;
			continue;
		}

		/* A file that cannot be opened does not stop the ones after it. */
		stream = fopen(name, "r");
		if (stream == NULL) {
			command_error("iconv", name);
			status = 1;
			continue;
		}

		/* Converts the file, which was only read, so its close has nothing to report. */
		if (convert_stream(conversion, stream, quiet ? NULL : name) != 0)
			status = 1;
		(void)fclose(stream);
	}

	/* Writes the text out, reporting output that could not be written. */
	(void)iconv_close(conversion);
	status = command_finish_output(status);

	/* The status tells whether every file was converted. */
	return status;
}

/*
 * Converts one stream to the standard output.
 *
 * A NULL name converts without reporting input that is not valid; a read
 * failure is reported either way.  Returns 0, or -1 after a failure.
 */
static int
convert_stream(
	iconv_t conversion,
	FILE *stream,
	const char *name)
{
	char bytes[4096];
	size_t kept;
	size_t count;
	int saved_errno;
	int failed;

	/* Each file starts anew, so that its own byte order mark is read. */
	(void)iconv(conversion, NULL, NULL, NULL, NULL);

	/* Converts block by block; the start of a cut character stays at the front. */
	kept = 0;
	while ((count = fread(bytes + kept, 1, sizeof(bytes) - kept, stream)) > 0) {
		kept += count;
		if (convert_bytes(conversion, bytes, &kept, name) != 0)
			return -1;
	}

	/* Reports a read failure. */
	saved_errno = errno;
	failed = ferror(stream);
	if (failed) {
		fprintf(stderr, "iconv: %s: %s\n",
			name == NULL ? "input" : name, strerror(saved_errno));
		return -1;
	}

	/* The input may not end inside a character. */
	if (kept != 0) {
		if (name != NULL)
			fprintf(stderr, "iconv: %s: the input ends inside a character\n", name);
		return -1;
	}

	/* Everything was converted. */
	return 0;
}

/*
 * Converts the bytes of one block and writes the result.
 *
 * On return *length counts the bytes of a character that the block cut,
 * moved to the front of bytes.  Returns 0, or -1 at input that cannot be
 * converted or at output that cannot be written.
 */
static int
convert_bytes(
	iconv_t conversion,
	char *bytes,
	size_t *length,
	const char *name)
{
	char output[4096];
	char *input;
	char *end;
	size_t room;
	size_t made;
	size_t result;
	int error;

	/* Goes round again only when the output block was full. */
	input = bytes;
	do {
		end = output;
		room = sizeof(output);
		result = iconv(conversion, &input, length, &end, &room);
		error = result == (size_t)-1 ? errno : 0;

		/* Writes what was converted, also what came before a failure. */
		made = (size_t)(end - output);
		if (fwrite(output, 1, made, stdout) != made)
			return -1;
	} while (error == E2BIG);

	/* A character that cannot be converted stops the file. */
	if (error != 0 && error != EINVAL) {
		if (name != NULL)
			fprintf(stderr, "iconv: %s: a character cannot be converted\n", name);
		return -1;
	}

	/* Keeps the start of a cut character for the next block. */
	memmove(bytes, input, *length);

	/* The block was converted. */
	return 0;
}

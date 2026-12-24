/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/text-character-tools-host-test.sh takes from the host, compiled
 * with the host's headers: reading that goes to the input again after it has
 * ended, as a C library whose end of file is not sticky does, and reading that
 * fails as a device does when ZED_FAIL_READ is set.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

size_t zed_fread(void *buffer, size_t size, size_t count, FILE *stream);
int zed_getc(FILE *stream);
int zed_ferror(FILE *stream);

/* The stream a read was made to fail on. */
static FILE *failed_stream;

/*
 * Reads as fread does, but forgets that the stream has ended, and notes each
 * read made after the end on stderr.  With ZED_FAIL_READ set, a read that
 * brought bytes also fails with EIO, as one that stops part way does.
 */
size_t
zed_fread(
	void *buffer,
	size_t size,
	size_t count,
	FILE *stream)
{
	const char *failing;
	size_t items;
	int ended;

	/* Notes a read of an input that has ended, and lets it reach the input. */
	ended = feof(stream);
	if (ended) {
		fputs("read-after-end\n", stderr);
		clearerr(stream);
	}

	/* Reads what the host reads. */
	items = fread(buffer, size, count, stream);

	/* Fails the read, when the test asks for it. */
	failing = getenv("ZED_FAIL_READ");
	if (failing != NULL && items > 0) {
		failed_stream = stream;
		errno = EIO;
	}

	/* Succeeded: what the host reports. */
	return items;
}

/*
 * Reads one byte as getc does, but forgets that the stream has ended, and
 * notes each read made after the end on stderr.  With ZED_FAIL_READ set, the
 * read that finds the end fails with EIO instead.
 */
int
zed_getc(
	FILE *stream)
{
	const char *failing;
	int value;
	int ended;

	/* Notes a read of an input that has ended, and lets it reach the input. */
	ended = feof(stream);
	if (ended) {
		fputs("read-after-end\n", stderr);
		clearerr(stream);
	}

	/* Reads what the host reads. */
	value = fgetc(stream);

	/* Fails the read, when the test asks for it. */
	failing = getenv("ZED_FAIL_READ");
	if (failing != NULL && value == EOF) {
		failed_stream = stream;
		errno = EIO;
	}

	/* Succeeded: what the host reports. */
	return value;
}

/* Tells of a failed read as ferror does, the ones made to fail among them. */
int
zed_ferror(
	FILE *stream)
{
	int failed;

	/* A stream a read was made to fail on. */
	if (stream == failed_stream)
		return 1;

	/* Succeeded: what the host reports. */
	failed = ferror(stream);
	return failed;
}

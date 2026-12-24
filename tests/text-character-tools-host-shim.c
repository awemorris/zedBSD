/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What tests/text-character-tools-host-test.sh takes from the host, compiled
 * with the host's headers: reading that goes to the input again after it has
 * ended, as a C library whose end of file is not sticky does.
 */

#include <stdio.h>

size_t zed_fread(void *buffer, size_t size, size_t count, FILE *stream);
int zed_getc(FILE *stream);

/*
 * Reads as fread does, but forgets that the stream has ended, and notes each
 * read made after the end on stderr.
 */
size_t
zed_fread(
	void *buffer,
	size_t size,
	size_t count,
	FILE *stream)
{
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

	/* Succeeded: what the host reports. */
	return items;
}

/*
 * Reads one byte as getc does, but forgets that the stream has ended, and
 * notes each read made after the end on stderr.
 */
int
zed_getc(
	FILE *stream)
{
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

	/* Succeeded: what the host reports. */
	return value;
}

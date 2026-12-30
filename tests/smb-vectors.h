/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reader of tests/data/smb-vectors.txt, where each line is "name = hex",
 * empty, or a comment that starts with '#'.
 */

#ifndef TESTS_SMB_VECTORS_H
#define TESTS_SMB_VECTORS_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The longest line of the file, in bytes. */
#define SMB_VECTOR_LINE		4096U

/*
 * Reads the value called name out of file into out, which has room for
 * room bytes.  Returns its size in bytes, which may be 0.  Ends the program
 * with status 2 when the file, the name or a digit is not there, or when the
 * value does not fit: a test must not pass because its data is missing.
 */
static size_t
smb_vector(
	const char *file,
	const char *name,
	uint8_t *out,
	size_t room)
{
	static char line[SMB_VECTOR_LINE];
	FILE *stream;
	const char *hex;
	unsigned value;
	size_t length;
	size_t size;
	int found;

	/* Opens the file. */
	stream = fopen(file, "r");
	if (stream == NULL) {
		fprintf(stderr, "smb-vectors: cannot open %s\n", file);
		exit(2);
	}

	/* Finds the line of the name. */
	length = strlen(name);
	found = 0;
	while (!found && fgets(line, sizeof(line), stream) != NULL)
		found = strncmp(line, name, length) == 0 && strncmp(line + length, " =", 2U) == 0;
	fclose(stream);
	if (!found) {
		fprintf(stderr, "smb-vectors: no value %s\n", name);
		exit(2);
	}

	/* Skips the equals sign and the space after it. */
	hex = line + length + 2U;
	hex += strspn(hex, " ");

	/* Turns each pair of digits into a byte. */
	for (size = 0U; hex[0] != '\0' && hex[0] != '\n'; size++) {
		if (size >= room || sscanf(hex, "%2x", &value) != 1 || strspn(hex, "0123456789abcdef") < 2U) {
			fprintf(stderr, "smb-vectors: bad value %s\n", name);
			exit(2);
		}
		out[size] = (uint8_t)value;
		hex += 2;
	}

	/* Succeeded. */
	return size;
}

#endif

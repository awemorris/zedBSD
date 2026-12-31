/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks that the browser reads a face's GSUB feature list no further than the
 * file holds, when the list names more features than it has.  The font is made
 * by the script beside this file, and it is read from memory of exactly its
 * size.
 */

#include "text/text.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <truetype/truetype.h>

/* What ligature.c asks of the rest of the text system: the face is open, nothing is cached and only a space is white. */
int
text_face_open(
	const struct text_system *system,
	int face)
{
	return system->faces[face].open;
}

unsigned
text_glyph_cached(
	struct text_system *system,
	const struct text_font *font,
	uint32_t code_point)
{
	(void)system;
	(void)font;
	(void)code_point;
	return 0;
}

int
text_is_space(
	uint32_t code_point)
{
	return code_point == 0x20U;
}

int
main(
	int argc,
	char **argv)
{
	struct text_system *system;
	struct text_bytes bytes;
	struct truetype_face *face;
	uint8_t *data;
	FILE *file;
	long size;
	size_t got;
	unsigned found;
	int error;

	if (argc != 2)
		return 2;
	file = fopen(argv[1], "rb");
	if (file == NULL)
		return 2;
	error = fseek(file, 0, SEEK_END);
	if (error != 0)
		return 2;
	size = ftell(file);
	if (size <= 0)
		return 2;
	rewind(file);
	data = malloc((size_t)size);
	if (data == NULL)
		return 2;
	got = fread(data, 1, (size_t)size, file);
	fclose(file);
	if (got != (size_t)size)
		return 2;
	error = truetype_open(data, (size_t)size, 0, &face);
	if (error != 0) {
		printf("FAIL open error %d\n", error);
		return 1;
	}
	system = calloc(1, sizeof(*system));
	if (system == NULL)
		return 2;
	memset(&bytes, 0, sizeof(bytes));
	bytes.refs = 1;
	bytes.data.data = data;
	bytes.data.length = (size_t)size;
	bytes.data.capacity = (size_t)size;
	bytes.counted = 0;
	system->faces[0].face = face;
	system->faces[0].bytes = &bytes;
	system->faces[0].open = 1;

	/* A feature list cut short gives no vertical form: the glyph stays itself. */
	found = text_vertical_index(system, 0, 1U);
	if (found != 1U) {
		printf("FAIL cut feature list: glyph %u\n", found);
		return 1;
	}
	printf("ok   a feature list cut short is read no further than the file\n");
	truetype_close(face);
	free(system);
	free(data);
	return 0;
}

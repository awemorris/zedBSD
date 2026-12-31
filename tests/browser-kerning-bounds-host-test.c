/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the kerning of fonts whose tables are damaged at random: whatever they
 * say, nothing is read outside the file.  The fonts are made by the script
 * beside this file, and each damaged copy is read from memory of exactly its
 * size, cut short now and then.
 */

#include "text/text.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What ligature.c asks of the rest of the text system, which the kerning does not use. */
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

/* The damage: a small generator, the same in every run. */
static uint32_t seed = 1U;

static uint32_t
next_random(void)
{
	seed = seed * 1664525U + 1013904223U;
	return seed >> 8;
}

/* Asks for the pairs of a file's first glyphs; returns how many take something. */
static unsigned
ask(
	const uint8_t *data,
	size_t size)
{
	struct text_bytes bytes;
	unsigned first;
	unsigned second;
	unsigned taken;
	int32_t place;
	int32_t advance;

	memset(&bytes, 0, sizeof(bytes));
	bytes.refs = 1;
	bytes.data.data = (void *)(uintptr_t)data;
	bytes.data.length = size;
	bytes.data.capacity = size;
	text_kern_read(&bytes);
	taken = 0;
	for (first = 0; first < 8U; first++) {
		for (second = 0; second < 8U; second++) {
			/* The second time the pair is one kept. */
			if (text_kern_units(&bytes, first, second, 100.0f) != text_kern_units(&bytes, first, second, 100.0f))
				return UINT32_MAX;
			if (text_kern_units(&bytes, first, second, 100.0f) != 0)
				taken++;
		}

		/* The glyph's alternates, which most files have none of. */
		text_alternate_units(&bytes, first, TEXT_ALTERNATE_PALT | TEXT_ALTERNATE_HALT | TEXT_ALTERNATE_VPAL | TEXT_ALTERNATE_VHAL, 100.0f, &place, &advance);
	}
	free(bytes.kern);
	return taken;
}

int
main(
	int argc,
	char **argv)
{
	uint8_t *data;
	uint8_t *copy;
	FILE *file;
	long size;
	size_t length;
	size_t got;
	unsigned round;
	unsigned hit;
	unsigned hits;
	unsigned taken;
	int argument;

	for (argument = 1; argument < argc; argument++) {
		file = fopen(argv[argument], "rb");
		if (file == NULL || fseek(file, 0, SEEK_END) != 0)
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

		/* The font as it is has pairs. */
		taken = ask(data, (size_t)size);
		if (taken == 0 || taken == UINT32_MAX) {
			printf("FAIL %s: %u pairs\n", argv[argument], taken);
			return 1;
		}

		/* Damaged copies: some bytes changed, and one in four cut short. */
		for (round = 0; round < 40000U; round++) {
			length = (size_t)size;
			if (next_random() % 4U == 0)
				length = next_random() % (size_t)size + 1U;
			copy = malloc(length);
			if (copy == NULL)
				return 2;
			memcpy(copy, data, length);
			hits = next_random() % 6U + 1U;
			for (hit = 0; hit < hits; hit++)
				copy[next_random() % length] = (uint8_t)next_random();
			(void)ask(copy, length);
			free(copy);
		}
		printf("ok   %u pairs, and nothing read outside the file\n", taken);
		free(data);
	}
	return 0;
}

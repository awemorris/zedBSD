/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks which letters libtruetype asks a caller to take from the font of the
 * Latin, Greek and Cyrillic letters instead of the monospaced companion
 * (truetype_script_letter), with the desktop's own fonts.
 * The last line is PASS or FAIL.
 *   test SANS MONO COMPANION
 */

#include <truetype/truetype.h>

#include <stdio.h>
#include <stdlib.h>

/* One character, and the script expected for it with the sans font and its companion. */
struct expected {
	uint32_t code_point;
	enum truetype_script sans;
};

static const struct expected letters[] = {
	{ 0x0041U, TRUETYPE_SCRIPT_NONE },
	{ 0x00a3U, TRUETYPE_SCRIPT_LATIN },
	{ 0x00e9U, TRUETYPE_SCRIPT_NONE },
	{ 0x0105U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0131U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0142U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0161U, TRUETYPE_SCRIPT_NONE },
	{ 0x0301U, TRUETYPE_SCRIPT_NONE },
	{ 0x03b1U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0416U, TRUETYPE_SCRIPT_LATIN },
	{ 0x0531U, TRUETYPE_SCRIPT_NONE },
	{ 0x1ebfU, TRUETYPE_SCRIPT_LATIN },
	{ 0x2192U, TRUETYPE_SCRIPT_NONE },
	{ 0x4e00U, TRUETYPE_SCRIPT_NONE }
};

static int failures;

static struct truetype_face *open_font(const char *path, const char *companion);
static void check(const struct truetype_face *face, const char *name, uint32_t code_point, enum truetype_script wanted);

int
main(
	int argc,
	char **argv)
{
	struct truetype_face *sans;
	struct truetype_face *mono;
	struct truetype_face *alone;
	size_t index;

	/* The three fonts are named. */
	if (argc != 4) {
		printf("FAIL (usage)\n");
		return 1;
	}

	/* The desktop's two fonts with the companion, and the sans font without one. */
	sans = open_font(argv[1], argv[3]);
	mono = open_font(argv[2], argv[3]);
	alone = open_font(argv[1], NULL);

	/* Each character: only the sans font with its companion leaves letters to another font. */
	for (index = 0; index < sizeof(letters) / sizeof(letters[0]); index++) {
		check(sans, "sans", letters[index].code_point, letters[index].sans);
		check(mono, "mono", letters[index].code_point, TRUETYPE_SCRIPT_NONE);
		check(alone, "alone", letters[index].code_point, TRUETYPE_SCRIPT_NONE);
	}

	/* No face has no letters. */
	if (truetype_script_letter(NULL, 0U, 0x0142U) != TRUETYPE_SCRIPT_NONE)
		failures++;

	/* The fonts. */
	truetype_close(sans);
	truetype_close(mono);
	truetype_close(alone);

	/* The answer. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* Opens a font file, with a companion when one is named; ends the program when it cannot. */
static struct truetype_face *
open_font(
	const char *path,
	const char *companion)
{
	static unsigned char bytes[3][4U * 1024U * 1024U];
	static unsigned used;
	struct truetype_face *face;
	FILE *file;
	size_t length;
	int error;

	/* The file's bytes, which the face reads for as long as it is open. */
	file = fopen(path, "rb");
	if (file == NULL) {
		printf("FAIL (%s)\n", path);
		exit(1);
	}
	length = fread(bytes[used], 1U, sizeof(bytes[used]), file);
	fclose(file);

	/* The face. */
	error = truetype_open(bytes[used], length, 0U, &face);
	used++;
	if (error == 0 && companion != NULL)
		error = truetype_open_companions(face, NULL, companion);
	if (error != 0) {
		printf("FAIL (%s: %d)\n", path, error);
		exit(1);
	}

	/* Succeeded: the font is open. */
	return face;
}

/* Compares the script named for one character of a font with the one wanted. */
static void
check(
	const struct truetype_face *face,
	const char *name,
	uint32_t code_point,
	enum truetype_script wanted)
{
	enum truetype_script script;
	unsigned glyph;

	/* The script for the glyph the face gives. */
	glyph = truetype_glyph_index(face, code_point);
	script = truetype_script_letter(face, glyph, code_point);
	if (script == wanted)
		return;

	/* Another one. */
	printf("%s U+%04X: %d, wanted %d\n", name, (unsigned)code_point, (int)script, (int)wanted);
	failures++;
}

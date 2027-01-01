/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test: libkeiland's text draws a letter the main font has only from its
 * monospaced companion (the Polish l with a stroke) with the font of the
 * Latin, Greek and Cyrillic letters, and with the companion when that font is
 * not installed.  The last line is PASS or FAIL.
 *   test MAIN.ttf WIDTH, where WIDTH is the letter's at 100 pixels
 *
 * libkeiland's text.c, canvas.c and libtruetype are compiled unchanged;
 * only kl_tr_language and kl_color_glyph are stubbed.
 */

#include <keiland/keiland.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct kl_color_image;

/* The size the text is set at. */
#define SIZE	100U

/* The stubs text.c takes from the translation and picture layers. */
const char *
kl_tr_language(void)
{
	return "en";
}

int
kl_color_glyph(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	(void)face;
	(void)glyph;
	(void)pixels;
	(void)out;
	return -1;
}

int
main(
	int argc,
	char **argv)
{
	struct kl_text text;
	int wanted;
	int letter;
	int caron;
	int plain;
	int failures;
	int error;

	/* The font, and the width wanted. */
	if (argc != 3) {
		printf("FAIL (usage)\n");
		return 1;
	}
	wanted = atoi(argv[2]);
	error = kl_text_open(&text, argv[1], NULL);
	if (error != 0) {
		printf("FAIL (open: %d)\n", error);
		return 1;
	}

	/* The letter the font lacks. */
	failures = 0;
	letter = kl_text_width(&text, "\xc5\x82", 2U, SIZE, 0);
	if (letter != wanted) {
		printf("U+0142 is %d wide, wanted %d\n", letter, wanted);
		failures++;
	}

	/* A letter the font has is as wide as the letter it is made of; the monospaced font's companion is a pixel narrower. */
	caron = kl_text_width(&text, "\xc5\xa1", 2U, SIZE, 0);
	plain = kl_text_width(&text, "s", 1U, SIZE, 0);
	if (caron != plain && caron + 1 != plain) {
		printf("U+0161 is %d wide, s %d\n", caron, plain);
		failures++;
	}
	kl_text_close(&text);

	/* The answer. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

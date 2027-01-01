/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for kern_text_draw() in src/kern/tty/text-display.c, which draws
 * the bytes of terminal output.  The function and the state it keeps are cut
 * out of the source by tests/text-draw-character-host-test.sh (the file named
 * by TEXT_DRAW_BODY) and compiled here against a backend that records what it
 * is given.  It checks that:
 *   - a backend with a line of its own (draw) gets a '?' for each column a
 *     character of more than one byte takes: two for a wide one, one for a
 *     narrow one, none for a combining mark;
 *   - a byte that belongs to no character, and a character cut short, show
 *     one '?';
 *   - a backend without draw gets every byte as it is, through putc.
 *
 * Run through tests/text-draw-character-host-test.sh.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define KERN_HEADER_DRIVER_ONLY
#include <kern/text-display.h>

#include "kern/tty/tty-column.h"

static const struct kern_text_ops *text_ops;
static char drawn[256];
static size_t drawn_used;
static unsigned failures;
static unsigned changes;

static const struct kern_text_ops *
ops(void)
{
	return text_ops;
}

static void
text_changed(void)
{
	changes++;
}

static void
record(int character)
{
	if (drawn_used < sizeof(drawn) - 1U)
		drawn[drawn_used++] = (char)character;
}

#ifndef TEXT_DRAW_BODY
#error "TEXT_DRAW_BODY names the text cut out of text-display.c"
#endif
#include TEXT_DRAW_BODY

/* Draws a text and compares what the backend was given. */
static void
check(const char *what, const char *text, const char *expected)
{
	size_t index;

	memset(&text_character, 0, sizeof(text_character));
	memset(drawn, 0, sizeof(drawn));
	drawn_used = 0;
	for (index = 0; text[index] != '\0'; index++)
		kern_text_draw((unsigned char)text[index]);

	if (strcmp(drawn, expected) != 0) {
		printf("FAIL: %s: drew \"%s\", wants \"%s\"\n", what, drawn, expected);
		failures++;
	}
}

int
main(void)
{
	static struct kern_text_ops with_draw;
	static struct kern_text_ops without_draw;

	with_draw.draw = record;
	text_ops = &with_draw;
	check("plain text", "abc\n\t\b\r", "abc\n\t\b\r");
	check("a wide character", "a\xe3\x81\x82" "b", "a??b");
	check("a narrow character of two bytes", "\xc3\xa9", "?");
	check("a character of four bytes", "\xf0\x9f\x98\x80", "??");
	check("a combining mark", "\xe3\x82\x99", "");
	check("a character cut by a letter", "\xe3\x81" "a", "?a");
	check("a character cut by another character", "\xe3\x81\xc3\xa9", "??");
	check("stray bytes", "\x80\xff", "??");

	without_draw.putc = record;
	text_ops = &without_draw;
	check("every byte without draw", "a\xe3\x81\x82", "a\xe3\x81\x82");

	/* No backend draws nothing. */
	text_ops = NULL;
	check("no backend", "a", "");

	if (changes == 0) {
		printf("FAIL: the drawn text was not published\n");
		failures++;
	}

	if (failures != 0) {
		printf("text-draw-character-host-test: %u failure(s)\n", failures);
		return 1;
	}

	printf("text-draw-character-host-test: ok\n");
	return 0;
}

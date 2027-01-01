/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the order the compositor draws a line with Hebrew or Arabic
 * text in (wayland/line-order.c): the code points from the left, and where a
 * caret and a selection stand among them, each character 7 pixels wide.
 *
 *   sh tests/wayland-line-order-host-test.sh
 */

#include "userland/desktop/wayland/line-order.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

struct kl_color_image;

/* The width every character of the caret's and the selection's checks has. */
#define TEST_ADVANCE	7

static int failures;

/* The stubs libkeiland's text.c, which decodes the characters, takes from other layers. */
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

/* A line's code points are those of wanted, count of them. */
static void
check(
	const char *text,
	const uint32_t *wanted,
	unsigned count)
{
	uint32_t points[KWL_LINE_POINTS];
	unsigned got;
	unsigned index;
	int same;

	got = kwl_line_points(text, strlen(text), points);
	same = got == count;
	for (index = 0; same && index < count; index++)
		same = points[index] == wanted[index];
	if (!same) {
		printf("FAIL \"%s\": %u points\n", text, got);
		failures++;
	}
}

/* Reads a line's characters, each TEST_ADVANCE wide. */
static unsigned
read_wide(
	const char *text,
	struct kwl_line_point *points,
	int *base)
{
	unsigned count;
	unsigned index;

	count = kwl_line_read(text, strlen(text), points, base);
	for (index = 0; index < count; index++)
		points[index].advance = TEST_ADVANCE;
	return count;
}

/* The carets before each of a line's characters and after the last stand at wanted, count of them. */
static void
check_carets(
	const char *text,
	const int32_t *wanted,
	unsigned count)
{
	struct kwl_line_point points[KWL_LINE_POINTS];
	unsigned read;
	unsigned number;
	size_t offset;
	int32_t place;
	int base;

	read = read_wide(text, points, &base);
	offset = 0U;
	for (number = 0; number < count; number++) {
		place = kwl_line_caret(points, read, base, offset);
		if (place != wanted[number]) {
			printf("FAIL caret %u of \"%s\": %d, not %d\n", number, text, (int)place, (int)wanted[number]);
			failures++;
		}

		/* The next character's first byte. */
		if (text[offset] == '\0')
			break;
		offset++;
		while (((unsigned char)text[offset] & 0xc0U) == 0x80U)
			offset++;
	}
}

/* The parts of a line that show the bytes from one offset to another are wanted, count of them. */
static void
check_spans(
	const char *text,
	size_t from,
	size_t to,
	const struct kwl_line_span *wanted,
	unsigned count)
{
	struct kwl_line_point points[KWL_LINE_POINTS];
	struct kwl_line_span spans[KWL_LINE_SPANS];
	unsigned read;
	unsigned made;
	unsigned index;
	int same;
	int base;

	read = read_wide(text, points, &base);
	made = kwl_line_spans(points, read, from, to, spans);
	same = made == count;
	for (index = 0; same && index < count; index++)
		same = spans[index].left == wanted[index].left && spans[index].right == wanted[index].right;
	if (!same) {
		printf("FAIL spans %zu to %zu of \"%s\": %u parts\n", from, to, text, made);
		failures++;
	}
}

/* The caret and the selection in a line of both directions, and in a word with a lam and its alef. */
static void
check_places(void)
{
	static const char both[] = "abc אבג def كتاب ghi";
	static const int32_t both_carets[] = {
		0, 7, 14, 21, 28, 42, 35, 49, 56, 63, 70, 77, 84, 105, 98, 91, 112, 119, 126, 133, 140
	};
	static const int32_t salam_carets[] = { 21, 14, 11, 7, 0 };
	/* "c", the space and the first Hebrew letter: two parts. */
	static const struct kwl_line_span both_spans[] = { { 14, 28 }, { 42, 49 } };
	/* The alef of the one form alone, and the lam with the seen before it. */
	static const struct kwl_line_span alef_span[] = { { 7, 11 } };
	static const struct kwl_line_span lam_span[] = { { 11, 21 } };

	check_carets(both, both_carets, 21U);
	check_carets("سلام", salam_carets, 5U);
	check_spans(both, 2U, 6U, both_spans, 2U);
	check_spans("سلام", 4U, 6U, alef_span, 1U);
	check_spans("سلام", 0U, 4U, lam_span, 1U);
	check_spans(both, 5U, 5U, NULL, 0U);
}

int
main(void)
{
	static const uint32_t hebrew[] = { 't', 'x', 't', '.', '(', '1', ')', ' ', 0x05d1U, 0x05d0U };
	static const uint32_t mixed[] = { 'a', ' ', 0x05d1U, 0x05d0U, ' ', 'b' };
	static const uint32_t arabic[] = { 0xfee1U, 0xfefcU, 0xfeb3U };
	char many[2048];
	uint32_t points[KWL_LINE_POINTS];

	check("plain title", NULL, 0U);
	check("日本語", NULL, 0U);
	check("אב (1).txt", hebrew, 10U);
	check("a אב b", mixed, 6U);
	check("\u200fسلام", arabic, 3U);
	check_places();

	/* A longer line than there is room for stops at the room. */
	memset(many, 'a', sizeof(many));
	memcpy(many, "א", 2U);
	many[sizeof(many) - 1U] = '\0';
	if (kwl_line_points(many, strlen(many), points) != KWL_LINE_POINTS) {
		printf("FAIL the room\n");
		failures++;
	}

	if (failures != 0)
		return 1;
	return 0;
}

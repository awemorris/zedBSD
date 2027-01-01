/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the order the compositor draws a line with Hebrew or Arabic
 * text in (wayland/line-order.c): the code points from the left.
 *
 *   sh tests/wayland-line-order-host-test.sh
 */

#include "userland/desktop/wayland/line-order.h"

#include <keiland/keiland.h>

#include <stdio.h>
#include <string.h>

struct kl_color_image;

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

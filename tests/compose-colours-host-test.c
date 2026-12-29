/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how composed text shows (artwork/compose.h): the range
 * the input method's offsets give, the character cut short at a buffer's
 * end, the choice of the light or the dark set by the text's colour, and the
 * contrast of every ground and ink of the table.  The expected values are
 * worked out by hand from the rules.
 *
 *   sh tests/compose-colours-host-test.sh
 */

#include "userland/desktop/artwork/compose.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned test_checks;
static unsigned test_failed;

static void check(int good, const char *name);
static void check_range(int32_t begin, int32_t end, size_t at, size_t to, int focused, int caret);
static void check_bare(void);
static double luminance(uint32_t color);
static double contrast(uint32_t first, uint32_t second);
static void check_trim(void);
static void check_table(void);

int
main(void)
{
	/*
	 * The text is "あいう": three characters of three bytes each, 9 bytes.
	 * The columns are the offsets given, then begin, end, focused and caret.
	 */
	check_range(3, 6, 3U, 6U, 1, 0);
	check_range(0, 9, 0U, 9U, 1, 0);
	check_range(3, 300, 3U, 9U, 1, 0);
	check_range(300, 400, 9U, 9U, 0, 0);
	check_range(4, 8, 3U, 6U, 1, 0);
	check_range(4, 5, 3U, 3U, 0, 0);
	check_range(3, 3, 3U, 3U, 0, 1);
	check_range(4, 4, 3U, 3U, 0, 1);
	check_range(300, 300, 9U, 9U, 0, 1);
	check_range(6, 3, 6U, 6U, 0, 1);
	check_range(-1, -1, 9U, 9U, 0, 0);
	check_range(-1, 3, 9U, 9U, 0, 0);
	check_range(3, -1, 9U, 9U, 0, 0);

	check_bare();
	check_trim();
	check_table();

	printf("compose-colours: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0U) {
		printf("compose-colours: FAIL\n");
		return 1;
	}
	printf("compose-colours: PASS\n");
	return 0;
}

static void
check(
	int good,
	const char *name)
{
	test_checks++;
	if (good)
		return;
	test_failed++;
	printf("FAIL %s\n", name);
}

/* One row of the range's table, on a text allocated at its exact length so that a read past it is caught. */
static void
check_range(
	int32_t begin,
	int32_t end,
	size_t at,
	size_t to,
	int focused,
	int caret)
{
	struct ka_compose_range range;
	char name[64];
	char *text;

	text = malloc(10U);
	if (text == NULL)
		exit(2);
	memcpy(text, "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86", 10U);
	ka_compose_range_of(text, 9U, begin, end, &range);
	free(text);

	snprintf(name, sizeof(name), "range %d %d", (int)begin, (int)end);
	check(range.begin == at && range.end == to && range.focused == focused && range.caret == caret, name);
}

/* An end of KA_COMPOSE_BARE is a cursor at begin in text on no ground; the other offsets give a ground. */
static void
check_bare(void)
{
	static const char text[] = "\xe3\x81\x82\xe3\x81\x84\xe3\x81\x86";
	struct ka_compose_range range;

	ka_compose_range_of(text, 9U, 3, KA_COMPOSE_BARE, &range);
	check(range.begin == 3U && range.end == 3U && range.caret == 1 && range.focused == 0 && range.bare == 1, "bare: a cursor on no ground");
	ka_compose_range_of(text, 9U, 300, KA_COMPOSE_BARE, &range);
	check(range.begin == 9U && range.caret == 1 && range.bare == 1, "bare: cut to the text held");
	ka_compose_range_of(text, 9U, -1, KA_COMPOSE_BARE, &range);
	check(range.caret == 0 && range.bare == 0, "bare: none without a cursor");
	ka_compose_range_of(text, 9U, 3, 3, &range);
	check(range.bare == 0, "bare: a plain cursor has a ground");
	ka_compose_range_of(text, 9U, 0, 3, &range);
	check(range.bare == 0, "bare: a segment has a ground");
}

/* A character cut short goes; a whole text and an empty one stay. */
static void
check_trim(void)
{
	char text[128];
	size_t length;
	unsigned index;

	/* 32 wide characters are 96 bytes; 95 of them hold 31 and two bytes. */
	for (index = 0U; index < 32U; index++)
		memcpy(text + 3U * index, "\xe3\x81\x82", 3U);
	text[95] = '\0';
	length = ka_compose_trim(text);
	check(length == 93U && strlen(text) == 93U, "trim: a character cut short");

	/* A whole text stays. */
	snprintf(text, sizeof(text), "ab\xe3\x81\x82");
	length = ka_compose_trim(text);
	check(length == 5U && strcmp(text, "ab\xe3\x81\x82") == 0, "trim: a whole text");

	/* A lead byte alone goes; a four-byte character cut after three goes. */
	snprintf(text, sizeof(text), "a\xe3");
	length = ka_compose_trim(text);
	check(length == 1U && strcmp(text, "a") == 0, "trim: a lead byte alone");
	snprintf(text, sizeof(text), "a\xf0\x9f\x98");
	length = ka_compose_trim(text);
	check(length == 1U && strcmp(text, "a") == 0, "trim: four bytes cut after three");

	/* Nothing. */
	text[0] = '\0';
	length = ka_compose_trim(text);
	check(length == 0U && text[0] == '\0', "trim: an empty text");
}

/* The relative luminance of a colour. */
static double
luminance(
	uint32_t color)
{
	static const double weight[3] = { 0.2126, 0.7152, 0.0722 };
	double channel;
	double sum;
	unsigned index;

	sum = 0.0;
	for (index = 0U; index < 3U; index++) {
		channel = (double)((color >> (16U - 8U * index)) & 0xffU) / 255.0;
		if (channel <= 0.03928)
			channel /= 12.92;
		else
			channel = pow((channel + 0.055) / 1.055, 2.4);
		sum += weight[index] * channel;
	}
	return sum;
}

/* The contrast of two colours, 1 to 21. */
static double
contrast(
	uint32_t first,
	uint32_t second)
{
	double a;
	double b;
	double high;
	double low;

	a = luminance(first);
	b = luminance(second);
	high = a > b ? a : b;
	low = a > b ? b : a;
	return (high + 0.05) / (low + 0.05);
}

/* The choice of set and the table's colours and contrasts. */
static void
check_table(void)
{
	const struct ka_compose_colors *light;
	const struct ka_compose_colors *dark;

	/* White and a pale yellow are light text; black, a red and a middle grey are not. */
	check(ka_compose_light(0xffffffU) == 1 && ka_compose_light(0xfffde68aU) == 1, "light: white and pale yellow");
	check(ka_compose_light(0x000000U) == 0 && ka_compose_light(0xffdd0000U) == 0 && ka_compose_light(0xff808080U) == 0, "light: black, red, grey");

	/* The border: a grey of 128 is not light, one of 129 is. */
	check(ka_compose_light(0x808080U) == 0 && ka_compose_light(0x818181U) == 1, "light: the border");

	light = ka_compose_colors_of(0);
	dark = ka_compose_colors_of(1);
	check(light->ground == 0xffb6d2f5U && light->ink == 0xff1f2328U && light->focus_ground == 0xff2563ebU && light->focus_ink == 0xffffffffU, "table: the light set");
	check(dark->ground == 0xff3a5a98U && dark->ink == 0xffdcdfe6U && dark->focus_ground == 0xff93c5fdU && dark->focus_ink == 0xff101828U, "table: the dark set");

	check(contrast(light->ground, light->ink) >= 4.5, "contrast: light reading");
	check(contrast(light->focus_ground, light->focus_ink) >= 4.5, "contrast: light segment");
	check(contrast(dark->ground, dark->ink) >= 4.5, "contrast: dark reading");
	check(contrast(dark->focus_ground, dark->focus_ink) >= 4.5, "contrast: dark segment");
}

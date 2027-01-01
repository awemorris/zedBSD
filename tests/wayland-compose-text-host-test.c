/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the composed text the compositor draws in its own fields
 * (compose-text.c) and of what the title bar's text field takes from the
 * input method: the grounds, characters and cursor recorded from stand-ins of
 * the glass drawing, where a character is 10 pixels wide.  The expected
 * values are worked out by hand from the rules.  The real titlebar-shell.c,
 * with the rest of the compositor faked.
 *
 *   sh tests/wayland-compose-text-host-test.sh
 */

#include "userland/desktop/wayland/titlebar-shell.c"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* A character's width in the stand-in. */
#define TEST_ADVANCE	10

/* The most calls recorded. */
#define TEST_CALLS	512U

/* One recorded call: a rectangle (solid) or a character or string (text). */
struct test_call {
	int solid;
	int x;
	int y;
	int width;
	int height;
	uint32_t color;
	int alpha;
	unsigned kept;
	char text[64];
};

static struct kwl_server test_server;
static struct kwl_object test_surface;
static struct test_call test_calls[TEST_CALLS];
static unsigned test_count;
static unsigned test_checks;
static unsigned test_failed;
static int test_kana_on;

static void test_check(int good, const char *name);
static void test_clear(void);
static unsigned test_of(int solid);
static const struct test_call *test_nth(int solid, unsigned index);
static void test_kana(char *text, unsigned characters);
static void test_draw(const char *text, int32_t begin, int32_t end, int32_t room, const float *ink, int32_t *drawn);
static void test_grounds(void);
static void test_narrow(void);
static void test_appearance(void);
static void test_cursor_bar(void);
static void test_cursor_block(void);
static void test_field_input(void);
static void test_field_drawn(void);

/* The dark ink of a light bar. */
static const float test_ink[4] = { 0.12f, 0.16f, 0.24f, 1.0f };

int
main(void)
{
	test_grounds();
	test_narrow();
	test_appearance();
	test_cursor_bar();
	test_cursor_block();
	test_field_input();
	test_field_drawn();

	printf("wayland-compose-text: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0U) {
		printf("wayland-compose-text: FAIL\n");
		return 1;
	}
	printf("wayland-compose-text: PASS\n");
	return 0;
}

static void
test_check(
	int good,
	const char *name)
{
	test_checks++;
	if (good)
		return;
	test_failed++;
	printf("FAIL %s\n", name);
}

static void
test_clear(void)
{
	test_count = 0U;
}

/* The count of calls of a kind. */
static unsigned
test_of(
	int solid)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid == solid)
			count++;
	}
	return count;
}

/* The nth call of a kind (from 0), or an empty one. */
static const struct test_call *
test_nth(
	int solid,
	unsigned nth)
{
	static struct test_call none;
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid != solid)
			continue;
		if (count == nth)
			return &test_calls[index];
		count++;
	}
	return &none;
}

/* Hiragana, one after another from U+3042, three bytes each. */
static void
test_kana(
	char *text,
	unsigned characters)
{
	unsigned index;
	unsigned code;

	for (index = 0U; index < characters; index++) {
		code = 0x3042U + index % 80U;
		text[3U * index] = (char)(0xe0U | (code >> 12));
		text[3U * index + 1U] = (char)(0x80U | ((code >> 6) & 0x3fU));
		text[3U * index + 2U] = (char)(0x80U | (code & 0x3fU));
	}
	text[3U * characters] = '\0';
}

/* Draws at x 100, baseline 50, with the title bar's places. */
static void
test_draw(
	const char *text,
	int32_t begin,
	int32_t end,
	int32_t room,
	const float *ink,
	int32_t *drawn)
{
	struct ka_compose_range range;
	struct kwl_compose_place place;

	ka_compose_range_of(text, strlen(text), begin, end, &range);
	place.size = SIZE_BAR;
	place.x = 100;
	place.baseline = 50;
	place.room = room;
	place.ground_above = 14;
	place.ground_height = 18;
	place.caret_above = 13;
	place.caret_height = 16;
	place.kana = test_kana_on;
	test_clear();
	*drawn = kwl_compose_text_draw(&test_server, NULL, &place, text, &range, ink);
}

/* Grounds of the reading and the segment, with no gap and no overlap, and each character in its ink. */
static void
test_grounds(void)
{
	const struct test_call *ground;
	const struct test_call *text;
	int32_t drawn;
	unsigned index;
	int good;

	memset(&test_server, 0, sizeof(test_server));
	test_draw("abcdefgh", 3, 6, 1000, test_ink, &drawn);
	test_check(drawn == 80, "all: width");
	test_check(test_of(1) == 3U && test_of(0) == 8U, "all: three grounds, eight characters");
	ground = test_nth(1, 0U);
	test_check(ground->x == 100 && ground->width == 30 && ground->y == 36 && ground->height == 18 && ground->color == 0xb6d2f5U, "all: the reading's ground");
	ground = test_nth(1, 1U);
	test_check(ground->x == 130 && ground->width == 30 && ground->color == 0x2563ebU, "all: the segment's ground");
	ground = test_nth(1, 2U);
	test_check(ground->x == 160 && ground->width == 20 && ground->color == 0xb6d2f5U, "all: the rest's ground");

	good = 1;
	for (index = 0U; index < 8U; index++) {
		text = test_nth(0, index);
		if (text->x != 100 + 10 * (int)index || text->width != 10 || strlen(text->text) != 1U || text->text[0] != (char)('a' + index))
			good = 0;
		if (text->color != ((index >= 3U && index < 6U) ? 0xffffffU : 0x1f2328U))
			good = 0;
	}
	test_check(good, "all: each character once, in its ground's ink");

	/* A whole segment, and a hidden cursor (all the reading's). */
	test_draw("abcd", 0, 4, 1000, test_ink, &drawn);
	test_check(test_of(1) == 1U && test_nth(1, 0U)->color == 0x2563ebU && test_nth(1, 0U)->width == 40, "all: one segment");
	test_draw("abcd", -1, -1, 1000, test_ink, &drawn);
	test_check(test_of(1) == 1U && test_nth(1, 0U)->color == 0xb6d2f5U && test_of(0) == 4U, "all: a hidden cursor");

	/* An opacity fades every colour. */
	{
		float faded[4];

		memcpy(faded, test_ink, sizeof(faded));
		faded[3] = 0.5f;
		test_draw("abcd", 2, 2, 1000, faded, &drawn);
		good = 1;
		for (index = 0U; index < test_count; index++) {
			if (test_calls[index].alpha != 128)
				good = 0;
		}
		test_check(good && test_count > 0U, "all: alpha");
	}
}

/* A text wider than the room: whole characters only, the segment kept in sight. */
static void
test_narrow(void)
{
	static char text[91];
	int32_t drawn;
	unsigned index;
	int good;
	int within;

	test_kana(text, 30U);

	/* The last three characters are the segment: the nine that end with it. */
	test_draw(text, 81, 90, 95, test_ink, &drawn);
	test_check(drawn == 90 && test_of(0) == 9U, "narrow: nine characters");
	test_check(strncmp(test_nth(0, 0U)->text, text + 63, 3) == 0 && strncmp(test_nth(0, 8U)->text, text + 87, 3) == 0, "narrow: the last nine");
	within = 1;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].x < 100 || test_calls[index].x + test_calls[index].width > 195)
			within = 0;
	}
	test_check(within, "narrow: all within the room");
	good = test_of(1) == 2U && test_nth(1, 1U)->color == 0x2563ebU && test_nth(1, 1U)->width == 30 && test_nth(1, 1U)->x == 160;
	test_check(good, "narrow: the segment's ground");

	/* A segment of 12 characters (30 to 66): from its start, nine. */
	test_draw(text, 30, 66, 95, test_ink, &drawn);
	test_check(test_of(0) == 9U && strncmp(test_nth(0, 0U)->text, text + 30, 3) == 0, "narrow: a long segment from its start");

	/* No room, or not one character. */
	test_draw(text, 3, 6, 0, test_ink, &drawn);
	test_check(test_count == 0U && drawn == 0, "narrow: no room");
	test_draw(text, 3, 6, -30, test_ink, &drawn);
	test_check(test_count == 0U && drawn == 0, "narrow: negative room");
	test_draw(text, 3, 3, 5, test_ink, &drawn);
	test_check(test_count == 0U && drawn == 0, "narrow: under one character");

	/* A hidden cursor shows the end; a cursor at the end shows the end and its bar. */
	test_draw(text, -1, -1, 95, test_ink, &drawn);
	test_check(drawn == 90 && strncmp(test_nth(0, 0U)->text, text + 63, 3) == 0 && test_of(1) == 1U, "narrow: a hidden cursor at the end");
	test_draw(text, 90, 90, 95, test_ink, &drawn);
	test_check(test_of(1) == 2U && test_nth(1, 1U)->x == 190 && test_nth(1, 1U)->width == 1, "narrow: the cursor's bar after the last");

	/* A cursor in the middle keeps in sight from the left. */
	test_draw(text, 30, 30, 95, test_ink, &drawn);
	test_check(strncmp(test_nth(0, 0U)->text, text + 3, 3) == 0, "narrow: the cursor at the right end of the room");
}

/* The set follows the ink as it shows: turned over in the dark appearance, unless the colours are kept. */
static void
test_appearance(void)
{
	int32_t drawn;
	unsigned index;
	int good;

	memset(&test_server, 0, sizeof(test_server));
	test_server.dark = 1U;
	test_draw("abcd", 0, 2, 1000, test_ink, &drawn);
	test_check(test_nth(1, 0U)->color == 0x93c5fdU && test_nth(1, 1U)->color == 0x3a5a98U, "dark: the dark set");
	good = 1;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].kept != 1U)
			good = 0;
	}
	test_check(good && test_server.keep_colours == 0U, "dark: kept while drawing, restored after");

	test_server.keep_colours = 1U;
	test_draw("abcd", 0, 2, 1000, test_ink, &drawn);
	test_check(test_nth(1, 0U)->color == 0x2563ebU && test_nth(1, 1U)->color == 0xb6d2f5U, "kept colours: the light set");
	test_check(test_server.keep_colours == 1U, "kept colours: restored after");

	/* A light ink in the light appearance takes the dark set. */
	memset(&test_server, 0, sizeof(test_server));
	{
		static const float white[4] = { 0.95f, 0.95f, 0.97f, 1.0f };

		test_draw("abcd", 2, 2, 1000, white, &drawn);
		test_check(test_nth(1, 0U)->color == 0x3a5a98U, "light ink: the dark set");
	}
}

/* The input method's cursor in the composed text. */
static void
test_cursor_bar(void)
{
	const struct test_call *bar;
	int32_t drawn;

	memset(&test_server, 0, sizeof(test_server));
	test_draw("abcdefgh", 3, 3, 1000, test_ink, &drawn);
	bar = test_nth(1, 1U);
	test_check(test_of(1) == 2U && bar->x == 130 && bar->y == 37 && bar->height == 16 && bar->color == 0x1f2328U, "cursor: its bar in the ink");
	test_draw("abcdefgh", 3, 5, 1000, test_ink, &drawn);
	test_check(test_of(1) == 3U, "cursor: none while a segment is converted");
}

/* In kana input the cursor is a block over its character, reversed, and after the last one the caller's. */
static void
test_cursor_block(void)
{
	const struct test_call *block;
	const struct test_call *again;
	int32_t drawn;

	memset(&test_server, 0, sizeof(test_server));
	test_kana_on = 1;

	/* A text on no ground: each character in the field's ink, kept colours not asked for, and nothing solid with room after. */
	test_draw("abcd", 4, -2, 1000, test_ink, &drawn);
	test_check(test_of(1) == 0U && test_of(0) == 4U && test_nth(0, 0U)->color == 0x1f293dU && test_nth(0, 3U)->kept == 0U, "bare: in the ink on no ground");
	test_draw("abcd", 1, -2, 1000, test_ink, &drawn);
	test_check(test_of(1) == 1U && test_nth(1, 0U)->x == 110 && test_nth(1, 0U)->width == 10 && test_nth(0, 4U)->color == 0xffffffU, "bare: the block inside it");

	/* At "d": a block of its width in the ink, the grounds first, and "d" again over it. */
	test_draw("abcdefgh", 3, 3, 1000, test_ink, &drawn);
	block = test_nth(1, 1U);
	again = test_nth(0, 8U);
	test_check(test_of(1) == 2U && block->x == 130 && block->width == 10 && block->y == 37 && block->height == 16 && block->color == 0x1f293dU, "block: over the cursor's character in the ink");
	test_check(test_of(0) == 9U && again->x == 130 && strcmp(again->text, "d") == 0 && again->color == 0xffffffU, "block: the character again in the opposite");

	/* After the last one with room left: none here (the caller's). */
	test_draw("abcd", 4, 4, 1000, test_ink, &drawn);
	test_check(test_of(1) == 1U && test_of(0) == 4U, "block: none after the last");

	/* With the room filled by the text, the bar. */
	test_draw("abcd", 4, 4, 40, test_ink, &drawn);
	test_check(test_of(1) == 2U && test_nth(1, 1U)->width == 1, "block: the bar where there is no room");

	/* A segment being converted: no cursor. */
	test_draw("abcdefgh", 3, 5, 1000, test_ink, &drawn);
	test_check(test_of(1) == 3U && test_of(0) == 8U, "block: none while a segment is converted");

	test_kana_on = 0;
}

/* What the field keeps from the input method. */
static void
test_field_input(void)
{
	static char text[4201];
	struct shell_field *field;

	memset(&test_server, 0, sizeof(test_server));
	field = &shell_titlebar.field;
	field->surface = &test_surface;
	field->length = 0U;
	field->cursor = 0U;
	field->anchor = 0U;

	/* A long one: 100 characters of three bytes. */
	test_kana(text, 100U);
	kwl_titlebar_field_input(&test_server, text, 30, 33, NULL, 0U, 0U);
	test_check(field->preedit_range.focused == 1 && field->preedit_range.begin == 30U && field->preedit_range.end == 33U, "input: the segment");
	kwl_titlebar_field_input(&test_server, text, 400, 500, NULL, 0U, 0U);
	test_check(field->preedit_range.focused == 0 && field->preedit_range.caret == 0 && field->preedit_range.begin == 300U, "input: a range past the end");
	kwl_titlebar_field_input(&test_server, text, 31, 34, NULL, 0U, 0U);
	test_check(field->preedit_range.focused == 1 && field->preedit_range.begin == 30U && field->preedit_range.end == 33U, "input: offsets inside a character");
	kwl_titlebar_field_input(&test_server, text, -1, -1, NULL, 0U, 0U);
	test_check(field->preedit_range.focused == 0 && field->preedit_range.caret == 0, "input: hidden");

	/* One longer than the field keeps: cut at a character's end. */
	test_kana(text, 1400U);
	kwl_titlebar_field_input(&test_server, text, 0, 3, NULL, 0U, 0U);
	test_check(strlen(field->preedit) <= FIELD_PREEDIT_MAX && strlen(field->preedit) % 3U == 0U, "input: cut at a character");

	field->preedit[0] = '\0';
}

/* The field drawn: the text before the cursor, the composed text at it, the text after it from the composed text's right end. */
static void
test_field_drawn(void)
{
	static char text[301];
	struct shell_field *field;
	const struct test_call *call;
	unsigned index;
	int within;

	memset(&test_server, 0, sizeof(test_server));
	field = &shell_titlebar.field;
	field->surface = &test_surface;
	strcpy(field->text, "abcd");
	field->length = 4U;
	field->cursor = 2U;
	field->anchor = 2U;
	field->scroll = 0U;
	kwl_titlebar_field_input(&test_server, "xy", 2, 2, NULL, 0U, 0U);
	test_clear();
	shell_draw_field_text(&test_server, NULL, 0, 20, 300, test_ink, 1.0f);
	test_check(test_of(0) == 4U, "drawn: before, two composed, after");
	call = test_nth(0, 0U);
	test_check(call->x == 0 && strcmp(call->text, "ab") == 0, "drawn: the text before");
	test_check(test_nth(0, 1U)->x == 20 && strcmp(test_nth(0, 1U)->text, "x") == 0 && test_nth(0, 2U)->x == 30, "drawn: the composed text at the cursor");
	test_check(test_nth(0, 3U)->x == 40 && strcmp(test_nth(0, 3U)->text, "cd") == 0, "drawn: the text after");
	test_check(test_nth(1, 1U)->x == 40, "drawn: the composed text's cursor");

	/* Composed text wider than the field: only whole characters of it, and no text after. */
	test_kana(text, 100U);
	kwl_titlebar_field_input(&test_server, text, 270, 273, NULL, 0U, 0U);
	test_clear();
	shell_draw_field_text(&test_server, NULL, 0, 20, 200, test_ink, 1.0f);
	within = 1;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].x < 0 || test_calls[index].x + test_calls[index].width > 201)
			within = 0;
	}
	test_check(test_of(0) == 20U && within, "drawn: a long composed text within the field");
	call = test_nth(1, 1U);
	test_check(call->color == 0x2563ebU && call->width == 10 && call->x == 190, "drawn: its segment in sight");

	/* Nothing composed: the whole line and the field's cursor, as ever. */
	kwl_titlebar_field_input(&test_server, "", 0, 0, NULL, 0U, 0U);
	test_clear();
	shell_draw_field_text(&test_server, NULL, 0, 20, 300, test_ink, 1.0f);
	test_check(test_of(0) == 1U && strcmp(test_nth(0, 0U)->text, "abcd") == 0, "drawn: nothing composed, one text");
	test_check(test_of(1) == 1U && test_nth(1, 0U)->x == 20, "drawn: the field's cursor");
}

/* The stand-ins of the glass drawing. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	int32_t width;

	(void)server;
	(void)size;
	width = 0;
	for (; *text != '\0'; text++) {
		if (((unsigned char)*text & 0xc0U) != 0x80U)
			width += TEST_ADVANCE;
	}
	return width;
}

/* The texts here have no right-to-left characters. */
int32_t
glass_text_caret(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	size_t offset)
{
	(void)server;
	(void)size;
	(void)text;
	(void)offset;
	return -1;
}

unsigned
glass_text_spans(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	size_t from,
	size_t to,
	struct kwl_line_span *spans)
{
	(void)server;
	(void)size;
	(void)text;
	(void)from;
	(void)to;
	(void)spans;
	return 0U;
}

void
glass_draw_text(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_call *call;

	(void)command;
	if (test_count == TEST_CALLS)
		return;
	call = &test_calls[test_count++];
	call->solid = 0;
	call->x = x;
	call->y = baseline;
	call->width = glass_text_width(server, size, text);
	if (call->width > limit)
		call->width = limit;
	call->height = 0;
	call->color = (uint32_t)(color[0] * 255.0f + 0.5f) << 16;
	call->color |= (uint32_t)(color[1] * 255.0f + 0.5f) << 8;
	call->color |= (uint32_t)(color[2] * 255.0f + 0.5f);
	call->alpha = (int)(color[3] * 255.0f + 0.5f);
	call->kept = server->keep_colours;
	snprintf(call->text, sizeof(call->text), "%s", text);
}

void
glass_draw_solid(
	struct kwl_server *server,
	struct kwl_list *command,
	float x,
	float y,
	float width,
	float height,
	float radius,
	const float *color)
{
	struct test_call *call;

	(void)command;
	(void)radius;
	if (test_count == TEST_CALLS)
		return;
	call = &test_calls[test_count++];
	call->solid = 1;
	call->x = (int)x;
	call->y = (int)y;
	call->width = (int)width;
	call->height = (int)height;
	call->color = (uint32_t)(color[0] * 255.0f + 0.5f) << 16;
	call->color |= (uint32_t)(color[1] * 255.0f + 0.5f) << 8;
	call->color |= (uint32_t)(color[2] * 255.0f + 0.5f);
	call->alpha = (int)(color[3] * 255.0f + 0.5f);
	call->kept = server->keep_colours;
	call->text[0] = '\0';
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	unsigned previous;

	previous = server->keep_colours;
	server->keep_colours = 1U;
	return previous;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	server->keep_colours = previous;
}

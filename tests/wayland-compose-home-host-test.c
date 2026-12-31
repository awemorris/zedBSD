/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the composed text Home's search takes and draws: what it
 * keeps of a text longer than its room, and the segment it shows.  The real
 * home.c and compose-text.c, with the glass drawing faked; a character is 10
 * pixels wide.  The expected values are worked out by hand.
 *
 *   sh tests/wayland-compose-text-host-test.sh
 */

#include "userland/desktop/wayland/home.c"

#include <stdio.h>
#include <string.h>

#define TEST_ADVANCE	10
#define TEST_CALLS	256U

struct test_call {
	int solid;
	int x;
	int y;
	int width;
	int height;
	uint32_t color;
};

static struct kwl_server test_server;
static struct test_call test_calls[TEST_CALLS];
static unsigned test_count;
static unsigned test_checks;
static unsigned test_failed;

static void test_check(int good, const char *name);
static void test_kana(char *text, unsigned characters);
static void test_block(void);
static void test_shared_picture(void);
static const struct test_call *test_focus(void);

int
main(void)
{
	static char text[121];
	const struct test_call *focus;
	unsigned characters;

	memset(&test_server, 0, sizeof(test_server));
	test_server.width = 1280U;

	/* 40 characters of three bytes are 120 bytes; 95 are kept, which hold 31 (93 bytes). */
	test_kana(text, 40U);
	kwl_home_field_input(&test_server, text, 90, 120, NULL, 0U);
	test_check(strlen(test_server.home_preedit) == 93U, "home: kept at a character's end");
	test_check(test_server.home_preedit_range.focused == 1 && test_server.home_preedit_range.begin == 90U && test_server.home_preedit_range.end == 93U, "home: the segment cut to what was kept");

	/* Drawn: the composed text of 310 pixels centred, its last character in the segment's colours. */
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	focus = test_focus();
	characters = test_count;
	test_check(focus != NULL && focus->width == 10 && focus->x == (1280 - 310) / 2 + 300 && focus->height == 25, "home: the segment's ground");
	test_check(focus != NULL && focus->y == KWL_GLASS_BAR + 44 + 28 - 19, "home: its place");
	test_check(characters > 31U, "home: the characters drawn");

	/* A segment past what was kept: none. */
	kwl_home_field_input(&test_server, text, 96, 120, NULL, 0U);
	test_check(test_server.home_preedit_range.focused == 0 && test_server.home_preedit_range.caret == 0 && test_server.home_preedit_range.begin == 93U, "home: a segment past the kept text");
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	test_check(test_focus() == NULL, "home: no segment's ground");

	/* A cursor in the middle of a character. */
	kwl_home_field_input(&test_server, "\xe3\x81\x82\xe3\x81\x84", 4, 4, NULL, 0U);
	test_check(test_server.home_preedit_range.caret == 1 && test_server.home_preedit_range.begin == 3U, "home: a cursor on a character's start");

	/* Nothing composed: nothing of it is drawn. */
	kwl_home_field_input(&test_server, "", 0, 0, NULL, 0U);
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	test_check(test_focus() == NULL && test_count == 2U, "home: the pill and the search only");

	test_block();
	test_shared_picture();

	printf("wayland-compose-home: %u checks, %u failures\n", test_checks, test_failed);
	if (test_failed != 0U) {
		printf("wayland-compose-home: FAIL\n");
		return 1;
	}
	printf("wayland-compose-home: PASS\n");
	return 0;
}

/* In kana input the search's cursor is a block after the text typed, the text staying where it was. */
static void
test_block(void)
{
	static struct kwl_ime ime;
	const struct test_call *block;
	unsigned index;

	/* "ab" typed (20 pixels), kana: one 24 pixel character after it, where the composed text's cursor stands. */
	test_server.ime = &ime;
	ime.field_mode = KWL_IME_MODE_KANA;
	test_server.home_query_length = 2U;
	memcpy(test_server.home_query, "ab", 3U);
	test_server.home_preedit[0] = '\0';
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	block = NULL;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].height == 19)
			block = &test_calls[index];
	}
	test_check(block != NULL && block->width == 24 && block->x == (1280 - 20) / 2 + 20 && block->y == KWL_GLASS_BAR + 44 + 28 - 17, "home: the block after the text");
	test_check(test_count == 3U && test_calls[0].width == 20 + 24 + 44 && test_calls[1].x == (1280 - 20) / 2, "home: the pill covers it, the text stays");

	/* Direct input, or nothing typed: no block. */
	ime.field_mode = KWL_IME_MODE_DIRECT;
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	test_check(test_count == 2U, "home: direct input draws no block");
	ime.field_mode = KWL_IME_MODE_KANA;

	/* "ab" typed (20 pixels) and "\xe3\x81\x82" composed (10): the block after both, the pill covering it. */
	kwl_home_field_input(&test_server, "\xe3\x81\x82", 3, 3, NULL, 0U);
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	block = NULL;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].width == 24)
			block = &test_calls[index];
	}
	test_check(block != NULL && block->x == (1280 - 30) / 2 + 30 && block->y == KWL_GLASS_BAR + 44 + 28 - 17, "home: composing, the block after the composed text");
	test_check(test_calls[0].solid && test_calls[0].width == 30 + 24 + 44, "home: composing, the pill covers it");

	/* Nothing typed yet, composing: the block is shown too. */
	kwl_home_field_input(&test_server, "\xe3\x81\x82", 3, 3, NULL, 0U);
	test_server.home_query_length = 0U;
	test_server.home_query[0] = '\0';
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	block = NULL;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].width == 24)
			block = &test_calls[index];
	}
	test_check(block != NULL && block->x == (1280 - 10) / 2 + 10, "home: only a composed text, the block after it");

	/* The cursor inside the composed text: its character's width, no block after it. */
	kwl_home_field_input(&test_server, "\xe3\x81\x82\xe3\x81\x84", 3, 3, NULL, 0U);
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	block = NULL;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].width == 24)
			block = &test_calls[index];
	}
	test_check(block == NULL, "home: a cursor inside has no block after");
	block = NULL;
	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].height == 19)
			block = &test_calls[index];
	}
	test_check(block != NULL && block->width == 10 && block->x == (1280 - 20) / 2 + 10, "home: the block over the composed character");
	kwl_home_field_input(&test_server, "", 0, 0, NULL, 0U);
	test_count = 0U;
	home_draw_search(&test_server, NULL, 1.0f);
	test_check(test_count == 2U, "home: an empty search draws no block");
	test_server.ime = NULL;
}

/* Whose window an application ID names, when Files and Remote Files share a picture. */
static void
test_shared_picture(void)
{
	unsigned count;

	/* A list of three, the third started through another program. */
	count = home_app_count;
	(void)snprintf(home_apps[0].command, sizeof(home_apps[0].command), "/usr/bin/files");
	(void)snprintf(home_apps[1].command, sizeof(home_apps[1].command), "/usr/bin/remotefiles");
	(void)snprintf(home_apps[2].command, sizeof(home_apps[2].command), "/usr/bin/klsudo -n installer");
	home_app_count = 3U;

	/* Each one's window is its own and the other's is not. */
	test_check(!home_window_is_other(0U, "files"), "home: files is Files'");
	test_check(home_window_is_other(1U, "files"), "home: files is not Remote Files'");
	test_check(!home_window_is_other(1U, "remotefiles"), "home: remotefiles is Remote Files'");
	test_check(home_window_is_other(0U, "remotefiles"), "home: remotefiles is not Files'");

	/* An ID that names no program is left to the picture. */
	test_check(!home_window_is_other(2U, "installer"), "home: installer is told by its picture");
	home_app_count = count;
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
test_kana(
	char *text,
	unsigned characters)
{
	unsigned index;
	unsigned code;

	for (index = 0U; index < characters; index++) {
		code = 0x3042U + index;
		text[3U * index] = (char)(0xe0U | (code >> 12));
		text[3U * index + 1U] = (char)(0x80U | ((code >> 6) & 0x3fU));
		text[3U * index + 2U] = (char)(0x80U | (code & 0x3fU));
	}
	text[3U * characters] = '\0';
}

/* The rectangle in the light set's segment colour, or NULL. */
static const struct test_call *
test_focus(void)
{
	unsigned index;

	for (index = 0U; index < test_count; index++) {
		if (test_calls[index].solid && test_calls[index].color == 0x2563ebU)
			return &test_calls[index];
	}
	return NULL;
}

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
	(void)limit;
	(void)color;
	if (test_count == TEST_CALLS)
		return;
	call = &test_calls[test_count++];
	call->solid = 0;
	call->x = x;
	call->y = baseline;
	call->width = glass_text_width(server, size, text);
	call->height = 0;
	call->color = 0U;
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

	(void)server;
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

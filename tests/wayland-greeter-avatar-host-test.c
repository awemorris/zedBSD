/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the picture of the person on the login and lock screens
 * (userland/desktop/wayland/greeter.c): the card's circle shows the whole
 * first character of the name shown, so that a name in Japanese or with an
 * accented first letter shows that character and not a part of its bytes.
 *
 * The drawing and the translation are faked here; the line drawn in the
 * circle's size is what is looked at.
 *
 * Built and run by wayland-greeter-avatar-host-test.sh.
 */

#include "userland/desktop/wayland/greeter.c"

#include <stdio.h>
#include <string.h>

/* The server drawn into. */
static struct kwl_server test_server;

/* What was last drawn in the circle's size, and how many lines were. */
static char test_initial[64];
static unsigned test_initials;

/* The failures and the checks made. */
static unsigned test_failures;
static unsigned test_checks;

static void test_letter(const char *shown, const char *expected);
static void test_check(int passed, const char *what);

/* Runs the names. */
int
main(
	void)
{
	/* The card of one user, nothing typed or said. */
	test_server.glass = 1;
	greeter_user_count = 1U;
	greeter_selected = 0U;
	greeter_style = KL_BACKEND_STYLE_PASSWORD;

	/* A letter of the alphabet, made capital. */
	test_letter("alice", "A");
	test_letter("Bob Smith", "B");

	/* A kanji of three bytes, a kana, a letter of two bytes and a character of four. */
	test_letter("\xe5\xb1\xb1\xe7\x94\xb0", "\xe5\xb1\xb1");
	test_letter("\xe3\x81\x95\xe3\x81\x8f\xe3\x82\x89", "\xe3\x81\x95");
	test_letter("\xc3\xa9lise", "\xc3\xa9");
	test_letter("\xf0\xa0\xae\xb7\xe7\x94\xb0", "\xf0\xa0\xae\xb7");

	/* The result. */
	printf("%u checks, %u failed\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded. */
	return 0;
}

/* Draws the card for a name shown and checks the character in its circle. */
static void
test_letter(
	const char *shown,
	const char *expected)
{
	struct greeter_layout layout;
	int same;

	/* The user and a card with a circle. */
	snprintf(greeter_users[0].name, sizeof(greeter_users[0].name), "%s", "user");
	snprintf(greeter_users[0].shown, sizeof(greeter_users[0].shown), "%s", shown);
	memset(&layout, 0, sizeof(layout));
	layout.card[2] = 360;
	layout.card[3] = 320;
	layout.column[1] = 312;
	layout.avatar[2] = GREETER_AVATAR;
	layout.avatar[3] = GREETER_AVATAR;
	layout.field[2] = 250;
	layout.field[3] = 44;
	layout.login[0] = 258;
	layout.login[2] = 52;

	/* Draws it and reads the circle's line. */
	test_initial[0] = '\0';
	test_initials = 0U;
	greeter_draw_card(&test_server, NULL, &layout);
	test_check(test_initials == 1U, "one line in the circle");
	same = strcmp(test_initial, expected);
	test_check(same == 0, shown);
}

/* Counts one check and says a failed one. */
static void
test_check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		printf("FAIL %s: drawn \"%s\"\n", what, test_initial);
	}
}

/* The text is as it is. */
const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

/* A shape is not looked at. */
void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	memset(shape, 0, sizeof(*shape));
}

void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	(void)shape;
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
	(void)server;
	(void)command;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)radius;
	(void)color;
}

/* A character of the fake font is 8 wide. */
int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return 8 * (int32_t)strlen(text);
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
	(void)server;
	(void)command;
	(void)size;
	(void)x;
	(void)baseline;
	(void)text;
	(void)limit;
	(void)color;
}

/* The circle's line is kept. */
void
glass_draw_text_middle(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)server;
	(void)command;
	(void)x;
	(void)baseline;
	(void)limit;
	(void)color;
	if (size == SIZE_ICON) {
		snprintf(test_initial, sizeof(test_initial), "%s", text);
		test_initials++;
	}
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	(void)server;
	return 0U;
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	(void)server;
	(void)previous;
}

void
kwl_hover_probe(
	struct kwl_server *server,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	(void)server;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
}

void
kwl_keypad_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_keypad *pad,
	const struct kwl_keypad_key *keys,
	size_t count,
	float opacity)
{
	(void)server;
	(void)command;
	(void)pad;
	(void)keys;
	(void)count;
	(void)opacity;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the drawing of the card that confirms who the person is
 * and takes their new PIN (userland/desktop/wayland/confirm-draw.c, with the
 * real confirm-form.c and text-wrap.c): what each step shows, that nothing
 * typed is ever given to the text drawing, the dots of what was typed, that
 * a step that waits has no field, arrow or keypad, that an empty place is
 * not drawn, and the marks of hover, the keys' focus and a dimmed Cancel.
 *
 * The drawing, the fonts, the clock, the translation and the account are
 * faked here: every shape and line drawn is recorded.
 *
 * Built and run by wayland-confirm-draw-host-test.sh.
 */

#include "userland/desktop/wayland/confirm-draw.c"

#include "userland/desktop/wayland/glass.h"
#include "userland/desktop/wayland/lock-keypad-draw.h"

#include <pwd.h>
#include <stdio.h>
#include <string.h>

/* The most shapes and lines a card draws. */
#define TEST_SHAPES	256
#define TEST_TEXTS	64

/* One shape drawn: its mode, box, color, radius, thickness and opacity, and whether the accent was kept. */
struct test_shape {
	float mode;
	float x;
	float y;
	float width;
	float height;
	float radius;
	float soft;
	float opacity;
	float color[4];
	int kept;
};

/* One line of text drawn: its words, size, place, color and whether the accent was kept. */
struct test_text {
	char words[512];
	enum glass_size size;
	int32_t x;
	int32_t baseline;
	int32_t limit;
	float color[4];
	int kept;
};

/* What was drawn since the last clearing. */
static struct test_shape test_shapes[TEST_SHAPES];
static unsigned test_shape_count;
static struct test_text test_texts[TEST_TEXTS];
static unsigned test_text_count;
static unsigned test_glyphs;
static size_t test_keypad_keys;
static unsigned test_keypads;
static float test_keypad_opacity;

/* The depth the accent is kept at. */
static int test_kept;

/* The server, the form and the view drawn. */
static struct kwl_server test_server;
static struct kwl_confirm_form test_form;
static struct kwl_keypad test_pad;
static struct kwl_confirm_view test_view;

/* The account. */
static struct passwd test_account;

static unsigned test_checks;
static unsigned test_failures;

uint64_t
kwl_milliseconds(
	void)
{
	return 5000U;
}

const char *
kl_tr(
	const char *msgid)
{
	return msgid;
}

struct passwd *
getpwuid(
	uid_t uid)
{
	static char name[] = "aoi";
	static char gecos[] = "Aoi Tanaka,,,";

	(void)uid;
	test_account.pw_name = name;
	test_account.pw_gecos = gecos;
	return &test_account;
}

unsigned
kwl_accent_as_is(
	struct kwl_server *server)
{
	(void)server;
	test_kept++;
	return (unsigned)(test_kept - 1);
}

void
kwl_accent_done(
	struct kwl_server *server,
	unsigned previous)
{
	(void)server;
	test_kept = (int)previous;
}

void
glass_shape_init(
	struct glass_shape *shape,
	float x,
	float y,
	float width,
	float height)
{
	memset(shape, 0, sizeof(*shape));
	shape->quad[0] = x;
	shape->quad[1] = y;
	shape->quad[2] = width;
	shape->quad[3] = height;
	memcpy(shape->box, shape->quad, sizeof(shape->box));
	shape->opacity = 1.0f;
}

/* Records one shape. */
static void
test_record_shape(
	float mode,
	float x,
	float y,
	float width,
	float height,
	float radius,
	float soft,
	float opacity,
	const float *color)
{
	struct test_shape *shape;

	if (test_shape_count >= TEST_SHAPES)
		return;
	shape = &test_shapes[test_shape_count++];
	shape->mode = mode;
	shape->x = x;
	shape->y = y;
	shape->width = width;
	shape->height = height;
	shape->radius = radius;
	shape->soft = soft;
	shape->opacity = opacity;
	memcpy(shape->color, color, sizeof(shape->color));
	shape->kept = test_kept;
}

void
glass_shape_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct glass_shape *shape)
{
	(void)server;
	(void)command;
	test_record_shape(shape->mode, shape->box[0], shape->box[1], shape->box[2], shape->box[3], shape->radius, shape->soft, shape->opacity, shape->color);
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
	test_record_shape(MODE_SOLID, x, y, width, height, radius, 0.0f, 1.0f, color);
}

int32_t
glass_text_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text)
{
	(void)server;
	(void)size;
	return (int32_t)strlen(text) * 7;
}

/* Records one line of text. */
static void
test_record_text(
	enum glass_size size,
	int32_t x,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	struct test_text *line;

	if (test_text_count >= TEST_TEXTS)
		return;
	line = &test_texts[test_text_count++];
	snprintf(line->words, sizeof(line->words), "%s", text);
	line->size = size;
	line->x = x;
	line->baseline = baseline;
	line->limit = limit;
	memcpy(line->color, color, sizeof(line->color));
	line->kept = test_kept;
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
	test_record_text(size, x, baseline, text, limit, color);
}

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
	test_record_text(size, x, baseline, text, limit, color);
}

void
glass_draw_text_centred(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	int32_t centre,
	int32_t baseline,
	const char *text,
	int32_t limit,
	const float *color)
{
	(void)server;
	(void)command;
	test_record_text(size, centre, baseline, text, limit, color);
}

void
glass_draw_glyph(
	struct kwl_server *server,
	struct kwl_list *command,
	enum glass_size size,
	unsigned index,
	int32_t x,
	int32_t baseline,
	const float *color)
{
	(void)server;
	(void)command;
	(void)size;
	(void)index;
	(void)x;
	(void)baseline;
	(void)color;
	test_glyphs++;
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
	test_keypads++;
	test_keypad_keys = count;
	test_keypad_opacity = opacity;
}

/* Counts one check and says when it fails. */
static void
test_check(
	const char *name,
	int ok)
{
	test_checks++;
	if (!ok) {
		test_failures++;
		printf("FAIL %s\n", name);
	}
}

/* Tells whether a color is near the given one. */
static int
test_color(
	const float *color,
	float red,
	float green,
	float blue,
	float alpha)
{
	if (color[0] < red - 0.01f || color[0] > red + 0.01f)
		return 0;
	if (color[1] < green - 0.01f || color[1] > green + 0.01f)
		return 0;
	if (color[2] < blue - 0.01f || color[2] > blue + 0.01f)
		return 0;
	if (color[3] < alpha - 0.01f || color[3] > alpha + 0.01f)
		return 0;
	return 1;
}

/* Gives the line drawn with exactly these words, or NULL. */
static const struct test_text *
test_words(
	const char *words)
{
	unsigned i;

	for (i = 0; i < test_text_count; i++) {
		if (strcmp(test_texts[i].words, words) == 0)
			return &test_texts[i];
	}
	return NULL;
}

/* Gives the first line drawn that starts with these words, or NULL. */
static const struct test_text *
test_line_starting(
	const char *words)
{
	unsigned i;

	for (i = 0; i < test_text_count; i++) {
		if (strncmp(test_texts[i].words, words, strlen(words)) == 0)
			return &test_texts[i];
	}
	return NULL;
}

/* Gives the shape drawn at exactly this box and mode, or NULL. */
static const struct test_shape *
test_shape_at(
	float mode,
	float x,
	float y,
	float width,
	float height)
{
	unsigned i;

	for (i = 0; i < test_shape_count; i++) {
		if (test_shapes[i].mode == mode &&
		    test_shapes[i].x == x &&
		    test_shapes[i].y == y &&
		    test_shapes[i].width == width &&
		    test_shapes[i].height == height)
			return &test_shapes[i];
	}
	return NULL;
}

/* Counts the dots of what was typed. */
static unsigned
test_dots(void)
{
	unsigned i;
	unsigned count;

	count = 0;
	for (i = 0; i < test_shape_count; i++) {
		if (test_shapes[i].width == 10.0f && test_shapes[i].height == 10.0f &&
		    test_shapes[i].y == 354.0f)
			count++;
	}
	return count;
}

/* Sets a rectangle. */
static void
test_rect(
	int32_t *rect,
	int32_t x,
	int32_t y,
	int32_t width,
	int32_t height)
{
	rect[0] = x;
	rect[1] = y;
	rect[2] = width;
	rect[3] = height;
}

/*
 * Lays the view out as the dialog does: a step with a field has the field,
 * arrow, message and keypad; a step that waits has one place for them all;
 * the proof with two ways lists them.
 */
static void
test_layout(void)
{
	struct kwl_confirm_layout *layout;
	int takes;

	layout = &test_view.layout;
	memset(layout, 0, sizeof(*layout));
	test_rect(layout->card, 414, 177, 380, 516);
	test_rect(layout->title, 442, 201, 324, 26);
	test_rect(layout->line, 442, 229, 324, 40);
	test_rect(layout->person, 442, 283, 324, 40);
	takes = kwl_confirm_form_takes_text(&test_form);
	if (takes) {
		test_rect(layout->field, 442, 337, 264, 44);
		test_rect(layout->enter, 714, 337, 52, 44);
		test_rect(layout->message, 442, 391, 324, 38);
		layout->key_count = 12U;
	} else {
		test_rect(layout->field, 442, 337, 324, 268);
	}
	if (test_form.step == KWL_CONFIRM_PROVE && test_form.ways == (KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_PIN)) {
		test_rect(layout->ways[0], 442, 621, 158, 40);
		test_rect(layout->ways[1], 608, 621, 158, 40);
		layout->way_bits[0] = KWL_CONFIRM_WAY_PASSWORD;
		layout->way_bits[1] = KWL_CONFIRM_WAY_PIN;
		layout->way_count = 2U;
	}
	test_rect(layout->cancel, 540, 671, 128, 36);
}

/* Draws the view after clearing the record. */
static void
test_draw(void)
{
	test_shape_count = 0U;
	test_text_count = 0U;
	test_glyphs = 0U;
	test_keypads = 0U;
	test_keypad_keys = 0U;
	test_kept = 0;
	test_view.form = &test_form;
	test_view.keypad = &test_pad;
	kwl_confirm_draw(&test_server, NULL, &test_view);
}

/* Lays out and draws. */
static void
test_frame(void)
{
	test_layout();
	test_draw();
}

/* Checks that nothing typed or kept of a secret is in any line drawn. */
static void
test_no_secret(
	const char *name)
{
	static const char *const secrets[] = { "918273", "4650", "Hq7secretpw", "ZQSECRET" };
	unsigned i;
	unsigned j;
	int found;

	found = 0;
	for (i = 0; i < test_text_count; i++) {
		for (j = 0; j < sizeof(secrets) / sizeof(secrets[0]); j++) {
			if (strstr(test_texts[i].words, secrets[j]) != NULL)
				found = 1;
		}
	}
	test_check(name, !found && test_glyphs == 0U);
}

/* Types a string. */
static void
test_type(
	const char *text)
{
	while (*text != '\0')
		kwl_confirm_form_type(&test_form, *text++);
}

/* The proof: the title, the line, the person, the field, the dots, the ways and Cancel. */
static void
test_prove(void)
{
	const struct test_text *line;
	const struct test_shape *shape;

	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN);
	kwl_confirm_form_ask(&test_form, KWL_CONFIRM_WAY_PASSWORD | KWL_CONFIRM_WAY_PIN, KWL_CONFIRM_WAY_PIN);
	test_frame();

	shape = test_shape_at(MODE_GLASS, 414.0f, 177.0f, 380.0f, 516.0f);
	test_check("the card is glass", shape != NULL && test_color(shape->color, 1.0f, 1.0f, 1.0f, 0.80f) && shape->radius == 22.0f);
	line = test_words("Confirm it is you");
	test_check("the title", line != NULL && line->size == SIZE_SIGN && line->x == 604);
	line = test_words("To change the Secure PIN");
	test_check("the line", line != NULL && line->size == SIZE_BAR);
	test_check("the avatar letter is a capital", test_words("A") != NULL);
	test_check("the name is the account's", test_words("Aoi Tanaka") != NULL);
	line = test_words("A");
	test_check("the letter is drawn with the accent as it is", line != NULL && line->kept > 0);
	test_check("the accent is let go after", test_kept == 0);
	line = test_words("Secure PIN");
	test_check("the empty field's hint", line != NULL);
	test_check("no dots in an empty field", test_dots() == 0U);
	shape = test_shape_at(MODE_SOLID, 440.0f, 335.0f, 268.0f, 48.0f);
	test_check("the field has the blue rim while it has the keys", shape != NULL);
	shape = test_shape_at(MODE_SOLID, 714.0f, 337.0f, 52.0f, 44.0f);
	test_check("the arrow of an empty field is faint", shape != NULL && test_color(shape->color, 0.20f, 0.44f, 0.86f, 0.45f));
	test_check("the arrow's sign", test_words("\xe2\x86\x92") != NULL);
	test_check("the keypad is drawn", test_keypads == 1U && test_keypad_keys == 12U && test_keypad_opacity == 1.0f);
	test_check("no message yet", test_words("Wrong PIN. Try again.") == NULL);
	shape = test_shape_at(MODE_SOLID, 608.0f, 621.0f, 158.0f, 40.0f);
	test_check("the chosen way is lit", shape != NULL && test_color(shape->color, 1.0f, 1.0f, 1.0f, 0.70f));
	test_check("the other way has no face", test_shape_at(MODE_SOLID, 442.0f, 621.0f, 158.0f, 40.0f) == NULL);
	test_check("both ways are named", test_words("Password") != NULL);
	test_check("Cancel", test_words("Cancel") != NULL);
	test_no_secret("nothing secret at an empty field");

	/* Hover on the other way and on the arrow. */
	test_view.hover = KWL_CONFIRM_PART_WAY;
	test_view.hover_index = KWL_CONFIRM_WAY_PASSWORD;
	test_frame();
	shape = test_shape_at(MODE_SOLID, 442.0f, 621.0f, 158.0f, 40.0f);
	test_check("the way under the pointer is lit a little", shape != NULL && test_color(shape->color, 1.0f, 1.0f, 1.0f, 0.32f));
	test_view.hover = KWL_CONFIRM_PART_NONE;

	/* Typed: the dots, no hint, a strong arrow, and nothing typed in a line. */
	test_type("4650");
	test_frame();
	test_check("a dot a digit", test_dots() == 4U);
	test_check("no hint once typed", test_words("Secure PIN") == NULL || test_words("Secure PIN")->baseline != 365);
	shape = test_shape_at(MODE_SOLID, 714.0f, 337.0f, 52.0f, 44.0f);
	test_check("the arrow of a typed field is strong", shape != NULL && test_color(shape->color, 0.20f, 0.44f, 0.86f, 1.0f));
	test_no_secret("the typed PIN is in no line");
	test_view.pressed = KWL_CONFIRM_PART_ENTER;
	test_frame();
	shape = test_shape_at(MODE_SOLID, 714.0f, 337.0f, 52.0f, 44.0f);
	test_check("the pressed arrow is lit", shape != NULL && test_color(shape->color, 0.28f, 0.54f, 0.95f, 1.0f));
	test_view.pressed = KWL_CONFIRM_PART_NONE;

	/* The keys' focus on a way, then Cancel. */
	test_form.focus = KWL_CONFIRM_FOCUS_WAY;
	test_form.way_focus = KWL_CONFIRM_WAY_PASSWORD;
	test_frame();
	test_check("the focused way has a ring", test_shape_at(MODE_RING, 439.0f, 618.0f, 164.0f, 46.0f) != NULL);
	test_check("the field has no rim without the keys", test_shape_at(MODE_SOLID, 440.0f, 335.0f, 268.0f, 48.0f) == NULL);
	test_form.focus = KWL_CONFIRM_FOCUS_CANCEL;
	test_frame();
	test_check("the focused Cancel has a ring", test_shape_at(MODE_RING, 537.0f, 668.0f, 134.0f, 42.0f) != NULL);
}

/* A message, and as many dots as the field has room for. */
static void
test_message(void)
{
	const struct test_text *line;
	unsigned i;

	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_ask(&test_form, KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	kwl_confirm_form_again(&test_form, "bad-secret", KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	test_frame();
	line = test_words("Wrong password. Try again.");
	test_check("what was wrong, in the warning's color", line != NULL && test_color(line->color, 0.72f, 0.12f, 0.10f, 1.0f));
	test_check("one way: no list", test_shape_at(MODE_SOLID, 442.0f, 621.0f, 158.0f, 40.0f) == NULL);
	test_check("the line of a change of the PIN", test_words("To change the PIN") != NULL);
	for (i = 0; i < 40U; i++)
		kwl_confirm_form_type(&test_form, 'x');
	test_frame();
	test_check("the dots stop inside the field", test_dots() == (264U - 32U) / 16U);
	test_no_secret("nothing secret after a refusal");
}

/* The checking: the text in the field's place, and no field, arrow or keypad. */
static void
test_checking(void)
{
	const struct test_text *line;

	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_ask(&test_form, KWL_CONFIRM_WAY_PASSWORD, KWL_CONFIRM_WAY_PASSWORD);
	test_type("Hq7secretpw");
	(void)kwl_confirm_form_enter(&test_form);
	memcpy(test_form.first, "ZQSECRET", 9);
	test_frame();
	line = test_words("Checking...");
	test_check("the wait is said in the field's place", line != NULL && line->x == 604 && line->baseline > 337 && line->baseline < 605);
	test_check("no field while it waits", test_shape_at(MODE_SOLID, 442.0f, 337.0f, 324.0f, 268.0f) == NULL);
	test_check("no rim while it waits", test_shape_at(MODE_SOLID, 440.0f, 335.0f, 328.0f, 272.0f) == NULL);
	test_check("no arrow while it waits", test_words("\xe2\x86\x92") == NULL);
	test_check("no keypad while it waits", test_keypads == 0U);
	test_check("no dots while it waits", test_dots() == 0U);
	test_check("Cancel while it checks", test_words("Cancel") != NULL);
	test_no_secret("the proof is in no line");
}

/* The new PIN and password: each step's words, and the change under way. */
static void
test_secrets(void)
{
	const struct test_text *line;
	const struct test_shape *shape;

	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_SECURE_PIN, KWL_CONFIRM_HAVE_PIN);
	kwl_confirm_form_need(&test_form, 1);
	test_frame();
	test_check("the heading of the new PIN", test_words("Set up the Secure PIN") != NULL);
	test_check("the line's first part", test_words("Choose four to six digits.") != NULL);
	test_check("the line's second part", test_words("They take the place of the PIN you have now.") != NULL);
	test_check("the hint of the new PIN", test_words("New PIN") != NULL);
	test_check("no way list", test_words("Password") == NULL);
	test_type("12");
	(void)kwl_confirm_form_enter(&test_form);
	test_frame();
	test_check("what is wrong with the PIN", test_words("Use four to six digits.") != NULL);
	test_type("918273");
	(void)kwl_confirm_form_enter(&test_form);
	test_frame();
	test_check("once more", test_words("Type it once more.") != NULL && test_words("The same again") != NULL);
	test_no_secret("the first PIN is in no line");
	test_type("4650");
	(void)kwl_confirm_form_enter(&test_form);
	test_frame();
	test_check("the two do not match", test_words("The two do not match. Choose again.") != NULL);
	test_type("918273");
	(void)kwl_confirm_form_enter(&test_form);
	test_type("918273");
	(void)kwl_confirm_form_enter(&test_form);
	test_frame();
	test_check("the password's heading and hint", test_words("Password") != NULL && test_words("New password") != NULL);
	test_type("Hq7secretpw");
	(void)kwl_confirm_form_enter(&test_form);
	test_type("Hq7secretpw");
	test_frame();
	test_check("a dot a character of the password", test_dots() == 11U);
	test_no_secret("the passwords are in no line");
	(void)kwl_confirm_form_enter(&test_form);
	test_view.hover = KWL_CONFIRM_PART_CANCEL;
	test_frame();
	line = test_words("Cancel");
	test_check("Cancel is dimmed while the change is made", line != NULL && test_color(line->color, 0.10f, 0.14f, 0.22f, 0.45f));
	test_check("and not lit under the pointer", test_shape_at(MODE_SOLID, 540.0f, 671.0f, 128.0f, 36.0f) == NULL);
	test_check("the change under way, on its lines", test_line_starting("Setting up the security") != NULL);
	test_check("no keypad while it works", test_keypads == 0U);
	test_no_secret("nothing secret while it works");
	test_view.hover = KWL_CONFIRM_PART_NONE;

	/* Cancel is lit under the pointer while it can be pressed. */
	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_need(&test_form, 0);
	test_view.hover = KWL_CONFIRM_PART_CANCEL;
	test_frame();
	shape = test_shape_at(MODE_SOLID, 540.0f, 671.0f, 128.0f, 36.0f);
	test_check("Cancel is lit under the pointer", shape != NULL);
	test_view.hover = KWL_CONFIRM_PART_NONE;
}

/* An empty place is not drawn, and a card that opens is faded. */
static void
test_places(void)
{
	const struct test_shape *shape;
	const struct test_text *line;

	kwl_confirm_form_open(&test_form, KWL_CONFIRM_CHANGE_PIN, KWL_CONFIRM_HAVE_NONE);
	kwl_confirm_form_need(&test_form, 0);
	test_layout();
	memset(test_view.layout.person, 0, sizeof(test_view.layout.person));
	test_view.layout.key_count = 0U;
	test_draw();
	test_check("no name without its place", test_words("Aoi Tanaka") == NULL && test_words("A") == NULL);
	test_check("no keypad without keys", test_keypads == 0U);
	memset(test_view.layout.line, 0, sizeof(test_view.layout.line));
	memset(test_view.layout.cancel, 0, sizeof(test_view.layout.cancel));
	test_draw();
	test_check("no line without its place", test_words("Choose four to six digits.") == NULL);
	test_check("no Cancel without its place", test_words("Cancel") == NULL);

	test_view.opened = 0.5f;
	test_frame();
	shape = test_shape_at(MODE_GLASS, 414.0f, 177.0f, 380.0f, 516.0f);
	test_check("the card fades in", shape != NULL && shape->opacity == 0.5f);
	line = test_words("Set up the PIN");
	test_check("its words fade in with it", line != NULL && line->color[3] < 0.51f);
	test_view.opened = 1.0f;
}

int
main(void)
{
	memset(&test_view, 0, sizeof(test_view));
	test_view.opened = 1.0f;
	test_prove();
	test_message();
	test_checking();
	test_secrets();
	test_places();
	printf("%u checks, %u failures\n", test_checks, test_failures);
	return test_failures == 0U ? 0 : 1;
}

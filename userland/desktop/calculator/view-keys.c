/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys as drawn: rounded rectangles in the theme's colours.  The digits, the
 * words and the functions are text, their raised digits drawn as in the
 * expression; the four operators, "=" and Backspace are drawn as lines, so that
 * they look the same whatever the font.
 */

#include "view-keys.h"

#include "view-text.h"

#include <keiland/keiland_text.h>
#include <keiland/keiland_theme.h>

#include <string.h>

/* The text sizes of a digit, the point, the words and the functions. */
#define KEYS_TEXT_DIGIT		22U
#define KEYS_TEXT_POINT		26U
#define KEYS_TEXT_WORD		20U
#define KEYS_TEXT_FUNCTION	17U

/* The half size and the width of a drawn sign, and the ring of the focused key. */
#define KEYS_HALF		8.0f
#define KEYS_STROKE		2.2f
#define KEYS_DOT		1.6f
#define KEYS_DOT_AT		6.0f
#define KEYS_EQUALS_AT		3.5f
#define KEYS_RING		2.0f

/* Backspace's outline: its half width and height, where the point ends, and its cross. */
#define KEYS_DELETE_HALF_WIDTH	11.0f
#define KEYS_DELETE_HALF_HEIGHT	7.5f
#define KEYS_DELETE_POINT	4.0f
#define KEYS_DELETE_CROSS	3.2f
#define KEYS_DELETE_CROSS_AT	2.0f

/*
 * What a function's key says, and what it says with "inv".
 */
struct keys_word {
	enum calc_key key;
	const char *word;
	const char *inverse;
};

/*
 * The words of the Scientific keys.  It never changes.
 */
static const struct keys_word keys_words[] = {
	{CALC_KEY_INVERSE, "inv", "inv"},
	{CALC_KEY_PI, "\xcf\x80", "\xcf\x80"},
	{CALC_KEY_EULER, "e", "e"},
	{CALC_KEY_FACTORIAL, "x!", "x!"},
	{CALC_KEY_SIN, "sin", "sin\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_COS, "cos", "cos\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_TAN, "tan", "tan\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_SINH, "sinh", "sinh\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_COSH, "cosh", "cosh\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_TANH, "tanh", "tanh\xe2\x81\xbb\xc2\xb9"},
	{CALC_KEY_LN, "ln", "ln"},
	{CALC_KEY_LOG, "log", "log"},
	{CALC_KEY_LOG2, "log\xe2\x82\x82", "log\xe2\x82\x82"},
	{CALC_KEY_EXP, "e\xcb\xa3", "e\xcb\xa3"},
	{CALC_KEY_SQUARE, "x\xc2\xb2", "x\xc2\xb2"},
	{CALC_KEY_CUBE, "x\xc2\xb3", "x\xc2\xb3"},
	{CALC_KEY_POWER, "x\xca\xb8", "x\xca\xb8"},
	{CALC_KEY_RECIPROCAL, "1/x", "1/x"},
	{CALC_KEY_ABSOLUTE, "|x|", "|x|"},
	{CALC_KEY_SQUARE_ROOT, "\xe2\x88\x9a", "\xe2\x88\x9a"},
	{CALC_KEY_CUBE_ROOT, "\xc2\xb3\xe2\x88\x9a", "\xc2\xb3\xe2\x88\x9a"},
	{CALC_KEY_ROOT, "\xca\xb8\xe2\x88\x9a" "x", "\xca\xb8\xe2\x88\x9a" "x"},
	{CALC_KEY_TEN, "10\xcb\xa3", "10\xcb\xa3"},
	{CALC_KEY_EXPONENT, "EXP", "EXP"},
	{CALC_KEY_FUNCTIONS, "\xc6\x92", "\xc6\x92"},
	{CALC_KEY_DIGITS, "123", "123"}
};

static const char *keys_word_of(const struct calc_view *view, enum calc_key key);
static void keys_draw_one(const struct calc_view *view, const struct kl_style *style, const struct calc_key_place *place);
static void keys_draw_face(const struct calc_view *view, const struct kl_style *style, const struct calc_key_place *place);
static void keys_draw_label(const struct calc_view *view, const struct kl_style *style, const struct calc_key_place *place);
static void keys_draw_text(const struct kl_style *style, const struct kl_rect *rect, const char *text, unsigned pixels, kl_color color);
static void keys_draw_sign(const struct kl_style *style, const struct kl_rect *rect, enum calc_key key, kl_color color);
static void keys_draw_delete(const struct kl_style *style, float x, float y, kl_color color);

/*
 * Draws the keys of the view's layout on their card.
 */
void
calc_view_draw_keys(
	const struct calc_view *view,
	const struct kl_style *style)
{
	int i;

	/* Each key of the layout, in turn. */
	for (i = 0; i < view->layout.key_count; i++)
		keys_draw_one(view, style, &view->layout.keys[i]);
}

/* Gives the words of a Scientific key, or NULL for another. */
static const char *
keys_word_of(
	const struct calc_view *view,
	enum calc_key key)
{
	size_t i;

	/* The unit's key says the unit in force. */
	if (key == CALC_KEY_UNIT) {
		if (view->unit == NUMBER_RADIANS)
			return "rad";

		/* Degrees otherwise. */
		return "deg";
	}

	/* The key's word, or its other one while "inv" is on. */
	for (i = 0; i < sizeof(keys_words) / sizeof(keys_words[0]); i++) {
		if (keys_words[i].key != key)
			continue;

		/* With "inv", what the key then does. */
		if (view->inverse != 0)
			return keys_words[i].inverse;

		/* Succeeded: the key's own word. */
		return keys_words[i].word;
	}

	/* Not a Scientific key. */
	return NULL;
}

/* Draws one key: its face, then what it says. */
static void
keys_draw_one(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_key_place *place)
{
	keys_draw_face(view, style, place);
	keys_draw_label(view, style, place);
}

/* Draws a key's ground, edge, and the marks of a press, the mouse and the focus. */
static void
keys_draw_face(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_key_place *place)
{
	const struct kl_theme *theme;
	kl_color fill;
	float x;
	float y;
	float width;
	float height;
	float radius;
	int pressed;

	/* The key's rectangle, and the theme's fill for its kind. */
	theme = style->theme;
	x = (float)place->rect.x;
	y = (float)place->rect.y;
	width = (float)place->rect.width;
	height = (float)place->rect.height;
	radius = theme->control_radius;
	fill = theme->control;
	if (place->key == CALC_KEY_EQUALS)
		fill = theme->accent;

	/* The "inv" key shows that it is on. */
	if (place->key == CALC_KEY_INVERSE && view->inverse != 0)
		fill = theme->selection;

	/* The face. */
	kl_canvas_round(style->canvas, x, y, width, height, radius, fill);

	/* The hover once under the mouse, twice while held. */
	pressed = calc_keypad_pressed(&view->keypad, place->key);
	if (pressed != 0 || view->keypad.hover == place->key)
		kl_canvas_round(style->canvas, x, y, width, height, radius, theme->hover);

	/* A held key is marked twice. */
	if (pressed != 0)
		kl_canvas_round(style->canvas, x, y, width, height, radius, theme->hover);

	/* The edge goes over the marks. */
	kl_canvas_round_border(style->canvas, x, y, width, height, radius, 1.0f, theme->control_edge);

	/* The keyboard's focus is a ring around the key. */
	if (view->keypad.focus == place->key) {
		kl_canvas_round_border(style->canvas, x - KEYS_RING, y - KEYS_RING, width + 2.0f * KEYS_RING,
		    height + 2.0f * KEYS_RING, radius + KEYS_RING, KEYS_RING, theme->accent);
	}
}

/* Draws what a key says. */
static void
keys_draw_label(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_key_place *place)
{
	const struct kl_theme *theme;
	const char *word;
	char digit[2];

	/* A digit says itself. */
	theme = style->theme;
	if (place->key >= CALC_KEY_0 && place->key <= CALC_KEY_9) {
		digit[0] = (char)('0' + (int)(place->key - CALC_KEY_0));
		digit[1] = '\0';
		keys_draw_text(style, &place->rect, digit, KEYS_TEXT_DIGIT, theme->text);
		return;
	}

	/* The function keys say their names; the key of the unit, which angles are counted in. */
	word = keys_word_of(view, place->key);
	if (word != NULL) {
		keys_draw_text(style, &place->rect, word, KEYS_TEXT_FUNCTION, theme->text_secondary);
		return;
	}

	/* The point, the words of the top row and the drawn signs. */
	switch (place->key) {
	case CALC_KEY_POINT:
		keys_draw_text(style, &place->rect, view->locale->point, KEYS_TEXT_POINT, theme->text);
		break;
	case CALC_KEY_CLEAR:
		keys_draw_text(style, &place->rect, "C", KEYS_TEXT_WORD, theme->text_secondary);
		break;
	case CALC_KEY_PARENTHESIS:
		keys_draw_text(style, &place->rect, "( )", KEYS_TEXT_WORD, theme->text_secondary);
		break;
	case CALC_KEY_PERCENT:
		keys_draw_text(style, &place->rect, "%", KEYS_TEXT_WORD, theme->text_secondary);
		break;
	case CALC_KEY_DELETE:
		keys_draw_sign(style, &place->rect, place->key, theme->text_secondary);
		break;
	case CALC_KEY_EQUALS:
		keys_draw_sign(style, &place->rect, place->key, theme->accent_ink);
		break;
	default:
		keys_draw_sign(style, &place->rect, place->key, theme->accent_text);
		break;
	}
}

/* Draws a text in the middle of a key. */
static void
keys_draw_text(
	const struct kl_style *style,
	const struct kl_rect *rect,
	const char *text,
	unsigned pixels,
	kl_color color)
{
	size_t length;
	int width;
	int baseline;

	/* Measured, so that it stands in the middle. */
	length = strlen(text);
	width = calc_view_text_width(style, text, length, pixels, 0);
	baseline = kl_text_center(pixels, rect->y, rect->height);
	(void)calc_view_text_draw(style, rect->x + (rect->width - width) / 2, baseline, text, length, pixels, 0, color);
}

/* Draws an operator, "=" or Backspace as lines around the key's middle. */
static void
keys_draw_sign(
	const struct kl_style *style,
	const struct kl_rect *rect,
	enum calc_key key,
	kl_color color)
{
	struct kl_canvas *canvas;
	float x;
	float y;

	/* The signs are drawn about the key's middle. */
	canvas = style->canvas;
	x = (float)rect->x + (float)rect->width / 2.0f;
	y = (float)rect->y + (float)rect->height / 2.0f;
	switch (key) {
	case CALC_KEY_ADD:
		kl_canvas_line(canvas, x - KEYS_HALF, y, x + KEYS_HALF, y, KEYS_STROKE, color);
		kl_canvas_line(canvas, x, y - KEYS_HALF, x, y + KEYS_HALF, KEYS_STROKE, color);
		break;
	case CALC_KEY_SUBTRACT:
		kl_canvas_line(canvas, x - KEYS_HALF, y, x + KEYS_HALF, y, KEYS_STROKE, color);
		break;
	case CALC_KEY_MULTIPLY:
		kl_canvas_line(canvas, x - KEYS_HALF, y - KEYS_HALF, x + KEYS_HALF, y + KEYS_HALF, KEYS_STROKE, color);
		kl_canvas_line(canvas, x - KEYS_HALF, y + KEYS_HALF, x + KEYS_HALF, y - KEYS_HALF, KEYS_STROKE, color);
		break;
	case CALC_KEY_DIVIDE:
		kl_canvas_line(canvas, x - KEYS_HALF, y, x + KEYS_HALF, y, KEYS_STROKE, color);
		kl_canvas_circle(canvas, x, y - KEYS_DOT_AT, KEYS_DOT, color);
		kl_canvas_circle(canvas, x, y + KEYS_DOT_AT, KEYS_DOT, color);
		break;
	case CALC_KEY_EQUALS:
		kl_canvas_line(canvas, x - KEYS_HALF, y - KEYS_EQUALS_AT, x + KEYS_HALF, y - KEYS_EQUALS_AT, KEYS_STROKE, color);
		kl_canvas_line(canvas, x - KEYS_HALF, y + KEYS_EQUALS_AT, x + KEYS_HALF, y + KEYS_EQUALS_AT, KEYS_STROKE, color);
		break;
	default:
		keys_draw_delete(style, x, y, color);
		break;
	}
}

/* Draws Backspace: a box pointed to the left, with a cross in it. */
static void
keys_draw_delete(
	const struct kl_style *style,
	float x,
	float y,
	kl_color color)
{
	struct kl_canvas *canvas;
	float tip;
	float left;
	float right;
	float top;
	float bottom;
	float middle;

	/* The box's corners about the middle. */
	canvas = style->canvas;
	tip = x - KEYS_DELETE_HALF_WIDTH;
	left = x - KEYS_DELETE_POINT;
	right = x + KEYS_DELETE_HALF_WIDTH;
	top = y - KEYS_DELETE_HALF_HEIGHT;
	bottom = y + KEYS_DELETE_HALF_HEIGHT;
	kl_canvas_line(canvas, tip, y, left, top, KEYS_STROKE, color);
	kl_canvas_line(canvas, left, top, right, top, KEYS_STROKE, color);
	kl_canvas_line(canvas, right, top, right, bottom, KEYS_STROKE, color);
	kl_canvas_line(canvas, right, bottom, left, bottom, KEYS_STROKE, color);
	kl_canvas_line(canvas, left, bottom, tip, y, KEYS_STROKE, color);

	/* The cross, in the middle of the box's square part. */
	middle = x + KEYS_DELETE_CROSS_AT;
	kl_canvas_line(canvas, middle - KEYS_DELETE_CROSS, y - KEYS_DELETE_CROSS, middle + KEYS_DELETE_CROSS,
	    y + KEYS_DELETE_CROSS, KEYS_STROKE, color);
	kl_canvas_line(canvas, middle - KEYS_DELETE_CROSS, y + KEYS_DELETE_CROSS, middle + KEYS_DELETE_CROSS,
	    y - KEYS_DELETE_CROSS, KEYS_STROKE, color);
}

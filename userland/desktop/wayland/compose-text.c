/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text an input method is composing, in a field the compositor draws: the
 * characters on a tinted ground, the segment being converted on a deeper one
 * (artwork/compose.h), and the input method's cursor (in kana input a block
 * over a character).  The text may be what a secret field holds, so it is
 * measured and drawn a character at a time from one small array, which is
 * wiped; no copy of the text is made.
 *
 * Only as many whole characters as fit the room are drawn, with no dots.  A
 * text wider than the room is drawn from the first character that keeps the
 * segment's end (without one, the cursor's place) in it, or from the
 * segment's start when that comes first.
 */

#include "compose-text.h"
#include "kwl.h"

#include <stddef.h>
#include <string.h>

/* The most bytes of one character of UTF-8. */
#define COMPOSE_CHARACTER	4U

/* The input method's cursor's width, in pixels. */
#define COMPOSE_CARET_WIDTH	1.5f

/* One character taken from the text: its bytes, NUL-terminated, their count and its width. */
struct compose_character {
	char bytes[COMPOSE_CHARACTER + 1U];
	size_t length;
	int32_t width;
};

static void compose_read(struct kwl_server *server, enum glass_size size, const char *text, struct compose_character *character);
static int32_t compose_width(struct kwl_server *server, enum glass_size size, const char *text, size_t from, size_t to, struct compose_character *character);
static size_t compose_first(struct kwl_server *server, const struct kwl_compose_place *place, const char *text, const struct ka_compose_range *range, struct compose_character *character);
static int compose_block(struct kwl_server *server, struct kwl_list *command, const struct kwl_compose_place *place, const char *text, size_t at, size_t stop, int32_t used, int32_t x, const float *ink, struct compose_character *character);
static void compose_colour(uint32_t color, float alpha, float *out);
static void compose_wipe(struct compose_character *character);

/*
 * Draws composed text within its room: the grounds, the characters over them
 * and the input method's cursor, in the set of colours that suits the ink as
 * it shows (the dark appearance turns a grey ink over).  A text on no ground
 * is drawn in the ink as the field's text is.  Nothing is drawn without room
 * for one character.
 *
 * Returns the width drawn.
 */
int32_t
kwl_compose_text_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_compose_place *place,
	const char *text,
	const struct ka_compose_range *range,
	const float *ink)
{
	const struct ka_compose_colors *colors;
	struct compose_character character;
	float ground[4];
	float colour[4];
	size_t first;
	size_t stop;
	size_t at;
	int32_t used;
	int32_t run_start;
	int32_t run_width;
	int32_t x;
	unsigned kept;
	uint32_t rgb;
	int light;
	int focused;
	int run_focused;
	int blocked;

	/* No room, or nothing to draw. */
	if (place->room <= 0 || text[0] == '\0')
		return 0;

	/* The set for the ink as it shows: turned over in the dark appearance. */
	rgb = (uint32_t)(ink[0] * 255.0f + 0.5f) << 16;
	rgb |= (uint32_t)(ink[1] * 255.0f + 0.5f) << 8;
	rgb |= (uint32_t)(ink[2] * 255.0f + 0.5f);
	light = ka_compose_light(rgb);
	if (server->dark != 0 && server->keep_colours == 0U)
		light = !light;

	/* The set of grounds and inks to draw with. */
	colors = ka_compose_colors_of(light);

	/* The first character shown, and the one after the last that fits. */
	first = compose_first(server, place, text, range, &character);
	used = 0;
	stop = first;
	while (text[stop] != '\0') {
		compose_read(server, place->size, text + stop, &character);
		if (used + character.width > place->room)
			break;

		/* It is shown. */
		used += character.width;
		stop += character.length;
	}

	/* Not one fits. */
	if (stop == first) {
		compose_wipe(&character);
		return 0;
	}

	/* The set's colours are kept as they are while drawing; a text on no ground is drawn as the field's own. */
	kept = 0U;
	if (!range->bare)
		kept = kwl_accent_as_is(server);

	/* The grounds first, the characters of one colour as one rectangle; a text on no ground has none. */
	at = first;
	if (range->bare)
		at = stop;

	/* Rectangle by rectangle, from the first character shown. */
	x = 0;
	run_start = 0;
	run_width = 0;
	run_focused = 0;
	while (at < stop) {
		compose_read(server, place->size, text + at, &character);
		focused = 0;
		if (range->focused && at >= range->begin && at < range->end)
			focused = 1;

		/* A change of colour ends the rectangle. */
		if (run_width > 0 && focused != run_focused) {
			compose_colour(run_focused ? colors->focus_ground : colors->ground, ink[3], ground);
			glass_draw_solid(server, command, (float)(place->x + run_start), (float)(place->baseline - place->ground_above), (float)run_width, (float)place->ground_height, 0.0f, ground);
			run_width = 0;
		}

		/* The character joins the rectangle, or starts one. */
		if (run_width == 0)
			run_start = x;

		/* Counts it in. */
		run_focused = focused;
		run_width += character.width;
		x += character.width;
		at += character.length;
	}

	/* The last rectangle. */
	if (run_width > 0) {
		compose_colour(run_focused ? colors->focus_ground : colors->ground, ink[3], ground);
		glass_draw_solid(server, command, (float)(place->x + run_start), (float)(place->baseline - place->ground_above), (float)run_width, (float)place->ground_height, 0.0f, ground);
	}

	/* Then the characters, each in its ground's ink, or the field's. */
	at = first;
	x = 0;
	while (at < stop) {
		compose_read(server, place->size, text + at, &character);
		focused = 0;
		if (range->focused && at >= range->begin && at < range->end)
			focused = 1;

		/* The ink of its ground, or the field's ink on none. */
		compose_colour(focused ? colors->focus_ink : colors->ink, ink[3], colour);
		if (range->bare)
			memcpy(colour, ink, sizeof(colour));

		/* Draws it. */
		glass_draw_text(server, command, place->size, place->x + x, place->baseline, character.bytes, character.width, colour);
		x += character.width;
		at += character.length;
	}

	/* The colours are the server's own again. */
	if (!range->bare)
		kwl_accent_done(server, kept);

	/*
	 * The input method's cursor, when it is among the characters shown: in
	 * kana input a block in the field's ink (turned over as the field's own
	 * block is, so after the colours are no longer kept), else a bar.
	 */
	if (range->caret &&
	    range->begin >= first &&
	    range->begin <= stop) {
		x = compose_width(server, place->size, text, first, range->begin, &character);
		blocked = 0;
		if (place->kana)
			blocked = compose_block(server, command, place, text, range->begin, stop, used, x, ink, &character);

		/* The bar, where no block stands: in the field's ink on no ground, else the ground's. */
		if (!blocked &&
		    x <= place->room &&
		    range->bare) {
			glass_draw_solid(server, command, (float)(place->x + x), (float)(place->baseline - place->caret_above), COMPOSE_CARET_WIDTH, (float)place->caret_height, 0.0f, ink);
		} else if (!blocked && x <= place->room) {
			compose_colour(colors->ink, ink[3], colour);
			kept = kwl_accent_as_is(server);
			glass_draw_solid(server, command, (float)(place->x + x), (float)(place->baseline - place->caret_above), COMPOSE_CARET_WIDTH, (float)place->caret_height, 0.0f, colour);
			kwl_accent_done(server, kept);
		}
	}

	/* The last character read may be a secret one's. */
	compose_wipe(&character);

	/* Succeeded: the width of what is shown. */
	return used;
}

/* Takes the character at the text's start, with its width. */
static void
compose_read(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	struct compose_character *character)
{
	size_t length;

	/* The first byte, then its continuation bytes. */
	length = 1U;
	while (length < COMPOSE_CHARACTER && ((unsigned char)text[length] & 0xc0U) == 0x80U)
		length++;

	/* The character, terminated, and its width. */
	memcpy(character->bytes, text, length);
	character->bytes[length] = '\0';
	character->length = length;
	character->width = glass_text_width(server, size, character->bytes);
}

/* Gives the width of the characters from one offset to another. */
static int32_t
compose_width(
	struct kwl_server *server,
	enum glass_size size,
	const char *text,
	size_t from,
	size_t to,
	struct compose_character *character)
{
	size_t at;
	int32_t width;

	/* Adds up the characters up to the offset, or the text's end. */
	width = 0;
	at = from;
	while (at < to && text[at] != '\0') {
		compose_read(server, size, text + at, character);
		width += character->width;
		at += character->length;
	}

	/* The width between the offsets. */
	return width;
}

/*
 * Finds the first character to show: the text's own start when all of it
 * fits, else the earliest one that keeps the segment's end (or the cursor's
 * place) in the room, and never past the segment's start.
 */
static size_t
compose_first(
	struct kwl_server *server,
	const struct kwl_compose_place *place,
	const char *text,
	const struct ka_compose_range *range,
	struct compose_character *character)
{
	size_t length;
	size_t keep;
	size_t at;
	int32_t width;

	/* A text that fits is shown from its start. */
	length = strlen(text);
	width = compose_width(server, place->size, text, 0U, length, character);
	if (width <= place->room)
		return 0U;

	/* The offset to keep in the room, and the width up to it. */
	keep = range->focused ? range->end : range->begin;
	width = compose_width(server, place->size, text, 0U, keep, character);

	/* Forward, a character at a time, until the rest up to it fits. */
	at = 0U;
	while (at < keep && width > place->room) {
		compose_read(server, place->size, text + at, character);
		width -= character->width;
		at += character->length;
	}

	/* A segment longer than the room is shown from its start. */
	if (range->focused && range->begin < at)
		at = range->begin;

	/* The offset of the first character shown. */
	return at;
}

/*
 * Draws the kana block of the input method's cursor at x over the character
 * at an offset, the character again inside it in the ink's opposite.  After
 * the text's last character the caller draws it, when there is room past the
 * text.  Returns 0 when there is no block, so that the bar is drawn.
 */
static int
compose_block(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_compose_place *place,
	const char *text,
	size_t at,
	size_t stop,
	int32_t used,
	int32_t x,
	const float *ink,
	struct compose_character *character)
{
	float opposite[4];
	float light;

	/* Past the last character: the caller's block, where there is room for one. */
	if (text[at] == '\0') {
		if (used < place->room)
			return 1;

		/* No room past the text: the bar. */
		return 0;
	}

	/* A character that is not shown keeps the bar. */
	if (at >= stop)
		return 0;

	/* The character at the cursor, to draw again inside the block; one of no width keeps the bar. */
	compose_read(server, place->size, text + at, character);
	if (character->width < 1)
		return 0;

	/* The block where the bar would stand. */
	glass_draw_solid(server, command, (float)(place->x + x), (float)(place->baseline - place->caret_above), (float)character->width, (float)place->caret_height, 0.0f, ink);

	/* White on a dark ink, black on a light one. */
	light = 0.299f * ink[0] + 0.587f * ink[1] + 0.114f * ink[2];
	opposite[0] = light < 0.5f ? 1.0f : 0.0f;
	opposite[1] = opposite[0];
	opposite[2] = opposite[0];
	opposite[3] = ink[3];
	glass_draw_text(server, command, place->size, place->x + x, place->baseline, character->bytes, character->width, opposite);

	/* Succeeded: the block is drawn. */
	return 1;
}

/* Makes a colour (0xffRRGGBB) the shapes' four values, with an opacity. */
static void
compose_colour(
	uint32_t color,
	float alpha,
	float *out)
{
	/* Red, green and blue from 0 to 1, then the opacity. */
	out[0] = (float)((color >> 16) & 0xffU) / 255.0f;
	out[1] = (float)((color >> 8) & 0xffU) / 255.0f;
	out[2] = (float)(color & 0xffU) / 255.0f;
	out[3] = alpha;
}

/* Zeroes the bytes of a character read. */
static void
compose_wipe(
	struct compose_character *character)
{
	volatile char *byte;
	size_t index;

	/* Each byte, through a volatile pointer (not optimized away). */
	byte = character->bytes;
	for (index = 0U; index < sizeof(character->bytes); index++)
		byte[index] = 0;
}

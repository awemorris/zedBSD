/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing of the PIN's keypad (lock-keypad-draw.h): a frosted face and a
 * label for each key.  The dark appearance turns the colours over as it does
 * for everything else (glass.c), and the places are logical ones.
 */

#include "lock-keypad-draw.h"

#include "glass.h"

/* The mark of the space key: its size, and how far under the key's middle it lies. */
#define KEYPAD_SPACE_WIDTH	28
#define KEYPAD_SPACE_HEIGHT	2
#define KEYPAD_SPACE_DROP	5

static void keypad_fade(const float *color, float opacity, float *faded);

/*
 * Draws a keypad laid out by kwl_keypad_layout: each key frosted, lighter
 * under the pointer, Shift tinted while it holds, at opacity (0 to 1).
 */
void
kwl_keypad_draw(
	struct kwl_server *server,
	struct kwl_list *command,
	const struct kwl_keypad *pad,
	const struct kwl_keypad_key *keys,
	size_t count,
	float opacity)
{
	static const float key_color[4] = { 1.0f, 1.0f, 1.0f, 0.62f };
	static const float key_lit[4] = { 1.0f, 1.0f, 1.0f, 0.86f };
	static const float key_mark[4] = { 0.86f, 0.91f, 1.0f, 0.86f };
	static const float ink[4] = { 0.10f, 0.14f, 0.22f, 1.0f };
	const struct kwl_keypad_key *key;
	const float *color;
	float face[4];
	float text[4];
	size_t index;
	int32_t mark_x;
	int32_t mark_y;
	int lit;

	/* The label's ink, and the key under the pointer. */
	keypad_fade(ink, opacity, text);
	lit = kwl_keypad_hit(keys, count, server->pointer_x, server->pointer_y);

	/* Each key: its face, then its label. */
	for (index = 0U; index < count; index++) {
		/* The key's face. */
		key = &keys[index];
		color = key_color;

		/* Lighter under the pointer. */
		if ((int)index == lit)
			color = key_lit;

		/* Shift is tinted while it holds. */
		if (key->action == KWL_KEYPAD_SHIFT && pad->upper != 0U)
			color = key_mark;

		/* Its rounded face, faded. */
		keypad_fade(color, opacity, face);
		glass_draw_solid(server, command, (float)key->rect[0], (float)key->rect[1], (float)key->rect[2], (float)key->rect[3], 8.0f, face);

		/* A space has a short line in place of a label. */
		if (key->action == KWL_KEYPAD_CHARACTER && key->character == ' ') {
			mark_x = key->rect[0] + (key->rect[2] - KEYPAD_SPACE_WIDTH) / 2;
			mark_y = key->rect[1] + key->rect[3] / 2 + KEYPAD_SPACE_DROP;
			glass_draw_solid(server, command, (float)mark_x, (float)mark_y, (float)KEYPAD_SPACE_WIDTH, (float)KEYPAD_SPACE_HEIGHT, 1.0f, text);
			continue;
		}

		/* Its label, in the middle. */
		glass_draw_text_centred(server, command, SIZE_TITLE, key->rect[0] + key->rect[2] / 2, key->rect[1] + key->rect[3] / 2 + 6, key->label, key->rect[2] - 4, text);
	}
}

/* Gives a colour faded to opacity. */
static void
keypad_fade(
	const float *color,
	float opacity,
	float *faded)
{
	/* The same colour, its alpha scaled. */
	faded[0] = color[0];
	faded[1] = color[1];
	faded[2] = color[2];
	faded[3] = color[3] * opacity;
}

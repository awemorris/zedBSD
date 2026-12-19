/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CSS values a canvas's 2D context reads from strings a script gives
 * it, parsed outside any style sheet: the color of fillStyle and
 * strokeStyle.
 */

#include "css/internal.h"

#include <errno.h>

/*
 * Parses a color a script gave a canvas (a named color, transparent,
 * currentcolor, #rgb, #rgba, #rrggbb, #rrggbbaa, rgb(), rgba(), hsl() or
 * hsla()), with white space allowed around it.
 *
 * Returns 0 with *color as 0xAARRGGBB (straight alpha) and *current 0, or
 * 0 with *current 1 for currentcolor (*color is then not set), EINVAL for
 * text that is not a color, or ENOMEM.
 */
int
css_canvas_color(
	const uint16_t *units,
	size_t length,
	uint32_t *color,
	int *current)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	uint32_t parsed;
	int error;

	/* The text as tokens, without the end that every list has. */
	*current = 0;
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count > 0 && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* The tokens are one color or nothing. */
	error = css_parse_color(tokens, count, &parsed);
	wb_arena_release(&arena);
	if (error != 0)
		return EINVAL;

	/* currentcolor is the style's color, which only the caller knows. */
	if (parsed == CSS_CURRENT_COLOR) {
		*current = 1;
		return 0;
	}

	/* Succeeded: the color. */
	*color = parsed;
	return 0;
}

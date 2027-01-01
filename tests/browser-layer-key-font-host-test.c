/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the key of a group that holds one glyph, and checks that it changes
 * with the face the page's fonts fall back to (font.default_face), which the
 * glyph is drawn from when the face of its family lacks it, and that it does
 * not change for the same glyph painted again.
 */

#include "base/base.h"
#include "paint/layer-key.h"
#include "paint/paint.h"

#include <stdio.h>
#include <string.h>

static uint64_t test_key(int default_face);

int
main(void)
{
	uint64_t first;
	uint64_t again;
	uint64_t other;

	/* The same glyph twice, and then with another face to fall back to. */
	first = test_key(1);
	again = test_key(1);
	other = test_key(2);
	if (first != again) {
		printf("FAIL: the key of the same glyph changed\n");
		return 1;
	}
	if (first == other) {
		printf("FAIL: the key does not hold the face to fall back to\n");
		return 1;
	}

	/* Succeeded: the key holds the face. */
	return 0;
}

/* Makes the key of a group that holds one glyph whose font falls back to a face. */
static uint64_t
test_key(
	int default_face)
{
	struct paint_list list;
	struct paint_item item;
	struct paint_glyph glyph;
	struct layer_key_input input;
	uint64_t key;
	int error;
	int text;

	/* The group. */
	memset(&list, 0, sizeof(list));
	wb_vector_init(&list.items, sizeof(struct paint_item));
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_GROUP;
	error = wb_vector_push(&list.items, &item);

	/* Its glyph, 16 pixels high at the group's top left. */
	memset(&glyph, 0, sizeof(glyph));
	glyph.code_point = 0x3042;
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_TEXT;
	item.width = 16 * LAYOUT_UNIT;
	item.height = 16 * LAYOUT_UNIT;
	item.font.size = 16.0f;
	item.font.pixels = 16;
	item.font.default_face = default_face;
	item.glyphs = &glyph;
	item.glyph_count = 1;
	if (error == 0)
		error = wb_vector_push(&list.items, &item);
	if (error != 0) {
		printf("FAIL: no memory\n");
		return 0;
	}

	/* The key of a picture 64 pixels square. */
	memset(&input, 0, sizeof(input));
	input.width = 64;
	input.height = 64;
	input.scale = 1.0f;
	key = layer_key(&list, 0, list.items.count, &input, &text);
	wb_vector_release(&list.items);
	return key;
}

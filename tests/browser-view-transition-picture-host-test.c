/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a view transition's picture kept as a scene (libbrowser):
 * a list with web font text is taken into a scene, the text system it was
 * painted with is closed, and a list of another text system, whose web face
 * slot holds another font, holds the scene.  Drawn, it gives the pixels the
 * first list gave.
 *
 * Run from the repository's root by
 * tests/browser-view-transition-picture-host-test.sh.
 * Last line: browser-view-transition-picture-host-test: PASS or FAIL.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "paint/paint.h"
#include "text/text.h"

#define WIDTH		400
#define HEIGHT		100
#define SIZE		40U
#define ADVANCE		24

static const struct text_font_paths paths = {
	"userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf",
	"userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf",
	"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
};

/* The bytes of a font file, held. */
static struct text_bytes *
font_read(const char *path)
{
	struct wb_buffer data;
	struct text_bytes *bytes;
	unsigned char block[65536];
	size_t length;
	FILE *file;

	/* The file, a block at a time. */
	file = fopen(path, "rb");
	if (file == NULL)
		return NULL;
	wb_buffer_init(&data);
	for (;;) {
		length = fread(block, 1U, sizeof(block), file);
		if (length == 0U)
			break;
		if (wb_buffer_append(&data, block, length) != 0)
			break;
	}
	fclose(file);
	if (text_bytes_make(&data, &bytes) != 0)
		return NULL;
	return bytes;
}

/* A text system whose first web face is a font file. */
static int
text_opened(struct text_system *text, const char *web)
{
	struct text_adjust adjust;
	struct text_bytes *bytes;
	int changed;
	int error;

	error = text_system_open(text, &paths);
	if (error != 0)
		return error;
	bytes = font_read(web);
	if (bytes == NULL)
		return 1;
	memset(&adjust, 0, sizeof(adjust));
	adjust.size = 1.0f;
	error = text_system_use_face(text, TEXT_FACE_WEB, bytes, &adjust, &changed);
	text_bytes_release(bytes);
	return error;
}

/* A white page with a blue box and a line of web font text. */
static int
list_made(struct paint_list *list)
{
	static const char words[] = "Web font text";
	struct paint_item item;
	struct paint_glyph *glyphs;
	size_t index;
	int error;

	paint_list_init(list);
	list->canvas_color = 0xffffffffU;
	list->canvas_own = 0xffffffffU;
	list->width = WIDTH * LAYOUT_UNIT;
	list->height = HEIGHT * LAYOUT_UNIT;

	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = 10 * LAYOUT_UNIT;
	item.y = 70 * LAYOUT_UNIT;
	item.width = 100 * LAYOUT_UNIT;
	item.height = 20 * LAYOUT_UNIT;
	item.color = 0xff0000ffU;
	error = wb_vector_push(&list->items, &item);
	if (error != 0)
		return error;

	glyphs = wb_arena_alloc(&list->arena, (sizeof(words) - 1U) * sizeof(*glyphs));
	if (glyphs == NULL)
		return 1;
	for (index = 0; index < sizeof(words) - 1U; index++) {
		glyphs[index].code_point = (uint32_t)words[index];
		glyphs[index].x = (layout_unit)index * ADVANCE * LAYOUT_UNIT;
	}
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_TEXT;
	item.x = 10 * LAYOUT_UNIT;
	item.y = 50 * LAYOUT_UNIT;
	item.width = (layout_unit)(sizeof(words) - 1U) * ADVANCE * LAYOUT_UNIT;
	item.height = (layout_unit)SIZE * LAYOUT_UNIT;
	item.color = 0xff000000U;
	item.font.face = TEXT_FACE_WEB;
	item.font.size = (float)SIZE;
	item.font.pixels = SIZE;
	item.reach = (float)SIZE;
	item.glyphs = glyphs;
	item.glyph_count = sizeof(words) - 1U;
	return wb_vector_push(&list->items, &item);
}

/* Draws a list on the CPU into new pixels of the page's size. */
static int
list_drawn(const struct paint_list *list, struct text_system *text, struct paint_bitmap *bitmap)
{
	int error;

	error = paint_bitmap_create(bitmap, WIDTH, HEIGHT);
	if (error != 0)
		return error;
	return paint_software(list, text, 0, bitmap, NULL);
}

int
main(void)
{
	struct text_system first;
	struct text_system second;
	struct paint_list list;
	struct paint_list holding;
	struct paint_scene *scene;
	struct paint_drawing drawing;
	struct paint_bitmap expected;
	struct paint_bitmap got;
	struct paint_item item;
	size_t index;
	size_t black;
	int changed;
	int face;
	int failed;

	/* The page's own drawing, then the scene taken from its list; its text system goes. */
	failed = text_opened(&first, "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	failed = failed || list_made(&list);
	failed = failed || list_drawn(&list, &first, &expected);
	failed = failed || paint_scene_make(&list, &first, &scene);
	if (failed) {
		printf("browser-view-transition-picture-host-test: FAIL (the first drawing)\n");
		return 1;
	}
	text_system_close(&first);
	black = 0;
	for (index = 0; index < (size_t)WIDTH * HEIGHT; index++)
		black += (expected.pixels[index] & 0xffffffU) == 0U;

	/* Another text system, with another font in the web face's slot, and a list that holds the scene. */
	failed = text_opened(&second, "userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf");
	paint_list_init(&holding);
	holding.canvas_color = 0xffffffffU;
	holding.canvas_own = 0xffffffffU;
	holding.width = WIDTH * LAYOUT_UNIT;
	holding.height = HEIGHT * LAYOUT_UNIT;
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_FRAME;
	item.width = WIDTH * LAYOUT_UNIT;
	item.height = HEIGHT * LAYOUT_UNIT;
	item.fill_width = item.width;
	item.fill_height = item.height;
	item.frame = PAINT_FRAME_HELD | (uint64_t)(uintptr_t)scene;
	failed = failed || wb_vector_push(&holding.items, &item);

	/* Resolved as a drawing of the caller's thread resolves it, and drawn with the drawing's faces. */
	paint_drawing_init(&drawing);
	failed = failed || paint_list_open_held(&holding, &second, &drawing) || !drawing.resolved;
	for (face = TEXT_FACE_WEB; !failed && face < TEXT_FACES; face++)
		failed = text_system_use_face(&second, face, drawing.faces[face], &drawing.adjust[face], &changed);
	failed = failed || list_drawn(&drawing.list, &second, &got);
	if (failed) {
		printf("browser-view-transition-picture-host-test: FAIL (the held drawing)\n");
		return 1;
	}

	failed = black < 100U;
	if (failed)
		printf("FAIL: the first drawing shows no text (%zu black pixels)\n", black);
	if (memcmp(expected.pixels, got.pixels, (size_t)WIDTH * HEIGHT * sizeof(uint32_t)) != 0) {
		printf("FAIL: the held picture differs from the first drawing\n");
		failed = 1;
	}

	paint_bitmap_release(&expected);
	paint_bitmap_release(&got);
	paint_drawing_release(&drawing);
	paint_release(&holding);
	paint_scene_release(scene);
	text_system_close(&second);
	printf("browser-view-transition-picture-host-test: %s\n", failed ? "FAIL" : "PASS");
	return failed;
}

/*
 * The page drawn again up to an item inside an open group (userland/desktop/libbrowser/paint/software.c), on the
 * host: a backdrop filter and a blending group inside an opacity group draw what lies before them in the group, the
 * item just before them included.
 *
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "css/css.h"
#include "layout/layout.h"
#include "paint/blend.h"
#include "paint/paint.h"

#define WIDTH	40
#define HEIGHT	20

static const struct css_filter invert = { .kind = CSS_FILTER_INVERT, .amount = 1.0f };
static int failures;

/* Adds one item of a rectangle in pixels. */
static struct paint_item *
add(
	struct paint_list *list,
	int kind,
	int x,
	int width,
	uint32_t color)
{
	struct paint_item item;

	memset(&item, 0, sizeof(item));
	item.kind = kind;
	item.color = color;
	item.x = layout_from_px((float)x);
	item.width = layout_from_px((float)width);
	item.height = layout_from_px((float)HEIGHT);
	if (wb_vector_push(&list->items, &item) != 0)
		exit(1);
	return wb_vector_at(&list->items, list->items.count - 1U);
}

/* An empty list on a white canvas that starts a half-opaque group over the target. */
static void
start(
	struct paint_list *list)
{
	struct paint_item *group;

	memset(list, 0, sizeof(*list));
	wb_vector_init(&list->items, sizeof(struct paint_item));
	list->canvas_color = 0xffffffffU;
	group = add(list, PAINT_GROUP, 0, WIDTH, 0);
	group->faded = 1;
	group->fade = 0.5f;
}

/* Checks a pixel of a picture against a color, two levels of each channel apart at most. */
static void
expect(
	const char *what,
	const struct paint_group_picture *picture,
	int x,
	uint32_t color)
{
	uint32_t pixel;
	int shift;
	int apart;
	int wrong;

	wrong = picture->pixels == NULL || x < picture->x || x >= picture->x + picture->width;
	pixel = wrong ? 0U : picture->pixels[(size_t)(10 - picture->y) * (size_t)picture->width + (size_t)(x - picture->x)];
	for (shift = 0; shift < 24; shift += 8) {
		apart = (int)((pixel >> shift) & 0xffU) - (int)((color >> shift) & 0xffU);
		if (apart > 2 || apart < -2)
			wrong = 1;
	}
	printf("%s %s: x %d is %06x, expected %06x\n", wrong ? "FAIL" : "PASS", what, x, pixel & 0xffffffU, color & 0xffffffU);
	failures += wrong;
}

int
main(
	void)
{
	struct paint_group_picture picture;
	struct paint_scroll scroll;
	struct paint_list list;
	struct paint_item *item;
	struct paint_clip clip;
	int error;

	memset(&scroll, 0, sizeof(scroll));
	memset(&clip, 0, sizeof(clip));
	clip.right = (float)WIDTH;
	clip.bottom = (float)HEIGHT;
	clip.pixel_right = WIDTH;
	clip.pixel_bottom = HEIGHT;

	/* A backdrop filter after a red and a blue rectangle of a half-opaque group: both inverted under it. */
	start(&list);
	add(&list, PAINT_RECT, 0, 20, 0xffff0000U);
	add(&list, PAINT_RECT, 20, 20, 0xff0000ffU);
	item = add(&list, PAINT_BACKDROP, 0, WIDTH, 0xff000000U);
	item->filters = &invert;
	item->filter_count = 1;
	add(&list, PAINT_GROUP_END, 0, 0, 0);
	error = paint_software_backdrop(&list, NULL, 3U, &scroll, WIDTH, HEIGHT, &clip, NULL, &picture);
	if (error != 0)
		exit(1);
	expect("backdrop", &picture, 5, 0x007f7fU);
	expect("backdrop, the item before it", &picture, 30, 0x7f7f00U);
	free(picture.pixels);
	wb_vector_release(&list.items);

	/* A group multiplying green over the blue rectangle before it, inside the half-opaque group. */
	start(&list);
	add(&list, PAINT_RECT, 0, 20, 0xffff0000U);
	add(&list, PAINT_RECT, 20, 20, 0xff0000ffU);
	item = add(&list, PAINT_GROUP, 20, 20, 0);
	item->blend = PAINT_BLEND_MULTIPLY;
	add(&list, PAINT_RECT, 20, 20, 0xff00ff00U);
	add(&list, PAINT_GROUP_END, 0, 0, 0);
	add(&list, PAINT_GROUP_END, 0, 0, 0);
	error = paint_software_blended(&list, NULL, 3U, 5U, &scroll, WIDTH, HEIGHT, &clip, NULL, &picture);
	if (error != 0)
		exit(1);
	expect("blend, over the item before it", &picture, 30, 0x008000U);
	free(picture.pixels);
	wb_vector_release(&list.items);

	printf("browser-group-last-item-host-test: %s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}

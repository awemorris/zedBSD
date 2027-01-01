/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a moving picture in a scene (libbrowser): a list with an
 * image item of a record the page shows frames in is taken into a scene, the
 * record takes the next frame, and the renewed scene is drawn on the CPU.
 *
 *   a. a moving picture's renewed scene shows the new frame;
 *   b. a frame of another size asks for the whole list again (EAGAIN);
 *   c. a picture that does not move leaves the scene standing;
 *   d. the scene made first still shows the first frame.
 *
 * Run from the repository's root by
 * tests/browser-image-moving-scene-host-test.sh.
 * Last line: browser-image-moving-scene-host-test: PASS or FAIL.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "image/image.h"
#include "paint/paint.h"
#include "text/text.h"

#define SIDE		48
#define SMALL_SIDE	32
#define PAGE_SIDE	96
#define RED		0xffff0000U
#define GREEN		0xff00ff00U

static const struct text_font_paths paths = {
	"userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf",
	"userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf",
	"userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
};

static int frame_made(struct img_bitmap *record, int side, uint32_t color, uint64_t lineage, int moving);
static int scene_made(const struct img_bitmap *record, const struct text_system *text, struct paint_scene **out);
static int pixel_drawn(const struct paint_scene *scene, struct text_system *text, uint32_t *pixel);
static int renewed_checked(struct text_system *text, int moving, int side);

int
main(void)
{
	struct text_system text;
	int failed;
	int error;

	/* The text system a renewed scene takes its faces from. */
	error = text_system_open(&text, &paths);
	if (error != 0) {
		printf("browser-image-moving-scene-host-test: FAIL (the fonts)\n");
		return 1;
	}

	/* The three ways a record changes under a scene. */
	failed = renewed_checked(&text, 1, SIDE);
	failed |= renewed_checked(&text, 1, SMALL_SIDE);
	failed |= renewed_checked(&text, 0, SIDE);

	text_system_close(&text);
	printf("browser-image-moving-scene-host-test: %s\n", failed ? "FAIL" : "PASS");
	return failed;
}

/* Puts a new frame of one color into a record, of a lineage (0: the new bitmap's own). */
static int
frame_made(
	struct img_bitmap *record,
	int side,
	uint32_t color,
	uint64_t lineage,
	int moving)
{
	size_t index;
	int error;

	/* The new bitmap. */
	error = img_bitmap_create(record, side, side);
	if (error != 0)
		return error;

	/* Its color. */
	for (index = 0; index < (size_t)side * (size_t)side; index++)
		record->pixels[index] = color;

	/* The picture it is a frame of. */
	if (lineage != 0U)
		record->lineage = lineage;
	record->moving = moving;
	return 0;
}

/* Takes into a scene a list of one image item of a record, on a white page. */
static int
scene_made(
	const struct img_bitmap *record,
	const struct text_system *text,
	struct paint_scene **out)
{
	struct paint_list list;
	struct paint_item item;
	int error;

	/* The page. */
	paint_list_init(&list);
	list.canvas_color = 0xffffffffU;
	list.canvas_own = 0xffffffffU;
	list.width = PAGE_SIDE * LAYOUT_UNIT;
	list.height = PAGE_SIDE * LAYOUT_UNIT;

	/* The image, as large as the record, at the page's corner. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_IMAGE;
	item.color = 0xff000000U;
	item.width = SIDE * LAYOUT_UNIT;
	item.height = SIDE * LAYOUT_UNIT;
	item.image = record;
	error = wb_vector_push(&list.items, &item);
	if (error != 0)
		return error;

	error = paint_scene_make(&list, text, out);
	return error;
}

/* Draws a scene on the CPU and gives the pixel in the middle of its image. */
static int
pixel_drawn(
	const struct paint_scene *scene,
	struct text_system *text,
	uint32_t *pixel)
{
	struct paint_bitmap bitmap;
	int error;

	/* The page's pixels. */
	error = paint_bitmap_create(&bitmap, PAGE_SIDE, PAGE_SIDE);
	if (error != 0)
		return error;

	error = paint_software(&scene->list, text, 0, &bitmap, NULL);
	if (error == 0)
		*pixel = bitmap.pixels[(size_t)(SIDE / 2) * PAGE_SIDE + SIDE / 2];

	paint_bitmap_release(&bitmap);
	return error;
}

/*
 * Makes a scene of a red frame, puts a green frame of a side into the record
 * and renews the scene; reports 1 when what comes is not what a record that
 * moves or does not move gives.
 */
static int
renewed_checked(
	struct text_system *text,
	int moving,
	int side)
{
	struct img_bitmap record;
	struct paint_scene *scene;
	struct paint_scene *renewed;
	uint64_t lineage;
	uint32_t pixel;
	int failed;
	int error;

	/* The red frame and its scene. */
	error = frame_made(&record, SIDE, RED, 0U, moving);
	if (error != 0) {
		printf("FAIL: the first frame (moving %d)\n", moving);
		return 1;
	}
	lineage = record.lineage;
	error = scene_made(&record, text, &scene);
	if (error != 0) {
		printf("FAIL: the first scene (moving %d)\n", moving);
		img_bitmap_release(&record);
		return 1;
	}

	/* The green frame in the same record. */
	img_bitmap_release(&record);
	error = frame_made(&record, side, GREEN, lineage, moving);
	if (error != 0) {
		printf("FAIL: the second frame (moving %d)\n", moving);
		paint_scene_release(scene);
		return 1;
	}

	renewed = NULL;
	error = paint_scene_renew(scene, text, &renewed);
	failed = 0;

	/* A frame of another size is not drawn in the place of the old one. */
	if (moving && side != SIDE) {
		if (error != EAGAIN) {
			printf("FAIL: b: a frame of another size gave %d, not EAGAIN\n", error);
			failed = 1;
		}
	} else if (moving) {
		/* A new scene, which shows the new frame. */
		if (error != 0 || renewed == NULL) {
			printf("FAIL: a: no renewed scene (%d)\n", error);
			failed = 1;
		} else {
			pixel = 0U;
			error = pixel_drawn(renewed, text, &pixel);
			if (error != 0 || pixel != GREEN) {
				printf("FAIL: a: the renewed scene draws %08x, not green\n", pixel);
				failed = 1;
			}
		}
	} else if (error != 0 || renewed != NULL) {
		/* A picture that does not move leaves the scene standing. */
		printf("FAIL: c: a picture that does not move gave %d, scene %p\n", error, (void *)renewed);
		failed = 1;
	}

	/* The first scene keeps the first frame. */
	pixel = 0U;
	error = pixel_drawn(scene, text, &pixel);
	if (error != 0 || pixel != RED) {
		printf("FAIL: d: the first scene draws %08x, not red (moving %d, side %d)\n", pixel, moving, side);
		failed = 1;
	}

	if (renewed != NULL)
		paint_scene_release(renewed);
	paint_scene_release(scene);
	img_bitmap_release(&record);
	return failed;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One item of the GPU renderer's frame, in the two forms it takes: struct
 * gpu_instance as paint/vulkan.c stages it (paint/damage.c and
 * paint/diagnose.c read it), and struct gpu_item as the vertex shaders read
 * it, which gpu_item_pack makes of a staged one when the buffer is written.
 * Also the cuts of a large rounded rectangle or image into pieces that the
 * renderer and its pixel test draw alike.  Private to the GPU renderer.
 */

#ifndef KEILAND_BROWSER_PAINT_INSTANCE_H
#define KEILAND_BROWSER_PAINT_INSTANCE_H

#include "css/css.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* The unit square: two triangles of six corners, four floats each, drawn once for each item. */
#define GPU_CORNERS		6U

/* The kinds of instance, as the fragment shader reads them. */
#define GPU_KIND_RECT		0.0f
#define GPU_KIND_GLYPH		1.0f
#define GPU_KIND_IMAGE		2.0f
#define GPU_KIND_VERTICAL_GLYPH	3.0f
#define GPU_KIND_UP_GLYPH	4.0f
#define GPU_KIND_ROUND_RECT	5.0f
#define GPU_KIND_SHADOW		6.0f
#define GPU_KIND_RAMP		7.0f

/*
 * What the detail word of a packed item adds to its kind: that a glyph
 * shows an image, an image is a mask or a shadow is inset
 * (GPU_DETAIL_OTHER), and that an image reads the nearest texel
 * (GPU_DETAIL_NEAREST).  A blurred shadow's detail is instead its flag of
 * being inset plus twice its deviation in GPU_DETAIL_SIGMA_STEPS of a pixel.
 */
#define GPU_DETAIL_OTHER	8.0f
#define GPU_DETAIL_NEAREST	16.0f
#define GPU_DETAIL_SIGMA_STEPS	64.0f

/*
 * A rounded rectangle's ring keeps its width in whole pixels in the first of atlas (0: none), and its detail word adds
 * GPU_DETAIL_RING_STEP times it.  A ring wider than GPU_RING_MOST is drawn as rows instead, so that the alpha and 256
 * times the detail word stay exact in a float.
 */
#define GPU_DETAIL_RING_STEP	32.0f
#define GPU_RING_MOST		1000

/* The pieces a ring is cut into: the four straight bars between the corners, then the four corners. */
#define GPU_RING_PIECES		8
#define GPU_RING_BARS		4

/*
 * What the detail word of a gradient's ramp adds to its kind (GPU_KIND_RAMP):
 * GPU_DETAIL_RAMP_KIND for each of the ramp kinds past the first (IMG_RAMP_*),
 * and GPU_DETAIL_RAMP_REPEAT for a repeating one.  Its own shader reads them.
 */
#define GPU_DETAIL_RAMP_KIND	8.0f
#define GPU_DETAIL_RAMP_REPEAT	32.0f

/*
 * One instance: the exact rectangle in pixels (left, top, right, bottom),
 * the straight color (red, green, blue, alpha from 0 to 1), the atlas
 * place with the kind (u, v in texels, kind, unused), and for an image
 * the unclipped rectangle's top left with its texels to a pixel (x, y,
 * scale x, scale y) and its size in texels (width, height, unused,
 * unused), and the rounded clip that cuts it: its rectangle in pixels
 * (right not past left: none) and its corners' horizontal and vertical
 * radii (top left, top right, bottom right, bottom left); and, for a
 * rounded rectangle (kind GPU_KIND_ROUND_RECT), its ring's width in the first of atlas and its whole rectangle before
 * it was cut to its clip (left, top, right, bottom), with its corners'
 * horizontal radii in source and vertical ones in texels; a piece of a
 * blurred shadow (kind GPU_KIND_SHADOW) keeps the shadow's rounded rectangle
 * in the same fields (shape, source and texels), the Gaussian's standard
 * deviation in pixels in the first of atlas (0: an inset shadow without
 * blur) and whether it is inset in the last (1: it covers what the
 * rectangle leaves).  A glyph that shows an image (the last of atlas 1)
 * keeps the image's place in the atlas and its tile's top left in pixels
 * in shape, and the image's size in texels and its texels to a pixel in
 * texels.  An image's texels z and w are the size in texels of the texture of its own that it is read
 * from (0 when it is in the atlas).
 *
 * A gradient's ramp (kind GPU_KIND_RAMP) keeps in source what places it (the pixel of the point's origin and what a
 * pixel adds to it), in texels the factor and bias that give its place along the ramp and the size of its texture, in
 * shape its place in the atlas, its rows and its turn, and in the first two of atlas its ramp kind and whether it
 * repeats; its color's alpha is the item's.
 */
struct gpu_instance {
	float rect[4];
	float color[4];
	float atlas[4];
	float source[4];
	float texels[4];
	float clip[4];
	float radius_x[4];
	float radius_y[4];
	float shape[4];
};

/*
 * An item as the vertex shaders read it, one for each instance: the V3D
 * (the Raspberry Pi's) takes at most 32 words in and out of each shader, so
 * a staged instance's fields are packed into 30 floats and the corner's two.
 * paint[0] is the color's red, green and blue in 255ths (red * 65536 +
 * green * 256 + blue); paint[1] is its alpha in 255ths plus 256 times the
 * detail word, the kind with what GPU_DETAIL_* add.  A glyph's source holds
 * what added to a pixel's place gives its texel (a sideways one's from the
 * rotated place), an image's shape its place in the atlas, and the other
 * fields are the instance's.
 */
struct gpu_item {
	float rect[4];
	float paint[2];
	float source[4];
	float texels[4];
	float shape[4];
	float clip[4];
	float radius_x[4];
	float radius_y[4];
};

_Static_assert(sizeof(struct gpu_item) == 120U, "the shaders read 30 floats an item");

/*
 * The boxes a rounded box cuts a rectangle into: the middle band, the top and
 * bottom ones, and the four corners; the first GPU_SPLIT_BANDS of them lie
 * outside every corner's box.
 */
#define GPU_SPLIT_PIECES	7
#define GPU_SPLIT_BANDS		3

/* The most boxes an image is drawn in: the three bands, then the four corners and the four strips of its edges. */
#define GPU_IMAGE_PIECES	11

/*
 * The boxes of an image drawn in pieces, whole pixels of the target (left,
 * top, right, bottom) that do not overlap: the first brief ones drawn by the
 * short way, the rest by the long shader.
 */
struct gpu_image_pieces {
	int32_t boxes[GPU_IMAGE_PIECES][4];
	int brief;
	int count;
};

/* Whether a rectangle (left, top, right, bottom) lies on whole pixels. */
static inline int
gpu_rect_whole(
	const float *rect)
{
	int edge;

	for (edge = 0; edge < 4; edge++) {
		if (rect[edge] != floorf(rect[edge]))
			return 0;
	}

	/* Succeeded: whole. */
	return 1;
}

/* Writes a box as left, top, right and bottom. */
static inline void
gpu_box(
	float *box,
	float left,
	float top,
	float right,
	float bottom)
{
	box[0] = left;
	box[1] = top;
	box[2] = right;
	box[3] = bottom;
}

/*
 * Cuts a rectangle (left, top, right, bottom) by a rounded box and its corners' horizontal and vertical radii
 * (clockwise from the top left) into boxes that do not overlap: the first GPU_SPLIT_BANDS of them the middle band
 * and the parts above and below between the corners, whose pixels lie outside every corner's box, then the four
 * corners.  A box may reach past the rectangle or be empty; the caller cuts each to it.  Returns 0, the boxes
 * unwritten, when the corners leave no middle.
 */
static inline int
gpu_round_boxes(
	const float *rect,
	const float *box,
	const float *radius_x,
	const float *radius_y,
	float boxes[GPU_SPLIT_PIECES][4])
{
	float left;
	float right;
	float top;
	float bottom;

	/* The whole pixels between the boxes of the corners. */
	left = ceilf(box[0] + fmaxf(radius_x[CSS_TOP_LEFT], radius_x[CSS_BOTTOM_LEFT]));
	right = floorf(box[2] - fmaxf(radius_x[CSS_TOP_RIGHT], radius_x[CSS_BOTTOM_RIGHT]));
	top = ceilf(box[1] + fmaxf(radius_y[CSS_TOP_LEFT], radius_y[CSS_TOP_RIGHT]));
	bottom = floorf(box[3] - fmaxf(radius_y[CSS_BOTTOM_RIGHT], radius_y[CSS_BOTTOM_LEFT]));
	if (left >= right || top >= bottom)
		return 0;

	/* The boxes, left, top, right, bottom: the middle band, the top and bottom ones, then the corners clockwise. */
	gpu_box(boxes[0], rect[0], top, rect[2], bottom);
	gpu_box(boxes[1], left, rect[1], right, top);
	gpu_box(boxes[2], left, bottom, right, rect[3]);
	gpu_box(boxes[3], rect[0], rect[1], left, top);
	gpu_box(boxes[4], right, rect[1], rect[2], top);
	gpu_box(boxes[5], right, bottom, rect[2], rect[3]);
	gpu_box(boxes[6], rect[0], bottom, left, rect[3]);

	/* Succeeded: the boxes are cut. */
	return 1;
}

/*
 * Cuts a ring (of a width in from a rounded box) into boxes that do not overlap, from the boxes gpu_round_boxes made of
 * the box with radii no smaller than the width: the four straight bars between the corners, then the four corners.  The
 * hole inside is in none.
 */
static inline void
gpu_ring_boxes(
	const float *box,
	float width,
	const float boxes[GPU_SPLIT_PIECES][4],
	float pieces[GPU_RING_PIECES][4])
{
	float left;
	float right;
	float top;
	float bottom;
	int corner;

	/* Where the corners' boxes end. */
	left = boxes[1][0];
	right = boxes[1][2];
	top = boxes[0][1];
	bottom = boxes[0][3];

	/* The top, bottom, left and right bars, then the corners clockwise. */
	gpu_box(pieces[0], left, box[1], right, box[1] + width);
	gpu_box(pieces[1], left, box[3] - width, right, box[3]);
	gpu_box(pieces[2], box[0], top, box[0] + width, bottom);
	gpu_box(pieces[3], box[2] - width, top, box[2], bottom);
	for (corner = 0; corner < 4; corner++)
		memcpy(pieces[GPU_RING_BARS + corner], boxes[GPU_SPLIT_BANDS + corner], sizeof(pieces[0]));
}

/*
 * Cuts an image's item (gpu_instance_image_plain) into the boxes it is drawn
 * in, in a target of width by height pixels.  The short way draws it only in
 * the whole pixels its rectangle covers, and away from its rounded clip's
 * corners; the corners and the strips one pixel wide along an edge between two
 * pixels are left to the long shader.  Returns 0 when the short way would draw
 * none of it (the corners leave no middle, say).
 */
static inline int
gpu_image_cut(
	const struct gpu_instance *instance,
	uint32_t width,
	uint32_t height,
	struct gpu_image_pieces *pieces)
{
	float cut[GPU_IMAGE_PIECES][4];
	float boxes[GPU_SPLIT_PIECES][4];
	float inner[4];
	float outer[4];
	float left;
	float top;
	float right;
	float bottom;
	int middle;
	int piece;
	int count;

	/* The whole pixels inside the rectangle, and the ones it touches. */
	gpu_box(inner, ceilf(instance->rect[0]), ceilf(instance->rect[1]), floorf(instance->rect[2]), floorf(instance->rect[3]));
	gpu_box(outer, floorf(instance->rect[0]), floorf(instance->rect[1]), ceilf(instance->rect[2]), ceilf(instance->rect[3]));
	if (inner[0] >= inner[2] || inner[1] >= inner[3])
		return 0;

	/* Where the corners' boxes end: of a rounded clip, within the inner pixels; with none, the corners are empty. */
	if (instance->clip[2] > instance->clip[0]) {
		middle = gpu_round_boxes(instance->rect, instance->clip, instance->radius_x, instance->radius_y, boxes);
		if (!middle)
			return 0;
		left = fminf(fmaxf(boxes[1][0], inner[0]), inner[2]);
		right = fminf(fmaxf(boxes[1][2], inner[0]), inner[2]);
		top = fminf(fmaxf(boxes[0][1], inner[1]), inner[3]);
		bottom = fminf(fmaxf(boxes[0][3], inner[1]), inner[3]);
	} else {
		left = outer[0];
		right = outer[2];
		top = inner[1];
		bottom = inner[3];
	}

	/* The three bands of the short way, then the four corners and the strips of the left, right, top and bottom edges. */
	gpu_box(cut[0], inner[0], top, inner[2], bottom);
	gpu_box(cut[1], left, inner[1], right, top);
	gpu_box(cut[2], left, bottom, right, inner[3]);
	gpu_box(cut[3], outer[0], outer[1], left, top);
	gpu_box(cut[4], right, outer[1], outer[2], top);
	gpu_box(cut[5], right, bottom, outer[2], outer[3]);
	gpu_box(cut[6], outer[0], bottom, left, outer[3]);
	gpu_box(cut[7], outer[0], top, inner[0], bottom);
	gpu_box(cut[8], inner[2], top, outer[2], bottom);
	gpu_box(cut[9], left, outer[1], right, inner[1]);
	gpu_box(cut[10], left, inner[3], right, outer[3]);

	/* Each box within the target, the empty ones left out. */
	count = 0;
	pieces->brief = 0;
	for (piece = 0; piece < GPU_IMAGE_PIECES; piece++) {
		left = fmaxf(cut[piece][0], 0.0f);
		top = fmaxf(cut[piece][1], 0.0f);
		right = fminf(cut[piece][2], (float)width);
		bottom = fminf(cut[piece][3], (float)height);
		if (left >= right || top >= bottom)
			continue;
		pieces->boxes[count][0] = (int32_t)left;
		pieces->boxes[count][1] = (int32_t)top;
		pieces->boxes[count][2] = (int32_t)right;
		pieces->boxes[count][3] = (int32_t)bottom;
		count++;
		if (piece < GPU_SPLIT_BANDS)
			pieces->brief = count;
	}
	pieces->count = count;

	/* Succeeded: cut, unless the short way has nothing. */
	return pieces->brief > 0;
}

/* Whether an instance is a piece of a blurred shadow, which a shader of its own draws. */
static inline int
gpu_instance_blurred(
	const struct gpu_instance *instance)
{
	/* Only a shadow keeps a deviation in the atlas's first word. */
	if (instance->atlas[2] != GPU_KIND_SHADOW)
		return 0;

	/* An inset one without blur covers by area, as a rounded rectangle does. */
	if (instance->atlas[0] <= 0.0f)
		return 0;

	/* Succeeded: a blurred piece. */
	return 1;
}

/* Whether an instance is a glyph that shows an image, which a shader of its own draws. */
static inline int
gpu_instance_tiled(
	const struct gpu_instance *instance)
{
	/* Only glyphs, upright or sideways, are filled so (an image's flag of the same word says it is a mask). */
	if (instance->atlas[2] != GPU_KIND_GLYPH &&
	    instance->atlas[2] != GPU_KIND_VERTICAL_GLYPH &&
	    instance->atlas[2] != GPU_KIND_UP_GLYPH)
		return 0;

	/* And only one that shows an image. */
	if (instance->atlas[3] <= 0.5f)
		return 0;

	/* Succeeded: a glyph filled with an image. */
	return 1;
}

/* Whether an instance is a gradient's ramp, which a shader of its own draws. */
static inline int
gpu_instance_ramp(
	const struct gpu_instance *instance)
{
	if (instance->atlas[2] != GPU_KIND_RAMP)
		return 0;

	/* Succeeded: a ramp. */
	return 1;
}

/* Whether an instance is a glyph the short way draws: upright, not filled with an image, with no rounded clip. */
static inline int
gpu_instance_glyph_plain(
	const struct gpu_instance *instance)
{
	/* An upright glyph that shows its own color. */
	if (instance->atlas[2] != GPU_KIND_GLYPH || instance->atlas[3] > 0.5f)
		return 0;

	/* Without a rounded clip. */
	if (instance->clip[2] > instance->clip[0])
		return 0;

	/* Succeeded: a glyph the short way draws. */
	return 1;
}

/*
 * Whether an instance is an image the short way draws: with its own colors (not a mask) and not read by the nearest
 * texel.  It draws one with no rounded clip and on whole pixels (so that it covers every pixel its quad touches,
 * whole) as it is, and another only in the pieces gpu_image_cut leaves it.
 */
static inline int
gpu_instance_image_plain(
	const struct gpu_instance *instance)
{
	/* An image that shows its own colors, read as the texture's filter reads it. */
	if (instance->atlas[2] != GPU_KIND_IMAGE || instance->atlas[3] > 0.5f || instance->shape[0] > 0.5f)
		return 0;

	/* Succeeded: an image the short way draws. */
	return 1;
}

/* Packs a staged instance into the item the vertex shaders read; item is only written (it may be uncached). */
static inline void
gpu_item_pack(
	struct gpu_item *item,
	const struct gpu_instance *instance)
{
	float color[4];
	float kind;
	float detail;
	float sigma;
	int blurred;
	int at;

	/* The fields the shaders read as the instance has them. */
	memcpy(item->rect, instance->rect, sizeof(item->rect));
	memcpy(item->source, instance->source, sizeof(item->source));
	memcpy(item->texels, instance->texels, sizeof(item->texels));
	memcpy(item->shape, instance->shape, sizeof(item->shape));
	memcpy(item->clip, instance->clip, sizeof(item->clip));
	memcpy(item->radius_x, instance->radius_x, sizeof(item->radius_x));
	memcpy(item->radius_y, instance->radius_y, sizeof(item->radius_y));

	/* The color in whole 255ths, which the two words of paint hold exactly. */
	for (at = 0; at < 4; at++)
		color[at] = floorf(instance->color[at] * 255.0f + 0.5f);

	/* The detail word: the kind, and the flag of the instance's last atlas word. */
	kind = instance->atlas[2];
	detail = kind;
	if (instance->atlas[3] > 0.5f)
		detail += GPU_DETAIL_OTHER;

	/* A rounded rectangle's ring goes in its detail word. */
	if (kind == GPU_KIND_ROUND_RECT)
		detail += GPU_DETAIL_RING_STEP * instance->atlas[0];

	/* A glyph's texel is at a fixed offset from the pixel's place, turned for a sideways one. */
	if (kind == GPU_KIND_GLYPH) {
		item->source[0] = instance->atlas[0] - instance->rect[0];
		item->source[1] = instance->atlas[1] - instance->rect[1];
		item->source[2] = 0.0f;
	} else if (kind == GPU_KIND_VERTICAL_GLYPH) {
		item->source[0] = instance->atlas[0] - instance->source[1];
		item->source[1] = instance->atlas[1] + instance->source[2] - 1.0f + instance->source[0];
	} else if (kind == GPU_KIND_UP_GLYPH) {
		item->source[0] = instance->atlas[0] + instance->source[2] - 1.0f + instance->source[1];
		item->source[1] = instance->atlas[1] - instance->source[0];
	} else if (kind == GPU_KIND_IMAGE) {
		/* An image's place in the atlas, and whether it reads the nearest texel. */
		if (instance->shape[0] > 0.5f)
			detail += GPU_DETAIL_NEAREST;
		item->shape[0] = floorf(instance->atlas[0]);
		item->shape[1] = floorf(instance->atlas[1]);
	} else if (kind == GPU_KIND_RAMP) {
		/* A ramp's kind and folding go in its detail; its first atlas words are no texel's place. */
		detail = kind + GPU_DETAIL_RAMP_KIND * (instance->atlas[0] - 1.0f) + GPU_DETAIL_RAMP_REPEAT * instance->atlas[1];
	}

	/* A blurred shadow's detail is its deviation and its flag of being inset, which its own shader reads. */
	blurred = gpu_instance_blurred(instance);
	if (blurred) {
		sigma = floorf(instance->atlas[0] * GPU_DETAIL_SIGMA_STEPS + 0.5f);
		detail = 2.0f * sigma;
		if (instance->atlas[3] > 0.5f)
			detail += 1.0f;
	}

	/* The color and the detail word. */
	item->paint[0] = color[0] * 65536.0f + color[1] * 256.0f + color[2];
	item->paint[1] = color[3] + 256.0f * detail;
}

#endif

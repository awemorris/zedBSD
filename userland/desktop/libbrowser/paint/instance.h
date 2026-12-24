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
 * Private to the GPU renderer.
 */

#ifndef KEILAND_BROWSER_PAINT_INSTANCE_H
#define KEILAND_BROWSER_PAINT_INSTANCE_H

#include <math.h>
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
 * One instance: the exact rectangle in pixels (left, top, right, bottom),
 * the straight color (red, green, blue, alpha from 0 to 1), the atlas
 * place with the kind (u, v in texels, kind, unused), and for an image
 * the unclipped rectangle's top left with its texels to a pixel (x, y,
 * scale x, scale y) and its size in texels (width, height, unused,
 * unused), and the rounded clip that cuts it: its rectangle in pixels
 * (right not past left: none) and its corners' horizontal and vertical
 * radii (top left, top right, bottom right, bottom left); and, for a
 * rounded rectangle (kind GPU_KIND_ROUND_RECT), its whole rectangle before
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
 * Whether an instance is an image the short way draws, but for a rounded clip it may have: with its own colors (not a
 * mask), not read by the nearest texel, and on whole pixels (so that it covers every pixel its quad touches, whole).
 */
static inline int
gpu_instance_image_plain(
	const struct gpu_instance *instance)
{
	int edge;

	/* An image that shows its own colors, read as the texture's filter reads it. */
	if (instance->atlas[2] != GPU_KIND_IMAGE || instance->atlas[3] > 0.5f || instance->shape[0] > 0.5f)
		return 0;

	/* On whole pixels (the clip's straight edges may cut it between two). */
	for (edge = 0; edge < 4; edge++) {
		if (instance->rect[edge] != floorf(instance->rect[edge]))
			return 0;
	}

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

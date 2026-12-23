/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One item of the GPU renderer's frame as the vertex shader reads it
 * (paint/vulkan.c stages them; paint/diagnose.c reads them).  Private to the
 * GPU renderer.
 */

#ifndef KEILAND_BROWSER_PAINT_INSTANCE_H
#define KEILAND_BROWSER_PAINT_INSTANCE_H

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

#endif

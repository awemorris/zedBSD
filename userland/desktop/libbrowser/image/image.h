/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Images (plan/ws074/design.md §10): the kind of an image told from its
 * first bytes, and its decoding into a bitmap the renderers draw.  JPEG
 * goes through libjpeg, PNG through libpng, GIF through
 * libgif (the first frame) and WebP through libwebp (still
 * images); the module depends on nothing of the browser but base.
 */

#ifndef KEILAND_BROWSER_IMAGE_H
#define KEILAND_BROWSER_IMAGE_H

#include <stddef.h>
#include <stdint.h>

/* The kinds of image the browser decodes. */
enum img_kind {
	IMG_UNKNOWN,
	IMG_JPEG,
	IMG_PNG,
	IMG_GIF,
	IMG_WEBP
};

/*
 * A decoded image: width by height pixels, rows top to bottom, each
 * 0xAARRGGBB with straight (not premultiplied) alpha, as the display list
 * and both renderers take them.  The pixels are the bitmap's own (freed by
 * img_bitmap_release).  serial tells bitmaps apart for the life of the
 * program (a GPU keeps an image's pixels by it).
 *
 * The pixels of a bitmap made by img_bitmap_create are held (hold): a
 * committed frame of the page holds them too (img_hold_retain), so that
 * they outlive the bitmap until the frame lets go; whoever draws into such
 * a bitmap again first makes its pixels its own (img_bitmap_writable).
 * A hold on the pixels of a record a drawer keeps (a canvas's or a
 * video's) is taken on the page's thread only: the drawer reads a count
 * of 1 as pixels nobody else can come to hold, and draws into them.
 * A bitmap whose pixels live in an arena has no hold.
 */
struct img_hold;
struct wb_buffer;

struct img_bitmap {
	uint32_t *pixels;
	struct img_hold *hold;
	int width;
	int height;
	uint64_t serial;
	/*
	 * The serial the bitmap was made with, which it keeps when its pixels are drawn again (img_bitmap_renew): a GPU
	 * that holds an older serial of the same lineage holds a picture the bitmap no longer shows.  0 for a bitmap
	 * not made by img_bitmap_create.
	 */
	uint64_t lineage;
	/*
	 * Where the pixels may differ from the picture the bitmap had at the serial changed_since (changed: left, top,
	 * right, bottom; empty when nowhere), for a drawing that keeps a picture of the lineage of that serial or a later
	 * one; changed_since 0 when that is not known (the whole picture may differ).
	 */
	uint64_t changed_since;
	int changed[4];
	/* Set for a vector picture that has no size and no ratio of its own (the default size stands in). */
	int no_ratio;
	/* A vector picture whose width or height attribute is zero, or that is drawn smaller than its attributes' size, has that natural size apart from its bitmap's (has_natural). */
	int has_natural;
	int natural_width;
	int natural_height;
	/* The width over the height of a vector picture that has only that of a size (a viewBox, and no width or height): it is laid out as wide as its room.  0 for any other. */
	float view_ratio;
	/* Set for a picture drawn from vector markup, which the page can draw again at the size it is shown. */
	int vector;
	/*
	 * Not 0 for the stand-in of a video that a layer below the window shows: the bitmap keeps the video's size (width and
	 * height), has no pixels (NULL), and the display list paints a hole for it in place of the image.  The number tells
	 * the layer apart in the view.  An ordinary image has 0.
	 */
	uint32_t layer;
	/*
	 * Set for a picture of the page that has its size (from its header) and waits for its pixels, which the page puts
	 * into this same record when they come; cleared when they come or the picture cannot be decoded.  0 for every
	 * other bitmap.
	 */
	int waiting;
};

/* The size layout gives a picture: its natural size when it has one apart from its bitmap's. */
static inline int
img_natural_width(
	const struct img_bitmap *bitmap)
{
	return bitmap->has_natural ? bitmap->natural_width : bitmap->width;
}

static inline int
img_natural_height(
	const struct img_bitmap *bitmap)
{
	return bitmap->has_natural ? bitmap->natural_height : bitmap->height;
}

/* The largest image decoded, in pixels (the decoders refuse more). */
#define IMG_PIXELS_MAX		((size_t)64 * 1024U * 1024U)

/* Decoding (decode.c, and one file per kind). */
enum img_kind img_sniff(const unsigned char *bytes, size_t length);
int img_decode(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_probe(const unsigned char *bytes, size_t length, int *width, int *height);
int img_probe_webp(const unsigned char *bytes, size_t length, int *width, int *height);
void img_bitmap_release(struct img_bitmap *bitmap);
int img_bitmap_create(struct img_bitmap *bitmap, int width, int height);
void img_bitmap_renew(struct img_bitmap *bitmap);
int img_bitmap_writable(struct img_bitmap *bitmap);
int img_bitmap_shared(const struct img_bitmap *bitmap);
struct img_hold *img_hold_retain(const struct img_bitmap *bitmap);
void img_hold_release(struct img_hold *hold);
int img_png_encode(const uint32_t *pixels, int width, int height, struct wb_buffer *out);
int img_decode_jpeg(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_jpeg_orientation(const unsigned char *bytes, size_t length);
int img_decode_png(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_decode_gif(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_decode_webp(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);

#endif

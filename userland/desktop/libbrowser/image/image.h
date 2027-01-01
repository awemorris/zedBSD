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
 * images, and an animation's first frame); the module depends on nothing
 * of the browser but base.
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
 *
 * A canvas may keep a record of its drawing in place of pixels (record), and
 * a frame of that record shows it (drawn): such a bitmap has no pixels, and
 * its hold keeps the frame.  The record is the canvas's surface's, which
 * ends it before it lets go of the bitmap (img_bitmap_release does not).
 *
 * A picture drawn on a GPU by another device is in shared (paint/
 * shared-image.h), with no pixels, and its hold keeps the image.
 */
struct img_hold;
struct img_mip;
struct wb_buffer;
struct canvas_log;
struct canvas_frame;
struct paint_shared_image;

/*
 * One halved level of a bitmap's downscaled copy (mip.c).
 *
 * Each level holds premultiplied-averaged straight 0xAARRGGBB pixels at
 * half the dimensions of the level above it.  Once published on an
 * img_hold, its fields and pixels are immutable until the hold frees it.
 */
struct img_mip {
	uint32_t *pixels;
	int width;
	int height;
	size_t bytes;
	struct img_mip *next;
};

/*
 * Precomputed source span along one axis for one destination pixel (mip.c).
 *
 * first and last are inclusive/exclusive indices inside the clamped source
 * range.  left_weight is the overlap in 256ths of first, right_weight is
 * the overlap in 256ths of last - 1 (when last > first + 1), interior
 * texels all have weight 256, and total_weight is their sum.  uniform is 1
 * when every texel in first..last has weight 256.
 */
struct img_area_span {
	int first;
	int last;
	uint32_t left_weight;
	uint32_t right_weight;
	uint32_t total_weight;
	int uniform;
};

/* The kinds of a color ramp (struct img_ramp). */
#define IMG_RAMP_NONE	0
#define IMG_RAMP_LINEAR	1
#define IMG_RAMP_RADIAL	2
#define IMG_RAMP_CONIC	3

/* The texels of a ramp's row, and the most rows of one. */
#define IMG_RAMP_WIDTH		512
#define IMG_RAMP_ROWS_MAX	256

/* The sides of a vector picture that have no size of their own (img_bitmap's missing_sides). */
#define IMG_NO_WIDTH	1
#define IMG_NO_HEIGHT	2

/*
 * A gradient's color ramp, kept in a bitmap of IMG_RAMP_WIDTH by rows texels, and the geometry that gives a place
 * on a drawn rectangle its texel (paint/gradient.c makes it).  A bitmap with kind IMG_RAMP_NONE is a picture.
 *
 * With p the place measured from origin (a fraction of the rectangle's width and height) times scale (the units
 * p covers across the whole width and height), t is p.x + p.y (linear), the length of p (radial) or the turns of
 * atan2(p.x, -p.y) less turn, folded into 0 to 1 (conic); u = t * factor + bias, clamped to 0 to 1 or, when
 * repeating, folded into it, is where the ramp is read.  The ramp's texels run row after row, each row's first
 * repeating the row before's last, so that a row read between its texels needs no other row.
 */
struct img_ramp {
	int kind;
	int repeating;
	int rows;
	float origin[2];
	float scale[2];
	float factor;
	float bias;
	float turn;
};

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
	/*
	 * A foreignObject's cover (page_svg_cover): the row the picture of the shapes painted over the box starts at, the rows
	 * above it being the mask.  0 when there is no such picture, and for every other bitmap.
	 */
	int front_row;
	/* Set for a vector picture that has no size and no ratio of its own (the default size stands in). */
	int no_ratio;
	/* For a vector picture with no viewBox, the sides its attributes give no size (IMG_NO_WIDTH, IMG_NO_HEIGHT); 0 for any other. */
	int missing_sides;
	/* A vector picture whose width or height attribute is zero, or that is drawn smaller than its attributes' size, has that natural size apart from its bitmap's (has_natural). */
	int has_natural;
	int natural_width;
	int natural_height;
	/* The width over the height of a vector picture that has only that of a size (a viewBox, and no width or height): it is laid out as wide as its room.  0 for any other. */
	float view_ratio;
	/* The width over the height of a vector picture's viewBox, whatever its attributes say; 0 for a picture without one. */
	float box_ratio;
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
	/*
	 * Set for a bitmap whose pixels are known to hold no visible painted content (an empty vector drawing, an empty
	 * mask, or a video placeholder before its first frame is drawn).  0 for ordinary decoded images and canvases.
	 */
	int blank;
	/* Set for a picture of a damaged file, whose pixels are those before the damage: it is shown, but no ImageBitmap is made of it. */
	int partial;
	/*
	 * Set for a picture of the page whose frames the page shows one after another in this same record (each a new
	 * bitmap of the same size and lineage): a scene reads the record again when it changed, as it does a canvas's.
	 */
	int moving;
	/* The record of a canvas's drawing, for a canvas that keeps one in place of pixels (NULL for any other; the canvas's own bitmap only, on the page's thread). */
	struct canvas_log *record;
	/* What a canvas showed when the record was last taken for a frame, in place of pixels (NULL for any other; the hold keeps it). */
	const struct canvas_frame *drawn;
	/* A picture another GPU device draws, read by the GPU renderer only (NULL for any other; the pixels are NULL, the hold keeps it). */
	struct paint_shared_image *shared;
	/* Set (kind not IMG_RAMP_NONE) for a gradient's color ramp, which is read by its geometry and not stretched. */
	struct img_ramp ramp;
};

/*
 * Gives what places a ramp on a rectangle of pixels (its left, top, width and height, whole and uncut): the
 * pixel of p's origin (place x and y) and what one pixel adds to p (place z and w), so that
 * p = (pixel + 0.5 - (x, y)) * (z, w), the same steps in both renderers.
 */
static inline void
img_ramp_place(
	const struct img_ramp *ramp,
	float left,
	float top,
	float width,
	float height,
	float *place)
{
	place[0] = left + ramp->origin[0] * width;
	place[1] = top + ramp->origin[1] * height;
	place[2] = ramp->scale[0] / width;
	place[3] = ramp->scale[1] / height;
}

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

/* Tells whether a bitmap has a picture to draw: pixels, a canvas's record of its drawing or a frame of it, or a shared image. */
static inline int
img_bitmap_drawn(
	const struct img_bitmap *bitmap)
{
	/* Pixels, or the record or the frame that stand for them. */
	if (bitmap->pixels != NULL)
		return 1;
	if (bitmap->record != NULL)
		return 1;
	if (bitmap->drawn != NULL)
		return 1;
	if (bitmap->shared != NULL)
		return 1;
	return 0;
}

/* The largest image decoded, in pixels (the decoders refuse more). */
#define IMG_PIXELS_MAX		((size_t)64 * 1024U * 1024U)

/* Decoding (decode.c, and one file per kind). */
enum img_kind img_sniff(const unsigned char *bytes, size_t length);
int img_decode(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_type_supported(const char *type);
int img_probe(const unsigned char *bytes, size_t length, int *width, int *height);
int img_probe_webp(const unsigned char *bytes, size_t length, int *width, int *height);
void img_bitmap_release(struct img_bitmap *bitmap);
int img_bitmap_create(struct img_bitmap *bitmap, int width, int height);
int img_bitmap_shape(struct img_bitmap *bitmap, int width, int height);
void img_bitmap_drop_pixels(struct img_bitmap *bitmap);
void img_bitmap_renew(struct img_bitmap *bitmap);

/* A serial no bitmap and no other call has, for a picture that is told apart as a bitmap is (a video's planes). */
uint64_t img_serial_next(void);
int img_bitmap_writable(struct img_bitmap *bitmap);
int img_bitmap_shared(const struct img_bitmap *bitmap);
struct img_hold *img_hold_retain(const struct img_bitmap *bitmap);
void img_hold_release(struct img_hold *hold);
struct img_hold *img_hold_owned(void *owner, void (*release)(void *owner));
int img_png_encode(const uint32_t *pixels, int width, int height, struct wb_buffer *out);
int img_jpeg_encode(const uint32_t *pixels, int width, int height, int quality, struct wb_buffer *out);
int img_decode_jpeg(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_jpeg_orientation(const unsigned char *bytes, size_t length);
int img_decode_png(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_decode_gif(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);
int img_decode_webp(const unsigned char *bytes, size_t length, struct img_bitmap *bitmap);

/* Downscaled copies and local area averaging (mip.c). */
const struct img_mip *img_bitmap_mip(const struct img_bitmap *bitmap, int level);
int img_bitmap_mip_eligible(const struct img_bitmap *bitmap);
int img_mip_level(double ratio);
void img_area_span_init(struct img_area_span *span, int min_pos, int max_pos, double low, double high);
void img_area_row(const uint32_t *pixels, size_t stride, const struct img_area_span *xspans, int count, const struct img_area_span *yspan, uint32_t *out);
uint32_t img_sample_area(const uint32_t *pixels, size_t stride, int min_x, int min_y, int max_x, int max_y, double low_x, double high_x, double low_y, double high_y);
void img_mip_release(struct img_mip *mip);
size_t img_mip_bytes_used(void);
struct img_mip **img_hold_mip_slot(struct img_hold *hold);
int img_hold_allows_mip(const struct img_hold *hold, const uint32_t *pixels);

#endif

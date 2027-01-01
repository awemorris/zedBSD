/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pieces a drawing on a canvas is made of: rectangles of whole pixels
 * with a color, a coverage and, when the shape has edges inside them, a
 * mask that says how much of each pixel they cover (canvas-mask.c).  A
 * glyph of a text is such a rectangle with its own mask.
 *
 * A record (canvas-log.c) keeps the pieces drawn since the canvas was last
 * cleared as runs of quads, numbered from the canvas's beginning.  A frame
 * of it is a copy that no longer changes, which another thread may draw
 * from, or make into pixels on the CPU.  None of them knows a GPU or the
 * DOM.
 */

#ifndef KEILAND_BROWSER_CANVAS_LOG_H
#define KEILAND_BROWSER_CANVAS_LOG_H

#include "base/base.h"
#include "base/thread.h"
#include "image/image.h"
#include "vector/vec-gradient.h"

#include <stddef.h>
#include <stdint.h>

/*
 * How much a record holds before the canvas gives it up and draws into pixels
 * again: the masks of glyphs and of other shapes, the pictures (and the side
 * of one), the least size of the whole record a small canvas may have, and
 * the bytes a quad costs to send to a GPU, and the different gradient ramps
 * a record holds.
 */
#define CANVAS_LOG_GLYPH_BYTES_MAX	((size_t)2U * 1024U * 1024U)
#define CANVAS_LOG_TILE_BYTES_MAX	((size_t)1U * 1024U * 1024U)
#define CANVAS_LOG_PICTURE_BYTES_MAX	((size_t)8U * 1024U * 1024U)
#define CANVAS_LOG_PICTURE_SIDE_MAX	1920
#define CANVAS_LOG_BYTES_MIN		((size_t)1U * 1024U * 1024U)
#define CANVAS_LOG_INSTANCE_BYTES	64U
#define CANVAS_LOG_RAMPS_MAX		64U

/*
 * The largest part of a picture drawImage records by pointing at it (its
 * side and its bytes), and how much of such pictures a record holds before it
 * is given up: the bytes and the number of the different parts, and the bytes
 * of the whole pictures they are of.
 */
#define CANVAS_PLACED_SIDE_MAX		2048
#define CANVAS_PLACED_BYTES_MAX		((size_t)4U * 1024U * 1024U)
#define CANVAS_LOG_PLACED_BYTES_MAX	((size_t)8U * 1024U * 1024U)
#define CANVAS_LOG_PLACED_COUNT_MAX	1024U
#define CANVAS_LOG_SOURCES_BYTES_MAX	((size_t)64U * 1024U * 1024U)

/*
 * Where a drawing writes its pixels: the pixel (x, y) of the canvas, inside
 * left..right and top..bottom (which are inside the canvas), is
 * pixels[(y - top) * stride + (x - left)].  The canvas's surface points it
 * at its bitmap once the pixels are the canvas's own (canvas_touch).
 */
struct canvas_output {
	uint32_t *pixels;
	int stride;
	int left;
	int top;
	int right;
	int bottom;
};

/*
 * A mask: how much of each pixel a piece of a shape covers.  It never
 * changes after it is made, and refs is changed atomically: the records of
 * a drawing, the cache of the glyphs and the frames may hold it on their
 * own threads.  kept says the cache of the glyphs made it (others are drawn
 * once), and counted is the count of the record that counted it last (the
 * page's thread only); a record that draws the same kept masks in turns with
 * another counts them again each time.
 */
struct canvas_mask {
	unsigned refs;
	/* A number no other mask of the program had. */
	uint64_t serial;
	int width;
	int height;
	int kept;
	uint64_t counted;
	/* width by height alphas, row by row. */
	unsigned char *alpha;
};

/*
 * The colors of a gradient's stops along it: VEC_RAMP_WIDTH_MAX texels,
 * premultiplied 0xAARRGGBB (vec_gradient_ramp).  It never changes after it is
 * made, and refs is changed atomically, as a mask's are.  serial is a number
 * no other ramp of the program had, hash that of the texels (two ramps of one
 * content have the same), opaque says every texel's alpha is 255.
 */
struct canvas_ramp {
	unsigned refs;
	uint64_t serial;
	uint32_t hash;
	int width;
	int opaque;
	uint32_t first_color;
	uint32_t last_color;
	uint32_t *texels;
};

/*
 * How a pixel of the canvas finds its color in a picture: the pixel's centre
 * mapped into the picture's pixels, read inside the part (left, top, right,
 * bottom), blended when smooth.  A pattern wraps in a direction that repeats
 * and is transparent outside in one that does not.  A picture drawn in a
 * rectangle (held, drawImage) has inverse give the point p of the user's
 * space instead, kept in limits (left, top, right, bottom), its point of the
 * picture s + (p - d) / scale, and the pixels outside the part are the part's
 * edge ones.
 */
struct canvas_sampling {
	struct vec_matrix inverse;
	int part[4];
	int repeat_x;
	int repeat_y;
	int smooth;
	int held;
	double limits[4];
	double sx;
	double sy;
	double dx;
	double dy;
	double scale_x;
	double scale_y;
};

/*
 * What a run paints from a gradient or a pattern: the gradient's geometry as
 * the drawing found it (no stops: the ramp holds them) and the ramp, or,
 * when the ramp is NULL, the picture sampled (its hold kept by the fill), the
 * size of the whole picture it is of and how it is sampled; and the global
 * alpha.  It never changes after it is made; refs is changed atomically.
 */
struct canvas_fill {
	unsigned refs;
	struct vec_gradient gradient;
	double alpha;
	struct canvas_ramp *ramp;
	struct img_bitmap picture;
	int source_width;
	int source_height;
	struct canvas_sampling sampling;
};

/*
 * A picture placed on the canvas by drawImage: the pixels of it the sampling
 * reads (left, top, right, bottom; the edge ones stand for what lies beyond),
 * the rectangle drawn into and the pixels of it drawn (cut to the canvas and
 * the clip), and the map of a point p of the canvas to the picture's point
 * s + (p - d) / scale, with the global alpha and whether it is smoothed.
 */
struct canvas_placement {
	int source[4];
	double dest[4];
	int area[4];
	double sx;
	double sy;
	double dx;
	double dy;
	double scale_x;
	double scale_y;
	double alpha;
	int smooth;
};

/*
 * A part of a picture, told apart from every other: the picture's serial,
 * the size of the pixels read (its own, or a smaller copy's) and the part of
 * them (left, top, right, bottom).
 */
struct canvas_key {
	uint64_t serial;
	int width;
	int height;
	int part[4];
};

/* A slot of a table of keys (serial 0 for an empty one): the key, what is kept with it, and how many keys were added before. */
struct canvas_key_slot {
	struct canvas_key key;
	uint32_t x;
	uint32_t y;
	size_t order;
};

/* An open table of keys, its capacity 0 or a power of two, at most half full. */
struct canvas_keys {
	struct canvas_key_slot *slots;
	size_t capacity;
	size_t count;
};

/*
 * How the quads of a run change the pixels: painted over them or taking them
 * away, or (a picture's run only) laid on them by a compositing mode that
 * changes only where the shape is: source-atop, destination-over,
 * destination-out, lighter and xor.
 */
enum canvas_run_kind {
	CANVAS_RUN_OVER,
	CANVAS_RUN_CLEAR,
	CANVAS_RUN_ATOP,
	CANVAS_RUN_UNDER,
	CANVAS_RUN_OUT,
	CANVAS_RUN_LIGHTER,
	CANVAS_RUN_XOR
};

/*
 * One rectangle of whole pixels: its edges, its color (0xAARRGGBB, straight
 * alpha, the global alpha in it), its coverage (0 to 255), and the mask that
 * covers it too (its place in the batch's masks plus one; 0 for none) with
 * the mask's texel at the rectangle's top left.
 */
struct canvas_quad {
	int left;
	int top;
	int right;
	int bottom;
	uint32_t color;
	uint32_t coverage;
	uint32_t mask;
	int mask_x;
	int mask_y;
};

/*
 * Quads drawn one after the other in one way.  picture (one whose hold is
 * not NULL) is what they show in place of their colors: the texel at the
 * pixel less (picture_x, picture_y), or, when placed is set, the picture
 * sampled as placement says (its one quad the pixels drawn).  fill (not NULL)
 * paints each pixel of them by a gradient in place of their colors.
 */
struct canvas_run {
	int kind;
	size_t first;
	size_t count;
	/* Left, top, right, bottom of the pixels the quads touch. */
	int bounds[4];
	struct img_bitmap picture;
	int picture_x;
	int picture_y;
	int placed;
	struct canvas_placement placement;
	struct canvas_fill *fill;
};

/*
 * Runs that no longer change once the batch is closed, with their quads and
 * masks; first is the number of the first run, and the runs after it are
 * numbered one by one.  The record and the frames that hold the batch keep
 * it (refs, changed atomically).  bytes is what the batch itself takes.
 */
struct canvas_batch {
	unsigned refs;
	uint64_t first;
	struct wb_vector runs;
	struct wb_vector quads;
	struct wb_vector masks;
	size_t bytes;
};

/*
 * What the drawing side answers a record's canvas: refused is set
 * (atomically) when a frame of it could not be drawn from its runs.  The
 * record and its frames hold it (refs, changed atomically).
 */
struct canvas_answer {
	unsigned refs;
	unsigned refused;
};

/*
 * What a canvas shows, for a committed frame: it never changes, but for the
 * pixels made (raster, under lock) when first asked for.  The hold of the
 * bitmaps that show it (image/image.h) keeps it.
 */
struct canvas_frame {
	int width;
	int height;
	int opaque;
	uint32_t ground;
	/* The number after the last full clear, and the one after the last run. */
	uint64_t cleared;
	uint64_t end;
	struct canvas_batch **batches;
	size_t batch_count;
	struct canvas_answer *answer;
	struct wb_mutex lock;
	struct img_bitmap raster;
};

/*
 * The record of what was drawn on a canvas since it was last cleared: the
 * closed batches, the one still open (NULL for none; the page's thread's
 * alone), the numbers and the color a frame of it starts from, and what the
 * limits count.  It keeps the bitmap it is of (the surface's) up to date.
 */
struct canvas_log {
	struct img_bitmap *bitmap;
	int opaque;
	uint32_t ground;
	uint64_t cleared;
	uint64_t end;
	/* The closed batches (struct canvas_batch pointers), oldest first. */
	struct wb_vector batches;
	struct canvas_batch *open;
	/* Whether the bitmap's frame (drawn) shows everything recorded. */
	int current;
	struct canvas_answer *answer;
	/* The number that marks the kept masks this record counted (canvas_mask's counted). */
	uint64_t count_mark;
	size_t bytes;
	size_t fresh_bytes;
	size_t glyph_bytes;
	size_t tile_bytes;
	size_t picture_bytes;
	int oversized;
	/* The different gradient ramps the record holds, each held once; ramps_over says one more than it takes came. */
	struct canvas_ramp *ramps[CANVAS_LOG_RAMPS_MAX];
	size_t ramp_count;
	int ramps_over;
	/* The parts of pictures placed, and the whole pictures they are of (their keys' parts empty); what they take. */
	struct canvas_keys keys;
	size_t placed_bytes;
	size_t placed_count;
	size_t source_bytes;
};

/* The record and its frames (canvas-log.c). */
int canvas_log_create(struct canvas_log **log, struct img_bitmap *bitmap, int opaque, uint32_t ground, uint64_t after);
void canvas_log_destroy(struct canvas_log *log);
void canvas_log_clear(struct canvas_log *log, uint32_t ground);
int canvas_log_quads(struct canvas_log *log, int kind, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count);
int canvas_log_fill(struct canvas_log *log, struct canvas_fill *fill, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count);
int canvas_log_picture(struct canvas_log *log, int kind, const struct img_bitmap *picture, int x, int y);
/* One pixel of a picture's run laid on the backdrop by its mode's kind (canvas-mode.c). */
uint32_t canvas_mode_pixel(uint32_t backdrop, uint32_t source, int kind);
int canvas_log_placed(struct canvas_log *log, const struct img_bitmap *source, const struct img_bitmap *picture, const struct canvas_placement *placement);
struct canvas_key_slot *canvas_keys_find(const struct canvas_keys *keys, const struct canvas_key *key);
int canvas_keys_add(struct canvas_keys *keys, const struct canvas_key *key, uint32_t x, uint32_t y);
int canvas_keys_forget(struct canvas_keys *keys, size_t keep);
void canvas_keys_empty(struct canvas_keys *keys);
void canvas_keys_release(struct canvas_keys *keys);
int canvas_log_present(struct canvas_log *log);
int canvas_present(const struct img_bitmap *bitmap);
int canvas_shown(const struct img_bitmap *bitmap, struct img_bitmap *shown);
int canvas_log_full(const struct canvas_log *log);
int canvas_log_refused(const struct canvas_log *log);
void canvas_log_paint(const struct canvas_log *log, struct canvas_output *out);
int canvas_frame_pixels(const struct canvas_frame *frame, const struct img_bitmap **bitmap);
const struct canvas_run *canvas_frame_run(const struct canvas_frame *frame, uint64_t number, const struct canvas_batch **batch);
void canvas_frame_refuse(const struct canvas_frame *frame);
int canvas_frame_refused(const struct canvas_frame *frame);

/* The most pixels whose colors a gradient gives at once. */
#define CANVAS_GRADIENT_SPAN	64

/* The masks, the gradients' ramps and fills, and the quads (canvas-mask.c). */
struct canvas_mask *canvas_mask_create(int width, int height);
void canvas_mask_retain(struct canvas_mask *mask);
void canvas_mask_release(struct canvas_mask *mask);
void canvas_quads_paint(struct canvas_output *out, enum canvas_run_kind kind, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks);
struct canvas_ramp *canvas_ramp_create(const struct vec_gradient *gradient);
void canvas_ramp_retain(struct canvas_ramp *ramp);
void canvas_ramp_release(struct canvas_ramp *ramp);
struct canvas_fill *canvas_fill_create(const struct vec_gradient *gradient, double alpha, struct canvas_ramp *ramp);
struct canvas_fill *canvas_fill_create_picture(const struct img_bitmap *picture, int source_width, int source_height, const struct canvas_sampling *sampling, double alpha);
void canvas_fill_retain(struct canvas_fill *fill);
void canvas_fill_release(struct canvas_fill *fill);
/* The colors of count pixels of a row, 1 to CANVAS_GRADIENT_SPAN. */
void canvas_gradient_colors(const struct vec_gradient *gradient, const struct canvas_ramp *ramp, int x, int y, int count, uint32_t *colors);
/* pixels points at the part's first pixel, its rows stride apart. */
uint32_t canvas_sampling_color(const struct canvas_sampling *sampling, const uint32_t *pixels, size_t stride, int x, int y);
/* The point of the picture a held sampling reads for the pixel (x, y), and its color there (canvas-image.c). */
void canvas_sampling_held_point(const struct canvas_sampling *sampling, int x, int y, double *u, double *v);
uint32_t canvas_sampling_held(const struct canvas_sampling *sampling, const uint32_t *pixels, size_t stride, int x, int y);
void canvas_fill_paint(struct canvas_output *out, const struct canvas_fill *fill, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks);

#endif

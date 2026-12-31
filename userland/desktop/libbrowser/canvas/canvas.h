/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas: the picture a <canvas> element's 2D context draws, with the
 * state it draws by.
 *
 * This module is pure computation over memory its caller gives it: it
 * touches no DOM, no script and no thread.  The pixels are an img_bitmap
 * (0xAARRGGBB, straight alpha, the form the display list, both renderers,
 * getImageData and putImageData all take), made by img_bitmap_create so
 * that a committed frame can hold them (img_hold_retain) while the
 * canvas is drawn into again (canvas_touch makes them the canvas's own).
 *
 * The pixels are made when the canvas is first drawn into (an opaque
 * canvas, whose first picture is black, has them at once), so a canvas
 * nobody draws on costs no memory.  A canvas whose size is empty or too
 * large, or whose pixels could not be had, has no bitmap: drawing on it
 * does nothing and reading it gives transparent black.
 *
 * A canvas whose page lets it may keep a record of its drawing
 * (canvas-log.c) in place of pixels, from a drawing that starts where
 * nothing under it is kept; reading it, writing pixels or a record grown
 * too large settles it into pixels again (canvas_settle).
 *
 * The state also holds how a drawing is put on the canvas: its
 * compositing (globalCompositeOperation), its shadow and its filter.  A
 * filter is shared by the states that have it and counted, as a clip is.
 *
 * A drawing with a compositing other than source-over is made into a picture
 * of its own and laid on the canvas by the mode (canvas-mode.c).
 *
 * A text's glyphs are drawn from masks kept for the next drawing
 * (canvas-glyph.c) when the state puts them on the canvas as they are.
 */

#ifndef KEILAND_BROWSER_CANVAS_H
#define KEILAND_BROWSER_CANVAS_H

#include "canvas/canvas-log.h"
#include "image/image.h"
#include "text/text.h"
#include "vector/vec-gradient.h"
#include "vector/vec-raster.h"
#include "vector/vec-stroke.h"

#include <stddef.h>
#include <stdint.h>
#include <truetype/truetype.h>

/* A filter function of css/css.h, which only the filter below and its maker look into. */
struct css_filter;

/*
 * What the page must be told after a canvas changed: nothing, that its
 * picture must be painted again, or that it must be laid out again (the
 * bitmap came, went or changed size, so the box's image is another).
 */
#define CANVAS_NOTE_NONE	0
#define CANVAS_NOTE_PAINT	1
#define CANVAS_NOTE_LAYOUT	2

/* The deepest nesting of save the state stack keeps; a save past it is not kept (its restore then does nothing). */
#define CANVAS_STACK_MAX	1024

/* The longest side of a canvas, in pixels. */
#define CANVAS_SIDE_MAX		16384

/* How long a canvas keeps a spare it took nothing from (milliseconds of the page's clock). */
#define CANVAS_SPARE_KEEP_MS	1000.0

/* How many font families a canvas font names, the longest name kept (in UTF-16 units) and the longest text of a font. */
#define CANVAS_FAMILIES_MAX	8
#define CANVAS_FAMILY_UNITS	64
#define CANVAS_FONT_TEXT	320

/* The values of textAlign, textBaseline and direction. */
enum canvas_align {
	CANVAS_ALIGN_START,
	CANVAS_ALIGN_END,
	CANVAS_ALIGN_LEFT,
	CANVAS_ALIGN_RIGHT,
	CANVAS_ALIGN_CENTER
};

enum canvas_baseline {
	CANVAS_BASELINE_ALPHABETIC,
	CANVAS_BASELINE_TOP,
	CANVAS_BASELINE_HANGING,
	CANVAS_BASELINE_MIDDLE,
	CANVAS_BASELINE_IDEOGRAPHIC,
	CANVAS_BASELINE_BOTTOM
};

enum canvas_direction {
	CANVAS_DIRECTION_LTR,
	CANVAS_DIRECTION_RTL,
	CANVAS_DIRECTION_INHERIT
};

enum canvas_font_kerning {
	CANVAS_FONT_KERNING_AUTO,
	CANVAS_FONT_KERNING_NORMAL,
	CANVAS_FONT_KERNING_NONE
};

enum canvas_text_rendering {
	CANVAS_TEXT_RENDERING_AUTO,
	CANVAS_TEXT_RENDERING_OPTIMIZE_SPEED,
	CANVAS_TEXT_RENDERING_OPTIMIZE_LEGIBILITY,
	CANVAS_TEXT_RENDERING_GEOMETRIC_PRECISION
};

/*
 * How a drawing is put on the canvas: the values of
 * globalCompositeOperation.  Source-over is where a state starts.
 */
enum canvas_composite {
	CANVAS_COMPOSITE_SOURCE_OVER,
	CANVAS_COMPOSITE_SOURCE_IN,
	CANVAS_COMPOSITE_SOURCE_OUT,
	CANVAS_COMPOSITE_SOURCE_ATOP,
	CANVAS_COMPOSITE_DESTINATION_OVER,
	CANVAS_COMPOSITE_DESTINATION_IN,
	CANVAS_COMPOSITE_DESTINATION_OUT,
	CANVAS_COMPOSITE_DESTINATION_ATOP,
	CANVAS_COMPOSITE_LIGHTER,
	CANVAS_COMPOSITE_COPY,
	CANVAS_COMPOSITE_XOR,
	CANVAS_COMPOSITE_MULTIPLY,
	CANVAS_COMPOSITE_SCREEN,
	CANVAS_COMPOSITE_OVERLAY,
	CANVAS_COMPOSITE_DARKEN,
	CANVAS_COMPOSITE_LIGHTEN,
	CANVAS_COMPOSITE_COLOR_DODGE,
	CANVAS_COMPOSITE_COLOR_BURN,
	CANVAS_COMPOSITE_HARD_LIGHT,
	CANVAS_COMPOSITE_SOFT_LIGHT,
	CANVAS_COMPOSITE_DIFFERENCE,
	CANVAS_COMPOSITE_EXCLUSION,
	CANVAS_COMPOSITE_HUE,
	CANVAS_COMPOSITE_SATURATION,
	CANVAS_COMPOSITE_COLOR,
	CANVAS_COMPOSITE_LUMINOSITY,
	CANVAS_COMPOSITE_CLEAR
};

/*
 * A space a context puts in a text, as it was written: the number and its
 * unit (a css_canvas_unit of css/css.h, which is 0 for pixels).  It is made
 * into pixels when a text is measured or drawn, by the font then.
 */
struct canvas_spacing {
	float value;
	int unit;
};

/*
 * The font a context measures text with: its size in pixels, its weight
 * and style, the family names (UTF-16, in order) and the text the font
 * attribute reads as.  monospace is set when the first family named that
 * the system has a face for is drawn with the monospace face.  letter and
 * word are the context's letterSpacing and wordSpacing (all zeros: none).
 */
struct canvas_font {
	float size;
	int weight;
	int italic;
	int monospace;
	int small_caps;
	/* A bit for each family (the first the lowest) that is a generic family's keyword; a quoted name is not one. */
	uint32_t family_generics;
	size_t family_count;
	size_t family_length[CANVAS_FAMILIES_MAX];
	uint16_t family[CANVAS_FAMILIES_MAX][CANVAS_FAMILY_UNITS];
	char text[CANVAS_FONT_TEXT];
	struct canvas_spacing letter;
	struct canvas_spacing word;
};

/* The kinds of source a shape can be painted from besides a color. */
enum canvas_source_kind {
	CANVAS_SOURCE_LINEAR,
	CANVAS_SOURCE_RADIAL,
	CANVAS_SOURCE_CONIC,
	CANVAS_SOURCE_PATTERN
};

/*
 * A gradient or a pattern: what createLinearGradient, createRadialGradient,
 * createConicGradient and createPattern make.  A paint refers to one
 * without owning it; whoever made it (the binding) keeps it alive for as
 * long as any state refers to it, and frees it with canvas_source_release.
 *
 * A gradient's geometry is in the user's space of the moment it paints:
 * linear (x0, y0) to (x1, y1); radial the circle (x0, y0, r0) to the
 * circle (x1, y1, r1); conic its center (x0, y0) and start angle (r0, in
 * radians from the positive x axis, clockwise).  Its stops are kept in
 * order of offset, those at one offset in the order they were added.  A
 * pattern has its own copy of the picture, the directions it repeats in
 * and its transform (pattern space to the user's space).
 */
struct canvas_source {
	enum canvas_source_kind kind;
	/* The binding's own handle for this source (the cell it lives in); not used here. */
	void *handle;
	double x0;
	double y0;
	double r0;
	double x1;
	double y1;
	double r1;
	struct vec_stop *stops;
	size_t stop_count;
	size_t stop_capacity;
	/* The ramp of the stops, made by the first drawing that paints from them (NULL until then, and after a stop is added). */
	struct canvas_ramp *ramp;
	struct img_bitmap image;
	int repeat_x;
	int repeat_y;
	struct vec_matrix matrix;
	/* Cleared when the picture of a pattern is of another origin: painting with it makes the canvas unreadable. */
	int origin_clean;
	/* Whether every pixel of a pattern's picture is opaque; -1 until read. */
	int opaque;
};

/* What a shape is painted with: a color (0xAARRGGBB, straight alpha), or a source (a gradient or a pattern) when there is one. */
struct canvas_paint {
	uint32_t color;
	struct canvas_source *source;
};

/*
 * A clipping region: the coverage the drawing is cut by, shared by the
 * saved states that have it (refs counts them).  A region that is a rectangle
 * of whole pixels (plain) is its box, left, top, right and bottom (all 0 when
 * it holds no pixel), and its coverage is made only when a drawing has to
 * meet it with another (canvas_clip_cover).
 */
struct canvas_clip {
	unsigned refs;
	int box[4];
	int plain;
	struct vec_coverage cover;
};

/*
 * A filter as the page wrote it, with its functions in canvas pixels.
 * It never changes after it is made; the states that have it count it.
 */
struct canvas_filter {
	/* How many states hold it, changed on the page's thread only. */
	unsigned refs;
	/* The functions in order, none when count is 0; a drop-shadow's color is the actual color (its maker resolves currentcolor before passing it here). */
	struct css_filter *functions;
	int count;
	/* The text the page wrote (UTF-16 units), which the attribute reads back. */
	uint16_t *text;
	size_t text_length;
};

/* The state the drawing operations read: where and how fills and strokes are painted, and how text is measured. */
struct canvas_state {
	struct vec_matrix matrix;
	struct canvas_clip *clip;
	double global_alpha;
	/* globalCompositeOperation (a canvas_composite). */
	int composite;
	/* The shadow: its color (0xAARRGGBB, straight alpha), shadowBlur and its offset, in canvas pixels. */
	uint32_t shadow_color;
	float shadow_blur;
	float shadow_x;
	float shadow_y;
	/* The filter drawings go through, shared by the saved states that have it (none when NULL or its count is 0). */
	struct canvas_filter *filter;
	struct canvas_paint fill;
	struct canvas_paint stroke;
	float line_width;
	enum vec_cap line_cap;
	enum vec_join line_join;
	float miter_limit;
	/* The dash lengths as setLineDash keeps them (an odd list already repeated), and where the pattern starts. */
	float dashes[VEC_DASHES_MAX];
	size_t dash_count;
	float dash_offset;
	struct canvas_font font;
	int align;
	int baseline;
	int direction;
	int text_rendering;
	int font_kerning;
	/* fontVariantCaps, as its place among the words (0 normal); setting the font makes it normal. */
	int font_caps;
	/* imageSmoothingEnabled, and imageSmoothingQuality (0 low, 1 medium, 2 high). */
	int smoothing;
	int smoothing_quality;
};

/*
 * One canvas: its pixels and its drawing state.  width and height are the
 * size the canvas has now (the element's attributes at the last reset);
 * the bitmap has that size, or no pixels.  An opaque canvas (the context
 * was made with alpha: false) keeps every pixel's alpha at 255.
 */
/*
 * The surfaces of a page that have a spare (first), and the glyphs their
 * texts have drawn (glyphs).  The page and every surface given the list hold
 * it (holds), as a surface of a document that a script keeps may outlive its
 * page: from the page's end (closed) it takes no spare.
 */
struct canvas_spares {
	struct canvas_surface *first;
	struct canvas_glyphs *glyphs;
	size_t holds;
	int closed;
	/* The longest side a canvas of the page may record its drawing at, read atomically (NULL: none records). */
	const unsigned *record_edge;
	/* Whether a record keeps a gradient as what it paints (BROWSER_CANVAS_FILLS), not the picture it makes. */
	int fills;
};

/*
 * A drawing apart (canvas-mode.c): the picture drawn into and its place on
 * the canvas, what of the state was put away to draw the shape itself (the
 * compositing, the clip, the global alpha, the paint and the canvas's
 * opacity) and the alpha the whole picture is laid with.  active is 0 for a
 * drawing made on the canvas as it is (source-over).
 */
struct canvas_apart {
	struct img_bitmap picture;
	int left;
	int top;
	int composite;
	struct canvas_clip *clip;
	double global_alpha;
	struct canvas_paint *paint;
	struct canvas_paint saved;
	int opaque;
	double alpha;
	int active;
	/* Whether the drawing casts a shadow, and the filter it goes through (NULL for none); its window then starts at (origin_x, origin_y) of the canvas, and the canvas's own size and transform are put away. */
	int shadow;
	uint32_t shadow_color;
	struct canvas_filter *filter;
	int origin_x;
	int origin_y;
	int width;
	int height;
	struct vec_matrix matrix;
	/* The path moved into the window (canvas_apart_path). */
	struct vec_path moved;
	/* The surface's record, put away while the drawing goes apart, and the run kind it keeps the drawing as (-1 when the drawing settles it instead). */
	struct canvas_log *log;
	int kind;
};

struct canvas_surface {
	struct img_bitmap bitmap;
	/* Where the drawing writes: the bitmap's pixels, set by canvas_touch for the drawing that follows it. */
	struct canvas_output out;
	/*
	 * The record of the drawing in place of pixels (NULL for none), the number the next record starts after, whether
	 * the script said the canvas is read often (it then keeps none), and the drawings over the whole canvas still to
	 * come before a record starts again (wait), how many the next settling asks for (wait_step), and those recorded
	 * since the last settling (calm).
	 */
	struct canvas_log *log;
	uint64_t next_run;
	int will_read;
	unsigned wait;
	unsigned wait_step;
	unsigned calm;
	/*
	 * The pixels the canvas drew into before a committed frame took them (no pixels when there are none): once no frame
	 * holds them they are drawn into again, made the picture by copying only the rectangle that differs (dirty: left,
	 * top, right, bottom; empty when nothing does), and no new pixels are needed.  Drawing into them once their count of
	 * holds reads 1 is safe only because nobody takes a hold on them but from the canvas's bitmap, on the page's thread.
	 */
	struct img_bitmap spare;
	int dirty[4];
	/*
	 * The list of the page's surfaces that have a spare (NULL: the surface is put on none), the surface's neighbours
	 * there while it has one, the times a spare was taken, and the count and the time the list's sweep last saw.
	 */
	struct canvas_spares *spares;
	struct canvas_surface *spare_previous;
	struct canvas_surface *spare_next;
	unsigned spare_takes;
	unsigned spare_seen;
	double spare_seen_at;
	int width;
	int height;
	int opaque;
	/* Cleared when something of another origin was drawn on the canvas: its pixels may then not be read out of the page. */
	int origin_clean;
	/* The drawing apart being made (NULL for none), which canvas_begin draws into. */
	struct canvas_apart *apart;
	struct canvas_state state;
	/* The states save has put away, the deepest last, and the saves past the limit that were not kept. */
	struct canvas_state *stack;
	size_t depth;
	size_t capacity;
	size_t overflow;
	/* The current path, in canvas pixels (each point was mapped by the transform when it was added), and the memory the drawing reuses. */
	struct vec_path path;
	/* A Path2D mapped to canvas pixels for one drawing; its memory is reused by the next. */
	struct vec_path placed;
	struct vec_lines lines;
	struct vec_lines outline;
	struct vec_coverage cover;
	struct vec_coverage scratch;
	/*
	 * Called when memory for new pixels cannot be had, with reclaim_context: the maker's way to get memory back
	 * (NULL: no second try).  It answers 1 when one more try is worth making, and retried is then told what that try
	 * returned.  This module knows nothing of what they do, but reclaim may end other surfaces, so none of them is
	 * held across it.
	 */
	int (*reclaim)(void *context);
	void (*retried)(void *context, int error);
	void *reclaim_context;
};

/* How a shape's coverage changes the pixels: painted over them, or taken away from them. */
enum canvas_operation {
	CANVAS_OPERATION_PAINT,
	CANVAS_OPERATION_CLEAR
};

/*
 * A drawing that goes into a picture of its own while the surface keeps a
 * record (canvas-emit.c): the picture, its place on the canvas, and the
 * output to give back.
 */
struct canvas_layer {
	struct img_bitmap picture;
	struct canvas_output saved;
	int left;
	int top;
	/* Set while the drawing goes into the picture. */
	int active;
};

/* Gives the color a pixel of a shape is painted with (0xAARRGGBB; none for an alpha of 0): the pixel's column and row. */
typedef uint32_t (*canvas_shader)(void *context, int x, int y);

/*
 * What painting with a gradient or a pattern needs, made for one drawing
 * by canvas_paint_shader: canvas_shading_color is the shader that reads
 * it.  The user releases it with canvas_shading_release.
 */
struct canvas_shading {
	const struct canvas_source *source;
	struct vec_gradient gradient;
	/* A gradient's ramp, held once. */
	struct canvas_ramp *ramp;
	/* Painted nowhere (a gradient without stops, or one the numbers make empty). */
	int empty;
	/* A pattern: how a pixel of the canvas finds its color in the picture. */
	struct canvas_sampling sampling;
};

/* The surface (canvas-surface.c). */
void canvas_state_reset(struct canvas_state *state);
void canvas_surface_init(struct canvas_surface *surface, int opaque);
void canvas_surface_release(struct canvas_surface *surface);
int canvas_surface_reset(struct canvas_surface *surface, int width, int height);
int canvas_surface_take(struct canvas_surface *surface, struct img_bitmap *taken);
size_t canvas_picture_bytes(const struct img_bitmap *bitmap);
size_t canvas_surface_bytes(const struct canvas_surface *surface);
int canvas_spares_create(struct canvas_spares **spares);
void canvas_spares_close(struct canvas_spares *spares);
void canvas_spares_join(struct canvas_surface *surface, struct canvas_spares *spares);
void canvas_spares_sweep(struct canvas_spares *spares, double now);
int canvas_touch(struct canvas_surface *surface, int left, int top, int right, int bottom, int whole, int *note);
int canvas_begin(struct canvas_surface *surface, int left, int top, int right, int bottom, int whole, int *note);
int canvas_may_record(const struct canvas_surface *surface);
int canvas_settle(struct canvas_surface *surface);
void canvas_clip_release(struct canvas_clip *clip);
struct canvas_filter *canvas_filter_create(const struct css_filter *functions, int count, const uint16_t *text, size_t text_length);
void canvas_filter_retain(struct canvas_filter *filter);
void canvas_filter_release(struct canvas_filter *filter);
void canvas_save(struct canvas_surface *surface);
int canvas_state_is_plain(const struct canvas_state *state);

/* The shadows and the filters of the drawings (canvas-shadow.c). */
void canvas_filter_window(const struct canvas_filter *filter, int window[4]);
int canvas_filter_apply(const struct canvas_filter *filter, double alpha, struct img_bitmap *picture, int *left, int *top);
int canvas_shadow_window(const struct canvas_state *state, const int seen[4], int window[4]);
int canvas_shadow_make(const struct canvas_state *state, const struct img_bitmap *picture, int left, int top, const int area[4], struct img_bitmap *shadow, int *shadow_left, int *shadow_top);

void canvas_restore(struct canvas_surface *surface);
int canvas_read(struct canvas_surface *surface, int64_t x, int64_t y, int64_t width, int64_t height, uint8_t *rgba);
void canvas_write(struct canvas_surface *surface, const uint8_t *rgba, int64_t image_width, int64_t image_height, int64_t x, int64_t y, int64_t dirty_x, int64_t dirty_y, int64_t dirty_width, int64_t dirty_height, int *note);

/* The drawing (canvas-draw.c). */
void canvas_fill_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
void canvas_clear_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
void canvas_stroke_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
int canvas_stroke_segments(struct canvas_surface *surface, const struct vec_path *path, int *note);
uint32_t canvas_composite_pixel(uint32_t destination, uint32_t color, unsigned coverage);
uint32_t canvas_clear_pixel(uint32_t destination, unsigned coverage);
uint32_t canvas_fade(uint32_t color, double alpha);
int canvas_is_axis_aligned(const struct canvas_state *state);
void canvas_composite_coverage(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, canvas_shader shader, void *shader_context, const struct vec_coverage *coverage, struct canvas_fill *fill, int *note);
void canvas_composite_tiles(struct canvas_surface *surface, enum canvas_operation operation, uint32_t color, canvas_shader shader, void *shader_context, const struct vec_coverage *shape);
void canvas_output_clip(struct canvas_surface *surface);

/* The compositing other than source-over (canvas-mode.c). */
int canvas_apart_begin(struct canvas_surface *surface, struct canvas_apart *apart, struct canvas_paint *paint);
int canvas_apart_window(struct canvas_surface *surface, int left, int top, int right, int bottom, int *note);
const struct vec_path *canvas_apart_path(struct canvas_apart *apart, const struct vec_path *path);
void canvas_apart_end(struct canvas_surface *surface, struct canvas_apart *apart, int *note);
void canvas_draw_nothing(struct canvas_surface *surface, int *note);

/*
 * The drawing's ways out (canvas-emit.c), each taken after canvas_begin:
 * quads, a shape's coverage in one color, and a picture drawn apart (what a
 * gradient, a pattern or a drawn image paints).
 */
void canvas_emit_quads(struct canvas_surface *surface, int kind, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks, size_t mask_count);
void canvas_emit_coverage(struct canvas_surface *surface, int kind, uint32_t color, const struct vec_coverage *shape);
int canvas_emit_fill(struct canvas_surface *surface, struct canvas_fill *fill, const struct vec_coverage *shape);
int canvas_emit_picture(struct canvas_surface *surface, int kind, const struct img_bitmap *picture, int left, int top);
/* Whether a record may point at a part of a picture (canvas-image.c). */
int canvas_picture_fits(const struct canvas_surface *surface, const struct img_bitmap *picture, const int part[4]);
/* Whether single precision reads a sampled picture as double does (canvas-draw.c). */
int canvas_sampling_near(const struct canvas_surface *surface, const struct canvas_sampling *sampling);
int canvas_layer_begin(struct canvas_surface *surface, int left, int top, int right, int bottom, struct canvas_layer *layer);
void canvas_layer_end(struct canvas_surface *surface, struct canvas_layer *layer);

/*
 * The inverse of a transform in double precision: a canvas point (x, y) is
 * the user's point (a x + c y + e, b x + d y + f).  It is made wherever the
 * drawing needs to go back to the user's space; a small scale with a large
 * move, as a document editor's units give, is inverted like any other.
 */
struct canvas_inverse {
	double a;
	double b;
	double c;
	double d;
	double e;
	double f;
};

/*
 * The transform and the path (canvas-path.c); the numbers are in the user's
 * space, the arguments finite.  A function that builds a path takes the
 * matrix its points are mapped by (the transform for the current path, the
 * identity for a Path2D); one that uses a path takes it in canvas pixels, the
 * current path or what canvas_path_place made of a Path2D.
 */
void canvas_transform_multiply(struct canvas_surface *surface, double a, double b, double c, double d, double e, double f);
void canvas_transform_set(struct canvas_surface *surface, double a, double b, double c, double d, double e, double f);
int canvas_matrix_invert(struct canvas_inverse *inverse, const struct vec_matrix *matrix);
int canvas_matrix_invert_single(struct vec_matrix *single, const struct vec_matrix *matrix, double scale);
double canvas_matrix_scale(const struct vec_matrix *matrix);
void canvas_path_begin(struct vec_path *path);
void canvas_path_close(struct vec_path *path);
void canvas_path_move_to(struct vec_path *path, const struct vec_matrix *matrix, double x, double y);
void canvas_path_line_to(struct vec_path *path, const struct vec_matrix *matrix, double x, double y);
void canvas_path_quad_to(struct vec_path *path, const struct vec_matrix *matrix, double cx, double cy, double x, double y);
void canvas_path_bezier_to(struct vec_path *path, const struct vec_matrix *matrix, double c1x, double c1y, double c2x, double c2y, double x, double y);
void canvas_path_arc_to(struct vec_path *path, const struct vec_matrix *matrix, double x1, double y1, double x2, double y2, double radius);
void canvas_path_ellipse(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double radius_x, double radius_y, double rotation, double start, double end, int anticlockwise);
void canvas_path_rect(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double width, double height);
void canvas_path_round_rect(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double width, double height, const double radii[8]);
void canvas_path_add(struct vec_path *path, const struct vec_path *from, const struct vec_matrix *matrix);
const struct vec_path *canvas_path_place(struct canvas_surface *surface, const struct vec_path *from);
void canvas_path_fill(struct canvas_surface *surface, const struct vec_path *path, enum vec_fill_rule rule, int *note);
void canvas_path_clip(struct canvas_surface *surface, const struct vec_path *path, enum vec_fill_rule rule);
int canvas_clip_cover(struct canvas_clip *clip);
int canvas_path_contains(struct canvas_surface *surface, const struct vec_path *path, double x, double y, enum vec_fill_rule rule);
void canvas_path_stroke(struct canvas_surface *surface, const struct vec_path *path, int *note);
int canvas_path_stroke_contains(struct canvas_surface *surface, const struct vec_path *path, double x, double y);
void canvas_stroke_rect_shape(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
int canvas_stroke_is_plain(const struct canvas_state *state);
int canvas_rects_coverage(struct canvas_surface *surface, const double outer[4], const double inner[4]);
void canvas_paint_rects(struct canvas_surface *surface, enum canvas_operation operation, const struct canvas_paint *paint, const double outer[4], const double inner[4], int *note);

/* Gradients and patterns (canvas-source.c). */
void canvas_source_init(struct canvas_source *source, enum canvas_source_kind kind);
void canvas_source_release(struct canvas_source *source);
int canvas_source_add_stop(struct canvas_source *source, double offset, uint32_t color);
int canvas_source_set_image(struct canvas_source *source, const struct img_bitmap *image, int repeat_x, int repeat_y, int origin_clean);
int canvas_source_set_blank(struct canvas_source *source, int width, int height, int repeat_x, int repeat_y);
int canvas_source_opaque(struct canvas_source *source);
void canvas_shading_init(struct canvas_shading *shading);
void canvas_shading_release(struct canvas_shading *shading);
int canvas_paint_shader(struct canvas_surface *surface, const struct canvas_paint *paint, struct canvas_shading *shading, canvas_shader *shader);
uint32_t canvas_shading_color(void *context, int x, int y);

/* A picture drawn onto the canvas (canvas-image.c). */
void canvas_draw_image(struct canvas_surface *surface, const struct img_bitmap *source, double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh, int *note);
int canvas_emit_placed(struct canvas_surface *surface, const struct img_bitmap *source, const struct img_bitmap *picture, const struct canvas_placement *place);
void canvas_placed_paint(struct canvas_output *out, const uint32_t *pixels, size_t stride, const struct canvas_placement *place);

/*
 * The scratch the outlines of the glyphs are read into, grown to what the
 * largest glyph read into it needs; its arrays are from realloc.
 */
struct canvas_glyph_scratch {
	struct truetype_outline_point *points;
	unsigned point_capacity;
	unsigned *ends;
	unsigned contour_capacity;
};

/* Where a glyph's design units go in the user's space: the pen's place, the scale and the baseline. */
struct canvas_glyph_map {
	double x;
	double y;
	double scale_x;
	double scale_y;
};

/* The mask of a glyph as a drawing takes it, with the place of its top left from the pen's pixel. */
struct canvas_glyph_image {
	/* Held for the taker; NULL for a glyph without ink, or a large one. */
	struct canvas_mask *mask;
	int left;
	int top;
	/* Set for a glyph too large to be drawn as a mask. */
	int large;
};

/* The cache of the glyphs' masks (canvas-glyph.c); only that file looks into it. */
struct canvas_glyphs;

int canvas_glyphs_create(struct canvas_glyphs **glyphs);
void canvas_glyphs_clear(struct canvas_glyphs *glyphs);
void canvas_glyphs_close(struct canvas_glyphs *glyphs);
int canvas_glyph_take(struct canvas_glyphs *glyphs, struct text_system *system, const struct text_font *font, uint32_t code_point, const struct text_glyph *glyph, const float linear[4], unsigned phase_x, unsigned phase_y, struct canvas_glyph_image *image);

/* A glyph's outline, read and added to a path (canvas-text.c). */
int canvas_glyph_read(struct text_system *system, const struct text_font *font, uint32_t code_point, struct canvas_glyph_scratch *scratch, struct truetype_glyph_outline *outline, unsigned *units_per_em, int *face);
void canvas_glyph_contour(struct vec_path *path, const struct vec_matrix *matrix, const struct canvas_glyph_map *map, const struct truetype_outline_point *points, unsigned count);

/* Measuring and drawing text (canvas-text.c): the twelve numbers of a TextMetrics, in the order of its members; a text filled or stroked. */
#define CANVAS_METRICS 12
int canvas_measure(const struct canvas_state *state, int rtl, struct text_system *system, const struct text_font *font, const uint32_t *code_points, size_t count, double metrics[CANVAS_METRICS]);
int canvas_draw_text(struct canvas_surface *surface, int rtl, struct text_system *system, const struct text_font *font, const uint32_t *code_points, size_t count, double x, double y, double max_width, int stroke, int *note);

#endif

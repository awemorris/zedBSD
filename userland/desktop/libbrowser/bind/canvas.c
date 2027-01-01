/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTMLCanvasElement's getContext and the 2D context (CanvasRenderingContext2D,
 * and OffscreenCanvasRenderingContext2D for an OffscreenCanvas) a canvas
 * gives: its state (fillStyle, strokeStyle, globalAlpha, font,
 * textAlign, textBaseline, direction, letterSpacing, wordSpacing), its
 * rectangles (fillRect, clearRect, strokeRect) and drawImage.  The
 * transform, save and restore, reset, the path and what is done with it
 * (fill, clip) are the prelude's methods over one native.  The picture and the
 * drawing are the canvas module's (canvas/); this file turns a script's
 * values into its arguments and tells the page when the picture changed.
 *
 * The context is a platform object whose cell owns the picture (struct
 * canvas_surface).  The canvas element keeps the context object
 * (dom_element.canvas_context) so that getContext gives the same one each
 * time and the page can reach the bitmap to show.  An OffscreenCanvas
 * (offscreen.c) keeps its context the same way; nothing shows its picture,
 * and it has no style, so currentColor is black, an em 10 pixels and the
 * inherited direction left to right.
 *
 * The pixels and records of the pictures, and the commands and points of the
 * Path2Ds, are memory outside the heap, which the cells that own them tell it
 * of (bind_external_tell), so that the dead ones bring a collection.  Where
 * pixels cannot be had, the heap is collected and they are tried once more
 * (bind_reclaim).  When they still cannot be had, no collection is run for
 * them for a while, so that drawing into such a canvas again and again does
 * not collect the whole heap each time.
 *
 * The prelude (prelude/canvas.js) makes what is easier to say in script:
 * ImageData, TextMetrics, measureText, getImageData, putImageData,
 * createImageData, getContextAttributes, toDataURL and toBlob, over the
 * natives this file adds:
 *
 * - canvasReset(canvas): the canvas's width or height was set; the context
 *   it has starts again at the attributes' size.
 * - canvasRead(context, x, y, width, height, bytes): the rectangle's RGBA
 *   bytes into the typed array.  A canvas that may not be read throws a
 *   SecurityError.
 * - canvasWrite(context, bytes, imageWidth, imageHeight, x, y, dirtyX,
 *   dirtyY, dirtyWidth, dirtyHeight): the dirty rectangle of the RGBA
 *   bytes onto the picture.
 * - canvasAttributes(context): 1 when the context keeps alpha, plus 2 when
 *   it was made with willReadFrequently, plus 4 when something of another
 *   origin was drawn on it (its pixels may not be read).
 * - canvasMeasure(context, text, numbers): the twelve numbers of a
 *   TextMetrics for the text, into the Float64Array.
 * - canvasText(context, kind, text, x, y, maxWidth): the text filled (kind 0)
 *   or stroked (kind 1) at the point; a maxWidth above 0 squeezes a wider
 *   text to it.
 * - canvasEncode(canvas, kind, quality): the picture of a canvas element or
 *   an OffscreenCanvas as a PNG (quality undefined) or a JPEG (quality 0 to
 *   100), a data: URL (kind 0) or an ArrayBuffer (kind 1); undefined for an
 *   element with no area.  A canvas that may not be read throws a
 *   SecurityError; an OffscreenCanvas that was transferred, has no area or is
 *   too large for pixels throws too.
 * - canvasOp(context, operation, numbers...): one of the drawing state's
 *   and path's operations (the CANVAS_OP_ values), with the numbers the
 *   prelude has already converted and checked.
 *
 * A Path2D is a platform object whose cell owns a path in the user's space
 * (struct canvas_path_cell), mapped by the transform only when a context
 * uses it.  Its natives:
 *
 * - canvasIsPath(value): whether the value is a Path2D.
 * - canvasPathOp(path, operation, numbers...): one of the operations that
 *   build a path, on the Path2D's.
 * - canvasPathAdd(path, from, a, b, c, d, e, f): the other Path2D's
 *   commands appended, mapped by the matrix (addPath).
 * - canvasPathUse(context, operation, path, numbers...): fill, clip,
 *   stroke, isPointInPath or isPointInStroke of the context with the
 *   Path2D instead of its current path.
 */

#include "base/os-time.h"
#include "bind/canvas-offscreen.h"
#include "bind/canvas-placeholder.h"
#include "bind/canvas-renderer.h"
#include "bind/internal.h"
#include "bind/webgl.h"
#include "canvas/canvas.h"
#include "css/css.h"
#include "js/builtin.h"
#include "svg/svg-pathdata.h"
#include "text/text.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The size a canvas has when its attribute is absent or not a number. */
#define CANVAS_DEFAULT_WIDTH 300
#define CANVAS_DEFAULT_HEIGHT 150

/*
 * The longest side, and the most pixels (4096 by 4096), of a vector picture
 * drawn again for an upload; drawing it takes sixteen bytes a pixel.
 */
#define CANVAS_UPLOAD_SIDE_MAX 16384
#define CANVAS_UPLOAD_PIXELS_MAX (4096U * 4096U)

/* After a collection for pixels that still did not get them, how many times as long as it took passes before the next, and the least that passes (1 ms). */
#define BIND_RECLAIM_REST_TIMES 10U
#define BIND_RECLAIM_REST_LEAST_NS 1000000U

/*
 * A canvas's 2D context: the picture and what the script chose when it
 * made the context.  The cell lives as long as its object; it keeps its
 * canvas alive.  Exactly one of element and offscreen is set.
 */
struct canvas_context {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The canvas element it draws for, or NULL for an OffscreenCanvas's. */
	struct dom_element *element;
	/* The OffscreenCanvas it draws for, or NULL for an element's. */
	struct canvas_offscreen *offscreen;
	struct canvas_surface surface;
	int will_read_frequently;
	/* The bytes of the surface's pictures the heap was told of (bind_external_tell). */
	size_t told;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct canvas_context, cell) == offsetof(struct vm_native, cell),
	       "canvas_context cell matches vm_native");
_Static_assert(offsetof(struct canvas_context, native_object) == offsetof(struct vm_native, object),
	       "canvas_context native_object matches vm_native");
#endif

/* What a picture is taken from: an <img>, <video> or <canvas> element, an OffscreenCanvas or an ImageBitmap; one of the three is set. */
struct canvas_picture_source {
	struct dom_element *element;
	struct canvas_offscreen *offscreen;
	struct bind_image_bitmap *image;
};

/*
 * A Path2D: the path a script built, kept in the user's space.  Only its
 * object refers to the cell; a context that uses it copies it, mapped, and
 * keeps nothing of it.
 */
struct canvas_path_cell {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct vec_path path;
	/* The bytes of the path's arrays the heap was told of (bind_external_tell). */
	size_t told;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct canvas_path_cell, cell) == offsetof(struct vm_native, cell),
	       "canvas_path_cell cell matches vm_native");
_Static_assert(offsetof(struct canvas_path_cell, native_object) == offsetof(struct vm_native, object),
	       "canvas_path_cell native_object matches vm_native");
#endif

/* The native a table of this file's lists: its name, the arguments it takes and its function. */
struct canvas_native {
	const char *name;
	unsigned length;
	int (*function)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
};

/* The kinds of context getContext makes. */
enum canvas_context_kind {
	CANVAS_KIND_2D,
	CANVAS_KIND_BITMAP,
	CANVAS_KIND_WEBGL
};

/* Which of the state's words an attribute reads and sets. */
enum canvas_word_kind {
	CANVAS_WORD_ALIGN,
	CANVAS_WORD_BASELINE,
	CANVAS_WORD_DIRECTION,
	CANVAS_WORD_RENDERING,
	CANVAS_WORD_KERNING,
	CANVAS_WORD_CAPS
};

/* The operations of the canvasOp native: the prelude uses the same numbers. */
enum canvas_op {
	CANVAS_OP_SAVE,
	CANVAS_OP_RESTORE,
	CANVAS_OP_TRANSFORM,
	CANVAS_OP_SET_TRANSFORM,
	CANVAS_OP_BEGIN_PATH,
	CANVAS_OP_CLOSE_PATH,
	CANVAS_OP_MOVE_TO,
	CANVAS_OP_LINE_TO,
	CANVAS_OP_QUAD_TO,
	CANVAS_OP_BEZIER_TO,
	CANVAS_OP_ARC_TO,
	CANVAS_OP_ELLIPSE,
	CANVAS_OP_RECT,
	CANVAS_OP_ROUND_RECT,
	CANVAS_OP_FILL,
	CANVAS_OP_CLIP,
	CANVAS_OP_IS_POINT_IN_PATH,
	CANVAS_OP_STROKE,
	CANVAS_OP_IS_POINT_IN_STROKE,
	CANVAS_OP_LINE_GET,
	CANVAS_OP_LINE_SET,
	CANVAS_OP_DASH_CLEAR,
	CANVAS_OP_DASH_PUSH,
	CANVAS_OP_DASH_GET,
	CANVAS_OP_SMOOTHING_GET,
	CANVAS_OP_SMOOTHING_SET,
	CANVAS_OP_GET_TRANSFORM,
	CANVAS_OP_RESET,
	CANVAS_OP_EFFECT_GET,
	CANVAS_OP_EFFECT_SET
};

/* Which member of the drawing's effects CANVAS_OP_EFFECT_GET and CANVAS_OP_EFFECT_SET name: the prelude uses the same numbers. */
enum canvas_effect_member {
	CANVAS_EFFECT_COMPOSITE,
	CANVAS_EFFECT_SHADOW_BLUR,
	CANVAS_EFFECT_SHADOW_X,
	CANVAS_EFFECT_SHADOW_Y
};

/* How many pixels a rem of a canvas's filter is. */
#define CANVAS_FILTER_REM	16.0f

/* Which color of the drawing state canvas_style_get and canvas_style_set are asked for. */
enum canvas_style {
	CANVAS_STYLE_FILL,
	CANVAS_STYLE_STROKE,
	CANVAS_STYLE_SHADOW
};

/* Which member of the line's style CANVAS_OP_LINE_GET and CANVAS_OP_LINE_SET name: the prelude uses the same numbers. */
enum canvas_line_member {
	CANVAS_LINE_WIDTH,
	CANVAS_LINE_CAP,
	CANVAS_LINE_JOIN,
	CANVAS_LINE_MITER_LIMIT,
	CANVAS_LINE_DASH_OFFSET
};

/*
 * A gradient or a pattern: the cell a canvas's paint refers to, with the
 * object the script holds.  Whatever state refers to it keeps it alive (the
 * context traces its paints); it keeps its object.
 */
struct canvas_source_cell {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct canvas_source source;
	struct vm_object *object;
	/* The bytes of a pattern's picture the heap was told of (bind_external_tell). */
	size_t told;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct canvas_source_cell, cell) == offsetof(struct vm_native, cell),
	       "canvas_source_cell cell matches vm_native");
_Static_assert(offsetof(struct canvas_source_cell, native_object) == offsetof(struct vm_native, object),
	       "canvas_source_cell native_object matches vm_native");
#endif

/* How many numbers the canvasOp native reads after the operation. */
#define CANVAS_OP_NUMBERS 12U

/* Which rectangle operation a native does. */
enum canvas_rect_kind {
	CANVAS_RECT_FILL,
	CANVAS_RECT_CLEAR,
	CANVAS_RECT_STROKE
};

#if VM_HEAP_NEW
static void canvas_path_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t canvas_path_external(const struct vm_native *native);
#else
static void canvas_path_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void canvas_path_tell(struct vm_heap *heap, struct canvas_path_cell *cell);
static struct canvas_path_cell *canvas_path_cell_of(vm_value value);
static int canvas_path_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_path_build(struct vec_path *path, const struct vec_matrix *matrix, int operation, const double n[]);
static int canvas_path_use(struct vm_realm *realm, struct canvas_context *context, int operation, const struct vec_path *path, const double n[], vm_value *result);
static int canvas_native_is_path(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_path_op(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_path_add(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_path_use(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static struct canvas_context *canvas_context_2d(struct vm_object *object);
static vm_value canvas_context_again(struct vm_object *context, enum canvas_context_kind kind);
static void canvas_context_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void canvas_source_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void canvas_trace_paint(struct vm_visitor *visitor, const struct canvas_paint *paint);
#if VM_HEAP_NEW
static void canvas_context_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t canvas_context_external(const struct vm_native *native);
static void canvas_source_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t canvas_source_external(const struct vm_native *native);
#else
static void canvas_context_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void canvas_source_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int canvas_source_make(struct vm_realm *realm, enum canvas_source_kind kind, struct canvas_source_cell **made);
static struct canvas_source_cell *canvas_source_cell_of(vm_value value);
static int canvas_create_gradient(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum canvas_source_kind kind, const char *name, vm_value *result);
static int canvas_create_linear_gradient(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_create_radial_gradient(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_create_conic_gradient(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_create_pattern(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_gradient_add_color_stop(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_pattern_matrix(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_get_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_transfer_control(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_held(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_hold_picture(const struct img_bitmap *picture, struct img_bitmap *made);
static int canvas_compose(const struct img_bitmap *picture, int width, int height, struct img_bitmap *made);
static int canvas_context_canvas_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_style_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_style_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_shadow_color_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_shadow_color_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_filter_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_filter_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_clear_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_reset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_attributes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_measure(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_setup(struct vm_realm *realm, struct canvas_context *context, const struct wb_units *units, struct text_system **system, struct text_font *font, uint32_t **points, size_t *used, int *rtl);
static int canvas_native_encode(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static double canvas_line_member_get(const struct canvas_state *state, int member);
static void canvas_line_member_set(struct canvas_state *state, int member, double value);
static double canvas_effect_member_get(const struct canvas_state *state, int member);
static void canvas_effect_member_set(struct canvas_state *state, int member, double value);
static int canvas_native_op(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_global_alpha_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_global_alpha_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_draw_image_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_align_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_align_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_baseline_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_baseline_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_direction_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_direction_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_rendering_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_text_rendering_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_kerning_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_kerning_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_caps_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_font_caps_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_letter_spacing_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_letter_spacing_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_word_spacing_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_word_spacing_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_spacing_get(struct vm_realm *realm, vm_value this_value, int word, vm_value *result);
static int canvas_spacing_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int word);
static int canvas_word_get(struct vm_realm *realm, vm_value this_value, enum canvas_word_kind kind, vm_value *result);
static int canvas_word_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum canvas_word_kind kind);
static int canvas_picture_source_of(vm_value value, struct canvas_picture_source *source);
static void canvas_draw_undrawn(struct vm_realm *realm, struct canvas_context *context, const struct canvas_picture_source *source, const double *numbers, unsigned count);
static int canvas_draw_source(struct vm_realm *realm, const struct canvas_picture_source *source, const char *call, const struct img_bitmap **bitmap, unsigned *flags, int *skip);
static int canvas_draw_offscreen(struct vm_realm *realm, struct canvas_offscreen *offscreen, const char *call, const struct img_bitmap **bitmap, unsigned *flags, int *skip);
static int canvas_context_make(struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, int alpha, int frequently, struct vm_object **made);
static int canvas_encode_quality(struct vm_realm *realm, vm_value value, int *quality);
static int canvas_encode_offscreen(struct vm_realm *realm, struct canvas_offscreen *offscreen, double kind, int quality, vm_value *result);
static int canvas_encode_picture(struct vm_realm *realm, struct canvas_context *context, int width, int height, double kind, int quality, vm_value *result);
static int canvas_encode_stretched(struct vm_realm *realm, const struct img_bitmap *picture, int origin_clean, int width, int height, double kind, int quality, const char *refusal, vm_value *result);
static int canvas_encode_pixels(struct vm_realm *realm, const uint32_t *pixels, int width, int height, double kind, int quality, vm_value *result);
static int canvas_offscreen_side(uint64_t size);
static int canvas_context_style(struct vm_realm *realm, const struct canvas_context *context, struct css_style *style);
static int canvas_computed_style(struct vm_realm *realm, struct dom_element *element, struct css_style *style);
static int canvas_text_font(struct vm_realm *realm, const struct canvas_state *state, struct text_system *system, uint32_t scope, struct text_font *font);
static int canvas_argument_units(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct wb_units *units);
static int canvas_base64(struct wb_buffer *out, const unsigned char *bytes, size_t length);
static int canvas_context_of(struct vm_realm *realm, vm_value value, struct canvas_context **context);
static int canvas_style_get(struct vm_realm *realm, vm_value this_value, enum canvas_style style, vm_value *result);
static int canvas_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum canvas_style style);
static int canvas_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum canvas_rect_kind kind, const char *name);
static int canvas_current_color(struct vm_realm *realm, const struct canvas_context *context, uint32_t *color);
static int canvas_dimension(const struct dom_element *element, const char *name, int fallback);
static int canvas_upload_vector(struct bind_window *window, struct dom_element *element, const struct img_bitmap *picture, struct img_bitmap *drawn, const struct img_bitmap **bitmap, unsigned *flags, int *width, int *height, int *ready);
static void canvas_sync_size(struct canvas_context *context, int force, int *note);
static void canvas_notify(struct vm_realm *realm, struct canvas_context *context, int note);
static int canvas_integer_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, int64_t *value);

#if VM_HEAP_NEW
/*
 * The shared native body class of a context: its cell traces the canvas it
 * belongs to and its paints, reports its external bytes, and lets go of its
 * pixels at its end.  It never moves: the layout, the display lists and the
 * list of the spares hold the addresses of its picture and its surface.
 */
static const struct vm_native_class canvas_context_class = {
	{ "canvas-context", canvas_context_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	canvas_context_finalize_native,
	canvas_context_external,
	0U
};

/*
 * The shared native body class of a gradient or a pattern: its cell traces its
 * object, reports its external bytes, and lets go of its stops or picture at
 * its end.  It never moves: the paints of the contexts hold the address of its
 * source, and the source that of the cell.
 */
static const struct vm_native_class canvas_source_class = {
	{ "canvas-source", canvas_source_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	canvas_source_finalize_native,
	canvas_source_external,
	0U
};

/* The shared native body class of a Path2D: it refers to no other cell, reports its external bytes, and lets go of its path at its end. */
static const struct vm_native_class canvas_path_class = {
	{ "canvas-path", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	canvas_path_finalize_native,
	canvas_path_external,
	0U
};
#else
/*
 * The state of a context: its cell traces the element it belongs to, and lets go of its pixels at its end.  It never
 * moves: the layout, the display lists and the list of the spares hold the addresses of its picture and its surface.
 */
static const struct vm_cell_type canvas_context_type = { "canvas-context", canvas_context_trace, canvas_context_finalize, VM_CELL_PRETENURE };

/*
 * A gradient or a pattern: its cell traces its object and element, and lets go of its stops or picture at its end.  It
 * never moves: the paints of the contexts hold the address of its source, and the source that of the cell.
 */
static const struct vm_cell_type canvas_source_type = { "canvas-source", canvas_source_trace, canvas_source_finalize, VM_CELL_PRETENURE };

/* A Path2D: its cell refers to no other cell, and lets go of its path at its end. */
static const struct vm_cell_type canvas_path_type = { "canvas-path", NULL, canvas_path_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF };
#endif

/* The matrix a Path2D is built with: its points stay in the user's space until it is used.  Constant. */
static const struct vec_matrix canvas_path_identity = { 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f };

/*
 * The natives of the prelude that this file adds.  The table is constant
 * and lives as long as the program.
 */
static const struct canvas_native canvas_natives[] = {
	{ "canvasReset", 1, canvas_native_reset },
	{ "canvasHeld", 1, canvas_native_held },
	{ "canvasPlaced", 1, bind_canvas_placed },
	{ "canvasElement", 1, bind_canvas_element },
	{ "canvasAway", 1, bind_canvas_away },
	{ "canvasPicture", 1, bind_canvas_away_picture },
	{ "canvasPut", 5, bind_canvas_put },
	{ "canvasNote", 1, bind_canvas_note },
	{ "setCanvasHook", 1, bind_canvas_set_hook },
	{ "canvasRead", 6, canvas_native_read },
	{ "canvasWrite", 10, canvas_native_write },
	{ "canvasAttributes", 1, canvas_native_attributes },
	{ "canvasMeasure", 3, canvas_native_measure },
	{ "canvasText", 6, canvas_native_text },
	{ "canvasEncode", 3, canvas_native_encode },
	{ "canvasOp", 14, canvas_native_op },
	{ "canvasPatternMatrix", 7, canvas_native_pattern_matrix },
	{ "canvasIsPath", 1, canvas_native_is_path },
	{ "canvasPathOp", 14, canvas_native_path_op },
	{ "canvasPathAdd", 8, canvas_native_path_add },
	{ "canvasPathUse", 6, canvas_native_path_use }
};

/*
 * The operations of HTMLCanvasElement's prototype (its width and height
 * are the prelude's).  The table is constant for the life of the program.
 */
static const struct bind_operation canvas_element_operations[] = {
	{ "getContext", 1, canvas_get_context },
	{ "transferControlToOffscreen", 0, canvas_transfer_control },
	{ NULL, 0, NULL }
};

/* A canvas element has its own interface and inherits all HTMLElement members. */
const struct bind_interface bind_html_canvas_element_interface = {
	"HTMLCanvasElement", BIND_HTML_ELEMENT, 0, NULL, NULL, canvas_element_operations, NULL
};

/* The attributes of CanvasRenderingContext2D.  The table is constant for the life of the program. */
static const struct bind_attribute canvas_context_attributes[] = {
	{ "canvas", canvas_context_canvas_get, NULL },
	{ "fillStyle", canvas_fill_style_get, canvas_fill_style_set },
	{ "strokeStyle", canvas_stroke_style_get, canvas_stroke_style_set },
	{ "shadowColor", canvas_shadow_color_get, canvas_shadow_color_set },
	{ "filter", canvas_filter_get, canvas_filter_set },
	{ "globalAlpha", canvas_global_alpha_get, canvas_global_alpha_set },
	{ "font", canvas_font_get, canvas_font_set },
	{ "textAlign", canvas_text_align_get, canvas_text_align_set },
	{ "textBaseline", canvas_text_baseline_get, canvas_text_baseline_set },
	{ "direction", canvas_direction_get, canvas_direction_set },
	{ "textRendering", canvas_text_rendering_get, canvas_text_rendering_set },
	{ "fontKerning", canvas_font_kerning_get, canvas_font_kerning_set },
	{ "fontVariantCaps", canvas_font_caps_get, canvas_font_caps_set },
	{ "letterSpacing", canvas_letter_spacing_get, canvas_letter_spacing_set },
	{ "wordSpacing", canvas_word_spacing_get, canvas_word_spacing_set },
	{ NULL, NULL, NULL }
};

/* The operations of CanvasRenderingContext2D.  The table is constant for the life of the program. */
static const struct bind_operation canvas_context_operations[] = {
	{ "fillRect", 4, canvas_fill_rect_method },
	{ "clearRect", 4, canvas_clear_rect_method },
	{ "strokeRect", 4, canvas_stroke_rect_method },
	{ "drawImage", 3, canvas_draw_image_method },
	{ "createLinearGradient", 4, canvas_create_linear_gradient },
	{ "createRadialGradient", 6, canvas_create_radial_gradient },
	{ "createConicGradient", 3, canvas_create_conic_gradient },
	{ "createPattern", 2, canvas_create_pattern },
	{ NULL, 0, NULL }
};

/* The CanvasRenderingContext2D interface: it cannot be constructed, a canvas gives one. */
const struct bind_interface bind_canvas_rendering_context_2d_interface = {
	"CanvasRenderingContext2D", BIND_NO_PARENT, 0, NULL, canvas_context_attributes, canvas_context_operations, NULL
};

/* The OffscreenCanvasRenderingContext2D interface, with the same members: an OffscreenCanvas gives one. */
const struct bind_interface bind_offscreen_canvas_rendering_context_2d_interface = {
	"OffscreenCanvasRenderingContext2D", BIND_NO_PARENT, 0, NULL, canvas_context_attributes, canvas_context_operations, NULL
};

/* The operations of CanvasGradient.  The table is constant for the life of the program. */
static const struct bind_operation canvas_gradient_operations[] = {
	{ "addColorStop", 2, canvas_gradient_add_color_stop },
	{ NULL, 0, NULL }
};

/* The CanvasGradient interface: it cannot be constructed, a context gives one. */
const struct bind_interface bind_canvas_gradient_interface = {
	"CanvasGradient", BIND_NO_PARENT, 0, NULL, NULL, canvas_gradient_operations, NULL
};

/* The CanvasPattern interface: it cannot be constructed, a context gives one (its setTransform is the prelude's). */
const struct bind_interface bind_canvas_pattern_interface = {
	"CanvasPattern", BIND_NO_PARENT, 0, NULL, NULL, NULL, NULL
};

/* The Path2D interface: new makes an empty path, a copy of another or one of SVG path data (its methods are the prelude's). */
const struct bind_interface bind_path_2d_interface = {
	"Path2D", BIND_NO_PARENT, 0, canvas_path_construct, NULL, NULL, NULL
};

/*
 * Adds the natives of the canvas to the prelude's natives.
 *
 * Returns 0, or the error of making one of them.
 */
int
bind_canvas_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Each native, made and put on the prelude's object by its name. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(canvas_natives) / sizeof(canvas_natives[0]); index++) {
		status = js_builtin_function(realm, canvas_natives[index].name, canvas_natives[index].length, canvas_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), canvas_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the prelude has the natives. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells the heap the bytes a cell's pictures take outside it: the change from
 * *told, which becomes now.  It does nothing but vm_heap_external, so a
 * finalizer may call it.
 */
void
bind_external_tell(
	struct vm_heap *heap,
	size_t *told,
	size_t now)
{
	ptrdiff_t change;

	/* Nothing changed. */
	if (now == *told)
		return;

	/* The change, up or down. */
	change = (ptrdiff_t)now - (ptrdiff_t)*told;
	vm_heap_external(heap, change);
	*told = now;
}

/*
 * Collects the heap of a record (context, struct bind_canvas_reclaim; NULL:
 * nothing is done) when memory for pixels is short: dead canvases give their
 * pixels back.  Returns 1 when the allocation is to be tried once more, and
 * bind_reclaim_retried then told how it went; 0 while the record rests after
 * a collection that did not bring enough back.  A heap that may not be
 * collected here (lent, or collecting) does nothing.
 */
int
bind_reclaim(
	void *context)
{
	struct bind_canvas_reclaim *record;
	uint64_t start;
	uint64_t end;

	/* A window whose host keeps no record of them runs none. */
	record = context;
	if (record == NULL)
		return 0;

	/* Resting after a collection that did not bring enough back. */
	start = wb_os_monotonic_ns();
	if (start < record->rest_until_ns)
		return 0;

	/* The pictures of the dead are freed as their cells are; how long it took sets the rest a failure earns. */
	vm_heap_collect(record->heap);
	end = wb_os_monotonic_ns();
	record->took_ns = end - start;

	/* Succeeded: what could be given back was. */
	return 1;
}

/*
 * Takes how the try after bind_reclaim went.  One that still found no memory
 * starts a rest, many times as long as the collection, so that collecting
 * stays a small part of the time of a page whose pictures cannot be had.
 * One that succeeded leaves nothing to forget: no collection runs during a
 * rest, so the next shortage collects at once.
 */
void
bind_reclaim_retried(
	void *context,
	int error)
{
	struct bind_canvas_reclaim *record;
	uint64_t now;
	uint64_t rest;

	/* Only memory that stayed short is remembered. */
	if (error != ENOMEM)
		return;

	/* The rest, never so short that a clock too coarse to see the collection leaves every call collecting. */
	record = context;
	rest = record->took_ns * BIND_RECLAIM_REST_TIMES;
	if (rest < BIND_RECLAIM_REST_LEAST_NS)
		rest = BIND_RECLAIM_REST_LEAST_NS;
	now = wb_os_monotonic_ns();
	record->rest_until_ns = now + rest;
}

/*
 * Tells whether an allocation that failed with error is to be tried once
 * more, as bind_reclaim answers for one that was short of memory;
 * bind_reclaim_retried is then told how that try went.
 */
int
bind_reclaim_retry(
	struct bind_canvas_reclaim *record,
	int error)
{
	int again;

	/* Another error is not helped by memory. */
	if (error != ENOMEM)
		return 0;

	/* Succeeded: the collection's answer. */
	again = bind_reclaim(record);
	return again;
}

/*
 * Finds the picture a canvas element shows: its context's bitmap, when it
 * has pixels of the size the element's attributes give now (otherwise the
 * element has none to show: the layout uses its attributes' size).  Only
 * reads.
 */
const struct img_bitmap *
bind_canvas_bitmap(
	const struct dom_element *element)
{
	const struct canvas_context *context;
	struct canvas_renderer *renderer;
	struct canvas_placeholder *placeholder;
	struct bind_webgl *webgl;
	int width;
	int height;

	/* A canvas without a context has nothing drawn. */
	if (element->canvas_context == NULL)
		return NULL;

	/* A bitmaprenderer's picture is stretched over the size the attributes give. */
	renderer = bind_canvas_renderer_of(element->canvas_context);
	if (renderer != NULL) {
		width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
		height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
		if (width == 0 || height == 0)
			return NULL;
		return bind_canvas_renderer_shown(renderer, width, height);
	}

	/* So is the picture that came last to a placeholder. */
	placeholder = bind_canvas_placeholder_of(element->canvas_context);
	if (placeholder != NULL) {
		bind_canvas_size(element, &width, &height);
		if (width == 0 || height == 0)
			return NULL;
		return bind_canvas_placeholder_shown(placeholder, width, height);
	}

	/* And the shared image a WebGL context gave. */
	webgl = bind_webgl_of(element->canvas_context);
	if (webgl != NULL) {
		bind_canvas_size(element, &width, &height);
		if (width == 0 || height == 0)
			return NULL;
		return bind_webgl_shown_picture(webgl, width, height);
	}
	context = canvas_context_2d(element->canvas_context);

	/* A context nobody drew on has no picture. */
	if (!img_bitmap_drawn(&context->surface.bitmap))
		return NULL;

	/* Pixels of another size than the attributes ask are the old picture of a canvas that was resized by its attributes. */
	width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
	height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
	if (context->surface.bitmap.width != width || context->surface.bitmap.height != height)
		return NULL;

	/* Succeeded: the picture. */
	return &context->surface.bitmap;
}

/* The width and height a canvas element's attributes give. */
void
bind_canvas_size(
	const struct dom_element *element,
	int *width,
	int *height)
{
	/* Each attribute, or its default. */
	*width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
	*height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
}

/* The width and height of an OffscreenCanvas as a picture's. */
void
bind_canvas_offscreen_size(
	const struct canvas_offscreen *offscreen,
	int *width,
	int *height)
{
	/* Each side, kept within an int. */
	*width = canvas_offscreen_side(offscreen->width);
	*height = canvas_offscreen_side(offscreen->height);
}

/*
 * Takes the picture an OffscreenCanvas with a context shows, held once more
 * (no pixels for a transparent one), with the size its canvas takes: the
 * canvas's own for a 2D context, the picture's for a bitmaprenderer's.
 * *origin_clean says whether it may be read.  Returns 0, or ENOMEM.
 */
int
bind_canvas_offscreen_snapshot(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	struct img_bitmap *made,
	int *width,
	int *height,
	int *origin_clean)
{
	struct canvas_renderer *renderer;
	struct canvas_context *context;
	struct bind_webgl *webgl;
	const struct img_bitmap *picture;
	size_t pictures;
	int drawn;
	int status;

	/* Transparent, of the canvas's size, until a picture says otherwise. */
	memset(made, 0, sizeof(*made));
	*origin_clean = 1;
	*width = canvas_offscreen_side(offscreen->width);
	*height = canvas_offscreen_side(offscreen->height);

	/* A bitmaprenderer's picture gives its own size. */
	renderer = bind_canvas_renderer_of(offscreen->context);
	if (renderer != NULL) {
		picture = bind_canvas_renderer_picture(renderer, origin_clean);
		if (picture == NULL)
			return 0;
		*width = picture->width;
		*height = picture->height;
		status = canvas_hold_picture(picture, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* A WebGL context's drawing buffer, read back, which holds nothing of another origin; one that cannot be read is transparent. */
	webgl = bind_webgl_of(offscreen->context);
	if (webgl != NULL) {
		picture = bind_webgl_picture(realm, webgl);
		if (picture == NULL)
			return 0;
		status = canvas_hold_picture(picture, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* A record is drawn into pixels, which are held. */
	context = canvas_context_2d(offscreen->context);
	status = canvas_settle(&context->surface);
	pictures = canvas_surface_bytes(&context->surface);
	bind_external_tell(realm->heap, &context->told, pictures);
	if (status != 0)
		return status;
	*origin_clean = context->surface.origin_clean;
	picture = &context->surface.bitmap;
	drawn = img_bitmap_drawn(picture);
	if (!drawn || picture->width != *width || picture->height != *height)
		return 0;
	status = canvas_hold_picture(picture, made);
	if (status != 0)
		return status;

	/* Succeeded: the picture. */
	return 0;
}

/*
 * Gives an OffscreenCanvas that has no context its 2D context, at the
 * canvas's size.  Returns 0, or ENOMEM.
 */
int
bind_canvas_offscreen_context(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	int alpha,
	int frequently,
	struct vm_object **made)
{
	int status;

	/* The context, of the offscreen interface. */
	status = canvas_context_make(realm, NULL, offscreen, alpha, frequently, made);
	if (status != 0)
		return status;

	/* Succeeded: the canvas has its context. */
	return 0;
}

/*
 * The width or height of an OffscreenCanvas was set: its context, when it
 * has one, starts again at the new size (even for the same number).
 */
void
bind_canvas_offscreen_resized(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen)
{
	struct canvas_context *context;
	struct bind_webgl *webgl;
	int note;

	/* A canvas without a context has no picture to start again. */
	if (offscreen->context == NULL)
		return;

	/* A WebGL context starts again at a new size only, and asks for a delivery then. */
	webgl = bind_webgl_of(offscreen->context);
	if (webgl != NULL) {
		bind_webgl_reset(realm, webgl);
		return;
	}

	/* A placeholder takes the new size at the next rendering update. */
	bind_canvas_placeholder_note(realm, offscreen);

	/* The picture at the new size; no page shows it. */
	context = canvas_context_2d(offscreen->context);
	if (context == NULL)
		return;
	canvas_sync_size(context, 1, &note);
	canvas_notify(realm, context, note);
}

/*
 * Takes the picture off the context of an OffscreenCanvas
 * (transferToImageBitmap), which goes on with a cleared one; *origin_clean
 * says whether the taken one may be read.  Returns 0, EINVAL for a size that
 * has no picture, or ENOMEM.
 */
int
bind_canvas_offscreen_take(
	struct vm_heap *heap,
	struct canvas_offscreen *offscreen,
	struct img_bitmap *taken,
	int *origin_clean)
{
	struct canvas_context *context;
	size_t bytes;
	int clean;
	int status;

	/* Read before the taking, which leaves a clean surface. */
	context = canvas_context_2d(offscreen->context);
	if (context == NULL)
		return EINVAL;
	clean = context->surface.origin_clean;
	status = canvas_surface_take(&context->surface, taken);

	/* The surface's pictures changed, the taking done or not. */
	bytes = canvas_surface_bytes(&context->surface);
	bind_external_tell(heap, &context->told, bytes);
	if (status != 0)
		return status;

	/* Succeeded: the picture is the caller's. */
	*origin_clean = clean;
	return 0;
}

/*
 * Tells whether a value is a picture source that drawImage takes: an <img>,
 * <video> or <canvas> element, an <image> of an svg, an OffscreenCanvas or
 * an ImageBitmap.
 */
int
bind_canvas_is_picture(
	vm_value value)
{
	struct canvas_picture_source source;
	int known;

	/* The same test drawImage makes. */
	known = canvas_picture_source_of(value, &source);

	/* Succeeded: yes or no. */
	return known;
}

/*
 * Finds the picture createImageBitmap takes from an element or an
 * OffscreenCanvas, as drawImage would: *bitmap (NULL for a canvas with
 * nothing drawn on it, which is transparent), its size, whether it is of
 * another origin (*flags) and whether it is a vector picture with no natural
 * size (*sizeless), whose size is then the default one.  A picture that
 * cannot be had (an image not loaded or broken or with a natural side of
 * zero, a video with no frame, a canvas without area) throws
 * InvalidStateError, naming call; another value throws a TypeError.
 */
int
bind_canvas_picture(
	struct vm_realm *realm,
	vm_value value,
	const char *call,
	const struct img_bitmap **bitmap,
	unsigned *flags,
	int *width,
	int *height,
	int *sizeless)
{
	struct canvas_picture_source source;
	char message[200];
	int known;
	int skip;
	int status;

	/* The source; an ImageBitmap is its own picture and is not looked for here. */
	*sizeless = 0;
	known = canvas_picture_source_of(value, &source);
	if (!known || source.image != NULL) {
		snprintf(message, sizeof(message), "Failed to execute %s: The provided value is not an image source.", call);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* Its picture, as drawImage finds it. */
	status = canvas_draw_source(realm, &source, call, bitmap, flags, &skip);
	if (status != 0)
		return status;

	/* A canvas has its size whether or not anything was drawn on it; an image or a video has none until it has a picture. */
	if (source.offscreen != NULL) {
		*width = canvas_offscreen_side(source.offscreen->width);
		*height = canvas_offscreen_side(source.offscreen->height);
	} else if (source.element->tag == DOM_TAG_CANVAS) {
		*width = canvas_dimension(source.element, "width", CANVAS_DEFAULT_WIDTH);
		*height = canvas_dimension(source.element, "height", CANVAS_DEFAULT_HEIGHT);
	} else if (skip) {
		snprintf(message, sizeof(message), "Failed to execute %s: The image source is not loaded.", call);
		status = bind_throw_dom(realm, "InvalidStateError", message);
		return status;
	} else {
		if ((*bitmap)->has_natural && ((*bitmap)->natural_width == 0 || (*bitmap)->natural_height == 0)) {
			snprintf(message, sizeof(message), "Failed to execute %s: The image source has a width or height of 0.", call);
			status = bind_throw_dom(realm, "InvalidStateError", message);
			return status;
		}
		*sizeless = (*bitmap)->no_ratio || (*bitmap)->view_ratio > 0.0f;
		*width = (*bitmap)->width;
		*height = (*bitmap)->height;
	}
	if (skip)
		*bitmap = NULL;

	/* Succeeded: the picture and its size. */
	return 0;
}

#if VM_HEAP_NEW
/* Lets go of a Path2D native body's path. */
static void
canvas_path_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct canvas_path_cell *owner;

	/* The arrays of the path's commands and points go, and the heap no longer counts them. */
	owner = (struct canvas_path_cell *)(void *)native;
	bind_external_tell(heap, &owner->told, 0);
	vec_path_release(&owner->path);
}

/* Reports the external path bytes currently accounted for by a Path2D body. */
static size_t
canvas_path_external(
	const struct vm_native *native)
{
	const struct canvas_path_cell *owner;

	/* Reads the byte count told to the heap without modifying heap state. */
	owner = (const struct canvas_path_cell *)(const void *)native;
	return owner->told;
}
#else
/* Lets go of a Path2D's path. */
static void
canvas_path_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_path_cell *owner;

	/* The arrays of the path's commands and points go, and the heap no longer counts them. */
	owner = (struct canvas_path_cell *)cell;
	bind_external_tell(heap, &owner->told, 0);
	vec_path_release(&owner->path);
}
#endif

/* Tells the heap the bytes a Path2D's arrays take now, after anything that may have changed them; it does not collect. */
static void
canvas_path_tell(
	struct vm_heap *heap,
	struct canvas_path_cell *cell)
{
	size_t bytes;

	/* What was allocated, not only what is in use. */
	bytes = cell->path.verb_capacity * sizeof(*cell->path.verbs);
	bytes += cell->path.point_capacity * sizeof(*cell->path.points);
	bind_external_tell(heap, &cell->told, bytes);
}

/* Finds the Path2D a script value stands for; NULL for any other value.  A Path2D of another realm counts too. */
static struct canvas_path_cell *
canvas_path_cell_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* Refuses a value that is no platform object with a cell. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return NULL;
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;

	/* Refuses a cell that is not a path's. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_path_class.cell)
		return NULL;
#else
	if (cell->type != &canvas_path_type)
		return NULL;
#endif

	/* Succeeded: the path's cell. */
	return (struct canvas_path_cell *)cell;
}

/*
 * Makes a Path2D (new Path2D(path or SVG path data)): empty without an
 * argument, a copy of a Path2D, or what the argument's text draws as SVG
 * path data, up to the first error in it.
 */
static int
canvas_path_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct canvas_path_cell *source;
	struct canvas_path_cell *cell;
	vm_value prototype;
	struct vm_object *object;
	struct vm_string *string;
	struct wb_units units;
	struct wb_buffer text;
	const char *data;
	int complete;
	int has_text;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &prototype);

	/* Takes the prototype of the subclass that was constructed; asking for it may run script. */
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_PATH_2D], &made);
	if (status != 0)
		return status;
	prototype = vm_value_cell(made);

	/* Reads the argument: a Path2D to copy, or else any value but undefined as text, which may run script. */
	source = NULL;
	has_text = 0;
	string = NULL;
	if (count >= 1U && args[0] != VM_VALUE_UNDEFINED) {
		source = canvas_path_cell_of(args[0]);
		if (source == NULL) {
			status = bind_to_string(realm, args[0], &string);
			if (status != 0)
				return status;
			has_text = 1;
		}
	}

	/* Turns the text into UTF-8, which the path data's parser reads. */
	wb_units_init(&units);
	wb_buffer_init(&text);
	data = "";
	if (has_text) {
		status = vm_string_append_units(string, &units);
		if (status != 0)
			goto done;
		status = wb_units_to_utf8(units.data, units.length, &text);
		if (status != 0)
			goto done;
		data = wb_buffer_string(&text);
	}

	/* Makes the cell and its empty path. */
#if VM_HEAP_NEW
	cell = (struct canvas_path_cell *)(void *)vm_native_new(realm->heap, &canvas_path_class, sizeof(*cell));
#else
	cell = vm_heap_alloc(realm->heap, &canvas_path_type, sizeof(*cell));
#endif
	if (cell == NULL) {
		status = ENOMEM;
		goto done;
	}
	vec_path_init(&cell->path);

	/* Makes the object the script holds, of the prototype chosen above. */
	object = vm_object_create(realm->heap, vm_object_of(prototype));
	if (object == NULL) {
		status = ENOMEM;
		goto done;
	}
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(cell);

	/* Fills the path: a copy of a source with no error, or what the text draws. */
	status = 0;
	if (source != NULL && source->path.error == 0) {
		status = vec_path_copy(&cell->path, &source->path);
	} else if (has_text) {
		status = svg_path_data_parse(data, &cell->path, &complete);

		/* Data beyond what a path takes leaves the path empty rather than broken for every later method. */
		if (status != 0 && status != ENOMEM) {
			vec_path_release(&cell->path);
			status = 0;
		}
	}

	/* The heap counts the path, whether it was made whole or not. */
	canvas_path_tell(realm->heap, cell);

	/* Gives the object when the path was made. */
	if (status == 0)
		*result = vm_value_cell(object);

done:
	wb_buffer_release(&text);
	wb_units_release(&units);

	/* Reports why the Path2D could not be made. */
	if (status != 0)
		return status;

	/* Succeeded: the new Path2D is the result. */
	return 0;
}

/*
 * Does one of the operations that build a path (those of canvasOp), mapping
 * its points by the matrix.  Returns 1 for such an operation, 0 for another.
 */
static int
canvas_path_build(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	int operation,
	const double n[])
{
	/* Appends what the operation draws. */
	switch (operation) {
	case CANVAS_OP_CLOSE_PATH:
		canvas_path_close(path);
		break;
	case CANVAS_OP_MOVE_TO:
		canvas_path_move_to(path, matrix, n[0], n[1]);
		break;
	case CANVAS_OP_LINE_TO:
		canvas_path_line_to(path, matrix, n[0], n[1]);
		break;
	case CANVAS_OP_QUAD_TO:
		canvas_path_quad_to(path, matrix, n[0], n[1], n[2], n[3]);
		break;
	case CANVAS_OP_BEZIER_TO:
		canvas_path_bezier_to(path, matrix, n[0], n[1], n[2], n[3], n[4], n[5]);
		break;
	case CANVAS_OP_ARC_TO:
		canvas_path_arc_to(path, matrix, n[0], n[1], n[2], n[3], n[4]);
		break;
	case CANVAS_OP_ELLIPSE:
		canvas_path_ellipse(path, matrix, n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7] != 0.0);
		break;
	case CANVAS_OP_RECT:
		canvas_path_rect(path, matrix, n[0], n[1], n[2], n[3]);
		break;
	case CANVAS_OP_ROUND_RECT:
		canvas_path_round_rect(path, matrix, n[0], n[1], n[2], n[3], &n[4]);
		break;
	default:
		return 0;
	}

	/* Succeeded: the path holds the new commands. */
	return 1;
}

/*
 * Does one of the operations that use a path (fill, clip, stroke,
 * isPointInPath, isPointInStroke) with a path in canvas pixels, telling the
 * page about a drawing.  Returns 1 for such an operation, 0 for another.
 */
static int
canvas_path_use(
	struct vm_realm *realm,
	struct canvas_context *context,
	int operation,
	const struct vec_path *path,
	const double n[],
	vm_value *result)
{
	struct canvas_surface *surface;
	int note;
	int inside;

	/* Draws with the path, or asks it about a point. */
	surface = &context->surface;
	note = CANVAS_NOTE_NONE;
	switch (operation) {
	case CANVAS_OP_FILL:
		canvas_path_fill(surface, path, n[0] != 0.0 ? VEC_FILL_EVENODD : VEC_FILL_NONZERO, &note);
		canvas_notify(realm, context, note);
		break;
	case CANVAS_OP_CLIP:
		canvas_path_clip(surface, path, n[0] != 0.0 ? VEC_FILL_EVENODD : VEC_FILL_NONZERO);
		break;
	case CANVAS_OP_IS_POINT_IN_PATH:
		inside = canvas_path_contains(surface, path, n[0], n[1], n[2] != 0.0 ? VEC_FILL_EVENODD : VEC_FILL_NONZERO);
		*result = inside ? VM_VALUE_TRUE : VM_VALUE_FALSE;
		break;
	case CANVAS_OP_STROKE:
		canvas_path_stroke(surface, path, &note);
		canvas_notify(realm, context, note);
		break;
	case CANVAS_OP_IS_POINT_IN_STROKE:
		inside = canvas_path_stroke_contains(surface, path, n[0], n[1]);
		*result = inside ? VM_VALUE_TRUE : VM_VALUE_FALSE;
		break;
	default:
		return 0;
	}

	/* Succeeded: the operation was done. */
	return 1;
}

/* Tells whether a value is a Path2D (canvasIsPath). */
static int
canvas_native_is_path(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_path_cell *cell;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Looks for a path's cell behind the value. */
	cell = canvas_path_cell_of(js_argument(args, count, 0));
	*result = cell != NULL ? VM_VALUE_TRUE : VM_VALUE_FALSE;

	/* Succeeded: the answer. */
	return 0;
}

/* Does one of the operations that build a path on a Path2D's (canvasPathOp). */
static int
canvas_native_path_op(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_path_cell *cell;
	double n[CANVAS_OP_NUMBERS];
	double operation;
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Finds the Path2D. */
	*result = VM_VALUE_UNDEFINED;
	cell = canvas_path_cell_of(js_argument(args, count, 0));
	if (cell == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Reads the operation and its numbers (those not given are 0). */
	status = vm_to_number(realm, js_argument(args, count, 1), &operation);
	if (status != 0)
		return status;
	for (index = 0; index < CANVAS_OP_NUMBERS; index++) {
		n[index] = 0.0;
		if (index + 2U < count) {
			status = vm_to_number(realm, args[index + 2U], &n[index]);
			if (status != 0)
				return status;
		}
	}

	/* Appends to the path in the user's space; an operation that does not build is nothing. */
	(void)canvas_path_build(&cell->path, &canvas_path_identity, (int)operation, n);
	canvas_path_tell(realm->heap, cell);

	/* Succeeded: the path was built on. */
	return 0;
}

/* Appends one Path2D's commands to another, mapped by a matrix (canvasPathAdd). */
static int
canvas_native_path_add(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_path_cell *cell;
	struct canvas_path_cell *from;
	struct vec_matrix matrix;
	double n[6];
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Finds the two paths. */
	*result = VM_VALUE_UNDEFINED;
	cell = canvas_path_cell_of(js_argument(args, count, 0));
	from = canvas_path_cell_of(js_argument(args, count, 1));
	if (cell == NULL || from == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Reads the matrix; numbers a matrix cannot hold add nothing. */
	for (index = 0; index < 6U; index++) {
		status = vm_to_number(realm, js_argument(args, count, index + 2U), &n[index]);
		if (status != 0)
			return status;
	}
	for (index = 0; index < 6U; index++) {
		if (fabs(n[index]) > 1.0e30)
			return 0;
	}
	matrix.a = (float)n[0];
	matrix.b = (float)n[1];
	matrix.c = (float)n[2];
	matrix.d = (float)n[3];
	matrix.e = (float)n[4];
	matrix.f = (float)n[5];

	/* Appends the other path's commands. */
	canvas_path_add(&cell->path, &from->path, &matrix);
	canvas_path_tell(realm->heap, cell);

	/* Succeeded: the commands were added. */
	return 0;
}

/*
 * Fills, clips, strokes or asks about a point with a Path2D instead of the
 * context's current path (canvasPathUse).  A transform without an inverse
 * draws and clips nothing, and contains no point.
 */
static int
canvas_native_path_use(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_path_cell *cell;
	const struct vec_path *placed;
	double n[3];
	double operation;
	unsigned index;
	int note;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Finds the context and the Path2D. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	cell = canvas_path_cell_of(js_argument(args, count, 2));
	if (cell == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Reads the operation and its numbers (those not given are 0). */
	status = vm_to_number(realm, js_argument(args, count, 1), &operation);
	if (status != 0)
		return status;
	for (index = 0; index < 3U; index++) {
		n[index] = 0.0;
		if (index + 3U < count) {
			status = vm_to_number(realm, args[index + 3U], &n[index]);
			if (status != 0)
				return status;
		}
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* Maps the path by the transform as it is now; without an inverse there is nothing to use. */
	placed = canvas_path_place(&context->surface, &cell->path);
	if (placed == NULL) {
		if ((int)operation == CANVAS_OP_IS_POINT_IN_PATH || (int)operation == CANVAS_OP_IS_POINT_IN_STROKE)
			*result = VM_VALUE_FALSE;
		return 0;
	}

	/* Does the operation; another one is nothing. */
	(void)canvas_path_use(realm, context, (int)operation, placed, n, result);

	/* Succeeded: the operation was done with the path. */
	return 0;
}

/* Gives getContext on a canvas with a context: the same object to its own kind, null to the others. */
static vm_value
canvas_context_again(
	struct vm_object *context,
	enum canvas_context_kind kind)
{
	enum canvas_context_kind held;
	struct canvas_renderer *renderer;
	struct bind_webgl *webgl;

	/* The kind the context is. */
	held = CANVAS_KIND_2D;
	renderer = bind_canvas_renderer_of(context);
	if (renderer != NULL)
		held = CANVAS_KIND_BITMAP;
	webgl = bind_webgl_of(context);
	if (webgl != NULL)
		held = CANVAS_KIND_WEBGL;
	if (held != kind)
		return VM_VALUE_NULL;

	/* Succeeded: the context itself. */
	return vm_value_cell(context);
}

/* The 2D context a canvas's context object is; NULL for another kind of context's. */
static struct canvas_context *
canvas_context_2d(
	struct vm_object *object)
{
	struct vm_cell *cell;

	/* The cell behind the object, which says its kind by its type. */
	cell = vm_value_as_cell(vm_object_now(object)->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_context_class.cell)
		return NULL;
#else
	if (cell->type != &canvas_context_type)
		return NULL;
#endif

	/* Succeeded: the 2D context. */
	return (struct canvas_context *)cell;
}

/* Marks the canvas a context belongs to. */
static void
canvas_context_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct canvas_context *context;
	size_t index;

	/* The canvas's cell: the element's, or the OffscreenCanvas's. */
	context = (struct canvas_context *)cell;
	if (context->element != NULL)
		vm_visit_fixed(visitor, &context->element->node.cell);
	if (context->offscreen != NULL)
		vm_visit_fixed(visitor, &context->offscreen->cell);

	/* The gradients and patterns the paints of the state in use, and of the states put away, refer to. */
	canvas_trace_paint(visitor, &context->surface.state.fill);
	canvas_trace_paint(visitor, &context->surface.state.stroke);
	for (index = 0; index < context->surface.depth; index++) {
		canvas_trace_paint(visitor, &context->surface.stack[index].fill);
		canvas_trace_paint(visitor, &context->surface.stack[index].stroke);
	}
}

/* Marks the cell of the gradient or pattern a paint refers to. */
static void
canvas_trace_paint(
	struct vm_visitor *visitor,
	const struct canvas_paint *paint)
{
	/* Visits the fixed gradient or pattern cell referenced by the paint. */
	if (paint->source != NULL && paint->source->handle != NULL)
		vm_visit_fixed(visitor, (struct vm_cell *)paint->source->handle);
}

/* Marks the object of a gradient or pattern. */
static void
canvas_source_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct canvas_source_cell *source;

	source = (struct canvas_source_cell *)cell;
	if (source->object != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, source->object);
}

#if VM_HEAP_NEW
/* Lets go of a gradient native body's stops or a pattern native body's picture. */
static void
canvas_source_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct canvas_source_cell *source;

	/* The heap no longer counts what goes. */
	source = (struct canvas_source_cell *)(void *)native;
	bind_external_tell(heap, &source->told, 0);
	canvas_source_release(&source->source);
}

/* Reports the external pattern picture bytes currently accounted for by a source body. */
static size_t
canvas_source_external(
	const struct vm_native *native)
{
	const struct canvas_source_cell *source;

	/* Reads the byte count told to the heap without modifying heap state. */
	source = (const struct canvas_source_cell *)(const void *)native;
	return source->told;
}

/* Lets go of a context native body's pixels. */
static void
canvas_context_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct canvas_context *context;

	/* The picture goes (a frame still holding it keeps its own), and the heap no longer counts it. */
	context = (struct canvas_context *)(void *)native;
	bind_external_tell(heap, &context->told, 0);
	canvas_surface_release(&context->surface);
}

/* Reports the external surface bytes currently accounted for by a context body. */
static size_t
canvas_context_external(
	const struct vm_native *native)
{
	const struct canvas_context *context;

	/* Reads the byte count told to the heap without modifying heap state. */
	context = (const struct canvas_context *)(const void *)native;
	return context->told;
}
#else
/* Lets go of a gradient's stops or a pattern's picture. */
static void
canvas_source_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_source_cell *source;

	/* The heap no longer counts what goes. */
	source = (struct canvas_source_cell *)cell;
	bind_external_tell(heap, &source->told, 0);
	canvas_source_release(&source->source);
}

/* Lets go of a context's pixels. */
static void
canvas_context_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_context *context;

	/* The picture goes (a frame still holding it keeps its own), and the heap no longer counts it. */
	context = (struct canvas_context *)cell;
	bind_external_tell(heap, &context->told, 0);
	canvas_surface_release(&context->surface);
}
#endif

/*
 * Gives a canvas's context (getContext): the 2D context or the
 * bitmaprenderer, made the first time and the same object after, or null for
 * the other kind once there is one, and for a kind of context this engine
 * does not have.
 */
static int
canvas_get_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct vm_object *object;
	struct vm_string *kind;
	struct canvas_placeholder *placeholder;
	struct vm_cover cover;
	vm_value option;
	int present;
	int alpha;
	int frequently;
	enum canvas_context_kind wanted;
	int is_2d;
	int renderer;
	int webgl;
	int status;

	/* The word, asked as this native begins, that what it uses later is kept through a collection. */
	cover = vm_cover_native(realm, canvas_get_context);

	/* The canvas, and the kind of context asked for. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_CANVAS) {
		status = bind_throw_illegal(realm);
		return status;
	}
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'HTMLCanvasElement': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &kind);
	if (status != 0)
		return status;

	/* A canvas whose drawing went to an OffscreenCanvas gives no context. */
	placeholder = NULL;
	if (element->canvas_context != NULL)
		placeholder = bind_canvas_placeholder_of(element->canvas_context);
	if (placeholder != NULL) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'getContext' on 'HTMLCanvasElement': Cannot get a context from a canvas that has transferred its control to an OffscreenCanvas.");
		return status;
	}

	/* Only the 2D context, the bitmaprenderer and a shown WebGL exist; any other kind is not available. */
	*result = VM_VALUE_NULL;
	is_2d = vm_string_equal_ascii(kind, "2d");
	renderer = vm_string_equal_ascii(kind, "bitmaprenderer");
	webgl = bind_webgl_kind(kind);
	if (!is_2d && !renderer && !webgl)
		return 0;
	wanted = CANVAS_KIND_2D;
	if (renderer)
		wanted = CANVAS_KIND_BITMAP;
	if (webgl)
		wanted = CANVAS_KIND_WEBGL;

	/* A canvas that has a context gives it again, to its own kind. */
	if (element->canvas_context != NULL) {
		*result = canvas_context_again(element->canvas_context, wanted);
		return 0;
	}

	/* A WebGL context reads its own attributes, and is null when it cannot be made. */
	if (webgl) {
		status = bind_webgl_make(cover, realm, element, js_argument(args, count, 1), &object);
		if (status != 0)
			return status;
		if (object != NULL)
			*result = vm_value_cell(object);
		else if (element->canvas_context != NULL)
			*result = canvas_context_again(element->canvas_context, wanted);
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &option);

	/* What the script chose: whether the picture keeps alpha (it does by default), and whether it will be read often (a hint). */
	alpha = 1;
	frequently = 0;
	status = bind_get_option(realm, js_argument(args, count, 1), "alpha", &present, &option);
	if (status != 0)
		return status;
	if (present)
		alpha = vm_to_boolean(option);
	if (!renderer) {
		status = bind_get_option(realm, js_argument(args, count, 1), "willReadFrequently", &present, &option);
		if (status != 0)
			return status;
		if (present)
			frequently = vm_to_boolean(option);
	}

	/* Reading the options ran script, which may have made the context. */
	if (element->canvas_context != NULL) {
		*result = canvas_context_again(element->canvas_context, wanted);
		return 0;
	}

	/* The context; a 2D one at the canvas's size. */
	if (renderer)
		status = bind_canvas_renderer_make(realm, element, NULL, alpha, &object);
	else
		status = canvas_context_make(realm, element, NULL, alpha, frequently, &object);
	if (status != 0)
		return status;

	/* Succeeded: the context. */
	*result = vm_value_cell(object);
	return 0;
}

/*
 * transferControlToOffscreen(): the canvas, which has no context, becomes the
 * placeholder of a new OffscreenCanvas of its size, which it shows the
 * pictures of from then on.
 */
static int
canvas_transfer_control(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	int width;
	int height;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The canvas. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	element = (struct dom_element *)node;
	if (node->type != DOM_ELEMENT || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_CANVAS) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One that draws already, or was transferred, cannot be. */
	if (element->canvas_context != NULL) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferControlToOffscreen' on 'HTMLCanvasElement': Cannot transfer control from a canvas that has a rendering context or was transferred before.");
		return status;
	}

	/* Succeeded: the OffscreenCanvas it shows from now on. */
	bind_canvas_size(element, &width, &height);
	status = bind_canvas_placeholder_make(realm, element, width, height, result);
	if (status != 0)
		return status;
	return 0;
}

/* canvasHeld(canvas): whether the canvas's drawing went to an OffscreenCanvas, so its size cannot be set. */
static int
canvas_native_held(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_placeholder *placeholder;
	struct dom_element *element;
	struct dom_node *node;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Only a canvas element with a placeholder. */
	*result = VM_VALUE_FALSE;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	if (element->canvas_context == NULL)
		return 0;
	placeholder = bind_canvas_placeholder_of(element->canvas_context);
	if (placeholder != NULL)
		*result = VM_VALUE_TRUE;

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Makes a canvas's 2D context: its cell and picture, and its object, of the
 * interface the canvas's kind gives, attached to the canvas; its picture is
 * at the canvas's size (an opaque one is black at once), and the page told.
 * Exactly one of element and offscreen is given.
 */
static int
canvas_context_make(
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	int alpha,
	int frequently,
	struct vm_object **made)
{
	struct bind_window *window;
	struct canvas_context *context;
	vm_value object;
	int interface;
	size_t mark;
	int note;

	/* The context's state. */
	window = bind_window_of(realm);
#if VM_HEAP_NEW
	context = (struct canvas_context *)(void *)vm_native_new(realm->heap, &canvas_context_class, sizeof(*context));
#else
	context = vm_heap_alloc(realm->heap, &canvas_context_type, sizeof(*context));
#endif
	if (context == NULL)
		return ENOMEM;
	context->element = element;
	context->offscreen = offscreen;
	context->will_read_frequently = frequently;
	canvas_surface_init(&context->surface, !alpha);
	context->surface.will_read = frequently;
	context->surface.reclaim = bind_reclaim;
	context->surface.retried = bind_reclaim_retried;
	context->surface.reclaim_context = window->host.canvas_reclaim;
	context->told = 0;
	canvas_spares_join(&context->surface, window->host.canvas_spares);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* Its object, with the prototype of its interface. */
	interface = BIND_CANVAS_RENDERING_CONTEXT_2D;
	if (element == NULL)
		interface = BIND_OFFSCREEN_CANVAS_RENDERING_CONTEXT_2D;
	object = vm_value_cell(vm_object_create(realm->heap, window->prototypes[interface]));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(object)->kind = VM_KIND_PLATFORM;
	vm_object_of(object)->internal = vm_value_cell(context);

	/* The canvas keeps it. */
	if (element != NULL) {
		element->canvas_context = vm_object_of(object);
		dom_node_barrier(&element->node, vm_object_of(object));
	} else {
		offscreen->context = vm_object_of(object);
		offscreen->mode = CANVAS_OFFSCREEN_2D;
		vm_heap_barrier(realm->heap, &offscreen->cell, vm_object_of(object));
	}

	/* Its picture at the canvas's size, and the page told. */
	canvas_sync_size(context, 1, &note);
	canvas_notify(realm, context, note);

	/* Succeeded: the context. */
	*made = vm_object_of(object);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports the canvas a context draws on (canvas). */
static int
canvas_context_canvas_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The context. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;

	/* An OffscreenCanvas's object. */
	if (context->offscreen != NULL) {
		*result = vm_value_cell(context->offscreen->object);
		return 0;
	}

	/* Succeeded: the element's object. */
	status = bind_wrap(bind_window_of(realm), &context->element->node, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports the fill color as its serialization (fillStyle). */
static int
canvas_fill_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The fill's. */
	return canvas_style_get(realm, this_value, CANVAS_STYLE_FILL, result);
}

/* Sets the fill color; a value that is not a color changes nothing (fillStyle). */
static int
canvas_fill_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The fill's. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_style_set(realm, this_value, args, count, CANVAS_STYLE_FILL);
}

/* Reports the stroke color as its serialization (strokeStyle). */
static int
canvas_stroke_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The stroke's. */
	return canvas_style_get(realm, this_value, CANVAS_STYLE_STROKE, result);
}

/* Sets the stroke color; a value that is not a color changes nothing (strokeStyle). */
static int
canvas_stroke_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The stroke's. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_style_set(realm, this_value, args, count, CANVAS_STYLE_STROKE);
}

/* Reports the shadow's color as its serialization (shadowColor). */
static int
canvas_shadow_color_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The shadow's. */
	return canvas_style_get(realm, this_value, CANVAS_STYLE_SHADOW, result);
}

/* Sets the shadow's color; a value that is not a color changes nothing (shadowColor). */
static int
canvas_shadow_color_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The shadow's. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_style_set(realm, this_value, args, count, CANVAS_STYLE_SHADOW);
}

/*
 * Reports a paint's color as a string: "#rrggbb" for an opaque one,
 * otherwise "rgba(r, g, b, a)" with the shortest alpha (up to three
 * decimals) that gives the same 8-bit alpha back.
 */
static int
canvas_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	enum canvas_style style,
	vm_value *result)
{
	struct canvas_context *context;
	const struct canvas_paint *paint;
	char text[64];
	uint32_t color;
	unsigned alpha;
	double scale;
	double value;
	int digits;
	int note;
	int status;

	/* The context's paint. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	paint = style == CANVAS_STYLE_STROKE ? &context->surface.state.stroke : &context->surface.state.fill;

	/* A gradient or a pattern is its own object. */
	if (style != CANVAS_STYLE_SHADOW && paint->source != NULL && paint->source->handle != NULL) {
		*result = vm_value_cell(((struct canvas_source_cell *)paint->source->handle)->object);
		return 0;
	}
	color = style == CANVAS_STYLE_SHADOW ? context->surface.state.shadow_color : paint->color;
	alpha = color >> 24;

	/* An opaque color is hexadecimal. */
	if (alpha == 255U) {
		snprintf(text, sizeof(text), "#%06x", (unsigned)(color & 0x00ffffffU));
		status = bind_string(realm, text, result);
		return status;
	}

	/* Otherwise the alpha, with as few decimals as give the same 8-bit value back. */
	scale = 1.0;
	value = 0.0;
	for (digits = 0; digits <= 3; digits++) {
		value = floor((double)alpha / 255.0 * scale + 0.5) / scale;
		if ((unsigned)floor(value * 255.0 + 0.5) == alpha)
			break;
		if (digits == 3)
			break;
		scale *= 10.0;
	}
	snprintf(text, sizeof(text), "rgba(%u, %u, %u, %.*f)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU), (unsigned)(color & 0xffU), digits, value);
	status = bind_string(realm, text, result);
	return status;
}

/*
 * Sets a paint from a script's value, converted to a string and parsed as
 * a CSS color; a string that is not one leaves the paint as it was.
 * currentcolor is the canvas's own color now.
 */
static int
canvas_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum canvas_style style)
{
	struct canvas_context *context;
	struct canvas_source_cell *made;
	struct vm_string *string;
	struct wb_units units;
	uint32_t color;
	int current;
	int note;
	int status;

	/* The context, and the value as a string. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the style property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}

	/* A gradient or a pattern is the paint itself; the shadow takes a color only. */
	made = canvas_source_cell_of(args[0]);
	if (made != NULL && style != CANVAS_STYLE_SHADOW) {
		canvas_sync_size(context, 0, &note);
		canvas_notify(realm, context, note);
		if (made->source.kind == CANVAS_SOURCE_PATTERN && !made->source.origin_clean)
			context->surface.origin_clean = 0;
		if (style == CANVAS_STYLE_STROKE)
			context->surface.state.stroke.source = &made->source;
		else
			context->surface.state.fill.source = &made->source;
		vm_heap_barrier(realm->heap, &context->cell, made);
		return 0;
	}
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* The string's units, parsed as a color. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = css_canvas_color(units.data, units.length, &color, &current);
	wb_units_release(&units);
	if (status == ENOMEM)
		return status;

	/* Not a color: nothing changes. */
	if (status != 0)
		return 0;

	/* currentcolor: the canvas's color at this moment. */
	if (current) {
		status = canvas_current_color(realm, context, &color);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first, so the new paint is the new picture's. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* Succeeded: the paint, or the shadow's color. */
	if (style == CANVAS_STYLE_SHADOW) {
		context->surface.state.shadow_color = color;
	} else if (style == CANVAS_STYLE_STROKE) {
		context->surface.state.stroke.color = color;
		context->surface.state.stroke.source = NULL;
	} else {
		context->surface.state.fill.color = color;
		context->surface.state.fill.source = NULL;
	}
	return 0;
}

/* Reports the filter as the page wrote it (filter). */
static int
canvas_filter_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	const struct canvas_filter *filter;
	int note;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The filter, after the size is synced (a reset puts it back). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	filter = context->surface.state.filter;

	/* Its text; a canvas starts with none. */
	if (filter == NULL)
		status = bind_string(realm, "none", result);
	else
		status = bind_units(realm, filter->text, filter->text_length, result);
	if (status != 0)
		return status;

	/* Succeeded: the text. */
	return 0;
}

/*
 * Sets the filter from a value converted to a string and parsed as the CSS
 * filter property is; a string that is not a filter changes nothing
 * (filter).  An em is the font's size now, and currentcolor the canvas's own
 * color now.
 */
static int
canvas_filter_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_filter *filter;
	struct css_filter functions[CSS_FILTERS];
	struct wb_units units;
	uint32_t color;
	int total;
	int index;
	int note;
	int status;

	/* The context, and the value as units. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = canvas_argument_units(realm, args, count, 0, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* A canvas whose attributes changed starts again first, so the em is the font's of now. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* The functions; text that is not a filter changes nothing. */
	status = css_canvas_filter(realm->heap, units.data, units.length, context->surface.state.font.size, CANVAS_FILTER_REM, functions, &total);
	if (status != 0) {
		wb_units_release(&units);
		return status == ENOMEM ? ENOMEM : 0;
	}

	/* A shadow in currentcolor takes the canvas's color at this moment. */
	for (index = 0; index < total; index++) {
		if (functions[index].kind != CSS_FILTER_DROP_SHADOW || functions[index].color != CSS_CURRENT_COLOR)
			continue;
		status = canvas_current_color(realm, context, &color);
		if (status != 0) {
			wb_units_release(&units);
			return status;
		}
		functions[index].color = color;
	}

	/* The filter in place of the one there was. */
	filter = canvas_filter_create(functions, total, units.data, units.length);
	wb_units_release(&units);
	if (filter == NULL)
		return ENOMEM;
	canvas_filter_release(context->surface.state.filter);
	context->surface.state.filter = filter;

	/* Succeeded: the drawings that follow go through it. */
	return 0;
}

/* Fills a rectangle (fillRect). */
static int
canvas_fill_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_FILL, "fillRect");
}

/* Clears a rectangle (clearRect). */
static int
canvas_clear_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_CLEAR, "clearRect");
}

/* Strokes a rectangle's outline (strokeRect). */
static int
canvas_stroke_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_STROKE, "strokeRect");
}

/*
 * Draws a rectangle of four numbers (x, y, width, height) the way a kind
 * says.  A value that is not finite draws nothing but is not an error.
 */
static int
canvas_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum canvas_rect_kind kind,
	const char *name)
{
	struct canvas_context *context;
	char message[160];
	double numbers[4];
	unsigned index;
	int note;
	int resize_note;
	int status;

	/* The context, and the four numbers (all converted before any is used). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 4U) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'CanvasRenderingContext2D': 4 arguments required, but only %u present.", name, count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	for (index = 0; index < 4U; index++) {
		status = vm_to_number(realm, args[index], &numbers[index]);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &resize_note);
	canvas_notify(realm, context, resize_note);

	/* The drawing. */
	note = CANVAS_NOTE_NONE;
	if (kind == CANVAS_RECT_FILL)
		canvas_fill_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);
	else if (kind == CANVAS_RECT_CLEAR)
		canvas_clear_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);
	else
		canvas_stroke_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);

	/* The page, told what changed. */
	canvas_notify(realm, context, note);
	return 0;
}

/* Reports the global alpha, the number each drawing's alpha is scaled by (globalAlpha). */
static int
canvas_global_alpha_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	int note;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The context's, after its attributes' size is the picture's (a reset puts it back to 1). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	*result = vm_value_number(context->surface.state.global_alpha);
	return 0;
}

/* Sets the global alpha; a value that is not a number from 0 to 1 changes nothing (globalAlpha). */
static int
canvas_global_alpha_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	double number;
	int note;
	int status;

	/* The context, and the value as a number. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the 'globalAlpha' property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}
	status = vm_to_number(realm, args[0], &number);
	if (status != 0)
		return status;

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* Only a number from 0 to 1 (a NaN is none). */
	if (number >= 0.0 && number <= 1.0)
		context->surface.state.global_alpha = number;
	return 0;
}

/* Reads a member of the line's style as a number (the words are numbered as the enumerations of the stroker are). */
static double
canvas_line_member_get(
	const struct canvas_state *state,
	int member)
{
	switch (member) {
	case CANVAS_LINE_WIDTH:
		return (double)state->line_width;
	case CANVAS_LINE_CAP:
		return (double)state->line_cap;
	case CANVAS_LINE_JOIN:
		return (double)state->line_join;
	case CANVAS_LINE_MITER_LIMIT:
		return (double)state->miter_limit;
	case CANVAS_LINE_DASH_OFFSET:
		return (double)state->dash_offset;
	default:
		return 0.0;
	}
}

/* Sets a member of the line's style; a value the member cannot take changes nothing (the prelude has checked it already). */
static void
canvas_line_member_set(
	struct canvas_state *state,
	int member,
	double value)
{
	switch (member) {
	case CANVAS_LINE_WIDTH:
		if (value > 0.0 && value <= 1.0e30)
			state->line_width = (float)value;
		break;
	case CANVAS_LINE_CAP:
		if (value >= 0.0 && value <= 2.0)
			state->line_cap = (enum vec_cap)(int)value;
		break;
	case CANVAS_LINE_JOIN:
		if (value >= 0.0 && value <= 2.0)
			state->line_join = (enum vec_join)(int)value;
		break;
	case CANVAS_LINE_MITER_LIMIT:
		if (value > 0.0 && value <= 1.0e30)
			state->miter_limit = (float)value;
		break;
	case CANVAS_LINE_DASH_OFFSET:
		if (value >= -1.0e30 && value <= 1.0e30)
			state->dash_offset = (float)value;
		break;
	default:
		break;
	}
}

/* Reads a member of the drawing's effects as a number. */
static double
canvas_effect_member_get(
	const struct canvas_state *state,
	int member)
{
	switch (member) {
	case CANVAS_EFFECT_COMPOSITE:
		return (double)state->composite;
	case CANVAS_EFFECT_SHADOW_BLUR:
		return (double)state->shadow_blur;
	case CANVAS_EFFECT_SHADOW_X:
		return (double)state->shadow_x;
	case CANVAS_EFFECT_SHADOW_Y:
		return (double)state->shadow_y;
	default:
		return 0.0;
	}
}

/* Sets a member of the drawing's effects (the prelude has refused what is no number); one too large for the state is held at its limit. */
static void
canvas_effect_member_set(
	struct canvas_state *state,
	int member,
	double value)
{
	/* The compositing is one of the numbered modes. */
	if (member == CANVAS_EFFECT_COMPOSITE) {
		if (value >= 0.0 && value <= (double)CANVAS_COMPOSITE_CLEAR)
			state->composite = (int)value;
		return;
	}

	/* The others are lengths, which the state keeps as single precision. */
	if (value > (double)FLT_MAX)
		value = (double)FLT_MAX;
	if (value < -(double)FLT_MAX)
		value = -(double)FLT_MAX;
	switch (member) {
	case CANVAS_EFFECT_SHADOW_BLUR:
		if (value >= 0.0)
			state->shadow_blur = (float)value;
		break;
	case CANVAS_EFFECT_SHADOW_X:
		state->shadow_x = (float)value;
		break;
	case CANVAS_EFFECT_SHADOW_Y:
		state->shadow_y = (float)value;
		break;
	default:
		break;
	}
}

/*
 * Does one of the transform's, state's and path's operations (canvasOp):
 * the numbers the prelude converted are the operation's arguments, in the
 * order of the method that asked.  Fill and stroke draw, and tell the page.
 * isPointInPath gives a boolean, the others undefined.
 */
static int
canvas_native_op(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_surface *surface;
	double n[CANVAS_OP_NUMBERS];
	float matrix[6];
	double operation;
	unsigned index;
	int note;
	int origin_clean;
	int handled;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the operation and the numbers (those not given are 0). */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &operation);
	if (status != 0)
		return status;
	for (index = 0; index < CANVAS_OP_NUMBERS; index++) {
		n[index] = 0.0;
		if (index + 2U < count) {
			status = vm_to_number(realm, args[index + 2U], &n[index]);
			if (status != 0)
				return status;
		}
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	surface = &context->surface;

	/* The operations that build the current path, mapped by the transform, and those that use it. */
	handled = canvas_path_build(&surface->path, &surface->state.matrix, (int)operation, n);
	if (handled)
		return 0;
	handled = canvas_path_use(realm, context, (int)operation, &surface->path, n, result);
	if (handled)
		return 0;

	/* The operations of the drawing state. */
	switch ((int)operation) {
	case CANVAS_OP_SAVE:
		canvas_save(surface);
		break;
	case CANVAS_OP_RESTORE:
		canvas_restore(surface);
		break;
	case CANVAS_OP_TRANSFORM:
		canvas_transform_multiply(surface, n[0], n[1], n[2], n[3], n[4], n[5]);
		break;
	case CANVAS_OP_SET_TRANSFORM:
		canvas_transform_set(surface, n[0], n[1], n[2], n[3], n[4], n[5]);
		break;
	case CANVAS_OP_BEGIN_PATH:
		canvas_path_begin(&surface->path);
		break;
	case CANVAS_OP_LINE_GET:
		*result = vm_value_number(canvas_line_member_get(&surface->state, (int)n[0]));
		break;
	case CANVAS_OP_LINE_SET:
		canvas_line_member_set(&surface->state, (int)n[0], n[1]);
		break;
	case CANVAS_OP_DASH_CLEAR:
		surface->state.dash_count = 0;
		break;
	case CANVAS_OP_DASH_PUSH:
		if (surface->state.dash_count < VEC_DASHES_MAX)
			surface->state.dashes[surface->state.dash_count++] = (float)n[0];
		break;
	case CANVAS_OP_DASH_GET:
		if (n[0] < 0.0)
			*result = vm_value_number((double)surface->state.dash_count);
		else if (n[0] < (double)surface->state.dash_count)
			*result = vm_value_number((double)surface->state.dashes[(size_t)n[0]]);
		break;
	case CANVAS_OP_SMOOTHING_GET:
		*result = vm_value_number(n[0] == 0.0 ? (double)surface->state.smoothing : (double)surface->state.smoothing_quality);
		break;
	case CANVAS_OP_SMOOTHING_SET:
		if (n[0] == 0.0)
			surface->state.smoothing = n[1] != 0.0;
		else if (n[1] >= 0.0 && n[1] <= 2.0)
			surface->state.smoothing_quality = (int)n[1];
		break;
	case CANVAS_OP_EFFECT_GET:
		*result = vm_value_number(canvas_effect_member_get(&surface->state, (int)n[0]));
		break;
	case CANVAS_OP_EFFECT_SET:
		canvas_effect_member_set(&surface->state, (int)n[0], n[1]);
		break;
	case CANVAS_OP_GET_TRANSFORM:
		matrix[0] = surface->state.matrix.a;
		matrix[1] = surface->state.matrix.b;
		matrix[2] = surface->state.matrix.c;
		matrix[3] = surface->state.matrix.d;
		matrix[4] = surface->state.matrix.e;
		matrix[5] = surface->state.matrix.f;
		if (n[0] >= 0.0 && n[0] < 6.0)
			*result = vm_value_number((double)matrix[(size_t)n[0]]);
		break;
	case CANVAS_OP_RESET:
		/* The picture and the state start again, but what came from another origin still makes the canvas unreadable. */
		origin_clean = surface->origin_clean;
		canvas_sync_size(context, 1, &note);
		surface->origin_clean = origin_clean;
		canvas_notify(realm, context, note);
		break;
	default:
		break;
	}
	return 0;
}

/*
 * The canvas's width or height was set (canvasReset): a 2D context starts
 * again at the attributes' size, even when the size is the same, and a WebGL
 * context only when the size changes.
 */
static int
canvas_native_reset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct canvas_context *context;
	struct canvas_renderer *renderer;
	struct bind_webgl *webgl;
	struct bind_window *window;
	int note;

	UNUSED_PARAMETER(this_value);

	/* The canvas, and its context when it has one. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	if (element->canvas_context == NULL)
		return 0;

	/* A bitmaprenderer keeps its picture; its box is laid out again at the new size. */
	renderer = bind_canvas_renderer_of(element->canvas_context);
	if (renderer != NULL) {
		window = bind_window_of(realm);
		if (window->host.canvas_changed != NULL)
			window->host.canvas_changed(window->host.context, element, 1);
		return 0;
	}

	/* A WebGL context starts again at the new size. */
	webgl = bind_webgl_of(element->canvas_context);
	if (webgl != NULL) {
		bind_webgl_reset(realm, webgl);
		return 0;
	}
	context = canvas_context_2d(element->canvas_context);
	if (context == NULL)
		return 0;

	/* Starts again at the size the attributes give. */
	canvas_sync_size(context, 1, &note);
	canvas_notify(realm, context, note);
	return 0;
}

/* Reads a rectangle of the picture as RGBA bytes into a typed array (canvasRead). */
static int
canvas_native_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	unsigned char *bytes;
	size_t length;
	size_t pictures;
	int64_t numbers[4];
	unsigned index;
	int note;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the rectangle and the array. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	for (index = 0; index < 4U; index++) {
		status = canvas_integer_argument(realm, args, count, index + 1U, &numbers[index]);
		if (status != 0)
			return status;
	}
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 5), &bytes, &length);
	if (!typed || numbers[2] < 0 || numbers[3] < 0 || (uint64_t)numbers[2] * (uint64_t)numbers[3] * 4U > (uint64_t)length) {
		status = vm_throw_type_error(realm, "The pixel array does not fit the rectangle.");
		return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/*
	 * A canvas something of another origin was drawn on may not be read.
	 * Asked again here, just before the pixels are copied: script that runs
	 * after the prelude's own check (a constructor the page replaced) may
	 * have drawn one.
	 */
	if (!context->surface.origin_clean) {
		status = bind_throw_dom(realm, "SecurityError", "Failed to execute 'getImageData' on 'CanvasRenderingContext2D': The canvas is tainted: it holds pixels of another origin, which cannot be read back.");
		return status;
	}

	/* The pixels; a record that cannot be drawn into them fails the read, which must not give back a blank picture. */
	status = canvas_read(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], bytes);

	/* The read may have drawn a record into pixels, which the heap is told of. */
	pictures = canvas_surface_bytes(&context->surface);
	bind_external_tell(realm->heap, &context->told, pictures);
	if (status != 0)
		return status;

	/* Succeeded: the rectangle is in the array. */
	return 0;
}

/* Writes the dirty rectangle of RGBA bytes onto the picture (canvasWrite). */
static int
canvas_native_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	unsigned char *bytes;
	size_t length;
	int64_t numbers[8];
	unsigned index;
	int note;
	int resize_note;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the bytes, and the image's size, the place and the dirty rectangle. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	for (index = 0; index < 8U; index++) {
		status = canvas_integer_argument(realm, args, count, index + 2U, &numbers[index]);
		if (status != 0)
			return status;
	}
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 1), &bytes, &length);
	if (!typed || numbers[0] < 0 || numbers[1] < 0 || (uint64_t)numbers[0] * (uint64_t)numbers[1] * 4U > (uint64_t)length) {
		status = vm_throw_type_error(realm, "The pixel array does not fit the image.");
		return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &resize_note);
	canvas_notify(realm, context, resize_note);

	/* The pixels. */
	note = CANVAS_NOTE_NONE;
	canvas_write(&context->surface, bytes, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], numbers[5], numbers[6], numbers[7], &note);
	canvas_notify(realm, context, note);
	return 0;
}

/* Reports what the context was made with and has had drawn on it: 1 for alpha, 2 for willReadFrequently, 4 for another origin's picture (canvasAttributes). */
static int
canvas_native_attributes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	int bits;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context. */
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;

	/* The choices as bits. */
	bits = 0;
	if (!context->surface.opaque)
		bits |= 1;
	if (context->will_read_frequently)
		bits |= 2;
	if (!context->surface.origin_clean)
		bits |= 4;
	*result = vm_value_int32(bits);
	return 0;
}

/* Finds the context a script value stands for, throwing a TypeError when it stands for none. */
static int
canvas_context_of(
	struct vm_realm *realm,
	vm_value value,
	struct canvas_context **context)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a context's. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_context_class.cell) {
#else
	if (cell->type != &canvas_context_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the context. */
	*context = (struct canvas_context *)cell;
	return 0;
}

/*
 * Finds the color the canvas has as an element (the color property), black
 * when it has no style (an element not in the document, or an
 * OffscreenCanvas).
 */
static int
canvas_current_color(
	struct vm_realm *realm,
	const struct canvas_context *context,
	uint32_t *color)
{
	struct css_style *style;
	int error;

	/* Black unless the host gives a style. */
	*color = 0xff000000U;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = canvas_context_style(realm, context, style);
	if (error == 0)
		*color = style->color;
	free(style);

	/* Succeeded: the color, or black. */
	return 0;
}

/*
 * Reads the computed style of a context's canvas into *style.  Returns
 * ENOENT when it has none (an OffscreenCanvas, or an element without one),
 * or ENOMEM.
 */
static int
canvas_context_style(
	struct vm_realm *realm,
	const struct canvas_context *context,
	struct css_style *style)
{
	int status;

	/* An OffscreenCanvas is no element and has no style. */
	if (context->element == NULL)
		return ENOENT;

	/* The element's. */
	status = canvas_computed_style(realm, context->element, style);
	if (status != 0)
		return status;

	/* Succeeded: the style is read. */
	return 0;
}

/*
 * Reads the element's computed style into *style (large: the caller keeps
 * it on the heap).  Returns ENOENT when the element has none (it is not in
 * the document, or the window is a top one without a host or a retired one),
 * or ENOMEM.
 */
static int
canvas_computed_style(
	struct vm_realm *realm,
	struct dom_element *element,
	struct css_style *style)
{
	struct bind_window *window;
	int error;

	/* An element of the window's document; a frame's window without a host computes it from its own cascade. */
	window = bind_window_of(realm);
	if (element->node.document != window->document)
		return ENOENT;
	if (window->host.computed_style == NULL) {
		if (!window->owned || window->context_depth == 0 || window->detached)
			return ENOENT;
		error = bind_style_context_compute(window, element, style);
		if (error != 0)
			return error == ENOMEM ? ENOMEM : ENOENT;
		return 0;
	}

	/* The host's. */
	error = window->host.computed_style(window->host.context, element, style);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : ENOENT;
	return 0;
}

/*
 * Gives the upload of an <img>'s vector picture: at the size the element's
 * width and height attributes ask, else at the picture's own, drawn again in
 * *drawn when that is not the size it was drawn at.  A picture with no size
 * that the element gives none, an empty one, one too large and one that
 * cannot be drawn leave *ready 0; *flags says when it was the size that was
 * missing or too large.  0, or an errno value.
 */
static int
canvas_upload_vector(
	struct bind_window *window,
	struct dom_element *element,
	const struct img_bitmap *picture,
	struct img_bitmap *drawn,
	const struct img_bitmap **bitmap,
	unsigned *flags,
	int *width,
	int *height,
	int *ready)
{
	uint64_t pixels;
	int attribute_width;
	int attribute_height;
	int target_width;
	int target_height;
	int sizeless;
	int same;
	int error;

	/* What the attributes ask, -1 for one that is absent or gives no number. */
	attribute_width = canvas_dimension(element, "width", -1);
	attribute_height = canvas_dimension(element, "height", -1);

	/* A picture with only a ratio, or not even that, has a size only when the element gives it one. */
	sizeless = 0;
	if (picture->view_ratio > 0.0f ||
	    picture->no_ratio ||
	    picture->missing_sides != 0)
		sizeless = 1;
	if (sizeless && attribute_width < 0 && attribute_height < 0) {
		*flags |= BIND_PICTURE_SIZELESS;
		return 0;
	}

	/* The picture's own size; what it lacks is the default object size, a canvas's default too. */
	target_width = picture->width;
	target_height = picture->height;
	if (picture->has_natural) {
		target_width = picture->natural_width;
		target_height = picture->natural_height;
	} else if (sizeless) {
		target_width = CANVAS_DEFAULT_WIDTH;
		target_height = CANVAS_DEFAULT_HEIGHT;
	}

	/* An attribute comes before the picture's own side. */
	if (attribute_width >= 0)
		target_width = attribute_width;
	if (attribute_height >= 0)
		target_height = attribute_height;

	/* An empty picture is not uploaded. */
	if (target_width == 0 || target_height == 0)
		return 0;

	/* Nor one of more pixels than are drawn: it is refused rather than made smaller. */
	pixels = (uint64_t)target_width * (uint64_t)target_height;
	if (pixels > CANVAS_UPLOAD_PIXELS_MAX) {
		*flags |= BIND_PICTURE_TOO_LARGE;
		return 0;
	}

	/* Nor one longer than any texture. */
	if (target_width > CANVAS_UPLOAD_SIDE_MAX || target_height > CANVAS_UPLOAD_SIDE_MAX)
		return 0;

	/* The picture itself serves at the size it was drawn at, and for a host that draws none again. */
	same = 0;
	if (target_width == picture->width && target_height == picture->height)
		same = 1;
	if (same || window->host.element_vector_draw == NULL) {
		*bitmap = picture;
		*width = picture->width;
		*height = picture->height;
		*ready = 1;
		return 0;
	}

	/* Draws the vector again at the size; without memory it is too large, else it is not there. */
	error = window->host.element_vector_draw(window->host.context, element, target_width, target_height, drawn);
	if (error == ENOMEM) {
		*flags |= BIND_PICTURE_TOO_LARGE;
		return 0;
	}
	if (error != 0)
		return 0;
	*bitmap = drawn;
	*width = drawn->width;
	*height = drawn->height;
	*ready = 1;

	/* Succeeded: the picture at the size. */
	return 0;
}

/*
 * Reads a canvas's width or height attribute as the HTML rules for a
 * non-negative integer do: white space, an optional sign, digits; the
 * fallback for an absent, unparsable, negative or too large value.
 */
static int
canvas_dimension(
	const struct dom_element *element,
	const char *name,
	int fallback)
{
	const struct vm_string *text;
	size_t index;
	uint16_t unit;
	int negative;
	int64_t value;
	int digits;

	/* An absent attribute. */
	text = dom_attribute_ascii(element, name);
	if (text == NULL)
		return fallback;

	/* Leading white space, then a sign. */
	index = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
			break;
		index++;
	}
	negative = 0;
	if (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit == '-' || unit == '+') {
			negative = unit == '-';
			index++;
		}
	}

	/* The digits; the number ends at anything else. */
	value = 0;
	digits = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit < '0' || unit > '9')
			break;
		value = value * 10 + (int64_t)(unit - '0');
		digits++;
		if (value > 2147483647)
			return fallback;
		index++;
	}

	/* No digits, or below zero (but -0): the fallback. */
	if (digits == 0)
		return fallback;
	if (negative && value != 0)
		return fallback;
	return (int)value;
}

/* The side of an OffscreenCanvas as the picture's, which holds no more than an int. */
static int
canvas_offscreen_side(
	uint64_t size)
{
	/* A side too large for an int is kept at the largest, which has no pixels either way. */
	if (size > (uint64_t)INT_MAX)
		return INT_MAX;

	/* Succeeded: the side. */
	return (int)size;
}

/*
 * Makes the context's picture the size the canvas's attributes (or an
 * OffscreenCanvas's sizes) give now, clearing it when they differ from the
 * size it has (or always with force, for a size that was set to the same
 * number).  *note says what the page must be told.
 */
static void
canvas_sync_size(
	struct canvas_context *context,
	int force,
	int *note)
{
	int width;
	int height;

	/* The canvas's size against the picture's. */
	*note = CANVAS_NOTE_NONE;
	if (context->element != NULL) {
		width = canvas_dimension(context->element, "width", CANVAS_DEFAULT_WIDTH);
		height = canvas_dimension(context->element, "height", CANVAS_DEFAULT_HEIGHT);
	} else {
		width = canvas_offscreen_side(context->offscreen->width);
		height = canvas_offscreen_side(context->offscreen->height);
	}
	if (!force && width == context->surface.width && height == context->surface.height)
		return;

	/* Another size starts the picture again. */
	*note = canvas_surface_reset(&context->surface, width, height);
}

/* Tells the page its canvas element changed (an OffscreenCanvas's picture is shown nowhere): laid out again for a bitmap that came, went or changed size, painted again otherwise. */
static void
canvas_notify(
	struct vm_realm *realm,
	struct canvas_context *context,
	int note)
{
	struct bind_window *window;
	size_t bytes;

	/* The pictures may have changed, whether or not the page is told: the heap counts them as they are now. */
	bytes = canvas_surface_bytes(&context->surface);
	bind_external_tell(realm->heap, &context->told, bytes);

	/* Nothing changed, or nobody to tell; an OffscreenCanvas's placeholder is told at the next rendering update. */
	if (note != CANVAS_NOTE_NONE && context->offscreen != NULL)
		bind_canvas_placeholder_note(realm, context->offscreen);
	if (note == CANVAS_NOTE_NONE || context->element == NULL)
		return;
	window = bind_window_of(realm);
	if (window->host.canvas_changed == NULL)
		return;

	/* The host's own note. */
	window->host.canvas_changed(window->host.context, context->element, note == CANVAS_NOTE_LAYOUT);
}

/*
 * Reads an argument the prelude already made a whole number of: as 64 bits
 * (those of a 32-bit value fit).
 */
static int
canvas_integer_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	int64_t *value)
{
	double number;
	int status;

	/* The number; one that is not finite or too large is 0. */
	status = vm_to_number(realm, js_argument(args, count, index), &number);
	if (status != 0)
		return status;
	*value = 0;
	if (number > -9007199254740992.0 && number < 9007199254740992.0)
		*value = (int64_t)number;
	return 0;
}

/* The names of the words a context's textAlign, textBaseline and direction take, in the order of the state's numbers. */
static const char *const canvas_align_names[] = { "start", "end", "left", "right", "center", NULL };
static const char *const canvas_baseline_names[] = { "alphabetic", "top", "hanging", "middle", "ideographic", "bottom", NULL };
static const char *const canvas_direction_names[] = { "ltr", "rtl", "inherit", NULL };
static const char *const canvas_kerning_names[] = { "auto", "normal", "none", NULL };
static const char *const canvas_caps_names[] = { "normal", "small-caps", "all-small-caps", "petite-caps", "all-petite-caps", "unicase", "titling-caps", NULL };
static const char *const canvas_rendering_names[] = { "auto", "optimizeSpeed", "optimizeLegibility", "geometricPrecision", NULL };

/* The characters each word of canvas_caps_names draws as small capitals (titling capitals are the face's own). */
static const unsigned canvas_caps_bits[] = {
	0U, TEXT_CAPS_LOWER, TEXT_CAPS_LOWER | TEXT_CAPS_OTHER, TEXT_CAPS_LOWER, TEXT_CAPS_LOWER | TEXT_CAPS_OTHER, TEXT_CAPS_OTHER, 0U
};

/* Reports the font as the text it was set from, normalized (font). */
static int
canvas_font_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct vm_string *string;
	int note;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The context's font, after its attributes' size is the picture's. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	string = vm_string_from_utf8(realm->heap, context->surface.state.font.text, strlen(context->surface.state.font.text));
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);
	return 0;
}

/*
 * Sets the font from a font shorthand; text that is not one changes
 * nothing.  An em is the canvas's own font size (10 pixels when it has no
 * style) and a rem the document's default.
 */
static int
canvas_font_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct css_canvas_font *parsed;
	struct css_style *style;
	struct wb_units units;
	float relative;
	size_t index;
	int note;
	int status;

	/* The context, and the value as units. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the 'font' property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}
	wb_units_init(&units);
	status = canvas_argument_units(realm, args, count, 0, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* What an em stands for: the canvas's computed font size, when it has one. */
	relative = 10.0f;
	style = malloc(sizeof(*style));
	if (style == NULL) {
		wb_units_release(&units);
		return ENOMEM;
	}
	status = canvas_context_style(realm, context, style);
	if (status == 0)
		relative = style->font_size / (style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f);
	free(style);

	/* The font; text that is not one changes nothing. */
	parsed = malloc(sizeof(*parsed));
	if (parsed == NULL) {
		wb_units_release(&units);
		return ENOMEM;
	}
	status = css_canvas_font(units.data, units.length, relative, 16.0f, parsed);
	wb_units_release(&units);
	if (status != 0) {
		free(parsed);
		return status == ENOMEM ? ENOMEM : 0;
	}

	/* A canvas whose attributes changed starts again first, so the new font is the new picture's. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* The font of the state. */
	context->surface.state.font_caps = 0;
	context->surface.state.font.size = parsed->size;
	context->surface.state.font.weight = parsed->weight;
	context->surface.state.font.italic = parsed->italic;
	context->surface.state.font.monospace = parsed->monospace;
	context->surface.state.font.small_caps = parsed->small_caps;
	context->surface.state.font.family_count = parsed->family_count;
	context->surface.state.font.family_generics = parsed->family_generics;
	for (index = 0; index < CANVAS_FAMILIES_MAX; index++) {
		context->surface.state.font.family_length[index] = parsed->family_length[index];
		memcpy(context->surface.state.font.family[index], parsed->family[index], sizeof(context->surface.state.font.family[index]));
	}
	memcpy(context->surface.state.font.text, parsed->text, sizeof(context->surface.state.font.text));
	free(parsed);
	return 0;
}

/* Reports the text alignment (textAlign). */
static int
canvas_text_align_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_ALIGN, result);
}

/* Sets the text alignment; a word that is not one changes nothing (textAlign). */
static int
canvas_text_align_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_ALIGN);
}

/* Reports the text baseline (textBaseline). */
static int
canvas_text_baseline_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_BASELINE, result);
}

/* Sets the text baseline; a word that is not one changes nothing (textBaseline). */
static int
canvas_text_baseline_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_BASELINE);
}

/* Reports the text direction (direction). */
static int
canvas_direction_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_DIRECTION, result);
}

/* Sets the text direction; a word that is not one changes nothing (direction). */
static int
canvas_direction_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_DIRECTION);
}

/* Reports the text rendering hint (textRendering). */
static int
canvas_text_rendering_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_RENDERING, result);
}

/* Sets the text rendering hint; a word that is not one changes nothing (textRendering). */
static int
canvas_text_rendering_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_RENDERING);
}

/* Reports the kerning of the text (fontKerning). */
static int
canvas_font_kerning_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_KERNING, result);
}

/* Sets the kerning of the text; a word that is not one changes nothing (fontKerning). */
static int
canvas_font_kerning_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_KERNING);
}

/* Reports which letters of the text are drawn as small capitals (fontVariantCaps). */
static int
canvas_font_caps_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_word_get(realm, this_value, CANVAS_WORD_CAPS, result);
}

/* Sets which letters are drawn as small capitals; a word that is not one changes nothing (fontVariantCaps). */
static int
canvas_font_caps_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_word_set(realm, this_value, args, count, CANVAS_WORD_CAPS);
}

/* Reports the space after each letter (letterSpacing). */
static int
canvas_letter_spacing_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_spacing_get(realm, this_value, 0, result);
}

/* Sets the space after each letter; text that is not a length changes nothing (letterSpacing). */
static int
canvas_letter_spacing_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_spacing_set(realm, this_value, args, count, 0);
}

/* Reports the space added after each space (wordSpacing). */
static int
canvas_word_spacing_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	return canvas_spacing_get(realm, this_value, 1, result);
}

/* Sets the space added after each space; text that is not a length changes nothing (wordSpacing). */
static int
canvas_word_spacing_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	*result = VM_VALUE_UNDEFINED;
	return canvas_spacing_set(realm, this_value, args, count, 1);
}

/* Reports letterSpacing, or wordSpacing when word is set, as its number and unit. */
static int
canvas_spacing_get(
	struct vm_realm *realm,
	vm_value this_value,
	int word,
	vm_value *result)
{
	struct canvas_context *context;
	const struct canvas_spacing *spacing;
	char text[64];
	int note;
	int status;

	/* The spacing, after the size is synced (a reset puts it back). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	spacing = &context->surface.state.font.letter;
	if (word)
		spacing = &context->surface.state.font.word;

	/* Its text. */
	snprintf(text, sizeof(text), "%.6g%s", (double)spacing->value, css_canvas_unit_name(spacing->unit));
	status = bind_string(realm, text, result);
	return status;
}

/* Sets letterSpacing, or wordSpacing when word is set, from a value converted to a string; one that is not a length changes nothing. */
static int
canvas_spacing_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int word)
{
	struct canvas_context *context;
	struct canvas_spacing *spacing;
	struct css_canvas_length parsed;
	struct wb_units units;
	int note;
	int status;

	/* The context, and the value as units. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}
	wb_units_init(&units);
	status = canvas_argument_units(realm, args, count, 0, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* The length; text that is not one changes nothing. */
	status = css_canvas_length(units.data, units.length, &parsed);
	wb_units_release(&units);
	if (status != 0)
		return status == ENOMEM ? ENOMEM : 0;

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	spacing = &context->surface.state.font.letter;
	if (word)
		spacing = &context->surface.state.font.word;
	spacing->value = parsed.value;
	spacing->unit = parsed.unit;
	return 0;
}

/* Reports one of the state's words as its name. */
static int
canvas_word_get(
	struct vm_realm *realm,
	vm_value this_value,
	enum canvas_word_kind kind,
	vm_value *result)
{
	struct canvas_context *context;
	const char *const *names;
	int value;
	int note;
	int status;

	/* The word's value, after the size is synced (a reset puts the words back). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	names = canvas_align_names;
	value = context->surface.state.align;
	if (kind == CANVAS_WORD_BASELINE) {
		names = canvas_baseline_names;
		value = context->surface.state.baseline;
	} else if (kind == CANVAS_WORD_DIRECTION) {
		names = canvas_direction_names;
		value = context->surface.state.direction;
	} else if (kind == CANVAS_WORD_RENDERING) {
		names = canvas_rendering_names;
		value = context->surface.state.text_rendering;
	} else if (kind == CANVAS_WORD_KERNING) {
		names = canvas_kerning_names;
		value = context->surface.state.font_kerning;
	} else if (kind == CANVAS_WORD_CAPS) {
		names = canvas_caps_names;
		value = context->surface.state.font_caps;
	}

	/* Its name. */
	status = bind_string(realm, names[value], result);
	return status;
}

/* Sets one of the state's words from a value converted to a string; one that names none of the words changes nothing. */
static int
canvas_word_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum canvas_word_kind kind)
{
	struct canvas_context *context;
	struct vm_string *string;
	const char *const *names;
	int index;
	int note;
	int status;

	/* The context, and the value as a string. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* The words of the kind. */
	names = canvas_align_names;
	if (kind == CANVAS_WORD_BASELINE)
		names = canvas_baseline_names;
	else if (kind == CANVAS_WORD_DIRECTION)
		names = canvas_direction_names;
	else if (kind == CANVAS_WORD_RENDERING)
		names = canvas_rendering_names;
	else if (kind == CANVAS_WORD_KERNING)
		names = canvas_kerning_names;
	else if (kind == CANVAS_WORD_CAPS)
		names = canvas_caps_names;
	for (index = 0; names[index] != NULL; index++) {
		if (vm_string_equal_ascii(string, names[index]))
			break;
	}
	if (names[index] == NULL)
		return 0;

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	if (kind == CANVAS_WORD_ALIGN)
		context->surface.state.align = index;
	else if (kind == CANVAS_WORD_BASELINE)
		context->surface.state.baseline = index;
	else if (kind == CANVAS_WORD_DIRECTION)
		context->surface.state.direction = index;
	else if (kind == CANVAS_WORD_KERNING)
		context->surface.state.font_kerning = index;
	else if (kind == CANVAS_WORD_CAPS)
		context->surface.state.font_caps = index;
	else
		context->surface.state.text_rendering = index;
	return 0;
}

/*
 * Draws a picture onto the canvas (drawImage): drawImage(image, dx, dy),
 * drawImage(image, dx, dy, dw, dh) or drawImage(image, sx, sy, sw, sh,
 * dx, dy, dw, dh).  The image is an <img>, a <video>, a <canvas>, an
 * OffscreenCanvas or an ImageBitmap.  A picture of another origin makes the
 * canvas unreadable.
 */
static int
canvas_draw_image_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_picture_source source;
	const struct img_bitmap *bitmap;
	char message[200];
	double numbers[8];
	double scale;
	unsigned index;
	unsigned flags;
	int natural_width;
	int natural_height;
	int known;
	int skip;
	int note;
	int resize_note;
	int status;

	/* The context, and the number of arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 3U) {
		snprintf(message, sizeof(message), "Failed to execute 'drawImage' on 'CanvasRenderingContext2D': 3 arguments required, but only %u present.", count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	if (count != 3U && count != 5U && count != 9U) {
		snprintf(message, sizeof(message), "Failed to execute 'drawImage' on 'CanvasRenderingContext2D': Valid arities are: [3, 5, 9], but %u arguments provided.", count);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* The image: an element of a kind that has a picture, or an OffscreenCanvas. */
	known = canvas_picture_source_of(args[0], &source);
	if (!known) {
		status = vm_throw_type_error(realm, "Failed to execute 'drawImage' on 'CanvasRenderingContext2D': The provided value is not of type '(CSSImageValue or HTMLCanvasElement or HTMLImageElement or HTMLVideoElement or ImageBitmap or OffscreenCanvas or SVGImageElement or VideoFrame)'.");
		return status;
	}

	/* The numbers, all converted before any is used. */
	for (index = 1; index < count; index++) {
		status = vm_to_number(realm, args[index], &numbers[index - 1U]);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &resize_note);
	canvas_notify(realm, context, resize_note);

	/* The picture; one not to be drawn (not loaded yet, or a video) ends the call without drawing. */
	status = canvas_draw_source(realm, &source, "'drawImage' on 'CanvasRenderingContext2D'", &bitmap, &flags, &skip);
	if (status != 0)
		return status;
	if (skip) {
		canvas_draw_undrawn(realm, context, &source, numbers, count - 1U);
		return 0;
	}

	/* Zero-sized sources (such as SVG images with a zero dimension) draw nothing and do not taint. */
	natural_width = img_natural_width(bitmap);
	natural_height = img_natural_height(bitmap);
	if (natural_width <= 0 || natural_height <= 0)
		return 0;

	/* The rectangles: the whole picture at (dx, dy), at a size, or a part of it. */
	if (count == 3U) {
		numbers[2] = (double)natural_width;
		numbers[3] = (double)natural_height;
		numbers[4] = numbers[0];
		numbers[5] = numbers[1];
		numbers[6] = numbers[2];
		numbers[7] = numbers[3];
		numbers[0] = 0.0;
		numbers[1] = 0.0;
	} else if (count == 5U) {
		numbers[4] = numbers[0];
		numbers[5] = numbers[1];
		numbers[6] = numbers[2];
		numbers[7] = numbers[3];
		numbers[0] = 0.0;
		numbers[1] = 0.0;
		numbers[2] = (double)natural_width;
		numbers[3] = (double)natural_height;
	}

	/* A value that is not a number, or an empty source rectangle, draws nothing. */
	for (index = 0; index < 8U; index++) {
		if (!isfinite(numbers[index]))
			return 0;
	}
	if (numbers[2] == 0.0 || numbers[3] == 0.0)
		return 0;

	/* Scales natural source coordinates to the rasterized bitmap when a vector image was capped. */
	if (bitmap->has_natural) {
		if (bitmap->width != natural_width) {
			scale = (double)bitmap->width / (double)natural_width;
			numbers[0] *= scale;
			numbers[2] *= scale;
		}
		if (bitmap->height != natural_height) {
			scale = (double)bitmap->height / (double)natural_height;
			numbers[1] *= scale;
			numbers[3] *= scale;
		}
	}

	/* A picture of another origin makes the canvas unreadable. */
	if ((flags & BIND_PICTURE_TAINTED) != 0U)
		context->surface.origin_clean = 0;

	/* The drawing. */
	note = CANVAS_NOTE_NONE;
	canvas_draw_image(&context->surface, bitmap, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], numbers[5], numbers[6], numbers[7], &note);
	canvas_notify(realm, context, note);
	return 0;
}

/*
 * Finds the picture WebGL uploads from an element or an OffscreenCanvas, as
 * bind_canvas_picture does, but one that is not there (an image not loaded or
 * broken or with a side of zero, a video with no frame or one only a layer
 * shows, a canvas without area or transferred) gives *ready 0 and throws
 * nothing.  *bitmap NULL with *ready nonzero is a canvas with nothing drawn on
 * it, which is transparent at its size.  *flags says whether the picture is of
 * another origin, also for one that is not ready.  A failure to make a
 * canvas's pixels is reported.
 */
int
bind_canvas_upload_picture(
	struct vm_realm *realm,
	vm_value value,
	struct img_bitmap *drawn,
	const struct img_bitmap **bitmap,
	unsigned *flags,
	int *width,
	int *height,
	int *ready)
{
	struct canvas_picture_source source;
	const struct img_bitmap *picture;
	struct bind_window *window;
	struct dom_element *element;
	int known;
	int skip;
	int media;
	int image;
	int status;

	/* Nothing yet. */
	*bitmap = NULL;
	*flags = 0;
	*width = 0;
	*height = 0;
	*ready = 0;

	/* The source; an ImageBitmap is its own picture and is not looked for here. */
	known = canvas_picture_source_of(value, &source);
	if (!known || source.image != NULL)
		return 0;
	element = source.element;

	/* A canvas with no area, or one that was transferred, has no picture and is not drawn. */
	if (source.offscreen != NULL) {
		if (source.offscreen->detached || source.offscreen->width == 0U || source.offscreen->height == 0U)
			return 0;
		*width = canvas_offscreen_side(source.offscreen->width);
		*height = canvas_offscreen_side(source.offscreen->height);
	} else if (element->tag == DOM_TAG_CANVAS) {
		*width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
		*height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
		if (*width == 0 || *height == 0)
			return 0;
	}

	/* An image's or a video's picture is the host's, at its own size; one that is not there is told apart from a broken one. */
	media = source.offscreen == NULL && element->tag != DOM_TAG_CANVAS;
	if (media) {
		window = bind_window_of(realm);
		if (window->host.element_bitmap == NULL)
			return 0;
		picture = window->host.element_bitmap(window->host.context, element, flags);
		if ((*flags & BIND_PICTURE_BROKEN) != 0U || picture == NULL)
			return 0;
		if (picture->pixels == NULL || picture->width <= 0 || picture->height <= 0)
			return 0;
		if (picture->has_natural && (picture->natural_width == 0 || picture->natural_height == 0))
			return 0;

		/* An <img>'s vector picture is uploaded at the size its attributes and its own size give. */
		image = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG);
		if (image && picture->vector) {
			status = canvas_upload_vector(window, element, picture, drawn, bitmap, flags, width, height, ready);
			return status;
		}
		*bitmap = picture;
		*width = picture->width;
		*height = picture->height;
		*ready = 1;
		return 0;
	}

	/* A canvas's picture, as drawImage finds it; a renderer's or a placeholder's picture has a size of its own. */
	status = canvas_draw_source(realm, &source, "'texImage2D' on 'WebGLRenderingContext'", bitmap, flags, &skip);
	if (status != 0)
		return status;
	if (skip)
		*bitmap = NULL;
	if (*bitmap != NULL) {
		if ((*bitmap)->pixels == NULL)
			return 0;
		*width = (*bitmap)->width;
		*height = (*bitmap)->height;
	}

	/* Succeeded: the picture is ready. */
	*ready = 1;
	return 0;
}

/*
 * Finds the picture source a script value stands for: an <img>, <video> or
 * <canvas> element, an <image> of an svg, an OffscreenCanvas or an
 * ImageBitmap.  Returns nonzero when it is one.
 */
static int
canvas_picture_source_of(
	vm_value value,
	struct canvas_picture_source *source)
{
	struct dom_node *node;
	struct dom_element *element;

	/* An OffscreenCanvas, or an ImageBitmap. */
	source->element = NULL;
	source->image = NULL;
	source->offscreen = bind_canvas_offscreen_of(value);
	if (source->offscreen != NULL)
		return 1;
	source->image = bind_image_bitmap_of(value);
	if (source->image != NULL)
		return 1;

	/* An <image> of an svg, or an HTML element of one of the three kinds. */
	node = bind_node_of(value);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	if (dom_element_is(node, DOM_NS_SVG, DOM_TAG_IMAGE)) {
		source->element = element;
		return 1;
	}
	if (element->ns != DOM_NS_HTML || (element->tag != DOM_TAG_IMG && element->tag != DOM_TAG_CANVAS && element->tag != DOM_TAG_VIDEO))
		return 0;

	/* Succeeded: the element. */
	source->element = element;
	return 1;
}

/*
 * Takes drawImage of a canvas nothing was drawn on as a drawing of nothing,
 * which the compositing modes that change every pixel of the clip clear by;
 * a picture not there yet draws nothing at all.  numbers are the call's
 * (count of them, after the picture): all numbers, and the destination's size
 * not zero.
 */
static void
canvas_draw_undrawn(
	struct vm_realm *realm,
	struct canvas_context *context,
	const struct canvas_picture_source *source,
	const double *numbers,
	unsigned count)
{
	unsigned index;
	int canvas;
	int note;

	/* A canvas, on screen or off it. */
	canvas = source->offscreen != NULL || (source->element != NULL && source->element->tag == DOM_TAG_CANVAS);
	if (!canvas)
		return;

	/* The call's numbers make a drawing. */
	for (index = 0; index < count; index++) {
		if (!isfinite(numbers[index]))
			return;
	}
	if (count == 4U && (numbers[2] == 0.0 || numbers[3] == 0.0))
		return;
	if (count == 8U && (numbers[2] == 0.0 || numbers[3] == 0.0 || numbers[6] == 0.0 || numbers[7] == 0.0))
		return;

	/* Nothing drawn, by the compositing. */
	canvas_draw_nothing(&context->surface, &note);
	canvas_notify(realm, context, note);
}

/*
 * Finds the picture a source gives drawImage: its bitmap, whether it is of
 * another origin (*flags), and whether the call ends without drawing
 * (*skip: the picture is not there yet, or a video has no frame yet).
 * Throws InvalidStateError for an image that failed to load, for a canvas
 * with no area and for a closed ImageBitmap, naming the call in its message.
 */
static int
canvas_draw_source(
	struct vm_realm *realm,
	const struct canvas_picture_source *source,
	const char *call,
	const struct img_bitmap **bitmap,
	unsigned *flags,
	int *skip)
{
	struct bind_window *window;
	struct dom_element *element;
	struct canvas_context *from;
	struct canvas_renderer *renderer;
	struct canvas_placeholder *placeholder;
	struct bind_webgl *webgl;
	char message[200];
	size_t pictures;
	int width;
	int height;
	int clean;
	int status;

	/* Nothing yet. */
	*bitmap = NULL;
	*flags = 0;
	*skip = 1;
	window = bind_window_of(realm);

	/* An OffscreenCanvas's picture is its context's. */
	if (source->offscreen != NULL) {
		status = canvas_draw_offscreen(realm, source->offscreen, call, bitmap, flags, skip);
		if (status != 0)
			return status;
		return 0;
	}

	/* An ImageBitmap holds its picture until it is closed. */
	if (source->image != NULL) {
		if (source->image->detached) {
			snprintf(message, sizeof(message), "Failed to execute %s: The image source is detached.", call);
			status = bind_throw_dom(realm, "InvalidStateError", message);
			return status;
		}
		if (!source->image->origin_clean)
			*flags |= BIND_PICTURE_TAINTED;
		*bitmap = &source->image->bitmap;
		*skip = 0;
		return 0;
	}

	/* An <img>, an <image> or a <video>: the host's decoded picture, or the frame the video holds (none while it has not one). */
	element = source->element;
	if (element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_IMAGE || element->tag == DOM_TAG_VIDEO) {
		if (window->host.element_bitmap == NULL)
			return 0;
		*bitmap = window->host.element_bitmap(window->host.context, element, flags);
		if ((*flags & BIND_PICTURE_BROKEN) != 0U) {
			*bitmap = NULL;
			snprintf(message, sizeof(message), "Failed to execute %s: The HTMLImageElement provided is in the 'broken' state.", call);
			status = bind_throw_dom(realm, "InvalidStateError", message);
			return status;
		}
		if (*bitmap == NULL)
			return 0;
		if ((*bitmap)->pixels == NULL || (*bitmap)->width <= 0 || (*bitmap)->height <= 0) {
			*bitmap = NULL;
			return 0;
		}
		*skip = 0;
		return 0;
	}

	/* A <canvas>: the picture its context has drawn, at the size its attributes give. */
	width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
	height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
	if (width == 0 || height == 0) {
		snprintf(message, sizeof(message), "Failed to execute %s: The image argument is a canvas element with a width or height of 0.", call);
		status = bind_throw_dom(realm, "InvalidStateError", message);
		return status;
	}
	if (element->canvas_context == NULL)
		return 0;

	/* A bitmaprenderer's picture is drawn at its own size. */
	renderer = bind_canvas_renderer_of(element->canvas_context);
	if (renderer != NULL) {
		*bitmap = bind_canvas_renderer_picture(renderer, &clean);
		if (!clean)
			*flags |= BIND_PICTURE_TAINTED;
		if (*bitmap != NULL)
			*skip = 0;
		return 0;
	}
	/* So is a placeholder's last picture. */
	placeholder = bind_canvas_placeholder_of(element->canvas_context);
	if (placeholder != NULL) {
		*bitmap = bind_canvas_placeholder_picture(placeholder, &clean);
		if (!clean)
			*flags |= BIND_PICTURE_TAINTED;
		if (*bitmap != NULL)
			*skip = 0;
		return 0;
	}

	/* A WebGL context's is its drawing buffer, read back; it holds nothing of another origin. */
	webgl = bind_webgl_of(element->canvas_context);
	if (webgl != NULL) {
		*bitmap = bind_webgl_picture(realm, webgl);
		if (*bitmap != NULL)
			*skip = 0;
		return 0;
	}
	from = canvas_context_2d(element->canvas_context);
	if (!from->surface.origin_clean)
		*flags |= BIND_PICTURE_TAINTED;

	/* A record is drawn into pixels, which the drawing reads; without the memory for them the call fails. */
	status = canvas_settle(&from->surface);
	pictures = canvas_surface_bytes(&from->surface);
	bind_external_tell(realm->heap, &from->told, pictures);
	if (status != 0)
		return status;
	*bitmap = bind_canvas_bitmap(element);
	if (*bitmap == NULL)
		return 0;
	*skip = 0;
	return 0;
}

/*
 * Finds the picture an OffscreenCanvas gives drawImage, as canvas_draw_source
 * says.  A canvas that was transferred or has no area throws
 * InvalidStateError; one without a context has no picture.
 */
static int
canvas_draw_offscreen(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	const char *call,
	const struct img_bitmap **bitmap,
	unsigned *flags,
	int *skip)
{
	struct canvas_context *from;
	struct canvas_renderer *renderer;
	struct bind_webgl *webgl;
	const struct img_bitmap *picture;
	char message[200];
	size_t pictures;
	int drawn;
	int clean;
	int status;

	/* A canvas with no area, or one that was transferred, is no source. */
	if (offscreen->detached || offscreen->width == 0U || offscreen->height == 0U) {
		snprintf(message, sizeof(message), "Failed to execute %s: The image argument is an OffscreenCanvas that was transferred or has a width or height of 0.", call);
		status = bind_throw_dom(realm, "InvalidStateError", message);
		return status;
	}
	if (offscreen->context == NULL)
		return 0;

	/* A bitmaprenderer's picture is drawn at its own size. */
	renderer = bind_canvas_renderer_of(offscreen->context);
	if (renderer != NULL) {
		*bitmap = bind_canvas_renderer_picture(renderer, &clean);
		if (!clean)
			*flags |= BIND_PICTURE_TAINTED;
		if (*bitmap != NULL)
			*skip = 0;
		return 0;
	}

	/* A WebGL context's is its drawing buffer, read back; it holds nothing of another origin. */
	webgl = bind_webgl_of(offscreen->context);
	if (webgl != NULL) {
		*bitmap = bind_webgl_picture(realm, webgl);
		if (*bitmap != NULL)
			*skip = 0;
		return 0;
	}
	from = canvas_context_2d(offscreen->context);
	if (!from->surface.origin_clean)
		*flags |= BIND_PICTURE_TAINTED;

	/* A record is drawn into pixels, which the drawing reads; without the memory for them the call fails. */
	status = canvas_settle(&from->surface);
	pictures = canvas_surface_bytes(&from->surface);
	bind_external_tell(realm->heap, &from->told, pictures);
	if (status != 0)
		return status;
	picture = &from->surface.bitmap;
	drawn = img_bitmap_drawn(picture);
	if (!drawn || picture->width != canvas_offscreen_side(offscreen->width) || picture->height != canvas_offscreen_side(offscreen->height))
		return 0;

	/* Succeeded: the picture. */
	*bitmap = picture;
	*skip = 0;
	return 0;
}

/*
 * Makes a gradient or a pattern for a context: its cell and the object the
 * script holds, the pattern's picture and the gradient's stops still to be
 * given.
 */
static int
canvas_source_make(
	struct vm_realm *realm,
	enum canvas_source_kind kind,
	struct canvas_source_cell **made)
{
	struct bind_window *window;
	struct canvas_source_cell *cell;
	struct vm_object *object;

	/* The cell, and the object of the interface it belongs to. */
	window = bind_window_of(realm);
#if VM_HEAP_NEW
	cell = (struct canvas_source_cell *)(void *)vm_native_new(realm->heap, &canvas_source_class, sizeof(*cell));
#else
	cell = vm_heap_alloc(realm->heap, &canvas_source_type, sizeof(*cell));
#endif
	if (cell == NULL)
		return ENOMEM;
	canvas_source_init(&cell->source, kind);
	cell->source.handle = cell;
	cell->told = 0;
	object = vm_object_create(realm->heap, window->prototypes[kind == CANVAS_SOURCE_PATTERN ? BIND_CANVAS_PATTERN : BIND_CANVAS_GRADIENT]);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(cell);
	cell->object = object;
	vm_heap_barrier(realm->heap, &cell->cell, object);
	*made = cell;
	return 0;
}

/* Finds the gradient or pattern a script value stands for; NULL for any other value. */
static struct canvas_source_cell *
canvas_source_cell_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;

	if (!vm_value_is_object(value))
		return NULL;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM || !vm_value_is_cell(object->internal))
		return NULL;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_source_class.cell)
		return NULL;
#else
	if (cell->type != &canvas_source_type)
		return NULL;
#endif
	return (struct canvas_source_cell *)cell;
}

/*
 * Makes a gradient (createLinearGradient, createRadialGradient,
 * createConicGradient): the numbers are all converted, then each must be
 * finite, and a radius must not be negative.
 */
static int
canvas_create_gradient(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum canvas_source_kind kind,
	const char *name,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_source_cell *made;
	char message[200];
	double n[6];
	unsigned required;
	unsigned index;
	int status;

	/* The context, and the numbers. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	required = kind == CANVAS_SOURCE_LINEAR ? 4U : kind == CANVAS_SOURCE_RADIAL ? 6U : 3U;
	if (count < required) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'CanvasRenderingContext2D': %u arguments required, but only %u present.", name, required, count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	for (index = 0; index < required; index++) {
		status = vm_to_number(realm, args[index], &n[index]);
		if (status != 0)
			return status;
	}
	for (index = 0; index < required; index++) {
		if (!isfinite(n[index])) {
			snprintf(message, sizeof(message), "Failed to execute '%s' on 'CanvasRenderingContext2D': The provided double value is non-finite.", name);
			status = vm_throw_type_error(realm, message);
			return status;
		}
	}
	if (kind == CANVAS_SOURCE_RADIAL && (n[2] < 0.0 || n[5] < 0.0)) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'CanvasRenderingContext2D': The radius provided (%g) is negative.", name, n[2] < 0.0 ? n[2] : n[5]);
		status = bind_throw_dom(realm, "IndexSizeError", message);
		return status;
	}

	/* The gradient, with its geometry. */
	status = canvas_source_make(realm, kind, &made);
	if (status != 0)
		return status;
	if (kind == CANVAS_SOURCE_LINEAR) {
		made->source.x0 = n[0];
		made->source.y0 = n[1];
		made->source.x1 = n[2];
		made->source.y1 = n[3];
	} else if (kind == CANVAS_SOURCE_RADIAL) {
		made->source.x0 = n[0];
		made->source.y0 = n[1];
		made->source.r0 = n[2];
		made->source.x1 = n[3];
		made->source.y1 = n[4];
		made->source.r1 = n[5];
	} else {
		made->source.r0 = n[0];
		made->source.x0 = n[1];
		made->source.y0 = n[2];
	}
	*result = vm_value_cell(made->object);
	return 0;
}

/* Makes a linear gradient (createLinearGradient). */
static int
canvas_create_linear_gradient(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return canvas_create_gradient(realm, this_value, args, count, CANVAS_SOURCE_LINEAR, "createLinearGradient", result);
}

/* Makes a radial gradient (createRadialGradient). */
static int
canvas_create_radial_gradient(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return canvas_create_gradient(realm, this_value, args, count, CANVAS_SOURCE_RADIAL, "createRadialGradient", result);
}

/* Makes a conic gradient (createConicGradient). */
static int
canvas_create_conic_gradient(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	return canvas_create_gradient(realm, this_value, args, count, CANVAS_SOURCE_CONIC, "createConicGradient", result);
}

/*
 * Makes a pattern of a picture (createPattern): a copy of the picture an
 * <img>, a <video>, a <canvas>, an OffscreenCanvas or an ImageBitmap has now,
 * repeated as the second argument says.  A picture that is not there yet
 * gives null.
 */
static int
canvas_create_pattern(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct canvas_context *context;
	struct canvas_source_cell *made;
	struct canvas_picture_source source;
	struct vm_string *string;
	const struct img_bitmap *bitmap;
	char message[200];
	unsigned flags;
	int repeat_x;
	int repeat_y;
	int blank_width;
	int blank_height;
	int known;
	int skip;
	int status;
	int retry;
	size_t bytes;

	/* The context, and the two arguments. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 2U) {
		snprintf(message, sizeof(message), "Failed to execute 'createPattern' on 'CanvasRenderingContext2D': 2 arguments required, but only %u present.", count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	known = canvas_picture_source_of(args[0], &source);
	if (!known) {
		status = vm_throw_type_error(realm, "Failed to execute 'createPattern' on 'CanvasRenderingContext2D': The provided value is not of type '(CSSImageValue or HTMLCanvasElement or HTMLImageElement or HTMLVideoElement or ImageBitmap or OffscreenCanvas or SVGImageElement or VideoFrame)'.");
		return status;
	}

	/* The directions' text, converted before the picture is looked at: the empty string and null are both ways. */
	string = NULL;
	if (args[1] != VM_VALUE_NULL) {
		status = bind_to_string(realm, args[1], &string);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first, then the picture: an image not there yet gives null. */
	window = bind_window_of(realm);
	canvas_sync_size(context, 0, &skip);
	canvas_notify(realm, context, skip);
	*result = VM_VALUE_NULL;
	status = canvas_draw_source(realm, &source, "'createPattern' on 'CanvasRenderingContext2D'", &bitmap, &flags, &skip);
	if (status != 0)
		return status;
	if (skip && source.element != NULL && source.element->tag != DOM_TAG_CANVAS)
		return 0;

	/* The directions. */
	repeat_x = 1;
	repeat_y = 1;
	if (string != NULL) {
		if (vm_string_equal_ascii(string, "repeat-x")) {
			repeat_y = 0;
		} else if (vm_string_equal_ascii(string, "repeat-y")) {
			repeat_x = 0;
		} else if (vm_string_equal_ascii(string, "no-repeat")) {
			repeat_x = 0;
			repeat_y = 0;
		} else if (!vm_string_equal_ascii(string, "repeat") && !vm_string_equal_ascii(string, "")) {
			status = bind_throw_dom(realm, "SyntaxError", "Failed to execute 'createPattern' on 'CanvasRenderingContext2D': The provided type is not one of 'repeat', 'repeat-x', 'repeat-y', or 'no-repeat'.");
			return status;
		}
	}

	/* The pattern, with its own copy of the picture. */
	status = canvas_source_make(realm, CANVAS_SOURCE_PATTERN, &made);
	if (status != 0)
		return status;
	if (skip) {
		/* A canvas nothing was drawn on is a transparent picture of its size. */
		if (source.offscreen != NULL) {
			blank_width = canvas_offscreen_side(source.offscreen->width);
			blank_height = canvas_offscreen_side(source.offscreen->height);
		} else {
			blank_width = canvas_dimension(source.element, "width", CANVAS_DEFAULT_WIDTH);
			blank_height = canvas_dimension(source.element, "height", CANVAS_DEFAULT_HEIGHT);
		}
		status = canvas_source_set_blank(&made->source, blank_width, blank_height, repeat_x, repeat_y);
		retry = bind_reclaim_retry(window->host.canvas_reclaim, status);
		if (retry) {
			status = canvas_source_set_blank(&made->source, blank_width, blank_height, repeat_x, repeat_y);
			bind_reclaim_retried(window->host.canvas_reclaim, status);
		}
	} else if (img_natural_width(bitmap) <= 0 || img_natural_height(bitmap) <= 0) {
		/* A zero-sized picture makes a pattern with no pixels, which draws nothing. */
		made->source.repeat_x = repeat_x;
		made->source.repeat_y = repeat_y;
		made->source.origin_clean = (flags & BIND_PICTURE_TAINTED) == 0U;
		status = 0;
	} else {
		status = canvas_source_set_image(&made->source, bitmap, repeat_x, repeat_y, (flags & BIND_PICTURE_TAINTED) == 0U);
		retry = bind_reclaim_retry(window->host.canvas_reclaim, status);
		if (retry) {
			status = canvas_source_set_image(&made->source, bitmap, repeat_x, repeat_y, (flags & BIND_PICTURE_TAINTED) == 0U);
			bind_reclaim_retried(window->host.canvas_reclaim, status);
		}
	}
	if (status != 0)
		return status == ENOMEM ? ENOMEM : 0;

	/* The pattern's picture is memory outside the heap. */
	bytes = canvas_picture_bytes(&made->source.image);
	bind_external_tell(realm->heap, &made->told, bytes);
	*result = vm_value_cell(made->object);
	return 0;
}

/*
 * Adds a color stop to a gradient (addColorStop): an offset from 0 to 1
 * and a color.  An offset out of range is an IndexSizeError, a string that
 * is not a color a SyntaxError.
 */
static int
canvas_gradient_add_color_stop(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_source_cell *gradient;
	struct vm_string *string;
	struct wb_units units;
	char message[200];
	double offset;
	uint32_t color;
	int current;
	int status;

	/* The gradient, and the two arguments. */
	*result = VM_VALUE_UNDEFINED;
	gradient = canvas_source_cell_of(this_value);
	if (gradient == NULL || gradient->source.kind == CANVAS_SOURCE_PATTERN) {
		status = bind_throw_illegal(realm);
		return status;
	}
	if (count < 2U) {
		snprintf(message, sizeof(message), "Failed to execute 'addColorStop' on 'CanvasGradient': 2 arguments required, but only %u present.", count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	status = vm_to_number(realm, args[0], &offset);
	if (status != 0)
		return status;
	if (!isfinite(offset)) {
		status = vm_throw_type_error(realm, "Failed to execute 'addColorStop' on 'CanvasGradient': The provided double value is non-finite.");
		return status;
	}
	status = bind_to_string(realm, args[1], &string);
	if (status != 0)
		return status;
	if (offset < 0.0 || offset > 1.0) {
		status = bind_throw_dom(realm, "IndexSizeError", "Failed to execute 'addColorStop' on 'CanvasGradient': An offset of a color stop lies from 0 to 1, and this one does not.");
		return status;
	}

	/* The color. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = css_canvas_color(units.data, units.length, &color, &current);
	wb_units_release(&units);
	if (status == ENOMEM)
		return status;
	if (status != 0) {
		status = bind_throw_dom(realm, "SyntaxError", "Failed to execute 'addColorStop' on 'CanvasGradient': The text given for the stop is not a CSS color.");
		return status;
	}
	if (current)
		color = 0xff000000U;

	/* The stop; the most a gradient takes is kept, the rest ignored. */
	status = canvas_source_add_stop(&gradient->source, offset, color);
	if (status == ENOMEM)
		return status;
	return 0;
}

/*
 * Sets a pattern's transform (canvasPatternMatrix): the pattern and the six
 * numbers of the matrix (a number that is not finite makes a pattern that
 * paints nothing).
 */
static int
canvas_native_pattern_matrix(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_source_cell *pattern;
	double n[6];
	unsigned index;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The pattern, and the numbers. */
	*result = VM_VALUE_UNDEFINED;
	pattern = canvas_source_cell_of(js_argument(args, count, 0));
	if (pattern == NULL || pattern->source.kind != CANVAS_SOURCE_PATTERN) {
		status = bind_throw_illegal(realm);
		return status;
	}
	for (index = 0; index < 6U; index++) {
		status = vm_to_number(realm, js_argument(args, count, index + 1U), &n[index]);
		if (status != 0)
			return status;
	}
	pattern->source.matrix.a = (float)n[0];
	pattern->source.matrix.b = (float)n[1];
	pattern->source.matrix.c = (float)n[2];
	pattern->source.matrix.d = (float)n[3];
	pattern->source.matrix.e = (float)n[4];
	pattern->source.matrix.f = (float)n[5];
	return 0;
}

/*
 * Converts the argument at index to a string and appends its UTF-16
 * units (call with an initialized list).
 */
static int
canvas_argument_units(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct wb_units *units)
{
	struct vm_string *string;
	int status;

	/* The value as a string, then its units. */
	status = bind_to_string(realm, js_argument(args, count, index), &string);
	if (status != 0)
		return status;
	status = vm_string_append_units(string, units);
	return status;
}

/*
 * Chooses the font a context's text is measured with: the system's face
 * for the size, weight and generic family, then the first of the named
 * families the page has a face for.
 */
static int
canvas_text_font(
	struct vm_realm *realm,
	const struct canvas_state *state,
	struct text_system *system,
	uint32_t scope,
	struct text_font *font)
{
	const void *families[CANVAS_FAMILIES_MAX];
	struct vm_string *family;
	size_t count;
	size_t index;

	/* The default face of the generic family. */
	text_select_font(system, state->font.monospace, state->font.size, state->font.weight, font);
	font->no_kern = state->font_kerning == CANVAS_FONT_KERNING_NONE;
	font->caps = canvas_caps_bits[state->font_caps];

	/* A normal fontVariantCaps leaves the small capitals the font itself asks for. */
	if (state->font_caps == 0 && state->font.small_caps)
		font->caps = TEXT_CAPS_LOWER;
	font->trims = 1;

	/* The web fonts of the named families draw before it, in the list's order; a generic family (NULL) is the default face in its place. */
	if (system->family_count == 0)
		return 0;
	count = 0;
	for (index = 0; index < state->font.family_count && count < CANVAS_FAMILIES_MAX; index++) {
		family = vm_atom_from_units(realm->heap, state->font.family[index], state->font.family_length[index]);
		if (family == NULL)
			return ENOMEM;
		families[count] = family;
		if (((state->font.family_generics >> index) & 1U) != 0)
			families[count] = NULL;
		count++;
	}
	(void)text_select_families(system, scope, families, count, NULL, state->font.weight, state->font.italic, NULL, font, NULL);
	return 0;
}

/*
 * Gets what a context's text is measured or drawn with: the window's text
 * system (NULL for a window without fonts, and then nothing else is made),
 * the context's font in it, the text as code points (a surrogate pair is
 * one, and white space is a space; the caller frees them) and whether its
 * direction is right to left (the context's own, or the canvas's when the
 * context's is inherit).  Returns 0, or ENOMEM.
 */
static int
canvas_text_setup(
	struct vm_realm *realm,
	struct canvas_context *context,
	const struct wb_units *units,
	struct text_system **system,
	struct text_font *font,
	uint32_t **points,
	size_t *used,
	int *rtl)
{
	struct bind_window *window;
	struct css_style *style;
	size_t index;
	uint32_t code;
	int status;

	/* Nothing without fonts. */
	*system = NULL;
	*points = NULL;
	*used = 0;
	*rtl = 0;
	window = bind_window_of(realm);
	if (window->host.text_system != NULL)
		*system = window->host.text_system(window->host.context);
	if (*system == NULL)
		return 0;

	/* The text as scalar value code points (USVString replaces lone surrogates with U+FFFD). */
	*points = malloc((units->length + 1U) * sizeof(**points));
	if (*points == NULL)
		return ENOMEM;
	for (index = 0; index < units->length; index++) {
		code = units->data[index];
		if (code >= 0xd800U && code < 0xdc00U && index + 1U < units->length && units->data[index + 1U] >= 0xdc00U && units->data[index + 1U] < 0xe000U) {
			code = 0x10000U + ((code - 0xd800U) << 10) + (units->data[index + 1U] - 0xdc00U);
			index++;
		} else if (code >= 0xd800U && code < 0xe000U) {
			code = WB_REPLACEMENT;
		}
		if (code == '\t' || code == '\n' || code == '\f' || code == '\r')
			code = ' ';
		(*points)[(*used)++] = code;
	}

	/* The direction: the canvas's own when the context's is inherit. */
	*rtl = context->surface.state.direction == CANVAS_DIRECTION_RTL;
	if (context->surface.state.direction == CANVAS_DIRECTION_INHERIT) {
		style = malloc(sizeof(*style));
		if (style == NULL) {
			free(*points);
			*points = NULL;
			return ENOMEM;
		}
		status = canvas_context_style(realm, context, style);
		if (status == 0)
			*rtl = style->direction == CSS_DIRECTION_RTL;
		free(style);
	}

	/* The font. */
	status = canvas_text_font(realm, &context->surface.state, *system, window->document != NULL ? window->document->font_scope : 0U, font);
	if (status != 0) {
		free(*points);
		*points = NULL;
		return status;
	}
	return 0;
}

/*
 * Draws a text (canvasText(context, kind, text, x, y, maxWidth)): kind 0 fills it with the fill style,
 * 1 strokes it with the stroke style.  A maxWidth of 0 is none.  A window without fonts draws nothing.
 */
static int
canvas_native_text(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct text_system *system;
	struct text_font font;
	struct wb_units units;
	uint32_t *points;
	double kind;
	double x;
	double y;
	double max_width;
	size_t used;
	int rtl;
	int note;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the kind, the text and the numbers. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 1), &kind);
	if (status != 0)
		return status;
	wb_units_init(&units);
	status = canvas_argument_units(realm, args, count, 2, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = vm_to_number(realm, js_argument(args, count, 3), &x);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 4), &y);
	if (status == 0)
		status = vm_to_number(realm, js_argument(args, count, 5), &max_width);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* The text, and the drawing. */
	status = canvas_text_setup(realm, context, &units, &system, &font, &points, &used, &rtl);
	wb_units_release(&units);
	if (status != 0)
		return status;
	if (system != NULL) {
		note = CANVAS_NOTE_NONE;
		status = canvas_draw_text(&context->surface, rtl, system, &font, points, used, x, y, max_width, kind != 0.0, &note);
		free(points);
		canvas_notify(realm, context, note);
		if (status != 0)
			return status;
	}
	return 0;
}

/*
 * Measures a text (canvasMeasure(context, text, numbers)): the twelve
 * numbers of its TextMetrics, with the context's font, alignment and
 * baseline, into a Float64Array.  Without fonts they are all 0.
 */
static int
canvas_native_measure(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	struct text_system *system;
	struct text_font font;
	struct wb_units units;
	uint32_t *points;
	double metrics[CANVAS_METRICS];
	unsigned char *bytes;
	size_t length;
	size_t index;
	size_t used;
	int rtl;
	int note;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the text and the array to fill. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 2), &bytes, &length);
	if (!typed || length < sizeof(metrics)) {
		status = vm_throw_type_error(realm, "The metrics array is too small.");
		return status;
	}
	wb_units_init(&units);
	status = canvas_argument_units(realm, args, count, 1, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* A canvas whose attributes changed starts again first (the font goes back to its default). */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* Everything is 0 for a window without fonts. */
	memset(metrics, 0, sizeof(metrics));
	points = NULL;
	status = canvas_text_setup(realm, context, &units, &system, &font, &points, &used, &rtl);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	if (system != NULL) {
		status = canvas_measure(&context->surface.state, rtl, system, &font, points, used, metrics);
		free(points);
		if (status == ENOMEM) {
			wb_units_release(&units);
			return status;
		}
		if (status != 0)
			memset(metrics, 0, sizeof(metrics));
	}
	wb_units_release(&units);

	/* The numbers into the array (a negative zero is a zero). */
	for (index = 0; index < CANVAS_METRICS; index++) {
		if (metrics[index] == 0.0)
			metrics[index] = 0.0;
	}
	memcpy(bytes, metrics, sizeof(metrics));
	return 0;
}

/*
 * Encodes the picture of a canvas element or an OffscreenCanvas as a PNG or a
 * JPEG (canvasEncode(canvas, kind, quality), a PNG when the quality is
 * undefined): a "data:" URL string for kind 0, an ArrayBuffer for kind 1.
 * An element with no area, or one too large to have pixels, gives undefined.
 * A canvas that something of another origin was drawn on throws a
 * SecurityError.
 */
static int
canvas_native_encode(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	struct dom_node *node;
	struct dom_element *element;
	struct canvas_context *context;
	struct canvas_renderer *renderer;
	struct canvas_placeholder *placeholder;
	struct bind_webgl *webgl;
	const struct img_bitmap *picture;
	const char *refusal;
	double kind;
	int origin_clean;
	int width;
	int height;
	int quality;
	int note;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The format asked for, which both kinds of canvas are read the same way. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_encode_quality(realm, js_argument(args, count, 2), &quality);
	if (status != 0)
		return status;

	/* An OffscreenCanvas, which fails otherwise than an element. */
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen != NULL) {
		status = vm_to_number(realm, js_argument(args, count, 1), &kind);
		if (status != 0)
			return status;
		status = canvas_encode_offscreen(realm, offscreen, kind, quality, result);
		if (status != 0)
			return status;
		return 0;
	}

	/* The canvas element. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_CANVAS) {
		status = bind_throw_illegal(realm);
		return status;
	}
	status = vm_to_number(realm, js_argument(args, count, 1), &kind);
	if (status != 0)
		return status;

	/* A canvas whose attributes changed starts again first. */
	context = NULL;
	renderer = NULL;
	placeholder = NULL;
	webgl = NULL;
	if (element->canvas_context != NULL) {
		context = canvas_context_2d(element->canvas_context);
		renderer = bind_canvas_renderer_of(element->canvas_context);
		placeholder = bind_canvas_placeholder_of(element->canvas_context);
		webgl = bind_webgl_of(element->canvas_context);
	}
	if (context != NULL) {
		canvas_sync_size(context, 0, &note);
		canvas_notify(realm, context, note);
	}

	/* What a canvas whose picture may not leave the page says, by the method that asked. */
	refusal = "Failed to execute 'toDataURL' on 'HTMLCanvasElement': A tainted canvas cannot be exported, as it holds pixels of another origin.";
	if (kind == 1.0)
		refusal = "Failed to execute 'toBlob' on 'HTMLCanvasElement': A tainted canvas cannot be exported, as it holds pixels of another origin.";

	/* Another origin's picture may not leave the page. */
	if (context != NULL && !context->surface.origin_clean) {
		status = bind_throw_dom(realm, "SecurityError", refusal);
		return status;
	}

	/* A canvas without area, or too large for pixels, has nothing to encode. */
	width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
	height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
	if (width <= 0 || height <= 0 || width > CANVAS_SIDE_MAX || height > CANVAS_SIDE_MAX || (size_t)width * (size_t)height > IMG_PIXELS_MAX)
		return 0;

	/* The picture: a 2D context's, a WebGL context's drawing buffer, or one given to the canvas, stretched over nothing. */
	picture = NULL;
	origin_clean = 1;
	if (renderer != NULL)
		picture = bind_canvas_renderer_picture(renderer, &origin_clean);
	if (placeholder != NULL)
		picture = bind_canvas_placeholder_picture(placeholder, &origin_clean);
	if (webgl != NULL)
		picture = bind_webgl_picture(realm, webgl);
	if (renderer != NULL || placeholder != NULL || webgl != NULL)
		status = canvas_encode_stretched(realm, picture, origin_clean, width, height, kind, quality, refusal, result);
	else
		status = canvas_encode_picture(realm, context, width, height, kind, quality, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * The quality of the JPEG asked for, from 0 to 100, or -1 for a PNG (the
 * value is undefined).
 */
static int
canvas_encode_quality(
	struct vm_realm *realm,
	vm_value value,
	int *quality)
{
	double number;
	int status;

	/* No quality is a PNG. */
	*quality = -1;
	if (value == VM_VALUE_UNDEFINED)
		return 0;

	/* The prelude gives a whole number on the scale; another is brought onto it. */
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return status;
	if (!(number >= 0.0)) {
		*quality = 0;
	} else if (number > 100.0) {
		*quality = 100;
	} else {
		*quality = (int)number;
	}

	return 0;
}

/*
 * Encodes an OffscreenCanvas's picture (convertToBlob): one that was
 * transferred throws InvalidStateError, one that may not be read
 * SecurityError, one without area IndexSizeError and one too large for
 * pixels EncodingError.
 */
static int
canvas_encode_offscreen(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	double kind,
	int quality,
	vm_value *result)
{
	struct canvas_context *context;
	struct canvas_renderer *renderer;
	struct bind_webgl *webgl;
	const struct img_bitmap *picture;
	int origin_clean;
	int width;
	int height;
	int status;

	/* A transferred canvas has no picture. */
	if (offscreen->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'convertToBlob' on 'OffscreenCanvas': The OffscreenCanvas was transferred.");
		return status;
	}

	/* Another origin's picture may not leave the page. */
	context = NULL;
	renderer = NULL;
	webgl = NULL;
	if (offscreen->context != NULL) {
		context = canvas_context_2d(offscreen->context);
		renderer = bind_canvas_renderer_of(offscreen->context);
		webgl = bind_webgl_of(offscreen->context);
	}
	if (context != NULL && !context->surface.origin_clean) {
		status = bind_throw_dom(realm, "SecurityError", "Failed to execute 'convertToBlob' on 'OffscreenCanvas': A tainted OffscreenCanvas cannot be exported, as it holds pixels of another origin.");
		return status;
	}

	/* A canvas without area, or too large for pixels. */
	width = canvas_offscreen_side(offscreen->width);
	height = canvas_offscreen_side(offscreen->height);
	if (width == 0 || height == 0) {
		status = bind_throw_dom(realm, "IndexSizeError", "Failed to execute 'convertToBlob' on 'OffscreenCanvas': The size of the canvas is zero.");
		return status;
	}
	if (width > CANVAS_SIDE_MAX || height > CANVAS_SIDE_MAX || (size_t)width * (size_t)height > IMG_PIXELS_MAX) {
		status = bind_throw_dom(realm, "EncodingError", "Failed to execute 'convertToBlob' on 'OffscreenCanvas': The canvas is too large to be encoded.");
		return status;
	}

	/* The picture: one given to a bitmaprenderer or a WebGL context's drawing buffer, stretched over nothing, or a 2D context's. */
	picture = NULL;
	origin_clean = 1;
	if (renderer != NULL)
		picture = bind_canvas_renderer_picture(renderer, &origin_clean);
	if (webgl != NULL)
		picture = bind_webgl_picture(realm, webgl);
	if (renderer != NULL || webgl != NULL) {
		status = canvas_encode_stretched(realm, picture, origin_clean, width, height, kind, quality, "Failed to execute 'convertToBlob' on 'OffscreenCanvas': A tainted OffscreenCanvas cannot be exported, as it holds pixels of another origin.", result);
	} else {
		status = canvas_encode_picture(realm, context, width, height, kind, quality, result);
	}
	if (status != 0)
		return status;
	return 0;
}

/*
 * Encodes a picture of width by height as a PNG (quality -1) or a JPEG (0 to
 * 100): a context's pixels, or a transparent picture for a canvas without a
 * context or one nothing was drawn on; a data: URL for kind 0, an
 * ArrayBuffer for kind 1.
 */
static int
canvas_encode_picture(
	struct vm_realm *realm,
	struct canvas_context *context,
	int width,
	int height,
	double kind,
	int quality,
	vm_value *result)
{
	const uint32_t *pixels;
	size_t bytes;
	int status;

	/* The pixels (none for a canvas nobody drew on: it is transparent). */
	pixels = NULL;
	if (context != NULL) {
		status = canvas_settle(&context->surface);
		bytes = canvas_surface_bytes(&context->surface);
		bind_external_tell(realm->heap, &context->told, bytes);
		if (status != 0)
			return status;
	}
	if (context != NULL && context->surface.bitmap.pixels != NULL && context->surface.bitmap.width == width && context->surface.bitmap.height == height)
		pixels = context->surface.bitmap.pixels;

	/* The file of them. */
	status = canvas_encode_pixels(realm, pixels, width, height, kind, quality, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Encodes a canvas of width by height that was given a picture (a
 * bitmaprenderer's, a placeholder's or a WebGL context's, NULL for none): the picture on a
 * transparent one of that size.  A picture of another origin throws a
 * SecurityError with the message given.
 */
static int
canvas_encode_stretched(
	struct vm_realm *realm,
	const struct img_bitmap *picture,
	int origin_clean,
	int width,
	int height,
	double kind,
	int quality,
	const char *refusal,
	vm_value *result)
{
	struct img_bitmap composed;
	int status;

	/* Another origin's picture may not leave the page. */
	if (!origin_clean) {
		status = bind_throw_dom(realm, "SecurityError", refusal);
		return status;
	}

	/* The canvas's picture, and the file of it. */
	status = canvas_compose(picture, width, height, &composed);
	if (status != 0)
		return status;
	status = canvas_encode_pixels(realm, composed.pixels, width, height, kind, quality, result);
	img_bitmap_release(&composed);
	if (status != 0)
		return status;

	/* Succeeded: the file. */
	return 0;
}

/*
 * Draws a picture on a transparent one of width by height, its top left corner
 * kept; *made holds no pixels when there is no picture.  Returns 0, or ENOMEM.
 */
static int
canvas_compose(
	const struct img_bitmap *picture,
	int width,
	int height,
	struct img_bitmap *made)
{
	int columns;
	int row;
	int error;

	/* Nothing to draw. */
	memset(made, 0, sizeof(*made));
	if (picture == NULL)
		return 0;

	/* The transparent picture of the canvas's size. */
	error = img_bitmap_create(made, width, height);
	if (error != 0)
		return ENOMEM;

	/* The rows and columns both have. */
	columns = picture->width;
	if (columns > width)
		columns = width;
	for (row = 0; row < picture->height && row < height; row++)
		memcpy(made->pixels + (size_t)row * (size_t)width, picture->pixels + (size_t)row * (size_t)picture->width, (size_t)columns * sizeof(*made->pixels));

	/* Succeeded: the canvas's picture. */
	return 0;
}

/* Holds a picture's pixels once more, copying those that cannot be held.  Returns 0, or ENOMEM. */
static int
canvas_hold_picture(
	const struct img_bitmap *picture,
	struct img_bitmap *made)
{
	size_t count;
	int error;

	/* One hold more on held pixels, whose serial keeps a GPU's picture of them. */
	if (picture->hold != NULL) {
		*made = *picture;
		made->hold = img_hold_retain(picture);
		return 0;
	}

	/* Else a copy. */
	error = img_bitmap_create(made, picture->width, picture->height);
	if (error != 0)
		return ENOMEM;
	count = (size_t)picture->width * (size_t)picture->height;
	memcpy(made->pixels, picture->pixels, count * sizeof(*made->pixels));

	/* Succeeded: a picture of its own. */
	return 0;
}

/*
 * Encodes pixels of width by height (NULL for a transparent picture) as a PNG
 * (quality -1) or a JPEG (0 to 100): a data: URL for kind 0, an ArrayBuffer
 * for kind 1.
 */
static int
canvas_encode_pixels(
	struct vm_realm *realm,
	const uint32_t *pixels,
	int width,
	int height,
	double kind,
	int quality,
	vm_value *result)
{
	struct wb_buffer picture;
	struct wb_buffer text;
	const char *prefix;
	int status;

	/* The file in the format asked for. */
	wb_buffer_init(&picture);
	if (quality < 0) {
		status = img_png_encode(pixels, width, height, &picture);
		prefix = "data:image/png;base64,";
	} else {
		status = img_jpeg_encode(pixels, width, height, quality, &picture);
		prefix = "data:image/jpeg;base64,";
	}
	if (status != 0) {
		wb_buffer_release(&picture);
		return status;
	}

	/* An ArrayBuffer of the bytes. */
	if (kind == 1.0) {
		status = js_typed_buffer_from(realm, picture.data, picture.length, result);
		wb_buffer_release(&picture);
		return status;
	}

	/* A data: URL of them. */
	wb_buffer_init(&text);
	status = wb_buffer_append_string(&text, prefix);
	if (status == 0)
		status = canvas_base64(&text, picture.data, picture.length);
	wb_buffer_release(&picture);
	if (status == 0)
		status = bind_string(realm, wb_buffer_string(&text), result);
	wb_buffer_release(&text);
	return status;
}

/* Appends the Base64 text of some bytes. */
static int
canvas_base64(
	struct wb_buffer *out,
	const unsigned char *bytes,
	size_t length)
{
	static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char group[4];
	uint32_t value;
	size_t index;
	size_t rest;
	int error;

	/* Reserved at once. */
	error = wb_buffer_reserve(out, (length + 2U) / 3U * 4U + 1U);
	if (error != 0)
		return error;

	/* Three bytes to four characters. */
	for (index = 0; index + 3U <= length; index += 3U) {
		value = ((uint32_t)bytes[index] << 16) | ((uint32_t)bytes[index + 1U] << 8) | bytes[index + 2U];
		group[0] = alphabet[(value >> 18) & 0x3fU];
		group[1] = alphabet[(value >> 12) & 0x3fU];
		group[2] = alphabet[(value >> 6) & 0x3fU];
		group[3] = alphabet[value & 0x3fU];
		error = wb_buffer_append(out, group, 4U);
		if (error != 0)
			return error;
	}

	/* The last one or two bytes, padded. */
	rest = length - index;
	if (rest != 0U) {
		value = (uint32_t)bytes[index] << 16;
		if (rest == 2U)
			value |= (uint32_t)bytes[index + 1U] << 8;
		group[0] = alphabet[(value >> 18) & 0x3fU];
		group[1] = alphabet[(value >> 12) & 0x3fU];
		group[2] = rest == 2U ? alphabet[(value >> 6) & 0x3fU] : '=';
		group[3] = '=';
		error = wb_buffer_append(out, group, 4U);
		if (error != 0)
			return error;
	}
	return 0;
}

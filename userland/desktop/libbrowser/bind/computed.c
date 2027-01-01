/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The computed style of elements for scripts:
 * window.getComputedStyle.
 *
 * The declaration is a CSSStyleDeclaration (the prototype of the inline
 * style, whose getters come here for it) that holds its element and asks
 * the host for the element's style each time a value is read, so it
 * follows the document as other browsers' does.  A value is the CSSOM's
 * resolved value: the used width, height, margins and paddings of an
 * element with a box, and the computed value of anything else, written
 * as other browsers write them (lengths in px, colors as rgb() or
 * rgba()).  An element outside the document reads as empty strings.  The
 * declaration cannot be changed (NoModificationAllowedError), its cssText
 * is empty (as in Chromium), and a pseudo-element's style is the one the
 * cascade gives it, inheriting from the element's.
 */

#include "base/os-file.h"
#include "base/thread.h"
#include "bind/internal.h"
#include "css/css.h"
#include "css/internal.h"
#include "layout/layout.h"
#include "net/net.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The properties a computed declaration reports, in the order item()
 * lists them.
 */
enum computed_property {
	COMPUTED_DISPLAY,
	COMPUTED_POSITION,
	COMPUTED_FLOAT,
	COMPUTED_CLEAR,
	COMPUTED_VISIBILITY,
	COMPUTED_OVERFLOW,
	COMPUTED_OVERFLOW_X,
	COMPUTED_OVERFLOW_Y,
	COMPUTED_OVERFLOW_INLINE,
	COMPUTED_OVERFLOW_BLOCK,
	COMPUTED_BOX_SIZING,
	COMPUTED_BOX_DECORATION_BREAK,
	COMPUTED_CONTENT_VISIBILITY,
	COMPUTED_WIDTH,
	COMPUTED_HEIGHT,
	COMPUTED_MIN_WIDTH,
	COMPUTED_MIN_HEIGHT,
	COMPUTED_MAX_WIDTH,
	COMPUTED_MAX_HEIGHT,
	COMPUTED_MARGIN_TOP,
	COMPUTED_MARGIN_RIGHT,
	COMPUTED_MARGIN_BOTTOM,
	COMPUTED_MARGIN_LEFT,
	COMPUTED_PADDING_TOP,
	COMPUTED_PADDING_RIGHT,
	COMPUTED_PADDING_BOTTOM,
	COMPUTED_PADDING_LEFT,
	COMPUTED_TOP,
	COMPUTED_RIGHT,
	COMPUTED_BOTTOM,
	COMPUTED_LEFT,
	COMPUTED_BORDER_TOP_WIDTH,
	COMPUTED_BORDER_RIGHT_WIDTH,
	COMPUTED_BORDER_BOTTOM_WIDTH,
	COMPUTED_BORDER_LEFT_WIDTH,
	COMPUTED_BORDER_TOP_STYLE,
	COMPUTED_BORDER_RIGHT_STYLE,
	COMPUTED_BORDER_BOTTOM_STYLE,
	COMPUTED_BORDER_LEFT_STYLE,
	COMPUTED_BORDER_TOP_COLOR,
	COMPUTED_BORDER_RIGHT_COLOR,
	COMPUTED_BORDER_BOTTOM_COLOR,
	COMPUTED_BORDER_LEFT_COLOR,
	COMPUTED_COLOR,
	COMPUTED_BACKGROUND_COLOR,
	COMPUTED_BACKGROUND_IMAGE,
	COMPUTED_OPACITY,
	COMPUTED_BOX_SHADOW,
	COMPUTED_TEXT_SHADOW,
	COMPUTED_BACKDROP_FILTER,
	COMPUTED_FILTER,
	COMPUTED_Z_INDEX,
	COMPUTED_FONT_SIZE,
	COMPUTED_FONT_WEIGHT,
	COMPUTED_FONT_STYLE,
	COMPUTED_FONT_FAMILY,
	COMPUTED_LINE_HEIGHT,
	COMPUTED_TEXT_ALIGN,
	COMPUTED_TEXT_ALIGN_LAST,
	COMPUTED_TEXT_INDENT,
	COMPUTED_LETTER_SPACING,
	COMPUTED_WORD_SPACING,
	COMPUTED_DIRECTION,
	COMPUTED_WHITE_SPACE,
	COMPUTED_WHITE_SPACE_COLLAPSE,
	COMPUTED_TEXT_WRAP_MODE,
	COMPUTED_TEXT_WRAP_STYLE,
	COMPUTED_TEXT_SPACING_TRIM,
	COMPUTED_TEXT_BOX_TRIM,
	COMPUTED_TEXT_BOX_EDGE,
	COMPUTED_RESIZE,
	COMPUTED_TEXT_RENDERING,
	COMPUTED_PRINT_COLOR_ADJUST,
	COMPUTED_FONT_SMOOTHING,
	COMPUTED_FORCED_COLOR_ADJUST,
	COMPUTED_EMPTY_CELLS,
	COMPUTED_TEXT_SIZE_ADJUST,
	COMPUTED_FONT_OPTICAL_SIZING,
	COMPUTED_TEXT_WRAP,
	COMPUTED_TEXT_BOX,
	COMPUTED_CURSOR,
	COMPUTED_POINTER_EVENTS,
	COMPUTED_USER_SELECT,
	COMPUTED_IMAGE_RENDERING,
	COMPUTED_VERTICAL_ALIGN,
	COMPUTED_LIST_STYLE_TYPE,
	COMPUTED_LIST_STYLE_IMAGE,
	COMPUTED_LIST_STYLE_POSITION,
	COMPUTED_BORDER_COLLAPSE,
	COMPUTED_CAPTION_SIDE,
	COMPUTED_TABLE_LAYOUT,
	COMPUTED_COLUMN_COUNT,
	COMPUTED_COLUMN_WIDTH,
	COMPUTED_COLUMN_FILL,
	COMPUTED_COLUMN_SPAN,
	COMPUTED_BREAK_BEFORE,
	COMPUTED_BREAK_AFTER,
	COMPUTED_BREAK_INSIDE,
	COMPUTED_PAGE_BREAK_BEFORE,
	COMPUTED_PAGE_BREAK_AFTER,
	COMPUTED_PAGE_BREAK_INSIDE,
	COMPUTED_WEBKIT_COLUMN_BREAK_BEFORE,
	COMPUTED_WEBKIT_COLUMN_BREAK_AFTER,
	COMPUTED_WEBKIT_COLUMN_BREAK_INSIDE,
	COMPUTED_FLEX_DIRECTION,
	COMPUTED_FLEX_WRAP,
	COMPUTED_FLEX_GROW,
	COMPUTED_FLEX_SHRINK,
	COMPUTED_FLEX_BASIS,
	COMPUTED_JUSTIFY_CONTENT,
	COMPUTED_JUSTIFY_ITEMS,
	COMPUTED_ALIGN_ITEMS,
	COMPUTED_ALIGN_SELF,
	COMPUTED_JUSTIFY_SELF,
	COMPUTED_ALIGN_CONTENT,
	COMPUTED_ORDER,
	COMPUTED_ROW_GAP,
	COMPUTED_COLUMN_GAP,
	COMPUTED_OUTLINE_WIDTH,
	COMPUTED_OUTLINE_STYLE,
	COMPUTED_OUTLINE_COLOR,
	COMPUTED_TRANSFORM,
	COMPUTED_TRANSLATE,
	COMPUTED_ROTATE,
	COMPUTED_SCALE,
	COMPUTED_GRID_TEMPLATE_COLUMNS,
	COMPUTED_TEXT_TRANSFORM,
	COMPUTED_TEXT_DECORATION,
	COMPUTED_TEXT_DECORATION_LINE,
	COMPUTED_TEXT_DECORATION_STYLE,
	COMPUTED_TEXT_DECORATION_SKIP_INK,
	COMPUTED_TEXT_DECORATION_COLOR,
	COMPUTED_TEXT_EMPHASIS,
	COMPUTED_TEXT_EMPHASIS_STYLE,
	COMPUTED_TEXT_EMPHASIS_COLOR,
	COMPUTED_TEXT_EMPHASIS_POSITION,
	COMPUTED_WRITING_MODE,
	COMPUTED_TEXT_ORIENTATION,
	COMPUTED_TEXT_COMBINE_UPRIGHT,
	COMPUTED_UNICODE_BIDI,
	COMPUTED_GRID_TEMPLATE_ROWS,
	COMPUTED_GRID_AUTO_FLOW,
	COMPUTED_GRID_AUTO_COLUMNS,
	COMPUTED_GRID_AUTO_ROWS,
	COMPUTED_GRID_TEMPLATE_AREAS,
	COMPUTED_GRID_ROW_START,
	COMPUTED_GRID_ROW_END,
	COMPUTED_GRID_COLUMN_START,
	COMPUTED_GRID_COLUMN_END,
	COMPUTED_GRID_ROW,
	COMPUTED_GRID_COLUMN,
	COMPUTED_GRID_AREA,
	COMPUTED_GRID_TEMPLATE,
	COMPUTED_FLEX,
	COMPUTED_FLEX_FLOW,
	COMPUTED_ANCHOR_NAME,
	COMPUTED_POSITION_ANCHOR,
	COMPUTED_ANCHOR_SCOPE,
	COMPUTED_POSITION_AREA,
	COMPUTED_POSITION_TRY_FALLBACKS,
	COMPUTED_POSITION_TRY_ORDER,
	COMPUTED_POSITION_TRY,
	COMPUTED_POSITION_VISIBILITY,
	COMPUTED_VIEW_TRANSITION_NAME,
	COMPUTED_VIEW_TRANSITION_CLASS,
	COMPUTED_ANIMATION_NAME,
	COMPUTED_ANIMATION_DURATION,
	COMPUTED_ANIMATION_DELAY,
	COMPUTED_ANIMATION_PLAY_STATE,
	COMPUTED_ANIMATION_ITERATION_COUNT,
	COMPUTED_ANIMATION_DIRECTION,
	COMPUTED_TRANSFORM_BOX,
	COMPUTED_ISOLATION,
	COMPUTED_OVERLAY,
	COMPUTED_OUTLINE,
	COMPUTED_PLACE_ITEMS,
	COMPUTED_FONT,
	COMPUTED_BACKGROUND,
	COMPUTED_PERSPECTIVE_ORIGIN,
	COMPUTED_GAP,
	COMPUTED_MASK,
	COMPUTED_GRID,
	COMPUTED_ANIMATION_TIMING_FUNCTION,
	COMPUTED_TRANSITION_PROPERTY,
	COMPUTED_TRANSITION_DURATION,
	COMPUTED_TRANSITION_DELAY,
	COMPUTED_TRANSITION_TIMING_FUNCTION,
	COMPUTED_TRANSITION_BEHAVIOR,
	COMPUTED_ANIMATION_FILL_MODE,
	COMPUTED_ANIMATION_COMPOSITION,
	COMPUTED_ANIMATION,
	COMPUTED_TRANSITION,
	COMPUTED_MIX_BLEND_MODE,
	COMPUTED_ZOOM,
	COMPUTED_CONTENT,
	COMPUTED_QUOTES,
	COMPUTED_COUNTER_RESET,
	COMPUTED_COUNTER_INCREMENT,
	COMPUTED_COUNTER_SET,
	COMPUTED_TEXT_STROKE_WIDTH,
	COMPUTED_TEXT_OVERFLOW,
	COMPUTED_WORD_BREAK,
	COMPUTED_OVERFLOW_WRAP,
	COMPUTED_HYPHENS,
	COMPUTED_RUBY_POSITION,
	COMPUTED_RUBY_ALIGN,
	COMPUTED_RUBY_OVERHANG,
	COMPUTED_MATH_STYLE,
	COMPUTED_MATH_DEPTH,
	COMPUTED_MATH_SHIFT,
	COMPUTED_COLOR_SCHEME,
	COMPUTED_TOUCH_ACTION,
	COMPUTED_FILL,
	COMPUTED_STROKE,
	COMPUTED_BACKGROUND_REPEAT,
	COMPUTED_BACKGROUND_ATTACHMENT,
	COMPUTED_BACKGROUND_ORIGIN,
	COMPUTED_BACKGROUND_CLIP,
	COMPUTED_BACKGROUND_POSITION_X,
	COMPUTED_BACKGROUND_POSITION_Y,
	COMPUTED_BACKGROUND_POSITION,
	COMPUTED_BACKGROUND_SIZE,
	COMPUTED_SHAPE_MARGIN,
	COMPUTED_SHAPE_IMAGE_THRESHOLD,
	COMPUTED_SHAPE_OUTSIDE,
	COMPUTED_BORDER_IMAGE_SOURCE,
	COMPUTED_BORDER_IMAGE_SLICE,
	COMPUTED_BORDER_IMAGE_WIDTH,
	COMPUTED_BORDER_IMAGE_OUTSET,
	COMPUTED_BORDER_IMAGE_REPEAT,
	COMPUTED_TEXT_STROKE_COLOR,
	COMPUTED_TEXT_FILL_COLOR,
	COMPUTED_ACCENT_COLOR,
	COMPUTED_CARET_COLOR,
	COMPUTED_OUTLINE_OFFSET,
	COMPUTED_BORDER_SPACING,
	COMPUTED_OBJECT_POSITION,
	COMPUTED_TRANSFORM_ORIGIN,
	COMPUTED_PERSPECTIVE,
	COMPUTED_OFFSET_ROTATE,
	COMPUTED_OFFSET_PATH,
	COMPUTED_OFFSET_DISTANCE,
	COMPUTED_OFFSET_POSITION,
	COMPUTED_OFFSET_ANCHOR,
	COMPUTED_OFFSET,
	COMPUTED_STROKE_WIDTH,
	COMPUTED_STROKE_DASHOFFSET,
	COMPUTED_STROKE_DASHARRAY,
	COMPUTED_MASK_IMAGE,
	COMPUTED_MASK_REPEAT,
	COMPUTED_MASK_POSITION_X,
	COMPUTED_MASK_POSITION_Y,
	COMPUTED_MASK_POSITION,
	COMPUTED_MASK_SIZE,
	COMPUTED_MASK_ORIGIN,
	COMPUTED_MASK_CLIP,
	COMPUTED_MASK_COMPOSITE,
	COMPUTED_MASK_MODE,
	COMPUTED_STOP_COLOR,
	COMPUTED_STOP_OPACITY,
	COMPUTED_FILL_OPACITY,
	COMPUTED_STROKE_OPACITY,
	COMPUTED_FLOOD_COLOR,
	COMPUTED_FLOOD_OPACITY,
	COMPUTED_LIGHTING_COLOR,
	COMPUTED_STROKE_MITERLIMIT,
	COMPUTED_APPEARANCE,
	COMPUTED_FIELD_SIZING,
	COMPUTED_ASPECT_RATIO,
	COMPUTED_CLIP,
	COMPUTED_CLIP_PATH,
	COMPUTED_CLIP_RULE,
	COMPUTED_MASK_TYPE,
	COMPUTED_CONTAIN,
	COMPUTED_CONTAINER_TYPE,
	COMPUTED_CONTAINER_NAME,
	COMPUTED_CONTAINER,
	COMPUTED_DOMINANT_BASELINE,
	COMPUTED_FILL_RULE,
	COMPUTED_OBJECT_FIT,
	COMPUTED_OVERFLOW_ANCHOR,
	COMPUTED_BACKFACE_VISIBILITY,
	COMPUTED_TRANSFORM_STYLE,
	COMPUTED_STROKE_LINECAP,
	COMPUTED_STROKE_LINEJOIN,
	COMPUTED_TEXT_ANCHOR,
	COMPUTED_TEXT_DECORATION_THICKNESS,
	COMPUTED_TEXT_UNDERLINE_OFFSET,
	COMPUTED_WILL_CHANGE,
	COMPUTED_FONT_STRETCH,
	COMPUTED_FONT_FEATURE_SETTINGS,
	COMPUTED_FONT_KERNING,
	COMPUTED_FONT_VARIATION_SETTINGS,
	COMPUTED_FONT_SIZE_ADJUST,
	COMPUTED_FONT_PALETTE,
	/* font-variant and its longhands: the parts in enum css_font_variant_part's order. */
	COMPUTED_FONT_VARIANT_LIGATURES,
	COMPUTED_FONT_VARIANT_CAPS,
	COMPUTED_FONT_VARIANT_ALTERNATES,
	COMPUTED_FONT_VARIANT_NUMERIC,
	COMPUTED_FONT_VARIANT_EAST_ASIAN,
	COMPUTED_FONT_VARIANT_POSITION,
	COMPUTED_FONT_VARIANT_EMOJI,
	COMPUTED_FONT_VARIANT,
	COMPUTED_FONT_LANGUAGE_OVERRIDE,
	COMPUTED_ORPHANS,
	COMPUTED_WIDOWS,
	COMPUTED_LINE_CLAMP,
	COMPUTED_BOX_ORIENT,
	COMPUTED_TAB_SIZE,

	/* The physical scroll-margin and scroll-padding, four sides each (top, right, bottom, left). */
	COMPUTED_SCROLL_MARGIN_TOP,
	COMPUTED_SCROLL_MARGIN_RIGHT,
	COMPUTED_SCROLL_MARGIN_BOTTOM,
	COMPUTED_SCROLL_MARGIN_LEFT,
	COMPUTED_SCROLL_PADDING_TOP,
	COMPUTED_SCROLL_PADDING_RIGHT,
	COMPUTED_SCROLL_PADDING_BOTTOM,
	COMPUTED_SCROLL_PADDING_LEFT,

	/* The column rule's width, style and color and the shorthand, the intrinsic sizes (the shorthand and the flow-relative ones too), and the SVG geometry (x, y, cx, cy, r, rx, ry). */
	COMPUTED_COLUMN_RULE_WIDTH,
	COMPUTED_COLUMN_RULE_STYLE,
	COMPUTED_COLUMN_RULE_COLOR,
	COMPUTED_COLUMN_RULE,
	COMPUTED_CONTAIN_INTRINSIC_WIDTH,
	COMPUTED_CONTAIN_INTRINSIC_HEIGHT,
	COMPUTED_CONTAIN_INTRINSIC_SIZE,
	COMPUTED_CONTAIN_INTRINSIC_INLINE_SIZE,
	COMPUTED_CONTAIN_INTRINSIC_BLOCK_SIZE,
	COMPUTED_OVERFLOW_CLIP_MARGIN,
	COMPUTED_SVG_X,
	COMPUTED_SVG_Y,
	COMPUTED_SVG_CX,
	COMPUTED_SVG_CY,
	COMPUTED_SVG_R,
	COMPUTED_SVG_RX,
	COMPUTED_SVG_RY,

	/* CSS Scroll Snap: scroll-snap-type, -align and -stop. */
	COMPUTED_SCROLL_SNAP_TYPE,
	COMPUTED_SCROLL_SNAP_ALIGN,
	COMPUTED_SCROLL_SNAP_STOP,

	/* overscroll-behavior's physical and flow-relative axes, scrollbar-width and -gutter, and scroll-behavior. */
	COMPUTED_OVERSCROLL_X,
	COMPUTED_OVERSCROLL_Y,
	COMPUTED_OVERSCROLL_INLINE,
	COMPUTED_OVERSCROLL_BLOCK,
	COMPUTED_SCROLLBAR_WIDTH,
	COMPUTED_SCROLLBAR_GUTTER,
	COMPUTED_SCROLL_BEHAVIOR,

	/* The flow-relative properties, eight families of four (inline-start, inline-end, block-start, block-end): margin, padding, inset, border width, style and color, scroll-margin and scroll-padding. */
	COMPUTED_LOGICAL_FIRST,
	COMPUTED_LOGICAL_LAST = COMPUTED_LOGICAL_FIRST + 31,

	/* The flow-relative sizes: inline-size, block-size, then their minimums and maximums. */
	COMPUTED_SIZE_FIRST,
	COMPUTED_SIZE_LAST = COMPUTED_SIZE_FIRST + 5,

	/* The corner radii: the four physical corners (as border-radius lists them), then the flow-relative ones (start-start, start-end, end-end, end-start). */
	COMPUTED_RADIUS_FIRST,
	COMPUTED_RADIUS_LAST = COMPUTED_RADIUS_FIRST + 7,

	/* The other shorthands that can be read, the markers and line-break. */
	COMPUTED_BORDER_IMAGE,
	COMPUTED_COLUMNS,
	COMPUTED_PLACE_CONTENT,
	COMPUTED_PLACE_SELF,
	COMPUTED_TEXT_STROKE,
	COMPUTED_MARKER,
	COMPUTED_MARKER_START,
	COMPUTED_MARKER_MID,
	COMPUTED_MARKER_END,
	COMPUTED_LINE_BREAK,

	/* The scroll timelines, hidden while they are not known (computed_timeline_shown()). */
	COMPUTED_ANIMATION_TIMELINE,
	COMPUTED_ANIMATION_RANGE_START,
	COMPUTED_ANIMATION_RANGE_END,
	COMPUTED_SCROLL_TIMELINE_NAME,
	COMPUTED_SCROLL_TIMELINE_AXIS,
	COMPUTED_VIEW_TIMELINE_NAME,
	COMPUTED_VIEW_TIMELINE_AXIS,
	COMPUTED_VIEW_TIMELINE_INSET,
	COMPUTED_TIMELINE_SCOPE,
	COMPUTED_ANIMATION_RANGE,
	COMPUTED_SCROLL_TIMELINE,
	COMPUTED_VIEW_TIMELINE
};

/* The parts of font-variant stand in the order css.h gives them. */
_Static_assert(COMPUTED_FONT_VARIANT - COMPUTED_FONT_VARIANT_LIGATURES == CSS_FONT_VARIANT_ALL,
	"the parts stand in their order");

/*
 * One property of a computed declaration: its CSS name and what it is.
 */
struct computed_entry {
	const char *name;
	int property;
};

/*
 * What a computed declaration holds: its element's object.
 */
struct computed_ref {
	struct vm_cell cell;
	vm_value element;
	/* A view transition pseudo-element asked for (CSS_PSEUDO_ELEMENT_VT_*; -1 for one that did not parse), and its name. */
	int pseudo;
	struct vm_string *pseudo_name;
};

/*
 * The pseudo-element of the declaration being read (set by
 * bind_computed_element, read by computed_write).  Each thread has its own:
 * it belongs to the computation the thread runs.
 */
static PORTABLE_THREAD_LOCAL int computed_pseudo;

/*
 * Whether a number is written with all of its digits (the prelude reads a value under its animations so, as a sum or a blend reads
 * it back) rather than with six (set by bind_computed_exact, read by computed_number).
 */
static PORTABLE_THREAD_LOCAL int computed_exact;

/*
 * 1 while the value read is the computed one, before the layout (bind_computed_declared): no box is read for it,
 * a transform is written as its functions, and a number keeps its digits.
 */
static PORTABLE_THREAD_LOCAL int computed_plain;

static void computed_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int computed_name_at(const struct vm_object *declaration, uint32_t index, struct vm_string **name);
static size_t computed_listed(const struct vm_object *declaration);
static int computed_lists(const struct dom_element *element);
static size_t computed_custom_listed(struct dom_element *element, size_t place, struct vm_string **name);
static int computed_get_own(struct vm_object *object, vm_value key, struct vm_property *property);
static int computed_own_keys(struct vm_heap *heap, struct vm_object *object, struct wb_vector *keys);
static int computed_define(struct vm_realm *realm, struct vm_object *object, vm_value key, const struct vm_descriptor *descriptor, int *handled, int *done);
static int computed_delete(struct vm_heap *heap, struct vm_object *object, vm_value key, int *handled, int *deleted);
static int computed_prevent_extensions(struct vm_object *object, int *allowed);

/* The policy of a computed declaration's indexed names: read-only entries for the indices, ordinary properties for every other key. */
static const struct vm_native_operations computed_native = {
	computed_get_own,
	computed_own_keys,
	computed_define,
	computed_delete,
	computed_prevent_extensions, NULL, NULL
};
static void computed_join_sides(const char *const sides[4], char *text, size_t size);
static void computed_join_corners(char corners[4][160], char *text, size_t size);
static int computed_box_shorthand(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, vm_value *result, int *found);
static int computed_find(const struct vm_string *name, int *property);
static int computed_value_of(struct vm_realm *realm, struct dom_element *element, int property, vm_value *result);
static int computed_custom_value(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, vm_value *result);
static int computed_fallback_value(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, vm_value *result);
static int computed_write_grid(struct bind_window *window, struct dom_element *element, const struct css_style *style, int property, struct wb_units *out, int *handled);
static int computed_write_subgrid(struct bind_window *window, struct dom_element *element, const struct css_style *style, int columns, struct wb_units *out);
static int computed_write(struct bind_window *window, struct dom_element *element, int property, struct wb_units *out);
static int computed_style_take(struct bind_window *window, struct dom_element *element, int layout_bound, struct css_style *style);
static int computed_layout_bound(int property);
static int computed_write_used(const struct css_style *style, const struct bind_box *box, int found, int property, struct wb_units *out);
static int computed_write_keyword(const struct css_style *style, int property, struct wb_units *out);
static int computed_pair_of(const struct css_style *style, int align, int justify, struct wb_units *out);
static int computed_columns(const struct css_style *style, struct wb_units *out);
static int computed_units_are(const struct wb_units *units, const char *text);
static int computed_border_image_shorthand(const struct css_style *style, struct wb_units *out);
static int computed_marker_url(const struct vm_string *url, struct wb_units *out);
static int computed_same_url(const struct vm_string *one, const struct vm_string *other);
static int computed_write_text_wrap(const struct css_style *style, struct wb_units *out);
static int computed_write_text_box_edge(const struct css_style *style, struct wb_units *out);
static int computed_write_text_box(const struct css_style *style, struct wb_units *out);
static int computed_write_transform(const struct css_style *style, const struct bind_box *box, int found, struct wb_units *out);
static int computed_write_functions(const struct css_style *style, struct wb_units *out);
static int computed_write_function(const struct css_transform_op *op, struct wb_units *out);
static int computed_write_arguments(const char *name, const double *numbers, size_t count, const char *unit, struct wb_units *out);
static int computed_write_origin(const struct css_style *style, const struct bind_box *box, int found, struct wb_units *out);
static int computed_write_svg(const struct dom_element *element, const struct css_style *style, const struct bind_box *box, int property, struct wb_units *out, int *handled);
static int computed_write_pair(const struct css_length *pair, struct wb_units *out);
static int computed_write_origin_depth(const struct css_style *style, struct wb_units *out);
static int computed_write_matrix(const double *matrix, struct wb_units *out);
static int computed_overflow_axis(int own, int other);
/* The zoom the style being written was laid out in (lengths are reported without it); each thread's own, as above. */
static PORTABLE_THREAD_LOCAL float computed_zoom = 1.0f;
/* The element whose style is being written (its attributes fill attr() in content); NULL when no element is known.  Each thread's own. */
static PORTABLE_THREAD_LOCAL const struct dom_element *computed_owner;
/* Whether the text being written is a transition's key: a color that was currentcolor is written as the keyword.  Each thread's own. */
static PORTABLE_THREAD_LOCAL int computed_keying;

static int computed_logical_property(const struct css_style *style, int property);
static int computed_write_radius(const struct css_style *style, int index, struct wb_units *out);
static int computed_write_content(const struct css_style *style, struct wb_units *out);
static int computed_write_overflow(const struct css_style *style, struct wb_units *out);
static int computed_write_url(const struct vm_string *url, struct wb_units *out);
static int computed_cursor_images(const struct css_cursor_images *images, struct wb_units *out);
static int computed_write_image_set(const struct css_image_set *set, struct wb_units *out);
static int computed_background_image(const struct css_style *style, struct wb_units *out);
static int computed_background_picture(const struct css_background_layer *layer, struct wb_units *out);
static int computed_background_list(const struct css_style *style, int property, struct wb_units *out);
static int computed_background_entry(const struct css_background_layer *layer, int property, struct wb_units *out);
static int computed_mask_list(const struct css_style *style, int property, struct wb_units *out);
static int computed_mask_entry(const struct css_mask_layer *layer, int property, struct wb_units *out);
static int computed_shape_outside(const struct css_shape *shape, int omitted, struct wb_units *out);
static int computed_offset_rotate(const struct css_style *style, struct wb_units *out);
static int computed_offset_path(const struct css_offset_path *path, struct wb_units *out);
static int computed_contain(unsigned contain, struct wb_units *out);
static int computed_control(const struct dom_element *element);
static int computed_clip(const struct css_style *style, struct wb_units *out);
static int computed_shape_circle(const struct css_shape *shape, struct wb_units *out);
static int computed_shape_polygon(const struct css_shape *shape, struct wb_units *out);
static int computed_shape_path(const struct css_shape *shape, struct wb_units *out);
static int computed_shape_inset(const struct css_shape *shape, struct wb_units *out);
static int computed_shape_radius(const struct css_shape *shape, int axis, struct wb_units *out);
static void computed_shape_center(const struct css_shape *shape, int axis, struct css_length *center);
static int computed_write_sides(const struct css_length *const *sides, struct wb_units *out);
static int computed_border_image(const struct css_style *style, int property, struct wb_units *out);
static int computed_length_same(const struct css_length *one, const struct css_length *other);
static int computed_intrinsic(const struct css_style *style, int axis, struct wb_units *out);
static int computed_gradient(const struct css_gradient *gradient, struct wb_units *out);
static int computed_cross_fade(const struct css_gradient *gradient, struct wb_units *out);
static int computed_gradient_geometry(const struct css_gradient *gradient, struct wb_units *out, int *written);
static int computed_gradient_length(const struct css_gradient_length *length, struct wb_units *out);
static int computed_gradient_middle(const struct css_gradient *gradient);
static int computed_gradient_center(const struct css_gradient *gradient, struct wb_units *out);
static int computed_gradient_stop(const struct css_gradient *gradient, unsigned index, struct wb_units *out);
static int computed_needs_quotes(const struct vm_string *family);
static int computed_write_percent(const struct css_length *length, struct wb_units *out);
static int computed_write_calc(uint32_t entry, struct wb_units *out);
static int computed_write_calc_kept(const struct css_calc_kept *calc, struct wb_units *out);
static int computed_write_calc_mix(uint32_t entry, float share, struct wb_units *out);
static int computed_calc_function(const struct css_calc_kept *calc, struct wb_units *out);
static int computed_calc_sum(const struct css_calc_kept *calc, struct wb_units *out);
static int computed_calc_argument(const struct css_calc_kept *calc, int index, struct wb_units *out);
static int computed_calc_terms(const struct css_calc_kept *calc, int first_index, int end_index, struct wb_units *out);
static void computed_calc_gather(const struct css_calc_kept *calc, int index, double *percent, double *px, int *functions);
static int computed_calc_nested(const struct css_calc_kept *calc, int index, int *first, int alone, struct wb_units *out);
static int computed_calc_term(int first, double coefficient, struct wb_units *out);
static int computed_list_type(const struct css_style *style, struct wb_units *out);
static int computed_write_url_quoted(const struct vm_string *text, struct wb_units *out);
static int computed_write_quoted_unit(uint16_t unit, struct wb_units *out);
static int computed_write_cross_fade(const struct vm_string *url, struct wb_units *out);
static int computed_write_url_units(const uint16_t *units, size_t length, struct wb_units *out);
static int computed_write_offset(const struct css_style *style, int side, struct wb_units *out);
static int computed_write_font_family(const struct css_style *style, struct wb_units *out);
static int computed_grid_template(struct bind_window *window, struct dom_element *element, const struct css_style *style, struct wb_units *out);
static int computed_write_tracks(const struct css_track *tracks, int count, const struct css_name_lines *names, struct wb_units *out);
static int computed_anchor_names(const struct css_anchor_names *names, const char *none, struct wb_units *out);
static void computed_line_names(const struct css_name_lines *names, const struct css_track_repeat *repeat, int repeats, int line, struct css_line_names *out);
static void computed_names_add(struct css_line_names *out, const struct css_line_names *from, int first, int end);

static int computed_track_minimum(const struct css_track *track, struct wb_units *out);
static int computed_track_breadth(const struct css_track *track, struct wb_units *out);
static int computed_name(const char *const *names, size_t count, int value, struct wb_units *out);
static int computed_align(int value, unsigned flags, unsigned bit, struct wb_units *out);
static const struct vm_string *computed_pseudo_name(const struct dom_element *element);
static void computed_pseudo_display(struct css_style *style, int pseudo);
static void computed_blockify(struct bind_window *window, struct dom_element *element, struct css_style *style, int pseudo);
static int computed_cascaded_style(struct bind_window *window, struct dom_element *element, struct css_style *style);
static int computed_shown(struct bind_window *window, struct dom_node *node, int opacity, int visibility, int automatic, struct css_style *style, int *shown);
static int computed_length(const struct css_length *length, struct wb_units *out);
static int computed_pixels(double value, struct wb_units *out);
static int computed_number(double value, struct wb_units *out);
static int computed_integer(int value, struct wb_units *out);
static int computed_line_clamp(int count, struct wb_units *out);
static int computed_color(uint32_t color, struct wb_units *out);
static int computed_paint(const struct css_style *style, int slot, const struct vm_string *url, int fallback, int kind, uint32_t color, struct wb_units *out);
static int computed_slot_color(const struct css_style *style, int slot, uint32_t color, int current, struct wb_units *out);
static int computed_slot_keyed_color(const struct css_style *style, int slot, uint32_t color, int current, struct wb_units *out);
static int computed_ascii(const char *ascii, struct wb_units *out);
static int computed_names(const struct vm_string *names, struct wb_units *out);
static int computed_animation_list(const struct css_style *style, int property, struct wb_units *out);
static int computed_decoration_append(struct wb_units *out, const struct wb_units *part);
static int computed_decoration(const struct css_style *style, struct wb_units *out);
static int computed_emphasis_style(const struct css_style *style, struct wb_units *out);
static int computed_touch_action(const struct css_style *style, struct wb_units *out);
static int computed_scroll_snap_type(const struct css_style *style, struct wb_units *out);
static int computed_scroll_snap_align(const struct css_style *style, struct wb_units *out);
static int computed_color_scheme(int bits, struct wb_units *out);
static int computed_animation(const struct css_style *style, struct wb_units *out);
static int computed_timeline_shown(int property);
static int computed_timeline(const struct css_style *style, int property, struct wb_units *out);
static int computed_timeline_name(const struct vm_string *name, struct wb_units *out);
static int computed_timeline_shorthand(struct vm_heap *heap, const struct css_style *style, int property, struct wb_units *out);
static int computed_transition(const struct css_style *style, struct wb_units *out);
static int computed_text_shadow(const struct css_style *style, struct wb_units *out);
static int computed_box_shadow(const struct css_style *style, struct wb_units *out);
static int computed_backdrop_filter(const struct css_style *style, struct wb_units *out);
static int computed_filter_list(const struct css_style *style, const struct css_filter *filters, int count, unsigned current, int slot, struct wb_units *out);

/* The state of a computed declaration, which marks its element's object. */
static const struct vm_cell_type computed_ref_type = { "computed-style", computed_trace, NULL, VM_CELL_FIXED };

/*
 * Properties the style engine does not read but the CSSOM still lists, with
 * the value a computed declaration reports for them: the initial value of
 * the property in a desktop browser.  A page's own setting is not reflected.
 * The table is constant for the life of the program.
 */
struct computed_fallback {
	const char *name;
	const char *value;
};

static const struct computed_fallback computed_fallbacks[] = {
	{ "mask-type", "luminance" },
	/* The caret takes the text color (its value "auto" is currentcolor). */
	{ "caret-color", NULL },
	{ NULL, NULL }
};

/*
 * The properties, in the order item() lists them.  The table is constant
 * for the life of the program.
 */
static const struct computed_entry computed_entries[] = {
	{ "content", COMPUTED_CONTENT },
	{ "quotes", COMPUTED_QUOTES },
	{ "counter-reset", COMPUTED_COUNTER_RESET },
	{ "counter-increment", COMPUTED_COUNTER_INCREMENT },
	{ "counter-set", COMPUTED_COUNTER_SET },
	{ "-webkit-text-stroke-width", COMPUTED_TEXT_STROKE_WIDTH },
	{ "-webkit-text-stroke-color", COMPUTED_TEXT_STROKE_COLOR },
	{ "-webkit-text-fill-color", COMPUTED_TEXT_FILL_COLOR },
	{ "accent-color", COMPUTED_ACCENT_COLOR },
	{ "caret-color", COMPUTED_CARET_COLOR },
	{ "color-scheme", COMPUTED_COLOR_SCHEME },
	{ "touch-action", COMPUTED_TOUCH_ACTION },
	{ "fill", COMPUTED_FILL },
	{ "stroke", COMPUTED_STROKE },
	{ "stroke-width", COMPUTED_STROKE_WIDTH },
	{ "stroke-dashoffset", COMPUTED_STROKE_DASHOFFSET },
	{ "stroke-dasharray", COMPUTED_STROKE_DASHARRAY },
	{ "stop-color", COMPUTED_STOP_COLOR },
	{ "stop-opacity", COMPUTED_STOP_OPACITY },
	{ "fill-opacity", COMPUTED_FILL_OPACITY },
	{ "stroke-opacity", COMPUTED_STROKE_OPACITY },
	{ "flood-color", COMPUTED_FLOOD_COLOR },
	{ "flood-opacity", COMPUTED_FLOOD_OPACITY },
	{ "lighting-color", COMPUTED_LIGHTING_COLOR },
	{ "stroke-miterlimit", COMPUTED_STROKE_MITERLIMIT },
	{ "border-top-left-radius", COMPUTED_RADIUS_FIRST + 0 },
	{ "border-top-right-radius", COMPUTED_RADIUS_FIRST + 1 },
	{ "border-bottom-right-radius", COMPUTED_RADIUS_FIRST + 2 },
	{ "border-bottom-left-radius", COMPUTED_RADIUS_FIRST + 3 },
	{ "border-start-start-radius", COMPUTED_RADIUS_FIRST + 4 },
	{ "border-start-end-radius", COMPUTED_RADIUS_FIRST + 5 },
	{ "border-end-end-radius", COMPUTED_RADIUS_FIRST + 6 },
	{ "border-end-start-radius", COMPUTED_RADIUS_FIRST + 7 },
	{ "inline-size", COMPUTED_SIZE_FIRST + 0 },
	{ "block-size", COMPUTED_SIZE_FIRST + 1 },
	{ "min-inline-size", COMPUTED_SIZE_FIRST + 2 },
	{ "min-block-size", COMPUTED_SIZE_FIRST + 3 },
	{ "max-inline-size", COMPUTED_SIZE_FIRST + 4 },
	{ "max-block-size", COMPUTED_SIZE_FIRST + 5 },
	{ "margin-inline-start", COMPUTED_LOGICAL_FIRST + 0 },
	{ "margin-inline-end", COMPUTED_LOGICAL_FIRST + 1 },
	{ "margin-block-start", COMPUTED_LOGICAL_FIRST + 2 },
	{ "margin-block-end", COMPUTED_LOGICAL_FIRST + 3 },
	{ "padding-inline-start", COMPUTED_LOGICAL_FIRST + 4 },
	{ "padding-inline-end", COMPUTED_LOGICAL_FIRST + 5 },
	{ "padding-block-start", COMPUTED_LOGICAL_FIRST + 6 },
	{ "padding-block-end", COMPUTED_LOGICAL_FIRST + 7 },
	{ "inset-inline-start", COMPUTED_LOGICAL_FIRST + 8 },
	{ "inset-inline-end", COMPUTED_LOGICAL_FIRST + 9 },
	{ "inset-block-start", COMPUTED_LOGICAL_FIRST + 10 },
	{ "inset-block-end", COMPUTED_LOGICAL_FIRST + 11 },
	{ "border-inline-start-width", COMPUTED_LOGICAL_FIRST + 12 },
	{ "border-inline-end-width", COMPUTED_LOGICAL_FIRST + 13 },
	{ "border-block-start-width", COMPUTED_LOGICAL_FIRST + 14 },
	{ "border-block-end-width", COMPUTED_LOGICAL_FIRST + 15 },
	{ "border-inline-start-style", COMPUTED_LOGICAL_FIRST + 16 },
	{ "border-inline-end-style", COMPUTED_LOGICAL_FIRST + 17 },
	{ "border-block-start-style", COMPUTED_LOGICAL_FIRST + 18 },
	{ "border-block-end-style", COMPUTED_LOGICAL_FIRST + 19 },
	{ "border-inline-start-color", COMPUTED_LOGICAL_FIRST + 20 },
	{ "border-inline-end-color", COMPUTED_LOGICAL_FIRST + 21 },
	{ "border-block-start-color", COMPUTED_LOGICAL_FIRST + 22 },
	{ "border-block-end-color", COMPUTED_LOGICAL_FIRST + 23 },
	{ "scroll-margin-inline-start", COMPUTED_LOGICAL_FIRST + 24 },
	{ "scroll-margin-inline-end", COMPUTED_LOGICAL_FIRST + 25 },
	{ "scroll-margin-block-start", COMPUTED_LOGICAL_FIRST + 26 },
	{ "scroll-margin-block-end", COMPUTED_LOGICAL_FIRST + 27 },
	{ "scroll-padding-inline-start", COMPUTED_LOGICAL_FIRST + 28 },
	{ "scroll-padding-inline-end", COMPUTED_LOGICAL_FIRST + 29 },
	{ "scroll-padding-block-start", COMPUTED_LOGICAL_FIRST + 30 },
	{ "scroll-padding-block-end", COMPUTED_LOGICAL_FIRST + 31 },
	{ "scroll-margin-top", COMPUTED_SCROLL_MARGIN_TOP },
	{ "scroll-margin-right", COMPUTED_SCROLL_MARGIN_RIGHT },
	{ "scroll-margin-bottom", COMPUTED_SCROLL_MARGIN_BOTTOM },
	{ "scroll-margin-left", COMPUTED_SCROLL_MARGIN_LEFT },
	{ "scroll-padding-top", COMPUTED_SCROLL_PADDING_TOP },
	{ "scroll-padding-right", COMPUTED_SCROLL_PADDING_RIGHT },
	{ "scroll-padding-bottom", COMPUTED_SCROLL_PADDING_BOTTOM },
	{ "scroll-padding-left", COMPUTED_SCROLL_PADDING_LEFT },
	{ "column-rule-width", COMPUTED_COLUMN_RULE_WIDTH },
	{ "column-rule-style", COMPUTED_COLUMN_RULE_STYLE },
	{ "column-rule-color", COMPUTED_COLUMN_RULE_COLOR },
	{ "contain-intrinsic-width", COMPUTED_CONTAIN_INTRINSIC_WIDTH },
	{ "contain-intrinsic-height", COMPUTED_CONTAIN_INTRINSIC_HEIGHT },
	{ "contain-intrinsic-size", COMPUTED_CONTAIN_INTRINSIC_SIZE },
	{ "contain-intrinsic-inline-size", COMPUTED_CONTAIN_INTRINSIC_INLINE_SIZE },
	{ "contain-intrinsic-block-size", COMPUTED_CONTAIN_INTRINSIC_BLOCK_SIZE },
	{ "overflow-clip-margin", COMPUTED_OVERFLOW_CLIP_MARGIN },
	{ "x", COMPUTED_SVG_X },
	{ "y", COMPUTED_SVG_Y },
	{ "cx", COMPUTED_SVG_CX },
	{ "cy", COMPUTED_SVG_CY },
	{ "r", COMPUTED_SVG_R },
	{ "rx", COMPUTED_SVG_RX },
	{ "ry", COMPUTED_SVG_RY },
	{ "scroll-snap-type", COMPUTED_SCROLL_SNAP_TYPE },
	{ "scroll-snap-align", COMPUTED_SCROLL_SNAP_ALIGN },
	{ "scroll-snap-stop", COMPUTED_SCROLL_SNAP_STOP },
	{ "overscroll-behavior-x", COMPUTED_OVERSCROLL_X },
	{ "overscroll-behavior-y", COMPUTED_OVERSCROLL_Y },
	{ "overscroll-behavior-inline", COMPUTED_OVERSCROLL_INLINE },
	{ "overscroll-behavior-block", COMPUTED_OVERSCROLL_BLOCK },
	{ "scrollbar-width", COMPUTED_SCROLLBAR_WIDTH },
	{ "scrollbar-gutter", COMPUTED_SCROLLBAR_GUTTER },
	{ "scroll-behavior", COMPUTED_SCROLL_BEHAVIOR },
	{ "display", COMPUTED_DISPLAY },
	{ "position", COMPUTED_POSITION },
	{ "float", COMPUTED_FLOAT },
	{ "clear", COMPUTED_CLEAR },
	{ "visibility", COMPUTED_VISIBILITY },
	{ "overflow-x", COMPUTED_OVERFLOW_X },
	{ "overflow-y", COMPUTED_OVERFLOW_Y },
	{ "overflow-inline", COMPUTED_OVERFLOW_INLINE },
	{ "overflow-block", COMPUTED_OVERFLOW_BLOCK },
	{ "box-sizing", COMPUTED_BOX_SIZING },
	{ "box-decoration-break", COMPUTED_BOX_DECORATION_BREAK },
	{ "-webkit-box-decoration-break", COMPUTED_BOX_DECORATION_BREAK },
	{ "content-visibility", COMPUTED_CONTENT_VISIBILITY },
	{ "width", COMPUTED_WIDTH },
	{ "height", COMPUTED_HEIGHT },
	{ "min-width", COMPUTED_MIN_WIDTH },
	{ "min-height", COMPUTED_MIN_HEIGHT },
	{ "max-width", COMPUTED_MAX_WIDTH },
	{ "max-height", COMPUTED_MAX_HEIGHT },
	{ "margin-top", COMPUTED_MARGIN_TOP },
	{ "margin-right", COMPUTED_MARGIN_RIGHT },
	{ "margin-bottom", COMPUTED_MARGIN_BOTTOM },
	{ "margin-left", COMPUTED_MARGIN_LEFT },
	{ "padding-top", COMPUTED_PADDING_TOP },
	{ "padding-right", COMPUTED_PADDING_RIGHT },
	{ "padding-bottom", COMPUTED_PADDING_BOTTOM },
	{ "padding-left", COMPUTED_PADDING_LEFT },
	{ "top", COMPUTED_TOP },
	{ "right", COMPUTED_RIGHT },
	{ "bottom", COMPUTED_BOTTOM },
	{ "left", COMPUTED_LEFT },
	{ "border-top-width", COMPUTED_BORDER_TOP_WIDTH },
	{ "border-right-width", COMPUTED_BORDER_RIGHT_WIDTH },
	{ "border-bottom-width", COMPUTED_BORDER_BOTTOM_WIDTH },
	{ "border-left-width", COMPUTED_BORDER_LEFT_WIDTH },
	{ "border-top-style", COMPUTED_BORDER_TOP_STYLE },
	{ "border-right-style", COMPUTED_BORDER_RIGHT_STYLE },
	{ "border-bottom-style", COMPUTED_BORDER_BOTTOM_STYLE },
	{ "border-left-style", COMPUTED_BORDER_LEFT_STYLE },
	{ "border-top-color", COMPUTED_BORDER_TOP_COLOR },
	{ "border-right-color", COMPUTED_BORDER_RIGHT_COLOR },
	{ "border-bottom-color", COMPUTED_BORDER_BOTTOM_COLOR },
	{ "border-left-color", COMPUTED_BORDER_LEFT_COLOR },
	{ "border-image-source", COMPUTED_BORDER_IMAGE_SOURCE },
	{ "border-image-slice", COMPUTED_BORDER_IMAGE_SLICE },
	{ "border-image-width", COMPUTED_BORDER_IMAGE_WIDTH },
	{ "border-image-outset", COMPUTED_BORDER_IMAGE_OUTSET },
	{ "border-image-repeat", COMPUTED_BORDER_IMAGE_REPEAT },
	{ "color", COMPUTED_COLOR },
	{ "background-color", COMPUTED_BACKGROUND_COLOR },
	{ "background-image", COMPUTED_BACKGROUND_IMAGE },
	{ "background-repeat", COMPUTED_BACKGROUND_REPEAT },
	{ "background-attachment", COMPUTED_BACKGROUND_ATTACHMENT },
	{ "background-clip", COMPUTED_BACKGROUND_CLIP },
	{ "background-origin", COMPUTED_BACKGROUND_ORIGIN },
	{ "background-position", COMPUTED_BACKGROUND_POSITION },
	{ "background-size", COMPUTED_BACKGROUND_SIZE },
	{ "mask", COMPUTED_MASK },
	{ "mask-image", COMPUTED_MASK_IMAGE },
	{ "mask-repeat", COMPUTED_MASK_REPEAT },
	{ "mask-position", COMPUTED_MASK_POSITION },
	{ "mask-size", COMPUTED_MASK_SIZE },
	{ "mask-origin", COMPUTED_MASK_ORIGIN },
	{ "mask-clip", COMPUTED_MASK_CLIP },
	{ "mask-composite", COMPUTED_MASK_COMPOSITE },
	{ "mask-mode", COMPUTED_MASK_MODE },
	{ "-webkit-mask-position-x", COMPUTED_MASK_POSITION_X },
	{ "-webkit-mask-position-y", COMPUTED_MASK_POSITION_Y },
	{ "opacity", COMPUTED_OPACITY },
	{ "box-shadow", COMPUTED_BOX_SHADOW },
	{ "text-shadow", COMPUTED_TEXT_SHADOW },
	{ "backdrop-filter", COMPUTED_BACKDROP_FILTER },
	{ "filter", COMPUTED_FILTER },
	{ "z-index", COMPUTED_Z_INDEX },
	{ "font", COMPUTED_FONT },
	{ "background", COMPUTED_BACKGROUND },
	{ "font-size", COMPUTED_FONT_SIZE },
	{ "font-weight", COMPUTED_FONT_WEIGHT },
	{ "font-style", COMPUTED_FONT_STYLE },
	{ "font-family", COMPUTED_FONT_FAMILY },
	{ "line-height", COMPUTED_LINE_HEIGHT },
	{ "text-align", COMPUTED_TEXT_ALIGN },
	{ "text-align-last", COMPUTED_TEXT_ALIGN_LAST },
	{ "text-indent", COMPUTED_TEXT_INDENT },
	{ "letter-spacing", COMPUTED_LETTER_SPACING },
	{ "word-spacing", COMPUTED_WORD_SPACING },
	{ "direction", COMPUTED_DIRECTION },
	{ "writing-mode", COMPUTED_WRITING_MODE },
	{ "text-orientation", COMPUTED_TEXT_ORIENTATION },
	{ "text-combine-upright", COMPUTED_TEXT_COMBINE_UPRIGHT },
	{ "unicode-bidi", COMPUTED_UNICODE_BIDI },
	{ "text-transform", COMPUTED_TEXT_TRANSFORM },
	{ "white-space-collapse", COMPUTED_WHITE_SPACE_COLLAPSE },
	{ "text-wrap-mode", COMPUTED_TEXT_WRAP_MODE },
	{ "text-wrap-style", COMPUTED_TEXT_WRAP_STYLE },
	{ "text-spacing-trim", COMPUTED_TEXT_SPACING_TRIM },
	{ "text-box-edge", COMPUTED_TEXT_BOX_EDGE },
	{ "text-box-trim", COMPUTED_TEXT_BOX_TRIM },
	{ "resize", COMPUTED_RESIZE },
	{ "text-rendering", COMPUTED_TEXT_RENDERING },
	{ "print-color-adjust", COMPUTED_PRINT_COLOR_ADJUST },
	{ "-webkit-font-smoothing", COMPUTED_FONT_SMOOTHING },
	{ "forced-color-adjust", COMPUTED_FORCED_COLOR_ADJUST },
	{ "empty-cells", COMPUTED_EMPTY_CELLS },
	{ "text-size-adjust", COMPUTED_TEXT_SIZE_ADJUST },
	{ "font-optical-sizing", COMPUTED_FONT_OPTICAL_SIZING },
	{ "text-overflow", COMPUTED_TEXT_OVERFLOW },
	{ "word-break", COMPUTED_WORD_BREAK },
	{ "hyphens", COMPUTED_HYPHENS },
	{ "overflow-wrap", COMPUTED_OVERFLOW_WRAP },
	{ "ruby-position", COMPUTED_RUBY_POSITION },
	{ "ruby-align", COMPUTED_RUBY_ALIGN },
	{ "ruby-overhang", COMPUTED_RUBY_OVERHANG },
	{ "math-style", COMPUTED_MATH_STYLE },
	{ "math-depth", COMPUTED_MATH_DEPTH },
	{ "math-shift", COMPUTED_MATH_SHIFT },
	{ "cursor", COMPUTED_CURSOR },
	{ "pointer-events", COMPUTED_POINTER_EVENTS },
	{ "user-select", COMPUTED_USER_SELECT },
	{ "image-rendering", COMPUTED_IMAGE_RENDERING },
	{ "vertical-align", COMPUTED_VERTICAL_ALIGN },
	{ "list-style-type", COMPUTED_LIST_STYLE_TYPE },
	{ "list-style-image", COMPUTED_LIST_STYLE_IMAGE },
	{ "list-style-position", COMPUTED_LIST_STYLE_POSITION },
	{ "border-collapse", COMPUTED_BORDER_COLLAPSE },
	{ "caption-side", COMPUTED_CAPTION_SIDE },
	{ "table-layout", COMPUTED_TABLE_LAYOUT },
	{ "column-count", COMPUTED_COLUMN_COUNT },
	{ "column-width", COMPUTED_COLUMN_WIDTH },
	{ "column-fill", COMPUTED_COLUMN_FILL },
	{ "column-span", COMPUTED_COLUMN_SPAN },
	{ "break-before", COMPUTED_BREAK_BEFORE },
	{ "break-after", COMPUTED_BREAK_AFTER },
	{ "break-inside", COMPUTED_BREAK_INSIDE },
	{ "orphans", COMPUTED_ORPHANS },
	{ "widows", COMPUTED_WIDOWS },
	{ "-webkit-line-clamp", COMPUTED_LINE_CLAMP },
	{ "-webkit-box-orient", COMPUTED_BOX_ORIENT },
	{ "tab-size", COMPUTED_TAB_SIZE },
	{ "flex-direction", COMPUTED_FLEX_DIRECTION },
	{ "flex-wrap", COMPUTED_FLEX_WRAP },
	{ "flex-grow", COMPUTED_FLEX_GROW },
	{ "flex-shrink", COMPUTED_FLEX_SHRINK },
	{ "flex-basis", COMPUTED_FLEX_BASIS },
	{ "justify-content", COMPUTED_JUSTIFY_CONTENT },
	{ "justify-items", COMPUTED_JUSTIFY_ITEMS },
	{ "place-items", COMPUTED_PLACE_ITEMS },
	{ "border-image", COMPUTED_BORDER_IMAGE },
	{ "-webkit-border-image", COMPUTED_BORDER_IMAGE },
	{ "columns", COMPUTED_COLUMNS },
	{ "-webkit-columns", COMPUTED_COLUMNS },
	{ "place-content", COMPUTED_PLACE_CONTENT },
	{ "place-self", COMPUTED_PLACE_SELF },
	{ "-webkit-text-stroke", COMPUTED_TEXT_STROKE },
	{ "-webkit-column-rule", COMPUTED_COLUMN_RULE },
	{ "line-break", COMPUTED_LINE_BREAK },
	{ "-webkit-line-break", COMPUTED_LINE_BREAK },
	{ "marker", COMPUTED_MARKER },
	{ "marker-start", COMPUTED_MARKER_START },
	{ "marker-mid", COMPUTED_MARKER_MID },
	{ "marker-end", COMPUTED_MARKER_END },
	{ "align-items", COMPUTED_ALIGN_ITEMS },
	{ "align-self", COMPUTED_ALIGN_SELF },
	{ "justify-self", COMPUTED_JUSTIFY_SELF },
	{ "align-content", COMPUTED_ALIGN_CONTENT },
	{ "order", COMPUTED_ORDER },
	{ "row-gap", COMPUTED_ROW_GAP },
	{ "column-gap", COMPUTED_COLUMN_GAP },
	{ "gap", COMPUTED_GAP },
	{ "outline", COMPUTED_OUTLINE },
	{ "outline-width", COMPUTED_OUTLINE_WIDTH },
	{ "outline-style", COMPUTED_OUTLINE_STYLE },
	{ "outline-color", COMPUTED_OUTLINE_COLOR },
	{ "outline-offset", COMPUTED_OUTLINE_OFFSET },
	{ "transform", COMPUTED_TRANSFORM },
	{ "transform-origin", COMPUTED_TRANSFORM_ORIGIN },
	{ "transform-box", COMPUTED_TRANSFORM_BOX },
	{ "perspective", COMPUTED_PERSPECTIVE },
	{ "perspective-origin", COMPUTED_PERSPECTIVE_ORIGIN },
	{ "offset-rotate", COMPUTED_OFFSET_ROTATE },
	{ "offset-path", COMPUTED_OFFSET_PATH },
	{ "offset-distance", COMPUTED_OFFSET_DISTANCE },
	{ "offset-position", COMPUTED_OFFSET_POSITION },
	{ "offset-anchor", COMPUTED_OFFSET_ANCHOR },
	{ "translate", COMPUTED_TRANSLATE },
	{ "rotate", COMPUTED_ROTATE },
	{ "scale", COMPUTED_SCALE },
	{ "grid-template-columns", COMPUTED_GRID_TEMPLATE_COLUMNS },
	{ "grid-template-rows", COMPUTED_GRID_TEMPLATE_ROWS },
	{ "grid-auto-flow", COMPUTED_GRID_AUTO_FLOW },
	{ "grid-auto-columns", COMPUTED_GRID_AUTO_COLUMNS },
	{ "grid-auto-rows", COMPUTED_GRID_AUTO_ROWS },
	{ "grid-template-areas", COMPUTED_GRID_TEMPLATE_AREAS },
	{ "grid-row-start", COMPUTED_GRID_ROW_START },
	{ "grid-row-end", COMPUTED_GRID_ROW_END },
	{ "grid-column-start", COMPUTED_GRID_COLUMN_START },
	{ "grid-column-end", COMPUTED_GRID_COLUMN_END },
	{ "anchor-name", COMPUTED_ANCHOR_NAME },
	{ "position-anchor", COMPUTED_POSITION_ANCHOR },
	{ "anchor-scope", COMPUTED_ANCHOR_SCOPE },
	{ "position-area", COMPUTED_POSITION_AREA },
	{ "position-try-fallbacks", COMPUTED_POSITION_TRY_FALLBACKS },
	{ "position-try-order", COMPUTED_POSITION_TRY_ORDER },
	{ "position-visibility", COMPUTED_POSITION_VISIBILITY },
	{ "view-transition-name", COMPUTED_VIEW_TRANSITION_NAME },
	{ "view-transition-class", COMPUTED_VIEW_TRANSITION_CLASS },
	{ "animation-name", COMPUTED_ANIMATION_NAME },
	{ "animation-duration", COMPUTED_ANIMATION_DURATION },
	{ "animation-delay", COMPUTED_ANIMATION_DELAY },
	{ "animation-play-state", COMPUTED_ANIMATION_PLAY_STATE },
	{ "animation-iteration-count", COMPUTED_ANIMATION_ITERATION_COUNT },
	{ "animation-direction", COMPUTED_ANIMATION_DIRECTION },
	{ "isolation", COMPUTED_ISOLATION },
	{ "overlay", COMPUTED_OVERLAY },
	{ "animation-timing-function", COMPUTED_ANIMATION_TIMING_FUNCTION },
	{ "transition-property", COMPUTED_TRANSITION_PROPERTY },
	{ "transition-duration", COMPUTED_TRANSITION_DURATION },
	{ "transition-delay", COMPUTED_TRANSITION_DELAY },
	{ "transition-timing-function", COMPUTED_TRANSITION_TIMING_FUNCTION },
	{ "transition-behavior", COMPUTED_TRANSITION_BEHAVIOR },
	{ "animation-fill-mode", COMPUTED_ANIMATION_FILL_MODE },
	{ "animation-composition", COMPUTED_ANIMATION_COMPOSITION },
	{ "animation-timeline", COMPUTED_ANIMATION_TIMELINE },
	{ "animation-range-start", COMPUTED_ANIMATION_RANGE_START },
	{ "animation-range-end", COMPUTED_ANIMATION_RANGE_END },
	{ "scroll-timeline-name", COMPUTED_SCROLL_TIMELINE_NAME },
	{ "scroll-timeline-axis", COMPUTED_SCROLL_TIMELINE_AXIS },
	{ "view-timeline-name", COMPUTED_VIEW_TIMELINE_NAME },
	{ "view-timeline-axis", COMPUTED_VIEW_TIMELINE_AXIS },
	{ "view-timeline-inset", COMPUTED_VIEW_TIMELINE_INSET },
	{ "timeline-scope", COMPUTED_TIMELINE_SCOPE },
	{ "mix-blend-mode", COMPUTED_MIX_BLEND_MODE },
	{ "zoom", COMPUTED_ZOOM },
	{ "text-decoration", COMPUTED_TEXT_DECORATION },
	{ "text-decoration-line", COMPUTED_TEXT_DECORATION_LINE },
	{ "text-decoration-style", COMPUTED_TEXT_DECORATION_STYLE },
	{ "text-decoration-skip-ink", COMPUTED_TEXT_DECORATION_SKIP_INK },
	{ "text-decoration-color", COMPUTED_TEXT_DECORATION_COLOR },
	{ "text-emphasis-color", COMPUTED_TEXT_EMPHASIS_COLOR },
	{ "text-emphasis-position", COMPUTED_TEXT_EMPHASIS_POSITION },
	{ "text-emphasis-style", COMPUTED_TEXT_EMPHASIS_STYLE },
	{ "shape-margin", COMPUTED_SHAPE_MARGIN },
	{ "shape-image-threshold", COMPUTED_SHAPE_IMAGE_THRESHOLD },
	{ "shape-outside", COMPUTED_SHAPE_OUTSIDE },
	{ "object-position", COMPUTED_OBJECT_POSITION },
	{ "appearance", COMPUTED_APPEARANCE },
	{ "field-sizing", COMPUTED_FIELD_SIZING },
	{ "aspect-ratio", COMPUTED_ASPECT_RATIO },
	{ "clip", COMPUTED_CLIP },
	{ "clip-path", COMPUTED_CLIP_PATH },
	{ "clip-rule", COMPUTED_CLIP_RULE },
	{ "mask-type", COMPUTED_MASK_TYPE },
	{ "contain", COMPUTED_CONTAIN },
	{ "container-name", COMPUTED_CONTAINER_NAME },
	{ "container-type", COMPUTED_CONTAINER_TYPE },
	{ "dominant-baseline", COMPUTED_DOMINANT_BASELINE },
	{ "fill-rule", COMPUTED_FILL_RULE },
	{ "object-fit", COMPUTED_OBJECT_FIT },
	{ "overflow-anchor", COMPUTED_OVERFLOW_ANCHOR },
	{ "backface-visibility", COMPUTED_BACKFACE_VISIBILITY },
	{ "transform-style", COMPUTED_TRANSFORM_STYLE },
	{ "stroke-linecap", COMPUTED_STROKE_LINECAP },
	{ "stroke-linejoin", COMPUTED_STROKE_LINEJOIN },
	{ "text-anchor", COMPUTED_TEXT_ANCHOR },
	{ "text-decoration-thickness", COMPUTED_TEXT_DECORATION_THICKNESS },
	{ "text-underline-offset", COMPUTED_TEXT_UNDERLINE_OFFSET },
	{ "will-change", COMPUTED_WILL_CHANGE },
	{ "font-stretch", COMPUTED_FONT_STRETCH },
	{ "font-feature-settings", COMPUTED_FONT_FEATURE_SETTINGS },
	{ "font-kerning", COMPUTED_FONT_KERNING },
	{ "font-variation-settings", COMPUTED_FONT_VARIATION_SETTINGS },
	{ "font-size-adjust", COMPUTED_FONT_SIZE_ADJUST },
	{ "font-palette", COMPUTED_FONT_PALETTE },
	{ "font-variant-ligatures", COMPUTED_FONT_VARIANT_LIGATURES },
	{ "font-variant-caps", COMPUTED_FONT_VARIANT_CAPS },
	{ "font-variant-alternates", COMPUTED_FONT_VARIANT_ALTERNATES },
	{ "font-variant-numeric", COMPUTED_FONT_VARIANT_NUMERIC },
	{ "font-variant-east-asian", COMPUTED_FONT_VARIANT_EAST_ASIAN },
	{ "font-variant-position", COMPUTED_FONT_VARIANT_POSITION },
	{ "font-variant-emoji", COMPUTED_FONT_VARIANT_EMOJI },
	{ "font-variant", COMPUTED_FONT_VARIANT },
	{ "font-language-override", COMPUTED_FONT_LANGUAGE_OVERRIDE },
	{ NULL, 0 }
};

/* The names of background-attachment, by enum css_background_attachment. */
static const char *const computed_attachments[] = { "scroll", "fixed", "local" };

/* The names of background-origin, by the style's number for it. */
static const char *const computed_origins[] = { "padding-box", "border-box", "content-box" };

/* The names of background-clip, by the style's number for it. */
static const char *const computed_clips[] = { "border-box", "padding-box", "content-box", "text" };
static const char *const computed_mask_boxes[] = { "border-box", "padding-box", "content-box", "no-clip" };
static const char *const computed_mask_composites[] = { "add", "subtract", "intersect", "exclude" };
static const char *const computed_mask_modes[] = { "match-source", "alpha", "luminance" };
static const char *const computed_mask_types[] = { "luminance", "alpha" };

/* The names of the reference boxes of shape-outside and clip-path, by enum css_shape_box. */
static const char *const computed_shape_boxes[] = {
	"margin-box", "border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box"
};

/* The names of object-fit, by enum css_object_fit. */
static const char *const computed_object_fits[] = { "fill", "contain", "cover", "none", "scale-down" };

/* The names of overflow-anchor, by enum css_overflow_anchor. */
static const char *const computed_overflow_anchors[] = { "auto", "none" };

/* The names of backface-visibility and of transform-style, by the style's number for each. */
static const char *const computed_backface_visibilities[] = { "visible", "hidden" };
static const char *const computed_transform_styles[] = { "flat", "preserve-3d" };

/* The names of transform-box, by enum css_transform_box. */
static const char *const computed_transform_boxes[] = { "view-box", "content-box", "border-box", "fill-box", "stroke-box" };

/* The names of container-type, by enum css_container_type. */
static const char *const computed_container_types[] = { "normal", "inline-size", "size" };

/* The names of the SVG keywords, by the style's numbers for them (css_style): stroke-linecap, stroke-linejoin, fill-rule, text-anchor and dominant-baseline. */
static const char *const computed_linecaps[] = { "butt", "round", "square" };
static const char *const computed_linejoins[] = { "miter", "round", "bevel" };
static const char *const computed_fill_rules[] = { "nonzero", "evenodd" };
static const char *const computed_text_anchors[] = { "start", "middle", "end" };
static const char *const computed_baselines[] = {
	"auto", "alphabetic", "middle", "central", "hanging", "mathematical", "ideographic", "text-before-edge", "text-after-edge"
};

/* The names of display, by enum css_display. */
static const char *const computed_displays[] = {
	"inline", "block", "inline-block", "list-item", "none", "table", "table-row", "table-cell", "flex", "contents", "grid",
	"table-row-group", "table-caption", "inline-table", "table-column", "inline-grid", "inline-flex"
};

/* The names of position, by enum css_position. */
static const char *const computed_positions[] = { "static", "relative", "absolute", "fixed", "sticky" };

/* The names of float and clear, by enum css_float. */
static const char *const computed_floats[] = { "none", "left", "right", "both" };

/* The names of visibility. */
static const char *const computed_visibilities[] = { "visible", "hidden", "collapse" };

/* The names of pointer-events, by its computed number (the SVG values compute to auto here). */
static const char *const computed_pointer_events[] = {
	"auto", "none", "visiblepainted", "visiblefill", "visiblestroke", "visible", "painted", "fill", "stroke", "all", "bounding-box"
};

/* The names of user-select, by its computed number (css_user_select). */
static const char *const computed_user_selects[] = { "auto", "text", "none", "all" };

/* The names of image-rendering, by its computed number. */
static const char *const computed_image_renderings[] = { "auto", "pixelated", "crisp-edges", "-webkit-optimize-contrast" };

/* The names of overflow, by enum css_overflow. */
static const char *const computed_overflows[] = { "visible", "hidden", "clip", "scroll", "auto" };

/* The names of overscroll-behavior (CSS_OVERSCROLL_*), scrollbar-width (CSS_SCROLLBAR_*) and scrollbar-gutter (CSS_GUTTER_*). */
static const char *const computed_overscrolls[] = { "auto", "contain", "none", "chain" };
static const char *const computed_scrollbar_widths[] = { "auto", "thin", "none" };
static const char *const computed_scrollbar_gutters[] = { "auto", "stable", "stable both-edges" };

/* The names of a radial gradient's size keywords, by enum css_gradient_extent (the first stands for an explicit size and is never written). */
static const char *const computed_extents[] = { "", "closest-side", "closest-corner", "farthest-side", "farthest-corner" };

/* What computed_style_take's layout_bound is for a style whose custom properties are read. */
#define COMPUTED_STYLE_CUSTOM	2

/* How many items of a shadow or filter list the kind of its value for a transition tells the sorts of (bind_computed_smooth). */
#define COMPUTED_KIND_ITEMS	8

/* The reserved color a gradient stop keeps for currentcolor (the cascade's encoding, css/internal.h). */
#define COMPUTED_CURRENT_COLOR 0x00000001U

/* The names of box-sizing, by enum css_box_sizing. */
static const char *const computed_box_sizings[] = { "content-box", "border-box" };

/* The names of box-decoration-break, by enum css_box_decoration_break. */
static const char *const computed_box_decoration_breaks[] = { "slice", "clone" };

/* The names of content-visibility. */
static const char *const computed_content_visibilities[] = { "visible", "auto", "hidden" };

/* The names of the border styles, by enum css_border_style. */
static const char *const computed_border_styles[] = { "none", "solid", "dashed", "dotted", "double", "inset", "outset", "groove", "ridge", "hidden" };

/* The names of text-align, by enum css_text_align. */
static const char *const computed_text_aligns[] = { "start", "left", "right", "center", "justify", "end" };

/* The names of direction, by enum css_direction. */
static const char *const computed_directions[] = { "ltr", "rtl" };

/* The names of unicode-bidi, by enum css_unicode_bidi. */
static const char *const computed_unicode_bidis[] = { "normal", "embed", "isolate", "bidi-override", "isolate-override", "plaintext" };

/* The writing mode names, by enum css_writing_mode. */
static const char *const computed_writing_modes[] = { "horizontal-tb", "vertical-lr", "vertical-rl" };

/* What a computed font-size-adjust writes before its ratio, by enum css_font_adjust (none, and the default ex-height: nothing). */
static const char *const computed_font_adjusts[] = { "", "", "cap-height ", "ch-width ", "ic-width ", "ic-height " };

/* The keywords of field-sizing, by enum css_field_sizing. */
static const char *const computed_field_sizings[] = { "fixed", "content" };

/* The keywords of font-palette, by enum css_font_palette (a named one is written as its name). */
static const char *const computed_font_palettes[] = { "normal", "light", "dark" };

/* The kerning names, by enum css_font_kerning. */
static const char *const computed_font_kernings[] = { "auto", "normal", "none" };

/* The text orientation names, by enum css_text_orientation. */
static const char *const computed_text_orientations[] = { "mixed", "upright", "sideways" };

/* The text combine names, by enum css_text_combine. */
static const char *const computed_text_combines[] = { "none", "all" };

/* The canonical cursor names, indexed by enum css_cursor for computed serialization. */
static const char *const computed_cursors[] = {
	"auto",
	"default",
	"none",
	"context-menu",
	"help",
	"pointer",
	"progress",
	"wait",
	"cell",
	"crosshair",
	"text",
	"vertical-text",
	"alias",
	"copy",
	"move",
	"no-drop",
	"not-allowed",
	"e-resize",
	"n-resize",
	"ne-resize",
	"nw-resize",
	"s-resize",
	"se-resize",
	"sw-resize",
	"w-resize",
	"ew-resize",
	"ns-resize",
	"nesw-resize",
	"nwse-resize",
	"col-resize",
	"row-resize",
	"all-scroll",
	"grab",
	"grabbing",
	"zoom-in",
	"zoom-out",
};

/* The resolved CSS2 transform names follow the native computed keyword enum. */
static const char *const computed_text_transforms[] = { "none", "capitalize", "uppercase", "lowercase", "math-auto" };

/* The names of text-overflow, -webkit-box-orient, word-break, overflow-wrap and hyphens, by their enums in css.h. */
static const char *const computed_text_overflows[] = { "clip", "ellipsis" };
static const char *const computed_box_orients[] = { "horizontal", "vertical" };
static const char *const computed_word_breaks[] = { "normal", "break-all", "keep-all", "break-word", "auto-phrase" };
static const char *const computed_overflow_wraps[] = { "normal", "break-word", "anywhere" };
static const char *const computed_hyphens[] = { "none", "manual", "auto" };

/* The names of ruby-position, ruby-align and ruby-overhang, by their enums in css.h. */
static const char *const computed_ruby_positions[] = { "over", "under" };
static const char *const computed_ruby_aligns[] = { "space-around", "start", "center", "space-between" };
static const char *const computed_ruby_overhangs[] = { "auto", "none", "spaces" };

/* The names of math-style and math-shift, by their enum in css.h. */
static const char *const computed_math_styles[] = { "normal", "compact" };

/* The text decoration keyword names follow their computed enums. */
static const char *const computed_decoration_styles[] = { "solid", "double", "dotted", "dashed", "wavy" };
static const char *const computed_decoration_skip_inks[] = { "auto", "none", "all" };

/* The names of white-space, by enum css_white_space. */
static const char *const computed_white_spaces[] = {
	"normal", "pre-wrap", "pre-line", "break-spaces", "nowrap", "pre", "preserve-breaks nowrap", "break-spaces nowrap"
};

/* The names of white-space-collapse, by the collapse part of enum css_white_space, and of text-wrap-style. */
static const char *const computed_white_collapses[] = { "collapse", "preserve", "preserve-breaks", "break-spaces" };
static const char *const computed_wrap_styles[] = { "auto", "balance", "stable", "pretty" };
static const char *const computed_line_breaks[] = { "auto", "loose", "normal", "strict", "anywhere" };

/* The names of text-box-trim, by its css_text_box_trim bits, and of a text-box-edge metric, by enum css_text_box_edge. */
static const char *const computed_box_trims[] = { "none", "trim-start", "trim-end", "trim-both" };
static const char *const computed_box_metrics[] = { "auto", "text", "cap", "ex", "alphabetic" };

/* The names of text-spacing-trim, by enum css_text_spacing_trim. */
static const char *const computed_spacing_trims[] = { "normal", "space-all", "space-first", "trim-start" };

/* The names of the keyword properties of enum css_hint, by the numbers their parsed keywords have. */
static const char *const computed_resizes[] = { "none", "both", "horizontal", "vertical", "block", "inline" };
static const char *const computed_text_renderings[] = { "auto", "optimizespeed", "optimizelegibility", "geometricprecision" };
static const char *const computed_print_color_adjusts[] = { "economy", "exact" };
static const char *const computed_font_smoothings[] = { "auto", "none", "antialiased", "subpixel-antialiased" };
static const char *const computed_forced_color_adjusts[] = { "auto", "none", "preserve-parent-color" };
static const char *const computed_empty_cells[] = { "show", "hide" };

/* The names of vertical-align's keywords, by enum css_vertical_align. */
static const char *const computed_vertical_aligns[] = {
	"baseline", "top", "middle", "bottom", "text-top", "text-bottom", "sub", "super", "-webkit-baseline-middle"
};

/* The names of list-style-position. */
static const char *const computed_list_positions[] = { "outside", "inside" };

/* The names of list-style-type, by enum css_list_style. */
static const char *const computed_list_styles[] = { "disc", "circle", "square", "decimal", "none", "disclosure-closed", "disclosure-open" };

/* The names of border-collapse. */
static const char *const computed_collapses[] = { "separate", "collapse" };
static const char *const computed_caption_sides[] = { "top", "bottom" };
static const char *const computed_table_layouts[] = { "auto", "fixed" };
static const char *const computed_column_fills[] = { "balance", "auto", "balance-all" };
static const char *const computed_column_spans[] = { "none", "all" };
static const char *const computed_breaks[] = {
	"auto", "avoid", "always", "all", "avoid-page", "page", "left", "right", "recto", "verso", "column", "avoid-column", "region", "avoid-region"
};

/* The words of page-break-before and page-break-after, and of page-break-inside, by the same numbers: empty for a break they have no word for. */
static const char *const computed_page_breaks[] = { "auto", "avoid", "always", "", "", "always", "left", "right" };
static const char *const computed_page_breaks_inside[] = { "auto", "avoid", "", "", "avoid" };
static const char *const computed_webkit_column_breaks[] = { "auto", "avoid", "auto", "auto", "", "", "", "", "", "", "always", "avoid" };
static const char *const computed_webkit_column_breaks_inside[] = { "auto", "avoid", "", "", "", "", "", "", "", "", "", "avoid" };

/* The names of flex-direction, by enum css_flex_direction. */
static const char *const computed_flex_directions[] = { "row", "row-reverse", "column", "column-reverse" };

/* The names of flex-wrap, by enum css_flex_wrap. */
static const char *const computed_flex_wraps[] = { "nowrap", "wrap", "wrap-reverse" };

/* Alignment keywords, by enum css_align (start/end flex spelling handled in computed_align). */
static const char *const computed_justifies[] = {
	"auto", "normal", "stretch", "start", "end", "center", "baseline", "space-between", "space-around", "space-evenly", "left", "right", "self-start", "self-end"
};

/* Tells whether count UTF-16 units are the ASCII text given (of that length). */
static int
computed_units_ascii(
	const uint16_t *units,
	size_t count,
	const char *text)
{
	size_t index;

	for (index = 0; index < count; index++) {
		if (text[index] == '\0' || units[index] != (uint16_t)(unsigned char)text[index])
			return 0;
	}
	return text[count] == '\0';
}

/*
 * Reads getComputedStyle's pseudo-element argument: 0 when it is none, does not
 * start with a colon, or is a known pseudo-element not told apart here;
 * ::before, ::after, ::first-letter or ::first-line (also with one colon),
 * ::marker, ::backdrop, a view transition pseudo-element with its name (NULL
 * for *), or -1 when it starts with a colon and does not parse as a known one.
 */
static int
computed_pseudo_of(
	struct vm_realm *realm,
	vm_value argument,
	struct vm_string **name)
{
	static const char *const other_pseudos[] = {
		"placeholder", "file-selector-button", "details-content",
		"grammar-error", "spelling-error", "cue",
		"picker-icon", "checkmark", "scroll-marker", "scroll-marker-group",
		"column", "search-text", "interest-button", "permission-icon",
		NULL
	};
	struct vm_string *string;
	uint16_t units[128];
	char word[64];
	size_t length;
	size_t index;
	size_t start;
	size_t used;
	size_t known;
	int pseudo;
	int status;
	uint16_t ch;

	/* Missing, null, empty, or non-colon arguments refer to the element itself. */
	*name = NULL;
	if (argument == VM_VALUE_UNDEFINED || argument == VM_VALUE_NULL)
		return 0;
	status = vm_to_string(realm, argument, &string);
	if (status != 0)
		return 0;
	length = string->length;
	if (length == 0)
		return 0;
	if (vm_string_at(string, 0) != ':')
		return 0;
	if (length > 127U)
		return -1;
	for (index = 0; index < length; index++)
		units[index] = vm_string_at(string, index);

	/* The pseudo-element's name is ASCII case-insensitive; what is in its parentheses is not. */
	for (index = 0; index < length && units[index] != '('; index++) {
		if (units[index] >= 'A' && units[index] <= 'Z')
			units[index] = (uint16_t)(units[index] + ('a' - 'A'));
	}

	/* Single-colon form accepts only the four legacy CSS2 pseudo-elements. */
	if (length < 2U || units[1] != ':') {
		if (length == 6U && computed_units_ascii(units + 1U, 5U, "after"))
			return CSS_PSEUDO_ELEMENT_AFTER;
		if (length == 7U && computed_units_ascii(units + 1U, 6U, "before"))
			return CSS_PSEUDO_ELEMENT_BEFORE;
		if (length == 11U && computed_units_ascii(units + 1U, 10U, "first-line"))
			return CSS_PSEUDO_ELEMENT_FIRST_LINE;
		if (length == 13U && computed_units_ascii(units + 1U, 12U, "first-letter"))
			return CSS_PSEUDO_ELEMENT_FIRST_LETTER;
		return -1;
	}

	/* Reads the double-colon pseudo-element name. */
	index = 2U;
	used = 0;
	while (index < length && units[index] != '(' && used < sizeof(word) - 1U) {
		ch = units[index];
		if (!(ch >= 'a' && ch <= 'z') && !(ch >= '0' && ch <= '9') && ch != '-')
			return -1;
		word[used++] = (char)ch;
		index++;
	}
	word[used] = '\0';
	if (used == 0)
		return -1;

	/* Non-functional pseudo-elements must consume the whole argument. */
	if (index == length) {
		if (strcmp(word, "before") == 0)
			return CSS_PSEUDO_ELEMENT_BEFORE;
		if (strcmp(word, "after") == 0)
			return CSS_PSEUDO_ELEMENT_AFTER;
		if (strcmp(word, "first-line") == 0)
			return CSS_PSEUDO_ELEMENT_FIRST_LINE;
		if (strcmp(word, "first-letter") == 0)
			return CSS_PSEUDO_ELEMENT_FIRST_LETTER;
		if (strcmp(word, "marker") == 0)
			return CSS_PSEUDO_ELEMENT_MARKER;
		if (strcmp(word, "selection") == 0)
			return CSS_PSEUDO_ELEMENT_SELECTION;
		if (strcmp(word, "target-text") == 0)
			return CSS_PSEUDO_ELEMENT_TARGET_TEXT;
		if (strcmp(word, "backdrop") == 0)
			return CSS_PSEUDO_ELEMENT_BACKDROP;
		if (strcmp(word, "view-transition") == 0)
			return CSS_PSEUDO_ELEMENT_VT_ROOT;
		if (strncmp(word, "-webkit-", 8) == 0 && word[8] != '\0')
			return 0;
		for (known = 0; other_pseudos[known] != NULL; known++) {
			if (strcmp(word, other_pseudos[known]) == 0)
				return 0;
		}
		return -1;
	}

	/* A custom highlight's, with one name in its parentheses. */
	if (strcmp(word, "highlight") == 0) {
		if (length < index + 3U || units[index] != '(' || units[length - 1U] != ')')
			return -1;
		index++;
		while (index < length - 1U && units[index] == ' ')
			index++;
		start = index;
		while (index < length - 1U && units[index] != ' ' && units[index] != '(' && units[index] != ':')
			index++;
		if (index == start)
			return -1;
		*name = vm_atom_from_units(realm->heap, units + start, index - start);
		while (index < length - 1U && units[index] == ' ')
			index++;
		if (*name == NULL || index != length - 1U)
			return -1;
		return CSS_PSEUDO_ELEMENT_HIGHLIGHT;
	}

	/* The functional ones known but not told apart here, with something in their parentheses. */
	if (strcmp(word, "picker") == 0 || strcmp(word, "scroll-button") == 0) {
		if (length < index + 3U || units[index] != '(' || units[length - 1U] != ')')
			return -1;
		return 0;
	}

	/* The other functional pseudo-elements are view-transition selectors with a name. */
	pseudo = 0;
	if (strcmp(word, "view-transition-group") == 0)
		pseudo = CSS_PSEUDO_ELEMENT_VT_GROUP;
	else if (strcmp(word, "view-transition-image-pair") == 0)
		pseudo = CSS_PSEUDO_ELEMENT_VT_PAIR;
	else if (strcmp(word, "view-transition-old") == 0)
		pseudo = CSS_PSEUDO_ELEMENT_VT_OLD;
	else if (strcmp(word, "view-transition-new") == 0)
		pseudo = CSS_PSEUDO_ELEMENT_VT_NEW;
	else
		return -1;
	if (index >= length || units[index] != '(')
		return -1;
	index++;
	while (index < length && units[index] == ' ')
		index++;
	start = index;
	while (index < length && units[index] != ')' && units[index] != ' ')
		index++;
	if (index == start)
		return -1;
	if (!(index - start == 1U && units[start] == '*')) {
		*name = vm_atom_from_units(realm->heap, units + start, index - start);
		if (*name == NULL)
			return -1;
	}
	while (index < length && units[index] == ' ')
		index++;
	if (index >= length || units[index] != ')')
		return -1;
	index++;
	if (index != length)
		return -1;

	/* Succeeded: the functional view-transition pseudo-element. */
	return pseudo;
}

/*
 * Makes the computed declaration of an element's style, or of its
 * pseudo-element's (window.getComputedStyle).
 */
int
bind_get_computed_style(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct computed_ref *ref;
	struct vm_object *declaration;
	struct vm_cell *ref_root;
	struct dom_node *node;
	vm_value given;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The element. */
	window = bind_window_of(realm);
	given = js_argument(args, count, 0);
	node = bind_node_of(given);
	if (node == NULL || node->type != DOM_ELEMENT) {
		status = vm_throw_type_error(realm, "Failed to execute 'getComputedStyle' on 'Window': parameter 1 is not of type 'Element'.");
		return status;
	}

	/* The state, which keeps the element's object. */
	ref = vm_heap_alloc(realm->heap, &computed_ref_type, sizeof(*ref));
	if (ref == NULL)
		return ENOMEM;
	ref->element = given;
	ref->pseudo = computed_pseudo_of(realm, js_argument(args, count, 1), &ref->pseudo_name);
	ref_root = &ref->cell;
	status = vm_heap_add_root(realm->heap, &ref_root);
	if (status != 0)
		return status;

	/* The declaration with CSSStyleDeclaration's prototype. */
	declaration = vm_object_create(realm->heap, window->prototypes[BIND_CSS_STYLE_DECLARATION]);
	if (declaration == NULL) {
		vm_heap_remove_root(realm->heap, &ref_root);
		return ENOMEM;
	}

	/* The published declaration now traces its private computed-style state. */
	declaration->kind = VM_KIND_PLATFORM;
	declaration->internal = vm_value_cell(ref);
	declaration->native_operations = &computed_native;

	/* Succeeded: the declaration. */
	*result = vm_value_cell(declaration);
	vm_heap_remove_root(realm->heap, &ref_root);
	return 0;
}

/*
 * Gives an element's computed font size in CSS pixels, from the cascade's
 * style; 0 for an element that has no style (outside the page's documents).
 */
int
bind_computed_font_size(
	struct bind_window *window,
	struct dom_element *element,
	double *size)
{
	struct css_style *style;
	int error;

	/* The style (on the heap: it is large). */
	*size = 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = computed_cascaded_style(window, element, style);
	if (error == 0)
		*size = style->font_size / (style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f);
	free(style);
	if (error == ENOENT)
		return 0;
	return error;
}

/*
 * Tells whether the cascade gives an element a box: neither it nor an
 * ancestor in the flat tree is display none, and it is not display contents.
 * Content that is only skipped (a closed details, content-visibility) still
 * counts, as its sizes can be worked out.
 */
int
bind_computed_rendered(
	struct bind_window *window,
	struct dom_element *element,
	int *rendered)
{
	struct css_style *style;
	struct dom_node *node;
	int error;

	/* The style of each in turn (on the heap: it is large). */
	*rendered = 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;

	/* The element, then each ancestor. */
	error = 0;
	for (node = &element->node; node != NULL && node->type == DOM_ELEMENT; node = dom_flat_parent_assigned(node)) {
		error = computed_cascaded_style(window, (struct dom_element *)node, style);
		if (error != 0 || style->display == CSS_DISPLAY_NONE)
			break;
		if (node == &element->node && style->display == CSS_DISPLAY_CONTENTS)
			break;
	}

	/* It is shown when the walk ended at the document. */
	if (error == 0 && node != NULL && node->type == DOM_DOCUMENT)
		*rendered = 1;
	free(style);
	if (error == ENOENT)
		return 0;
	return error;
}

/*
 * Tells whether a value is a computed declaration, and finds its element
 * when it is.
 */
int
bind_computed_element(
	vm_value value,
	struct dom_element **element)
{
	struct bind_window *window;
	struct computed_ref *ref;
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* A platform object. */
	*element = NULL;
	is_object = vm_value_is_object(value);
	if (!is_object)
		return 0;
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM)
		return 0;

	/* Whose cell is a computed declaration's state. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return 0;
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &computed_ref_type)
		return 0;

	/* Succeeded: its element. */
	ref = (struct computed_ref *)cell;
	*element = (struct dom_element *)bind_node_of(ref->element);
	computed_pseudo = ref->pseudo;

	/* The name of a pseudo-element is kept in the window of the element's document, a root of the collector's, so the write needs no barrier. */
	if (computed_pseudo != 0 && *element != NULL) {
		window = (*element)->node.document->view;
		if (window != NULL)
			window->computed_pseudo_name = ref->pseudo_name;
	}
	return 1;
}

/*
 * Reports the name of the view transition pseudo-element of an element being
 * read, which bind_computed_element kept: NULL for any, and for an element of
 * a document shown in no window, which has no such pseudo-element.
 */
static const struct vm_string *
computed_pseudo_name(
	const struct dom_element *element)
{
	const struct bind_window *window;

	/* A document shown in no window. */
	window = element->node.document->view;
	if (window == NULL)
		return NULL;

	/* Succeeded: the name. */
	return window->computed_pseudo_name;
}

/*
 * Reports the resolved value of a property (by its CSS name) of an
 * element's style, or the empty string for a property this pass does not
 * report or an element outside the document.
 */
int
bind_computed_value(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	vm_value *result)
{
	int property;
	int found;
	int status;

	/* A custom property's value is read from the style the engine keeps. */
	if (name->length > 2U && vm_string_at(name, 0) == '-' && vm_string_at(name, 1) == '-')
		return computed_custom_value(realm, element, name, result);

	/* A shorthand of the sides of a box is its longhands' values, put together. */
	status = computed_box_shorthand(realm, element, name, result, &found);
	if (status != 0 || found)
		return status;

	/* A property not reported has its initial value if the table lists it, else it is empty. */
	found = computed_find(name, &property);
	if (!found)
		return computed_fallback_value(realm, element, name, result);
	return computed_value_of(realm, element, property, result);
}

/*
 * Reports a property's value of an element's own style, not a pseudo-element's, for computedStyleMap: with plain the
 * computed value, before the layout, else the resolved value getComputedStyle gives.  An element that lists no
 * properties (outside a document shown in a window) and a value that is empty give undefined.
 */
int
bind_computed_declared(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	int plain,
	vm_value *result)
{
	int pseudo;
	int before;
	int status;

	/* The element's own style, whatever the last declaration read was of, and both are put back. */
	*result = VM_VALUE_UNDEFINED;
	pseudo = computed_pseudo;
	before = computed_plain;
	computed_pseudo = 0;
	computed_plain = plain;
	status = 0;
	if (computed_lists(element))
		status = bind_computed_value(realm, element, name, result);
	computed_pseudo = pseudo;
	computed_plain = before;
	if (status != 0)
		return status;

	/* An empty value is no value. */
	if (vm_value_is_string(*result) && ((const struct vm_string *)vm_value_as_cell(*result))->length == 0U)
		*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the value, or undefined. */
	return 0;
}

/*
 * Appends the computed value of a property of an element's own style to a text, for the page's own use (nothing for an element
 * that lists no properties).  0 or ENOMEM.
 */
int
bind_computed_text(
	struct bind_window *window,
	struct dom_element *element,
	const char *property,
	struct wb_units *out)
{
	struct vm_string *name;
	vm_value value;
	int status;

	name = vm_atom_from_ascii(window->realm->heap, property);
	if (name == NULL)
		return ENOMEM;
	status = bind_computed_declared(window->realm, element, name, 1, &value);
	if (status != 0 || !vm_value_is_string(value))
		return status == 0 ? 0 : ENOMEM;

	/* Read at once: nothing is made between that could collect the value. */
	status = vm_string_append_units((const struct vm_string *)vm_value_as_cell(value), out);
	return status;
}

/* Makes an array of the names of the properties an element's computed style lists, in the order item() gives them. */
int
bind_computed_names(
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value *result)
{
	struct vm_object *array;
	struct vm_string *name;
	vm_value names;
	vm_value held;
	size_t mark;
	size_t length;
	size_t index;
	int pseudo;
	int status;

	/* The array is read after calls that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &names);
	vm_pin_local(realm->heap, &held);
	status = bind_array_create(realm, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	names = vm_value_cell(array);

	/* The element's own list, not a pseudo-element's. */
	pseudo = computed_pseudo;
	computed_pseudo = 0;
	length = bind_computed_length(element);
	for (index = 0; status == 0 && index < length; index++) {
		name = NULL;
		status = bind_computed_name(element, index, &name);
		if (status == 0 && name != NULL) {
			held = vm_value_cell(&name->cell);
			status = vm_object_define(realm->heap, vm_object_of(names), vm_value_int32((int32_t)index), held, VM_PROPERTY_DEFAULT);
		}
	}
	computed_pseudo = pseudo;
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the names. */
	*result = names;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether an element has a box that no ancestor in the flat tree skips the content of, and whether it is neither
 * transparent, itself or by an ancestor (opacity nonzero), nor hidden (visibility nonzero).  The content an ancestor
 * with content-visibility auto skips now counts as skipped only when asked for (automatic nonzero).  style is room for one.
 */
static int
computed_shown(
	struct bind_window *window,
	struct dom_node *node,
	int opacity,
	int visibility,
	int automatic,
	struct css_style *style,
	int *shown)
{
	struct dom_element *current;
	struct dom_node *child;
	struct dom_node *summary;
	int kind;
	int error;

	/* The element, then each ancestor (child is the node the walk came from). */
	*shown = 0;
	for (child = NULL; node != NULL && node->type == DOM_ELEMENT; child = node, node = dom_flat_parent_assigned(node)) {
		current = (struct dom_element *)node;
		error = computed_cascaded_style(window, current, style);
		if (error != 0)
			return error == ENOENT ? 0 : error;

		/* One not displayed has no box and gives none below it; the element's own box, its visibility and what hides either way. */
		if (style->display == CSS_DISPLAY_NONE || (opacity && style->opacity == 0.0f))
			return 0;
		if (child == NULL && (style->display == CSS_DISPLAY_CONTENTS || (visibility && style->visibility != 0)))
			return 0;
		if (child == NULL)
			continue;

		/* An ancestor whose box takes no boxes of its children's, or whose content content-visibility skips. */
		if (layout_element_restyle_childless(current, style->display == CSS_DISPLAY_CONTENTS))
			return 0;
		if (style->content_visibility == 2 || (automatic && style->content_visibility == 1)) {
			computed_blockify(window, current, style, 0);
			kind = style->display == CSS_DISPLAY_INLINE ? LAYOUT_INLINE : LAYOUT_BLOCK;
			if (layout_skips_content(current, kind, style, 0))
				return 0;
		}

		/* A closed details shows only its first summary. */
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_DETAILS) && dom_attribute_ascii(current, "open") == NULL) {
			for (summary = node->first_child; summary != NULL && !dom_element_is(summary, DOM_NS_HTML, DOM_TAG_SUMMARY); summary = summary->next)
				continue;
			if (summary != child)
				return 0;
		}
	}

	/* Succeeded: it is shown when the walk ended at the document. */
	*shown = node != NULL;
	return 0;
}

/*
 * Computes an element's style by the cascade alone where the host can, as
 * the text a directive is looked for in is judged.  ENOENT when the element
 * has none.
 */
int
bind_element_style(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style)
{
	int error;

	/* The same style the engine's own questions read. */
	error = computed_cascaded_style(window, element, style);
	if (error != 0)
		return error;

	/* Succeeded: the style. */
	return 0;
}

/* skipsContent(element): whether content-visibility skips the content of an element now (the prelude's innerText asks). */
int
bind_skips_content(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_node *node;
	struct css_style *style;
	int kind;
	int skips;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Only an element's content is skipped. */
	*result = VM_VALUE_FALSE;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	window = node->document->view != NULL ? node->document->view : bind_window_of(realm);

	/* Its style, on the heap: it is large. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = computed_cascaded_style(window, element, style);
	if (error != 0) {
		free(style);
		return error == ENOENT ? 0 : error;
	}

	/* A box of its kind, as the page judged it. */
	skips = 0;
	if (style->content_visibility != 0) {
		computed_blockify(window, element, style, 0);
		kind = style->display == CSS_DISPLAY_INLINE ? LAYOUT_INLINE : LAYOUT_BLOCK;
		skips = layout_skips_content(element, kind, style, 0);
	}
	free(style);

	/* Succeeded: the answer. */
	*result = vm_value_boolean(skips);
	return 0;
}

/* Element's checkVisibility(options). */
int
bind_check_visibility(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const names[] = { "checkOpacity", "checkVisibilityCSS", "contentVisibilityAuto", "opacityProperty", "visibilityProperty" };
	int options[5];
	struct dom_node *node;
	struct css_style *style;
	vm_value argument;
	vm_value value;
	size_t index;
	int present;
	int shown;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &value);

	/* The element and the options. */
	node = bind_node_of(this_value);
	if (node == NULL || node->type != DOM_ELEMENT) {
		error = bind_throw_illegal(realm);
		return vm_pin_return(realm->heap, mark, error);
	}
	argument = js_argument(args, count, 0);
	if (argument != VM_VALUE_UNDEFINED && argument != VM_VALUE_NULL && !vm_value_is_object(argument)) {
		error = vm_throw_type_error(realm, "The options are not an object.");
		return vm_pin_return(realm->heap, mark, error);
	}
	for (index = 0; index < 5U; index++) {
		error = bind_get_option(realm, argument, names[index], &present, &value);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		options[index] = present && vm_to_boolean(value);
	}

	/* The answer by the styles, on the heap: they are large. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = computed_shown(node->document->view != NULL ? node->document->view : bind_window_of(realm), node, options[0] || options[3], options[1] || options[4], options[2], style, &shown);
	free(style);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: whether it is visible. */
	*result = vm_value_boolean(shown);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Tells whether an !important declaration of a computed declaration's
 * element sets a property (by its CSS name), which the element's animations
 * then leave; not for a value that is no computed declaration of an element,
 * or an element outside the document.
 */
int
bind_computed_held(
	struct vm_realm *realm,
	vm_value declaration,
	const char *name,
	int *held)
{
	struct bind_window *window;
	struct dom_element *element;
	struct css_style *style;
	int error;

	/* The element of a computed declaration of no pseudo-element. */
	*held = 0;
	if (!bind_computed_element(declaration, &element) || element == NULL || computed_pseudo != 0)
		return 0;
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;
	if (window->host.computed_style == NULL && (!window->owned || window->context_depth == 0 || window->detached))
		return 0;

	/* Its style (on the heap: it is large), which keeps the bits. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	if (window->host.cascaded_style != NULL)
		error = window->host.cascaded_style(window->host.context, element, style);
	else if (window->host.computed_style != NULL)
		error = window->host.computed_style(window->host.context, element, style);
	else
		error = bind_style_context_compute(window, element, style);
	if (error == 0)
		*held = css_style_animation_held(style, name);
	free(style);
	if (error == ENOENT)
		return 0;
	return error;
}

/* Sets whether the numbers of the values read next are written with all of their digits (nonzero) or with six (0). */
void
bind_computed_exact(
	int exact)
{
	computed_exact = exact != 0;
}

/* The time the animation of a computed declaration's element (the index of its name) has run by the page's clock; 0 when it has none. */
int
bind_computed_animation_elapsed(
	struct vm_realm *realm,
	vm_value declaration,
	int index,
	double *elapsed)
{
	struct bind_window *window;
	struct dom_element *element;

	if (!bind_computed_element(declaration, &element) || element == NULL || computed_pseudo != 0)
		return 0;
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;
	if (window->host.animation_elapsed == NULL || window->detached)
		return 0;
	return window->host.animation_elapsed(window->host.context, element, index, elapsed);
}

/*
 * The shadow root whose style rule wrote animation-name of a computed
 * declaration's element or pseudo-element, and null when the document's rules
 * did or it is not known.  A closed root is given too, as only the prelude
 * asks.
 */
int
bind_computed_animation_root(
	struct vm_realm *realm,
	vm_value declaration,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct css_style *style;
	struct dom_node *tree;
	int found;
	int error;

	/* The element of a computed declaration. */
	*result = VM_VALUE_NULL;
	found = bind_computed_element(declaration, &element);
	if (!found || element == NULL)
		return 0;

	/* In a document without a shadow tree only the document's rules are there. */
	if (!element->node.document->shadow_attached)
		return 0;

	/* The element's window, when it computes styles now. */
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;
	if (computed_pseudo < 0)
		return 0;
	if (window->host.computed_style == NULL && (!window->owned || window->context_depth == 0 || window->detached))
		return 0;

	/* Its style (on the heap: it is large) keeps the tree, which is looked for in the trees as they are now. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	tree = NULL;
	bind_style_context_hold(window);
	error = computed_style_take(window, element, 0, style);
	if (error == 0)
		tree = css_element_tree(element, style->animation_tree);
	bind_style_context_let_go(window);
	free(style);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	if (tree == NULL)
		return 0;

	/* The wrapper last: making it may collect. */
	return bind_wrap(window, tree, result);
}

/*
 * The last change the page's styles saw of a property the prelude moves (by its CSS name) of a computed declaration's element: 1 with
 * its number, the seconds its transition has run and the value before it; 0 when none was seen; -1 when the page cannot tell (a
 * pseudo-element's declaration, an element outside the document, a window with no such page).
 */
int
bind_computed_transition_change(
	struct vm_realm *realm,
	vm_value declaration,
	const char *name,
	uint32_t *serial,
	double *elapsed,
	const uint16_t **from,
	size_t *length)
{
	struct bind_window *window;
	struct dom_element *element;

	if (!bind_computed_element(declaration, &element) || element == NULL || computed_pseudo != 0)
		return -1;
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;
	if (window->host.transition_change == NULL || window->detached)
		return -1;
	return window->host.transition_change(window->host.context, element, name, serial, elapsed, from, length);
}

/* Reports the resolved value of one of the table's properties as a string. */
static int
computed_value_of(
	struct vm_realm *realm,
	struct dom_element *element,
	int property,
	vm_value *result)
{
	struct bind_window *window;
	struct wb_units units;
	int status;

	/* Uses the element's owning Document even for a borrowed parent method. */
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;

	/* The value's text (the style it is written from stays while the layout is asked). */
	wb_units_init(&units);
	bind_style_context_hold(window);
	status = computed_write(window, element, property, &units);
	bind_style_context_let_go(window);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}

	/* Succeeded: as a string. */
	status = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	if (status != 0)
		return status;
	return 0;
}

/*
 * Reports the resolved value of a custom property (a name that starts with
 * two hyphens) of an element, as its tokens written out; the empty string
 * when it has none, is invalid, or the element is outside the document.
 */
static int
computed_custom_value(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	vm_value *result)
{
	struct bind_window *window;
	struct css_style *style;
	struct wb_units units;
	int found;
	int error;

	/* Uses the element's owning Document even for a borrowed parent method. */
	window = bind_window_of(realm);
	if (element->node.document->view != NULL)
		window = element->node.document->view;

	/* A pseudo-element argument that did not parse has no values. */
	if (computed_pseudo < 0)
		return bind_string(realm, "", result);

	/* Only active initial children can compute without a primary page host. */
	if (window->host.computed_style == NULL) {
		if (!window->owned ||
		    window->context_depth == 0 ||
		    window->detached)
			return bind_string(realm, "", result);
	}

	/* The element's style (on the heap: it is large). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = computed_style_take(window, element, COMPUTED_STYLE_CUSTOM, style);

	/* Detached or disconnected elements have empty resolved values. */
	if (error == ENOENT) {
		free(style);
		return bind_string(realm, "", result);
	}
	if (error != 0) {
		free(style);
		return error;
	}

	/* The value, written before the engine can be made anew. */
	wb_units_init(&units);
	found = 0;
	error = css_custom_value(style, name, &units, &found);
	free(style);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Succeeded: as a string. */
	if (!found)
		units.length = 0;
	error = bind_units(realm, units.data, units.length, result);
	wb_units_release(&units);
	return error;
}

/*
 * The names item() lists, in the order other browsers list them: by their
 * characters, the vendor-prefixed names after the others.  A place holds
 * an entry's number, or COMPUTED_ORDER_FALLBACK plus a fallback's number;
 * it is sorted once, the first time the list is read.
 */
#define COMPUTED_ORDER_FALLBACK	0x8000U
#define COMPUTED_ORDER_MAX	1024U
#define COMPUTED_ENTRY_COUNT	(sizeof(computed_entries) / sizeof(computed_entries[0]) - 1U)
#define COMPUTED_FALLBACK_COUNT	(sizeof(computed_fallbacks) / sizeof(computed_fallbacks[0]) - 1U)

static uint16_t computed_order[COMPUTED_ORDER_MAX];
static size_t computed_order_count;
static struct wb_once computed_order_once = WB_ONCE_INIT;

/* The name at a place of the order. */
static const char *
computed_order_name(
	uint16_t place)
{
	if (place & COMPUTED_ORDER_FALLBACK)
		return computed_fallbacks[place & ~COMPUTED_ORDER_FALLBACK].name;
	return computed_entries[place].name;
}

/* Compares two places of the order by their names, a name that starts with "-" last. */
static int
computed_order_compare(
	const void *one,
	const void *other)
{
	const char *first;
	const char *second;

	first = computed_order_name(*(const uint16_t *)one);
	second = computed_order_name(*(const uint16_t *)other);
	if ((first[0] == '-') != (second[0] == '-'))
		return first[0] == '-' ? 1 : -1;
	return strcmp(first, second);
}

/* The shorthands of the tables: they are read by name but not listed, as in other browsers. */
static const char *const computed_unlisted[] = {
	"-webkit-border-image", "-webkit-column-rule", "-webkit-columns", "-webkit-line-break", "-webkit-text-stroke",
	"background", "border-image", "columns", "font", "font-variant", "gap", "marker", "mask", "outline", "place-content",
	"place-items", "place-self", NULL
};

/* Reports whether item() leaves a name out: a shorthand, or the name before it once more. */
static int
computed_is_unlisted(
	const char *name,
	const char *previous)
{
	size_t index;

	/* A name that both tables have is listed once. */
	if (previous != NULL && strcmp(name, previous) == 0)
		return 1;
	for (index = 0; computed_unlisted[index] != NULL; index++) {
		if (strcmp(name, computed_unlisted[index]) == 0)
			return 1;
	}
	return 0;
}

/* Sorts the listed names (run once). */
static void
computed_order_make(
	void *argument)
{
	const char *previous;
	const char *name;
	size_t index;
	size_t kept;

	UNUSED_PARAMETER(argument);
	computed_order_count = 0;
	for (index = 0; index < COMPUTED_ENTRY_COUNT && computed_order_count < COMPUTED_ORDER_MAX; index++) {
		if (computed_timeline_shown(computed_entries[index].property))
			computed_order[computed_order_count++] = (uint16_t)index;
	}
	for (index = 0; index < COMPUTED_FALLBACK_COUNT && computed_order_count < COMPUTED_ORDER_MAX; index++)
		computed_order[computed_order_count++] = (uint16_t)(COMPUTED_ORDER_FALLBACK | index);
	qsort(computed_order, computed_order_count, sizeof(computed_order[0]), computed_order_compare);

	/* The shorthands and the repeated names are taken out. */
	previous = NULL;
	kept = 0;
	for (index = 0; index < computed_order_count; index++) {
		name = computed_order_name(computed_order[index]);
		if (computed_is_unlisted(name, previous))
			continue;
		computed_order[kept++] = computed_order[index];
		previous = name;
	}
	computed_order_count = kept;
}

/* Reports how many properties a computed declaration lists (length). */
size_t
bind_computed_count(void)
{
	/* The entries and the fallbacks. */
	wb_once_run(&computed_order_once, computed_order_make, NULL);
	return computed_order_count;
}

/*
 * Reports how many custom properties with a value an element shown in a
 * window has, and gives the name of the one at a place of the style's list
 * (NULL past the last).  A style that cannot be computed lists none.
 */
static size_t
computed_custom_listed(
	struct dom_element *element,
	size_t place,
	struct vm_string **name)
{
	struct css_style *style;
	size_t listed;
	int error;

	/* The style (on the heap: it is large). */
	*name = NULL;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return 0;

	/* What the style's list names. */
	listed = 0;
	error = computed_style_take(element->node.document->view, element, COMPUTED_STYLE_CUSTOM, style);
	if (error == 0)
		listed = css_custom_listed(style, place, name);
	free(style);
	return listed;
}

/*
 * Tells whether a computed declaration of an element lists properties: not
 * for an element outside a document shown in a window (one not connected, or
 * of a document with no window or a detached one).
 */
static int
computed_lists(
	const struct dom_element *element)
{
	const struct bind_window *window;

	/* An invalid or unknown pseudo-element has an empty declaration. */
	if (computed_pseudo < 0)
		return 0;

	/* An element connected to a document shown in a window. */
	if (element == NULL || !dom_is_connected(&element->node))
		return 0;
	window = element->node.document->view;
	if (window == NULL || window->detached)
		return 0;

	/* Succeeded: it lists them. */
	return 1;
}

/* Reports how many properties a computed declaration of an element lists: the ones every element has, and its custom ones after them. */
size_t
bind_computed_length(
	struct dom_element *element)
{
	struct vm_string *name;

	if (!computed_lists(element))
		return 0;
	return bind_computed_count() + computed_custom_listed(element, 0, &name);
}

/* Gives the name of the property at a place of an element's list as a string, NULL past its end (item).  Returns 0 or ENOMEM. */
int
bind_computed_name(
	struct dom_element *element,
	size_t index,
	struct vm_string **name)
{
	const char *text;
	size_t count;

	/* An element that lists nothing. */
	*name = NULL;
	if (!computed_lists(element))
		return 0;

	/* Past the names every element has, a custom property's. */
	count = bind_computed_count();
	if (index >= count) {
		(void)computed_custom_listed(element, index - count, name);
		return 0;
	}

	/* Succeeded: the name, as a string. */
	text = computed_order_name(computed_order[index]);
	*name = vm_string_from_latin1(element->node.document->heap, (const unsigned char *)text, strlen(text));
	if (*name == NULL)
		return ENOMEM;
	return 0;
}

/* Reads the name of the property at an index of a computed declaration as item does, without a realm: NULL when the index is past the list. */
static int
computed_name_at(
	const struct vm_object *declaration,
	uint32_t index,
	struct vm_string **name)
{
	struct dom_element *element;

	/* The declaration's element (and its pseudo-element) is the one read. */
	*name = NULL;
	(void)bind_computed_element(vm_value_cell(vm_const_object_now(declaration)), &element);
	return bind_computed_name(element, index, name);
}

/* Reports how many properties a computed declaration lists, as its length does. */
static size_t
computed_listed(
	const struct vm_object *declaration)
{
	struct dom_element *element;

	/* Its element's, or empty for an invalid pseudo-element. */
	(void)bind_computed_element(vm_value_cell(vm_const_object_now(declaration)), &element);
	return bind_computed_length(element);
}

/* Supplies the read-only entry of an index that has a name, and leaves every other key to ordinary storage. */
static int
computed_get_own(
	struct vm_object *object,
	vm_value key,
	struct vm_property *property)
{
	struct computed_ref *ref;
	struct dom_node *node;
	struct vm_heap *heap;
	struct vm_string *name;
	vm_value object_value;
	uint32_t index;
	size_t mark;
	int is_index;
	int status;

	/* Only an index is a name's. */
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* Resolves the element's heap before pinning the declaration object across computed_name_at. */
	ref = (struct computed_ref *)vm_value_as_cell(vm_object_now(object)->internal);
	if (ref->pseudo < 0)
		return 0;
	node = bind_node_of(ref->element);
	if (node == NULL || node->document == NULL || node->document->heap == NULL)
		return 0;
	heap = node->document->heap;

	/* Keeps the declaration object pinned while allocating the indexed property name. */
	mark = vm_pin_enter(heap);
	object_value = vm_value_cell(object);
	vm_pin_argument(heap, &object_value);

	/* No name at the index: the ordinary storage decides. */
	status = computed_name_at(vm_object_of(object_value), index, &name);
	if (status != 0)
		return vm_pin_return(heap, mark, -status);
	if (name == NULL)
		return vm_pin_return(heap, mark, 0);

	/* Succeeded: the name, as an entry that is not writable. */
	property->temporary = vm_value_cell(name);
	property->holder = vm_object_of(object_value);
	property->value = &property->temporary;
	property->attributes = VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE;
	return vm_pin_return(heap, mark, 1);
}

/* Lists the indices of the names before the ordinary keys. */
static int
computed_own_keys(
	struct vm_heap *heap,
	struct vm_object *object,
	struct wb_vector *keys)
{
	vm_value key;
	char text[11];
	size_t count;
	size_t index;
	int status;

	/* Each index as the key a script's access gives it. */
	count = computed_listed(object);
	for (index = 0; index < count; index++) {
		if (index <= (size_t)INT32_MAX) {
			key = vm_value_int32((int32_t)index);
		} else {
			snprintf(text, sizeof(text), "%u", (unsigned)index);
			key = vm_key_from_ascii(heap, text);
			if (key == VM_VALUE_EMPTY)
				return ENOMEM;
		}
		status = wb_vector_push(keys, &key);
		if (status != 0)
			return status;
	}

	/* Succeeded: the keys. */
	return 0;
}

/* Refuses to define an index, which has no setter, and leaves every other key ordinary. */
static int
computed_define(
	struct vm_realm *realm,
	struct vm_object *object,
	vm_value key,
	const struct vm_descriptor *descriptor,
	int *handled,
	int *done)
{
	uint32_t index;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(object);
	UNUSED_PARAMETER(descriptor);

	/* An index is refused. */
	*handled = bind_legacy_index_key(key, &index);
	*done = 0;
	return 0;
}

/* Keeps the indices of names, and removes nothing at the other indices. */
static int
computed_delete(
	struct vm_heap *heap,
	struct vm_object *object,
	vm_value key,
	int *handled,
	int *deleted)
{
	uint32_t index;
	int is_index;

	UNUSED_PARAMETER(heap);

	/* Every other key is deleted as an ordinary property. */
	*handled = 0;
	*deleted = 1;
	is_index = bind_legacy_index_key(key, &index);
	if (!is_index)
		return 0;

	/* An index with a name stays; one without succeeds. */
	*handled = 1;
	if (index < computed_listed(object))
		*deleted = 0;
	return 0;
}

/* Refuses to seal a declaration, as a platform object whose indices follow its list. */
static int
computed_prevent_extensions(
	struct vm_object *object,
	int *allowed)
{
	UNUSED_PARAMETER(object);

	/* Refused before any state changes. */
	*allowed = 0;
	return 0;
}

/* Reports the name of the fallback property at a place of its list, or NULL past its end. */
const char *
bind_computed_fallback_name(
	size_t index)
{
	size_t count;

	/* Past the end of the table there is no name. */
	count = COMPUTED_FALLBACK_COUNT;
	if (index >= count)
		return NULL;

	/* Succeeded: the name. */
	return computed_fallbacks[index].name;
}

/*
 * Reports the value of a property the style engine does not read: its
 * initial value if the table lists it, else the empty string.
 */
static int
computed_fallback_value(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	vm_value *result)
{
	const char *entry;
	size_t index;

	/* Each entry's name, listed or not. */
	for (index = 0; (entry = bind_computed_fallback_name(index)) != NULL; index++) {
		if (!vm_string_equal_ascii(name, entry))
			continue;

		/* The caret's color is the element's text color. */
		if (computed_fallbacks[index].value == NULL)
			return computed_value_of(realm, element, COMPUTED_COLOR, result);

		/* Succeeded: the initial value. */
		return bind_string(realm, computed_fallbacks[index].value, result);
	}

	/* No such property: empty. */
	return bind_string(realm, "", result);
}

/* Marks the element's object a computed declaration holds. */
static void
computed_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct computed_ref *ref;

	/* The element. */
	ref = (struct computed_ref *)cell;
	vm_visit_value(visitor, &ref->element);
}

/* A box shorthand a computed declaration reports: its name, whether it is four-sided (4), two-sided (2), a border (3: width style color) or the four corners' radii (5), and its longhands. */
struct computed_box_shorthand {
	const char *name;
	int kind;
	const char *longhands[12];
};

static const struct computed_box_shorthand computed_box_shorthands[] = {
	{ "margin", 4, { "margin-top", "margin-right", "margin-bottom", "margin-left" } },
	{ "overscroll-behavior", 2, { "overscroll-behavior-x", "overscroll-behavior-y" } },
	{ "padding", 4, { "padding-top", "padding-right", "padding-bottom", "padding-left" } },
	{ "inset", 4, { "top", "right", "bottom", "left" } },
	{ "border-width", 4, { "border-top-width", "border-right-width", "border-bottom-width", "border-left-width" } },
	{ "border-style", 4, { "border-top-style", "border-right-style", "border-bottom-style", "border-left-style" } },
	{ "border-color", 4, { "border-top-color", "border-right-color", "border-bottom-color", "border-left-color" } },
	{ "border-radius", 5, { "border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius" } },
	{ "margin-inline", 2, { "margin-inline-start", "margin-inline-end" } },
	{ "margin-block", 2, { "margin-block-start", "margin-block-end" } },
	{ "padding-inline", 2, { "padding-inline-start", "padding-inline-end" } },
	{ "padding-block", 2, { "padding-block-start", "padding-block-end" } },
	{ "inset-inline", 2, { "inset-inline-start", "inset-inline-end" } },
	{ "inset-block", 2, { "inset-block-start", "inset-block-end" } },
	{ "scroll-margin", 4, { "scroll-margin-top", "scroll-margin-right", "scroll-margin-bottom", "scroll-margin-left" } },
	{ "scroll-padding", 4, { "scroll-padding-top", "scroll-padding-right", "scroll-padding-bottom", "scroll-padding-left" } },
	{ "scroll-margin-inline", 2, { "scroll-margin-inline-start", "scroll-margin-inline-end" } },
	{ "scroll-margin-block", 2, { "scroll-margin-block-start", "scroll-margin-block-end" } },
	{ "scroll-padding-inline", 2, { "scroll-padding-inline-start", "scroll-padding-inline-end" } },
	{ "scroll-padding-block", 2, { "scroll-padding-block-start", "scroll-padding-block-end" } },
	{ "border-inline-width", 2, { "border-inline-start-width", "border-inline-end-width" } },
	{ "border-block-width", 2, { "border-block-start-width", "border-block-end-width" } },
	{ "border-inline-style", 2, { "border-inline-start-style", "border-inline-end-style" } },
	{ "border-block-style", 2, { "border-block-start-style", "border-block-end-style" } },
	{ "border-inline-color", 2, { "border-inline-start-color", "border-inline-end-color" } },
	{ "border-block-color", 2, { "border-block-start-color", "border-block-end-color" } },
	{ "border-top", 3, { "border-top-width", "border-top-style", "border-top-color" } },
	{ "border-right", 3, { "border-right-width", "border-right-style", "border-right-color" } },
	{ "border-bottom", 3, { "border-bottom-width", "border-bottom-style", "border-bottom-color" } },
	{ "border-left", 3, { "border-left-width", "border-left-style", "border-left-color" } },
	{ "border-inline-start", 3, { "border-inline-start-width", "border-inline-start-style", "border-inline-start-color" } },
	{ "border-inline-end", 3, { "border-inline-end-width", "border-inline-end-style", "border-inline-end-color" } },
	{ "border-block-start", 3, { "border-block-start-width", "border-block-start-style", "border-block-start-color" } },
	{ "border-block-end", 3, { "border-block-end-width", "border-block-end-style", "border-block-end-color" } },
	{ "list-style", 3, { "list-style-position", "list-style-image", "list-style-type" } },
	{ NULL, 0, { NULL } }
};

/* The border shorthands of several sides: the name, and the one-side shorthands that must all agree. */
static const struct { const char *name; const char *sides[4]; } computed_border_groups[] = {
	{ "border", { "border-top", "border-right", "border-bottom", "border-left" } },
	{ "border-inline", { "border-inline-start", "border-inline-end", NULL, NULL } },
	{ "border-block", { "border-block-start", "border-block-end", NULL, NULL } },
	{ NULL, { NULL, NULL, NULL, NULL } }
};

/*
 * Hash tables over the names above, built once so a read finds its name
 * without comparing against every entry.  A slot holds the top half of
 * the name's hash and the entry's number plus one (0 is empty); an entry
 * put in earlier is found first, as the order of the lists did.  Until
 * the tables are ready (or if they could not be made) the lists are
 * searched in order.
 */
#define COMPUTED_INDEX_NONE	0U
#define COMPUTED_INDEX_BUILDING	1U
#define COMPUTED_INDEX_READY	2U
#define COMPUTED_INDEX_FAILED	3U
#define COMPUTED_FIND_SLOTS	1024U
#define COMPUTED_SHORTHAND_SLOTS	128U
#define COMPUTED_GROUP_SLOTS	8U
#define COMPUTED_SPECIAL_SLOTS	128U
#define COMPUTED_NO_ENTRY	((size_t)-1)

/*
 * The names find reports that item() does not list, as other browsers: the
 * shorthands that can be read, the legacy names, and the two halves of
 * background-position.  border-spacing is listed by other browsers as two
 * -webkit- longhands.
 */
static const struct computed_entry computed_specials[] = {
	{ "word-wrap", COMPUTED_OVERFLOW_WRAP },
	{ "-webkit-user-select", COMPUTED_USER_SELECT },
	{ "-webkit-print-color-adjust", COMPUTED_PRINT_COLOR_ADJUST },
	{ "-webkit-text-size-adjust", COMPUTED_TEXT_SIZE_ADJUST },
	{ "animation", COMPUTED_ANIMATION },
	{ "animation-range", COMPUTED_ANIMATION_RANGE },
	{ "scroll-timeline", COMPUTED_SCROLL_TIMELINE },
	{ "view-timeline", COMPUTED_VIEW_TIMELINE },
	{ "transition", COMPUTED_TRANSITION },
	{ "border-spacing", COMPUTED_BORDER_SPACING },
	{ "overflow", COMPUTED_OVERFLOW },
	{ "white-space", COMPUTED_WHITE_SPACE },
	{ "text-wrap", COMPUTED_TEXT_WRAP },
	{ "text-box", COMPUTED_TEXT_BOX },
	{ "background-position-x", COMPUTED_BACKGROUND_POSITION_X },
	{ "background-position-y", COMPUTED_BACKGROUND_POSITION_Y },
	{ "grid-row-gap", COMPUTED_ROW_GAP },
	{ "grid-column-gap", COMPUTED_COLUMN_GAP },
	{ "grid-row", COMPUTED_GRID_ROW },
	{ "grid-column", COMPUTED_GRID_COLUMN },
	{ "grid-area", COMPUTED_GRID_AREA },
	{ "grid-template", COMPUTED_GRID_TEMPLATE },
	{ "grid", COMPUTED_GRID },
	{ "flex", COMPUTED_FLEX },
	{ "flex-flow", COMPUTED_FLEX_FLOW },
	{ "position-try", COMPUTED_POSITION_TRY },
	{ "offset", COMPUTED_OFFSET },
	{ "column-rule", COMPUTED_COLUMN_RULE },
	{ "container", COMPUTED_CONTAINER },
	{ "page-break-before", COMPUTED_PAGE_BREAK_BEFORE },
	{ "page-break-after", COMPUTED_PAGE_BREAK_AFTER },
	{ "page-break-inside", COMPUTED_PAGE_BREAK_INSIDE },
	{ "-webkit-column-break-before", COMPUTED_WEBKIT_COLUMN_BREAK_BEFORE },
	{ "-webkit-column-break-after", COMPUTED_WEBKIT_COLUMN_BREAK_AFTER },
	{ "-webkit-column-break-inside", COMPUTED_WEBKIT_COLUMN_BREAK_INSIDE },
	{ "text-emphasis", COMPUTED_TEXT_EMPHASIS },
	{ "-webkit-mask-clip", COMPUTED_MASK_CLIP },
	{ "-webkit-mask-origin", COMPUTED_MASK_ORIGIN },
	{ "-webkit-mask-composite", COMPUTED_MASK_COMPOSITE },
	{ NULL, 0 }
};

/* The names in the table above, without its last empty entry. */
#define COMPUTED_SPECIAL_COUNT	(sizeof(computed_specials) / sizeof(computed_specials[0]) - 1U)
_Static_assert(COMPUTED_SPECIAL_COUNT * 2U <= COMPUTED_SPECIAL_SLOTS, "the special names fill at most half of their hash table");

static uint32_t computed_index_state;
static uint32_t computed_find_slots[COMPUTED_FIND_SLOTS];
static uint32_t computed_special_slots[COMPUTED_SPECIAL_SLOTS];
static uint32_t computed_shorthand_slots[COMPUTED_SHORTHAND_SLOTS];
static uint32_t computed_group_slots[COMPUTED_GROUP_SLOTS];

/* Hashes an ASCII name (FNV-1a over the characters). */
static uint32_t
computed_name_hash_ascii(
	const char *name)
{
	uint32_t hash;

	hash = 2166136261U;
	for (; *name != '\0'; name++) {
		hash ^= (unsigned char)*name;
		hash *= 16777619U;
	}
	return hash;
}

/* Hashes a string the same way, so equal names hash alike. */
static uint32_t
computed_name_hash_string(
	const struct vm_string *name)
{
	uint32_t hash;
	size_t index;

	hash = 2166136261U;
	for (index = 0; index < name->length; index++) {
		hash ^= (uint32_t)(vm_string_at(name, index) & 0xffffU);
		hash *= 16777619U;
	}
	return hash;
}

/* Puts the names of an array of entries (the name is each one's first member) into a table, numbering them from first. */
static void
computed_index_put(
	uint32_t *slots,
	size_t size,
	const void *entries,
	size_t stride,
	size_t count,
	size_t first)
{
	const char *const *name;
	uint32_t hash;
	size_t position;
	size_t index;

	for (index = 0; index < count; index++) {
		name = (const char *const *)((const char *)entries + stride * index);
		hash = computed_name_hash_ascii(*name);
		position = hash & (size - 1U);
		while (slots[position] != 0U)
			position = (position + 1U) & (size - 1U);
		slots[position] = (hash & 0xffff0000U) | (uint32_t)(first + index + 1U);
	}
}

/* Finds a name in a table: the entry's number (from first), or COMPUTED_NO_ENTRY. */
static size_t
computed_index_get(
	const uint32_t *slots,
	size_t size,
	const struct vm_string *name,
	uint32_t hash,
	const void *entries,
	size_t stride,
	size_t first)
{
	const char *const *candidate;
	size_t number;
	size_t position;

	for (position = hash & (size - 1U); slots[position] != 0U; position = (position + 1U) & (size - 1U)) {
		if ((slots[position] & 0xffff0000U) != (hash & 0xffff0000U))
			continue;
		number = (slots[position] & 0xffffU) - 1U - first;
		candidate = (const char *const *)((const char *)entries + stride * number);
		if (vm_string_equal_ascii(name, *candidate))
			return number;
	}
	return COMPUTED_NO_ENTRY;
}

/* Reports whether the tables are ready, building them the first time they are wanted. */
static int
computed_index_ready(void)
{
	uint32_t state;
	uint32_t expected;
	size_t entries;
	size_t shorthands;
	size_t groups;

	state = portable_atomic_load(&computed_index_state, PORTABLE_ACQUIRE);
	if (state == COMPUTED_INDEX_READY)
		return 1;
	if (state != COMPUTED_INDEX_NONE)
		return 0;

	/* One caller builds; any other meanwhile searches the lists in order. */
	expected = COMPUTED_INDEX_NONE;
	if (!portable_atomic_compare_exchange(&computed_index_state, &expected, COMPUTED_INDEX_BUILDING, 0, PORTABLE_ACQ_REL, PORTABLE_ACQUIRE))
		return 0;
	for (entries = 0; computed_entries[entries].name != NULL; entries++)
		;
	for (shorthands = 0; computed_box_shorthands[shorthands].name != NULL; shorthands++)
		;
	for (groups = 0; computed_border_groups[groups].name != NULL; groups++)
		;
	if (entries * 2U > COMPUTED_FIND_SLOTS || entries >= 0xffffU || shorthands * 2U > COMPUTED_SHORTHAND_SLOTS ||
	    groups * 2U > COMPUTED_GROUP_SLOTS) {
		portable_atomic_store(&computed_index_state, COMPUTED_INDEX_FAILED, PORTABLE_RELEASE);
		return 0;
	}

	computed_index_put(computed_special_slots, COMPUTED_SPECIAL_SLOTS, computed_specials, sizeof(computed_specials[0]), COMPUTED_SPECIAL_COUNT, 0);
	computed_index_put(computed_find_slots, COMPUTED_FIND_SLOTS, computed_entries, sizeof(computed_entries[0]), entries, 0);
	computed_index_put(computed_shorthand_slots, COMPUTED_SHORTHAND_SLOTS, computed_box_shorthands, sizeof(computed_box_shorthands[0]), shorthands, 0);
	computed_index_put(computed_group_slots, COMPUTED_GROUP_SLOTS, computed_border_groups, sizeof(computed_border_groups[0]), groups, 0);
	portable_atomic_store(&computed_index_state, COMPUTED_INDEX_READY, PORTABLE_RELEASE);
	return 1;
}

/* Reads a computed value as a C string in a buffer of its own. */
static int
computed_value_text(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	char *out,
	size_t size)
{
	struct vm_string *key;
	struct wb_buffer text;
	vm_value value;
	size_t length;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	key = vm_atom_from_ascii(realm->heap, name);
	if (key == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = bind_computed_value(realm, element, key, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	wb_buffer_init(&text);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &text);
	if (status == 0) {
		length = text.length < size - 1U ? text.length : size - 1U;
		memcpy(out, wb_buffer_string(&text), length);
		out[length] = '\0';
	}
	wb_buffer_release(&text);
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Writes the values of four sides (or corners) in their shortest form: a
 * value left out is the one opposite, and one for all when all are alike.
 */
static void
computed_join_sides(
	const char *const sides[4],
	char *text,
	size_t size)
{
	int opposite;
	int across;
	int beside;

	/* Which of them are alike. */
	opposite = strcmp(sides[0], sides[2]);
	across = strcmp(sides[1], sides[3]);
	beside = strcmp(sides[0], sides[1]);

	/* The fewest that say it. */
	if (across != 0)
		snprintf(text, size, "%s %s %s %s", sides[0], sides[1], sides[2], sides[3]);
	else if (opposite != 0)
		snprintf(text, size, "%s %s %s", sides[0], sides[1], sides[2]);
	else if (beside != 0)
		snprintf(text, size, "%s %s", sides[0], sides[1]);
	else
		snprintf(text, size, "%s", sides[0]);
}

/*
 * Writes the four corners' radii as border-radius does: the horizontal
 * ones, and after a slash the vertical ones when a corner has its own.
 * Each corner is one radius, or two with a space between them; the text of
 * a corner with two is cut there.
 */
static void
computed_join_corners(
	char corners[4][160],
	char *text,
	size_t size)
{
	const char *across[4];
	const char *down[4];
	char *at;
	size_t index;
	size_t length;
	int depth;
	int two;

	/* Finds each corner's radii: a space inside a function's parentheses does not part them. */
	two = 0;
	for (index = 0; index < 4U; index++) {
		across[index] = corners[index];
		down[index] = corners[index];
		depth = 0;
		for (at = corners[index]; *at != '\0'; at++) {
			if (*at == '(')
				depth++;
			if (*at == ')')
				depth--;
			if (*at == ' ' && depth == 0)
				break;
		}

		/* The second radius. */
		if (*at != '\0') {
			*at = '\0';
			down[index] = at + 1;
			two = 1;
		}
	}

	/* The horizontal radii, and the vertical ones when they differ. */
	computed_join_sides(across, text, size);
	if (!two)
		return;
	length = strlen(text);
	snprintf(text + length, size - length, " / ");
	length = strlen(text);
	computed_join_sides(down, text + length, size - length);
}

/* Reports a shorthand of the sides of a box (margin, border-width, border-top, border-inline and the like) as its longhands' values put together. */
static int
computed_box_shorthand(
	struct vm_realm *realm,
	struct dom_element *element,
	const struct vm_string *name,
	vm_value *result,
	int *found)
{
	const char *sides[4];
	char value[4][160];
	char text[1400];
	char first[700];
	char other[700];
	struct vm_string *key;
	struct wb_buffer buffer;
	vm_value one;
	uint32_t hash;
	size_t family;
	size_t index;
	size_t mark;
	int kind;
	int count;
	int hashed;
	int status;

	*found = 0;
	hashed = computed_index_ready();
	hash = 0;
	if (hashed) {
		hash = computed_name_hash_string(name);
		family = computed_index_get(computed_shorthand_slots, COMPUTED_SHORTHAND_SLOTS, name, hash, computed_box_shorthands, sizeof(computed_box_shorthands[0]), 0);
		if (family == COMPUTED_NO_ENTRY) {
			for (family = 0; computed_box_shorthands[family].name != NULL; family++)
				;
		}
	} else {
		for (family = 0; computed_box_shorthands[family].name != NULL; family++) {
			if (vm_string_equal_ascii(name, computed_box_shorthands[family].name))
				break;
		}
	}
	if (computed_box_shorthands[family].name != NULL) {
		kind = computed_box_shorthands[family].kind;
		count = kind;
		if (kind == 5)
			count = 4;

		/* Reads each longhand's text. */
		for (index = 0; index < (size_t)count; index++) {
			status = computed_value_text(realm, element, computed_box_shorthands[family].longhands[index], value[index], sizeof(value[index]));
			if (status != 0)
				return status;
		}
		*found = 1;
		if (kind == 5) {
			computed_join_corners(value, text, sizeof(text));
		} else if (kind == 4) {
			for (index = 0; index < 4U; index++)
				sides[index] = value[index];
			computed_join_sides(sides, text, sizeof(text));
		} else if (count == 2) {
			if (strcmp(value[0], value[1]) == 0)
				snprintf(text, sizeof(text), "%s", value[0]);
			else
				snprintf(text, sizeof(text), "%s %s", value[0], value[1]);
		} else {
			snprintf(text, sizeof(text), "%s %s %s", value[0], value[1], value[2]);
		}
		return bind_string(realm, text, result);
	}

	/* The border shorthands of several sides agree on every side, or are empty. */
	if (hashed) {
		family = computed_index_get(computed_group_slots, COMPUTED_GROUP_SLOTS, name, hash, computed_border_groups, sizeof(computed_border_groups[0]), 0);
		if (family == COMPUTED_NO_ENTRY) {
			for (family = 0; computed_border_groups[family].name != NULL; family++)
				;
		}
	} else {
		for (family = 0; computed_border_groups[family].name != NULL; family++) {
			if (vm_string_equal_ascii(name, computed_border_groups[family].name))
				break;
		}
	}
	if (computed_border_groups[family].name != NULL) {
		*found = 1;
		first[0] = '\0';

		/* Keeps each side's computed value pinned while reading and comparing sides. */
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &one);
		for (index = 0; index < 4U && computed_border_groups[family].sides[index] != NULL; index++) {
			key = vm_atom_from_ascii(realm->heap, computed_border_groups[family].sides[index]);
			if (key == NULL)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			status = bind_computed_value(realm, element, key, &one);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
			wb_buffer_init(&buffer);
			status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(one), &buffer);
			if (status != 0) {
				wb_buffer_release(&buffer);
				return vm_pin_return(realm->heap, mark, status);
			}
			snprintf(other, sizeof(other), "%.*s", (int)(buffer.length < sizeof(other) - 1U ? buffer.length : sizeof(other) - 1U), wb_buffer_string(&buffer));
			wb_buffer_release(&buffer);
			if (index == 0) {
				snprintf(first, sizeof(first), "%s", other);
			} else if (strcmp(first, other) != 0) {
				first[0] = '\0';
				break;
			}
		}
		vm_pin_leave(realm->heap, mark);
		status = bind_string(realm, first, result);
		if (status != 0)
			return status;

		/* Succeeded: reports the border group shorthand value. */
		return 0;
	}
	return 0;
}

/* Finds the property a CSS name reports; reports whether there is one. */
static int
computed_find(
	const struct vm_string *name,
	int *property)
{
	size_t index;
	uint32_t hash;
	int same;

	/* The tables, when they are ready: the special names first, as in the lists' order. */
	if (computed_index_ready()) {
		hash = computed_name_hash_string(name);
		index = computed_index_get(computed_special_slots, COMPUTED_SPECIAL_SLOTS, name, hash, computed_specials, sizeof(computed_specials[0]), 0);
		if (index != COMPUTED_NO_ENTRY) {
			*property = computed_specials[index].property;
			return computed_timeline_shown(*property);
		}
		index = computed_index_get(computed_find_slots, COMPUTED_FIND_SLOTS, name, hash, computed_entries, sizeof(computed_entries[0]), 0);
		if (index != COMPUTED_NO_ENTRY) {
			*property = computed_entries[index].property;
			return computed_timeline_shown(*property);
		}
		return 0;
	}

	/* The names item() does not list, then each entry's name. */
	for (index = 0; computed_specials[index].name != NULL; index++) {
		if (vm_string_equal_ascii(name, computed_specials[index].name)) {
			*property = computed_specials[index].property;
			return computed_timeline_shown(*property);
		}
	}
	for (index = 0; computed_entries[index].name != NULL; index++) {
		same = vm_string_equal_ascii(name, computed_entries[index].name);
		if (same) {
			*property = computed_entries[index].property;
			return computed_timeline_shown(*property);
		}
	}

	/* No such property. */
	return 0;
}

/* Computes an element's style, by the cascade alone where the host can (ENOENT when there is none). */
static int
computed_cascaded_style(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style)
{
	if (window->host.cascaded_style != NULL)
		return window->host.cascaded_style(window->host.context, element, style);
	if (window->host.computed_style != NULL)
		return window->host.computed_style(window->host.context, element, style);
	if (!window->owned || window->context_depth == 0 || window->detached)
		return ENOENT;
	return bind_style_context_compute(window, element, style);
}

/*
 * Tells whether the box a node's children make is laid out by a flex or a grid container: the node's (from, an element of
 * the flat tree), or past those that make no box of their own, their nearest such ancestor's.
 */
static int
computed_flex_or_grid_parent(
	struct bind_window *window,
	struct dom_node *from)
{
	struct css_style *parent_style;
	struct dom_node *parent;
	int container;
	int error;

	container = 0;
	parent = from;
	while (parent != NULL && parent->type == DOM_ELEMENT) {
		parent_style = malloc(sizeof(*parent_style));
		if (parent_style == NULL)
			return 0;
		error = computed_cascaded_style(window, (struct dom_element *)parent, parent_style);

		/* A parent that makes no box of its own passes the question on to its own parent. */
		if (error == 0 && parent_style->display == CSS_DISPLAY_CONTENTS) {
			free(parent_style);
			parent = dom_flat_parent(parent);
			continue;
		}
		if (error == 0 && (parent_style->display == CSS_DISPLAY_FLEX ||
		    parent_style->display == CSS_DISPLAY_INLINE_FLEX ||
		    parent_style->display == CSS_DISPLAY_GRID || parent_style->display == CSS_DISPLAY_INLINE_GRID))
			container = 1;
		free(parent_style);
		break;
	}
	return container;
}

/*
 * Tells whether an element's box, or its ::before's or ::after's (pseudo), is a flex or grid item: an in-flow box whose
 * parent box is a flex or grid container.  Other pseudo-elements and generated content that is none make no item.
 */
static int
computed_flex_or_grid_item(
	struct bind_window *window,
	struct dom_element *element,
	const struct css_style *style,
	int pseudo)
{
	if (style->display == CSS_DISPLAY_NONE || style->display == CSS_DISPLAY_CONTENTS ||
	    style->position == CSS_POSITION_ABSOLUTE || style->position == CSS_POSITION_FIXED)
		return 0;
	if (pseudo == 0)
		return computed_flex_or_grid_parent(window, dom_flat_parent(&element->node));
	if ((pseudo != CSS_PSEUDO_ELEMENT_BEFORE && pseudo != CSS_PSEUDO_ELEMENT_AFTER) || style->content_kind != CSS_CONTENT_LIST)
		return 0;
	return computed_flex_or_grid_parent(window, &element->node);
}

/*
 * Gives a pseudo-element the display and the placement its box has whatever its rules say: a marker is inline inside
 * its list item and an inline block, keeping its spaces, outside it; a first letter is inline unless it floats, when it
 * is a block; a first line is inline.  None of them is positioned, and only a first letter floats.
 */
static void
computed_pseudo_display(
	struct css_style *style,
	int pseudo)
{
	if (pseudo == CSS_PSEUDO_ELEMENT_MARKER) {
		style->display = style->list_style_inside ? CSS_DISPLAY_INLINE : CSS_DISPLAY_INLINE_BLOCK;
		if (!style->list_style_inside)
			style->white_space = CSS_WHITE_SPACE_PRE;
		style->float_side = CSS_FLOAT_NONE;
	} else if (pseudo == CSS_PSEUDO_ELEMENT_FIRST_LETTER) {
		style->display = style->float_side != CSS_FLOAT_NONE ? CSS_DISPLAY_BLOCK : CSS_DISPLAY_INLINE;
	} else if (pseudo == CSS_PSEUDO_ELEMENT_FIRST_LINE) {
		style->display = CSS_DISPLAY_INLINE;
		style->float_side = CSS_FLOAT_NONE;
	} else {
		return;
	}
	style->position = CSS_POSITION_STATIC;
}

/*
 * Turns an inline-level display into its block-level equivalent (CSS Display 3).  The box of a ::before, an ::after
 * or a ::marker (pseudo) is a child of its element's; a first letter or line is never blockified.
 */
static void
computed_blockify(
	struct bind_window *window,
	struct dom_element *element,
	struct css_style *style,
	int pseudo)
{
	int blockify;

	if (pseudo == CSS_PSEUDO_ELEMENT_FIRST_LETTER || pseudo == CSS_PSEUDO_ELEMENT_FIRST_LINE)
		return;
	if (style->display != CSS_DISPLAY_INLINE && style->display != CSS_DISPLAY_INLINE_BLOCK &&
	    style->display != CSS_DISPLAY_INLINE_TABLE && style->display != CSS_DISPLAY_INLINE_FLEX &&
	    style->display != CSS_DISPLAY_INLINE_GRID)
		return;
	blockify = style->float_side != CSS_FLOAT_NONE || style->position == CSS_POSITION_ABSOLUTE ||
	    style->position == CSS_POSITION_FIXED;
	if (!blockify && (pseudo == CSS_PSEUDO_ELEMENT_BEFORE || pseudo == CSS_PSEUDO_ELEMENT_AFTER ||
	    pseudo == CSS_PSEUDO_ELEMENT_MARKER))
		blockify = computed_flex_or_grid_parent(window, &element->node);
	else if (!blockify)
		blockify = computed_flex_or_grid_parent(window, dom_flat_parent(&element->node));
	if (!blockify)
		return;
	if (style->display == CSS_DISPLAY_INLINE_TABLE)
		style->display = CSS_DISPLAY_TABLE;
	else if (style->display == CSS_DISPLAY_INLINE_FLEX)
		style->display = CSS_DISPLAY_FLEX;
	else if (style->display == CSS_DISPLAY_INLINE_GRID)
		style->display = CSS_DISPLAY_GRID;
	else
		style->display = CSS_DISPLAY_BLOCK;
}

/*
 * Writes the resolved grid-template: the rows and the columns around a slash, and with named areas each area row as
 * a string followed by its row's size (an auto size is left out).
 */
static int
computed_grid_template(
	struct bind_window *window,
	struct dom_element *element,
	const struct css_style *style,
	struct wb_units *out)
{
	struct wb_units rows;
	struct wb_units columns;
	struct wb_units areas;
	size_t index;
	size_t start;
	size_t depth;
	size_t pos;
	size_t row;
	int quoted;
	int error;

	wb_units_init(&rows);
	wb_units_init(&columns);
	wb_units_init(&areas);
	if (style->row_count > 0)
		error = computed_write_tracks(style->rows, style->row_count, style->row_names, &rows);
	else
		error = computed_write(window, element, COMPUTED_GRID_TEMPLATE_ROWS, &rows);
	if (error == 0 && style->column_count > 0)
		error = computed_write_tracks(style->columns, style->column_count, style->column_names, &columns);
	else if (error == 0)
		error = computed_write(window, element, COMPUTED_GRID_TEMPLATE_COLUMNS, &columns);
	if (error == 0)
		error = css_grid_areas_serialize(style->areas, &areas);
	if (error != 0 || rows.length == 0 || columns.length == 0 || areas.length == 0) {
		wb_units_release(&rows);
		wb_units_release(&columns);
		wb_units_release(&areas);
		return error;
	}

	/* Without areas: none when both track lists are none, else rows / columns. */
	if (areas.length == 4U && areas.data[0] == 'n') {
		if (rows.length == 4U && rows.data[0] == 'n' && columns.length == 4U && columns.data[0] == 'n') {
			error = computed_ascii("none", out);
		} else {
			error = wb_units_append(out, rows.data, rows.length);
			if (error == 0)
				error = computed_ascii(" / ", out);
			if (error == 0)
				error = wb_units_append(out, columns.data, columns.length);
		}
		wb_units_release(&rows);
		wb_units_release(&columns);
		wb_units_release(&areas);
		return error;
	}

	/* With areas: each string, then the row's size taken from the list of rows (a name in the list is not shown here). */
	pos = 0;
	row = 0;
	for (index = 0; index < areas.length && error == 0; ) {
		if (areas.data[index] != '"') {
			index++;
			continue;
		}
		start = index;
		quoted = 1;
		for (index++; index < areas.length && quoted; index++) {
			if (areas.data[index] == '"')
				quoted = 0;
		}
		if (row != 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = wb_units_append(out, areas.data + start, index - start);
		row++;

		/* The next size in the rows list: a word up to a space outside brackets. */
		while (pos < rows.length && rows.data[pos] == ' ')
			pos++;
		start = pos;
		depth = 0;
		for (; pos < rows.length && (depth != 0 || rows.data[pos] != ' '); pos++) {
			if (rows.data[pos] == '(' || rows.data[pos] == '[')
				depth++;
			else if (rows.data[pos] == ')' || rows.data[pos] == ']')
				depth--;
		}
		if (error == 0 && pos > start && !(pos - start == 4U && rows.data[start] == 'a' && rows.data[start + 1] == 'u') &&
		    !(pos - start == 4U && rows.data[start] == 'n')) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = wb_units_append(out, rows.data + start, pos - start);
		}
	}
	if (error == 0)
		error = computed_ascii(" / ", out);
	if (error == 0)
		error = wb_units_append(out, columns.data, columns.length);
	wb_units_release(&rows);
	wb_units_release(&columns);
	wb_units_release(&areas);
	return error;
}

/* Writes translate: none, or the x length, with the y one unless it is a zero in pixels, and the z one when it is not zero. */
static int
computed_write_translate(
	const struct css_style *style,
	struct wb_units *out)
{
	int error;

	if ((style->transform_own & CSS_OWN_TRANSLATE) == 0)
		return computed_ascii("none", out);
	error = computed_length(&style->translate_own[0], out);
	if (error != 0)
		return error;
	if (style->translate_own[1].unit == CSS_UNIT_PX && style->translate_own[1].value == 0.0f && style->translate_own[1].offset == 0.0f &&
	    style->translate_own_z == 0.0f)
		return 0;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	error = computed_length(&style->translate_own[1], out);
	if (error != 0 || style->translate_own_z == 0.0f)
		return error;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_pixels(style->translate_own_z, out);
}

/* Writes scale: none, or the x factor, with the y one when it differs and the z one when it is not one. */
static int
computed_write_scale(
	const struct css_style *style,
	struct wb_units *out)
{
	int error;

	if ((style->transform_own & CSS_OWN_SCALE) == 0)
		return computed_ascii("none", out);
	error = computed_number(style->scale_own[0], out);
	if (error != 0)
		return error;
	if (style->scale_own[2] == 1.0f && style->scale_own[0] == style->scale_own[1])
		return 0;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	error = computed_number(style->scale_own[1], out);
	if (error != 0 || style->scale_own[2] == 1.0f)
		return error;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_number(style->scale_own[2], out);
}

/* Writes rotate: none, an angle alone for the z axis, an axis name with its angle for x, y or z, else the axis and the angle. */
static int
computed_write_rotate(
	const struct css_style *style,
	struct wb_units *out)
{
	const float *rotate;
	float angle;
	int index;
	int error;

	if ((style->transform_own & CSS_OWN_ROTATE) == 0)
		return computed_ascii("none", out);
	rotate = style->rotate_own;
	angle = rotate[3];

	/* One axis alone: its name, and the angle negated when the axis points the other way. */
	index = -1;
	if (rotate[1] == 0.0f && rotate[2] == 0.0f && rotate[0] != 0.0f)
		index = 0;
	else if (rotate[0] == 0.0f && rotate[2] == 0.0f && rotate[1] != 0.0f)
		index = 1;
	else if (rotate[0] == 0.0f && rotate[1] == 0.0f && rotate[2] != 0.0f)
		index = 2;
	if (index >= 0) {
		if (rotate[index] < 0.0f)
			angle = -angle;
		if (index != 2) {
			error = computed_ascii(index == 0 ? "x " : "y ", out);
			if (error != 0)
				return error;
		}
	} else {
		for (index = 0; index < 3; index++) {
			error = computed_number(rotate[index], out);
			if (error != 0)
				return error;
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
	}
	error = computed_number(angle, out);
	if (error != 0)
		return error;
	return computed_ascii("deg", out);
}

/*
 * Gets into a caller's style the style of the element or pseudo-element that
 * bind_computed_element named last: ENOENT when it has none (a pseudo-element
 * argument that did not parse, an element outside the document or detached).
 * layout_bound tells that the value wanted is one the layout gives, or is
 * COMPUTED_STYLE_CUSTOM for a style whose custom properties are read.
 */
static int
computed_style_take(
	struct bind_window *window,
	struct dom_element *element,
	int layout_bound,
	struct css_style *style)
{
	int error;

	/* A pseudo-element argument that did not parse has no values. */
	if (computed_pseudo < 0)
		return ENOENT;

	/* Primary pages keep their host path; initial children own their cascade. */
	if (computed_pseudo != 0 && window->host.vt_pseudo_style != NULL) {
		error = window->host.vt_pseudo_style(window->host.context, element, computed_pseudo, computed_pseudo_name(element), style);
	} else if (computed_pseudo != 0 && window->host.computed_style == NULL) {
		error = bind_style_context_compute_pseudo(window, element, computed_pseudo, computed_pseudo_name(element), style);
	} else if (layout_bound == COMPUTED_STYLE_CUSTOM && window->host.custom_style != NULL) {
		/* The style the engine keeps: a box's copy does not follow a change of a custom property alone. */
		error = window->host.custom_style(window->host.context, element, style);
	} else if (computed_pseudo == 0 && window->host.cascaded_style != NULL && !layout_bound) {
		/* A value the layout does not decide needs no new layout. */
		error = window->host.cascaded_style(window->host.context, element, style);
	} else if (window->host.computed_style != NULL) {
		error = window->host.computed_style(window->host.context, element, style);
	} else {
		error = bind_style_context_compute(window, element, style);
	}
	return error;
}

/*
 * Writes the resolved value of a property of an element: nothing for an
 * element outside the document.
 */
static int
computed_write(
	struct bind_window *window,
	struct dom_element *element,
	int property,
	struct wb_units *out)
{
	struct css_style *style;
	struct bind_box box;
	int layout_bound;
	int found;
	int handled;
	int error;

	/* Only active initial children can compute without a primary page host. */
	if (window->host.computed_style == NULL) {
		if (!window->owned ||
		    window->context_depth == 0 ||
		    window->detached)
			return 0;
	}

	/* The element's style (on the heap: it is large). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;

	/* Whether the value is a used one the layout gives. */
	layout_bound = computed_layout_bound(property);
	if (computed_plain)
		layout_bound = 0;

	/* The style of the element or its pseudo-element. */
	error = computed_style_take(window, element, layout_bound, style);

	/* Detached or disconnected elements, and a pseudo-element argument that did not parse, have empty resolved values. */
	if (error == ENOENT) {
		free(style);
		return 0;
	}

	/* Any other failure. */
	if (error != 0) {
		free(style);
		return error;
	}

	/* A pseudo-element's own display and placement. */
	computed_pseudo_display(style, computed_pseudo);

	/* Lengths are reported unzoomed: the zoom the element's lengths were scaled by is taken off in the numbers written. */
	computed_zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;

	/* A corner radius: its horizontal and vertical radii (one when they are alike). */
	if (property >= COMPUTED_RADIUS_FIRST && property <= COMPUTED_RADIUS_LAST) {
		error = computed_write_radius(style, property - COMPUTED_RADIUS_FIRST, out);
		free(style);
		return error;
	}

	/* A flow-relative property is the physical one it maps to here. */
	if (property >= COMPUTED_LOGICAL_FIRST && property <= COMPUTED_LOGICAL_LAST)
		property = computed_logical_property(style, property);
	if (property >= COMPUTED_SIZE_FIRST && property <= COMPUTED_SIZE_LAST) {
		static const int sizes[6][2] = {
			{ COMPUTED_WIDTH, COMPUTED_HEIGHT }, { COMPUTED_HEIGHT, COMPUTED_WIDTH },
			{ COMPUTED_MIN_WIDTH, COMPUTED_MIN_HEIGHT }, { COMPUTED_MIN_HEIGHT, COMPUTED_MIN_WIDTH },
			{ COMPUTED_MAX_WIDTH, COMPUTED_MAX_HEIGHT }, { COMPUTED_MAX_HEIGHT, COMPUTED_MAX_WIDTH }
		};

		property = sizes[property - COMPUTED_SIZE_FIRST][style->writing_mode != CSS_WRITING_HORIZONTAL_TB];
	}

	/* The computed display of a floated, positioned or flex or grid item box is blockified. */
	if (property == COMPUTED_DISPLAY)
		computed_blockify(window, element, style, computed_pseudo);

	/* The grid-template shorthand is its longhands put together. */
	if (property == COMPUTED_GRID_TEMPLATE) {
		error = computed_grid_template(window, element, style, out);
		free(style);
		return error;
	}

	/* The grid shorthand joins its six longhands with " / ". */
	if (property == COMPUTED_GRID) {
		static const int grid_parts[6] = {
			COMPUTED_GRID_TEMPLATE_ROWS, COMPUTED_GRID_TEMPLATE_COLUMNS, COMPUTED_GRID_TEMPLATE_AREAS,
			COMPUTED_GRID_AUTO_FLOW, COMPUTED_GRID_AUTO_ROWS, COMPUTED_GRID_AUTO_COLUMNS
		};
		size_t gi;

		error = 0;
		for (gi = 0; error == 0 && gi < 6U; gi++) {
			if (gi > 0U)
				error = computed_ascii(" / ", out);
			if (error == 0)
				error = computed_write(window, element, grid_parts[gi], out);
		}
		free(style);
		return error;
	}

	/* A scroll timeline shorthand is its longhands put together. */
	if (property == COMPUTED_ANIMATION_RANGE || property == COMPUTED_SCROLL_TIMELINE || property == COMPUTED_VIEW_TIMELINE) {
		error = computed_timeline_shorthand(window->realm->heap, style, property, out);
		free(style);
		return error;
	}

	/* Grid template axes resolve from actual track sizing when the host can copy them. */
	error = computed_write_grid(window, element, style, property, out, &handled);
	if (error != 0) {
		free(style);
		return error;
	}

	/* A resolved Grid query already wrote the complete property value. */
	if (handled) {
		free(style);
		return 0;
	}

	/* Its box, for the used values (a value the layout does not give needs none). */
	memset(&box, 0, sizeof(box));
	found = 0;
	if (layout_bound && (computed_pseudo == CSS_PSEUDO_ELEMENT_BEFORE || computed_pseudo == CSS_PSEUDO_ELEMENT_AFTER ||
	    computed_pseudo == CSS_PSEUDO_ELEMENT_VT_ROOT)) {
		/* A ::before's, an ::after's or a shown view transition's box is its own: with no way to read it, there is none. */
		if (window->host.pseudo_box != NULL)
			found = window->host.pseudo_box(window->host.context, &element->node, computed_pseudo, &box);
	} else if (layout_bound && computed_pseudo != CSS_PSEUDO_ELEMENT_FIRST_LETTER && computed_pseudo != CSS_PSEUDO_ELEMENT_FIRST_LINE &&
	    computed_pseudo != CSS_PSEUDO_ELEMENT_HIGHLIGHT && computed_pseudo != CSS_PSEUDO_ELEMENT_SELECTION &&
	    computed_pseudo != CSS_PSEUDO_ELEMENT_TARGET_TEXT &&
	    computed_pseudo != CSS_PSEUDO_ELEMENT_MARKER &&
	    (computed_pseudo < CSS_PSEUDO_ELEMENT_VT_GROUP || computed_pseudo > CSS_PSEUDO_ELEMENT_VT_NEW) && window->host.node_box != NULL) {
		found = window->host.node_box(window->host.context, &element->node, &box);
	}

	/*
	 * An automatic minimum size stays auto only on a flex or grid item; with no box (a pseudo-element's is known only by
	 * the box the layout gives it) or on any other box it is zero.
	 */
	if (!computed_plain &&
	    ((property == COMPUTED_MIN_WIDTH && style->min_width.unit == CSS_UNIT_AUTO) ||
	     (property == COMPUTED_MIN_HEIGHT && style->min_height.unit == CSS_UNIT_AUTO))) {
		if (box.no_generated_box || (computed_pseudo != 0 && !found) ||
		    !computed_flex_or_grid_item(window, element, style, computed_pseudo)) {
			free(style);
			return computed_pixels(0.0, out);
		}
	}

	/* A computed transform is its functions, not the matrix of a box. */
	if (computed_plain && property == COMPUTED_TRANSFORM && style->transform_set) {
		error = computed_write_functions(style, out);
		free(style);
		return error;
	}

	/* What an svg places has its sizes and its transform against the svg's viewport. */
	error = 0;
	handled = 0;
	if (computed_pseudo == 0)
		error = computed_write_svg(element, style, &box, property, out, &handled);
	if (error != 0 || handled) {
		free(style);
		return error;
	}

	/* The boxes of a view transition's pseudo-elements are not read, but a group's transform resolves against its own size. */
	if (!found && property == COMPUTED_TRANSFORM && computed_pseudo >= CSS_PSEUDO_ELEMENT_VT_GROUP && computed_pseudo <= CSS_PSEUDO_ELEMENT_VT_NEW &&
	    style->width.unit == CSS_UNIT_PX && style->height.unit == CSS_UNIT_PX) {
		box.width = (double)style->width.value;
		box.height = (double)style->height.value;
		box.block = 1;
		found = 1;
	}

	/* Serialize the ordinary resolved value before releasing its style copy. */
	computed_owner = element;
	error = computed_write_used(style, &box, found, property, out);
	computed_owner = NULL;
	free(style);
	/* A failed property serialization cannot publish a complete value. */
	if (error != 0)
		return error;

	/* Succeeded: the ordinary resolved property value is complete. */
	return 0;
}

/*
 * Tells whether a property's resolved value is a used one the layout
 * gives (sizes, margins, paddings and insets, by their physical or
 * flow-relative names, and the grid templates), so it is read from a page
 * laid out as it is now.
 */
static int
computed_layout_bound(
	int property)
{
	/* The flow-relative names map to physical ones by the style. */
	if (property >= COMPUTED_LOGICAL_FIRST && property <= COMPUTED_LOGICAL_LAST)
		return 1;
	if (property >= COMPUTED_SIZE_FIRST && property <= COMPUTED_SIZE_LAST)
		return 1;

	/* Chooses by the property. */
	switch (property) {
	case COMPUTED_WIDTH:
	case COMPUTED_HEIGHT:
	case COMPUTED_MIN_WIDTH:
	case COMPUTED_MIN_HEIGHT:
	case COMPUTED_MARGIN_TOP:
	case COMPUTED_MARGIN_RIGHT:
	case COMPUTED_MARGIN_BOTTOM:
	case COMPUTED_MARGIN_LEFT:
	case COMPUTED_PADDING_TOP:
	case COMPUTED_PADDING_RIGHT:
	case COMPUTED_PADDING_BOTTOM:
	case COMPUTED_PADDING_LEFT:
	case COMPUTED_TOP:
	case COMPUTED_RIGHT:
	case COMPUTED_BOTTOM:
	case COMPUTED_LEFT:
	case COMPUTED_TRANSFORM:
	case COMPUTED_TRANSFORM_ORIGIN:
	case COMPUTED_PERSPECTIVE_ORIGIN:
	case COMPUTED_GRID_TEMPLATE_COLUMNS:
	case COMPUTED_GRID_TEMPLATE_ROWS:
	case COMPUTED_GRID_TEMPLATE:
	case COMPUTED_GRID:
		return 1;
	default:
		break;
	}

	/* Every other value is the style's. */
	return 0;
}

/* Writes a string's characters as the inside of a double-quoted string: a control character as its code point, a quote or backslash escaped. */
static int
computed_write_string_body(
	const struct vm_string *part,
	struct wb_units *out)
{
	size_t unit;
	uint32_t code;
	char escape[8];
	int error;

	error = 0;
	for (unit = 0; error == 0 && part != NULL && unit < part->length; unit++) {
		code = vm_string_at(part, unit);

		/* A control character is escaped as its code point, a quote or backslash with a backslash. */
		if (code < 0x20 || code == 0x7f) {
			snprintf(escape, sizeof(escape), "\\%x ", (unsigned)code);
			error = computed_ascii(escape, out);
			continue;
		}
		if (code == '"' || code == '\\')
			error = wb_units_append_code_point(out, '\\');
		if (error == 0)
			error = wb_units_append_code_point(out, code);
	}
	return error;
}

/* Writes a counter() or counters() item as it computes: the style only when it is not decimal. */
static int
computed_write_counter(
	const struct css_content_item *item,
	struct wb_units *out)
{
	int error;

	error = computed_ascii(item->kind == CSS_CONTENT_ITEM_COUNTERS ? "counters(" : "counter(", out);
	if (error == 0)
		error = vm_string_append_units(item->text, out);
	if (error == 0 && item->kind == CSS_CONTENT_ITEM_COUNTERS) {
		error = computed_ascii(", \"", out);
		if (error == 0)
			error = computed_write_string_body(item->separator, out);
		if (error == 0)
			error = computed_ascii("\"", out);
	}
	if (error == 0 && item->style_name != NULL) {
		error = computed_ascii(", ", out);
		if (error == 0)
			error = vm_string_append_units(item->style_name, out);
	}
	if (error == 0)
		error = computed_ascii(")", out);
	return error;
}

/* Writes the computed quotes: auto, none, or the strings quoted and separated by spaces. */
static int
computed_write_quotes(
	const struct css_quotes *quotes,
	struct wb_units *out)
{
	size_t index;
	int error;

	if (quotes == NULL)
		return computed_ascii("auto", out);
	if (quotes->count == 0)
		return computed_ascii("none", out);
	error = 0;
	for (index = 0; error == 0 && index < quotes->count; index++) {
		if (index > 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_ascii("\"", out);
		if (error == 0)
			error = computed_write_string_body(quotes->strings[index], out);
		if (error == 0)
			error = computed_ascii("\"", out);
	}
	return error;
}

/* Writes a computed counter-reset, counter-increment or counter-set: none, or each name with its number, separated by spaces. */
static int
computed_write_counters(
	const struct css_counter_list *list,
	struct wb_units *out)
{
	char number[16];
	size_t index;
	int error;

	if (list == NULL || list->count == 0)
		return computed_ascii("none", out);
	error = 0;
	for (index = 0; error == 0 && index < list->count; index++) {
		if (index > 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = vm_string_append_units(list->ops[index].name, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0) {
			snprintf(number, sizeof(number), "%d", list->ops[index].value);
			error = computed_ascii(number, out);
		}
	}
	return error;
}

/*
 * Writes the computed content: normal for an element, none for a pseudo-element without any, else its items in order.  The strings
 * and the values of the attr() items (the element's; a missing attribute adds nothing) that follow each other make one quoted
 * string; the other items follow separated by spaces, and the alternative text after " /".  With no element known, each attr()
 * item is written as it was given.
 */
static int
computed_write_content(
	const struct css_style *style,
	struct wb_units *out)
{
	const struct css_content_item *item;
	const struct dom_attribute *attribute;
	const struct vm_string *part;
	size_t index;
	int in_string;
	int in_alt;
	int written;
	int error;

	if (style->content == NULL || style->content->count == 0)
		return computed_ascii(computed_pseudo == CSS_PSEUDO_ELEMENT_BEFORE || computed_pseudo == CSS_PSEUDO_ELEMENT_AFTER ? "none" : "normal", out);
	error = 0;
	in_string = 0;
	in_alt = 0;
	written = 0;
	for (index = 0; error == 0 && index < style->content->count; index++) {
		item = &style->content->items[index];

		/* The alternative text starts after a slash. */
		if (item->is_alt && !in_alt) {
			in_alt = 1;
			if (in_string)
				error = computed_ascii("\"", out);
			in_string = 0;
			if (error == 0)
				error = computed_ascii(written ? " /" : "/", out);
			if (error != 0)
				break;
			written = 1;
		}

		/* A string, or an attribute's value, joins the string before it. */
		if (item->kind == CSS_CONTENT_ITEM_STRING || (item->kind == CSS_CONTENT_ITEM_ATTR && computed_owner != NULL)) {
			part = item->text;
			if (item->kind == CSS_CONTENT_ITEM_ATTR) {
				attribute = dom_element_find_attribute(computed_owner, DOM_NS_NONE, item->text);
				part = attribute != NULL ? attribute->value : NULL;
			}
			if (!in_string) {
				if (written)
					error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_ascii("\"", out);
				in_string = 1;
				written = 1;
			}
			if (error == 0)
				error = computed_write_string_body(part, out);
			continue;
		}

		/* Another item stands alone. */
		if (in_string)
			error = computed_ascii("\"", out);
		in_string = 0;
		if (error == 0 && written)
			error = computed_ascii(" ", out);
		if (error != 0)
			break;
		written = 1;
		switch (item->kind) {
		case CSS_CONTENT_ITEM_ATTR:
			/* No element: the item as it was given. */
			error = computed_ascii("attr(", out);
			if (error == 0)
				error = vm_string_append_units(item->text, out);
			if (error == 0)
				error = computed_ascii(")", out);
			break;
		case CSS_CONTENT_ITEM_COUNTER:
		case CSS_CONTENT_ITEM_COUNTERS:
			error = computed_write_counter(item, out);
			break;
		case CSS_CONTENT_ITEM_OPEN_QUOTE:
			error = computed_ascii("open-quote", out);
			break;
		case CSS_CONTENT_ITEM_CLOSE_QUOTE:
			error = computed_ascii("close-quote", out);
			break;
		case CSS_CONTENT_ITEM_NO_OPEN_QUOTE:
			error = computed_ascii("no-open-quote", out);
			break;
		case CSS_CONTENT_ITEM_NO_CLOSE_QUOTE:
			error = computed_ascii("no-close-quote", out);
			break;
		default:
			if (item->image_set != NULL)
				error = computed_write_image_set(item->image_set, out);
			else
				error = computed_write_url(item->text, out);
			break;
		}
	}
	if (error == 0 && in_string)
		error = computed_ascii("\"", out);
	return error;
}

/* Gives the physical corner a corner of the eight (four physical, then the flow-relative ones: start-start, start-end, end-end, end-start) is. */
static int
computed_radius_corner(
	const struct css_style *style,
	int index)
{
	int vertical;
	int block_side;
	int inline_side;
	int row;
	int column;
	int corner;

	if (index < 4)
		return index;

	/* A flow-relative corner is the physical one the block and inline sides name. */
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	block_side = CSS_TOP;
	if (style->writing_mode == CSS_WRITING_VERTICAL_LR)
		block_side = CSS_LEFT;
	if (style->writing_mode == CSS_WRITING_VERTICAL_RL)
		block_side = CSS_RIGHT;
	inline_side = vertical ? CSS_TOP : CSS_LEFT;
	if ((style->direction == CSS_DIRECTION_RTL) != (vertical && style->writing_sideways == 1))
		inline_side = vertical ? CSS_BOTTOM : CSS_RIGHT;
	row = (index - 4) >= 2 ? (block_side + 2) % 4 : block_side;
	column = (index - 4) == 1 || (index - 4) == 2 ? (inline_side + 2) % 4 : inline_side;
	if (row == CSS_LEFT || row == CSS_RIGHT) {
		corner = row;
		row = column;
		column = corner;
	}
	if (row == CSS_TOP)
		corner = column == CSS_LEFT ? CSS_TOP_LEFT : CSS_TOP_RIGHT;
	else
		corner = column == CSS_LEFT ? CSS_BOTTOM_LEFT : CSS_BOTTOM_RIGHT;
	return corner;
}

/*
 * Writes a corner's computed radius: the first four are the physical corners, the next four the flow-relative
 * ones (start-start, start-end, end-end, end-start); a vertical writing mode swaps their horizontal and vertical radii.
 */
static int
computed_write_radius(
	const struct css_style *style,
	int index,
	struct wb_units *out)
{
	const struct css_length *first;
	const struct css_length *second;
	int corner;
	int swap;
	int error;

	corner = computed_radius_corner(style, index);
	swap = 0;

	/* The radii, horizontal then vertical. */
	first = &style->radius[corner][0];
	second = &style->radius[corner][1];
	error = computed_length(first, out);
	if (error != 0)
		return error;
	if (swap || first->unit != second->unit || first->value != second->value || first->offset != second->offset) {
		error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_length(second, out);
	}
	return error;
}

/* Writes a subgrid axis: "subgrid" and the names of each of the lines it spans (as it was declared when it has no box in a grid). */
static int
computed_write_subgrid(
	struct bind_window *window,
	struct dom_element *element,
	const struct css_style *style,
	int columns,
	struct wb_units *out)
{
	struct css_line_names *lines;
	struct wb_vector sizes;
	const struct css_subgrid_names *declared;
	int span;
	int leading;
	int repeats;
	int found;
	int line;
	int error;

	/* How many tracks of its parent the subgrid spans: the layout's answer, which a computed value does not have. */
	span = 0;
	if (!computed_plain && window->host.grid_tracks != NULL) {
		wb_vector_init(&sizes, sizeof(double));
		leading = 0;
		repeats = 0;
		found = 0;
		error = window->host.grid_tracks(window->host.context, &element->node, columns, &sizes, &leading, &repeats, &found);
		wb_vector_release(&sizes);
		if (error != 0)
			return error;
		if (found)
			span = repeats;
	}

	/* Without a layout, the lists as declared. */
	if (span <= 0)
		return computed_ascii(columns ? style->column_subgrid : style->row_subgrid, out);

	/* The declared lists laid over the lines. */
	if (span > CSS_TRACKS)
		span = CSS_TRACKS;
	lines = calloc((size_t)span + 1U, sizeof(*lines));
	if (lines == NULL)
		return ENOMEM;
	declared = columns ? style->column_subgrid_names : style->row_subgrid_names;
	css_subgrid_lines(declared, span + 1, lines);

	/* "subgrid", then a bracketed list for each line. */
	error = computed_ascii("subgrid", out);
	for (line = 0; error == 0 && line <= span; line++) {
		error = computed_ascii(" ", out);
		if (error == 0)
			error = css_line_names_serialize(&lines[line], out);
	}
	free(lines);
	return error;
}

/* Writes a supported Grid template axis from copied actual layout values. */
static int
computed_write_grid(
	struct bind_window *window,
	struct dom_element *element,
	const struct css_style *style,
	int property,
	struct wb_units *out,
	int *handled)
{
	struct wb_vector sizes;
	const struct css_name_lines *names;
	const double *tracks;
	size_t index;
	int explicit_count;
	int columns;
	const struct css_track_repeat *repeat;
	struct css_line_names named;
	int leading;
	int repeats;
	int line;
	int found;
	int error;

	/* Other properties, including grid-auto axes, retain their computed serialization. */
	*handled = 0;
	if (property != COMPUTED_GRID_TEMPLATE_COLUMNS && property != COMPUTED_GRID_TEMPLATE_ROWS)
		return 0;

	/* An element that is not a grid container reports a template with a repeat() as written. */
	if (style->display != CSS_DISPLAY_GRID && style->display != CSS_DISPLAY_INLINE_GRID &&
	    (property == COMPUTED_GRID_TEMPLATE_COLUMNS ? style->column_declared != NULL : style->row_declared != NULL)) {
		*handled = 1;
		return computed_ascii(property == COMPUTED_GRID_TEMPLATE_COLUMNS ? style->column_declared : style->row_declared, out);
	}

	/* A subgrid axis is its line-name lists, one for each line it spans once it has been laid out in a grid. */
	if (property == COMPUTED_GRID_TEMPLATE_COLUMNS ? style->column_subgrid != NULL : style->row_subgrid != NULL) {
		*handled = 1;
		error = computed_write_subgrid(window, element, style, property == COMPUTED_GRID_TEMPLATE_COLUMNS, out);
		return error;
	}

	/* A computed value, and a host without this private query, keep the template as declared. */
	if (computed_plain || window->host.grid_tracks == NULL)
		return 0;

	/* The host appends doubles into caller-owned storage instead of returning arena pointers. */
	wb_vector_init(&sizes, sizeof(double));
	columns = 0;
	if (property == COMPUTED_GRID_TEMPLATE_COLUMNS)
		columns = 1;

	/* Copy one axis from the current final layout. */
	found = 0;
	error = window->host.grid_tracks(window->host.context, &element->node, columns, &sizes, &leading, &repeats, &found);
	if (error != 0)
		goto cleanup;

	/* Unsupported axes and missing boxes request the ordinary computed fallback. */
	if (!found)
		goto cleanup;

	/* Empty Grid axes have no actual tracks and resolve to none. */
	*handled = 1;
	if (sizes.count == 0) {
		error = computed_ascii("none", out);
		goto cleanup;
	}

	/* The explicit lines' names go around the explicit tracks (an automatic repeat's as many times as it was put in). */
	names = style->row_names;
	repeat = &style->row_repeat;
	explicit_count = style->row_count;
	if (columns) {
		names = style->column_names;
		repeat = &style->column_repeat;
		explicit_count = style->column_count;
	}
	if (repeat->length > 0 && repeats > 1)
		explicit_count += (repeats - 1) * repeat->length;

	/* Every explicit and implicit track is serialized independently in logical order. */
	tracks = sizes.items;
	for (index = 0; index <= sizes.count; index++) {
		/* The names of the line before the track (or after the last one). */
		line = (int)index - leading;
		named.count = 0;
		if (names != NULL && line >= 0 && line <= explicit_count)
			computed_line_names(names, repeat, repeats, line, &named);
		if (named.count > 0) {
			if (index != 0) {
				error = computed_ascii(" ", out);
				if (error != 0)
					goto cleanup;
			}
			error = css_line_names_serialize(&named, out);
			if (error != 0)
				goto cleanup;
			if (index == sizes.count)
				break;
			error = computed_ascii(" ", out);
			if (error != 0)
				goto cleanup;
		} else if (index == sizes.count) {
			break;
		} else if (index != 0) {
			/* Separate adjacent tracks without inventing any extra gap track. */
			error = computed_ascii(" ", out);
			if (error != 0)
				goto cleanup;
		}

		/* Pixel serialization uses the actual solver output, including fractional lengths. */
		error = computed_pixels(tracks[index], out);
		if (error != 0)
			goto cleanup;
	}

cleanup:
	/* Copied numeric values require no VM roots and survive no longer than this query. */
	wb_vector_release(&sizes);

	/* Allocation, query and serialization failures propagate after native storage release. */
	if (error != 0)
		return error;

	/* Succeeded: handled distinguishes a complete used value from computed fallback. */
	return 0;
}

/*
 * Writes a property's resolved value: the used value of the sizes, the
 * margins and the paddings of an element with a box (a row a control draws
 * for an element keeps the margins and paddings of its style), and the
 * computed value of the others.
 */
static int
computed_write_used(
	const struct css_style *style,
	const struct bind_box *box,
	int found,
	int property,
	struct wb_units *out)
{
	double width;
	double height;
	double value;
	int has_used;
	int side;
	int used;
	int error;

	/* A block's (or a replaced or atomic box's) sizes are used ones; an inline box's are not. */
	used = 0;
	if (found && box->block && style->display != CSS_DISPLAY_NONE)
		used = 1;

	/* The content box's, or with border-box sizing the border box's. */
	width = box->width;
	height = box->height;
	if (style->box_sizing != CSS_BOX_SIZING_BORDER) {
		width -= box->border_left + box->border_right + box->padding_left + box->padding_right;
		height -= box->border_top + box->border_bottom + box->padding_top + box->padding_bottom;
	}

	/* The used value of the properties that have one. */
	value = 0.0;
	has_used = 0;
	switch (property) {
	case COMPUTED_WIDTH:
		has_used = used;
		value = width;
		break;
	case COMPUTED_HEIGHT:
		has_used = used;
		value = height;
		break;
	case COMPUTED_TOP:
	case COMPUTED_RIGHT:
	case COMPUTED_BOTTOM:
	case COMPUTED_LEFT:
		/* A positioned box resolves non-auto insets against its containing block (exact pixels keep full float precision). */
		side = property - COMPUTED_TOP;
		if (found && box->inset_known &&
		    (style->position == CSS_POSITION_ABSOLUTE ||
		     style->position == CSS_POSITION_FIXED ||
		     style->position == CSS_POSITION_RELATIVE ||
		     style->position == CSS_POSITION_STICKY))
			has_used = 1;
		if (has_used && style->position == CSS_POSITION_STICKY && style->offset[side].unit == CSS_UNIT_AUTO)
			has_used = 0;
		if (has_used && style->offset[side].unit == CSS_UNIT_PX && style->position_try == NULL)
			has_used = 0;
		value = box->inset[side];
		break;
	case COMPUTED_MARGIN_TOP:
		has_used = found && !box->spacing_styled;
		value = box->margin_top;
		break;
	case COMPUTED_MARGIN_RIGHT:
		/* A length is itself: the room the alignment of the container leaves beside the box is not of its margin. */
		has_used = found && !box->spacing_styled && style->margin[CSS_RIGHT].unit != CSS_UNIT_PX;
		value = box->margin_right;
		break;
	case COMPUTED_MARGIN_BOTTOM:
		has_used = found && !box->spacing_styled;
		value = box->margin_bottom;
		break;
	case COMPUTED_MARGIN_LEFT:
		has_used = found && !box->spacing_styled && style->margin[CSS_LEFT].unit != CSS_UNIT_PX;
		value = box->margin_left;
		break;
	case COMPUTED_PADDING_TOP:
		has_used = found && !box->spacing_styled;
		value = box->padding_top;
		break;
	case COMPUTED_PADDING_RIGHT:
		has_used = found && !box->spacing_styled;
		value = box->padding_right;
		break;
	case COMPUTED_PADDING_BOTTOM:
		has_used = found && !box->spacing_styled;
		value = box->padding_bottom;
		break;
	case COMPUTED_PADDING_LEFT:
		has_used = found && !box->spacing_styled;
		value = box->padding_left;
		break;
	default:
		break;
	}

	/* A used value, in pixels: the box is in the document's CSS pixels, and the zoom is taken off the layout's. */
	if (has_used) {
		error = computed_pixels(value * (double)(style->zoom_base > 0.0f ? style->zoom_base : 1.0f), out);
		if (error != 0)
			return error;

		/* Succeeded: the resolved pixel value is complete. */
		return 0;
	}

	/* The transform is a matrix; its percentages are the box's. */
	if (property == COMPUTED_TRANSFORM)
		return computed_write_transform(style, box, found, out);
	if (property == COMPUTED_TRANSFORM_ORIGIN)
		return computed_write_origin(style, box, found, out);
	if (property == COMPUTED_PERSPECTIVE_ORIGIN) {
		const struct css_length *origin;
		double size;
		double val;
		int axis;

		if (!found || style->display == CSS_DISPLAY_NONE)
			return computed_write_pair(style->perspective_origin, out);
		error = 0;
		for (axis = 0; error == 0 && axis < 2; axis++) {
			origin = &style->perspective_origin[axis];
			size = box->block ? (axis == 0 ? box->width : box->height) * (double)(style->zoom_base > 0.0f ? style->zoom_base : 1.0f) : 0.0;
			val = (double)css_length_at(origin, (float)size);
			if (axis != 0)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_pixels(val, out);
		}
		return error;
	}

	/* Every other property's computed value. */
	error = computed_write_keyword(style, property, out);
	if (error != 0)
		return error;

	/* Succeeded: the value is written. */
	return 0;
}

/*
 * Writes the width, height, transform or transform-origin of an element inside
 * an svg against the svg's viewport, which box gives (svg_known): a percentage
 * of a rect's, an image's or a foreignObject's size is of it, auto is 0, and a
 * transform is a matrix with no box of its own, its percentages of the viewport
 * or, for another transform-box, of the element's bounding box.  handled stays
 * 0 for every other case, which writes its ordinary value.
 */
static int
computed_write_svg(
	const struct dom_element *element,
	const struct css_style *style,
	const struct bind_box *box,
	int property,
	struct wb_units *out,
	int *handled)
{
	const struct dom_node *parent;
	const struct css_length *length;
	const struct css_length *origin;
	double matrix[16];
	double width;
	double height;
	double basis;
	double value;
	int sized;
	int relative;
	int axis;
	int error;

	/* Only an element inside another SVG element, not the outermost svg, whose viewport is known. */
	parent = element->node.parent;
	if (element->ns != DOM_NS_SVG || parent == NULL || parent->type != DOM_ELEMENT ||
	    ((const struct dom_element *)parent)->ns != DOM_NS_SVG || !box->svg_known)
		return 0;

	/* The width and height of the shapes that take them as CSS properties. */
	if (property == COMPUTED_WIDTH || property == COMPUTED_HEIGHT) {
		sized = vm_string_equal_ascii(element->local_name, "rect") ||
		    vm_string_equal_ascii(element->local_name, "image") ||
		    element->tag == DOM_TAG_FOREIGNOBJECT;
		if (!sized)
			return 0;
		length = property == COMPUTED_WIDTH ? &style->width : &style->height;
		basis = property == COMPUTED_WIDTH ? box->svg_view[0] : box->svg_view[1];
		relative = css_length_relative(length);
		if (length->unit != CSS_UNIT_AUTO && length->unit != CSS_UNIT_PX && !relative)
			return 0;
		value = 0.0;
		if (length->unit != CSS_UNIT_AUTO)
			value = (double)css_length_at(length, (float)(basis * computed_zoom));
		if (value < 0.0)
			value = 0.0;
		*handled = 1;
		return computed_pixels(value, out);
	}
	if (property != COMPUTED_TRANSFORM && property != COMPUTED_TRANSFORM_ORIGIN)
		return 0;
	if (property == COMPUTED_TRANSFORM && !style->transform_set)
		return 0;

	/* What the percentages are of, in the style's lengths. */
	width = box->svg_view[0];
	height = box->svg_view[1];
	if (style->transform_box != CSS_TRANSFORM_BOX_VIEW) {
		width = box->svg_box[2];
		height = box->svg_box[3];
	}
	width *= computed_zoom;
	height *= computed_zoom;
	*handled = 1;
	if (property == COMPUTED_TRANSFORM) {
		css_transform_list_matrix3d(style->transform_ops, style->transform_op_count, (float)width, (float)height, matrix);
		error = computed_write_matrix(matrix, out);
		if (error == 0)
			error = computed_ascii(")", out);
		return error;
	}
	error = 0;
	for (axis = 0; error == 0 && axis < 2; axis++) {
		origin = &style->transform_origin[axis];
		value = (double)css_length_at(origin, (float)(axis == 0 ? width : height));
		if (axis != 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(value, out);
	}
	return error != 0 ? error : computed_write_origin_depth(style, out);
}

/* Writes two computed lengths (a position's x and y) with a space between them. */
static int
computed_write_pair(
	const struct css_length *pair,
	struct wb_units *out)
{
	int error;

	error = computed_length(&pair[0], out);
	if (error == 0)
		error = computed_ascii(" ", out);
	if (error == 0)
		error = computed_length(&pair[1], out);
	return error;
}

/* Writes the depth of transform-origin after its x and y, when it is not zero. */
static int
computed_write_origin_depth(
	const struct css_style *style,
	struct wb_units *out)
{
	int error;

	if (style->transform_origin_z == 0.0f)
		return 0;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_pixels(style->transform_origin_z, out);
}

/*
 * Writes transform-origin in pixels, its percentages taken of the border box (an inline box's reference box is empty, as in other
 * browsers); an element with no box has its computed value.
 */
static int
computed_write_origin(
	const struct css_style *style,
	const struct bind_box *box,
	int found,
	struct wb_units *out)
{
	const struct css_length *origin;
	double size;
	double value;
	int axis;
	int error;

	if (!found || style->display == CSS_DISPLAY_NONE) {
		error = computed_write_pair(style->transform_origin, out);
		return error != 0 ? error : computed_write_origin_depth(style, out);
	}
	error = 0;
	for (axis = 0; error == 0 && axis < 2; axis++) {
		origin = &style->transform_origin[axis];
		size = box->block ? (axis == 0 ? box->width : box->height) * (double)(style->zoom_base > 0.0f ? style->zoom_base : 1.0f) : 0.0;
		value = (double)css_length_at(origin, (float)size);
		if (axis != 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(value, out);
	}
	return error != 0 ? error : computed_write_origin_depth(style, out);
}

/*
 * Writes a matrix in depth (sixteen numbers, column by column) as matrix(a, b, c, d, e, f) when it is of the plane, matrix3d() of
 * the sixteen otherwise; its moves in the unzoomed pixels (the leading text is up to the caller, the closing parenthesis too).
 */
static int
computed_write_matrix(
	const double *matrix,
	struct wb_units *out)
{
	static const int plane[6] = { 0, 1, 4, 5, 12, 13 };
	double values[16];
	int error;
	int index;
	int flat;

	/* The moves are taken out of the zoom, and the perspective that divides by depth the other way. */
	memcpy(values, matrix, sizeof(values));
	values[12] /= (double)computed_zoom;
	values[13] /= (double)computed_zoom;
	values[14] /= (double)computed_zoom;
	values[3] *= (double)computed_zoom;
	values[7] *= (double)computed_zoom;
	values[11] *= (double)computed_zoom;

	/* Of the plane: nothing in depth, and no perspective. */
	flat = values[2] == 0.0 && values[3] == 0.0 && values[6] == 0.0 && values[7] == 0.0 && values[8] == 0.0 && values[9] == 0.0 &&
	    values[10] == 1.0 && values[11] == 0.0 && values[14] == 0.0 && values[15] == 1.0;
	error = computed_ascii(flat ? "matrix(" : "matrix3d(", out);
	for (index = 0; error == 0 && index < (flat ? 6 : 16); index++) {
		if (index > 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_number(values[flat ? plane[index] : index], out);
	}
	return error;
}

/*
 * Writes transform: none, or the matrix of its functions (they alone: not the individual properties, not the origin).  A percentage is
 * the border box's before any transform (zero for an inline box, which is not transformed), so with no box to measure it by (the
 * element has none) the value is none.
 */
static int
computed_write_transform(
	const struct css_style *style,
	const struct bind_box *box,
	int found,
	struct wb_units *out)
{
	double matrix[16];
	double zoom;
	int error;

	if (!style->transform_set || !found)
		return computed_ascii("none", out);

	/* The box's size in the style's lengths; an inline box's percentages are of nothing. */
	zoom = 0.0;
	if (box->block) {
		zoom = 1.0;
		if (style->zoom_base > 0.0f)
			zoom = (double)style->zoom_base;
	}

	/* The matrix of the functions for that size. */
	css_transform_list_matrix3d(style->transform_ops, style->transform_op_count, (float)(box->width * zoom), (float)(box->height * zoom), matrix);
	error = computed_write_matrix(matrix, out);
	if (error == 0)
		error = computed_ascii(")", out);
	return error;
}

/* Writes a computed transform's functions, in order ("translate(1px, 2px) rotate(30deg)"). */
static int
computed_write_functions(
	const struct css_style *style,
	struct wb_units *out)
{
	int index;
	int error;

	/* Each function, a space between two. */
	for (index = 0; index < style->transform_op_count; index++) {
		if (index > 0) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
		error = computed_write_function(&style->transform_ops[index], out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list is written. */
	return 0;
}

/* Writes one computed transform function, in the unzoomed pixels. */
static int
computed_write_function(
	const struct css_transform_op *op,
	struct wb_units *out)
{
	double numbers[4];
	double matrix[16];
	int error;

	switch (op->kind) {
	case CSS_TRANSFORM_TRANSLATE:
		/* The moves in the plane are lengths or percentages; a depth is pixels. */
		error = computed_ascii(op->number[0] != 0.0f ? "translate3d(" : "translate(", out);
		if (error == 0)
			error = computed_length(&op->length[0], out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_length(&op->length[1], out);
		if (error == 0 && op->number[0] != 0.0f) {
			error = computed_ascii(", ", out);
			if (error == 0)
				error = computed_pixels(op->number[0], out);
		}
		if (error == 0)
			error = computed_ascii(")", out);
		break;
	case CSS_TRANSFORM_SCALE:
		numbers[0] = (double)op->number[0];
		numbers[1] = (double)op->number[1];
		numbers[2] = (double)op->number[2];
		error = computed_write_arguments(op->number[2] != 1.0f ? "scale3d" : "scale", numbers, op->number[2] != 1.0f ? 3U : 2U, "", out);
		break;
	case CSS_TRANSFORM_ROTATE:
		numbers[0] = (double)op->number[0];
		error = computed_write_arguments("rotate", numbers, 1U, "deg", out);
		break;
	case CSS_TRANSFORM_ROTATE3D:
		/* The axis has no unit, the angle has. */
		error = computed_ascii("rotate3d(", out);
		if (error == 0)
			error = computed_number(op->number[0], out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_number(op->number[1], out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_number(op->number[2], out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_number(op->number[3], out);
		if (error == 0)
			error = computed_ascii("deg)", out);
		break;
	case CSS_TRANSFORM_SKEW:
		numbers[0] = (double)op->number[0];
		numbers[1] = (double)op->number[1];
		error = computed_write_arguments("skew", numbers, 2U, "deg", out);
		break;
	case CSS_TRANSFORM_MATRIX:
		/* matrix() or matrix3d(), as the resolved value writes one; the size is of no matter to it. */
		css_transform_list_matrix3d(op, 1, 0.0f, 0.0f, matrix);
		error = computed_write_matrix(matrix, out);
		if (error == 0)
			error = computed_ascii(")", out);
		break;
	case CSS_TRANSFORM_PERSPECTIVE:
		error = computed_ascii("perspective(", out);
		if (error == 0 && op->number[0] > 0.0f)
			error = computed_pixels(op->number[0], out);
		if (error == 0 && op->number[0] <= 0.0f)
			error = computed_ascii("none", out);
		if (error == 0)
			error = computed_ascii(")", out);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: the function is written. */
	return 0;
}

/* Writes a function of numbers that all have one unit (which may be none). */
static int
computed_write_arguments(
	const char *name,
	const double *numbers,
	size_t count,
	const char *unit,
	struct wb_units *out)
{
	size_t index;
	int error;

	/* The name, each number with its unit, and the closing parenthesis. */
	error = computed_ascii(name, out);
	if (error == 0)
		error = computed_ascii("(", out);
	for (index = 0; error == 0 && index < count; index++) {
		if (index > 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_number(numbers[index], out);
		if (error == 0)
			error = computed_ascii(unit, out);
	}
	if (error == 0)
		error = computed_ascii(")", out);
	if (error != 0)
		return error;

	/* Succeeded: the function is written. */
	return 0;
}

/*
 * Gives the number of a property (by its CSS name) of the ones bind_computed_key reports; -1 for any other.  The numbers are only for
 * the caller to hand back.  The name the table has for it (it lives for the program, and is the name given) goes to canonical.
 */
int
bind_computed_property(
	const char *name,
	const char **canonical)
{
	size_t index;
	int property;

	/* The property. */
	for (index = 0; computed_entries[index].name != NULL; index++) {
		if (strcmp(computed_entries[index].name, name) == 0)
			break;
	}
	if (computed_entries[index].name == NULL)
		return -1;
	property = computed_entries[index].property;

	/* Only the ones that need no element are keyed. */
	if (property >= COMPUTED_LOGICAL_FIRST && property <= COMPUTED_LOGICAL_LAST)
		return -1;
	if (canonical != NULL)
		*canonical = computed_entries[index].name;
	return property;
}

/* Mixes a number of bytes into an FNV-1a hash. */
static uint64_t
computed_hash_bytes(
	uint64_t hash,
	const void *data,
	size_t size)
{
	const unsigned char *bytes;
	size_t index;

	bytes = data;
	for (index = 0; index < size; index++) {
		hash ^= (uint64_t)bytes[index];
		hash *= 1099511628211ULL;
	}
	return hash;
}

/* Mixes a length (its value, unit and offset) into a hash. */
static uint64_t
computed_hash_length(
	uint64_t hash,
	const struct css_length *length)
{
	hash = computed_hash_bytes(hash, &length->value, sizeof(length->value));
	hash = computed_hash_bytes(hash, &length->unit, sizeof(length->unit));
	return computed_hash_bytes(hash, &length->offset, sizeof(length->offset));
}

/* Mixes a color that may be currentcolor into a hash: the keyword whatever the color is, or the color. */
static uint64_t
computed_hash_color(
	uint64_t hash,
	uint32_t color,
	int current)
{
	hash = computed_hash_bytes(hash, &current, sizeof(current));
	if (!current)
		hash = computed_hash_bytes(hash, &color, sizeof(color));
	return hash;
}

/* Mixes a list of shadows into a hash, each one's color as it may be currentcolor (kept as the keyword, or bit n of current for the n-th). */
static uint64_t
computed_hash_shadows(
	uint64_t hash,
	const struct css_shadow *shadows,
	int count,
	unsigned current)
{
	const struct css_shadow *shadow;
	int index;

	if (shadows == NULL || count < 0)
		count = 0;
	hash = computed_hash_bytes(hash, &count, sizeof(count));
	for (index = 0; index < count; index++) {
		shadow = &shadows[index];
		hash = computed_hash_bytes(hash, &shadow->x, sizeof(shadow->x));
		hash = computed_hash_bytes(hash, &shadow->y, sizeof(shadow->y));
		hash = computed_hash_bytes(hash, &shadow->blur, sizeof(shadow->blur));
		hash = computed_hash_bytes(hash, &shadow->spread, sizeof(shadow->spread));
		hash = computed_hash_bytes(hash, &shadow->inset, sizeof(shadow->inset));
		hash = computed_hash_color(hash, shadow->color, shadow->color == CSS_CURRENT_COLOR ||
		    (index < CSS_SHADOWS && (current & (1U << index)) != 0U));
	}
	return hash;
}

/*
 * Hashes the style's fields a property of the ones a transition most often names (and the ones of numbers "all" stands for) is made
 * of; returns 0 for any other property (its text is hashed then).  The hash is of the computed value, as the text of it would be.
 */
static int
computed_hash_fields(
	const struct css_style *style,
	int property,
	uint64_t *hash)
{
	uint64_t value;
	int side;

	value = 14695981039346656037ULL;

	/* A color that may be currentcolor (the cascade put the color in for the keyword, which is the computed value), and the numbers no zoom scales. */
	if (property >= COMPUTED_BORDER_TOP_COLOR && property <= COMPUTED_BORDER_LEFT_COLOR) {
		side = property - COMPUTED_BORDER_TOP_COLOR;
		*hash = computed_hash_color(value, style->border_color[side], (style->current_colors & (1U << side)) != 0U);
		return 1;
	}
	switch (property) {
	case COMPUTED_OUTLINE_COLOR:
		*hash = computed_hash_color(value, style->outline_color, (style->current_colors & (1U << 5)) != 0U);
		return 1;
	case COMPUTED_TEXT_DECORATION_COLOR:
		*hash = computed_hash_color(value, style->text_decoration_color, style->text_decoration_current_color);
		return 1;
	case COMPUTED_TEXT_EMPHASIS_COLOR:
		*hash = computed_hash_color(value, style->text_emphasis_color, style->text_emphasis_current_color);
		return 1;
	case COMPUTED_TEXT_STROKE_COLOR:
		*hash = computed_hash_color(value, style->text_stroke_color, !style->text_stroke_set);
		return 1;
	case COMPUTED_TEXT_FILL_COLOR:
		*hash = computed_hash_color(value, style->text_fill_color, !style->text_fill_set);
		return 1;
	case COMPUTED_ACCENT_COLOR:
		value = computed_hash_bytes(value, &style->accent_set, sizeof(style->accent_set));
		*hash = computed_hash_color(value, style->accent_color, style->accent_color == CSS_CURRENT_COLOR);
		return 1;
	case COMPUTED_CARET_COLOR:
		*hash = computed_hash_color(value, style->caret_color, !style->caret_set || style->caret_color == CSS_CURRENT_COLOR);
		return 1;
	case COMPUTED_FILL:
	case COMPUTED_STROKE:
		/* none, currentcolor or a color (a paint of a url has its text hashed). */
		side = property == COMPUTED_FILL ? style->fill_kind : style->stroke_kind;
		if ((property == COMPUTED_FILL ? style->fill_url : style->stroke_url) != NULL)
			return 0;
		value = computed_hash_bytes(value, &side, sizeof(side));
		if (side != CSS_PAINT_NONE)
			value = computed_hash_color(value, property == COMPUTED_FILL ? style->fill_color : style->stroke_color, side == CSS_PAINT_CURRENT);
		*hash = value;
		return 1;
	case COMPUTED_STOP_COLOR:
		*hash = computed_hash_color(value, style->stop_color, (style->current_colors & (1U << 6)) != 0U);
		return 1;
	case COMPUTED_FLOOD_COLOR:
		*hash = computed_hash_color(value, style->flood_color, (style->current_colors & (1U << 7)) != 0U);
		return 1;
	case COMPUTED_LIGHTING_COLOR:
		*hash = computed_hash_color(value, style->lighting_color, (style->current_colors & (1U << 8)) != 0U);
		return 1;
	case COMPUTED_FILL_OPACITY:
		*hash = computed_hash_bytes(value, &style->fill_opacity, sizeof(style->fill_opacity));
		return 1;
	case COMPUTED_STROKE_OPACITY:
		*hash = computed_hash_bytes(value, &style->stroke_opacity, sizeof(style->stroke_opacity));
		return 1;
	case COMPUTED_STOP_OPACITY:
		*hash = computed_hash_bytes(value, &style->stop_opacity, sizeof(style->stop_opacity));
		return 1;
	case COMPUTED_FLOOD_OPACITY:
		*hash = computed_hash_bytes(value, &style->flood_opacity, sizeof(style->flood_opacity));
		return 1;
	case COMPUTED_STROKE_MITERLIMIT:
		*hash = computed_hash_bytes(value, &style->stroke_miterlimit, sizeof(style->stroke_miterlimit));
		return 1;
	default:
		break;
	}

	/* The zoom scales only the lengths; a color, an opacity and a visibility are the same under any. */
	if (property != COMPUTED_OPACITY && property != COMPUTED_COLOR && property != COMPUTED_BACKGROUND_COLOR && property != COMPUTED_VISIBILITY)
		value = computed_hash_bytes(value, &style->zoom_eff, sizeof(style->zoom_eff));
	if (property >= COMPUTED_MARGIN_TOP && property <= COMPUTED_MARGIN_LEFT) {
		value = computed_hash_length(value, &style->margin[property - COMPUTED_MARGIN_TOP]);
	} else if (property >= COMPUTED_PADDING_TOP && property <= COMPUTED_PADDING_LEFT) {
		value = computed_hash_length(value, &style->padding[property - COMPUTED_PADDING_TOP]);
	} else if (property >= COMPUTED_RADIUS_FIRST && property <= COMPUTED_RADIUS_LAST) {
		side = computed_radius_corner(style, property - COMPUTED_RADIUS_FIRST);
		value = computed_hash_length(value, &style->radius[side][0]);
		value = computed_hash_length(value, &style->radius[side][1]);
	} else if (property >= COMPUTED_BORDER_TOP_WIDTH && property <= COMPUTED_BORDER_LEFT_WIDTH) {
		/* The width the cascade gave: a side of no style shows none, but a change of its style alone is no change of the width. */
		value = computed_hash_bytes(value, &style->border_width_cascaded[property - COMPUTED_BORDER_TOP_WIDTH], sizeof(style->border_width_cascaded[0]));
	} else if (property >= COMPUTED_TOP && property <= COMPUTED_LEFT) {
		/* A relative box's auto side follows the one across from it. */
		side = property - COMPUTED_TOP;
		value = computed_hash_length(value, &style->offset[side]);
		if (style->position == CSS_POSITION_RELATIVE) {
			value = computed_hash_bytes(value, &style->position, sizeof(style->position));
			value = computed_hash_length(value, &style->offset[(side + 2) % 4]);
		}
	} else {
		switch (property) {
		case COMPUTED_WIDTH:
			value = computed_hash_length(value, &style->width);
			break;
		case COMPUTED_HEIGHT:
			value = computed_hash_length(value, &style->height);
			break;
		case COMPUTED_MIN_WIDTH:
			value = computed_hash_length(value, &style->min_width);
			break;
		case COMPUTED_MIN_HEIGHT:
			value = computed_hash_length(value, &style->min_height);
			break;
		case COMPUTED_MAX_WIDTH:
			value = computed_hash_length(value, &style->max_width);
			break;
		case COMPUTED_MAX_HEIGHT:
			value = computed_hash_length(value, &style->max_height);
			break;
		case COMPUTED_FONT_SIZE:
			value = computed_hash_bytes(value, &style->font_size, sizeof(style->font_size));
			break;
		case COMPUTED_FONT_WEIGHT:
			value = computed_hash_bytes(value, &style->font_weight, sizeof(style->font_weight));
			break;
		case COMPUTED_LINE_HEIGHT:
			/* A number is kept as the number: a new font size is no change of it. */
			value = computed_hash_length(value, &style->line_height);
			break;
		case COMPUTED_TEXT_INDENT:
			value = computed_hash_length(value, &style->text_indent);
			break;
		case COMPUTED_LETTER_SPACING:
			value = computed_hash_length(value, &style->letter_spacing);
			break;
		case COMPUTED_WORD_SPACING:
			value = computed_hash_length(value, &style->word_spacing);
			break;
		case COMPUTED_OUTLINE_WIDTH:
			/* The width the cascade gave, which is the computed value whatever the outline's style. */
			value = computed_hash_bytes(value, &style->outline_width_cascaded, sizeof(style->outline_width_cascaded));
			break;
		case COMPUTED_OUTLINE_OFFSET:
			value = computed_hash_bytes(value, &style->outline_offset, sizeof(style->outline_offset));
			break;
		case COMPUTED_Z_INDEX:
			/* Auto has no level. */
			value = computed_hash_bytes(value, &style->z_index_auto, sizeof(style->z_index_auto));
			if (!style->z_index_auto)
				value = computed_hash_bytes(value, &style->z_index, sizeof(style->z_index));
			break;
		case COMPUTED_ROW_GAP:
			value = computed_hash_length(value, &style->row_gap);
			break;
		case COMPUTED_COLUMN_GAP:
			value = computed_hash_length(value, &style->column_gap);
			break;
		case COMPUTED_STROKE_WIDTH:
			value = computed_hash_length(value, &style->stroke_width);
			break;
		case COMPUTED_STROKE_DASHOFFSET:
			value = computed_hash_length(value, &style->stroke_dashoffset);
			break;
		case COMPUTED_OPACITY:
			value = computed_hash_bytes(value, &style->opacity, sizeof(style->opacity));
			break;
		case COMPUTED_COLOR:
			value = computed_hash_bytes(value, &style->color, sizeof(style->color));
			break;
		case COMPUTED_BACKGROUND_COLOR:
			value = computed_hash_color(value, style->background_color, (style->current_colors & (1U << 4)) != 0U);
			break;
		case COMPUTED_VISIBILITY:
			value = computed_hash_bytes(value, &style->visibility, sizeof(style->visibility));
			value = computed_hash_bytes(value, &style->visibility_collapse, sizeof(style->visibility_collapse));
			break;
		case COMPUTED_BOX_SHADOW:
			value = computed_hash_shadows(value, style->shadows, style->shadow_count, style->current_shadows);
			break;
		case COMPUTED_TEXT_SHADOW:
			value = computed_hash_shadows(value, style->text_shadows, style->text_shadow_count, 0U);
			break;
		case COMPUTED_TRANSFORM:
			value = computed_hash_bytes(value, &style->transform_set, sizeof(style->transform_set));
			if (style->transform_set) {
				value = computed_hash_bytes(value, &style->transform_op_count, sizeof(style->transform_op_count));
				if (style->transform_ops != NULL)
					value = computed_hash_bytes(value, style->transform_ops, (size_t)style->transform_op_count * sizeof(*style->transform_ops));
			}
			break;
		default:
			return 0;
		}
	}
	*hash = value;
	return 1;
}

/* Whether the key of a property (a number bind_computed_property gave) is the same under any zoom: a color, an opacity, a visibility. */
int
bind_computed_zoomless(
	int property)
{
	return property == COMPUTED_OPACITY || property == COMPUTED_COLOR || property == COMPUTED_BACKGROUND_COLOR || property == COMPUTED_VISIBILITY;
}

/*
 * Reports a key of the resolved value of a property (a number bind_computed_property gave) of a style the layout holds: equal keys are
 * equal values.  Returns 0 for a property this pass does not report.  The values the layout alone decides (the used sizes) are their
 * computed ones here.
 */
int
bind_computed_key(
	const struct css_style *style,
	int property,
	double *key)
{
	struct wb_units units;
	struct bind_box box;
	uint64_t hash;
	size_t index;
	int error;

	/* The fields of the common ones are hashed as they are. */
	if (computed_hash_fields(style, property, &hash)) {
		*key = (double)(hash & 0xffffffffffffULL);
		return 1;
	}

	/* The text of the others. */
	memset(&box, 0, sizeof(box));
	wb_units_init(&units);
	computed_zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;
	computed_keying = 1;
	error = computed_write_used(style, &box, 0, property, &units);
	computed_keying = 0;
	if (error != 0) {
		wb_units_release(&units);
		return 0;
	}

	/* Its hash (FNV-1a, 48 bits, so that a number holds it). */
	hash = 14695981039346656037ULL;
	for (index = 0; index < units.length; index++)
		hash = computed_hash_bytes(hash, &units.data[index], sizeof(units.data[index]));
	wb_units_release(&units);
	*key = (double)(hash & 0xffffffffffffULL);
	return 1;
}

/*
 * Writes the resolved value of a property (a number bind_computed_property gave) of a style as getComputedStyle gives it, when the
 * layout does not decide it.  Returns 0, writing nothing whole, for one the layout decides or when there is no memory.
 */
int
bind_computed_style_text(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	struct bind_box box;

	if (computed_layout_bound(property))
		return 0;
	memset(&box, 0, sizeof(box));
	computed_zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;
	return computed_write_used(style, &box, 0, property, out) == 0;
}

/*
 * Writes the computed value of a property (a number bind_computed_property gave) of a style
 * for serializing CSS transition endpoint values, using box only for transform and origin percentages.
 */
int
bind_computed_property_text(
	const struct css_style *style,
	const struct bind_box *box,
	int property,
	struct wb_units *out)
{
	struct bind_box fallback_box;
	const struct bind_box *use_box;
	int found;
	int error;

	/* Uses the caller's layout box when available, or a zeroed box otherwise. */
	memset(&fallback_box, 0, sizeof(fallback_box));
	use_box = &fallback_box;
	found = 0;
	if (box != NULL) {
		use_box = box;
		found = 1;
	}

	/* Restores the style's effective zoom for unzoomed pixel serialization. */
	computed_zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;

	/* Serializes transform as a matrix whenever transform_set is active, even without a layout box. */
	if (property == COMPUTED_TRANSFORM) {
		error = computed_write_transform(style, use_box, 1, out);
		if (error != 0)
			return 0;

		/* Succeeded: out holds the serialized transform matrix or none. */
		return 1;
	}

	/* Restricts box usage to origin properties so other endpoints never read current used layout sizes. */
	if (property != COMPUTED_TRANSFORM_ORIGIN &&
	    property != COMPUTED_PERSPECTIVE_ORIGIN)
		found = 0;

	/* Serializes the property using endpoint style values. */
	error = computed_write_used(style, use_box, found, property, out);
	if (error != 0)
		return 0;

	/* Succeeded: out holds the serialized computed value. */
	return 1;
}

_Static_assert(CSS_SHADOWS <= COMPUTED_KIND_ITEMS, "a list's kind has four bits for each item");
_Static_assert(CSS_FILTER_URL + 2 <= 15, "a filter function's sort fits in four bits");

/*
 * The kind of the value of a property, for a transition: 0 for a value no transition moves (auto, none, normal or a content size where
 * a length goes, a keyword, a property of keywords, a gradient), and otherwise a kind; two values are moved between only when their
 * kinds agree (bind_computed_smooth_between: a line height's number and its length do not, nor two grid templates of different
 * numbers of tracks, nor an inset shadow and another, nor two filter functions of different kinds at the same place).
 */
uint32_t
bind_computed_smooth(
	const struct css_style *style,
	int property)
{
	/* The properties of keywords, as ranges: the first block but visibility, the styles, and the others that only change at once. */
	static const short keywords[][2] = {
		{ COMPUTED_DISPLAY, COMPUTED_CONTENT_VISIBILITY }, { COMPUTED_BORDER_TOP_STYLE, COMPUTED_BORDER_LEFT_STYLE },
		{ COMPUTED_OUTLINE_STYLE, COMPUTED_OUTLINE_STYLE }, { COMPUTED_FONT_STYLE, COMPUTED_FONT_FAMILY },
		{ COMPUTED_TEXT_ALIGN, COMPUTED_TEXT_ALIGN_LAST }, { COMPUTED_DIRECTION, COMPUTED_IMAGE_RENDERING },
		{ COMPUTED_LIST_STYLE_TYPE, COMPUTED_TABLE_LAYOUT }, { COMPUTED_COLUMN_FILL, COMPUTED_FLEX_WRAP },
		{ COMPUTED_JUSTIFY_CONTENT, COMPUTED_ALIGN_CONTENT }, { COMPUTED_TEXT_TRANSFORM, COMPUTED_TEXT_TRANSFORM },
		{ COMPUTED_TEXT_DECORATION_LINE, COMPUTED_TEXT_DECORATION_SKIP_INK }, { COMPUTED_WRITING_MODE, COMPUTED_UNICODE_BIDI },
		{ COMPUTED_GRID_AUTO_FLOW, COMPUTED_GRID_AREA }, { COMPUTED_FLEX_FLOW, COMPUTED_MIX_BLEND_MODE },
		{ COMPUTED_CONTENT, COMPUTED_TOUCH_ACTION }, { COMPUTED_BACKGROUND_REPEAT, COMPUTED_BACKGROUND_CLIP },
		{ COMPUTED_MASK_REPEAT, COMPUTED_MASK_REPEAT }, { COMPUTED_MASK_ORIGIN, COMPUTED_MASK_MODE }
	};
	struct css_background_layer layer;
	const struct css_length *length;
	const struct css_filter *filters;
	const struct css_shape *shape;
	size_t index;
	uint32_t kind;
	int layers;
	int count;
	int at;

	if (property >= COMPUTED_MARGIN_TOP && property <= COMPUTED_MARGIN_LEFT)
		length = &style->margin[property - COMPUTED_MARGIN_TOP];
	else if (property >= COMPUTED_TOP && property <= COMPUTED_LEFT)
		length = &style->offset[property - COMPUTED_TOP];
	else if (property == COMPUTED_WIDTH || property == COMPUTED_HEIGHT)
		length = property == COMPUTED_WIDTH ? &style->width : &style->height;
	else if (property == COMPUTED_MIN_WIDTH || property == COMPUTED_MIN_HEIGHT)
		length = property == COMPUTED_MIN_WIDTH ? &style->min_width : &style->min_height;
	else if (property == COMPUTED_MAX_WIDTH || property == COMPUTED_MAX_HEIGHT)
		length = property == COMPUTED_MAX_WIDTH ? &style->max_width : &style->max_height;
	else if (property == COMPUTED_FLEX_BASIS)
		length = &style->flex_basis;
	else if (property == COMPUTED_ROW_GAP || property == COMPUTED_COLUMN_GAP)
		length = property == COMPUTED_ROW_GAP ? &style->row_gap : &style->column_gap;
	else
		length = NULL;
	if (length != NULL)
		return length->unit == CSS_UNIT_PX || css_length_relative(length);

	/* The ones whose value decides. */
	switch (property) {
	case COMPUTED_BORDER_IMAGE_SOURCE:
	case COMPUTED_BORDER_IMAGE_SLICE:
	case COMPUTED_BORDER_IMAGE_WIDTH:
	case COMPUTED_BORDER_IMAGE_OUTSET:
	case COMPUTED_BORDER_IMAGE_REPEAT:
	case COMPUTED_MASK:
	case COMPUTED_MASK_IMAGE:
		/* A border image and a mask's image change at once. */
		return 0;
	case COMPUTED_VISIBILITY:
		return 1;
	case COMPUTED_BOX_SHADOW:
		/* A list: each shadow's sort (bind_computed_smooth_between's), 3 an inset one, 2 another; none is 1. */
		for (at = 0, kind = 0U; at < style->shadow_count && style->shadows != NULL; at++)
			kind |= (style->shadows[at].inset ? 3U : 2U) << (4 * at);
		return kind != 0U ? kind : 1U;
	case COMPUTED_FILTER:
	case COMPUTED_BACKDROP_FILTER:
		/* A list: the sort of each of its first functions, its kind and 2; none is 1, and a list with a url() is moved to nothing. */
		filters = property == COMPUTED_FILTER ? style->filters : style->backdrop_filters;
		count = property == COMPUTED_FILTER ? style->filter_count : style->backdrop_filter_count;
		for (at = 0, kind = 0U; at < count && filters != NULL; at++) {
			if (filters[at].kind == CSS_FILTER_URL)
				return 0;
			if (at < COMPUTED_KIND_ITEMS)
				kind |= ((uint32_t)filters[at].kind + 2U) << (4 * at);
		}
		return kind != 0U ? kind : 1U;
	case COMPUTED_Z_INDEX:
		return !style->z_index_auto;
	case COMPUTED_LINE_HEIGHT:
		/* normal is moved to nothing, and a number only to a number. */
		if (style->line_height.unit == CSS_UNIT_NORMAL)
			return 0;
		return style->line_height.unit == CSS_UNIT_NUMBER ? 2 : 1;
	case COMPUTED_VERTICAL_ALIGN:
		return style->vertical_align == CSS_VALIGN_LENGTH;
	case COMPUTED_TEXT_UNDERLINE_OFFSET:
		/* auto is moved to nothing. */
		return style->text_underline_offset.unit != CSS_UNIT_AUTO;
	case COMPUTED_TEXT_DECORATION_THICKNESS:
		/* auto and from-font are moved to nothing (the kind 2 is a length). */
		return style->text_decoration_thickness_kind == 2;
	case COMPUTED_TAB_SIZE:
		/* A number is moved only to a number. */
		return style->tab_size.unit == CSS_UNIT_NUMBER ? 2 : 1;
	case COMPUTED_ASPECT_RATIO:
		/* No ratio (auto alone, or a side of 0) is moved to nothing, and a ratio with auto only to one with auto. */
		if (!(style->aspect_ratio > 0.0f) || isinf(style->aspect_ratio))
			return 0;
		return style->aspect_auto ? 2 : 1;
	case COMPUTED_CARET_COLOR:
		/* auto is moved to nothing. */
		return style->caret_set != 0;
	case COMPUTED_ACCENT_COLOR:
		/* auto is moved to nothing. */
		return style->accent_set != 0;
	case COMPUTED_OFFSET_PATH:
		/* Only two path() or two ray() of the same reference box are moved between. */
		if (style->offset_path == NULL ||
		    (style->offset_path->kind != CSS_OFFSET_PATH_DATA && style->offset_path->kind != CSS_OFFSET_RAY))
			return 0;
		return (uint32_t)(style->offset_path->box * 8 + style->offset_path->kind);
	case COMPUTED_CLIP_PATH:
	case COMPUTED_SHAPE_OUTSIDE:
		/* Only a basic shape is moved, to one of its sort, box and number of vertices and commands. */
		shape = property == COMPUTED_CLIP_PATH ? style->clip_shape : style->shape_outside;
		if ((property == COMPUTED_CLIP_PATH && style->clip_url != NULL) || shape == NULL ||
		    shape->kind == CSS_SHAPE_BOX || shape->kind == CSS_SHAPE_GRADIENT)
			return 0;
		return (uint32_t)shape->kind + (uint32_t)shape->box * 32U + shape->point_count * 256U + shape->command_count * 65536U;
	case COMPUTED_OFFSET_ROTATE:
		/* auto with an angle is moved only to auto with an angle. */
		return style->offset_rotate_fixed ? 2 : 1;
	case COMPUTED_OFFSET_ANCHOR:
		/* auto is moved to nothing. */
		return style->offset_anchor_set != 0;
	case COMPUTED_OFFSET_POSITION:
		/* normal and auto are moved to nothing (the kind 2 is a position). */
		return style->offset_position_kind == 2;
	case COMPUTED_CLIP:
		/* auto is moved to nothing, and a rect only to one whose auto edges are the same. */
		if (!style->clip_rect)
			return 0;
		for (at = 0, kind = 1U; at < 4; at++) {
			if (style->clip_edges[at].unit == CSS_UNIT_AUTO)
				kind |= 2U << at;
		}
		return kind;
	case COMPUTED_COLUMN_COUNT:
		return style->multicol_count > 0;
	case COMPUTED_COLUMN_WIDTH:
		return style->multicol_width > 0.0f;
	case COMPUTED_GRID_TEMPLATE_COLUMNS:
		return style->columns != NULL && style->column_subgrid == NULL ? style->column_count + 1 : 0;
	case COMPUTED_GRID_TEMPLATE_ROWS:
		return style->rows != NULL && style->row_subgrid == NULL ? style->row_count + 1 : 0;
	case COMPUTED_FILL:
		return style->fill_kind != CSS_PAINT_NONE && style->fill_url == NULL;
	case COMPUTED_STROKE:
		return style->stroke_kind != CSS_PAINT_NONE && style->stroke_url == NULL;
	case COMPUTED_BACKGROUND_IMAGE:
		/* An image fades into an image; a gradient or none is moved to nothing. */
		layers = css_background_layer_count(style);
		for (at = 0; at < layers; at++) {
			css_background_layer(style, at, &layer);
			if (layer.gradient != NULL || layer.image == NULL)
				return 0;
		}
		return layers > 0;
	default:
		break;
	}
	for (index = 0; index < sizeof(keywords) / sizeof(keywords[0]); index++) {
		if (property >= keywords[index][0] && property <= keywords[index][1])
			return 0;
	}
	return 1;
}

/*
 * Whether a transition moves a property between two values of the kinds bind_computed_smooth gave.  A shadow or filter list's kind has
 * a sort for each item, four bits each from the lowest (2 and up; less ends the list): two lists are moved between when the items both
 * have are of the same sorts, the shorter list taking the other's for the rest.  Any other two kinds only when they are the same.
 */
int
bind_computed_smooth_between(
	int property,
	uint32_t from,
	uint32_t to)
{
	uint32_t a;
	uint32_t b;
	int shift;

	if (from == 0U || to == 0U)
		return 0;
	if (property != COMPUTED_BOX_SHADOW && property != COMPUTED_FILTER && property != COMPUTED_BACKDROP_FILTER)
		return from == to;
	for (shift = 0; shift < 32; shift += 4) {
		a = (from >> shift) & 15U;
		b = (to >> shift) & 15U;
		if (a < 2U || b < 2U)
			break;
		if (a != b)
			return 0;
	}
	return 1;
}

/* Writes the computed value of an animation longhand: the entries of its list, as many as were declared, joined by ", ". */
static int
computed_animation_list(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	const struct css_animation_more *more;
	const struct vm_string *name;
	const struct vm_string *timing;
	double number;
	int paused;
	int direction;
	int list;
	int count;
	int index;
	int error;

	/* The list the longhand has, and how many entries it has. */
	more = style->animation_more;
	switch (property) {
	case COMPUTED_ANIMATION_NAME:
		list = CSS_ANIM_LIST_NAME;
		break;
	case COMPUTED_ANIMATION_DURATION:
		list = CSS_ANIM_LIST_DURATION;
		break;
	case COMPUTED_ANIMATION_DELAY:
		list = CSS_ANIM_LIST_DELAY;
		break;
	case COMPUTED_ANIMATION_PLAY_STATE:
		list = CSS_ANIM_LIST_PLAY_STATE;
		break;
	case COMPUTED_ANIMATION_ITERATION_COUNT:
		list = CSS_ANIM_LIST_ITERATIONS;
		break;
	case COMPUTED_ANIMATION_DIRECTION:
		list = CSS_ANIM_LIST_DIRECTION;
		break;
	default:
		list = CSS_ANIM_LIST_TIMING;
		break;
	}
	count = more != NULL ? more->count[list] : 1;
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (index > 0)
			error = computed_ascii(", ", out);
		if (error != 0)
			break;

		/* The first entry is the style's own field. */
		name = index > 0 ? more->name[index] : style->animation_name;
		timing = index > 0 ? more->timing[index] : style->animation_timing;
		paused = index > 0 ? more->paused[index] : style->animation_paused;
		direction = index > 0 ? more->direction[index] : style->animation_direction;
		switch (property) {
		case COMPUTED_ANIMATION_NAME:
			if (name == NULL)
				error = computed_ascii("none", out);
			else
				error = vm_string_append_units(name, out);
			break;
		case COMPUTED_ANIMATION_DURATION:
		case COMPUTED_ANIMATION_DELAY:
			if (property == COMPUTED_ANIMATION_DURATION)
				number = index > 0 ? more->duration[index] : style->animation_duration;
			else
				number = index > 0 ? more->delay[index] : style->animation_delay;
			error = computed_number(number, out);
			if (error == 0)
				error = computed_ascii("s", out);
			break;
		case COMPUTED_ANIMATION_PLAY_STATE:
			error = computed_ascii(paused ? "paused" : "running", out);
			break;
		case COMPUTED_ANIMATION_ITERATION_COUNT:
			number = index > 0 ? more->iterations[index] : style->animation_iterations;
			if (number < 0.0)
				error = computed_ascii("infinite", out);
			else
				error = computed_number(number, out);
			break;
		case COMPUTED_ANIMATION_DIRECTION:
			error = computed_ascii(direction == 1 ? "reverse" : direction == 2 ? "alternate" :
			    direction == 3 ? "alternate-reverse" : "normal", out);
			break;
		default:
			if (timing == NULL)
				error = computed_ascii("ease", out);
			else
				error = vm_string_append_units(timing, out);
			break;
		}
	}
	return error;
}

/* Writes text-wrap's computed value: the mode unless it is wrap beside a style, then the style unless it is auto. */
static int
computed_write_text_wrap(
	const struct css_style *style,
	struct wb_units *out)
{
	int wraps;
	int error;

	/* A wrapping one is its style, or wrap. */
	wraps = css_white_space_wraps(style->white_space);
	if (wraps) {
		if (style->text_wrap_style == CSS_TEXT_WRAP_STYLE_AUTO)
			return computed_ascii("wrap", out);
		return computed_name(computed_wrap_styles, 4, style->text_wrap_style, out);
	}

	/* One kept from wrapping names that first. */
	error = computed_ascii("nowrap", out);
	if (error != 0 || style->text_wrap_style == CSS_TEXT_WRAP_STYLE_AUTO)
		return error;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_name(computed_wrap_styles, 4, style->text_wrap_style, out);
}

/* Writes text-box-edge: auto or text as one word, else the metric over the text and the one under it. */
static int
computed_write_text_box_edge(
	const struct css_style *style,
	struct wb_units *out)
{
	int over;
	int under;
	int error;

	/* The metric over the text, which alone says both when the two are auto or text. */
	over = CSS_TEXT_BOX_EDGE_OVER(style->text_box_edge);
	under = CSS_TEXT_BOX_EDGE_UNDER(style->text_box_edge);
	error = computed_name(computed_box_metrics, 5, over, out);
	if (error != 0)
		return error;
	if (over == CSS_TEXT_BOX_EDGE_AUTO)
		return 0;
	if (over == CSS_TEXT_BOX_EDGE_TEXT && under == CSS_TEXT_BOX_EDGE_TEXT)
		return 0;

	/* Then the metric under it. */
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;

	/* The name of the metric under the text. */
	error = computed_name(computed_box_metrics, 5, under, out);
	if (error != 0)
		return error;

	/* Succeeded: both metrics are written. */
	return 0;
}

/* Writes text-box: normal, the edge alone when it trims both, the trim alone when the edge is auto, else both. */
static int
computed_write_text_box(
	const struct css_style *style,
	struct wb_units *out)
{
	int automatic;
	int error;

	/* Nothing trimmed and an auto edge is normal. */
	automatic = CSS_TEXT_BOX_EDGE_OVER(style->text_box_edge) == CSS_TEXT_BOX_EDGE_AUTO;
	if (style->text_box_trim == CSS_TEXT_BOX_TRIM_NONE && automatic) {
		error = computed_ascii("normal", out);
		if (error != 0)
			return error;

		/* Succeeded: the shorthand's value is normal. */
		return 0;
	}

	/* The trim, unless it is both beside a written edge. */
	if (style->text_box_trim != CSS_TEXT_BOX_TRIM_BOTH || automatic) {
		error = computed_name(computed_box_trims, 4, style->text_box_trim, out);
		if (error != 0 || automatic)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}

	/* The edge. */
	error = computed_write_text_box_edge(style, out);
	if (error != 0)
		return error;

	/* Succeeded: the shorthand's value is written. */
	return 0;
}

/*
 * Writes a place shorthand: the value of its align property, then that of its
 * justify property when they differ.  A first baseline alignment of the
 * content leaves the justification at start.
 */
static int
computed_pair_of(
	const struct css_style *style,
	int align,
	int justify,
	struct wb_units *out)
{
	struct wb_units first;
	struct wb_units second;
	int baseline;
	int same;
	int error;

	/* Each half on its own. */
	wb_units_init(&first);
	wb_units_init(&second);
	error = computed_write_keyword(style, align, &first);
	baseline = error == 0 && align == COMPUTED_ALIGN_CONTENT &&
	    (style->align_content == CSS_ALIGN_BASELINE);
	if (error == 0 && baseline)
		error = computed_ascii("start", &second);
	else if (error == 0)
		error = computed_write_keyword(style, justify, &second);

	/* The first, and the second when it says something else. */
	if (error == 0)
		error = wb_units_append(out, first.data, first.length);
	same = first.length == second.length &&
	    (first.length == 0U || memcmp(first.data, second.data, first.length * sizeof(*first.data)) == 0);
	if (error == 0 && !same) {
		error = computed_ascii(" ", out);
		if (error == 0)
			error = wb_units_append(out, second.data, second.length);
	}
	wb_units_release(&second);
	wb_units_release(&first);
	return error;
}

/* Writes the columns shorthand: auto, the width or the count alone when the other is auto, or both. */
static int
computed_columns(
	const struct css_style *style,
	struct wb_units *out)
{
	struct wb_units width;
	struct wb_units count;
	int width_auto;
	int count_auto;
	int error;

	/* Each longhand on its own. */
	wb_units_init(&width);
	wb_units_init(&count);
	error = computed_write_keyword(style, COMPUTED_COLUMN_WIDTH, &width);
	if (error == 0)
		error = computed_write_keyword(style, COMPUTED_COLUMN_COUNT, &count);

	/* The ones that are not auto, or auto. */
	width_auto = computed_units_are(&width, "auto");
	count_auto = computed_units_are(&count, "auto");
	if (error == 0 && !width_auto)
		error = wb_units_append(out, width.data, width.length);
	if (error == 0 && !width_auto && !count_auto)
		error = computed_ascii(" ", out);
	if (error == 0 && !count_auto)
		error = wb_units_append(out, count.data, count.length);
	if (error == 0 && width_auto && count_auto)
		error = computed_ascii("auto", out);
	wb_units_release(&count);
	wb_units_release(&width);
	return error;
}

/* Tells whether units are an ASCII text. */
static int
computed_units_are(
	const struct wb_units *units,
	const char *text)
{
	size_t index;

	for (index = 0; index < units->length; index++) {
		if (text[index] == '\0' || units->data[index] != (uint16_t)(unsigned char)text[index])
			return 0;
	}
	return text[index] == '\0';
}

/*
 * Writes the border-image shorthand: none without a source, else the source,
 * the slice, width and outset between slashes, and the repeat.
 */
static int
computed_border_image_shorthand(
	const struct css_style *style,
	struct wb_units *out)
{
	static const int parts[4] = {
		COMPUTED_BORDER_IMAGE_SLICE, COMPUTED_BORDER_IMAGE_WIDTH, COMPUTED_BORDER_IMAGE_OUTSET, COMPUTED_BORDER_IMAGE_REPEAT
	};
	static const char *const joins[4] = { " ", " / ", " / ", " " };
	struct css_border_image image;
	size_t index;
	int error;

	/* Without a source the other longhands say nothing. */
	css_border_image_get(style, &image);
	if (image.image_set == NULL && image.gradient == NULL && image.image == NULL)
		return computed_ascii("none", out);

	/* The source, then each part after what joins it. */
	error = computed_border_image(style, COMPUTED_BORDER_IMAGE_SOURCE, out);
	for (index = 0; error == 0 && index < 4U; index++) {
		error = computed_ascii(joins[index], out);
		if (error == 0)
			error = computed_border_image(style, parts[index], out);
	}
	return error;
}

/* Writes the value of a marker property: none, or its URL. */
static int
computed_marker_url(
	const struct vm_string *url,
	struct wb_units *out)
{
	if (url == NULL)
		return computed_ascii("none", out);
	return computed_write_url(url, out);
}

/* Tells whether two marker values are the same. */
static int
computed_same_url(
	const struct vm_string *one,
	const struct vm_string *other)
{
	if (one == NULL || other == NULL)
		return one == other;
	return vm_string_equal(one, other);
}

/* Writes a property's computed value (the ones that do not depend on the layout). */
static int
computed_write_keyword(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	unsigned dash_index;
	uint32_t color;
	int wraps;
	int side;
	int error;

	/* Chooses by the property. */
	switch (property) {
	case COMPUTED_DISPLAY:
		/* A -webkit-box that clamps shows flow-root or inline-block; one that does not keeps its name. */
		if (style->display_item && style->display == CSS_DISPLAY_INLINE_BLOCK)
			error = computed_ascii("inline flow-root list-item", out);
		else if (style->display_item && style->display == CSS_DISPLAY_INLINE)
			error = computed_ascii("inline list-item", out);
		else if (style->legacy_box == CSS_LEGACY_BOX_PLAIN && style->display == CSS_DISPLAY_BLOCK)
			error = computed_ascii("-webkit-box", out);
		else if (style->legacy_box == CSS_LEGACY_BOX_PLAIN && style->display == CSS_DISPLAY_INLINE_BLOCK)
			error = computed_ascii("-webkit-inline-box", out);
		else if (style->math && style->display == CSS_DISPLAY_BLOCK)
			error = computed_ascii("block math", out);
		else if (style->math && style->display == CSS_DISPLAY_INLINE_BLOCK)
			error = computed_ascii("math", out);
		else if (style->ruby == CSS_RUBY_CONTAINER && style->display == CSS_DISPLAY_BLOCK)
			error = computed_ascii("block ruby", out);
		else if (style->ruby == CSS_RUBY_CONTAINER && style->display == CSS_DISPLAY_INLINE)
			error = computed_ascii("ruby", out);
		else if (style->ruby == CSS_RUBY_TEXT && (style->display == CSS_DISPLAY_INLINE || style->display == CSS_DISPLAY_INLINE_BLOCK))
			error = computed_ascii("ruby-text", out);
		else if (style->display_root && style->display == CSS_DISPLAY_BLOCK)
			error = computed_ascii("flow-root", out);
		else if (style->display_root && style->display == CSS_DISPLAY_LIST_ITEM)
			error = computed_ascii("flow-root list-item", out);
		else if (style->table_group == CSS_TABLE_GROUP_HEADER && style->display == CSS_DISPLAY_TABLE_ROW_GROUP)
			error = computed_ascii("table-header-group", out);
		else if (style->table_group == CSS_TABLE_GROUP_FOOTER && style->display == CSS_DISPLAY_TABLE_ROW_GROUP)
			error = computed_ascii("table-footer-group", out);
		else
			error = computed_name(computed_displays, sizeof(computed_displays) / sizeof(computed_displays[0]), style->display, out);
		break;
	case COMPUTED_POSITION:
		error = computed_name(computed_positions, sizeof(computed_positions) / sizeof(computed_positions[0]), style->position, out);
		break;
	case COMPUTED_FLOAT:
		error = computed_name(computed_floats, 3, style->float_side, out);
		break;
	case COMPUTED_CLEAR:
		error = computed_name(computed_floats, 4, style->clear, out);
		break;
	case COMPUTED_VISIBILITY:
		error = computed_name(computed_visibilities, 3, style->visibility_collapse != 0 ? 2 : style->visibility, out);
		break;
	case COMPUTED_OVERFLOW:
		error = computed_write_overflow(style, out);
		break;
	case COMPUTED_OVERFLOW_X:
		error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_x, style->overflow_y), out);
		break;
	case COMPUTED_OVERFLOW_Y:
		error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_y, style->overflow_x), out);
		break;
	case COMPUTED_OVERFLOW_INLINE:
		/* The inline axis is the horizontal one in a horizontal writing mode. */
		if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_x, style->overflow_y), out);
		else
			error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_y, style->overflow_x), out);
		break;
	case COMPUTED_OVERFLOW_BLOCK:
		if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_y, style->overflow_x), out);
		else
			error = computed_name(computed_overflows, 5, computed_overflow_axis(style->overflow_x, style->overflow_y), out);
		break;
	case COMPUTED_BOX_SIZING:
		error = computed_name(computed_box_sizings, 2, style->box_sizing, out);
		break;
	case COMPUTED_BOX_DECORATION_BREAK:
		error = computed_name(computed_box_decoration_breaks, 2, style->box_decoration_break, out);
		break;
	case COMPUTED_CONTENT_VISIBILITY:
		error = computed_name(computed_content_visibilities, 3, style->content_visibility, out);
		break;
	case COMPUTED_CONTENT:
		error = computed_write_content(style, out);
		break;
	case COMPUTED_QUOTES:
		error = computed_write_quotes(style->quotes, out);
		break;
	case COMPUTED_COUNTER_RESET:
		error = computed_write_counters(style->counter_reset, out);
		break;
	case COMPUTED_COUNTER_INCREMENT:
		error = computed_write_counters(style->counter_increment, out);
		break;
	case COMPUTED_COUNTER_SET:
		error = computed_write_counters(style->counter_set, out);
		break;
	case COMPUTED_COLOR_SCHEME:
		error = computed_color_scheme(style->color_scheme, out);
		break;
	case COMPUTED_TOUCH_ACTION:
		error = computed_touch_action(style, out);
		break;
	case COMPUTED_SCROLL_SNAP_TYPE:
		error = computed_scroll_snap_type(style, out);
		break;
	case COMPUTED_SCROLL_SNAP_ALIGN:
		error = computed_scroll_snap_align(style, out);
		break;
	case COMPUTED_SCROLL_SNAP_STOP:
		error = computed_ascii(style->scroll_snap_stop == CSS_SNAP_STOP_ALWAYS ? "always" : "normal", out);
		break;
	case COMPUTED_OVERSCROLL_X:
		error = computed_name(computed_overscrolls, 4, style->overscroll_x, out);
		break;
	case COMPUTED_OVERSCROLL_Y:
		error = computed_name(computed_overscrolls, 4, style->overscroll_y, out);
		break;
	case COMPUTED_OVERSCROLL_INLINE:
		/* The inline axis is the horizontal one in a horizontal writing mode. */
		if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			error = computed_name(computed_overscrolls, 4, style->overscroll_x, out);
		else
			error = computed_name(computed_overscrolls, 4, style->overscroll_y, out);
		break;
	case COMPUTED_OVERSCROLL_BLOCK:
		if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			error = computed_name(computed_overscrolls, 4, style->overscroll_y, out);
		else
			error = computed_name(computed_overscrolls, 4, style->overscroll_x, out);
		break;
	case COMPUTED_SCROLLBAR_WIDTH:
		error = computed_name(computed_scrollbar_widths, 3, style->scrollbar_width, out);
		break;
	case COMPUTED_SCROLLBAR_GUTTER:
		error = computed_name(computed_scrollbar_gutters, 3, style->scrollbar_gutter, out);
		break;
	case COMPUTED_SCROLL_BEHAVIOR:
		error = computed_ascii(style->scroll_behavior == CSS_SCROLL_BEHAVIOR_SMOOTH ? "smooth" : "auto", out);
		break;
	case COMPUTED_FILL:
		error = computed_paint(style, CSS_COLOR_SLOT_FILL, style->fill_url, style->fill_url_fallback, style->fill_kind, style->fill_color, out);
		break;
	case COMPUTED_STROKE:
		error = computed_paint(style, CSS_COLOR_SLOT_STROKE, style->stroke_url, style->stroke_url_fallback, style->stroke_kind, style->stroke_color, out);
		break;
	case COMPUTED_TEXT_STROKE_WIDTH:
		error = computed_pixels(style->text_stroke_width, out);
		break;
	case COMPUTED_TEXT_STROKE_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_STROKE, style->text_stroke_set ? style->text_stroke_color : style->color,
		    !style->text_stroke_set, out);
		break;
	case COMPUTED_TEXT_FILL_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_FILL, style->text_fill_set ? style->text_fill_color : style->color,
		    !style->text_fill_set, out);
		break;
	case COMPUTED_ACCENT_COLOR:
		/* auto, or the color. */
		if (!style->accent_set)
			error = computed_ascii("auto", out);
		else
			error = computed_slot_color(style, CSS_COLOR_SLOT_ACCENT,
			    style->accent_color != CSS_CURRENT_COLOR ? style->accent_color : style->color, style->accent_color == CSS_CURRENT_COLOR, out);
		break;
	case COMPUTED_CARET_COLOR:
		/* auto is the color too, as other browsers report it. */
		color = css_caret_color(style);
		error = computed_slot_color(style, CSS_COLOR_SLOT_CARET, color, !style->caret_set || style->caret_color == CSS_CURRENT_COLOR, out);
		break;
	case COMPUTED_STROKE_WIDTH:
		error = computed_length(&style->stroke_width, out);
		break;
	case COMPUTED_STROKE_DASHOFFSET:
		error = computed_length(&style->stroke_dashoffset, out);
		break;
	case COMPUTED_STROKE_DASHARRAY:
		if (style->stroke_dash_count == 0U || style->stroke_dashes == NULL) {
			error = computed_ascii("none", out);
		} else {
			error = 0;
			for (dash_index = 0U; error == 0 && dash_index < style->stroke_dash_count; dash_index++) {
				if (dash_index > 0U)
					error = computed_ascii(", ", out);
				if (error == 0)
					error = computed_length(&style->stroke_dashes[dash_index], out);
			}
		}
		break;
	case COMPUTED_STOP_COLOR:
		error = computed_slot_keyed_color(style, CSS_COLOR_SLOT_STOP, style->stop_color, (style->current_colors & (1U << 6)) != 0U, out);
		break;
	case COMPUTED_STOP_OPACITY:
		error = computed_number(style->stop_opacity, out);
		break;
	case COMPUTED_FILL_OPACITY:
		error = computed_number(style->fill_opacity, out);
		break;
	case COMPUTED_STROKE_OPACITY:
		error = computed_number(style->stroke_opacity, out);
		break;
	case COMPUTED_FLOOD_COLOR:
		error = computed_slot_keyed_color(style, CSS_COLOR_SLOT_FLOOD, style->flood_color, (style->current_colors & (1U << 7)) != 0U, out);
		break;
	case COMPUTED_FLOOD_OPACITY:
		error = computed_number(style->flood_opacity, out);
		break;
	case COMPUTED_LIGHTING_COLOR:
		error = computed_slot_keyed_color(style, CSS_COLOR_SLOT_LIGHTING, style->lighting_color, (style->current_colors & (1U << 8)) != 0U, out);
		break;
	case COMPUTED_STROKE_MITERLIMIT:
		error = computed_number(style->stroke_miterlimit, out);
		break;
	case COMPUTED_OUTLINE_OFFSET:
		error = computed_pixels(style->outline_offset, out);
		break;
	case COMPUTED_OFFSET_ROTATE:
		error = computed_offset_rotate(style, out);
		break;
	case COMPUTED_OFFSET_PATH:
		error = computed_offset_path(style->offset_path, out);
		break;
	case COMPUTED_OFFSET_DISTANCE:
		error = computed_length(&style->offset_distance, out);
		break;
	case COMPUTED_OFFSET_POSITION:
		if (style->offset_position_kind == 0)
			error = computed_ascii("normal", out);
		else if (style->offset_position_kind == 1)
			error = computed_ascii("auto", out);
		else
			error = computed_write_pair(style->offset_position, out);
		break;
	case COMPUTED_OFFSET_ANCHOR:
		if (!style->offset_anchor_set)
			error = computed_ascii("auto", out);
		else
			error = computed_write_pair(style->offset_anchor, out);
		break;
	case COMPUTED_OFFSET:
		/* The position unless it is normal, the path, the distance and the rotation, and after a slash the anchor unless it is auto. */
		error = 0;
		if (style->offset_position_kind == 1)
			error = computed_ascii("auto ", out);
		else if (style->offset_position_kind == 2) {
			error = computed_write_pair(style->offset_position, out);
			if (error == 0)
				error = computed_ascii(" ", out);
		}
		if (error == 0)
			error = computed_offset_path(style->offset_path, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_length(&style->offset_distance, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_offset_rotate(style, out);
		if (error == 0 && style->offset_anchor_set) {
			error = computed_ascii(" / ", out);
			if (error == 0)
				error = computed_write_pair(style->offset_anchor, out);
		}
		break;
	case COMPUTED_PERSPECTIVE:
		if (style->perspective.unit == CSS_UNIT_NONE)
			error = computed_ascii("none", out);
		else
			error = computed_pixels(style->perspective.value, out);
		break;
	case COMPUTED_BORDER_SPACING:
		/* One length when the two are alike. */
		error = computed_pixels(style->border_spacing[0], out);
		if (error == 0 && style->border_spacing[1] != style->border_spacing[0]) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_pixels(style->border_spacing[1], out);
		}
		break;
	case COMPUTED_OBJECT_POSITION:
		error = computed_write_pair(style->object_position, out);
		break;
	case COMPUTED_WIDTH:
		error = computed_length(&style->width, out);
		break;
	case COMPUTED_HEIGHT:
		error = computed_length(&style->height, out);
		break;
	case COMPUTED_MARGIN_TOP:
	case COMPUTED_MARGIN_RIGHT:
	case COMPUTED_MARGIN_BOTTOM:
	case COMPUTED_MARGIN_LEFT:
		error = computed_length(&style->margin[property - COMPUTED_MARGIN_TOP], out);
		break;
	case COMPUTED_PADDING_TOP:
	case COMPUTED_PADDING_RIGHT:
	case COMPUTED_PADDING_BOTTOM:
	case COMPUTED_PADDING_LEFT:
		error = computed_length(&style->padding[property - COMPUTED_PADDING_TOP], out);
		break;
	case COMPUTED_MIN_WIDTH:
		error = computed_length(&style->min_width, out);
		break;
	case COMPUTED_MIN_HEIGHT:
		error = computed_length(&style->min_height, out);
		break;
	case COMPUTED_MAX_WIDTH:
		error = computed_length(&style->max_width, out);
		break;
	case COMPUTED_MAX_HEIGHT:
		error = computed_length(&style->max_height, out);
		break;
	case COMPUTED_TOP:
	case COMPUTED_RIGHT:
	case COMPUTED_BOTTOM:
	case COMPUTED_LEFT:
		error = computed_write_offset(style, property - COMPUTED_TOP, out);
		break;
	case COMPUTED_BORDER_TOP_WIDTH:
	case COMPUTED_BORDER_RIGHT_WIDTH:
	case COMPUTED_BORDER_BOTTOM_WIDTH:
	case COMPUTED_BORDER_LEFT_WIDTH:
		error = computed_pixels(style->border_width[property - COMPUTED_BORDER_TOP_WIDTH], out);
		break;
	case COMPUTED_BORDER_TOP_STYLE:
	case COMPUTED_BORDER_RIGHT_STYLE:
	case COMPUTED_BORDER_BOTTOM_STYLE:
	case COMPUTED_BORDER_LEFT_STYLE:
		error = computed_name(computed_border_styles, 10, style->border_style[property - COMPUTED_BORDER_TOP_STYLE], out);
		break;
	case COMPUTED_BORDER_TOP_COLOR:
	case COMPUTED_BORDER_RIGHT_COLOR:
	case COMPUTED_BORDER_BOTTOM_COLOR:
	case COMPUTED_BORDER_LEFT_COLOR:
		side = property - COMPUTED_BORDER_TOP_COLOR;
		error = computed_slot_color(style, CSS_COLOR_SLOT_BORDER_TOP + side, style->border_color[side],
		    (style->current_colors & (1U << side)) != 0U, out);
		break;
	case COMPUTED_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_COLOR, style->color, 0, out);
		break;
	case COMPUTED_BACKGROUND_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_BACKGROUND, style->background_color,
		    (style->current_colors & (1U << 4)) != 0U, out);
		break;
	case COMPUTED_BACKGROUND_IMAGE:
		/* The image of each layer, with ", " between them. */
		error = computed_background_image(style, out);
		break;
	case COMPUTED_BACKGROUND:
	case COMPUTED_BACKGROUND_REPEAT:
	case COMPUTED_BACKGROUND_ATTACHMENT:
	case COMPUTED_BACKGROUND_ORIGIN:
	case COMPUTED_BACKGROUND_CLIP:
	case COMPUTED_BACKGROUND_POSITION_X:
	case COMPUTED_BACKGROUND_POSITION_Y:
	case COMPUTED_BACKGROUND_POSITION:
	case COMPUTED_BACKGROUND_SIZE:
		error = computed_background_list(style, property, out);
		break;
	case COMPUTED_SHAPE_MARGIN:
		error = computed_length(&style->shape_margin, out);
		break;
	case COMPUTED_SCROLL_MARGIN_TOP:
	case COMPUTED_SCROLL_MARGIN_RIGHT:
	case COMPUTED_SCROLL_MARGIN_BOTTOM:
	case COMPUTED_SCROLL_MARGIN_LEFT:
		error = computed_pixels(style->scroll_margin[property - COMPUTED_SCROLL_MARGIN_TOP], out);
		break;
	case COMPUTED_SCROLL_PADDING_TOP:
	case COMPUTED_SCROLL_PADDING_RIGHT:
	case COMPUTED_SCROLL_PADDING_BOTTOM:
	case COMPUTED_SCROLL_PADDING_LEFT:
		error = computed_length(&style->scroll_padding[property - COMPUTED_SCROLL_PADDING_TOP], out);
		break;
	case COMPUTED_COLUMN_RULE_WIDTH:
		error = computed_pixels(style->column_rule_width, out);
		break;
	case COMPUTED_COLUMN_RULE_STYLE:
		error = computed_name(computed_border_styles, 10, style->column_rule_style, out);
		break;
	case COMPUTED_COLUMN_RULE_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_COLUMN_RULE, style->column_rule_color,
		    (style->current_colors & (1U << 9)) != 0U, out);
		break;
	case COMPUTED_COLUMN_RULE:
		/* The width and the color, with the style between them unless it is none. */
		error = computed_pixels(style->column_rule_width, out);
		if (error == 0 && style->column_rule_style != CSS_BORDER_NONE) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_name(computed_border_styles, 10, style->column_rule_style, out);
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_slot_color(style, CSS_COLOR_SLOT_COLUMN_RULE, style->column_rule_color,
			    (style->current_colors & (1U << 9)) != 0U, out);
		break;
	case COMPUTED_CONTAIN_INTRINSIC_WIDTH:
	case COMPUTED_CONTAIN_INTRINSIC_HEIGHT:
		error = computed_intrinsic(style, property - COMPUTED_CONTAIN_INTRINSIC_WIDTH, out);
		break;
	case COMPUTED_CONTAIN_INTRINSIC_INLINE_SIZE:
	case COMPUTED_CONTAIN_INTRINSIC_BLOCK_SIZE:
		/* The inline size is the width when the lines are horizontal. */
		error = computed_intrinsic(style, (property == COMPUTED_CONTAIN_INTRINSIC_BLOCK_SIZE) == (style->writing_mode == CSS_WRITING_HORIZONTAL_TB), out);
		break;
	case COMPUTED_CONTAIN_INTRINSIC_SIZE:
		/* One size when the two are the same, otherwise both. */
		error = computed_intrinsic(style, 0, out);
		if (error == 0 && (style->contain_intrinsic_auto[0] != style->contain_intrinsic_auto[1] ||
		    !computed_length_same(&style->contain_intrinsic[0], &style->contain_intrinsic[1]))) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_intrinsic(style, 1, out);
		}
		break;
	case COMPUTED_OVERFLOW_CLIP_MARGIN:
		/* The box unless it is the padding box, and the length unless it is 0 beside a box. */
		error = 0;
		if (style->clip_margin_box != CSS_CLIP_PADDING_BOX)
			error = computed_ascii(style->clip_margin_box == CSS_CLIP_BORDER_BOX ? "border-box" : "content-box", out);
		if (error == 0 && style->clip_margin_box != CSS_CLIP_PADDING_BOX && style->clip_margin != 0.0f)
			error = computed_ascii(" ", out);
		if (error == 0 && (style->clip_margin_box == CSS_CLIP_PADDING_BOX || style->clip_margin != 0.0f))
			error = computed_pixels(style->clip_margin, out);
		break;
	case COMPUTED_SVG_X:
	case COMPUTED_SVG_Y:
	case COMPUTED_SVG_CX:
	case COMPUTED_SVG_CY:
	case COMPUTED_SVG_R:
	case COMPUTED_SVG_RX:
	case COMPUTED_SVG_RY:
		error = computed_length(&style->svg_geometry[property - COMPUTED_SVG_X], out);
		break;
	case COMPUTED_SHAPE_IMAGE_THRESHOLD:
		error = computed_number(style->shape_threshold, out);
		break;
	case COMPUTED_SHAPE_OUTSIDE:
		error = computed_shape_outside(style->shape_outside, CSS_SHAPE_MARGIN_BOX, out);
		break;
	case COMPUTED_MASK:
	case COMPUTED_MASK_IMAGE:
	case COMPUTED_MASK_REPEAT:
	case COMPUTED_MASK_POSITION_X:
	case COMPUTED_MASK_POSITION_Y:
	case COMPUTED_MASK_POSITION:
	case COMPUTED_MASK_SIZE:
	case COMPUTED_MASK_ORIGIN:
	case COMPUTED_MASK_CLIP:
	case COMPUTED_MASK_COMPOSITE:
	case COMPUTED_MASK_MODE:
		error = computed_mask_list(style, property, out);
		break;
	case COMPUTED_BORDER_IMAGE_SOURCE:
	case COMPUTED_BORDER_IMAGE_SLICE:
	case COMPUTED_BORDER_IMAGE_WIDTH:
	case COMPUTED_BORDER_IMAGE_OUTSET:
	case COMPUTED_BORDER_IMAGE_REPEAT:
		error = computed_border_image(style, property, out);
		break;
	case COMPUTED_OPACITY:
		error = computed_number(style->opacity, out);
		break;
	case COMPUTED_BACKDROP_FILTER:
		error = computed_backdrop_filter(style, out);
		break;
	case COMPUTED_FILTER:
		error = computed_filter_list(style, style->filters, style->filter_count, style->current_filters, CSS_COLOR_SLOT_FILTER_SHADOW, out);
		break;
	case COMPUTED_BOX_SHADOW:
		error = computed_box_shadow(style, out);
		break;
	case COMPUTED_TEXT_SHADOW:
		error = computed_text_shadow(style, out);
		break;
	case COMPUTED_Z_INDEX:
		/* Auto, or the level. */
		if (style->z_index_auto) {
			error = computed_ascii("auto", out);
		} else {
			error = computed_integer(style->z_index, out);
		}

		break;
	case COMPUTED_FONT: {
		const char *stretch_name;

		error = 0;
		if (style->font_non_shorthand != 0 || style->font_variant_caps > 1)
			break;
		stretch_name = NULL;
		if (style->font_stretch == 50.0f)
			stretch_name = "ultra-condensed ";
		else if (style->font_stretch == 62.5f)
			stretch_name = "extra-condensed ";
		else if (style->font_stretch == 75.0f)
			stretch_name = "condensed ";
		else if (style->font_stretch == 87.5f)
			stretch_name = "semi-condensed ";
		else if (style->font_stretch == 100.0f)
			stretch_name = "";
		else if (style->font_stretch == 112.5f)
			stretch_name = "semi-expanded ";
		else if (style->font_stretch == 125.0f)
			stretch_name = "expanded ";
		else if (style->font_stretch == 150.0f)
			stretch_name = "extra-expanded ";
		else if (style->font_stretch == 200.0f)
			stretch_name = "ultra-expanded ";
		else
			break;
		if (style->font_style == CSS_FONT_STYLE_ITALIC)
			error = computed_ascii("italic ", out);
		else if (style->font_style == CSS_FONT_STYLE_OBLIQUE)
			error = computed_ascii("oblique ", out);
		else if (style->font_style == CSS_FONT_STYLE_OBLIQUE_ANGLE) {
			error = computed_ascii("oblique ", out);
			if (error == 0)
				error = computed_number(style->font_oblique, out);
			if (error == 0)
				error = computed_ascii("deg ", out);
		}
		if (error == 0 && style->font_variant_caps == 1)
			error = computed_ascii("small-caps ", out);
		if (error == 0 && style->font_weight != 400) {
			error = computed_number(style->font_weight, out);
			if (error == 0)
				error = computed_ascii(" ", out);
		}
		if (error == 0 && stretch_name[0] != '\0')
			error = computed_ascii(stretch_name, out);
		if (error == 0)
			error = computed_pixels(style->font_size, out);
		if (error == 0 && style->line_height.unit != CSS_UNIT_NORMAL && style->line_height.unit != CSS_UNIT_AUTO) {
			error = computed_ascii(" / ", out);
			if (error == 0) {
				if (style->line_height.unit == CSS_UNIT_NUMBER)
					error = computed_pixels((double)style->line_height.value * (double)style->font_size, out);
				else
					error = computed_length(&style->line_height, out);
			}
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_write_font_family(style, out);
		break;
	}
	case COMPUTED_FONT_SIZE:
		error = computed_pixels(style->font_size, out);
		break;
	case COMPUTED_FONT_WEIGHT:
		error = computed_number(style->font_weight, out);
		break;
	case COMPUTED_FONT_STRETCH:
		error = computed_number(style->font_stretch, out);
		if (error == 0)
			error = computed_ascii("%", out);
		break;
	case COMPUTED_FONT_KERNING:
		error = computed_name(computed_font_kernings, 3, style->font_kerning, out);
		break;
	case COMPUTED_FONT_VARIANT_LIGATURES:
	case COMPUTED_FONT_VARIANT_CAPS:
	case COMPUTED_FONT_VARIANT_ALTERNATES:
	case COMPUTED_FONT_VARIANT_NUMERIC:
	case COMPUTED_FONT_VARIANT_EAST_ASIAN:
	case COMPUTED_FONT_VARIANT_POSITION:
	case COMPUTED_FONT_VARIANT_EMOJI:
	case COMPUTED_FONT_VARIANT:
		error = css_font_variant_write(style, property - COMPUTED_FONT_VARIANT_LIGATURES, out);
		break;
	case COMPUTED_FONT_LANGUAGE_OVERRIDE:
		if (style->font_language_override != NULL)
			error = computed_write_url_quoted(style->font_language_override, out);
		else
			error = computed_ascii("normal", out);
		break;
	case COMPUTED_FONT_FEATURE_SETTINGS:
		if (style->font_feature_settings != NULL) {
			size_t si;
			uint16_t su;

			error = 0;
			for (si = 0; si < style->font_feature_settings->length && error == 0; si++) {
				su = vm_string_at(style->font_feature_settings, si);
				error = wb_units_append(out, &su, 1U);
			}
		} else {
			error = computed_ascii("normal", out);
		}
		break;
	case COMPUTED_FONT_VARIATION_SETTINGS:
		if (style->font_variation_settings != NULL) {
			size_t si;
			uint16_t su;

			error = 0;
			for (si = 0; si < style->font_variation_settings->length && error == 0; si++) {
				su = vm_string_at(style->font_variation_settings, si);
				error = wb_units_append(out, &su, 1U);
			}
		} else {
			error = computed_ascii("normal", out);
		}
		break;
	case COMPUTED_FONT_SIZE_ADJUST:
		/* none, or the metric (ex-height unnamed) and the ratio. */
		if (style->font_adjust_metric == CSS_FONT_ADJUST_NONE) {
			error = computed_ascii("none", out);
		} else {
			error = computed_ascii(computed_font_adjusts[style->font_adjust_metric], out);
			if (error == 0)
				error = computed_number(style->font_adjust, out);
		}

		break;
	case COMPUTED_FONT_PALETTE:
		/* The keyword, or the name of the rule it names. */
		if (style->font_palette == CSS_FONT_PALETTE_NAMED)
			error = css_serialize_ident(style->font_palette_name, out);
		else
			error = computed_ascii(computed_font_palettes[style->font_palette], out);
		break;
	case COMPUTED_FONT_STYLE:
		/* The keyword, and for oblique the angle when one was given. */
		if (style->font_style == CSS_FONT_STYLE_OBLIQUE_ANGLE) {
			error = computed_ascii("oblique ", out);
			if (error == 0)
				error = computed_number(style->font_oblique, out);
			if (error == 0)
				error = computed_ascii("deg", out);
		} else if (style->font_style == CSS_FONT_STYLE_OBLIQUE) {
			error = computed_ascii("oblique", out);
		} else if (style->font_style == CSS_FONT_STYLE_ITALIC) {
			error = computed_ascii("italic", out);
		} else {
			error = computed_ascii("normal", out);
		}

		break;
	case COMPUTED_FONT_FAMILY:
		error = computed_write_font_family(style, out);
		break;
	case COMPUTED_LINE_HEIGHT:
		/* A number is that many times the font size, clamped to a finite float maximum. */
		if (style->line_height.unit == CSS_UNIT_NUMBER) {
			double pixels;

			pixels = (double)style->line_height.value * (double)style->font_size;
			if (!isfinite(pixels) || pixels > (double)FLT_MAX * (double)computed_zoom)
				pixels = (double)FLT_MAX * (double)computed_zoom;
			error = computed_pixels(pixels, out);
		} else {
			error = computed_length(&style->line_height, out);
		}

		break;
	case COMPUTED_TEXT_ALIGN:
		if (style->text_align_webkit) {
			if (style->text_align == CSS_TEXT_ALIGN_LEFT)
				error = computed_ascii("-webkit-left", out);
			else if (style->text_align == CSS_TEXT_ALIGN_RIGHT)
				error = computed_ascii("-webkit-right", out);
			else
				error = computed_ascii("-webkit-center", out);
		} else {
			error = computed_name(computed_text_aligns, 6, style->text_align, out);
		}
		break;
	case COMPUTED_TEXT_ALIGN_LAST:
		if (style->text_align_last == CSS_TEXT_ALIGN_AUTO)
			error = computed_ascii("auto", out);
		else
			error = computed_name(computed_text_aligns, 6, style->text_align_last, out);
		break;
	case COMPUTED_TEXT_INDENT:
		error = computed_length(&style->text_indent, out);
		break;
	case COMPUTED_LETTER_SPACING:
		/* No spacing is normal. */
		if (style->letter_spacing.unit == CSS_UNIT_PX && style->letter_spacing.value == 0.0f)
			error = computed_ascii("normal", out);
		else
			error = computed_length(&style->letter_spacing, out);
		break;
	case COMPUTED_WORD_SPACING:
		/* Normal is reported as no spacing, 0px. */
		error = computed_length(&style->word_spacing, out);
		break;
	case COMPUTED_DIRECTION:
		error = computed_name(computed_directions, 2, style->direction, out);
		break;
	case COMPUTED_WRITING_MODE:
		error = style->writing_sideways != 0 ? computed_ascii(style->writing_sideways == 1 ? "sideways-lr" : "sideways-rl", out) : computed_name(computed_writing_modes, 3, style->writing_mode, out);
		break;
	case COMPUTED_TEXT_ORIENTATION:
		error = computed_name(computed_text_orientations, 3, style->text_orientation, out);
		break;
	case COMPUTED_TEXT_COMBINE_UPRIGHT:
		error = computed_name(computed_text_combines, 2, style->text_combine, out);
		break;
	case COMPUTED_UNICODE_BIDI:
		error = computed_name(computed_unicode_bidis, 6, style->unicode_bidi, out);
		break;
	case COMPUTED_CURSOR:
		/* The images before the keyword, each with its hotspot. */
		error = computed_cursor_images(style->cursor_images, out);
		if (error == 0)
			error = computed_name(computed_cursors, sizeof(computed_cursors) / sizeof(computed_cursors[0]), style->cursor, out);
		break;
	case COMPUTED_POINTER_EVENTS:
		error = computed_name(computed_pointer_events, sizeof(computed_pointer_events) / sizeof(computed_pointer_events[0]), style->pointer_events, out);
		break;
	case COMPUTED_USER_SELECT:
		error = computed_name(computed_user_selects, 4, style->user_select, out);
		break;
	case COMPUTED_IMAGE_RENDERING:
		error = computed_name(computed_image_renderings, 4, style->image_rendering, out);
		break;
	case COMPUTED_TEXT_TRANSFORM:
		/* Serialize the actual cascaded keyword in CSS and camel-case accessors alike. */
		error = computed_name(computed_text_transforms, 5, style->text_transform, out);
		break;
	case COMPUTED_TEXT_OVERFLOW:
		error = computed_name(computed_text_overflows, 2, style->text_overflow, out);
		break;
	case COMPUTED_WORD_BREAK:
		error = computed_name(computed_word_breaks, 5, style->word_break, out);
		break;
	case COMPUTED_OVERFLOW_WRAP:
		error = computed_name(computed_overflow_wraps, 3, style->overflow_wrap, out);
		break;
	case COMPUTED_HYPHENS:
		error = computed_name(computed_hyphens, 3, style->hyphens, out);
		break;
	case COMPUTED_RUBY_POSITION:
		error = computed_name(computed_ruby_positions, 2, style->ruby_position, out);
		break;
	case COMPUTED_RUBY_ALIGN:
		error = computed_name(computed_ruby_aligns, 4, style->ruby_align, out);
		break;
	case COMPUTED_RUBY_OVERHANG:
		error = computed_name(computed_ruby_overhangs, 3, style->ruby_overhang, out);
		break;
	case COMPUTED_MATH_STYLE:
		error = computed_name(computed_math_styles, 2, style->math_style, out);
		break;
	case COMPUTED_MATH_DEPTH:
		error = computed_integer(style->math_depth, out);
		break;
	case COMPUTED_MATH_SHIFT:
		error = computed_name(computed_math_styles, 2, style->math_shift, out);
		break;
	case COMPUTED_TEXT_DECORATION:
		error = computed_decoration(style, out);
		break;
	case COMPUTED_TEXT_DECORATION_LINE:
		error = css_decoration_line_serialize(style->text_decoration_line, out);
		break;
	case COMPUTED_TEXT_DECORATION_STYLE:
		error = computed_name(computed_decoration_styles, 5, style->text_decoration_style, out);
		break;
	case COMPUTED_TEXT_DECORATION_SKIP_INK:
		error = computed_name(computed_decoration_skip_inks, 3, style->text_decoration_skip_ink, out);
		break;
	case COMPUTED_TEXT_DECORATION_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_DECORATION,
		    style->text_decoration_current_color ? style->color : style->text_decoration_color, style->text_decoration_current_color, out);
		break;
	case COMPUTED_TEXT_EMPHASIS:
		/* The style and the color, both always written. */
		error = computed_emphasis_style(style, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_EMPHASIS,
			    style->text_emphasis_current_color ? style->color : style->text_emphasis_color, style->text_emphasis_current_color, out);
		break;
	case COMPUTED_TEXT_EMPHASIS_STYLE:
		error = computed_emphasis_style(style, out);
		break;
	case COMPUTED_TEXT_EMPHASIS_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_EMPHASIS,
		    style->text_emphasis_current_color ? style->color : style->text_emphasis_color, style->text_emphasis_current_color, out);
		break;
	case COMPUTED_TEXT_EMPHASIS_POSITION:
		/* right is the default and left out. */
		error = computed_ascii(style->text_emphasis_under ? "under" : "over", out);
		if (error == 0 && style->text_emphasis_left)
			error = computed_ascii(" left", out);
		break;
	case COMPUTED_WHITE_SPACE:
		error = computed_name(computed_white_spaces, 8, style->white_space, out);
		break;
	case COMPUTED_WHITE_SPACE_COLLAPSE:
		error = computed_name(computed_white_collapses, 4, style->white_space & CSS_WHITE_SPACE_COLLAPSE_MASK, out);
		break;
	case COMPUTED_TEXT_WRAP_MODE:
		wraps = css_white_space_wraps(style->white_space);
		error = computed_ascii(wraps ? "wrap" : "nowrap", out);
		break;
	case COMPUTED_TEXT_WRAP_STYLE:
		error = computed_name(computed_wrap_styles, 4, style->text_wrap_style, out);
		break;
	case COMPUTED_TEXT_SPACING_TRIM:
		error = computed_name(computed_spacing_trims, 4, style->text_spacing_trim, out);
		break;
	case COMPUTED_TEXT_BOX_TRIM:
		error = computed_name(computed_box_trims, 4, style->text_box_trim, out);
		break;
	case COMPUTED_TEXT_BOX_EDGE:
		error = computed_write_text_box_edge(style, out);
		break;
	case COMPUTED_RESIZE:
		error = computed_name(computed_resizes, 6, style->hints[CSS_HINT_RESIZE], out);
		break;
	case COMPUTED_TEXT_RENDERING:
		error = computed_name(computed_text_renderings, 4, style->hints[CSS_HINT_TEXT_RENDERING], out);
		break;
	case COMPUTED_PRINT_COLOR_ADJUST:
		error = computed_name(computed_print_color_adjusts, 2, style->hints[CSS_HINT_PRINT_COLOR_ADJUST], out);
		break;
	case COMPUTED_FONT_SMOOTHING:
		error = computed_name(computed_font_smoothings, 4, style->hints[CSS_HINT_FONT_SMOOTHING], out);
		break;
	case COMPUTED_FORCED_COLOR_ADJUST:
		error = computed_name(computed_forced_color_adjusts, 3, style->hints[CSS_HINT_FORCED_COLOR_ADJUST], out);
		break;
	case COMPUTED_EMPTY_CELLS:
		error = computed_name(computed_empty_cells, 2, style->hints[CSS_HINT_EMPTY_CELLS], out);
		break;
	case COMPUTED_TEXT_SIZE_ADJUST:
		if (style->text_size_adjust < 0.0f) {
			error = computed_ascii("auto", out);
		} else {
			error = computed_number(style->text_size_adjust, out);
			if (error == 0)
				error = computed_ascii("%", out);
		}
		break;
	case COMPUTED_FONT_OPTICAL_SIZING:
		if ((style->font_non_shorthand & CSS_FONT_OPTICAL_NONE) != 0)
			error = computed_ascii("none", out);
		else
			error = computed_ascii("auto", out);
		break;
	case COMPUTED_TEXT_BOX:
		error = computed_write_text_box(style, out);
		break;
	case COMPUTED_TEXT_WRAP:
		error = computed_write_text_wrap(style, out);
		break;
	case COMPUTED_VERTICAL_ALIGN:
		/* A length, or a keyword. */
		if (style->vertical_align == CSS_VALIGN_LENGTH) {
			error = computed_length(&style->vertical_offset, out);
		} else {
			error = computed_name(computed_vertical_aligns, 9, style->vertical_align, out);
		}

		break;
	case COMPUTED_LIST_STYLE_TYPE:
		error = computed_list_type(style, out);
		break;
	case COMPUTED_LIST_STYLE_IMAGE:
		/* An image-set(), a gradient, the URL in quotes, or none. */
		if (style->list_style_image_set != NULL)
			error = computed_write_image_set(style->list_style_image_set, out);
		else if (style->list_style_gradient != NULL)
			error = computed_gradient(style->list_style_gradient, out);
		else if (style->list_style_image != NULL)
			error = computed_write_url(style->list_style_image, out);
		else
			error = computed_ascii("none", out);
		break;
	case COMPUTED_LIST_STYLE_POSITION:
		error = computed_name(computed_list_positions, 2, style->list_style_inside, out);
		break;
	case COMPUTED_BORDER_COLLAPSE:
		error = computed_name(computed_collapses, 2, style->border_collapse, out);
		break;
	case COMPUTED_COLUMN_COUNT:
		if (style->multicol_count <= 0)
			error = computed_ascii("auto", out);
		else
			error = computed_integer(style->multicol_count, out);
		break;
	case COMPUTED_ORPHANS:
		error = computed_integer(style->orphans, out);
		break;
	case COMPUTED_WIDOWS:
		error = computed_integer(style->widows, out);
		break;
	case COMPUTED_LINE_CLAMP:
		error = computed_line_clamp(style->line_clamp, out);
		break;
	case COMPUTED_BOX_ORIENT:
		error = computed_name(computed_box_orients, 2, style->box_orient, out);
		break;
	case COMPUTED_TAB_SIZE:
		error = computed_length(&style->tab_size, out);
		break;
	case COMPUTED_COLUMN_WIDTH:
		if (style->multicol_width <= 0.0f)
			error = computed_ascii("auto", out);
		else
			error = computed_pixels(style->multicol_width, out);
		break;
	case COMPUTED_COLUMN_FILL:
		error = computed_name(computed_column_fills, 3, style->multicol_fill, out);
		break;
	case COMPUTED_COLUMN_SPAN:
		error = computed_name(computed_column_spans, 2, style->multicol_span, out);
		break;
	case COMPUTED_BREAK_BEFORE:
		error = computed_name(computed_breaks, 14, style->break_before, out);
		break;
	case COMPUTED_BREAK_AFTER:
		error = computed_name(computed_breaks, 14, style->break_after, out);
		break;
	case COMPUTED_BREAK_INSIDE:
		error = computed_name(computed_breaks, 14, style->break_inside, out);
		break;
	case COMPUTED_PAGE_BREAK_BEFORE:
		error = computed_name(computed_page_breaks, 8, style->break_before, out);
		break;
	case COMPUTED_PAGE_BREAK_AFTER:
		error = computed_name(computed_page_breaks, 8, style->break_after, out);
		break;
	case COMPUTED_PAGE_BREAK_INSIDE:
		error = computed_name(computed_page_breaks_inside, 5, style->break_inside, out);
		break;
	case COMPUTED_WEBKIT_COLUMN_BREAK_BEFORE:
		error = computed_name(computed_webkit_column_breaks, 12, style->break_before, out);
		break;
	case COMPUTED_WEBKIT_COLUMN_BREAK_AFTER:
		error = computed_name(computed_webkit_column_breaks, 12, style->break_after, out);
		break;
	case COMPUTED_WEBKIT_COLUMN_BREAK_INSIDE:
		error = computed_name(computed_webkit_column_breaks_inside, 12, style->break_inside, out);
		break;
	case COMPUTED_CAPTION_SIDE:
		error = computed_name(computed_caption_sides, 2, style->caption_side, out);
		break;
	case COMPUTED_TABLE_LAYOUT:
		error = computed_name(computed_table_layouts, 2, style->table_layout, out);
		break;
	case COMPUTED_FLEX_DIRECTION:
		error = computed_name(computed_flex_directions, 4, style->flex_direction, out);
		break;
	case COMPUTED_FLEX_WRAP:
		error = computed_name(computed_flex_wraps, 3, style->flex_wrap, out);
		break;
	case COMPUTED_FLEX_GROW:
		error = computed_number(style->flex_grow, out);
		break;
	case COMPUTED_FLEX_SHRINK:
		error = computed_number(style->flex_shrink, out);
		break;
	case COMPUTED_FLEX_BASIS:
		error = computed_length(&style->flex_basis, out);
		break;
	case COMPUTED_FLEX:
		error = computed_number(style->flex_grow, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_number(style->flex_shrink, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_length(&style->flex_basis, out);
		break;
	case COMPUTED_ANCHOR_NAME:
		error = computed_anchor_names(style->anchor_names, "none", out);
		break;
	case COMPUTED_ANCHOR_SCOPE:
		if (style->anchor_scope_all)
			error = computed_ascii("all", out);
		else
			error = computed_anchor_names(style->anchor_scope, "none", out);
		break;
	case COMPUTED_POSITION_ANCHOR:
		if (style->position_anchor == NULL)
			error = computed_ascii(style->position_anchor_kind == 2 ? "auto" : style->position_anchor_kind == 1 ? "none" : "normal", out);
		else
			error = css_serialize_ident(style->position_anchor, out);
		break;
	case COMPUTED_POSITION_AREA:
		error = css_position_area_serialize(style->position_area, out);
		break;
	case COMPUTED_POSITION_TRY_FALLBACKS:
		error = css_try_fallbacks_serialize(style->position_try, out);
		break;
	case COMPUTED_POSITION_TRY_ORDER:
		error = css_try_order_serialize(style->position_try_order, out);
		break;
	case COMPUTED_POSITION_TRY:
		error = 0;
		if (style->position_try_order != 0) {
			error = css_try_order_serialize(style->position_try_order, out);
			if (error == 0)
				error = computed_ascii(" ", out);
		}
		if (error == 0)
			error = css_try_fallbacks_serialize(style->position_try, out);
		break;
	case COMPUTED_POSITION_VISIBILITY:
		error = css_position_visibility_serialize(style->position_visibility, out);
		break;
	case COMPUTED_ZOOM:
		error = computed_number(style->zoom, out);
		break;
	case COMPUTED_VIEW_TRANSITION_NAME:
		if (style->view_transition_name == NULL)
			error = computed_ascii("none", out);
		else
			error = vm_string_append_units(style->view_transition_name, out);
		break;
	case COMPUTED_VIEW_TRANSITION_CLASS:
		if (style->view_transition_class == NULL)
			error = computed_ascii("none", out);
		else
			error = vm_string_append_units(style->view_transition_class, out);
		break;
	case COMPUTED_ANIMATION_NAME:
	case COMPUTED_ANIMATION_DURATION:
	case COMPUTED_ANIMATION_DELAY:
	case COMPUTED_ANIMATION_PLAY_STATE:
	case COMPUTED_ANIMATION_ITERATION_COUNT:
	case COMPUTED_ANIMATION_DIRECTION:
		error = computed_animation_list(style, property, out);
		break;
	case COMPUTED_TRANSFORM_BOX:
		error = computed_name(computed_transform_boxes, 5, style->transform_box, out);
		break;
	case COMPUTED_ISOLATION:
		error = computed_ascii(style->isolation == 1 ? "isolate" : "auto", out);
		break;
	case COMPUTED_OVERLAY:
		error = computed_ascii(style->overlay != 0 ? "auto" : "none", out);
		break;
	case COMPUTED_ANIMATION_TIMING_FUNCTION:
		error = computed_animation_list(style, property, out);
		break;
	case COMPUTED_TRANSITION_PROPERTY:
		if (style->transition_property == NULL)
			error = computed_ascii("all", out);
		else
			error = vm_string_append_units(style->transition_property, out);
		break;
	case COMPUTED_TRANSITION_DURATION:
		if (style->transition_duration == NULL)
			error = computed_ascii("0s", out);
		else
			error = vm_string_append_units(style->transition_duration, out);
		break;
	case COMPUTED_TRANSITION_DELAY:
		if (style->transition_delay == NULL)
			error = computed_ascii("0s", out);
		else
			error = vm_string_append_units(style->transition_delay, out);
		break;
	case COMPUTED_TRANSITION_TIMING_FUNCTION:
		if (style->transition_timing == NULL)
			error = computed_ascii("ease", out);
		else
			error = vm_string_append_units(style->transition_timing, out);
		break;
	case COMPUTED_TRANSITION_BEHAVIOR:
		if (style->transition_behavior == NULL)
			error = computed_ascii("normal", out);
		else
			error = vm_string_append_units(style->transition_behavior, out);
		break;
	case COMPUTED_ANIMATION_FILL_MODE:
		if (style->animation_fill_mode == NULL)
			error = computed_ascii("none", out);
		else
			error = vm_string_append_units(style->animation_fill_mode, out);
		break;
	case COMPUTED_ANIMATION_COMPOSITION:
		if (style->animation_composition == NULL)
			error = computed_ascii("replace", out);
		else
			error = vm_string_append_units(style->animation_composition, out);
		break;
	case COMPUTED_ANIMATION:
		/* The shorthand cannot write a timeline or a range that is not initial. */
		error = 0;
		if (style->timelines == NULL)
			error = computed_animation(style, out);
		break;
	case COMPUTED_ANIMATION_TIMELINE:
	case COMPUTED_ANIMATION_RANGE_START:
	case COMPUTED_ANIMATION_RANGE_END:
	case COMPUTED_SCROLL_TIMELINE_NAME:
	case COMPUTED_SCROLL_TIMELINE_AXIS:
	case COMPUTED_VIEW_TIMELINE_NAME:
	case COMPUTED_VIEW_TIMELINE_AXIS:
	case COMPUTED_VIEW_TIMELINE_INSET:
	case COMPUTED_TIMELINE_SCOPE:
		error = computed_timeline(style, property, out);
		break;

	case COMPUTED_TRANSITION:
		error = computed_transition(style, out);
		break;
	case COMPUTED_MIX_BLEND_MODE:
		error = computed_ascii(style->mix_blend_mode == 1 ? "plus-lighter" : style->mix_blend_mode >= 2 ? css_blend_names[style->mix_blend_mode - 2] : "normal", out);
		break;
	case COMPUTED_FLEX_FLOW:
		error = computed_name(computed_flex_directions, 4, style->flex_direction, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_name(computed_flex_wraps, 3, style->flex_wrap, out);
		break;
	case COMPUTED_JUSTIFY_CONTENT:
		error = computed_align(style->justify_content, style->flex_keywords, 1u, out);
		break;
	case COMPUTED_JUSTIFY_ITEMS:
		error = 0;
		if ((style->flex_keywords & 0x4000000u) != 0U)
			error = computed_ascii("legacy ", out);
		if (error == 0)
			error = computed_align(style->justify_items, style->flex_keywords, 0x200u, out);
		break;
	case COMPUTED_PLACE_ITEMS:
		error = computed_pair_of(style, COMPUTED_ALIGN_ITEMS, COMPUTED_JUSTIFY_ITEMS, out);
		break;
	case COMPUTED_PLACE_CONTENT:
		error = computed_pair_of(style, COMPUTED_ALIGN_CONTENT, COMPUTED_JUSTIFY_CONTENT, out);
		break;
	case COMPUTED_PLACE_SELF:
		error = computed_pair_of(style, COMPUTED_ALIGN_SELF, COMPUTED_JUSTIFY_SELF, out);
		break;
	case COMPUTED_COLUMNS:
		error = computed_columns(style, out);
		break;
	case COMPUTED_TEXT_STROKE:
		error = computed_write_keyword(style, COMPUTED_TEXT_STROKE_WIDTH, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_write_keyword(style, COMPUTED_TEXT_STROKE_COLOR, out);
		break;
	case COMPUTED_BORDER_IMAGE:
		error = computed_border_image_shorthand(style, out);
		break;
	case COMPUTED_MARKER:
		/* Nothing when the three differ. */
		error = 0;
		if (computed_same_url(style->marker_start_url, style->marker_mid_url) &&
		    computed_same_url(style->marker_start_url, style->marker_end_url))
			error = computed_marker_url(style->marker_start_url, out);
		break;
	case COMPUTED_MARKER_START:
		error = computed_marker_url(style->marker_start_url, out);
		break;
	case COMPUTED_MARKER_MID:
		error = computed_marker_url(style->marker_mid_url, out);
		break;
	case COMPUTED_MARKER_END:
		error = computed_marker_url(style->marker_end_url, out);
		break;
	case COMPUTED_LINE_BREAK:
		error = computed_name(computed_line_breaks, 5, style->line_break, out);
		break;
	case COMPUTED_ALIGN_ITEMS:
		if (style->last_baselines & 4u)
			error = computed_ascii("last baseline", out);
		else
			error = computed_align(style->align_items, style->flex_keywords, 4u, out);
		break;
	case COMPUTED_ALIGN_SELF:
		if (style->last_baselines & 8u)
			error = computed_ascii("last baseline", out);
		else
			error = computed_align(style->align_self, style->flex_keywords, 8u, out);
		break;
	case COMPUTED_JUSTIFY_SELF:
		if (style->last_baselines & 0x100u)
			error = computed_ascii("last baseline", out);
		else
			error = computed_align(style->justify_self, style->flex_keywords, 0x100u, out);
		break;
	case COMPUTED_ALIGN_CONTENT:
		/* The initial normal is kept as stretch, which a declared one tells apart. */
		error = computed_align(style->align_content == CSS_ALIGN_STRETCH && (style->flex_keywords & CSS_FLEX_CONTENT_STRETCH) == 0U ?
		    CSS_ALIGN_NORMAL : style->align_content, style->flex_keywords, 2u, out);
		break;
	case COMPUTED_ORDER:
		error = computed_number(style->order, out);
		break;
	case COMPUTED_ROW_GAP:
		error = computed_length(&style->row_gap, out);
		break;
	case COMPUTED_COLUMN_GAP:
		error = computed_length(&style->column_gap, out);
		break;
	case COMPUTED_GAP: {
		struct wb_units row_part;
		struct wb_units col_part;

		wb_units_init(&row_part);
		wb_units_init(&col_part);
		error = computed_length(&style->row_gap, &row_part);
		if (error == 0)
			error = computed_length(&style->column_gap, &col_part);
		if (error == 0)
			error = wb_units_append(out, row_part.data, row_part.length);
		if (error == 0 && (row_part.length != col_part.length ||
		    (row_part.length != 0U && memcmp(row_part.data, col_part.data, row_part.length * sizeof(uint16_t)) != 0))) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = wb_units_append(out, col_part.data, col_part.length);
		}
		wb_units_release(&col_part);
		wb_units_release(&row_part);
		break;
	}
	case COMPUTED_OUTLINE:
		error = computed_slot_color(style, CSS_COLOR_SLOT_OUTLINE, style->outline_color, (style->current_colors & (1U << 5)) != 0U, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0) {
			if (style->outline_style_auto)
				error = computed_ascii("auto", out);
			else
				error = computed_name(computed_border_styles, 10, style->outline_style, out);
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(style->outline_width_cascaded, out);
		break;
	case COMPUTED_OUTLINE_WIDTH:
		/* An outline of no style draws nothing, but its width is still the one the cascade gave (a border's is not, above). */
		error = computed_pixels(style->outline_width_cascaded, out);
		break;
	case COMPUTED_OUTLINE_STYLE:
		if (style->outline_style_auto)
			error = computed_ascii("auto", out);
		else
			error = computed_name(computed_border_styles, 10, style->outline_style, out);
		break;
	case COMPUTED_OUTLINE_COLOR:
		error = computed_slot_color(style, CSS_COLOR_SLOT_OUTLINE, style->outline_color, (style->current_colors & (1U << 5)) != 0U, out);
		break;
	case COMPUTED_GRID_TEMPLATE_COLUMNS:
		error = computed_write_tracks(style->columns, style->column_count, style->column_names, out);
		break;
	case COMPUTED_GRID_TEMPLATE_ROWS:
		error = computed_write_tracks(style->rows, style->row_count, style->row_names, out);
		break;
	case COMPUTED_GRID_AUTO_FLOW:
		if (style->grid_auto_flow & CSS_GRID_FLOW_COLUMN) {
			if (style->grid_auto_flow & CSS_GRID_FLOW_DENSE)
				error = computed_ascii("column dense", out);
			else
				error = computed_ascii("column", out);
		} else if (style->grid_auto_flow & CSS_GRID_FLOW_DENSE) {
			error = computed_ascii("dense", out);
		} else {
			error = computed_ascii("row", out);
		}
		break;
	case COMPUTED_GRID_AUTO_COLUMNS:
		error = computed_write_tracks(style->auto_columns, style->auto_column_count, NULL, out);
		break;
	case COMPUTED_GRID_AUTO_ROWS:
		error = computed_write_tracks(style->auto_rows, style->auto_row_count, NULL, out);
		break;
	case COMPUTED_GRID_TEMPLATE_AREAS:
		error = css_grid_areas_serialize(style->areas, out);
		break;
	case COMPUTED_GRID_ROW_START:
		error = css_grid_line_serialize(&style->grid_row, 0, out);
		break;
	case COMPUTED_GRID_ROW_END:
		error = css_grid_line_serialize(&style->grid_row, 1, out);
		break;
	case COMPUTED_GRID_COLUMN_START:
		error = css_grid_line_serialize(&style->grid_column, 0, out);
		break;
	case COMPUTED_GRID_COLUMN_END:
		error = css_grid_line_serialize(&style->grid_column, 1, out);
		break;
	case COMPUTED_GRID_ROW:
		error = css_grid_lines_serialize(&style->grid_row, out);
		break;
	case COMPUTED_GRID_COLUMN:
		error = css_grid_lines_serialize(&style->grid_column, out);
		break;
	case COMPUTED_GRID_AREA:
		error = css_grid_area_serialize(&style->grid_row, &style->grid_column, out);
		break;
	case COMPUTED_TRANSLATE:
		error = computed_write_translate(style, out);
		break;
	case COMPUTED_ROTATE:
		error = computed_write_rotate(style, out);
		break;
	case COMPUTED_SCALE:
		error = computed_write_scale(style, out);
		break;
	case COMPUTED_APPEARANCE:
		/* auto (and the theme's other keywords, which draw as it) and menulist-button only matter for a control itself, not its pseudo-elements. */
		if (computed_pseudo != 0 || style->appearance == CSS_APPEARANCE_NONE || computed_owner == NULL || !computed_control(computed_owner))
			error = computed_ascii("none", out);
		else if (style->appearance == CSS_APPEARANCE_MENULIST_BUTTON)
			error = computed_ascii("menulist-button", out);
		else
			error = computed_ascii("auto", out);
		break;
	case COMPUTED_FIELD_SIZING:
		error = computed_name(computed_field_sizings, 2, style->field_sizing, out);
		break;
	case COMPUTED_ASPECT_RATIO:
		/* The ratio is kept as width over height, so it is written over 1. */
		if (style->aspect_ratio <= 0.0f) {
			error = computed_ascii("auto", out);
			break;
		}
		error = style->aspect_auto ? computed_ascii("auto ", out) : 0;
		if (error == 0)
			error = computed_number(style->aspect_ratio, out);
		if (error == 0)
			error = computed_ascii(" / 1", out);
		break;
	case COMPUTED_CLIP:
		error = computed_clip(style, out);
		break;
	case COMPUTED_CLIP_PATH:
		if (style->clip_url != NULL)
			error = computed_write_url(style->clip_url, out);
		else
			error = computed_shape_outside(style->clip_shape, CSS_SHAPE_BORDER_BOX, out);
		break;
	case COMPUTED_CONTAIN:
		error = computed_contain(style->contain, out);
		break;
	case COMPUTED_CONTAINER_TYPE:
		error = computed_name(computed_container_types, 3, style->container_type, out);
		break;
	case COMPUTED_CONTAINER_NAME:
	case COMPUTED_CONTAINER:
		/* The names, and for the shorthand the type after a slash unless it is normal. */
		if (style->container_name == NULL)
			error = computed_ascii("none", out);
		else
			error = computed_names(style->container_name, out);
		if (error == 0 && property == COMPUTED_CONTAINER && style->container_type != CSS_CONTAINER_NORMAL) {
			error = computed_ascii(" / ", out);
			if (error == 0)
				error = computed_name(computed_container_types, 3, style->container_type, out);
		}
		break;
	case COMPUTED_DOMINANT_BASELINE:
		error = computed_name(computed_baselines, 9, style->dominant_baseline, out);
		break;
	case COMPUTED_FILL_RULE:
		error = computed_name(computed_fill_rules, 2, style->fill_rule, out);
		break;
	case COMPUTED_CLIP_RULE:
		error = computed_name(computed_fill_rules, 2, style->clip_rule, out);
		break;
	case COMPUTED_MASK_TYPE:
		error = computed_name(computed_mask_types, 2, style->mask_type, out);
		break;
	case COMPUTED_OBJECT_FIT:
		error = computed_name(computed_object_fits, 5, style->object_fit, out);
		break;
	case COMPUTED_OVERFLOW_ANCHOR:
		error = computed_name(computed_overflow_anchors, 2, style->overflow_anchor, out);
		break;
	case COMPUTED_BACKFACE_VISIBILITY:
		error = computed_name(computed_backface_visibilities, 2, style->backface_hidden, out);
		break;
	case COMPUTED_TRANSFORM_STYLE:
		error = computed_name(computed_transform_styles, 2, style->transform_3d, out);
		break;
	case COMPUTED_STROKE_LINECAP:
		error = computed_name(computed_linecaps, 3, style->stroke_linecap, out);
		break;
	case COMPUTED_STROKE_LINEJOIN:
		error = computed_name(computed_linejoins, 3, style->stroke_linejoin, out);
		break;
	case COMPUTED_TEXT_ANCHOR:
		error = computed_name(computed_text_anchors, 3, style->text_anchor, out);
		break;
	case COMPUTED_TEXT_DECORATION_THICKNESS:
		/* auto, from-font, or a length (2). */
		if (style->text_decoration_thickness_kind == 2)
			error = computed_length(&style->text_decoration_thickness, out);
		else
			error = computed_ascii(style->text_decoration_thickness_kind == 1 ? "from-font" : "auto", out);
		break;
	case COMPUTED_TEXT_UNDERLINE_OFFSET:
		/* auto, or a length (a percentage kept as it is). */
		error = computed_length(&style->text_underline_offset, out);
		break;
	case COMPUTED_WILL_CHANGE:
		if (style->will_change_names == NULL)
			error = computed_ascii("auto", out);
		else
			error = vm_string_append_units(style->will_change_names, out);
		break;
	default:
		/* transform: the engine has none. */
		error = computed_ascii("none", out);
		break;
	}

	/* Reports the writing. */
	return error;
}

/*
 * Writes an inset (top, right, bottom or left: side 0 to 3): a relatively
 * positioned box's auto one is the opposite one's negation in pixels, as
 * the box moves by it; any other is its computed value.
 */
static int
computed_write_offset(
	const struct css_style *style,
	int side,
	struct wb_units *out)
{
	const struct css_length *length;
	const struct css_length *opposite;
	int error;

	/* The side and the one across from it. */
	length = &style->offset[side];
	opposite = &style->offset[(side + 2) % 4];

	/* A relative box's auto side against a side in pixels. */
	if (style->position == CSS_POSITION_RELATIVE &&
	    length->unit == CSS_UNIT_AUTO &&
	    opposite->unit == CSS_UNIT_PX) {
		error = computed_pixels(-opposite->value, out);
		return error;
	}

	/* A relative box with both auto has not moved. */
	if (style->position == CSS_POSITION_RELATIVE &&
	    length->unit == CSS_UNIT_AUTO &&
	    opposite->unit == CSS_UNIT_AUTO) {
		error = computed_pixels(0.0, out);
		return error;
	}

	/* Succeeded: the computed value. */
	error = computed_length(length, out);
	return error;
}

/*
 * Writes font-family: each family as the style names it, a name with a
 * character other than a letter, a digit or a hyphen, or that would read as
 * a generic family, in double quotes, separated by ", ".
 */
static int
computed_write_font_family(
	const struct css_style *style,
	struct wb_units *out)
{
	const struct vm_string *family;
	size_t index;
	int quoted;
	int error;

	/* Each family. */
	for (index = 0; index < (size_t)style->family_count; index++) {
		family = style->families[index];

		/* The separator before all but the first. */
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}

		/* The name, in quotes when it needs them. */
		quoted = computed_needs_quotes(family);
		if (((style->family_generics >> index) & 1U) == 0 && css_family_generic(family) != NULL)
			quoted = 1;
		if (quoted) {
			error = computed_write_url_quoted(family, out);
		} else {
			error = vm_string_append_units(family, out);
		}

		/* A failed name. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the families are written. */
	return 0;
}

/* Writes anchor names a comma apart (none when there are none). */
static int
computed_anchor_names(
	const struct css_anchor_names *names,
	const char *none,
	struct wb_units *out)
{
	int index;
	int error;

	/* None. */
	if (names == NULL || names->count == 0)
		return computed_ascii(none, out);

	/* Each name. */
	for (index = 0; index < names->count; index++) {
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = css_serialize_ident(names->names[index], out);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Tells whether a property is one scripts may see: the scroll timelines' only while they are known. */
static int
computed_timeline_shown(
	int property)
{
	/* Every other property is. */
	if (property < COMPUTED_ANIMATION_TIMELINE || property > COMPUTED_VIEW_TIMELINE)
		return 1;
	return css_timelines_enabled();
}

/* Writes a longhand of the scroll timelines. */
static int
computed_timeline(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	const struct css_timeline_uses *uses;
	const struct css_timeline_names *names;
	const struct css_timeline_use *use;
	const struct css_range_edge *edge;
	const struct vm_string *const *list;
	const unsigned char *axes;
	struct css_timeline_text texts[2];
	struct wb_units insets[2];
	unsigned count;
	unsigned at;
	int slot;
	int error;

	/* The lists, and how many entries the property's has (0 for the initial value). */
	uses = style->timelines;
	names = style->timeline_names;
	count = 0;
	list = NULL;
	axes = NULL;
	edge = NULL;
	switch (property) {
	case COMPUTED_ANIMATION_TIMELINE:
		count = uses != NULL ? uses->timeline_count : 0U;
		break;
	case COMPUTED_ANIMATION_RANGE_START:
		count = uses != NULL ? uses->start_count : 0U;
		edge = count != 0U ? uses->start : NULL;
		break;
	case COMPUTED_ANIMATION_RANGE_END:
		count = uses != NULL ? uses->end_count : 0U;
		edge = count != 0U ? uses->end : NULL;
		break;
	case COMPUTED_SCROLL_TIMELINE_NAME:
		count = names != NULL ? names->scroll_count : 0U;
		list = count != 0U ? names->scroll : NULL;
		break;
	case COMPUTED_VIEW_TIMELINE_NAME:
		count = names != NULL ? names->view_count : 0U;
		list = count != 0U ? names->view : NULL;
		break;
	case COMPUTED_TIMELINE_SCOPE:
		if (names != NULL && names->scope_all != 0U)
			return computed_ascii("all", out);
		count = names != NULL ? names->scope_count : 0U;
		list = count != 0U ? names->scope : NULL;
		break;
	case COMPUTED_SCROLL_TIMELINE_AXIS:
		count = names != NULL ? names->scroll_axes : 0U;
		axes = count != 0U ? names->scroll_axis : NULL;
		break;
	case COMPUTED_VIEW_TIMELINE_AXIS:
		count = names != NULL ? names->view_axes : 0U;
		axes = count != 0U ? names->view_axis : NULL;
		break;
	default:
		count = names != NULL ? names->insets : 0U;
		break;
	}

	/* The initial value. */
	if (count == 0U) {
		if (property == COMPUTED_ANIMATION_TIMELINE || property == COMPUTED_VIEW_TIMELINE_INSET)
			return computed_ascii("auto", out);
		if (property == COMPUTED_ANIMATION_RANGE_START || property == COMPUTED_ANIMATION_RANGE_END)
			return computed_ascii("normal", out);
		if (property == COMPUTED_SCROLL_TIMELINE_AXIS || property == COMPUTED_VIEW_TIMELINE_AXIS)
			return computed_ascii("block", out);
		return computed_ascii("none", out);
	}

	/* Each entry. */
	wb_units_init(&insets[0]);
	wb_units_init(&insets[1]);
	error = 0;
	for (at = 0; at < count && error == 0; at++) {
		if (at > 0U)
			error = computed_ascii(", ", out);
		if (error != 0)
			break;
		insets[0].length = 0;
		insets[1].length = 0;
		if (property == COMPUTED_ANIMATION_TIMELINE) {
			use = &uses->timelines[at];
			for (slot = 0; slot < 2 && error == 0 && use->kind == CSS_TIMELINE_VIEW; slot++)
				error = computed_length(&use->inset[slot], &insets[slot]);
		} else if (property == COMPUTED_VIEW_TIMELINE_INSET) {
			for (slot = 0; slot < 2 && error == 0; slot++)
				error = computed_length(&names->inset[at][slot], &insets[slot]);
		} else if (edge != NULL && edge[at].name != CSS_RANGE_NORMAL) {
			error = computed_length(&edge[at].offset, &insets[0]);
		}
		if (error != 0)
			break;
		for (slot = 0; slot < 2; slot++) {
			texts[slot].units = insets[slot].data;
			texts[slot].length = insets[slot].length;
		}
		if (property == COMPUTED_ANIMATION_TIMELINE) {
			use = &uses->timelines[at];
			error = css_timeline_write_use(use->kind, use->scroller, use->axis, use->name, texts, out);
		} else if (property == COMPUTED_VIEW_TIMELINE_INSET) {
			error = css_timeline_write_inset(texts, out);
		} else if (edge != NULL) {
			error = css_timeline_write_edge(edge[at].name, &texts[0], property == COMPUTED_ANIMATION_RANGE_START, out);
		} else if (axes != NULL) {
			error = css_timeline_write_axis(axes[at], out);
		} else {
			error = computed_timeline_name(list[at], out);
		}
	}
	wb_units_release(&insets[0]);
	wb_units_release(&insets[1]);
	return error;
}

/* Writes a timeline's name, none for no name. */
static int
computed_timeline_name(
	const struct vm_string *name,
	struct wb_units *out)
{
	/* none or the identifier. */
	if (name == NULL)
		return computed_ascii("none", out);
	return css_serialize_ident(name, out);
}

/* Writes a shorthand of the scroll timelines from its longhands' values; empty when they cannot be one value. */
static int
computed_timeline_shorthand(
	struct vm_heap *heap,
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	static const int scroll[] = { COMPUTED_SCROLL_TIMELINE_NAME, COMPUTED_SCROLL_TIMELINE_AXIS };
	static const int view[] = { COMPUTED_VIEW_TIMELINE_NAME, COMPUTED_VIEW_TIMELINE_AXIS, COMPUTED_VIEW_TIMELINE_INSET };
	static const int range[] = { COMPUTED_ANIMATION_RANGE_START, COMPUTED_ANIMATION_RANGE_END };
	const int *longhands;
	const char *name;
	struct css_timeline_text texts[3];
	struct wb_units values[3];
	unsigned count;
	unsigned at;
	int found;
	int error;

	/* The longhands of the shorthand. */
	longhands = range;
	name = "animation-range";
	count = 2U;
	if (property == COMPUTED_SCROLL_TIMELINE) {
		longhands = scroll;
		name = "scroll-timeline";
	} else if (property == COMPUTED_VIEW_TIMELINE) {
		longhands = view;
		name = "view-timeline";
		count = 3U;
	}

	/* Their values. */
	error = 0;
	for (at = 0; at < 3U; at++)
		wb_units_init(&values[at]);
	for (at = 0; at < count && error == 0; at++) {
		error = computed_timeline(style, longhands[at], &values[at]);
		texts[at].units = values[at].data;
		texts[at].length = values[at].length;
	}

	/* Put together. */
	found = 0;
	if (error == 0)
		error = css_timeline_join(heap, name, texts, count, out, &found);
	for (at = 0; at < 3U; at++)
		wb_units_release(&values[at]);
	return error;
}

/*
 * Finds the names of a line of an explicit grid whose automatic repeat
 * was put in repeats times: the template's own names, with the repeat's
 * first and last lines' own names meeting at each line between two
 * repetitions.
 */
static void
computed_line_names(
	const struct css_name_lines *names,
	const struct css_track_repeat *repeat,
	int repeats,
	int line,
	struct css_line_names *out)
{
	int at;
	int length;
	int offset;

	/* Without a repeat the template's line is the line. */
	out->count = 0;
	at = repeat->at;
	length = repeat->length;
	if (length <= 0 || repeats <= 1) {
		computed_names_add(out, css_name_line(names, line), 0, CSS_LINE_NAMES);
		return;
	}

	/* Before the repeat, at its first line, and after it. */
	if (line <= at) {
		computed_names_add(out, css_name_line(names, line), 0, CSS_LINE_NAMES);
		return;
	}
	offset = line - at;
	if (offset >= repeats * length) {
		line -= (repeats - 1) * length;
		computed_names_add(out, css_name_line(names, line), 0, CSS_LINE_NAMES);
		return;
	}

	/* Between two repetitions: the last line's own names, then the first line's own ones. */
	if (offset % length == 0) {
		computed_names_add(out, css_name_line(names, at + length), 0, repeat->name_end);
		computed_names_add(out, css_name_line(names, at), repeat->name_prefix, CSS_LINE_NAMES);
		return;
	}

	/* A line inside a repetition. */
	line = at + offset % length;
	computed_names_add(out, css_name_line(names, line), 0, CSS_LINE_NAMES);
}

/* Adds the names first to end of a line to a list (as many as it holds). */
static void
computed_names_add(
	struct css_line_names *out,
	const struct css_line_names *from,
	int first,
	int end)
{
	int index;

	/* A line with no name adds none. */
	if (from == NULL)
		return;

	/* Each name in turn. */
	if (end > from->count)
		end = from->count;
	for (index = first; index < end && out->count < CSS_LINE_NAMES; index++)
		out->names[out->count++] = from->names[index];
}

/* Writes computed track breadths when actual used tracks are not requested or available. */
static int
computed_write_tracks(
	const struct css_track *tracks,
	int count,
	const struct css_name_lines *names,
	struct wb_units *out)
{
	const struct css_track *track;
	const struct css_line_names *line_names;
	int index;
	int bounded;
	int error;

	/* An absent explicit track list has the computed value none. */
	if (count == 0) {
		error = computed_ascii("none", out);
		if (error != 0)
			return error;

		/* Succeeded: the empty template is serialized. */
		return 0;
	}

	/* Separates every computed track without dropping its intrinsic bounds. */
	for (index = 0; index < count; index++) {
		/* Resolves the current scalar track before appending its separator. */
		track = &tracks[index];
		if (index > 0) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}

		/* The names of the line before the track. */
		line_names = css_name_line(names, index);
		if (line_names != NULL) {
			error = css_line_names_serialize(line_names, out);
			if (error != 0)
				return error;
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}

		/* Explicit bounds retain minmax except for the canonical auto-minimum flex breadth. */
		bounded = 0;
		if (track->minimum_rule != CSS_TRACK_MINIMUM_NONE)
			bounded = 1;

		/* An ordinary flexible breadth already implies the same automatic minimum. */
		if (track->minimum_rule == CSS_TRACK_MINIMUM_AUTO && track->kind == CSS_TRACK_FR)
			bounded = 0;

		/* Opens the explicit function only when its lower breadth must be serialized. */
		if (bounded) {
			error = computed_ascii("minmax(", out);
			if (error != 0)
				return error;

			/* Writes the accepted minimum independently of its maximum. */
			error = computed_track_minimum(track, out);
			if (error != 0)
				return error;

			/* Separates the complete lower breadth from the upper breadth. */
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}

		/* Writes either the plain breadth or the maximum of minmax. */
		error = computed_track_breadth(track, out);
		if (error != 0)
			return error;

		/* Closes only the explicit function that this track opened. */
		if (bounded) {
			error = computed_ascii(")", out);
			if (error != 0)
				return error;
		}
	}

	/* The names of the line after the last track. */
	line_names = css_name_line(names, count);
	if (line_names != NULL) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		error = css_line_names_serialize(line_names, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: all computed track functions and keywords are complete. */
	return 0;
}

/* Writes the lower bound whose explicit minmax rule survived the cascade. */
static int
computed_track_minimum(
	const struct css_track *track,
	struct wb_units *out)
{
	const char *keyword;
	int error;

	/* Length minima retain percentages and calculated offsets in their computed form. */
	if (track->minimum_rule == CSS_TRACK_MINIMUM_LENGTH) {
		error = computed_length(&track->minimum, out);
		if (error != 0)
			return error;

		/* Succeeded: the computed lower length is complete. */
		return 0;
	}

	/* Selects the distinct accepted intrinsic minimum without consulting layout. */
	keyword = "auto";
	if (track->minimum_rule == CSS_TRACK_MINIMUM_MIN_CONTENT) {
		keyword = "min-content";
	} else if (track->minimum_rule == CSS_TRACK_MINIMUM_MAX_CONTENT) {
		keyword = "max-content";
	}

	/* Appends the complete minimum keyword. */
	error = computed_ascii(keyword, out);
	if (error != 0)
		return error;

	/* Succeeded: the intrinsic lower breadth is complete. */
	return 0;
}

/* Writes a plain track size or the independent upper breadth of minmax. */
static int
computed_track_breadth(
	const struct css_track *track,
	struct wb_units *out)
{
	const struct css_length *length;
	const char *keyword;
	int error;

	/* Fit-content retains its resolved limit without substituting a native used track size. */
	if (track->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT) {
		error = computed_ascii("fit-content(", out);
		if (error != 0)
			return error;

		/* Appends the computed length-percentage inside the function. */
		error = computed_length(&track->size, out);
		if (error != 0)
			return error;

		/* Completes the fit-content function after its bound. */
		error = computed_ascii(")", out);
		if (error != 0)
			return error;

		/* Succeeded: the complete computed fit bound is written. */
		return 0;
	}

	/* Flexible breadths retain their original factor and fr unit. */
	if (track->kind == CSS_TRACK_FR) {
		error = computed_number(track->fr, out);
		if (error != 0)
			return error;

		/* Completes the flexible dimension after its number. */
		error = computed_ascii("fr", out);
		if (error != 0)
			return error;

		/* Succeeded: the flexible breadth is complete. */
		return 0;
	}

	/* Fixed breadths retain the cascade's ordinary length serialization. */
	if (track->kind == CSS_TRACK_LENGTH) {
		/* Explicit length minima preserve the independent computed maximum. */
		length = &track->size;
		if (track->minimum_rule == CSS_TRACK_MINIMUM_LENGTH)
			length = &track->computed_maximum;

		/* Serializes the computed upper bound without substituting its used floor. */
		error = computed_length(length, out);
		if (error != 0)
			return error;

		/* Succeeded: the computed fixed breadth is complete. */
		return 0;
	}

	/* Selects the retained intrinsic maximum instead of collapsing it to auto. */
	keyword = "auto";
	if (track->maximum_rule == CSS_TRACK_MAXIMUM_MIN_CONTENT) {
		keyword = "min-content";
	} else if (track->maximum_rule == CSS_TRACK_MAXIMUM_MAX_CONTENT) {
		keyword = "max-content";
	}

	/* Appends the complete intrinsic maximum keyword. */
	error = computed_ascii(keyword, out);
	if (error != 0)
		return error;

	/* Succeeded: the intrinsic upper breadth is complete. */
	return 0;
}

/* The computed overflow of an axis: visible becomes auto when the other axis scrolls or hides. */
static int
computed_overflow_axis(
	int own,
	int other)
{
	int other_open;

	/* The other axis shows everything (visible or clip). */
	other_open = other == CSS_OVERFLOW_VISIBLE || other == CSS_OVERFLOW_CLIP;
	if (own == CSS_OVERFLOW_VISIBLE && !other_open)
		return CSS_OVERFLOW_AUTO;
	return own;
}

/*
 * Maps a flow-relative property (margin-inline-start and the like) to the
 * physical property it stands for in the style's writing mode and direction.
 */
static int
computed_logical_property(
	const struct css_style *style,
	int property)
{
	static const int bases[8] = {
		COMPUTED_MARGIN_TOP, COMPUTED_PADDING_TOP, COMPUTED_TOP,
		COMPUTED_BORDER_TOP_WIDTH, COMPUTED_BORDER_TOP_STYLE, COMPUTED_BORDER_TOP_COLOR,
		COMPUTED_SCROLL_MARGIN_TOP, COMPUTED_SCROLL_PADDING_TOP
	};
	int index;
	int family;
	int part;
	int axis_block;
	int end;
	int side;
	int vertical;
	int reversed;

	/* Which family, and which of its four sides. */
	index = property - COMPUTED_LOGICAL_FIRST;
	family = index / 4;
	part = index % 4;
	axis_block = part >= 2;
	end = part % 2;
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;

	/* The block axis runs top to bottom, or from the right (vertical-rl) or the left (vertical-lr). */
	if (axis_block) {
		if (!vertical)
			side = end ? 2 : 0;
		else if (style->writing_mode == CSS_WRITING_VERTICAL_RL)
			side = end ? 3 : 1;
		else
			side = end ? 1 : 3;
		return bases[family] + side;
	}

	/* The inline axis runs left to right (right to left for rtl), or top to bottom (bottom to top for sideways-lr). */
	reversed = style->direction == CSS_DIRECTION_RTL;
	if (vertical && style->writing_sideways == 1)
		reversed = !reversed;
	if (reversed)
		end = !end;
	if (!vertical)
		side = end ? 1 : 3;
	else
		side = end ? 2 : 0;
	return bases[family] + side;
}

/* Writes overflow: one keyword when the two axes agree, otherwise both. */
static int
computed_write_overflow(
	const struct css_style *style,
	struct wb_units *out)
{
	int across;
	int down;
	int error;

	/* The horizontal axis's. */
	across = computed_overflow_axis(style->overflow_x, style->overflow_y);
	down = computed_overflow_axis(style->overflow_y, style->overflow_x);
	error = computed_name(computed_overflows, 5, across, out);
	if (error != 0)
		return error;

	/* The same on both is one keyword. */
	if (down == across)
		return 0;

	/* Succeeded: the vertical axis's after a space. */
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	error = computed_name(computed_overflows, 5, down, out);
	return error;
}

/* Writes the images a cursor value names before its keyword: each url with its hotspot, and a comma. */
static int
computed_cursor_images(
	const struct css_cursor_images *images,
	struct wb_units *out)
{
	size_t index;
	int error;

	/* Most cursors name none. */
	if (images == NULL)
		return 0;
	for (index = 0; index < images->count; index++) {
		error = computed_write_url(images->urls[index], out);
		if (error == 0 && images->has_hotspot[index]) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_number((double)images->x[index], out);
			if (error == 0)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_number((double)images->y[index], out);
		}
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the list before the keyword is written. */
	return 0;
}

/* Writes background-image: the image of each layer, a gradient, the URL in quotes, or none, with ", " between them. */
static int
computed_background_image(
	const struct css_style *style,
	struct wb_units *out)
{
	struct css_background_layer layer;
	int layers;
	int index;
	int error;

	/* Each layer, in order. */
	layers = css_background_layer_count(style);
	for (index = 0; index < layers; index++) {
		css_background_layer(style, index, &layer);
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = computed_background_picture(&layer, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: every layer is written. */
	return 0;
}

/* Writes one layer's image: an image-set(), a gradient, the URL in quotes, or none. */
static int
computed_background_picture(
	const struct css_background_layer *layer,
	struct wb_units *out)
{
	if (layer->image_set != NULL)
		return computed_write_image_set(layer->image_set, out);
	if (layer->gradient != NULL)
		return computed_gradient(layer->gradient, out);
	if (layer->image == NULL)
		return computed_ascii("none", out);
	return computed_write_url(layer->image, out);
}

/* Writes a background longhand (or background-position) that has an entry for each layer, with ", " between them. */
static int
computed_background_list(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	struct css_background_layer layer;
	int layers;
	int index;
	int error;

	/* Each layer's entry, the lists cycled to the image list's length. */
	layers = css_background_layer_count(style);
	for (index = 0; index < layers; index++) {
		css_background_layer(style, index, &layer);
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}

		/* The shorthand's color is the last layer's. */
		if (property == COMPUTED_BACKGROUND && index == layers - 1) {
			error = computed_slot_color(style, CSS_COLOR_SLOT_BACKGROUND, style->background_color,
			    (style->current_colors & (1U << 4)) != 0U, out);
			if (error == 0)
				error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
		error = computed_background_entry(&layer, property, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: every layer is written. */
	return 0;
}

/* Writes one layer's entry of a background longhand (or background-position). */
static int
computed_background_entry(
	const struct css_background_layer *layer,
	int property,
	struct wb_units *out)
{
	static const int parts[] = {
		COMPUTED_BACKGROUND_REPEAT, COMPUTED_BACKGROUND_ATTACHMENT, COMPUTED_BACKGROUND_POSITION, COMPUTED_BACKGROUND_SIZE,
		COMPUTED_BACKGROUND_ORIGIN, COMPUTED_BACKGROUND_CLIP
	};
	size_t index;
	int error;

	/* The shorthand's layer: its image and then the entry of each longhand, the size after a slash. */
	if (property == COMPUTED_BACKGROUND) {
		error = computed_background_picture(layer, out);
		for (index = 0; error == 0 && index < sizeof(parts) / sizeof(parts[0]); index++) {
			error = computed_ascii(parts[index] == COMPUTED_BACKGROUND_SIZE ? " / " : " ", out);
			if (error == 0)
				error = computed_background_entry(layer, parts[index], out);
		}
		return error;
	}

	/* The keywords. */
	if (property == COMPUTED_BACKGROUND_REPEAT) {
		static const char *const repeat_axes[4] = { "repeat", "space", "round", "no-repeat" };
		int across;
		int down;

		across = CSS_REPEAT_AXES_X(layer->repeat_axes);
		down = CSS_REPEAT_AXES_Y(layer->repeat_axes);
		if (across == CSS_REPEAT_AXIS_REPEAT && down == CSS_REPEAT_AXIS_NO_REPEAT)
			return computed_ascii("repeat-x", out);
		if (across == CSS_REPEAT_AXIS_NO_REPEAT && down == CSS_REPEAT_AXIS_REPEAT)
			return computed_ascii("repeat-y", out);
		if (across == down)
			return computed_ascii(repeat_axes[across], out);
		error = computed_ascii(repeat_axes[across], out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_ascii(repeat_axes[down], out);
		return error;
	}
	if (property == COMPUTED_BACKGROUND_ATTACHMENT)
		return computed_name(computed_attachments, 3, layer->attachment, out);
	if (property == COMPUTED_BACKGROUND_ORIGIN)
		return computed_name(computed_origins, 3, layer->origin, out);
	if (property == COMPUTED_BACKGROUND_CLIP)
		return computed_name(computed_clips, 4, layer->clip, out);

	/* One axis of the position, or both after a space. */
	if (property == COMPUTED_BACKGROUND_POSITION_X)
		return computed_length(&layer->position[0], out);
	if (property == COMPUTED_BACKGROUND_POSITION_Y)
		return computed_length(&layer->position[1], out);
	if (property == COMPUTED_BACKGROUND_POSITION) {
		error = computed_length(&layer->position[0], out);
		if (error != 0)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		return computed_length(&layer->position[1], out);
	}

	/* The size: contain, cover, auto for both axes auto, or the width and the height. */
	if (layer->size_keyword == CSS_BACKGROUND_SIZE_CONTAIN)
		return computed_ascii("contain", out);
	if (layer->size_keyword == CSS_BACKGROUND_SIZE_COVER)
		return computed_ascii("cover", out);
	if (layer->size[0].unit == CSS_UNIT_AUTO && layer->size[1].unit == CSS_UNIT_AUTO)
		return computed_ascii("auto", out);
	error = computed_length(&layer->size[0], out);
	if (error != 0)
		return error;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_length(&layer->size[1], out);
}

/* Writes a mask longhand that has an entry for each layer, with ", " between them. */
static int
computed_mask_list(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	struct css_mask_layer layer;
	int layers;
	int index;
	int error;

	/* Each layer's entry, the lists cycled to the image list's length. */
	layers = css_mask_layer_count(style);
	for (index = 0; index < layers; index++) {
		css_mask_layer(style, index, &layer);
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		if (property == COMPUTED_MASK) {
			int pos_def;
			int size_def;

			error = computed_mask_entry(&layer, COMPUTED_MASK_IMAGE, out);
			pos_def = layer.base.position[0].unit == CSS_UNIT_PERCENT && layer.base.position[0].value == 0.0f &&
			    layer.base.position[0].offset == 0.0f &&
			    layer.base.position[1].unit == CSS_UNIT_PERCENT && layer.base.position[1].value == 0.0f &&
			    layer.base.position[1].offset == 0.0f;
			size_def = layer.base.size_keyword == CSS_BACKGROUND_SIZE_LENGTHS &&
			    layer.base.size[0].unit == CSS_UNIT_AUTO && layer.base.size[1].unit == CSS_UNIT_AUTO;
			if (error == 0 && (!pos_def || !size_def)) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_mask_entry(&layer, COMPUTED_MASK_POSITION, out);
				if (error == 0 && !size_def) {
					error = computed_ascii(" / ", out);
					if (error == 0)
						error = computed_mask_entry(&layer, COMPUTED_MASK_SIZE, out);
				}
			}
			if (error == 0 && layer.base.repeat_axes != CSS_REPEAT_AXES(CSS_REPEAT_AXIS_REPEAT, CSS_REPEAT_AXIS_REPEAT)) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_mask_entry(&layer, COMPUTED_MASK_REPEAT, out);
			}
			if (error == 0 && (layer.origin != 0 || layer.clip != 0)) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_mask_entry(&layer, COMPUTED_MASK_ORIGIN, out);
				if (error == 0 && layer.origin != layer.clip) {
					error = computed_ascii(" ", out);
					if (error == 0)
						error = computed_mask_entry(&layer, COMPUTED_MASK_CLIP, out);
				}
			}
			if (error == 0 && layer.composite != 0) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_mask_entry(&layer, COMPUTED_MASK_COMPOSITE, out);
			}
			if (error == 0 && layer.mode != 0) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_mask_entry(&layer, COMPUTED_MASK_MODE, out);
			}
		} else {
			error = computed_mask_entry(&layer, property, out);
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: every layer is written. */
	return 0;
}

/* Writes one layer's entry of a mask longhand, as the background's longhand of a layer is written for those it shares. */
static int
computed_mask_entry(
	const struct css_mask_layer *layer,
	int property,
	struct wb_units *out)
{
	int background;

	/* The image: an image-set(), a gradient, the URL in quotes, or none. */
	if (property == COMPUTED_MASK_IMAGE) {
		if (layer->base.image_set != NULL)
			return computed_write_image_set(layer->base.image_set, out);
		if (layer->base.gradient != NULL)
			return computed_gradient(layer->base.gradient, out);
		if (layer->base.image != NULL)
			return computed_write_url(layer->base.image, out);
		return computed_ascii("none", out);
	}

	/* The keywords of the mask's own. */
	if (property == COMPUTED_MASK_ORIGIN)
		return computed_name(computed_mask_boxes, 4, layer->origin, out);
	if (property == COMPUTED_MASK_CLIP)
		return computed_name(computed_mask_boxes, 4, layer->clip, out);
	if (property == COMPUTED_MASK_COMPOSITE)
		return computed_name(computed_mask_composites, 4, layer->composite, out);
	if (property == COMPUTED_MASK_MODE)
		return computed_name(computed_mask_modes, 3, layer->mode, out);

	/* The background's longhand that writes the same field. */
	if (property == COMPUTED_MASK_REPEAT)
		background = COMPUTED_BACKGROUND_REPEAT;
	else if (property == COMPUTED_MASK_POSITION_X)
		background = COMPUTED_BACKGROUND_POSITION_X;
	else if (property == COMPUTED_MASK_POSITION_Y)
		background = COMPUTED_BACKGROUND_POSITION_Y;
	else if (property == COMPUTED_MASK_POSITION)
		background = COMPUTED_BACKGROUND_POSITION;
	else
		background = COMPUTED_BACKGROUND_SIZE;
	return computed_background_entry(&layer->base, background, out);
}

/*
 * Writes shape-outside or clip-path: none, a reference box, a gradient, or a basic shape with the components that
 * stand for the defaults left out (the closest-side radii, a center not written, the box omitted names, corners of no radius).
 */
static int
computed_shape_outside(
	const struct css_shape *shape,
	int omitted,
	struct wb_units *out)
{
	int error;

	/* None, a box alone, or a gradient. */
	if (shape == NULL)
		return computed_ascii("none", out);
	if (shape->kind == CSS_SHAPE_BOX)
		return computed_name(computed_shape_boxes, 7, shape->box, out);
	if (shape->kind == CSS_SHAPE_GRADIENT) {
		if (shape->gradient == NULL)
			return computed_ascii("none", out);
		return computed_gradient(shape->gradient, out);
	}

	/* The basic shape. */
	if (shape->kind == CSS_SHAPE_CIRCLE || shape->kind == CSS_SHAPE_ELLIPSE) {
		error = computed_shape_circle(shape, out);
	} else if (shape->kind == CSS_SHAPE_INSET) {
		error = computed_shape_inset(shape, out);
	} else if (shape->kind == CSS_SHAPE_PATH) {
		error = computed_shape_path(shape, out);
	} else {
		error = computed_shape_polygon(shape, out);
	}
	if (error != 0)
		return error;

	/* The reference box after it, unless it is the property's default (omitted). */
	if (shape->box == omitted)
		return 0;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	return computed_name(computed_shape_boxes, 7, shape->box, out);
}

/* Writes offset-rotate: auto with its angle (reverse is written as auto 180deg), or the angle alone, as Chromium writes it. */
static int
computed_offset_rotate(
	const struct css_style *style,
	struct wb_units *out)
{
	int error;

	error = style->offset_rotate_fixed ? 0 : computed_ascii("auto ", out);
	if (error == 0)
		error = computed_number(style->offset_rotate, out);
	if (error == 0)
		error = computed_ascii("deg", out);
	return error;
}

/*
 * Writes offset-path: none, or the path with its data absolute, the ray with its angle in degrees and its start as a position, a
 * basic shape as a clip-path writes it, a reference or a box, and then the reference box when it is not border-box.
 */
static int
computed_offset_path(
	const struct css_offset_path *path,
	struct wb_units *out)
{
	static const char *const sizes[] = {
		"closest-side", "closest-corner", "farthest-side", "farthest-corner", "sides",
	};
	static const char *const boxes[] = {
		"", "border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box",
	};
	int error;

	if (path == NULL)
		return computed_ascii("none", out);
	switch (path->kind) {
	case CSS_OFFSET_BOX:
		return computed_ascii(boxes[path->box], out);
	case CSS_OFFSET_PATH_DATA:
		error = computed_ascii("path(\"", out);
		if (error == 0)
			error = css_offset_path_data_write(path->data, 1, out);
		if (error == 0)
			error = computed_ascii("\")", out);
		break;
	case CSS_OFFSET_RAY:
		error = computed_ascii("ray(", out);
		if (error == 0)
			error = computed_number(path->angle, out);
		if (error == 0)
			error = computed_ascii("deg", out);
		if (error == 0 && path->size != CSS_RAY_CLOSEST_SIDE) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_ascii(sizes[path->size], out);
		}
		if (error == 0 && path->contain)
			error = computed_ascii(" contain", out);
		if (error == 0 && path->at_given) {
			error = computed_ascii(" at ", out);
			if (error == 0)
				error = computed_write_pair(path->at, out);
		}
		if (error == 0)
			error = computed_ascii(")", out);
		break;
	case CSS_OFFSET_SHAPE:
		error = path->shape == NULL ? computed_ascii("none", out) : computed_shape_outside(path->shape, path->shape->box, out);
		break;
	case CSS_OFFSET_URL:
		error = computed_write_url(path->url, out);
		break;
	default:
		return computed_ascii("none", out);
	}
	if (error == 0 && path->box > 1) {
		error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_ascii(boxes[path->box], out);
	}
	return error;
}

/* Writes contain: none, strict, content, or its keywords in the order size (or inline-size), layout, style, paint. */
static int
computed_contain(
	unsigned contain,
	struct wb_units *out)
{
	static const struct {
		unsigned bit;
		const char *name;
	} words[] = { { 1U, "size" }, { 16U, "inline-size" }, { 2U, "layout" }, { 8U, "style" }, { 4U, "paint" } };
	size_t index;
	int written;
	int error;

	if (contain == 0U)
		return computed_ascii("none", out);
	if (contain == 15U)
		return computed_ascii("strict", out);
	if (contain == 14U)
		return computed_ascii("content", out);
	written = 0;
	for (index = 0; index < sizeof(words) / sizeof(words[0]); index++) {
		/* size covers inline-size. */
		if ((contain & words[index].bit) == 0U || (words[index].bit == 16U && (contain & 1U) != 0U))
			continue;
		error = computed_ascii(written ? " " : "", out);
		if (error == 0)
			error = computed_ascii(words[index].name, out);
		if (error != 0)
			return error;
		written = 1;
	}
	return 0;
}

/* Whether an element is one a theme draws when its appearance is auto: a form control (not a hidden or a file input), a meter or a progress bar. */
static int
computed_control(
	const struct dom_element *element)
{
	int type;

	/* An input is one but for the types whose look the user agent's sheet takes away. */
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_INPUT) {
		type = dom_input_type(element);
		return type != DOM_INPUT_HIDDEN && type != DOM_INPUT_FILE;
	}

	/* The other controls the theme draws. */
	return element->tag == DOM_TAG_BUTTON || element->tag == DOM_TAG_SELECT ||
	    element->tag == DOM_TAG_TEXTAREA || element->tag == DOM_TAG_METER || element->tag == DOM_TAG_PROGRESS;
}

/* Writes clip: auto, or rect() with its four edges (an auto edge as auto) and ", " between them. */
static int
computed_clip(
	const struct css_style *style,
	struct wb_units *out)
{
	int side;
	int error;

	if (!style->clip_rect)
		return computed_ascii("auto", out);
	error = computed_ascii("rect(", out);
	for (side = 0; side < 4 && error == 0; side++) {
		if (side > 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_length(&style->clip_edges[side], out);
	}
	if (error != 0)
		return error;
	return computed_ascii(")", out);
}

/* Writes polygon(): the vertices, x and y, with ", " between them. */
static int
computed_shape_polygon(
	const struct css_shape *shape,
	struct wb_units *out)
{
	unsigned index;
	int error;

	/* path() keeps its SVG path string for serialization while using polygon bounds for layout/paint. */
	if (shape->path_data != NULL) {
		error = computed_ascii(shape->evenodd ? "path(evenodd, \"" : "path(\"", out);
		if (error == 0)
			error = css_offset_path_data_write(shape->path_data, 1, out);
		if (error == 0)
			error = computed_ascii("\")", out);
		return error;
	}

	/* Each vertex, preceded by fill-rule and/or non-zero round <length>. */
	error = computed_ascii("polygon(", out);
	if (error != 0)
		return error;
	if (shape->evenodd) {
		error = computed_ascii("evenodd", out);
		if (error != 0)
			return error;
	}
	if (shape->rounded) {
		if (shape->evenodd) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
		error = computed_ascii("round ", out);
		if (error == 0)
			error = computed_length(&shape->round[0][0], out);
		if (error != 0)
			return error;
	}
	if (shape->evenodd || shape->rounded) {
		error = computed_ascii(", ", out);
		if (error != 0)
			return error;
	}
	for (index = 0; index < shape->point_count; index++) {
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = computed_length(&shape->points[index][0], out);
		if (error != 0)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		error = computed_length(&shape->points[index][1], out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the function is closed. */
	return computed_ascii(")", out);
}

/*
 * Writes shape(): the fill rule when it is evenodd, "from" and the start, then the commands.  A control point names what
 * it is from unless that is the default of its command ("origin" after "to", "start" after "by"); an arc's rotation
 * is in degrees and left out when it is zero.
 */
static int
computed_shape_path(
	const struct css_shape *shape,
	struct wb_units *out)
{
	static const char *const names[] = {
		"", "move", "line", "hline", "vline", "curve", "smooth", "arc", "close"
	};
	static const char *const anchors[] = {
		"", "start", "end", "origin"
	};
	const struct css_shape_command *command;
	unsigned index;
	unsigned control;
	int standard;
	int error;

	/* The start. */
	error = computed_ascii("shape(", out);
	if (error == 0 && shape->evenodd)
		error = computed_ascii("evenodd ", out);
	if (error == 0)
		error = computed_ascii("from ", out);
	if (error == 0)
		error = computed_write_pair(shape->from, out);

	/* Each command after a comma. */
	for (index = 0; error == 0 && index < shape->command_count; index++) {
		command = &shape->commands[index];
		error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_ascii(names[command->kind], out);
		if (error != 0 || command->kind == CSS_SHAPE_CLOSE)
			continue;

		/* "to" or "by", then the end point (one length for hline and vline). */
		error = computed_ascii(command->by ? " by " : " to ", out);
		if (error == 0 && (command->kind == CSS_SHAPE_HLINE || command->kind == CSS_SHAPE_VLINE))
			error = computed_length(&command->point[0], out);
		else if (error == 0)
			error = computed_write_pair(command->point, out);

		/* The control points of a curve or a smooth, after "with", apart by slashes. */
		if (error == 0 && command->controls > 0U)
			error = computed_ascii(" with ", out);
		standard = command->by ? CSS_SHAPE_FROM_START : CSS_SHAPE_FROM_ORIGIN;
		for (control = 0; error == 0 && control < command->controls; control++) {
			if (control > 0U)
				error = computed_ascii(" / ", out);
			if (error == 0)
				error = computed_write_pair(command->control[control], out);
			if (error == 0 && command->anchor[control] != standard) {
				error = computed_ascii(" from ", out);
				if (error == 0)
					error = computed_ascii(anchors[command->anchor[control]], out);
			}
		}

		/* An arc: the radii, then the direction, the size and the rotation when they are not the defaults. */
		if (error == 0 && command->kind == CSS_SHAPE_ARC) {
			error = computed_ascii(" of ", out);
			if (error == 0)
				error = computed_length(&command->radius[0], out);
			if (error == 0 && command->radii == 2U) {
				error = computed_ascii(" ", out);
				if (error == 0)
					error = computed_length(&command->radius[1], out);
			}
			if (error == 0 && command->sweep)
				error = computed_ascii(" cw", out);
			if (error == 0 && command->large)
				error = computed_ascii(" large", out);
			if (error == 0 && command->rotate != 0.0f) {
				error = computed_ascii(" rotate ", out);
				if (error == 0)
					error = computed_number(command->rotate, out);
				if (error == 0)
					error = computed_ascii("deg", out);
			}
		}
	}

	/* The function is closed. */
	if (error == 0)
		error = computed_ascii(")", out);
	return error;
}

/* Writes circle() or ellipse(): the radii unless both are closest-side, then "at" and the center when the value wrote one. */
static int
computed_shape_circle(
	const struct css_shape *shape,
	struct wb_units *out)
{
	struct css_length center[2];
	int radii;
	int error;

	/* The function's name. */
	if (shape->kind == CSS_SHAPE_CIRCLE)
		error = computed_ascii("circle(", out);
	else
		error = computed_ascii("ellipse(", out);
	if (error != 0)
		return error;

	/* The radii when either is not closest-side: a circle's one, an ellipse's two. */
	radii = 0;
	if (shape->radius_keyword[0] != CSS_SHAPE_CLOSEST)
		radii = 1;
	if (shape->kind == CSS_SHAPE_ELLIPSE && shape->radius_keyword[1] != CSS_SHAPE_CLOSEST)
		radii = 1;
	if (radii) {
		error = computed_shape_radius(shape, 0, out);
		if (error != 0)
			return error;
	}
	if (radii && shape->kind == CSS_SHAPE_ELLIPSE) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		error = computed_shape_radius(shape, 1, out);
		if (error != 0)
			return error;
	}

	/* "at" and the center, as offsets from the left and the top, after a space when a radius came before it. */
	if (shape->at_given) {
		computed_shape_center(shape, 0, &center[0]);
		computed_shape_center(shape, 1, &center[1]);
		if (radii) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
		error = computed_ascii("at ", out);
		if (error != 0)
			return error;
		error = computed_length(&center[0], out);
		if (error != 0)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		error = computed_length(&center[1], out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the function is closed. */
	return computed_ascii(")", out);
}

/* Writes one radius of circle() or ellipse(): closest-side, farthest-side or its length. */
static int
computed_shape_radius(
	const struct css_shape *shape,
	int axis,
	struct wb_units *out)
{
	if (shape->radius_keyword[axis] == CSS_SHAPE_CLOSEST)
		return computed_ascii("closest-side", out);
	if (shape->radius_keyword[axis] == CSS_SHAPE_FARTHEST)
		return computed_ascii("farthest-side", out);
	return computed_length(&shape->radius[axis], out);
}

/* Gives one coordinate of a circle's or an ellipse's center from the start side: an offset from the end side is turned around. */
static void
computed_shape_center(
	const struct css_shape *shape,
	int axis,
	struct css_length *center)
{
	const struct css_length *at;

	/* From the start side, as it is. */
	at = &shape->at[axis];
	*center = *at;
	if (!shape->at_end[axis])
		return;

	/* From the end side: 100% less the offset. */
	center->unit = CSS_UNIT_PERCENT;
	if (at->unit == CSS_UNIT_PERCENT) {
		center->value = 100.0f - at->value;
		center->offset = -at->offset;
	} else {
		center->value = 100.0f;
		center->offset = -at->value;
	}
}

/* Writes inset(): the sides as few as say them, then "round" and the corner radii unless every one is zero. */
static int
computed_shape_inset(
	const struct css_shape *shape,
	struct wb_units *out)
{
	const struct css_length *across[4];
	const struct css_length *down[4];
	const struct css_length *sides[4];
	int different;
	int rounded;
	int same;
	int index;
	int error;

	/* The sides: top, right, bottom, left. */
	for (index = 0; index < 4; index++)
		sides[index] = &shape->inset[index];
	error = computed_ascii("inset(", out);
	if (error != 0)
		return error;
	error = computed_write_sides(sides, out);
	if (error != 0)
		return error;

	/* The corners' radii, horizontal and vertical, and whether any is not zero or the two lists differ. */
	rounded = 0;
	different = 0;
	for (index = 0; index < 4; index++) {
		across[index] = &shape->round[index][0];
		down[index] = &shape->round[index][1];
		if (across[index]->value != 0.0f || across[index]->offset != 0.0f)
			rounded = 1;
		if (down[index]->value != 0.0f || down[index]->offset != 0.0f)
			rounded = 1;
		same = computed_length_same(across[index], down[index]);
		if (!same)
			different = 1;
	}
	if (shape->rounded && rounded) {
		error = computed_ascii(" round ", out);
		if (error != 0)
			return error;
		error = computed_write_sides(across, out);
		if (error != 0)
			return error;
		if (different) {
			error = computed_ascii(" / ", out);
			if (error != 0)
				return error;
			error = computed_write_sides(down, out);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the function is closed. */
	return computed_ascii(")", out);
}

/* Writes four values (top, right, bottom, left, or the corners in that turn) as few as say them, as margin does. */
static int
computed_write_sides(
	const struct css_length *const *sides,
	struct wb_units *out)
{
	int count;
	int index;
	int same;
	int error;

	/* How many: the left is the right's, the bottom the top's, the right the top's. */
	count = 4;
	same = computed_length_same(sides[3], sides[1]);
	if (same) {
		count = 3;
		same = computed_length_same(sides[2], sides[0]);
	}
	if (same && count == 3) {
		count = 2;
		same = computed_length_same(sides[1], sides[0]);
	}
	if (same && count == 2)
		count = 1;

	/* Each, after a space. */
	for (index = 0; index < count; index++) {
		if (index > 0) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
		}
		error = computed_length(sides[index], out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the values are written. */
	return 0;
}

/* Writes one of the border image's longhands: the source, or the four sides of a slice, width or outset, or the repeat. */
static int
computed_border_image(
	const struct css_style *style,
	int property,
	struct wb_units *out)
{
	static const char *const repeats[4] = { "stretch", "repeat", "round", "space" };
	struct css_border_image image;
	const struct css_length *sides[4];
	const struct css_length *values;
	int side;
	int error;

	/* The source: none, an image-set(), a gradient or the URL in quotes. */
	css_border_image_get(style, &image);
	if (property == COMPUTED_BORDER_IMAGE_SOURCE) {
		if (image.image_set != NULL)
			return computed_write_image_set(image.image_set, out);
		if (image.gradient != NULL)
			return computed_gradient(image.gradient, out);
		if (image.image == NULL)
			return computed_ascii("none", out);
		return computed_write_url(image.image, out);
	}

	/* The repeat: one word when both axes agree. */
	if (property == COMPUTED_BORDER_IMAGE_REPEAT) {
		error = computed_ascii(repeats[image.repeat[0] & 3], out);
		if (error != 0 || image.repeat[0] == image.repeat[1])
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		return computed_ascii(repeats[image.repeat[1] & 3], out);
	}

	/* The four sides, as few as say them. */
	values = image.slice;
	if (property == COMPUTED_BORDER_IMAGE_WIDTH)
		values = image.width;
	if (property == COMPUTED_BORDER_IMAGE_OUTSET)
		values = image.outset;
	for (side = 0; side < 4; side++)
		sides[side] = &values[side];
	error = computed_write_sides(sides, out);
	if (error != 0)
		return error;

	/* A slice also tells whether its middle is kept. */
	if (property == COMPUTED_BORDER_IMAGE_SLICE && image.fill != 0)
		return computed_ascii(" fill", out);

	/* Succeeded: the longhand is written. */
	return 0;
}

/* Tells whether two computed lengths are the same value. */
static int
computed_length_same(
	const struct css_length *one,
	const struct css_length *other)
{
	if (one->unit != other->unit)
		return 0;
	if (one->value != other->value || one->offset != other->offset)
		return 0;
	return 1;
}

/* Writes a contain-intrinsic size of the width (0) or the height (1): auto before it when it came with auto, then the length or none. */
static int
computed_intrinsic(
	const struct css_style *style,
	int axis,
	struct wb_units *out)
{
	int error;

	error = 0;
	if (style->contain_intrinsic_auto[axis] != 0U)
		error = computed_ascii("auto ", out);
	if (error == 0)
		error = computed_length(&style->contain_intrinsic[axis], out);
	return error;
}

/* Writes a URL as url("...") (background-image); a local file's path, which a local page's URLs resolve to, as its file: URL. */
static int
computed_write_url(
	const struct vm_string *url,
	struct wb_units *out)
{
	struct wb_buffer text;
	struct wb_buffer location;
	int error;

	/* The image of -webkit-cross-fade() is written as the function. */
	if (url->length > 0 && vm_string_at(url, 0) == 0)
		return computed_write_cross_fade(url, out);

	/* The file: URL of a path (ENOMEM fails; a URL is not one). */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(url, &text);
	if (error == 0 && wb_os_path_is_absolute(wb_buffer_string(&text)))
		error = net_url_from_file_path(wb_buffer_string(&text), &location);
	if (error != ENOMEM)
		error = 0;

	/* The function around the quoted URL. */
	if (error == 0)
		error = computed_ascii("url(", out);
	if (error == 0 && location.length != 0) {
		error = computed_ascii("\"", out);
		if (error == 0)
			error = wb_utf8_to_units((const unsigned char *)location.data, location.length, out);
		if (error == 0)
			error = computed_ascii("\"", out);
	} else if (error == 0) {
		error = computed_write_url_quoted(url, out);
	}
	if (error == 0)
		error = computed_ascii(")", out);
	wb_buffer_release(&text);
	wb_buffer_release(&location);
	return error;
}

/* Writes the URL value of -webkit-cross-fade() (a NUL, the fraction, and the two URLs each after a NUL) as the function. */
static int
computed_write_cross_fade(
	const struct vm_string *url,
	struct wb_units *out)
{
	struct wb_units text;
	size_t marks[3];
	size_t found;
	size_t at;
	int error;

	/* The text's units, and where its NULs are. */
	wb_units_init(&text);
	error = vm_string_append_units(url, &text);
	found = 0;
	for (at = 0; error == 0 && at < text.length && found < 3U; at++) {
		if (text.data[at] != 0)
			continue;
		marks[found] = at;
		found++;
	}

	/* -webkit-cross-fade(url, url, fraction). */
	if (error == 0 && found == 3U) {
		error = computed_ascii("-webkit-cross-fade(", out);
		if (error == 0)
			error = computed_write_url_units(text.data + marks[1] + 1U, marks[2] - marks[1] - 1U, out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = computed_write_url_units(text.data + marks[2] + 1U, text.length - marks[2] - 1U, out);
		if (error == 0)
			error = computed_ascii(", ", out);
		if (error == 0)
			error = wb_units_append(out, text.data + marks[0] + 1U, marks[1] - marks[0] - 1U);
		if (error == 0)
			error = computed_ascii(")", out);
	}
	wb_units_release(&text);
	return error;
}

/* Writes url("...") of a URL's code units, the file: URL of a path as computed_write_url does. */
static int
computed_write_url_units(
	const uint16_t *units,
	size_t length,
	struct wb_units *out)
{
	struct wb_buffer text;
	struct wb_buffer location;
	size_t at;
	int error;

	/* The file: URL of a path (ENOMEM fails; a URL is not one). */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	error = wb_units_to_utf8(units, length, &text);
	if (error == 0 && wb_os_path_is_absolute(wb_buffer_string(&text)))
		error = net_url_from_file_path(wb_buffer_string(&text), &location);
	if (error != ENOMEM)
		error = 0;

	/* The function around the quoted URL. */
	if (error == 0)
		error = computed_ascii("url(\"", out);
	if (error == 0 && location.length != 0) {
		error = wb_utf8_to_units((const unsigned char *)location.data, location.length, out);
	} else {
		for (at = 0; error == 0 && at < length; at++)
			error = computed_write_quoted_unit(units[at], out);
	}
	if (error == 0)
		error = computed_ascii("\")", out);
	wb_buffer_release(&text);
	wb_buffer_release(&location);
	return error;
}

/* Writes an image-set() with all of its options in order, each resolution in dppx. */
static int
computed_write_image_set(
	const struct css_image_set *set,
	struct wb_units *out)
{
	const struct css_image_option *option;
	size_t index;
	int error;

	/* Writes every option inside image-set(...). */
	error = computed_ascii("image-set(", out);
	for (index = 0U; error == 0 && index < set->count; index++) {
		option = &set->options[index];
		if (index > 0U)
			error = computed_ascii(", ", out);
		if (error == 0) {
			if (option->gradient != NULL)
				error = computed_gradient(option->gradient, out);
			else if (option->url != NULL)
				error = computed_write_url(option->url, out);
			else
				error = EINVAL;
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_number((double)option->resolution, out);
		if (error == 0)
			error = computed_ascii("dppx", out);
		if (error == 0 && option->type != NULL) {
			error = computed_ascii(" type(\"", out);
			if (error == 0)
				error = computed_write_string_body(option->type, out);
			if (error == 0)
				error = computed_ascii("\")", out);
		}
	}
	if (error == 0)
		error = computed_ascii(")", out);
	return error;
}

/*
 * Writes a gradient as its function with the components that stand for the
 * defaults left out (CSS Images 4 section 8): its geometry, then its stops
 * and transition hints, with ", " between them.
 */
static int
computed_gradient(
	const struct css_gradient *gradient,
	struct wb_units *out)
{
	static const char *const names[5][2] = {
		{ "linear-gradient(", "repeating-linear-gradient(" },
		{ "radial-gradient(", "repeating-radial-gradient(" },
		{ "conic-gradient(", "repeating-conic-gradient(" },
		{ "-webkit-linear-gradient(", "-webkit-repeating-linear-gradient(" },
		{ "-webkit-radial-gradient(", "-webkit-repeating-radial-gradient(" }
	};
	char method[48];
	unsigned index;
	int repeating;
	int name;
	int written;
	int error;

	/* A cross-fade of two gradients is written as its function. */
	if (gradient->kind == CSS_GRADIENT_CROSS_FADE) {
		error = computed_cross_fade(gradient, out);
		return error;
	}

	/* The function's name, preserving the -webkit- prefix on legacy gradients. */
	if (gradient->kind < 0 || gradient->kind > 2)
		return EINVAL;
	name = gradient->kind;
	if (gradient->legacy != 0 && gradient->kind == CSS_GRADIENT_LINEAR)
		name = 3;
	else if (gradient->legacy != 0 && gradient->kind == CSS_GRADIENT_RADIAL)
		name = 4;
	repeating = 0;
	if (gradient->repeating != 0)
		repeating = 1;
	error = computed_ascii(names[name][repeating], out);
	if (error != 0)
		return error;

	/* The geometry, when it is not the default one, then the color interpolation method when it is not sRGB. */
	written = 0;
	error = computed_gradient_geometry(gradient, out, &written);
	if (error != 0)
		return error;
	css_gradient_method_text(gradient, method, sizeof(method));
	if (method[0] != '\0') {
		error = computed_ascii(written ? " " : "", out);
		if (error != 0)
			return error;
		error = computed_ascii(method, out);
		if (error != 0)
			return error;
		written = 1;
	}

	/* Each entry of the stop list. */
	for (index = 0; index < gradient->count; index++) {
		if (written) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = computed_gradient_stop(gradient, index, out);
		if (error != 0)
			return error;
		written = 1;
	}

	/* Succeeded: the function is closed. */
	error = computed_ascii(")", out);
	return error;
}

/* Writes a cross-fade of two gradients: -webkit-cross-fade(), the two and the second's share. */
static int
computed_cross_fade(
	const struct css_gradient *gradient,
	struct wb_units *out)
{
	char share[32];
	int error;

	/* The two gradients. */
	error = computed_ascii("-webkit-cross-fade(", out);
	if (error != 0)
		return error;
	error = computed_gradient(gradient->fade_from, out);
	if (error != 0)
		return error;
	error = computed_ascii(", ", out);
	if (error != 0)
		return error;
	error = computed_gradient(gradient->fade_to, out);
	if (error != 0)
		return error;

	/* The share and the end. */
	snprintf(share, sizeof(share), ", %.6g)", (double)gradient->fade_share);
	error = computed_ascii(share, out);
	if (error != 0)
		return error;

	/* Succeeded: the function is written. */
	return 0;
}

/* Writes a gradient's first argument, its direction, shape and size, or rotation and center; nothing when all are the defaults. */
static int
computed_gradient_geometry(
	const struct css_gradient *gradient,
	struct wb_units *out,
	int *written)
{
	float legacy_angle;
	int words;
	int error;

	/* A -webkit- linear gradient writes its authored angle in degrees or starting side/corner (default top). */
	words = 0;
	if (gradient->legacy != 0 && gradient->kind == CSS_GRADIENT_LINEAR) {
		if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_ANGLE) != 0U) {
			legacy_angle = 90.0f - gradient->angle;
			if (legacy_angle == 0.0f)
				legacy_angle = 0.0f;
			error = computed_number(legacy_angle, out);
			if (error != 0)
				return error;
			error = computed_ascii("deg", out);
			if (error != 0)
				return error;
			*written = 1;
			return 0;
		}
		if (gradient->corner == 0) {
			error = computed_ascii("top", out);
			if (error != 0)
				return error;
			*written = 1;
			return 0;
		}
		if ((gradient->corner & CSS_GRADIENT_RIGHT) != 0) {
			error = computed_ascii("left", out);
			if (error != 0)
				return error;
			words = 1;
		} else if ((gradient->corner & CSS_GRADIENT_LEFT) != 0) {
			error = computed_ascii("right", out);
			if (error != 0)
				return error;
			words = 1;
		}
		if ((gradient->corner & (CSS_GRADIENT_TOP | CSS_GRADIENT_BOTTOM)) != 0) {
			if (words != 0) {
				error = computed_ascii(" ", out);
				if (error != 0)
					return error;
			}
			if ((gradient->corner & CSS_GRADIENT_BOTTOM) != 0)
				error = computed_ascii("top", out);
			else
				error = computed_ascii("bottom", out);
			if (error != 0)
				return error;
		}
		*written = 1;
		return 0;
	}

	/* A -webkit- radial gradient writes its position (or center) and optional shape/size argument. */
	if (gradient->legacy != 0 && gradient->kind == CSS_GRADIENT_RADIAL) {
		if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_POS) == 0U) {
			error = computed_ascii("center", out);
			if (error != 0)
				return error;
		} else {
			if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_POS_X_PCT) != 0U &&
			    gradient->at[0].kept == 0 && gradient->at[0].percent == 0.0f && gradient->at[0].pixels == 0.0f)
				error = computed_ascii("0%", out);
			else
				error = computed_gradient_length(&gradient->at[0], out);
			if (error != 0)
				return error;
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
			if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_POS_Y_PCT) != 0U &&
			    gradient->at[1].kept == 0 && gradient->at[1].percent == 0.0f && gradient->at[1].pixels == 0.0f)
				error = computed_ascii("0%", out);
			else
				error = computed_gradient_length(&gradient->at[1], out);
			if (error != 0)
				return error;
		}
		if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_SHAPE) != 0U) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
			if (gradient->extent[0] == CSS_GRADIENT_EXTENT_NONE) {
				error = computed_gradient_length(&gradient->radius[0], out);
				if (error != 0)
					return error;
				error = computed_ascii(" ", out);
				if (error != 0)
					return error;
				error = computed_gradient_length(&gradient->radius[1], out);
				if (error != 0)
					return error;
			} else {
				error = computed_ascii(gradient->circle != 0 ? "circle " : "ellipse ", out);
				if (error != 0)
					return error;
				if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_CONTAIN) != 0U)
					error = computed_ascii("contain", out);
				else if ((gradient->legacy_flags & CSS_GRADIENT_LEGACY_COVER) != 0U ||
					 (gradient->legacy_flags & CSS_GRADIENT_LEGACY_EXPLICIT_SIZE) == 0U)
					error = computed_ascii("cover", out);
				else
					error = computed_name(computed_extents, 5, (int)gradient->extent[0], out);
				if (error != 0)
					return error;
			}
		}
		*written = 1;
		return 0;
	}

	/* A linear gradient: "to" and the sides, or an angle; "to bottom" is the default. */
	if (gradient->kind == CSS_GRADIENT_LINEAR) {
		if (gradient->corner != 0 && gradient->corner != CSS_GRADIENT_BOTTOM) {
			error = computed_ascii("to", out);
			if (error != 0)
				return error;
			if ((gradient->corner & CSS_GRADIENT_LEFT) != 0) {
				error = computed_ascii(" left", out);
				if (error != 0)
					return error;
			}
			if ((gradient->corner & CSS_GRADIENT_RIGHT) != 0) {
				error = computed_ascii(" right", out);
				if (error != 0)
					return error;
			}
			if ((gradient->corner & CSS_GRADIENT_TOP) != 0) {
				error = computed_ascii(" top", out);
				if (error != 0)
					return error;
			}
			if ((gradient->corner & CSS_GRADIENT_BOTTOM) != 0) {
				error = computed_ascii(" bottom", out);
				if (error != 0)
					return error;
			}
			*written = 1;
		} else if (gradient->corner == 0 && gradient->angle != 180.0f) {
			error = computed_number(gradient->angle, out);
			if (error != 0)
				return error;
			error = computed_ascii("deg", out);
			if (error != 0)
				return error;
			*written = 1;
		}
		return 0;
	}

	/* A conic gradient: "from" and the rotation unless it is 0deg. */
	if (gradient->kind == CSS_GRADIENT_CONIC) {
		if (gradient->angle != 0.0f) {
			error = computed_ascii("from ", out);
			if (error != 0)
				return error;
			error = computed_number(gradient->angle, out);
			if (error != 0)
				return error;
			error = computed_ascii("deg", out);
			if (error != 0)
				return error;
			words = 1;
		}
		error = computed_gradient_center(gradient, out);
		if (error != 0)
			return error;
		if (words != 0 || !computed_gradient_middle(gradient))
			*written = 1;
		return 0;
	}

	/*
	 * A radial gradient: the shape and the size as few words as say them, then the center.  The circle's
	 * word is left out when one length alone says it, and the ellipse's always; the default size, the
	 * farthest corner, is left out too.
	 */
	if (gradient->circle != 0) {
		if (gradient->extent[0] == CSS_GRADIENT_EXTENT_NONE) {
			if (gradient->radius[0].percent != 0.0f || gradient->radius[0].kept != 0) {
				error = computed_ascii("circle ", out);
				if (error != 0)
					return error;
			}
			error = computed_gradient_length(&gradient->radius[0], out);
			if (error != 0)
				return error;
			words = 1;
		} else {
			error = computed_ascii("circle", out);
			if (error != 0)
				return error;
			words = 1;
			if (gradient->extent[0] != CSS_GRADIENT_FARTHEST_CORNER) {
				error = computed_ascii(" ", out);
				if (error != 0)
					return error;
				error = computed_name(computed_extents, 5, (int)gradient->extent[0], out);
				if (error != 0)
					return error;
			}
		}
	} else if (gradient->extent[0] == CSS_GRADIENT_EXTENT_NONE) {
		error = computed_gradient_length(&gradient->radius[0], out);
		if (error != 0)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
		error = computed_gradient_length(&gradient->radius[1], out);
		if (error != 0)
			return error;
		words = 1;
	} else if (gradient->extent[0] != CSS_GRADIENT_FARTHEST_CORNER || gradient->extent[1] != CSS_GRADIENT_FARTHEST_CORNER) {
		error = computed_name(computed_extents, 5, (int)gradient->extent[0], out);
		if (error != 0)
			return error;
		words = 1;
		if (gradient->extent[1] != gradient->extent[0]) {
			error = computed_ascii(" ", out);
			if (error != 0)
				return error;
			error = computed_name(computed_extents, 5, (int)gradient->extent[1], out);
			if (error != 0)
				return error;
		}
	}

	/* The center, after a space when something came before it. */
	if (words != 0 && !computed_gradient_middle(gradient)) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}
	error = computed_gradient_center(gradient, out);
	if (error != 0)
		return error;
	if (words != 0 || !computed_gradient_middle(gradient))
		*written = 1;
	return 0;
}

/* Tells whether a gradient's center is the middle of its box, the default. */
static int
computed_gradient_middle(
	const struct css_gradient *gradient)
{
	/* Each coordinate is half of the box and nothing more (a computed length is never that). */
	if (gradient->at[0].kept != 0 || gradient->at[1].kept != 0)
		return 0;
	if (gradient->at[0].percent != 50.0f || gradient->at[1].percent != 50.0f)
		return 0;
	if (gradient->at[0].pixels != 0.0f || gradient->at[1].pixels != 0.0f)
		return 0;
	return 1;
}

/* Writes "at" and the center of a radial or conic gradient when it is not the middle of the box; a conic gradient's after its rotation. */
static int
computed_gradient_center(
	const struct css_gradient *gradient,
	struct wb_units *out)
{
	int error;

	/* The middle is the default. */
	if (computed_gradient_middle(gradient))
		return 0;

	/* A conic gradient's center follows its rotation when it has one. */
	if (gradient->kind == CSS_GRADIENT_CONIC && gradient->angle != 0.0f) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}

	/* The horizontal and vertical coordinates (edge offsets serialize as calc(100% - ...)). */
	error = computed_ascii("at ", out);
	if (error != 0)
		return error;
	error = computed_gradient_length(&gradient->at[0], out);
	if (error != 0)
		return error;
	error = computed_ascii(" ", out);
	if (error != 0)
		return error;
	error = computed_gradient_length(&gradient->at[1], out);
	return error;
}

/* Writes a length of a gradient's geometry: pixels, a percentage, or calc() of both. */
static int
computed_gradient_length(
	const struct css_gradient_length *length,
	struct wb_units *out)
{
	struct css_length sum;
	int error;

	/* A computed length is written as the other lengths are. */
	if (length->kept != 0) {
		sum = css_gradient_held_length(length->percent, &length->held);
		error = computed_length(&sum, out);
		return error;
	}

	/* Pixels alone, with the zoom taken out as every length is. */
	if (length->percent == 0.0f) {
		error = computed_pixels(length->pixels, out);
		return error;
	}

	/* A percentage with the pixels added to it, as a computed length writes it. */
	sum.value = length->percent;
	sum.unit = CSS_UNIT_PERCENT;
	sum.offset = length->pixels;
	error = computed_write_percent(&sum, out);
	return error;
}

/* Writes one entry of a gradient's stop list: a color with its position, or a transition hint's position. */
static int
computed_gradient_stop(
	const struct css_gradient *gradient,
	unsigned index,
	struct wb_units *out)
{
	const struct css_gradient_stop *stop;
	struct css_length length;
	int error;

	/* The color of a color stop. */
	stop = &gradient->stops[index];
	if (stop->hint == 0) {
		if (stop->color == COMPUTED_CURRENT_COLOR)
			error = computed_ascii("currentcolor", out);
		else if (stop->spaced != NULL)
			error = css_spaced_color_text(stop->spaced, out);
		else
			error = computed_color(stop->color, out);
		if (error != 0)
			return error;
	}

	/* A position the style sheet did not write is left out; a written one stays, even the one a stop would have without it. */
	if (stop->unit == CSS_GRADIENT_AT_AUTO)
		return 0;

	/* A space between a color and its position. */
	if (stop->hint == 0) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}

	/* The position in its unit; a computed length is written as the other lengths are. */
	if (stop->unit == CSS_GRADIENT_AT_LENGTH) {
		length = css_gradient_held_length(stop->position, &stop->held);
		error = computed_length(&length, out);
		return error;
	}
	if (stop->unit == CSS_GRADIENT_AT_PERCENT) {
		error = computed_number(stop->position, out);
		if (error != 0)
			return error;
		error = computed_ascii("%", out);
		return error;
	}
	if (stop->unit == CSS_GRADIENT_AT_DEGREES) {
		error = computed_number(stop->position, out);
		if (error != 0)
			return error;
		error = computed_ascii("deg", out);
		return error;
	}
	error = computed_pixels(stop->position, out);
	return error;
}

/* Writes a list-style-type: a string in quotes, the name of a counter style that numbers the items, or a keyword. */
static int
computed_list_type(
	const struct css_style *style,
	struct wb_units *out)
{
	/* The string. */
	if (style->list_style == CSS_LIST_STRING)
		return computed_write_url_quoted(style->list_style_text, out);

	/* The name of a counter style this engine has not, as written. */
	if (style->list_style == CSS_LIST_NAMED)
		return vm_string_append_units(style->list_style_text, out);

	/* A keyword of its own. */
	if (style->list_style < CSS_LIST_NUMBERED)
		return computed_name(computed_list_styles, 7, style->list_style, out);

	/* The name of the counter style. */
	return computed_ascii(css_counter_style_names[style->list_style - CSS_LIST_NUMBERED].name, out);
}

/* Writes a string in double quotes with CSSOM escaping for quotes, backslashes, and control characters. */
static int
computed_write_url_quoted(
	const struct vm_string *text,
	struct wb_units *out)
{
	size_t index;
	uint16_t unit;
	int error;

	/* The quotes around the string. */
	error = computed_ascii("\"", out);
	for (index = 0; error == 0 && index < text->length; index++) {
		unit = vm_string_at(text, index);
		error = computed_write_quoted_unit(unit, out);
	}
	if (error == 0)
		error = computed_ascii("\"", out);
	return error;
}

/* Writes one code unit of a quoted string: a NUL as U+FFFD, a control character and a quote or backslash escaped. */
static int
computed_write_quoted_unit(
	uint16_t unit,
	struct wb_units *out)
{
	char esc[16];
	uint16_t replacement;
	int error;

	if (unit == 0U) {
		replacement = 0xfffdU;
		return wb_units_append(out, &replacement, 1U);
	}
	if (unit <= 0x1fU || unit == 0x7fU) {
		snprintf(esc, sizeof(esc), "\\%x ", (unsigned)unit);
		return computed_ascii(esc, out);
	}
	if (unit == '"' || unit == '\\') {
		error = computed_ascii("\\", out);
		if (error != 0)
			return error;
	}
	return wb_units_append(out, &unit, 1U);
}

/* Tells whether a font family's name cannot be written as an unquoted CSS identifier. */
static int
computed_needs_quotes(
	const struct vm_string *family)
{
	size_t index;
	uint16_t unit;
	uint16_t first;

	if (family->length == 0U)
		return 1;
	first = vm_string_at(family, 0);
	if (first >= '0' && first <= '9')
		return 1;
	if (first == '-') {
		if (family->length == 1U)
			return 1;
		unit = vm_string_at(family, 1);
		if (unit == '-' || (unit >= '0' && unit <= '9'))
			return 1;
	}

	/* Each character. */
	for (index = 0; index < family->length; index++) {
		unit = vm_string_at(family, index);
		if (unit >= 'a' && unit <= 'z')
			continue;
		if (unit >= 'A' && unit <= 'Z')
			continue;
		if (unit >= '0' && unit <= '9')
			continue;
		if (unit == '-' || unit == '_' || unit >= 0x80U)
			continue;
		return 1;
	}

	/* Every character is plain and forms a valid CSS identifier. */
	return 0;
}

/* Writes a percentage, in calc() with the pixels it has added. */
static int
computed_write_percent(
	const struct css_length *length,
	struct wb_units *out)
{
	const char *sign;
	int error;

	/* A plain percentage. */
	if (length->offset == 0.0f) {
		error = computed_number(length->value, out);
		if (error != 0)
			return error;
		error = computed_ascii("%", out);
		return error;
	}

	/* The sign between the two parts. */
	sign = "% + ";
	if (length->offset < 0.0f)
		sign = "% - ";

	/* Succeeded: calc(P% + Npx). */
	error = computed_ascii("calc(", out);
	if (error != 0)
		return error;
	error = computed_number(length->value, out);
	if (error != 0)
		return error;
	error = computed_ascii(sign, out);
	if (error != 0)
		return error;
	error = computed_pixels(fabsf(length->offset), out);
	if (error != 0)
		return error;
	error = computed_ascii(")", out);
	return error;
}

/*
 * Writes a kept calculation (min(), max() or clamp() with a percentage) with the percentages as they are and the pixels as
 * the computed value has them: min(10%, 100px), or calc(10% + 1px + min(10%, 100px)) for a sum.
 */
static int
computed_write_calc(
	uint32_t entry,
	struct wb_units *out)
{
	struct css_calc_kept calc;
	int found;

	/* An entry that is not in the table is written as the keyword the other units fall to. */
	found = css_calc_kept_get(entry, &calc);
	if (!found)
		return computed_ascii("fit-content", out);
	return computed_write_calc_kept(&calc, out);
}

/* Writes a mix of a transition as the sum it is at its share. */
static int
computed_write_calc_mix(
	uint32_t entry,
	float share,
	struct wb_units *out)
{
	struct css_calc_kept calc;

	if (!css_calc_kept_mix_sum(entry, share, &calc))
		return computed_ascii("fit-content", out);
	return computed_write_calc_kept(&calc, out);
}

/* Writes a kept calculation given whole. */
static int
computed_write_calc_kept(
	const struct css_calc_kept *kept,
	struct wb_units *out)
{
	struct css_calc_kept calc;
	int error;

	calc = *kept;

	/* A function stands alone. */
	if (calc.operation != CSS_CALC_KEPT_SUM)
		return computed_calc_function(&calc, out);

	/* A sum is a calc() of its terms. */
	error = computed_ascii("calc(", out);
	if (error != 0)
		return error;
	error = computed_calc_sum(&calc, out);
	if (error != 0)
		return error;
	error = computed_ascii(")", out);
	if (error != 0)
		return error;

	/* Succeeded: the sum is written. */
	return 0;
}

/* Writes min(a, b), max(a, b) or clamp(a, b, c) of a kept calculation, or a sum nested in another in parentheses. */
static int
computed_calc_function(
	const struct css_calc_kept *calc,
	struct wb_units *out)
{
	const char *open;
	int error;
	int index;

	/* A sum is its terms in parentheses. */
	if (calc->operation == CSS_CALC_KEPT_SUM) {
		error = computed_ascii("(", out);
		if (error != 0)
			return error;
		error = computed_calc_sum(calc, out);
		if (error != 0)
			return error;
		return computed_ascii(")", out);
	}

	/* The function's name. */
	open = "min(";
	if (calc->operation == CSS_CALC_KEPT_MAX)
		open = "max(";
	if (calc->operation == CSS_CALC_KEPT_CLAMP)
		open = "clamp(";
	if (calc->operation == CSS_CALC_KEPT_ROUND)
		open = "round(";
	if (calc->operation == CSS_CALC_KEPT_MOD)
		open = "mod(";
	if (calc->operation == CSS_CALC_KEPT_REM)
		open = "rem(";
	if (calc->operation == CSS_CALC_KEPT_HYPOT)
		open = calc->count == 1 ? "abs(" : "hypot(";

	/* The arguments in order, each a sum of its own. */
	error = computed_ascii(open, out);
	if (error != 0)
		return error;
	if (calc->operation == CSS_CALC_KEPT_ROUND && calc->round_strategy != 0) {
		open = "up, ";
		if (calc->round_strategy == 2)
			open = "down, ";
		else if (calc->round_strategy == 3)
			open = "to-zero, ";
		error = computed_ascii(open, out);
		if (error != 0)
			return error;
	}
	for (index = 0; index < calc->count; index++) {
		if (index != 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}
		error = computed_calc_argument(calc, index, out);
		if (error != 0)
			return error;
	}
	error = computed_ascii(")", out);
	if (error != 0)
		return error;

	/* Succeeded: the function is written. */
	return 0;
}

/* Writes the terms of all the arguments of a kept sum, as one sum. */
static int
computed_calc_sum(
	const struct css_calc_kept *calc,
	struct wb_units *out)
{
	return computed_calc_terms(calc, 0, calc->count, out);
}

/* Writes one argument of a min(), max() or clamp() as a sum of its terms. */
static int
computed_calc_argument(
	const struct css_calc_kept *calc,
	int index,
	struct wb_units *out)
{
	return computed_calc_terms(calc, index, index + 1, out);
}

/*
 * Writes the arguments from first_index to before end_index of a kept calculation as one sum, in the order of the
 * specification's sort: the percentages added, the pixels added, then the nested calculations in order; zero pixels when
 * there is nothing.  A product among other terms is put in parentheses.
 */
static int
computed_calc_terms(
	const struct css_calc_kept *calc,
	int first_index,
	int end_index,
	struct wb_units *out)
{
	double percent;
	double px;
	int functions;
	int terms;
	int first;
	int error;
	int index;

	/* What the terms add up to, through the sums nested times one. */
	percent = 0.0;
	px = 0.0;
	functions = 0;
	for (index = first_index; index < end_index; index++)
		computed_calc_gather(calc, index, &percent, &px, &functions);
	terms = functions + (percent != 0.0) + (px != 0.0);
	if (terms == 0)
		return computed_ascii("0px", out);

	/* The percentage. */
	first = 1;
	if (percent != 0.0) {
		error = computed_calc_term(first, percent, out);
		if (error != 0)
			return error;
		error = computed_number(percent < 0.0 ? -percent : percent, out);
		if (error != 0)
			return error;
		error = computed_ascii("%", out);
		if (error != 0)
			return error;
		first = 0;
	}

	/* The pixels. */
	if (px != 0.0) {
		error = computed_calc_term(first, px, out);
		if (error != 0)
			return error;
		error = computed_pixels(px < 0.0 ? -px : px, out);
		if (error != 0)
			return error;
		first = 0;
	}

	/* The nested calculations. */
	for (index = first_index; index < end_index; index++) {
		error = computed_calc_nested(calc, index, &first, terms == 1, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the terms are written. */
	return 0;
}

/* Adds one argument's percentage and pixels, and counts its nested calculations, going into a sum it nests times one. */
static void
computed_calc_gather(
	const struct css_calc_kept *calc,
	int index,
	double *percent,
	double *px,
	int *functions)
{
	struct css_calc_kept inner;
	int found;
	int nested;

	*percent += (double)calc->percent[index];
	*px += (double)calc->px[index];
	if (calc->nested[index] == 0)
		return;
	found = css_calc_kept_get(calc->nested[index], &inner);
	if (!found || inner.operation != CSS_CALC_KEPT_SUM || calc->factor[index] != 1.0f) {
		(*functions)++;
		return;
	}
	for (nested = 0; nested < inner.count; nested++)
		computed_calc_gather(&inner, nested, percent, px, functions);
}

/*
 * Writes the nested calculation of one argument after its sign: a sum nested times one gives its own nested calculations
 * in its place; another is written times its factor, a factor of -1 after another term as a minus, and any other as a
 * product with the number first, in parentheses unless it is the only term.
 */
static int
computed_calc_nested(
	const struct css_calc_kept *calc,
	int index,
	int *first,
	int alone,
	struct wb_units *out)
{
	struct css_calc_kept inner;
	double factor;
	int found;
	int error;
	int nested;

	/* An argument without one, and one that is not in the table (zero pixels). */
	if (calc->nested[index] == 0)
		return 0;
	found = css_calc_kept_get(calc->nested[index], &inner);
	factor = (double)calc->factor[index];
	if (!found) {
		error = computed_calc_term(*first, 1.0, out);
		*first = 0;
		if (error != 0)
			return error;
		return computed_ascii("0px", out);
	}

	/* A sum times one: its nested calculations in its place (its percentages and pixels were added before). */
	if (inner.operation == CSS_CALC_KEPT_SUM && factor == 1.0) {
		for (nested = 0; nested < inner.count; nested++) {
			error = computed_calc_nested(&inner, nested, first, alone, out);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* Times one, or minus one after another term: the calculation after its sign. */
	if (factor == 1.0 || (factor == -1.0 && !*first)) {
		error = computed_calc_term(*first, factor, out);
		*first = 0;
		if (error != 0)
			return error;
		return computed_calc_function(&inner, out);
	}

	/* Any other factor: a product, the number first. */
	if (*first)
		error = computed_ascii(alone ? "" : "(", out);
	else
		error = computed_ascii(factor < 0.0 ? " - (" : " + (", out);
	if (error != 0)
		return error;
	error = computed_number(*first ? factor : (factor < 0.0 ? -factor : factor), out);
	if (error != 0)
		return error;
	error = computed_ascii(" * ", out);
	if (error != 0)
		return error;
	error = computed_calc_function(&inner, out);
	if (error != 0)
		return error;
	error = computed_ascii(*first && alone ? "" : ")", out);
	*first = 0;
	if (error != 0)
		return error;

	/* Succeeded: the calculation is written. */
	return 0;
}

/* Writes what stands before a term of a sum: nothing, a minus for a first term below zero, or the sign between it and the one before. */
static int
computed_calc_term(
	int first,
	double coefficient,
	struct wb_units *out)
{
	/* The first term carries its own minus. */
	if (first) {
		if (coefficient < 0.0)
			return computed_ascii("-", out);
		return 0;
	}

	/* Another is joined by its sign. */
	if (coefficient < 0.0)
		return computed_ascii(" - ", out);
	return computed_ascii(" + ", out);
}

/* Writes an alignment keyword with any safe/unsafe overflow-position prefix. */
static int
computed_align(
	int value,
	unsigned flags,
	unsigned bit,
	struct wb_units *out)
{
	int error;

	error = 0;
	if (value == CSS_ALIGN_ANCHOR_CENTER)
		return computed_ascii("anchor-center", out);
	if ((flags & (bit << 4)) != 0U)
		error = computed_ascii("safe ", out);
	else if ((flags & (bit << 16)) != 0U)
		error = computed_ascii("unsafe ", out);
	if (error != 0)
		return error;
	if (value == CSS_ALIGN_START) {
		error = computed_ascii((flags & bit) != 0U ? "flex-start" : "start", out);
		return error;
	}
	if (value == CSS_ALIGN_END) {
		error = computed_ascii((flags & bit) != 0U ? "flex-end" : "end", out);
		return error;
	}
	error = computed_name(computed_justifies, 14, value, out);
	return error;
}

/* Writes the name of a keyword from a table, or nothing for a value past its end. */
static int
computed_name(
	const char *const *names,
	size_t count,
	int value,
	struct wb_units *out)
{
	int error;

	/* A value the table does not name. */
	if (value < 0 || (size_t)value >= count)
		return 0;

	/* Succeeded: its name. */
	error = computed_ascii(names[value], out);
	return error;
}

/*
 * Writes a fill or stroke: none, its color, or the element's own color for currentcolor; a reference comes first, as
 * url("..."), followed by its fallback only when one was written.
 */
static int
computed_paint(
	const struct css_style *style,
	int slot,
	const struct vm_string *url,
	int fallback,
	int kind,
	uint32_t color,
	struct wb_units *out)
{
	int error;

	if (url != NULL) {
		error = computed_write_url(url, out);
		if (error != 0 || !fallback)
			return error;
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}
	if (kind == CSS_PAINT_NONE)
		return computed_ascii("none", out);
	if (kind == CSS_PAINT_CURRENT)
		return computed_slot_keyed_color(style, slot, style->color, 1, out);
	return computed_slot_color(style, slot, color, 0, out);
}

/* Whether a name is one of the keywords (a NULL-ended list), matched without case as the shorthand reads keywords. */
static int
computed_name_is(
	const struct vm_string *name,
	const char *const *words)
{
	size_t word;
	size_t at;
	unsigned unit;

	for (word = 0; words[word] != NULL; word++) {
		for (at = 0; at < name->length && words[word][at] != '\0'; at++) {
			unit = vm_string_at(name, at);
			if (unit >= 'A' && unit <= 'Z')
				unit += 'a' - 'A';
			if (unit != (unsigned char)words[word][at])
				break;
		}
		if (at == name->length && words[word][at] == '\0')
			return 1;
	}
	return 0;
}

/*
 * Writes the animation shorthand as Chromium does: for each animation (as many as animation-name lists, ", " between two), its
 * duration, timing function, delay, iteration count, direction, fill mode, play state and name, each left out when it has its
 * initial value (the duration is kept when the delay is written, as the first time is the duration), and none when every one is
 * left out.  A name that is a keyword of the timing function, the direction, the fill mode or the play state has that longhand
 * written even at its initial value, so the text reads back with the keyword as the name.
 */
static int
computed_animation(
	const struct css_style *style,
	struct wb_units *out)
{
	static const char *const timings[] = { "ease", "linear", "ease-in", "ease-out", "ease-in-out", "step-start", "step-end", NULL };
	static const char *const directions[] = { "normal", "reverse", "alternate", "alternate-reverse", NULL };
	static const char *const directions_written[] = { "normal", "reverse", "alternate", "alternate-reverse" };
	static const char *const fills[] = { "none", "forwards", "backwards", "both", NULL };
	static const char *const states[] = { "running", "paused", NULL };
	struct css_animation animation;
	const struct vm_string *timing;
	const char *fill;
	size_t start;
	int ease;
	int direction;
	int state;
	int count;
	int index;
	int error;

	count = css_animation_count(style);
	for (index = 0; index < count; index++) {
		if (index > 0) {
			error = computed_ascii(", ", out);
			if (error != 0)
				return error;
		}

		/* The parts that differ from their initial values (or that the name needs), a space between two. */
		css_animation_at(style, index, &animation);
		start = out->length;
		error = 0;
		timing = animation.timing;
		if (timing != NULL && vm_string_equal_ascii(timing, "ease"))
			timing = NULL;
		fill = animation.forwards && animation.backwards ? "both" : animation.forwards ? "forwards" :
		    animation.backwards ? "backwards" : NULL;
		ease = timing == NULL && animation.name != NULL && computed_name_is(animation.name, timings);
		direction = animation.direction != 0 || (animation.name != NULL && computed_name_is(animation.name, directions));
		if (fill == NULL && animation.name != NULL && computed_name_is(animation.name, fills))
			fill = "none";
		state = animation.paused || (animation.name != NULL && computed_name_is(animation.name, states));
		if (animation.duration != 0.0f || animation.delay != 0.0f) {
			error = computed_number(animation.duration, out);
			if (error == 0)
				error = computed_ascii("s", out);
		}
		if (error == 0 && (timing != NULL || ease)) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0 && timing != NULL)
				error = vm_string_append_units(timing, out);
			else if (error == 0)
				error = computed_ascii("ease", out);
		}
		if (error == 0 && animation.delay != 0.0f) {
			error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_number(animation.delay, out);
			if (error == 0)
				error = computed_ascii("s", out);
		}
		if (error == 0 && animation.iterations != 1.0f) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0 && animation.iterations < 0.0f)
				error = computed_ascii("infinite", out);
			else if (error == 0)
				error = computed_number(animation.iterations, out);
		}
		if (error == 0 && direction) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_ascii(directions_written[animation.direction & 3], out);
		}
		if (error == 0 && fill != NULL) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_ascii(fill, out);
		}
		if (error == 0 && state) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_ascii(animation.paused ? "paused" : "running", out);
		}

		/* The name last; none when nothing else was written. */
		if (error == 0 && animation.name != NULL) {
			if (out->length > start)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = vm_string_append_units(animation.name, out);
		} else if (error == 0 && out->length == start) {
			error = computed_ascii("none", out);
		}
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Finds the item of a list kept as its items joined by ", " that an index falls on (the list repeats from its start; a comma
 * inside parentheses does not end an item): its first unit and how many units it has.
 */
static void
computed_list_item(
	const struct vm_string *list,
	size_t index,
	size_t *first,
	size_t *length)
{
	size_t items;
	size_t at;
	size_t depth;
	size_t end;
	unsigned unit;

	/* How many items there are, then which one the index falls on. */
	items = 1;
	depth = 0;
	for (at = 0; at < list->length; at++) {
		unit = vm_string_at(list, at);
		if (unit == '(')
			depth++;
		else if (unit == ')' && depth > 0)
			depth--;
		else if (unit == ',' && depth == 0)
			items++;
	}
	index %= items;

	/* The item's units, without the space after the comma before it. */
	*first = 0;
	depth = 0;
	for (at = 0; at < list->length && index > 0; at++) {
		unit = vm_string_at(list, at);
		if (unit == '(')
			depth++;
		else if (unit == ')' && depth > 0)
			depth--;
		else if (unit == ',' && depth == 0 && --index == 0)
			*first = at + 1U;
	}
	while (*first < list->length && vm_string_at(list, *first) == ' ')
		(*first)++;
	depth = 0;
	for (end = *first; end < list->length; end++) {
		unit = vm_string_at(list, end);
		if (unit == '(')
			depth++;
		else if (unit == ')' && depth > 0)
			depth--;
		else if (unit == ',' && depth == 0)
			break;
	}
	*length = end - *first;
}

/*
 * Writes one item of a transition longhand's list (its initial value when the style has no list), after a space when something
 * is written before it in the transition; when it is the initial value and not wanted, nothing.
 */
static int
computed_transition_part(
	const struct vm_string *list,
	size_t index,
	const char *initial,
	int wanted,
	size_t start,
	struct wb_units *out)
{
	uint16_t unit;
	size_t first;
	size_t length;
	size_t at;
	int error;

	/* The item, and whether it is the initial value. */
	first = 0;
	length = strlen(initial);
	if (list != NULL) {
		computed_list_item(list, index, &first, &length);
		for (at = 0; at < length && initial[at] != '\0'; at++) {
			if (vm_string_at(list, first + at) != (unsigned char)initial[at])
				break;
		}
		wanted = wanted || at != length || initial[at] != '\0';
	}
	if (!wanted)
		return 0;

	/* The space, then the item's units. */
	error = out->length > start ? computed_ascii(" ", out) : 0;
	if (error != 0 || list == NULL)
		return error == 0 ? computed_ascii(initial, out) : error;
	for (at = 0; at < length && error == 0; at++) {
		unit = vm_string_at(list, first + at);
		error = wb_units_append(out, &unit, 1);
	}
	return error;
}

/*
 * Writes the transition shorthand as Chromium does: for each transition (as many as transition-property lists, ", " between
 * two), its property, duration, timing function, delay and behavior, each left out when it has its initial value (the duration
 * is kept when the delay is written, as the first time is the duration), and all when every one is left out.
 */
static int
computed_transition(
	const struct css_style *style,
	struct wb_units *out)
{
	size_t first;
	size_t length;
	size_t count;
	size_t index;
	size_t start;
	int delayed;
	int error;

	/* How many transitions there are: the items of the property list. */
	count = 1;
	if (style->transition_property != NULL) {
		for (index = 0; index < style->transition_property->length; index++) {
			if (vm_string_at(style->transition_property, index) == ',')
				count++;
		}
	}
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (index > 0)
			error = computed_ascii(", ", out);
		if (error != 0)
			break;

		/* Whether the delay is written decides whether the duration is. */
		start = out->length;
		delayed = 0;
		if (style->transition_delay != NULL) {
			computed_list_item(style->transition_delay, index, &first, &length);
			delayed = !(length == 2 && vm_string_at(style->transition_delay, first) == '0' &&
			    vm_string_at(style->transition_delay, first + 1U) == 's');
		}

		/* The parts that differ from their initial values; all when there is none. */
		error = computed_transition_part(style->transition_property, index, "all", 0, start, out);
		if (error == 0)
			error = computed_transition_part(style->transition_duration, index, "0s", delayed, start, out);
		if (error == 0)
			error = computed_transition_part(style->transition_timing, index, "ease", 0, start, out);
		if (error == 0)
			error = computed_transition_part(style->transition_delay, index, "0s", 0, start, out);
		if (error == 0)
			error = computed_transition_part(style->transition_behavior, index, "normal", 0, start, out);

		if (error == 0 && out->length == start)
			error = computed_ascii("all", out);
	}
	return error;
}

/* Writes color-scheme: normal, or light, dark or light dark, with only after them (another name the property was given is not kept). */
static int
computed_color_scheme(
	int bits,
	struct wb_units *out)
{
	const char *text;

	if ((bits & (CSS_COLOR_SCHEME_LIGHT | CSS_COLOR_SCHEME_DARK)) == 0)
		return computed_ascii("normal", out);
	if ((bits & CSS_COLOR_SCHEME_LIGHT) != 0 && (bits & CSS_COLOR_SCHEME_DARK) != 0 && (bits & CSS_COLOR_SCHEME_DARK_FIRST) != 0)
		text = (bits & CSS_COLOR_SCHEME_ONLY) != 0 ? "dark light only" : "dark light";
	else if ((bits & CSS_COLOR_SCHEME_LIGHT) != 0 && (bits & CSS_COLOR_SCHEME_DARK) != 0)
		text = (bits & CSS_COLOR_SCHEME_ONLY) != 0 ? "light dark only" : "light dark";
	else if ((bits & CSS_COLOR_SCHEME_LIGHT) != 0)
		text = (bits & CSS_COLOR_SCHEME_ONLY) != 0 ? "light only" : "light";
	else
		text = (bits & CSS_COLOR_SCHEME_ONLY) != 0 ? "dark only" : "dark";
	return computed_ascii(text, out);
}

/* Writes scroll-snap-type: none, or the axis and then mandatory (proximity, the default, is left out). */
static int
computed_scroll_snap_type(
	const struct css_style *style,
	struct wb_units *out)
{
	static const char *const axes[] = { "none", "x", "y", "block", "inline", "both" };
	int error;

	/* The axis, none without one. */
	error = computed_ascii(axes[style->scroll_snap_type & CSS_SNAP_AXIS], out);
	if (error != 0)
		return error;
	if ((style->scroll_snap_type & CSS_SNAP_MANDATORY) == 0)
		return 0;

	/* The strictness that is not the default. */
	error = computed_ascii(" mandatory", out);
	if (error != 0)
		return error;

	/* Succeeded: the type is written. */
	return 0;
}

/* Writes scroll-snap-align: the block keyword, then the inline one when it differs. */
static int
computed_scroll_snap_align(
	const struct css_style *style,
	struct wb_units *out)
{
	static const char *const names[] = { "none", "start", "end", "center" };
	uint16_t space;
	int error;

	/* The block keyword. */
	error = computed_ascii(names[style->scroll_snap_align[0]], out);
	if (error != 0)
		return error;
	if (style->scroll_snap_align[0] == style->scroll_snap_align[1])
		return 0;

	/* The inline one after a space. */
	space = (uint16_t)' ';
	error = wb_units_append(out, &space, 1);
	if (error != 0)
		return error;
	error = computed_ascii(names[style->scroll_snap_align[1]], out);
	if (error != 0)
		return error;

	/* Succeeded: both are written. */
	return 0;
}

/* Writes touch-action: auto, none or manipulation alone, else the pan-x group, the pan-y group, then pinch-zoom, separated by spaces. */
static int
computed_touch_action(
	const struct css_style *style,
	struct wb_units *out)
{
	static const struct {
		unsigned bit;
		const char *name;
	} names[] = {
		{ CSS_TOUCH_ACTION_PAN_X, "pan-x" },
		{ CSS_TOUCH_ACTION_PAN_LEFT, "pan-left" },
		{ CSS_TOUCH_ACTION_PAN_RIGHT, "pan-right" },
		{ CSS_TOUCH_ACTION_PAN_Y, "pan-y" },
		{ CSS_TOUCH_ACTION_PAN_UP, "pan-up" },
		{ CSS_TOUCH_ACTION_PAN_DOWN, "pan-down" },
		{ CSS_TOUCH_ACTION_PINCH_ZOOM, "pinch-zoom" }
	};
	uint16_t space;
	unsigned bits;
	size_t index;
	int written;
	int error;

	/* The keywords that stand alone. */
	bits = style->touch_action;
	if (bits == 0U)
		return computed_ascii("auto", out);
	if ((bits & CSS_TOUCH_ACTION_NONE) != 0U)
		return computed_ascii("none", out);
	if ((bits & CSS_TOUCH_ACTION_MANIPULATION) != 0U)
		return computed_ascii("manipulation", out);

	/* Each combinable keyword in the order of its group. */
	space = (uint16_t)' ';
	written = 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if ((bits & names[index].bit) == 0U)
			continue;
		if (written) {
			error = wb_units_append(out, &space, 1);
			if (error != 0)
				return error;
		}
		error = computed_ascii(names[index].name, out);
		if (error != 0)
			return error;
		written = 1;
	}

	/* Succeeded: the keywords are appended. */
	return 0;
}

/* Writes a computed length: pixels, a percentage (with the pixels calc() added), or a keyword. */
static int
computed_length(
	const struct css_length *length,
	struct wb_units *out)
{
	int error;

	/* Serializes the computed unit without resolving percentage dependence. */
	switch (length->unit) {
	case CSS_UNIT_PX:
		error = computed_pixels(length->value, out);
		break;
	case CSS_UNIT_PERCENT:
		error = computed_write_percent(length, out);
		break;
	case CSS_UNIT_CALC:
		error = computed_write_calc((uint32_t)length->value, out);
		break;
	case CSS_UNIT_CALC_MIX:
		error = computed_write_calc_mix((uint32_t)length->value, length->offset, out);
		break;
	case CSS_UNIT_AUTO:
		error = computed_ascii("auto", out);
		break;
	case CSS_UNIT_NONE:
		error = computed_ascii("none", out);
		break;
	case CSS_UNIT_NORMAL:
		error = computed_ascii("normal", out);
		break;
	case CSS_UNIT_NUMBER:
		error = computed_number(length->value, out);
		break;
	case CSS_UNIT_MAX_CONTENT:
		error = computed_ascii("max-content", out);
		break;
	case CSS_UNIT_MIN_CONTENT:
		error = computed_ascii("min-content", out);
		break;
	case CSS_UNIT_CONTENT:
		error = computed_ascii("content", out);
		break;
	case CSS_UNIT_STRETCH:
		error = computed_ascii("stretch", out);
		break;
	default:
		error = computed_ascii("fit-content", out);
		break;
	}

	/* Propagates a failed append to the computed string. */
	if (error != 0)
		return error;

	/* Succeeded: the complete length or keyword is appended. */
	return 0;
}

/* Appends one noninitial computed shorthand component. */
static int
computed_decoration_append(struct wb_units *out, const struct wb_units *part)
{
	int error;

	if (part->length == 0U)
		return 0;
	if (out->length != 0U) {
		error = computed_ascii(" ", out);
		if (error != 0)
			return error;
	}
	return wb_units_append(out, part->data, part->length);
}

/* Serializes backdrop-filter as its functions (blur in px, hue-rotate in deg, the others as numbers), or none. */
static int
computed_backdrop_filter(
	const struct css_style *style,
	struct wb_units *out)
{
	return computed_filter_list(style, style->backdrop_filters, style->backdrop_filter_count, style->current_backdrops,
	    CSS_COLOR_SLOT_BACKDROP_SHADOW, out);
}

/*
 * Serializes a filter list of a style (current: which items' drop shadows were currentcolor, bit n the n-th's; slot: the
 * slot of the first item's color).
 */
static int
computed_filter_list(
	const struct css_style *style,
	const struct css_filter *filters,
	int count,
	unsigned current,
	int slot,
	struct wb_units *out)
{
	static const char *const names[] = {
		"blur", "brightness", "contrast", "grayscale", "hue-rotate", "invert", "opacity", "saturate", "sepia", "drop-shadow", "url"
	};
	const struct css_filter *filter;
	int index;
	int error;

	/* No function. */
	if (count == 0)
		return computed_ascii("none", out);
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		filter = &filters[index];
		if (index != 0)
			error = computed_ascii(" ", out);
		if (error == 0 && filter->kind == CSS_FILTER_URL) {
			error = computed_write_url(filter->url, out);
			continue;
		}
		if (error == 0)
			error = computed_ascii(names[filter->kind], out);
		if (error == 0)
			error = computed_ascii("(", out);
		if (error == 0 && filter->kind == CSS_FILTER_DROP_SHADOW) {
			error = computed_slot_keyed_color(style, slot + index, filter->color,
			    index < CSS_FILTERS && (current & (1U << index)) != 0U, out);
			if (error == 0)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_pixels(filter->dx, out);
			if (error == 0)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_pixels(filter->dy, out);
			if (error == 0)
				error = computed_ascii(" ", out);
			if (error == 0)
				error = computed_pixels(filter->blur, out);
		} else if (error == 0 && filter->kind == CSS_FILTER_BLUR)
			error = computed_pixels(filter->amount, out);
		else if (error == 0 && filter->kind == CSS_FILTER_HUE_ROTATE) {
			error = computed_number(filter->amount, out);
			if (error == 0)
				error = computed_ascii("deg", out);
		} else if (error == 0)
			error = computed_number(filter->amount, out);
		if (error == 0)
			error = computed_ascii(")", out);
	}
	return error;
}

/* Serializes the text shadows in their declared order, each as its color (currentcolor the color) and its offsets and blur in pixels, or none. */
static int
computed_text_shadow(
	const struct css_style *style,
	struct wb_units *out)
{
	const struct css_shadow *shadow;
	int index;
	int error;

	/* No shadow. */
	if (style->text_shadow_count <= 0)
		return computed_ascii("none", out);

	/* Each shadow, separated by a comma: the color, then the three lengths. */
	error = 0;
	for (index = 0; index < style->text_shadow_count && error == 0; index++) {
		shadow = &style->text_shadows[index];
		if (index != 0)
			error = computed_ascii(", ", out);
		if (error == 0) {
			error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_SHADOW + index,
			    shadow->color == CSS_CURRENT_COLOR ? style->color : shadow->color, shadow->color == CSS_CURRENT_COLOR, out);
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->x, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->y, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->blur, out);
	}
	return error;
}

/*
 * Serializes the box shadows in their declared order, each as its color, its
 * offset, blur and spread in pixels and inset last, or none.
 */
static int
computed_box_shadow(
	const struct css_style *style,
	struct wb_units *out)
{
	const struct css_shadow *shadow;
	double blur;
	int index;
	int error;

	/* No shadow. */
	if (style->shadows == NULL || style->shadow_count <= 0)
		return computed_ascii("none", out);

	/* Each shadow, separated by a comma. */
	error = 0;
	for (index = 0; index < style->shadow_count && error == 0; index++) {
		shadow = &style->shadows[index];
		if (index != 0)
			error = computed_ascii(", ", out);

		/* The color, then the offsets, the blur (never negative) and the spread. */
		if (error == 0) {
			error = computed_slot_color(style, CSS_COLOR_SLOT_BOX_SHADOW + index, shadow->color,
			    (style->current_shadows & (1U << index)) != 0U, out);
		}
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->x, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->y, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		blur = shadow->blur < 0.0f ? 0.0 : (double)shadow->blur;
		if (error == 0)
			error = computed_pixels(blur, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		if (error == 0)
			error = computed_pixels(shadow->spread, out);
		if (error == 0 && shadow->inset)
			error = computed_ascii(" inset", out);
	}
	return error;
}

/* Serializes the four cascaded decoration longhands as a computed shorthand. */
static int
computed_decoration(const struct css_style *style, struct wb_units *out)
{
	struct wb_units parts[4];
	size_t index;
	int error;

	for (index = 0U; index < 4U; index++)
		wb_units_init(&parts[index]);
	error = css_decoration_line_serialize(style->text_decoration_line, &parts[0]);
	if (error != 0)
		goto cleanup;
	if (style->text_decoration_thickness_kind == 1)
		error = computed_ascii("from-font", &parts[1]);
	else if (style->text_decoration_thickness_kind == 2)
		error = computed_length(&style->text_decoration_thickness, &parts[1]);
	if (error != 0)
		goto cleanup;
	error = computed_name(computed_decoration_styles, 5, style->text_decoration_style, &parts[2]);
	if (error != 0)
		goto cleanup;
	if (!style->text_decoration_current_color) {
		error = computed_slot_color(style, CSS_COLOR_SLOT_TEXT_DECORATION, style->text_decoration_color, 0, &parts[3]);
		if (error != 0)
			goto cleanup;
	}

	/* None stands alone when every other component has its initial value. */
	if (style->text_decoration_line != 0 ||
	    (style->text_decoration_thickness_kind == 0 &&
	    style->text_decoration_style == CSS_DECORATION_SOLID &&
	    style->text_decoration_current_color)) {
		error = computed_decoration_append(out, &parts[0]);
		if (error != 0)
			goto cleanup;
	}
	if (style->text_decoration_thickness_kind != 0) {
		error = computed_decoration_append(out, &parts[1]);
		if (error != 0)
			goto cleanup;
	}
	if (style->text_decoration_style != CSS_DECORATION_SOLID) {
		error = computed_decoration_append(out, &parts[2]);
		if (error != 0)
			goto cleanup;
	}
	if (!style->text_decoration_current_color)
		error = computed_decoration_append(out, &parts[3]);

cleanup:
	for (index = 0U; index < 4U; index++)
		wb_units_release(&parts[index]);
	return error;
}

/* Writes text-emphasis-style: none, the string in quotes, or the shape, open before it (filled is not written). */
static int
computed_emphasis_style(
	const struct css_style *style,
	struct wb_units *out)
{
	static const char *const shapes[] = { "dot", "circle", "double-circle", "triangle", "sesame" };
	int mark;
	int error;

	/* None, or the string. */
	mark = style->text_emphasis_mark;
	if (mark == CSS_EMPHASIS_NONE)
		return computed_ascii("none", out);
	if (mark == CSS_EMPHASIS_STRING) {
		error = computed_ascii("\"", out);
		if (error == 0)
			error = computed_write_string_body(style->text_emphasis_text, out);
		if (error == 0)
			error = computed_ascii("\"", out);
		return error;
	}

	/* A shape; one not named is the writing mode's. */
	if (mark == CSS_EMPHASIS_AUTO)
		mark = style->writing_mode == CSS_WRITING_HORIZONTAL_TB ? CSS_EMPHASIS_DOT : CSS_EMPHASIS_SESAME;
	if (style->text_emphasis_open) {
		error = computed_ascii("open ", out);
		if (error != 0)
			return error;
	}
	return computed_ascii(shapes[mark - CSS_EMPHASIS_DOT], out);
}

/* Writes a number of pixels ("12px", "12.5px"). */
static int
computed_pixels(
	double value,
	struct wb_units *out)
{
	int error;

	/* The number and the unit. */
	error = computed_number(value / (double)computed_zoom, out);
	if (error != 0)
		return error;
	error = computed_ascii("px", out);
	if (error != 0)
		return error;

	/* Succeeded: the pixels are written. */
	return 0;
}

/*
 * Writes a number as other browsers write the ones of CSS: at most six
 * significant digits and no trailing zeros, so a whole number below a
 * million has no point and a larger or a smaller one takes an exponent
 * ("1e+06", "3.40282e+38", "1e-07").
 */
static int
computed_number(
	double value,
	struct wb_units *out)
{
	char text[64];

	/* Negative zero, or a number that is not one, is 0. */
	if (value == 0.0 || value != value)
		value = 0.0;

	/* Six significant digits, or as many as give the number back. */
	snprintf(text, sizeof(text), "%.*g", computed_exact ? 17 : 6, value);

	/*
	 * A computed value keeps its digits: a whole number is written in full, and another with as many digits as give
	 * back the number the style holds.
	 */
	if (computed_plain && value == floor(value) && fabs(value) < 1e15)
		snprintf(text, sizeof(text), "%.0f", value);
	else if (computed_plain && !computed_exact && (float)strtod(text, NULL) != (float)value)
		snprintf(text, sizeof(text), "%.9g", value);

	/* Succeeded: the text. */
	return computed_ascii(text, out);
}

/* Writes an integer with all of its digits ("2147483647"). */
static int
computed_integer(
	int value,
	struct wb_units *out)
{
	char text[16];

	/* The digits. */
	snprintf(text, sizeof(text), "%d", value);

	/* Succeeded: the text. */
	return computed_ascii(text, out);
}

/* Writes -webkit-line-clamp: none, or its count of lines, a large one in exponent form as other browsers write it. */
static int
computed_line_clamp(
	int count,
	struct wb_units *out)
{
	char text[32];
	int error;

	/* No clamp. */
	if (count == 0) {
		error = computed_ascii("none", out);
		return error;
	}

	/* A count of a million or more is written with six significant digits. */
	if (count >= 1000000)
		snprintf(text, sizeof(text), "%.6g", (double)count);
	else
		snprintf(text, sizeof(text), "%d", count);

	/* Succeeded: the text. */
	error = computed_ascii(text, out);
	return error;
}

/*
 * Writes a property's color: in the space it was written in when the style has it (the property's slot, or color's for
 * currentcolor), else as rgb() or rgba().
 */
static int
computed_slot_color(
	const struct css_style *style,
	int slot,
	uint32_t color,
	int current,
	struct wb_units *out)
{
	int handled;
	int error;

	error = css_computed_spaced_color(style, slot, color, current, out, &handled);
	if (error != 0 || handled)
		return error;
	return computed_color(color, out);
}

/* Writes a property's color as computed_slot_color() does, but as the keyword currentcolor for the key of a transition. */
static int
computed_slot_keyed_color(
	const struct css_style *style,
	int slot,
	uint32_t color,
	int current,
	struct wb_units *out)
{
	if (computed_keying && current)
		return computed_ascii("currentcolor", out);
	return computed_slot_color(style, slot, color, current, out);
}

/*
 * Writes a color as rgb(r, g, b), or rgba(r, g, b, a) when it is not
 * opaque, the alpha with the fewest decimals that stand for its byte.
 */
static int
computed_color(
	uint32_t color,
	struct wb_units *out)
{
	char text[64];
	unsigned alpha;
	unsigned back;
	double fraction;
	double rounded;
	double scale;
	int digits;

	/* An opaque color. */
	alpha = (color >> 24) & 0xffU;
	if (alpha == 0xffU) {
		snprintf(text, sizeof(text), "rgb(%u, %u, %u)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU),
		    (unsigned)(color & 0xffU));
		return computed_ascii(text, out);
	}

	/* The shortest fraction (up to three decimals) whose byte is the alpha's. */
	fraction = alpha / 255.0;
	rounded = fraction;
	for (digits = 1; digits <= 3; digits++) {
		scale = pow(10.0, digits);
		rounded = floor(fraction * scale + 0.5) / scale;
		back = (unsigned)floor(rounded * 255.0 + 0.5);
		if (back == alpha)
			break;
	}

	/* The fraction found, or the one of three decimals. */
	fraction = rounded;

	/* Succeeded: the color with its alpha. */
	snprintf(text, sizeof(text), "rgba(%u, %u, %u, %g)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU),
	    (unsigned)(color & 0xffU), fraction);
	return computed_ascii(text, out);
}

/* Writes names joined by spaces, each as an identifier is written (with its escapes). */
static int
computed_names(
	const struct vm_string *names,
	struct wb_units *out)
{
	struct wb_units word;
	uint16_t unit;
	size_t index;
	int error;

	/* Each name up to its space, and the space. */
	wb_units_init(&word);
	error = 0;
	for (index = 0; error == 0 && index < names->length; index++) {
		unit = vm_string_at(names, index);
		if (unit != ' ') {
			error = wb_units_append(&word, &unit, 1);
			continue;
		}
		error = css_serialize_ident_units(word.data, word.length, out);
		if (error == 0)
			error = computed_ascii(" ", out);
		word.length = 0;
	}

	/* The last one. */
	if (error == 0)
		error = css_serialize_ident_units(word.data, word.length, out);
	wb_units_release(&word);
	return error;
}

/* Appends ASCII characters. */
static int
computed_ascii(
	const char *ascii,
	struct wb_units *out)
{
	uint16_t unit;
	size_t index;
	int error;

	/* Each character. */
	for (index = 0; ascii[index] != '\0'; index++) {
		unit = (uint16_t)(unsigned char)ascii[index];
		error = wb_units_append(out, &unit, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the characters are appended. */
	return 0;
}

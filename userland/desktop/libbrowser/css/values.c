/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CSS values: the property table, the parsing of a declaration's value
 * into one or more longhand declarations, colors and lengths.
 */

#include "css/internal.h"
#include "base/thread.h"
#include "svg/svg-pathdata.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

/* The widest supported shorthand expands border into its twelve longhands and the five of the border image. */
#define VALUES_EXPANSION_MAX	24

/* The slots of the property name index: a power of two, over three times the names. */
#define VALUES_NAME_SLOTS	2048U

/* values_border's side for a logical side: this plus 0 to 3 (inline-start, inline-end, block-start, block-end). */
#define VALUES_LOGICAL_SIDE	4

/* The largest border image component: the largest length in pixels a page lays out (as browsers clamp it). */
#define VALUES_BORDER_IMAGE_LARGEST	33554428.0

/*
 * The deepest nesting of functions and parentheses in a value that is
 * parsed, and the deepest in a calculation counted from its outermost math
 * function.  The parsers follow the nesting by recursion, so it is bounded.
 */
#define VALUES_NEST_MAX		128U
#define VALUES_MATH_NEST_MAX	100U

/* The most arguments of a math function that is evaluated at once. */
#define VALUES_FIXED_ARGUMENTS	32U

/* The greatest angle in degrees, or percentage, css_parse_angle_component gives. */
#define VALUES_ANGLE_MAX	33554432.0

/*
 * Where the areas form of grid-template is in a row: before it, after its
 * leading line names, after its string, after its size, or after its
 * trailing line names (the next row may still have leading ones).
 */
enum values_row_state {
	VALUES_ROW_START,
	VALUES_ROW_LEADING_NAMES,
	VALUES_ROW_STRING,
	VALUES_ROW_SIZE,
	VALUES_ROW_TRAILING_NAMES
};

/* The shorthands this pass expands (numbered after the longhands). */
enum values_shorthand {
	SHORT_MARGIN = CSS_PROP_COUNT,
	SHORT_PADDING,
	SHORT_BORDER,
	SHORT_BORDER_TOP,
	SHORT_BORDER_RIGHT,
	SHORT_BORDER_BOTTOM,
	SHORT_BORDER_LEFT,
	SHORT_BORDER_INLINE_START,
	SHORT_BORDER_INLINE_END,
	SHORT_BORDER_BLOCK_START,
	SHORT_BORDER_BLOCK_END,
	SHORT_BORDER_WIDTH,
	SHORT_BORDER_STYLE,
	SHORT_BORDER_COLOR,
	SHORT_BACKGROUND,
	SHORT_BACKGROUND_POSITION,
	SHORT_BACKGROUND_SIZE,
	SHORT_WEBKIT_BACKGROUND_SIZE,
	SHORT_FONT,
	SHORT_FONT_VARIANT,
	SHORT_TEXT_DECORATION,
	SHORT_TEXT_EMPHASIS,
	SHORT_WHITE_SPACE,
	SHORT_TEXT_WRAP,
	SHORT_TEXT_BOX,
	SHORT_LIST_STYLE,
	SHORT_MARGIN_INLINE,
	SHORT_MARGIN_BLOCK,
	SHORT_PADDING_INLINE,
	SHORT_PADDING_BLOCK,
	SHORT_INSET,
	SHORT_INSET_INLINE,
	SHORT_INSET_BLOCK,
	SHORT_FLEX,
	SHORT_FLEX_FLOW,
	SHORT_GAP,
	SHORT_MARKER,
	SHORT_COLUMNS,
	SHORT_WEBKIT_COLUMN_BREAK_BEFORE,
	SHORT_WEBKIT_COLUMN_BREAK_AFTER,
	SHORT_WEBKIT_COLUMN_BREAK_INSIDE,
	SHORT_BORDER_RADIUS,
	SHORT_RADIUS_TOP_LEFT,
	SHORT_RADIUS_TOP_RIGHT,
	SHORT_RADIUS_BOTTOM_RIGHT,
	SHORT_RADIUS_BOTTOM_LEFT,
	SHORT_RADIUS_START_START,
	SHORT_RADIUS_START_END,
	SHORT_RADIUS_END_END,
	SHORT_RADIUS_END_START,
	SHORT_OUTLINE,
	SHORT_TEXT_STROKE,
	SHORT_GRID_COLUMN,
	SHORT_GRID_ROW,
	SHORT_GRID_AREA,
	SHORT_GRID_TEMPLATE,
	SHORT_GRID,
	SHORT_PLACE_ITEMS,
	SHORT_PLACE_SELF,
	SHORT_PLACE_CONTENT,
	SHORT_POSITION_TRY,
	SHORT_CONTAINER,
	SHORT_BORDER_SPACING,
	SHORT_OVERFLOW,
	SHORT_OVERSCROLL,
	SHORT_TRANSFORM,
	SHORT_TRANSFORM_ORIGIN,
	SHORT_ASPECT_RATIO,
	SHORT_OBJECT_POSITION,
	SHORT_PERSPECTIVE_ORIGIN,
	SHORT_BORDER_INLINE,
	SHORT_BORDER_BLOCK,
	SHORT_BORDER_INLINE_WIDTH,
	SHORT_BORDER_INLINE_STYLE,
	SHORT_BORDER_INLINE_COLOR,
	SHORT_BORDER_BLOCK_WIDTH,
	SHORT_BORDER_BLOCK_STYLE,
	SHORT_BORDER_BLOCK_COLOR,
	SHORT_ANIMATION,
	SHORT_TRANSLATE,
	SHORT_ROTATE,
	SHORT_SCALE,
	SHORT_TRANSITION,
	SHORT_MASK,
	SHORT_WEBKIT_MASK,
	SHORT_MASK_POSITION,
	SHORT_WEBKIT_MASK_POSITION,
	SHORT_MASK_SIZE,
	SHORT_WEBKIT_MASK_CLIP,
	SHORT_WEBKIT_MASK_ORIGIN,
	SHORT_WEBKIT_MASK_COMPOSITE,
	SHORT_BORDER_IMAGE,
	SHORT_OFFSET_POSITION,
	SHORT_OFFSET_ANCHOR,
	SHORT_OFFSET,
	SHORT_SCROLL_MARGIN,
	SHORT_SCROLL_PADDING,
	SHORT_SCROLL_MARGIN_INLINE,
	SHORT_SCROLL_MARGIN_BLOCK,
	SHORT_SCROLL_PADDING_INLINE,
	SHORT_SCROLL_PADDING_BLOCK,
	SHORT_COLUMN_RULE,
	SHORT_CONTAIN_INTRINSIC_SIZE,
	/* The scroll timelines' shorthands (values_timeline_property()). */
	SHORT_ANIMATION_RANGE,
	SHORT_SCROLL_TIMELINE,
	SHORT_VIEW_TIMELINE
};

/*
 * The room of the cells of a grid-template-areas value while it is read: how
 * many cells the arena's run holds (0 before the first).
 */
struct values_area_room {
	size_t room;
};

/*
 * One property name and its number (a longhand or a shorthand).
 */
struct values_name {
	const char *name;
	int property;
};

/* An alias among the property names and the standard name it stands for. */
struct values_alias {
	const char *alias;
	const char *standard;
};

/*
 * One keyword of a property and the value it stands for.
 */
struct values_keyword {
	const char *name;
	int value;
};

/*
 * The values one layer of a background shorthand stands for, as the
 * shorthand reads them: every longhand has its initial value until the
 * layer names it.
 */
struct values_bg_layer {
	struct css_value color;
	struct css_value image;
	struct css_value repeat;
	struct css_value attachment;
	struct css_value clip;
	struct css_value x;
	struct css_value y;
	struct css_value width;
	struct css_value height;

	/* The box the layer is placed in. */
	struct css_value origin;

	/* A mask's own: its compositing operator and mode (clip holds its clip box). */
	struct css_value composite;
	struct css_value mode;
};

/*
 * What a layer being read belongs to: a background, the first layer of a mask,
 * or a later layer of a mask, where a function that makes an image and is not
 * read here is a layer of no image.
 */
enum values_layer_kind {
	VALUES_LAYER_BACKGROUND,
	VALUES_LAYER_MASK,
	VALUES_LAYER_MASK_LATER,
	VALUES_LAYER_WEBKIT_MASK,
	VALUES_LAYER_WEBKIT_MASK_LATER
};

/*
 * One operand of a calculation while it is read: a plain number, or a sum
 * of lengths.
 */
struct values_term {
	int is_number;
	float number;
	struct css_calc_sum sum;
};

/*
 * A named color and its RGB value.
 */
struct values_color {
	const char *name;
	uint32_t rgb;
};

/* The property names this pass knows. */
static const struct values_name values_names[] = {
	{ "display", CSS_PROP_DISPLAY },
	{ "position", CSS_PROP_POSITION },
	{ "float", CSS_PROP_FLOAT },
	{ "visibility", CSS_PROP_VISIBILITY },
	{ "width", CSS_PROP_WIDTH },
	{ "height", CSS_PROP_HEIGHT },
	{ "min-width", CSS_PROP_MIN_WIDTH },
	{ "max-width", CSS_PROP_MAX_WIDTH },
	{ "min-height", CSS_PROP_MIN_HEIGHT },
	{ "max-height", CSS_PROP_MAX_HEIGHT },
	{ "margin-top", CSS_PROP_MARGIN_TOP },
	{ "margin-right", CSS_PROP_MARGIN_RIGHT },
	{ "margin-bottom", CSS_PROP_MARGIN_BOTTOM },
	{ "margin-left", CSS_PROP_MARGIN_LEFT },
	{ "padding-top", CSS_PROP_PADDING_TOP },
	{ "padding-right", CSS_PROP_PADDING_RIGHT },
	{ "padding-bottom", CSS_PROP_PADDING_BOTTOM },
	{ "padding-left", CSS_PROP_PADDING_LEFT },
	{ "border-top-width", CSS_PROP_BORDER_TOP_WIDTH },
	{ "border-right-width", CSS_PROP_BORDER_RIGHT_WIDTH },
	{ "border-bottom-width", CSS_PROP_BORDER_BOTTOM_WIDTH },
	{ "border-left-width", CSS_PROP_BORDER_LEFT_WIDTH },
	{ "border-top-style", CSS_PROP_BORDER_TOP_STYLE },
	{ "border-right-style", CSS_PROP_BORDER_RIGHT_STYLE },
	{ "border-bottom-style", CSS_PROP_BORDER_BOTTOM_STYLE },
	{ "border-left-style", CSS_PROP_BORDER_LEFT_STYLE },
	{ "border-top-color", CSS_PROP_BORDER_TOP_COLOR },
	{ "border-right-color", CSS_PROP_BORDER_RIGHT_COLOR },
	{ "border-bottom-color", CSS_PROP_BORDER_BOTTOM_COLOR },
	{ "border-left-color", CSS_PROP_BORDER_LEFT_COLOR },
	{ "color", CSS_PROP_COLOR },
	{ "background-color", CSS_PROP_BACKGROUND_COLOR },
	{ "background-image", CSS_PROP_BACKGROUND_IMAGE },
	{ "background-repeat", CSS_PROP_BACKGROUND_REPEAT },
	{ "background-attachment", CSS_PROP_BACKGROUND_ATTACHMENT },
	{ "background-clip", CSS_PROP_BACKGROUND_CLIP },
	{ "-webkit-background-clip", CSS_PROP_BACKGROUND_CLIP },
	{ "background-origin", CSS_PROP_BACKGROUND_ORIGIN },
	{ "-webkit-background-origin", CSS_PROP_BACKGROUND_ORIGIN },
	{ "background-position-x", CSS_PROP_BACKGROUND_POSITION_X },
	{ "background-position-y", CSS_PROP_BACKGROUND_POSITION_Y },
	{ "font-size", CSS_PROP_FONT_SIZE },
	{ "font-weight", CSS_PROP_FONT_WEIGHT },
	{ "font-style", CSS_PROP_FONT_STYLE },
	{ "font-family", CSS_PROP_FONT_FAMILY },
	{ "line-height", CSS_PROP_LINE_HEIGHT },
	{ "text-align", CSS_PROP_TEXT_ALIGN },
	{ "text-align-last", CSS_PROP_TEXT_ALIGN_LAST },
	{ "text-indent", CSS_PROP_TEXT_INDENT },
	{ "letter-spacing", CSS_PROP_LETTER_SPACING },
	{ "word-spacing", CSS_PROP_WORD_SPACING },
	{ "tab-size", CSS_PROP_TAB_SIZE },
	{ "perspective", CSS_PROP_PERSPECTIVE },
	{ "-webkit-perspective", CSS_PROP_PERSPECTIVE },
	{ "perspective-origin", SHORT_PERSPECTIVE_ORIGIN },
	{ "-webkit-perspective-origin", SHORT_PERSPECTIVE_ORIGIN },
	{ "white-space", SHORT_WHITE_SPACE },
	{ "white-space-collapse", CSS_PROP_WHITE_SPACE_COLLAPSE },
	{ "text-wrap", SHORT_TEXT_WRAP },
	{ "text-wrap-mode", CSS_PROP_TEXT_WRAP_MODE },
	{ "text-wrap-style", CSS_PROP_TEXT_WRAP_STYLE },
	{ "text-box", SHORT_TEXT_BOX },
	{ "text-box-trim", CSS_PROP_TEXT_BOX_TRIM },
	{ "text-box-edge", CSS_PROP_TEXT_BOX_EDGE },
	{ "text-spacing-trim", CSS_PROP_TEXT_SPACING_TRIM },
	{ "resize", CSS_PROP_RESIZE },
	{ "text-rendering", CSS_PROP_TEXT_RENDERING },
	{ "print-color-adjust", CSS_PROP_PRINT_COLOR_ADJUST },
	{ "-webkit-print-color-adjust", CSS_PROP_PRINT_COLOR_ADJUST },
	{ "-webkit-font-smoothing", CSS_PROP_FONT_SMOOTHING },
	{ "forced-color-adjust", CSS_PROP_FORCED_COLOR_ADJUST },
	{ "empty-cells", CSS_PROP_EMPTY_CELLS },
	{ "text-size-adjust", CSS_PROP_TEXT_SIZE_ADJUST },
	{ "-webkit-text-size-adjust", CSS_PROP_TEXT_SIZE_ADJUST },
	{ "text-transform", CSS_PROP_TEXT_TRANSFORM },
	{ "cursor", CSS_PROP_CURSOR },
	{ "pointer-events", CSS_PROP_POINTER_EVENTS },
	{ "user-select", CSS_PROP_USER_SELECT },
	{ "-webkit-user-select", CSS_PROP_USER_SELECT },
	{ "image-rendering", CSS_PROP_IMAGE_RENDERING },
	{ "text-decoration-line", CSS_PROP_TEXT_DECORATION_LINE },
	{ "text-decoration-style", CSS_PROP_TEXT_DECORATION_STYLE },
	{ "text-decoration-skip-ink", CSS_PROP_TEXT_DECORATION_SKIP_INK },
	{ "text-decoration-color", CSS_PROP_TEXT_DECORATION_COLOR },
	{ "text-decoration-thickness", CSS_PROP_TEXT_DECORATION_THICKNESS },
	{ "text-emphasis", SHORT_TEXT_EMPHASIS },
	{ "text-emphasis-style", CSS_PROP_TEXT_EMPHASIS_STYLE },
	{ "text-emphasis-color", CSS_PROP_TEXT_EMPHASIS_COLOR },
	{ "text-emphasis-position", CSS_PROP_TEXT_EMPHASIS_POSITION },
	{ "-webkit-text-emphasis", SHORT_TEXT_EMPHASIS },
	{ "-webkit-text-emphasis-style", CSS_PROP_TEXT_EMPHASIS_STYLE },
	{ "-webkit-text-emphasis-color", CSS_PROP_TEXT_EMPHASIS_COLOR },
	{ "-webkit-text-emphasis-position", CSS_PROP_TEXT_EMPHASIS_POSITION },
	{ "text-underline-offset", CSS_PROP_TEXT_UNDERLINE_OFFSET },
	{ "color-scheme", CSS_PROP_COLOR_SCHEME },
	{ "list-style-type", CSS_PROP_LIST_STYLE_TYPE },
	{ "list-style-position", CSS_PROP_LIST_STYLE_POSITION },
	{ "list-style-image", CSS_PROP_LIST_STYLE_IMAGE },
	{ "top", CSS_PROP_TOP },
	{ "right", CSS_PROP_RIGHT },
	{ "bottom", CSS_PROP_BOTTOM },
	{ "left", CSS_PROP_LEFT },
	{ "z-index", CSS_PROP_Z_INDEX },
	{ "anchor-name", CSS_PROP_ANCHOR_NAME },
	{ "position-anchor", CSS_PROP_POSITION_ANCHOR },
	{ "anchor-scope", CSS_PROP_ANCHOR_SCOPE },
	{ "position-area", CSS_PROP_POSITION_AREA },
	{ "clear", CSS_PROP_CLEAR },
	{ "overflow", SHORT_OVERFLOW },
	{ "transform", SHORT_TRANSFORM },
	{ "translate", SHORT_TRANSLATE },
	{ "rotate", SHORT_ROTATE },
	{ "offset-rotate", CSS_PROP_OFFSET_ROTATE },
	{ "offset-path", CSS_PROP_OFFSET_PATH },
	{ "offset-distance", CSS_PROP_OFFSET_DISTANCE },
	{ "offset-position", SHORT_OFFSET_POSITION },
	{ "offset-anchor", SHORT_OFFSET_ANCHOR },
	{ "offset", SHORT_OFFSET },
	{ "scale", SHORT_SCALE },
	{ "-webkit-transform", SHORT_TRANSFORM },
	{ "aspect-ratio", SHORT_ASPECT_RATIO },
	{ "object-fit", CSS_PROP_OBJECT_FIT },
	{ "overflow-anchor", CSS_PROP_OVERFLOW_ANCHOR },
	{ "backface-visibility", CSS_PROP_BACKFACE_VISIBILITY },
	{ "-webkit-backface-visibility", CSS_PROP_BACKFACE_VISIBILITY },
	{ "transform-style", CSS_PROP_TRANSFORM_STYLE },
	{ "-webkit-transform-style", CSS_PROP_TRANSFORM_STYLE },
	{ "object-position", SHORT_OBJECT_POSITION },
	{ "transform-origin", SHORT_TRANSFORM_ORIGIN },
	{ "-webkit-transform-origin", SHORT_TRANSFORM_ORIGIN },
	{ "transform-box", CSS_PROP_TRANSFORM_BOX },
	{ "overflow-x", CSS_PROP_OVERFLOW_X },
	{ "overflow-y", CSS_PROP_OVERFLOW_Y },
	{ "overflow-inline", CSS_PROP_OVERFLOW_INLINE },
	{ "overflow-block", CSS_PROP_OVERFLOW_BLOCK },
	{ "overscroll-behavior", SHORT_OVERSCROLL },
	{ "overscroll-behavior-x", CSS_PROP_OVERSCROLL_X },
	{ "overscroll-behavior-y", CSS_PROP_OVERSCROLL_Y },
	{ "overscroll-behavior-inline", CSS_PROP_OVERSCROLL_INLINE },
	{ "overscroll-behavior-block", CSS_PROP_OVERSCROLL_BLOCK },
	{ "scrollbar-width", CSS_PROP_SCROLLBAR_WIDTH },
	{ "scrollbar-gutter", CSS_PROP_SCROLLBAR_GUTTER },
	{ "scroll-behavior", CSS_PROP_SCROLL_BEHAVIOR },
	{ "box-sizing", CSS_PROP_BOX_SIZING },
	{ "content-visibility", CSS_PROP_CONTENT_VISIBILITY },
	{ "-webkit-box-sizing", CSS_PROP_BOX_SIZING },
	{ "box-decoration-break", CSS_PROP_BOX_DECORATION_BREAK },
	{ "-webkit-box-decoration-break", CSS_PROP_BOX_DECORATION_BREAK },
	{ "content", CSS_PROP_CONTENT },
	{ "quotes", CSS_PROP_QUOTES },
	{ "counter-reset", CSS_PROP_COUNTER_RESET },
	{ "counter-increment", CSS_PROP_COUNTER_INCREMENT },
	{ "counter-set", CSS_PROP_COUNTER_SET },
	{ "flex-direction", CSS_PROP_FLEX_DIRECTION },
	{ "-webkit-flex-direction", CSS_PROP_FLEX_DIRECTION },
	{ "flex-wrap", CSS_PROP_FLEX_WRAP },
	{ "-webkit-flex-wrap", CSS_PROP_FLEX_WRAP },
	{ "justify-content", CSS_PROP_JUSTIFY_CONTENT },
	{ "-webkit-justify-content", CSS_PROP_JUSTIFY_CONTENT },
	{ "justify-items", CSS_PROP_JUSTIFY_ITEMS },
	{ "align-items", CSS_PROP_ALIGN_ITEMS },
	{ "-webkit-align-items", CSS_PROP_ALIGN_ITEMS },
	{ "align-content", CSS_PROP_ALIGN_CONTENT },
	{ "-webkit-align-content", CSS_PROP_ALIGN_CONTENT },
	{ "align-self", CSS_PROP_ALIGN_SELF },
	{ "-webkit-align-self", CSS_PROP_ALIGN_SELF },
	{ "justify-self", CSS_PROP_JUSTIFY_SELF },
	{ "row-gap", CSS_PROP_ROW_GAP },
	{ "grid-row-gap", CSS_PROP_ROW_GAP },
	{ "column-gap", CSS_PROP_COLUMN_GAP },
	{ "-webkit-column-gap", CSS_PROP_COLUMN_GAP },
	{ "grid-column-gap", CSS_PROP_COLUMN_GAP },
	{ "flex-grow", CSS_PROP_FLEX_GROW },
	{ "-webkit-flex-grow", CSS_PROP_FLEX_GROW },
	{ "flex-shrink", CSS_PROP_FLEX_SHRINK },
	{ "-webkit-flex-shrink", CSS_PROP_FLEX_SHRINK },
	{ "flex-basis", CSS_PROP_FLEX_BASIS },
	{ "-webkit-flex-basis", CSS_PROP_FLEX_BASIS },
	{ "order", CSS_PROP_ORDER },
	{ "-webkit-order", CSS_PROP_ORDER },
	{ "vertical-align", CSS_PROP_VERTICAL_ALIGN },
	{ "opacity", CSS_PROP_OPACITY },
	{ "-webkit-opacity", CSS_PROP_OPACITY },
	{ "box-shadow", CSS_PROP_BOX_SHADOW },
	{ "text-shadow", CSS_PROP_TEXT_SHADOW },
	{ "-webkit-box-shadow", CSS_PROP_BOX_SHADOW },
	{ "-moz-box-shadow", CSS_PROP_BOX_SHADOW },
	{ "outline-width", CSS_PROP_OUTLINE_WIDTH },
	{ "-webkit-text-stroke-width", CSS_PROP_TEXT_STROKE_WIDTH },
	{ "-webkit-text-stroke", SHORT_TEXT_STROKE },
	{ "-webkit-text-fill-color", CSS_PROP_TEXT_FILL_COLOR },
	{ "-webkit-text-stroke-color", CSS_PROP_TEXT_STROKE_COLOR },
	{ "accent-color", CSS_PROP_ACCENT_COLOR },
	{ "caret-color", CSS_PROP_CARET_COLOR },
	{ "outline-style", CSS_PROP_OUTLINE_STYLE },
	{ "outline-color", CSS_PROP_OUTLINE_COLOR },
	{ "outline-offset", CSS_PROP_OUTLINE_OFFSET },
	{ "clip-path", CSS_PROP_CLIP_PATH },
	{ "clip", CSS_PROP_CLIP },
	{ "shape-outside", CSS_PROP_SHAPE_OUTSIDE },
	{ "-webkit-shape-outside", CSS_PROP_SHAPE_OUTSIDE },
	{ "shape-margin", CSS_PROP_SHAPE_MARGIN },
	{ "-webkit-shape-margin", CSS_PROP_SHAPE_MARGIN },
	{ "shape-image-threshold", CSS_PROP_SHAPE_IMAGE_THRESHOLD },
	{ "-webkit-shape-image-threshold", CSS_PROP_SHAPE_IMAGE_THRESHOLD },
	{ "direction", CSS_PROP_DIRECTION },
	{ "unicode-bidi", CSS_PROP_UNICODE_BIDI },
	{ "writing-mode", CSS_PROP_WRITING_MODE },
	{ "text-orientation", CSS_PROP_TEXT_ORIENTATION },
	{ "text-combine-upright", CSS_PROP_TEXT_COMBINE },
	{ "grid-template-columns", CSS_PROP_GRID_TEMPLATE_COLUMNS },
	{ "grid-template-rows", CSS_PROP_GRID_TEMPLATE_ROWS },
	{ "grid-template-areas", CSS_PROP_GRID_TEMPLATE_AREAS },
	{ "grid-auto-flow", CSS_PROP_GRID_AUTO_FLOW },
	{ "grid-auto-columns", CSS_PROP_GRID_AUTO_COLUMNS },
	{ "grid-auto-rows", CSS_PROP_GRID_AUTO_ROWS },
	{ "grid-column-start", CSS_PROP_GRID_COLUMN_START },
	{ "grid-column-end", CSS_PROP_GRID_COLUMN_END },
	{ "grid-row-start", CSS_PROP_GRID_ROW_START },
	{ "grid-row-end", CSS_PROP_GRID_ROW_END },
	{ "container-type", CSS_PROP_CONTAINER_TYPE },
	{ "container-name", CSS_PROP_CONTAINER_NAME },
	{ "border-collapse", CSS_PROP_BORDER_COLLAPSE },
	{ "caption-side", CSS_PROP_CAPTION_SIDE },
	{ "table-layout", CSS_PROP_TABLE_LAYOUT },
	{ "column-count", CSS_PROP_COLUMN_COUNT },
	{ "-webkit-column-count", CSS_PROP_COLUMN_COUNT },
	{ "column-width", CSS_PROP_COLUMN_WIDTH },
	{ "-webkit-column-width", CSS_PROP_COLUMN_WIDTH },
	{ "column-fill", CSS_PROP_COLUMN_FILL },
	{ "column-span", CSS_PROP_COLUMN_SPAN },
	{ "-webkit-column-span", CSS_PROP_COLUMN_SPAN },
	{ "columns", SHORT_COLUMNS },
	{ "-webkit-columns", SHORT_COLUMNS },
	{ "break-before", CSS_PROP_BREAK_BEFORE },
	{ "break-after", CSS_PROP_BREAK_AFTER },
	{ "break-inside", CSS_PROP_BREAK_INSIDE },
	{ "orphans", CSS_PROP_ORPHANS },
	{ "widows", CSS_PROP_WIDOWS },
	{ "page-break-before", CSS_PROP_BREAK_BEFORE },
	{ "page-break-after", CSS_PROP_BREAK_AFTER },
	{ "page-break-inside", CSS_PROP_BREAK_INSIDE },
	{ "-webkit-column-break-before", SHORT_WEBKIT_COLUMN_BREAK_BEFORE },
	{ "-webkit-column-break-after", SHORT_WEBKIT_COLUMN_BREAK_AFTER },
	{ "-webkit-column-break-inside", SHORT_WEBKIT_COLUMN_BREAK_INSIDE },
	{ "text-overflow", CSS_PROP_TEXT_OVERFLOW },
	{ "-webkit-line-clamp", CSS_PROP_LINE_CLAMP },
	{ "-webkit-box-orient", CSS_PROP_BOX_ORIENT },
	{ "appearance", CSS_PROP_APPEARANCE },
	{ "-webkit-appearance", CSS_PROP_APPEARANCE },
	{ "word-break", CSS_PROP_WORD_BREAK },
	{ "line-break", CSS_PROP_LINE_BREAK },
	{ "-webkit-line-break", CSS_PROP_WEBKIT_LINE_BREAK },
	{ "hyphens", CSS_PROP_HYPHENS },
	{ "overflow-wrap", CSS_PROP_OVERFLOW_WRAP },
	{ "word-wrap", CSS_PROP_OVERFLOW_WRAP },
	{ "ruby-position", CSS_PROP_RUBY_POSITION },
	{ "ruby-align", CSS_PROP_RUBY_ALIGN },
	{ "ruby-overhang", CSS_PROP_RUBY_OVERHANG },
	{ "math-style", CSS_PROP_MATH_STYLE },
	{ "math-depth", CSS_PROP_MATH_DEPTH },
	{ "math-shift", CSS_PROP_MATH_SHIFT },
	{ "backdrop-filter", CSS_PROP_BACKDROP_FILTER },
	{ "will-change", CSS_PROP_WILL_CHANGE },
	{ "contain", CSS_PROP_CONTAIN },
	{ "touch-action", CSS_PROP_TOUCH_ACTION },
	{ "scroll-snap-type", CSS_PROP_SCROLL_SNAP_TYPE },
	{ "scroll-snap-align", CSS_PROP_SCROLL_SNAP_ALIGN },
	{ "scroll-snap-stop", CSS_PROP_SCROLL_SNAP_STOP },
	{ "fill", CSS_PROP_FILL },
	{ "stroke", CSS_PROP_STROKE },
	{ "fill-opacity", CSS_PROP_FILL_OPACITY },
	{ "stroke-opacity", CSS_PROP_STROKE_OPACITY },
	{ "stroke-width", CSS_PROP_STROKE_WIDTH },
	{ "stroke-linecap", CSS_PROP_STROKE_LINECAP },
	{ "stroke-linejoin", CSS_PROP_STROKE_LINEJOIN },
	{ "stroke-miterlimit", CSS_PROP_STROKE_MITERLIMIT },
	{ "stroke-dashoffset", CSS_PROP_STROKE_DASHOFFSET },
	{ "stroke-dasharray", CSS_PROP_STROKE_DASHARRAY },
	{ "fill-rule", CSS_PROP_FILL_RULE },
	{ "clip-rule", CSS_PROP_CLIP_RULE },
	{ "mask-type", CSS_PROP_MASK_TYPE },
	{ "marker-start", CSS_PROP_MARKER_START },
	{ "marker-mid", CSS_PROP_MARKER_MID },
	{ "marker-end", CSS_PROP_MARKER_END },
	{ "marker", SHORT_MARKER },
	{ "text-anchor", CSS_PROP_TEXT_ANCHOR },
	{ "dominant-baseline", CSS_PROP_DOMINANT_BASELINE },
	{ "stop-color", CSS_PROP_STOP_COLOR },
	{ "stop-opacity", CSS_PROP_STOP_OPACITY },
	{ "flood-color", CSS_PROP_FLOOD_COLOR },
	{ "flood-opacity", CSS_PROP_FLOOD_OPACITY },
	{ "lighting-color", CSS_PROP_LIGHTING_COLOR },
	{ "filter", CSS_PROP_FILTER },
	{ "-webkit-filter", CSS_PROP_FILTER },
	{ "-webkit-backdrop-filter", CSS_PROP_BACKDROP_FILTER },
	{ "-webkit-clip-path", CSS_PROP_CLIP_PATH },
	{ "flex", SHORT_FLEX },
	{ "-webkit-flex", SHORT_FLEX },
	{ "flex-flow", SHORT_FLEX_FLOW },
	{ "-webkit-flex-flow", SHORT_FLEX_FLOW },
	{ "gap", SHORT_GAP },
	{ "grid-gap", SHORT_GAP },
	{ "border-radius", SHORT_BORDER_RADIUS },
	{ "-webkit-border-radius", SHORT_BORDER_RADIUS },
	{ "-moz-border-radius", SHORT_BORDER_RADIUS },
	{ "border-top-left-radius", SHORT_RADIUS_TOP_LEFT },
	{ "border-top-right-radius", SHORT_RADIUS_TOP_RIGHT },
	{ "border-bottom-right-radius", SHORT_RADIUS_BOTTOM_RIGHT },
	{ "border-bottom-left-radius", SHORT_RADIUS_BOTTOM_LEFT },
	{ "-webkit-border-top-left-radius", SHORT_RADIUS_TOP_LEFT },
	{ "-webkit-border-top-right-radius", SHORT_RADIUS_TOP_RIGHT },
	{ "-webkit-border-bottom-right-radius", SHORT_RADIUS_BOTTOM_RIGHT },
	{ "-webkit-border-bottom-left-radius", SHORT_RADIUS_BOTTOM_LEFT },
	{ "border-start-start-radius", SHORT_RADIUS_START_START },
	{ "border-start-end-radius", SHORT_RADIUS_START_END },
	{ "border-end-end-radius", SHORT_RADIUS_END_END },
	{ "border-end-start-radius", SHORT_RADIUS_END_START },
	{ "outline", SHORT_OUTLINE },
	{ "grid-column", SHORT_GRID_COLUMN },
	{ "grid-row", SHORT_GRID_ROW },
	{ "grid-area", SHORT_GRID_AREA },
	{ "grid-template", SHORT_GRID_TEMPLATE },
	{ "grid", SHORT_GRID },
	{ "place-items", SHORT_PLACE_ITEMS },
	{ "place-self", SHORT_PLACE_SELF },
	{ "place-content", SHORT_PLACE_CONTENT },
	{ "position-try", SHORT_POSITION_TRY },
	{ "position-try-fallbacks", CSS_PROP_POSITION_TRY_FALLBACKS },
	{ "position-try-order", CSS_PROP_POSITION_TRY_ORDER },
	{ "position-visibility", CSS_PROP_POSITION_VISIBILITY },
	{ "view-transition-name", CSS_PROP_VIEW_TRANSITION_NAME },
	{ "view-transition-class", CSS_PROP_VIEW_TRANSITION_CLASS },
	{ "zoom", CSS_PROP_ZOOM },
	{ "animation-name", CSS_PROP_ANIMATION_NAME },
	{ "-webkit-animation-name", CSS_PROP_ANIMATION_NAME },
	{ "animation-duration", CSS_PROP_ANIMATION_DURATION },
	{ "-webkit-animation-duration", CSS_PROP_ANIMATION_DURATION },
	{ "animation-delay", CSS_PROP_ANIMATION_DELAY },
	{ "-webkit-animation-delay", CSS_PROP_ANIMATION_DELAY },
	{ "animation-play-state", CSS_PROP_ANIMATION_PLAY_STATE },
	{ "-webkit-animation-play-state", CSS_PROP_ANIMATION_PLAY_STATE },
	{ "animation-timing-function", CSS_PROP_ANIMATION_TIMING_FUNCTION },
	{ "-webkit-animation-timing-function", CSS_PROP_ANIMATION_TIMING_FUNCTION },
	{ "mix-blend-mode", CSS_PROP_MIX_BLEND_MODE },
	{ "animation-iteration-count", CSS_PROP_ANIMATION_ITERATION_COUNT },
	{ "-webkit-animation-iteration-count", CSS_PROP_ANIMATION_ITERATION_COUNT },
	{ "animation-direction", CSS_PROP_ANIMATION_DIRECTION },
	{ "-webkit-animation-direction", CSS_PROP_ANIMATION_DIRECTION },
	{ "isolation", CSS_PROP_ISOLATION },
	{ "transition-property", CSS_PROP_TRANSITION_PROPERTY },
	{ "-webkit-transition-property", CSS_PROP_TRANSITION_PROPERTY },
	{ "transition-duration", CSS_PROP_TRANSITION_DURATION },
	{ "-webkit-transition-duration", CSS_PROP_TRANSITION_DURATION },
	{ "transition-delay", CSS_PROP_TRANSITION_DELAY },
	{ "-webkit-transition-delay", CSS_PROP_TRANSITION_DELAY },
	{ "transition-timing-function", CSS_PROP_TRANSITION_TIMING_FUNCTION },
	{ "-webkit-transition-timing-function", CSS_PROP_TRANSITION_TIMING_FUNCTION },
	{ "transition-behavior", CSS_PROP_TRANSITION_BEHAVIOR },
	{ "animation-fill-mode", CSS_PROP_ANIMATION_FILL_MODE },
	{ "-webkit-animation-fill-mode", CSS_PROP_ANIMATION_FILL_MODE },
	{ "animation-composition", CSS_PROP_ANIMATION_COMPOSITION },
	{ "animation", SHORT_ANIMATION },
	{ "-webkit-animation", SHORT_ANIMATION },
	{ "transition", SHORT_TRANSITION },
	{ "-webkit-transition", SHORT_TRANSITION },
	{ "container", SHORT_CONTAINER },
	{ "border-spacing", SHORT_BORDER_SPACING },
	{ "margin", SHORT_MARGIN },
	{ "padding", SHORT_PADDING },
	{ "border", SHORT_BORDER },
	{ "border-image-source", CSS_PROP_BORDER_IMAGE_SOURCE },
	{ "border-image-slice", CSS_PROP_BORDER_IMAGE_SLICE },
	{ "border-image-width", CSS_PROP_BORDER_IMAGE_WIDTH },
	{ "border-image-outset", CSS_PROP_BORDER_IMAGE_OUTSET },
	{ "border-image-repeat", CSS_PROP_BORDER_IMAGE_REPEAT },
	{ "border-image", SHORT_BORDER_IMAGE },
	{ "border-top", SHORT_BORDER_TOP },
	{ "border-right", SHORT_BORDER_RIGHT },
	{ "border-bottom", SHORT_BORDER_BOTTOM },
	{ "border-left", SHORT_BORDER_LEFT },
	{ "border-width", SHORT_BORDER_WIDTH },
	{ "border-style", SHORT_BORDER_STYLE },
	{ "border-color", SHORT_BORDER_COLOR },
	{ "background", SHORT_BACKGROUND },
	{ "background-position", SHORT_BACKGROUND_POSITION },
	{ "background-size", SHORT_BACKGROUND_SIZE },
	{ "-webkit-background-size", SHORT_WEBKIT_BACKGROUND_SIZE },
	{ "mask-image", CSS_PROP_MASK_IMAGE },
	{ "-webkit-mask-image", CSS_PROP_MASK_IMAGE },
	{ "mask-repeat", CSS_PROP_MASK_REPEAT },
	{ "-webkit-mask-repeat", CSS_PROP_MASK_REPEAT },
	{ "mask-position", SHORT_MASK_POSITION },
	{ "-webkit-mask-position", SHORT_WEBKIT_MASK_POSITION },
	{ "mask-size", SHORT_MASK_SIZE },
	{ "-webkit-mask-size", SHORT_MASK_SIZE },
	{ "mask", SHORT_MASK },
	{ "-webkit-mask", SHORT_WEBKIT_MASK },
	{ "mask-clip", CSS_PROP_MASK_CLIP },
	{ "-webkit-mask-clip", SHORT_WEBKIT_MASK_CLIP },
	{ "mask-origin", CSS_PROP_MASK_ORIGIN },
	{ "-webkit-mask-origin", SHORT_WEBKIT_MASK_ORIGIN },
	{ "mask-composite", CSS_PROP_MASK_COMPOSITE },
	{ "-webkit-mask-composite", SHORT_WEBKIT_MASK_COMPOSITE },
	{ "mask-mode", CSS_PROP_MASK_MODE },
	{ "font", SHORT_FONT },
	{ "font-variant", SHORT_FONT_VARIANT },
	{ "font-variant-caps", CSS_PROP_FONT_VARIANT_CAPS },
	{ "font-stretch", CSS_PROP_FONT_STRETCH },
	{ "font-kerning", CSS_PROP_FONT_KERNING },
	{ "font-variant-ligatures", CSS_PROP_FONT_VARIANT_LIGATURES },
	{ "font-variant-numeric", CSS_PROP_FONT_VARIANT_NUMERIC },
	{ "font-variant-east-asian", CSS_PROP_FONT_VARIANT_EAST_ASIAN },
	{ "font-variant-alternates", CSS_PROP_FONT_VARIANT_ALTERNATES },
	{ "font-variant-position", CSS_PROP_FONT_VARIANT_POSITION },
	{ "font-variant-emoji", CSS_PROP_FONT_VARIANT_EMOJI },
	{ "font-optical-sizing", CSS_PROP_FONT_OPTICAL_SIZING },
	{ "font-variation-settings", CSS_PROP_FONT_VARIATION_SETTINGS },
	{ "font-feature-settings", CSS_PROP_FONT_FEATURE_SETTINGS },
	{ "font-size-adjust", CSS_PROP_FONT_SIZE_ADJUST },
	{ "font-language-override", CSS_PROP_FONT_LANGUAGE_OVERRIDE },
	{ "font-palette", CSS_PROP_FONT_PALETTE },
	{ "field-sizing", CSS_PROP_FIELD_SIZING },
	{ "text-decoration", SHORT_TEXT_DECORATION },
	{ "list-style", SHORT_LIST_STYLE },

	/* Logical margins retain their identity until the computed flow is known. */
	{ "margin-inline-start", CSS_PROP_MARGIN_INLINE_START },
	{ "margin-inline-end", CSS_PROP_MARGIN_INLINE_END },
	{ "margin-block-start", CSS_PROP_MARGIN_BLOCK_START },
	{ "margin-block-end", CSS_PROP_MARGIN_BLOCK_END },
	{ "padding-inline-start", CSS_PROP_PADDING_INLINE_START },
	{ "padding-inline-end", CSS_PROP_PADDING_INLINE_END },
	{ "padding-block-start", CSS_PROP_PADDING_BLOCK_START },
	{ "padding-block-end", CSS_PROP_PADDING_BLOCK_END },
	{ "inset-inline-start", CSS_PROP_INSET_INLINE_START },
	{ "inset-inline-end", CSS_PROP_INSET_INLINE_END },
	{ "inset-block-start", CSS_PROP_INSET_BLOCK_START },
	{ "inset-block-end", CSS_PROP_INSET_BLOCK_END },
	{ "inline-size", CSS_PROP_INLINE_SIZE },
	{ "block-size", CSS_PROP_BLOCK_SIZE },
	{ "min-inline-size", CSS_PROP_MIN_INLINE_SIZE },
	{ "max-inline-size", CSS_PROP_MAX_INLINE_SIZE },
	{ "min-block-size", CSS_PROP_MIN_BLOCK_SIZE },
	{ "max-block-size", CSS_PROP_MAX_BLOCK_SIZE },
	{ "scroll-margin-top", CSS_PROP_SCROLL_MARGIN_TOP },
	{ "scroll-margin-right", CSS_PROP_SCROLL_MARGIN_RIGHT },
	{ "scroll-margin-bottom", CSS_PROP_SCROLL_MARGIN_BOTTOM },
	{ "scroll-margin-left", CSS_PROP_SCROLL_MARGIN_LEFT },
	{ "scroll-padding-top", CSS_PROP_SCROLL_PADDING_TOP },
	{ "scroll-padding-right", CSS_PROP_SCROLL_PADDING_RIGHT },
	{ "scroll-padding-bottom", CSS_PROP_SCROLL_PADDING_BOTTOM },
	{ "scroll-padding-left", CSS_PROP_SCROLL_PADDING_LEFT },
	{ "scroll-margin-inline-start", CSS_PROP_SCROLL_MARGIN_INLINE_START },
	{ "scroll-margin-inline-end", CSS_PROP_SCROLL_MARGIN_INLINE_END },
	{ "scroll-margin-block-start", CSS_PROP_SCROLL_MARGIN_BLOCK_START },
	{ "scroll-margin-block-end", CSS_PROP_SCROLL_MARGIN_BLOCK_END },
	{ "scroll-padding-inline-start", CSS_PROP_SCROLL_PADDING_INLINE_START },
	{ "scroll-padding-inline-end", CSS_PROP_SCROLL_PADDING_INLINE_END },
	{ "scroll-padding-block-start", CSS_PROP_SCROLL_PADDING_BLOCK_START },
	{ "scroll-padding-block-end", CSS_PROP_SCROLL_PADDING_BLOCK_END },
	{ "column-rule-width", CSS_PROP_COLUMN_RULE_WIDTH },
	{ "column-rule-style", CSS_PROP_COLUMN_RULE_STYLE },
	{ "column-rule-color", CSS_PROP_COLUMN_RULE_COLOR },
	{ "contain-intrinsic-width", CSS_PROP_CONTAIN_INTRINSIC_WIDTH },
	{ "contain-intrinsic-height", CSS_PROP_CONTAIN_INTRINSIC_HEIGHT },
	{ "contain-intrinsic-inline-size", CSS_PROP_CONTAIN_INTRINSIC_INLINE_SIZE },
	{ "contain-intrinsic-block-size", CSS_PROP_CONTAIN_INTRINSIC_BLOCK_SIZE },
	{ "overflow-clip-margin", CSS_PROP_OVERFLOW_CLIP_MARGIN },
	{ "overlay", CSS_PROP_OVERLAY },
	{ "x", CSS_PROP_SVG_X },
	{ "y", CSS_PROP_SVG_Y },
	{ "cx", CSS_PROP_SVG_CX },
	{ "cy", CSS_PROP_SVG_CY },
	{ "r", CSS_PROP_SVG_R },
	{ "rx", CSS_PROP_SVG_RX },
	{ "ry", CSS_PROP_SVG_RY },
	{ "border-inline-start-width", CSS_PROP_BORDER_INLINE_START_WIDTH },
	{ "border-inline-end-width", CSS_PROP_BORDER_INLINE_END_WIDTH },
	{ "border-block-start-width", CSS_PROP_BORDER_BLOCK_START_WIDTH },
	{ "border-block-end-width", CSS_PROP_BORDER_BLOCK_END_WIDTH },
	{ "border-inline-start-style", CSS_PROP_BORDER_INLINE_START_STYLE },
	{ "border-inline-end-style", CSS_PROP_BORDER_INLINE_END_STYLE },
	{ "border-block-start-style", CSS_PROP_BORDER_BLOCK_START_STYLE },
	{ "border-block-end-style", CSS_PROP_BORDER_BLOCK_END_STYLE },
	{ "border-inline-start-color", CSS_PROP_BORDER_INLINE_START_COLOR },
	{ "border-inline-end-color", CSS_PROP_BORDER_INLINE_END_COLOR },
	{ "border-block-start-color", CSS_PROP_BORDER_BLOCK_START_COLOR },
	{ "border-block-end-color", CSS_PROP_BORDER_BLOCK_END_COLOR },
	{ "border-inline-start", SHORT_BORDER_INLINE_START },
	{ "border-inline-end", SHORT_BORDER_INLINE_END },
	{ "border-block-start", SHORT_BORDER_BLOCK_START },
	{ "border-block-end", SHORT_BORDER_BLOCK_END },
	{ "border-inline", SHORT_BORDER_INLINE },
	{ "border-block", SHORT_BORDER_BLOCK },
	{ "border-inline-width", SHORT_BORDER_INLINE_WIDTH },
	{ "border-inline-style", SHORT_BORDER_INLINE_STYLE },
	{ "border-inline-color", SHORT_BORDER_INLINE_COLOR },
	{ "border-block-width", SHORT_BORDER_BLOCK_WIDTH },
	{ "border-block-style", SHORT_BORDER_BLOCK_STYLE },
	{ "border-block-color", SHORT_BORDER_BLOCK_COLOR },
	{ "margin-inline", SHORT_MARGIN_INLINE },
	{ "margin-block", SHORT_MARGIN_BLOCK },
	{ "padding-inline", SHORT_PADDING_INLINE },
	{ "padding-block", SHORT_PADDING_BLOCK },
	{ "inset", SHORT_INSET },
	{ "inset-inline", SHORT_INSET_INLINE },
	{ "inset-block", SHORT_INSET_BLOCK },
	{ "scroll-margin", SHORT_SCROLL_MARGIN },
	{ "scroll-padding", SHORT_SCROLL_PADDING },
	{ "scroll-margin-inline", SHORT_SCROLL_MARGIN_INLINE },
	{ "scroll-margin-block", SHORT_SCROLL_MARGIN_BLOCK },
	{ "scroll-padding-inline", SHORT_SCROLL_PADDING_INLINE },
	{ "scroll-padding-block", SHORT_SCROLL_PADDING_BLOCK },
	{ "column-rule", SHORT_COLUMN_RULE },
	{ "contain-intrinsic-size", SHORT_CONTAIN_INTRINSIC_SIZE },
	{ "-webkit-margin-start", CSS_PROP_MARGIN_INLINE_START },
	{ "-webkit-margin-end", CSS_PROP_MARGIN_INLINE_END },
	{ "-webkit-margin-before", CSS_PROP_MARGIN_BLOCK_START },
	{ "-webkit-margin-after", CSS_PROP_MARGIN_BLOCK_END },
	{ "-webkit-padding-start", CSS_PROP_PADDING_INLINE_START },
	{ "-webkit-padding-end", CSS_PROP_PADDING_INLINE_END },
	{ "-webkit-padding-before", CSS_PROP_PADDING_BLOCK_START },
	{ "-webkit-padding-after", CSS_PROP_PADDING_BLOCK_END },
	{ "-webkit-border-start", SHORT_BORDER_INLINE_START },
	{ "-webkit-border-start-width", CSS_PROP_BORDER_INLINE_START_WIDTH },
	{ "-webkit-border-start-style", CSS_PROP_BORDER_INLINE_START_STYLE },
	{ "-webkit-border-start-color", CSS_PROP_BORDER_INLINE_START_COLOR },
	{ "-webkit-border-end", SHORT_BORDER_INLINE_END },
	{ "-webkit-border-end-width", CSS_PROP_BORDER_INLINE_END_WIDTH },
	{ "-webkit-border-end-style", CSS_PROP_BORDER_INLINE_END_STYLE },
	{ "-webkit-border-end-color", CSS_PROP_BORDER_INLINE_END_COLOR },
	{ "-webkit-border-before", SHORT_BORDER_BLOCK_START },
	{ "-webkit-border-before-width", CSS_PROP_BORDER_BLOCK_START_WIDTH },
	{ "-webkit-border-before-style", CSS_PROP_BORDER_BLOCK_START_STYLE },
	{ "-webkit-border-before-color", CSS_PROP_BORDER_BLOCK_START_COLOR },
	{ "-webkit-border-after", SHORT_BORDER_BLOCK_END },
	{ "-webkit-border-after-width", CSS_PROP_BORDER_BLOCK_END_WIDTH },
	{ "-webkit-border-after-style", CSS_PROP_BORDER_BLOCK_END_STYLE },
	{ "-webkit-border-after-color", CSS_PROP_BORDER_BLOCK_END_COLOR },
	{ "-webkit-logical-width", CSS_PROP_INLINE_SIZE },
	{ "-webkit-logical-height", CSS_PROP_BLOCK_SIZE },
	{ "-webkit-min-logical-width", CSS_PROP_MIN_INLINE_SIZE },
	{ "-webkit-min-logical-height", CSS_PROP_MIN_BLOCK_SIZE },
	{ "-webkit-max-logical-width", CSS_PROP_MAX_INLINE_SIZE },
	{ "-webkit-max-logical-height", CSS_PROP_MAX_BLOCK_SIZE },
	/* The scroll timelines stay last: css_property_name() ends before them while they are not known. */
	{ "animation-timeline", CSS_PROP_ANIMATION_TIMELINE },
	{ "animation-range-start", CSS_PROP_ANIMATION_RANGE_START },
	{ "animation-range-end", CSS_PROP_ANIMATION_RANGE_END },
	{ "animation-range", SHORT_ANIMATION_RANGE },
	{ "scroll-timeline-name", CSS_PROP_SCROLL_TIMELINE_NAME },
	{ "scroll-timeline-axis", CSS_PROP_SCROLL_TIMELINE_AXIS },
	{ "scroll-timeline", SHORT_SCROLL_TIMELINE },
	{ "view-timeline-name", CSS_PROP_VIEW_TIMELINE_NAME },
	{ "view-timeline-axis", CSS_PROP_VIEW_TIMELINE_AXIS },
	{ "view-timeline-inset", CSS_PROP_VIEW_TIMELINE_INSET },
	{ "view-timeline", SHORT_VIEW_TIMELINE },
	{ "timeline-scope", CSS_PROP_TIMELINE_SCOPE },
	{ NULL, 0 }
};

/*
 * The aliases among the property names: each is read as the property of its
 * standard name, which scripts see in its place (as other browsers show
 * -webkit-transform as transform).  A legacy name that is a shorthand of its
 * own (page-break-before) and a prefixed property with no standard one
 * (-webkit-text-stroke) are not aliases.
 */
static const struct values_alias values_aliases[] = {
	{ "-webkit-transform", "transform" },
	{ "-webkit-transform-origin", "transform-origin" },
	{ "-webkit-perspective", "perspective" },
	{ "-webkit-perspective-origin", "perspective-origin" },
	{ "-webkit-backface-visibility", "backface-visibility" },
	{ "-webkit-transform-style", "transform-style" },
	{ "-webkit-box-sizing", "box-sizing" },
	{ "-webkit-flex", "flex" },
	{ "-webkit-flex-direction", "flex-direction" },
	{ "-webkit-flex-wrap", "flex-wrap" },
	{ "-webkit-flex-flow", "flex-flow" },
	{ "-webkit-flex-grow", "flex-grow" },
	{ "-webkit-flex-shrink", "flex-shrink" },
	{ "-webkit-flex-basis", "flex-basis" },
	{ "-webkit-order", "order" },
	{ "-webkit-justify-content", "justify-content" },
	{ "-webkit-align-items", "align-items" },
	{ "-webkit-align-self", "align-self" },
	{ "-webkit-align-content", "align-content" },
	{ "grid-gap", "gap" },
	{ "grid-row-gap", "row-gap" },
	{ "grid-column-gap", "column-gap" },
	{ "-webkit-box-shadow", "box-shadow" },
	{ "-webkit-user-select", "user-select" },
	{ "-webkit-print-color-adjust", "print-color-adjust" },
	{ "-webkit-text-size-adjust", "text-size-adjust" },
	{ "-webkit-text-emphasis", "text-emphasis" },
	{ "-webkit-text-emphasis-style", "text-emphasis-style" },
	{ "-webkit-text-emphasis-color", "text-emphasis-color" },
	{ "-webkit-text-emphasis-position", "text-emphasis-position" },
	{ "-moz-box-shadow", "box-shadow" },
	{ "-webkit-appearance", "appearance" },
	{ "word-wrap", "overflow-wrap" },
	{ "-webkit-filter", "filter" },
	{ "-webkit-backdrop-filter", "backdrop-filter" },
	{ "-webkit-clip-path", "clip-path" },
	{ "-webkit-opacity", "opacity" },
	{ "-webkit-border-radius", "border-radius" },
	{ "-moz-border-radius", "border-radius" },
	{ "-webkit-border-top-left-radius", "border-top-left-radius" },
	{ "-webkit-border-top-right-radius", "border-top-right-radius" },
	{ "-webkit-border-bottom-right-radius", "border-bottom-right-radius" },
	{ "-webkit-border-bottom-left-radius", "border-bottom-left-radius" },
	{ "-webkit-background-clip", "background-clip" },
	{ "-webkit-background-origin", "background-origin" },
	{ "-webkit-background-size", "background-size" },
	{ "-webkit-mask", "mask" },
	{ "-webkit-mask-image", "mask-image" },
	{ "-webkit-mask-repeat", "mask-repeat" },
	{ "-webkit-mask-position", "mask-position" },
	{ "-webkit-mask-size", "mask-size" },
	{ "-webkit-columns", "columns" },
	{ "-webkit-column-count", "column-count" },
	{ "-webkit-column-width", "column-width" },
	{ "-webkit-column-gap", "column-gap" },
	{ "-webkit-column-span", "column-span" },
	{ "-webkit-shape-outside", "shape-outside" },
	{ "-webkit-shape-margin", "shape-margin" },
	{ "-webkit-shape-image-threshold", "shape-image-threshold" },
	{ "-webkit-transition", "transition" },
	{ "-webkit-transition-property", "transition-property" },
	{ "-webkit-transition-duration", "transition-duration" },
	{ "-webkit-transition-delay", "transition-delay" },
	{ "-webkit-transition-timing-function", "transition-timing-function" },
	{ "-webkit-animation", "animation" },
	{ "-webkit-animation-name", "animation-name" },
	{ "-webkit-animation-duration", "animation-duration" },
	{ "-webkit-animation-delay", "animation-delay" },
	{ "-webkit-animation-direction", "animation-direction" },
	{ "-webkit-animation-fill-mode", "animation-fill-mode" },
	{ "-webkit-animation-iteration-count", "animation-iteration-count" },
	{ "-webkit-animation-play-state", "animation-play-state" },
	{ "-webkit-animation-timing-function", "animation-timing-function" },
	{ "-webkit-margin-start", "margin-inline-start" },
	{ "-webkit-margin-end", "margin-inline-end" },
	{ "-webkit-margin-before", "margin-block-start" },
	{ "-webkit-margin-after", "margin-block-end" },
	{ "-webkit-padding-start", "padding-inline-start" },
	{ "-webkit-padding-end", "padding-inline-end" },
	{ "-webkit-padding-before", "padding-block-start" },
	{ "-webkit-padding-after", "padding-block-end" },
	{ "-webkit-border-start", "border-inline-start" },
	{ "-webkit-border-start-width", "border-inline-start-width" },
	{ "-webkit-border-start-style", "border-inline-start-style" },
	{ "-webkit-border-start-color", "border-inline-start-color" },
	{ "-webkit-border-end", "border-inline-end" },
	{ "-webkit-border-end-width", "border-inline-end-width" },
	{ "-webkit-border-end-style", "border-inline-end-style" },
	{ "-webkit-border-end-color", "border-inline-end-color" },
	{ "-webkit-border-before", "border-block-start" },
	{ "-webkit-border-before-width", "border-block-start-width" },
	{ "-webkit-border-before-style", "border-block-start-style" },
	{ "-webkit-border-before-color", "border-block-start-color" },
	{ "-webkit-border-after", "border-block-end" },
	{ "-webkit-border-after-width", "border-block-end-width" },
	{ "-webkit-border-after-style", "border-block-end-style" },
	{ "-webkit-border-after-color", "border-block-end-color" },
	{ "-webkit-logical-width", "inline-size" },
	{ "-webkit-logical-height", "block-size" },
	{ "-webkit-min-logical-width", "min-inline-size" },
	{ "-webkit-min-logical-height", "min-block-size" },
	{ "-webkit-max-logical-width", "max-inline-size" },
	{ "-webkit-max-logical-height", "max-block-size" },
	{ NULL, NULL }
};

/* The keywords of display. */
static const struct values_keyword values_display[] = {
	{ "inline", CSS_DISPLAY_INLINE },
	{ "block", CSS_DISPLAY_BLOCK },
	{ "inline-block", CSS_DISPLAY_INLINE_BLOCK },
	{ "list-item", CSS_DISPLAY_LIST_ITEM },
	{ "none", CSS_DISPLAY_NONE },
	{ "table", CSS_DISPLAY_TABLE },
	{ "inline-table", CSS_DISPLAY_INLINE_TABLE },
	{ "table-row", CSS_DISPLAY_TABLE_ROW },
	{ "table-cell", CSS_DISPLAY_TABLE_CELL },
	{ "table-row-group", CSS_DISPLAY_TABLE_ROW_GROUP },
	{ "table-header-group", CSS_DISPLAY_TABLE_ROW_GROUP | CSS_DISPLAY_HEADER_GROUP },
	{ "table-footer-group", CSS_DISPLAY_TABLE_ROW_GROUP | CSS_DISPLAY_FOOTER_GROUP },
	{ "table-caption", CSS_DISPLAY_TABLE_CAPTION },
	{ "table-column", CSS_DISPLAY_TABLE_COLUMN },
	{ "table-column-group", CSS_DISPLAY_TABLE_COLUMN },
	{ "flex", CSS_DISPLAY_FLEX },
	{ "inline-flex", CSS_DISPLAY_INLINE_FLEX },
	{ "-webkit-flex", CSS_DISPLAY_FLEX },
	{ "-webkit-inline-flex", CSS_DISPLAY_INLINE_FLEX },
	{ "-webkit-box", CSS_DISPLAY_BLOCK | CSS_DISPLAY_LEGACY_BOX },
	{ "-webkit-inline-box", CSS_DISPLAY_INLINE_BLOCK | CSS_DISPLAY_LEGACY_BOX },
	{ "grid", CSS_DISPLAY_GRID },
	{ "inline-grid", CSS_DISPLAY_INLINE_GRID },
	{ "flow", CSS_DISPLAY_BLOCK },
	{ "flow-root", CSS_DISPLAY_BLOCK | CSS_DISPLAY_ROOT },
	{ "contents", CSS_DISPLAY_CONTENTS },
	{ "ruby", CSS_DISPLAY_INLINE | CSS_DISPLAY_RUBY },
	{ "ruby-text", CSS_DISPLAY_INLINE | CSS_DISPLAY_RUBY_TEXT },
	{ "math", CSS_DISPLAY_INLINE_BLOCK | CSS_DISPLAY_MATH },
	{ NULL, 0 }
};

/*
 * The inner display types that combine with an outer one, and the
 * values the block and the inline pairs are (CSS Display 3 §2.1).
 */
static const struct {
	const char *name;
	int block;
	int inline_value;
} values_display_inner[] = {
	{ "flow", CSS_DISPLAY_BLOCK, CSS_DISPLAY_INLINE },
	{ "flow-root", CSS_DISPLAY_BLOCK | CSS_DISPLAY_ROOT, CSS_DISPLAY_INLINE_BLOCK },
	{ "table", CSS_DISPLAY_TABLE, CSS_DISPLAY_INLINE_TABLE },
	{ "flex", CSS_DISPLAY_FLEX, CSS_DISPLAY_INLINE_FLEX },
	{ "grid", CSS_DISPLAY_GRID, CSS_DISPLAY_INLINE_GRID },
	{ "ruby", CSS_DISPLAY_BLOCK | CSS_DISPLAY_RUBY, CSS_DISPLAY_INLINE | CSS_DISPLAY_RUBY },
	{ "math", CSS_DISPLAY_BLOCK | CSS_DISPLAY_MATH, CSS_DISPLAY_INLINE_BLOCK | CSS_DISPLAY_MATH },
	{ NULL, 0, 0 }
};

/* The keywords of scroll-snap-type: the axis, and then whether a place must be a snap position. */
/*
 * One word of a font-variant longhand: the part it belongs to, the bits of its
 * group (two words of a group cannot be written together) and its own bits.
 */
struct values_variant_word {
	const char *word;
	int part;
	uint16_t group;
	uint16_t bits;
};

/* The words of the font-variant longhands, in the order font-variant writes them. */
static const struct values_variant_word values_variant_words[] = {
	{ "none", CSS_FONT_VARIANT_LIGATURES, CSS_FONT_LIGATURES_NONE, CSS_FONT_LIGATURES_NONE },
	{ "common-ligatures", CSS_FONT_VARIANT_LIGATURES, 0x3U, 0x1U },
	{ "no-common-ligatures", CSS_FONT_VARIANT_LIGATURES, 0x3U, 0x2U },
	{ "discretionary-ligatures", CSS_FONT_VARIANT_LIGATURES, 0xcU, 0x4U },
	{ "no-discretionary-ligatures", CSS_FONT_VARIANT_LIGATURES, 0xcU, 0x8U },
	{ "historical-ligatures", CSS_FONT_VARIANT_LIGATURES, 0x30U, 0x10U },
	{ "no-historical-ligatures", CSS_FONT_VARIANT_LIGATURES, 0x30U, 0x20U },
	{ "contextual", CSS_FONT_VARIANT_LIGATURES, 0xc0U, 0x40U },
	{ "no-contextual", CSS_FONT_VARIANT_LIGATURES, 0xc0U, 0x80U },
	{ "small-caps", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_SMALL },
	{ "all-small-caps", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_ALL_SMALL },
	{ "petite-caps", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_PETITE },
	{ "all-petite-caps", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_ALL_PETITE },
	{ "unicase", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_UNICASE },
	{ "titling-caps", CSS_FONT_VARIANT_CAPS, 0x7U, CSS_FONT_CAPS_TITLING },
	{ "historical-forms", CSS_FONT_VARIANT_ALTERNATES, 0x1U, 0x1U },
	{ "lining-nums", CSS_FONT_VARIANT_NUMERIC, 0x3U, 0x1U },
	{ "oldstyle-nums", CSS_FONT_VARIANT_NUMERIC, 0x3U, 0x2U },
	{ "proportional-nums", CSS_FONT_VARIANT_NUMERIC, 0xcU, 0x4U },
	{ "tabular-nums", CSS_FONT_VARIANT_NUMERIC, 0xcU, 0x8U },
	{ "diagonal-fractions", CSS_FONT_VARIANT_NUMERIC, 0x30U, 0x10U },
	{ "stacked-fractions", CSS_FONT_VARIANT_NUMERIC, 0x30U, 0x20U },
	{ "ordinal", CSS_FONT_VARIANT_NUMERIC, 0x40U, 0x40U },
	{ "slashed-zero", CSS_FONT_VARIANT_NUMERIC, 0x80U, 0x80U },
	{ "jis78", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x1U },
	{ "jis83", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x2U },
	{ "jis90", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x3U },
	{ "jis04", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x4U },
	{ "simplified", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x5U },
	{ "traditional", CSS_FONT_VARIANT_EAST_ASIAN, 0x7U, 0x6U },
	{ "full-width", CSS_FONT_VARIANT_EAST_ASIAN, CSS_FONT_EAST_ASIAN_WIDTHS, 0x8U },
	{ "proportional-width", CSS_FONT_VARIANT_EAST_ASIAN, CSS_FONT_EAST_ASIAN_WIDTHS, CSS_FONT_EAST_ASIAN_PROPORTIONAL },
	{ "ruby", CSS_FONT_VARIANT_EAST_ASIAN, 0x20U, 0x20U },
	{ "sub", CSS_FONT_VARIANT_POSITION, 0x3U, 0x1U },
	{ "super", CSS_FONT_VARIANT_POSITION, 0x3U, 0x2U },
	{ "text", CSS_FONT_VARIANT_EMOJI, 0x3U, 0x1U },
	{ "emoji", CSS_FONT_VARIANT_EMOJI, 0x3U, 0x2U },
	{ "unicode", CSS_FONT_VARIANT_EMOJI, 0x3U, 0x3U }
};

#define VALUES_VARIANT_WORD_COUNT	(sizeof(values_variant_words) / sizeof(values_variant_words[0]))

/* The longhand of each part of font-variant, by enum css_font_variant_part. */
static const int values_variant_properties[CSS_FONT_VARIANT_ALL] = {
	CSS_PROP_FONT_VARIANT_LIGATURES, CSS_PROP_FONT_VARIANT_CAPS, CSS_PROP_FONT_VARIANT_ALTERNATES,
	CSS_PROP_FONT_VARIANT_NUMERIC, CSS_PROP_FONT_VARIANT_EAST_ASIAN, CSS_PROP_FONT_VARIANT_POSITION,
	CSS_PROP_FONT_VARIANT_EMOJI
};

/* The words of scroll-snap-type's axis. */
static const struct values_keyword values_snap_axis[] = {
	{ "x", CSS_SNAP_X },
	{ "y", CSS_SNAP_Y },
	{ "block", CSS_SNAP_BLOCK },
	{ "inline", CSS_SNAP_INLINE },
	{ "both", CSS_SNAP_BOTH },
	{ NULL, 0 }
};

static const struct values_keyword values_snap_strictness[] = {
	{ "proximity", 0 },
	{ "mandatory", CSS_SNAP_MANDATORY },
	{ NULL, 0 }
};

/* The keywords of scroll-snap-align. */
static const struct values_keyword values_snap_align[] = {
	{ "none", CSS_SNAP_ALIGN_NONE },
	{ "start", CSS_SNAP_ALIGN_START },
	{ "end", CSS_SNAP_ALIGN_END },
	{ "center", CSS_SNAP_ALIGN_CENTER },
	{ NULL, 0 }
};

/* The keywords of scroll-snap-stop. */
static const struct values_keyword values_snap_stop[] = {
	{ "normal", CSS_SNAP_STOP_NORMAL },
	{ "always", CSS_SNAP_STOP_ALWAYS },
	{ NULL, 0 }
};

/* The keywords of overscroll-behavior-x and -y. */
static const struct values_keyword values_overscroll[] = {
	{ "auto", CSS_OVERSCROLL_AUTO },
	{ "contain", CSS_OVERSCROLL_CONTAIN },
	{ "none", CSS_OVERSCROLL_NONE },
	{ "chain", CSS_OVERSCROLL_CHAIN },
	{ NULL, 0 }
};

/* The keywords of scrollbar-width. */
static const struct values_keyword values_scrollbar_width[] = {
	{ "auto", CSS_SCROLLBAR_AUTO },
	{ "thin", CSS_SCROLLBAR_THIN },
	{ "none", CSS_SCROLLBAR_NONE },
	{ NULL, 0 }
};

/* The keywords of scroll-behavior. */
static const struct values_keyword values_scroll_behavior[] = {
	{ "auto", CSS_SCROLL_BEHAVIOR_AUTO },
	{ "smooth", CSS_SCROLL_BEHAVIOR_SMOOTH },
	{ NULL, 0 }
};

/* Set once a scroll-snap-type other than none was read (any thread reads style sheets; never taken back). */
static int values_snap_seen;

/* The keywords of border-collapse. */
static const struct values_keyword values_border_collapse[] = {
	{ "separate", 0 },
	{ "collapse", 1 },
	{ NULL, 0 }
};

/* The keywords of border-image-repeat, numbered as the style's repeat modes. */
static const struct values_keyword values_border_image_repeat[] = {
	{ "stretch", 0 },
	{ "repeat", 1 },
	{ "round", 2 },
	{ "space", 3 },
	{ NULL, 0 }
};

/* The keywords of caption-side. */
static const struct values_keyword values_caption_side[] = {
	{ "top", 0 },
	{ "bottom", 1 },
	{ NULL, 0 }
};

/* The keywords of table-layout (css_style's table_layout). */
static const struct values_keyword values_table_layout[] = {
	{ "auto", 0 },
	{ "fixed", 1 },
	{ NULL, 0 }
};

/* The keywords of column-fill, column-span and the fragmentation breaks (css_style's multicol_fill, multicol_span and break_*). */
static const struct values_keyword values_column_fill[] = {
	{ "balance", 0 },
	{ "auto", 1 },
	{ "balance-all", 2 },
	{ NULL, 0 }
};
static const struct values_keyword values_column_span[] = {
	{ "none", 0 },
	{ "all", 1 },
	{ NULL, 0 }
};
static const struct values_keyword values_break[] = {
	{ "auto", 0 },
	{ "avoid", 1 },
	{ "always", 2 },
	{ "all", 3 },
	{ "avoid-page", 4 },
	{ "page", 5 },
	{ "left", 6 },
	{ "right", 7 },
	{ "recto", 8 },
	{ "verso", 9 },
	{ "column", 10 },
	{ "avoid-column", 11 },
	{ "region", 12 },
	{ "avoid-region", 13 },
	{ NULL, 0 }
};
static const struct values_keyword values_break_inside[] = {
	{ "auto", 0 },
	{ "avoid", 1 },
	{ "avoid-page", 4 },
	{ "avoid-column", 11 },
	{ "avoid-region", 13 },
	{ NULL, 0 }
};

/* The keywords of container-type. */
static const struct values_keyword values_container_type[] = {
	{ "normal", CSS_CONTAINER_NORMAL },
	{ "inline-size", CSS_CONTAINER_INLINE_SIZE },
	{ "size", CSS_CONTAINER_SIZE },
	{ NULL, 0 }
};

/* The keywords of direction. */
static const struct values_keyword values_direction[] = {
	{ "ltr", CSS_DIRECTION_LTR },
	{ "rtl", CSS_DIRECTION_RTL },
	{ NULL, 0 }
};

/* The keywords of unicode-bidi. */
static const struct values_keyword values_unicode_bidi[] = {
	{ "normal", CSS_UNICODE_BIDI_NORMAL },
	{ "embed", CSS_UNICODE_BIDI_EMBED },
	{ "isolate", CSS_UNICODE_BIDI_ISOLATE },
	{ "bidi-override", CSS_UNICODE_BIDI_BIDI_OVERRIDE },
	{ "isolate-override", CSS_UNICODE_BIDI_ISOLATE_OVERRIDE },
	{ "plaintext", CSS_UNICODE_BIDI_PLAINTEXT },
	{ NULL, 0 }
};

/* Vertical-lr is laid out in Flexbox; vertical-rl is retained for Grid item classification. */
static const struct values_keyword values_writing_mode[] = {
	{ "horizontal-tb", CSS_WRITING_HORIZONTAL_TB },
	{ "vertical-lr", CSS_WRITING_VERTICAL_LR },
	{ "vertical-rl", CSS_WRITING_VERTICAL_RL },
	{ "sideways-lr", 3 },
	{ "sideways-rl", 4 },
	{ NULL, 0 }
};

/* The glyph orientation retained for vertical inline layout. */
static const struct values_keyword values_text_orientation[] = {
	{ "mixed", CSS_TEXT_ORIENTATION_MIXED },
	{ "upright", CSS_TEXT_ORIENTATION_UPRIGHT },
	{ "sideways", CSS_TEXT_ORIENTATION_SIDEWAYS },
	{ NULL, 0 }
};

/* Whether vertical text is combined upright. */
static const struct values_keyword values_text_combine[] = {
	{ "none", CSS_TEXT_COMBINE_NONE },
	{ "all", CSS_TEXT_COMBINE_ALL },
	{ NULL, 0 }
};

/* The keywords of vertical-align (a length or percentage is the other form). */
static const struct values_keyword values_vertical_align[] = {
	{ "baseline", CSS_VALIGN_BASELINE },
	{ "top", CSS_VALIGN_TOP },
	{ "middle", CSS_VALIGN_MIDDLE },
	{ "bottom", CSS_VALIGN_BOTTOM },
	{ "text-top", CSS_VALIGN_TEXT_TOP },
	{ "text-bottom", CSS_VALIGN_TEXT_BOTTOM },
	{ "sub", CSS_VALIGN_SUB },
	{ "super", CSS_VALIGN_SUPER },
	{ "-webkit-baseline-middle", CSS_VALIGN_WEBKIT_BASELINE_MIDDLE },
	{ NULL, 0 }
};

/* The keywords of flex-direction. */
static const struct values_keyword values_flex_direction[] = {
	{ "row", CSS_FLEX_ROW },
	{ "row-reverse", CSS_FLEX_ROW_REVERSE },
	{ "column", CSS_FLEX_COLUMN },
	{ "column-reverse", CSS_FLEX_COLUMN_REVERSE },
	{ NULL, 0 }
};

/* The keywords of flex-wrap. */
static const struct values_keyword values_flex_wrap[] = {
	{ "nowrap", CSS_FLEX_NOWRAP },
	{ "wrap", CSS_FLEX_WRAP },
	{ "wrap-reverse", CSS_FLEX_WRAP_REVERSE },
	{ NULL, 0 }
};

/* The keywords of the alignment properties; justify-* keeps physical left and right distinct. */
static const struct values_keyword values_align[] = {
	{ "auto", CSS_ALIGN_AUTO },
	{ "normal", CSS_ALIGN_NORMAL },
	{ "stretch", CSS_ALIGN_STRETCH },
	{ "flex-start", CSS_ALIGN_FLEX_START },
	{ "start", CSS_ALIGN_START },
	{ "self-start", CSS_ALIGN_SELF_START },
	{ "left", CSS_ALIGN_LEFT },
	{ "flex-end", CSS_ALIGN_FLEX_END },
	{ "end", CSS_ALIGN_END },
	{ "self-end", CSS_ALIGN_SELF_END },
	{ "right", CSS_ALIGN_RIGHT },
	{ "center", CSS_ALIGN_CENTER },
	{ "baseline", CSS_ALIGN_BASELINE },
	{ "first", CSS_ALIGN_BASELINE },
	{ "space-between", CSS_ALIGN_SPACE_BETWEEN },
	{ "space-around", CSS_ALIGN_SPACE_AROUND },
	{ "space-evenly", CSS_ALIGN_SPACE_EVENLY },
	{ "anchor-center", CSS_ALIGN_ANCHOR_CENTER },
	{ NULL, 0 }
};

/* The keywords of position. */
static const struct values_keyword values_position[] = {
	{ "static", CSS_POSITION_STATIC },
	{ "relative", CSS_POSITION_RELATIVE },
	{ "absolute", CSS_POSITION_ABSOLUTE },
	{ "fixed", CSS_POSITION_FIXED },
	{ "sticky", CSS_POSITION_STICKY },
	{ NULL, 0 }
};

/* The keywords of float. */
static const struct values_keyword values_float[] = {
	{ "none", CSS_FLOAT_NONE },
	{ "left", CSS_FLOAT_LEFT },
	{ "right", CSS_FLOAT_RIGHT },
	{ "inline-start", CSS_FLOAT_LEFT },
	{ "inline-end", CSS_FLOAT_RIGHT },
	{ NULL, 0 }
};

/* The keywords of overflow (one value for both axes in this pass). */
static const struct values_keyword values_overflow[] = {
	{ "visible", CSS_OVERFLOW_VISIBLE },
	{ "hidden", CSS_OVERFLOW_HIDDEN },
	{ "clip", CSS_OVERFLOW_CLIP },
	{ "scroll", CSS_OVERFLOW_SCROLL },
	{ "auto", CSS_OVERFLOW_AUTO },
	{ "overlay", CSS_OVERFLOW_AUTO },
	{ NULL, 0 }
};

/* The keywords of clear. */
static const struct values_keyword values_clear[] = {
	{ "none", CSS_FLOAT_NONE },
	{ "left", CSS_FLOAT_LEFT },
	{ "right", CSS_FLOAT_RIGHT },
	{ "both", CSS_CLEAR_BOTH },
	{ "inline-start", CSS_FLOAT_LEFT },
	{ "inline-end", CSS_FLOAT_RIGHT },
	{ NULL, 0 }
};

/* The keywords of content-visibility. */
static const struct values_keyword values_content_visibility[] = {
	{ "visible", 0 },
	{ "auto", 1 },
	{ "hidden", 2 },
	{ NULL, 0 }
};

/* The keywords of visibility. */
static const struct values_keyword values_visibility[] = {
	{ "visible", 0 },
	{ "hidden", 1 },
	{ "collapse", 2 },
	{ NULL, 0 }
};

/* The keywords of overlay. */
static const struct values_keyword values_overlay[] = {
	{ "none", 0 },
	{ "auto", 1 },
	{ NULL, 0 }
};

/* The keywords of transform-box, by enum css_transform_box. */
static const struct values_keyword values_transform_box[] = {
	{ "view-box", CSS_TRANSFORM_BOX_VIEW },
	{ "content-box", CSS_TRANSFORM_BOX_CONTENT },
	{ "border-box", CSS_TRANSFORM_BOX_BORDER },
	{ "fill-box", CSS_TRANSFORM_BOX_FILL },
	{ "stroke-box", CSS_TRANSFORM_BOX_STROKE },
	{ NULL, 0 }
};

/* The keywords of stroke-linecap. */
static const struct values_keyword values_stroke_linecap[] = {
	{ "butt", 0 },
	{ "round", 1 },
	{ "square", 2 },
	{ NULL, 0 }
};

/* The keywords of stroke-linejoin (miter-clip and arcs are drawn as miter). */
static const struct values_keyword values_stroke_linejoin[] = {
	{ "miter", 0 },
	{ "miter-clip", 0 },
	{ "round", 1 },
	{ "bevel", 2 },
	{ "arcs", 0 },
	{ NULL, 0 }
};

/* The keywords of fill-rule. */
static const struct values_keyword values_fill_rule[] = {
	{ "nonzero", 0 },
	{ "evenodd", 1 },
	{ NULL, 0 }
};

/* The keywords of text-anchor. */
static const struct values_keyword values_text_anchor[] = {
	{ "start", 0 },
	{ "middle", 1 },
	{ "end", 2 },
	{ NULL, 0 }
};

/* The keywords of dominant-baseline (use-script is alphabetic). */
static const struct values_keyword values_dominant_baseline[] = {
	{ "auto", 0 },
	{ "use-script", 1 },
	{ "alphabetic", 1 },
	{ "middle", 2 },
	{ "central", 3 },
	{ "hanging", 4 },
	{ "mathematical", 5 },
	{ "ideographic", 6 },
	{ "text-before-edge", 7 },
	{ "text-after-edge", 8 },
	{ NULL, 0 }
};

/* The keywords of image-rendering, those Chrome takes. */
static const struct values_keyword values_image_rendering[] = {
	{ "auto", 0 },
	{ "pixelated", 1 },
	{ "crisp-edges", 2 },
	{ "-webkit-optimize-contrast", 3 },
	{ NULL, 0 }
};

/* The keywords of pointer-events. */
static const struct values_keyword values_pointer_events[] = {
	{ "auto", CSS_POINTER_AUTO },
	{ "none", CSS_POINTER_NONE },
	{ "visiblepainted", CSS_POINTER_VISIBLE_PAINTED },
	{ "visiblefill", CSS_POINTER_VISIBLE_FILL },
	{ "visiblestroke", CSS_POINTER_VISIBLE_STROKE },
	{ "visible", CSS_POINTER_VISIBLE },
	{ "painted", CSS_POINTER_PAINTED },
	{ "fill", CSS_POINTER_FILL },
	{ "stroke", CSS_POINTER_STROKE },
	{ "all", CSS_POINTER_ALL },
	{ "bounding-box", CSS_POINTER_BOUNDING_BOX },
	{ NULL, 0 }
};

/* The keywords of user-select; Chrome takes these four only. */
static const struct values_keyword values_user_select[] = {
	{ "auto", CSS_USER_SELECT_AUTO },
	{ "text", CSS_USER_SELECT_TEXT },
	{ "none", CSS_USER_SELECT_NONE },
	{ "all", CSS_USER_SELECT_ALL },
	{ NULL, 0 }
};

/* The keywords of border-style. */
static const struct values_keyword values_border_style[] = {
	{ "none", CSS_BORDER_NONE },
	{ "hidden", CSS_BORDER_HIDDEN },
	{ "solid", CSS_BORDER_SOLID },
	{ "dashed", CSS_BORDER_DASHED },
	{ "dotted", CSS_BORDER_DOTTED },
	{ "double", CSS_BORDER_DOUBLE },
	{ "groove", CSS_BORDER_GROOVE },
	{ "ridge", CSS_BORDER_RIDGE },
	{ "inset", CSS_BORDER_INSET },
	{ "outset", CSS_BORDER_OUTSET },
	{ NULL, 0 }
};

/* The keywords of box-sizing. */
static const struct values_keyword values_box_sizing[] = {
	{ "content-box", CSS_BOX_SIZING_CONTENT },
	{ "border-box", CSS_BOX_SIZING_BORDER },
	{ NULL, 0 }
};

/* The keywords of box-decoration-break. */
static const struct values_keyword values_box_decoration_break[] = {
	{ "slice", CSS_BOX_DECORATION_SLICE },
	{ "clone", CSS_BOX_DECORATION_CLONE },
	{ NULL, 0 }
};

/* The keywords of border widths, in pixels. */
static const struct values_keyword values_border_width[] = {
	{ "thin", 1 },
	{ "medium", 3 },
	{ "thick", 5 },
	{ NULL, 0 }
};

/* The keywords of font-weight. */
static const struct values_keyword values_font_weight[] = {
	{ "normal", 400 },
	{ "bold", 700 },
	{ "bolder", CSS_FONT_WEIGHT_BOLDER },
	{ "lighter", CSS_FONT_WEIGHT_LIGHTER },
	{ NULL, 0 }
};

/* The keywords of font-style. */
static const struct values_keyword values_font_style[] = {
	{ "normal", 0 },
	{ "italic", 1 },
	{ "oblique", CSS_FONT_STYLE_OBLIQUE },
	{ NULL, 0 }
};

/* The keywords of font-size, in pixels at the default size of 16. */
static const struct values_keyword values_font_size[] = {
	{ "xx-small", 9 },
	{ "x-small", 10 },
	{ "small", 13 },
	{ "medium", 16 },
	{ "large", 18 },
	{ "x-large", 24 },
	{ "xx-large", 32 },
	{ "xxx-large", 48 },
	{ NULL, 0 }
};

/* The keywords of text-align. */
static const struct values_keyword values_text_align[] = {
	{ "start", CSS_TEXT_ALIGN_START },
	{ "left", CSS_TEXT_ALIGN_LEFT },
	{ "right", CSS_TEXT_ALIGN_RIGHT },
	{ "center", CSS_TEXT_ALIGN_CENTER },
	{ "justify", CSS_TEXT_ALIGN_JUSTIFY },
	{ "end", CSS_TEXT_ALIGN_END },
	{ "-webkit-left", CSS_TEXT_ALIGN_WEBKIT_LEFT },
	{ "-webkit-right", CSS_TEXT_ALIGN_WEBKIT_RIGHT },
	{ "-webkit-center", CSS_TEXT_ALIGN_WEBKIT_CENTER },
	{ "-internal-center", CSS_TEXT_ALIGN_INTERNAL_CENTER },
	{ NULL, 0 }
};

/* The keywords of text-align-last. */
static const struct values_keyword values_text_align_last[] = {
	{ "auto", CSS_TEXT_ALIGN_AUTO },
	{ "start", CSS_TEXT_ALIGN_START },
	{ "end", CSS_TEXT_ALIGN_END },
	{ "left", CSS_TEXT_ALIGN_LEFT },
	{ "right", CSS_TEXT_ALIGN_RIGHT },
	{ "center", CSS_TEXT_ALIGN_CENTER },
	{ "justify", CSS_TEXT_ALIGN_JUSTIFY },
	{ NULL, 0 }
};

/* The supported predefined cursor keywords, shared by ordinary and inline declarations. */
static const struct values_keyword values_cursor[] = {
	{ "auto", CSS_CURSOR_AUTO },
	{ "default", CSS_CURSOR_DEFAULT },
	{ "none", CSS_CURSOR_NONE },
	{ "context-menu", CSS_CURSOR_CONTEXT_MENU },
	{ "help", CSS_CURSOR_HELP },
	{ "pointer", CSS_CURSOR_POINTER },
	{ "progress", CSS_CURSOR_PROGRESS },
	{ "wait", CSS_CURSOR_WAIT },
	{ "cell", CSS_CURSOR_CELL },
	{ "crosshair", CSS_CURSOR_CROSSHAIR },
	{ "text", CSS_CURSOR_TEXT },
	{ "vertical-text", CSS_CURSOR_VERTICAL_TEXT },
	{ "alias", CSS_CURSOR_ALIAS },
	{ "copy", CSS_CURSOR_COPY },
	{ "move", CSS_CURSOR_MOVE },
	{ "no-drop", CSS_CURSOR_NO_DROP },
	{ "not-allowed", CSS_CURSOR_NOT_ALLOWED },
	{ "e-resize", CSS_CURSOR_E_RESIZE },
	{ "n-resize", CSS_CURSOR_N_RESIZE },
	{ "ne-resize", CSS_CURSOR_NE_RESIZE },
	{ "nw-resize", CSS_CURSOR_NW_RESIZE },
	{ "s-resize", CSS_CURSOR_S_RESIZE },
	{ "se-resize", CSS_CURSOR_SE_RESIZE },
	{ "sw-resize", CSS_CURSOR_SW_RESIZE },
	{ "w-resize", CSS_CURSOR_W_RESIZE },
	{ "ew-resize", CSS_CURSOR_EW_RESIZE },
	{ "ns-resize", CSS_CURSOR_NS_RESIZE },
	{ "nesw-resize", CSS_CURSOR_NESW_RESIZE },
	{ "nwse-resize", CSS_CURSOR_NWSE_RESIZE },
	{ "col-resize", CSS_CURSOR_COL_RESIZE },
	{ "row-resize", CSS_CURSOR_ROW_RESIZE },
	{ "all-scroll", CSS_CURSOR_ALL_SCROLL },
	{ "grab", CSS_CURSOR_GRAB },
	{ "grabbing", CSS_CURSOR_GRABBING },
	{ "zoom-in", CSS_CURSOR_ZOOM_IN },
	{ "zoom-out", CSS_CURSOR_ZOOM_OUT },
	{ "-webkit-grab", CSS_CURSOR_GRAB },
	{ "-webkit-grabbing", CSS_CURSOR_GRABBING },
	{ "-webkit-zoom-in", CSS_CURSOR_ZOOM_IN },
	{ "-webkit-zoom-out", CSS_CURSOR_ZOOM_OUT },
	{ NULL, 0 }
};

/* The native computed text-transform keywords accepted by the CSS2 property. */
static const struct values_keyword values_text_transform[] = {
	{ "none", CSS_TEXT_TRANSFORM_NONE },
	{ "capitalize", CSS_TEXT_TRANSFORM_CAPITALIZE },
	{ "uppercase", CSS_TEXT_TRANSFORM_UPPERCASE },
	{ "lowercase", CSS_TEXT_TRANSFORM_LOWERCASE },
	{ "math-auto", CSS_TEXT_TRANSFORM_MATH_AUTO },
	{ NULL, 0 }
};

/* The keywords of text-overflow: one keyword, the two-value form is not accepted. */
static const struct values_keyword values_text_overflow[] = {
	{ "clip", CSS_TEXT_OVERFLOW_CLIP },
	{ "ellipsis", CSS_TEXT_OVERFLOW_ELLIPSIS },
	{ NULL, 0 }
};

/* The keywords of -webkit-box-orient: a horizontal or vertical stack, or the axis of the writing. */
static const struct values_keyword values_box_orient[] = {
	{ "horizontal", CSS_BOX_ORIENT_HORIZONTAL },
	{ "vertical", CSS_BOX_ORIENT_VERTICAL },
	{ "inline-axis", CSS_BOX_ORIENT_HORIZONTAL },
	{ "block-axis", CSS_BOX_ORIENT_VERTICAL },
	{ NULL, 0 }
};

/* The keywords of field-sizing. */
static const struct values_keyword values_field_sizing[] = {
	{ "fixed", CSS_FIELD_SIZING_FIXED },
	{ "content", CSS_FIELD_SIZING_CONTENT },
	{ NULL, 0 }
};

/* The keywords of appearance: none, or a theme's drawing (every other keyword but menulist-button draws a control as auto does). */
static const struct values_keyword values_appearance[] = {
	{ "none", CSS_APPEARANCE_NONE },
	{ "auto", CSS_APPEARANCE_AUTO },
	{ "menulist-button", CSS_APPEARANCE_MENULIST_BUTTON },
	{ "textfield", CSS_APPEARANCE_AUTO },
	{ "searchfield", CSS_APPEARANCE_AUTO },
	{ "textarea", CSS_APPEARANCE_AUTO },
	{ "push-button", CSS_APPEARANCE_AUTO },
	{ "button", CSS_APPEARANCE_AUTO },
	{ "checkbox", CSS_APPEARANCE_AUTO },
	{ "radio", CSS_APPEARANCE_AUTO },
	{ "menulist", CSS_APPEARANCE_AUTO },
	{ "listbox", CSS_APPEARANCE_AUTO },
	{ "meter", CSS_APPEARANCE_AUTO },
	{ "progress-bar", CSS_APPEARANCE_AUTO },
	{ NULL, 0 }
};

/* The keywords of word-break. */
static const struct values_keyword values_word_break[] = {
	{ "normal", CSS_WORD_BREAK_NORMAL },
	{ "break-all", CSS_WORD_BREAK_BREAK_ALL },
	{ "keep-all", CSS_WORD_BREAK_KEEP_ALL },
	{ "break-word", CSS_WORD_BREAK_BREAK_WORD },
	{ "auto-phrase", CSS_WORD_BREAK_AUTO_PHRASE },
	{ NULL, 0 }
};

/* The keywords of line-break. */
static const struct values_keyword values_line_break[] = {
	{ "auto", CSS_LINE_BREAK_AUTO },
	{ "loose", CSS_LINE_BREAK_LOOSE },
	{ "normal", CSS_LINE_BREAK_NORMAL },
	{ "strict", CSS_LINE_BREAK_STRICT },
	{ "anywhere", CSS_LINE_BREAK_ANYWHERE },
	{ NULL, 0 }
};

/* The keywords of -webkit-line-break (after-white-space maps to auto; anywhere is not accepted). */
static const struct values_keyword values_webkit_line_break[] = {
	{ "auto", CSS_LINE_BREAK_AUTO },
	{ "loose", CSS_LINE_BREAK_LOOSE },
	{ "normal", CSS_LINE_BREAK_NORMAL },
	{ "strict", CSS_LINE_BREAK_STRICT },
	{ "after-white-space", CSS_LINE_BREAK_AUTO },
	{ NULL, 0 }
};

/* The keywords of hyphens. */
static const struct values_keyword values_hyphens[] = {
	{ "none", CSS_HYPHENS_NONE },
	{ "manual", CSS_HYPHENS_MANUAL },
	{ "auto", CSS_HYPHENS_AUTO },
	{ NULL, 0 }
};

/* The keywords of math-style and math-shift. */
static const struct values_keyword values_math_style[] = {
	{ "normal", CSS_MATH_STYLE_NORMAL },
	{ "compact", CSS_MATH_STYLE_COMPACT },
	{ NULL, 0 }
};

/* The keywords of ruby-position, ruby-align and ruby-overhang. */
static const struct values_keyword values_ruby_position[] = {
	{ "over", CSS_RUBY_POSITION_OVER },
	{ "under", CSS_RUBY_POSITION_UNDER },
	{ NULL, 0 }
};
static const struct values_keyword values_ruby_align[] = {
	{ "space-around", CSS_RUBY_ALIGN_SPACE_AROUND },
	{ "start", CSS_RUBY_ALIGN_START },
	{ "center", CSS_RUBY_ALIGN_CENTER },
	{ "space-between", CSS_RUBY_ALIGN_SPACE_BETWEEN },
	{ NULL, 0 }
};
static const struct values_keyword values_ruby_overhang[] = {
	{ "auto", CSS_RUBY_OVERHANG_AUTO },
	{ "none", CSS_RUBY_OVERHANG_NONE },
	{ "spaces", CSS_RUBY_OVERHANG_SPACES },
	{ NULL, 0 }
};

/* The keywords of overflow-wrap and of its alias word-wrap. */
static const struct values_keyword values_overflow_wrap[] = {
	{ "normal", CSS_OVERFLOW_WRAP_NORMAL },
	{ "break-word", CSS_OVERFLOW_WRAP_BREAK_WORD },
	{ "anywhere", CSS_OVERFLOW_WRAP_ANYWHERE },
	{ NULL, 0 }
};

/* The keywords of object-fit. */
static const struct values_keyword values_object_fit[] = {
	{ "fill", CSS_OBJECT_FIT_FILL },
	{ "contain", CSS_OBJECT_FIT_CONTAIN },
	{ "cover", CSS_OBJECT_FIT_COVER },
	{ "none", CSS_OBJECT_FIT_NONE },
	{ "scale-down", CSS_OBJECT_FIT_SCALE_DOWN },
	{ NULL, 0 }
};

/* The keywords of overflow-anchor. */
static const struct values_keyword values_overflow_anchor[] = {
	{ "auto", CSS_OVERFLOW_ANCHOR_AUTO },
	{ "none", CSS_OVERFLOW_ANCHOR_NONE },
	{ NULL, 0 }
};

/* The keywords of backface-visibility. */
static const struct values_keyword values_backface_visibility[] = {
	{ "visible", 0 },
	{ "hidden", 1 },
	{ NULL, 0 }
};

/* The keywords of transform-style. */
static const struct values_keyword values_transform_style[] = {
	{ "flat", 0 },
	{ "preserve-3d", 1 },
	{ NULL, 0 }
};

/* The keywords of white-space. */
static const struct values_keyword values_white_space[] = {
	{ "normal", CSS_WHITE_SPACE_NORMAL },
	{ "pre", CSS_WHITE_SPACE_PRE },
	{ "nowrap", CSS_WHITE_SPACE_NOWRAP },
	{ "pre-wrap", CSS_WHITE_SPACE_PRE_WRAP },
	{ "pre-line", CSS_WHITE_SPACE_PRE_LINE },
	{ "break-spaces", CSS_WHITE_SPACE_BREAK_SPACES },
	{ NULL, 0 }
};

/* The keywords of white-space-collapse: white-space's collapse part. */
static const struct values_keyword values_white_space_collapse[] = {
	{ "collapse", CSS_WHITE_SPACE_NORMAL },
	{ "preserve", CSS_WHITE_SPACE_PRE_WRAP },
	{ "preserve-breaks", CSS_WHITE_SPACE_PRE_LINE },
	{ "break-spaces", CSS_WHITE_SPACE_BREAK_SPACES },
	{ NULL, 0 }
};

/* The keywords of text-wrap-mode: white-space's wrapping bit. */
static const struct values_keyword values_text_wrap_mode[] = {
	{ "wrap", CSS_WHITE_SPACE_NORMAL },
	{ "nowrap", CSS_WHITE_SPACE_NOWRAP },
	{ NULL, 0 }
};

/* The keywords of text-box-trim. */
static const struct values_keyword values_text_box_trim[] = {
	{ "none", CSS_TEXT_BOX_TRIM_NONE },
	{ "trim-start", CSS_TEXT_BOX_TRIM_START },
	{ "trim-end", CSS_TEXT_BOX_TRIM_END },
	{ "trim-both", CSS_TEXT_BOX_TRIM_BOTH },
	{ NULL, 0 }
};

/* The words of text-box-edge over the text, and those under it. */
static const struct values_keyword values_text_box_over[] = {
	{ "text", CSS_TEXT_BOX_EDGE_TEXT },
	{ "cap", CSS_TEXT_BOX_EDGE_CAP },
	{ "ex", CSS_TEXT_BOX_EDGE_EX },
	{ NULL, 0 }
};
static const struct values_keyword values_text_box_under[] = {
	{ "text", CSS_TEXT_BOX_EDGE_TEXT },
	{ "alphabetic", CSS_TEXT_BOX_EDGE_ALPHABETIC },
	{ NULL, 0 }
};

/* The keywords of text-wrap-style. */
static const struct values_keyword values_text_wrap_style[] = {
	{ "auto", CSS_TEXT_WRAP_STYLE_AUTO },
	{ "balance", CSS_TEXT_WRAP_STYLE_BALANCE },
	{ "stable", CSS_TEXT_WRAP_STYLE_STABLE },
	{ "pretty", CSS_TEXT_WRAP_STYLE_PRETTY },
	{ NULL, 0 }
};

/* The keywords of text-spacing-trim. */
static const struct values_keyword values_text_spacing_trim[] = {
	{ "normal", CSS_TEXT_SPACING_TRIM_NORMAL },
	{ "space-all", CSS_TEXT_SPACING_TRIM_SPACE_ALL },
	{ "space-first", CSS_TEXT_SPACING_TRIM_SPACE_FIRST },
	{ "trim-start", CSS_TEXT_SPACING_TRIM_TRIM_START },
	{ NULL, 0 }
};

/* The keywords of resize. */
static const struct values_keyword values_resize[] = {
	{ "none", CSS_RESIZE_NONE },
	{ "both", CSS_RESIZE_BOTH },
	{ "horizontal", CSS_RESIZE_HORIZONTAL },
	{ "vertical", CSS_RESIZE_VERTICAL },
	{ "block", CSS_RESIZE_BLOCK },
	{ "inline", CSS_RESIZE_INLINE },
	{ "auto", CSS_RESIZE_AUTO },
	{ NULL, 0 }
};

/* The keywords of text-rendering. */
static const struct values_keyword values_text_rendering[] = {
	{ "auto", 0 },
	{ "optimizespeed", 1 },
	{ "optimizelegibility", 2 },
	{ "geometricprecision", 3 },
	{ NULL, 0 }
};

/* The keywords of print-color-adjust. */
static const struct values_keyword values_print_color_adjust[] = {
	{ "economy", 0 },
	{ "exact", 1 },
	{ NULL, 0 }
};

/* The keywords of -webkit-font-smoothing. */
static const struct values_keyword values_font_smoothing[] = {
	{ "auto", 0 },
	{ "none", 1 },
	{ "antialiased", 2 },
	{ "subpixel-antialiased", 3 },
	{ NULL, 0 }
};

/* The keywords of forced-color-adjust. */
static const struct values_keyword values_forced_color_adjust[] = {
	{ "auto", 0 },
	{ "none", 1 },
	{ "preserve-parent-color", 2 },
	{ NULL, 0 }
};

/* The keywords of empty-cells. */
static const struct values_keyword values_empty_cells[] = {
	{ "show", CSS_EMPTY_CELLS_SHOW },
	{ "hide", CSS_EMPTY_CELLS_HIDE },
	{ NULL, 0 }
};

/* The keywords of text-decoration-style. */
static const struct values_keyword values_decoration_styles[] = {
	{ "solid", CSS_DECORATION_SOLID },
	{ "double", CSS_DECORATION_DOUBLE },
	{ "dotted", CSS_DECORATION_DOTTED },
	{ "dashed", CSS_DECORATION_DASHED },
	{ "wavy", CSS_DECORATION_WAVY },
	{ NULL, 0 }
};

/* The shapes of text-emphasis-style. */
static const struct values_keyword values_emphasis_shapes[] = {
	{ "dot", CSS_EMPHASIS_DOT },
	{ "circle", CSS_EMPHASIS_CIRCLE },
	{ "double-circle", CSS_EMPHASIS_DOUBLE_CIRCLE },
	{ "triangle", CSS_EMPHASIS_TRIANGLE },
	{ "sesame", CSS_EMPHASIS_SESAME },
	{ NULL, 0 }
};

/* The keywords of text-decoration-skip-ink. */
static const struct values_keyword values_decoration_skip_inks[] = {
	{ "auto", CSS_DECORATION_SKIP_AUTO },
	{ "none", CSS_DECORATION_SKIP_NONE },
	{ "all", CSS_DECORATION_SKIP_ALL },
	{ NULL, 0 }
};

/* The keywords of list-style-type. */
static const struct values_keyword values_list_style[] = {
	{ "disc", CSS_LIST_DISC },
	{ "circle", CSS_LIST_CIRCLE },
	{ "square", CSS_LIST_SQUARE },
	{ "decimal", CSS_LIST_DECIMAL },
	{ "none", CSS_LIST_NONE },
	{ "disclosure-closed", CSS_LIST_DISCLOSURE_CLOSED },
	{ "disclosure-open", CSS_LIST_DISCLOSURE_OPEN },
	{ NULL, 0 }
};

/* The keywords of background-clip. */
static const struct values_keyword values_background_clip[] = {
	{ "border-box", 0 },
	{ "padding-box", 1 },
	{ "content-box", 2 },
	{ "text", 3 },
	{ NULL, 0 }
};

/* The keywords of background-origin. */
static const struct values_keyword values_background_origin[] = {
	{ "padding-box", CSS_BACKGROUND_ORIGIN_PADDING },
	{ "border-box", CSS_BACKGROUND_ORIGIN_BORDER },
	{ "content-box", CSS_BACKGROUND_ORIGIN_CONTENT },
	{ NULL, 0 }
};

/* The keywords of list-style-position. */
static const struct values_keyword values_list_position[] = {
	{ "outside", 0 },
	{ "inside", 1 },
	{ NULL, 0 }
};

/* The CSS-wide keywords. */
static const struct values_keyword values_wide[] = {
	{ "inherit", CSS_VALUE_INHERIT },
	{ "initial", CSS_VALUE_INITIAL },
	{ "unset", CSS_VALUE_UNSET },
	{ "revert", CSS_VALUE_UNSET },
	{ "revert-layer", CSS_VALUE_UNSET },
	{ NULL, 0 }
};

/* The values of background-repeat's keywords, packed as CSS_REPEAT_AXES(across, down). */
static const struct values_keyword values_repeat[] = {
	{ "repeat", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_REPEAT, CSS_REPEAT_AXIS_REPEAT) },
	{ "repeat-x", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_REPEAT, CSS_REPEAT_AXIS_NO_REPEAT) },
	{ "repeat-y", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_NO_REPEAT, CSS_REPEAT_AXIS_REPEAT) },
	{ "no-repeat", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_NO_REPEAT, CSS_REPEAT_AXIS_NO_REPEAT) },
	{ "space", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_SPACE, CSS_REPEAT_AXIS_SPACE) },
	{ "round", CSS_REPEAT_AXES(CSS_REPEAT_AXIS_ROUND, CSS_REPEAT_AXIS_ROUND) },
	{ NULL, 0 }
};

/* The values of background-attachment. */
static const struct values_keyword values_attachment[] = {
	{ "scroll", CSS_BACKGROUND_SCROLL },
	{ "fixed", CSS_BACKGROUND_FIXED },
	{ "local", CSS_BACKGROUND_LOCAL },
	{ NULL, 0 }
};

/* The boxes of mask-origin (an SVG box stands for the CSS box of an element with no SVG layout). */
static const struct values_keyword values_mask_origins[] = {
	{ "border-box", CSS_MASK_BORDER },
	{ "padding-box", CSS_MASK_PADDING },
	{ "content-box", CSS_MASK_CONTENT },
	{ "fill-box", CSS_MASK_CONTENT },
	{ "stroke-box", CSS_MASK_BORDER },
	{ "view-box", CSS_MASK_BORDER },
	{ NULL, 0 }
};

/* The boxes of mask-clip: those of mask-origin and no-clip. */
static const struct values_keyword values_mask_clips[] = {
	{ "border-box", CSS_MASK_BORDER },
	{ "padding-box", CSS_MASK_PADDING },
	{ "content-box", CSS_MASK_CONTENT },
	{ "fill-box", CSS_MASK_CONTENT },
	{ "stroke-box", CSS_MASK_BORDER },
	{ "view-box", CSS_MASK_BORDER },
	{ "no-clip", CSS_MASK_NO_CLIP },
	{ NULL, 0 }
};

/* The boxes of -webkit-mask-clip: those of mask-clip and the short words. */
static const struct values_keyword values_mask_webkit_clips[] = {
	{ "border-box", CSS_MASK_BORDER },
	{ "padding-box", CSS_MASK_PADDING },
	{ "content-box", CSS_MASK_CONTENT },
	{ "fill-box", CSS_MASK_CONTENT },
	{ "stroke-box", CSS_MASK_BORDER },
	{ "view-box", CSS_MASK_BORDER },
	{ "no-clip", CSS_MASK_NO_CLIP },
	{ "border", CSS_MASK_BORDER },
	{ "padding", CSS_MASK_PADDING },
	{ "content", CSS_MASK_CONTENT },
	{ NULL, 0 }
};

/* The boxes of -webkit-mask-origin: those of mask-origin and the short words. */
static const struct values_keyword values_mask_webkit_origins[] = {
	{ "border-box", CSS_MASK_BORDER },
	{ "padding-box", CSS_MASK_PADDING },
	{ "content-box", CSS_MASK_CONTENT },
	{ "fill-box", CSS_MASK_CONTENT },
	{ "stroke-box", CSS_MASK_BORDER },
	{ "view-box", CSS_MASK_BORDER },
	{ "border", CSS_MASK_BORDER },
	{ "padding", CSS_MASK_PADDING },
	{ "content", CSS_MASK_CONTENT },
	{ NULL, 0 }
};

/* The boxes of the mask shorthand. */
static const struct values_keyword values_mask_shorthand_boxes[] = {
	{ "border-box", CSS_MASK_BORDER },
	{ "padding-box", CSS_MASK_PADDING },
	{ "content-box", CSS_MASK_CONTENT },
	{ "fill-box", CSS_MASK_CONTENT },
	{ "stroke-box", CSS_MASK_BORDER },
	{ "view-box", CSS_MASK_BORDER },
	{ "no-clip", CSS_MASK_NO_CLIP },
	{ NULL, 0 }
};

/* The values of mask-composite, and the old words of -webkit-mask-composite for them. */
static const struct values_keyword values_mask_composites[] = {
	{ "add", CSS_MASK_ADD },
	{ "subtract", CSS_MASK_SUBTRACT },
	{ "intersect", CSS_MASK_INTERSECT },
	{ "exclude", CSS_MASK_EXCLUDE },
	{ NULL, 0 }
};

static const struct values_keyword values_mask_webkit_composites[] = {
	{ "source-over", CSS_MASK_ADD },
	{ "source-out", CSS_MASK_SUBTRACT },
	{ "source-in", CSS_MASK_INTERSECT },
	{ "xor", CSS_MASK_EXCLUDE },
	{ NULL, 0 }
};

/* The values of mask-mode. */
static const struct values_keyword values_mask_modes[] = {
	{ "match-source", CSS_MASK_MATCH },
	{ "alpha", CSS_MASK_ALPHA },
	{ "luminance", CSS_MASK_LUMINANCE },
	{ NULL, 0 }
};

/* The values of mask-type. */
static const struct values_keyword values_mask_types[] = {
	{ "luminance", CSS_MASK_TYPE_LUMINANCE },
	{ "alpha", CSS_MASK_TYPE_ALPHA },
	{ NULL, 0 }
};

/* The keywords of background-position, as percentages of the room. */
static const struct values_keyword values_position_keywords[] = {
	{ "left", 0 },
	{ "center", 50 },
	{ "right", 100 },
	{ "top", 0 },
	{ "bottom", 100 },
	{ NULL, 0 }
};

/* The keywords a length property may take instead of a length. */
static const struct values_keyword values_length_keywords[] = {
	{ "auto", CSS_UNIT_AUTO },
	{ "none", CSS_UNIT_NONE },
	{ "normal", CSS_UNIT_NORMAL },
	{ NULL, 0 }
};

/* The intrinsic and stretch keywords accepted only on sizing properties. */
static const struct values_keyword values_sizing_keywords[] = {
	{ "max-content", CSS_UNIT_MAX_CONTENT },
	{ "-webkit-max-content", CSS_UNIT_MAX_CONTENT },
	{ "-moz-max-content", CSS_UNIT_MAX_CONTENT },
	{ "min-content", CSS_UNIT_MIN_CONTENT },
	{ "-webkit-min-content", CSS_UNIT_MIN_CONTENT },
	{ "-moz-min-content", CSS_UNIT_MIN_CONTENT },
	{ "fit-content", CSS_UNIT_FIT_CONTENT },
	{ "-webkit-fit-content", CSS_UNIT_FIT_CONTENT },
	{ "-moz-fit-content", CSS_UNIT_FIT_CONTENT },
	{ "stretch", CSS_UNIT_STRETCH },
	{ "-webkit-fill-available", CSS_UNIT_STRETCH },
	{ NULL, 0 }
};

/* The units of lengths. */
static const struct values_keyword values_units[] = {
	{ "px", CSS_DUNIT_PX },
	{ "em", CSS_DUNIT_EM },
	{ "rem", CSS_DUNIT_REM },
	{ "ex", CSS_DUNIT_EX },
	{ "ch", CSS_DUNIT_CH },
	{ "rex", CSS_DUNIT_REX },
	{ "rch", CSS_DUNIT_RCH },
	{ "cap", CSS_DUNIT_CAP },
	{ "rcap", CSS_DUNIT_RCAP },
	{ "ic", CSS_DUNIT_IC },
	{ "ric", CSS_DUNIT_RIC },
	{ "lh", CSS_DUNIT_LH },
	{ "rlh", CSS_DUNIT_RLH },
	{ "pt", CSS_DUNIT_PT },
	{ "pc", CSS_DUNIT_PC },
	{ "in", CSS_DUNIT_IN },
	{ "cm", CSS_DUNIT_CM },
	{ "mm", CSS_DUNIT_MM },
	{ "q", CSS_DUNIT_Q },
	{ "vw", CSS_DUNIT_VW },
	{ "vh", CSS_DUNIT_VH },
	{ "vmin", CSS_DUNIT_VMIN },
	{ "vmax", CSS_DUNIT_VMAX },
	{ "vi", CSS_DUNIT_VI },
	{ "svi", CSS_DUNIT_VI },
	{ "lvi", CSS_DUNIT_VI },
	{ "dvi", CSS_DUNIT_VI },
	{ "vb", CSS_DUNIT_VB },
	{ "svb", CSS_DUNIT_VB },
	{ "lvb", CSS_DUNIT_VB },
	{ "dvb", CSS_DUNIT_VB },
	{ "svw", CSS_DUNIT_VW },
	{ "lvw", CSS_DUNIT_VW },
	{ "dvw", CSS_DUNIT_VW },
	{ "svh", CSS_DUNIT_VH },
	{ "lvh", CSS_DUNIT_VH },
	{ "dvh", CSS_DUNIT_VH },
	{ "svmin", CSS_DUNIT_VMIN },
	{ "lvmin", CSS_DUNIT_VMIN },
	{ "dvmin", CSS_DUNIT_VMIN },
	{ "svmax", CSS_DUNIT_VMAX },
	{ "lvmax", CSS_DUNIT_VMAX },
	{ "dvmax", CSS_DUNIT_VMAX },
	{ "cqw", CSS_DUNIT_CQW },
	{ "cqi", CSS_DUNIT_CQI },
	{ "cqmin", CSS_DUNIT_CQMIN },
	{ "cqmax", CSS_DUNIT_CQMAX },
	{ "cqh", CSS_DUNIT_CQH },
	{ "cqb", CSS_DUNIT_CQB },
	{ NULL, 0 }
};

/* The relative font sizes: one step of 1.2 down from the parent's size, or up. */
static const struct values_keyword values_relative_size[] = {
	{ "smaller", -1 },
	{ "larger", 1 },
	{ NULL, 0 }
};

/* The widths of a face the font shorthand names, stored as tenths of a percent. */
static const struct values_keyword values_font_stretch[] = {
	{ "ultra-condensed", 500 },
	{ "extra-condensed", 625 },
	{ "condensed", 750 },
	{ "semi-condensed", 875 },
	{ "semi-expanded", 1125 },
	{ "expanded", 1250 },
	{ "extra-expanded", 1500 },
	{ "ultra-expanded", 2000 },
	{ NULL, 0 }
};

/* The system fonts the font shorthand names, with whether each is the smaller font of a control. */
static const struct values_keyword values_font_system[] = {
	{ "caption", 0 },
	{ "icon", 0 },
	{ "menu", 0 },
	{ "message-box", 0 },
	{ "small-caption", 0 },
	{ "status-bar", 0 },
	{ "-webkit-control", 1 },
	{ "-webkit-small-control", 1 },
	{ "-webkit-mini-control", 1 },
	{ NULL, 0 }
};

/* The color keywords that are not named colors (CSS_CURRENT_COLOR stands for currentcolor). */
static const struct values_keyword values_color_keywords[] = {
	{ "transparent", 0 },
	{ "currentcolor", (int)CSS_CURRENT_COLOR },
	{ NULL, 0 }
};

/* The named colors of CSS Color 4. */
static const struct values_color values_colors[] = {
	{ "aliceblue", 0xf0f8ffU },
	{ "antiquewhite", 0xfaebd7U },
	{ "aqua", 0x00ffffU },
	{ "aquamarine", 0x7fffd4U },
	{ "azure", 0xf0ffffU },
	{ "beige", 0xf5f5dcU },
	{ "bisque", 0xffe4c4U },
	{ "black", 0x000000U },
	{ "blanchedalmond", 0xffebcdU },
	{ "blue", 0x0000ffU },
	{ "blueviolet", 0x8a2be2U },
	{ "brown", 0xa52a2aU },
	{ "burlywood", 0xdeb887U },
	{ "cadetblue", 0x5f9ea0U },
	{ "chartreuse", 0x7fff00U },
	{ "chocolate", 0xd2691eU },
	{ "coral", 0xff7f50U },
	{ "cornflowerblue", 0x6495edU },
	{ "cornsilk", 0xfff8dcU },
	{ "crimson", 0xdc143cU },
	{ "cyan", 0x00ffffU },
	{ "darkblue", 0x00008bU },
	{ "darkcyan", 0x008b8bU },
	{ "darkgoldenrod", 0xb8860bU },
	{ "darkgray", 0xa9a9a9U },
	{ "darkgreen", 0x006400U },
	{ "darkgrey", 0xa9a9a9U },
	{ "darkkhaki", 0xbdb76bU },
	{ "darkmagenta", 0x8b008bU },
	{ "darkolivegreen", 0x556b2fU },
	{ "darkorange", 0xff8c00U },
	{ "darkorchid", 0x9932ccU },
	{ "darkred", 0x8b0000U },
	{ "darksalmon", 0xe9967aU },
	{ "darkseagreen", 0x8fbc8fU },
	{ "darkslateblue", 0x483d8bU },
	{ "darkslategray", 0x2f4f4fU },
	{ "darkslategrey", 0x2f4f4fU },
	{ "darkturquoise", 0x00ced1U },
	{ "darkviolet", 0x9400d3U },
	{ "deeppink", 0xff1493U },
	{ "deepskyblue", 0x00bfffU },
	{ "dimgray", 0x696969U },
	{ "dimgrey", 0x696969U },
	{ "dodgerblue", 0x1e90ffU },
	{ "firebrick", 0xb22222U },
	{ "floralwhite", 0xfffaf0U },
	{ "forestgreen", 0x228b22U },
	{ "fuchsia", 0xff00ffU },
	{ "gainsboro", 0xdcdcdcU },
	{ "ghostwhite", 0xf8f8ffU },
	{ "gold", 0xffd700U },
	{ "goldenrod", 0xdaa520U },
	{ "gray", 0x808080U },
	{ "green", 0x008000U },
	{ "greenyellow", 0xadff2fU },
	{ "grey", 0x808080U },
	{ "honeydew", 0xf0fff0U },
	{ "hotpink", 0xff69b4U },
	{ "indianred", 0xcd5c5cU },
	{ "indigo", 0x4b0082U },
	{ "ivory", 0xfffff0U },
	{ "khaki", 0xf0e68cU },
	{ "lavender", 0xe6e6faU },
	{ "lavenderblush", 0xfff0f5U },
	{ "lawngreen", 0x7cfc00U },
	{ "lemonchiffon", 0xfffacdU },
	{ "lightblue", 0xadd8e6U },
	{ "lightcoral", 0xf08080U },
	{ "lightcyan", 0xe0ffffU },
	{ "lightgoldenrodyellow", 0xfafad2U },
	{ "lightgray", 0xd3d3d3U },
	{ "lightgreen", 0x90ee90U },
	{ "lightgrey", 0xd3d3d3U },
	{ "lightpink", 0xffb6c1U },
	{ "lightsalmon", 0xffa07aU },
	{ "lightseagreen", 0x20b2aaU },
	{ "lightskyblue", 0x87cefaU },
	{ "lightslategray", 0x778899U },
	{ "lightslategrey", 0x778899U },
	{ "lightsteelblue", 0xb0c4deU },
	{ "lightyellow", 0xffffe0U },
	{ "lime", 0x00ff00U },
	{ "limegreen", 0x32cd32U },
	{ "linen", 0xfaf0e6U },
	{ "magenta", 0xff00ffU },
	{ "maroon", 0x800000U },
	{ "mediumaquamarine", 0x66cdaaU },
	{ "mediumblue", 0x0000cdU },
	{ "mediumorchid", 0xba55d3U },
	{ "mediumpurple", 0x9370dbU },
	{ "mediumseagreen", 0x3cb371U },
	{ "mediumslateblue", 0x7b68eeU },
	{ "mediumspringgreen", 0x00fa9aU },
	{ "mediumturquoise", 0x48d1ccU },
	{ "mediumvioletred", 0xc71585U },
	{ "midnightblue", 0x191970U },
	{ "mintcream", 0xf5fffaU },
	{ "mistyrose", 0xffe4e1U },
	{ "moccasin", 0xffe4b5U },
	{ "navajowhite", 0xffdeadU },
	{ "navy", 0x000080U },
	{ "oldlace", 0xfdf5e6U },
	{ "olive", 0x808000U },
	{ "olivedrab", 0x6b8e23U },
	{ "orange", 0xffa500U },
	{ "orangered", 0xff4500U },
	{ "orchid", 0xda70d6U },
	{ "palegoldenrod", 0xeee8aaU },
	{ "palegreen", 0x98fb98U },
	{ "paleturquoise", 0xafeeeeU },
	{ "palevioletred", 0xdb7093U },
	{ "papayawhip", 0xffefd5U },
	{ "peachpuff", 0xffdab9U },
	{ "peru", 0xcd853fU },
	{ "pink", 0xffc0cbU },
	{ "plum", 0xdda0ddU },
	{ "powderblue", 0xb0e0e6U },
	{ "purple", 0x800080U },
	{ "rebeccapurple", 0x663399U },
	{ "red", 0xff0000U },
	{ "rosybrown", 0xbc8f8fU },
	{ "royalblue", 0x4169e1U },
	{ "saddlebrown", 0x8b4513U },
	{ "salmon", 0xfa8072U },
	{ "sandybrown", 0xf4a460U },
	{ "seagreen", 0x2e8b57U },
	{ "seashell", 0xfff5eeU },
	{ "sienna", 0xa0522dU },
	{ "silver", 0xc0c0c0U },
	{ "skyblue", 0x87ceebU },
	{ "slateblue", 0x6a5acdU },
	{ "slategray", 0x708090U },
	{ "slategrey", 0x708090U },
	{ "snow", 0xfffafaU },
	{ "springgreen", 0x00ff7fU },
	{ "steelblue", 0x4682b4U },
	{ "tan", 0xd2b48cU },
	{ "teal", 0x008080U },
	{ "thistle", 0xd8bfd8U },
	{ "tomato", 0xff6347U },
	{ "turquoise", 0x40e0d0U },
	{ "violet", 0xee82eeU },
	{ "wheat", 0xf5deb3U },
	{ "white", 0xffffffU },
	{ "whitesmoke", 0xf5f5f5U },
	{ "yellow", 0xffff00U },
	{ "yellowgreen", 0x9acd32U },
	{ NULL, 0 }
};

static int values_quirks_kind(int property);
static int values_quirks_hex_digits(const struct css_token *token, uint16_t *hex, size_t *hex_length);
static int values_quirks_rewrite(struct css_parse *parse, int property, const struct css_token **tokens, size_t count);
static uint32_t values_name_step(uint32_t hash, uint32_t c);
static void values_name_index(void *argument);
static int values_keyword(const struct values_keyword *table, const struct css_token *token, int *value);
static int values_scroll_snap(int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_scrollbar_gutter(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_display_words(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_unit(const struct css_token *token, int *unit);
static int values_length(const struct css_token *token, unsigned int keywords, struct css_value *value);
static int values_flex_basis(const struct css_token *token, struct css_value *value);
static int values_list_type(struct css_parse *parse, const struct css_token *token, struct css_value *value);
static int values_content_is_reserved(const struct css_token *token);
static int values_single(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_calc_size(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_families(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static size_t values_components(const struct css_token *tokens, size_t count, size_t *starts, size_t *lengths, size_t max);
static int values_transform(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_aspect_ratio(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_translate(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_rotate(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_offset_rotate(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_offset_position_like(const struct css_token *tokens, size_t span);
static int values_offset_position(struct css_parse *parse, const struct css_token *tokens, size_t count, int first_property, int normal, struct css_declaration *out, size_t *made);
static int values_offset_path(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_offset(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_scale(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_transform_origin(struct css_parse *parse, const struct css_token *tokens, size_t count, int first_property, struct css_declaration *out, size_t *made);
static int values_cross_fade_function(const struct css_token *token);
static int values_cross_fade(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_cursor_list(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_cursor_image(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_cursor_images *images);
static int values_list_style_shorthand(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_four(struct css_parse *parse, int first, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_border(struct css_parse *parse, int side, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_border_image(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_border_image_part(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static void values_integer(double number, struct css_value *value);
static int values_border_image_component(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_border_image_uniform(struct css_parse *parse, int kind, int unit, float number, struct css_value *value);
static size_t values_border_image_run(const struct css_token *tokens, const size_t *starts, const size_t *lengths, size_t components, size_t first, int property);
static void values_add(struct css_declaration *out, size_t *made, int property, const struct css_value *value);
static int values_word_pair(const struct css_token *tokens, size_t count, const struct values_keyword *first_table, const struct values_keyword *second_table, int *first, int *second);
static int values_text_wrap(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_text_box(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_text_box_edge(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_text_box_edge_words(const struct css_token *tokens, const size_t *starts, const size_t *lengths, size_t count, int *pair);
static int values_white_space_shorthand(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_hex_digit(uint16_t unit);
static int values_rgb_function(const struct css_token *tokens, size_t count, uint32_t *color);
static int values_hsl_function(const struct css_token *tokens, size_t count, uint32_t *color);
static int values_light_dark_function(const struct css_token *tokens, size_t count, uint32_t *color);
static int css_parse_color_value(const struct css_token *tokens, size_t count, struct css_color *color);
static int values_mix_color(const struct css_token *tokens, size_t count, struct css_color *color);
static int values_mix_split(const struct css_token *tokens, size_t count, size_t starts[3], size_t ends[3], size_t *parts);
static void values_mix_channels_of(const struct css_color *color, int space, double channels[4]);
static int values_color_into(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_ascii_append(const char *text, struct wb_units *out);
static int values_color_mix_function(const struct css_token *tokens, size_t count, struct css_color *color);
static int values_contrast_color(const struct css_token *tokens, size_t count, struct css_color *color);
static int values_color_computes(const struct css_token *tokens, size_t count);
static int values_lower_append(const uint16_t *text, size_t length, struct wb_units *out);
static int values_color_write(const uint16_t *units, const struct css_token *tokens, size_t count, struct wb_units *out);
static int values_color_piece(struct wb_arena *arena, const uint16_t *units, const struct css_token *tokens, size_t count, struct wb_units *out);
static void values_wide_keyword(int property, const struct css_value *value, struct css_declaration *out, size_t *made);
static int values_background(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_background_layer(struct css_parse *parse, const struct css_token *tokens, size_t count, int last, struct values_bg_layer *layer);
static int values_layer_of(struct css_parse *parse, const struct css_token *tokens, size_t count, int last, int mask, struct values_bg_layer *layer);
static int values_background_list(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_list_next(const struct css_token *tokens, size_t count, size_t *next, size_t *start, size_t *length);
static int values_background_pairs(struct css_parse *parse, const struct css_token *tokens, size_t count, int size, int first_property, int second_property,
    struct css_declaration *out, size_t *made);
static int values_background_pair_entry(struct css_parse *parse, const struct css_token *tokens, size_t count, int size, struct css_value *first, struct css_value *second);
static int values_layers_value(struct css_parse *parse, size_t capacity, struct css_value_layers **layers, struct css_value *value);
static size_t values_list_layers(const struct css_token *tokens, size_t count);
static size_t values_function_length(const struct css_token *tokens, size_t count);
static int values_filter_argument(struct css_parse *parse, const struct css_token *tokens, size_t count, int kind, struct css_value *amount);
static int values_filters(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_url(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_image_set(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_image_set_option(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_image_option *option);
static int values_image_set_type(struct css_parse *parse, const struct css_token *tokens, size_t count, struct vm_string **type);
static int values_is_image_set_function(const struct css_token *token);
static int values_view_transition_class(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_stroke_dasharray(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_effect_list(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_animation_single(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_animation_list(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_animation(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_timeline_property(int property);
static void values_animation_timeline(struct css_declaration *out, size_t *made);
static int values_timeline_shorthand(struct css_parse *parse, int shorthand, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_animation_one(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made, const char **fill_text);
static void values_ident_text(const struct css_token *token, int property_name, char *text, size_t size);
static int values_transition(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_repeat_parts(const struct css_token *const *parts, size_t count, struct css_value *value);
static int values_declared_text(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_track_list *list);
static int values_token_utf8(const struct css_token *token, struct wb_buffer *out);
static int values_subgrid(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_track_list *list);
#define VALUES_POSITION_PARTS 4

/* What values_background_pair_entry reads for mask-position: a position as background-position's, but never of three parts. */
#define VALUES_PAIR_MASK_POSITION 3
/* A walk over a value's tokens for the lengths and percentages an element measures. */
struct values_math_walk {
	/* The next token, and the end of the math function being walked (0 outside one). */
	size_t index;
	size_t end;

	/* The parentheses open in the function, and how many were when a sign() opened (0 outside one). */
	size_t depth;
	size_t sign;
};
/* A component of a position: one token, or a calculation with its arguments. */
struct values_part {
	const struct css_token *tokens;
	size_t count;
};
static int values_position_split(const struct css_token *tokens, size_t count, struct values_part *parts, size_t *found);
static int values_position_edge(const struct values_part *part);
static int values_position_length(struct css_parse *parse, const struct values_part *part, struct css_value *value);
static int values_position_place(struct css_parse *parse, int edge, const struct values_part *part, struct css_value *value);
static int values_position_axis_edge(int property, const struct values_part *part);
static int values_position_parts(struct css_parse *parse, const struct values_part *parts, size_t count, int three, struct css_value *x, struct css_value *y);
static int values_position_function(const struct css_token *token);
static int values_position_one(struct css_parse *parse, const struct values_part *part, struct css_value *value);
static int values_object_position(struct css_parse *parse, int first_property, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_size_side(struct css_parse *parse, const struct values_part *part, struct css_value *value);
static int values_size_parts(struct css_parse *parse, const struct values_part *parts, size_t count, struct css_value *width, struct css_value *height);
static int values_background_position(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_background_size(struct css_parse *parse, const struct css_token *tokens, size_t count, int duplicate_single, struct css_declaration *out, size_t *made);
static int values_mask_pair(struct css_parse *parse, const struct css_token *tokens, size_t count, int size, struct css_declaration *out, size_t *made);
static int values_mask(struct css_parse *parse, const struct css_token *tokens, size_t count, int webkit, struct css_declaration *out, size_t *made);
static int values_mask_property(int property);
static int values_mask_word(const struct values_keyword *table, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_math_depth(const struct css_token *tokens, size_t count, struct css_value *value);
static float values_math_depth_held(double number);
static int values_mask_word_list(struct css_parse *parse, int property, const struct values_keyword *table, const struct css_token *tokens,
    size_t count, struct css_declaration *out, size_t *made);
static int values_mask_unread_image(struct css_parse *parse, const struct css_token *tokens, size_t count);
static int values_container_named(const struct css_token *tokens, size_t count);
static int values_container_name(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_takes_length(int property);
static int values_clip_margin(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_nonnegative(int property);
static int values_flex(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_unitless_function(const struct css_token *tokens, size_t count);
static const char *number_zero_unit(const struct css_token *tokens, size_t index);
static int values_flex_number(struct css_parse *parse, const struct css_token *tokens, size_t count, float *number);
static int values_position_try(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_place(struct css_parse *parse, const struct css_token *tokens, size_t count, int align, int justify, struct css_declaration *out, size_t *made);
static size_t values_place_value(const struct css_token *tokens, const size_t *starts, size_t components, size_t first);
static int values_flex_flow(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_content(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_counters(struct css_parse *parse, const struct css_token *tokens, size_t count, int fallback, struct css_value *value);
static int values_quotes(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_pair(struct css_parse *parse, int first, int second, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_marker(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_columns(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_webkit_column_break(int property, int inside, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_calc(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_calc_arguments(struct wb_arena *arena, const struct css_token *tokens, size_t count, int operation, struct css_calc *calc);
static int values_calc_arguments_fold(struct wb_arena *arena, int operation, struct css_calc_sum *sums, int *numbers, size_t *non_none);
static int values_calc_abs_alone(const struct css_token *name, const struct css_token *tokens, size_t count);
static int values_calc_sum(struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct values_term *term);
static int values_calc_product(struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct values_term *term);
static int values_calc_value(struct wb_arena *arena, const struct css_token *tokens, size_t count, size_t *index, struct values_term *term);
static void values_calc_scale(struct css_calc_sum *sum, float factor);
static int values_calc_sum_has_length(const struct css_calc_sum *sum);
static int values_calc_sum_only_px(const struct css_calc_sum *sum);
static float values_calc_times(float field, float factor, int *held);
static int values_calc_add(struct wb_arena *arena, struct css_calc_sum *sum, const struct css_calc_sum *other, float sign);
static int values_calc_has_percent(const struct css_calc *calc);
/* The types a calculation can have while it is parsed. */
#define VALUES_FIXED_NUMBER 0
#define VALUES_FIXED_PERCENT 1
#define VALUES_FIXED_ANGLE 2
#define VALUES_FIXED_TIME 3
#define VALUES_FIXED_LENGTH 4
#define VALUES_FIXED_RESOLUTION 5
/*
 * The value of such a calculation: its type, and its number (a percentage as its percent, an angle in degrees, a time in
 * seconds).  The number is a double, so that an integer above 2^24 (a z-index or an order) is not rounded.
 */
struct values_fixed {
	int type;
	double value;
};
/* A point of linear() while it is read: its output, and its position in percent when it has one. */
struct values_linear_point {
	double output;
	double position;
	int positioned;
};

/* The rounding strategies of round(). */
#define VALUES_ROUND_NEAREST 0
#define VALUES_ROUND_UP 1
#define VALUES_ROUND_DOWN 2
#define VALUES_ROUND_TO_ZERO 3

static int values_calc_operation(const struct css_token *token);
static int values_argument_none(const struct css_token *tokens, size_t count, size_t *index);
static int values_round_strategy(const struct css_token *token, int *strategy);
static int values_fixed_calc(const struct css_token *tokens, size_t count, struct values_fixed *out);
static size_t values_timing(const struct css_token *tokens, size_t count, struct wb_buffer *out, int *error);
static size_t values_linear(const struct css_token *tokens, size_t count, struct wb_buffer *out, int *error);
static int values_linear_point(const struct css_token *tokens, size_t count, size_t *index, struct wb_vector *points);
static void values_linear_place(struct values_linear_point *points, size_t count);
static int values_fixed_arguments(const struct css_token *tokens, size_t count, int operation, struct values_fixed *out);
static int values_fixed_sum(const struct css_token *tokens, size_t count, size_t *index, struct values_fixed *out);
static int values_fixed_product(const struct css_token *tokens, size_t count, size_t *index, struct values_fixed *out);
static int values_fixed_value(const struct css_token *tokens, size_t count, size_t *index, struct values_fixed *out);
static int values_fixed_evaluate(const struct css_token *tokens, size_t count, struct values_fixed *out);
static int values_fixed_math(const struct css_token *tokens, size_t count, struct values_fixed *out);
static int values_fixed_length(const struct css_token *token, double *pixels);
static int values_resolution_token(const struct css_token *token, double *dppx);
static int values_math_extended(const struct css_token *token);
static int values_math_fold(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_token **folded, size_t *folded_count);
static int values_math_fold_impl(struct wb_arena *arena, const struct css_token *tokens, size_t count, int fold_all, const struct css_token **folded, size_t *folded_count);
static size_t values_math_fold_span(const struct css_token *tokens, size_t count, int nested, int fold_all, struct css_token *out, size_t made);
static int values_math_needs(const struct css_token *tokens, size_t count);
static size_t values_math_relative(const struct css_token *tokens, size_t count, struct values_math_walk *walk, int *unit);
static size_t values_math_term_end(const struct css_token *tokens, size_t limit, size_t index);
static size_t values_math_put(const struct css_token *span, size_t used, const struct values_fixed *fixed, int nested, struct css_token *out, size_t made);
static int values_angle(const struct css_token *token, float *degrees);
static int values_oblique_angle(const struct css_token *tokens, size_t count, int *keyword, float *degrees);
static int values_oblique_degrees(const struct css_token *tokens, size_t count, float *degrees);
static int values_rotate_part(const struct values_part *part, int *kind, float *number);
static size_t values_skip_space(const struct css_token *tokens, size_t count, size_t index);
static int values_canonical_size_adjust(const struct vm_string *value, struct wb_units *out, int *handled);
static const struct values_variant_word *values_variant_find(const struct css_token *token);
static int values_font_variant(const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *out_count);
static int values_variant_canonical(const struct vm_string *value, struct wb_units *out, int *handled);
static int values_calc_constant(const struct css_token *token, float *number);
static int values_border_radius(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_text_stroke(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_corner_radius(struct css_parse *parse, int corner, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_radii(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *radii);
static int values_shadows(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value, int text);
static int values_one_shadow(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declared_shadow *shadow);
/* The properties of the outline shorthand and of the column rule's: the width, the style and the color. */
static const int values_outline_properties[3] = { CSS_PROP_OUTLINE_WIDTH, CSS_PROP_OUTLINE_STYLE, CSS_PROP_OUTLINE_COLOR };
static const int values_column_rule_properties[3] = { CSS_PROP_COLUMN_RULE_WIDTH, CSS_PROP_COLUMN_RULE_STYLE, CSS_PROP_COLUMN_RULE_COLOR };
static int values_outline(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_line(struct css_parse *parse, const int *properties, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_intrinsic_size(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_clip_path(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_shape_outside(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_shape_basic(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declared_shape *shape);
static size_t values_shape_items(const struct css_token *tokens, size_t count, const struct css_token **items, size_t *spans, size_t max);
static int values_shape_function(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declared_shape *shape);
static int values_clip_shape(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_clip_path_data(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declared_shape *shape);
static int values_clip(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_tracks(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_auto_tracks(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_grid_auto_flow(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_track_list(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_track_list *list, int depth);
static int values_tracks_room(struct css_parse *parse, struct css_track_list *list, size_t count);
static int values_line_name_count(const struct css_track_list *list, size_t line);
static int values_line_name(struct css_parse *parse, struct css_track_list *list, size_t line, struct vm_string *name);
static int values_areas(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_area_row(struct css_parse *parse, const struct css_token *token, struct css_grid_areas *areas, struct values_area_room *room);
static int values_area_cell(struct css_parse *parse, struct css_grid_areas *areas, struct values_area_room *room, size_t at, struct vm_string *name);
static int values_area_name_unit(uint16_t unit);
static int values_areas_check(const struct css_grid_areas *areas);
static int values_area_rectangle(const struct css_grid_areas *areas, unsigned char *marked, int row, int column);
static int values_area_name_order(const void *left, const void *right);
static int values_copy_line_names(struct css_parse *parse, struct css_track_list *list, size_t from, size_t to, int skip, int end);
static int values_track_minimum_rule(const struct css_token *token, int kind);
static int values_track_maximum_rule(const struct css_token *token, int kind);
static int values_one_track(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declared_track *track);
static int values_track_size(struct css_parse *parse, const struct css_token *tokens, size_t count, int *kind, struct css_value *size);
static size_t values_split_at(const struct css_token *tokens, size_t count, int type, uint32_t delim);
static int values_physical_grammar(int property);
static int values_grid_line(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_custom_ident(struct css_parse *parse, const struct css_token *token, struct vm_string **name);
static int values_grid_line_is_name(const struct css_value *line);
static int values_grid_pair(struct css_parse *parse, int start, int end, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_grid_area(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_grid_explicit(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_grid_template(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_grid_template_areas(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_tracks_none(struct css_parse *parse, struct css_value *value);
static int values_grid(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_grid_side(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_decoration_line(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_text_decoration(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);
static int values_emphasis_style(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
static int values_emphasis_position(const struct css_token *tokens, size_t count, struct css_value *value);
static int values_text_emphasis(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *made);


/*
 * Reports the name of the index-th property this pass knows (a longhand
 * or a shorthand), or NULL past the last one: the names the inline style
 * of scripts has members for.
 */
const char *
css_property_name(
	size_t index)
{
	static size_t count;
	size_t counted;

	/* Counts the table once; the count is stored whole, so another thread never reads a partial one. */
	if (count == 0) {
		counted = 0;
		while (values_names[counted].name != NULL && (!values_timeline_property(values_names[counted].property) || css_timelines_enabled()))
			counted++;
		count = counted;
	}

	/* Succeeded: the name, or NULL at the end. */
	if (index >= count)
		return NULL;
	return values_names[index].name;
}

/*
 * The property names by hash (open addressing): each slot holds a name's
 * place in values_names plus one, or 0 when empty.  Made once.
 */
static struct wb_once values_name_once = WB_ONCE_INIT;
static uint16_t values_name_slots[VALUES_NAME_SLOTS];

/* Steps the name hash (FNV-1a) by one character, folding ASCII upper case. */
static uint32_t
values_name_step(
	uint32_t hash,
	uint32_t c)
{
	/* Folds the letter, then mixes it in. */
	if (c >= 'A' && c <= 'Z')
		c += 0x20U;
	return (hash ^ c) * 16777619U;
}

/* Fills the name index from values_names. */
static void
values_name_index(
	void *argument)
{
	const char *name;
	uint32_t hash;
	size_t index;

	/* Puts each name in the first free slot from its hash. */
	(void)argument;
	for (index = 0; values_names[index].name != NULL; index++) {
		hash = 2166136261U;
		for (name = values_names[index].name; *name != '\0'; name++)
			hash = values_name_step(hash, (unsigned char)*name);
		while (values_name_slots[hash % VALUES_NAME_SLOTS] != 0)
			hash++;
		values_name_slots[hash % VALUES_NAME_SLOTS] = (uint16_t)(index + 1U);
	}
}

/*
 * Finds a property's number by its name, or -1 for an unknown property.
 */
int
css_property_lookup(
	const struct css_token *name)
{
	uint32_t hash;
	size_t index;
	size_t slot;
	int same;

	/* Hashes the name as the index did. */
	wb_once_run(&values_name_once, values_name_index, NULL);
	hash = 2166136261U;
	for (index = 0; index < name->length; index++)
		hash = values_name_step(hash, name->text[index]);

	/* Compares with the names from its slot to the first empty one. */
	for (;;) {
		slot = values_name_slots[hash % VALUES_NAME_SLOTS];
		if (slot == 0)
			break;
		same = css_ident_equal(name, values_names[slot - 1U].name);
		if (same) {
			/* A scroll timeline's name is unknown while they are not asked for. */
			if (values_timeline_property(values_names[slot - 1U].property) && !css_timelines_enabled())
				break;
			return values_names[slot - 1U].property;
		}
		hash++;
	}

	/* The property is not one this pass knows. */
	return -1;
}

/* The properties that take colors without "color" in their names, as shorthands or as lists of values. */
static const char *const values_color_properties[] = {
	"background", "background-image", "border", "border-top", "border-right", "border-bottom", "border-left",
	"border-block", "border-block-start", "border-block-end", "border-inline", "border-inline-start", "border-inline-end",
	"outline", "text-decoration", "text-emphasis", "column-rule", "-webkit-text-stroke", "box-shadow", "text-shadow", "fill",
	"stroke", "filter", "backdrop-filter", "border-image", "border-image-source", "mask", "mask-image", "list-style",
	"list-style-image", NULL
};

/*
 * Tells whether a property (by its number, a longhand's or a shorthand's) takes colors: one of its names, the aliases
 * too, has "color" in it or is one of the shorthands and lists that hold them.
 */
int
css_property_takes_color(
	int property)
{
	size_t index;
	size_t at;

	for (index = 0; values_names[index].name != NULL; index++) {
		if (values_names[index].property != property)
			continue;
		if (strstr(values_names[index].name, "color") != NULL)
			return 1;
		for (at = 0; values_color_properties[at] != NULL; at++) {
			if (strcmp(values_names[index].name, values_color_properties[at]) == 0)
				return 1;
		}
	}
	return 0;
}

/*
 * Gives the first longhand a property stands for: a longhand itself, a
 * shorthand the first of those a CSS-wide keyword of it declares.  -1 for
 * an unknown property or a shorthand that declares none.
 */
int
css_property_first_longhand(
	int property)
{
	struct css_declaration expanded[VALUES_EXPANSION_MAX];
	struct css_value value;
	size_t made;

	if (property < CSS_PROP_COUNT)
		return property;
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_INITIAL;
	made = 0;
	values_wide_keyword(property, &value, expanded, &made);
	return made == 0 ? -1 : expanded[0].property;
}

/*
 * Reports the standard name of a property name (in lower case) the engine
 * reads as an alias of another, or NULL for any other name.
 */
const char *
css_property_standard_name(
	const uint16_t *name,
	size_t length)
{
	const char *alias;
	size_t index;
	size_t at;

	/* Compares the name with each alias. */
	for (index = 0; values_aliases[index].alias != NULL; index++) {
		alias = values_aliases[index].alias;
		for (at = 0; at < length && alias[at] != '\0' && name[at] == (uint16_t)(unsigned char)alias[at]; at++)
			continue;
		if (at == length && alias[at] == '\0')
			return values_aliases[index].standard;
	}

	/* Not an alias. */
	return NULL;
}

/*
 * Reports the standard longhand of a -webkit- longhand of a mask that takes
 * words of its own (css_mask_legacy_words), or NULL for any other name.
 */
const char *
css_mask_legacy_standard(
	const struct vm_string *name)
{
	int matched;

	/* The compositing operator, then the two boxes. */
	matched = vm_string_equal_ascii(name, "-webkit-mask-composite");
	if (matched)
		return "mask-composite";
	matched = vm_string_equal_ascii(name, "-webkit-mask-clip");
	if (matched)
		return "mask-clip";
	matched = vm_string_equal_ascii(name, "-webkit-mask-origin");
	if (matched)
		return "mask-origin";

	/* Not one of them. */
	return NULL;
}

/*
 * Writes a valid value of such a -webkit- longhand with the standard words in
 * place of the old ones, a comma separated list of them.  A value with a
 * function is written as it is, as its words are not known yet.
 */
int
css_mask_legacy_words(
	const uint16_t *units,
	size_t length,
	struct wb_units *out)
{
	static const char *const words[][2] = {
		{ "source-over", "add" }, { "source-in", "intersect" }, { "source-out", "subtract" }, { "xor", "exclude" },
		{ "border", "border-box" }, { "padding", "padding-box" }, { "content", "content-box" }
	};
	static const uint16_t separator[2] = { ',', ' ' };
	struct wb_arena arena;
	struct css_token *tokens;
	const struct css_token *token;
	const char *standard;
	uint16_t unit;
	size_t count;
	size_t index;
	size_t at;
	size_t first;
	size_t written;
	size_t word;
	size_t letter;
	int is_function;
	int matched;
	int error;

	/* The value's tokens. */
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}

	/* A value with a function, such as var(), is kept as it is written. */
	is_function = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION)
			is_function = 1;
	}

	/* Each identifier in its standard form, in lower case, the commas between them. */
	first = out->length;
	written = 0;
	for (index = 0; index < count && !is_function && error == 0; index++) {
		token = &tokens[index];
		if (token->type != CSS_TOKEN_IDENT)
			continue;
		if (written != 0)
			error = wb_units_append(out, separator, 2U);
		standard = NULL;
		for (word = 0; word < sizeof(words) / sizeof(words[0]); word++) {
			matched = css_ident_equal(token, words[word][0]);
			if (matched)
				standard = words[word][1];
		}
		for (at = 0; standard != NULL && standard[at] != '\0' && error == 0; at++) {
			unit = (uint16_t)(unsigned char)standard[at];
			error = wb_units_append(out, &unit, 1U);
		}
		for (letter = 0; standard == NULL && letter < token->length && error == 0; letter++) {
			unit = token->text[letter];
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit + 0x20U);
			error = wb_units_append(out, &unit, 1U);
		}
		written++;
	}
	wb_arena_release(&arena);
	if (error != 0)
		return error;

	/* Succeeded: a value with no word is written as it is. */
	if (out->length == first)
		return wb_units_append(out, units, length);
	return 0;
}

/*
 * Reads a CSS-wide keyword into a value (revert is told from unset by keyword 1 and revert-layer by keyword 2, as
 * css_parse_property tells them); 0 for any other token.
 */
int
css_wide_keyword(
	const struct css_token *token,
	struct css_value *value)
{
	memset(value, 0, sizeof(*value));
	if (!values_keyword(values_wide, token, &value->kind))
		return 0;
	if (value->kind == CSS_VALUE_UNSET && css_ident_equal(token, "revert"))
		value->keyword = 1;
	if (value->kind == CSS_VALUE_UNSET && css_ident_equal(token, "revert-layer"))
		value->keyword = 2;
	return 1;
}

/*
 * Parses a declaration's value into longhand declarations.
 *
 * Returns EINVAL for an unknown property or an invalid value (the
 * declaration is then dropped) and ENOMEM when memory runs out.
 */
int
css_parse_value(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_token *name,
	struct css_declaration *out,
	size_t *out_count,
	size_t out_capacity)
{
	struct css_declaration expanded[VALUES_EXPANSION_MAX];
	size_t made;
	int property;
	int error;

	/* Finds the property. */
	*out_count = 0;
	property = css_property_lookup(name);
	if (property < 0)
		return EINVAL;

	/* Parse into bounded scratch before publishing declarations to a caller's smaller buffer. */
	made = 0;
	error = css_parse_property(parse, property, tokens, count, expanded, &made);
	if (error != 0)
		return error;
	if (made > out_capacity)
		return EOVERFLOW;
	if (made != 0)
		memcpy(out, expanded, made * sizeof(*out));
	*out_count = made;

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Parses a value as a property found before (a longhand or a shorthand)
 * into longhand declarations; the same errors as css_parse_value.
 */
int
css_parse_property(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *out_count)
{
	struct css_value value;
	int error;
	int first;
	int wide;
	int too_deep;

	/* Nothing is no value. */
	*out_count = 0;
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0)
		return EINVAL;

	/* A value whose functions nest too deeply is none (each level is a recursion of its parser). */
	too_deep = css_value_nests_too_deeply(tokens, count);
	if (too_deep)
		return EINVAL;

	/* Quirks mode turns top-level unitless lengths and hashless colors of eligible properties into standard tokens. */
	if (parse->quirks != 0) {
		error = values_quirks_rewrite(parse, property, &tokens, count);
		if (error != 0)
			return error;
	}

	/* The math functions whose arguments are all known now become the calc() of their result. */
	error = values_math_fold(parse, tokens, count, &tokens, &count);
	if (error != 0)
		return error;

	/* The CSS-wide keywords apply to every longhand a shorthand stands for. */
	memset(&value, 0, sizeof(value));
	wide = values_keyword(values_wide, &tokens[0], &value.kind);
	if (count == 1 && wide) {
		/* revert is told from unset by a flag: it takes the user agent's value (the cascade looks it up). */
		if (value.kind == CSS_VALUE_UNSET && css_ident_equal(&tokens[0], "revert"))
			value.keyword = 1;

		/* revert-layer by another: it takes the value of the layers below (the cascade looks it up too). */
		if (value.kind == CSS_VALUE_UNSET && css_ident_equal(&tokens[0], "revert-layer"))
			value.keyword = 2;
		values_wide_keyword(property, &value, out, out_count);
		return 0;
	}

	/* The shorthands. */
	switch (property) {
	case SHORT_MARGIN:
		return values_four(parse, CSS_PROP_MARGIN_TOP, tokens, count, out, out_count);
	case SHORT_PADDING:
		return values_four(parse, CSS_PROP_PADDING_TOP, tokens, count, out, out_count);
	case SHORT_BORDER_WIDTH:
		return values_four(parse, CSS_PROP_BORDER_TOP_WIDTH, tokens, count, out, out_count);
	case SHORT_BORDER_STYLE:
		return values_four(parse, CSS_PROP_BORDER_TOP_STYLE, tokens, count, out, out_count);
	case SHORT_BORDER_COLOR:
		return values_four(parse, CSS_PROP_BORDER_TOP_COLOR, tokens, count, out, out_count);
	case SHORT_BORDER:
		return values_border(parse, -1, tokens, count, out, out_count);
	case SHORT_BORDER_IMAGE:
		return values_border_image(parse, tokens, count, out, out_count);
	case SHORT_BORDER_TOP:
		return values_border(parse, CSS_TOP, tokens, count, out, out_count);
	case SHORT_BORDER_RIGHT:
		return values_border(parse, CSS_RIGHT, tokens, count, out, out_count);
	case SHORT_BORDER_BOTTOM:
		return values_border(parse, CSS_BOTTOM, tokens, count, out, out_count);
	case SHORT_BORDER_LEFT:
		return values_border(parse, CSS_LEFT, tokens, count, out, out_count);
	case SHORT_BORDER_INLINE_START:
	case SHORT_BORDER_INLINE_END:
	case SHORT_BORDER_BLOCK_START:
	case SHORT_BORDER_BLOCK_END:
		/* A logical side: the cascade finds its physical side. */
		return values_border(parse, VALUES_LOGICAL_SIDE + property - SHORT_BORDER_INLINE_START, tokens, count, out, out_count);
	case SHORT_BORDER_INLINE:
	case SHORT_BORDER_BLOCK:
		/* Both sides of an axis. */
		return values_border(parse, VALUES_LOGICAL_SIDE + 4 + property - SHORT_BORDER_INLINE, tokens, count, out, out_count);
	case SHORT_BORDER_INLINE_WIDTH:
		return values_pair(parse, CSS_PROP_BORDER_INLINE_START_WIDTH, CSS_PROP_BORDER_INLINE_END_WIDTH, tokens, count, out, out_count);
	case SHORT_BORDER_INLINE_STYLE:
		return values_pair(parse, CSS_PROP_BORDER_INLINE_START_STYLE, CSS_PROP_BORDER_INLINE_END_STYLE, tokens, count, out, out_count);
	case SHORT_BORDER_INLINE_COLOR:
		return values_pair(parse, CSS_PROP_BORDER_INLINE_START_COLOR, CSS_PROP_BORDER_INLINE_END_COLOR, tokens, count, out, out_count);
	case SHORT_BORDER_BLOCK_WIDTH:
		return values_pair(parse, CSS_PROP_BORDER_BLOCK_START_WIDTH, CSS_PROP_BORDER_BLOCK_END_WIDTH, tokens, count, out, out_count);
	case SHORT_BORDER_BLOCK_STYLE:
		return values_pair(parse, CSS_PROP_BORDER_BLOCK_START_STYLE, CSS_PROP_BORDER_BLOCK_END_STYLE, tokens, count, out, out_count);
	case SHORT_BORDER_BLOCK_COLOR:
		return values_pair(parse, CSS_PROP_BORDER_BLOCK_START_COLOR, CSS_PROP_BORDER_BLOCK_END_COLOR, tokens, count, out, out_count);
	case SHORT_BACKGROUND:
		return values_background(parse, tokens, count, out, out_count);
	case SHORT_ANIMATION:
		return values_animation(parse, tokens, count, out, out_count);
	case SHORT_ANIMATION_RANGE:
		return values_timeline_shorthand(parse, CSS_TIMELINE_SHORT_RANGE, tokens, count, out, out_count);
	case SHORT_SCROLL_TIMELINE:
		return values_timeline_shorthand(parse, CSS_TIMELINE_SHORT_SCROLL, tokens, count, out, out_count);
	case SHORT_VIEW_TIMELINE:
		return values_timeline_shorthand(parse, CSS_TIMELINE_SHORT_VIEW, tokens, count, out, out_count);
	case SHORT_TRANSITION:
		return values_transition(parse, tokens, count, out, out_count);
	case SHORT_BACKGROUND_POSITION:
		return values_background_position(parse, tokens, count, out, out_count);
	case SHORT_BACKGROUND_SIZE:
		return values_background_size(parse, tokens, count, 0, out, out_count);
	case SHORT_WEBKIT_BACKGROUND_SIZE:
		return values_background_size(parse, tokens, count, 1, out, out_count);
	case SHORT_MASK:
		return values_mask(parse, tokens, count, 0, out, out_count);
	case SHORT_WEBKIT_MASK:
		return values_mask(parse, tokens, count, 1, out, out_count);
	case SHORT_MASK_POSITION:
		return values_mask_pair(parse, tokens, count, VALUES_PAIR_MASK_POSITION, out, out_count);
	case SHORT_WEBKIT_MASK_POSITION:
		return values_mask_pair(parse, tokens, count, 0, out, out_count);
	case SHORT_MASK_SIZE:
		return values_mask_pair(parse, tokens, count, 1, out, out_count);
	case SHORT_WEBKIT_MASK_CLIP:
		return values_mask_word_list(parse, CSS_PROP_MASK_CLIP, values_mask_webkit_clips, tokens, count, out, out_count);
	case SHORT_WEBKIT_MASK_ORIGIN:
		return values_mask_word_list(parse, CSS_PROP_MASK_ORIGIN, values_mask_webkit_origins, tokens, count, out, out_count);
	case SHORT_WEBKIT_MASK_COMPOSITE:
		return values_mask_word_list(parse, CSS_PROP_MASK_COMPOSITE, values_mask_webkit_composites, tokens, count, out, out_count);
	case SHORT_TEXT_DECORATION:
		return values_text_decoration(parse, tokens, count, out, out_count);
	case SHORT_TEXT_EMPHASIS:
		return values_text_emphasis(parse, tokens, count, out, out_count);
	case SHORT_WHITE_SPACE:
		return values_white_space_shorthand(tokens, count, out, out_count);
	case SHORT_TEXT_WRAP:
		return values_text_wrap(tokens, count, out, out_count);
	case SHORT_TEXT_BOX:
		return values_text_box(tokens, count, out, out_count);
	case SHORT_LIST_STYLE:
		return values_list_style_shorthand(parse, tokens, count, out, out_count);
	case SHORT_FONT:
		return css_parse_font(parse, tokens, count, out, out_count);
	case SHORT_FONT_VARIANT:
		return values_font_variant(tokens, count, out, out_count);
	case SHORT_MARGIN_INLINE:
		return values_pair(parse, CSS_PROP_MARGIN_INLINE_START, CSS_PROP_MARGIN_INLINE_END, tokens, count, out, out_count);
	case SHORT_MARGIN_BLOCK:
		return values_pair(parse, CSS_PROP_MARGIN_BLOCK_START, CSS_PROP_MARGIN_BLOCK_END, tokens, count, out, out_count);
	case SHORT_PADDING_INLINE:
		return values_pair(parse, CSS_PROP_PADDING_INLINE_START, CSS_PROP_PADDING_INLINE_END, tokens, count, out, out_count);
	case SHORT_PADDING_BLOCK:
		return values_pair(parse, CSS_PROP_PADDING_BLOCK_START, CSS_PROP_PADDING_BLOCK_END, tokens, count, out, out_count);
	case SHORT_INSET:
		return values_four(parse, CSS_PROP_TOP, tokens, count, out, out_count);
	case SHORT_SCROLL_MARGIN:
		return values_four(parse, CSS_PROP_SCROLL_MARGIN_TOP, tokens, count, out, out_count);
	case SHORT_SCROLL_PADDING:
		return values_four(parse, CSS_PROP_SCROLL_PADDING_TOP, tokens, count, out, out_count);
	case SHORT_SCROLL_MARGIN_INLINE:
		return values_pair(parse, CSS_PROP_SCROLL_MARGIN_INLINE_START, CSS_PROP_SCROLL_MARGIN_INLINE_END, tokens, count, out, out_count);
	case SHORT_SCROLL_MARGIN_BLOCK:
		return values_pair(parse, CSS_PROP_SCROLL_MARGIN_BLOCK_START, CSS_PROP_SCROLL_MARGIN_BLOCK_END, tokens, count, out, out_count);
	case SHORT_SCROLL_PADDING_INLINE:
		return values_pair(parse, CSS_PROP_SCROLL_PADDING_INLINE_START, CSS_PROP_SCROLL_PADDING_INLINE_END, tokens, count, out, out_count);
	case SHORT_SCROLL_PADDING_BLOCK:
		return values_pair(parse, CSS_PROP_SCROLL_PADDING_BLOCK_START, CSS_PROP_SCROLL_PADDING_BLOCK_END, tokens, count, out, out_count);
	case SHORT_INSET_INLINE:
		return values_pair(parse, CSS_PROP_INSET_INLINE_START, CSS_PROP_INSET_INLINE_END, tokens, count, out, out_count);
	case SHORT_INSET_BLOCK:
		return values_pair(parse, CSS_PROP_INSET_BLOCK_START, CSS_PROP_INSET_BLOCK_END, tokens, count, out, out_count);
	case SHORT_FLEX:
		return values_flex(parse, tokens, count, out, out_count);
	case SHORT_FLEX_FLOW:
		return values_flex_flow(parse, tokens, count, out, out_count);
	case SHORT_COLUMNS:
		return values_columns(parse, tokens, count, out, out_count);
	case SHORT_WEBKIT_COLUMN_BREAK_BEFORE:
		return values_webkit_column_break(CSS_PROP_BREAK_BEFORE, 0, tokens, count, out, out_count);
	case SHORT_WEBKIT_COLUMN_BREAK_AFTER:
		return values_webkit_column_break(CSS_PROP_BREAK_AFTER, 0, tokens, count, out, out_count);
	case SHORT_WEBKIT_COLUMN_BREAK_INSIDE:
		return values_webkit_column_break(CSS_PROP_BREAK_INSIDE, 1, tokens, count, out, out_count);
	case SHORT_GAP:
		return values_pair(parse, CSS_PROP_ROW_GAP, CSS_PROP_COLUMN_GAP, tokens, count, out, out_count);
	case SHORT_MARKER:
		return values_marker(parse, tokens, count, out, out_count);
	case SHORT_BORDER_RADIUS:
		return values_border_radius(parse, tokens, count, out, out_count);
	case SHORT_RADIUS_TOP_LEFT:
		return values_corner_radius(parse, CSS_TOP_LEFT, tokens, count, out, out_count);
	case SHORT_RADIUS_TOP_RIGHT:
		return values_corner_radius(parse, CSS_TOP_RIGHT, tokens, count, out, out_count);
	case SHORT_RADIUS_BOTTOM_RIGHT:
		return values_corner_radius(parse, CSS_BOTTOM_RIGHT, tokens, count, out, out_count);
	case SHORT_RADIUS_BOTTOM_LEFT:
		return values_corner_radius(parse, CSS_BOTTOM_LEFT, tokens, count, out, out_count);
	case SHORT_RADIUS_START_START:
	case SHORT_RADIUS_START_END:
	case SHORT_RADIUS_END_END:
	case SHORT_RADIUS_END_START:
		return values_corner_radius(parse, 4 + (property - SHORT_RADIUS_START_START), tokens, count, out, out_count);
	case SHORT_OUTLINE:
		return values_outline(parse, tokens, count, out, out_count);
	case SHORT_COLUMN_RULE:
		return values_line(parse, values_column_rule_properties, tokens, count, out, out_count);
	case SHORT_CONTAIN_INTRINSIC_SIZE:
		return values_intrinsic_size(parse, tokens, count, out, out_count);
	case SHORT_TEXT_STROKE:
		return values_text_stroke(parse, tokens, count, out, out_count);
	case SHORT_GRID_COLUMN:
		return values_grid_pair(parse, CSS_PROP_GRID_COLUMN_START, CSS_PROP_GRID_COLUMN_END, tokens, count, out, out_count);
	case SHORT_GRID_ROW:
		return values_grid_pair(parse, CSS_PROP_GRID_ROW_START, CSS_PROP_GRID_ROW_END, tokens, count, out, out_count);
	case SHORT_GRID_AREA:
		return values_grid_area(parse, tokens, count, out, out_count);
	case SHORT_GRID_TEMPLATE:
		return values_grid_template(parse, tokens, count, out, out_count);
	case SHORT_GRID:
		return values_grid(parse, tokens, count, out, out_count);
	case SHORT_OVERFLOW:
		/* One keyword for both axes, or the horizontal then the vertical one. */
		return values_pair(parse, CSS_PROP_OVERFLOW_X, CSS_PROP_OVERFLOW_Y, tokens, count, out, out_count);
	case SHORT_OVERSCROLL:
		/* The same: one keyword for both axes, or x then y. */
		return values_pair(parse, CSS_PROP_OVERSCROLL_X, CSS_PROP_OVERSCROLL_Y, tokens, count, out, out_count);
	case SHORT_TRANSFORM:
		return values_transform(parse, tokens, count, out, out_count);
	case SHORT_TRANSFORM_ORIGIN:
		return values_transform_origin(parse, tokens, count, CSS_PROP_TRANSFORM_ORIGIN_X, out, out_count);
	case SHORT_TRANSLATE:
		return values_translate(parse, tokens, count, out, out_count);
	case SHORT_ROTATE:
		return values_rotate(tokens, count, out, out_count);
	case SHORT_SCALE:
		return values_scale(tokens, count, out, out_count);
	case SHORT_OBJECT_POSITION:
		return values_object_position(parse, CSS_PROP_OBJECT_POSITION_X, tokens, count, out, out_count);
	case SHORT_PERSPECTIVE_ORIGIN:
		return values_object_position(parse, CSS_PROP_PERSPECTIVE_ORIGIN_X, tokens, count, out, out_count);
	case SHORT_OFFSET_POSITION:
		return values_offset_position(parse, tokens, count, CSS_PROP_OFFSET_POSITION_X, 1, out, out_count);
	case SHORT_OFFSET_ANCHOR:
		return values_offset_position(parse, tokens, count, CSS_PROP_OFFSET_ANCHOR_X, 0, out, out_count);
	case SHORT_OFFSET:
		return values_offset(parse, tokens, count, out, out_count);
	case SHORT_ASPECT_RATIO:
		return values_aspect_ratio(tokens, count, out, out_count);
	case SHORT_BORDER_SPACING:
		/* One length for both directions, or across then down. */
		return values_pair(parse, CSS_PROP_BORDER_SPACING_X, CSS_PROP_BORDER_SPACING_Y, tokens, count, out, out_count);
	case SHORT_CONTAINER:
		/* container: the names (none, or one or more), then a slash and the type. */
		first = (int)values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
		error = values_container_name(parse, tokens, (size_t)first, &value);
		if (error != 0)
			return error;
		values_add(out, out_count, CSS_PROP_CONTAINER_NAME, &value);
		if ((size_t)first < count) {
			first = (int)values_skip_space(tokens, count, (size_t)first + 1U);
			return css_parse_value_as(parse, CSS_PROP_CONTAINER_TYPE, tokens + first, count - (size_t)first, out, out_count);
		}

		/* The names alone make a container of no type. */
		value.kind = CSS_VALUE_KEYWORD;
		value.keyword = CSS_CONTAINER_NORMAL;
		values_add(out, out_count, CSS_PROP_CONTAINER_TYPE, &value);
		return 0;
	case SHORT_PLACE_ITEMS:
		return values_place(parse, tokens, count, CSS_PROP_ALIGN_ITEMS, CSS_PROP_JUSTIFY_ITEMS, out, out_count);
	case SHORT_PLACE_SELF:
		return values_place(parse, tokens, count, CSS_PROP_ALIGN_SELF, CSS_PROP_JUSTIFY_SELF, out, out_count);
	case SHORT_PLACE_CONTENT:
		return values_place(parse, tokens, count, CSS_PROP_ALIGN_CONTENT, CSS_PROP_JUSTIFY_CONTENT, out, out_count);
	case SHORT_POSITION_TRY:
		return values_position_try(parse, tokens, count, out, out_count);
	default:
		break;
	}

	/* A longhand. */
	error = values_single(parse, property, tokens, count, &value);
	if (error != 0)
		return error;
	values_add(out, out_count, property, &value);

	/* Succeeded: one declaration. */
	return 0;
}

/*
 * Parses a longhand's value from tokens as a given property (used by the
 * shorthands).
 */
int
css_parse_value_as(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *out_count)
{
	struct css_value value;
	int error;

	/* Parses the value and adds the declaration. */
	memset(&value, 0, sizeof(value));
	error = values_single(parse, property, tokens, count, &value);
	if (error != 0)
		return error;
	values_add(out, out_count, property, &value);

	/* Succeeded: one declaration. */
	return 0;
}

/*
 * Declares the longhands of a system font: the default sans face the
 * desktop draws its own text with, upright and of the normal weight, at
 * 16px, or at the size of a form control's text.
 */
static int
values_system_font(
	struct css_parse *parse,
	int control,
	struct css_declaration *out,
	size_t *out_count)
{
	struct css_value value;
	struct vm_string **families;

	/* The one family. */
	families = wb_arena_alloc(parse->arena, sizeof(*families));
	if (families == NULL)
		return ENOMEM;
	families[0] = css_atom_from_ascii(parse->heap, "sans-serif");
	if (families[0] == NULL)
		return ENOMEM;

	/* The style and the weight. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = CSS_FONT_STYLE_NORMAL;
	values_add(out, out_count, CSS_PROP_FONT_STYLE, &value);
	value.keyword = 400;
	values_add(out, out_count, CSS_PROP_FONT_WEIGHT, &value);

	/* The size and the line height. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_LENGTH;
	value.number = control ? 13.333333f : 16.0f;
	value.unit = CSS_DUNIT_PX;
	values_add(out, out_count, CSS_PROP_FONT_SIZE, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_INITIAL;
	values_add(out, out_count, CSS_PROP_LINE_HEIGHT, &value);

	/* The family. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_FAMILIES;
	value.families = families;
	value.family_count = 1;
	value.family_generics = 1U;
	value.family_face = CSS_FAMILY_SANS_SERIF;
	values_add(out, out_count, CSS_PROP_FONT_FAMILY, &value);

	/* Reset variant, stretch, and non-shorthand font longhands. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = 0;
	values_add(out, out_count, CSS_PROP_FONT_VARIANT_CAPS, &value);
	value.kind = CSS_VALUE_NUMBER;
	value.number = 100.0f;
	values_add(out, out_count, CSS_PROP_FONT_STRETCH, &value);
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = 0;
	for (int fprop = CSS_PROP_FONT_KERNING; fprop <= CSS_PROP_FONT_LANGUAGE_OVERRIDE; fprop++)
		values_add(out, out_count, fprop, &value);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Parses the font shorthand: [style] [variant] [weight] [stretch]
 * size[/line-height] family, or the name of a system font alone.
 *
 * Up to four words come before the size, each longhand's at most once, in
 * any order; normal stands for any of them.  A longhand no word gives is
 * reset to normal.
 */
int
css_parse_font(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *out_count)
{
	struct css_value value;
	size_t index;
	size_t first;
	size_t end;
	size_t length;
	int keyword;
	int styled;
	int weighted;
	int varied;
	int stretched;
	int words;
	int found;
	int error;

	/* A system font stands alone. */
	found = values_keyword(values_font_system, &tokens[0], &keyword);
	if (count == 1U && found)
		return values_system_font(parse, keyword, out, out_count);

	/* The words before the size. */
	styled = 0;
	weighted = 0;
	varied = 0;
	stretched = 0;
	index = values_skip_space(tokens, count, 0);
	for (words = 0; words < 4 && index < count; words++) {
		/* normal takes a place and says nothing else. */
		if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "normal")) {
			index = values_skip_space(tokens, count, index + 1U);
			continue;
		}

		/* A style; oblique may have its angle after it. */
		memset(&value, 0, sizeof(value));
		found = values_keyword(values_font_style, &tokens[index], &keyword);
		if (found && !styled) {
			index++;
			if (css_ident_equal(&tokens[index - 1U], "oblique")) {
				first = values_skip_space(tokens, count, index);
				end = first + values_split_at(tokens + first, count - first, CSS_TOKEN_WHITESPACE, 0);
				if (first < count && values_oblique_angle(tokens + first, end - first, &keyword, &value.number) == 0)
					index = end;
			}
			value.kind = CSS_VALUE_KEYWORD;
			value.keyword = keyword;
			values_add(out, out_count, CSS_PROP_FONT_STYLE, &value);
			styled = 1;
			index = values_skip_space(tokens, count, index);
			continue;
		}

		/* A weight: a keyword, a number or a calculation of one (a calculation that is not a number is left for the size). */
		length = values_function_length(tokens + index, count - index);
		if (!weighted && css_parse_value_as(parse, CSS_PROP_FONT_WEIGHT, &tokens[index], length, out, out_count) == 0) {
			weighted = 1;
			index = values_skip_space(tokens, count, index + length);
			continue;
		}

		/* The variant and the stretch, which are not drawn, are recorded for computed font. */
		if (!varied && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "small-caps")) {
			varied = 1;
			index = values_skip_space(tokens, count, index + 1U);
			continue;
		}
		found = values_keyword(values_font_stretch, &tokens[index], &keyword);
		if (found && !stretched) {
			stretched = keyword;
			index = values_skip_space(tokens, count, index + 1U);
			continue;
		}

		/* Anything else is the size. */
		break;
	}
	if (index >= count)
		return EINVAL;

	/* The style, weight, variant-caps, stretch, and non-shorthand resets. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	if (!styled) {
		value.keyword = CSS_FONT_STYLE_NORMAL;
		values_add(out, out_count, CSS_PROP_FONT_STYLE, &value);
	}
	if (!weighted) {
		value.keyword = 400;
		values_add(out, out_count, CSS_PROP_FONT_WEIGHT, &value);
	}
	value.keyword = varied ? 1 : 0;
	values_add(out, out_count, CSS_PROP_FONT_VARIANT_CAPS, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_NUMBER;
	value.number = stretched != 0 ? (float)stretched / 10.0f : 100.0f;
	values_add(out, out_count, CSS_PROP_FONT_STRETCH, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = 0;
	for (words = CSS_PROP_FONT_KERNING; words <= CSS_PROP_FONT_LANGUAGE_OVERRIDE; words++)
		values_add(out, out_count, words, &value);

	/*
	 * The size, and an optional line height after a slash (with space around it or not).  Either is one token or a
	 * whole calculation.
	 */
	length = values_function_length(tokens + index, count - index);
	error = css_parse_value_as(parse, CSS_PROP_FONT_SIZE, &tokens[index], length, out, out_count);
	if (error != 0)
		return error;
	index += length;
	first = values_skip_space(tokens, count, index);
	if (first < count && tokens[first].type == CSS_TOKEN_DELIM && tokens[first].delim == '/') {
		index = values_skip_space(tokens, count, first + 1U);
		if (index >= count)
			return EINVAL;
		length = values_function_length(tokens + index, count - index);
		error = css_parse_value_as(parse, CSS_PROP_LINE_HEIGHT, &tokens[index], length, out, out_count);
		if (error != 0)
			return error;
		index += length;
	} else {
		/* A font shorthand without a slash resets inherited line-height to normal. */
		memset(&value, 0, sizeof(value));
		value.kind = CSS_VALUE_INITIAL;
		values_add(out, out_count, CSS_PROP_LINE_HEIGHT, &value);
	}

	/* The families take the rest. */
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count)
		return EINVAL;
	error = css_parse_value_as(parse, CSS_PROP_FONT_FAMILY, &tokens[index], count - index, out, out_count);
	if (error != 0)
		return error;

	/* Succeeded: the longhands are declared. */
	return 0;
}

/* Reads the digits of a hex color (3, 4, 6 or 8 of them, without the #) as 0xAARRGGBB. */
static int
values_hex_color(
	const uint16_t *text,
	size_t length,
	uint32_t *color)
{
	uint32_t value;
	size_t index;
	int digit;

	value = 0;
	for (index = 0; index < length; index++) {
		digit = values_hex_digit(text[index]);
		if (digit < 0)
			return EINVAL;
		value = value * 16U + (uint32_t)digit;
	}

	/* The number of digits picks the form. */
	switch (length) {
	case 3:
		*color = 0xff000000U | ((value >> 8) & 0xfU) * 0x110000U | ((value >> 4) & 0xfU) * 0x1100U | (value & 0xfU) * 0x11U;
		return 0;
	case 4:
		*color = ((value & 0xfU) * 0x11U) << 24 | ((value >> 12) & 0xfU) * 0x110000U | ((value >> 8) & 0xfU) * 0x1100U |
		    ((value >> 4) & 0xfU) * 0x11U;
		return 0;
	case 6:
		*color = 0xff000000U | value;
		return 0;
	case 8:
		*color = css_color_avoid_sentinel((value << 24) | (value >> 8));
		return 0;
	default:
		return EINVAL;
	}
}

/*
 * Writes a color as its specified value serializes: rgb(r, g, b), or rgba(r, g, b, a) when it is not opaque, the alpha
 * with the fewest decimals (three at most) that stand for its byte.
 */
static void
values_color_text(
	uint32_t color,
	char *text,
	size_t size)
{
	unsigned alpha;
	double fraction;
	double rounded;
	double scale;
	int digits;

	alpha = (color >> 24) & 0xffU;
	if (alpha == 0xffU) {
		snprintf(text, size, "rgb(%u, %u, %u)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU),
		    (unsigned)(color & 0xffU));
		return;
	}
	fraction = alpha / 255.0;
	rounded = fraction;
	for (digits = 1; digits <= 3; digits++) {
		scale = pow(10.0, digits);
		rounded = floor(fraction * scale + 0.5) / scale;
		if ((unsigned)floor(rounded * 255.0 + 0.5) == alpha)
			break;
	}
	snprintf(text, size, "rgba(%u, %u, %u, %g)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU),
	    (unsigned)(color & 0xffU), rounded);
}

/* The names of the color spaces, and the words of the hue interpolation methods. */
static const struct values_keyword values_mix_spaces[] = {
	{ "srgb", CSS_COLOR_SPACE_SRGB },
	{ "srgb-linear", CSS_COLOR_SPACE_SRGB_LINEAR },
	{ "display-p3", CSS_COLOR_SPACE_DISPLAY_P3 },
	{ "display-p3-linear", CSS_COLOR_SPACE_DISPLAY_P3_LINEAR },
	{ "a98-rgb", CSS_COLOR_SPACE_A98_RGB },
	{ "prophoto-rgb", CSS_COLOR_SPACE_PROPHOTO_RGB },
	{ "rec2020", CSS_COLOR_SPACE_REC2020 },
	{ "xyz-d65", CSS_COLOR_SPACE_XYZ_D65 },
	{ "xyz", CSS_COLOR_SPACE_XYZ_D65 },
	{ "xyz-d50", CSS_COLOR_SPACE_XYZ_D50 },
	{ "lab", CSS_COLOR_SPACE_LAB },
	{ "lch", CSS_COLOR_SPACE_LCH },
	{ "oklab", CSS_COLOR_SPACE_OKLAB },
	{ "oklch", CSS_COLOR_SPACE_OKLCH },
	{ "hsl", CSS_COLOR_SPACE_HSL },
	{ "hwb", CSS_COLOR_SPACE_HWB },
	{ NULL, 0 }
};
static const struct values_keyword values_mix_hues[] = {
	{ "shorter", CSS_HUE_SHORTER },
	{ "longer", CSS_HUE_LONGER },
	{ "increasing", CSS_HUE_INCREASING },
	{ "decreasing", CSS_HUE_DECREASING },
	{ NULL, 0 }
};

/*
 * Reads a color interpolation method from the token at *index ("in", a space, and for a polar space a hue
 * interpolation method and "hue") to before count, and moves *index past it; EINVAL when it is not one.
 */
int
css_color_method(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	int *space,
	int *hue)
{
	size_t at;
	int found_space;
	int found_hue;

	/* "in" and the space. */
	at = values_skip_space(tokens, count, *index);
	if (at >= count || tokens[at].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[at], "in"))
		return EINVAL;
	at = values_skip_space(tokens, count, at + 1U);
	if (at >= count || !values_keyword(values_mix_spaces, &tokens[at], &found_space))
		return EINVAL;
	at++;

	/* A polar space's hue interpolation method, followed by "hue". */
	found_hue = CSS_HUE_SHORTER;
	*index = at;
	at = values_skip_space(tokens, count, at);
	if (at < count && values_keyword(values_mix_hues, &tokens[at], &found_hue)) {
		if (css_color_hue_index(found_space) < 0)
			return EINVAL;
		at = values_skip_space(tokens, count, at + 1U);
		if (at >= count || tokens[at].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[at], "hue"))
			return EINVAL;
		*index = at + 1U;
	}

	/* Succeeded: the method. */
	*space = found_space;
	*hue = found_hue;
	return 0;
}

/* Gives the name of a color space, the first in the table (xyz-d65 rather than xyz). */
const char *
css_color_space_name(
	int space)
{
	size_t index;

	for (index = 0; values_mix_spaces[index].name != NULL; index++) {
		if (values_mix_spaces[index].value == space)
			return values_mix_spaces[index].name;
	}
	return "srgb";
}

/* Gives the word of a hue interpolation method. */
const char *
css_hue_method_name(
	int hue)
{
	size_t index;

	for (index = 0; values_mix_hues[index].name != NULL; index++) {
		if (values_mix_hues[index].value == hue)
			return values_mix_hues[index].name;
	}
	return "shorter";
}

/*
 * Reads one color of color-mix(): a color and an optional percentage (from 0 to 100, as a number or a calculation) in
 * either order.  The percentage is -1 when it is absent.
 */
static int
values_mix_part(
	const struct css_token *tokens,
	size_t count,
	struct css_color *color,
	double *percent)
{
	struct values_fixed fixed;
	size_t first;
	size_t length;
	size_t rest;
	int error;

	/* The first component: a percentage, or the color. */
	*percent = -1.0;
	first = values_skip_space(tokens, count, 0);
	if (first >= count)
		return EINVAL;
	length = values_function_length(tokens + first, count - first);
	if (tokens[first].type == CSS_TOKEN_PERCENTAGE) {
		*percent = tokens[first].number;
	} else if (values_fixed_calc(tokens + first, length, &fixed) == 0 && fixed.type == VALUES_FIXED_PERCENT) {
		/* A calculation is clamped to the range, where a literal out of it is an error. */
		*percent = fmin(fmax(fixed.value, 0.0), 100.0);
	} else {
		/* The color first, and the percentage, if any, after it. */
		rest = first + length;
		error = values_mix_color(tokens + first, rest - first, color);
		if (error != 0)
			return error;
		rest = values_skip_space(tokens, count, rest);
		if (rest >= count)
			return color->current ? EINVAL : 0;
		length = values_function_length(tokens + rest, count - rest);
		if (values_skip_space(tokens, count, rest + length) != count)
			return EINVAL;
		if (tokens[rest].type == CSS_TOKEN_PERCENTAGE)
			*percent = tokens[rest].number;
		else if (values_fixed_calc(tokens + rest, length, &fixed) == 0 && fixed.type == VALUES_FIXED_PERCENT)
			*percent = fmin(fmax(fixed.value, 0.0), 100.0);
		else
			return EINVAL;
		if (*percent < 0.0 || *percent > 100.0)
			return EINVAL;
		return color->current ? EINVAL : 0;
	}

	/* The percentage first, and the color after it. */
	if (*percent < 0.0 || *percent > 100.0)
		return EINVAL;
	rest = values_skip_space(tokens, count, first + length);
	if (rest >= count)
		return EINVAL;
	error = values_mix_color(tokens + rest, count - rest, color);
	if (error != 0)
		return error;
	return color->current ? EINVAL : 0;
}

/*
 * Splits color-mix()'s tokens (from its name to its closing parenthesis) into its arguments at the commas outside nested
 * functions: at most three, each from starts[n] to before ends[n].
 */
static int
values_mix_split(
	const struct css_token *tokens,
	size_t count,
	size_t starts[3],
	size_t ends[3],
	size_t *parts)
{
	size_t made;
	size_t index;
	int depth;

	made = 0;
	depth = 0;
	starts[0] = 1;
	for (index = 1; index + 1U < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		else if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0) {
			if (made >= 2U)
				return EINVAL;
			ends[made++] = index;
			starts[made] = index + 1U;
		}
	}
	ends[made++] = count - 1U;
	*parts = made;

	/* Succeeded: the arguments are found. */
	return 0;
}

/*
 * Gives one side of a color-mix() as channels in the space it mixes in: the components it was written with there, a
 * missing one (the alpha too) NaN; otherwise converted from its sRGB.
 */
static void
values_mix_channels_of(
	const struct css_color *color,
	int space,
	double channels[4])
{
	int index;

	/* The components written in this space. */
	if (color->spaced && color->space == space) {
		memcpy(channels, color->own, sizeof(color->own));
		channels[3] = color->alpha;
		for (index = 0; index < 4; index++) {
			if ((space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB) && (index == 1 || index == 2))
				channels[index] /= 100.0;
			if (color->none & (1U << index))
				channels[index] = NAN;
		}
		return;
	}

	/* Converted into the space. */
	memcpy(channels, color->c, sizeof(color->c));
	css_color_from_srgb(space, channels);
	channels[3] = color->alpha;
}

/*
 * Parses a property's color into a value as css_parse_color() does, keeping in value->spaced the space and the components of
 * a color written in a space of its own (NULL otherwise, or when the arena has no room).
 */
static int
values_color_into(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_spaced_color *spaced;
	struct css_color color;
	int too_deep;
	int error;

	/* A color whose functions nest too deeply is none. */
	too_deep = css_value_nests_too_deeply(tokens, count);
	if (too_deep)
		return EINVAL;

	/* The color's channels, drawn as 8-bit ones. */
	error = css_parse_color_value(tokens, count, &color);
	if (error != 0)
		return error;
	value->color = css_color_pack(&color);
	value->spaced = NULL;
	if (!color.spaced)
		return 0;

	/* The space and components it was written in. */
	spaced = wb_arena_alloc(parse->arena, sizeof(*spaced));
	if (spaced == NULL)
		return 0;
	memset(spaced, 0, sizeof(*spaced));
	spaced->packed = value->color;
	spaced->space = color.space;
	spaced->none = color.none;
	memcpy(spaced->c, color.own, sizeof(spaced->c));
	spaced->alpha = color.alpha;

	/* Succeeded: the value has them. */
	value->spaced = spaced;
	return 0;
}

/*
 * Parses a color as css_parse_color() does, and gives the space of its own it was written in (NULL: a legacy color, or
 * no room), in the parse's arena.
 */
int
css_parse_color_spaced(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	uint32_t *color,
	const struct css_spaced_color **spaced)
{
	struct css_value value;
	int error;

	/* Reads it as a property's color is read. */
	memset(&value, 0, sizeof(value));
	error = values_color_into(parse, tokens, count, &value);
	if (error != 0)
		return error;
	*color = value.color;
	*spaced = value.spaced;

	/* Succeeded: the color and its space. */
	return 0;
}

/* Appends ASCII text to UTF-16. */
static int
values_ascii_append(
	const char *text,
	struct wb_units *out)
{
	uint16_t unit;
	int error;

	for (; *text != '\0'; text++) {
		unit = (unsigned char)*text;
		error = wb_units_append(out, &unit, 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/*
 * Parses color-mix([in <space> [<hue> hue]?,]? <color> <percentage>?, <color> <percentage>?): the two colors mixed in
 * the space with their alpha premultiplied, the percentages normalized to sum to 100% (a sum below it scales the
 * alpha).  The space is oklab when it is not named.  A color that is currentcolor is not supported: the mix of it is
 * known only when the style is computed.
 */
static int
values_color_mix_function(
	const struct css_token *tokens,
	size_t count,
	struct css_color *color)
{
	struct css_color colors[2];
	double channels[2][4];
	double mixed[4];
	double own[4];
	double percents[2];
	double weights[2];
	double alpha;
	double scale;
	size_t starts[3];
	size_t ends[3];
	size_t parts;
	size_t index;
	size_t at;
	int space;
	int hue;
	int hue_index;
	int side;
	int error;

	/* The arguments between the commas outside nested functions: two colors, after a method or not. */
	error = values_mix_split(tokens, count, starts, ends, &parts);
	if (error != 0)
		return error;

	/* The method: in, the space, and for a polar space the hue interpolation method and hue. */
	space = CSS_COLOR_SPACE_OKLAB;
	hue = CSS_HUE_SHORTER;
	at = values_skip_space(tokens, ends[0], starts[0]);
	if (parts == 3U) {
		error = css_color_method(tokens, ends[0], &at, &space, &hue);
		if (error != 0)
			return error;
		if (values_skip_space(tokens, ends[0], at) != ends[0])
			return EINVAL;
	} else if (parts != 2U || (at < ends[0] && css_ident_equal(&tokens[at], "in"))) {
		return EINVAL;
	}

	/* The two colors with their percentages. */
	for (side = 0; side < 2; side++) {
		index = parts - 2U + (size_t)side;
		error = values_mix_part(tokens + starts[index], ends[index] - starts[index], &colors[side], &percents[side]);
		if (error != 0)
			return error;
	}

	/* The percentages: one absent is the rest of the other, both absent are halves; a sum below 100% scales the alpha. */
	if (percents[0] < 0.0 && percents[1] < 0.0) {
		percents[0] = 50.0;
		percents[1] = 50.0;
	} else if (percents[0] < 0.0) {
		percents[0] = 100.0 - percents[1];
	} else if (percents[1] < 0.0) {
		percents[1] = 100.0 - percents[0];
	}
	scale = (percents[0] + percents[1]) / 100.0;
	if (scale <= 0.0) {
		weights[0] = 0.5;
		weights[1] = 0.5;
	} else {
		weights[0] = percents[0] / (scale * 100.0);
		weights[1] = percents[1] / (scale * 100.0);
	}
	if (scale > 1.0)
		scale = 1.0;

	/* The two colors in the space, and mixed there; then the alpha scaled, missing when both miss it. */
	for (side = 0; side < 2; side++)
		values_mix_channels_of(&colors[side], space, channels[side]);
	css_color_mix_channels(space, hue, channels, weights[1], mixed);
	alpha = 0.0;
	if (!isnan(mixed[3]))
		alpha = fmin(fmax(mixed[3] * scale, 0.0), 1.0);

	/* The mix keeps its components in the space, a missing one marked and a hue within a turn. */
	memset(color, 0, sizeof(*color));
	color->spaced = 1;
	color->space = space;
	for (side = 0; side < 4; side++) {
		own[side] = mixed[side];
		if (isnan(own[side])) {
			own[side] = 0.0;
			color->none |= 1U << side;
		}
	}
	hue_index = css_color_hue_index(space);
	if (hue_index >= 0) {
		own[hue_index] = fmod(own[hue_index], 360.0);
		if (own[hue_index] < 0.0)
			own[hue_index] += 360.0;
	}
	memcpy(color->own, own, sizeof(color->own));

	/* Its sRGB, clipped to the gamut when it is packed; a mix in HSL or HWB is written as color(srgb). */
	css_color_to_srgb(space, own);
	memcpy(color->c, own, sizeof(color->c));
	color->alpha = alpha;
	if (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB) {
		memcpy(color->own, color->c, sizeof(color->own));
		color->space = CSS_COLOR_SPACE_SRGB;
		color->none &= 1U << 3;
	}

	/* Succeeded: the colors are mixed. */
	return 0;
}

/*
 * Parses light-dark(a, b) into its first color, the light scheme's; the second must still be a color.  A declaration with
 * light-dark() is read again in the element's used color scheme, which picks the color (the cascade does).
 */
static int
values_light_dark_function(
	const struct css_token *tokens,
	size_t count,
	uint32_t *color)
{
	uint32_t other;
	size_t index;
	int depth;
	int error;

	/* The comma between the two colors, outside any nested function. */
	depth = 0;
	for (index = 1; index + 1U < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		else if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0)
			break;
	}
	if (index + 1U >= count)
		return EINVAL;

	/* The dark color is checked, and the light one is the value. */
	error = css_parse_color(&tokens[index + 1U], count - index - 2U, &other);
	if (error != 0)
		return error;
	return css_parse_color(&tokens[1], index - 1U, color);
}

/* One system color: its name, and its color in the light scheme and in the dark one (0xAARRGGBB). */
struct values_system_color {
	const char *name;
	uint32_t light;
	uint32_t dark;
};

/* The system colors (names in lower case, which css_ident_equal reads), by their values in the two schemes; the old names have those of the ones they stand for. */
static const struct values_system_color values_system_colors[] = {
	{ "canvas", 0xffffffffU, 0xff121212U },
	{ "canvastext", 0xff000000U, 0xffffffffU },
	{ "linktext", 0xff0000eeU, 0xff9e9effU },
	{ "visitedtext", 0xff551a8bU, 0xffd0adf0U },
	{ "activetext", 0xffff0000U, 0xffff0000U },
	{ "buttonface", 0xffefefefU, 0xff6b6b6bU },
	{ "buttontext", 0xff000000U, 0xffffffffU },
	{ "buttonborder", 0xff000000U, 0xffffffffU },
	{ "field", 0xffffffffU, 0xff3b3b3bU },
	{ "fieldtext", 0xff000000U, 0xffffffffU },
	{ "highlight", 0xcc0041c6U, 0xcc0041c6U },
	{ "highlighttext", 0xffffffffU, 0xffffffffU },
	{ "selecteditem", 0xff1967d2U, 0xff99c8ffU },
	{ "selecteditemtext", 0xffffffffU, 0xff3b3b3bU },
	{ "mark", 0xffffff00U, 0xffffff00U },
	{ "marktext", 0xff000000U, 0xff000000U },
	{ "graytext", 0xff808080U, 0xff808080U },
	{ "inactivecaptiontext", 0xff808080U, 0xff808080U },
	{ "accentcolor", 0xff0075ffU, 0xff0075ffU },
	{ "accentcolortext", 0xffffffffU, 0xffffffffU },
	{ "activecaption", 0xffffffffU, 0xff121212U },
	{ "appworkspace", 0xffffffffU, 0xff121212U },
	{ "background", 0xffffffffU, 0xff121212U },
	{ "inactivecaption", 0xffffffffU, 0xff121212U },
	{ "infobackground", 0xffffffffU, 0xff121212U },
	{ "menu", 0xffffffffU, 0xff121212U },
	{ "scrollbar", 0xffffffffU, 0xff121212U },
	{ "window", 0xffffffffU, 0xff121212U },
	{ "activeborder", 0xff000000U, 0xffffffffU },
	{ "captiontext", 0xff000000U, 0xffffffffU },
	{ "inactiveborder", 0xff000000U, 0xffffffffU },
	{ "infotext", 0xff000000U, 0xffffffffU },
	{ "menutext", 0xff000000U, 0xffffffffU },
	{ "threeddarkshadow", 0xff000000U, 0xffffffffU },
	{ "threedhighlight", 0xff000000U, 0xffffffffU },
	{ "threedlightshadow", 0xff000000U, 0xffffffffU },
	{ "threedshadow", 0xff000000U, 0xffffffffU },
	{ "windowframe", 0xff000000U, 0xffffffffU },
	{ "windowtext", 0xff000000U, 0xffffffffU },
	{ "buttonhighlight", 0xffefefefU, 0xff6b6b6bU },
	{ "buttonshadow", 0xffefefefU, 0xff6b6b6bU },
	{ "threedface", 0xffefefefU, 0xff6b6b6bU },
	{ NULL, 0, 0 }
};

/*
 * Looks up a system color by its name (ASCII case-blind): its color in the dark scheme when dark is nonzero, else in the light
 * one.  EINVAL for a token that is no system color's name.
 */
int
css_system_color(
	const struct css_token *token,
	int dark,
	uint32_t *color)
{
	size_t index;

	/* The names are 4 to 19 letters. */
	if (token->type != CSS_TOKEN_IDENT || token->length < 4U || token->length > 19U)
		return EINVAL;
	for (index = 0; values_system_colors[index].name != NULL; index++) {
		if (!css_ident_equal(token, values_system_colors[index].name))
			continue;
		*color = dark ? values_system_colors[index].dark : values_system_colors[index].light;
		return 0;
	}
	return EINVAL;
}

/* Reads the content of a color-scheme meta as the bits the property would have: normal, an invalid content and one without light or dark give 0. */
unsigned
css_color_scheme_bits(
	const uint16_t *units,
	size_t length)
{
	static const char *const words[] = { "normal", "only", "light", "dark" };
	size_t start;
	size_t end;
	size_t index;
	size_t word;
	size_t count;
	unsigned bits;
	int kind;
	int only_at;
	int normal;
	unsigned c;

	bits = 0U;
	count = 0U;
	only_at = -1;
	normal = 0;
	start = 0;
	while (start < length) {
		/* The next word, between spaces. */
		if (units[start] == ' ' || units[start] == '\t' || units[start] == '\n' || units[start] == '\r' || units[start] == '\f') {
			start++;
			continue;
		}
		for (end = start; end < length && units[end] != ' ' && units[end] != '\t' && units[end] != '\n' && units[end] != '\r' && units[end] != '\f'; end++) {
			c = units[end];
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c >= 0x80U))
				return 0U;
		}

		/* A known word, in any case. */
		kind = -1;
		for (word = 0; word < 4U; word++) {
			if (strlen(words[word]) != end - start)
				continue;
			for (index = 0; index < end - start; index++) {
				c = units[start + index];
				if (c >= 'A' && c <= 'Z')
					c += 'a' - 'A';
				if (c != (unsigned)words[word][index])
					break;
			}
			if (index == end - start)
				kind = (int)word;
		}
		if (kind == 0)
			normal = 1;
		else if (kind == 1) {
			if (only_at >= 0)
				return 0U;
			only_at = (int)count;
		} else if (kind == 2)
			bits |= CSS_COLOR_SCHEME_LIGHT;
		else if (kind == 3)
			bits |= CSS_COLOR_SCHEME_DARK;
		count++;
		start = end;
	}

	/* The same rules as the property's value. */
	if (count == 0U || (normal && count != 1U))
		return 0U;
	if (only_at >= 0) {
		if (count < 2U || (only_at != 0 && only_at != (int)count - 1))
			return 0U;
		bits |= CSS_COLOR_SCHEME_ONLY;
	}
	return bits;
}

/*
 * Parses a color of the forms packed to 8-bit sRGB as they are read: a named
 * color, a system color (in the light scheme), transparent, currentcolor,
 * #rgb, #rgba, #rrggbb, #rrggbbaa, rgb(), rgba(), hsl(), hsla() or light-dark().
 */
static int
values_legacy_color(
	const struct css_token *tokens,
	size_t count,
	uint32_t *color)
{
	const struct css_token *token;
	size_t index;
	size_t used;
	int keyword;
	int same;
	int hsl;
	int scheme;

	/* Skips leading whitespace. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* Nothing is not a color. */
	if (count == 0)
		return EINVAL;
	token = &tokens[0];

	/* Keywords and named colors. */
	if (token->type == CSS_TOKEN_IDENT) {
		if (count != 1U)
			return EINVAL;
		same = values_keyword(values_color_keywords, token, &keyword);
		if (same) {
			*color = (uint32_t)keyword;
			return 0;
		}

		/* The named colors. */
		for (index = 0; values_colors[index].name != NULL; index++) {
			same = css_ident_equal(token, values_colors[index].name);
			if (same) {
				*color = 0xff000000U | values_colors[index].rgb;
				return 0;
			}
		}

		/* The system colors, in the light scheme: a declaration that takes them is read again in the element's own scheme. */
		if (css_system_color(token, 0, color) == 0)
			return 0;

		/* An unknown word is not a color. */
		return EINVAL;
	}

	/* Hex colors of 3, 4, 6 or 8 digits. */
	if (token->type == CSS_TOKEN_HASH) {
		if (count != 1U)
			return EINVAL;
		return values_hex_color(token->text, token->length, color);
	}

	/* rgb() and rgba(). */
	if (token->type == CSS_TOKEN_FUNCTION) {
		same = css_ident_equal(token, "rgb");
		if (!same)
			same = css_ident_equal(token, "rgba");
		hsl = css_ident_equal(token, "hsl") || css_ident_equal(token, "hsla");
		scheme = css_ident_equal(token, "light-dark");
		if (!same && !hsl && !scheme)
			return EINVAL;
		if (count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;
		used = values_function_length(tokens, count);
		if (used != count)
			return EINVAL;
		if (scheme)
			return values_light_dark_function(tokens, count, color);
		if (hsl)
			return values_hsl_function(tokens + 1, count - 1U, color);
		return values_rgb_function(tokens + 1, count - 1U, color);
	}

	/* Anything else is not a color. */
	return EINVAL;
}


/* The color functions: how each reads, and its space. */
enum {
	VALUES_COLOR_LEGACY,
	VALUES_COLOR_MODERN,
	VALUES_COLOR_SPACED,
	VALUES_COLOR_OTHER
};
struct values_color_function {
	const char *name;
	int kind;
	int space;
};
static const struct values_color_function values_color_functions[] = {
	{ "rgb", VALUES_COLOR_LEGACY, CSS_COLOR_SPACE_SRGB },
	{ "rgba", VALUES_COLOR_LEGACY, CSS_COLOR_SPACE_SRGB },
	{ "hsl", VALUES_COLOR_LEGACY, CSS_COLOR_SPACE_HSL },
	{ "hsla", VALUES_COLOR_LEGACY, CSS_COLOR_SPACE_HSL },
	{ "hwb", VALUES_COLOR_MODERN, CSS_COLOR_SPACE_HWB },
	{ "lab", VALUES_COLOR_MODERN, CSS_COLOR_SPACE_LAB },
	{ "lch", VALUES_COLOR_MODERN, CSS_COLOR_SPACE_LCH },
	{ "oklab", VALUES_COLOR_MODERN, CSS_COLOR_SPACE_OKLAB },
	{ "oklch", VALUES_COLOR_MODERN, CSS_COLOR_SPACE_OKLCH },
	{ "color", VALUES_COLOR_SPACED, CSS_COLOR_SPACE_SRGB },
	{ "light-dark", VALUES_COLOR_OTHER, CSS_COLOR_SPACE_SRGB },
	{ "color-mix", VALUES_COLOR_OTHER, CSS_COLOR_SPACE_SRGB },
	{ "contrast-color", VALUES_COLOR_OTHER, CSS_COLOR_SPACE_SRGB },
	{ NULL, 0, 0 }
};

/*
 * How a space's components read: what 100% stands for, the component that
 * is a hue (or -1), the range a component is held in (low above high when it
 * is not held), and the names a relative color gives them.  HSL's and HWB's
 * percentages are read in percent, as their relative names stand for them.
 */
struct values_color_layout {
	double percent[3];
	int hue;
	double low[3];
	double high[3];
	const char *names[3];
};

/* Finds a color function by its name. */
static const struct values_color_function *
values_color_function_find(
	const struct css_token *token)
{
	size_t index;

	for (index = 0; values_color_functions[index].name != NULL; index++) {
		if (css_ident_equal(token, values_color_functions[index].name))
			return &values_color_functions[index];
	}
	return NULL;
}

/* Reads the space color() names: one of the RGB spaces, or XYZ. */
static int
values_color_space(
	const struct css_token *token,
	int *space)
{
	if (token->type != CSS_TOKEN_IDENT || !values_keyword(values_mix_spaces, token, space))
		return EINVAL;
	if (*space > CSS_COLOR_SPACE_XYZ_D50)
		return EINVAL;
	return 0;
}

/* The layout of a space's components. */
static void
values_color_layout_of(
	int space,
	struct values_color_layout *layout)
{
	static const char *const rgb[3] = { "r", "g", "b" };
	static const char *const xyz[3] = { "x", "y", "z" };
	static const char *const lab[3] = { "l", "a", "b" };
	static const char *const lch[3] = { "l", "c", "h" };
	static const char *const hsl[3] = { "h", "s", "l" };
	static const char *const hwb[3] = { "h", "w", "b" };
	const char *const *names;
	int index;

	/* By default 100% is one, nothing is a hue and nothing is held. */
	names = space == CSS_COLOR_SPACE_XYZ_D50 || space == CSS_COLOR_SPACE_XYZ_D65 ? xyz : rgb;
	layout->hue = -1;
	for (index = 0; index < 3; index++) {
		layout->percent[index] = 1.0;
		layout->low[index] = 1.0;
		layout->high[index] = 0.0;
	}
	switch (space) {
	case CSS_COLOR_SPACE_LAB:
	case CSS_COLOR_SPACE_LCH:
		layout->percent[0] = 100.0;
		layout->low[0] = 0.0;
		layout->high[0] = 100.0;
		layout->percent[1] = space == CSS_COLOR_SPACE_LAB ? 125.0 : 150.0;
		layout->percent[2] = 125.0;
		names = space == CSS_COLOR_SPACE_LAB ? lab : lch;
		break;
	case CSS_COLOR_SPACE_OKLAB:
	case CSS_COLOR_SPACE_OKLCH:
		layout->low[0] = 0.0;
		layout->high[0] = 1.0;
		layout->percent[1] = 0.4;
		layout->percent[2] = 0.4;
		names = space == CSS_COLOR_SPACE_OKLAB ? lab : lch;
		break;
	case CSS_COLOR_SPACE_HSL:
	case CSS_COLOR_SPACE_HWB:
		layout->hue = 0;
		for (index = 1; index < 3; index++) {
			layout->percent[index] = 100.0;
			layout->low[index] = 0.0;
			layout->high[index] = 100.0;
		}
		names = space == CSS_COLOR_SPACE_HSL ? hsl : hwb;
		break;
	default:
		break;
	}
	if (space == CSS_COLOR_SPACE_LCH || space == CSS_COLOR_SPACE_OKLCH) {
		/* The chroma is not negative, and the hue takes no percentage. */
		layout->low[1] = 0.0;
		layout->high[1] = HUGE_VAL;
		layout->hue = 2;
	}
	for (index = 0; index < 3; index++)
		layout->names[index] = names[index];
}

/*
 * Converts components read in a space's layout to a color: HSL's and HWB's
 * percentages become fractions, and the result is in sRGB, not clipped.
 */
static void
values_color_from_space(
	int space,
	const double *components,
	double alpha,
	struct css_color *color)
{
	int index;

	memset(color, 0, sizeof(*color));
	for (index = 0; index < 3; index++) {
		color->c[index] = isfinite(components[index]) ? components[index] : 0.0;
		if (index > 0 && (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB))
			color->c[index] /= 100.0;
	}
	css_color_to_srgb(space, color->c);
	color->alpha = alpha;
}

/*
 * Reads one component of a modern color function at *index: a number, a
 * percentage (times what 100% stands for), an angle in degrees for a hue,
 * none (zero, and *missing 1), or a math function of them.
 */
static int
values_color_component(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	double percent,
	int hue,
	double *value,
	int *missing)
{
	const struct css_token *token;
	struct values_fixed fixed;
	size_t used;
	float degrees;
	int type;

	token = &tokens[*index];
	type = token->type;
	*value = token->number;
	used = 1;
	*missing = 0;
	if (type == CSS_TOKEN_IDENT && css_ident_equal(token, "none")) {
		*value = 0.0;
		*missing = 1;
		*index += used;
		return 0;
	}
	if (css_is_math_function(token)) {
		used = values_function_length(tokens + *index, count - *index);
		if (values_fixed_calc(tokens + *index, used, &fixed) != 0)
			return EINVAL;
		*value = fixed.value;
		if (fixed.type == VALUES_FIXED_NUMBER)
			type = CSS_TOKEN_NUMBER;
		else if (fixed.type == VALUES_FIXED_PERCENT)
			type = CSS_TOKEN_PERCENTAGE;
		else if (fixed.type == VALUES_FIXED_ANGLE)
			type = CSS_TOKEN_DIMENSION;
		else
			return EINVAL;
	} else if (type == CSS_TOKEN_DIMENSION) {
		if (values_angle(token, &degrees) != 0)
			return EINVAL;
		*value = degrees;
	}
	if (type == CSS_TOKEN_DIMENSION && !hue)
		return EINVAL;
	if (type == CSS_TOKEN_PERCENTAGE) {
		if (hue)
			return EINVAL;
		*value = *value * percent / 100.0;
	} else if (type != CSS_TOKEN_NUMBER && type != CSS_TOKEN_DIMENSION) {
		return EINVAL;
	}
	if (!isfinite(*value))
		*value = 0.0;
	*index += used;
	return 0;
}

/* Holds a component of a space in its range: a hue within a turn, a bounded one between its bounds. */
static double
values_color_hold(
	const struct values_color_layout *layout,
	size_t made,
	double value)
{
	/* A hue turns into one circle. */
	if (layout->hue == (int)made) {
		value = fmod(value, 360.0);
		if (value < 0.0)
			value += 360.0;
		return value;
	}

	/* A bounded component is held (low above high: not bounded). */
	if (layout->low[made] <= layout->high[made]) {
		if (value < layout->low[made])
			value = layout->low[made];
		if (value > layout->high[made])
			value = layout->high[made];
	}
	return value;
}

/*
 * Reads the arguments of a modern color function (after its name, or after
 * color()'s space) up to its closing parenthesis: three components separated
 * by whitespace, and an alpha after a slash, which is alpha when none is
 * written.  bytes counts the components of the space to 255, as a relative
 * rgb() does.  The color keeps the space and the components written in it.
 */
static int
values_modern_arguments(
	const struct css_token *tokens,
	size_t count,
	int space,
	double alpha,
	int bytes,
	struct css_color *color)
{
	struct values_color_layout layout;
	double components[3];
	size_t index;
	size_t made;
	double value;
	unsigned none;
	int missing;
	int error;

	/* What 100% of each component stands for. */
	values_color_layout_of(space, &layout);
	if (bytes) {
		layout.percent[0] = 255.0;
		layout.percent[1] = 255.0;
		layout.percent[2] = 255.0;
	}

	/* The three components and the alpha, the missing ones noted. */
	made = 0;
	none = 0U;
	index = values_skip_space(tokens, count, 0);
	while (index < count && tokens[index].type != CSS_TOKEN_CLOSE_PAREN) {
		if (made == 3) {
			/* The alpha, after a slash. */
			if (tokens[index].type != CSS_TOKEN_DELIM || tokens[index].delim != '/')
				return EINVAL;
			index = values_skip_space(tokens, count, index + 1U);
			if (index >= count || tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				return EINVAL;
			error = values_color_component(tokens, count, &index, 1.0, 0, &value, &missing);
			if (error != 0)
				return error;
			alpha = value < 0.0 ? 0.0 : value > 1.0 ? 1.0 : value;
			if (missing)
				none |= 1U << 3;
			made++;
		} else if (made < 3) {
			error = values_color_component(tokens, count, &index, layout.percent[made], layout.hue == (int)made, &value, &missing);
			if (error != 0)
				return error;
			if (missing)
				none |= 1U << made;
			components[made] = values_color_hold(&layout, made, value);
			made++;
		} else {
			return EINVAL;
		}
		index = values_skip_space(tokens, count, index);
	}
	if (made < 3)
		return EINVAL;

	/* A relative rgb()'s channels become fractions, not held to the gamut. */
	if (bytes) {
		components[0] /= 255.0;
		components[1] /= 255.0;
		components[2] /= 255.0;
	}

	/* The color, with the space and the components in it. */
	values_color_from_space(space, components, alpha, color);
	color->spaced = 1;
	color->space = space;
	color->none = none;
	memcpy(color->own, components, sizeof(color->own));
	return 0;
}

/* Whether a color function's first argument is from (a relative color). */
static int
values_color_relative(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;

	index = values_skip_space(tokens, count, 1);
	return index < count && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "from");
}

/*
 * Whether a function, at the start of the tokens, computes a color from the
 * colors in it: color-mix(), contrast-color() and the relative colors.
 */
static int
values_color_computes(
	const struct css_token *tokens,
	size_t count)
{
	const struct values_color_function *function;
	int relative;

	/* The two that are computed whatever their arguments are. */
	if (css_ident_equal(&tokens[0], "color-mix") || css_ident_equal(&tokens[0], "contrast-color"))
		return 1;

	/* A color function of a space, from another color. */
	function = values_color_function_find(&tokens[0]);
	if (function == NULL || function->kind == VALUES_COLOR_OTHER)
		return 0;
	relative = values_color_relative(tokens, count);
	return relative;
}

/*
 * Reads a relative color's arguments after its origin (and color()'s space)
 * up to its closing parenthesis: each name of the space's channels, and
 * alpha, stands for the origin's value of it, and the arguments are then read
 * as the function's own.  At most VALUES_RELATIVE_TOKENS tokens are read.
 * It is kept out of line: its copy of the tokens makes a frame of several
 * KiB, which each level of a nested relative color must not pay.
 */
#define VALUES_RELATIVE_TOKENS 128
static PORTABLE_NOINLINE int
values_relative_arguments(
	const struct css_token *tokens,
	size_t count,
	const struct values_color_function *function,
	int space,
	const struct css_color *origin,
	struct css_color *color)
{
	struct values_color_layout layout;
	struct css_token copy[VALUES_RELATIVE_TOKENS];
	double values[4];
	size_t index;
	size_t depth;
	int channel;
	int slash;
	int bytes;
	int error;

	/* The origin's channels in the space: rgb() counts them to 255, hsl() and hwb() in percent, a powerless hue is zero. */
	if (count > VALUES_RELATIVE_TOKENS)
		return EINVAL;
	values_color_layout_of(space, &layout);
	memcpy(values, origin->c, sizeof(origin->c));
	css_color_from_srgb(space, values);
	for (channel = 0; channel < 3; channel++) {
		if (!isfinite(values[channel]))
			values[channel] = 0.0;
		if (space == CSS_COLOR_SPACE_SRGB && function->kind == VALUES_COLOR_LEGACY)
			values[channel] *= 255.0;
		else if (channel > 0 && (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB))
			values[channel] *= 100.0;
	}
	values[3] = origin->alpha;

	/* The names become numbers; a comma or a second slash at the top spoils it. */
	depth = 0;
	slash = 0;
	for (index = 0; index < count; index++) {
		copy[index] = tokens[index];
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
			depth--;
		else if (depth == 0 && tokens[index].type == CSS_TOKEN_COMMA)
			return EINVAL;
		else if (depth == 0 && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/')
			slash++;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			continue;
		for (channel = 0; channel < 4; channel++) {
			if (css_ident_equal(&tokens[index], channel < 3 ? layout.names[channel] : "alpha"))
				break;
		}
		if (channel == 4)
			continue;
		memset(&copy[index], 0, sizeof(copy[index]));
		copy[index].type = CSS_TOKEN_NUMBER;
		copy[index].number = values[channel];
	}
	if (slash > 1)
		return EINVAL;

	/* Read as the function's own arguments (rgb()'s channels to 255); without an alpha it is the origin's. */
	bytes = 0;
	if (space == CSS_COLOR_SPACE_SRGB && function->kind == VALUES_COLOR_LEGACY)
		bytes = 1;
	error = values_modern_arguments(copy, count, space, values[3], bytes, color);
	if (error != 0)
		return error;

	/* A relative hsl() and hwb() are written as color(srgb), with only a missing alpha kept. */
	if (space == CSS_COLOR_SPACE_HSL || space == CSS_COLOR_SPACE_HWB) {
		memcpy(color->own, color->c, sizeof(color->own));
		color->space = CSS_COLOR_SPACE_SRGB;
		color->none &= 1U << 3;
	}

	/* Succeeded: the relative color is read. */
	return 0;
}

/* Parses a relative color: the function's name, from, the origin color, and the arguments. */
static int
values_relative_color(
	const struct css_token *tokens,
	size_t count,
	const struct values_color_function *function,
	struct css_color *color)
{
	struct css_color origin;
	size_t index;
	size_t used;
	int space;
	int error;

	/* The origin, one token or one function, which must be known now. */
	index = values_skip_space(tokens, count, 1);
	index = values_skip_space(tokens, count, index + 1U);
	if (index + 1U >= count)
		return EINVAL;
	used = tokens[index].type == CSS_TOKEN_FUNCTION ? values_function_length(tokens + index, count - 1U - index) : 1U;
	error = css_parse_color_value(tokens + index, used, &origin);
	if (error != 0)
		return error;
	if (origin.current)
		return EINVAL;
	index += used;

	/* color() names its space after the origin. */
	space = function->space;
	if (function->kind == VALUES_COLOR_SPACED) {
		index = values_skip_space(tokens, count, index);
		if (index >= count || values_color_space(&tokens[index], &space) != 0)
			return EINVAL;
		index++;
	}
	return values_relative_arguments(tokens + index, count - index, function, space, &origin, color);
}

/*
 * Parses contrast-color(<color>): black or white, whichever is read better on
 * the color (the one of the greater WCAG contrast ratio, white when they tie),
 * opaque.  The color's alpha does not count, and currentcolor stands for no
 * color here (the cascade puts the element's in its place before).
 */
static int
values_contrast_color(
	const struct css_token *tokens,
	size_t count,
	struct css_color *color)
{
	struct css_color of;
	double linear[3];
	double component;
	double luminance;
	double on_white;
	double on_black;
	size_t first;
	int channel;
	int error;

	/* The one color between the name and the closing parenthesis. */
	first = values_skip_space(tokens, count, 1);
	if (first + 1U >= count)
		return EINVAL;
	error = css_parse_color_value(tokens + first, count - 1U - first, &of);
	if (error != 0)
		return error;
	if (of.current)
		return EINVAL;

	/* Its relative luminance, from linear sRGB. */
	for (channel = 0; channel < 3; channel++) {
		component = fmin(fmax(of.c[channel], 0.0), 1.0);
		if (component <= 0.04045)
			linear[channel] = component / 12.92;
		else
			linear[channel] = pow((component + 0.055) / 1.055, 2.4);
	}
	luminance = 0.2126 * linear[0] + 0.7152 * linear[1] + 0.0722 * linear[2];

	/* The one of white and black that stands out more on it. */
	on_white = 1.05 / (luminance + 0.05);
	on_black = (luminance + 0.05) / 0.05;
	component = 0.0;
	if (on_white >= on_black)
		component = 1.0;
	memset(color, 0, sizeof(*color));
	color->c[0] = component;
	color->c[1] = component;
	color->c[2] = component;
	color->alpha = 1.0;

	/* Succeeded: the color to read on it. */
	return 0;
}

/*
 * Parses a color into its channels: every form css_parse_color() reads, and
 * lab(), lch(), oklab(), oklch(), hwb(), color() and the relative colors of
 * them (rgb(from red r g b)), whose origin must not be currentcolor.
 */
static int
css_parse_color_value(
	const struct css_token *tokens,
	size_t count,
	struct css_color *color)
{
	const struct values_color_function *function;
	uint32_t packed;
	size_t index;
	int space;
	int error;

	/* Whitespace around it is not part of it. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* The functions of the spaces, the relative colors and color-mix(). */
	if (count >= 2U && tokens[0].type == CSS_TOKEN_FUNCTION) {
		function = values_color_function_find(&tokens[0]);
		if (function == NULL || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN ||
		    values_function_length(tokens, count) != count)
			return EINVAL;
		if (function->kind != VALUES_COLOR_OTHER && values_color_relative(tokens, count))
			return values_relative_color(tokens, count, function, color);
		if (function->kind == VALUES_COLOR_MODERN) {
			error = values_modern_arguments(tokens + 1, count - 1U, function->space, 1.0, 0, color);

			/* hwb() is written as rgb(). */
			if (function->space == CSS_COLOR_SPACE_HWB)
				color->spaced = 0;
			return error;
		}
		if (function->kind == VALUES_COLOR_SPACED) {
			index = values_skip_space(tokens, count, 1);
			if (index >= count || values_color_space(&tokens[index], &space) != 0)
				return EINVAL;
			return values_modern_arguments(tokens + index + 1U, count - index - 1U, space, 1.0, 0, color);
		}
		if (css_ident_equal(&tokens[0], "color-mix"))
			return values_color_mix_function(tokens, count, color);
		if (css_ident_equal(&tokens[0], "contrast-color"))
			return values_contrast_color(tokens, count, color);
	}

	/* The forms packed as they are read. */
	error = values_legacy_color(tokens, count, &packed);
	if (error != 0)
		return error;
	css_color_unpack(packed, color);
	return 0;
}

/*
 * Parses one color of a color-mix(): rgb(), hsl() and hwb() of the syntax without commas keep the components they are
 * written with (unrounded, a missing one noted), which a color of its own rounds to 8 bits.
 */
static int
values_mix_color(
	const struct css_token *tokens,
	size_t count,
	struct css_color *color)
{
	const struct values_color_function *function;
	int error;

	/* A valid color, as it is read alone. */
	error = css_parse_color_value(tokens, count, color);
	if (error != 0 || tokens[0].type != CSS_TOKEN_FUNCTION || values_color_relative(tokens, count))
		return error;
	function = values_color_function_find(&tokens[0]);
	if (function->kind != VALUES_COLOR_LEGACY && function->space != CSS_COLOR_SPACE_HWB)
		return 0;

	/* Its components; the syntax with commas has none of these. */
	error = values_modern_arguments(tokens + 1, count - 1U, function->space, 1.0, function->space == CSS_COLOR_SPACE_SRGB, color);
	if (error != 0)
		return css_parse_color_value(tokens, count, color);
	return 0;
}

/*
 * Parses a color to 8-bit sRGB (0xAARRGGBB), each channel clipped to its gamut.
 *
 * currentcolor is reported as 0x00000001, a value no real color has with
 * zero alpha, which the cascade replaces with the color property.
 */
int
css_parse_color(
	const struct css_token *tokens,
	size_t count,
	uint32_t *color)
{
	struct css_color value;
	int too_deep;
	int error;

	/* A color whose functions nest too deeply is none. */
	too_deep = css_value_nests_too_deeply(tokens, count);
	if (too_deep)
		return EINVAL;

	/* The color's channels. */
	error = css_parse_color_value(tokens, count, &value);
	if (error != 0)
		return error;
	*color = css_color_pack(&value);
	return 0;
}

/*
 * Makes *out the #rrggbbaa token of a color (0xAARRGGBB) that stands where the
 * token was; its text is taken from the arena.  *out may be *was.  Returns 0
 * or ENOMEM.
 */
int
css_color_hash_token(
	struct wb_arena *arena,
	uint32_t argb,
	const struct css_token *was,
	struct css_token *out)
{
	static const char digits[] = "0123456789abcdef";
	struct css_token hash;
	uint16_t *text;
	uint32_t channels[4];
	int pair;

	/* The eight digits, red first and alpha last. */
	text = wb_arena_alloc(arena, 8U * sizeof(*text));
	if (text == NULL)
		return ENOMEM;
	channels[0] = (argb >> 16) & 0xffU;
	channels[1] = (argb >> 8) & 0xffU;
	channels[2] = argb & 0xffU;
	channels[3] = argb >> 24;
	for (pair = 0; pair < 4; pair++) {
		text[pair * 2] = (uint16_t)digits[channels[pair] >> 4];
		text[pair * 2 + 1] = (uint16_t)digits[channels[pair] & 0xfU];
	}

	/* A token of the same place in the source. */
	memset(&hash, 0, sizeof(hash));
	hash.type = CSS_TOKEN_HASH;
	hash.text = text;
	hash.length = 8U;
	hash.source_start = was->source_start;
	hash.source_end = was->source_end;
	*out = hash;

	/* Succeeded: the token is made. */
	return 0;
}

/*
 * Puts a color (0xAARRGGBB) in the place of each currentcolor inside the color
 * functions of a value that compute with it (color-mix(), contrast-color() and
 * the relative colors, and everything nested in them); currentcolor outside them
 * stays.  *found (which may be NULL) tells whether there was any.  Returns 0 or
 * ENOMEM.
 */
int
css_current_color_tokens(
	struct wb_arena *arena,
	struct css_token *tokens,
	size_t count,
	uint32_t color,
	int *found)
{
	size_t index;
	size_t depth;
	size_t computing;
	int computes;
	int current;
	int type;
	int error;

	/* The color of an element that is itself the marker reads as black. */
	if (color == CSS_CURRENT_COLOR)
		color = 0xff000000U;
	if (found != NULL)
		*found = 0;

	/* computing is the depth of the outermost function that computes with its colors (0: in none). */
	depth = 0;
	computing = 0;
	for (index = 0; index < count; index++) {
		type = tokens[index].type;
		if (type == CSS_TOKEN_FUNCTION || type == CSS_TOKEN_OPEN_PAREN) {
			depth++;
			if (computing == 0 && type == CSS_TOKEN_FUNCTION) {
				computes = values_color_computes(tokens + index, count - index);
				if (computes)
					computing = depth;
			}
			continue;
		}
		if (type == CSS_TOKEN_CLOSE_PAREN) {
			if (depth == computing)
				computing = 0;
			if (depth > 0)
				depth--;
			continue;
		}
		if (computing == 0 || type != CSS_TOKEN_IDENT)
			continue;

		/* currentcolor becomes the color. */
		current = css_ident_equal(&tokens[index], "currentcolor");
		if (!current)
			continue;
		error = css_color_hash_token(arena, color, &tokens[index], &tokens[index]);
		if (error != 0)
			return error;
		if (found != NULL)
			*found = 1;
	}

	/* Succeeded: each one inside is replaced. */
	return 0;
}

/*
 * Looks up a CSS named color in UTF-16 text without ASCII case.
 *
 * Returns 0 and writes the 24-bit sRGB value on match, or ENOENT otherwise.
 */
int
css_named_color_rgb(
	const uint16_t *text,
	size_t length,
	uint32_t *rgb)
{
	size_t index;
	size_t at;
	const char *name;
	uint16_t unit;
	int matched;

	/* Rejects an empty name immediately. */
	if (length == 0)
		return ENOENT;

	/* Compares the candidate against each named color in the CSS table. */
	for (index = 0; values_colors[index].name != NULL; index++) {
		name = values_colors[index].name;
		matched = 1;
		for (at = 0; at < length; at++) {
			if (name[at] == '\0') {
				matched = 0;
				break;
			}
			unit = text[at];
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			if (unit != (uint16_t)(unsigned char)name[at]) {
				matched = 0;
				break;
			}
		}
		if (matched && name[length] == '\0') {
			*rgb = values_colors[index].rgb;
			return 0;
		}
	}

	/* Reports that no CSS named color matched. */
	return ENOENT;
}

/*
 * Parses the value of the filter property into the parse's arena: none, or
 * a list of filter functions (values_filters()).  Returns 0, EINVAL for
 * another value, or ENOMEM.
 */
int
css_parse_filters(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	int error;

	/* The same grammar the property takes. */
	error = values_filters(parse, tokens, count, value);
	if (error != 0)
		return error;

	/* Succeeded: the functions are in the value. */
	return 0;
}

/*
 * Reads one length or percentage, a single token or a math function, into a
 * declared value whose calculation is in the parse's arena.  Returns 0,
 * EINVAL for another value, or ENOMEM.
 */
int
css_parse_length_component(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	int error;

	/* A fresh value. */
	memset(value, 0, sizeof(*value));

	/* A math function is read as the background position's is: a plain number is no length, and it may be negative. */
	if (count > 1U && tokens[0].type == CSS_TOKEN_FUNCTION) {
		error = values_calc(parse, CSS_PROP_BACKGROUND_POSITION_X, tokens, count, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* Anything else is one zero, percentage or dimension. */
	if (count != 1U)
		return EINVAL;
	error = values_length(tokens, 0, value);
	if (error != 0)
		return error;

	/* Succeeded: the length. */
	return 0;
}

/*
 * Reads one angle, a dimension or a math function, in degrees; with percent
 * not NULL a math function of percentages is read too, and *percent is then 1.
 * A NaN is zero and the number is held to a finite range.  Returns 0 or
 * EINVAL for another value.
 */
int
css_parse_angle_component(
	const struct css_token *tokens,
	size_t count,
	float *value,
	int *percent)
{
	struct values_fixed fixed;
	double number;
	int error;

	/* An angle unless the caller takes a percentage and it is one. */
	if (percent != NULL)
		*percent = 0;

	/* The value of the whole calculation or dimension. */
	error = values_fixed_evaluate(tokens, count, &fixed);
	if (error != 0)
		return EINVAL;
	if (fixed.type == VALUES_FIXED_PERCENT && percent != NULL) {
		*percent = 1;
	} else if (fixed.type != VALUES_FIXED_ANGLE) {
		return EINVAL;
	}

	/* No NaN or infinity is computed with. */
	number = fixed.value;
	if (isnan(number))
		number = 0.0;
	if (number > VALUES_ANGLE_MAX)
		number = VALUES_ANGLE_MAX;
	if (number < -VALUES_ANGLE_MAX)
		number = -VALUES_ANGLE_MAX;

	/* Succeeded: the degrees or the percent. */
	*value = (float)number;
	return 0;
}

/* Appends ASCII text to a unit buffer. */
static int
filter_append(
	struct wb_units *out,
	const char *text,
	size_t length)
{
	uint16_t unit;
	size_t index;
	int error;

	for (index = 0; index < length; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		error = wb_units_append(out, &unit, 1U);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Appends the source text of tokens (from the first's start to the last's end) to a unit buffer. */
static int
shadow_append_source(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *first,
	const struct css_token *last)
{
	return wb_units_append(out, units + first->source_start, last->source_end - first->source_start);
}

/*
 * Appends a dimension's number written shortest (six significant digits, a dot for the decimal point) and its unit
 * in lower case.
 */
static int
shadow_append_dimension(
	struct wb_units *out,
	const struct css_token *token)
{
	char text[64];
	double number;
	size_t index;
	uint16_t unit;
	int written;
	int error;

	number = token->number;
	if (number == 0.0)
		number = 0.0;
	written = snprintf(text, sizeof(text), "%.6g", number);
	if (written < 0 || (size_t)written >= sizeof(text))
		return EINVAL;
	error = 0;
	for (index = 0; index < (size_t)written && error == 0; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		if (!((unit >= '0' && unit <= '9') || unit == 'e' || unit == '+' || unit == '-'))
			unit = '.';
		error = wb_units_append(out, &unit, 1U);
	}
	for (index = 0; index < token->length && error == 0; index++) {
		unit = token->text[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		error = wb_units_append(out, &unit, 1U);
	}
	return error;
}

/* Appends a filter argument, simplifying constant calc() expressions to calc(<value>). */
static int
filter_append_arg(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count)
{
	struct values_fixed fixed;
	char buf[64];
	const char *suffix;
	double val;

	if (count > 1U && tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "calc") &&
	    values_fixed_calc(tokens, count, &fixed) == 0) {
		suffix = "";
		if (fixed.type == VALUES_FIXED_LENGTH)
			suffix = "px";
		else if (fixed.type == VALUES_FIXED_PERCENT)
			suffix = "%";
		else if (fixed.type == VALUES_FIXED_ANGLE)
			suffix = "deg";
		else if (fixed.type != VALUES_FIXED_NUMBER)
			return shadow_append_source(out, units, &tokens[0], &tokens[count - 1U]);
		val = fixed.value == 0.0 ? 0.0 : fixed.value;
		snprintf(buf, sizeof(buf), "calc(%g%s)", val, suffix);
		return filter_append(out, buf, strlen(buf));
	}
	return shadow_append_source(out, units, &tokens[0], &tokens[count - 1U]);
}

/*
 * Writes a multi-keyword contain value in its canonical order
 * ([size | inline-size] layout style paint).  Single keywords, none, strict,
 * content, and invalid values are left untouched (handled = 0).
 */
int
css_contain_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units units;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t words_seen;
	unsigned bits;
	int first;
	int error;

	*handled = 0;
	if (!vm_string_equal_ascii(name, "contain"))
		return 0;

	/* Tokenizes the contain value to inspect its keywords. */
	wb_units_init(&units);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;
	if (count == 0U)
		goto done;

	/* Collects the combination keywords and rejects single, invalid, or duplicate forms. */
	words_seen = 0U;
	bits = 0U;
	for (index = 0U; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			goto done;
		if (css_ident_equal(&tokens[index], "size")) {
			if ((bits & (1U | 16U)) != 0U)
				goto done;
			bits |= 1U;
		} else if (css_ident_equal(&tokens[index], "inline-size")) {
			if ((bits & (1U | 16U)) != 0U)
				goto done;
			bits |= 16U;
		} else if (css_ident_equal(&tokens[index], "layout")) {
			if ((bits & 2U) != 0U)
				goto done;
			bits |= 2U;
		} else if (css_ident_equal(&tokens[index], "paint")) {
			if ((bits & 4U) != 0U)
				goto done;
			bits |= 4U;
		} else if (css_ident_equal(&tokens[index], "style")) {
			if ((bits & 8U) != 0U)
				goto done;
			bits |= 8U;
		} else {
			goto done;
		}
		words_seen++;
	}
	if (words_seen <= 1U)
		goto done;

	/* Emits the keywords in canonical order without collapsing to content or strict. */
	first = 1;
	if ((bits & 1U) != 0U) {
		error = filter_append(out, "size", 4U);
		first = 0;
	} else if ((bits & 16U) != 0U) {
		error = filter_append(out, "inline-size", 11U);
		first = 0;
	}
	if (error == 0 && (bits & 2U) != 0U) {
		if (!first)
			error = filter_append(out, " ", 1U);
		if (error == 0)
			error = filter_append(out, "layout", 6U);
		first = 0;
	}
	if (error == 0 && (bits & 8U) != 0U) {
		if (!first)
			error = filter_append(out, " ", 1U);
		if (error == 0)
			error = filter_append(out, "style", 5U);
		first = 0;
	}
	if (error == 0 && (bits & 4U) != 0U) {
		if (!first)
			error = filter_append(out, " ", 1U);
		if (error == 0)
			error = filter_append(out, "paint", 5U);
	}
	if (error == 0)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error;
}

/*
 * Writes a filter list in the canonical form the specified value serializes to: a bare zero gets its unit (blur's
 * length, hue-rotate's angle, a drop-shadow's lengths), a drop-shadow's color comes first (a hex color as rgb() or
 * rgba(), an identifier unescaped), and the amount of grayscale(), invert(), opacity() and sepia() is limited to one
 * (100%).  The other functions and anything that is not a function are kept as written.
 */
int
css_filter_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units units;
	struct wb_units lengths;
	struct css_token *tokens;
	const struct css_token *token;
	const struct css_token *arg;
	const struct css_token *color_first;
	const struct css_token *color_last;
	char color_text[64];
	uint32_t rgba;
	size_t count;
	size_t index;
	size_t used;
	size_t arg_start;
	size_t arg_end;
	size_t arg_index;
	size_t sub_used;
	int colors;
	int is_length;
	int first;
	int error;

	*handled = 0;
	if (!vm_string_equal_ascii(name, "backdrop-filter") && !vm_string_equal_ascii(name, "-webkit-backdrop-filter") &&
	    !vm_string_equal_ascii(name, "filter") && !vm_string_equal_ascii(name, "-webkit-filter"))
		return 0;

	/* Tokenizes the filter value with the CSS tokenizer so escapes and functions are handled uniformly. */
	wb_units_init(&units);
	wb_units_init(&lengths);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;
	if (count == 0U)
		goto done;

	/* Canonicalizes each filter function or standalone token in order. */
	first = 1;
	index = 0;
	while (index < count && error == 0) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (!first)
			error = filter_append(out, " ", 1U);
		first = 0;
		if (error != 0)
			break;
		token = &tokens[index];
		if (token->type != CSS_TOKEN_FUNCTION) {
			error = shadow_append_source(out, units.data, token, token);
			index++;
			continue;
		}
		used = values_function_length(token, count - index);
		if (used < 2U || tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN) {
			error = shadow_append_source(out, units.data, token, &tokens[count - 1U]);
			break;
		}

		/* Trims whitespace around the function's argument tokens. */
		arg_start = index + 1U;
		arg_end = index + used - 1U;
		while (arg_start < arg_end && tokens[arg_start].type == CSS_TOKEN_WHITESPACE)
			arg_start++;
		while (arg_end > arg_start && tokens[arg_end - 1U].type == CSS_TOKEN_WHITESPACE)
			arg_end--;

		/* Writes the function name and opening parenthesis. */
		error = wb_units_append(out, token->text, token->length);
		if (error == 0)
			error = filter_append(out, "(", 1U);
		if (error != 0)
			break;

		/* Formats the arguments according to the filter function. */
		if (css_ident_equal(token, "blur") && arg_end == arg_start + 1U &&
		    tokens[arg_start].type == CSS_TOKEN_NUMBER && tokens[arg_start].number == 0.0) {
			error = filter_append(out, "0px", 3U);
		} else if (css_ident_equal(token, "hue-rotate") && arg_end == arg_start + 1U &&
		    tokens[arg_start].type == CSS_TOKEN_NUMBER && tokens[arg_start].number == 0.0) {
			error = filter_append(out, "0deg", 4U);
		} else if (css_ident_equal(token, "grayscale") || css_ident_equal(token, "invert") ||
		    css_ident_equal(token, "opacity") || css_ident_equal(token, "sepia")) {
			if (arg_end == arg_start + 1U && tokens[arg_start].type == CSS_TOKEN_PERCENTAGE &&
			    tokens[arg_start].number > 100.0)
				error = filter_append(out, "100%", 4U);
			else if (arg_end == arg_start + 1U && tokens[arg_start].type == CSS_TOKEN_NUMBER &&
			    tokens[arg_start].number > 1.0)
				error = filter_append(out, "1", 1U);
			else if (arg_start < arg_end)
				error = filter_append_arg(out, units.data, &tokens[arg_start], arg_end - arg_start);
		} else if (css_ident_equal(token, "drop-shadow")) {
			/* Reorders drop-shadow arguments with the color first and lengths after. */
			lengths.length = 0;
			colors = 0;
			color_first = NULL;
			color_last = NULL;
			for (arg_index = arg_start; arg_index < arg_end && error == 0; ) {
				arg = &tokens[arg_index];
				if (arg->type == CSS_TOKEN_WHITESPACE) {
					arg_index++;
					continue;
				}
				sub_used = 1U;
				is_length = 0;
				if ((arg->type == CSS_TOKEN_NUMBER && arg->number == 0.0) ||
				    arg->type == CSS_TOKEN_DIMENSION) {
					is_length = 1;
				} else if (arg->type == CSS_TOKEN_FUNCTION) {
					sub_used = values_function_length(arg, arg_end - arg_index);
					if (sub_used == 0U)
						sub_used = arg_end - arg_index;
					is_length = css_ident_equal(arg, "calc") || css_ident_equal(arg, "min") ||
					    css_ident_equal(arg, "max") || css_ident_equal(arg, "clamp");
				}
				if (is_length) {
					if (lengths.length != 0U)
						error = filter_append(&lengths, " ", 1U);
					if (error == 0 && arg->type == CSS_TOKEN_NUMBER)
						error = filter_append(&lengths, "0px", 3U);
					else if (error == 0 && arg->type == CSS_TOKEN_DIMENSION)
						error = shadow_append_dimension(&lengths, arg);
					else if (error == 0)
						error = filter_append_arg(&lengths, units.data, arg, sub_used);
				} else if (colors == 0) {
					color_first = arg;
					color_last = arg + sub_used - 1U;
					colors = 1;
				}
				arg_index += sub_used;
			}
			if (error == 0 && colors != 0) {
				if (color_first == color_last && color_first->type == CSS_TOKEN_HASH &&
				    css_parse_color(color_first, 1U, &rgba) == 0) {
					values_color_text(rgba, color_text, sizeof(color_text));
					error = filter_append(out, color_text, strlen(color_text));
				} else if (color_first == color_last && color_first->type == CSS_TOKEN_IDENT) {
					error = wb_units_append(out, color_first->text, color_first->length);
				} else {
					error = shadow_append_source(out, units.data, color_first, color_last);
				}
				if (error == 0 && lengths.length != 0U)
					error = filter_append(out, " ", 1U);
			}
			if (error == 0 && lengths.length != 0U)
				error = wb_units_append(out, lengths.data, lengths.length);
		} else if (arg_start < arg_end) {
			error = filter_append_arg(out, units.data, &tokens[arg_start], arg_end - arg_start);
		}
		if (error == 0)
			error = filter_append(out, ")", 1U);
		index += used;
	}
	if (error == 0)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&lengths);
	wb_units_release(&units);
	return error;
}

/*
 * Writes a text-shadow or box-shadow list in the canonical form its specified value serializes to: each shadow's
 * color first (a hex color as rgb() or rgba(), another as written), then its lengths, a bare zero as 0px and a
 * dimension's number written shortest (a math function as written), and a box shadow's inset last.  A value it does
 * not know (none, a CSS-wide keyword, var(), anything but a color, two or three lengths (four in a box shadow) and one
 * inset at most in a shadow) is not handled, and the caller keeps it as written.
 */
int
css_shadow_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units units;
	struct wb_units lengths;
	struct css_token *tokens;
	const struct css_token *color_first;
	const struct css_token *color_last;
	const struct css_token *token;
	char color_text[64];
	uint32_t rgba;
	size_t count;
	size_t index;
	size_t used;
	int colors;
	int insets;
	int length_count;
	int length_max;
	int is_length;
	int box;
	int first;
	int known;
	int error;

	*handled = 0;
	box = vm_string_equal_ascii(name, "box-shadow");
	if (!box && !vm_string_equal_ascii(name, "text-shadow"))
		return 0;
	length_max = box ? 4 : 3;

	/* The value's tokens. */
	wb_units_init(&units);
	wb_units_init(&lengths);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* Each shadow, up to a comma: its color and its lengths. */
	known = 1;
	first = 1;
	index = 0;
	while (known && error == 0 && index <= count) {
		colors = 0;
		insets = 0;
		length_count = 0;
		color_first = NULL;
		color_last = NULL;
		lengths.length = 0;
		while (known && error == 0 && index < count && tokens[index].type != CSS_TOKEN_COMMA) {
			token = &tokens[index];
			used = 1;
			if (token->type == CSS_TOKEN_WHITESPACE) {
				index++;
				continue;
			}
			/* A box shadow's inset, which goes last. */
			if (box && token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "inset")) {
				insets++;
				index++;
				continue;
			}
			/* A length (zero, a dimension, a math function), else the color (a word, hash, function). */
			is_length = 0;
			if ((token->type == CSS_TOKEN_NUMBER && token->number == 0.0) ||
			    token->type == CSS_TOKEN_DIMENSION) {
				is_length = 1;
			} else if (token->type == CSS_TOKEN_FUNCTION) {
				used = values_function_length(token, count - index);
				if (used == 0 || css_ident_equal(token, "var") || css_ident_equal(token, "env") ||
				    css_ident_equal(token, "attr") || css_ident_equal(token, "if"))
					known = 0;
				is_length = css_ident_equal(token, "calc") || css_ident_equal(token, "min") ||
				    css_ident_equal(token, "max") || css_ident_equal(token, "clamp");
			} else if (token->type != CSS_TOKEN_IDENT && token->type != CSS_TOKEN_HASH) {
				known = 0;
			}
			if (!known)
				break;
			if (!is_length) {
				colors++;
				color_first = token;
				color_last = token + used - 1U;
				index += used;
				continue;
			}

			/* The lengths, spaced: zero as 0px, a dimension shortest, a math function as written. */
			if (length_count != 0)
				error = filter_append(&lengths, " ", 1U);
			if (error == 0 && token->type == CSS_TOKEN_NUMBER)
				error = filter_append(&lengths, "0px", 3U);
			else if (error == 0 && token->type == CSS_TOKEN_DIMENSION)
				error = shadow_append_dimension(&lengths, token);
			else if (error == 0)
				error = shadow_append_source(&lengths, units.data, token, token + used - 1U);
			length_count++;
			index += used;
		}
		if (error != 0 || !known)
			break;

		/* A shadow of a color at most, two lengths or more and an inset at most: the color first, the inset last. */
		if (colors > 1 || insets > 1 || length_count < 2 || length_count > length_max) {
			known = 0;
			break;
		}
		if (!first)
			error = filter_append(out, ", ", 2U);
		first = 0;
		if (error == 0 && colors != 0) {
			/* A hex color as rgb() or rgba(), another color as written. */
			if (color_first == color_last && color_first->type == CSS_TOKEN_HASH &&
			    css_parse_color(color_first, 1U, &rgba) == 0) {
				values_color_text(rgba, color_text, sizeof(color_text));
				error = filter_append(out, color_text, strlen(color_text));
			} else {
				error = shadow_append_source(out, units.data, color_first, color_last);
			}
			if (error == 0)
				error = filter_append(out, " ", 1U);
		}
		if (error == 0)
			error = wb_units_append(out, lengths.data, lengths.length);
		if (error == 0 && insets != 0)
			error = filter_append(out, " inset", 6U);

		/* Past the comma. */
		index++;
	}
	if (error == 0 && known)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&lengths);
	wb_units_release(&units);
	return error;
}

/* The most bytes of one component of a basic shape, and the most components of one function's arguments. */
#define SHAPE_TEXT 128U
#define SHAPE_ITEMS 24U

/* What a component of a shape's arguments is. */
enum {
	SHAPE_VALUE,
	SHAPE_HORIZONTAL,
	SHAPE_VERTICAL,
	SHAPE_CENTER,
	SHAPE_RADIUS,
	SHAPE_AT,
	SHAPE_ROUND,
	SHAPE_SLASH,
	SHAPE_AUTO,
	SHAPE_WORD
};

/* One component of a shape's arguments, written in its canonical form. */
struct shape_item {
	char text[SHAPE_TEXT];
	int kind;
	int zero;
};

/* Writes a number shortest (six significant digits, a dot for the decimal point); returns its length, or 0. */
static size_t
shape_number(
	char *text,
	size_t size,
	double number)
{
	size_t index;
	int written;

	if (!isfinite(number))
		return 0;
	if (number == 0.0)
		number = 0.0;
	written = snprintf(text, size, "%.6g", number);
	if (written <= 0 || (size_t)written >= size)
		return 0;
	for (index = 0; index < (size_t)written; index++) {
		if (!((text[index] >= '0' && text[index] <= '9') || text[index] == 'e' || text[index] == '+' ||
		    text[index] == '-'))
			text[index] = '.';
	}
	return (size_t)written;
}

/* Appends ASCII text to a unit buffer. */
static int
shape_put(
	struct wb_units *out,
	const char *text)
{
	return filter_append(out, text, strlen(text));
}

/*
 * Reads the component at an index of a shape's arguments: zero as 0px, a dimension or percentage shortest with its unit
 * in lower case, a math function as written, a keyword in lower case.  Returns 0 for any other component, which the
 * caller keeps as written.
 */
static int
shape_read_item(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t end,
	size_t index,
	struct shape_item *item,
	size_t *used)
{
	const struct css_token *token;
	size_t length;
	size_t at;
	uint16_t unit;

	token = &tokens[index];
	item->kind = SHAPE_VALUE;
	item->zero = 0;
	item->text[0] = '\0';
	*used = 1;
	switch (token->type) {
	case CSS_TOKEN_NUMBER:
		if (token->number != 0.0)
			return 0;
		memcpy(item->text, "0px", 4U);
		item->zero = 1;
		return 1;
	case CSS_TOKEN_PERCENTAGE:
	case CSS_TOKEN_DIMENSION:
		length = shape_number(item->text, sizeof(item->text), token->number);
		if (length == 0)
			return 0;
		item->zero = token->number == 0.0;
		if (token->type == CSS_TOKEN_PERCENTAGE) {
			if (length + 2U > sizeof(item->text))
				return 0;
			item->text[length] = '%';
			item->text[length + 1U] = '\0';
			return 1;
		}
		for (at = 0; at < token->length; at++) {
			unit = token->text[at];
			if (unit >= 0x80U || length + 2U > sizeof(item->text))
				return 0;
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			item->text[length++] = (char)unit;
		}
		item->text[length] = '\0';
		return 1;
	case CSS_TOKEN_IDENT:
		if (token->length + 1U > sizeof(item->text))
			return 0;
		for (at = 0; at < token->length; at++) {
			unit = token->text[at];
			if (unit >= 0x80U)
				return 0;
			if (unit >= 'A' && unit <= 'Z')
				unit = (uint16_t)(unit - 'A' + 'a');
			item->text[at] = (char)unit;
		}
		item->text[token->length] = '\0';
		if (strcmp(item->text, "left") == 0 || strcmp(item->text, "right") == 0)
			item->kind = SHAPE_HORIZONTAL;
		else if (strcmp(item->text, "top") == 0 || strcmp(item->text, "bottom") == 0)
			item->kind = SHAPE_VERTICAL;
		else if (strcmp(item->text, "center") == 0)
			item->kind = SHAPE_CENTER;
		else if (strcmp(item->text, "closest-side") == 0 || strcmp(item->text, "farthest-side") == 0)
			item->kind = SHAPE_RADIUS;
		else if (strcmp(item->text, "at") == 0)
			item->kind = SHAPE_AT;
		else if (strcmp(item->text, "round") == 0)
			item->kind = SHAPE_ROUND;
		else if (strcmp(item->text, "auto") == 0)
			item->kind = SHAPE_AUTO;
		else
			return 0;
		return 1;
	case CSS_TOKEN_FUNCTION:
		if (!css_ident_equal(token, "calc") && !css_ident_equal(token, "min") &&
		    !css_ident_equal(token, "max") && !css_ident_equal(token, "clamp"))
			return 0;
		*used = values_function_length(token, end - index);
		if (tokens[index + *used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return 0;
		length = tokens[index + *used - 1U].source_end - token->source_start;
		if (length + 1U > sizeof(item->text))
			return 0;
		for (at = 0; at < length; at++) {
			unit = units[token->source_start + at];
			if (unit >= 0x80U)
				return 0;
			item->text[at] = (char)unit;
		}
		item->text[length] = '\0';
		return 1;
	default:
		return 0;
	}
}

/*
 * Reads the components between two token indexes (a slash too, when it is allowed).  Returns 0 when a component is not
 * one it knows or there are too many.
 */
static int
shape_collect(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	int allow_slash,
	struct shape_item *items,
	size_t *count)
{
	size_t index;
	size_t used;

	*count = 0;
	index = begin;
	while (index < end) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (*count >= SHAPE_ITEMS)
			return 0;
		if (allow_slash && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			memcpy(items[*count].text, "/", 2U);
			items[*count].kind = SHAPE_SLASH;
			items[*count].zero = 0;
			used = 1;
		} else if (!shape_read_item(units, tokens, end, index, &items[*count], &used)) {
			return 0;
		}
		(*count)++;
		index += used;
	}
	return 1;
}

/* Fills the four sides from one to four values, as margin does. */
static void
shape_expand(
	const struct shape_item *items,
	size_t count,
	const struct shape_item *sides[4])
{
	static const unsigned char pick[4][4] = {
		{0, 0, 0, 0},
		{0, 1, 0, 1},
		{0, 1, 2, 1},
		{0, 1, 2, 3},
	};
	size_t index;

	for (index = 0; index < 4U; index++)
		sides[index] = &items[pick[count - 1U][index]];
}

/* Writes four values as few as say them: the left as the right drops, then the bottom as the top, then the right. */
static int
shape_write_sides(
	struct wb_units *out,
	const struct shape_item *const sides[4])
{
	size_t count;
	size_t index;
	int error;

	count = 4;
	if (strcmp(sides[3]->text, sides[1]->text) == 0) {
		count = 3;
		if (strcmp(sides[2]->text, sides[0]->text) == 0) {
			count = 2;
			if (strcmp(sides[1]->text, sides[0]->text) == 0)
				count = 1;
		}
	}
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (index != 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, sides[index]->text);
	}
	return error;
}

/* Writes the position of a circle or an ellipse: the horizontal part first, the vertical part last, both always given. */
static int
shape_write_position(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int *known)
{
	const struct shape_item *first;
	const struct shape_item *second;
	int error;

	if (count == 1U) {
		/* One value or horizontal keyword is the horizontal part, a vertical keyword the vertical part. */
		if (items[0].kind == SHAPE_CENTER)
			return shape_put(out, "center center");
		if (items[0].kind == SHAPE_VERTICAL) {
			error = shape_put(out, "center ");
			if (error == 0)
				error = shape_put(out, items[0].text);
			return error;
		}
		if (items[0].kind != SHAPE_VALUE && items[0].kind != SHAPE_HORIZONTAL) {
			*known = 0;
			return 0;
		}
		error = shape_put(out, items[0].text);
		if (error == 0)
			error = shape_put(out, " center");
		return error;
	}
	if (count == 2U) {
		first = &items[0];
		second = &items[1];
		if (first->kind == SHAPE_VERTICAL || second->kind == SHAPE_HORIZONTAL) {
			/* A value beside a keyword that must move is read differently by the engine: keep as written. */
			if (first->kind == SHAPE_VALUE || second->kind == SHAPE_VALUE) {
				*known = 0;
				return 0;
			}
			first = &items[1];
			second = &items[0];
		}
		error = shape_put(out, first->text);
		if (error == 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, second->text);
		return error;
	}
	if (count == 4U) {
		/* Two keywords, each with an offset: the horizontal pair first. */
		if ((items[0].kind != SHAPE_HORIZONTAL && items[0].kind != SHAPE_VERTICAL) ||
		    items[1].kind != SHAPE_VALUE ||
		    (items[2].kind != SHAPE_HORIZONTAL && items[2].kind != SHAPE_VERTICAL) ||
		    items[3].kind != SHAPE_VALUE) {
			*known = 0;
			return 0;
		}
		first = &items[0];
		second = &items[2];
		if (items[0].kind == SHAPE_VERTICAL) {
			first = &items[2];
			second = &items[0];
		}
		error = shape_put(out, first->text);
		if (error == 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, first[1].text);
		if (error == 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, second->text);
		if (error == 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, second[1].text);
		return error;
	}
	*known = 0;
	return 0;
}

/*
 * Writes circle() or ellipse() from the components of its arguments: the radii (closest-side, the default, left out; an
 * ellipse's two only when they are not both closest-side), then "at" and the position.
 */
static int
shape_write_radial(
	struct wb_units *out,
	int ellipse,
	const struct shape_item *items,
	size_t count,
	int *known)
{
	size_t at;
	size_t index;
	int radii;
	int error;

	/* The radii are before "at", the position after it. */
	at = count;
	for (index = 0; index < count; index++) {
		if (items[index].kind == SHAPE_AT) {
			at = index;
			break;
		}
	}
	for (index = 0; index < at; index++) {
		if (items[index].kind != SHAPE_VALUE && items[index].kind != SHAPE_RADIUS) {
			*known = 0;
			return 0;
		}
	}
	if ((!ellipse && at > 1U) || (ellipse && at != 0 && at != 2U) || (at < count && at + 1U >= count)) {
		*known = 0;
		return 0;
	}
	error = shape_put(out, ellipse ? "ellipse(" : "circle(");
	radii = 0;
	if (error == 0 && !ellipse && at == 1U && strcmp(items[0].text, "closest-side") != 0) {
		error = shape_put(out, items[0].text);
		radii = 1;
	} else if (error == 0 && ellipse && at == 2U &&
	    (strcmp(items[0].text, "closest-side") != 0 || strcmp(items[1].text, "closest-side") != 0)) {
		error = shape_put(out, items[0].text);
		if (error == 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, items[1].text);
		radii = 1;
	}
	if (error == 0 && at < count) {
		if (radii)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, "at ");
		if (error == 0)
			error = shape_write_position(out, items + at + 1U, count - at - 1U, known);
	}
	if (error == 0)
		error = shape_put(out, ")");
	return error;
}

/*
 * Writes inset() from the components of its arguments: the four offsets as few as say them, then "round" with the
 * horizontal radii and, when they differ, " / " and the vertical radii (left out when every radius is zero).
 */
static int
shape_write_inset(
	struct wb_units *out,
	int mode,
	const struct shape_item *items,
	size_t count,
	int *known)
{
	const struct shape_item *offsets[4];
	const struct shape_item *across[4];
	const struct shape_item *down[4];
	size_t round;
	size_t slash;
	size_t index;
	size_t across_count;
	size_t down_count;
	int zero;
	int different;
	int error;

	round = count;
	for (index = 0; index < count; index++) {
		if (items[index].kind == SHAPE_ROUND) {
			round = index;
			break;
		}
	}
	if (mode == 0 ? (round < 1U || round > 4U) : (round != 4U)) {
		*known = 0;
		return 0;
	}
	for (index = 0; index < round; index++) {
		if (items[index].kind != SHAPE_VALUE && (mode != 2 || items[index].kind != SHAPE_AUTO)) {
			*known = 0;
			return 0;
		}
	}
	error = shape_put(out, mode == 1 ? "xywh(" : mode == 2 ? "rect(" : "inset(");
	if (error == 0) {
		if (mode == 0) {
			shape_expand(items, round, offsets);
			error = shape_write_sides(out, offsets);
		} else {
			for (index = 0; error == 0 && index < 4U; index++) {
				if (index > 0U)
					error = shape_put(out, " ");
				if (error == 0)
					error = shape_put(out, items[index].text);
			}
		}
	}
	if (error != 0 || round == count) {
		if (error == 0)
			error = shape_put(out, ")");
		return error;
	}

	/* The radii: the horizontal ones, and after a slash the vertical ones (else the same). */
	slash = count;
	for (index = round + 1U; index < count; index++) {
		if (items[index].kind == SHAPE_SLASH) {
			slash = index;
			break;
		}
		if (items[index].kind != SHAPE_VALUE) {
			*known = 0;
			return 0;
		}
	}
	across_count = slash - round - 1U;
	if (across_count < 1U || across_count > 4U) {
		*known = 0;
		return 0;
	}
	shape_expand(items + round + 1U, across_count, across);
	if (slash < count) {
		down_count = count - slash - 1U;
		if (down_count < 1U || down_count > 4U) {
			*known = 0;
			return 0;
		}
		for (index = slash + 1U; index < count; index++) {
			if (items[index].kind != SHAPE_VALUE) {
				*known = 0;
				return 0;
			}
		}
		shape_expand(items + slash + 1U, down_count, down);
	} else {
		for (index = 0; index < 4U; index++)
			down[index] = across[index];
	}
	zero = 1;
	different = 0;
	for (index = 0; index < 4U; index++) {
		if (!across[index]->zero || !down[index]->zero)
			zero = 0;
		if (strcmp(across[index]->text, down[index]->text) != 0)
			different = 1;
	}
	if (!zero) {
		error = shape_put(out, " round ");
		if (error == 0)
			error = shape_write_sides(out, across);
		if (error == 0 && different) {
			error = shape_put(out, " / ");
			if (error == 0)
				error = shape_write_sides(out, down);
		}
	}
	if (error == 0)
		error = shape_put(out, ")");
	return error;
}

/* Writes polygon() from the tokens of its arguments: the fill rule (nonzero, the default, left out), optional round <length> (0px left out), then the points. */
static int
shape_write_polygon(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	int *known)
{
	struct shape_item pair[2];
	struct shape_item round_item;
	size_t index;
	size_t used;
	size_t items;
	size_t probe;
	int points;
	int evenodd;
	int has_rule;
	int has_round;
	int round_nonzero;
	int error;

	error = shape_put(out, "polygon(");
	if (error != 0)
		return error;

	/* Optional header before the first comma: [ <fill-rule> || round <length> ]. */
	index = begin;
	while (index < end && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	evenodd = 0;
	has_rule = 0;
	has_round = 0;
	round_nonzero = 0;
	memset(&round_item, 0, sizeof(round_item));
	probe = index;
	while (probe < end && tokens[probe].type != CSS_TOKEN_COMMA) {
		if (tokens[probe].type == CSS_TOKEN_WHITESPACE) {
			probe++;
			continue;
		}
		if (tokens[probe].type == CSS_TOKEN_IDENT &&
		    (css_ident_equal(&tokens[probe], "evenodd") || css_ident_equal(&tokens[probe], "nonzero"))) {
			if (has_rule) {
				*known = 0;
				return 0;
			}
			evenodd = css_ident_equal(&tokens[probe], "evenodd");
			has_rule = 1;
			probe++;
			continue;
		}
		if (tokens[probe].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[probe], "round")) {
			if (has_round) {
				*known = 0;
				return 0;
			}
			probe++;
			while (probe < end && tokens[probe].type == CSS_TOKEN_WHITESPACE)
				probe++;
			if (probe >= end || !shape_read_item(units, tokens, end, probe, &round_item, &used) ||
			    round_item.kind != SHAPE_VALUE) {
				*known = 0;
				return 0;
			}
			has_round = 1;
			round_nonzero = strcmp(round_item.text, "0px") != 0 && strcmp(round_item.text, "0") != 0;
			probe += used;
			continue;
		}
		break;
	}
	if (has_rule || has_round) {
		while (probe < end && tokens[probe].type == CSS_TOKEN_WHITESPACE)
			probe++;
		if (probe >= end || tokens[probe].type != CSS_TOKEN_COMMA) {
			*known = 0;
			return 0;
		}
		if (evenodd)
			error = shape_put(out, "evenodd");
		if (error == 0 && has_round && round_nonzero) {
			if (evenodd)
				error = shape_put(out, " ");
			if (error == 0)
				error = shape_put(out, "round ");
			if (error == 0)
				error = shape_put(out, round_item.text);
		}
		if (error == 0 && (evenodd || (has_round && round_nonzero)))
			error = shape_put(out, ", ");
		index = probe + 1U;
	}

	/* Each point is two values, the points are separated by commas. */
	points = 0;
	items = 0;
	while (error == 0 && *known && index <= end) {
		if (index == end || tokens[index].type == CSS_TOKEN_COMMA) {
			if (items != 2U) {
				*known = 0;
				break;
			}
			if (points != 0)
				error = shape_put(out, ", ");
			if (error == 0)
				error = shape_put(out, pair[0].text);
			if (error == 0)
				error = shape_put(out, " ");
			if (error == 0)
				error = shape_put(out, pair[1].text);
			points++;
			items = 0;
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (items >= 2U || !shape_read_item(units, tokens, end, index, &pair[items], &used) ||
		    pair[items].kind != SHAPE_VALUE) {
			*known = 0;
			break;
		}
		items++;
		index += used;
	}
	if (error == 0 && *known && points == 0)
		*known = 0;
	if (error == 0 && *known)
		error = shape_put(out, ")");
	return error;
}

/* The words of shape() that are neither lengths nor the keywords of a position. */
static const char *const shape_words[] = {
	"from", "to", "by", "with", "move", "line", "hline", "vline", "curve", "smooth", "arc", "close", "of", "cw", "ccw", "large",
	"small", "rotate", "start", "end", "origin", "x-start", "x-end", "y-start", "y-end", "nonzero", "evenodd",
};

/* Tells whether a component is the word a name gives. */
static int
shape_is_word(
	const struct shape_item *item,
	const char *word)
{
	return item->kind == SHAPE_WORD && strcmp(item->text, word) == 0;
}

/*
 * Reads the components of shape()'s arguments between two token indexes as shape_collect does (a slash too), and the words of
 * the commands as well.  Returns 0 when a component is not one it knows or there are too many.
 */
static int
shape_collect_words(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	struct shape_item *items,
	size_t *count)
{
	size_t index;
	size_t used;
	size_t word;

	*count = 0;
	index = begin;
	while (index < end) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (*count >= SHAPE_ITEMS)
			return 0;
		if (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			memcpy(items[*count].text, "/", 2U);
			items[*count].kind = SHAPE_SLASH;
			items[*count].zero = 0;
			used = 1;
		} else if (!shape_read_item(units, tokens, end, index, &items[*count], &used)) {
			/* An identifier that is none of the position's keywords may be a word of a command (its text is in lower case). */
			if (tokens[index].type != CSS_TOKEN_IDENT)
				return 0;
			for (word = 0; word < sizeof(shape_words) / sizeof(shape_words[0]); word++) {
				if (strcmp(items[*count].text, shape_words[word]) == 0)
					break;
			}
			if (word == sizeof(shape_words) / sizeof(shape_words[0]))
				return 0;
			items[*count].kind = SHAPE_WORD;
		}
		(*count)++;
		index += used;
	}
	return 1;
}

/* Writes the end point or a control point of a command: after "to" a position, after "by" two lengths. */
static int
shape_write_endpoint(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int by,
	int *known)
{
	int error;

	if (!by)
		return shape_write_position(out, items, count, known);
	if (count != 2U || items[0].kind != SHAPE_VALUE || items[1].kind != SHAPE_VALUE) {
		*known = 0;
		return 0;
	}
	error = shape_put(out, items[0].text);
	if (error == 0)
		error = shape_put(out, " ");
	if (error == 0)
		error = shape_put(out, items[1].text);
	return error;
}

/* Writes a control point: two lengths and the point they are from (left out when it is the default of "to" or "by"), or a position. */
static int
shape_write_control(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int by,
	int *known)
{
	const char *standard;
	int error;

	/* Not "from": as the end point is written. */
	if (count < 3U || !shape_is_word(&items[count - 2U], "from"))
		return shape_write_endpoint(out, items, count, by, known);

	/* Two lengths, then "from" and where, written only when it is not the default. */
	if (count != 4U || items[0].kind != SHAPE_VALUE || items[1].kind != SHAPE_VALUE ||
	    (!shape_is_word(&items[3], "start") && !shape_is_word(&items[3], "end") && !shape_is_word(&items[3], "origin"))) {
		*known = 0;
		return 0;
	}
	error = shape_write_endpoint(out, items, 2U, 1, known);
	standard = by ? "start" : "origin";
	if (error == 0 && strcmp(items[3].text, standard) != 0) {
		error = shape_put(out, " from ");
		if (error == 0)
			error = shape_put(out, items[3].text);
	}
	return error;
}

/* Writes what follows the name and "to" or "by" of curve and smooth: the end point, and the control points after "with". */
static int
shape_write_curve(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int by,
	int *known)
{
	size_t with;
	size_t start;
	size_t stop;
	int error;

	/* The end point, up to "with". */
	with = count;
	for (start = 2U; start < count; start++) {
		if (shape_is_word(&items[start], "with")) {
			with = start;
			break;
		}
	}
	error = shape_write_endpoint(out, items + 2, with - 2U, by, known);
	if (error != 0 || !*known || with == count)
		return error;

	/* The control points, one for each stretch up to a slash. */
	error = shape_put(out, " with ");
	start = with + 1U;
	for (;;) {
		stop = start;
		while (stop < count && items[stop].kind != SHAPE_SLASH)
			stop++;
		if (error == 0)
			error = shape_write_control(out, items + start, stop - start, by, known);
		if (error != 0 || !*known || stop >= count)
			return error;
		error = shape_put(out, " / ");
		start = stop + 1U;
	}
}

/* Writes what follows the name and "to" or "by" of arc: the end point, "of" and the radii, then cw, large and rotate when they say more than the defaults. */
static int
shape_write_arc(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int by,
	int *known)
{
	const struct shape_item *radius[2];
	const struct shape_item *rotate;
	size_t end;
	size_t index;
	size_t radii;
	int sweep;
	int large;
	int error;

	/* The end point, up to the first of the words that follow it. */
	end = 2U;
	while (end < count && !shape_is_word(&items[end], "of") && !shape_is_word(&items[end], "cw") &&
	    !shape_is_word(&items[end], "ccw") && !shape_is_word(&items[end], "large") &&
	    !shape_is_word(&items[end], "small") && !shape_is_word(&items[end], "rotate"))
		end++;
	error = shape_write_endpoint(out, items + 2, end - 2U, by, known);
	if (error != 0 || !*known)
		return error;

	/* The words, in any order. */
	radii = 0;
	sweep = 0;
	large = 0;
	rotate = NULL;
	index = end;
	while (index < count) {
		if (shape_is_word(&items[index], "of")) {
			index++;
			while (index < count && radii < 2U && items[index].kind == SHAPE_VALUE) {
				radius[radii] = &items[index];
				radii++;
				index++;
			}
		} else if (shape_is_word(&items[index], "cw")) {
			sweep = 1;
			index++;
		} else if (shape_is_word(&items[index], "large")) {
			large = 1;
			index++;
		} else if (shape_is_word(&items[index], "ccw") || shape_is_word(&items[index], "small")) {
			index++;
		} else if (shape_is_word(&items[index], "rotate") && index + 1U < count) {
			rotate = &items[index + 1U];
			index += 2U;
		} else {
			*known = 0;
			return 0;
		}
	}
	if (radii == 0) {
		*known = 0;
		return 0;
	}

	/* The radii as they were written, then the flags that are not the default. */
	error = shape_put(out, " of ");
	if (error == 0)
		error = shape_put(out, radius[0]->text);
	if (error == 0 && radii == 2U) {
		error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, radius[1]->text);
	}
	if (error == 0 && sweep)
		error = shape_put(out, " cw");
	if (error == 0 && large)
		error = shape_put(out, " large");
	if (error == 0 && rotate != NULL && !rotate->zero) {
		error = shape_put(out, " rotate ");
		if (error == 0)
			error = shape_put(out, rotate->text);
	}
	return error;
}

/* Writes one command of shape(): its name, "to" or "by", and what the name takes. */
static int
shape_write_command(
	struct wb_units *out,
	const struct shape_item *items,
	size_t count,
	int *known)
{
	int by;
	int error;

	if (count == 0 || items[0].kind != SHAPE_WORD) {
		*known = 0;
		return 0;
	}

	/* close takes nothing. */
	if (strcmp(items[0].text, "close") == 0) {
		if (count != 1U) {
			*known = 0;
			return 0;
		}
		return shape_put(out, "close");
	}

	/* The others: the name, "to" or "by". */
	if (count < 3U || (!shape_is_word(&items[1], "to") && !shape_is_word(&items[1], "by"))) {
		*known = 0;
		return 0;
	}
	by = shape_is_word(&items[1], "by");
	error = shape_put(out, items[0].text);
	if (error == 0)
		error = shape_put(out, by ? " by " : " to ");
	if (error != 0)
		return error;
	if (strcmp(items[0].text, "move") == 0 || strcmp(items[0].text, "line") == 0)
		return shape_write_endpoint(out, items + 2, count - 2U, by, known);
	if (strcmp(items[0].text, "hline") == 0 || strcmp(items[0].text, "vline") == 0) {
		if (count != 3U) {
			*known = 0;
			return 0;
		}
		return shape_put(out, items[2].text);
	}
	if (strcmp(items[0].text, "curve") == 0 || strcmp(items[0].text, "smooth") == 0)
		return shape_write_curve(out, items, count, by, known);
	if (strcmp(items[0].text, "arc") == 0)
		return shape_write_arc(out, items, count, by, known);
	*known = 0;
	return 0;
}

/*
 * Writes shape() from the tokens of its arguments: the fill rule (nonzero, the default, left out), "from" and the start,
 * then each command after a comma (a last comma with nothing after it is left out).
 */
static int
shape_write_function(
	struct wb_units *out,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	int *known)
{
	struct shape_item items[SHAPE_ITEMS];
	size_t count;
	size_t start;
	size_t stop;
	size_t index;
	size_t section;
	int error;

	error = shape_put(out, "shape(");
	start = begin;
	section = 0;
	while (error == 0 && *known) {
		/* The section up to the next comma that is not inside a function. */
		stop = start;
		while (stop < end && tokens[stop].type != CSS_TOKEN_COMMA)
			stop += values_function_length(&tokens[stop], end - stop);
		if (!shape_collect_words(units, tokens, start, stop, items, &count)) {
			*known = 0;
			break;
		}

		/* Nothing after the last comma is the end of the list. */
		if (count == 0 && section != 0 && stop >= end)
			break;
		if (section == 0) {
			index = 0;
			if (count > 0 && shape_is_word(&items[0], "evenodd")) {
				error = shape_put(out, "evenodd ");
				index = 1;
			} else if (count > 0 && shape_is_word(&items[0], "nonzero")) {
				index = 1;
			}
			if (index >= count || !shape_is_word(&items[index], "from")) {
				*known = 0;
				break;
			}
			if (error == 0)
				error = shape_put(out, "from ");
			if (error == 0)
				error = shape_write_position(out, items + index + 1U, count - index - 1U, known);
		} else {
			error = shape_put(out, ", ");
			if (error == 0)
				error = shape_write_command(out, items, count, known);
		}
		if (stop >= end)
			break;
		start = stop + 1U;
		section++;
	}
	if (error == 0 && *known && section == 0)
		*known = 0;
	if (error == 0 && *known)
		error = shape_put(out, ")");
	return error;
}

static int shape_canonical(const char *fallback, const struct vm_string *value, const uint16_t *source, size_t source_length, struct wb_units *out, int *handled);

/* Canonicalizes animation-timing-function steps(), rotate axis shorthands, and font-family quoting. */
int
css_value_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	static const char *const generics[] = {
		"serif", "sans-serif", "monospace", "cursive", "fantasy",
		"system-ui", "ui-serif", "ui-sans-serif", "ui-monospace", "ui-rounded", "math", "fangsong"
	};
	struct wb_arena arena;
	struct wb_units units;
	struct css_token *tokens;
	size_t count;
	size_t index;
	size_t at;
	size_t used;
	int is_timing;
	int is_rotate;
	int is_family;
	int error;

	*handled = 0;

	/* font-variant's words are written in the order of its longhands. */
	if (vm_string_equal_ascii(name, "font-variant")) {
		error = values_variant_canonical(value, out, handled);
		return error;
	}

	/* font-size-adjust is written without its default metric. */
	if (vm_string_equal_ascii(name, "font-size-adjust")) {
		error = values_canonical_size_adjust(value, out, handled);
		return error;
	}

	is_timing = vm_string_equal_ascii(name, "animation-timing-function") ||
	    vm_string_equal_ascii(name, "transition-timing-function");
	is_rotate = vm_string_equal_ascii(name, "rotate");
	is_family = vm_string_equal_ascii(name, "font-family");
	if (vm_string_equal_ascii(name, "stroke-dasharray")) {
		int skip;
		int items;
		int depth;

		wb_units_init(&units);
		wb_arena_init(&arena, 0);
		error = vm_string_append_units(value, &units);
		if (error == 0)
			error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
		if (error == 0) {
			if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
				count--;
			skip = 0;
			for (index = 0; index < count; index++) {
				if (tokens[index].type == CSS_TOKEN_FUNCTION &&
				    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
				     css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if"))) {
					skip = 1;
					break;
				}
			}
			if (!skip && count != 0U) {
				items = 0;
				index = 0;
				while (index < count && error == 0) {
					while (index < count &&
					       (tokens[index].type == CSS_TOKEN_WHITESPACE || tokens[index].type == CSS_TOKEN_COMMA))
						index++;
					if (index >= count)
						break;
					at = index;
					depth = 0;
					while (index < count) {
						if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN) {
							depth++;
						} else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN) {
							if (depth > 0)
								depth--;
							if (depth == 0) {
								index++;
								break;
							}
						} else if (depth == 0) {
							index++;
							break;
						}
						index++;
					}
					if (items > 0)
						error = shape_put(out, ", ");
					if (error == 0)
						error = wb_units_append(out, units.data + tokens[at].source_start,
									tokens[index - 1U].source_end - tokens[at].source_start);
					items++;
				}
				if (error == 0 && items > 0)
					*handled = 1;
			}
		}
		wb_arena_release(&arena);
		wb_units_release(&units);
		return error;
	}
	if (vm_string_equal_ascii(name, "perspective-origin") || vm_string_equal_ascii(name, "-webkit-perspective-origin")) {
		wb_units_init(&units);
		wb_arena_init(&arena, 0);
		error = vm_string_append_units(value, &units);
		if (error == 0)
			error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
		if (error == 0) {
			int known;

			if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
				count--;

			/* A substitution function anywhere leaves the value as written; else it is a position, both its parts. */
			known = 1;
			for (index = 0; index < count; index++) {
				if (tokens[index].type == CSS_TOKEN_FUNCTION &&
				    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
				     css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
					known = 0;
			}
			if (known)
				error = css_position_canonical(units.data, tokens, 0, count, CSS_POSITION_PLAIN, out, &known);
			if (error == 0 && known)
				*handled = 1;
		}
		wb_arena_release(&arena);
		wb_units_release(&units);
		return error;
	}
	if (vm_string_equal_ascii(name, "background-image") || vm_string_equal_ascii(name, "mask-image")) {
		wb_units_init(&units);
		wb_arena_init(&arena, 0);
		error = vm_string_append_units(value, &units);
		if (error == 0)
			error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
		if (error == 0) {
			size_t fn_end;
			size_t seg_start;
			size_t seg_end;
			size_t p_starts[4];
			size_t p_lengths[4];
			size_t comps;
			int changed;

			if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
				count--;
			changed = 0;
			if (count >= 3U && tokens[0].type == CSS_TOKEN_FUNCTION &&
			    (css_ident_equal(&tokens[0], "conic-gradient") || css_ident_equal(&tokens[0], "repeating-conic-gradient")) &&
			    values_function_length(&tokens[0], count) == count &&
			    tokens[count - 1U].type == CSS_TOKEN_CLOSE_PAREN) {
				fn_end = count - 1U;
				error = wb_units_append(out, units.data, tokens[0].source_end);
				seg_start = 1U;
				while (error == 0 && seg_start < fn_end) {
					seg_end = seg_start;
					while (seg_end < fn_end && tokens[seg_end].type != CSS_TOKEN_COMMA)
						seg_end += values_function_length(&tokens[seg_end], fn_end - seg_end);
					if (seg_start > 1U)
						error = shape_put(out, ", ");
					comps = values_components(tokens + seg_start, seg_end - seg_start, p_starts, p_lengths, 4U);
					if (error == 0 && comps == 3U &&
					    !(tokens[seg_start + p_starts[0]].type == CSS_TOKEN_IDENT &&
					    (css_ident_equal(&tokens[seg_start + p_starts[0]], "from") ||
					     css_ident_equal(&tokens[seg_start + p_starts[0]], "at") ||
					     css_ident_equal(&tokens[seg_start + p_starts[0]], "in")))) {
						const struct css_token *c0 = &tokens[seg_start + p_starts[0]];
						const struct css_token *c1 = &tokens[seg_start + p_starts[0] + p_lengths[0] - 1U];
						const struct css_token *a0 = &tokens[seg_start + p_starts[1]];
						const struct css_token *a1 = &tokens[seg_start + p_starts[1] + p_lengths[1] - 1U];
						const struct css_token *b0 = &tokens[seg_start + p_starts[2]];
						const struct css_token *b1 = &tokens[seg_start + p_starts[2] + p_lengths[2] - 1U];

						error = wb_units_append(out, units.data + c0->source_start, c1->source_end - c0->source_start);
						if (error == 0)
							error = shape_put(out, " ");
						if (error == 0)
							error = wb_units_append(out, units.data + a0->source_start, a1->source_end - a0->source_start);
						if (error == 0)
							error = shape_put(out, ", ");
						if (error == 0)
							error = wb_units_append(out, units.data + c0->source_start, c1->source_end - c0->source_start);
						if (error == 0)
							error = shape_put(out, " ");
						if (error == 0)
							error = wb_units_append(out, units.data + b0->source_start, b1->source_end - b0->source_start);
						changed = 1;
					} else if (error == 0) {
						size_t s0;
						size_t s1;

						s0 = seg_start;
						s1 = seg_end;
						while (s0 < s1 && tokens[s0].type == CSS_TOKEN_WHITESPACE)
							s0++;
						while (s1 > s0 && tokens[s1 - 1U].type == CSS_TOKEN_WHITESPACE)
							s1--;
						if (s0 < s1)
							error = wb_units_append(out, units.data + tokens[s0].source_start,
							    tokens[s1 - 1U].source_end - tokens[s0].source_start);
					}
					seg_start = seg_end < fn_end ? seg_end + 1U : fn_end;
				}
				if (error == 0 && changed) {
					error = shape_put(out, ")");
					if (error == 0)
						*handled = 1;
				}
			}
		}
		wb_arena_release(&arena);
		wb_units_release(&units);
		return error;
	}
	if (vm_string_equal_ascii(name, "background-repeat") || vm_string_equal_ascii(name, "mask-repeat") ||
	    vm_string_equal_ascii(name, "-webkit-mask-repeat")) {
		static const char *const repeat_axes[4] = { "repeat", "space", "round", "no-repeat" };
		size_t seg_start;
		size_t seg_end;
		size_t p_starts[4];
		size_t p_lengths[4];
		size_t comps;
		int layers;

		wb_units_init(&units);
		wb_arena_init(&arena, 0);
		error = vm_string_append_units(value, &units);
		if (error == 0)
			error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
		if (error == 0) {
			if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
				count--;
			layers = 0;
			seg_start = 0;
			while (error == 0 && seg_start < count) {
				int a;
				int b;

				seg_end = seg_start;
				while (seg_end < count && tokens[seg_end].type != CSS_TOKEN_COMMA)
					seg_end++;
				comps = values_components(tokens + seg_start, seg_end - seg_start, p_starts, p_lengths, 4U);
				if (comps < 1U || comps > 2U || p_lengths[0] != 1U || (comps == 2U && p_lengths[1] != 1U)) {
					layers = 0;
					break;
				}
				if (layers > 0)
					error = shape_put(out, ", ");
				if (error == 0 && comps == 1U) {
					if (css_ident_equal(&tokens[seg_start + p_starts[0]], "repeat-x"))
						error = shape_put(out, "repeat-x");
					else if (css_ident_equal(&tokens[seg_start + p_starts[0]], "repeat-y"))
						error = shape_put(out, "repeat-y");
					else if (css_ident_equal(&tokens[seg_start + p_starts[0]], "repeat"))
						error = shape_put(out, "repeat");
					else if (css_ident_equal(&tokens[seg_start + p_starts[0]], "no-repeat"))
						error = shape_put(out, "no-repeat");
					else if (css_ident_equal(&tokens[seg_start + p_starts[0]], "space"))
						error = shape_put(out, "space");
					else if (css_ident_equal(&tokens[seg_start + p_starts[0]], "round"))
						error = shape_put(out, "round");
					else {
						layers = 0;
						break;
					}
				} else if (error == 0) {
					a = -1;
					b = -1;
					for (at = 0; at < 4U; at++) {
						if (css_ident_equal(&tokens[seg_start + p_starts[0]], repeat_axes[at]))
							a = (int)at;
						if (css_ident_equal(&tokens[seg_start + p_starts[1]], repeat_axes[at]))
							b = (int)at;
					}
					if (a < 0 || b < 0) {
						layers = 0;
						break;
					}
					if (a == 0 && b == 3)
						error = shape_put(out, "repeat-x");
					else if (a == 3 && b == 0)
						error = shape_put(out, "repeat-y");
					else if (a == b)
						error = shape_put(out, repeat_axes[a]);
					else {
						error = shape_put(out, repeat_axes[a]);
						if (error == 0)
							error = shape_put(out, " ");
						if (error == 0)
							error = shape_put(out, repeat_axes[b]);
					}
				}
				layers++;
				seg_start = seg_end < count ? seg_end + 1U : count;
			}
			if (error == 0 && layers > 0)
				*handled = 1;
		}
		wb_arena_release(&arena);
		wb_units_release(&units);
		return error;
	}
	if (!is_timing && !is_rotate && !is_family)
		return 0;

	wb_units_init(&units);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
		    css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
			goto done;
	}

	if (is_timing) {
		size_t cursor;
		int changed;

		cursor = 0;
		changed = 0;
		for (index = 0; error == 0 && index < count; index++) {
			size_t a;
			size_t b;
			size_t c;

			/* linear() is written as its computed value, every point with its position. */
			if (tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[index], "linear")) {
				struct wb_buffer text;
				int failed;

				wb_buffer_init(&text);
				used = values_linear(&tokens[index], count - index, &text, &failed);
				if (used == 0)
					error = failed;
				if (used != 0)
					error = wb_units_append(out, units.data + cursor, tokens[index].source_start - cursor);
				if (used != 0 && error == 0)
					error = values_ascii_append((const char *)text.data, out);
				wb_buffer_release(&text);
				if (used != 0) {
					cursor = tokens[index + used - 1U].source_end;
					changed = 1;
					index += used - 1U;
				}
				continue;
			}
			if (tokens[index].type != CSS_TOKEN_FUNCTION || !css_ident_equal(&tokens[index], "steps"))
				continue;
			used = values_function_length(&tokens[index], count - index);
			if (tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
				continue;
			a = index + 1U;
			while (a < index + used - 1U && tokens[a].type == CSS_TOKEN_WHITESPACE)
				a++;
			b = a + 1U;
			while (b < index + used - 1U && tokens[b].type == CSS_TOKEN_WHITESPACE)
				b++;
			if (b >= index + used - 1U || tokens[b].type != CSS_TOKEN_COMMA)
				continue;
			c = b + 1U;
			while (c < index + used - 1U && tokens[c].type == CSS_TOKEN_WHITESPACE)
				c++;
			if (c >= index + used - 1U || tokens[c].type != CSS_TOKEN_IDENT ||
			    (!css_ident_equal(&tokens[c], "end") && !css_ident_equal(&tokens[c], "jump-end")))
				continue;
			at = c + 1U;
			while (at < index + used - 1U && tokens[at].type == CSS_TOKEN_WHITESPACE)
				at++;
			if (at != index + used - 1U)
				continue;
			error = wb_units_append(out, units.data + cursor, tokens[index].source_start - cursor);
			if (error == 0)
				error = shape_put(out, "steps(");
			if (error == 0)
				error = wb_units_append(out, units.data + tokens[a].source_start,
				    tokens[a].source_end - tokens[a].source_start);
			if (error == 0)
				error = shape_put(out, ")");
			cursor = tokens[index + used - 1U].source_end;
			changed = 1;
			index += used - 1U;
		}
		if (error == 0 && changed) {
			error = wb_units_append(out, units.data + cursor, units.length - cursor);
			if (error == 0)
				*handled = 1;
		}
		goto done;
	}

	if (is_rotate) {
		size_t parts[5];
		size_t nparts;

		nparts = 0;
		for (index = 0; index < count; index++) {
			if (tokens[index].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (nparts >= 5U)
				goto done;
			parts[nparts++] = index;
		}
		if (nparts == 2U && tokens[parts[0]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[parts[0]], "z")) {
			error = wb_units_append(out, units.data + tokens[parts[1]].source_start,
			    tokens[parts[1]].source_end - tokens[parts[1]].source_start);
			if (error == 0)
				*handled = 1;
		} else if (nparts == 4U && tokens[parts[0]].type == CSS_TOKEN_NUMBER &&
		    tokens[parts[1]].type == CSS_TOKEN_NUMBER && tokens[parts[2]].type == CSS_TOKEN_NUMBER) {
			double x;
			double y;
			double z;
			int neg;

			x = tokens[parts[0]].number;
			y = tokens[parts[1]].number;
			z = tokens[parts[2]].number;
			neg = 0;
			if (x != 0.0 && y == 0.0 && z == 0.0) {
				neg = x < 0.0;
				error = shape_put(out, "x ");
			} else if (x == 0.0 && y != 0.0 && z == 0.0) {
				neg = y < 0.0;
				error = shape_put(out, "y ");
			} else if (x == 0.0 && y == 0.0 && z != 0.0) {
				neg = z < 0.0;
				error = 0;
			} else {
				goto done;
			}
			if (error == 0) {
				const struct css_token *ang = &tokens[parts[3]];

				if (!neg) {
					error = wb_units_append(out, units.data + ang->source_start,
					    ang->source_end - ang->source_start);
				} else if (ang->type == CSS_TOKEN_DIMENSION) {
					char nbuf[64];
					double v = -ang->number;

					if (v == 0.0)
						v = 0.0;
					snprintf(nbuf, sizeof(nbuf), "%g", v);
					error = shape_put(out, nbuf);
					if (error == 0)
						error = wb_units_append(out, ang->text, ang->length);
				} else {
					goto done;
				}
			}
			if (error == 0)
				*handled = 1;
		}
		goto done;
	}

	/* font-family: quote multi-word or unparseable-ident names, escape control chars in strings, unescape valid single idents. */
	if (is_family) {
		int families;

		families = 0;
		index = 0;
		while (error == 0 && index < count) {
			size_t idents;
			size_t first;
			size_t end;

			while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
				index++;
			if (index >= count)
				goto done;
			if (families > 0) {
				error = shape_put(out, ", ");
				if (error != 0)
					goto done;
			}
			if (tokens[index].type == CSS_TOKEN_STRING) {
				error = shape_put(out, "\"");
				for (at = 0; error == 0 && at < tokens[index].length; at++) {
					char esc[16];
					uint16_t u;

					u = tokens[index].text[at];
					if (u == 0U) {
						uint16_t rep = 0xfffdU;
						error = wb_units_append(out, &rep, 1U);
					} else if (u <= 0x1fU || u == 0x7fU) {
						snprintf(esc, sizeof(esc), "\\%x ", (unsigned)u);
						error = shape_put(out, esc);
					} else if (u == '"' || u == '\\') {
						error = shape_put(out, "\\");
						if (error == 0)
							error = wb_units_append(out, &u, 1U);
					} else {
						error = wb_units_append(out, &u, 1U);
					}
				}
				if (error == 0)
					error = shape_put(out, "\"");
				index++;
			} else if (tokens[index].type == CSS_TOKEN_IDENT) {
				first = index;
				idents = 0;
				end = index;
				while (index < count && tokens[index].type != CSS_TOKEN_COMMA) {
					if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
						index++;
						continue;
					}
					if (tokens[index].type != CSS_TOKEN_IDENT)
						goto done;
					idents++;
					end = index + 1U;
					index++;
				}
				if (idents == 1U) {
					const char *gen;
					int plain_ident;

					gen = NULL;
					for (at = 0; at < sizeof(generics) / sizeof(generics[0]); at++) {
						if (css_ident_equal(&tokens[first], generics[at])) {
							gen = generics[at];
							break;
						}
					}
					plain_ident = tokens[first].length > 0U;
					if (plain_ident) {
						uint16_t u0 = tokens[first].text[0];

						if (u0 >= '0' && u0 <= '9')
							plain_ident = 0;
						else if (u0 == '-') {
							if (tokens[first].length == 1U)
								plain_ident = 0;
							else {
								uint16_t u1 = tokens[first].text[1];
								if (u1 == '-' || (u1 >= '0' && u1 <= '9'))
									plain_ident = 0;
							}
						}
						for (at = 0; plain_ident && at < tokens[first].length; at++) {
							uint16_t u = tokens[first].text[at];

							if (!((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
							      (u >= '0' && u <= '9') || u == '-' || u == '_' || u >= 0x80U))
								plain_ident = 0;
						}
					}
					if (gen != NULL) {
						error = shape_put(out, gen);
					} else if (plain_ident) {
						error = wb_units_append(out, tokens[first].text, tokens[first].length);
					} else {
						error = shape_put(out, "\"");
						for (at = 0; error == 0 && at < tokens[first].length; at++) {
							char esc[16];
							uint16_t u = tokens[first].text[at];

							if (u == 0U) {
								uint16_t rep = 0xfffdU;
								error = wb_units_append(out, &rep, 1U);
							} else if (u <= 0x1fU || u == 0x7fU) {
								snprintf(esc, sizeof(esc), "\\%x ", (unsigned)u);
								error = shape_put(out, esc);
							} else if (u == '"' || u == '\\') {
								error = shape_put(out, "\\");
								if (error == 0)
									error = wb_units_append(out, &u, 1U);
							} else {
								error = wb_units_append(out, &u, 1U);
							}
						}
						if (error == 0)
							error = shape_put(out, "\"");
					}
				} else {
					error = shape_put(out, "\"");
					for (at = first; error == 0 && at < end; at++) {
						size_t ci;

						if (tokens[at].type != CSS_TOKEN_IDENT)
							continue;
						if (at > first)
							error = shape_put(out, " ");
						for (ci = 0; error == 0 && ci < tokens[at].length; ci++) {
							char esc[16];
							uint16_t u = tokens[at].text[ci];

							if (u == 0U) {
								uint16_t rep = 0xfffdU;
								error = wb_units_append(out, &rep, 1U);
							} else if (u <= 0x1fU || u == 0x7fU) {
								snprintf(esc, sizeof(esc), "\\%x ", (unsigned)u);
								error = shape_put(out, esc);
							} else if (u == '"' || u == '\\') {
								error = shape_put(out, "\\");
								if (error == 0)
									error = wb_units_append(out, &u, 1U);
							} else {
								error = wb_units_append(out, &u, 1U);
							}
						}
					}
					if (error == 0)
						error = shape_put(out, "\"");
				}
			} else {
				goto done;
			}
			while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
				index++;
			if (index < count) {
				if (tokens[index].type != CSS_TOKEN_COMMA)
					goto done;
				index++;
				if (index >= count)
					goto done;
			}
			families++;
		}
		if (error == 0 && families > 0)
			*handled = 1;
	}

done:
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error;
}

/* Writes a font-size-adjust value without its leading ex-height, the default metric; other values are left as they are written. */
static int
values_canonical_size_adjust(
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	struct wb_arena arena;
	struct wb_units units;
	struct css_token *tokens;
	size_t count;
	size_t first;
	size_t rest;
	size_t index;
	int substituted;
	int error;

	/* The value's tokens. */
	wb_units_init(&units);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0 || count == 0U)
		goto done;
	if (tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* A value with a substitution is kept as written. */
	substituted = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
		     css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
			substituted = 1;
	}

	/* Only a value that names ex-height before something else changes. */
	first = values_skip_space(tokens, count, 0);
	if (substituted || first >= count || tokens[first].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[first], "ex-height"))
		goto done;
	rest = values_skip_space(tokens, count, first + 1U);
	if (rest >= count)
		goto done;

	/* What follows it, up to the last token that is not space. */
	while (tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	error = wb_units_append(out, units.data + tokens[rest].source_start, tokens[count - 1U].source_end - tokens[rest].source_start);
	if (error == 0)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error;
}

/*
 * Writes a clip-path or shape-outside value in the canonical form its specified value serializes to: a basic shape
 * (circle(), ellipse(), inset(), polygon(), shape()) then a reference box (left out when it is the property's default), the
 * keywords and units in lower case, a bare zero as 0px, and the defaults and pairs the grammar allows left out or filled
 * in as the shapes' parts say.  A value it does not know (none, a CSS-wide keyword, url(), path(), a variable, anything
 * unexpected) is not handled, and the caller keeps it as written.
 */
int
css_shape_canonical(
	const struct vm_string *name,
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	*handled = 0;
	if (!vm_string_equal_ascii(name, "clip-path") && !vm_string_equal_ascii(name, "-webkit-clip-path") &&
	    !vm_string_equal_ascii(name, "shape-outside") && !vm_string_equal_ascii(name, "offset-path"))
		return 0;
	return shape_canonical(vm_string_equal_ascii(name, "shape-outside") ? "margin-box" : "border-box", value, NULL, 0, out,
	    handled);
}

/* Writes an offset-path of a basic shape or a box alone (the characters, not a string) as css_shape_canonical writes a clip-path. */
int
css_offset_shape_canonical(
	const uint16_t *source,
	size_t source_length,
	struct wb_units *out,
	int *handled)
{
	*handled = 0;
	return shape_canonical("border-box", NULL, source, source_length, out, handled);
}

/* The canonical form of a shape: the value's characters are those of value, or source when value is NULL. */
/* Writes path(): optional evenodd fill rule and normalized SVG path data string. */
static int
shape_write_path(
	struct wb_units *out,
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t begin,
	size_t end,
	int *known)
{
	char *text;
	size_t index;
	size_t at;
	int evenodd;
	int error;

	index = begin;
	evenodd = 0;
	while (index < end && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < end && tokens[index].type == CSS_TOKEN_IDENT) {
		evenodd = css_ident_equal(&tokens[index], "evenodd");
		if (!evenodd && !css_ident_equal(&tokens[index], "nonzero")) {
			*known = 0;
			return 0;
		}
		index++;
		while (index < end && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= end || tokens[index].type != CSS_TOKEN_COMMA) {
			*known = 0;
			return 0;
		}
		index++;
		while (index < end && tokens[index].type == CSS_TOKEN_WHITESPACE)
			index++;
	}
	if (index >= end || tokens[index].type != CSS_TOKEN_STRING) {
		*known = 0;
		return 0;
	}
	at = index + 1U;
	while (at < end && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	if (at != end) {
		*known = 0;
		return 0;
	}
	text = wb_arena_alloc(arena, tokens[index].length + 1U);
	if (text == NULL)
		return ENOMEM;
	for (at = 0; at < tokens[index].length; at++) {
		if (tokens[index].text[at] == 0 || tokens[index].text[at] >= 0x80U) {
			*known = 0;
			return 0;
		}
		text[at] = (char)tokens[index].text[at];
	}
	text[at] = '\0';
	error = shape_put(out, evenodd ? "path(evenodd, \"" : "path(\"");
	if (error == 0) {
		error = css_offset_path_data_write(text, 0, out);
		if (error == EINVAL) {
			*known = 0;
			return 0;
		}
	}
	if (error == 0)
		error = shape_put(out, "\")");
	return error;
}

static int
shape_canonical(
	const char *fallback,
	const struct vm_string *value,
	const uint16_t *source,
	size_t source_length,
	struct wb_units *out,
	int *handled)
{
	static const char *const boxes[] = {
		"margin-box", "border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box",
	};
	struct shape_item items[SHAPE_ITEMS];
	struct wb_arena arena;
	struct wb_units units;
	struct wb_units shape;
	struct css_token *tokens;
	const char *box;
	size_t count;
	size_t index;
	size_t used;
	size_t inner;
	size_t number;
	int has_shape;
	int known;
	int error;

	*handled = 0;

	/* The value's tokens. */
	wb_units_init(&units);
	wb_units_init(&shape);
	wb_arena_init(&arena, 0);
	if (value != NULL)
		error = vm_string_append_units(value, &units);
	else
		error = wb_units_append(&units, source, source_length);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);
	if (error != 0)
		goto done;
	if (count != 0U && tokens[count - 1U].type == CSS_TOKEN_EOF)
		count--;

	/* A substitution function anywhere, even inside a math function, leaves the value as written. */
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
		    css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
			goto done;
	}

	/* A shape and a reference box, each at most once, in either order. */
	known = 1;
	has_shape = 0;
	box = NULL;
	index = 0;
	while (known && error == 0 && index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_IDENT) {
			for (number = 0; number < sizeof(boxes) / sizeof(boxes[0]); number++) {
				if (css_ident_equal(&tokens[index], boxes[number]))
					break;
			}
			if (box != NULL || number == sizeof(boxes) / sizeof(boxes[0])) {
				known = 0;
				break;
			}
			box = boxes[number];
			index++;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_FUNCTION || has_shape) {
			known = 0;
			break;
		}
		used = values_function_length(&tokens[index], count - index);
		if (tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN) {
			known = 0;
			break;
		}
		inner = index + 1U;
		if (css_ident_equal(&tokens[index], "polygon")) {
			error = shape_write_polygon(&shape, units.data, tokens, inner, index + used - 1U, &known);
		} else if (css_ident_equal(&tokens[index], "path")) {
			error = shape_write_path(&shape, &arena, tokens, inner, index + used - 1U, &known);
		} else if (css_ident_equal(&tokens[index], "shape")) {
			error = shape_write_function(&shape, units.data, tokens, inner, index + used - 1U, &known);
		} else if (css_ident_equal(&tokens[index], "circle") || css_ident_equal(&tokens[index], "ellipse") ||
		    css_ident_equal(&tokens[index], "inset") || css_ident_equal(&tokens[index], "xywh") ||
		    css_ident_equal(&tokens[index], "rect")) {
			int is_box_fn;

			is_box_fn = css_ident_equal(&tokens[index], "inset") || css_ident_equal(&tokens[index], "xywh") ||
			    css_ident_equal(&tokens[index], "rect");
			if (!shape_collect(units.data, tokens, inner, index + used - 1U, is_box_fn, items, &number)) {
				known = 0;
				break;
			}
			if (css_ident_equal(&tokens[index], "inset"))
				error = shape_write_inset(&shape, 0, items, number, &known);
			else if (css_ident_equal(&tokens[index], "xywh"))
				error = shape_write_inset(&shape, 1, items, number, &known);
			else if (css_ident_equal(&tokens[index], "rect"))
				error = shape_write_inset(&shape, 2, items, number, &known);
			else
				error = shape_write_radial(&shape, css_ident_equal(&tokens[index], "ellipse"), items, number,
				    &known);
		} else {
			known = 0;
			break;
		}
		has_shape = 1;
		index += used;
	}
	if (error != 0 || !known || (!has_shape && box == NULL))
		goto done;

	/* The shape, then a box that is not the default; a box alone is as it is. */
	if (has_shape) {
		error = wb_units_append(out, shape.data, shape.length);
		if (error == 0 && box != NULL && strcmp(box, fallback) != 0) {
			error = shape_put(out, " ");
			if (error == 0)
				error = shape_put(out, box);
		}
	} else {
		error = shape_put(out, box);
	}
	if (error == 0)
		*handled = 1;

done:
	wb_arena_release(&arena);
	wb_units_release(&shape);
	wb_units_release(&units);
	return error;
}

/*
 * Writes three components of a background's position: two keywords, one of them with its offset after it, the
 * horizontal keyword and its offset first.  *known is cleared for components that are not so.
 */
static int
shape_write_three(
	struct wb_units *out,
	const struct shape_item *items,
	int *known)
{
	const struct shape_item *edge[2];
	const struct shape_item *offset[2];
	const struct shape_item *swap;
	size_t index;
	size_t pair;
	int error;

	/* Each keyword, and the offset after it (center takes none). */
	index = 0;
	for (pair = 0; pair < 2U; pair++) {
		if (index >= 3U || (items[index].kind != SHAPE_HORIZONTAL && items[index].kind != SHAPE_VERTICAL &&
		    items[index].kind != SHAPE_CENTER)) {
			*known = 0;
			return 0;
		}
		edge[pair] = &items[index++];
		offset[pair] = NULL;
		if (index < 3U && items[index].kind == SHAPE_VALUE) {
			if (edge[pair]->kind == SHAPE_CENTER) {
				*known = 0;
				return 0;
			}
			offset[pair] = &items[index++];
		}
	}
	if (index != 3U) {
		*known = 0;
		return 0;
	}

	/* The vertical pair goes last: one naming top or bottom, or center before a horizontal one. */
	if (edge[0]->kind == SHAPE_VERTICAL || (edge[0]->kind == SHAPE_CENTER && edge[1]->kind == SHAPE_HORIZONTAL)) {
		swap = edge[0];
		edge[0] = edge[1];
		edge[1] = swap;
		swap = offset[0];
		offset[0] = offset[1];
		offset[1] = swap;
	}
	if (edge[0]->kind == SHAPE_VERTICAL || edge[1]->kind == SHAPE_HORIZONTAL) {
		*known = 0;
		return 0;
	}
	error = 0;
	for (pair = 0; pair < 2U && error == 0; pair++) {
		if (pair != 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, edge[pair]->text);
		if (error == 0 && offset[pair] != NULL)
			error = shape_put(out, " ");
		if (error == 0 && offset[pair] != NULL)
			error = shape_put(out, offset[pair]->text);
	}
	return error;
}

/* Writes one layer of a background's or a mask's position: one, two or four components as a shape's, or three. */
static int
shape_write_layer(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end,
	struct wb_units *out,
	int *known)
{
	struct shape_item items[SHAPE_ITEMS];
	size_t count;

	if (!shape_collect(units, tokens, start, end, 0, items, &count) || count == 0) {
		*known = 0;
		return 0;
	}
	if (count == 3U)
		return shape_write_three(out, items, known);
	return shape_write_position(out, items, count, known);
}

/*
 * Writes the position the tokens between two indexes make (an offset-position, an offset-anchor, an object-position,
 * a transform-origin, the start of a ray, or a background's or a mask's position) in the canonical form of a basic
 * shape's center: both parts, the horizontal one first.  third says what three components are: none
 * (CSS_POSITION_PLAIN), two parts and a transform-origin's depth written after them (CSS_POSITION_DEPTH), or two
 * keywords and one offset in each layer of a list separated by commas (CSS_POSITION_LAYERS).  *known is cleared for
 * a position it does not know, which the caller keeps as written.
 */
int
css_position_canonical(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end,
	int third,
	struct wb_units *out,
	int *known)
{
	struct shape_item items[SHAPE_ITEMS];
	size_t count;
	size_t layer;
	size_t stop;
	int error;

	/* A list: each layer in turn, a comma and a space between them (a function's commas are its own). */
	if (third == CSS_POSITION_LAYERS) {
		layer = start;
		for (stop = start; stop < end; stop++) {
			if (tokens[stop].type == CSS_TOKEN_FUNCTION || tokens[stop].type == CSS_TOKEN_OPEN_PAREN) {
				stop += values_function_length(&tokens[stop], end - stop) - 1U;
				continue;
			}
			if (tokens[stop].type != CSS_TOKEN_COMMA)
				continue;
			error = shape_write_layer(units, tokens, layer, stop, out, known);
			if (error == 0 && *known)
				error = shape_put(out, ", ");
			if (error != 0 || !*known)
				return error;
			layer = stop + 1U;
		}
		return shape_write_layer(units, tokens, layer, end, out, known);
	}

	if (!shape_collect(units, tokens, start, end, 0, items, &count) || count == 0) {
		*known = 0;
		return 0;
	}
	if (third != CSS_POSITION_DEPTH || count != 3U)
		return shape_write_position(out, items, count, known);

	/* The two parts of the position, then the depth. */
	if (items[2].kind != SHAPE_VALUE) {
		*known = 0;
		return 0;
	}
	error = shape_write_position(out, items, 2U, known);
	if (error == 0 && *known)
		error = shape_put(out, " ");
	if (error == 0 && *known)
		error = shape_put(out, items[2].text);
	return error;
}

/* Which parts of a layer's position a longhand of a background or mask shorthand reads. */
enum {
	POSITION_PART_X,
	POSITION_PART_Y,
	POSITION_PART_BOTH
};

/* Tells whether a component starts the group of an edge or center keyword (a keyword with its offset) of a position. */
static int
position_keyword(
	const struct shape_item *item)
{
	return item->kind == SHAPE_HORIZONTAL || item->kind == SHAPE_VERTICAL || item->kind == SHAPE_CENTER;
}

/* Writes a group of a position's components, one space between them, or center when the part was left out. */
static int
position_write_group(
	struct wb_units *out,
	const struct shape_item *group,
	size_t count)
{
	size_t index;
	int error;

	if (count == 0)
		return shape_put(out, "center");
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (index != 0)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, group[index].text);
	}
	return error;
}

/*
 * Writes the horizontal part and the vertical part of the one to four components of one layer's position, each as
 * background-position-x and -y write it: an edge keyword with its offset, a value, or center for the part left out.
 * *known is cleared for components that are no position.
 */
static int
position_axes(
	const struct shape_item *items,
	size_t count,
	struct wb_units *x,
	struct wb_units *y,
	int *known)
{
	const struct shape_item *first;
	const struct shape_item *second;
	size_t first_count;
	size_t second_count;
	int error;

	first = items;
	first_count = 1;
	second = NULL;
	second_count = 0;
	if (count == 1U) {
		/* One component: a vertical keyword is the vertical part, any other the horizontal part. */
		if (items[0].kind == SHAPE_VERTICAL) {
			first = NULL;
			first_count = 0;
			second = items;
			second_count = 1;
		} else if (items[0].kind != SHAPE_VALUE && items[0].kind != SHAPE_HORIZONTAL && items[0].kind != SHAPE_CENTER) {
			*known = 0;
			return 0;
		}
	} else if (count == 2U) {
		/* Two: the horizontal one first, which keywords may say the other way round (never beside a value). */
		second = &items[1];
		second_count = 1;
		if (items[0].kind == SHAPE_VERTICAL || items[1].kind == SHAPE_HORIZONTAL) {
			if (items[0].kind == SHAPE_VALUE || items[1].kind == SHAPE_VALUE) {
				*known = 0;
				return 0;
			}
			first = &items[1];
			second = &items[0];
		}
		if ((first->kind != SHAPE_VALUE && first->kind != SHAPE_HORIZONTAL && first->kind != SHAPE_CENTER) ||
		    (second->kind != SHAPE_VALUE && second->kind != SHAPE_VERTICAL && second->kind != SHAPE_CENTER)) {
			*known = 0;
			return 0;
		}
	} else if (count == 3U || count == 4U) {
		/* Three or four: two keywords, each with an offset but one of three (never center's). */
		first_count = items[1].kind == SHAPE_VALUE ? 2U : 1U;
		second = &items[first_count];
		second_count = count - first_count;
		if (!position_keyword(first) || !position_keyword(second) || second_count > 2U ||
		    (second_count == 2U && second[1].kind != SHAPE_VALUE) ||
		    (first_count == 2U && first->kind == SHAPE_CENTER) || (second_count == 2U && second->kind == SHAPE_CENTER) ||
		    (count == 4U && (first_count != 2U || second_count != 2U))) {
			*known = 0;
			return 0;
		}
		if (first->kind == SHAPE_VERTICAL || second->kind == SHAPE_HORIZONTAL) {
			first = &items[first_count];
			first_count = second_count;
			second = items;
			second_count = count - first_count;
		}
		if (first->kind == SHAPE_VERTICAL || second->kind == SHAPE_HORIZONTAL) {
			*known = 0;
			return 0;
		}
	} else {
		*known = 0;
		return 0;
	}
	error = position_write_group(x, first, first_count);
	if (error == 0)
		error = position_write_group(y, second, second_count);
	return error;
}

/*
 * Reads the components of the position in one layer of a background or mask shorthand, between two token indexes:
 * the edge and center keywords, the lengths, the percentages and the math functions before the slash of its size.
 * The layer's other components (images, keywords, colors) are passed over.  Returns 0 for a component it does not
 * know or too many.
 */
static int
position_layer_items(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end,
	struct shape_item *items,
	size_t *count)
{
	const struct css_token *token;
	size_t index;
	size_t used;
	int position;

	*count = 0;
	index = start;
	while (index < end) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_DELIM && token->delim == '/')
			break;
		position = token->type == CSS_TOKEN_NUMBER || token->type == CSS_TOKEN_PERCENTAGE ||
		    token->type == CSS_TOKEN_DIMENSION;
		if (token->type == CSS_TOKEN_IDENT)
			position = css_ident_equal(token, "left") || css_ident_equal(token, "right") ||
			    css_ident_equal(token, "top") || css_ident_equal(token, "bottom") || css_ident_equal(token, "center");
		if (token->type == CSS_TOKEN_FUNCTION)
			position = css_ident_equal(token, "calc") || css_ident_equal(token, "min") ||
			    css_ident_equal(token, "max") || css_ident_equal(token, "clamp");
		if (!position) {
			index += values_function_length(token, end - index);
			continue;
		}
		if (*count >= SHAPE_ITEMS || !shape_read_item(units, tokens, end, index, &items[*count], &used))
			return 0;
		(*count)++;
		index += used;
	}
	return 1;
}

/*
 * Appends the horizontal and the vertical part of the position one layer has between two token indexes (with layered,
 * a layer of a background or a mask) to two texts.  *count is how many components it has: 0, with nothing appended,
 * for a layer that says no position.  *known is cleared for components that are no position.
 */
static int
position_read_layer(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t start,
	size_t end,
	int layered,
	struct wb_units *x,
	struct wb_units *y,
	size_t *count,
	int *known)
{
	struct shape_item items[SHAPE_ITEMS];
	int error;
	int read;

	/* The components, which a list of positions has in every layer. */
	if (layered) {
		read = position_layer_items(units, tokens, start, end, items, count);
	} else {
		read = shape_collect(units, tokens, start, end, 0, items, count);
		if (*count == 0)
			read = 0;
	}

	/* Refuses a layer with a component that is not a position's. */
	if (!read) {
		*known = 0;
		return 0;
	}

	/* Leaves a layer without a position to the caller. */
	if (*count == 0)
		return 0;

	/* Splits them between the axes. */
	error = position_axes(items, *count, x, y, known);
	if (error != 0)
		return error;

	/* Succeeded: both parts are in the texts, unless *known is cleared. */
	return 0;
}

/*
 * Appends both parts of the position in each layer of a value to two lists separated by commas: the tokens are a list
 * of positions, or with layered the layers of a background or a mask, without white space around them, a CSS-wide
 * keyword or a substitution function.  A layer without a position gives absent in both.  *known is 0, with the lists
 * of no use, for a value it does not know.
 */
int
css_position_axes(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	int layered,
	const char *absent,
	struct wb_units *x,
	struct wb_units *y,
	int *known)
{
	size_t start;
	size_t end;
	size_t number;
	int error;

	/* Each layer, up to its comma (a comma inside a function separates no layers). */
	*known = 1;
	start = 0;
	for (;;) {
		end = start;
		while (end < count && tokens[end].type != CSS_TOKEN_COMMA)
			end += values_function_length(&tokens[end], count - end);

		/* A comma for the layer before it. */
		error = 0;
		if (start != 0) {
			error = shape_put(x, ", ");
			if (error == 0)
				error = shape_put(y, ", ");
		}

		/* Its parts, or what stands for them. */
		if (error == 0)
			error = position_read_layer(units, tokens, start, end, layered, x, y, &number, known);
		if (error == 0 && *known && number == 0) {
			error = shape_put(x, absent);
			if (error == 0)
				error = shape_put(y, absent);
		}

		/* Reports a text that could not grow. */
		if (error != 0)
			return error;

		/* The last layer, or one that is not known, is the end. */
		if (!*known || end >= count)
			break;
		start = end + 1U;
	}

	/* Succeeded: the lists have every layer, unless *known is cleared. */
	return 0;
}

/*
 * Writes the value a background-position, a mask-position, a background or a mask declaration gives one of the
 * longhands or the smaller shorthand of its position (found 0 when it gives none): for each layer, its horizontal
 * part (background-position-x, -webkit-mask-position-x), its vertical part (the -y ones) or both (background-position
 * and mask-position out of the background and mask shorthands), separated by commas.  A layer of the background
 * shorthand without a position gives initial, and is left out of both (one without any layer's is initial, as in
 * other browsers); a layer of the mask shorthand gives 0%.  A CSS-wide keyword is every longhand's.  A value with a
 * substitution function gives none.
 */
int
css_position_part(
	const struct vm_string *shorthand,
	const struct vm_string *value,
	const struct vm_string *longhand,
	struct wb_units *out,
	int *found)
{
	static const char *const wide[] = { "inherit", "initial", "unset", "revert", "revert-layer" };
	struct wb_units text;
	struct wb_units x;
	struct wb_units y;
	struct wb_arena arena;
	struct css_token *tokens;
	const char *absent;
	size_t count;
	size_t number;
	size_t index;
	size_t start;
	size_t layers;
	size_t written;
	int layered;
	int skip;
	int part;
	int known;
	int error;

	/* The part the longhand reads, and whether the value's layers have more than their position. */
	*found = 0;
	layered = 0;
	skip = 0;
	absent = NULL;
	if (vm_string_equal_ascii(shorthand, "background-position") &&
	    vm_string_equal_ascii(longhand, "background-position-x")) {
		part = POSITION_PART_X;
	} else if (vm_string_equal_ascii(shorthand, "background-position") &&
	    vm_string_equal_ascii(longhand, "background-position-y")) {
		part = POSITION_PART_Y;
	} else if (vm_string_equal_ascii(shorthand, "mask-position") &&
	    vm_string_equal_ascii(longhand, "-webkit-mask-position-x")) {
		part = POSITION_PART_X;
	} else if (vm_string_equal_ascii(shorthand, "mask-position") &&
	    vm_string_equal_ascii(longhand, "-webkit-mask-position-y")) {
		part = POSITION_PART_Y;
	} else if (vm_string_equal_ascii(shorthand, "background") || vm_string_equal_ascii(shorthand, "mask")) {
		layered = 1;
		if (vm_string_equal_ascii(shorthand, "background")) {
			absent = "initial";
			skip = vm_string_equal_ascii(longhand, "background-position");
			if (skip)
				part = POSITION_PART_BOTH;
			else if (vm_string_equal_ascii(longhand, "background-position-x"))
				part = POSITION_PART_X;
			else if (vm_string_equal_ascii(longhand, "background-position-y"))
				part = POSITION_PART_Y;
			else
				return 0;
		} else {
			if (vm_string_equal_ascii(longhand, "mask-position")) {
				absent = "0% 0%";
				part = POSITION_PART_BOTH;
			} else if (vm_string_equal_ascii(longhand, "-webkit-mask-position-x")) {
				absent = "0%";
				part = POSITION_PART_X;
			} else if (vm_string_equal_ascii(longhand, "-webkit-mask-position-y")) {
				absent = "0%";
				part = POSITION_PART_Y;
			} else {
				return 0;
			}
		}
	} else {
		return 0;
	}

	/* The value's tokens. */
	wb_units_init(&text);
	wb_units_init(&x);
	wb_units_init(&y);
	wb_arena_init(&arena, 0);
	error = vm_string_append_units(value, &text);
	if (error == 0)
		error = css_tokenize(&arena, text.data, text.length, &tokens, &count);
	if (error != 0)
		goto done;
	while (count > 0 && (tokens[count - 1U].type == CSS_TOKEN_EOF || tokens[count - 1U].type == CSS_TOKEN_WHITESPACE))
		count--;
	start = 0;
	while (start < count && tokens[start].type == CSS_TOKEN_WHITESPACE)
		start++;

	/* A CSS-wide keyword is every longhand's. */
	if (count - start == 1U && tokens[start].type == CSS_TOKEN_IDENT) {
		for (number = 0; number < sizeof(wide) / sizeof(wide[0]); number++) {
			if (css_ident_equal(&tokens[start], wide[number])) {
				error = shape_put(out, wide[number]);
				*found = error == 0;
				goto done;
			}
		}
	}

	/* A substitution function anywhere leaves the longhands to be known only when it is replaced. */
	for (index = start; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[index], "var") || css_ident_equal(&tokens[index], "env") ||
		    css_ident_equal(&tokens[index], "attr") || css_ident_equal(&tokens[index], "if")))
			goto done;
	}

	/* Each layer, up to its comma (a comma inside a function separates no layers). */
	known = 1;
	layers = 0;
	written = 0;
	index = start;
	while (known && error == 0) {
		while (index < count && tokens[index].type != CSS_TOKEN_COMMA)
			index += values_function_length(&tokens[index], count - index);
		layers++;
		x.length = 0;
		y.length = 0;
		error = position_read_layer(text.data, tokens, start, index, layered, &x, &y, &number, &known);
		if (error != 0 || !known)
			break;

		/* The layer's part, after a comma for each one before it. */
		if (number != 0 || !skip) {
			if (written != 0)
				error = shape_put(out, ", ");
			if (error == 0 && number == 0)
				error = shape_put(out, absent);
			if (error == 0 && number != 0 && part != POSITION_PART_Y)
				error = wb_units_append(out, x.data, x.length);
			if (error == 0 && number != 0 && part == POSITION_PART_BOTH)
				error = shape_put(out, " ");
			if (error == 0 && number != 0 && part != POSITION_PART_X)
				error = wb_units_append(out, y.data, y.length);
			written++;
		}
		if (index >= count)
			break;
		index++;
		start = index;
	}
	if (error != 0 || !known)
		goto done;

	/* Both parts of a background shorthand none of whose layers has a position. */
	if (written == 0) {
		if (layers != 1U)
			goto done;
		error = shape_put(out, absent);
	}
	*found = error == 0;

done:
	wb_arena_release(&arena);
	wb_units_release(&y);
	wb_units_release(&x);
	wb_units_release(&text);
	return error;
}
/*
 * Appends a numeric token as other browsers write a declared number: six significant digits with a dot, no plus
 * sign and no negative zero, the magnitude bounded by float's, and a dimension's unit in lower case.  With
 * integers, a plain number written without a fraction or exponent is a whole one, bounded by int's and written
 * in full.
 */
static int
number_append(
	struct wb_units *out,
	const struct css_token *token,
	int integers)
{
	char text[64];
	double number;
	size_t index;
	uint16_t unit;
	int written;
	int error;

	/* The bounded value; a negative zero is zero. */
	number = token->number;
	if (number > FLT_MAX)
		number = FLT_MAX;
	if (number < -FLT_MAX)
		number = -FLT_MAX;
	if (number == 0.0)
		number = 0.0;
	if (integers && token->type == CSS_TOKEN_NUMBER && token->integer) {
		if (number > INT_MAX)
			number = INT_MAX;
		if (number < INT_MIN)
			number = INT_MIN;
		written = snprintf(text, sizeof(text), "%d", (int)number);
	} else {
		written = snprintf(text, sizeof(text), "%.6g", number);
	}
	if (written < 0 || (size_t)written >= sizeof(text))
		return EINVAL;

	/* Digits, signs and the exponent marker; anything else is the locale's decimal point, written as a dot. */
	error = 0;
	for (index = 0; index < (size_t)written && error == 0; index++) {
		unit = (uint16_t)(unsigned char)text[index];
		if (!((unit >= '0' && unit <= '9') || unit == 'e' || unit == '+' || unit == '-'))
			unit = '.';
		error = wb_units_append(out, &unit, 1U);
	}

	/* A percentage's sign, or a dimension's unit. */
	if (error == 0 && token->type == CSS_TOKEN_PERCENTAGE) {
		unit = '%';
		error = wb_units_append(out, &unit, 1U);
	}
	for (index = 0; token->type == CSS_TOKEN_DIMENSION && index < token->length && error == 0; index++) {
		unit = token->text[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		error = wb_units_append(out, &unit, 1U);
	}
	return error;
}

/*
 * Writes a declared value with its numbers as other browsers serialize them (number_append) and the rest as it
 * is written.  With zero_lengths, a plain zero outside any function is a length, written as 0px (one that is a
 * function's length or angle is always written with its unit).  A value with a
 * substitution function stays as it is, as does one whose numbers are already so written: *handled is 1 only
 * when out has a different text.
 */
int
css_number_serialize(
	const uint16_t *units,
	size_t length,
	int integers,
	int zero_lengths,
	struct wb_units *out,
	int *handled)
{
	static const uint16_t pixels[] = { 'p', 'x' };
	const struct css_token *token;
	struct css_token *tokens;
	struct wb_arena arena;
	size_t count;
	size_t index;
	size_t start;
	size_t at;
	size_t depth;
	size_t math;
	const char *unit;
	uint16_t letter;
	int status;

	/* The value's tokens; one that substitutes is written as it is. */
	*handled = 0;
	start = out->length;
	wb_arena_init(&arena, 0);
	status = css_tokenize(&arena, units, length, &tokens, &count);
	if (status != 0)
		goto cleanup;
	for (index = 0; index < count; index++) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(token, "var") || css_ident_equal(token, "env") || css_ident_equal(token, "attr") ||
		    css_ident_equal(token, "if")))
			goto cleanup;
	}

	/* Each number written again, with the text between them as it is; one in a function but repeat() is a number. */
	at = 0;
	depth = 0;
	math = 0;
	for (index = 0; index < count && status == 0; index++) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_FUNCTION || token->type == CSS_TOKEN_OPEN_PAREN) {
			depth++;
			if (math == 0 && token->type == CSS_TOKEN_FUNCTION && !css_ident_equal(token, "repeat"))
				math = depth;
		}
		if (token->type == CSS_TOKEN_CLOSE_PAREN && depth != 0) {
			if (depth == math)
				math = 0;
			depth--;
		}
		if (token->type != CSS_TOKEN_NUMBER && token->type != CSS_TOKEN_PERCENTAGE &&
		    token->type != CSS_TOKEN_DIMENSION)
			continue;
		status = wb_units_append(out, units + at, token->source_start - at);
		if (status == 0)
			status = number_append(out, token, integers && math == 0);
		if (status == 0 && zero_lengths && depth == 0 && token->type == CSS_TOKEN_NUMBER && token->number == 0.0)
			status = wb_units_append(out, pixels, 2U);

		/* A zero that is a function's length or angle gets the unit too. */
		if (status == 0 && depth != 0 && token->type == CSS_TOKEN_NUMBER && token->number == 0.0) {
			unit = number_zero_unit(tokens, index);
			for (; *unit != '\0' && status == 0; unit++) {
				letter = (uint16_t)*unit;
				status = wb_units_append(out, &letter, 1U);
			}
		}
		at = token->source_end;
	}
	if (status == 0)
		status = wb_units_append(out, units + at, length - at);

	/* Only a different text is one. */
	if (status == 0 && (out->length - start != length ||
	    memcmp(out->data + start, units, length * sizeof(uint16_t)) != 0))
		*handled = 1;
	if (!*handled)
		out->length = start;

cleanup:
	/* No tokenizer source slice survives its arena. */
	wb_arena_release(&arena);
	return status;
}

/* The unit a plain zero inside a function is written with, as the function it stands in reads it: a length's, an angle's, or none ("") for a number. */
static const char *
number_zero_unit(
	const struct css_token *tokens,
	size_t index)
{
	static const char *const lengths[] = {
		"translate", "translatex", "translatey", "translatez", "translate3d", "perspective", "rect", "repeat", "minmax", "fit-content",
		"radial-gradient", "repeating-radial-gradient", "linear-gradient", "repeating-linear-gradient"
	};
	static const char *const angles[] = {
		"rotate", "rotatex", "rotatey", "rotatez", "skew", "skewx", "skewy", "conic-gradient", "repeating-conic-gradient"
	};
	const struct css_token *token;
	size_t at;
	size_t closed;
	size_t known;
	unsigned commas;
	int placed;

	/* The function around it, how many commas stand before it there, and whether it is of the place after the word at. */
	token = tokens;
	closed = 0;
	commas = 0U;
	placed = 0;
	for (at = index; at > 0; at--) {
		token = &tokens[at - 1U];
		if (token->type == CSS_TOKEN_CLOSE_PAREN)
			closed++;
		if (closed == 0 && token->type == CSS_TOKEN_COMMA)
			commas++;
		if (closed == 0 && commas == 0U && token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "at"))
			placed = 1;
		if (token->type != CSS_TOKEN_FUNCTION && token->type != CSS_TOKEN_OPEN_PAREN)
			continue;
		if (closed == 0)
			break;
		closed--;
	}
	if (at == 0 || token->type != CSS_TOKEN_FUNCTION)
		return "";

	/* A function of lengths; a zero that starts a linear gradient is its line's angle. */
	for (known = 0; known < sizeof(lengths) / sizeof(lengths[0]); known++) {
		if (css_ident_equal(token, lengths[known]))
			return known >= 12U && at == index ? "deg" : "px";
	}

	/* One of angles; a conic gradient's place is of lengths, and rotate3d() ends with an angle. */
	for (known = 0; known < sizeof(angles) / sizeof(angles[0]); known++) {
		if (css_ident_equal(token, angles[known]))
			return placed ? "px" : "deg";
	}
	if (css_ident_equal(token, "rotate3d") && commas == 3U)
		return "deg";

	/* Any other takes a number, or writes its own value. */
	return "";
}

/* The words a value writes in lower case where its other identifiers are names (NULL-ended lists). */
static const char *const values_case_wide[] = { "initial", "inherit", "unset", "revert", "revert-layer", NULL };
static const char *const values_case_none[] = { "none", NULL };
static const char *const values_case_auto[] = { "auto", NULL };
static const char *const values_case_grid_line[] = { "auto", "span", NULL };
static const char *const values_case_will_change[] = { "auto", "scroll-position", "contents", NULL };
static const char *const values_case_view_transition[] = { "none", "auto", "match-element", NULL };
static const char *const values_case_transition_property[] = { "all", "none", NULL };
static const char *const values_case_list_style[] = { "inside", "outside", "none", NULL };
static const char *const values_case_animation[] = {
	"none", "auto", "infinite", "normal", "reverse", "alternate", "alternate-reverse", "forwards", "backwards",
	"both", "running", "paused", "ease", "ease-in", "ease-out", "ease-in-out", "linear", "step-start", "step-end",
	NULL
};
static const char *const values_case_transition[] = {
	"all", "none", "normal", "allow-discrete", "ease", "ease-in", "ease-out", "ease-in-out", "linear",
	"step-start", "step-end", NULL
};
static const char *const values_case_families[] = {
	"serif", "sans-serif", "cursive", "fantasy", "monospace", "system-ui", "math", "emoji", "fangsong",
	"ui-serif", "ui-sans-serif", "ui-monospace", "ui-rounded", NULL
};
static const char *const values_case_font_sizes[] = {
	"xx-small", "x-small", "small", "medium", "large", "x-large", "xx-large", "xxx-large", "larger", "smaller", NULL
};
static const char *const values_case_counter_styles[] = {
	"decimal", "decimal-leading-zero", "arabic-indic", "armenian", "upper-armenian", "lower-armenian",
	"bengali", "cambodian", "khmer", "cjk-decimal", "devanagari", "georgian", "gujarati", "gurmukhi", "hebrew",
	"kannada", "lao", "malayalam", "mongolian", "myanmar", "oriya", "persian", "lower-roman", "upper-roman",
	"tamil", "telugu", "thai", "tibetan", "urdu", "lower-alpha", "lower-latin", "upper-alpha", "upper-latin",
	"lower-greek", "hiragana", "hiragana-iroha", "katakana", "katakana-iroha", "disc", "circle", "square",
	"disclosure-open", "disclosure-closed", "cjk-earthly-branch", "cjk-heavenly-stem", "cjk-ideographic",
	"japanese-informal", "japanese-formal", "korean-hangul-formal", "korean-hanja-informal",
	"korean-hanja-formal", "simp-chinese-informal", "simp-chinese-formal", "trad-chinese-informal",
	"trad-chinese-formal", "ethiopic-numeric", "hangul", "hangul-consonant", "ethiopic-halehame", "ethiopic-halehame-am",
	"ethiopic-halehame-ti-er", "ethiopic-halehame-ti-et", "none", NULL
};
/* The transform functions other browsers write with an upper-case axis. */
static const char *const values_case_axis_functions[] = {
	"translatex", "translatey", "translatez", "scalex", "scaley", "scalez", "rotatex", "rotatey", "rotatez",
	"skewx", "skewy", NULL
};
/* The functions whose identifiers are all names. */
static const char *const values_case_name_functions[] = {
	"stylistic", "styleset", "character-variant", "swash", "ornaments", "annotation", NULL
};

/* What the top-level identifiers of a property's value are. */
enum values_case_kind {
	VALUES_CASE_KEYWORDS,	/* all keywords */
	VALUES_CASE_LISTED,	/* the listed words are keywords, other identifiers names */
	VALUES_CASE_PROPERTIES,	/* the listed words and the names of properties are keywords */
	VALUES_CASE_STYLES,	/* the listed words and the predefined counter styles are keywords */
	VALUES_CASE_FAMILIES,	/* a listed word alone in a comma-separated item is a keyword */
	VALUES_CASE_FONT,	/* keywords up to the size and line height, then families */
	VALUES_CASE_CONTAINER	/* the listed words up to a slash, then keywords */
};

/* What the identifiers in a function's or a block's arguments are. */
enum values_case_args {
	VALUES_CASE_ARGS_KEYWORDS,	/* all keywords */
	VALUES_CASE_ARGS_NAMES,		/* all names */
	VALUES_CASE_ARGS_FIRST,		/* the first argument a name, then keywords */
	VALUES_CASE_ARGS_COUNTER	/* the first argument a name, then predefined counter styles */
};

struct values_case_policy {
	const char *name;
	int kind;
	const char *const *words;
};

/* The properties whose values may name things; every other property's identifiers are keywords.
 * When a property that takes a name (an animation, a counter, a container, a font feature and so on) is added, add it here too:
 * a name left out of this table is written in lower case. */
static const struct values_case_policy values_case_policies[] = {
	{ "font-family", VALUES_CASE_FAMILIES, values_case_families },
	{ "font", VALUES_CASE_FONT, values_case_families },
	{ "animation-name", VALUES_CASE_LISTED, values_case_none },
	{ "animation", VALUES_CASE_LISTED, values_case_animation },
	{ "transition-property", VALUES_CASE_PROPERTIES, values_case_transition_property },
	{ "transition", VALUES_CASE_PROPERTIES, values_case_transition },
	{ "will-change", VALUES_CASE_LISTED, values_case_will_change },
	{ "counter-reset", VALUES_CASE_LISTED, values_case_none },
	{ "counter-increment", VALUES_CASE_LISTED, values_case_none },
	{ "counter-set", VALUES_CASE_LISTED, values_case_none },
	{ "list-style-type", VALUES_CASE_STYLES, values_case_none },
	{ "list-style", VALUES_CASE_STYLES, values_case_list_style },
	{ "container-name", VALUES_CASE_LISTED, values_case_none },
	{ "container", VALUES_CASE_CONTAINER, values_case_none },
	{ "view-transition-name", VALUES_CASE_LISTED, values_case_view_transition },
	{ "view-transition-class", VALUES_CASE_LISTED, values_case_none },
	{ "page", VALUES_CASE_LISTED, values_case_auto },
	{ "grid-row-start", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-row-end", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-column-start", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-column-end", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-row", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-column", VALUES_CASE_LISTED, values_case_grid_line },
	{ "grid-area", VALUES_CASE_LISTED, values_case_grid_line },
	{ NULL, VALUES_CASE_KEYWORDS, NULL }
};

/* Whether an identifier token is one of the words (a NULL-ended list). */
static int
values_case_word(
	const struct css_token *token,
	const char *const *words)
{
	size_t index;

	for (index = 0; words[index] != NULL; index++) {
		if (css_ident_equal(token, words[index]))
			return 1;
	}
	return 0;
}

/* Whether an identifier names a property, under its own name or an alias. */
static int
values_case_property(
	const struct css_token *token)
{
	uint16_t lower[64];
	size_t index;

	if (css_property_lookup(token) >= 0)
		return 1;
	if (token->length > sizeof(lower) / sizeof(lower[0]))
		return 0;
	for (index = 0; index < token->length; index++) {
		lower[index] = token->text[index];
		if (lower[index] >= 'A' && lower[index] <= 'Z')
			lower[index] = (uint16_t)(lower[index] + 0x20U);
	}
	return css_property_standard_name(lower, token->length) != NULL;
}

/* The index after the component that starts at a token: a whole function or block, or the token. */
static size_t
values_case_skip(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	size_t depth;

	depth = 0;
	do {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN ||
		    tokens[index].type == CSS_TOKEN_OPEN_SQUARE || tokens[index].type == CSS_TOKEN_OPEN_CURLY)
			depth++;
		else if (depth != 0 && (tokens[index].type == CSS_TOKEN_CLOSE_PAREN ||
		    tokens[index].type == CSS_TOKEN_CLOSE_SQUARE || tokens[index].type == CSS_TOKEN_CLOSE_CURLY))
			depth--;
		index++;
	} while (depth != 0 && index < count);
	return index;
}

/* The first token of a font shorthand's families: after its size and line height (count when it has none). */
static size_t
values_case_font_families(
	const struct css_token *tokens,
	size_t count)
{
	const struct css_token *token;
	size_t index;

	index = 0;
	while (index < count) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_PERCENTAGE || token->type == CSS_TOKEN_FUNCTION ||
		    (token->type == CSS_TOKEN_DIMENSION && !css_ident_equal(token, "deg") &&
		    !css_ident_equal(token, "grad") && !css_ident_equal(token, "rad") && !css_ident_equal(token, "turn")) ||
		    (token->type == CSS_TOKEN_IDENT && values_case_word(token, values_case_font_sizes))) {
			index = values_case_skip(tokens, count, index);
			while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
				index++;
			if (index < count && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
				index++;
				while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
					index++;
				if (index < count)
					index = values_case_skip(tokens, count, index);
			}
			return index;
		}
		index = values_case_skip(tokens, count, index);
	}
	return count;
}

/* Whether the top-level identifier at a token is alone in its comma-separated item (which starts at first at the earliest). */
static int
values_case_alone(
	const struct css_token *tokens,
	size_t count,
	size_t first,
	size_t index)
{
	size_t at;

	for (at = index; at > first && tokens[at - 1U].type == CSS_TOKEN_WHITESPACE; at--)
		continue;
	if (at > first && tokens[at - 1U].type != CSS_TOKEN_COMMA)
		return 0;
	for (at = index + 1U; at < count && tokens[at].type == CSS_TOKEN_WHITESPACE; at++)
		continue;
	return at >= count || tokens[at].type == CSS_TOKEN_COMMA || tokens[at].type == CSS_TOKEN_EOF;
}

/* Lowers the ASCII capitals of a span of units. */
static void
values_case_lower(
	uint16_t *units,
	size_t length)
{
	size_t index;

	for (index = 0; index < length; index++) {
		if (units[index] >= 'A' && units[index] <= 'Z')
			units[index] = (uint16_t)(units[index] + 0x20U);
	}
}

/*
 * Writes a declared value in the letter case other browsers serialize it
 * in: the units of its dimensions (40Q as 40q), the names of its functions
 * (RGB( as rgb(, a transform's axis in upper case as translateX() has it)
 * and its keywords (AUTO as auto) in lower case.  The identifiers that name
 * something (a font family, an animation, a counter, a grid line, a
 * property that does not exist) keep their case, and so do custom
 * identifiers (starting with --), anything written with an escape, and a
 * value that substitutes var(), env() or attr(), which is not parsed until
 * it is used.  *handled is 1 only when a letter changed.
 */
int
css_case_serialize(
	const uint16_t *name,
	size_t name_length,
	const uint16_t *units,
	size_t length,
	struct wb_units *out,
	int *handled)
{
	enum { VALUES_CASE_DEPTH = 16 };
	const struct values_case_policy *policy;
	const struct css_token *token;
	struct css_token *tokens;
	struct wb_arena arena;
	const char *standard;
	uint16_t *text;
	size_t count;
	size_t index;
	size_t first;
	size_t families;
	size_t depth;
	size_t args[VALUES_CASE_DEPTH];
	int modes[VALUES_CASE_DEPTH];
	int slash;
	int lower;
	int mode;
	int status;

	*handled = 0;
	wb_arena_init(&arena, 0);
	status = css_tokenize(&arena, units, length, &tokens, &count);
	if (status != 0)
		goto cleanup;

	/* A substitution keeps the whole value as written. */
	for (index = 0; index < count; index++) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(token, "var") || css_ident_equal(token, "env") || css_ident_equal(token, "attr") ||
		    css_ident_equal(token, "if")))
			goto cleanup;
	}

	/* The property's rule for its top-level identifiers. */
	standard = css_property_standard_name(name, name_length);
	for (policy = values_case_policies; policy->name != NULL; policy++) {
		if (standard != NULL ? strcmp(standard, policy->name) == 0 :
		    css_units_equal_ascii(name, name_length, policy->name))
			break;
	}
	families = policy->kind == VALUES_CASE_FONT ? values_case_font_families(tokens, count) : 0;

	/* The source, then each plainly written unit, function name and keyword lowered in place. */
	first = out->length;
	status = wb_units_append(out, units, length);
	if (status != 0)
		goto cleanup;
	text = out->data + first;
	depth = 0;
	slash = 0;
	for (index = 0; index < count; index++) {
		token = &tokens[index];
		if (token->source_end > length || token->source_end < token->source_start)
			continue;
		switch (token->type) {
		case CSS_TOKEN_DIMENSION:
			if (token->length != 0U && token->source_end - token->source_start > token->length &&
			    memcmp(units + token->source_end - token->length, token->text, token->length * sizeof(uint16_t)) == 0)
				values_case_lower(text + token->source_end - token->length, token->length);
			break;
		case CSS_TOKEN_URL:
			if (token->source_end - token->source_start >= 4U && units[token->source_start + 3U] == '(' &&
			    css_units_equal_ascii(units + token->source_start, 3, "url"))
				values_case_lower(text + token->source_start, 3);
			break;
		case CSS_TOKEN_FUNCTION:
			mode = values_case_word(token, values_case_name_functions) ? VALUES_CASE_ARGS_NAMES :
			    css_ident_equal(token, "counter") || css_ident_equal(token, "counters") ? VALUES_CASE_ARGS_COUNTER :
			    css_ident_equal(token, "reversed") || css_ident_equal(token, "paint") ? VALUES_CASE_ARGS_FIRST :
			    VALUES_CASE_ARGS_KEYWORDS;
			if (depth != 0 && depth <= VALUES_CASE_DEPTH && modes[depth - 1U] == VALUES_CASE_ARGS_NAMES)
				mode = VALUES_CASE_ARGS_NAMES;
			if (depth < VALUES_CASE_DEPTH) {
				modes[depth] = mode;
				args[depth] = 0;
			}
			depth++;
			if ((token->length < 2U || token->text[0] != '-' || token->text[1] != '-') &&
			    token->source_end - token->source_start == token->length + 1U &&
			    memcmp(units + token->source_start, token->text, token->length * sizeof(uint16_t)) == 0) {
				values_case_lower(text + token->source_start, token->length);
				if (values_case_word(token, values_case_axis_functions))
					text[token->source_start + token->length - 1U] =
					    (uint16_t)(text[token->source_start + token->length - 1U] - 0x20U);
			}
			break;
		case CSS_TOKEN_OPEN_PAREN:
		case CSS_TOKEN_OPEN_SQUARE:
		case CSS_TOKEN_OPEN_CURLY:
			if (depth < VALUES_CASE_DEPTH) {
				modes[depth] = token->type != CSS_TOKEN_OPEN_PAREN ||
				    (depth != 0 && modes[depth - 1U] == VALUES_CASE_ARGS_NAMES) ? VALUES_CASE_ARGS_NAMES : VALUES_CASE_ARGS_KEYWORDS;
				args[depth] = 0;
			}
			depth++;
			break;
		case CSS_TOKEN_CLOSE_PAREN:
		case CSS_TOKEN_CLOSE_SQUARE:
		case CSS_TOKEN_CLOSE_CURLY:
			if (depth != 0)
				depth--;
			break;
		case CSS_TOKEN_COMMA:
			if (depth != 0 && depth <= VALUES_CASE_DEPTH)
				args[depth - 1U]++;
			break;
		case CSS_TOKEN_DELIM:
			if (depth == 0 && token->delim == '/')
				slash = 1;
			break;
		case CSS_TOKEN_IDENT:
			/* A custom identifier, and one written with an escape, keep their case. */
			if ((token->length >= 2U && token->text[0] == '-' && token->text[1] == '-') ||
			    token->source_end - token->source_start != token->length ||
			    memcmp(units + token->source_start, token->text, token->length * sizeof(uint16_t)) != 0)
				break;
			if (depth > VALUES_CASE_DEPTH) {
				lower = 0;
			} else if (depth != 0) {
				mode = modes[depth - 1U];
				lower = mode == VALUES_CASE_ARGS_KEYWORDS ||
				    (mode == VALUES_CASE_ARGS_FIRST && args[depth - 1U] != 0) ||
				    (mode == VALUES_CASE_ARGS_COUNTER && args[depth - 1U] != 0 &&
				    values_case_word(token, values_case_counter_styles));
			} else if (policy->kind == VALUES_CASE_FAMILIES ||
			    (policy->kind == VALUES_CASE_FONT && index >= families)) {
				lower = values_case_alone(tokens, count, families, index) &&
				    (values_case_word(token, policy->words) || values_case_word(token, values_case_wide));
			} else {
				lower = policy->kind == VALUES_CASE_KEYWORDS || policy->kind == VALUES_CASE_FONT ||
				    (policy->kind == VALUES_CASE_CONTAINER && slash) ||
				    values_case_word(token, values_case_wide) || values_case_word(token, policy->words) ||
				    (policy->kind == VALUES_CASE_PROPERTIES && values_case_property(token)) ||
				    (policy->kind == VALUES_CASE_STYLES && values_case_word(token, values_case_counter_styles));
			}
			if (lower && !css_ident_equal(token, "nan"))
				values_case_lower(text + token->source_start, token->length);
			break;
		default:
			break;
		}
	}
	if (memcmp(text, units, length * sizeof(uint16_t)) != 0)
		*handled = 1;
	else
		out->length = first;

cleanup:
	/* No tokenizer source slice survives its arena. */
	wb_arena_release(&arena);
	return status;
}

/*
 * Reads the share of -webkit-cross-fade()'s second image: one percentage or number, held within 0 and 1.  The tokens
 * are the whole last argument; EINVAL when it is not one of those alone.
 */
int
css_cross_fade_share(
	const struct css_token *tokens,
	size_t count,
	double *share)
{
	const struct css_token *number;
	double value;
	size_t first;
	size_t end;

	/* One token between the whitespace. */
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	end = count;
	while (end > first && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	if (end != first + 1U)
		return EINVAL;

	/* A percentage or a number. */
	number = &tokens[first];
	if (number->type == CSS_TOKEN_PERCENTAGE)
		value = number->number / 100.0;
	else if (number->type == CSS_TOKEN_NUMBER)
		value = number->number;
	else
		return EINVAL;
	if (!(value > 0.0))
		value = 0.0;
	if (value > 1.0)
		value = 1.0;

	/* Succeeded: the share. */
	*share = value;
	return 0;
}

/*
 * Appends a number of a color's computed value: six significant digits, no trailing zeros, never an exponent, and -0 as 0.
 */
int
css_color_number_append(
	double value,
	struct wb_units *out)
{
	char text[400];
	double magnitude;
	char *end;
	int decimals;
	int same;

	/* Six significant digits, written out without an exponent. */
	snprintf(text, sizeof(text), "%.6g", value);
	if (strchr(text, 'e') != NULL) {
		magnitude = floor(log10(fabs(value)));
		decimals = (int)fmin(fmax(5.0 - magnitude, 0.0), 40.0);
		snprintf(text, sizeof(text), "%.*f", decimals, value);

		/* The zeros after the point go, and the point with them. */
		if (strchr(text, '.') != NULL) {
			end = text + strlen(text);
			while (end[-1] == '0')
				*--end = '\0';
			if (end[-1] == '.')
				*--end = '\0';
		}
	}

	/* -0 is 0. */
	same = strcmp(text, "-0");
	if (same == 0)
		return values_ascii_append("0", out);
	return values_ascii_append(text, out);
}

/*
 * Writes the computed text of a style's color in the space it was written in, when the style has it: the property's slot and
 * the 8-bit color it has, or with current the color property's (currentcolor).  A node whose 8-bit color is not the one the
 * style has is stale, and nothing is written.
 */
int
css_computed_spaced_color(
	const struct css_style *style,
	int slot,
	uint32_t color,
	int current,
	struct wb_units *out,
	int *handled)
{
	const struct css_spaced_color *node;
	int error;

	/* The node of the property (or of color for currentcolor), of the color the style has. */
	*handled = 0;
	if (current) {
		slot = CSS_COLOR_SLOT_COLOR;
		color = style->color;
	}
	node = style->spaced_colors;
	while (node != NULL && node->slot != slot)
		node = node->next;
	if (node == NULL || node->packed != color || node->space < 0)
		return 0;

	/* The color in its space. */
	error = css_spaced_color_text(node, out);
	if (error != 0)
		return error;

	/* Succeeded: the color is written. */
	*handled = 1;
	return 0;
}

/*
 * Writes a color in the space it was written in, as a computed value does: the space's own function or color() naming
 * it, none for a missing component, and the alpha after a slash unless it is one.
 */
int
css_spaced_color_text(
	const struct css_spaced_color *node,
	struct wb_units *out)
{
	static const char *const functions[4] = { "lab(", "lch(", "oklab(", "oklch(" };
	static const int spaces[4] = { CSS_COLOR_SPACE_LAB, CSS_COLOR_SPACE_LCH, CSS_COLOR_SPACE_OKLAB, CSS_COLOR_SPACE_OKLCH };
	const char *function;
	size_t index;
	int error;

	/* The function: the space's own, or color() naming it. */
	function = NULL;
	for (index = 0; index < 4U; index++) {
		if (node->space == spaces[index])
			function = functions[index];
	}
	if (function != NULL) {
		error = values_ascii_append(function, out);
	} else {
		error = values_ascii_append("color(", out);
		if (error == 0)
			error = values_ascii_append(css_color_space_name(node->space), out);
		if (error == 0)
			error = values_ascii_append(" ", out);
	}

	/* The three components, none for a missing one. */
	for (index = 0; index < 3U && error == 0; index++) {
		if (index != 0U)
			error = values_ascii_append(" ", out);
		if (error != 0)
			break;
		if (node->none & (1U << index))
			error = values_ascii_append("none", out);
		else
			error = css_color_number_append(node->c[index], out);
	}

	/* The alpha after a slash, unless it is one. */
	if (error == 0 && (node->none & (1U << 3))) {
		error = values_ascii_append(" / none", out);
	} else if (error == 0 && node->alpha != 1.0) {
		error = values_ascii_append(" / ", out);
		if (error == 0)
			error = css_color_number_append(node->alpha, out);
	}
	if (error == 0)
		error = values_ascii_append(")", out);
	if (error != 0)
		return error;

	/* Succeeded: the color is written. */
	return 0;
}

/* Appends text as a quoted CSS string: the quote and the backslash escaped, a control as its code point. */
static int
values_quoted_append(
	struct wb_units *out,
	const uint16_t *text,
	size_t length)
{
	char escape[16];
	uint16_t unit;
	size_t index;
	int error;

	error = filter_append(out, "\"", 1);
	for (index = 0; index < length && error == 0; index++) {
		unit = text[index];
		if (unit == 0) {
			unit = 0xfffdU;
			error = wb_units_append(out, &unit, 1U);
		} else if ((unit >= 0x01U && unit <= 0x1fU) || unit == 0x7fU) {
			snprintf(escape, sizeof(escape), "\\%x ", (unsigned)unit);
			error = filter_append(out, escape, strlen(escape));
		} else {
			if (unit == '"' || unit == '\\')
				error = filter_append(out, "\\", 1);
			if (error == 0)
				error = wb_units_append(out, &unit, 1U);
		}
	}
	if (error == 0)
		error = filter_append(out, "\"", 1);
	return error;
}

/* Tells whether an unquoted family name of an @font-palette-values rule is a generic family's or a CSS-wide keyword. */
int
css_palette_name_reserved(
	const uint16_t *units,
	size_t length)
{
	static const char *const reserved[] = {
		"serif", "sans-serif", "cursive", "fantasy", "monospace", "system-ui", "math", "default",
		"inherit", "initial", "unset", "revert", "revert-layer", NULL
	};
	size_t index;
	int same;

	/* Each of the names, ignoring ASCII case. */
	for (index = 0; reserved[index] != NULL; index++) {
		same = css_units_equal_ascii(units, length, reserved[index]);
		if (same)
			return 1;
	}

	/* An author's name. */
	return 0;
}

/*
 * Writes a family name of an @font-palette-values rule as CSSOM shows it: as it is when it reads back as one identifier
 * that names a family, else as a string.
 */
int
css_palette_family_write(
	const struct vm_string *family,
	struct wb_units *out)
{
	struct wb_units name;
	struct wb_units identifier;
	uint16_t unit;
	size_t index;
	int reserved;
	int plain;
	int error;

	/* The name's units, and what they are written as as an identifier. */
	wb_units_init(&name);
	wb_units_init(&identifier);
	error = 0;
	for (index = 0; index < family->length && error == 0; index++) {
		unit = vm_string_at(family, index);
		error = wb_units_append(&name, &unit, 1U);
	}
	if (error == 0 && name.length != 0U)
		error = css_serialize_ident_units(name.data, name.length, &identifier);

	/* The name as it is when nothing needs an escape and it is no reserved word. */
	plain = 0;
	if (error == 0 && name.length != 0U && identifier.length == name.length) {
		plain = memcmp(identifier.data, name.data, name.length * sizeof(*name.data)) == 0;
		reserved = css_palette_name_reserved(name.data, name.length);
		if (reserved)
			plain = 0;
	}
	if (error == 0) {
		if (plain)
			error = wb_units_append(out, name.data, name.length);
		else
			error = values_quoted_append(out, name.data, name.length);
	}
	wb_units_release(&name);
	wb_units_release(&identifier);

	/* Succeeded unless memory ran out. */
	return error;
}

/*
 * Whether a color function's specified value is written as rgb(): rgb(),
 * rgba(), hsl(), hsla() and hwb(), but not their relative colors.  The other
 * spaces keep their own form, and light-dark() and color-mix() stay functions.
 */
static int
values_color_written_as_rgb(
	const struct css_token *tokens,
	size_t count)
{
	const struct values_color_function *function;

	function = values_color_function_find(&tokens[0]);
	if (function == NULL || (function->kind != VALUES_COLOR_LEGACY && function->space != CSS_COLOR_SPACE_HWB))
		return 0;
	return !values_color_relative(tokens, count);
}

/* Appends a name in ASCII lower case. */
static int
values_lower_append(
	const uint16_t *text,
	size_t length,
	struct wb_units *out)
{
	uint16_t unit;
	size_t index;
	int error;

	for (index = 0; index < length; index++) {
		unit = text[index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		error = wb_units_append(out, &unit, 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the name is appended. */
	return 0;
}

/*
 * Writes a relative color: the function's name, from, the origin color as a color is written, and the rest as written (color()'s
 * xyz by its own name).
 */
static int
values_relative_write(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	const struct values_color_function *function,
	struct wb_units *out)
{
	size_t index;
	size_t space;
	size_t used;
	size_t copied;
	int same;
	int error;

	/* The origin, after from. */
	index = values_skip_space(tokens, count, 1);
	index = values_skip_space(tokens, count, index + 1U);
	if (index + 1U >= count)
		return ENOTSUP;
	used = 1;
	if (tokens[index].type == CSS_TOKEN_FUNCTION)
		used = values_function_length(tokens + index, count - 1U - index);

	/* The name and the origin. */
	error = values_lower_append(tokens[0].text, tokens[0].length, out);
	if (error == 0)
		error = values_ascii_append("(from ", out);
	if (error == 0)
		error = values_color_write(units, tokens + index, used, out);
	if (error != 0)
		return error;
	index += used;
	copied = tokens[index - 1U].source_end;

	/* color() names xyz's space xyz-d65. */
	if (function->kind == VALUES_COLOR_SPACED) {
		space = values_skip_space(tokens, count, index);
		same = 0;
		if (space < count && tokens[space].type == CSS_TOKEN_IDENT)
			same = css_ident_equal(&tokens[space], "xyz");
		if (same) {
			error = wb_units_append(out, units + copied, tokens[space].source_start - copied);
			if (error == 0)
				error = values_ascii_append("xyz-d65", out);
			if (error != 0)
				return error;
			copied = tokens[space].source_end;
		}
	}

	/* Succeeded or out of memory: the rest, to the closing parenthesis. */
	error = wb_units_append(out, units + copied, tokens[count - 1U].source_end - copied);
	return error;
}

/*
 * Writes lab(), lch(), oklab(), oklch() or color(): each component read and held as the color's, none kept, a calculation of the
 * four lab forms as calc(), and the alpha only when it is not one.
 */
static int
values_spaced_write(
	const struct css_token *tokens,
	size_t count,
	const struct values_color_function *function,
	struct wb_units *out)
{
	struct values_color_layout layout;
	size_t index;
	size_t made;
	double value;
	double percent;
	int space;
	int hue;
	int missing;
	int calculated;
	int error;

	/* The name, and color()'s space by its own name. */
	error = values_lower_append(tokens[0].text, tokens[0].length, out);
	if (error == 0)
		error = values_ascii_append("(", out);
	index = values_skip_space(tokens, count, 1);
	space = function->space;
	if (function->kind == VALUES_COLOR_SPACED) {
		if (index >= count || values_color_space(&tokens[index], &space) != 0)
			return ENOTSUP;
		if (error == 0)
			error = values_ascii_append(css_color_space_name(space), out);
		if (error == 0)
			error = values_ascii_append(" ", out);
		index = values_skip_space(tokens, count, index + 1U);
	}

	/* The three components and the alpha, which follows a slash. */
	values_color_layout_of(space, &layout);
	made = 0;
	while (error == 0 && index < count && tokens[index].type != CSS_TOKEN_CLOSE_PAREN) {
		if (made == 3) {
			if (tokens[index].type != CSS_TOKEN_DELIM || tokens[index].delim != '/')
				return ENOTSUP;
			index = values_skip_space(tokens, count, index + 1U);
		}
		if (made > 3 || index >= count)
			return ENOTSUP;
		percent = 1.0;
		hue = 0;
		if (made < 3) {
			percent = layout.percent[made];
			hue = layout.hue == (int)made;
		}
		calculated = css_is_math_function(&tokens[index]);
		error = values_color_component(tokens, count, &index, percent, hue, &value, &missing);
		if (error != 0)
			return ENOTSUP;
		if (made < 3)
			value = values_color_hold(&layout, made, value);
		else
			value = fmin(fmax(value, 0.0), 1.0);
		index = values_skip_space(tokens, count, index);

		/* The alpha of one is not written. */
		if (made == 3 && !missing && !calculated && value == 1.0) {
			made++;
			continue;
		}
		if (made == 3)
			error = values_ascii_append(" / ", out);
		else if (made != 0)
			error = values_ascii_append(" ", out);
		made++;
		if (error != 0)
			break;
		if (missing) {
			error = values_ascii_append("none", out);
		} else if (calculated && function->kind == VALUES_COLOR_MODERN) {
			error = values_ascii_append("calc(", out);
			if (error == 0)
				error = css_color_number_append(value, out);
			if (error == 0)
				error = values_ascii_append(")", out);
		} else {
			error = css_color_number_append(value, out);
		}
	}
	if (error == 0)
		error = values_ascii_append(")", out);

	/* Succeeded or out of memory. */
	return error;
}

/*
 * Finds the color and the percentage (-1 when absent) of one argument of color-mix(); ENOTSUP for a calculated percentage,
 * which stays as written.
 */
static int
values_mix_side(
	const struct css_token *tokens,
	size_t count,
	size_t *start,
	size_t *length,
	double *percent)
{
	size_t first;
	size_t used;
	size_t rest;
	int calculated;

	*percent = -1.0;
	first = values_skip_space(tokens, count, 0);
	if (first >= count)
		return ENOTSUP;
	calculated = css_is_math_function(&tokens[first]);
	if (calculated)
		return ENOTSUP;

	/* The percentage before the color, or after it. */
	if (tokens[first].type == CSS_TOKEN_PERCENTAGE) {
		*percent = tokens[first].number;
		first = values_skip_space(tokens, count, first + 1U);
		if (first >= count)
			return ENOTSUP;
		used = values_function_length(tokens + first, count - first);
	} else {
		used = values_function_length(tokens + first, count - first);
		rest = values_skip_space(tokens, count, first + used);
		if (rest < count) {
			if (tokens[rest].type != CSS_TOKEN_PERCENTAGE)
				return ENOTSUP;
			*percent = tokens[rest].number;
		}
	}
	*start = first;
	*length = used;

	/* Succeeded: the color and its percentage. */
	return 0;
}

/*
 * Writes color-mix(): the method unless it is oklab (and the hue method unless shorter), then each color with its percentage
 * after it; neither percentage when both are absent or halves, and both when one is given.
 */
static int
values_mix_write(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out)
{
	size_t starts[3];
	size_t ends[3];
	size_t colors[2];
	size_t lengths[2];
	double percents[2];
	size_t parts;
	size_t part;
	size_t side;
	size_t at;
	int space;
	int hue;
	int error;

	/* The arguments, and the method when there is one. */
	error = values_mix_split(tokens, count, starts, ends, &parts);
	if (error != 0 || parts < 2U)
		return ENOTSUP;
	error = values_ascii_append("color-mix(", out);
	if (error != 0)
		return error;
	if (parts == 3U) {
		at = values_skip_space(tokens, ends[0], starts[0]);
		error = css_color_method(tokens, ends[0], &at, &space, &hue);
		if (error != 0)
			return ENOTSUP;
		if (space != CSS_COLOR_SPACE_OKLAB) {
			error = values_ascii_append("in ", out);
			if (error == 0)
				error = values_ascii_append(css_color_space_name(space), out);
			if (error == 0 && hue != CSS_HUE_SHORTER) {
				error = values_ascii_append(" ", out);
				if (error == 0)
					error = values_ascii_append(css_hue_method_name(hue), out);
				if (error == 0)
					error = values_ascii_append(" hue", out);
			}
			if (error == 0)
				error = values_ascii_append(", ", out);
			if (error != 0)
				return error;
		}
	}

	/* The colors and their percentages. */
	for (side = 0; side < 2U; side++) {
		part = parts - 2U + side;
		error = values_mix_side(tokens + starts[part], ends[part] - starts[part], &colors[side], &lengths[side], &percents[side]);
		if (error != 0)
			return error;
		colors[side] += starts[part];
	}

	/* One percentage gives the other; halves are written as none. */
	if (percents[0] >= 0.0 && percents[1] < 0.0)
		percents[1] = 100.0 - percents[0];
	else if (percents[1] >= 0.0 && percents[0] < 0.0)
		percents[0] = 100.0 - percents[1];
	if (percents[0] == 50.0 && percents[1] == 50.0) {
		percents[0] = -1.0;
		percents[1] = -1.0;
	}

	/* Each color as a color is written, then its percentage. */
	for (side = 0; side < 2U; side++) {
		if (side != 0U) {
			error = values_ascii_append(", ", out);
			if (error != 0)
				return error;
		}
		error = values_color_write(units, tokens + colors[side], lengths[side], out);
		if (error == 0 && percents[side] >= 0.0) {
			error = values_ascii_append(" ", out);
			if (error == 0)
				error = css_color_number_append(percents[side], out);
			if (error == 0)
				error = values_ascii_append("%", out);
		}
		if (error != 0)
			return error;
	}

	/* Succeeded or out of memory: the closing parenthesis. */
	error = values_ascii_append(")", out);
	return error;
}

/*
 * Writes a color's declared value as other browsers serialize it (CSS Color 4 and 5): hex, rgb(), hsl() and hwb() as rgb(), a
 * name in lower case, the other color functions in their own forms.  ENOTSUP for what stays as written.
 */
static int
values_color_write(
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out)
{
	const struct values_color_function *function;
	char text[48];
	uint32_t color;
	int as_rgb;
	int relative;
	int same;
	int error;

	/* The color without the whitespace around it. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0)
		return ENOTSUP;

	/* A hex color as rgb(), a name (currentcolor too) in lower case. */
	if (count == 1U && tokens[0].type == CSS_TOKEN_HASH) {
		error = values_hex_color(tokens[0].text, tokens[0].length, &color);
		if (error != 0)
			return ENOTSUP;
		values_color_text(color, text, sizeof(text));
		error = values_ascii_append(text, out);
		return error;
	}
	if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
		error = values_lower_append(tokens[0].text, tokens[0].length, out);
		return error;
	}

	/* A color function, closed. */
	if (tokens[0].type != CSS_TOKEN_FUNCTION || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return ENOTSUP;
	function = values_color_function_find(&tokens[0]);
	if (function == NULL)
		return ENOTSUP;

	/* rgb(), hsl() and hwb() as rgb(). */
	as_rgb = values_color_written_as_rgb(tokens, count);
	if (as_rgb) {
		error = css_parse_color(tokens, count, &color);
		if (error != 0)
			return ENOTSUP;
		values_color_text(color, text, sizeof(text));
		error = values_ascii_append(text, out);
		return error;
	}

	/* A relative color, a space's function, color-mix() or contrast-color(). */
	relative = values_color_relative(tokens, count);
	if (relative && function->kind != VALUES_COLOR_OTHER) {
		error = values_relative_write(units, tokens, count, function, out);
		return error;
	}
	if (function->kind == VALUES_COLOR_MODERN || function->kind == VALUES_COLOR_SPACED) {
		error = values_spaced_write(tokens, count, function, out);
		return error;
	}
	same = css_ident_equal(&tokens[0], "color-mix");
	if (same) {
		error = values_mix_write(units, tokens, count, out);
		return error;
	}
	same = css_ident_equal(&tokens[0], "contrast-color");
	if (!same)
		return ENOTSUP;
	error = values_ascii_append("contrast-color(", out);
	if (error == 0)
		error = values_color_write(units, tokens + 1, count - 2U, out);
	if (error == 0)
		error = values_ascii_append(")", out);

	/* Succeeded or out of memory. */
	return error;
}

/*
 * Writes the color function at the start of the tokens (count its length) into out, when it is a color: light-dark() stays,
 * its colors written one by one.  ENOTSUP, with out empty, for anything else.
 */
static int
values_color_piece(
	struct wb_arena *arena,
	const uint16_t *units,
	const struct css_token *tokens,
	size_t count,
	struct wb_units *out)
{
	const struct values_color_function *function;
	struct css_token *copy;
	uint32_t color;
	int same;
	int error;

	/* A color function other than light-dark(), closed. */
	function = values_color_function_find(&tokens[0]);
	if (function == NULL || count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return ENOTSUP;
	same = css_ident_equal(&tokens[0], "light-dark");
	if (same)
		return ENOTSUP;

	/* It must be a color, with a color in the place of each currentcolor it computes with. */
	copy = wb_arena_alloc(arena, count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, tokens, count * sizeof(*copy));
	error = css_current_color_tokens(arena, copy, count, 0xff000000U, NULL);
	if (error != 0)
		return error;
	error = css_parse_color(copy, count, &color);
	if (error != 0)
		return ENOTSUP;

	/* Written anew; what stays as written leaves nothing. */
	error = values_color_write(units, tokens, count, out);
	if (error == ENOTSUP)
		out->length = 0;

	/* Succeeded, or why it stays. */
	return error;
}

/*
 * Writes a declared value with its colors and addresses as other browsers
 * serialize them: a hex color, rgb(), rgba(), hsl(), hsla() and hwb() as rgb(r, g, b)
 * or rgba(r, g, b, a), the other color functions in their own forms (values_color_write;
 * inside light-dark() too), and an address (url(a.png), url('a.png'), and a bare
 * string an image-set() offers) as url("a.png").  A named color is kept, and so
 * is a value that substitutes var(), env() or attr(), which is not parsed until
 * it is used.  *handled is 1 only when the text changed.
 */
int
css_color_url_serialize(
	const uint16_t *units,
	size_t length,
	struct wb_units *out,
	int *handled)
{
	enum { VALUES_URL_DEPTH = 16 };
	const struct css_token *token;
	struct css_token *tokens;
	struct wb_arena arena;
	struct wb_units piece;
	char color_text[48];
	uint32_t color;
	size_t count;
	size_t index;
	size_t used;
	size_t inner;
	size_t first;
	size_t copied;
	size_t start;
	size_t end;
	size_t depth;
	int images[VALUES_URL_DEPTH];
	int option;
	int status;

	*handled = 0;
	wb_arena_init(&arena, 0);
	wb_units_init(&piece);
	status = css_tokenize(&arena, units, length, &tokens, &count);
	if (status != 0)
		goto cleanup;

	/* A substitution keeps the whole value as written. */
	for (index = 0; index < count; index++) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(token, "var") || css_ident_equal(token, "env") || css_ident_equal(token, "attr")))
			goto cleanup;
	}

	/* The source between the pieces written anew is copied as it is. */
	first = out->length;
	copied = 0;
	depth = 0;
	option = 0;
	for (index = 0; index < count && status == 0; index++) {
		token = &tokens[index];
		if (token->source_start < copied || token->source_end > length || token->source_end < token->source_start)
			continue;
		start = token->source_start;
		end = 0;
		piece.length = 0;
		used = 1;
		switch (token->type) {
		case CSS_TOKEN_HASH:
			if (values_hex_color(token->text, token->length, &color) == 0) {
				values_color_text(color, color_text, sizeof(color_text));
				status = values_ascii_append(color_text, &piece);
				if (status == 0)
					end = token->source_end;
			}
			break;
		case CSS_TOKEN_URL:
			end = token->source_end;
			break;
		case CSS_TOKEN_STRING:
			/* A string that starts one of an image-set()'s options is its address. */
			if (option && depth != 0 && depth <= VALUES_URL_DEPTH && images[depth - 1U])
				end = token->source_end;
			break;
		case CSS_TOKEN_FUNCTION:
			used = values_function_length(tokens + index, count - index);

			/* A color function is written whole; light-dark() stays a function, and the colors inside it are written. */
			status = values_color_piece(&arena, units, tokens + index, used, &piece);
			if (status == 0) {
				end = tokens[index + used - 1U].source_end;
				break;
			}
			if (status != ENOTSUP)
				break;
			status = 0;
			if (css_ident_equal(token, "url")) {
				/* url("a.png"): the string alone, between optional whitespace. */
				inner = index + 1U;
				while (inner < index + used && tokens[inner].type == CSS_TOKEN_WHITESPACE)
					inner++;
				if (inner < index + used && tokens[inner].type == CSS_TOKEN_STRING) {
					token = &tokens[inner];
					inner++;
					while (inner < index + used && tokens[inner].type == CSS_TOKEN_WHITESPACE)
						inner++;
					if (inner + 1U == index + used && tokens[inner].type == CSS_TOKEN_CLOSE_PAREN) {
						end = tokens[inner].source_end;
						break;
					}
				}
				token = &tokens[index];
			}
			used = 1;
			break;
		default:
			break;
		}

		/* The nesting, and whether the next argument starts an option. */
		if (end == 0) {
			if (token->type == CSS_TOKEN_FUNCTION || token->type == CSS_TOKEN_OPEN_PAREN ||
			    token->type == CSS_TOKEN_OPEN_SQUARE || token->type == CSS_TOKEN_OPEN_CURLY) {
				if (depth < VALUES_URL_DEPTH)
					images[depth] = token->type == CSS_TOKEN_FUNCTION &&
					    (css_ident_equal(token, "image-set") || css_ident_equal(token, "-webkit-image-set"));
				depth++;
				option = 1;
			} else if (token->type == CSS_TOKEN_CLOSE_PAREN || token->type == CSS_TOKEN_CLOSE_SQUARE ||
			    token->type == CSS_TOKEN_CLOSE_CURLY) {
				if (depth != 0)
					depth--;
				option = 0;
			} else if (token->type == CSS_TOKEN_COMMA) {
				option = 1;
			} else if (token->type != CSS_TOKEN_WHITESPACE) {
				option = 0;
			}
			continue;
		}
		option = 0;

		/* The source before the piece, then the piece in its new form. */
		status = wb_units_append(out, units + copied, start - copied);
		if (status != 0)
			break;
		if (piece.length != 0U) {
			status = wb_units_append(out, piece.data, piece.length);
		} else {
			status = filter_append(out, "url(", 4);
			if (status == 0)
				status = values_quoted_append(out, token->text, token->length);
			if (status == 0)
				status = filter_append(out, ")", 1);
		}
		copied = end;
		index += used - 1U;
	}
	if (status == 0 && out->length != first)
		status = wb_units_append(out, units + copied, length - copied);
	if (status != 0)
		goto cleanup;
	if (out->length != first && (out->length - first != length ||
	    memcmp(out->data + first, units, length * sizeof(uint16_t)) != 0))
		*handled = 1;
	else
		out->length = first;

cleanup:
	/* No tokenizer source slice survives its arena. */
	wb_units_release(&piece);
	wb_arena_release(&arena);
	return status;
}

/*
 * Serializes quirks-mode unitless lengths and hashless hex colors of one
 * property value into standard px and rgb() tokens (leaving values with
 * var()/env()/attr() untouched).  Reports 0 with *handled set when rewritten.
 */
int
css_quirks_value_serialize(
	const uint16_t *name,
	size_t name_length,
	const uint16_t *units,
	size_t length,
	struct wb_units *out,
	int *handled)
{
	struct css_token name_token;
	struct css_token *tokens;
	const struct css_token *token;
	struct wb_arena arena;
	uint16_t hex[6];
	char color_text[48];
	uint32_t color;
	size_t hex_length;
	size_t count;
	size_t index;
	size_t first;
	size_t copied;
	size_t depth;
	int in_rect;
	int property;
	int kind;
	int status;

	/* Only properties with a quirks length or color rule can change. */
	*handled = 0;
	memset(&name_token, 0, sizeof(name_token));
	name_token.type = CSS_TOKEN_IDENT;
	name_token.text = name;
	name_token.length = name_length;
	property = css_property_lookup(&name_token);
	kind = values_quirks_kind(property);
	if (kind == 0)
		return 0;

	/* Tokenizes the value in a local arena. */
	wb_arena_init(&arena, 0);
	status = css_tokenize(&arena, units, length, &tokens, &count);
	if (status != 0)
		goto cleanup;

	/* A substitution keeps the whole value as written. */
	for (index = 0; index < count; index++) {
		token = &tokens[index];
		if (token->type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(token, "var") || css_ident_equal(token, "env") || css_ident_equal(token, "attr")))
			goto cleanup;
	}

	/* Rewrites top-level unitless lengths (or rect() arguments for clip) and hashless colors. */
	first = out->length;
	copied = 0;
	depth = 0;
	in_rect = 0;
	for (index = 0; index < count && status == 0; index++) {
		token = &tokens[index];
		if (token->source_start < copied || token->source_end > length || token->source_end < token->source_start)
			continue;
		if (token->type == CSS_TOKEN_FUNCTION || token->type == CSS_TOKEN_OPEN_PAREN ||
		    token->type == CSS_TOKEN_OPEN_SQUARE || token->type == CSS_TOKEN_OPEN_CURLY) {
			if (depth == 0 && kind == 2 && token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "rect"))
				in_rect = 1;
			depth++;
			continue;
		}
		if (token->type == CSS_TOKEN_CLOSE_PAREN || token->type == CSS_TOKEN_CLOSE_SQUARE ||
		    token->type == CSS_TOKEN_CLOSE_CURLY) {
			if (depth != 0)
				depth--;
			if (depth == 0)
				in_rect = 0;
			continue;
		}
		if (((kind == 1 && depth == 0) || (kind == 2 && depth == 1 && in_rect)) &&
		    token->type == CSS_TOKEN_NUMBER) {
			status = wb_units_append(out, units + copied, token->source_end - copied);
			if (status == 0)
				status = filter_append(out, "px", 2);
			copied = token->source_end;
		} else if (kind == 3 && depth == 0 && values_quirks_hex_digits(token, hex, &hex_length) &&
		    values_hex_color(hex, hex_length, &color) == 0) {
			values_color_text(color, color_text, sizeof(color_text));
			status = wb_units_append(out, units + copied, token->source_start - copied);
			if (status == 0)
				status = filter_append(out, color_text, strlen(color_text));
			copied = token->source_end;
		}
	}
	if (status == 0 && out->length != first) {
		status = wb_units_append(out, units + copied, length - copied);
		if (status == 0)
			*handled = 1;
	}

cleanup:
	/* Releases the local tokenizer arena. */
	wb_arena_release(&arena);
	return status;
}

/* Parses one text-decoration-line value with the production CSS tokenizer. */
int
css_decoration_line_parse(
	const uint16_t *units,
	size_t length,
	int *lines)
{
	struct css_value value;
	struct css_token *tokens;
	struct wb_arena arena;
	size_t count;
	size_t start;
	size_t end;
	int error;

	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error;
	}
	if (count == 0U) {
		wb_arena_release(&arena);
		return EINVAL;
	}
	start = 0;
	end = count - 1U;
	while (start < end && tokens[start].type == CSS_TOKEN_WHITESPACE)
		start++;
	while (end > start && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	if (start == end)
		error = EINVAL;
	else
		error = values_decoration_line(tokens + start, end - start, &value);
	if (error == 0)
		*lines = value.keyword;
	wb_arena_release(&arena);
	return error;
}

/* Writes the specified decoration lines in CSS's canonical grammar order. */
int
css_decoration_line_serialize(
	int lines,
	struct wb_units *out)
{
	static const struct {
		int bit;
		const char *name;
	} names[] = {
		{ CSS_DECORATION_UNDERLINE, "underline" },
		{ CSS_DECORATION_OVERLINE, "overline" },
		{ CSS_DECORATION_LINE_THROUGH, "line-through" },
		{ CSS_DECORATION_BLINK, "blink" }
	};
	const char *single;
	size_t index;
	int written;
	int error;

	single = NULL;
	if (lines == 0)
		single = "none";
	if (lines == CSS_DECORATION_SPELLING_ERROR)
		single = "spelling-error";
	if (lines == CSS_DECORATION_GRAMMAR_ERROR)
		single = "grammar-error";
	if (single != NULL)
		return wb_utf8_to_units((const unsigned char *)single, strlen(single), out);

	written = 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if ((lines & names[index].bit) == 0)
			continue;
		if (written) {
			error = wb_utf8_to_units((const unsigned char *)" ", 1, out);
			if (error != 0)
				return error;
		}
		error = wb_utf8_to_units((const unsigned char *)names[index].name, strlen(names[index].name), out);
		if (error != 0)
			return error;
		written = 1;
	}

	/* Succeeded: ordinary line names have one canonical order. */
	return 0;
}

/* The physical property whose grammar a logical side or size takes (other properties their own). */
static int
values_physical_grammar(
	int property)
{
	/* Each logical group, by its first physical property. */
	if (property >= CSS_PROP_PADDING_INLINE_START && property <= CSS_PROP_PADDING_BLOCK_END)
		return CSS_PROP_PADDING_TOP;
	if (property >= CSS_PROP_INSET_INLINE_START && property <= CSS_PROP_INSET_BLOCK_END)
		return CSS_PROP_TOP;
	if (property >= CSS_PROP_SCROLL_MARGIN_INLINE_START && property <= CSS_PROP_SCROLL_MARGIN_BLOCK_END)
		return CSS_PROP_SCROLL_MARGIN_TOP;
	if (property >= CSS_PROP_SCROLL_PADDING_INLINE_START && property <= CSS_PROP_SCROLL_PADDING_BLOCK_END)
		return CSS_PROP_SCROLL_PADDING_TOP;
	if (property == CSS_PROP_CONTAIN_INTRINSIC_INLINE_SIZE || property == CSS_PROP_CONTAIN_INTRINSIC_BLOCK_SIZE)
		return CSS_PROP_CONTAIN_INTRINSIC_WIDTH;
	if (property >= CSS_PROP_BORDER_INLINE_START_WIDTH && property <= CSS_PROP_BORDER_BLOCK_END_WIDTH)
		return CSS_PROP_BORDER_TOP_WIDTH;
	if (property >= CSS_PROP_BORDER_INLINE_START_STYLE && property <= CSS_PROP_BORDER_BLOCK_END_STYLE)
		return CSS_PROP_BORDER_TOP_STYLE;
	if (property >= CSS_PROP_BORDER_INLINE_START_COLOR && property <= CSS_PROP_BORDER_BLOCK_END_COLOR)
		return CSS_PROP_BORDER_TOP_COLOR;
	if (property == CSS_PROP_INLINE_SIZE || property == CSS_PROP_BLOCK_SIZE)
		return CSS_PROP_WIDTH;
	if (property == CSS_PROP_MIN_INLINE_SIZE || property == CSS_PROP_MIN_BLOCK_SIZE)
		return CSS_PROP_MIN_WIDTH;
	if (property == CSS_PROP_MAX_INLINE_SIZE || property == CSS_PROP_MAX_BLOCK_SIZE)
		return CSS_PROP_MAX_WIDTH;

	/* Any other property is its own grammar. */
	return property;
}

/*
 * Reads a value of CSS Scroll Snap: scroll-snap-type as none or an axis then optionally mandatory or proximity (the
 * axis bits with the mandatory bit), scroll-snap-align as one or two of its keywords (the block one in the low four
 * bits, the inline one above; one stands for both) and scroll-snap-stop as normal or always.
 */
static int
values_scroll_snap(
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	const struct css_token *words[2];
	size_t at;
	size_t found;
	int first;
	int second;
	int known;

	/* The words of the value, at most two. */
	found = 0;
	for (at = 0; at < count; at++) {
		if (tokens[at].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (found == 2U)
			return EINVAL;
		words[found] = &tokens[at];
		found++;
	}
	if (found == 0U)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = 0;

	/* scroll-snap-stop takes one keyword. */
	if (property == CSS_PROP_SCROLL_SNAP_STOP) {
		if (found != 1U)
			return EINVAL;
		known = values_keyword(values_snap_stop, words[0], &first);
		if (!known)
			return EINVAL;
		value->keyword = first;
		return 0;
	}

	/* scroll-snap-align takes the block keyword, then the inline one (the same when it is left out). */
	if (property == CSS_PROP_SCROLL_SNAP_ALIGN) {
		known = values_keyword(values_snap_align, words[0], &first);
		if (!known)
			return EINVAL;
		second = first;
		if (found == 2U) {
			known = values_keyword(values_snap_align, words[1], &second);
			if (!known)
				return EINVAL;
		}
		value->keyword = first | (second << 4);
		return 0;
	}

	/* scroll-snap-type: none alone, else an axis and, after it, the strictness. */
	if (found == 1U && css_ident_equal(words[0], "none"))
		return 0;
	known = values_keyword(values_snap_axis, words[0], &first);
	if (!known)
		return EINVAL;
	second = 0;
	if (found == 2U) {
		known = values_keyword(values_snap_strictness, words[1], &second);
		if (!known)
			return EINVAL;
	}
	value->keyword = first | second;

	/* A page that uses snapping is marked, so the others never pay for looking after it. */
	portable_atomic_store(&values_snap_seen, 1, PORTABLE_RELAXED);

	/* Succeeded: the axis and the strictness are kept. */
	return 0;
}

/* Tells whether any style read so far set a scroll-snap-type (never taken back). */
int
css_snap_seen(void)
{
	int seen;

	seen = portable_atomic_load(&values_snap_seen, PORTABLE_RELAXED);

	/* Succeeded: whether one was read. */
	return seen;
}

/*
 * Reads scrollbar-gutter: auto alone, or stable with both-edges before or
 * after it (CSS_GUTTER_*).  Returns 0, or EINVAL.
 */
static int
values_scrollbar_gutter(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t at;
	unsigned automatic;
	unsigned stable;
	unsigned both;
	int same;

	/* Counts each of the words the value may hold. */
	automatic = 0;
	stable = 0;
	both = 0;
	for (at = 0; at < count; at++) {
		if (tokens[at].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[at].type != CSS_TOKEN_IDENT)
			return EINVAL;
		same = css_ident_equal(&tokens[at], "auto");
		if (same) {
			automatic++;
			continue;
		}
		same = css_ident_equal(&tokens[at], "stable");
		if (same) {
			stable++;
			continue;
		}
		same = css_ident_equal(&tokens[at], "both-edges");
		if (!same)
			return EINVAL;
		both++;
	}

	/* auto alone, or stable once with both-edges at most once. */
	value->kind = CSS_VALUE_KEYWORD;
	if (automatic == 1U && stable == 0U && both == 0U) {
		value->keyword = CSS_GUTTER_AUTO;
		return 0;
	}
	if (automatic != 0U || stable != 1U || both > 1U)
		return EINVAL;
	value->keyword = CSS_GUTTER_STABLE;
	if (both == 1U)
		value->keyword = CSS_GUTTER_BOTH_EDGES;

	/* Succeeded: the gutter's keyword. */
	return 0;
}

/* Looks a keyword up in a table; returns 1 and its value when it is there. */
static int
values_keyword(
	const struct values_keyword *table,
	const struct css_token *token,
	int *value)
{
	size_t index;
	int same;

	/* Only identifiers are keywords. */
	if (token->type != CSS_TOKEN_IDENT)
		return 0;

	/* Compares with each keyword. */
	for (index = 0; table[index].name != NULL; index++) {
		same = css_ident_equal(token, table[index].name);
		if (same) {
			*value = table[index].value;
			return 1;
		}
	}

	/* The word is not one of the table's. */
	return 0;
}

/*
 * Reads display written as more than one keyword: an outer type (block
 * or inline), an inner type, and list-item, each at most once and in any
 * order.  list-item takes only a flow or flow-root inner type.
 */
static int
values_display_words(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t index;
	size_t words;
	int outer;
	int inner;
	int item;
	int row;

	/* Each word is one of the three parts, not seen before. */
	outer = -1;
	inner = -1;
	item = 0;
	words = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		words++;
		if (outer < 0 && css_ident_equal(&tokens[index], "block"))
			outer = 0;
		else if (outer < 0 && css_ident_equal(&tokens[index], "inline"))
			outer = 1;
		else if (!item && css_ident_equal(&tokens[index], "list-item"))
			item = 1;
		else {
			for (row = 0; values_display_inner[row].name != NULL; row++) {
				if (css_ident_equal(&tokens[index], values_display_inner[row].name))
					break;
			}
			if (inner >= 0 || values_display_inner[row].name == NULL)
				return EINVAL;
			inner = row;
		}
	}
	if (words < 2U ||
	    (item && inner > 1))
		return EINVAL;

	/* The value the pair is, flow when no inner type is written. */
	value->kind = CSS_VALUE_KEYWORD;
	if (inner < 0)
		inner = 0;
	if (item && outer == 1)
		value->keyword = values_display_inner[inner].inline_value | CSS_DISPLAY_ITEM;
	else if (item)
		value->keyword = CSS_DISPLAY_LIST_ITEM | (inner == 1 ? CSS_DISPLAY_ROOT : 0);
	else if (outer == 1)
		value->keyword = values_display_inner[inner].inline_value;
	else
		value->keyword = values_display_inner[inner].block;
	return 0;
}

/* Looks a dimension's unit up; returns 1 and the unit when it is a length unit. */
static int
values_unit(
	const struct css_token *token,
	int *unit)
{
	size_t index;
	int same;

	/* Only dimensions have units. */
	if (token->type != CSS_TOKEN_DIMENSION)
		return 0;

	/* Compares the unit with each length unit. */
	for (index = 0; values_units[index].name != NULL; index++) {
		same = css_ident_equal(token, values_units[index].name);
		if (same) {
			*unit = values_units[index].value;
			return 1;
		}
	}

	/* The unit is not a length unit. */
	return 0;
}

/* Parses a length or percentage, or one of auto, none and normal whose unit has its bit in keywords. */
static int
values_length(
	const struct css_token *token,
	unsigned int keywords,
	struct css_value *value)
{
	int found;

	/* Keywords. */
	value->kind = CSS_VALUE_LENGTH;
	if (token->type == CSS_TOKEN_IDENT) {
		found = values_keyword(values_length_keywords, token, &value->keyword);
		if (!found || (keywords & (1U << value->keyword)) == 0)
			return EINVAL;
		value->kind = CSS_VALUE_KEYWORD;
		return 0;
	}

	/* Zero, percentages and dimensions. */
	if (token->type == CSS_TOKEN_NUMBER && token->number == 0) {
		value->number = 0;
		value->unit = CSS_DUNIT_PX;
		return 0;
	}

	/* A percentage. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		value->number = (float)token->number;
		value->unit = CSS_DUNIT_PERCENT;
		return 0;
	}

	/* Otherwise a dimension with a known unit. */
	if (token->type != CSS_TOKEN_DIMENSION)
		return EINVAL;
	value->number = (float)token->number;
	found = values_unit(token, &value->unit);
	if (!found)
		return EINVAL;

	/* Succeeded: the length and its unit. */
	return 0;
}

/* Parses the nonnegative width grammar and the separate content basis. */
static int
values_flex_basis(
	const struct css_token *token,
	struct css_value *value)
{
	int content;
	int found;
	int legacy_fill;
	int error;

	/* Preserves content rather than borrowing the preferred main size. */
	content = css_ident_equal(token, "content");
	if (content) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = CSS_UNIT_CONTENT;
		return 0;
	}

	/* Sizing keywords apply to flex-basis except the prefixed fill alias. */
	if (token->type == CSS_TOKEN_IDENT) {
		found = values_keyword(values_sizing_keywords, token, &value->keyword);
		if (found) {
			legacy_fill = css_ident_equal(token, "-webkit-fill-available");
			if (legacy_fill)
				return EINVAL;
			value->kind = CSS_VALUE_KEYWORD;
			return 0;
		}
	}

	/* Parses the existing width-like keywords and literal lengths. */
	error = values_length(token, 1U << CSS_UNIT_AUTO, value);
	if (error != 0)
		return error;

	/* The generic length keywords none and normal are not flex bases. */
	if (value->kind == CSS_VALUE_KEYWORD) {
		/* These generic keywords do not belong to the width grammar. */
		if (value->keyword == CSS_UNIT_NONE || value->keyword == CSS_UNIT_NORMAL)
			return EINVAL;
	} else {
		/* Literal negatives are invalid; math functions use a separate parser. */
		if (value->number < 0)
			return EINVAL;
	}

	/* Succeeded: the token is one accepted flex basis. */
	return 0;
}

/*
 * Parses calc-size(basis, calculation), where size in the calculation is the basis, as the value it is equal to: the basis
 * alone for a calculation of size, or a calc() with a length in the place of size.  A calculation from a size of the content
 * (an auto or a max-content) has no such value: it is refused, so that a declaration before it holds.
 * https://drafts.csswg.org/css-values-5/#calc-size
 */
static int
values_calc_size(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	static const uint16_t calc[] = { 'c', 'a', 'l', 'c' };
	struct css_token *made;
	size_t start;
	size_t comma;
	size_t end;
	size_t index;
	size_t at;
	size_t uses;
	int any;

	/* Only a size of a box takes one, which is the whole value. */
	if ((property < CSS_PROP_WIDTH || property > CSS_PROP_MAX_HEIGHT) && property != CSS_PROP_FLEX_BASIS)
		return EINVAL;
	end = count - 1U;
	if (tokens[end].type != CSS_TOKEN_CLOSE_PAREN || values_split_at(tokens + 1, end - 1U, CSS_TOKEN_CLOSE_PAREN, 0) != end - 1U)
		return EINVAL;

	/* The basis, which any leaves out: a value of the property that is a size. */
	start = values_skip_space(tokens, end, 1U);
	comma = 1U + values_split_at(tokens + 1, end - 1U, CSS_TOKEN_COMMA, 0);
	any = css_ident_equal(&tokens[start], "any");
	if (comma >= end || css_ident_equal(&tokens[start], "none") ||
	    (!any && values_single(parse, property, tokens + start, comma - start, value) != 0))
		return EINVAL;

	/* How often the calculation uses it. */
	index = values_skip_space(tokens, end, comma + 1U);
	uses = 0;
	for (at = index; at < end; at++)
		uses += tokens[at].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[at], "size");

	/* The size itself is the basis; a calculation of it has to be of a length. */
	if (!any && uses == 1U && css_ident_equal(&tokens[index], "size") && values_skip_space(tokens, end, index + 1U) == end)
		return 0;
	if (index == end || (uses != 0 && (any || value->kind == CSS_VALUE_KEYWORD)))
		return EINVAL;

	/* A calc() of the calculation, with the basis in parentheses for each size. */
	made = wb_arena_alloc(parse->arena, (end - index + 2U + uses * (comma - start + 2U)) * sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	at = 0;
	made[at] = tokens[0];
	made[at].text = calc;
	made[at++].length = 4U;
	for (; index < end; index++) {
		made[at++] = tokens[index];
		if (tokens[index].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[index], "size"))
			continue;
		made[at - 1U].type = CSS_TOKEN_OPEN_PAREN;
		memcpy(made + at, tokens + start, (comma - start) * sizeof(*made));
		at += comma - start;
		made[at++] = tokens[end];
	}
	made[at++] = tokens[end];
	return values_single(parse, property, made, at, value);
}

/* Parses a longhand's value. */
static int
values_single(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	const struct values_keyword *table;
	const struct css_token *parts[2];
	struct values_part places[VALUES_POSITION_PARTS];
	size_t used;
	size_t first;
	size_t words;
	size_t word;
	int edge;
	int keyword;
	int is_auto;
	int found;
	int takes_length;
	int error;
	int is_baseline;
	int is_first;
	int is_last;
	int is_safe;
	int is_unsafe;
	int is_gradient;
	unsigned int keywords;
	float flex_factor;
	struct values_fixed fixed;
	struct css_token number_token;

	/* A mask longhand with a comma has a value for each layer. */
	if (values_mask_property(property) && values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) < count)
		return values_background_list(parse, property, tokens, count, value);

	/* The mask's image and repeat are read in the background's grammar. */
	if (property == CSS_PROP_MASK_IMAGE || property == CSS_PROP_MASK_REPEAT)
		property = property == CSS_PROP_MASK_IMAGE ? CSS_PROP_BACKGROUND_IMAGE : CSS_PROP_BACKGROUND_REPEAT;

	/* The mask's boxes, compositing operator and mode are one keyword each. */
	switch (property) {
	case CSS_PROP_MASK_CLIP:
		return values_mask_word(values_mask_clips, tokens, count, value);
	case CSS_PROP_MASK_ORIGIN:
		return values_mask_word(values_mask_origins, tokens, count, value);
	case CSS_PROP_MASK_COMPOSITE:
		return values_mask_word(values_mask_composites, tokens, count, value);
	case CSS_PROP_MASK_MODE:
		return values_mask_word(values_mask_modes, tokens, count, value);
	default:
		break;
	}

	/* A cursor with images before its keyword is a comma-separated list. */
	if (property == CSS_PROP_CURSOR && values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) < count)
		return values_cursor_list(parse, tokens, count, value);

	/* A border image's source and a list style's image are one image, read in the background's grammar. */
	if (property == CSS_PROP_BORDER_IMAGE_SOURCE || property == CSS_PROP_LIST_STYLE_IMAGE) {
		if (values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) != count)
			return EINVAL;
		property = CSS_PROP_BACKGROUND_IMAGE;
	}

	/* A logical side or size takes the grammar of a physical one. */
	property = values_physical_grammar(property);

	/* Skips surrounding whitespace. */
	while (count > 0 &&
	       tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}

	/* Discard trailing whitespace before validating the component count. */
	while (count > 0 &&
	       tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0)
		return EINVAL;
	memset(value, 0, sizeof(*value));

	/* A calc-size() is the value it stands for. */
	if (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "calc-size")) {
		error = values_calc_size(parse, property, tokens, count, value);
		return error;
	}

	/* The rest of a border image's longhands have a grammar of their own. */
	if (property == CSS_PROP_BORDER_IMAGE_SLICE ||
	    property == CSS_PROP_BORDER_IMAGE_WIDTH ||
	    property == CSS_PROP_BORDER_IMAGE_OUTSET ||
	    property == CSS_PROP_BORDER_IMAGE_REPEAT)
		return values_border_image_part(parse, property, tokens, count, value);

	/* A negative number, percentage or length written out is no value of a property that cannot be negative. */
	if (count == 1 && values_nonnegative(property) &&
	    (tokens[0].type == CSS_TOKEN_NUMBER || tokens[0].type == CSS_TOKEN_PERCENTAGE || tokens[0].type == CSS_TOKEN_DIMENSION) &&
	    tokens[0].number < 0)
		return EINVAL;

	/* math-depth has a grammar of its own: auto-add, add() of an integer, or an integer. */
	if (property == CSS_PROP_MATH_DEPTH) {
		error = values_math_depth(tokens, count, value);
		return error;
	}

	/*
	 * A number property may be a calculation of numbers: its result, rounded for an integer and held in the
	 * property's range, is read as the one number token it stands for.
	 */
	if ((property == CSS_PROP_Z_INDEX || property == CSS_PROP_ORDER || property == CSS_PROP_COLUMN_COUNT ||
	     property == CSS_PROP_FONT_WEIGHT || property == CSS_PROP_FLEX_GROW || property == CSS_PROP_FLEX_SHRINK ||
	     property == CSS_PROP_STROKE_MITERLIMIT || property == CSS_PROP_SHAPE_IMAGE_THRESHOLD ||
	     property == CSS_PROP_ORPHANS || property == CSS_PROP_WIDOWS || property == CSS_PROP_LINE_CLAMP) &&
	    count > 1 && tokens[0].type == CSS_TOKEN_FUNCTION) {
		if (values_fixed_calc(tokens, count, &fixed) != 0)
			return EINVAL;
		if (fixed.type == VALUES_FIXED_PERCENT && property == CSS_PROP_SHAPE_IMAGE_THRESHOLD)
			fixed.value /= 100.0f;
		else if (fixed.type != VALUES_FIXED_NUMBER)
			return EINVAL;
		if (property == CSS_PROP_Z_INDEX || property == CSS_PROP_ORDER || property == CSS_PROP_COLUMN_COUNT ||
		    property == CSS_PROP_ORPHANS || property == CSS_PROP_WIDOWS || property == CSS_PROP_LINE_CLAMP)
			fixed.value = floor(fixed.value + 0.5);
		if ((property == CSS_PROP_COLUMN_COUNT || property == CSS_PROP_ORPHANS || property == CSS_PROP_WIDOWS ||
		     property == CSS_PROP_LINE_CLAMP) && fixed.value < 1.0f)
			fixed.value = 1.0f;
		if (property == CSS_PROP_COLUMN_COUNT && fixed.value > 65535.0f)
			fixed.value = 65535.0f;
		if (property == CSS_PROP_FONT_WEIGHT)
			fixed.value = fixed.value < 1.0f ? 1.0f : fixed.value > 1000.0f ? 1000.0f : fixed.value;
		if ((property == CSS_PROP_FLEX_GROW || property == CSS_PROP_FLEX_SHRINK) && fixed.value < 0.0f)
			fixed.value = 0.0f;
		if (property == CSS_PROP_STROKE_MITERLIMIT && fixed.value < 0.0f)
			fixed.value = 0.0f;
		number_token = tokens[0];
		number_token.type = CSS_TOKEN_NUMBER;
		number_token.number = fixed.value;
		number_token.integer = fixed.value == floor(fixed.value);
		tokens = &number_token;
		count = 1;
	}

	/* A background longhand with a comma has a value for each layer. */
	if ((property == CSS_PROP_BACKGROUND_IMAGE ||
	    property == CSS_PROP_BACKGROUND_REPEAT ||
	    property == CSS_PROP_BACKGROUND_ATTACHMENT ||
	    property == CSS_PROP_BACKGROUND_CLIP ||
	    property == CSS_PROP_BACKGROUND_ORIGIN ||
	    property == CSS_PROP_BACKGROUND_POSITION_X ||
	    property == CSS_PROP_BACKGROUND_POSITION_Y) &&
	    values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) < count)
		return values_background_list(parse, property, tokens, count, value);

	/* An inset or a size with anchor functions is kept as a sum the layout finishes. */
	if (((property >= CSS_PROP_TOP && property <= CSS_PROP_LEFT) ||
	    (property >= CSS_PROP_WIDTH && property <= CSS_PROP_MAX_HEIGHT) ||
	    (property >= CSS_PROP_MARGIN_TOP && property <= CSS_PROP_MARGIN_LEFT) ||
	    (property >= CSS_PROP_MARGIN_INLINE_START && property <= CSS_PROP_MARGIN_BLOCK_END)) && css_anchor_mentioned(tokens, count)) {
		error = css_anchor_parse(parse, tokens, count, property != CSS_PROP_TOP && property != CSS_PROP_RIGHT &&
		    property != CSS_PROP_BOTTOM && property != CSS_PROP_LEFT, &value->anchor);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_ANCHOR;
		return 0;
	}

	/* The scroll timelines' longhands: lists of their own. */
	if (property >= CSS_PROP_ANIMATION_TIMELINE && property <= CSS_PROP_TIMELINE_SCOPE)
		return css_timeline_parse(parse, property, tokens, count, value);

	/* anchor-name and anchor-scope: none (anchor-scope also all) or names. */
	if (property == CSS_PROP_ANCHOR_NAME || property == CSS_PROP_ANCHOR_SCOPE) {
		if (count == 1 && css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
		if (property == CSS_PROP_ANCHOR_SCOPE && count == 1 && css_ident_equal(&tokens[0], "all")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 1;
			return 0;
		}
		error = css_anchor_names_parse(parse, tokens, count, &value->anchor_names);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_ANCHOR_NAMES;
		return 0;
	}

	/* position-area: none or its keywords. */
	if (property == CSS_PROP_POSITION_AREA) {
		error = css_position_area_parse(tokens, count, &keyword);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_NUMBER;
		value->number = (float)keyword;
		return 0;
	}

	/* position-try-fallbacks, position-try-order and position-visibility. */
	if (property == CSS_PROP_POSITION_TRY_FALLBACKS) {
		error = css_try_fallbacks_parse(parse, tokens, count, &value->try_list);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_TRY;
		return 0;
	}
	if (property == CSS_PROP_POSITION_TRY_ORDER || property == CSS_PROP_POSITION_VISIBILITY) {
		if (property == CSS_PROP_POSITION_TRY_ORDER)
			error = css_try_order_parse(tokens, count, &keyword);
		else
			error = css_position_visibility_parse(tokens, count, &keyword);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_NUMBER;
		value->number = (float)keyword;
		return 0;
	}

	/* view-transition-name: none, match-element or a custom identifier. */
	if (property == CSS_PROP_VIEW_TRANSITION_NAME) {
		if (count != 1 || tokens[0].type != CSS_TOKEN_IDENT)
			return EINVAL;
		value->kind = CSS_VALUE_KEYWORD;
		if (css_ident_equal(&tokens[0], "none")) {
			value->keyword = 0;
			return 0;
		}
		if (css_ident_equal(&tokens[0], "auto") || css_ident_equal(&tokens[0], "default"))
			return EINVAL;
		value->keyword = 2;
		if (css_ident_equal(&tokens[0], "match-element")) {
			value->ident = css_atom_from_ascii(parse->heap, "match-element");
		} else {
			value->ident = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		}
		if (value->ident == NULL)
			return ENOMEM;
		return 0;
	}

	/* zoom: normal, a number or a percentage that is not negative (zero means normal). */
	if (property == CSS_PROP_ZOOM) {
		/* A calculation of numbers, percentages, or a length-over-length ratio. */
		if (count > 1 && tokens[0].type == CSS_TOKEN_FUNCTION) {
			error = values_calc(parse, property, tokens, count, value);
			if (error != 0)
				return error;
			if (value->kind != CSS_VALUE_NUMBER) {
				if (value->kind != CSS_VALUE_LENGTH || value->unit != CSS_DUNIT_CALC || value->calc->count != 1)
					return EINVAL;
				if (value->calc->sums[0].is_ratio)
					return 0;
				if (!value->calc->sums[0].has_percent || values_calc_sum_has_length(&value->calc->sums[0]))
					return EINVAL;
				value->number = value->calc->sums[0].percent / 100.0f;
				value->kind = CSS_VALUE_NUMBER;

				/* As a calculation of numbers: a NaN reads as zero (normal), an infinity as the greatest finite value. */
				if (isnan(value->number))
					value->number = 0;
				else if (isinf(value->number))
					value->number = value->number < 0 ? -FLT_MAX : FLT_MAX;
			}
			if (value->number <= 0.0f)
				value->number = 1.0f;
			return 0;
		}
		if (count != 1)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = 1.0f;
		if (css_ident_equal(&tokens[0], "normal"))
			return 0;
		if (tokens[0].type == CSS_TOKEN_NUMBER && tokens[0].number >= 0)
			value->number = (float)tokens[0].number;
		else if (tokens[0].type == CSS_TOKEN_PERCENTAGE && tokens[0].number >= 0)
			value->number = (float)tokens[0].number / 100.0f;
		else
			return EINVAL;
		if (value->number == 0.0f)
			value->number = 1.0f;
		return 0;
	}

	/* animation-name: none or a name (the one animation of the cascade); the times and play state alongside. */
	if (property == CSS_PROP_ANIMATION_NAME || property == CSS_PROP_ANIMATION_DURATION ||
	    property == CSS_PROP_ANIMATION_DELAY || property == CSS_PROP_ANIMATION_PLAY_STATE ||
	    property == CSS_PROP_ANIMATION_TIMING_FUNCTION || property == CSS_PROP_MIX_BLEND_MODE ||
	    property == CSS_PROP_ANIMATION_ITERATION_COUNT || property == CSS_PROP_ANIMATION_DIRECTION ||
	    property == CSS_PROP_ISOLATION) {
		if (property != CSS_PROP_MIX_BLEND_MODE && property != CSS_PROP_ISOLATION &&
		    values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) < count)
			return values_animation_list(parse, property, tokens, count, value);
		return values_animation_single(parse, property, tokens, count, value);
	}

	/* The transition properties and animation-fill-mode and -composition: comma-separated lists kept as text. */
	if (property >= CSS_PROP_TRANSITION_PROPERTY && property <= CSS_PROP_ANIMATION_COMPOSITION)
		return values_effect_list(parse, property, tokens, count, value);

	/* stroke-dasharray: none, or a list of non-negative lengths, percentages or numbers. */
	if (property == CSS_PROP_STROKE_DASHARRAY) {
		error = values_stroke_dasharray(parse, tokens, count, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* view-transition-class: none, or custom identifiers. */
	if (property == CSS_PROP_VIEW_TRANSITION_CLASS) {
		error = values_view_transition_class(parse, tokens, count, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* container-name: none, or one or more names. */
	if (property == CSS_PROP_CONTAINER_NAME) {
		error = values_container_name(parse, tokens, count, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* position-anchor: auto or a name. */
	if (property == CSS_PROP_POSITION_ANCHOR) {
		if (count != 1)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "auto")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
		if (css_ident_equal(&tokens[0], "normal") || css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = css_ident_equal(&tokens[0], "normal") ? 2 : 3;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_IDENT || tokens[0].length < 3 || tokens[0].text[0] != '-' || tokens[0].text[1] != '-')
			return EINVAL;
		value->ident = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		if (value->ident == NULL)
			return ENOMEM;
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 1;
		return 0;
	}

	/* font-palette: normal, light, dark, or the name of an @font-palette-values rule (two hyphens alone are one). */
	if (property == CSS_PROP_FONT_PALETTE) {
		if (count != 1)
			return EINVAL;
		value->kind = CSS_VALUE_KEYWORD;
		if (css_ident_equal(&tokens[0], "normal")) {
			value->keyword = CSS_FONT_PALETTE_NORMAL;
			return 0;
		}
		if (css_ident_equal(&tokens[0], "light") || css_ident_equal(&tokens[0], "dark")) {
			value->keyword = css_ident_equal(&tokens[0], "light") ? CSS_FONT_PALETTE_LIGHT : CSS_FONT_PALETTE_DARK;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_IDENT || tokens[0].length < 2 || tokens[0].text[0] != '-' || tokens[0].text[1] != '-')
			return EINVAL;
		value->ident = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		if (value->ident == NULL)
			return ENOMEM;
		value->keyword = CSS_FONT_PALETTE_NAMED;
		return 0;
	}

	/* text-emphasis-style is a mark's words or a string, text-emphasis-position its sides. */
	if (property == CSS_PROP_TEXT_EMPHASIS_STYLE)
		return values_emphasis_style(parse, tokens, count, value);
	if (property == CSS_PROP_TEXT_EMPHASIS_POSITION)
		return values_emphasis_position(tokens, count, value);

	/* Decoration lines form an unordered list of distinct keywords. */
	if (property == CSS_PROP_TEXT_DECORATION_LINE) {
		/* Parse the selected component with its established native grammar. */
		error = values_decoration_line(tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Thickness accepts one automatic, font-derived or length component, a negative one too. */
	if (property == CSS_PROP_TEXT_DECORATION_THICKNESS) {
		/* A calculation is kept as it is, a negative one too. */
		if (tokens[0].type == CSS_TOKEN_FUNCTION && values_function_length(tokens, count) == count)
			return values_calc(parse, property, tokens, count, value);
		if (count != 1U)
			return EINVAL;
		is_auto = css_ident_equal(&tokens[0], "auto");
		if (is_auto) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}

		/* The font may provide the thickness instead of a numeric length. */
		found = css_ident_equal(&tokens[0], "from-font");
		if (found) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 1;
			return 0;
		}

		/* A remaining thickness component must be a supported length; painting keeps it to a pixel at least. */
		return values_length(&tokens[0], 0, value);
	}

	/* The underline's offset: auto, or one length or percentage, a negative one or a calculation too. */
	if (property == CSS_PROP_TEXT_UNDERLINE_OFFSET) {
		if (tokens[0].type == CSS_TOKEN_FUNCTION && values_function_length(tokens, count) == count)
			return values_calc(parse, property, tokens, count, value);
		if (count != 1U)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "auto")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
		return values_length(&tokens[0], 0, value);
	}

	/* Families take a list; colors may be a function of several tokens. */
	if (property == CSS_PROP_FONT_FAMILY) {
		/* Parse the selected component with its established native grammar. */
		error = values_families(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* fill and stroke take none, a color (currentcolor included) or a paint server reference with an optional fallback. */
	if (property == CSS_PROP_FILL || property == CSS_PROP_STROKE) {
		if (count == 1U && css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_PAINT_NONE;
			return 0;
		}

		/* A reference: the url token, or the function through its closing parenthesis. */
		if (tokens[0].type == CSS_TOKEN_URL ||
		    (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url"))) {
			used = 1;
			if (tokens[0].type == CSS_TOKEN_FUNCTION) {
				while (used < count && tokens[used].type != CSS_TOKEN_CLOSE_PAREN)
					used++;
				if (used >= count)
					return EINVAL;
				used++;
			}
			error = values_url(parse, tokens, used, value);
			if (error != 0)
				return error;

			/* The fallback: nothing or none (nothing is painted), or a color; the number is 1 when one is written. */
			first = used;
			while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
				first++;
			while (count > first && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
				count--;
			value->keyword = CSS_PAINT_NONE;
			if (first == count)
				return 0;
			value->number = 1.0f;
			if (count - first == 1U && css_ident_equal(&tokens[first], "none"))
				return 0;
			error = css_parse_color(&tokens[first], count - first, &value->color);
			if (error != 0)
				return error;
			value->keyword = value->color == CSS_CURRENT_COLOR ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
			return 0;
		}
		error = values_color_into(parse, tokens, count, value);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_COLOR;
		return 0;
	}

	/* accent-color and caret-color take auto too. */
	is_auto = 0;
	if ((property == CSS_PROP_ACCENT_COLOR || property == CSS_PROP_CARET_COLOR) && count == 1U)
		is_auto = css_ident_equal(&tokens[0], "auto");
	if (is_auto) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		return 0;
	}

	/* Color properties share the native color parser. */
	if (property == CSS_PROP_COLOR ||
	    property == CSS_PROP_BACKGROUND_COLOR ||
	    property == CSS_PROP_TEXT_DECORATION_COLOR ||
	    property == CSS_PROP_TEXT_EMPHASIS_COLOR ||
	    property == CSS_PROP_TEXT_FILL_COLOR ||
	    property == CSS_PROP_TEXT_STROKE_COLOR ||
	    property == CSS_PROP_ACCENT_COLOR ||
	    property == CSS_PROP_CARET_COLOR ||
	    property == CSS_PROP_STOP_COLOR ||
	    property == CSS_PROP_FLOOD_COLOR ||
	    property == CSS_PROP_LIGHTING_COLOR ||
	    (property >= CSS_PROP_BORDER_TOP_COLOR && property <= CSS_PROP_BORDER_LEFT_COLOR)) {
		error = values_color_into(parse, tokens, count, value);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_COLOR;
		return 0;
	}

	/* An image: url(...), a gradient or none. */
	if (property == CSS_PROP_BACKGROUND_IMAGE) {
		/* A gradient. */
		is_gradient = css_gradient_image(tokens, count);
		if (is_gradient) {
			memset(value, 0, sizeof(*value));
			error = css_gradient_parse(parse, tokens, count, &value->gradient);
			if (error != 0)
				return error;
			value->kind = CSS_VALUE_GRADIENT;
			return 0;
		}

		/* -webkit-cross-fade(). */
		if (count > 0 && values_cross_fade_function(&tokens[0]))
			return values_cross_fade(parse, tokens, count, value);

		/* image-set() and -webkit-image-set(): all candidates with resolutions and types. */
		if (count > 0 && values_is_image_set_function(&tokens[0]))
			return values_image_set(parse, tokens, count, value);

		/* Parse the selected component with its established native grammar. */
		error = values_url(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* background-repeat takes one keyword or one for each axis (at most two). */
	if (property == CSS_PROP_BACKGROUND_REPEAT) {
		used = 0;
		for (word = 0; word < count; word++) {
			if (tokens[word].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (used >= 2U)
				return EINVAL;
			parts[used] = &tokens[word];
			used++;
		}
		if (used == 0U)
			return EINVAL;
		error = values_repeat_parts(parts, used, value);
		if (error != 0)
			return error;

		/* Succeeded: the repeat component is available on both axes. */
		return 0;
	}

	/* background-attachment takes one scrolling keyword. */
	if (property == CSS_PROP_BACKGROUND_ATTACHMENT) {
		found = values_keyword(values_attachment, &tokens[0], &keyword);
		if (!found ||
		    count != 1)
			return EINVAL;

		/* Publish the validated native keyword after its property-specific restrictions. */
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = keyword;
		return 0;
	}

	/* content takes a list of strings and functions. */
	if (property == CSS_PROP_CONTENT) {
		/* Parse the selected component with its established native grammar. */
		error = values_content(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* quotes takes auto, none or pairs of strings. */
	if (property == CSS_PROP_QUOTES) {
		/* Parse the selected component with its established native grammar. */
		error = values_quotes(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* The counter properties take none or counter names with an optional integer each. */
	if (property == CSS_PROP_COUNTER_RESET || property == CSS_PROP_COUNTER_INCREMENT || property == CSS_PROP_COUNTER_SET) {
		/* Parse the selected component with its established native grammar. */
		error = values_counters(parse, tokens, count, property == CSS_PROP_COUNTER_INCREMENT ? 1 : 0, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* color-scheme takes normal, or light, dark and other names in any order, and only at the start or at the end. */
	if (property == CSS_PROP_COLOR_SCHEME) {
		size_t at;
		size_t words_seen;
		unsigned bits;
		int only_at;
		int normal;

		bits = 0U;
		words_seen = 0U;
		only_at = -1;
		normal = 0;
		for (at = 0; at < count; at++) {
			if (tokens[at].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[at].type != CSS_TOKEN_IDENT)
				return EINVAL;
			if (css_ident_equal(&tokens[at], "normal")) {
				normal = 1;
			} else if (css_ident_equal(&tokens[at], "only")) {
				if (only_at >= 0)
					return EINVAL;
				only_at = (int)words_seen;
			} else if (css_ident_equal(&tokens[at], "light")) {
				bits |= CSS_COLOR_SCHEME_LIGHT;
			} else if (css_ident_equal(&tokens[at], "dark")) {
				if ((bits & (CSS_COLOR_SCHEME_LIGHT | CSS_COLOR_SCHEME_DARK)) == 0)
					bits |= CSS_COLOR_SCHEME_DARK_FIRST;
				bits |= CSS_COLOR_SCHEME_DARK;
			}
			words_seen++;
		}

		/* normal stands alone; only comes with another word, first or last. */
		if (words_seen == 0U || (normal && words_seen != 1U))
			return EINVAL;
		if (only_at >= 0) {
			if (words_seen < 2U || (only_at != 0 && only_at != (int)words_seen - 1))
				return EINVAL;
			bits |= CSS_COLOR_SCHEME_ONLY;
		}
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = (int)bits;
		return 0;
	}

	/* contain takes none, strict, content, or any of [size | inline-size], layout, style and paint without repeats. */
	if (property == CSS_PROP_CONTAIN) {
		size_t at;
		size_t words_seen;
		unsigned bits;
		int alone;

		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		words_seen = 0U;
		bits = 0U;
		alone = 0;
		for (at = 0; at < count; at++) {
			if (tokens[at].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[at].type != CSS_TOKEN_IDENT)
				return EINVAL;
			if (alone)
				return EINVAL;
			if (css_ident_equal(&tokens[at], "none")) {
				if (words_seen != 0U)
					return EINVAL;
				alone = 1;
			} else if (css_ident_equal(&tokens[at], "strict")) {
				if (words_seen != 0U)
					return EINVAL;
				bits = 15U;
				alone = 1;
			} else if (css_ident_equal(&tokens[at], "content")) {
				if (words_seen != 0U)
					return EINVAL;
				bits = 14U;
				alone = 1;
			} else if (css_ident_equal(&tokens[at], "size")) {
				if ((bits & (1U | 16U)) != 0U)
					return EINVAL;
				bits |= 1U;
			} else if (css_ident_equal(&tokens[at], "inline-size")) {
				if ((bits & (1U | 16U)) != 0U)
					return EINVAL;
				bits |= 16U;
			} else if (css_ident_equal(&tokens[at], "layout")) {
				if ((bits & 2U) != 0U)
					return EINVAL;
				bits |= 2U;
			} else if (css_ident_equal(&tokens[at], "paint")) {
				if ((bits & 4U) != 0U)
					return EINVAL;
				bits |= 4U;
			} else if (css_ident_equal(&tokens[at], "style")) {
				if ((bits & 8U) != 0U)
					return EINVAL;
				bits |= 8U;
			} else {
				return EINVAL;
			}
			words_seen++;
		}
		if (words_seen == 0U)
			return EINVAL;
		value->keyword = (int)bits;
		return 0;
	}

	/* touch-action takes auto, none or manipulation alone, or at most one keyword each of the pan-x, pan-y and pinch-zoom groups. */
	if (property == CSS_PROP_TOUCH_ACTION) {
		size_t at;
		size_t words_seen;
		unsigned bit;
		unsigned group;
		unsigned seen;
		unsigned alone;

		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		seen = 0U;
		alone = 0U;
		words_seen = 0U;
		for (at = 0; at < count; at++) {
			if (tokens[at].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[at].type != CSS_TOKEN_IDENT)
				return EINVAL;
			words_seen++;

			/* The keywords that stand alone: auto is no bit, the others are checked once every word is counted. */
			if (css_ident_equal(&tokens[at], "auto")) {
				alone = 1U;
				continue;
			}
			if (css_ident_equal(&tokens[at], "none")) {
				alone = 1U;
				value->keyword = (int)CSS_TOUCH_ACTION_NONE;
				continue;
			}
			if (css_ident_equal(&tokens[at], "manipulation")) {
				alone = 1U;
				value->keyword = (int)CSS_TOUCH_ACTION_MANIPULATION;
				continue;
			}

			/* The combinable keywords, each group once. */
			if (css_ident_equal(&tokens[at], "pan-x")) {
				bit = CSS_TOUCH_ACTION_PAN_X;
				group = 1U;
			} else if (css_ident_equal(&tokens[at], "pan-left")) {
				bit = CSS_TOUCH_ACTION_PAN_LEFT;
				group = 1U;
			} else if (css_ident_equal(&tokens[at], "pan-right")) {
				bit = CSS_TOUCH_ACTION_PAN_RIGHT;
				group = 1U;
			} else if (css_ident_equal(&tokens[at], "pan-y")) {
				bit = CSS_TOUCH_ACTION_PAN_Y;
				group = 2U;
			} else if (css_ident_equal(&tokens[at], "pan-up")) {
				bit = CSS_TOUCH_ACTION_PAN_UP;
				group = 2U;
			} else if (css_ident_equal(&tokens[at], "pan-down")) {
				bit = CSS_TOUCH_ACTION_PAN_DOWN;
				group = 2U;
			} else if (css_ident_equal(&tokens[at], "pinch-zoom")) {
				bit = CSS_TOUCH_ACTION_PINCH_ZOOM;
				group = 4U;
			} else {
				return EINVAL;
			}
			if ((seen & group) != 0U)
				return EINVAL;
			seen |= group;
			value->keyword |= (int)bit;
		}

		/* A keyword that stands alone takes no company. */
		if (words_seen == 0U || (alone != 0U && words_seen != 1U))
			return EINVAL;
		return 0;
	}

	/* text-box-edge: auto, or the metrics over and under the text. */
	if (property == CSS_PROP_TEXT_BOX_EDGE) {
		error = values_text_box_edge(tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the pair of metrics is kept. */
		return 0;
	}

	/* scrollbar-gutter: auto, or stable and optionally both-edges. */
	if (property == CSS_PROP_SCROLLBAR_GUTTER) {
		error = values_scrollbar_gutter(tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the keyword is kept. */
		return 0;
	}

	/* scroll-snap-type, scroll-snap-align and scroll-snap-stop: one or two keywords of their own tables. */
	if (property == CSS_PROP_SCROLL_SNAP_TYPE || property == CSS_PROP_SCROLL_SNAP_ALIGN || property == CSS_PROP_SCROLL_SNAP_STOP) {
		error = values_scroll_snap(property, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the keywords are kept. */
		return 0;
	}

	/*
	 * will-change takes auto or a comma-separated list of property names: what they would make of the box (CSS_WILL_CHANGE_*),
	 * and the names with ", " between them for the computed value (no names for auto).
	 */
	if (property == CSS_PROP_WILL_CHANGE) {
		static const uint16_t separator[2] = { ',', ' ' };
		struct wb_units joined;
		size_t at;

		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		value->ident = NULL;
		if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "auto"))
			return 0;
		wb_units_init(&joined);
		error = 0;
		for (at = 0; at < count && error == 0; at++) {
			if (tokens[at].type == CSS_TOKEN_COMMA || tokens[at].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[at].type != CSS_TOKEN_IDENT) {
				wb_units_release(&joined);
				return EINVAL;
			}
			if (joined.length != 0)
				error = wb_units_append(&joined, separator, 2U);
			if (error == 0)
				error = wb_units_append(&joined, tokens[at].text, tokens[at].length);
			if (css_ident_equal(&tokens[at], "transform") || css_ident_equal(&tokens[at], "perspective") ||
			    css_ident_equal(&tokens[at], "translate") || css_ident_equal(&tokens[at], "rotate") ||
			    css_ident_equal(&tokens[at], "scale") || css_ident_equal(&tokens[at], "offset-path"))
				value->keyword |= CSS_WILL_CHANGE_FIXED | CSS_WILL_CHANGE_CONTEXT;
			if (css_ident_equal(&tokens[at], "contain"))
				value->keyword |= CSS_WILL_CHANGE_CONTAIN | CSS_WILL_CHANGE_CONTEXT;
			if (css_ident_equal(&tokens[at], "filter") ||
			    css_ident_equal(&tokens[at], "backdrop-filter") ||
			    css_ident_equal(&tokens[at], "-webkit-filter") ||
			    css_ident_equal(&tokens[at], "-webkit-backdrop-filter"))
				value->keyword |= CSS_WILL_CHANGE_FIXED | CSS_WILL_CHANGE_BACKDROP | CSS_WILL_CHANGE_INLINE | CSS_WILL_CHANGE_CONTEXT | CSS_WILL_CHANGE_FILTER;
			if (css_ident_equal(&tokens[at], "opacity"))
				value->keyword |= CSS_WILL_CHANGE_BACKDROP | CSS_WILL_CHANGE_INLINE | CSS_WILL_CHANGE_CONTEXT;
			if (css_ident_equal(&tokens[at], "clip-path") || css_ident_equal(&tokens[at], "mask") ||
			    css_ident_equal(&tokens[at], "mask-image") || css_ident_equal(&tokens[at], "mix-blend-mode"))
				value->keyword |= CSS_WILL_CHANGE_BACKDROP | CSS_WILL_CHANGE_CONTEXT;
			if (css_ident_equal(&tokens[at], "isolation") || css_ident_equal(&tokens[at], "view-transition-name"))
				value->keyword |= CSS_WILL_CHANGE_CONTEXT;
			if (css_ident_equal(&tokens[at], "position"))
				value->keyword |= CSS_WILL_CHANGE_ABSOLUTE | CSS_WILL_CHANGE_CONTEXT;
		}
		if (error == 0 && joined.length == 0)
			error = EINVAL;
		if (error == 0) {
			value->ident = css_atom_from_units(parse->heap, joined.data, joined.length);
			if (value->ident == NULL)
				error = ENOMEM;
		}
		wb_units_release(&joined);
		return error;
	}

	/* backdrop-filter takes none or a list of filter functions. */
	if (property == CSS_PROP_BACKDROP_FILTER || property == CSS_PROP_FILTER) {
		error = values_filters(parse, tokens, count, value);
		if (error != 0)
			return error;
		return 0;
	}

	/* box-shadow takes a list of shadows. */
	if (property == CSS_PROP_BOX_SHADOW) {
		/* Parse the selected component with its established native grammar. */
		error = values_shadows(parse, tokens, count, value, 0);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Text shadows retain the established multi-component grammar. */
	if (property == CSS_PROP_TEXT_SHADOW) {
		/* Parse the selected component with its established native grammar. */
		error = values_shadows(parse, tokens, count, value, 1);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* overflow-clip-margin takes a box and a length. */
	if (property == CSS_PROP_OVERFLOW_CLIP_MARGIN) {
		error = values_clip_margin(parse, tokens, count, value);
		return error;
	}

	/* shape-outside takes a shape, a box or an image. */
	if (property == CSS_PROP_SHAPE_OUTSIDE)
		return values_shape_outside(parse, tokens, count, value);

	/* shape-margin: a length or percentage that is not negative (or a calc() of length/percentage). */
	if (property == CSS_PROP_SHAPE_MARGIN) {
		if (count == 1) {
			error = values_length(&tokens[0], 0, value);
			if (error != 0 || value->number < 0)
				return EINVAL;
			return 0;
		}
		if (tokens[0].type == CSS_TOKEN_FUNCTION)
			return values_calc(parse, CSS_PROP_WIDTH, tokens, count, value);
		return EINVAL;
	}

	/* shape-image-threshold: a number, held in range. */
	if (property == CSS_PROP_SHAPE_IMAGE_THRESHOLD) {
		if (tokens[0].type != CSS_TOKEN_NUMBER && tokens[0].type != CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = (float)(tokens[0].type == CSS_TOKEN_PERCENTAGE ? tokens[0].number / 100.0 : tokens[0].number);
		if (value->number < 0)
			value->number = 0;
		if (value->number > 1)
			value->number = 1;
		return 0;
	}

	/* Font sub-properties tracked for computed font shorthand serialization. */
	if (property >= CSS_PROP_FONT_VARIANT_CAPS && property <= CSS_PROP_FONT_LANGUAGE_OVERRIDE) {
		if (property == CSS_PROP_FONT_VARIANT_CAPS ||
		    (property >= CSS_PROP_FONT_VARIANT_LIGATURES && property <= CSS_PROP_FONT_VARIANT_EMOJI)) {
			const struct values_variant_word *found;
			size_t words;
			unsigned bits;

			value->kind = CSS_VALUE_KEYWORD;
			if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "normal")) {
				value->keyword = 0;
				return 0;
			}

			/* Each word adds its bits, at most one of each group; a function of alternates is noted only. */
			bits = 0U;
			words = 0;
			for (word = 0; word < count; word++) {
				if (tokens[word].type == CSS_TOKEN_WHITESPACE)
					continue;
				words++;
				if (property == CSS_PROP_FONT_VARIANT_ALTERNATES && tokens[word].type == CSS_TOKEN_FUNCTION) {
					bits |= CSS_FONT_ALTERNATES_OTHER;
					word += values_function_length(&tokens[word], count - word) - 1U;
					continue;
				}
				found = values_variant_find(&tokens[word]);
				if (found == NULL || values_variant_properties[found->part] != property || (bits & found->group) != 0U)
					return EINVAL;
				bits |= found->bits;
			}

			/* font-variant-ligatures: none stands alone. */
			if (words == 0 || (words != 1U && (bits & CSS_FONT_LIGATURES_NONE) != 0U))
				return EINVAL;
			value->keyword = (int)bits;
			return 0;
		}
		if (property == CSS_PROP_FONT_STRETCH) {
			value->kind = CSS_VALUE_NUMBER;
			if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
				if (css_ident_equal(&tokens[0], "normal")) {
					value->number = 100.0f;
					return 0;
				}
				if (values_keyword(values_font_stretch, &tokens[0], &keyword)) {
					value->number = (float)keyword / 10.0f;
					return 0;
				}
				return EINVAL;
			}
			if (count == 1U && tokens[0].type == CSS_TOKEN_PERCENTAGE && tokens[0].number >= 0.0) {
				value->number = (float)tokens[0].number;
				return 0;
			}
			if (count > 1U && tokens[0].type == CSS_TOKEN_FUNCTION) {
				struct values_fixed fixed;

				if (values_fixed_calc(tokens, count, &fixed) == 0 && fixed.type == VALUES_FIXED_PERCENT) {
					value->number = (float)(fixed.value < 0.0 ? 0.0 : fixed.value);
					return 0;
				}
			}
			return EINVAL;
		}
		value->kind = CSS_VALUE_KEYWORD;
		if (property == CSS_PROP_FONT_KERNING) {
			if (count != 1U || tokens[0].type != CSS_TOKEN_IDENT)
				return EINVAL;
			if (css_ident_equal(&tokens[0], "auto"))
				value->keyword = 0;
			else if (css_ident_equal(&tokens[0], "normal"))
				value->keyword = CSS_FONT_KERNING_NORMAL;
			else if (css_ident_equal(&tokens[0], "none"))
				value->keyword = CSS_FONT_KERNING_NONE;
			else
				return EINVAL;
			return 0;
		}
		if (property == CSS_PROP_FONT_OPTICAL_SIZING) {
			if (count != 1U || tokens[0].type != CSS_TOKEN_IDENT)
				return EINVAL;
			if (css_ident_equal(&tokens[0], "auto"))
				value->keyword = 0;
			else if (css_ident_equal(&tokens[0], "none"))
				value->keyword = 1;
			else
				return EINVAL;
			return 0;
		}
		if (property == CSS_PROP_FONT_LANGUAGE_OVERRIDE) {
			if (count != 1U)
				return EINVAL;
			if (tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "normal")) {
				value->keyword = 0;
				return 0;
			}
			if (tokens[0].type == CSS_TOKEN_STRING) {
				value->keyword = 1;
				value->ident = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
				return value->ident != NULL ? 0 : ENOMEM;
			}
			return EINVAL;
		}
		if (property == CSS_PROP_FONT_SIZE_ADJUST) {
			struct values_fixed fixed;
			char buf[64];
			const char *metric;
			size_t at;
			size_t flen;
			double num;
			int has_num;
			int adjusted;

			if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none")) {
				value->keyword = 0;
				value->ident = NULL;
				return 0;
			}
			if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "from-font")) {
				/* A negative number says the ratio is the face's own (from-font). */
				value->keyword = CSS_FONT_ADJUST_EX_HEIGHT;
				value->number = -1.0f;
				value->ident = css_atom_from_ascii(parse->heap, "from-font");
				return value->ident != NULL ? 0 : ENOMEM;
			}
			metric = NULL;
			adjusted = CSS_FONT_ADJUST_EX_HEIGHT;
			at = 0;
			if (tokens[0].type == CSS_TOKEN_IDENT) {
				if (css_ident_equal(&tokens[0], "ex-height")) {
					metric = "";
				} else if (css_ident_equal(&tokens[0], "cap-height")) {
					metric = "cap-height";
					adjusted = CSS_FONT_ADJUST_CAP_HEIGHT;
				} else if (css_ident_equal(&tokens[0], "ch-width")) {
					metric = "ch-width";
					adjusted = CSS_FONT_ADJUST_CH_WIDTH;
				} else if (css_ident_equal(&tokens[0], "ic-width")) {
					metric = "ic-width";
					adjusted = CSS_FONT_ADJUST_IC_WIDTH;
				} else if (css_ident_equal(&tokens[0], "ic-height")) {
					metric = "ic-height";
					adjusted = CSS_FONT_ADJUST_IC_HEIGHT;
				} else {
					return EINVAL;
				}
				at = values_skip_space(tokens, count, 1U);
				if (at >= count)
					return EINVAL;
			}
			has_num = 0;
			num = 0.0;
			if (at + 1U == count && tokens[at].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[at], "from-font")) {
				if (metric != NULL && metric[0] != '\0')
					snprintf(buf, sizeof(buf), "%s from-font", metric);
				else
					snprintf(buf, sizeof(buf), "from-font");
				value->keyword = adjusted;
				value->number = -1.0f;
				value->ident = css_atom_from_ascii(parse->heap, buf);
				return value->ident != NULL ? 0 : ENOMEM;
			}
			if (at + 1U == count && tokens[at].type == CSS_TOKEN_NUMBER && tokens[at].number >= 0.0) {
				num = tokens[at].number;
				has_num = 1;
			} else if (tokens[at].type == CSS_TOKEN_FUNCTION) {
				flen = values_function_length(tokens + at, count - at);
				if (at + flen == count && values_fixed_calc(tokens + at, flen, &fixed) == 0 && fixed.type == VALUES_FIXED_NUMBER) {
					num = fixed.value < 0.0 ? 0.0 : fixed.value;
					has_num = 1;
				}
			}
			if (!has_num)
				return EINVAL;
			if (metric != NULL && metric[0] != '\0')
				snprintf(buf, sizeof(buf), "%s %.6g", metric, num);
			else
				snprintf(buf, sizeof(buf), "%.6g", num);
			value->keyword = adjusted;
			value->number = (float)num;
			value->ident = css_atom_from_ascii(parse->heap, buf);
			return value->ident != NULL ? 0 : ENOMEM;
		}
		if (property == CSS_PROP_FONT_VARIATION_SETTINGS || property == CSS_PROP_FONT_FEATURE_SETTINGS) {
			struct values_fixed fixed;
			struct wb_units text;
			char nbuf[64];
			size_t at;
			size_t flen;
			size_t ti;
			uint16_t quote;
			int entries;
			int is_num;
			double num;

			if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "normal")) {
				value->keyword = 0;
				value->ident = NULL;
				return 0;
			}
			wb_units_init(&text);
			at = 0;
			entries = 0;
			quote = '"';
			while (at < count) {
				at = values_skip_space(tokens, count, at);
				if (at >= count || tokens[at].type != CSS_TOKEN_STRING || tokens[at].length != 4U) {
					wb_units_release(&text);
					return EINVAL;
				}
				if (entries > 0) {
					uint16_t sep[2];

					sep[0] = ',';
					sep[1] = ' ';
					if (wb_units_append(&text, sep, 2U) != 0) {
						wb_units_release(&text);
						return ENOMEM;
					}
				}
				if (wb_units_append(&text, &quote, 1U) != 0 ||
				    wb_units_append(&text, tokens[at].text, tokens[at].length) != 0 ||
				    wb_units_append(&text, &quote, 1U) != 0) {
					wb_units_release(&text);
					return ENOMEM;
				}
				at = values_skip_space(tokens, count, at + 1U);
				if (property == CSS_PROP_FONT_VARIATION_SETTINGS) {
					is_num = 0;
					num = 0.0;
					if (at < count && tokens[at].type == CSS_TOKEN_NUMBER) {
						num = tokens[at].number;
						is_num = 1;
						at = values_skip_space(tokens, count, at + 1U);
					} else if (at < count && tokens[at].type == CSS_TOKEN_FUNCTION) {
						flen = values_function_length(tokens + at, count - at);
						if (values_fixed_calc(tokens + at, flen, &fixed) == 0 && fixed.type == VALUES_FIXED_NUMBER) {
							num = fixed.value;
							is_num = 1;
							at = values_skip_space(tokens, count, at + flen);
						}
					}
					if (!is_num) {
						wb_units_release(&text);
						return EINVAL;
					}
					snprintf(nbuf, sizeof(nbuf), " %.6g", num);
					for (ti = 0; nbuf[ti] != '\0'; ti++) {
						uint16_t ch = (uint16_t)(unsigned char)nbuf[ti];

						if (wb_units_append(&text, &ch, 1U) != 0) {
							wb_units_release(&text);
							return ENOMEM;
						}
					}
				} else if (at < count && tokens[at].type != CSS_TOKEN_COMMA) {
					long ival;

					ival = 1;
					if (tokens[at].type == CSS_TOKEN_NUMBER) {
						if (!tokens[at].integer || tokens[at].number < 0.0) {
							wb_units_release(&text);
							return EINVAL;
						}
						ival = tokens[at].number > 2147483647 ? 2147483647L : (long)tokens[at].number;
						at = values_skip_space(tokens, count, at + 1U);
					} else if (tokens[at].type == CSS_TOKEN_FUNCTION) {
						flen = values_function_length(tokens + at, count - at);
						if (values_fixed_calc(tokens + at, flen, &fixed) != 0 || fixed.type != VALUES_FIXED_NUMBER) {
							wb_units_release(&text);
							return EINVAL;
						}
						/* Not a number is 0; the most a value holds is 2147483647. */
						num = fixed.value > 0.0 ? fixed.value : 0.0;
						ival = num > 2147483647.0 ? 2147483647L : (long)floor(num + 0.5);
						at = values_skip_space(tokens, count, at + flen);
					} else if (tokens[at].type == CSS_TOKEN_IDENT) {
						if (css_ident_equal(&tokens[at], "on"))
							ival = 1;
						else if (css_ident_equal(&tokens[at], "off"))
							ival = 0;
						else {
							wb_units_release(&text);
							return EINVAL;
						}
						at = values_skip_space(tokens, count, at + 1U);
					} else {
						wb_units_release(&text);
						return EINVAL;
					}
					if (ival != 1) {
						snprintf(nbuf, sizeof(nbuf), " %ld", ival);
						for (ti = 0; nbuf[ti] != '\0'; ti++) {
							uint16_t ch = (uint16_t)(unsigned char)nbuf[ti];

							if (wb_units_append(&text, &ch, 1U) != 0) {
								wb_units_release(&text);
								return ENOMEM;
							}
						}
					}
				}
				entries++;
				if (at < count) {
					if (tokens[at].type != CSS_TOKEN_COMMA) {
						wb_units_release(&text);
						return EINVAL;
					}
					at++;
					if (at >= count) {
						wb_units_release(&text);
						return EINVAL;
					}
				}
			}
			if (entries == 0) {
				wb_units_release(&text);
				return EINVAL;
			}
			value->keyword = 1;
			value->ident = css_atom_from_units(parse->heap, text.data, text.length);
			wb_units_release(&text);
			return value->ident != NULL ? 0 : ENOMEM;
		}
		/* No other property reaches here. */
		return EINVAL;
	}

	/* clip-path takes a shape. */
	if (property == CSS_PROP_CLIP_PATH) {
		/* Parse the selected component with its established native grammar. */
		error = values_clip_path(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* marker-start, marker-mid and marker-end take none or url(). */
	if (property == CSS_PROP_MARKER_START || property == CSS_PROP_MARKER_MID || property == CSS_PROP_MARKER_END) {
		if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
		if (tokens[0].type == CSS_TOKEN_URL || (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url")))
			return values_url(parse, tokens, count, value);
		return EINVAL;
	}

	/* clip takes auto or rect(). */
	if (property == CSS_PROP_CLIP) {
		/* Parse the selected component with its established native grammar. */
		error = values_clip(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* A grid template takes a list of tracks. */
	if (property == CSS_PROP_GRID_TEMPLATE_COLUMNS ||
	    property == CSS_PROP_GRID_TEMPLATE_ROWS) {
		/* Parse the selected component with its established native grammar. */
		error = values_tracks(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Named grid areas are strings of cells. */
	if (property == CSS_PROP_GRID_TEMPLATE_AREAS) {
		/* Parse the selected component with its established native grammar. */
		error = values_areas(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Automatic grid placement has its own keyword grammar. */
	if (property == CSS_PROP_GRID_AUTO_FLOW) {
		/* Parse the selected component with its established native grammar. */
		error = values_grid_auto_flow(tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Implicit track sizes retain their existing list grammar. */
	if (property == CSS_PROP_GRID_AUTO_COLUMNS ||
	    property == CSS_PROP_GRID_AUTO_ROWS) {
		/* Parse the selected component with its established native grammar. */
		error = values_auto_tracks(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* A grid line: auto, a number, or span and a number. */
	if (property >= CSS_PROP_GRID_COLUMN_START &&
	    property <= CSS_PROP_GRID_ROW_END) {
		/* Parse the selected component with its established native grammar. */
		error = values_grid_line(parse, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* The outline's width is a border's. */
	if (property == CSS_PROP_OUTLINE_WIDTH || property == CSS_PROP_TEXT_STROKE_WIDTH) {
		/* Parse the selected component with its established native grammar. */
		error = values_single(parse, CSS_PROP_BORDER_TOP_WIDTH, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Its style is a border's except hidden, and auto carries its own keyword code (10). */
	if (property == CSS_PROP_OUTLINE_STYLE) {
		is_auto = css_ident_equal(&tokens[0], "auto");
		if (count == 1 &&
		    is_auto) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 10;
			return 0;
		}

		/* hidden is no outline's style: it makes the whole declaration invalid. */
		if (count == 1 &&
		    css_ident_equal(&tokens[0], "hidden"))
			return EINVAL;

		/* Any other style uses the existing border-style grammar. */
		error = values_single(parse, CSS_PROP_BORDER_TOP_STYLE, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* The column rule's width, style and color are a border's (its style may be hidden). */
	if (property == CSS_PROP_COLUMN_RULE_WIDTH || property == CSS_PROP_COLUMN_RULE_STYLE ||
	    property == CSS_PROP_COLUMN_RULE_COLOR) {
		/* Parse the selected component with its established native grammar. */
		error = values_single(parse, property == CSS_PROP_COLUMN_RULE_WIDTH ? CSS_PROP_BORDER_TOP_WIDTH :
		    property == CSS_PROP_COLUMN_RULE_STYLE ? CSS_PROP_BORDER_TOP_STYLE : CSS_PROP_BORDER_TOP_COLOR, tokens, count, value);
		if (error != 0)
			return error;

		/* The width is a length: no percentage, and no calculation of one. */
		if (property == CSS_PROP_COLUMN_RULE_WIDTH && value->kind == CSS_VALUE_LENGTH &&
		    (value->unit == CSS_DUNIT_PERCENT || (value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc))))
			return EINVAL;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Its color is a border's, and invert the current color. */
	if (property == CSS_PROP_OUTLINE_COLOR) {
		is_auto = css_ident_equal(&tokens[0], "invert");
		if (count == 1 &&
		    is_auto) {
			value->kind = CSS_VALUE_COLOR;
			value->color = CSS_CURRENT_COLOR;
			return 0;
		}

		/* Any other color uses the existing border-color grammar. */
		error = values_single(parse, CSS_PROP_BORDER_TOP_COLOR, tokens, count, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* offset-rotate: auto or reverse, an angle, or both in either order. */
	if (property == CSS_PROP_OFFSET_ROTATE)
		return values_offset_rotate(tokens, count, value);

	/* offset-path: none, a path, a ray, a basic shape, a reference or a box. */
	if (property == CSS_PROP_OFFSET_PATH)
		return values_offset_path(parse, tokens, count, value);

	/* offset-distance: one length or percentage, a negative one or a calculation too. */
	if (property == CSS_PROP_OFFSET_DISTANCE) {
		if (tokens[0].type == CSS_TOKEN_FUNCTION && values_function_length(tokens, count) == count)
			return values_calc(parse, property, tokens, count, value);
		if (count != 1U)
			return EINVAL;
		return values_length(&tokens[0], 0, value);
	}

	/* perspective: none, or a length that is not negative (a calculation is held at zero when it is used), and no percentage. */
	if (property == CSS_PROP_PERSPECTIVE) {
		if (tokens[0].type == CSS_TOKEN_FUNCTION && values_function_length(tokens, count) == count) {
			error = values_calc(parse, property, tokens, count, value);
			if (error != 0)
				return error;
			if (value->kind != CSS_VALUE_LENGTH || (value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc)))
				return EINVAL;
			return 0;
		}
		if (count != 1 || tokens[0].type == CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_UNIT_NONE;
			return 0;
		}
		error = values_length(&tokens[0], 0, value);
		if (error != 0 || value->number < 0)
			return EINVAL;
		return 0;
	}

	/* text-size-adjust: auto, none (100%), or a percentage that is not negative (a calculation is held at zero). */
	if (property == CSS_PROP_TEXT_SIZE_ADJUST) {
		struct values_fixed fixed;

		value->kind = CSS_VALUE_NUMBER;
		if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
			if (css_ident_equal(&tokens[0], "auto")) {
				value->number = -1.0f;
				return 0;
			}
			if (css_ident_equal(&tokens[0], "none")) {
				value->number = 100.0f;
				return 0;
			}
			return EINVAL;
		}
		if (count == 1U && tokens[0].type == CSS_TOKEN_PERCENTAGE && tokens[0].number >= 0.0) {
			value->number = (float)tokens[0].number;
			return 0;
		}
		if (count > 1U && tokens[0].type == CSS_TOKEN_FUNCTION) {
			error = values_fixed_calc(tokens, count, &fixed);
			if (error == 0 && fixed.type == VALUES_FIXED_PERCENT) {
				value->number = (float)(fixed.value < 0.0 ? 0.0 : fixed.value);
				return 0;
			}
		}
		return EINVAL;
	}

	/* tab-size: a number or a length, neither negative (a calculation is held at zero when it is used), and no percentage. */
	if (property == CSS_PROP_TAB_SIZE) {
		if (tokens[0].type == CSS_TOKEN_FUNCTION && values_function_length(tokens, count) == count) {
			error = values_calc(parse, property, tokens, count, value);
			if (error != 0)
				return error;
			if (value->kind == CSS_VALUE_LENGTH && value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc))
				return EINVAL;
			return 0;
		}
		if (count != 1 || tokens[0].type == CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			value->kind = CSS_VALUE_NUMBER;
			value->number = (float)tokens[0].number;
			return 0;
		}
		return values_length(&tokens[0], 0, value);
	}

	/* A length may be a calculation, which is a function of several tokens. */
	takes_length = values_takes_length(property);
	if (takes_length &&
	    tokens[0].type == CSS_TOKEN_FUNCTION) {
		used = values_function_length(tokens, count);
		if (used == count) {
			error = values_calc(parse, property, tokens, count, value);
			if (error != 0)
				return error;

			/*
			 * border-*-width, outline-width, outline-offset, column-width and border-spacing are lengths alone:
			 * a calculation with a percentage is no value of theirs.
			 */
			if ((property == CSS_PROP_OUTLINE_OFFSET || property == CSS_PROP_COLUMN_WIDTH ||
			     property == CSS_PROP_BORDER_SPACING_X || property == CSS_PROP_BORDER_SPACING_Y ||
			     property == CSS_PROP_CONTAIN_INTRINSIC_WIDTH || property == CSS_PROP_CONTAIN_INTRINSIC_HEIGHT ||
			     (property >= CSS_PROP_BORDER_TOP_WIDTH && property <= CSS_PROP_BORDER_LEFT_WIDTH) ||
			     (property >= CSS_PROP_SCROLL_MARGIN_TOP && property <= CSS_PROP_SCROLL_MARGIN_LEFT)) &&
			    value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc))
				return EINVAL;

			/* Succeeded: the existing calculation grammar parsed the whole component. */
			return 0;
		}
	}

	/* scroll-margin is a length (no percentage); scroll-padding is auto, a length or a percentage. */
	if (property >= CSS_PROP_SCROLL_MARGIN_TOP && property <= CSS_PROP_SCROLL_PADDING_LEFT) {
		if (count != 1U)
			return EINVAL;
		if (property >= CSS_PROP_SCROLL_PADDING_TOP && tokens[0].type == CSS_TOKEN_IDENT) {
			if (!css_ident_equal(&tokens[0], "auto"))
				return EINVAL;
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_UNIT_AUTO;
			return 0;
		}
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;
		if (property <= CSS_PROP_SCROLL_MARGIN_LEFT && value->unit == CSS_DUNIT_PERCENT)
			return EINVAL;
		return 0;
	}

	/*
	 * contain-intrinsic-width and -height: none or a length (not negative, no percentage), each of them after auto; the
	 * auto is kept in the value's integer.
	 */
	if (property == CSS_PROP_CONTAIN_INTRINSIC_WIDTH || property == CSS_PROP_CONTAIN_INTRINSIC_HEIGHT) {
		first = 0;
		is_auto = 0;
		if (tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "auto")) {
			is_auto = 1;
			first = 1;
			while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
				first++;
			if (first >= count)
				return EINVAL;
		}
		if (count - first == 1U && tokens[first].type == CSS_TOKEN_IDENT) {
			if (!css_ident_equal(&tokens[first], "none"))
				return EINVAL;
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_UNIT_NONE;
		} else if (tokens[first].type == CSS_TOKEN_FUNCTION) {
			if (values_function_length(tokens + first, count - first) != count - first)
				return EINVAL;
			error = values_calc(parse, property, tokens + first, count - first, value);
			if (error != 0)
				return error;
			if (value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc))
				return EINVAL;
		} else {
			if (count - first != 1U || tokens[first].type == CSS_TOKEN_PERCENTAGE)
				return EINVAL;
			error = values_length(&tokens[first], 0, value);
			if (error != 0)
				return error;
			if (value->number < 0)
				return EINVAL;
		}
		value->integer = is_auto;
		return 0;
	}

	/* x, y, cx and cy: a length or percentage; r, rx and ry are not negative (rx and ry may be auto); a bare number is pixels. */
	if (property >= CSS_PROP_SVG_X && property <= CSS_PROP_SVG_RY) {
		if (count != 1U)
			return EINVAL;
		if ((property == CSS_PROP_SVG_RX || property == CSS_PROP_SVG_RY) && tokens[0].type == CSS_TOKEN_IDENT) {
			if (!css_ident_equal(&tokens[0], "auto"))
				return EINVAL;
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_UNIT_AUTO;
			return 0;
		}
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = (float)tokens[0].number;
			value->unit = CSS_DUNIT_PX;
		} else {
			error = values_length(&tokens[0], 0, value);
			if (error != 0)
				return error;
		}
		if (property >= CSS_PROP_SVG_R && value->number < 0)
			return EINVAL;
		return 0;
	}

	/* Alignment properties also take "first baseline", "last baseline" and an overflow position. */
	if (count > 1U &&
	    (property == CSS_PROP_JUSTIFY_CONTENT ||
	     property == CSS_PROP_JUSTIFY_ITEMS ||
	     property == CSS_PROP_ALIGN_ITEMS || property == CSS_PROP_ALIGN_CONTENT ||
	     property == CSS_PROP_ALIGN_SELF || property == CSS_PROP_JUSTIFY_SELF)) {
		/* Read exactly two alignment identifiers, ignoring whitespace tokens. */
		words = 0;
		parts[0] = NULL;
		parts[1] = NULL;
		for (word = 0; word < count; word++) {
			if (tokens[word].type == CSS_TOKEN_WHITESPACE)
				continue;
			if (tokens[word].type != CSS_TOKEN_IDENT ||
			    words >= 2U)
				return EINVAL;
			parts[words] = &tokens[word];
			words++;
		}

		/* A two-word alignment may now be classified without consuming other tokens. */
		if (words != 2U)
			return EINVAL;

		/* Baseline positions retain the original short-circuit order of keyword classification. */
		is_baseline = css_ident_equal(parts[1], "baseline");
		is_first = 0;
		is_last = 0;
		if (is_baseline) {
			is_first = css_ident_equal(parts[0], "first");
			if (!is_first)
				is_last = css_ident_equal(parts[0], "last");
		}

		/* The last baseline is the end edge marked as a last baseline; the first one remains a baseline. */
		if (is_baseline &&
		    (is_first ||
		     is_last)) {
			value->kind = CSS_VALUE_KEYWORD;
			is_last = css_ident_equal(parts[0], "last");
			value->keyword = CSS_ALIGN_BASELINE;
			if (is_last)
				value->keyword = CSS_ALIGN_END | 0x2000;

			/* Succeeded: the two-word baseline position is represented. */
			return 0;
		}

		/* justify-items accepts legacy paired with left, right, or center in either order. */
		if (property == CSS_PROP_JUSTIFY_ITEMS &&
		    (css_ident_equal(parts[0], "legacy") || css_ident_equal(parts[1], "legacy"))) {
			const struct css_token *other;

			other = css_ident_equal(parts[0], "legacy") ? parts[1] : parts[0];
			value->kind = CSS_VALUE_KEYWORD;
			if (css_ident_equal(other, "left"))
				value->keyword = CSS_ALIGN_LEFT | 0x8000;
			else if (css_ident_equal(other, "right"))
				value->keyword = CSS_ALIGN_RIGHT | 0x8000;
			else if (css_ident_equal(other, "center"))
				value->keyword = CSS_ALIGN_CENTER | 0x8000;
			else
				return EINVAL;
			return 0;
		}

		/* Only safe or unsafe can prefix the remaining single-position parser. */
		is_safe = css_ident_equal(parts[0], "safe");
		if (!is_safe) {
			is_unsafe = css_ident_equal(parts[0], "unsafe");
			if (!is_unsafe)
				return EINVAL;
		}

		/* A failed position parse cannot inspect or modify its result keyword. */
		error = values_single(parse, property, parts[1], 1U, value);
		if (error != 0)
			return error;

		/* safe and unsafe apply only to positional alignment keywords. */
		if (value->keyword != CSS_ALIGN_START && value->keyword != CSS_ALIGN_END &&
		    value->keyword != CSS_ALIGN_CENTER && value->keyword != CSS_ALIGN_FLEX_START &&
		    value->keyword != CSS_ALIGN_FLEX_END && value->keyword != CSS_ALIGN_SELF_START &&
		    value->keyword != CSS_ALIGN_SELF_END && value->keyword != CSS_ALIGN_LEFT &&
		    value->keyword != CSS_ALIGN_RIGHT && value->keyword != CSS_ALIGN_ANCHOR_CENTER)
			return EINVAL;
		is_safe = css_ident_equal(parts[0], "safe");
		if (is_safe)
			value->keyword |= 0x1000;
		else
			value->keyword |= 0x4000;

		/* Succeeded: the overflow-position flag is retained. */
		return 0;
	}

	/* One axis of background-position: a keyword, a length, or an edge and its offset. */
	if (property == CSS_PROP_BACKGROUND_POSITION_X ||
	    property == CSS_PROP_BACKGROUND_POSITION_Y) {
		error = values_position_split(tokens, count, places, &words);
		if (error != 0)
			return error;
		if (words == 0 ||
		    words > 2U)
			return EINVAL;

		/* A word that cannot be on this axis is invalid. */
		edge = values_position_axis_edge(property, &places[0]);
		if (edge < 0)
			return EINVAL;

		/* One part: an edge or a length. */
		if (words == 1U) {
			if (edge == 0)
				return values_position_length(parse, &places[0], value);
			return values_position_place(parse, edge, NULL, value);
		}

		/* Two parts: an edge and the offset from it. */
		if (edge == 0 ||
		    edge == 'c' ||
		    values_position_edge(&places[1]) != 0)
			return EINVAL;
		return values_position_place(parse, edge, &places[1], value);
	}

	/* An opacity (and the SVG fill, stroke, stop and flood ones) may be a calculation of numbers or of percentages. */
	if ((property == CSS_PROP_OPACITY || property == CSS_PROP_FILL_OPACITY || property == CSS_PROP_STROKE_OPACITY ||
	     property == CSS_PROP_STOP_OPACITY || property == CSS_PROP_FLOOD_OPACITY) &&
	    count > 1 && tokens[0].type == CSS_TOKEN_FUNCTION) {
		if (values_fixed_calc(tokens, count, &fixed) != 0 ||
		    (fixed.type != VALUES_FIXED_NUMBER && fixed.type != VALUES_FIXED_PERCENT))
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = fixed.type == VALUES_FIXED_PERCENT ? fixed.value / 100.0f : fixed.value;
		return 0;
	}

	/* display also takes its multi-keyword forms. */
	if (property == CSS_PROP_DISPLAY &&
	    count > 1U)
		return values_display_words(tokens, count, value);

	/* font-style also takes oblique with an angle after it. */
	if (property == CSS_PROP_FONT_STYLE && count > 1U && css_ident_equal(&tokens[0], "oblique")) {
		first = values_skip_space(tokens, count, 1U);
		error = values_oblique_angle(tokens + first, count - first, &keyword, &value->number);
		if (error != 0)
			return error;
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = keyword;
		return 0;
	}

	/* The other properties take one token. */
	if (count != 1)
		return EINVAL;

	/* The keyword properties. */
	table = NULL;
	switch (property) {
	case CSS_PROP_DISPLAY:
		table = values_display;
		break;
	case CSS_PROP_POSITION:
		table = values_position;
		break;
	case CSS_PROP_FLOAT:
		table = values_float;
		break;
	case CSS_PROP_CLEAR:
		table = values_clear;
		break;
	case CSS_PROP_OVERFLOW:
	case CSS_PROP_OVERFLOW_X:
	case CSS_PROP_OVERFLOW_Y:
	case CSS_PROP_OVERFLOW_INLINE:
	case CSS_PROP_OVERFLOW_BLOCK:
		table = values_overflow;
		break;
	case CSS_PROP_OVERSCROLL_X:
	case CSS_PROP_OVERSCROLL_Y:
	case CSS_PROP_OVERSCROLL_INLINE:
	case CSS_PROP_OVERSCROLL_BLOCK:
		table = values_overscroll;
		break;
	case CSS_PROP_SCROLLBAR_WIDTH:
		table = values_scrollbar_width;
		break;
	case CSS_PROP_SCROLL_BEHAVIOR:
		table = values_scroll_behavior;
		break;
	case CSS_PROP_VISIBILITY:
		table = values_visibility;
		break;
	case CSS_PROP_OVERLAY:
		table = values_overlay;
		break;
	case CSS_PROP_BORDER_TOP_STYLE:
	case CSS_PROP_BORDER_RIGHT_STYLE:
	case CSS_PROP_BORDER_BOTTOM_STYLE:
	case CSS_PROP_BORDER_LEFT_STYLE:
		table = values_border_style;
		break;
	case CSS_PROP_FONT_STYLE:
		table = values_font_style;
		break;
	case CSS_PROP_TEXT_ALIGN:
		table = values_text_align;
		break;
	case CSS_PROP_TEXT_ALIGN_LAST:
		table = values_text_align_last;
		break;
	case CSS_PROP_DIRECTION:
		table = values_direction;
		break;
	case CSS_PROP_UNICODE_BIDI:
		table = values_unicode_bidi;
		break;
	case CSS_PROP_WRITING_MODE:
		table = values_writing_mode;
		break;
	case CSS_PROP_TEXT_ORIENTATION:
		table = values_text_orientation;
		break;
	case CSS_PROP_TEXT_COMBINE:
		table = values_text_combine;
		break;
	case CSS_PROP_CONTAINER_TYPE:
		table = values_container_type;
		break;
	case CSS_PROP_OBJECT_FIT:
		table = values_object_fit;
		break;
	case CSS_PROP_OVERFLOW_ANCHOR:
		table = values_overflow_anchor;
		break;
	case CSS_PROP_BACKFACE_VISIBILITY:
		table = values_backface_visibility;
		break;
	case CSS_PROP_TRANSFORM_STYLE:
		table = values_transform_style;
		break;
	case CSS_PROP_BORDER_COLLAPSE:
		table = values_border_collapse;
		break;
	case CSS_PROP_CAPTION_SIDE:
		table = values_caption_side;
		break;
	case CSS_PROP_TABLE_LAYOUT:
		table = values_table_layout;
		break;
	case CSS_PROP_COLUMN_FILL:
		table = values_column_fill;
		break;
	case CSS_PROP_COLUMN_SPAN:
		table = values_column_span;
		break;
	case CSS_PROP_BREAK_BEFORE:
	case CSS_PROP_BREAK_AFTER:
		table = values_break;
		break;
	case CSS_PROP_BREAK_INSIDE:
		table = values_break_inside;
		break;
	case CSS_PROP_CURSOR:
		table = values_cursor;
		break;
	case CSS_PROP_POINTER_EVENTS:
		table = values_pointer_events;
		break;
	case CSS_PROP_USER_SELECT:
		table = values_user_select;
		break;
	case CSS_PROP_IMAGE_RENDERING:
		table = values_image_rendering;
		break;
	case CSS_PROP_TRANSFORM_BOX:
		table = values_transform_box;
		break;
	case CSS_PROP_STROKE_LINECAP:
		table = values_stroke_linecap;
		break;
	case CSS_PROP_STROKE_LINEJOIN:
		table = values_stroke_linejoin;
		break;
	case CSS_PROP_FILL_RULE:
	case CSS_PROP_CLIP_RULE:
		table = values_fill_rule;
		break;
	case CSS_PROP_MASK_TYPE:
		table = values_mask_types;
		break;
	case CSS_PROP_TEXT_ANCHOR:
		table = values_text_anchor;
		break;
	case CSS_PROP_DOMINANT_BASELINE:
		table = values_dominant_baseline;
		break;
	case CSS_PROP_TEXT_TRANSFORM:
		/* Use the exact four native computed transform keywords. */
		table = values_text_transform;
		break;
	case CSS_PROP_WHITE_SPACE_COLLAPSE:
		table = values_white_space_collapse;
		break;
	case CSS_PROP_TEXT_WRAP_MODE:
		table = values_text_wrap_mode;
		break;
	case CSS_PROP_TEXT_WRAP_STYLE:
		table = values_text_wrap_style;
		break;
	case CSS_PROP_TEXT_BOX_TRIM:
		table = values_text_box_trim;
		break;
	case CSS_PROP_TEXT_SPACING_TRIM:
		table = values_text_spacing_trim;
		break;
	case CSS_PROP_RESIZE:
		table = values_resize;
		break;
	case CSS_PROP_TEXT_RENDERING:
		table = values_text_rendering;
		break;
	case CSS_PROP_PRINT_COLOR_ADJUST:
		table = values_print_color_adjust;
		break;
	case CSS_PROP_FONT_SMOOTHING:
		table = values_font_smoothing;
		break;
	case CSS_PROP_FORCED_COLOR_ADJUST:
		table = values_forced_color_adjust;
		break;
	case CSS_PROP_EMPTY_CELLS:
		table = values_empty_cells;
		break;
	case CSS_PROP_TEXT_OVERFLOW:
		table = values_text_overflow;
		break;
	case CSS_PROP_BOX_ORIENT:
		table = values_box_orient;
		break;
	case CSS_PROP_APPEARANCE:
		table = values_appearance;
		break;
	case CSS_PROP_FIELD_SIZING:
		table = values_field_sizing;
		break;
	case CSS_PROP_WORD_BREAK:
		table = values_word_break;
		break;
	case CSS_PROP_LINE_BREAK:
		table = values_line_break;
		break;
	case CSS_PROP_WEBKIT_LINE_BREAK:
		table = values_webkit_line_break;
		break;
	case CSS_PROP_HYPHENS:
		table = values_hyphens;
		break;
	case CSS_PROP_OVERFLOW_WRAP:
		table = values_overflow_wrap;
		break;
	case CSS_PROP_RUBY_POSITION:
		table = values_ruby_position;
		break;
	case CSS_PROP_RUBY_ALIGN:
		table = values_ruby_align;
		break;
	case CSS_PROP_RUBY_OVERHANG:
		table = values_ruby_overhang;
		break;
	case CSS_PROP_MATH_STYLE:
	case CSS_PROP_MATH_SHIFT:
		table = values_math_style;
		break;
	case CSS_PROP_TEXT_DECORATION_STYLE:
		table = values_decoration_styles;
		break;
	case CSS_PROP_TEXT_DECORATION_SKIP_INK:
		table = values_decoration_skip_inks;
		break;
	case CSS_PROP_LIST_STYLE_TYPE:
		/* A string, or a counter style that numbers the items; the other keywords are in the table. */
		error = values_list_type(parse, &tokens[0], value);
		if (error != EINVAL)
			return error;
		table = values_list_style;
		break;
	case CSS_PROP_LIST_STYLE_POSITION:
		table = values_list_position;
		break;
	case CSS_PROP_BACKGROUND_CLIP:
		table = values_background_clip;
		break;
	case CSS_PROP_BACKGROUND_ORIGIN:
		table = values_background_origin;
		break;
	case CSS_PROP_BOX_SIZING:
		table = values_box_sizing;
		break;
	case CSS_PROP_BOX_DECORATION_BREAK:
		table = values_box_decoration_break;
		break;
	case CSS_PROP_CONTENT_VISIBILITY:
		table = values_content_visibility;
		break;
	case CSS_PROP_FLEX_DIRECTION:
		table = values_flex_direction;
		break;
	case CSS_PROP_FLEX_WRAP:
		table = values_flex_wrap;
		break;
	case CSS_PROP_JUSTIFY_ITEMS:
		if (css_ident_equal(&tokens[0], "legacy")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = CSS_ALIGN_NORMAL | 0x8000;
			return 0;
		}
		table = values_align;
		break;
	case CSS_PROP_JUSTIFY_CONTENT:
	case CSS_PROP_ALIGN_ITEMS:
	case CSS_PROP_ALIGN_CONTENT:
	case CSS_PROP_ALIGN_SELF:
	case CSS_PROP_JUSTIFY_SELF:
		table = values_align;
		break;
	default:
		break;
	}

	/* A keyword property takes a keyword of its table. */
	if (table != NULL) {
		found = values_keyword(table, &tokens[0], &keyword);
		if (!found)
			return EINVAL;
		/* Physical left and right belong to justify-content, never align-* properties. */
		if ((property == CSS_PROP_ALIGN_ITEMS ||
		     property == CSS_PROP_ALIGN_CONTENT ||
		     property == CSS_PROP_ALIGN_SELF) &&
		    (keyword == CSS_ALIGN_LEFT || keyword == CSS_ALIGN_RIGHT))
			return EINVAL;
		/* Content-distribution keywords belong to align-content and justify-content only. */
		if ((property == CSS_PROP_ALIGN_ITEMS ||
		     property == CSS_PROP_JUSTIFY_ITEMS ||
		     property == CSS_PROP_ALIGN_SELF ||
		     property == CSS_PROP_JUSTIFY_SELF) &&
		    (keyword == CSS_ALIGN_SPACE_BETWEEN ||
		     keyword == CSS_ALIGN_SPACE_AROUND ||
		     keyword == CSS_ALIGN_SPACE_EVENLY))
			return EINVAL;
		/* auto is a self-alignment only. */
		if ((property == CSS_PROP_JUSTIFY_ITEMS || property == CSS_PROP_ALIGN_ITEMS ||
		     property == CSS_PROP_JUSTIFY_CONTENT || property == CSS_PROP_ALIGN_CONTENT) &&
		    keyword == CSS_ALIGN_AUTO)
			return EINVAL;
		/* anchor-center is a self-alignment. */
		if (table == values_align && keyword == CSS_ALIGN_ANCHOR_CENTER &&
		    property != CSS_PROP_ALIGN_SELF && property != CSS_PROP_JUSTIFY_SELF)
			return EINVAL;
		if (property == CSS_PROP_JUSTIFY_CONTENT ||
		    property == CSS_PROP_ALIGN_ITEMS ||
		    property == CSS_PROP_ALIGN_CONTENT) {
			if (keyword == CSS_ALIGN_SELF_START)
				keyword = CSS_ALIGN_START;
			if (keyword == CSS_ALIGN_SELF_END)
				keyword = CSS_ALIGN_END;
		}

		/* Publish the validated native keyword after its property-specific restrictions. */
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = keyword;
		return 0;
	}

	/* vertical-align: a keyword, or a length or percentage that raises the box. */
	if (property == CSS_PROP_VERTICAL_ALIGN) {
		found = values_keyword(values_vertical_align, &tokens[0], &keyword);
		if (found) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = keyword;
			return 0;
		}

		/* A length or a percentage. */
		error = values_length(&tokens[0], 0, value);
		return error;
	}

	/* stroke-miterlimit: a non-negative number. */
	if (property == CSS_PROP_STROKE_MITERLIMIT) {
		if (tokens[0].type != CSS_TOKEN_NUMBER || tokens[0].number < 0)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = (float)tokens[0].number;
		return 0;
	}

	/* stroke-width: a length or percentage that is not negative; a bare number is in pixels. */
	if (property == CSS_PROP_STROKE_WIDTH) {
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			if (tokens[0].number < 0)
				return EINVAL;
			value->kind = CSS_VALUE_LENGTH;
			value->number = (float)tokens[0].number;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}
		error = values_length(&tokens[0], 0, value);
		if (error != 0 || value->number < 0)
			return EINVAL;
		return 0;
	}

	/* stroke-dashoffset: a length, percentage or bare pixel number (negative allowed). */
	if (property == CSS_PROP_STROKE_DASHOFFSET) {
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = (float)tokens[0].number;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}
		error = values_length(&tokens[0], 0, value);
		return error;
	}

	/* opacity (and the SVG fill, stroke, stop and flood opacities): a number or a percentage, clamped at computed time. */
	if (property == CSS_PROP_OPACITY || property == CSS_PROP_FILL_OPACITY || property == CSS_PROP_STROKE_OPACITY ||
	    property == CSS_PROP_STOP_OPACITY || property == CSS_PROP_FLOOD_OPACITY) {
		value->kind = CSS_VALUE_NUMBER;
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			value->number = (float)tokens[0].number;
		} else if (tokens[0].type == CSS_TOKEN_PERCENTAGE) {
			value->number = (float)tokens[0].number / 100.0f;
		} else {
			return EINVAL;
		}
		return 0;
	}

	/* A corner's radius on one axis: a length or a percentage that is not negative. */
	if (property >= CSS_PROP_RADIUS_TOP_LEFT_X &&
	    property <= CSS_PROP_RADIUS_END_START_Y) {
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;
		if (value->number < 0)
			return EINVAL;
		return 0;
	}

	/* text-indent, outline-offset and border-spacing: a length. */
	if (property == CSS_PROP_TEXT_INDENT ||
	    property == CSS_PROP_OUTLINE_OFFSET ||
	    property == CSS_PROP_BORDER_SPACING_X || property == CSS_PROP_BORDER_SPACING_Y) {
		/* Parse the selected component with its established native grammar. */
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;

		/* Only text-indent takes a percentage: outline-offset and border-spacing are lengths alone. */
		if (property != CSS_PROP_TEXT_INDENT && value->unit == CSS_DUNIT_PERCENT)
			return EINVAL;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* letter-spacing and word-spacing: normal (no spacing) or a length or percentage. */
	if (property == CSS_PROP_LETTER_SPACING || property == CSS_PROP_WORD_SPACING) {
		if (css_ident_equal(&tokens[0], "normal")) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = 0;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}
		return values_length(&tokens[0], 0, value);
	}

	/* flex-grow and flex-shrink: a number that is not negative. */
	if (property == CSS_PROP_FLEX_GROW ||
	    property == CSS_PROP_FLEX_SHRINK) {
		if (values_unitless_function(&tokens[0], count)) {
			error = values_flex_number(parse, &tokens[0], count, &flex_factor);
			if (error != 1)
				return EINVAL;
			value->kind = CSS_VALUE_NUMBER;
			value->number = flex_factor;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_NUMBER ||
		    tokens[0].number < 0)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		if (tokens[0].number > FLT_MAX) {
			value->number = FLT_MAX;
		} else {
			value->number = (float)tokens[0].number;
		}

		/* Succeeded: the supported factor is finite without rounding its declared source. */
		return 0;
	}

	/* order: an integer. */
	if (property == CSS_PROP_ORDER) {
		if (tokens[0].type != CSS_TOKEN_NUMBER ||
		    !tokens[0].integer)
			return EINVAL;
		values_integer(tokens[0].number, value);
		return 0;
	}

	/* column-count: auto or a positive integer, clamped to 65535 (0 for auto). */
	if (property == CSS_PROP_COLUMN_COUNT) {
		value->kind = CSS_VALUE_NUMBER;
		if (css_ident_equal(&tokens[0], "auto")) {
			value->number = 0;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_NUMBER || !tokens[0].integer || tokens[0].number < 1)
			return EINVAL;
		value->number = tokens[0].number > 65535.0 ? 65535.0f : (float)tokens[0].number;
		return 0;
	}

	/* orphans and widows: a positive integer, held at the most other browsers keep (32767). */
	if (property == CSS_PROP_ORPHANS || property == CSS_PROP_WIDOWS) {
		if (tokens[0].type != CSS_TOKEN_NUMBER || !tokens[0].integer || tokens[0].number < 1)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = tokens[0].number > 32767 ? 32767.0f : (float)tokens[0].number;
		return 0;
	}

	/* -webkit-line-clamp: none (0) or a positive integer, held at the most other browsers keep (2147483647). */
	if (property == CSS_PROP_LINE_CLAMP) {
		if (css_ident_equal(&tokens[0], "none")) {
			value->kind = CSS_VALUE_NUMBER;
			value->number = 0;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_NUMBER || !tokens[0].integer || tokens[0].number < 1)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		if (tokens[0].number > 2147483647)
			value->number = 2147483647.0f;
		else
			value->number = (float)tokens[0].number;
		return 0;
	}

	/* column-width: auto or a length that is not negative (auto is a zero length of unit pixels). */
	if (property == CSS_PROP_COLUMN_WIDTH) {
		if (css_ident_equal(&tokens[0], "auto")) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = 0;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;
		if (value->unit == CSS_DUNIT_PERCENT || value->number < 0 || value->number == 0)
			return EINVAL;
		return 0;
	}

	/* The gaps: normal (none) or a length. */
	if (property == CSS_PROP_ROW_GAP ||
	    property == CSS_PROP_COLUMN_GAP) {
		is_auto = css_ident_equal(&tokens[0], "normal");
		if (is_auto) {
			/* A negative length, which no gap can be, stands for normal. */
			value->kind = CSS_VALUE_LENGTH;
			value->number = -1;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}

		/* A length. */
		/* Parse the selected component with its established native grammar. */
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Separates the content basis from the width-like keywords and lengths. */
	if (property == CSS_PROP_FLEX_BASIS) {
		error = values_flex_basis(&tokens[0], value);
		return error;
	}

	/* z-index: auto or an integer. */
	if (property == CSS_PROP_Z_INDEX) {
		is_auto = css_ident_equal(&tokens[0], "auto");
		if (is_auto) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}

		/* An integer (a number token without a fraction). */
		if (tokens[0].type != CSS_TOKEN_NUMBER ||
		    !tokens[0].integer)
			return EINVAL;
		values_integer(tokens[0].number, value);
		return 0;
	}

	/* font-weight: a keyword or a number from 1 to 1000. */
	if (property == CSS_PROP_FONT_WEIGHT) {
		found = values_keyword(values_font_weight, &tokens[0], &keyword);
		if (found) {
			/* Publish the validated native keyword after its property-specific restrictions. */
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = keyword;
			return 0;
		}

		/* A number keeps its fraction. */
		if (tokens[0].type == CSS_TOKEN_NUMBER && tokens[0].number >= 1 && tokens[0].number <= 1000) {
			value->kind = CSS_VALUE_NUMBER;
			value->number = (float)tokens[0].number;
			return 0;
		}

		/* Anything else is not a weight. */
		return EINVAL;
	}

	/* font-size: a keyword or a length. */
	if (property == CSS_PROP_FONT_SIZE) {
		/* math follows the change of math-depth from the parent. */
		found = css_ident_equal(&tokens[0], "math");
		if (found) {
			value->kind = CSS_VALUE_LENGTH;
			value->unit = CSS_DUNIT_FONT_MATH;
			return 0;
		}

		found = values_keyword(values_font_size, &tokens[0], &keyword);
		if (found) {
			/* A keyword's size at the default size, marked as a keyword so the monospace family can rescale it. */
			value->kind = CSS_VALUE_LENGTH;
			value->number = (float)keyword;
			value->unit = CSS_DUNIT_FONT_KEYWORD;
			return 0;
		}

		/* The relative sizes. */
		found = values_keyword(values_relative_size, &tokens[0], &keyword);
		if (found) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = 120.0f;
			if (keyword < 0)
				value->number = (float)(100.0 / 1.2);
			value->unit = CSS_DUNIT_PERCENT;
			return 0;
		}

		/* Otherwise a length (no keywords). */
		/* Parse the selected component with its established native grammar. */
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* line-height: normal, a number or a length. */
	if (property == CSS_PROP_LINE_HEIGHT) {
		if (tokens[0].type == CSS_TOKEN_NUMBER) {
			value->kind = CSS_VALUE_NUMBER;
			value->number = (float)tokens[0].number;
			return 0;
		}

		/* Or a length, or normal. */
		/* Parse the selected component with its established native grammar. */
		error = values_length(&tokens[0], 1U << CSS_UNIT_NORMAL, value);
		if (error != 0)
			return error;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Border widths: a keyword or a length. */
	if (property >= CSS_PROP_BORDER_TOP_WIDTH &&
	    property <= CSS_PROP_BORDER_LEFT_WIDTH) {
		found = values_keyword(values_border_width, &tokens[0], &keyword);
		if (found) {
			value->kind = CSS_VALUE_LENGTH;
			value->number = (float)keyword;
			value->unit = CSS_DUNIT_PX;
			return 0;
		}

		/* Or a length, which is no percentage. */
		error = values_length(&tokens[0], 0, value);
		if (error != 0)
			return error;
		if (value->unit == CSS_DUNIT_PERCENT)
			return EINVAL;

		/* Succeeded: the selected native scalar component was parsed. */
		return 0;
	}

	/* Intrinsic and stretch keywords apply only to width, height, min-* and max-*. */
	if (property >= CSS_PROP_WIDTH &&
	    property <= CSS_PROP_MAX_HEIGHT &&
	    tokens[0].type == CSS_TOKEN_IDENT) {
		found = values_keyword(values_sizing_keywords, &tokens[0], &keyword);
		if (found) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = keyword;
			return 0;
		}
	}

	/* A largest size can be none and the others auto, but no padding has a keyword. */
	keywords = property == CSS_PROP_MAX_WIDTH || property == CSS_PROP_MAX_HEIGHT ? 1U << CSS_UNIT_NONE : 1U << CSS_UNIT_AUTO;
	if (property >= CSS_PROP_PADDING_TOP && property <= CSS_PROP_PADDING_LEFT)
		keywords = 0;

	/* Padding cannot be negative; reject the declaration before it replaces an earlier value. */
	error = values_length(&tokens[0], keywords, value);
	if (error != 0)
		return error;
	if (property >= CSS_PROP_PADDING_TOP &&
	    property <= CSS_PROP_PADDING_LEFT &&
	    value->kind == CSS_VALUE_LENGTH && value->number < 0)
		return EINVAL;
	/* Succeeded: the property accepted its final native length component. */
	return 0;
}

/* Parses font-family: names (identifiers joined by spaces, or strings) separated by commas. */
static int
values_families(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct vm_string *names[CSS_DECLARED_FAMILIES];
	struct vm_string **kept;
	struct wb_units name;
	const char *generic;
	size_t index;
	int quoted;
	int parts;
	int first_generic;
	int face;
	int error;

	/* Reads each family between the commas. */
	value->kind = CSS_VALUE_FAMILIES;
	value->family_count = 0;
	value->families = NULL;
	value->family_generics = 0;
	value->family_face = CSS_FAMILY_SERIF;
	quoted = 0;
	parts = 0;
	first_generic = 0;
	face = -1;
	wb_units_init(&name);
	index = 0;
	while (index <= count) {
		/* A comma or the end finishes the name gathered. */
		if (index == count || tokens[index].type == CSS_TOKEN_COMMA) {
			if (parts == 0) {
				wb_units_release(&name);
				return EINVAL;
			}
			while (name.length > 0 && name.data[name.length - 1U] == ' ')
				name.length--;

			/* The first name the system has a face for picks the face, one past the most kept too. */
			if (face < 0 && name.length != 0) {
				face = css_family_face(name.data, name.length);

				/* math is a generic family only as a keyword: "math" in quotes names a family. */
				if (face == CSS_FAMILY_MATH && quoted)
					face = -1;
				if (face >= 0)
					value->family_face = (uint16_t)face;
			}
			/* A quoted name is a family's even when it is empty. */
			if ((name.length != 0 || quoted) && value->family_count < CSS_DECLARED_FAMILIES) {
				if (name.length == 0)
					names[value->family_count] = css_atom_from_ascii(parse->heap, "");
				else
					names[value->family_count] = css_atom_from_units(parse->heap, name.data, name.length);

				/* A generic family's keyword is kept in small letters; the same name in quotes is a family's own. */
				generic = NULL;
				if (names[value->family_count] != NULL && !quoted)
					generic = css_family_generic(names[value->family_count]);
				if (generic != NULL) {
					names[value->family_count] = css_atom_from_ascii(parse->heap, generic);
					value->family_generics = (uint16_t)(value->family_generics | 1U << value->family_count);
				}
				if (names[value->family_count] == NULL) {
					wb_units_release(&name);
					return ENOMEM;
				}

				/* The family is kept. */
				value->family_count++;
			}

			/* The next name starts empty. */
			wb_units_clear(&name);
			quoted = 0;
			parts = 0;
			first_generic = 0;
			index++;
			continue;
		}

		/* A quoted family name stands alone; unquoted identifiers cannot follow a generic family keyword. */
		if (tokens[index].type == CSS_TOKEN_STRING) {
			if (parts != 0) {
				wb_units_release(&name);
				return EINVAL;
			}
			quoted = 1;
			parts = 1;
			error = wb_units_append(&name, tokens[index].text, tokens[index].length);
			if (error != 0) {
				wb_units_release(&name);
				return ENOMEM;
			}
		} else if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (quoted || first_generic) {
				wb_units_release(&name);
				return EINVAL;
			}
			if (parts == 0 &&
			    (css_ident_equal(&tokens[index], "serif") ||
			     css_ident_equal(&tokens[index], "sans-serif") ||
			     css_ident_equal(&tokens[index], "monospace") ||
			     css_ident_equal(&tokens[index], "cursive") ||
			     css_ident_equal(&tokens[index], "fantasy") ||
			     css_ident_equal(&tokens[index], "system-ui") ||
			     css_ident_equal(&tokens[index], "ui-serif") ||
			     css_ident_equal(&tokens[index], "ui-sans-serif") ||
			     css_ident_equal(&tokens[index], "ui-monospace") ||
			     css_ident_equal(&tokens[index], "ui-rounded") ||
			     css_ident_equal(&tokens[index], "math") ||
			     css_ident_equal(&tokens[index], "emoji") ||
			     css_ident_equal(&tokens[index], "fangsong")))
				first_generic = 1;
			parts++;
			error = wb_units_append(&name, tokens[index].text, tokens[index].length);
			if (error != 0) {
				wb_units_release(&name);
				return ENOMEM;
			}
		} else if (tokens[index].type == CSS_TOKEN_WHITESPACE && name.length != 0) {
			error = wb_units_append_code_point(&name, ' ');
			if (error != 0) {
				wb_units_release(&name);
				return ENOMEM;
			}
		} else if (tokens[index].type != CSS_TOKEN_WHITESPACE) {
			wb_units_release(&name);
			return EINVAL;
		}

		/* The next token. */
		index++;
	}

	/* The gathered name is no longer needed. */
	wb_units_release(&name);

	/* A family list needs a family. */
	if (value->family_count == 0)
		return EINVAL;

	/* The value keeps only the families there are, in the parse's arena. */
	kept = wb_arena_alloc(parse->arena, (size_t)value->family_count * sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	memcpy(kept, names, (size_t)value->family_count * sizeof(*kept));
	value->families = kept;

	/* Succeeded: the families in order. */
	return 0;
}

/* Splits a value into its component values (functions and parenthesized blocks whole); returns how many. */
static size_t
values_components(
	const struct css_token *tokens,
	size_t count,
	size_t *starts,
	size_t *lengths,
	size_t max)
{
	size_t index;
	size_t made;
	size_t start;
	int depth;

	/* Walks the tokens, keeping function arguments with their function. */
	made = 0;
	index = 0;
	while (index < count && made < max) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/*
		 * The component is one component value: a token, or a function or
		 * parenthesized block whole.  Whitespace between components is
		 * optional, as when only a comment separates them.
		 */
		start = index;
		depth = 0;
		do {
			if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
				depth--;
			index++;
		} while (index < count && depth > 0);
		starts[made] = start;
		lengths[made] = index - start;
		made++;
	}

	/* Reports how many components there are. */
	return made;
}

/* Whether a token opens -webkit-cross-fade(). */
static int
values_cross_fade_function(
	const struct css_token *token)
{
	int named;

	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;
	named = css_ident_equal(token, "-webkit-cross-fade");
	return named;
}

/*
 * Parses -webkit-cross-fade(<url>, <url>, <percentage or number>) into the
 * URL value that stands for it: a text that starts with a NUL, which no URL
 * of a sheet can hold, then the fraction and the two URLs, each after a NUL.
 * The page composes the picture of such a URL from the two (page_image_by_url).
 */
static int
values_cross_fade(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_value images[2];
	const struct css_token *inner;
	struct wb_units text;
	char fraction[32];
	double share;
	size_t length;
	size_t start;
	size_t comma;
	size_t first;
	size_t end;
	size_t image;
	size_t at;
	uint16_t zero;
	uint16_t unit;
	int error;

	/* The arguments, between the parentheses. */
	inner = tokens + 1;
	length = count - 1U;
	if (length > 0 && inner[length - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		length--;

	/* Two images, each before a comma. */
	start = 0;
	for (image = 0; image < 2U; image++) {
		comma = start + values_split_at(inner + start, length - start, CSS_TOKEN_COMMA, 0);
		if (comma >= length)
			return EINVAL;
		first = start;
		while (first < comma && inner[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		end = comma;
		while (end > first && inner[end - 1U].type == CSS_TOKEN_WHITESPACE)
			end--;
		if (first == end)
			return EINVAL;
		error = values_url(parse, inner + first, end - first, &images[image]);
		if (error != 0)
			return error;
		if (images[image].kind != CSS_VALUE_URL)
			return EINVAL;
		start = comma + 1U;
	}

	/* The share of the second image. */
	error = css_cross_fade_share(inner + start, length - start, &share);
	if (error != 0)
		return error;

	/* The text that stands for the whole. */
	snprintf(fraction, sizeof(fraction), "%.6g", share);
	wb_units_init(&text);
	zero = 0;
	error = wb_units_append(&text, &zero, 1U);
	for (at = 0; error == 0 && fraction[at] != '\0'; at++) {
		unit = (uint16_t)fraction[at];
		error = wb_units_append(&text, &unit, 1U);
	}
	for (image = 0; error == 0 && image < 2U; image++) {
		error = wb_units_append(&text, &zero, 1U);
		if (error == 0)
			error = vm_string_append_units(images[image].url, &text);
	}
	if (error == 0) {
		memset(value, 0, sizeof(*value));
		value->url = css_atom_from_units(parse->heap, text.data, text.length);
		if (value->url == NULL)
			error = ENOMEM;
		value->kind = CSS_VALUE_URL;
	}
	wb_units_release(&text);

	/* Succeeded: the image's URL value. */
	return error;
}

/*
 * Parses a cursor value with images: each image, with its hotspot's two
 * numbers or without, and a comma, then the keyword the pointer takes (CSS
 * UI 4).  A list without its keyword is invalid.
 */
static int
values_cursor_list(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_cursor_images *images;
	size_t start;
	size_t comma;
	size_t first;
	size_t end;
	int keyword;
	int found;
	int error;

	/* The images, kept in the parse's arena. */
	images = wb_arena_zalloc(parse->arena, sizeof(*images));
	if (images == NULL)
		return ENOMEM;

	/* Each item before a comma is an image. */
	start = 0;
	for (;;) {
		comma = start + values_split_at(tokens + start, count - start, CSS_TOKEN_COMMA, 0);
		if (comma >= count)
			break;
		error = values_cursor_image(parse, tokens + start, comma - start, images);
		if (error != 0)
			return error;
		start = comma + 1U;
	}

	/* The last item is the keyword alone. */
	first = start;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	end = count;
	while (end > first && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	if (end != first + 1U)
		return EINVAL;
	found = values_keyword(values_cursor, &tokens[first], &keyword);
	if (!found)
		return EINVAL;

	/* The keyword and its images. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_CURSOR;
	value->keyword = keyword;
	value->cursor_images = images;
	return 0;
}

/* Parses one image of a cursor list into images: url() or image-set(), and the hotspot's numbers when they follow. */
static int
values_cursor_image(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_cursor_images *images)
{
	struct css_value url;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	const struct css_token *first;
	const struct css_token *x;
	const struct css_token *y;
	int image_set;
	int error;

	/* The image, alone or with two numbers. */
	components = values_components(tokens, count, starts, lengths, 4U);
	if (components != 1U && components != 3U)
		return EINVAL;
	first = &tokens[starts[0]];

	/* url() or image-set(); none is no image. */
	image_set = first->type == CSS_TOKEN_FUNCTION &&
	    (css_ident_equal(first, "image-set") || css_ident_equal(first, "-webkit-image-set"));
	if (image_set)
		error = values_image_set(parse, first, lengths[0], &url);
	else
		error = values_url(parse, first, lengths[0], &url);
	if (error != 0)
		return error;

	/* An image-set() is kept as its first candidate, which must be an address. */
	if (url.kind == CSS_VALUE_IMAGE_SET) {
		url.url = url.image_set->options[0].url;
		if (url.url == NULL)
			return EINVAL;
	} else if (url.kind != CSS_VALUE_URL) {
		return EINVAL;
	}

	/* The hotspot's two numbers. */
	x = NULL;
	y = NULL;
	if (components == 3U) {
		x = &tokens[starts[1]];
		y = &tokens[starts[2]];
		if (lengths[1] != 1U || lengths[2] != 1U ||
		    x->type != CSS_TOKEN_NUMBER || y->type != CSS_TOKEN_NUMBER)
			return EINVAL;
	}

	/* The images past the most kept are checked and left out. */
	if (images->count >= CSS_CURSOR_IMAGES)
		return 0;
	images->urls[images->count] = url.url;
	if (x != NULL) {
		images->x[images->count] = (float)x->number;
		images->y[images->count] = (float)y->number;
		images->has_hotspot[images->count] = 1;
	}
	images->count++;
	return 0;
}

/* Reads a list-style-type that is a string, or a counter style that numbers the items (EINVAL for any other word). */
static int
values_list_type(
	struct css_parse *parse,
	const struct css_token *token,
	struct css_value *value)
{
	size_t index;
	int style;
	int same;

	/* A string is the marker itself. */
	value->kind = CSS_VALUE_KEYWORD;
	if (token->type == CSS_TOKEN_STRING) {
		value->keyword = CSS_LIST_STRING;
		value->ident = css_atom_from_units(parse->heap, token->text, token->length);
		return value->ident == NULL ? ENOMEM : 0;
	}

	/* The counter styles but for decimal, the bullets and none, which are list styles of their own. */
	for (index = 0; css_counter_style_names[index].name != NULL; index++) {
		style = css_counter_style_names[index].style;
		if (style == CSS_COUNTER_STYLE_DECIMAL || (style >= CSS_COUNTER_STYLE_DISC && style <= CSS_COUNTER_STYLE_NONE))
			continue;
		same = css_ident_equal(token, css_counter_style_names[index].name);
		if (same) {
			value->keyword = CSS_LIST_NUMBERED + (int)index;
			return 0;
		}
	}

	/*
	 * Another name is a counter style this engine has not (one of an @counter-style rule, or no style at all): it is kept
	 * and the items are numbered in decimals.  The keywords of the other list styles are read by the table.
	 */
	if (token->type != CSS_TOKEN_IDENT || values_content_is_reserved(token))
		return EINVAL;
	for (index = 0; values_list_style[index].name != NULL; index++) {
		same = css_ident_equal(token, values_list_style[index].name);
		if (same)
			return EINVAL;
	}
	value->keyword = CSS_LIST_NAMED;
	value->ident = css_atom_from_units(parse->heap, token->text, token->length);
	return value->ident == NULL ? ENOMEM : 0;
}

/*
 * Parses the list-style shorthand: a position, an image and a type, in any
 * order; a longhand left out takes its initial value, and none stands for
 * whichever of the image and the type is not otherwise given (both, when
 * neither is).  A type this engine does not draw (symbols()) leaves the type
 * as it was.
 */
static int
values_list_style_shorthand(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value position;
	struct css_value image;
	struct css_value type;
	struct css_value value;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	const struct css_token *first;
	int have_position;
	int have_image;
	int have_type;
	int unknown_type;
	int nones;
	int named;
	int error;

	/* At most one of each. */
	components = values_components(tokens, count, starts, lengths, 4U);
	if (components == 0 || components > 3U)
		return EINVAL;

	/* Each component is a position, none, an image or a type. */
	have_position = 0;
	have_image = 0;
	have_type = 0;
	unknown_type = 0;
	nones = 0;
	for (index = 0; index < components; index++) {
		first = &tokens[starts[index]];

		/* none is given to the image or the type afterwards. */
		named = css_ident_equal(first, "none");
		if (named && lengths[index] == 1) {
			nones++;
			continue;
		}

		/* inside or outside. */
		error = values_single(parse, CSS_PROP_LIST_STYLE_POSITION, first, lengths[index], &value);
		if (error == 0) {
			if (have_position)
				return EINVAL;
			position = value;
			have_position = 1;
			continue;
		}

		/* A url(), a gradient or image-set(). */
		named = first->type == CSS_TOKEN_FUNCTION && css_ident_equal(first, "symbols");
		if (first->type == CSS_TOKEN_URL || (first->type == CSS_TOKEN_FUNCTION && !named)) {
			error = values_single(parse, CSS_PROP_LIST_STYLE_IMAGE, first, lengths[index], &value);
			if (error != 0)
				return error;
			if (have_image)
				return EINVAL;
			image = value;
			have_image = 1;
			continue;
		}

		/* A type the engine draws, or the name, string or symbols() of one it does not. */
		if (have_type || unknown_type)
			return EINVAL;
		error = values_single(parse, CSS_PROP_LIST_STYLE_TYPE, first, lengths[index], &value);
		if (error == 0) {
			type = value;
			have_type = 1;
		} else if (first->type == CSS_TOKEN_IDENT || first->type == CSS_TOKEN_STRING || named) {
			unknown_type = 1;
		} else {
			return EINVAL;
		}
	}

	/* none takes what is left: the image, then the type; one alone is both. */
	if (nones == 1 && !have_image && !have_type && !unknown_type)
		nones = 2;
	if (nones > 0 && !have_image) {
		memset(&image, 0, sizeof(image));
		image.kind = CSS_VALUE_KEYWORD;
		have_image = 1;
		nones--;
	}
	if (nones > 0 && !have_type && !unknown_type) {
		memset(&type, 0, sizeof(type));
		type.kind = CSS_VALUE_KEYWORD;
		type.keyword = CSS_LIST_NONE;
		have_type = 1;
		nones--;
	}
	if (nones > 0)
		return EINVAL;

	/* A type that is not drawn alone says nothing this engine can use. */
	if (unknown_type && !have_position && !have_image)
		return EINVAL;

	/* The longhands left out are initial: outside, none and disc. */
	if (!have_position) {
		memset(&position, 0, sizeof(position));
		position.kind = CSS_VALUE_KEYWORD;
	}
	if (!have_image) {
		memset(&image, 0, sizeof(image));
		image.kind = CSS_VALUE_KEYWORD;
	}
	if (!have_type) {
		memset(&type, 0, sizeof(type));
		type.kind = CSS_VALUE_KEYWORD;
		type.keyword = CSS_LIST_DISC;
	}

	/* The declarations. */
	values_add(out, made, CSS_PROP_LIST_STYLE_POSITION, &position);
	values_add(out, made, CSS_PROP_LIST_STYLE_IMAGE, &image);
	if (!unknown_type)
		values_add(out, made, CSS_PROP_LIST_STYLE_TYPE, &type);
	return 0;
}

/* Parses a four-sided shorthand (margin, padding, border-width/style/color). */
static int
values_four(
	struct css_parse *parse,
	int first,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value values[4];
	size_t starts[5];
	size_t lengths[5];
	size_t components;
	size_t index;
	int error;

	/* One to four components. */
	components = values_components(tokens, count, starts, lengths, 5);
	if (components == 0 || components > 4)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, first, tokens + starts[index], lengths[index], &values[index]);
		if (error != 0)
			return error;
	}

	/* Top, right, bottom, left, the missing ones copied from their opposites. */
	if (components < 2)
		values[1] = values[0];
	if (components < 3)
		values[2] = values[0];
	if (components < 4)
		values[3] = values[1];
	for (index = 0; index < 4; index++)
		values_add(out, made, first + (int)index, &values[index]);

	/* Succeeded: four longhands. */
	return 0;
}

/* Parses a border shorthand for one side, or all four when side is -1. */
static int
values_border(
	struct css_parse *parse,
	int side,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value width;
	struct css_value style;
	struct css_value color;
	struct css_value candidate;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	int error;
	int first;
	int last;

	/* The defaults: medium, none, currentcolor. */
	memset(&width, 0, sizeof(width));
	width.kind = CSS_VALUE_LENGTH;
	width.number = 3;
	width.unit = CSS_DUNIT_PX;
	memset(&style, 0, sizeof(style));
	style.kind = CSS_VALUE_KEYWORD;
	style.keyword = CSS_BORDER_NONE;
	memset(&color, 0, sizeof(color));
	color.kind = CSS_VALUE_COLOR;
	color.color = CSS_CURRENT_COLOR;

	/* Each component is a width, a style or a color, in any order. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0 || components > 3)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, CSS_PROP_BORDER_TOP_STYLE, tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			style = candidate;
			continue;
		}

		/* Or a width. */
		error = values_single(parse, CSS_PROP_BORDER_TOP_WIDTH, tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			width = candidate;
			continue;
		}

		/* Or a color. */
		error = values_single(parse, CSS_PROP_BORDER_TOP_COLOR, tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			color = candidate;
			continue;
		}

		/* Anything else spoils the shorthand. */
		return EINVAL;
	}

	/* A logical side declares its logical longhands. */
	if (side >= VALUES_LOGICAL_SIDE + 4) {
		/* Both sides of the axis: the inline ones (2 places on), or the block ones. */
		first = 2 * (side - VALUES_LOGICAL_SIDE - 4);
		for (index = 0; index < 2U; index++) {
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_WIDTH + first + (int)index, &width);
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_STYLE + first + (int)index, &style);
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_COLOR + first + (int)index, &color);
		}
		return 0;
	}
	if (side >= VALUES_LOGICAL_SIDE) {
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_WIDTH + side - VALUES_LOGICAL_SIDE, &width);
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_STYLE + side - VALUES_LOGICAL_SIDE, &style);
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_COLOR + side - VALUES_LOGICAL_SIDE, &color);
		return 0;
	}

	/* Declares the three longhands on the side or sides. */
	first = side;
	last = side;
	if (side < 0) {
		first = CSS_TOP;
		last = CSS_LEFT;
	}

	/* Each side gets the three. */
	for (index = (size_t)first; index <= (size_t)last; index++) {
		values_add(out, made, CSS_PROP_BORDER_TOP_WIDTH + (int)index, &width);
		values_add(out, made, CSS_PROP_BORDER_TOP_STYLE + (int)index, &style);
		values_add(out, made, CSS_PROP_BORDER_TOP_COLOR + (int)index, &color);
	}

	/* The border shorthand of every side also resets the border image to its initial values. */
	if (side < 0) {
		memset(&candidate, 0, sizeof(candidate));
		candidate.kind = CSS_VALUE_INITIAL;
		for (index = 0; index < 5U; index++)
			values_add(out, made, CSS_PROP_BORDER_IMAGE_SOURCE + (int)index, &candidate);
	}

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Parses one border image component (a number, a percentage, a length or auto)
 * for the property's grammar: slice takes numbers and percentages, width takes
 * numbers, lengths, percentages and auto, outset takes numbers and lengths.
 * None may be negative.
 */
static int
values_border_image_component(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct values_fixed fixed;
	const struct css_token *token;
	double number;
	int unit;
	int found;

	/* None is negative, and a larger one than a page can lay out is that largest (an infinite one too). */
	memset(value, 0, sizeof(*value));
	if (count > 1U && tokens[0].type == CSS_TOKEN_FUNCTION) {
		if (values_fixed_calc(tokens, count, &fixed) == 0) {
			number = fixed.value < 0.0 ? 0.0 : fixed.value;
			if (!(number <= VALUES_BORDER_IMAGE_LARGEST))
				number = VALUES_BORDER_IMAGE_LARGEST;
			if (fixed.type == VALUES_FIXED_NUMBER) {
				value->kind = CSS_VALUE_NUMBER;
				value->number = (float)number;
				return 0;
			}

			/* A slice's percentages add up to one. */
			if (fixed.type == VALUES_FIXED_PERCENT && property == CSS_PROP_BORDER_IMAGE_SLICE) {
				value->kind = CSS_VALUE_LENGTH;
				value->unit = CSS_DUNIT_PERCENT;
				value->number = (float)number;
				return 0;
			}
		}
		if (property != CSS_PROP_BORDER_IMAGE_SLICE && parse != NULL &&
		    values_calc(parse, CSS_PROP_WIDTH, tokens, count, value) == 0) {
			if (property == CSS_PROP_BORDER_IMAGE_OUTSET && value->unit == CSS_DUNIT_CALC &&
			    values_calc_has_percent(value->calc))
				return EINVAL;
			return 0;
		}
		return EINVAL;
	}
	if (count != 1U)
		return EINVAL;
	token = &tokens[0];
	number = token->number;
	if (!(number <= VALUES_BORDER_IMAGE_LARGEST))
		number = VALUES_BORDER_IMAGE_LARGEST;

	/* A number is a multiple of the image's pixels (slice) or of the border's width (width, outset); zero too. */
	if (token->type == CSS_TOKEN_NUMBER) {
		if (token->number < 0)
			return EINVAL;
		value->kind = CSS_VALUE_NUMBER;
		value->number = (float)number;
		return 0;
	}

	/* A percentage: not of an outset. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		if (property == CSS_PROP_BORDER_IMAGE_OUTSET || token->number < 0)
			return EINVAL;
		value->kind = CSS_VALUE_LENGTH;
		value->unit = CSS_DUNIT_PERCENT;
		value->number = (float)number;
		return 0;
	}

	/* A length: not of a slice. */
	if (token->type == CSS_TOKEN_DIMENSION) {
		if (property == CSS_PROP_BORDER_IMAGE_SLICE || token->number < 0)
			return EINVAL;
		found = values_unit(token, &unit);
		if (!found)
			return EINVAL;
		value->kind = CSS_VALUE_LENGTH;
		value->unit = unit;
		value->number = (float)number;
		return 0;
	}

	/* auto: only a width takes it. */
	if (token->type == CSS_TOKEN_IDENT && property == CSS_PROP_BORDER_IMAGE_WIDTH && css_ident_equal(token, "auto")) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = CSS_UNIT_AUTO;
		return 0;
	}

	/* Anything else is no component. */
	return EINVAL;
}

/* Makes a border image value that holds the same component on all four sides. */
static int
values_border_image_uniform(
	struct css_parse *parse,
	int kind,
	int unit,
	float number,
	struct css_value *value)
{
	struct css_declared_inset *inset;
	size_t side;

	/* The four sides, kept in the arena. */
	inset = wb_arena_zalloc(parse->arena, sizeof(*inset));
	if (inset == NULL)
		return ENOMEM;
	for (side = 0; side < 4U; side++) {
		inset->lengths[side].kind = kind;
		inset->lengths[side].unit = unit;
		inset->lengths[side].number = number;
	}

	/* Succeeded: the value. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_INSET;
	value->inset = inset;
	return 0;
}

/*
 * An integer property's number (z-index's or order's): the nearest integer
 * held within an int, kept exactly, and the number to a float's precision.
 */
static void
values_integer(
	double number,
	struct css_value *value)
{
	value->kind = CSS_VALUE_NUMBER;
	number = floor(number + 0.5);
	if (number != number)
		number = 0.0;
	if (number >= (double)INT_MAX)
		number = (double)INT_MAX;
	if (number <= (double)INT_MIN)
		number = (double)INT_MIN;
	value->integer = (int)number;
	value->number = (float)number;
}

/*
 * Parses the value of border-image-slice, -width, -outset or -repeat.
 *
 * The first three are one to four components, copied to the missing sides as
 * margin copies them (slice also has the word fill, first or last, kept in the
 * value's keyword); repeat is one or two keywords.
 */
static int
values_border_image_part(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_declared_inset *inset;
	size_t starts[6];
	size_t lengths[6];
	size_t components;
	size_t first;
	size_t last;
	size_t index;
	int found;
	int across;
	int down;
	int fill;
	int error;

	/* Skips surrounding whitespace. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0)
		return EINVAL;

	/* The components: at most four sides and fill (or two keywords). */
	memset(value, 0, sizeof(*value));
	components = values_components(tokens, count, starts, lengths, 6);
	if (components == 0 || components > 5U)
		return EINVAL;

	/* The repeat: one keyword for both axes, or one for each. */
	if (property == CSS_PROP_BORDER_IMAGE_REPEAT) {
		if (components > 2U || lengths[0] != 1 || lengths[components - 1U] != 1)
			return EINVAL;
		found = values_keyword(values_border_image_repeat, &tokens[starts[0]], &across);
		if (!found)
			return EINVAL;
		down = across;
		if (components == 2U) {
			found = values_keyword(values_border_image_repeat, &tokens[starts[1]], &down);
			if (!found)
				return EINVAL;
		}
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = across + 4 * down;
		return 0;
	}

	/* A slice's fill is the first or the last component. */
	first = 0;
	last = components;
	fill = 0;
	if (property == CSS_PROP_BORDER_IMAGE_SLICE) {
		if (tokens[starts[0]].type == CSS_TOKEN_IDENT && lengths[0] == 1 && css_ident_equal(&tokens[starts[0]], "fill")) {
			fill = 1;
			first = 1;
		} else if (tokens[starts[components - 1U]].type == CSS_TOKEN_IDENT && lengths[components - 1U] == 1 &&
		    css_ident_equal(&tokens[starts[components - 1U]], "fill")) {
			fill = 1;
			last = components - 1U;
		}
	}
	if (last - first < 1U || last - first > 4U)
		return EINVAL;

	/* The sides, kept in the arena. */
	inset = wb_arena_zalloc(parse->arena, sizeof(*inset));
	if (inset == NULL)
		return ENOMEM;
	for (index = first; index < last; index++) {
		error = values_border_image_component(parse, property, tokens + starts[index], lengths[index], &inset->lengths[index - first]);
		if (error != 0)
			return error;
	}

	/* The missing sides, as margin copies its sides. */
	components = last - first;
	if (components < 2U)
		inset->lengths[1] = inset->lengths[0];
	if (components < 3U)
		inset->lengths[2] = inset->lengths[0];
	if (components < 4U)
		inset->lengths[3] = inset->lengths[1];

	/* Succeeded: the four sides (and fill). */
	value->kind = CSS_VALUE_INSET;
	value->inset = inset;
	value->keyword = fill;
	return 0;
}

/*
 * Counts the components from one on that belong to a part of the border-image
 * shorthand: for slice the numbers, percentages and fill, for width the
 * numbers, lengths, percentages and auto, for repeat its keywords.
 */
static size_t
values_border_image_run(
	const struct css_token *tokens,
	const size_t *starts,
	const size_t *lengths,
	size_t components,
	size_t first,
	int property)
{
	const struct css_token *token;
	size_t index;
	int member;
	int ignored;

	/* Each component is one token of the part's kinds or a math function of one, or the run ends. */
	for (index = first; index < components; index++) {
		token = &tokens[starts[index]];
		if (lengths[index] != 1) {
			if (property == CSS_PROP_BORDER_IMAGE_REPEAT || token->type != CSS_TOKEN_FUNCTION || !css_is_math_function(token))
				break;
			continue;
		}
		member = 0;
		if (property == CSS_PROP_BORDER_IMAGE_REPEAT) {
			member = values_keyword(values_border_image_repeat, token, &ignored);
		} else if (property == CSS_PROP_BORDER_IMAGE_SLICE) {
			member = token->type == CSS_TOKEN_NUMBER || token->type == CSS_TOKEN_PERCENTAGE;
			if (token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "fill"))
				member = 1;
		} else {
			member = token->type == CSS_TOKEN_NUMBER || token->type == CSS_TOKEN_PERCENTAGE || token->type == CSS_TOKEN_DIMENSION;
			if (token->type == CSS_TOKEN_IDENT && css_ident_equal(token, "auto"))
				member = 1;
		}
		if (!member)
			break;
	}

	/* How many belong. */
	return index - first;
}

/* Parses the border-image shorthand: a source, a slice with its width and outset after slashes, and a repeat, in any order. */
static int
values_border_image(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value source;
	struct css_value tried;
	struct css_value slice;
	struct css_value width;
	struct css_value outset;
	struct css_value repeat;
	size_t starts[24];
	size_t lengths[24];
	size_t components;
	size_t index;
	size_t run;
	size_t end;
	int have_source;
	int have_slice;
	int have_repeat;
	int error;

	/* The components, each one token or one function or block. */
	components = values_components(tokens, count, starts, lengths, 24);
	if (components == 0 || components >= 24U)
		return EINVAL;

	/* The initial values of the parts nothing names. */
	memset(&source, 0, sizeof(source));
	source.kind = CSS_VALUE_KEYWORD;
	error = values_border_image_uniform(parse, CSS_VALUE_LENGTH, CSS_DUNIT_PERCENT, 100.0f, &slice);
	if (error != 0)
		return error;
	error = values_border_image_uniform(parse, CSS_VALUE_NUMBER, 0, 1.0f, &width);
	if (error != 0)
		return error;
	error = values_border_image_uniform(parse, CSS_VALUE_NUMBER, 0, 0.0f, &outset);
	if (error != 0)
		return error;
	memset(&repeat, 0, sizeof(repeat));
	repeat.kind = CSS_VALUE_KEYWORD;
	have_source = 0;
	have_slice = 0;
	have_repeat = 0;

	/* Reads the parts left to right. */
	index = 0;
	while (index < components) {
		/* The source: one image. */
		if (!have_source) {
			error = values_single(parse, CSS_PROP_BACKGROUND_IMAGE, tokens + starts[index], lengths[index], &tried);
			if (error == 0) {
				source = tried;
				have_source = 1;
				index++;
				continue;
			}
			if (error == ENOMEM)
				return error;
		}

		/* The slice, with the width and the outset after slashes. */
		run = 0;
		if (!have_slice)
			run = values_border_image_run(tokens, starts, lengths, components, index, CSS_PROP_BORDER_IMAGE_SLICE);
		if (run > 0) {
			end = index + run;
			error = values_border_image_part(parse, CSS_PROP_BORDER_IMAGE_SLICE, tokens + starts[index], starts[end - 1U] + lengths[end - 1U] - starts[index], &slice);
			if (error != 0)
				return error;
			have_slice = 1;
			index = end;
			if (index < components && lengths[index] == 1 && tokens[starts[index]].type == CSS_TOKEN_DELIM && tokens[starts[index]].delim == '/') {
				/* The width, which may be absent when an outset follows. */
				index++;
				run = values_border_image_run(tokens, starts, lengths, components, index, CSS_PROP_BORDER_IMAGE_WIDTH);
				if (run > 0) {
					end = index + run;
					error = values_border_image_part(parse, CSS_PROP_BORDER_IMAGE_WIDTH, tokens + starts[index], starts[end - 1U] + lengths[end - 1U] - starts[index], &width);
					if (error != 0)
						return error;
					index = end;
				}

				/* The outset, after a second slash. */
				if (index < components && lengths[index] == 1 && tokens[starts[index]].type == CSS_TOKEN_DELIM && tokens[starts[index]].delim == '/') {
					index++;
					run = values_border_image_run(tokens, starts, lengths, components, index, CSS_PROP_BORDER_IMAGE_WIDTH);
					if (run == 0)
						return EINVAL;
					end = index + run;
					error = values_border_image_part(parse, CSS_PROP_BORDER_IMAGE_OUTSET, tokens + starts[index], starts[end - 1U] + lengths[end - 1U] - starts[index], &outset);
					if (error != 0)
						return error;
					index = end;
				} else if (run == 0) {
					/* A slash with neither a width nor an outset after it. */
					return EINVAL;
				}
			}
			continue;
		}

		/* The repeat: one or two keywords. */
		run = 0;
		if (!have_repeat)
			run = values_border_image_run(tokens, starts, lengths, components, index, CSS_PROP_BORDER_IMAGE_REPEAT);
		if (run > 0) {
			end = index + run;
			error = values_border_image_part(parse, CSS_PROP_BORDER_IMAGE_REPEAT, tokens + starts[index], starts[end - 1U] + lengths[end - 1U] - starts[index], &repeat);
			if (error != 0)
				return error;
			have_repeat = 1;
			index = end;
			continue;
		}

		/* Anything else spoils the shorthand. */
		return EINVAL;
	}

	/* The five longhands, in the order of their numbers. */
	values_add(out, made, CSS_PROP_BORDER_IMAGE_SOURCE, &source);
	values_add(out, made, CSS_PROP_BORDER_IMAGE_SLICE, &slice);
	values_add(out, made, CSS_PROP_BORDER_IMAGE_WIDTH, &width);
	values_add(out, made, CSS_PROP_BORDER_IMAGE_OUTSET, &outset);
	values_add(out, made, CSS_PROP_BORDER_IMAGE_REPEAT, &repeat);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/* Finds the word of a font-variant longhand a token is, or NULL. */
static const struct values_variant_word *
values_variant_find(
	const struct css_token *token)
{
	size_t index;

	/* Only a word can be one. */
	if (token->type != CSS_TOKEN_IDENT)
		return NULL;

	/* Looks the word up among those of every longhand. */
	for (index = 0; index < VALUES_VARIANT_WORD_COUNT; index++) {
		if (css_ident_equal(token, values_variant_words[index].word))
			return &values_variant_words[index];
	}

	/* Succeeded: it is none of them. */
	return NULL;
}

/* Shares out font-variant into its longhands: normal, none, or words of any of them in any order. */
static int
values_font_variant(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *out_count)
{
	const struct values_variant_word *found;
	const struct css_token *first;
	struct css_value value;
	unsigned bits[CSS_FONT_VARIANT_ALL];
	size_t words;
	size_t index;
	int part;
	int normal;
	int none;

	/* Counts the words, keeping the first. */
	memset(bits, 0, sizeof(bits));
	words = 0;
	first = NULL;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		words++;
		if (first == NULL)
			first = &tokens[index];
	}
	if (first == NULL)
		return EINVAL;

	/* normal and none stand alone; none turns the ligatures off. */
	normal = 0;
	none = 0;
	if (words == 1U && first->type == CSS_TOKEN_IDENT) {
		normal = css_ident_equal(first, "normal");
		none = css_ident_equal(first, "none");
	}
	if (none)
		bits[CSS_FONT_VARIANT_LIGATURES] = CSS_FONT_LIGATURES_NONE;

	/* Else each word goes to its longhand, at most one of each group; a function is one of alternates. */
	for (index = 0; !normal && !none && index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type == CSS_TOKEN_FUNCTION) {
			bits[CSS_FONT_VARIANT_ALTERNATES] |= CSS_FONT_ALTERNATES_OTHER;
			index += values_function_length(&tokens[index], count - index) - 1U;
			continue;
		}
		found = values_variant_find(&tokens[index]);
		if (found == NULL || found->bits == CSS_FONT_LIGATURES_NONE || (bits[found->part] & found->group) != 0U)
			return EINVAL;
		bits[found->part] |= found->bits;
	}

	/* Every longhand is set, those not named to normal. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	for (part = 0; part < CSS_FONT_VARIANT_ALL; part++) {
		value.keyword = (int)bits[part];
		values_add(out, out_count, values_variant_properties[part], &value);
	}

	/* Succeeded: the longhands are given. */
	return 0;
}

/*
 * Writes the words of a font-variant value in the order of its longhands.  A
 * value with anything but those words (normal, a css-wide word, var()) is left
 * as it is written (*handled stays 0).
 */
static int
values_variant_canonical(
	const struct vm_string *value,
	struct wb_units *out,
	int *handled)
{
	const struct values_variant_word *found;
	struct wb_arena arena;
	struct wb_units units;
	struct css_token *tokens;
	unsigned char named[VALUES_VARIANT_WORD_COUNT];
	size_t count;
	size_t index;
	size_t words;
	int error;

	/* Splits the value into its words. */
	wb_units_init(&units);
	wb_arena_init(&arena, 0);
	words = 0;
	memset(named, 0, sizeof(named));
	error = vm_string_append_units(value, &units);
	if (error == 0)
		error = css_tokenize(&arena, units.data, units.length, &tokens, &count);

	/* Notes which of the table's words the value names; any other token ends the rewrite. */
	for (index = 0; error == 0 && index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE || tokens[index].type == CSS_TOKEN_EOF)
			continue;
		found = values_variant_find(&tokens[index]);
		if (found == NULL) {
			words = 0;
			break;
		}
		named[found - values_variant_words] = 1U;
		words++;
	}

	/* Writes them back in the table's order, when there are words to order. */
	if (error == 0 && words > 1U) {
		*handled = 1;
		for (index = 0; error == 0 && index < VALUES_VARIANT_WORD_COUNT; index++) {
			if (named[index] == 0U)
				continue;
			if (out->length != 0)
				error = shape_put(out, " ");
			if (error == 0)
				error = shape_put(out, values_variant_words[index].word);
		}
	}
	wb_arena_release(&arena);
	wb_units_release(&units);
	return error;
}

/*
 * Writes the value of one part of font-variant as a style keeps it, or of the
 * whole shorthand (CSS_FONT_VARIANT_ALL): the words of the bits set, in order,
 * or normal.  The shorthand writes nothing for ligatures turned off beside
 * another word, which it cannot say.
 */
int
css_font_variant_write(
	const struct css_style *style,
	int part,
	struct wb_units *out)
{
	unsigned bits[CSS_FONT_VARIANT_ALL];
	size_t start;
	size_t index;
	unsigned others;
	int word_part;
	int error;

	/* The bits of each longhand. */
	bits[CSS_FONT_VARIANT_LIGATURES] = style->font_ligatures;
	bits[CSS_FONT_VARIANT_CAPS] = style->font_variant_caps;
	bits[CSS_FONT_VARIANT_ALTERNATES] = style->font_alternates;
	bits[CSS_FONT_VARIANT_NUMERIC] = style->font_numeric;
	bits[CSS_FONT_VARIANT_EAST_ASIAN] = style->font_east_asian;
	bits[CSS_FONT_VARIANT_POSITION] = style->font_position;
	bits[CSS_FONT_VARIANT_EMOJI] = style->font_emoji;

	/* none beside another longhand's words is no value of the shorthand. */
	others = bits[CSS_FONT_VARIANT_CAPS] | bits[CSS_FONT_VARIANT_ALTERNATES] | bits[CSS_FONT_VARIANT_NUMERIC] |
	    bits[CSS_FONT_VARIANT_EAST_ASIAN] | bits[CSS_FONT_VARIANT_POSITION] | bits[CSS_FONT_VARIANT_EMOJI];
	if (part == CSS_FONT_VARIANT_ALL && (bits[CSS_FONT_VARIANT_LIGATURES] & CSS_FONT_LIGATURES_NONE) != 0U && others != 0U)
		return 0;

	/* The words whose bits are set, in the table's order. */
	start = out->length;
	for (index = 0; index < VALUES_VARIANT_WORD_COUNT; index++) {
		word_part = values_variant_words[index].part;
		if (part != CSS_FONT_VARIANT_ALL && word_part != part)
			continue;
		if ((bits[word_part] & values_variant_words[index].group) != values_variant_words[index].bits)
			continue;
		error = 0;
		if (out->length != start)
			error = shape_put(out, " ");
		if (error == 0)
			error = shape_put(out, values_variant_words[index].word);
		if (error != 0)
			return error;
	}

	/* A longhand with no word set is normal. */
	if (out->length == start) {
		error = shape_put(out, "normal");
		if (error != 0)
			return error;
	}

	/* Succeeded: the value is written. */
	return 0;
}

/* Adds one longhand declaration to the expansion. */
static void
values_add(
	struct css_declaration *out,
	size_t *made,
	int property,
	const struct css_value *value)
{
	/* Fills the next place: an ordinary declaration, neither custom nor pending. */
	memset(&out[*made], 0, sizeof(out[*made]));
	out[*made].property = property;
	out[*made].important = 0;
	out[*made].value = *value;
	(*made)++;
}

/* Reads a hexadecimal digit, or reports -1. */
static int
values_hex_digit(
	uint16_t unit)
{
	/* The three ranges of hex digits. */
	if (unit >= '0' && unit <= '9')
		return unit - '0';
	if (unit >= 'a' && unit <= 'f')
		return unit - 'a' + 10;
	if (unit >= 'A' && unit <= 'F')
		return unit - 'A' + 10;

	/* Anything else is not a hex digit. */
	return -1;
}

/*
 * Parses the arguments of rgb() or rgba(): legacy comma-separated numbers or
 * percentages with optional alpha, or modern space-separated components with
 * optional slash-separated alpha.
 */
static int
values_rgb_function(
	const struct css_token *tokens,
	size_t count,
	uint32_t *color)
{
	struct values_fixed fixed;
	double channels[4];
	size_t index;
	size_t used;
	size_t commas;
	size_t slashes;
	int made;
	int awaiting;
	int percents;
	int type;
	int has_none;
	double value;

	/* Reads up to four numeric arguments, tracking legacy commas, modern slash, and RGB percentages. */
	made = 0;
	commas = 0U;
	slashes = 0U;
	awaiting = 0;
	percents = 0;
	has_none = 0;
	channels[3] = 1.0;
	for (index = 0; index < count && tokens[index].type != CSS_TOKEN_CLOSE_PAREN; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;

		/* Enforces separator rules: no leading, consecutive, mixed, or misplaced separators. */
		if (tokens[index].type == CSS_TOKEN_COMMA ||
		    (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/')) {
			if (made == 0 || awaiting)
				return EINVAL;
			if (tokens[index].type == CSS_TOKEN_COMMA) {
				commas++;
			} else {
				if (slashes != 0U || made != 3)
					return EINVAL;
				slashes++;
			}
			awaiting = 1;
			continue;
		}

		/* Modern syntax allows the missing-component keyword none, which resolves to zero. */
		if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "none")) {
			if (made >= 4)
				return EINVAL;
			channels[made] = 0.0;
			made++;
			has_none = 1;
			awaiting = 0;
			continue;
		}

		/* A math function stands for the number or the percentage it makes. */
		type = tokens[index].type;
		value = tokens[index].number;
		if (css_is_math_function(&tokens[index])) {
			used = values_function_length(tokens + index, count - index);
			if (values_fixed_calc(tokens + index, used, &fixed) != 0)
				return EINVAL;
			if (fixed.type == VALUES_FIXED_NUMBER)
				type = CSS_TOKEN_NUMBER;
			else if (fixed.type == VALUES_FIXED_PERCENT)
				type = CSS_TOKEN_PERCENTAGE;
			else
				return EINVAL;
			value = fixed.value;
			index += used - 1U;
		}
		if (type == CSS_TOKEN_NUMBER || type == CSS_TOKEN_PERCENTAGE) {
			if (made >= 4)
				return EINVAL;
			if (type == CSS_TOKEN_PERCENTAGE && made < 3)
				percents++;
			if (type == CSS_TOKEN_PERCENTAGE && made == 3) {
				/* An alpha percentage is a fraction of one. */
				value = value / 100.0;
			} else if (type == CSS_TOKEN_PERCENTAGE) {
				/* A channel percentage is a fraction of 255. */
				value = value * 255.0 / 100.0;
			}

			/* The channel is kept. */
			channels[made] = value;
			made++;
			awaiting = 0;
			continue;
		}
		return EINVAL;
	}

	/* Validates argument count, trailing separators, none usage, and legacy/modern separator consistency. */
	if (made < 3 || awaiting)
		return EINVAL;
	if (has_none && commas != 0U)
		return EINVAL;
	if (commas != 0U) {
		if (slashes != 0U || commas != (size_t)(made - 1) || (percents != 0 && percents != 3))
			return EINVAL;
	} else if (made == 4 && slashes == 0U) {
		return EINVAL;
	}

	/* Clamps and packs the channels. */
	for (index = 0; index < 3; index++) {
		if (channels[index] < 0)
			channels[index] = 0;
		if (channels[index] > 255)
			channels[index] = 255;
	}

	/* The alpha between zero and one. */
	if (channels[3] < 0)
		channels[3] = 0;
	if (channels[3] > 1)
		channels[3] = 1;
	*color = css_color_avoid_sentinel((uint32_t)(channels[3] * 255.0 + 0.5) << 24 |
	    (uint32_t)(channels[0] + 0.5) << 16 |
	    (uint32_t)(channels[1] + 0.5) << 8 |
	    (uint32_t)(channels[2] + 0.5));

	/* Succeeded: the color is packed. */
	return 0;
}

/* Parses hsl()/hsla() components and converts their sRGB result to packed RGBA. */
static int
values_hsl_function(
	const struct css_token *tokens,
	size_t count,
	uint32_t *color)
{
	static const uint16_t deg[] = { 'd', 'e', 'g' };
	struct values_fixed fixed;
	struct css_token parts[4];
	size_t used;
	double hue;
	double saturation;
	double lightness;
	double alpha;
	double chroma;
	double secondary;
	double offset;
	double red;
	double green;
	double blue;
	size_t index;
	size_t made;
	size_t commas;
	size_t slashes;
	int awaiting;
	int has_none;

	/* The legacy form has commas; the modern form uses spaces and a slash. */
	made = 0;
	commas = 0;
	slashes = 0;
	awaiting = 0;
	has_none = 0;
	for (index = 0; index < count && tokens[index].type != CSS_TOKEN_CLOSE_PAREN; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type == CSS_TOKEN_COMMA ||
		    (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/')) {
			if (made == 0 || awaiting)
				return EINVAL;
			if (tokens[index].type == CSS_TOKEN_COMMA)
				commas++;
			else
				slashes++;
			awaiting = 1;
			continue;
		}
		if (made >= 4)
			return EINVAL;

		/* A math function stands for the number, the percentage or the angle (in degrees) it makes. */
		if (css_is_math_function(&tokens[index])) {
			used = values_function_length(tokens + index, count - index);
			if (values_fixed_calc(tokens + index, used, &fixed) != 0)
				return EINVAL;
			memset(&parts[made], 0, sizeof(parts[made]));
			parts[made].number = fixed.value;
			if (fixed.type == VALUES_FIXED_NUMBER) {
				parts[made].type = CSS_TOKEN_NUMBER;
			} else if (fixed.type == VALUES_FIXED_PERCENT) {
				parts[made].type = CSS_TOKEN_PERCENTAGE;
			} else if (fixed.type == VALUES_FIXED_ANGLE) {
				parts[made].type = CSS_TOKEN_DIMENSION;
				parts[made].text = deg;
				parts[made].length = 3;
			} else {
				return EINVAL;
			}
			made++;
			index += used - 1U;
			awaiting = 0;
			continue;
		}
		/* Modern syntax allows the missing-component keyword none, which resolves to zero. */
		if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "none")) {
			memset(&parts[made], 0, sizeof(parts[made]));
			parts[made].type = CSS_TOKEN_NUMBER;
			parts[made].number = 0.0;
			made++;
			awaiting = 0;
			has_none = 1;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_NUMBER &&
		    tokens[index].type != CSS_TOKEN_PERCENTAGE &&
		    tokens[index].type != CSS_TOKEN_DIMENSION)
			return EINVAL;
		parts[made++] = tokens[index];
		awaiting = 0;
	}
	if (made < 3 || awaiting || (has_none && commas != 0U) ||
	    (commas != 0 && (slashes != 0 || commas != made - 1)) ||
	    (commas == 0 && slashes != (made == 4 ? 1U : 0U)))
		return EINVAL;

	/* Hue accepts degrees or the three other CSS angle units. */
	if (parts[0].type == CSS_TOKEN_NUMBER)
		hue = parts[0].number;
	else if (parts[0].type == CSS_TOKEN_DIMENSION) {
		hue = parts[0].number;
		if (css_units_equal_ascii(parts[0].text, parts[0].length, "turn"))
			hue *= 360.0;
		else if (css_units_equal_ascii(parts[0].text, parts[0].length, "grad"))
			hue *= 0.9;
		else if (css_units_equal_ascii(parts[0].text, parts[0].length, "rad"))
			hue *= 180.0 / 3.14159265358979323846;
		else if (!css_units_equal_ascii(parts[0].text, parts[0].length, "deg"))
			return EINVAL;
	} else
		return EINVAL;
	if ((parts[1].type != CSS_TOKEN_PERCENTAGE &&
	    (commas != 0 || parts[1].type != CSS_TOKEN_NUMBER)) ||
	    (parts[2].type != CSS_TOKEN_PERCENTAGE &&
	    (commas != 0 || parts[2].type != CSS_TOKEN_NUMBER)))
		return EINVAL;
	saturation = parts[1].number / 100.0;
	lightness = parts[2].number / 100.0;
	alpha = 1.0;
	if (made == 4) {
		if (parts[3].type != CSS_TOKEN_NUMBER && parts[3].type != CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		alpha = parts[3].number;
		if (parts[3].type == CSS_TOKEN_PERCENTAGE)
			alpha /= 100.0;
	}
	if (!isfinite(hue) || !isfinite(saturation) || !isfinite(lightness) || !isfinite(alpha))
		return EINVAL;
	if (saturation < 0.0)
		saturation = 0.0;
	if (saturation > 1.0)
		saturation = 1.0;
	if (lightness < 0.0)
		lightness = 0.0;
	if (lightness > 1.0)
		lightness = 1.0;
	if (alpha < 0.0)
		alpha = 0.0;
	if (alpha > 1.0)
		alpha = 1.0;
	hue = fmod(hue, 360.0);
	if (hue < 0.0)
		hue += 360.0;
	chroma = (1.0 - fabs(2.0 * lightness - 1.0)) * saturation;
	secondary = chroma * (1.0 - fabs(fmod(hue / 60.0, 2.0) - 1.0));
	offset = lightness - chroma / 2.0;
	red = green = blue = 0.0;
	if (hue < 60.0) {
		red = chroma;
		green = secondary;
	} else if (hue < 120.0) {
		red = secondary;
		green = chroma;
	} else if (hue < 180.0) {
		green = chroma;
		blue = secondary;
	} else if (hue < 240.0) {
		green = secondary;
		blue = chroma;
	} else if (hue < 300.0) {
		red = secondary;
		blue = chroma;
	} else {
		red = chroma;
		blue = secondary;
	}
	*color = css_color_avoid_sentinel((uint32_t)(alpha * 255.0 + 0.5) << 24 |
	    (uint32_t)((red + offset) * 255.0 + 0.5) << 16 |
	    (uint32_t)((green + offset) * 255.0 + 0.5) << 8 |
	    (uint32_t)((blue + offset) * 255.0 + 0.5));
	return 0;
}

/* Declares a CSS-wide keyword for a longhand, or for every longhand of a four-sided shorthand. */
static void
values_wide_keyword(
	int property,
	const struct css_value *value,
	struct css_declaration *out,
	size_t *made)
{
	int first;

	/* A longhand takes it itself. */
	if (property < CSS_PROP_COUNT) {
		values_add(out, made, property, value);
		return;
	}

	/* The four-sided shorthands give it to their four longhands. */
	first = -1;
	switch (property) {
	case SHORT_PLACE_ITEMS:
		values_add(out, made, CSS_PROP_ALIGN_ITEMS, value);
		values_add(out, made, CSS_PROP_JUSTIFY_ITEMS, value);
		return;
	case SHORT_PLACE_SELF:
		values_add(out, made, CSS_PROP_ALIGN_SELF, value);
		values_add(out, made, CSS_PROP_JUSTIFY_SELF, value);
		return;
	case SHORT_PLACE_CONTENT:
		values_add(out, made, CSS_PROP_ALIGN_CONTENT, value);
		values_add(out, made, CSS_PROP_JUSTIFY_CONTENT, value);
		return;
	case SHORT_MARGIN:
		first = CSS_PROP_MARGIN_TOP;
		break;
	case SHORT_BORDER:
		/* The width, style and color of every side, and the border image. */
		for (first = CSS_TOP; first <= CSS_LEFT; first++) {
			values_add(out, made, CSS_PROP_BORDER_TOP_WIDTH + first, value);
			values_add(out, made, CSS_PROP_BORDER_TOP_STYLE + first, value);
			values_add(out, made, CSS_PROP_BORDER_TOP_COLOR + first, value);
		}
		for (first = 0; first < 5; first++)
			values_add(out, made, CSS_PROP_BORDER_IMAGE_SOURCE + first, value);
		return;
	case SHORT_BORDER_IMAGE:
		/* The five longhands of the border image. */
		for (first = 0; first < 5; first++)
			values_add(out, made, CSS_PROP_BORDER_IMAGE_SOURCE + first, value);
		return;
	case SHORT_BORDER_TOP:
	case SHORT_BORDER_RIGHT:
	case SHORT_BORDER_BOTTOM:
	case SHORT_BORDER_LEFT:
		/* The width, style and color of one side. */
		first = CSS_TOP + property - SHORT_BORDER_TOP;
		values_add(out, made, CSS_PROP_BORDER_TOP_WIDTH + first, value);
		values_add(out, made, CSS_PROP_BORDER_TOP_STYLE + first, value);
		values_add(out, made, CSS_PROP_BORDER_TOP_COLOR + first, value);
		return;
	case SHORT_FONT:
		/* The longhands the font shorthand sets. */
		values_add(out, made, CSS_PROP_FONT_STYLE, value);
		values_add(out, made, CSS_PROP_FONT_WEIGHT, value);
		values_add(out, made, CSS_PROP_FONT_SIZE, value);
		values_add(out, made, CSS_PROP_LINE_HEIGHT, value);
		values_add(out, made, CSS_PROP_FONT_FAMILY, value);
		for (first = CSS_PROP_FONT_VARIANT_CAPS; first <= CSS_PROP_FONT_LANGUAGE_OVERRIDE; first++)
			values_add(out, made, first, value);
		return;
	case SHORT_FONT_VARIANT:
		values_add(out, made, CSS_PROP_FONT_VARIANT_CAPS, value);
		for (first = CSS_PROP_FONT_VARIANT_LIGATURES; first <= CSS_PROP_FONT_VARIANT_EMOJI; first++)
			values_add(out, made, first, value);
		return;
	case SHORT_LIST_STYLE:
		values_add(out, made, CSS_PROP_LIST_STYLE_POSITION, value);
		values_add(out, made, CSS_PROP_LIST_STYLE_IMAGE, value);
		values_add(out, made, CSS_PROP_LIST_STYLE_TYPE, value);
		return;
	case SHORT_FLEX:
		values_add(out, made, CSS_PROP_FLEX_GROW, value);
		values_add(out, made, CSS_PROP_FLEX_SHRINK, value);
		values_add(out, made, CSS_PROP_FLEX_BASIS, value);
		return;
	case SHORT_FLEX_FLOW:
		values_add(out, made, CSS_PROP_FLEX_DIRECTION, value);
		values_add(out, made, CSS_PROP_FLEX_WRAP, value);
		return;
	case SHORT_GAP:
		values_add(out, made, CSS_PROP_ROW_GAP, value);
		values_add(out, made, CSS_PROP_COLUMN_GAP, value);
		return;
	case SHORT_MARKER:
		values_add(out, made, CSS_PROP_MARKER_START, value);
		values_add(out, made, CSS_PROP_MARKER_MID, value);
		values_add(out, made, CSS_PROP_MARKER_END, value);
		return;
	case SHORT_COLUMNS:
		values_add(out, made, CSS_PROP_COLUMN_WIDTH, value);
		values_add(out, made, CSS_PROP_COLUMN_COUNT, value);
		return;
	case SHORT_WEBKIT_COLUMN_BREAK_BEFORE:
		values_add(out, made, CSS_PROP_BREAK_BEFORE, value);
		return;
	case SHORT_WEBKIT_COLUMN_BREAK_AFTER:
		values_add(out, made, CSS_PROP_BREAK_AFTER, value);
		return;
	case SHORT_WEBKIT_COLUMN_BREAK_INSIDE:
		values_add(out, made, CSS_PROP_BREAK_INSIDE, value);
		return;
	case SHORT_TEXT_STROKE:
		values_add(out, made, CSS_PROP_TEXT_STROKE_WIDTH, value);
		values_add(out, made, CSS_PROP_TEXT_STROKE_COLOR, value);
		return;
	case SHORT_CONTAINER:
		values_add(out, made, CSS_PROP_CONTAINER_NAME, value);
		values_add(out, made, CSS_PROP_CONTAINER_TYPE, value);
		return;
	case SHORT_BORDER_SPACING:
		values_add(out, made, CSS_PROP_BORDER_SPACING_X, value);
		values_add(out, made, CSS_PROP_BORDER_SPACING_Y, value);
		return;
	case SHORT_OVERFLOW:
		values_add(out, made, CSS_PROP_OVERFLOW_X, value);
		values_add(out, made, CSS_PROP_OVERFLOW_Y, value);
		return;
	case SHORT_OVERSCROLL:
		values_add(out, made, CSS_PROP_OVERSCROLL_X, value);
		values_add(out, made, CSS_PROP_OVERSCROLL_Y, value);
		return;
	case SHORT_MARGIN_INLINE:
		values_add(out, made, CSS_PROP_MARGIN_INLINE_START, value);
		values_add(out, made, CSS_PROP_MARGIN_INLINE_END, value);
		return;
	case SHORT_MARGIN_BLOCK:
		values_add(out, made, CSS_PROP_MARGIN_BLOCK_START, value);
		values_add(out, made, CSS_PROP_MARGIN_BLOCK_END, value);
		return;
	case SHORT_BORDER_INLINE:
	case SHORT_BORDER_BLOCK:
		for (first = 0; first < 2; first++) {
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_WIDTH + 2 * (property - SHORT_BORDER_INLINE) + first, value);
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_STYLE + 2 * (property - SHORT_BORDER_INLINE) + first, value);
			values_add(out, made, CSS_PROP_BORDER_INLINE_START_COLOR + 2 * (property - SHORT_BORDER_INLINE) + first, value);
		}
		return;
	case SHORT_BORDER_INLINE_WIDTH:
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_WIDTH, value);
		values_add(out, made, CSS_PROP_BORDER_INLINE_END_WIDTH, value);
		return;
	case SHORT_BORDER_INLINE_STYLE:
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_STYLE, value);
		values_add(out, made, CSS_PROP_BORDER_INLINE_END_STYLE, value);
		return;
	case SHORT_BORDER_INLINE_COLOR:
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_COLOR, value);
		values_add(out, made, CSS_PROP_BORDER_INLINE_END_COLOR, value);
		return;
	case SHORT_BORDER_BLOCK_WIDTH:
		values_add(out, made, CSS_PROP_BORDER_BLOCK_START_WIDTH, value);
		values_add(out, made, CSS_PROP_BORDER_BLOCK_END_WIDTH, value);
		return;
	case SHORT_BORDER_BLOCK_STYLE:
		values_add(out, made, CSS_PROP_BORDER_BLOCK_START_STYLE, value);
		values_add(out, made, CSS_PROP_BORDER_BLOCK_END_STYLE, value);
		return;
	case SHORT_BORDER_BLOCK_COLOR:
		values_add(out, made, CSS_PROP_BORDER_BLOCK_START_COLOR, value);
		values_add(out, made, CSS_PROP_BORDER_BLOCK_END_COLOR, value);
		return;
	case SHORT_PADDING_INLINE:
		values_add(out, made, CSS_PROP_PADDING_INLINE_START, value);
		values_add(out, made, CSS_PROP_PADDING_INLINE_END, value);
		return;
	case SHORT_SCROLL_MARGIN_INLINE:
		values_add(out, made, CSS_PROP_SCROLL_MARGIN_INLINE_START, value);
		values_add(out, made, CSS_PROP_SCROLL_MARGIN_INLINE_END, value);
		return;
	case SHORT_SCROLL_MARGIN_BLOCK:
		values_add(out, made, CSS_PROP_SCROLL_MARGIN_BLOCK_START, value);
		values_add(out, made, CSS_PROP_SCROLL_MARGIN_BLOCK_END, value);
		return;
	case SHORT_SCROLL_PADDING_INLINE:
		values_add(out, made, CSS_PROP_SCROLL_PADDING_INLINE_START, value);
		values_add(out, made, CSS_PROP_SCROLL_PADDING_INLINE_END, value);
		return;
	case SHORT_SCROLL_PADDING_BLOCK:
		values_add(out, made, CSS_PROP_SCROLL_PADDING_BLOCK_START, value);
		values_add(out, made, CSS_PROP_SCROLL_PADDING_BLOCK_END, value);
		return;
	case SHORT_PADDING_BLOCK:
		values_add(out, made, CSS_PROP_PADDING_BLOCK_START, value);
		values_add(out, made, CSS_PROP_PADDING_BLOCK_END, value);
		return;
	case SHORT_INSET_INLINE:
		values_add(out, made, CSS_PROP_INSET_INLINE_START, value);
		values_add(out, made, CSS_PROP_INSET_INLINE_END, value);
		return;
	case SHORT_INSET_BLOCK:
		values_add(out, made, CSS_PROP_INSET_BLOCK_START, value);
		values_add(out, made, CSS_PROP_INSET_BLOCK_END, value);
		return;
	case SHORT_BORDER_INLINE_START:
	case SHORT_BORDER_INLINE_END:
	case SHORT_BORDER_BLOCK_START:
	case SHORT_BORDER_BLOCK_END:
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_WIDTH + property - SHORT_BORDER_INLINE_START, value);
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_STYLE + property - SHORT_BORDER_INLINE_START, value);
		values_add(out, made, CSS_PROP_BORDER_INLINE_START_COLOR + property - SHORT_BORDER_INLINE_START, value);
		return;
	case SHORT_PADDING:
		first = CSS_PROP_PADDING_TOP;
		break;
	case SHORT_INSET:
		first = CSS_PROP_TOP;
		break;
	case SHORT_SCROLL_MARGIN:
		first = CSS_PROP_SCROLL_MARGIN_TOP;
		break;
	case SHORT_SCROLL_PADDING:
		first = CSS_PROP_SCROLL_PADDING_TOP;
		break;
	case SHORT_BORDER_WIDTH:
		first = CSS_PROP_BORDER_TOP_WIDTH;
		break;
	case SHORT_BORDER_STYLE:
		first = CSS_PROP_BORDER_TOP_STYLE;
		break;
	case SHORT_BORDER_COLOR:
		first = CSS_PROP_BORDER_TOP_COLOR;
		break;
	case SHORT_POSITION_TRY:
		values_add(out, made, CSS_PROP_POSITION_TRY_ORDER, value);
		values_add(out, made, CSS_PROP_POSITION_TRY_FALLBACKS, value);
		return;
	case SHORT_TRANSFORM:
		values_add(out, made, CSS_PROP_TRANSFORM_SET, value);
		values_add(out, made, CSS_PROP_TRANSFORM_LIST, value);
		return;
	case SHORT_ASPECT_RATIO:
		values_add(out, made, CSS_PROP_ASPECT_RATIO, value);
		values_add(out, made, CSS_PROP_ASPECT_AUTO, value);
		return;
	case SHORT_OBJECT_POSITION:
		values_add(out, made, CSS_PROP_OBJECT_POSITION_X, value);
		values_add(out, made, CSS_PROP_OBJECT_POSITION_Y, value);
		return;
	case SHORT_PERSPECTIVE_ORIGIN:
		values_add(out, made, CSS_PROP_PERSPECTIVE_ORIGIN_X, value);
		values_add(out, made, CSS_PROP_PERSPECTIVE_ORIGIN_Y, value);
		return;
	case SHORT_OFFSET_POSITION:
		values_add(out, made, CSS_PROP_OFFSET_POSITION_X, value);
		values_add(out, made, CSS_PROP_OFFSET_POSITION_Y, value);
		return;
	case SHORT_OFFSET_ANCHOR:
		values_add(out, made, CSS_PROP_OFFSET_ANCHOR_X, value);
		values_add(out, made, CSS_PROP_OFFSET_ANCHOR_Y, value);
		return;
	case SHORT_OFFSET:
		values_add(out, made, CSS_PROP_OFFSET_POSITION_X, value);
		values_add(out, made, CSS_PROP_OFFSET_POSITION_Y, value);
		values_add(out, made, CSS_PROP_OFFSET_PATH, value);
		values_add(out, made, CSS_PROP_OFFSET_DISTANCE, value);
		values_add(out, made, CSS_PROP_OFFSET_ROTATE, value);
		values_add(out, made, CSS_PROP_OFFSET_ANCHOR_X, value);
		values_add(out, made, CSS_PROP_OFFSET_ANCHOR_Y, value);
		return;
	case SHORT_TRANSFORM_ORIGIN:
		values_add(out, made, CSS_PROP_TRANSFORM_ORIGIN_X, value);
		values_add(out, made, CSS_PROP_TRANSFORM_ORIGIN_Y, value);
		values_add(out, made, CSS_PROP_TRANSFORM_ORIGIN_Z, value);
		return;
	case SHORT_TRANSLATE:
		values_add(out, made, CSS_PROP_TRANSLATE_X, value);
		values_add(out, made, CSS_PROP_TRANSLATE_Y, value);
		values_add(out, made, CSS_PROP_TRANSLATE_Z, value);
		return;
	case SHORT_ROTATE:
		values_add(out, made, CSS_PROP_ROTATE_X, value);
		values_add(out, made, CSS_PROP_ROTATE_Y, value);
		values_add(out, made, CSS_PROP_ROTATE_Z, value);
		values_add(out, made, CSS_PROP_ROTATE_ANGLE, value);
		return;
	case SHORT_SCALE:
		values_add(out, made, CSS_PROP_SCALE_X, value);
		values_add(out, made, CSS_PROP_SCALE_Y, value);
		values_add(out, made, CSS_PROP_SCALE_Z, value);
		return;
	case SHORT_BACKGROUND_POSITION:
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_X, value);
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_Y, value);
		return;
	case SHORT_BACKGROUND_SIZE:
	case SHORT_WEBKIT_BACKGROUND_SIZE:
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_WIDTH, value);
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_HEIGHT, value);
		return;
	case SHORT_MASK_POSITION:
	case SHORT_WEBKIT_MASK_POSITION:
		values_add(out, made, CSS_PROP_MASK_POSITION_X, value);
		values_add(out, made, CSS_PROP_MASK_POSITION_Y, value);
		return;
	case SHORT_MASK_SIZE:
		values_add(out, made, CSS_PROP_MASK_SIZE_WIDTH, value);
		values_add(out, made, CSS_PROP_MASK_SIZE_HEIGHT, value);
		return;
	case SHORT_MASK:
	case SHORT_WEBKIT_MASK:
		values_add(out, made, CSS_PROP_MASK_IMAGE, value);
		values_add(out, made, CSS_PROP_MASK_REPEAT, value);
		values_add(out, made, CSS_PROP_MASK_POSITION_X, value);
		values_add(out, made, CSS_PROP_MASK_POSITION_Y, value);
		values_add(out, made, CSS_PROP_MASK_SIZE_WIDTH, value);
		values_add(out, made, CSS_PROP_MASK_SIZE_HEIGHT, value);
		values_add(out, made, CSS_PROP_MASK_ORIGIN, value);
		values_add(out, made, CSS_PROP_MASK_CLIP, value);
		values_add(out, made, CSS_PROP_MASK_COMPOSITE, value);
		values_add(out, made, CSS_PROP_MASK_MODE, value);
		return;
	case SHORT_WEBKIT_MASK_CLIP:
		values_add(out, made, CSS_PROP_MASK_CLIP, value);
		return;
	case SHORT_WEBKIT_MASK_ORIGIN:
		values_add(out, made, CSS_PROP_MASK_ORIGIN, value);
		return;
	case SHORT_WEBKIT_MASK_COMPOSITE:
		values_add(out, made, CSS_PROP_MASK_COMPOSITE, value);
		return;
	case SHORT_BACKGROUND:
		values_add(out, made, CSS_PROP_BACKGROUND_COLOR, value);
		values_add(out, made, CSS_PROP_BACKGROUND_IMAGE, value);
		values_add(out, made, CSS_PROP_BACKGROUND_REPEAT, value);
		values_add(out, made, CSS_PROP_BACKGROUND_ATTACHMENT, value);
		values_add(out, made, CSS_PROP_BACKGROUND_ORIGIN, value);
		values_add(out, made, CSS_PROP_BACKGROUND_CLIP, value);
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_X, value);
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_Y, value);
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_WIDTH, value);
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_HEIGHT, value);
		return;
	case SHORT_TEXT_DECORATION:
		values_add(out, made, CSS_PROP_TEXT_DECORATION_LINE, value);
		values_add(out, made, CSS_PROP_TEXT_DECORATION_THICKNESS, value);
		values_add(out, made, CSS_PROP_TEXT_DECORATION_STYLE, value);
		values_add(out, made, CSS_PROP_TEXT_DECORATION_COLOR, value);
		return;
	case SHORT_TEXT_EMPHASIS:
		values_add(out, made, CSS_PROP_TEXT_EMPHASIS_STYLE, value);
		values_add(out, made, CSS_PROP_TEXT_EMPHASIS_COLOR, value);
		return;
	case SHORT_WHITE_SPACE:
		values_add(out, made, CSS_PROP_WHITE_SPACE_COLLAPSE, value);
		values_add(out, made, CSS_PROP_TEXT_WRAP_MODE, value);
		return;
	case SHORT_TEXT_WRAP:
		values_add(out, made, CSS_PROP_TEXT_WRAP_MODE, value);
		values_add(out, made, CSS_PROP_TEXT_WRAP_STYLE, value);
		return;
	case SHORT_TEXT_BOX:
		values_add(out, made, CSS_PROP_TEXT_BOX_TRIM, value);
		values_add(out, made, CSS_PROP_TEXT_BOX_EDGE, value);
		return;
	case SHORT_BORDER_RADIUS:
		/* The eight radii. */
		for (first = CSS_PROP_RADIUS_TOP_LEFT_X; first <= CSS_PROP_RADIUS_BOTTOM_LEFT_Y; first++)
			values_add(out, made, first, value);
		return;
	case SHORT_RADIUS_TOP_LEFT:
	case SHORT_RADIUS_TOP_RIGHT:
	case SHORT_RADIUS_BOTTOM_RIGHT:
	case SHORT_RADIUS_BOTTOM_LEFT:
	case SHORT_RADIUS_START_START:
	case SHORT_RADIUS_START_END:
	case SHORT_RADIUS_END_END:
	case SHORT_RADIUS_END_START:
		/* A corner's two radii. */
		first = CSS_PROP_RADIUS_TOP_LEFT_X + 2 * (property - SHORT_RADIUS_TOP_LEFT);
		values_add(out, made, first, value);
		values_add(out, made, first + 1, value);
		return;
	case SHORT_ANIMATION:
		values_add(out, made, CSS_PROP_ANIMATION_NAME, value);
		values_add(out, made, CSS_PROP_ANIMATION_DURATION, value);
		values_add(out, made, CSS_PROP_ANIMATION_DELAY, value);
		values_add(out, made, CSS_PROP_ANIMATION_PLAY_STATE, value);
		values_add(out, made, CSS_PROP_ANIMATION_TIMING_FUNCTION, value);
		values_add(out, made, CSS_PROP_ANIMATION_ITERATION_COUNT, value);
		values_add(out, made, CSS_PROP_ANIMATION_DIRECTION, value);
		values_add(out, made, CSS_PROP_ANIMATION_FILL_MODE, value);
		if (css_timelines_enabled()) {
			values_add(out, made, CSS_PROP_ANIMATION_TIMELINE, value);
			values_add(out, made, CSS_PROP_ANIMATION_RANGE_START, value);
			values_add(out, made, CSS_PROP_ANIMATION_RANGE_END, value);
		}
		return;
	case SHORT_ANIMATION_RANGE:
		values_add(out, made, CSS_PROP_ANIMATION_RANGE_START, value);
		values_add(out, made, CSS_PROP_ANIMATION_RANGE_END, value);
		return;
	case SHORT_SCROLL_TIMELINE:
		values_add(out, made, CSS_PROP_SCROLL_TIMELINE_NAME, value);
		values_add(out, made, CSS_PROP_SCROLL_TIMELINE_AXIS, value);
		return;
	case SHORT_VIEW_TIMELINE:
		values_add(out, made, CSS_PROP_VIEW_TIMELINE_NAME, value);
		values_add(out, made, CSS_PROP_VIEW_TIMELINE_AXIS, value);
		values_add(out, made, CSS_PROP_VIEW_TIMELINE_INSET, value);
		return;
	case SHORT_TRANSITION:
		values_add(out, made, CSS_PROP_TRANSITION_PROPERTY, value);
		values_add(out, made, CSS_PROP_TRANSITION_DURATION, value);
		values_add(out, made, CSS_PROP_TRANSITION_DELAY, value);
		values_add(out, made, CSS_PROP_TRANSITION_TIMING_FUNCTION, value);
		values_add(out, made, CSS_PROP_TRANSITION_BEHAVIOR, value);
		return;
	case SHORT_COLUMN_RULE:
		/* The column rule's width, style and color. */
		values_add(out, made, CSS_PROP_COLUMN_RULE_WIDTH, value);
		values_add(out, made, CSS_PROP_COLUMN_RULE_STYLE, value);
		values_add(out, made, CSS_PROP_COLUMN_RULE_COLOR, value);
		return;
	case SHORT_CONTAIN_INTRINSIC_SIZE:
		values_add(out, made, CSS_PROP_CONTAIN_INTRINSIC_WIDTH, value);
		values_add(out, made, CSS_PROP_CONTAIN_INTRINSIC_HEIGHT, value);
		return;
	case SHORT_OUTLINE:
		/* The outline's width, style and color. */
		values_add(out, made, CSS_PROP_OUTLINE_WIDTH, value);
		values_add(out, made, CSS_PROP_OUTLINE_STYLE, value);
		values_add(out, made, CSS_PROP_OUTLINE_COLOR, value);
		return;
	case SHORT_GRID_COLUMN:
		/* A grid item's column lines. */
		values_add(out, made, CSS_PROP_GRID_COLUMN_START, value);
		values_add(out, made, CSS_PROP_GRID_COLUMN_END, value);
		return;
	case SHORT_GRID_ROW:
		/* Its row lines. */
		values_add(out, made, CSS_PROP_GRID_ROW_START, value);
		values_add(out, made, CSS_PROP_GRID_ROW_END, value);
		return;
	case SHORT_GRID_AREA:
		/* All four. */
		for (first = CSS_PROP_GRID_COLUMN_START; first <= CSS_PROP_GRID_ROW_END; first++)
			values_add(out, made, first, value);
		return;
	case SHORT_GRID_TEMPLATE:
		/* The explicit grid. */
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, value);
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, value);
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, value);
		return;
	case SHORT_GRID:
		/* The explicit grid and the implicit one. */
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, value);
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, value);
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, value);
		values_add(out, made, CSS_PROP_GRID_AUTO_FLOW, value);
		values_add(out, made, CSS_PROP_GRID_AUTO_ROWS, value);
		values_add(out, made, CSS_PROP_GRID_AUTO_COLUMNS, value);
		return;
	default:
		break;
	}

	/* The other shorthands are left alone in this pass. */
	if (first < 0)
		return;

	/* Declares the four. */
	values_add(out, made, first, value);
	values_add(out, made, first + 1, value);
	values_add(out, made, first + 2, value);
	values_add(out, made, first + 3, value);
}

/*
 * Parses the background shorthand: its color, image, repeat, boxes,
 * position and, after a slash, its size, in any order; what it leaves out
 * takes its initial value (transparent, none, repeat, border-box, 0% 0%,
 * auto).  A comma separates the layers: each layer has an image, repeat,
 * attachment, clip, position and size, and the last one the color.
 */
static int
values_background(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_bg_layer layer;
	struct values_bg_layer scratch;
	struct values_bg_layer *target;
	struct css_value_layers *lists[9];
	struct css_value merged[9];
	struct css_value color;
	size_t next;
	size_t start;
	size_t length;
	size_t entry;
	size_t at;
	int last;
	int error;

	/* One layer: the longhands take its values as they are. */
	if (values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) >= count) {
		error = values_background_layer(parse, tokens, count, 1, &layer);
		if (error != 0)
			return error;

		/* Declares every longhand of the shorthand. */
		values_add(out, made, CSS_PROP_BACKGROUND_COLOR, &layer.color);
		values_add(out, made, CSS_PROP_BACKGROUND_IMAGE, &layer.image);
		values_add(out, made, CSS_PROP_BACKGROUND_REPEAT, &layer.repeat);
		values_add(out, made, CSS_PROP_BACKGROUND_ATTACHMENT, &layer.attachment);
		values_add(out, made, CSS_PROP_BACKGROUND_ORIGIN, &layer.origin);
		values_add(out, made, CSS_PROP_BACKGROUND_CLIP, &layer.clip);
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_X, &layer.x);
		values_add(out, made, CSS_PROP_BACKGROUND_POSITION_Y, &layer.y);
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_WIDTH, &layer.width);
		values_add(out, made, CSS_PROP_BACKGROUND_SIZE_HEIGHT, &layer.height);

		/* Succeeded: the longhands are declared. */
		return 0;
	}

	/* Several layers: a list for each longhand but the color, which only the last layer names. */
	for (at = 0; at < 9U; at++) {
		error = values_layers_value(parse, values_list_layers(tokens, count), &lists[at], &merged[at]);
		if (error != 0)
			return error;
	}
	memset(&color, 0, sizeof(color));
	color.kind = CSS_VALUE_COLOR;

	/* Each layer, in order; the layers past the last one kept are only checked. */
	next = 0;
	entry = 0;
	while (values_list_next(tokens, count, &next, &start, &length)) {
		/* The layer after the last comma is the last one. */
		last = next > count;
		if (length == 0)
			return EINVAL;

		/* A layer past the ones kept is read into the scratch copy, to be checked and dropped. */
		target = &layer;
		if (entry >= CSS_BACKGROUND_LAYERS)
			target = &scratch;
		error = values_background_layer(parse, tokens + start, length, last, target);
		if (error != 0)
			return error;

		/* The color of the last layer is the background's color. */
		if (last)
			color = target->color;

		/* A layer that is kept gives its entry to each list. */
		if (entry < CSS_BACKGROUND_LAYERS) {
			lists[0]->items[entry] = target->image;
			lists[1]->items[entry] = target->repeat;
			lists[2]->items[entry] = target->attachment;
			lists[3]->items[entry] = target->x;
			lists[4]->items[entry] = target->y;
			lists[5]->items[entry] = target->width;
			lists[6]->items[entry] = target->height;
			lists[7]->items[entry] = target->clip;
			lists[8]->items[entry] = target->origin;
			for (at = 0; at < 9U; at++)
				lists[at]->count = entry + 1U;
		}
		entry++;
	}

	/* Declares every longhand of the shorthand. */
	values_add(out, made, CSS_PROP_BACKGROUND_COLOR, &color);
	values_add(out, made, CSS_PROP_BACKGROUND_IMAGE, &merged[0]);
	values_add(out, made, CSS_PROP_BACKGROUND_REPEAT, &merged[1]);
	values_add(out, made, CSS_PROP_BACKGROUND_ATTACHMENT, &merged[2]);
	values_add(out, made, CSS_PROP_BACKGROUND_ORIGIN, &merged[8]);
	values_add(out, made, CSS_PROP_BACKGROUND_CLIP, &merged[7]);
	values_add(out, made, CSS_PROP_BACKGROUND_POSITION_X, &merged[3]);
	values_add(out, made, CSS_PROP_BACKGROUND_POSITION_Y, &merged[4]);
	values_add(out, made, CSS_PROP_BACKGROUND_SIZE_WIDTH, &merged[5]);
	values_add(out, made, CSS_PROP_BACKGROUND_SIZE_HEIGHT, &merged[6]);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Reads one layer of the background shorthand: its image, repeat,
 * attachment, boxes, position and (after a slash) size, in any order, and
 * its color when it is the last layer (last is true).  What the layer leaves
 * out takes its initial value.
 */
static int
values_background_layer(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int last,
	struct values_bg_layer *layer)
{
	return values_layer_of(parse, tokens, count, last, VALUES_LAYER_BACKGROUND, layer);
}

/*
 * Reads one layer of the background shorthand, or of the mask shorthand (mask is not VALUES_LAYER_BACKGROUND): no color or
 * attachment, and its boxes, compositing operator and mode are read into the layer.  A mask's layer past the first
 * (VALUES_LAYER_MASK_LATER) has no image for a function that makes one and is not read here.
 */
static int
values_layer_of(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int last,
	int mask,
	struct values_bg_layer *layer)
{
	struct values_part positions[VALUES_POSITION_PARTS];
	struct values_part sizes[2];
	const struct css_token *repeats[2];
	size_t position_count;
	size_t position_end;
	size_t size_count;
	size_t repeat_count;
	size_t repeat_end;
	size_t between;
	size_t index;
	size_t rest;
	int is_webkit_mask;
	int is_later_mask;
	int after_slash;
	int slash_seen;
	int sized;
	int attachment_seen;
	int origin_seen;
	int origin;
	int clip_seen;
	int is_text;
	int color_seen;
	int image_seen;
	int composite_seen;
	int mode_seen;
	int is_url;
	int is_gradient;
	int named;
	int keyword;
	int found;
	int error;

	/* A layer names at least one component. */
	index = 0;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index == count)
		return EINVAL;

	/* The initial values. */
	memset(&layer->color, 0, sizeof(layer->color));
	layer->color.kind = CSS_VALUE_COLOR;
	memset(&layer->image, 0, sizeof(layer->image));
	layer->image.kind = CSS_VALUE_KEYWORD;
	memset(&layer->attachment, 0, sizeof(layer->attachment));
	layer->attachment.kind = CSS_VALUE_KEYWORD;
	layer->attachment.keyword = CSS_BACKGROUND_SCROLL;
	memset(&layer->clip, 0, sizeof(layer->clip));
	layer->clip.kind = CSS_VALUE_KEYWORD;
	memset(&layer->origin, 0, sizeof(layer->origin));
	layer->origin.kind = CSS_VALUE_KEYWORD;
	memset(&layer->composite, 0, sizeof(layer->composite));
	layer->composite.kind = CSS_VALUE_KEYWORD;
	memset(&layer->mode, 0, sizeof(layer->mode));
	layer->mode.kind = CSS_VALUE_KEYWORD;
	position_count = 0;
	position_end = 0;
	size_count = 0;
	repeat_count = 0;
	repeat_end = 0;
	is_webkit_mask = mask == VALUES_LAYER_WEBKIT_MASK || mask == VALUES_LAYER_WEBKIT_MASK_LATER;
	is_later_mask = mask == VALUES_LAYER_MASK_LATER || mask == VALUES_LAYER_WEBKIT_MASK_LATER;
	after_slash = 0;
	slash_seen = 0;
	attachment_seen = 0;
	origin_seen = 0;
	origin = 0;
	clip_seen = 0;
	color_seen = 0;
	image_seen = 0;
	composite_seen = 0;
	mode_seen = 0;

	/* Each component, token by token (a function with its arguments). */
	index = 0;
	while (index < count) {
		/* Whitespace separates components. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* A slash: the size follows.  It comes once, right after the position. */
		if (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			if (slash_seen || position_count == 0)
				return EINVAL;
			for (between = position_end; between < index; between++) {
				if (tokens[between].type != CSS_TOKEN_WHITESPACE)
					return EINVAL;
			}
			slash_seen = 1;
			after_slash = 1;
			index++;
			continue;
		}

		/* The tokens of the component: one, or a function to its closing parenthesis. */
		rest = values_function_length(tokens + index, count - index);

		/*
		 * Right after the slash, the size: one or two parts side by side,
		 * each a length, a percentage, a calculation, auto, contain or
		 * cover.  The first other component ends it; the slash needs at
		 * least one part.
		 */
		if (after_slash) {
			sized = tokens[index].type == CSS_TOKEN_NUMBER || tokens[index].type == CSS_TOKEN_PERCENTAGE || tokens[index].type == CSS_TOKEN_DIMENSION;
			if (values_position_function(&tokens[index]))
				sized = 1;
			if (css_ident_equal(&tokens[index], "auto") || css_ident_equal(&tokens[index], "contain") || css_ident_equal(&tokens[index], "cover"))
				sized = 1;
			if (sized && size_count < 2) {
				sizes[size_count].tokens = &tokens[index];
				sizes[size_count].count = rest;
				size_count++;
				index += rest;
				continue;
			}
			if (size_count == 0)
				return EINVAL;
			after_slash = 0;
		}

		/* A function that makes an image and is not read here is a layer of no image past a mask's first. */
		if (is_later_mask) {
			error = values_mask_unread_image(parse, &tokens[index], rest);
			if (error == ENOMEM)
				return error;
			if (error == 0) {
				if (image_seen)
					return EINVAL;
				image_seen = 1;
				index += rest;
				continue;
			}
		}

		/* A gradient is an image. */
		is_gradient = css_gradient_image(&tokens[index], rest);
		if (is_gradient) {
			if (image_seen)
				return EINVAL;
			memset(&layer->image, 0, sizeof(layer->image));
			error = css_gradient_parse(parse, tokens + index, rest, &layer->image.gradient);
			if (error != 0)
				return error;
			layer->image.kind = CSS_VALUE_GRADIENT;
			image_seen = 1;
			index += rest;
			continue;
		}

		/* A cross-fade of two images is an image. */
		if (values_cross_fade_function(&tokens[index])) {
			if (image_seen)
				return EINVAL;
			error = values_cross_fade(parse, tokens + index, rest, &layer->image);
			if (error != 0)
				return error;
			image_seen = 1;
			index += rest;
			continue;
		}

		/* An image-set() or -webkit-image-set() is an image: all its candidates. */
		if (values_is_image_set_function(&tokens[index])) {
			if (image_seen)
				return EINVAL;
			error = values_image_set(parse, tokens + index, rest, &layer->image);
			if (error != 0)
				return error;
			image_seen = 1;
			index += rest;
			continue;
		}

		/* An image: url(...) or none. */
		is_url = 0;
		named = css_ident_equal(&tokens[index], "url");
		if (tokens[index].type == CSS_TOKEN_URL)
			is_url = 1;
		if (tokens[index].type == CSS_TOKEN_FUNCTION && named)
			is_url = 1;
		if (is_url) {
			if (image_seen)
				return EINVAL;
			error = values_url(parse, tokens + index, rest, &layer->image);
			if (error != 0)
				return error;
			image_seen = 1;
			index += rest;
			continue;
		}

		/* none is no image. */
		named = css_ident_equal(&tokens[index], "none");
		if (named) {
			if (image_seen)
				return EINVAL;
			layer->image.kind = CSS_VALUE_KEYWORD;
			layer->image.keyword = 0;
			image_seen = 1;
			index += rest;
			continue;
		}

		/* A mask's box: the first is the origin and, unless another follows, the clip as well; no-clip is standard mask only. */
		if (mask && values_keyword(values_mask_shorthand_boxes, &tokens[index], &keyword)) {
			if (is_webkit_mask && keyword == CSS_MASK_NO_CLIP)
				return EINVAL;
			if (!origin_seen && keyword != CSS_MASK_NO_CLIP) {
				origin_seen = 1;
				origin = keyword;
			} else {
				if (clip_seen)
					return EINVAL;
				clip_seen = 1;
				layer->clip.keyword = keyword;
			}
			index += rest;
			continue;
		}

		/* A mask's compositing operator. */
		if (mask && values_keyword(values_mask_composites, &tokens[index], &keyword)) {
			if (composite_seen)
				return EINVAL;
			composite_seen = 1;
			layer->composite.keyword = keyword;
			index += rest;
			continue;
		}

		/* A mask's mode. */
		if (mask && values_keyword(values_mask_modes, &tokens[index], &keyword)) {
			if (mode_seen)
				return EINVAL;
			mode_seen = 1;
			layer->mode.keyword = keyword;
			index += rest;
			continue;
		}

		/* The -webkit-mask shorthand accepts text as a clip box in any layer. */
		if (is_webkit_mask && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "text")) {
			if (clip_seen)
				return EINVAL;
			clip_seen = 1;
			index += rest;
			continue;
		}

		/*
		 * A background's box: the first is the origin and, unless a second
		 * one follows, the clip as well; text is a clip only.
		 */
		named = values_keyword(values_background_clip, &tokens[index], &keyword);
		if (mask)
			named = 0;
		if (named) {
			is_text = css_ident_equal(&tokens[index], "text");
			if (!origin_seen && !is_text) {
				origin_seen = 1;
				origin = keyword;
				named = values_keyword(values_background_origin, &tokens[index], &layer->origin.keyword);
				if (!named)
					return EINVAL;
			} else {
				if (clip_seen)
					return EINVAL;
				clip_seen = 1;
				layer->clip.keyword = keyword;
			}
			index += rest;
			continue;
		}

		/* The attachment controls whether positioning uses the box or the viewport. */
		named = values_keyword(values_attachment, &tokens[index], &keyword);
		if (mask)
			named = 0;
		if (named) {
			if (attachment_seen)
				return EINVAL;
			attachment_seen = 1;
			layer->attachment.keyword = keyword;
			index += rest;
			continue;
		}

		/* A repeat keyword (two repeat keywords must be adjacent, with only whitespace between them). */
		found = values_keyword(values_repeat, &tokens[index], &keyword);
		if (found && repeat_count < 2) {
			if (repeat_count > 0) {
				for (between = repeat_end; between < index; between++) {
					if (tokens[between].type != CSS_TOKEN_WHITESPACE)
						return EINVAL;
				}
			}
			repeats[repeat_count] = &tokens[index];
			repeat_count++;
			index += rest;
			repeat_end = index;
			continue;
		}

		/* A position keyword or a length is a part of the position. */
		found = values_keyword(values_position_keywords, &tokens[index], &keyword);
		if (tokens[index].type == CSS_TOKEN_NUMBER || tokens[index].type == CSS_TOKEN_PERCENTAGE || tokens[index].type == CSS_TOKEN_DIMENSION)
			found = 1;
		if (values_position_function(&tokens[index]))
			found = 1;
		if (found && position_count < VALUES_POSITION_PARTS) {
			/* The parts of the position sit side by side: nothing else comes between them. */
			if (position_count > 0) {
				for (between = position_end; between < index; between++) {
					if (tokens[between].type != CSS_TOKEN_WHITESPACE)
						return EINVAL;
				}
			}
			positions[position_count].tokens = &tokens[index];
			positions[position_count].count = rest;
			position_count++;
			index += rest;
			position_end = index;
			continue;
		}

		/* Anything else must be the color (a mask has none). */
		if (color_seen || mask)
			return EINVAL;
		error = values_color_into(parse, &tokens[index], rest, &layer->color);
		if (error != 0)
			return EINVAL;
		color_seen = 1;
		index += rest;
	}

	/* A slash at the end has no size. */
	if (slash_seen && size_count == 0)
		return EINVAL;

	/* A single box is the clip too; a mask's origin has the names of its clip. */
	if (origin_seen && !clip_seen)
		layer->clip.keyword = origin;
	if (mask)
		layer->origin.keyword = origin;

	/* The repeat, the position and the size from their parts. */
	error = values_repeat_parts(repeats, repeat_count, &layer->repeat);
	if (error != 0)
		return error;
	error = values_position_parts(parse, positions, position_count, 1, &layer->x, &layer->y);
	if (error != 0)
		return error;
	error = values_size_parts(parse, sizes, size_count, &layer->width, &layer->height);
	if (error != 0)
		return error;

	/* A color belongs to the last layer only: the others cannot carry one. */
	if (color_seen && !last)
		return EINVAL;

	/* Succeeded: every value of the layer is made. */
	return 0;
}

/* Measures a component's tokens: one, or a function or a parenthesis with its arguments. */
static size_t
values_function_length(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int depth;

	/* A plain token is one. */
	if (tokens[0].type != CSS_TOKEN_FUNCTION && tokens[0].type != CSS_TOKEN_OPEN_PAREN)
		return 1;

	/* To the parenthesis that closes it (or the end). */
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		if (depth == 0)
			return index + 1U;
	}

	/* An unclosed function runs to the end. */
	return count;
}

/*
 * Reads a timing function (a keyword, steps(), cubic-bezier() or linear()) into the text the style keeps, its computed
 * form: the keyword, "steps(N)" or "steps(N, position)" (step-start and step-end as steps), "cubic-bezier(a, b, c, d)"
 * or "linear(output position%, ...)" with every point's position.  out is emptied and written (NULL: only measured).
 * Returns the number of tokens it used (0: not one, or without memory, which *error then says).
 */
static size_t
values_timing(
	const struct css_token *tokens,
	size_t count,
	struct wb_buffer *out,
	int *error)
{
	double number[4];
	size_t index;
	size_t found;
	size_t end;
	const char *position;
	static const char *const keywords[] = { "ease", "linear", "ease-in", "ease-out", "ease-in-out", "step-start", "step-end" };
	static const char *const forms[] = { "ease", "linear", "ease-in", "ease-out", "ease-in-out", "steps(1, start)", "steps(1)" };
	size_t word;

	*error = 0;
	if (out != NULL)
		wb_buffer_clear(out);
	if (count == 0)
		return 0;
	if (tokens[0].type == CSS_TOKEN_IDENT) {
		for (word = 0; word < sizeof(keywords) / sizeof(keywords[0]); word++) {
			if (!css_ident_equal(&tokens[0], keywords[word]))
				continue;
			if (out != NULL)
				*error = wb_buffer_append_string(out, forms[word]);
			return *error == 0 ? 1U : 0U;
		}
		return 0;
	}
	if (tokens[0].type != CSS_TOKEN_FUNCTION)
		return 0;
	if (css_ident_equal(&tokens[0], "linear"))
		return values_linear(tokens, count, out, error);
	end = 1;
	while (end < count && tokens[end].type != CSS_TOKEN_CLOSE_PAREN)
		end++;
	if (end >= count)
		return 0;
	found = 0;
	position = "";
	for (index = 1; index < end; index++) {
		if (tokens[index].type == CSS_TOKEN_NUMBER && found < 4)
			number[found++] = tokens[index].number;
		else if (tokens[index].type == CSS_TOKEN_IDENT) {
			if (css_ident_equal(&tokens[index], "start"))
				position = ", start";
			else if (css_ident_equal(&tokens[index], "jump-start"))
				position = ", jump-start";
			else if (css_ident_equal(&tokens[index], "jump-none"))
				position = ", jump-none";
			else if (css_ident_equal(&tokens[index], "jump-both"))
				position = ", jump-both";
			else if (css_ident_equal(&tokens[index], "end") || css_ident_equal(&tokens[index], "jump-end"))
				position = "";
			else
				return 0;
		}
	}
	if (css_ident_equal(&tokens[0], "steps") && found == 1 && number[0] >= (strcmp(position, ", jump-none") == 0 ? 2 : 1)) {
		if (out != NULL)
			*error = wb_buffer_printf(out, "steps(%d%s)", (int)number[0], position);
		return *error == 0 ? end + 1U : 0U;
	}
	if (css_ident_equal(&tokens[0], "cubic-bezier") && found == 4 && number[0] >= 0 && number[0] <= 1 && number[2] >= 0 && number[2] <= 1) {
		if (out != NULL)
			*error = wb_buffer_printf(out, "cubic-bezier(%g, %g, %g, %g)", number[0], number[1], number[2], number[3]);
		return *error == 0 ? end + 1U : 0U;
	}
	return 0;
}

/*
 * Reads linear(): points separated by commas, each an output number and up to two positions in percent before or after
 * it (either may be a calculation), at least two points.  Two positions make two points of the same output.
 */
static size_t
values_linear(
	const struct css_token *tokens,
	size_t count,
	struct wb_buffer *out,
	int *error)
{
	struct wb_vector points;
	const struct values_linear_point *point;
	size_t length;
	size_t index;
	size_t at;
	size_t end;
	int failed;

	*error = 0;
	length = values_function_length(tokens, count);
	if (length < 2U || tokens[length - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;

	/* The points, one comma between each two. */
	wb_vector_init(&points, sizeof(struct values_linear_point));
	end = length - 1U;
	index = 1;
	for (;;) {
		failed = values_linear_point(tokens, end, &index, &points);
		if (failed != 0 || index >= end)
			break;
		index++;
	}

	/* Each point's place, then the text. */
	if (failed == 0 && points.count < 2U)
		failed = EINVAL;
	if (failed == 0) {
		values_linear_place(wb_vector_at(&points, 0), points.count);
		if (out != NULL)
			failed = wb_buffer_append_string(out, "linear(");
		for (at = 0; out != NULL && failed == 0 && at < points.count; at++) {
			point = wb_vector_at(&points, at);
			failed = wb_buffer_printf(out, "%s%g %g%%", at == 0 ? "" : ", ", point->output, point->position);
		}
		if (out != NULL && failed == 0)
			failed = wb_buffer_append_byte(out, ')');
	}
	wb_vector_release(&points);
	if (failed == ENOMEM)
		*error = ENOMEM;
	return failed == 0 ? length : 0U;
}

/* Reads one point of linear() up to a comma or the end, moving index there; EINVAL when it is no point, or ENOMEM. */
static int
values_linear_point(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct wb_vector *points)
{
	struct values_linear_point point;
	struct values_fixed fixed;
	double position[2];
	double output;
	size_t used;
	size_t at;
	int numbers;
	int before;
	int after;
	int error;

	numbers = 0;
	before = 0;
	after = 0;
	output = 0.0;
	for (at = *index; at < count && tokens[at].type != CSS_TOKEN_COMMA; at += used) {
		used = 1;
		if (tokens[at].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[at].type == CSS_TOKEN_NUMBER) {
			fixed.type = VALUES_FIXED_NUMBER;
			fixed.value = tokens[at].number;
		} else if (tokens[at].type == CSS_TOKEN_PERCENTAGE) {
			fixed.type = VALUES_FIXED_PERCENT;
			fixed.value = tokens[at].number;
		} else {
			if (tokens[at].type != CSS_TOKEN_FUNCTION)
				return EINVAL;
			used = values_function_length(tokens + at, count - at);
			if (values_fixed_calc(tokens + at, used, &fixed) != 0)
				return EINVAL;
		}

		/* The number once, and at most two positions, all on one side of it. */
		if (fixed.type == VALUES_FIXED_NUMBER) {
			if (numbers != 0)
				return EINVAL;
			numbers = 1;
			output = fixed.value;
		} else {
			if (fixed.type != VALUES_FIXED_PERCENT || before + after == 2 || (numbers != 0 && before != 0))
				return EINVAL;
			position[before + after] = fixed.value;
			if (numbers != 0)
				after++;
			else
				before++;
		}
	}
	*index = at;
	if (numbers == 0)
		return EINVAL;

	/* One point, or two of the same output at two positions. */
	point.output = output;
	point.positioned = before + after != 0;
	point.position = point.positioned ? position[0] : 0.0;
	error = wb_vector_push(points, &point);
	if (error == 0 && before + after == 2) {
		point.position = position[1];
		error = wb_vector_push(points, &point);
	}
	return error;
}

/*
 * Gives every point of linear() a position, in this order: the first 0% and the last 100% when not written, each written
 * one raised to the largest before it, and those still without spread evenly between their neighbours.
 */
static void
values_linear_place(
	struct values_linear_point *points,
	size_t count)
{
	double largest;
	double step;
	size_t index;
	size_t next;
	size_t between;

	if (!points[0].positioned) {
		points[0].positioned = 1;
		points[0].position = 0.0;
	}
	if (!points[count - 1U].positioned) {
		points[count - 1U].positioned = 1;
		points[count - 1U].position = 100.0;
	}
	largest = points[0].position;
	for (index = 1; index < count; index++) {
		if (!points[index].positioned)
			continue;
		if (points[index].position < largest)
			points[index].position = largest;
		largest = points[index].position;
	}
	for (index = 1; index < count; index = next + 1U) {
		next = index;
		while (!points[next].positioned)
			next++;
		step = (points[next].position - points[index - 1U].position) / (double)(next - index + 1U);
		for (between = index; between < next; between++) {
			points[between].position = points[index - 1U].position + step * (double)(between - index + 1U);
			points[between].positioned = 1;
		}
	}
}

/* Reads an easing as a script writes it into its computed text; EINVAL when it is none, or ENOMEM. */
int
css_timing_canonical(
	const uint16_t *units,
	size_t length,
	struct wb_buffer *out)
{
	struct wb_arena arena;
	struct css_token *tokens;
	size_t count;
	size_t first;
	size_t used;
	int error;

	/* The text's tokens, without the end-of-file token and the whitespace round them. */
	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &count);
	if (error != 0) {
		wb_arena_release(&arena);
		return error == ENOMEM ? ENOMEM : EINVAL;
	}
	if (count > 0)
		count--;
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	while (count > first && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* The whole of them one timing function. */
	used = values_timing(tokens + first, count - first, out, &error);
	if (error == 0 && (used == 0 || used != count - first))
		error = EINVAL;
	wb_arena_release(&arena);
	return error;
}

/* Reads one time token (seconds or milliseconds, or a bare zero) into seconds, and tells whether it is one. */
static int
values_time_token(
	const struct css_token *token,
	float *seconds)
{
	if (token->type == CSS_TOKEN_DIMENSION && css_units_equal_ascii(token->text, token->length, "s")) {
		*seconds = (float)token->number;
		return 1;
	}
	if (token->type == CSS_TOKEN_DIMENSION && css_units_equal_ascii(token->text, token->length, "ms")) {
		*seconds = (float)(token->number / 1000.0);
		return 1;
	}
	return 0;
}

/*
 * Reads a time at the start of the tokens into seconds: one time token, or a
 * calc(), min(), max() or clamp() of times.  Returns how many tokens it took
 * (0 when they do not start with a time).
 */
static size_t
values_time(
	const struct css_token *tokens,
	size_t count,
	float *seconds)
{
	struct values_fixed fixed;
	size_t used;

	/* One token. */
	if (count == 0)
		return 0;
	if (tokens[0].type != CSS_TOKEN_FUNCTION)
		return values_time_token(&tokens[0], seconds) ? 1U : 0U;

	/* A calculation, whose result is a time. */
	used = values_function_length(tokens, count);
	if (used < 2U || tokens[used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;
	if (values_fixed_calc(tokens, used, &fixed) != 0 || fixed.type != VALUES_FIXED_TIME)
		return 0;
	*seconds = fixed.value;
	return used;
}

/* Reads one value of animation-name, -duration, -delay, -play-state or mix-blend-mode. */
static int
values_animation_single(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	float seconds;
	size_t index;

	if (count != 1 && property != CSS_PROP_ANIMATION_TIMING_FUNCTION &&
	    property != CSS_PROP_ANIMATION_DURATION && property != CSS_PROP_ANIMATION_DELAY)
		return EINVAL;
	if (property == CSS_PROP_ANIMATION_NAME) {
		if (tokens[0].type != CSS_TOKEN_IDENT && tokens[0].type != CSS_TOKEN_STRING)
			return EINVAL;
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		if (tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none"))
			return 0;
		value->keyword = 2;
		value->ident = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		return value->ident == NULL ? ENOMEM : 0;
	}
	if (property == CSS_PROP_ANIMATION_DURATION || property == CSS_PROP_ANIMATION_DELAY) {
		/* A duration of auto is no time, as an animation runs along the document's time. */
		if (property == CSS_PROP_ANIMATION_DURATION && count == 1 && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "auto")) {
			value->kind = CSS_VALUE_NUMBER;
			value->number = 0.0f;
			return 0;
		}
		if (values_time(tokens, count, &seconds) != count)
			return EINVAL;
		value->keyword = 1;
		/* A calculated duration below zero is zero; a written one is wrong. */
		if (property == CSS_PROP_ANIMATION_DURATION && seconds < 0 && count == 1)
			return EINVAL;
		if (property == CSS_PROP_ANIMATION_DURATION && seconds < 0)
			seconds = 0.0f;
		value->kind = CSS_VALUE_NUMBER;
		value->number = seconds;
		return 0;
	}
	if (property == CSS_PROP_ANIMATION_PLAY_STATE) {
		value->kind = CSS_VALUE_KEYWORD;
		if (css_ident_equal(&tokens[0], "running"))
			value->keyword = 0;
		else if (css_ident_equal(&tokens[0], "paused"))
			value->keyword = 1;
		else
			return EINVAL;
		return 0;
	}

	if (property == CSS_PROP_ANIMATION_TIMING_FUNCTION) {
		struct wb_buffer text;
		size_t used;
		int error;

		wb_buffer_init(&text);
		used = values_timing(tokens, count, &text, &error);
		if (error == 0 && used != count)
			error = EINVAL;
		if (error == 0) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 2;
			value->ident = css_atom_from_ascii(parse->heap, (const char *)text.data);
			if (value->ident == NULL)
				error = ENOMEM;
		}
		wb_buffer_release(&text);
		return error;
	}

	/* animation-iteration-count: a number of times (not negative), or infinite (kept as -1). */
	if (property == CSS_PROP_ANIMATION_ITERATION_COUNT) {
		value->kind = CSS_VALUE_NUMBER;
		if (tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "infinite")) {
			value->number = -1.0f;
			return 0;
		}
		if (tokens[0].type != CSS_TOKEN_NUMBER || tokens[0].number < 0)
			return EINVAL;
		value->number = (float)tokens[0].number;
		return 0;
	}

	/* animation-direction and isolation: a keyword of the property. */
	if (property == CSS_PROP_ANIMATION_DIRECTION) {
		value->kind = CSS_VALUE_KEYWORD;
		if (tokens[0].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "normal"))
			value->keyword = 0;
		else if (css_ident_equal(&tokens[0], "reverse"))
			value->keyword = 1;
		else if (css_ident_equal(&tokens[0], "alternate"))
			value->keyword = 2;
		else if (css_ident_equal(&tokens[0], "alternate-reverse"))
			value->keyword = 3;
		else
			return EINVAL;
		return 0;
	}
	if (property == CSS_PROP_ISOLATION) {
		value->kind = CSS_VALUE_KEYWORD;
		if (tokens[0].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "auto"))
			value->keyword = 0;
		else if (css_ident_equal(&tokens[0], "isolate"))
			value->keyword = 1;
		else
			return EINVAL;
		return 0;
	}

	/* mix-blend-mode: a blend keyword (0 normal, 1 plus-lighter, 2 and up the others). */
	if (tokens[0].type != CSS_TOKEN_IDENT)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	if (css_ident_equal(&tokens[0], "normal")) {
		value->keyword = 0;
		return 0;
	}
	if (css_ident_equal(&tokens[0], "plus-lighter")) {
		value->keyword = 1;
		return 0;
	}
	for (index = 0; css_blend_names[index] != NULL; index++) {
		if (css_ident_equal(&tokens[0], css_blend_names[index])) {
			value->keyword = 2 + (int)index;
			return 0;
		}
	}
	return EINVAL;
}

/*
 * Reads an animation longhand that lists a value for each animation, separated by commas.  A list of more than one
 * entry is a list value with an entry for each animation (the entries past the animations a style keeps are only
 * checked).
 */
static int
values_animation_list(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_value scratch;
	struct css_value_layers *list;
	struct css_value *into;
	size_t start;
	size_t end;
	size_t first;
	size_t last;
	size_t entries;
	size_t entry;
	int kind;
	int error;

	/* How many entries the list has. */
	entries = 1;
	start = 0;
	for (;;) {
		end = start + values_split_at(tokens + start, count - start, CSS_TOKEN_COMMA, 0);
		if (end >= count)
			break;
		entries++;
		start = end + 1U;
	}

	/* The list of the entries a style keeps. */
	list = NULL;
	if (entries > 1) {
		if (entries > CSS_ANIMATIONS)
			error = values_layers_value(parse, CSS_ANIMATIONS, &list, value);
		else
			error = values_layers_value(parse, entries, &list, value);
		if (error != 0)
			return error;
		list->count = entries > CSS_ANIMATIONS ? CSS_ANIMATIONS : entries;
	}
	entry = 0;
	start = 0;
	for (;;) {
		/* One item, without the whitespace around it; an empty one or a CSS-wide keyword is not a value. */
		end = start + values_split_at(tokens + start, count - start, CSS_TOKEN_COMMA, 0);
		first = start;
		last = end;
		while (first < last && tokens[first].type == CSS_TOKEN_WHITESPACE)
			first++;
		while (last > first && tokens[last - 1U].type == CSS_TOKEN_WHITESPACE)
			last--;
		if (first == last)
			return EINVAL;
		if (last - first == 1U && values_keyword(values_wide, &tokens[first], &kind))
			return EINVAL;
		into = &scratch;
		if (list == NULL)
			into = value;
		else if (entry < list->count)
			into = &list->items[entry];
		memset(into, 0, sizeof(*into));
		error = values_animation_single(parse, property, tokens + first, last - first, into);
		if (error != 0)
			return error;
		entry++;
		if (end >= count)
			return 0;
		start = end + 1U;
	}
}

/* The blend modes besides normal and plus-lighter; a style's mix_blend_mode is 2 plus the index. */
const char *const css_blend_names[] = {
	"multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light", "soft-light",
	"difference", "exclusion", "hue", "saturation", "color", "luminosity", NULL
};

/*
 * Parses the animation shorthand: animations separated by commas.  One animation gives each longhand its value; more
 * give each a list with an entry for each animation (the animation-fill-mode as the text of its items joined by ", ").
 */
static int
values_animation(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	static const int properties[7] = {
		CSS_PROP_ANIMATION_NAME, CSS_PROP_ANIMATION_TIMING_FUNCTION, CSS_PROP_ANIMATION_DURATION,
		CSS_PROP_ANIMATION_DELAY, CSS_PROP_ANIMATION_PLAY_STATE, CSS_PROP_ANIMATION_DIRECTION,
		CSS_PROP_ANIMATION_ITERATION_COUNT
	};
	struct css_declaration scratch[VALUES_EXPANSION_MAX];
	struct css_value_layers *lists[7];
	struct css_value listed[7];
	struct css_value value;
	struct wb_units joined;
	uint16_t units[16];
	const char *fill;
	const char *text;
	size_t start;
	size_t end;
	size_t used;
	size_t entries;
	size_t entry;
	size_t kept;
	size_t part;
	size_t at;
	size_t length;
	int error;

	/* How many animations there are. */
	entries = 1;
	start = 0;
	for (;;) {
		end = start + values_split_at(tokens + start, count - start, CSS_TOKEN_COMMA, 0);
		if (end >= count)
			break;
		entries++;
		start = end + 1U;
	}

	/* One animation: each longhand has its value. */
	if (entries == 1) {
		error = values_animation_one(parse, tokens, end, out, made, NULL);
		if (error == 0)
			values_animation_timeline(out, made);
		return error;
	}

	/* A list for each longhand, with room for the animations a style keeps. */
	kept = entries > CSS_ANIMATIONS ? CSS_ANIMATIONS : entries;
	for (part = 0; part < 7U; part++) {
		error = values_layers_value(parse, kept, &lists[part], &listed[part]);
		if (error != 0)
			return error;
		lists[part]->count = kept;
	}
	wb_units_init(&joined);
	error = 0;
	entry = 0;
	start = 0;
	for (;;) {
		/* One animation: its longhands' values go into the entry of each list. */
		end = start + values_split_at(tokens + start, count - start, CSS_TOKEN_COMMA, 0);
		used = 0;
		fill = NULL;
		error = values_animation_one(parse, tokens + start, end - start, scratch, &used, &fill);
		if (error != 0)
			break;
		if (entry < kept) {
			for (at = 0; at < used; at++) {
				for (part = 0; part < 7U; part++) {
					if (scratch[at].property == properties[part])
						lists[part]->items[entry] = scratch[at].value;
				}
			}
			length = 0;
			if (entry != 0) {
				units[length++] = ',';
				units[length++] = ' ';
			}
			text = fill != NULL ? fill : "none";
			for (at = 0; text[at] != '\0'; at++)
				units[length++] = (uint16_t)(unsigned char)text[at];
			error = wb_units_append(&joined, units, length);
			if (error != 0)
				break;
		}
		entry++;
		if (end >= count)
			break;
		start = end + 1U;
	}

	/* The lists, and the fill modes as their text (one for each animation, none where it has no fill mode). */
	if (error == 0) {
		for (part = 0; part < 7U; part++)
			values_add(out, made, properties[part], &listed[part]);
		memset(&value, 0, sizeof(value));
		value.kind = CSS_VALUE_KEYWORD;
		value.keyword = 2;
		value.ident = css_atom_from_units(parse->heap, joined.data, joined.length);
		if (value.ident == NULL)
			error = ENOMEM;
		if (error == 0)
			values_add(out, made, CSS_PROP_ANIMATION_FILL_MODE, &value);
		if (error == 0)
			values_animation_timeline(out, made);
	}
	wb_units_release(&joined);
	return error;
}

/* Tells whether a property number is one of the scroll timelines' (a longhand's or a shorthand's). */
static int
values_timeline_property(
	int property)
{
	/* The longhands stand together, and so do the shorthands. */
	return (property >= CSS_PROP_ANIMATION_TIMELINE && property <= CSS_PROP_TIMELINE_SCOPE) ||
	    (property >= SHORT_ANIMATION_RANGE && property <= SHORT_VIEW_TIMELINE);
}

/*
 * The animation shorthand also gives animation-timeline and the range their
 * initial values (it cannot write others).
 */
static void
values_animation_timeline(
	struct css_declaration *out,
	size_t *made)
{
	struct css_value value;

	/* Only while the scroll timelines are known. */
	if (!css_timelines_enabled())
		return;

	/* A list of none is the initial value. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_TIMELINE;
	values_add(out, made, CSS_PROP_ANIMATION_TIMELINE, &value);
	values_add(out, made, CSS_PROP_ANIMATION_RANGE_START, &value);
	values_add(out, made, CSS_PROP_ANIMATION_RANGE_END, &value);
}

/* Parses a shorthand of the scroll timelines into its longhands' declarations. */
static int
values_timeline_shorthand(
	struct css_parse *parse,
	int shorthand,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value values[CSS_TIMELINE_SHORT_MOST];
	int properties[CSS_TIMELINE_SHORT_MOST];
	size_t parsed;
	size_t at;
	int error;

	/* The longhands' lists. */
	parsed = 0;
	error = css_timeline_shorthand_parse(parse, shorthand, tokens, count, properties, values, &parsed);
	if (error != 0)
		return error;
	for (at = 0; at < parsed; at++)
		values_add(out, made, properties[at], &values[at]);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/*
 * Parses one animation of the animation shorthand: a duration, then a delay, a timing function, an iteration count, a
 * direction, a fill mode, a play state and a name in any order (the composition is not kept).  A keyword goes to the first
 * of those longhands it is a value of that has none yet, and to the name only after them (so none is the fill mode before
 * it is the name).  Every longhand it makes is reset first; the fill mode's text comes back through fill_text when it is
 * wanted.
 */
static int
values_animation_one(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made,
	const char **fill_text)
{
	struct css_value value;
	float seconds;
	size_t index;
	int times;
	int have_name;
	int have_state;
	int written;
	float duration;
	float delay;
	int state;
	int error;
	struct wb_buffer timing;
	size_t timing_at;
	size_t used;
	int have_timing;
	int have_iterations;
	int have_direction;
	int have_fill;
	float iterations;
	int direction;
	const char *fill;
	int any;

	fill = NULL;
	any = 0;
	have_timing = 0;
	timing_at = 0;
	have_iterations = 0;
	have_direction = 0;
	have_fill = 0;
	iterations = 1.0f;
	direction = 0;
	times = 0;
	have_name = 0;
	have_state = 0;
	duration = 0.0f;
	written = 0;
	delay = 0.0f;
	state = 0;
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		any = 1;
		if (tokens[index].type == CSS_TOKEN_COMMA)
			return EINVAL;

		/* The first time can be auto, which is no time; after one, auto is a name. */
		if (times == 0 && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "auto")) {
			times = 1;
			continue;
		}
		used = values_time(tokens + index, count - index, &seconds);
		if (used != 0) {
			if (times == 0) {
				duration = seconds;
				written = 1;
			}
			else if (times == 1)
				delay = seconds;
			else
				return EINVAL;
			times++;
			index += used - 1U;
			continue;
		}
		used = values_timing(tokens + index, count - index, NULL, &error);
		if (error != 0)
			return error;
		if (used != 0 && !have_timing) {
			have_timing = 1;
			timing_at = index;
			index += used - 1U;
			continue;
		}
		if (used != 0 && tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (tokens[index].type == CSS_TOKEN_NUMBER && tokens[index].number >= 0) {
			if (have_iterations)
				return EINVAL;
			iterations = (float)tokens[index].number;
			have_iterations = 1;
			continue;
		}
		/* A string names a @keyframes rule; any other non-identifier token is invalid. */
		if (tokens[index].type == CSS_TOKEN_STRING) {
			if (have_name)
				return EINVAL;
			have_name = 2;
			error = values_animation_single(parse, CSS_PROP_ANIMATION_NAME, &tokens[index], 1, &value);
			if (error != 0)
				return error;
			values_add(out, made, CSS_PROP_ANIMATION_NAME, &value);
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (!have_iterations && css_ident_equal(&tokens[index], "infinite")) {
			iterations = -1.0f;
			have_iterations = 1;
			continue;
		}
		if (!have_direction && (css_ident_equal(&tokens[index], "normal") ||
		    css_ident_equal(&tokens[index], "reverse") || css_ident_equal(&tokens[index], "alternate") ||
		    css_ident_equal(&tokens[index], "alternate-reverse"))) {
			direction = css_ident_equal(&tokens[index], "reverse") ? 1 : css_ident_equal(&tokens[index], "alternate") ? 2 :
			    css_ident_equal(&tokens[index], "alternate-reverse") ? 3 : 0;
			have_direction = 1;
			continue;
		}
		if (!have_fill && (css_ident_equal(&tokens[index], "none") ||
		    css_ident_equal(&tokens[index], "forwards") || css_ident_equal(&tokens[index], "backwards") ||
		    css_ident_equal(&tokens[index], "both"))) {
			fill = css_ident_equal(&tokens[index], "forwards") ? "forwards" : css_ident_equal(&tokens[index], "both") ? "both" :
			    css_ident_equal(&tokens[index], "backwards") ? "backwards" : NULL;
			have_fill = 1;
			continue;
		}
		if (!have_state && (css_ident_equal(&tokens[index], "paused") ||
		    css_ident_equal(&tokens[index], "running"))) {
			state = css_ident_equal(&tokens[index], "paused");
			have_state = 1;
			continue;
		}

		/* An identifier no longhand above can still take is the name (a second timing keyword too); none is no name. */
		if (have_name)
			return EINVAL;
		if (css_ident_equal(&tokens[index], "none")) {
			have_name = 1;
			continue;
		}
		have_name = 2;
		error = values_animation_single(parse, CSS_PROP_ANIMATION_NAME, &tokens[index], 1, &value);
		if (error != 0)
			return error;
		values_add(out, made, CSS_PROP_ANIMATION_NAME, &value);
	}
	if (!any)
		return EINVAL;
	if (have_name != 2) {
		memset(&value, 0, sizeof(value));
		value.kind = CSS_VALUE_KEYWORD;
		values_add(out, made, CSS_PROP_ANIMATION_NAME, &value);
	}
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	if (have_timing) {
		/* The timing function read again, now for its text. */
		wb_buffer_init(&timing);
		(void)values_timing(tokens + timing_at, count - timing_at, &timing, &error);
		if (error == 0) {
			value.keyword = 2;
			value.ident = css_atom_from_ascii(parse->heap, (const char *)timing.data);
			if (value.ident == NULL)
				error = ENOMEM;
		}
		wb_buffer_release(&timing);
		if (error != 0)
			return error;
	}
	values_add(out, made, CSS_PROP_ANIMATION_TIMING_FUNCTION, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	if (fill != NULL) {
		value.keyword = 2;
		value.ident = css_atom_from_ascii(parse->heap, fill);
		if (value.ident == NULL)
			return ENOMEM;
	}
	if (fill_text != NULL)
		*fill_text = fill;
	values_add(out, made, CSS_PROP_ANIMATION_FILL_MODE, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_NUMBER;
	value.number = duration;
	value.keyword = written;
	values_add(out, made, CSS_PROP_ANIMATION_DURATION, &value);
	value.keyword = 0;
	value.number = delay;
	values_add(out, made, CSS_PROP_ANIMATION_DELAY, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = have_state ? state : 0;
	values_add(out, made, CSS_PROP_ANIMATION_PLAY_STATE, &value);
	value.keyword = direction;
	values_add(out, made, CSS_PROP_ANIMATION_DIRECTION, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_NUMBER;
	value.number = iterations;
	values_add(out, made, CSS_PROP_ANIMATION_ITERATION_COUNT, &value);
	return 0;
}

/*
 * Copies an identifier as ASCII text in lower case, as its computed value has it; a custom one (starting with --) and, for
 * a property name, the name of no property keep their case.
 */
static void
values_ident_text(
	const struct css_token *token,
	int property_name,
	char *text,
	size_t size)
{
	size_t used;
	int lower;

	lower = !(token->length >= 2 && token->text[0] == '-' && token->text[1] == '-') &&
	    (!property_name || css_property_lookup(token) >= 0 || css_ident_equal(token, "all") || css_ident_equal(token, "none"));
	for (used = 0; used < token->length && used + 1U < size; used++) {
		text[used] = (char)token->text[used];
		if (lower && text[used] >= 'A' && text[used] <= 'Z')
			text[used] = (char)(text[used] - 'A' + 'a');
	}
	text[used] = '\0';
}

/* Whether an identifier is one of the words (a NULL-ended list). */
static int
values_word_in(
	const struct css_token *token,
	const char *const *words)
{
	size_t word;

	if (token->type != CSS_TOKEN_IDENT)
		return 0;
	for (word = 0; words[word] != NULL; word++) {
		if (css_ident_equal(token, words[word]))
			return 1;
	}
	return 0;
}

/*
 * Parses transition-property, -duration, -delay, -timing-function, -behavior and animation-fill-mode and -composition:
 * comma-separated lists of one item each, kept as one atom with the items joined by ", " (times in seconds, timing functions
 * in the form animation-timing-function has).
 */
static int
values_effect_list(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	static const char *const behaviors[] = { "normal", "allow-discrete", NULL };
	static const char *const fills[] = { "none", "forwards", "backwards", "both", NULL };
	static const char *const compositions[] = { "replace", "add", "accumulate", NULL };
	struct wb_units joined;
	struct wb_buffer timing;
	char text[96];
	size_t index;
	size_t start;
	size_t end;
	size_t items;
	size_t depth;
	float seconds;
	int error;
	int failed;

	wb_units_init(&joined);
	wb_buffer_init(&timing);
	error = 0;
	items = 0;
	index = 0;
	while (error == 0 && index <= count) {
		/* One item: the tokens up to the next comma, without the whitespace around them. */
		start = index;
		depth = 0;
		while (index < count && (depth > 0 || tokens[index].type != CSS_TOKEN_COMMA)) {
			if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
				depth--;
			index++;
		}
		end = index;
		while (start < end && tokens[start].type == CSS_TOKEN_WHITESPACE)
			start++;
		while (end > start && tokens[end - 1].type == CSS_TOKEN_WHITESPACE)
			end--;
		index++;
		if (end == start) {
			error = EINVAL;
			break;
		}
		text[0] = '\0';
		if (property == CSS_PROP_TRANSITION_PROPERTY) {
			if (end - start != 1 || tokens[start].type != CSS_TOKEN_IDENT)
				error = EINVAL;
			else if (css_ident_equal(&tokens[start], "inherit") || css_ident_equal(&tokens[start], "initial") ||
			    css_ident_equal(&tokens[start], "unset") || css_ident_equal(&tokens[start], "default") ||
			    (css_ident_equal(&tokens[start], "none") && (items != 0 || index <= count)))
				error = EINVAL;
			else
				values_ident_text(&tokens[start], 1, text, sizeof(text));
		} else if (property == CSS_PROP_TRANSITION_DURATION || property == CSS_PROP_TRANSITION_DELAY) {
			if (values_time(tokens + start, end - start, &seconds) != end - start ||
			    (property == CSS_PROP_TRANSITION_DURATION && seconds < 0 && end - start == 1))
				error = EINVAL;
			else if (property == CSS_PROP_TRANSITION_DURATION && seconds < 0)
				snprintf(text, sizeof(text), "0s");
			else
				snprintf(text, sizeof(text), "%gs", (double)seconds);
		} else if (property == CSS_PROP_TRANSITION_TIMING_FUNCTION) {
			if (values_timing(tokens + start, end - start, &timing, &failed) != end - start)
				error = failed != 0 ? failed : EINVAL;
		} else {
			const char *const *words = property == CSS_PROP_TRANSITION_BEHAVIOR ? behaviors :
			    property == CSS_PROP_ANIMATION_FILL_MODE ? fills : compositions;

			if (end - start != 1 || !values_word_in(&tokens[start], words))
				error = EINVAL;
			else
				values_ident_text(&tokens[start], 0, text, sizeof(text));
		}
		if (error != 0)
			break;
		if (items != 0)
			error = values_ascii_append(", ", &joined);
		if (error == 0)
			error = values_ascii_append(property == CSS_PROP_TRANSITION_TIMING_FUNCTION ? (const char *)timing.data : text, &joined);
		items++;
	}
	if (error == 0) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 2;
		value->ident = css_atom_from_units(parse->heap, joined.data, joined.length);
		if (value->ident == NULL)
			error = ENOMEM;
	}
	wb_units_release(&joined);
	wb_buffer_release(&timing);
	return error;
}

/*
 * Parses the transition shorthand: comma-separated transitions, each a property, a duration and then a delay, a timing
 * function and a behavior in any order (none only as the one transition).  Each longhand gets the list of its items joined by
 * ", " in the form values_effect_list gives it, the items left out at their initial values.
 */
static int
values_transition(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	static const int properties[5] = {
		CSS_PROP_TRANSITION_PROPERTY, CSS_PROP_TRANSITION_DURATION, CSS_PROP_TRANSITION_DELAY,
		CSS_PROP_TRANSITION_TIMING_FUNCTION, CSS_PROP_TRANSITION_BEHAVIOR
	};
	struct wb_units joined[5];
	struct css_value value;
	struct wb_buffer timing;
	char text[5][96];
	size_t index;
	size_t end;
	size_t used;
	size_t timing_at;
	size_t items;
	size_t part;
	size_t depth;
	float seconds;
	int have[5];
	int none;
	int error;

	for (part = 0; part < 5; part++)
		wb_units_init(&joined[part]);
	wb_buffer_init(&timing);
	error = 0;
	items = 0;
	index = 0;
	while (error == 0 && index <= count) {
		/* One transition: the tokens up to the next comma outside parentheses. */
		end = index;
		depth = 0;
		while (end < count && (depth > 0 || tokens[end].type != CSS_TOKEN_COMMA)) {
			if (tokens[end].type == CSS_TOKEN_FUNCTION || tokens[end].type == CSS_TOKEN_OPEN_PAREN)
				depth++;
			else if (tokens[end].type == CSS_TOKEN_CLOSE_PAREN && depth > 0)
				depth--;
			end++;
		}

		/* Its parts, each at most once; the ones left out are initial. */
		snprintf(text[0], sizeof(text[0]), "all");
		snprintf(text[1], sizeof(text[1]), "0s");
		snprintf(text[2], sizeof(text[2]), "0s");
		timing_at = 0;
		snprintf(text[4], sizeof(text[4]), "normal");
		memset(have, 0, sizeof(have));
		none = 0;
		for (; index < end && error == 0; index++) {
			if (tokens[index].type == CSS_TOKEN_WHITESPACE)
				continue;
			/* A time is the duration while it can be one (it is not negative), then the delay. */
			used = values_time(tokens + index, end - index, &seconds);
			if (used != 0) {
				part = !have[1] && seconds >= 0 ? 1U : 2U;
				if (have[part]) {
					error = EINVAL;
					break;
				}
				have[part] = 1;
				snprintf(text[part], sizeof(text[part]), "%gs", (double)seconds);
				index += used - 1U;
				continue;
			}
			used = values_timing(tokens + index, end - index, NULL, &error);
			if (error != 0)
				break;
			if (used != 0) {
				if (have[3])
					error = EINVAL;
				have[3] = 1;
				timing_at = index;
				index += used - 1U;
				continue;
			}
			if (tokens[index].type != CSS_TOKEN_IDENT) {
				error = EINVAL;
				break;
			}
			part = css_ident_equal(&tokens[index], "normal") || css_ident_equal(&tokens[index], "allow-discrete") ? 4U : 0U;
			if (have[part] || (part == 0 && (css_ident_equal(&tokens[index], "inherit") || css_ident_equal(&tokens[index], "initial") ||
			    css_ident_equal(&tokens[index], "unset") || css_ident_equal(&tokens[index], "default")))) {
				error = EINVAL;
				break;
			}
			have[part] = 1;
			if (part == 0)
				none = css_ident_equal(&tokens[index], "none");
			values_ident_text(&tokens[index], part == 0, text[part], sizeof(text[part]));
		}
		if (error != 0)
			break;

		/* An empty transition is not one, and none stands only alone. */
		if (!have[0] && !have[1] && !have[2] && !have[3] && !have[4]) {
			error = EINVAL;
			break;
		}
		if (have[0] && none && (items != 0 || end < count)) {
			error = EINVAL;
			break;
		}

		/* The timing function's text: the one found, or ease. */
		if (have[3]) {
			(void)values_timing(tokens + timing_at, end - timing_at, &timing, &error);
		} else {
			wb_buffer_clear(&timing);
			error = wb_buffer_append_string(&timing, "ease");
		}

		/* Each part onto its list. */
		for (part = 0; part < 5 && error == 0; part++) {
			if (items != 0)
				error = values_ascii_append(", ", &joined[part]);
			if (error == 0)
				error = values_ascii_append(part == 3 ? (const char *)timing.data : text[part], &joined[part]);
		}
		items++;
		index = end + 1U;
	}

	/* The five longhands. */
	for (part = 0; part < 5 && error == 0; part++) {
		memset(&value, 0, sizeof(value));
		value.kind = CSS_VALUE_KEYWORD;
		value.keyword = 2;
		value.ident = css_atom_from_units(parse->heap, joined[part].data, joined[part].length);
		if (value.ident == NULL)
			error = ENOMEM;
		else
			values_add(out, made, properties[part], &value);
	}
	for (part = 0; part < 5; part++)
		wb_units_release(&joined[part]);
	wb_buffer_release(&timing);
	return error;
}

/*
 * Parses stroke-dasharray: none, or a list of non-negative lengths,
 * percentages or bare pixel numbers separated by white space or single
 * commas.  A leading, trailing or doubled comma, or any negative item,
 * is rejected.
 */
static int
values_stroke_dasharray(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_value items[64];
	struct css_value entry;
	struct css_value_layers *layers;
	size_t item_count;
	size_t index;
	size_t used;
	int error;

	/* none clears the dash pattern. */
	if (count == 1U && css_ident_equal(&tokens[0], "none")) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		return 0;
	}

	/* Reads the dash lengths, separated by spaces or at most one comma. */
	item_count = 0;
	index = 0;
	while (index < count) {
		/* A leading or doubled comma is invalid. */
		if (tokens[index].type == CSS_TOKEN_COMMA)
			return EINVAL;

		memset(&entry, 0, sizeof(entry));
		if (tokens[index].type == CSS_TOKEN_FUNCTION) {
			used = values_function_length(tokens + index, count - index);
			error = values_calc(parse, CSS_PROP_STROKE_WIDTH, tokens + index, used, &entry);
			if (error != 0)
				return error;
			if (entry.unit != CSS_DUNIT_CALC && entry.number < 0)
				return EINVAL;
			index += used;
		} else if (tokens[index].type == CSS_TOKEN_NUMBER) {
			if (tokens[index].number < 0)
				return EINVAL;
			entry.kind = CSS_VALUE_LENGTH;
			entry.number = (float)tokens[index].number;
			entry.unit = CSS_DUNIT_PX;
			index++;
		} else {
			error = values_length(&tokens[index], 0, &entry);
			if (error != 0 || entry.number < 0)
				return EINVAL;
			index++;
		}
		if (item_count < sizeof(items) / sizeof(items[0])) {
			items[item_count] = entry;
			item_count++;
		}

		/* Skips spaces, and at most one comma that must be followed by another item. */
		index = values_skip_space(tokens, count, index);
		if (index < count && tokens[index].type == CSS_TOKEN_COMMA) {
			index = values_skip_space(tokens, count, index + 1U);
			if (index >= count)
				return EINVAL;
		}
	}
	if (item_count == 0U)
		return EINVAL;

	/* Stores the parsed list in the parse's arena. */
	layers = wb_arena_alloc(parse->arena, sizeof(*layers));
	if (layers == NULL)
		return ENOMEM;
	layers->items = wb_arena_alloc(parse->arena, item_count * sizeof(*layers->items));
	if (layers->items == NULL)
		return ENOMEM;
	memcpy(layers->items, items, item_count * sizeof(*layers->items));
	layers->count = item_count;
	value->kind = CSS_VALUE_LAYERS;
	value->layers = layers;
	return 0;
}

/* Parses view-transition-class: none, or one or more custom identifiers, kept as one atom of them joined by spaces. */
static int
values_view_transition_class(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct wb_units joined;
	uint16_t space;
	size_t index;
	size_t names;
	int error;

	/* none alone. */
	value->kind = CSS_VALUE_KEYWORD;
	if (count == 1 && css_ident_equal(&tokens[0], "none")) {
		value->keyword = 0;
		return 0;
	}

	/* Identifiers (none is not one), separated by whitespace. */
	wb_units_init(&joined);
	space = ' ';
	names = 0;
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT || css_ident_equal(&tokens[index], "none") ||
		    css_ident_equal(&tokens[index], "default")) {
			error = EINVAL;
			break;
		}
		if (names != 0)
			error = wb_units_append(&joined, &space, 1U);
		if (error == 0)
			error = wb_units_append(&joined, tokens[index].text, tokens[index].length);
		names++;
	}
	if (error == 0 && names == 0)
		error = EINVAL;
	if (error == 0) {
		value->keyword = 2;
		value->ident = css_atom_from_units(parse->heap, joined.data, joined.length);
		if (value->ident == NULL)
			error = ENOMEM;
	}
	wb_units_release(&joined);
	return error;
}

/* Tells whether a token names image-set() or -webkit-image-set(). */
static int
values_is_image_set_function(
	const struct css_token *token)
{
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;
	if (css_ident_equal(token, "image-set"))
		return 1;
	if (css_ident_equal(token, "-webkit-image-set"))
		return 1;
	return 0;
}

/* Parses type(<string>) inside an image-set() option. */
static int
values_image_set_type(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct vm_string **type)
{
	size_t index;
	size_t text;

	/* Requires type( "mime" ) with a closing parenthesis. */
	if (count < 3U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	index = values_skip_space(tokens, count - 1U, 1U);
	if (index >= count - 1U || tokens[index].type != CSS_TOKEN_STRING)
		return EINVAL;
	text = index;
	index = values_skip_space(tokens, count - 1U, index + 1U);
	if (index != count - 1U)
		return EINVAL;

	/* Interns the MIME type string as an atom. */
	*type = css_atom_from_units(parse->heap, tokens[text].text, tokens[text].length);
	if (*type == NULL)
		return ENOMEM;
	return 0;
}

/* Parses one option of image-set(): [<url> | <string> | <gradient>] [ <resolution> || type(<string>) ]. */
static int
values_image_set_option(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_image_option *option)
{
	struct css_value url;
	struct values_fixed fixed;
	double dppx;
	size_t index;
	size_t used;
	int seen_resolution;
	int seen_type;
	int is_url;
	int is_gradient;
	int error;

	/* Trims surrounding whitespace; an empty option is invalid. */
	while (count > 0U && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0U && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0U)
		return EINVAL;

	/* Defaults resolution to 1dppx and type to absent. */
	memset(option, 0, sizeof(*option));
	option->resolution = 1.0f;

	/* The first component must be a string, url, or gradient (never an attr()-origin URL). */
	used = values_function_length(tokens, count);
	if (tokens[0].type == CSS_TOKEN_STRING) {
		if (tokens[0].from_attr)
			return EINVAL;
		option->url = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		if (option->url == NULL)
			return ENOMEM;
		used = 1U;
	} else {
		is_url = tokens[0].type == CSS_TOKEN_URL ||
		    (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url"));
		is_gradient = css_gradient_image(tokens, used);
		if (is_url) {
			error = values_url(parse, tokens, used, &url);
			if (error != 0)
				return error;
			if (url.kind != CSS_VALUE_URL || url.url == NULL)
				return EINVAL;
			option->url = url.url;
		} else if (is_gradient) {
			error = css_gradient_parse(parse, tokens, used, &option->gradient);
			if (error != 0)
				return error;
		} else {
			return EINVAL;
		}
	}

	/* Parses optional resolution and type() in either order, at most once each. */
	seen_resolution = 0;
	seen_type = 0;
	index = used;
	while (index < count) {
		index = values_skip_space(tokens, count, index);
		if (index >= count)
			break;
		used = values_function_length(tokens + index, count - index);
		if (tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[index], "type")) {
			if (seen_type)
				return EINVAL;
			error = values_image_set_type(parse, tokens + index, used, &option->type);
			if (error != 0)
				return error;
			seen_type = 1;
		} else if (tokens[index].type == CSS_TOKEN_DIMENSION && used == 1U) {
			if (seen_resolution || tokens[index].number < 0.0)
				return EINVAL;
			error = css_resolution_unit(&tokens[index], &dppx);
			if (error != 0)
				return EINVAL;
			if (dppx <= 0.0)
				dppx = 0.0;
			if (dppx > (double)FLT_MAX)
				dppx = (double)FLT_MAX;
			option->resolution = (float)dppx;
			seen_resolution = 1;
		} else if (css_is_math_function(&tokens[index])) {
			if (seen_resolution || used < 2U || tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
				return EINVAL;
			error = values_fixed_calc(tokens + index, used, &fixed);
			if (error != 0 || fixed.type != VALUES_FIXED_RESOLUTION)
				return EINVAL;
			dppx = fixed.value;
			if (dppx <= 0.0)
				dppx = 0.0;
			option->resolution = (float)dppx;
			seen_resolution = 1;
		} else {
			return EINVAL;
		}
		index += used;
	}

	/* Succeeded: option has an image, resolution, and optional type. */
	return 0;
}

/*
 * Parses image-set(...) or -webkit-image-set(...) into all of its candidate
 * options in the parse's arena.
 */
static int
values_image_set(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_image_option options[CSS_IMAGE_SET_OPTIONS];
	struct css_image_option option;
	struct css_image_set *set;
	size_t index;
	size_t end;
	size_t comma;
	size_t kept;
	int depth;
	int error;

	/* Requires a closed image-set() or -webkit-image-set() function with at least one argument. */
	memset(value, 0, sizeof(*value));
	if (count < 3U || !values_is_image_set_function(&tokens[0]) ||
	    tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;

	/* Parses each top-level comma-separated option. */
	kept = 0U;
	index = 1U;
	end = count - 1U;
	while (index < end) {
		depth = 0;
		for (comma = index; comma < end; comma++) {
			if (tokens[comma].type == CSS_TOKEN_FUNCTION ||
			    tokens[comma].type == CSS_TOKEN_OPEN_PAREN ||
			    tokens[comma].type == CSS_TOKEN_OPEN_SQUARE ||
			    tokens[comma].type == CSS_TOKEN_OPEN_CURLY) {
				depth++;
			} else if (tokens[comma].type == CSS_TOKEN_CLOSE_PAREN ||
			    tokens[comma].type == CSS_TOKEN_CLOSE_SQUARE ||
			    tokens[comma].type == CSS_TOKEN_CLOSE_CURLY) {
				if (depth > 0)
					depth--;
			} else if (tokens[comma].type == CSS_TOKEN_COMMA && depth == 0) {
				break;
			}
		}

		/* Validates the option; stores up to CSS_IMAGE_SET_OPTIONS candidates. */
		error = values_image_set_option(parse, tokens + index, comma - index, &option);
		if (error != 0)
			return error;
		if (kept < CSS_IMAGE_SET_OPTIONS)
			options[kept++] = option;
		if (comma >= end)
			break;
		index = comma + 1U;
		if (index >= end)
			return EINVAL;
	}
	if (kept == 0U)
		return EINVAL;

	/* Stores the candidate list in the parse's arena. */
	set = wb_arena_zalloc(parse->arena, sizeof(*set) + kept * sizeof(set->options[0]));
	if (set == NULL)
		return ENOMEM;
	set->count = kept;
	memcpy(set->options, options, kept * sizeof(set->options[0]));
	value->kind = CSS_VALUE_IMAGE_SET;
	value->image_set = set;
	return 0;
}

/*
 * Parses an image: url(...) (a URL token, or the url function with a
 * string) into an atom of its text, or none.
 */
static int
values_url(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t index;
	size_t text;
	int named;

	/* none. */
	memset(value, 0, sizeof(*value));
	named = css_ident_equal(&tokens[0], "none");
	if (count == 1 && named) {
		value->kind = CSS_VALUE_KEYWORD;
		return 0;
	}

	/* A URL token carries its text (attr()-origin URLs are refused). */
	if (count == 1 && tokens[0].type == CSS_TOKEN_URL) {
		if (tokens[0].from_attr)
			return EINVAL;
		value->url = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		if (value->url == NULL)
			return ENOMEM;
		value->kind = CSS_VALUE_URL;
		return 0;
	}

	/* url( "string" ): the function, whitespace, the string, whitespace, the parenthesis. */
	named = css_ident_equal(&tokens[0], "url");
	if (tokens[0].type != CSS_TOKEN_FUNCTION || !named)
		return EINVAL;
	index = 1;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index >= count || tokens[index].type != CSS_TOKEN_STRING)
		return EINVAL;
	if (tokens[0].from_attr || tokens[index].from_attr)
		return EINVAL;

	/* The string is the whole argument: only whitespace and the closing parenthesis follow it, and nothing follows that. */
	text = index;
	index++;
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;
	if (index < count) {
		if (tokens[index].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;
		if (index != count - 1U)
			return EINVAL;
	}

	/* The string's text. */
	value->url = css_atom_from_units(parse->heap, tokens[text].text, tokens[text].length);
	if (value->url == NULL)
		return ENOMEM;

	/* Succeeded: the URL. */
	value->kind = CSS_VALUE_URL;
	return 0;
}

/*
 * Makes background-repeat from its keywords: one (repeat, repeat-x,
 * repeat-y, no-repeat; space and round repeat), or one for each axis;
 * none is repeat.
 */
static int
values_repeat_parts(
	const struct css_token *const *parts,
	size_t count,
	struct css_value *value)
{
	int second;
	int across;
	int down;
	int found;

	/* The initial value. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = CSS_REPEAT_AXES(CSS_REPEAT_AXIS_REPEAT, CSS_REPEAT_AXIS_REPEAT);
	if (count == 0)
		return 0;

	/* One keyword names both axes. */
	found = values_keyword(values_repeat, parts[0], &value->keyword);
	if (!found)
		return EINVAL;
	if (count == 1)
		return 0;

	/* Two keywords: each axis repeats or not (repeat-x and repeat-y name both axes, and cannot be one of two). */
	found = values_keyword(values_repeat, parts[1], &second);
	if (!found)
		return EINVAL;
	if (CSS_REPEAT_AXES_X(value->keyword) != CSS_REPEAT_AXES_Y(value->keyword))
		return EINVAL;
	if (CSS_REPEAT_AXES_X(second) != CSS_REPEAT_AXES_Y(second))
		return EINVAL;

	across = CSS_REPEAT_AXES_X(value->keyword);
	down = CSS_REPEAT_AXES_X(second);
	value->keyword = CSS_REPEAT_AXES(across, down);

	/* Succeeded: the repeat. */
	return 0;
}

/*
 * Splits the tokens of a position into its parts: a single token, or a
 * function with its arguments, each.  At most VALUES_POSITION_PARTS of
 * them; found is how many there are.
 */
static int
values_position_split(
	const struct css_token *tokens,
	size_t count,
	struct values_part *parts,
	size_t *found)
{
	size_t index;
	size_t length;

	/* Each part, skipping the whitespace between them. */
	*found = 0;
	index = 0;
	while (index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* A position has no more than four parts. */
		if (*found == VALUES_POSITION_PARTS)
			return EINVAL;
		length = values_function_length(tokens + index, count - index);
		parts[*found].tokens = tokens + index;
		parts[*found].count = length;
		(*found)++;
		index += length;
	}

	/* Succeeded: the parts are known. */
	return 0;
}

/* Tells whether a token starts a calculation (calc(), min(), max() or clamp()) a position or a grid track may hold. */
static int
values_position_function(
	const struct css_token *token)
{
	int named;

	/* Only a function can be one. */
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;

	/* The calculation functions. */
	named = css_ident_equal(token, "calc");
	if (named)
		return 1;
	named = css_ident_equal(token, "-webkit-calc");
	if (named)
		return 1;
	named = css_ident_equal(token, "min");
	if (named)
		return 1;
	named = css_ident_equal(token, "max");
	if (named)
		return 1;
	named = css_ident_equal(token, "clamp");
	if (named)
		return 1;

	/* Nothing else is a part of a position. */
	return 0;
}

/* Names the edge a part stands for: 'l', 'r', 't', 'b' or 'c' for its keyword, 0 for anything else. */
static int
values_position_edge(
	const struct values_part *part)
{
	int named;

	/* Only a lone keyword is an edge. */
	if (part->count != 1U ||
	    part->tokens[0].type != CSS_TOKEN_IDENT)
		return 0;
	named = css_ident_equal(&part->tokens[0], "left");
	if (named)
		return 'l';
	named = css_ident_equal(&part->tokens[0], "right");
	if (named)
		return 'r';
	named = css_ident_equal(&part->tokens[0], "top");
	if (named)
		return 't';
	named = css_ident_equal(&part->tokens[0], "bottom");
	if (named)
		return 'b';
	named = css_ident_equal(&part->tokens[0], "center");
	if (named)
		return 'c';

	/* Any other word is not a keyword of a position. */
	return 0;
}

/* Reads a part as a length: zero, a percentage, a length with a unit, or a calculation. */
static int
values_position_length(
	struct css_parse *parse,
	const struct values_part *part,
	struct css_value *value)
{
	int error;

	/* A single token is a plain length. */
	memset(value, 0, sizeof(*value));
	if (part->count == 1U) {
		error = values_length(&part->tokens[0], 0, value);
		if (error != 0)
			return error;

		/* Succeeded: the length. */
		return 0;
	}

	/* A calculation, as any length takes it. */
	if (part->tokens[0].type != CSS_TOKEN_FUNCTION)
		return EINVAL;
	error = values_calc(parse, CSS_PROP_BACKGROUND_POSITION_X, part->tokens, part->count, value);
	if (error != 0)
		return error;

	/* Succeeded: the calculation. */
	return 0;
}

/*
 * Makes the value of an axis from an edge and the offset from it (part,
 * or NULL for none): the edge as a percentage, moved inwards by the
 * offset.  From the right or bottom edge the offset is taken off the end,
 * so the value becomes 100% less the offset.
 */
static int
values_position_place(
	struct css_parse *parse,
	int edge,
	const struct values_part *part,
	struct css_value *value)
{
	struct css_value offset;
	struct css_calc *calc;
	struct css_calc_sum other;
	int error;

	/* The edge, as a percentage. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_LENGTH;
	value->unit = CSS_DUNIT_PERCENT;
	switch (edge) {
	case 'c':
		value->number = 50.0f;
		break;
	case 'r':
	case 'b':
		value->number = 100.0f;
		break;
	default:
		value->number = 0.0f;
		break;
	}
	if (part == NULL)
		return 0;

	/* The offset from it. */
	error = values_position_length(parse, part, &offset);
	if (error != 0)
		return error;

	/* From the left or top edge, the offset is the value. */
	if (edge == 'l' ||
	    edge == 't') {
		*value = offset;
		return 0;
	}

	/* From the right or bottom edge, a percentage or nothing at all is still a plain percentage. */
	if (offset.unit == CSS_DUNIT_PERCENT) {
		value->number = 100.0f - offset.number;
		return 0;
	}
	if (offset.unit == CSS_DUNIT_PX &&
	    offset.number == 0.0f)
		return 0;

	/* Anything else is 100% less the offset, a calculation. */
	calc = wb_arena_zalloc(parse->arena, sizeof(*calc));
	if (calc == NULL)
		return ENOMEM;
	calc->operation = CSS_CALC_SUM;
	calc->count = 1U;
	calc->sums[0].percent = 100.0f;
	calc->sums[0].has_percent = 1;
	memset(&other, 0, sizeof(other));
	if (offset.unit == CSS_DUNIT_CALC) {
		if (offset.calc->operation == CSS_CALC_SUM &&
		    offset.calc->count == 1U) {
			other = offset.calc->sums[0];
		} else {
			other.nested = offset.calc;
			other.nested_factor = 1.0f;
		}
	} else {
		error = css_calc_unit(part->tokens, &other);
		if (error != 0)
			return error;
	}
	error = values_calc_add(parse->arena, &calc->sums[0], &other, -1.0f);
	if (error != 0)
		return error;

	/* Succeeded: the calculated length. */
	value->unit = CSS_DUNIT_CALC;
	value->number = 0.0f;
	value->calc = calc;
	return 0;
}

/*
 * Tells which edge a part names for one axis of a position (property is
 * background-position-x or -y): the edge, 0 for a length, or -1 for a
 * word that cannot be on that axis.
 */
static int
values_position_axis_edge(
	int property,
	const struct values_part *part)
{
	int edge;

	/* A part that is not a keyword is a length, unless it is a stray word. */
	edge = values_position_edge(part);
	if (edge == 0) {
		if (part->count == 1U &&
		    part->tokens[0].type == CSS_TOKEN_IDENT)
			return -1;
		return 0;
	}

	/* The other axis's keywords. */
	if (property == CSS_PROP_BACKGROUND_POSITION_X &&
	    (edge == 't' || edge == 'b'))
		return -1;
	if (property == CSS_PROP_BACKGROUND_POSITION_Y &&
	    (edge == 'l' || edge == 'r'))
		return -1;

	/* Succeeded: the edge. */
	return edge;
}

/* Reads a part that stands alone on an axis: a keyword (as its percentage) or a length. */
static int
values_position_one(
	struct css_parse *parse,
	const struct values_part *part,
	struct css_value *value)
{
	int edge;

	/* A keyword is an edge; anything else a length. */
	edge = values_position_edge(part);
	if (edge != 0)
		return values_position_place(parse, edge, NULL, value);
	return values_position_length(parse, part, value);
}

/*
 * Makes background-position's two axes from one to four parts: keywords
 * (left, center, right, top, bottom, as percentages), lengths, and a
 * keyword followed by its offset.  One part is centred on the other axis;
 * top and bottom name the vertical axis wherever they are.  Three parts
 * are taken only when three is true (object-position takes none).
 */
static int
values_position_parts(
	struct css_parse *parse,
	const struct values_part *parts,
	size_t count,
	int three,
	struct css_value *x,
	struct css_value *y)
{
	const struct values_part *offset[2];
	int edge[2];
	size_t index;
	size_t pair;
	int a_vertical;
	int error;

	/* The initial value, 0% 0%. */
	memset(x, 0, sizeof(*x));
	x->kind = CSS_VALUE_LENGTH;
	x->unit = CSS_DUNIT_PERCENT;
	*y = *x;
	if (count == 0)
		return 0;

	/* One part: it and the centre of the other axis. */
	if (count == 1U) {
		edge[0] = values_position_edge(&parts[0]);
		if (edge[0] == 't' ||
		    edge[0] == 'b') {
			error = values_position_place(parse, 'c', NULL, x);
			if (error != 0)
				return error;
			return values_position_place(parse, edge[0], NULL, y);
		}
		error = values_position_one(parse, &parts[0], x);
		if (error != 0)
			return error;
		return values_position_place(parse, 'c', NULL, y);
	}

	/* Two parts, horizontal first unless the keywords say otherwise. */
	if (count == 2U) {
		edge[0] = values_position_edge(&parts[0]);
		edge[1] = values_position_edge(&parts[1]);

		/* A vertical keyword first, or center before a horizontal one, swaps the two. */
		if (((edge[0] == 't' || edge[0] == 'b') &&
		    (edge[1] == 'l' || edge[1] == 'r' || edge[1] == 'c')) ||
		    (edge[0] == 'c' &&
		    (edge[1] == 'l' || edge[1] == 'r'))) {
			error = values_position_one(parse, &parts[1], x);
			if (error != 0)
				return error;
			return values_position_one(parse, &parts[0], y);
		}

		/* A vertical keyword first, or a horizontal one second, is out of place. */
		if (edge[0] == 't' ||
		    edge[0] == 'b' ||
		    edge[1] == 'l' ||
		    edge[1] == 'r')
			return EINVAL;
		error = values_position_one(parse, &parts[0], x);
		if (error != 0)
			return error;
		return values_position_one(parse, &parts[1], y);
	}

	/* Three parts are for the positions that take them. */
	if (count == 3U &&
	    !three)
		return EINVAL;

	/* Three or four: two keywords, each with an offset when a length follows. */
	index = 0;
	for (pair = 0; pair < 2U; pair++) {
		if (index >= count)
			return EINVAL;
		edge[pair] = values_position_edge(&parts[index]);
		if (edge[pair] == 0)
			return EINVAL;
		index++;
		offset[pair] = NULL;
		if (index < count &&
		    values_position_edge(&parts[index]) == 0) {
			if (edge[pair] == 'c')
				return EINVAL;
			offset[pair] = &parts[index];
			index++;
		}
	}
	if (index != count)
		return EINVAL;

	/* The first pair is vertical when it names top or bottom, or is center with a horizontal second. */
	a_vertical = 0;
	if (edge[0] == 't' ||
	    edge[0] == 'b' ||
	    (edge[0] == 'c' && (edge[1] == 'l' || edge[1] == 'r')))
		a_vertical = 1;
	if (a_vertical) {
		if (edge[1] == 't' ||
		    edge[1] == 'b')
			return EINVAL;
		error = values_position_place(parse, edge[1], offset[1], x);
		if (error != 0)
			return error;
		return values_position_place(parse, edge[0], offset[0], y);
	}
	if (edge[1] == 'l' ||
	    edge[1] == 'r')
		return EINVAL;
	error = values_position_place(parse, edge[0], offset[0], x);
	if (error != 0)
		return error;
	return values_position_place(parse, edge[1], offset[1], y);
}

/* Parses object-position: one to four parts (never three), in the form background-position takes. */
static int
values_object_position(
	struct css_parse *parse,
	int first_property,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	struct css_value x;
	struct css_value y;
	size_t found;
	int error;

	/* The parts. */
	error = values_position_split(tokens, count, parts, &found);
	if (error != 0)
		return error;
	if (found == 0)
		return EINVAL;

	/* The two axes. */
	error = values_position_parts(parse, parts, found, 0, &x, &y);
	if (error != 0)
		return error;
	values_add(out, made, first_property, &x);
	values_add(out, made, first_property + 1, &y);

	/* Succeeded: both axes declared. */
	return 0;
}

/* Reads one side of a background's size: a length, a percentage or auto, not negative when written out, or a calculation. */
static int
values_size_side(
	struct css_parse *parse,
	const struct values_part *part,
	struct css_value *value)
{
	int error;

	/* A calculation is kept, and held at zero when it is used. */
	if (part->count != 1U) {
		if (!values_position_function(&part->tokens[0]))
			return EINVAL;
		return values_calc(parse, CSS_PROP_BACKGROUND_SIZE_WIDTH, part->tokens, part->count, value);
	}

	/* A single token. */
	error = values_length(&part->tokens[0], 1U << CSS_UNIT_AUTO, value);
	if (error != 0)
		return error;
	if (value->kind == CSS_VALUE_LENGTH && value->number < 0)
		return EINVAL;
	return 0;
}

/*
 * Makes background-size's width and height from one or two parts:
 * contain or cover, or a width (and a height; auto when there is none),
 * each a length, a percentage or auto.
 */
static int
values_size_parts(
	struct css_parse *parse,
	const struct values_part *parts,
	size_t count,
	struct css_value *width,
	struct css_value *height)
{
	int named;
	int error;

	/* The initial value, auto auto. */
	memset(width, 0, sizeof(*width));
	width->kind = CSS_VALUE_KEYWORD;
	width->keyword = CSS_UNIT_AUTO;
	*height = *width;
	if (count == 0)
		return 0;

	/* contain and cover size both sides. */
	named = parts[0].count == 1U && css_ident_equal(parts[0].tokens, "contain");
	if (named)
		width->keyword = CSS_BACKGROUND_SIZE_CONTAIN;
	named = parts[0].count == 1U && css_ident_equal(parts[0].tokens, "cover");
	if (named)
		width->keyword = CSS_BACKGROUND_SIZE_COVER;
	if (width->keyword != CSS_UNIT_AUTO && count != 1)
		return EINVAL;
	if (width->keyword != CSS_UNIT_AUTO)
		return 0;

	/* The width, then the height likewise. */
	error = values_size_side(parse, &parts[0], width);
	if (error != 0 || count == 1)
		return error;
	return values_size_side(parse, &parts[1], height);
}

/*
 * Reads one entry of background-position (size is 0: one to four parts),
 * of mask-position (VALUES_PAIR_MASK_POSITION: the same but three) or of
 * background-size (1, or 2 for the old -webkit- one: at most two tokens),
 * the values of the two axes (the width and the height).
 */
static int
values_background_pair_entry(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int size,
	struct css_value *first,
	struct css_value *second)
{
	struct values_part places[VALUES_POSITION_PARTS];
	size_t found;
	int error;

	/* A position has its own parts. */
	if (size == 0 || size == VALUES_PAIR_MASK_POSITION) {
		error = values_position_split(tokens, count, places, &found);
		if (error != 0)
			return error;
		if (found == 0)
			return EINVAL;
		return values_position_parts(parse, places, found, size == 0, first, second);
	}

	/* The size's parts: one or two, each a token or a calculation. */
	error = values_position_split(tokens, count, places, &found);
	if (error != 0)
		return error;
	if (found == 0 || found > 2)
		return EINVAL;

	/* The two sides; legacy -webkit-background-size duplicates a single length or percentage to both axes. */
	error = values_size_parts(parse, places, found, first, second);
	if (error == 0 && size == 2 && found == 1 && first->kind != CSS_VALUE_KEYWORD)
		*second = *first;
	return error;
}

/*
 * Parses background-position (size is false) or background-size (size is
 * true), or the mask's, into the two longhands given; a comma separates the
 * layers, which make a list for each longhand.
 */
static int
values_background_pairs(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int size,
	int first_property,
	int second_property,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value_layers *first_list;
	struct css_value_layers *second_list;
	struct css_value first_value;
	struct css_value second_value;
	struct css_value first;
	struct css_value second;
	size_t next;
	size_t start;
	size_t length;
	size_t entry;
	int error;

	/* One layer: the two axes as they are. */
	if (values_split_at(tokens, count, CSS_TOKEN_COMMA, 0) >= count) {
		error = values_background_pair_entry(parse, tokens, count, size, &first, &second);
		if (error != 0)
			return error;
		values_add(out, made, first_property, &first);
		values_add(out, made, second_property, &second);

		/* Succeeded: both declared. */
		return 0;
	}

	/* Several layers: a list for each axis. */
	error = values_layers_value(parse, values_list_layers(tokens, count), &first_list, &first_value);
	if (error != 0)
		return error;
	error = values_layers_value(parse, values_list_layers(tokens, count), &second_list, &second_value);
	if (error != 0)
		return error;

	/* Each layer, in order; the layers past the last one kept are only checked. */
	next = 0;
	entry = 0;
	while (values_list_next(tokens, count, &next, &start, &length)) {
		error = values_background_pair_entry(parse, tokens + start, length, size, &first, &second);
		if (error != 0)
			return error;
		if (entry < CSS_BACKGROUND_LAYERS) {
			first_list->items[entry] = first;
			second_list->items[entry] = second;
			first_list->count = entry + 1U;
			second_list->count = entry + 1U;
		}
		entry++;
	}
	values_add(out, made, first_property, &first_value);
	values_add(out, made, second_property, &second_value);

	/* Succeeded: both declared. */
	return 0;
}

/* Parses background-position into its two longhands. */
static int
values_background_position(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	/* The two axes, for each layer. */
	return values_background_pairs(parse, tokens, count, 0, CSS_PROP_BACKGROUND_POSITION_X, CSS_PROP_BACKGROUND_POSITION_Y, out, made);
}

/* Parses background-size into its two longhands. */
static int
values_background_size(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int duplicate_single,
	struct css_declaration *out,
	size_t *made)
{
	/* The two sides, for each layer. */
	return values_background_pairs(parse, tokens, count, duplicate_single ? 2 : 1, CSS_PROP_BACKGROUND_SIZE_WIDTH, CSS_PROP_BACKGROUND_SIZE_HEIGHT, out, made);
}

/*
 * Parses mask-position (size is VALUES_PAIR_MASK_POSITION, or 0 for the
 * -webkit- one, which may have three parts) or mask-size (size is 1) into
 * its two longhands, a list for each when the layers are several.
 */
static int
values_mask_pair(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int size,
	struct css_declaration *out,
	size_t *made)
{
	/* The width and height of the sizes. */
	if (size == 1)
		return values_background_pairs(parse, tokens, count, 1, CSS_PROP_MASK_SIZE_WIDTH, CSS_PROP_MASK_SIZE_HEIGHT, out, made);

	/* Succeeded: the two axes of the positions. */
	return values_background_pairs(parse, tokens, count, size, CSS_PROP_MASK_POSITION_X, CSS_PROP_MASK_POSITION_Y, out, made);
}

/*
 * Parses the mask shorthand: the layers separated by commas, each as a
 * background's with the mask's words.  One layer gives each longhand its
 * value; more give each a list with an entry for each layer.
 */
static int
values_mask(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int webkit,
	struct css_declaration *out,
	size_t *made)
{
	static const int properties[10] = {
		CSS_PROP_MASK_IMAGE, CSS_PROP_MASK_REPEAT, CSS_PROP_MASK_POSITION_X, CSS_PROP_MASK_POSITION_Y,
		CSS_PROP_MASK_SIZE_WIDTH, CSS_PROP_MASK_SIZE_HEIGHT, CSS_PROP_MASK_ORIGIN, CSS_PROP_MASK_CLIP,
		CSS_PROP_MASK_COMPOSITE, CSS_PROP_MASK_MODE
	};
	struct values_bg_layer layer;
	const struct css_value *values[10];
	struct css_value_layers *lists[10];
	struct css_value listed[10];
	size_t next;
	size_t start;
	size_t length;
	size_t entry;
	size_t layers;
	size_t at;
	int kind;
	int error;

	/* The places of a layer's values, in the longhands' order. */
	values[0] = &layer.image;
	values[1] = &layer.repeat;
	values[2] = &layer.x;
	values[3] = &layer.y;
	values[4] = &layer.width;
	values[5] = &layer.height;
	values[6] = &layer.origin;
	values[7] = &layer.clip;
	values[8] = &layer.composite;
	values[9] = &layer.mode;

	/* A list for each longhand, when the layers are several. */
	layers = values_list_layers(tokens, count);
	if (layers > 1) {
		for (at = 0; at < 10U; at++) {
			error = values_layers_value(parse, layers, &lists[at], &listed[at]);
			if (error != 0)
				return error;
		}
	}

	/* Each layer, in order; the layers past the last one kept are only checked. */
	next = 0;
	entry = 0;
	while (values_list_next(tokens, count, &next, &start, &length)) {
		if (webkit)
			kind = entry > 0 ? VALUES_LAYER_WEBKIT_MASK_LATER : VALUES_LAYER_WEBKIT_MASK;
		else
			kind = entry > 0 ? VALUES_LAYER_MASK_LATER : VALUES_LAYER_MASK;
		error = values_layer_of(parse, tokens + start, length, 0, kind, &layer);
		if (error != 0)
			return error;

		/* A layer that is kept gives its entry to each list. */
		if (layers > 1 && entry < CSS_BACKGROUND_LAYERS) {
			for (at = 0; at < 10U; at++) {
				lists[at]->items[entry] = *values[at];
				lists[at]->count = entry + 1U;
			}
		}
		entry++;
	}

	/* Declares every longhand of the shorthand. */
	for (at = 0; at < 10U; at++)
		values_add(out, made, properties[at], layers > 1 ? &listed[at] : values[at]);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/* Tells whether a longhand is one of the mask's, which has a value for each layer. */
static int
values_mask_property(
	int property)
{
	if (property >= CSS_PROP_MASK_IMAGE && property <= CSS_PROP_MASK_MODE)
		return 1;
	return 0;
}

/* Reads one value of a mask's box, operator or mode longhand: one keyword of the table, the whitespace around it left out. */
static int
values_mask_word(
	const struct values_keyword *table,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	int keyword;
	int found;

	/* The whitespace around the word. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* The word alone. */
	if (count != 1U)
		return EINVAL;
	found = values_keyword(table, &tokens[0], &keyword);
	if (!found)
		return EINVAL;
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = keyword;

	/* Succeeded: the keyword. */
	return 0;
}

/*
 * Reads math-depth: auto-add, an integer, or add() of an integer (spaces
 * allowed inside the parentheses).  The tokens are without the whitespace
 * around them.
 */
static int
values_math_depth(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	const struct css_token *parts[3];
	size_t index;
	size_t made;
	int same;

	/* The word auto-add. */
	if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT) {
		same = css_ident_equal(&tokens[0], "auto-add");
		if (!same)
			return EINVAL;
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = CSS_MATH_DEPTH_AUTO_ADD;
		return 0;
	}

	/* A bare integer. */
	if (count == 1U && tokens[0].type == CSS_TOKEN_NUMBER && tokens[0].integer) {
		value->kind = CSS_VALUE_NUMBER;
		value->number = values_math_depth_held(tokens[0].number);
		return 0;
	}

	/* add(): the function, the integer and its closing parenthesis. */
	made = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (made == 3U)
			return EINVAL;
		parts[made] = &tokens[index];
		made++;
	}

	/* Anything but those three tokens is not a depth. */
	if (made != 3U)
		return EINVAL;
	same = css_ident_equal(parts[0], "add");
	if (parts[0]->type != CSS_TOKEN_FUNCTION || !same)
		return EINVAL;
	if (parts[1]->type != CSS_TOKEN_NUMBER || !parts[1]->integer)
		return EINVAL;
	if (parts[2]->type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = CSS_MATH_DEPTH_ADD;
	value->number = values_math_depth_held(parts[1]->number);

	/* Succeeded: the value is an addition to the parent's depth. */
	return 0;
}

/* Holds an integer of math-depth within the depths the cascade keeps. */
static float
values_math_depth_held(
	double number)
{
	/* A very large or small number is the limit of its side. */
	if (number > (double)CSS_MATH_DEPTH_LIMIT)
		return (float)CSS_MATH_DEPTH_LIMIT;
	if (number < -(double)CSS_MATH_DEPTH_LIMIT)
		return -(float)CSS_MATH_DEPTH_LIMIT;

	/* The number as written. */
	return (float)number;
}

/*
 * Tells whether a component of a mask's image is a function that makes an image, is written as one and is not read here:
 * -webkit-cross-fade(), paint(), light-dark() and image().
 * Returns 0 when it is, EINVAL when it is not, or ENOMEM.
 */
static int
values_mask_unread_image(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count)
{
	static const char *const names[] = { "-webkit-cross-fade", "paint", "light-dark", "image" };
	const struct css_gradient *gradient;
	size_t name;
	size_t at;
	size_t rest;
	int is_url;
	int is_gradient;
	int is_word;
	int error;

	/* The whitespace around the function. */
	while (count > 0 && tokens[0].type == CSS_TOKEN_WHITESPACE) {
		tokens++;
		count--;
	}
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;

	/* The component is one function and nothing else. */
	if (count == 0 || tokens[0].type != CSS_TOKEN_FUNCTION)
		return EINVAL;
	rest = values_function_length(tokens, count);
	if (rest != count)
		return EINVAL;

	/* One of the functions that are not read here. */
	for (name = 0; name < sizeof(names) / sizeof(names[0]); name++) {
		if (css_ident_equal(&tokens[0], names[name]))
			break;
	}
	if (name == sizeof(names) / sizeof(names[0]))
		return EINVAL;

	/* The first argument, which must be there. */
	at = 1;
	while (at < count && tokens[at].type == CSS_TOKEN_WHITESPACE)
		at++;
	if (at >= count || tokens[at].type == CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;

	/* paint() names its painter. */
	if (css_ident_equal(&tokens[0], "paint")) {
		if (tokens[at].type != CSS_TOKEN_IDENT)
			return EINVAL;
		return 0;
	}

	/* A gradient offered to one of the others must be a right one. */
	is_gradient = css_gradient_function(&tokens[at]);
	if (is_gradient) {
		rest = values_function_length(tokens + at, count - at);
		error = css_gradient_parse(parse, tokens + at, rest, &gradient);
		if (error != 0)
			return error;
		return 0;
	}

	/* An address: a URL token, a string or url() (never attr()-origin). */
	is_url = 0;
	if (tokens[at].type == CSS_TOKEN_URL || tokens[at].type == CSS_TOKEN_STRING) {
		if (tokens[at].from_attr)
			return EINVAL;
		is_url = 1;
	} else if (tokens[at].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[at], "url")) {
		rest = values_function_length(tokens + at, count - at);
		for (name = 0U; name < rest; name++) {
			if (tokens[at + name].from_attr)
				return EINVAL;
		}
		is_url = 1;
	}
	if (is_url)
		return 0;

	/* light-dark() may also take none, and image() a color. */
	is_word = 0;
	if (css_ident_equal(&tokens[0], "light-dark") && css_ident_equal(&tokens[at], "none"))
		is_word = 1;
	else if (css_ident_equal(&tokens[0], "image") &&
	    (tokens[at].type == CSS_TOKEN_IDENT || tokens[at].type == CSS_TOKEN_HASH || tokens[at].type == CSS_TOKEN_FUNCTION))
		is_word = 1;
	if (!is_word)
		return EINVAL;

	/* Succeeded: the function makes an image. */
	return 0;
}

/*
 * Parses a -webkit- longhand of a mask that takes words of its own: a word
 * for each layer, separated by commas, declared as the standard longhand's.
 */
static int
values_mask_word_list(
	struct css_parse *parse,
	int property,
	const struct values_keyword *table,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value_layers *list;
	struct css_value listed;
	struct css_value value;
	size_t next;
	size_t start;
	size_t length;
	size_t entry;
	size_t layers;
	int error;

	/* A list when the layers are several. */
	layers = values_list_layers(tokens, count);
	if (layers > 1) {
		error = values_layers_value(parse, layers, &list, &listed);
		if (error != 0)
			return error;
	}

	/* Each layer's word; those past the last one kept are only checked. */
	next = 0;
	entry = 0;
	while (values_list_next(tokens, count, &next, &start, &length)) {
		error = values_mask_word(table, tokens + start, length, &value);
		if (error != 0)
			return error;
		if (layers > 1 && entry < CSS_BACKGROUND_LAYERS) {
			list->items[entry] = value;
			list->count = entry + 1U;
		}
		entry++;
	}
	values_add(out, made, property, layers > 1 ? &listed : &value);

	/* Succeeded: the longhand is declared. */
	return 0;
}

/*
 * Makes a list of declared layers in the parse's arena, with room for the
 * capacity entries (every one zero), and a value that is that list.  The
 * caller fills the entries and the count.
 */
static int
values_layers_value(
	struct css_parse *parse,
	size_t capacity,
	struct css_value_layers **layers,
	struct css_value *value)
{
	/* The list, and its entries. */
	*layers = wb_arena_zalloc(parse->arena, sizeof(**layers));
	if (*layers == NULL)
		return ENOMEM;
	(*layers)->items = wb_arena_zalloc(parse->arena, capacity * sizeof(struct css_value));
	if ((*layers)->items == NULL)
		return ENOMEM;

	/* A value that is the list. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_LAYERS;
	value->layers = *layers;

	/* Succeeded: the list is in the value. */
	return 0;
}

/*
 * Finds the next entry of a comma separated list: *next is where to look
 * (zero at the start), and the entry's first token and length come back in
 * *start and *length (zero length for an empty entry).  Returns false when
 * the list has no more entries.
 */
static int
values_list_next(
	const struct css_token *tokens,
	size_t count,
	size_t *next,
	size_t *start,
	size_t *length)
{
	/* Past the end: the last entry was the one before. */
	if (*next > count)
		return 0;

	/* The entry runs to the next comma at the top, or to the end. */
	*start = *next;
	*length = values_split_at(tokens + *start, count - *start, CSS_TOKEN_COMMA, 0);
	*next = *start + *length + 1U;
	return 1;
}

/* Counts the entries of a comma separated list that a background keeps (those past the layers it has room for are only checked). */
static size_t
values_list_layers(
	const struct css_token *tokens,
	size_t count)
{
	size_t next;
	size_t start;
	size_t length;
	size_t entries;

	next = 0;
	entries = 0;
	while (values_list_next(tokens, count, &next, &start, &length))
		entries++;
	if (entries > CSS_BACKGROUND_LAYERS)
		entries = CSS_BACKGROUND_LAYERS;
	return entries;
}

/*
 * Parses the comma separated value of a background longhand into a list
 * with a value for each layer.  Each entry is read as the longhand's own
 * single value; the entries past the layers kept are checked and dropped.
 */
static int
values_background_list(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_value_layers *list;
	struct css_value scratch;
	struct css_value *target;
	size_t next;
	size_t start;
	size_t length;
	size_t entry;
	int error;

	/* The empty list. */
	error = values_layers_value(parse, values_list_layers(tokens, count), &list, value);
	if (error != 0)
		return error;

	/* Each entry, in order. */
	next = 0;
	entry = 0;
	while (values_list_next(tokens, count, &next, &start, &length)) {
		if (length == 0)
			return EINVAL;
		target = &scratch;
		if (entry < CSS_BACKGROUND_LAYERS)
			target = &list->items[entry];
		error = values_single(parse, property, tokens + start, length, target);

		/* A mask's image past the first that is a function not read here is no image, as in the shorthand. */
		if (error == EINVAL && property == CSS_PROP_MASK_IMAGE && entry > 0) {
			error = values_mask_unread_image(parse, tokens + start, length);
			if (error == 0) {
				memset(target, 0, sizeof(*target));
				target->kind = CSS_VALUE_KEYWORD;
			}
		}
		if (error != 0)
			return error;
		if (entry < CSS_BACKGROUND_LAYERS)
			list->count = entry + 1U;
		entry++;
	}

	/* Succeeded: the list has the kept entries. */
	return 0;
}

/*
 * Tells whether a longhand (in its physical grammar) cannot be negative,
 * where a negative number written out makes the declaration invalid; a
 * calculation is kept and held in range when it is used.
 */
static int
values_nonnegative(
	int property)
{
	/* The sizes, the border and outline widths, the spacing, the font's size and line height, and the gaps. */
	if (property >= CSS_PROP_WIDTH && property <= CSS_PROP_MAX_HEIGHT)
		return 1;
	if (property >= CSS_PROP_BORDER_TOP_WIDTH && property <= CSS_PROP_BORDER_LEFT_WIDTH)
		return 1;
	if (property >= CSS_PROP_SCROLL_PADDING_TOP && property <= CSS_PROP_SCROLL_PADDING_LEFT)
		return 1;
	switch (property) {
	case CSS_PROP_OUTLINE_WIDTH:
	case CSS_PROP_COLUMN_RULE_WIDTH:
	case CSS_PROP_CONTAIN_INTRINSIC_WIDTH:
	case CSS_PROP_CONTAIN_INTRINSIC_HEIGHT:
	case CSS_PROP_SVG_R:
	case CSS_PROP_SVG_RX:
	case CSS_PROP_SVG_RY:
	case CSS_PROP_TEXT_STROKE_WIDTH:
	case CSS_PROP_BORDER_SPACING_X:
	case CSS_PROP_BORDER_SPACING_Y:
	case CSS_PROP_FONT_SIZE:
	case CSS_PROP_LINE_HEIGHT:
	case CSS_PROP_ROW_GAP:
	case CSS_PROP_COLUMN_GAP:
	case CSS_PROP_TAB_SIZE:
		return 1;
	default:
		return 0;
	}
}

/*
 * Parses overflow-clip-margin: a box (content-box, padding-box or border-box, the padding box when none is named) and a
 * length that is not negative (0 when there is none), in either order.  The box is kept in the value's integer.
 */
static int
values_clip_margin(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	static const struct values_keyword boxes[] = {
		{ "padding-box", CSS_CLIP_PADDING_BOX },
		{ "border-box", CSS_CLIP_BORDER_BOX },
		{ "content-box", CSS_CLIP_CONTENT_BOX },
		{ NULL, 0 }
	};
	const struct css_token *part;
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int box;
	int named;
	int found;
	int measured;
	int error;

	/* One component or two. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2)
		return EINVAL;

	/* No length written is a length of 0. */
	value->kind = CSS_VALUE_LENGTH;
	value->unit = CSS_DUNIT_PX;
	box = CSS_CLIP_PADDING_BOX;
	named = 0;
	measured = 0;
	for (index = 0; index < components; index++) {
		part = &tokens[starts[index]];

		/* A box, once. */
		if (part->type == CSS_TOKEN_IDENT) {
			found = values_keyword(boxes, part, &box);
			if (!found || named)
				return EINVAL;
			named = 1;
			continue;
		}

		/* The length, once: a calculation without a percentage, or one written out. */
		if (measured)
			return EINVAL;
		measured = 1;
		if (part->type == CSS_TOKEN_FUNCTION) {
			error = values_calc(parse, CSS_PROP_OVERFLOW_CLIP_MARGIN, part, lengths[index], value);
			if (error != 0)
				return error;
			if (value->unit == CSS_DUNIT_CALC && values_calc_has_percent(value->calc))
				return EINVAL;
			continue;
		}
		if (part->type == CSS_TOKEN_PERCENTAGE)
			return EINVAL;
		error = values_length(part, 0, value);
		if (error != 0)
			return error;
		if (value->number < 0)
			return EINVAL;
	}

	/* Succeeded: the box goes with the length. */
	value->integer = box;
	return 0;
}

/* Tells whether a longhand takes a length, and so may take a calculation. */
static int
values_takes_length(
	int property)
{
	/* The sizes, the four-sided lengths, the offsets and the font's lengths. */
	switch (property) {
	case CSS_PROP_RADIUS_TOP_LEFT_X:
	case CSS_PROP_RADIUS_TOP_LEFT_Y:
	case CSS_PROP_RADIUS_TOP_RIGHT_X:
	case CSS_PROP_RADIUS_TOP_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_X:
	case CSS_PROP_RADIUS_BOTTOM_RIGHT_Y:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_X:
	case CSS_PROP_RADIUS_BOTTOM_LEFT_Y:
	case CSS_PROP_RADIUS_START_START_X:
	case CSS_PROP_RADIUS_START_START_Y:
	case CSS_PROP_RADIUS_START_END_X:
	case CSS_PROP_RADIUS_START_END_Y:
	case CSS_PROP_RADIUS_END_END_X:
	case CSS_PROP_RADIUS_END_END_Y:
	case CSS_PROP_RADIUS_END_START_X:
	case CSS_PROP_RADIUS_END_START_Y:
	case CSS_PROP_WIDTH:
	case CSS_PROP_HEIGHT:
	case CSS_PROP_MIN_WIDTH:
	case CSS_PROP_MAX_WIDTH:
	case CSS_PROP_MIN_HEIGHT:
	case CSS_PROP_MAX_HEIGHT:
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
	case CSS_PROP_MARGIN_INLINE_START:
	case CSS_PROP_MARGIN_INLINE_END:
	case CSS_PROP_MARGIN_BLOCK_START:
	case CSS_PROP_MARGIN_BLOCK_END:
	case CSS_PROP_PADDING_TOP:
	case CSS_PROP_PADDING_RIGHT:
	case CSS_PROP_PADDING_BOTTOM:
	case CSS_PROP_PADDING_LEFT:
	case CSS_PROP_SCROLL_MARGIN_TOP:
	case CSS_PROP_SCROLL_MARGIN_RIGHT:
	case CSS_PROP_SCROLL_MARGIN_BOTTOM:
	case CSS_PROP_SCROLL_MARGIN_LEFT:
	case CSS_PROP_SCROLL_PADDING_TOP:
	case CSS_PROP_SCROLL_PADDING_RIGHT:
	case CSS_PROP_SCROLL_PADDING_BOTTOM:
	case CSS_PROP_SCROLL_PADDING_LEFT:
	case CSS_PROP_CONTAIN_INTRINSIC_WIDTH:
	case CSS_PROP_CONTAIN_INTRINSIC_HEIGHT:
	case CSS_PROP_SVG_X:
	case CSS_PROP_SVG_Y:
	case CSS_PROP_SVG_CX:
	case CSS_PROP_SVG_CY:
	case CSS_PROP_SVG_R:
	case CSS_PROP_SVG_RX:
	case CSS_PROP_SVG_RY:
	case CSS_PROP_BORDER_TOP_WIDTH:
	case CSS_PROP_BORDER_RIGHT_WIDTH:
	case CSS_PROP_BORDER_BOTTOM_WIDTH:
	case CSS_PROP_BORDER_LEFT_WIDTH:
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
	case CSS_PROP_BORDER_SPACING_X:
	case CSS_PROP_BORDER_SPACING_Y:
	case CSS_PROP_FONT_SIZE:
	case CSS_PROP_LINE_HEIGHT:
	case CSS_PROP_TEXT_INDENT:
	case CSS_PROP_LETTER_SPACING:
	case CSS_PROP_WORD_SPACING:
	case CSS_PROP_ROW_GAP:
	case CSS_PROP_COLUMN_GAP:
	case CSS_PROP_FLEX_BASIS:
	case CSS_PROP_BACKGROUND_SIZE_WIDTH:
	case CSS_PROP_BACKGROUND_SIZE_HEIGHT:
	case CSS_PROP_OUTLINE_OFFSET:
	case CSS_PROP_COLUMN_WIDTH:
	case CSS_PROP_STROKE_WIDTH:
	case CSS_PROP_STROKE_DASHOFFSET:
	case CSS_PROP_VERTICAL_ALIGN:
		return 1;
	default:
		return 0;
	}
}

/* Returns the CSS_CALC_* operation named by a math function token, or -1. */
static int
values_calc_operation(
	const struct css_token *token)
{
	if (token->type != CSS_TOKEN_FUNCTION)
		return -1;
	if (css_ident_equal(token, "calc") || css_ident_equal(token, "-webkit-calc"))
		return CSS_CALC_SUM;
	if (css_ident_equal(token, "min"))
		return CSS_CALC_MIN;
	if (css_ident_equal(token, "max"))
		return CSS_CALC_MAX;
	if (css_ident_equal(token, "clamp"))
		return CSS_CALC_CLAMP;
	if (css_ident_equal(token, "round"))
		return CSS_CALC_ROUND;
	if (css_ident_equal(token, "mod"))
		return CSS_CALC_MOD;
	if (css_ident_equal(token, "rem"))
		return CSS_CALC_REM;
	if (css_ident_equal(token, "hypot") || css_ident_equal(token, "abs"))
		return CSS_CALC_HYPOT;
	return -1;
}

/* Tells whether a math function of one argument is given no more: abs() (its argument has no comma outside parentheses). */
static int
values_calc_abs_alone(
	const struct css_token *name,
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t depth;
	int is_abs;

	/* Only abs() takes one argument alone of the functions read this way. */
	is_abs = css_ident_equal(name, "abs");
	if (!is_abs)
		return 1;

	/* A comma of its own. */
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth > 0U)
			depth--;
		else if (tokens[index].type == CSS_TOKEN_COMMA && depth == 0U)
			return 0;
	}

	/* Succeeded: one argument. */
	return 1;
}

/* Reads a bare none argument for clamp(), advancing *index when matched. */
static int
values_argument_none(
	const struct css_token *tokens,
	size_t count,
	size_t *index)
{
	size_t at;
	size_t after;

	at = values_skip_space(tokens, count, *index);
	if (at >= count || tokens[at].type != CSS_TOKEN_IDENT || !css_ident_equal(&tokens[at], "none"))
		return 0;
	after = values_skip_space(tokens, count, at + 1U);
	if (after < count && tokens[after].type != CSS_TOKEN_COMMA)
		return 0;
	*index = after;
	return 1;
}

/*
 * Parses calc(), min(), max(), clamp(), round(), mod(), rem(), hypot() or abs() (the whole value)
 * into a calculation in the parse's arena: a length whose unit is CSS_DUNIT_CALC,
 * or for number properties a plain number.
 */
static int
values_calc(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_calc calc;
	struct css_calc *kept;
	size_t inner;
	size_t used;
	size_t after;
	int operation;
	int error;

	/* The function's name picks what it does. */
	operation = values_calc_operation(&tokens[0]);
	if (operation < 0 || count < 2 || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;

	/* calc() around one min(), max() or clamp() is that function. */
	inner = values_skip_space(tokens, count - 1U, 1);
	if (operation == CSS_CALC_SUM && inner < count - 1U && tokens[inner].type == CSS_TOKEN_FUNCTION) {
		used = values_function_length(tokens + inner, count - 1U - inner);
		after = values_skip_space(tokens, count - 1U, inner + used);
		if (after == count - 1U) {
			error = values_calc(parse, property, tokens + inner, used, value);
			if (error == 0)
				return 0;
		}
	}

	/* The arguments, as sums. */
	if (!values_calc_abs_alone(&tokens[0], tokens + 1, count - 2U))
		return EINVAL;
	memset(&calc, 0, sizeof(calc));
	error = values_calc_arguments(parse->arena, tokens + 1, count - 2U, operation, &calc);
	if (error != 0)
		return error;

	/* A calculation of plain numbers is a number: line-height's, or stroke-width's in pixels. */
	if (calc.count == 0) {
		if (property == CSS_PROP_LINE_HEIGHT || property == CSS_PROP_ZOOM || property == CSS_PROP_FLEX_GROW || property == CSS_PROP_FLEX_SHRINK ||
		    property == CSS_PROP_ORDER || property == CSS_PROP_TAB_SIZE) {
			/* At the top level a NaN reads as zero and an infinity as the greatest finite value of its sign. */
			value->kind = CSS_VALUE_NUMBER;
			value->number = calc.sums[0].px;
			if (isnan(value->number))
				value->number = 0;
			else if (isinf(value->number))
				value->number = value->number < 0 ? -FLT_MAX : FLT_MAX;

			/* line-height is not negative: a calculation below zero is held at zero. */
			if (property == CSS_PROP_LINE_HEIGHT && value->number < 0)
				value->number = 0;
			return 0;
		}

		/*
		 * A number is no length, zero included; only stroke-width takes
		 * one, in pixels (held at zero when it is used, as is a negative one).
		 */
		if (property != CSS_PROP_STROKE_WIDTH && property != CSS_PROP_STROKE_DASHOFFSET)
			return EINVAL;
		value->kind = CSS_VALUE_LENGTH;
		value->number = calc.sums[0].px;
		if (isnan(value->number))
			value->number = 0;
		else if (isinf(value->number))
			value->number = value->number < 0 ? -FLT_MAX : FLT_MAX;
		value->unit = CSS_DUNIT_PX;
		return 0;
	}

	/* A length-over-length ratio is a number, not a length. */
	if (calc.count == 1 && calc.sums[0].is_ratio && property != CSS_PROP_ZOOM)
		return EINVAL;

	/* A single-argument min() or max() is a calc() sum. */
	if (calc.count == 1U && (operation == CSS_CALC_MIN || operation == CSS_CALC_MAX))
		calc.operation = CSS_CALC_SUM;

	/* The calculation is kept in the arena. */
	kept = wb_arena_alloc(parse->arena, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	*kept = calc;

	/* Succeeded: a calculated length. */
	value->kind = CSS_VALUE_LENGTH;
	value->unit = CSS_DUNIT_CALC;
	value->number = 0;
	value->calc = kept;
	return 0;
}

/*
 * Reads a calculation's arguments (the tokens inside its parentheses):
 * one sum for calc(), one or more separated by commas for min(), max()
 * and hypot(), three for clamp() (with optional none bounds), and two for
 * mod(), rem() or round() (with an optional leading rounding strategy).
 * A calculation of plain numbers leaves count zero with the number in
 * the first sum's px.
 */
static int
values_calc_arguments(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	int operation,
	struct css_calc *calc)
{
	struct values_term term;
	size_t index;
	size_t made;
	size_t each;
	size_t non_none;
	int is_none[CSS_CALC_ARGUMENTS];
	int strategy;
	int numbers;
	int any_nan;
	int error;

	/* round() may name a rounding strategy before its value and step. */
	calc->operation = operation;
	calc->round_strategy = VALUES_ROUND_NEAREST;
	index = 0;
	strategy = -1;
	if (operation == CSS_CALC_ROUND) {
		index = values_skip_space(tokens, count, index);
		if (index < count && tokens[index].type == CSS_TOKEN_IDENT &&
		    values_round_strategy(&tokens[index], &strategy)) {
			index = values_skip_space(tokens, count, index + 1U);
			if (index >= count || tokens[index].type != CSS_TOKEN_COMMA)
				return EINVAL;
			index++;
			calc->round_strategy = strategy;
		}
	}

	/* Each argument in turn. */
	made = 0;
	non_none = 0;
	numbers = 0;
	memset(is_none, 0, sizeof(is_none));
	for (;;) {
		/* Past the arguments one calculation holds, those of min(), max() and hypot() become one of them; others are refused. */
		if (made >= CSS_CALC_ARGUMENTS) {
			if (operation != CSS_CALC_MIN && operation != CSS_CALC_MAX && operation != CSS_CALC_HYPOT)
				return EINVAL;
			error = values_calc_arguments_fold(arena, operation, calc->sums, &numbers, &non_none);
			if (error != 0)
				return error;
			made = 1;
		}

		/* clamp() allows bare none for its lower or upper bound, never for its preferred value. */
		if (operation == CSS_CALC_CLAMP && (made == 0U || made == 2U) &&
		    values_argument_none(tokens, count, &index)) {
			is_none[made] = 1;
			memset(&calc->sums[made], 0, sizeof(calc->sums[made]));
			made++;
			index = values_skip_space(tokens, count, index);
			if (index >= count)
				break;
			if (tokens[index].type != CSS_TOKEN_COMMA)
				return EINVAL;
			index++;
			continue;
		}

		/* The argument's sum. */
		error = values_calc_sum(arena, tokens, count, &index, &term);
		if (error != 0)
			return error;

		/* A plain number, or a sum of lengths. */
		if (term.is_number) {
			numbers++;
			memset(&calc->sums[made], 0, sizeof(calc->sums[made]));
			calc->sums[made].px = term.number;
		} else {
			/* A ratio is a number: with an operation around it, it cannot be told from a length. */
			if (term.sum.is_ratio && operation != CSS_CALC_SUM)
				return EINVAL;
			calc->sums[made] = term.sum;
		}

		/* One more non-none argument. */
		non_none++;
		made++;

		/* A comma before the next argument, or the end. */
		index = values_skip_space(tokens, count, index);
		if (index >= count)
			break;
		if (tokens[index].type != CSS_TOKEN_COMMA || operation == CSS_CALC_SUM)
			return EINVAL;
		index++;
	}

	/* Argument counts per function; numbers and lengths cannot mix. */
	if (operation == CSS_CALC_CLAMP && (made != 3U || is_none[1]))
		return EINVAL;
	if ((operation == CSS_CALC_MOD || operation == CSS_CALC_REM) && made != 2U)
		return EINVAL;
	if (operation == CSS_CALC_ROUND) {
		if (made == 1U && numbers != 1)
			return EINVAL;
		if (made != 1U && made != 2U)
			return EINVAL;
	}
	if (numbers != 0 && numbers != (int)non_none)
		return EINVAL;

	/* A calculation of numbers alone is evaluated directly into the first sum's px. */
	calc->count = made;
	if (numbers != 0) {
		if (operation == CSS_CALC_ROUND) {
			calc->sums[0].px = (float)css_math_round(calc->round_strategy,
			    calc->sums[0].px, made == 1U ? 1.0 : calc->sums[1].px);
			calc->count = 0;
			return 0;
		}
		if (operation == CSS_CALC_MOD || operation == CSS_CALC_REM) {
			calc->sums[0].px = (float)css_math_modulo(operation == CSS_CALC_MOD,
			    calc->sums[0].px, calc->sums[1].px);
			calc->count = 0;
			return 0;
		}

		/* A NaN in any non-none argument makes the result NaN. */
		any_nan = 0;
		for (each = 0; each < made; each++) {
			if (!is_none[each] && isnan(calc->sums[each].px))
				any_nan = 1;
		}
		if (operation == CSS_CALC_MIN || operation == CSS_CALC_MAX) {
			for (each = 1; each < made; each++) {
				if ((operation == CSS_CALC_MIN && calc->sums[each].px < calc->sums[0].px) ||
				    (operation == CSS_CALC_MAX && calc->sums[each].px > calc->sums[0].px))
					calc->sums[0].px = calc->sums[each].px;
			}
		} else if (operation == CSS_CALC_HYPOT) {
			calc->sums[0].px = fabsf(calc->sums[0].px);
			for (each = 1; each < made; each++)
				calc->sums[0].px = hypotf(calc->sums[0].px, calc->sums[each].px);
		} else if (operation == CSS_CALC_CLAMP) {
			if (is_none[0] && is_none[2])
				calc->sums[0].px = calc->sums[1].px;
			else if (is_none[0])
				calc->sums[0].px = fminf(calc->sums[1].px, calc->sums[2].px);
			else if (is_none[2])
				calc->sums[0].px = fmaxf(calc->sums[0].px, calc->sums[1].px);
			else
				calc->sums[0].px = fmaxf(calc->sums[0].px, fminf(calc->sums[1].px, calc->sums[2].px));
		}
		if (any_nan)
			calc->sums[0].px = NAN;
		calc->count = 0;
		return 0;
	}

	/* clamp() with none bounds normalizes to sum(), min() or max() over the active arguments. */
	if (operation == CSS_CALC_CLAMP) {
		if (is_none[0] && is_none[2]) {
			calc->sums[0] = calc->sums[1];
			calc->operation = CSS_CALC_SUM;
			calc->count = 1U;
		} else if (is_none[0]) {
			calc->sums[0] = calc->sums[1];
			calc->sums[1] = calc->sums[2];
			calc->operation = CSS_CALC_MIN;
			calc->count = 2U;
		} else if (is_none[2]) {
			calc->operation = CSS_CALC_MAX;
			calc->count = 2U;
		}
	}

	/* Succeeded: the arguments are read. */
	return 0;
}

/*
 * Makes the arguments one calculation holds into one, so that min(), max()
 * and hypot() go on: numbers into the number they give, lengths into a
 * calculation of the same operation nested in the first.
 */
static int
values_calc_arguments_fold(
	struct wb_arena *arena,
	int operation,
	struct css_calc_sum *sums,
	int *numbers,
	size_t *non_none)
{
	struct css_calc *nested;
	size_t index;
	float result;
	int any_nan;

	/* Numbers and lengths cannot mix. */
	if (*numbers != 0 && *numbers != (int)*non_none)
		return EINVAL;

	/* Numbers give one number. */
	if (*numbers != 0) {
		result = sums[0].px;
		if (operation == CSS_CALC_HYPOT)
			result = fabsf(result);
		any_nan = isnan(sums[0].px);
		for (index = 1; index < CSS_CALC_ARGUMENTS; index++) {
			if (isnan(sums[index].px))
				any_nan = 1;
			if (operation == CSS_CALC_HYPOT)
				result = hypotf(result, sums[index].px);
			else if ((operation == CSS_CALC_MIN && sums[index].px < result) ||
			    (operation == CSS_CALC_MAX && sums[index].px > result))
				result = sums[index].px;
		}
		memset(&sums[0], 0, sizeof(sums[0]));
		sums[0].px = any_nan ? NAN : result;
		*numbers = 1;
		*non_none = 1;
		return 0;
	}

	/* Lengths go into a calculation nested in the first. */
	nested = wb_arena_zalloc(arena, sizeof(*nested));
	if (nested == NULL)
		return ENOMEM;
	nested->operation = operation;
	nested->count = CSS_CALC_ARGUMENTS;
	memcpy(nested->sums, sums, sizeof(nested->sums));
	memset(&sums[0], 0, sizeof(sums[0]));
	sums[0].nested = nested;
	sums[0].nested_factor = 1.0f;
	*non_none = 1;

	/* Succeeded: one argument stands for those before. */
	return 0;
}

/* Reads a sum: products joined by + and -. */
static int
values_calc_sum(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_term *term)
{
	struct values_term right;
	float sign;
	int error;

	/* The first product. */
	error = values_calc_product(arena, tokens, count, index, term);
	if (error != 0)
		return error;

	/* Then + or - and another product, while they follow. */
	for (;;) {
		*index = values_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM)
			break;
		if (tokens[*index].delim != '+' && tokens[*index].delim != '-')
			break;

		/* The operator's sign, then the product after it. */
		sign = 1.0f;
		if (tokens[*index].delim == '-')
			sign = -1.0f;
		(*index)++;
		error = values_calc_product(arena, tokens, count, index, &right);
		if (error != 0)
			return error;

		/* Numbers add to numbers. */
		if (term->is_number && right.is_number) {
			term->number += sign * right.number;
			continue;
		}

		/* A number and a length do not add, the number zero included; zero leaves a ratio, itself a number, as it is. */
		if (term->is_number) {
			if (term->number != 0 || !right.sum.is_ratio)
				return EINVAL;
			memset(&term->sum, 0, sizeof(term->sum));
			term->sum.is_ratio = 1;
			term->is_number = 0;
		}

		/* The same for the right side. */
		if (right.is_number) {
			if (right.number != 0 || !term->sum.is_ratio)
				return EINVAL;
			continue;
		}

		/* A ratio is a number and cannot be added to a length. */
		if (term->sum.is_ratio != right.sum.is_ratio)
			return EINVAL;

		/* Two lengths, each of which may hold a min(), max() or clamp(). */
		error = values_calc_add(arena, &term->sum, &right.sum, sign);
		if (error != 0)
			return error;
	}

	/* Succeeded: the sum is read. */
	return 0;
}

/* Reads a product: values joined by * and /, one side of each a number. */
static int
values_calc_product(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_term *term)
{
	struct values_term right;
	float factor;
	int divide;
	int error;

	/* The first value. */
	error = values_calc_value(arena, tokens, count, index, term);
	if (error != 0)
		return error;

	/* Then * or / and another value, while they follow. */
	for (;;) {
		*index = values_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM)
			break;
		if (tokens[*index].delim != '*' && tokens[*index].delim != '/')
			break;

		/* The operator, then the value after it. */
		divide = 0;
		if (tokens[*index].delim == '/')
			divide = 1;
		(*index)++;
		error = values_calc_value(arena, tokens, count, index, &right);
		if (error != 0)
			return error;

		/* Division is by a number, or a length divided by a pure px length to form a unitless ratio. */
		if (divide) {
			if (!right.is_number) {
				if (term->is_number || term->sum.has_percent || term->sum.is_ratio ||
				    right.sum.has_percent || right.sum.is_ratio || !values_calc_sum_only_px(&right.sum))
					return EINVAL;
				if (right.sum.px != 0.0f)
					factor = 1.0f / right.sum.px;
				else
					factor = signbit(right.sum.px) != 0 ? -INFINITY : INFINITY;
				if (values_calc_sum_only_px(&term->sum)) {
					term->is_number = 1;
					term->number = right.sum.px != 0.0f ? term->sum.px / right.sum.px : term->sum.px * factor;
				} else {
					values_calc_scale(&term->sum, factor);
					term->sum.is_ratio = 1;
				}
				continue;
			}
			if (right.number != 0)
				factor = 1.0f / right.number;
			else
				factor = signbit(right.number) != 0 ? -INFINITY : INFINITY;
			if (term->is_number && right.number != 0) {
				term->number /= right.number;
			} else if (term->is_number) {
				term->number *= factor;
			} else {
				values_calc_scale(&term->sum, factor);
			}

			/* The quotient is the term now. */
			continue;
		}

		/* Multiplication has a number on one side at least. */
		if (term->is_number && right.is_number) {
			term->number *= right.number;
		} else if (term->is_number) {
			values_calc_scale(&right.sum, term->number);
			*term = right;
		} else if (right.is_number) {
			values_calc_scale(&term->sum, right.number);
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: the product is read. */
	return 0;
}

/* Reads one value: a number, a constant, a percentage, a length, or a sum in parentheses or calc(). */
static int
values_calc_value(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_term *term)
{
	const struct css_token *token;
	struct css_calc *nested;
	size_t used;
	int operation;
	int is_calc;
	int error;

	/* The token past whitespace. */
	memset(term, 0, sizeof(*term));
	*index = values_skip_space(tokens, count, *index);
	if (*index >= count)
		return EINVAL;
	token = &tokens[*index];

	/* A plain number. */
	if (token->type == CSS_TOKEN_NUMBER) {
		term->is_number = 1;
		term->number = (float)token->number;
		(*index)++;

		/* Succeeded: the atomic calculation term is read. */
		return 0;
	}

	/* A constant is a number. */
	if (values_calc_constant(token, &term->number)) {
		term->is_number = 1;
		(*index)++;

		/* Succeeded: the atomic calculation term is read. */
		return 0;
	}

	/* A percentage. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		term->sum.percent = (float)token->number;
		term->sum.has_percent = 1;
		(*index)++;

		/* Succeeded: the atomic calculation term is read. */
		return 0;
	}

	/* A length. */
	if (token->type == CSS_TOKEN_DIMENSION) {
		error = css_calc_unit(token, &term->sum);
		if (error != 0)
			return error;
		(*index)++;

		/* Succeeded: the atomic calculation term is read. */
		return 0;
	}

	/* A min(), max(), clamp(), round(), mod(), rem(), hypot() or abs() inside the sum: its arguments, kept in the arena, times one. */
	operation = values_calc_operation(token);
	if (operation > CSS_CALC_SUM) {
		used = values_function_length(tokens + *index, count - *index);
		if (used < 2U || tokens[*index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;

		/* Allocates the nonlinear child in the same parse lifetime. */
		nested = wb_arena_zalloc(arena, sizeof(*nested));
		if (nested == NULL)
			return ENOMEM;

		/* Parses the complete child before publishing its arena pointer. */
		if (!values_calc_abs_alone(token, tokens + *index + 1U, used - 2U))
			return EINVAL;
		error = values_calc_arguments(arena, tokens + *index + 1U, used - 2U, operation, nested);
		if (error != 0)
			return error;

		/* A child of numbers alone is the number it picks. */
		if (nested->count == 0) {
			term->is_number = 1;
			term->number = nested->sums[0].px;
			*index += used;
			return 0;
		}

		/* Retains the validated child with its initial multiplication factor. */
		term->sum.nested = nested;
		term->sum.nested_factor = 1.0f;
		*index += used;

		/* Succeeded: the nonlinear calculation term is retained. */
		return 0;
	}

	/* A sum in parentheses, or in a nested calc(). */
	if (token->type == CSS_TOKEN_FUNCTION) {
		is_calc = css_ident_equal(token, "calc");
		if (!is_calc)
			return EINVAL;
	} else if (token->type != CSS_TOKEN_OPEN_PAREN) {
		return EINVAL;
	}

	/* The sum inside, then the closing parenthesis. */
	(*index)++;
	error = values_calc_sum(arena, tokens, count, index, term);
	if (error != 0)
		return error;

	/* Consumes the closing delimiter after a complete parenthesized sum. */
	*index = values_skip_space(tokens, count, *index);
	if (*index >= count || tokens[*index].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	(*index)++;

	/* Succeeded: the value is read. */
	return 0;
}

/* Adds a dimension to a sum in the field of its unit (the absolute units as pixels). */
int
css_calc_unit(
	const struct css_token *token,
	struct css_calc_sum *sum)
{
	float number;
	int unit;
	int found;

	/* The unit must be a length unit. */
	found = values_unit(token, &unit);
	if (!found)
		return EINVAL;
	number = (float)token->number;

	/* Its field. */
	switch (unit) {
	case CSS_DUNIT_PX:
		sum->px += number;
		break;
	case CSS_DUNIT_PT:
		sum->px += number * 96.0f / 72.0f;
		break;
	case CSS_DUNIT_PC:
		sum->px += number * 16.0f;
		break;
	case CSS_DUNIT_IN:
		sum->px += number * 96.0f;
		break;
	case CSS_DUNIT_CM:
		sum->px += number * 96.0f / 2.54f;
		break;
	case CSS_DUNIT_MM:
		sum->px += number * 96.0f / 25.4f;
		break;
	case CSS_DUNIT_Q:
		sum->px += number * 96.0f / 101.6f;
		break;
	case CSS_DUNIT_EM:
		sum->em += number;
		break;
	case CSS_DUNIT_EX:
		sum->ex += number;
		break;
	case CSS_DUNIT_CH:
		sum->ch += number;
		break;
	case CSS_DUNIT_REX:
		sum->rex += number;
		break;
	case CSS_DUNIT_CAP:
		sum->cap += number;
		break;
	case CSS_DUNIT_IC:
		sum->ic += number;
		break;
	case CSS_DUNIT_RCAP:
		sum->rcap += number;
		break;
	case CSS_DUNIT_RCH:
		sum->rch += number;
		break;
	case CSS_DUNIT_RIC:
		sum->ric += number;
		break;
	case CSS_DUNIT_REM:
		sum->rem += number;
		break;
	case CSS_DUNIT_LH:
		sum->lh += number;
		break;
	case CSS_DUNIT_RLH:
		sum->rlh += number;
		break;
	case CSS_DUNIT_VW:
		sum->vw += number;
		break;
	case CSS_DUNIT_VI:
		sum->vi += number;
		break;
	case CSS_DUNIT_VH:
		sum->vh += number;
		break;
	case CSS_DUNIT_VB:
		sum->vb += number;
		break;
	case CSS_DUNIT_VMIN:
		sum->vmin += number;
		break;
	case CSS_DUNIT_VMAX:
		sum->vmax += number;
		break;
	case CSS_DUNIT_CQW:
		sum->cqw += number;
		break;
	case CSS_DUNIT_CQH:
		sum->cqh += number;
		break;
	case CSS_DUNIT_CQI:
		sum->cqi += number;
		break;
	case CSS_DUNIT_CQB:
		sum->cqb += number;
		break;
	case CSS_DUNIT_CQMIN:
		sum->cqmin += number;
		break;
	case CSS_DUNIT_CQMAX:
		sum->cqmax += number;
		break;
	default:
		return EINVAL;
	}

	/* Succeeded: the length is in the sum. */
	return 0;
}

/* Tells whether a calc sum contains any length term or nested calc. */
static int
values_calc_sum_has_length(
	const struct css_calc_sum *sum)
{
	if (sum->px != 0.0f || sum->em != 0.0f || sum->ex != 0.0f || sum->ch != 0.0f || sum->cap != 0.0f || sum->ic != 0.0f ||
	    sum->rem != 0.0f || sum->rex != 0.0f || sum->rcap != 0.0f || sum->rch != 0.0f || sum->ric != 0.0f ||
	    sum->lh != 0.0f || sum->rlh != 0.0f || sum->vw != 0.0f || sum->vh != 0.0f ||
	    sum->vi != 0.0f || sum->vb != 0.0f || sum->vmin != 0.0f || sum->vmax != 0.0f ||
	    sum->cqw != 0.0f || sum->cqh != 0.0f || sum->cqi != 0.0f || sum->cqb != 0.0f ||
	    sum->cqmin != 0.0f || sum->cqmax != 0.0f || sum->nested != NULL)
		return 1;
	return 0;
}

/* Tells whether a calc sum has only a px component and no relative lengths or nested calc. */
static int
values_calc_sum_only_px(
	const struct css_calc_sum *sum)
{
	if (sum->em != 0.0f || sum->ex != 0.0f || sum->ch != 0.0f || sum->cap != 0.0f || sum->ic != 0.0f || sum->rem != 0.0f ||
	    sum->rex != 0.0f || sum->rcap != 0.0f || sum->rch != 0.0f || sum->ric != 0.0f ||
	    sum->lh != 0.0f || sum->rlh != 0.0f || sum->vw != 0.0f || sum->vh != 0.0f ||
	    sum->vi != 0.0f || sum->vb != 0.0f || sum->vmin != 0.0f || sum->vmax != 0.0f ||
	    sum->cqw != 0.0f || sum->cqh != 0.0f || sum->cqi != 0.0f || sum->cqb != 0.0f ||
	    sum->cqmin != 0.0f || sum->cqmax != 0.0f || sum->nested != NULL)
		return 0;
	return 1;
}

/*
 * Multiplies every field of a sum by a factor.  Only the units the sum
 * holds are multiplied (a field of zero is a unit it lacks), so an
 * infinity or NaN leaves the others zero; a sum of zero becomes zero
 * times the factor.
 */
static void
values_calc_scale(
	struct css_calc_sum *sum,
	float factor)
{
	int held;

	/* Each kind of length; a percentage kept at zero still counts. */
	held = sum->nested != NULL || sum->has_percent;
	if (sum->has_percent && sum->percent == 0)
		sum->percent = 0 * factor;
	sum->px = values_calc_times(sum->px, factor, &held);
	sum->percent = values_calc_times(sum->percent, factor, &held);
	sum->em = values_calc_times(sum->em, factor, &held);
	sum->ex = values_calc_times(sum->ex, factor, &held);
	sum->ch = values_calc_times(sum->ch, factor, &held);
	sum->cap = values_calc_times(sum->cap, factor, &held);
	sum->ic = values_calc_times(sum->ic, factor, &held);
	sum->rem = values_calc_times(sum->rem, factor, &held);
	sum->rex = values_calc_times(sum->rex, factor, &held);
	sum->rcap = values_calc_times(sum->rcap, factor, &held);
	sum->rch = values_calc_times(sum->rch, factor, &held);
	sum->ric = values_calc_times(sum->ric, factor, &held);
	sum->lh = values_calc_times(sum->lh, factor, &held);
	sum->rlh = values_calc_times(sum->rlh, factor, &held);
	sum->vw = values_calc_times(sum->vw, factor, &held);
	sum->vh = values_calc_times(sum->vh, factor, &held);
	sum->vi = values_calc_times(sum->vi, factor, &held);
	sum->vb = values_calc_times(sum->vb, factor, &held);
	sum->vmin = values_calc_times(sum->vmin, factor, &held);
	sum->vmax = values_calc_times(sum->vmax, factor, &held);
	sum->cqw = values_calc_times(sum->cqw, factor, &held);
	sum->cqh = values_calc_times(sum->cqh, factor, &held);
	sum->cqi = values_calc_times(sum->cqi, factor, &held);
	sum->cqb = values_calc_times(sum->cqb, factor, &held);
	sum->cqmin = values_calc_times(sum->cqmin, factor, &held);
	sum->cqmax = values_calc_times(sum->cqmax, factor, &held);
	if (!held)
		sum->px = 0 * factor;

	/* And the function's factor. */
	sum->nested_factor *= factor;
}

/* Multiplies one field of a sum by a factor unless it is zero (a unit the sum lacks), noting a field it holds. */
static float
values_calc_times(
	float field,
	float factor,
	int *held)
{
	if (field == 0)
		return field;
	*held = 1;
	return field * factor;
}

/* Parses a legacy -webkit-column-break-* shorthand into its standard break-* longhand. */
static int
values_webkit_column_break(
	int property,
	int inside,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value value;
	int keyword;

	/* Accepts a single identifier keyword. */
	if (count != 1U || tokens[0].type != CSS_TOKEN_IDENT)
		return EINVAL;

	/* Maps the legacy keyword to the corresponding break-* keyword index. */
	if (css_ident_equal(&tokens[0], "auto")) {
		keyword = 0;
	} else if (css_ident_equal(&tokens[0], "avoid")) {
		keyword = 1;
	} else if (!inside && css_ident_equal(&tokens[0], "always")) {
		keyword = 10;
	} else {
		return EINVAL;
	}

	/* Emits the mapped standard break-* declaration. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = keyword;
	values_add(out, made, property, &value);

	/* Reports a valid legacy column-break shorthand. */
	return 0;
}

/* Parses the columns shorthand: a column-width and a column-count in either order, each of which may be auto. */
static int
values_columns(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value width;
	struct css_value number;
	struct css_value part;
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int have_width;
	int have_count;
	int autos;
	int error;

	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2)
		return EINVAL;
	memset(&width, 0, sizeof(width));
	memset(&number, 0, sizeof(number));
	width.kind = CSS_VALUE_LENGTH;
	width.unit = CSS_DUNIT_PX;
	number.kind = CSS_VALUE_NUMBER;
	have_width = 0;
	have_count = 0;
	autos = 0;
	for (index = 0; index < components; index++) {
		if (lengths[index] == 1U && tokens[starts[index]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[starts[index]], "auto")) {
			autos++;
			continue;
		}
		if (lengths[index] == 1U && tokens[starts[index]].type == CSS_TOKEN_NUMBER) {
			error = values_single(parse, CSS_PROP_COLUMN_COUNT, tokens + starts[index], lengths[index], &part);
			if (error != 0 || have_count)
				return EINVAL;
			number = part;
			have_count = 1;
			continue;
		}
		error = values_single(parse, CSS_PROP_COLUMN_WIDTH, tokens + starts[index], lengths[index], &part);
		if (error != 0 || have_width)
			return EINVAL;
		width = part;
		have_width = 1;
	}

	/* An auto fills a side that has none; there are no more autos than the sides left. */
	if (autos > 2 - have_width - have_count)
		return EINVAL;
	values_add(out, made, CSS_PROP_COLUMN_WIDTH, &width);
	values_add(out, made, CSS_PROP_COLUMN_COUNT, &number);
	return 0;
}

/*
 * Adds (sign 1) or subtracts (sign -1) one sum to or from another.  When
 * both hold a min(), max() or clamp(), the two functions become the
 * arguments of a calculation that adds them (in the arena), which the
 * sum holds times one.
 */
static int
values_calc_add(
	struct wb_arena *arena,
	struct css_calc_sum *sum,
	const struct css_calc_sum *other,
	float sign)
{
	struct css_calc *both;

	/* The other's function, when it has one, becomes the sum's. */
	if (other->nested != NULL && sum->nested == NULL) {
		/* Retains the arena child and applies the addition sign to its factor. */
		sum->nested = other->nested;
		sum->nested_factor = sign * other->nested_factor;
	} else if (other->nested != NULL) {
		/* A sum holds one function: the two, each times its factor, are added in a calculation of their own. */
		both = wb_arena_zalloc(arena, sizeof(*both));
		if (both == NULL)
			return ENOMEM;
		both->operation = CSS_CALC_SUM;
		both->count = 2U;
		both->sums[0].nested = sum->nested;
		both->sums[0].nested_factor = sum->nested_factor;
		both->sums[1].nested = other->nested;
		both->sums[1].nested_factor = sign * other->nested_factor;
		sum->nested = both;
		sum->nested_factor = 1.0f;
	}

	/* Each kind of length. */
	sum->px += sign * other->px;
	sum->percent += sign * other->percent;
	sum->em += sign * other->em;
	sum->ex += sign * other->ex;
	sum->ch += sign * other->ch;
	sum->cap += sign * other->cap;
	sum->ic += sign * other->ic;
	sum->rem += sign * other->rem;
	sum->rex += sign * other->rex;
	sum->rcap += sign * other->rcap;
	sum->rch += sign * other->rch;
	sum->ric += sign * other->ric;
	sum->lh += sign * other->lh;
	sum->rlh += sign * other->rlh;
	sum->vw += sign * other->vw;
	sum->vh += sign * other->vh;
	sum->vi += sign * other->vi;
	sum->vb += sign * other->vb;
	sum->vmin += sign * other->vmin;
	sum->vmax += sign * other->vmax;
	sum->cqw += sign * other->cqw;
	sum->cqh += sign * other->cqh;
	sum->cqi += sign * other->cqi;
	sum->cqb += sign * other->cqb;
	sum->cqmin += sign * other->cqmin;
	sum->cqmax += sign * other->cqmax;

	/* Zero coefficients do not erase a percentage's contribution to the linear type. */
	if (other->has_percent)
		sum->has_percent = 1;

	/* Succeeded: the sums are added. */
	return 0;
}

/*
 * Tells whether a calculation holds a percentage anywhere: a direct one
 * (even with a zero coefficient) or inside a min(), max() or clamp().
 */
static int
values_calc_has_percent(
	const struct css_calc *calc)
{
	size_t index;
	int found;

	/* Each argument's sum. */
	for (index = 0; index < calc->count; index++) {
		if (calc->sums[index].has_percent || calc->sums[index].percent != 0.0f)
			return 1;
		if (calc->sums[index].nested != NULL) {
			found = values_calc_has_percent(calc->sums[index].nested);
			if (found)
				return 1;
		}
	}

	/* No percentage at all. */
	return 0;
}

/*
 * Evaluates a whole calc(), min(), max() or clamp() (from its name to its
 * closing parenthesis) of numbers, percentages, angles or times into one value.
 */
static int
values_fixed_calc(
	const struct css_token *tokens,
	size_t count,
	struct values_fixed *out)
{
	int error;

	/* A whole math function. */
	if (count < 2U || tokens[0].type != CSS_TOKEN_FUNCTION || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	error = values_fixed_evaluate(tokens, count, out);
	if (error != 0)
		return error;

	/*
	 * At the top level a NaN reads as zero, and an infinity or a number past a float's range as the greatest finite
	 * float of its sign (the callers keep the value in a float).
	 */
	if (isnan(out->value))
		out->value = 0.0;
	else if (out->value > FLT_MAX)
		out->value = FLT_MAX;
	else if (out->value < -FLT_MAX)
		out->value = -FLT_MAX;
	return 0;
}

/*
 * Reads a calculation's arguments (the tokens inside its parentheses):
 * one sum for calc(), one to three separated by commas for min() and
 * max(), three for clamp().  All of them have one type.
 */
static int
values_fixed_arguments(
	const struct css_token *tokens,
	size_t count,
	int operation,
	struct values_fixed *out)
{
	struct values_fixed argument[VALUES_FIXED_ARGUMENTS];
	size_t index;
	size_t made;
	size_t each;
	int is_none[VALUES_FIXED_ARGUMENTS];
	int have_type;
	int first_type;
	double result;

	/* Each argument in turn. */
	index = 0;
	made = 0;
	have_type = 0;
	first_type = 0;
	memset(is_none, 0, sizeof(is_none));
	for (;;) {
		/* Too many arguments spoil the calculation. */
		if (made >= VALUES_FIXED_ARGUMENTS)
			return EINVAL;

		/* clamp() allows bare none for its lower or upper bound, never for its preferred value. */
		if (operation == CSS_CALC_CLAMP && (made == 0U || made == 2U) &&
		    values_argument_none(tokens, count, &index)) {
			is_none[made] = 1;
			memset(&argument[made], 0, sizeof(argument[made]));
			made++;
			index = values_skip_space(tokens, count, index);
			if (index >= count)
				break;
			if (tokens[index].type != CSS_TOKEN_COMMA)
				return EINVAL;
			index++;
			continue;
		}

		if (values_fixed_sum(tokens, count, &index, &argument[made]) != 0)
			return EINVAL;

		/* Non-none arguments all share one type. */
		if (!have_type) {
			first_type = argument[made].type;
			have_type = 1;
		} else if (argument[made].type != first_type) {
			return EINVAL;
		}
		made++;

		/* A comma before the next argument, or the end. */
		index = values_skip_space(tokens, count, index);
		if (index >= count)
			break;
		if (tokens[index].type != CSS_TOKEN_COMMA || operation == CSS_CALC_SUM)
			return EINVAL;
		index++;
	}

	/* clamp() takes three, with a non-none preferred value. */
	if (operation == CSS_CALC_CLAMP && (made != 3U || is_none[1]))
		return EINVAL;
	if (!have_type)
		return EINVAL;

	/* The value the function picks. */
	result = argument[0].value;
	if (operation == CSS_CALC_MIN) {
		for (each = 1; each < made; each++) {
			if (argument[each].value < result)
				result = argument[each].value;
		}
	} else if (operation == CSS_CALC_MAX) {
		for (each = 1; each < made; each++) {
			if (argument[each].value > result)
				result = argument[each].value;
		}
	} else if (operation == CSS_CALC_CLAMP) {
		result = argument[1].value;
		if (!is_none[2] && result > argument[2].value)
			result = argument[2].value;
		if (!is_none[0] && result < argument[0].value)
			result = argument[0].value;
	}

	/* A NaN in any non-none argument makes the result NaN. */
	for (each = 0; each < made; each++) {
		if (!is_none[each] && isnan(argument[each].value))
			result = argument[each].value;
	}

	/* Succeeded: the arguments are read. */
	out->type = first_type;
	out->value = result;
	return 0;
}

/* Reads a sum: products joined by + and -, all of one type. */
static int
values_fixed_sum(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_fixed *out)
{
	struct values_fixed right;
	double sign;
	int error;

	/* The first product. */
	error = values_fixed_product(tokens, count, index, out);
	if (error != 0)
		return error;

	/* Then + or - and another product, while they follow. */
	for (;;) {
		*index = values_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM)
			break;
		if (tokens[*index].delim != '+' && tokens[*index].delim != '-')
			break;
		sign = 1.0;
		if (tokens[*index].delim == '-')
			sign = -1.0;
		(*index)++;
		error = values_fixed_product(tokens, count, index, &right);
		if (error != 0)
			return error;

		/* Only values of one type add up. */
		if (right.type != out->type)
			return EINVAL;
		out->value += sign * right.value;
	}

	/* Succeeded: the sum is read. */
	return 0;
}

/* Reads a product: values joined by * and /, one side of each a number. */
static int
values_fixed_product(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_fixed *out)
{
	struct values_fixed right;
	int divide;
	int error;

	/* The first value. */
	error = values_fixed_value(tokens, count, index, out);
	if (error != 0)
		return error;

	/* Then * or / and another value, while they follow. */
	for (;;) {
		*index = values_skip_space(tokens, count, *index);
		if (*index >= count || tokens[*index].type != CSS_TOKEN_DELIM)
			break;
		if (tokens[*index].delim != '*' && tokens[*index].delim != '/')
			break;
		divide = 0;
		if (tokens[*index].delim == '/')
			divide = 1;
		(*index)++;
		error = values_fixed_value(tokens, count, index, &right);
		if (error != 0)
			return error;

		/*
		 * Division is by a number, or by a value of the same type, which leaves a number; by zero it gives an
		 * infinity of the signs' sign, or NaN for zero by zero.
		 */
		if (divide) {
			if (right.type != VALUES_FIXED_NUMBER && right.type != out->type)
				return EINVAL;
			if (right.type != VALUES_FIXED_NUMBER)
				out->type = VALUES_FIXED_NUMBER;
			if (right.value != 0.0f)
				out->value /= right.value;
			else if (out->value == 0.0f || isnan(out->value))
				out->value = NAN;
			else
				out->value = (signbit(out->value) != 0) == (signbit(right.value) != 0) ? INFINITY : -INFINITY;
			continue;
		}

		/* Multiplication has a number on one side at least; the other side's type stays. */
		if (out->type == VALUES_FIXED_NUMBER) {
			out->type = right.type;
			out->value *= right.value;
		} else if (right.type == VALUES_FIXED_NUMBER) {
			out->value *= right.value;
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: the product is read. */
	return 0;
}

/*
 * Reads one value: a number, a constant (e, pi, infinity, -infinity or
 * NaN), a percentage, an angle, a time, or a sum in parentheses, calc(),
 * min(), max() or clamp().
 */
static int
values_fixed_value(
	const struct css_token *tokens,
	size_t count,
	size_t *index,
	struct values_fixed *out)
{
	const struct css_token *token;
	size_t used;
	float number;
	float constant;
	int operation;
	int named;
	int error;

	/* The token past whitespace. */
	*index = values_skip_space(tokens, count, *index);
	if (*index >= count)
		return EINVAL;
	token = &tokens[*index];

	/* A plain number. */
	if (token->type == CSS_TOKEN_NUMBER) {
		out->type = VALUES_FIXED_NUMBER;
		out->value = token->number;
		(*index)++;
		return 0;
	}

	/* A constant is a number. */
	if (values_calc_constant(token, &constant)) {
		out->type = VALUES_FIXED_NUMBER;
		out->value = constant;
		(*index)++;
		return 0;
	}

	/* A percentage. */
	if (token->type == CSS_TOKEN_PERCENTAGE) {
		out->type = VALUES_FIXED_PERCENT;
		out->value = token->number;
		(*index)++;
		return 0;
	}

	/* An angle or a time; any other unit spoils the calculation. */
	if (token->type == CSS_TOKEN_DIMENSION) {
		if (values_time_token(token, &number)) {
			out->type = VALUES_FIXED_TIME;
			out->value = number;
			(*index)++;
			return 0;
		}
		if (values_angle(token, &number) == 0) {
			out->type = VALUES_FIXED_ANGLE;
			out->value = number;
			(*index)++;
			return 0;
		}
		named = values_resolution_token(token, &out->value);
		if (named) {
			out->type = VALUES_FIXED_RESOLUTION;
			(*index)++;
			return 0;
		}
		if (!values_fixed_length(token, &out->value))
			return EINVAL;
		out->type = VALUES_FIXED_LENGTH;
		(*index)++;
		return 0;
	}

	/* A min(), max() or clamp() inside the sum. */
	if (token->type == CSS_TOKEN_FUNCTION) {
		operation = -1;
		named = css_ident_equal(token, "min");
		if (named)
			operation = CSS_CALC_MIN;
		named = css_ident_equal(token, "max");
		if (named)
			operation = CSS_CALC_MAX;
		named = css_ident_equal(token, "clamp");
		if (named)
			operation = CSS_CALC_CLAMP;
		if (operation >= 0) {
			used = values_function_length(tokens + *index, count - *index);
			if (used < 2U || tokens[*index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
				return EINVAL;
			error = values_fixed_arguments(tokens + *index + 1U, used - 2U, operation, out);
			if (error != 0)
				return error;
			*index += used;
			return 0;
		}

		/* round(), mod(), sin() and the other math functions. */
		if (values_math_extended(token)) {
			used = values_function_length(tokens + *index, count - *index);
			if (used < 2U || tokens[*index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN)
				return EINVAL;
			error = values_fixed_math(tokens + *index, used, out);
			if (error != 0)
				return error;
			*index += used;
			return 0;
		}

		/* Only calc() is left. */
		named = css_ident_equal(token, "calc");
		if (!named)
			named = css_ident_equal(token, "-webkit-calc");
		if (!named)
			return EINVAL;
	} else if (token->type != CSS_TOKEN_OPEN_PAREN) {
		return EINVAL;
	}

	/* The sum inside, then the closing parenthesis. */
	(*index)++;
	error = values_fixed_sum(tokens, count, index, out);
	if (error != 0)
		return error;
	*index = values_skip_space(tokens, count, *index);
	if (*index >= count || tokens[*index].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	(*index)++;

	/* Succeeded: the value is read. */
	return 0;
}

/*
 * Evaluates a whole math function or parenthesized sum (from its first token to its closing parenthesis) of
 * numbers, percentages, angles, times and absolute lengths into one value, keeping a NaN or an infinity.
 */
static int
values_fixed_evaluate(
	const struct css_token *tokens,
	size_t count,
	struct values_fixed *out)
{
	size_t index;
	int error;

	/* One sum that takes every token. */
	index = 0;
	error = values_fixed_sum(tokens, count, &index, out);
	if (error != 0)
		return error;
	index = values_skip_space(tokens, count, index);
	if (index != count)
		return EINVAL;
	return 0;
}

/* Reads a length in an absolute unit into pixels, and tells whether it is one. */
static int
values_fixed_length(
	const struct css_token *token,
	double *pixels)
{
	int unit;

	if (!values_unit(token, &unit))
		return 0;
	switch (unit) {
	case CSS_DUNIT_PX:
		*pixels = token->number;
		return 1;
	case CSS_DUNIT_PT:
		*pixels = token->number * 96.0 / 72.0;
		return 1;
	case CSS_DUNIT_PC:
		*pixels = token->number * 16.0;
		return 1;
	case CSS_DUNIT_IN:
		*pixels = token->number * 96.0;
		return 1;
	case CSS_DUNIT_CM:
		*pixels = token->number * 96.0 / 2.54;
		return 1;
	case CSS_DUNIT_MM:
		*pixels = token->number * 96.0 / 25.4;
		return 1;
	case CSS_DUNIT_Q:
		*pixels = token->number * 96.0 / 101.6;
		return 1;
	default:
		return 0;
	}
}

/* Reads a resolution dimension token into dppx, returning whether it is a resolution unit. */
static int
values_resolution_token(
	const struct css_token *token,
	double *dppx)
{
	int error;

	/* Converts the resolution token via the shared CSS resolution helper. */
	error = css_resolution_unit(token, dppx);
	return error == 0;
}

/* The math functions other than calc(), min(), max() and clamp(). */
static const char *const values_math_names[] = {
	"round", "mod", "rem", "abs", "sign", "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "pow", "sqrt",
	"hypot", "log", "exp", "progress", NULL
};

/* Tells whether a token is the name of round(), mod(), sin() or another math function past calc()'s four. */
static int
values_math_extended(
	const struct css_token *token)
{
	size_t index;

	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;
	for (index = 0; values_math_names[index] != NULL; index++) {
		if (css_ident_equal(token, values_math_names[index]))
			return 1;
	}
	return 0;
}

/*
 * Tells whether a token names any CSS math function (calc, -webkit-calc, min,
 * max, clamp, or any extended math function in values_math_names).
 */
int
css_is_math_function(
	const struct css_token *token)
{
	int matched;

	/* Only a function token can name a math function. */
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;

	/* Checks the extended math functions shared with value evaluation. */
	matched = values_math_extended(token);
	if (matched)
		return 1;

	/* Checks the core comparison and calculation functions. */
	matched = css_ident_equal(token, "calc");
	if (matched)
		return 1;
	matched = css_ident_equal(token, "-webkit-calc");
	if (matched)
		return 1;
	matched = css_ident_equal(token, "min");
	if (matched)
		return 1;
	matched = css_ident_equal(token, "max");
	if (matched)
		return 1;
	matched = css_ident_equal(token, "clamp");
	if (matched)
		return 1;

	/* Not a recognized math function. */
	return 0;
}

/* The value of pi, for the trigonometric functions. */
#define VALUES_PI 3.14159265358979323846

/* The zero of a value's sign. */
static double
values_signed_zero(
	double value)
{
	if (signbit(value) != 0)
		return -0.0;
	return 0.0;
}

/* Parses a round() strategy keyword (nearest, up, down or to-zero); returns 1 if matched. */
static int
values_round_strategy(
	const struct css_token *token,
	int *strategy)
{
	if (css_ident_equal(token, "nearest")) {
		*strategy = VALUES_ROUND_NEAREST;
		return 1;
	}
	if (css_ident_equal(token, "up")) {
		*strategy = VALUES_ROUND_UP;
		return 1;
	}
	if (css_ident_equal(token, "down")) {
		*strategy = VALUES_ROUND_DOWN;
		return 1;
	}
	if (css_ident_equal(token, "to-zero")) {
		*strategy = VALUES_ROUND_TO_ZERO;
		return 1;
	}
	return 0;
}

/* Rounds a value to a multiple of a step as round() does, with its rules for zero, infinities and NaN. */
double
css_math_round(
	int strategy,
	double value,
	double step)
{
	double lower;
	double upper;

	if (step == 0.0 || isnan(value) || isnan(step) || (isinf(value) && isinf(step)))
		return NAN;
	if (isinf(value))
		return value;

	/* An infinite step: the multiples are zero and the infinity of the direction. */
	if (isinf(step)) {
		if (strategy == VALUES_ROUND_UP && value > 0.0)
			return INFINITY;
		if (strategy == VALUES_ROUND_DOWN && value < 0.0)
			return -INFINITY;
		return values_signed_zero(value);
	}
	step = fabs(step);
	lower = floor(value / step) * step;
	upper = ceil(value / step) * step;
	if (lower == upper)
		return lower;
	if (strategy == VALUES_ROUND_UP)
		return upper;
	if (strategy == VALUES_ROUND_DOWN)
		return lower;
	if (strategy == VALUES_ROUND_TO_ZERO) {
		if (fabs(lower) < fabs(upper))
			return lower;
		return upper;
	}
	if (value - lower < upper - value)
		return lower;
	return upper;
}

/* Evaluates CSS mod() (is_mod nonzero) or rem() (is_mod zero) over two scalars. */
double
css_math_modulo(
	int is_mod,
	double first,
	double second)
{
	double result;

	if (second == 0.0 || isinf(first) || isnan(first) || isnan(second))
		return NAN;
	if (isinf(second)) {
		/* An infinite divisor leaves the dividend, except that mod() needs the signs to agree. */
		if (is_mod && (signbit(first) != 0) != (signbit(second) != 0))
			return NAN;
		return first;
	}
	result = fmod(first, second);
	if (is_mod && result != 0.0 && (result < 0.0) != (second < 0.0))
		result += second;
	return result;
}

/*
 * Reads what round() may name first (its strategy and a comma) and the arguments of a math function, separated by
 * commas, from after its name to its closing parenthesis.  Returns the number of arguments in made.
 */
static int
values_fixed_math_arguments(
	const struct css_token *tokens,
	size_t count,
	int *strategy,
	struct values_fixed *argument,
	size_t *made)
{
	size_t index;
	size_t end;

	/* round() may name its strategy first. */
	end = count - 1U;
	index = values_skip_space(tokens, end, 1);
	*strategy = -1;
	if (css_ident_equal(&tokens[0], "round") && index < end && tokens[index].type == CSS_TOKEN_IDENT &&
	    values_round_strategy(&tokens[index], strategy)) {
		index = values_skip_space(tokens, end, index + 1U);
		if (index >= end || tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		index++;
	}
	if (*strategy < 0)
		*strategy = VALUES_ROUND_NEAREST;

	/* The arguments, separated by commas. */
	*made = 0;
	for (;;) {
		if (*made >= VALUES_FIXED_ARGUMENTS)
			return EINVAL;
		if (values_fixed_sum(tokens, end, &index, &argument[*made]) != 0)
			return EINVAL;
		(*made)++;
		index = values_skip_space(tokens, end, index);
		if (index >= end)
			break;
		if (tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		index++;
	}
	return 0;
}

/* Evaluates mod() and rem(): two values of one type. */
static int
values_fixed_modulo(
	const struct css_token *name,
	const struct values_fixed *argument,
	size_t made,
	struct values_fixed *out)
{
	if (made != 2U || argument[1].type != argument[0].type)
		return EINVAL;
	out->type = argument[0].type;
	out->value = css_math_modulo(css_ident_equal(name, "mod"), argument[0].value, argument[1].value);
	return 0;
}

/* Evaluates abs(), sign() and hypot(): abs() and hypot() keep the type, sign() makes a number. */
static int
values_fixed_magnitude(
	const struct css_token *name,
	const struct values_fixed *argument,
	size_t made,
	struct values_fixed *out)
{
	size_t each;
	double first;

	first = argument[0].value;
	out->type = argument[0].type;
	if (css_ident_equal(name, "hypot")) {
		/* Values of one type. */
		out->value = 0.0;
		for (each = 0; each < made; each++) {
			if (argument[each].type != argument[0].type)
				return EINVAL;
			out->value = hypot(out->value, argument[each].value);
		}
		return 0;
	}
	if (made != 1U)
		return EINVAL;
	if (css_ident_equal(name, "abs")) {
		out->value = fabs(first);
		return 0;
	}

	/* sign() is one, minus one, or the zero or NaN it was given. */
	out->type = VALUES_FIXED_NUMBER;
	if (first > 0.0)
		out->value = 1.0;
	else if (first < 0.0)
		out->value = -1.0;
	else
		out->value = first;
	return 0;
}

/* Evaluates sin(), cos(), tan(), asin(), acos(), atan() and atan2(). */
static int
values_fixed_trigonometric(
	const struct css_token *name,
	const struct values_fixed *argument,
	size_t made,
	struct values_fixed *out)
{
	double first;

	first = argument[0].value;

	/* atan2(): two values of one type make an angle. */
	if (css_ident_equal(name, "atan2")) {
		if (made != 2U || argument[1].type != argument[0].type)
			return EINVAL;
		out->type = VALUES_FIXED_ANGLE;
		out->value = atan2(first, argument[1].value) * 180.0 / VALUES_PI;
		return 0;
	}
	if (made != 1U)
		return EINVAL;

	/* sin(), cos() and tan() of a number of radians or an angle make a number. */
	if (css_ident_equal(name, "sin") || css_ident_equal(name, "cos") || css_ident_equal(name, "tan")) {
		if (argument[0].type != VALUES_FIXED_NUMBER && argument[0].type != VALUES_FIXED_ANGLE)
			return EINVAL;
		if (argument[0].type == VALUES_FIXED_ANGLE)
			first = first * VALUES_PI / 180.0;
		out->type = VALUES_FIXED_NUMBER;
		if (css_ident_equal(name, "sin"))
			out->value = sin(first);
		else if (css_ident_equal(name, "cos"))
			out->value = cos(first);
		else
			out->value = tan(first);
		return 0;
	}

	/* asin(), acos() and atan() of a number make an angle. */
	if (argument[0].type != VALUES_FIXED_NUMBER)
		return EINVAL;
	out->type = VALUES_FIXED_ANGLE;
	if (css_ident_equal(name, "asin"))
		out->value = asin(first) * 180.0 / VALUES_PI;
	else if (css_ident_equal(name, "acos"))
		out->value = acos(first) * 180.0 / VALUES_PI;
	else
		out->value = atan(first) * 180.0 / VALUES_PI;
	return 0;
}

/* Evaluates pow(), sqrt(), log() and exp(): numbers alone. */
static int
values_fixed_exponential(
	const struct css_token *name,
	const struct values_fixed *argument,
	size_t made,
	struct values_fixed *out)
{
	size_t each;
	double first;

	for (each = 0; each < made; each++) {
		if (argument[each].type != VALUES_FIXED_NUMBER)
			return EINVAL;
	}
	first = argument[0].value;
	out->type = VALUES_FIXED_NUMBER;
	if (css_ident_equal(name, "pow")) {
		if (made != 2U)
			return EINVAL;
		out->value = pow(first, argument[1].value);
		return 0;
	}
	if (css_ident_equal(name, "log")) {
		if (made > 2U)
			return EINVAL;
		if (made == 2U)
			out->value = log(first) / log(argument[1].value);
		else
			out->value = log(first);
		return 0;
	}
	if (made != 1U)
		return EINVAL;
	if (css_ident_equal(name, "sqrt"))
		out->value = sqrt(first);
	else
		out->value = exp(first);
	return 0;
}

/*
 * Evaluates round(), mod(), rem(), abs(), sign(), the trigonometric functions, pow(), sqrt(), hypot(), log(),
 * exp() or progress() (from its name to its closing parenthesis).
 */
static int
values_fixed_math(
	const struct css_token *tokens,
	size_t count,
	struct values_fixed *out)
{
	struct values_fixed argument[VALUES_FIXED_ARGUMENTS];
	const struct css_token *name;
	size_t made;
	int strategy;

	name = &tokens[0];
	if (values_fixed_math_arguments(tokens, count, &strategy, argument, &made) != 0)
		return EINVAL;

	/* round(): a step of the value's type, which a number may leave out (one). */
	if (css_ident_equal(name, "round")) {
		out->type = argument[0].type;
		if (made == 1U && argument[0].type == VALUES_FIXED_NUMBER)
			out->value = css_math_round(strategy, argument[0].value, 1.0);
		else if (made == 2U && argument[1].type == argument[0].type)
			out->value = css_math_round(strategy, argument[0].value, argument[1].value);
		else
			return EINVAL;
		return 0;
	}
	if (css_ident_equal(name, "mod") || css_ident_equal(name, "rem"))
		return values_fixed_modulo(name, argument, made, out);
	if (css_ident_equal(name, "abs") || css_ident_equal(name, "sign") || css_ident_equal(name, "hypot"))
		return values_fixed_magnitude(name, argument, made, out);

	/* progress(): how far of the way from the second to the third the first is, three values of one type. */
	if (css_ident_equal(name, "progress")) {
		if (made != 3U || argument[1].type != argument[0].type || argument[2].type != argument[0].type)
			return EINVAL;
		out->type = VALUES_FIXED_NUMBER;
		out->value = (argument[0].value - argument[1].value) / (argument[2].value - argument[1].value);
		return 0;
	}
	if (css_ident_equal(name, "sin") || css_ident_equal(name, "cos") || css_ident_equal(name, "tan") ||
	    css_ident_equal(name, "asin") || css_ident_equal(name, "acos") || css_ident_equal(name, "atan") ||
	    css_ident_equal(name, "atan2"))
		return values_fixed_trigonometric(name, argument, made, out);
	return values_fixed_exponential(name, argument, made, out);
}

/*
 * Tells whether a math function's tokens hold what only the evaluation of its whole calculation reads: round() or
 * another function past calc()'s four, or a division by something that may have a unit.
 */
static int
values_math_needs(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t next;

	for (index = 0; index < count; index++) {
		if (values_math_extended(&tokens[index]))
			return 1;
		if (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			next = values_skip_space(tokens, count, index + 1U);
			if (next < count && (tokens[next].type == CSS_TOKEN_DIMENSION || tokens[next].type == CSS_TOKEN_PERCENTAGE ||
			    tokens[next].type == CSS_TOKEN_OPEN_PAREN || tokens[next].type == CSS_TOKEN_FUNCTION))
				return 1;
		}
	}
	return 0;
}

/*
 * Writes the tokens of a value that is not finite: the constant, times one of the unit when it has one.
 * Returns the new count of tokens written.
 */
static size_t
values_math_put_constant(
	const struct css_token *base,
	const struct values_fixed *fixed,
	struct css_token *out,
	size_t made)
{
	static const uint16_t infinity[] = { 'i', 'n', 'f', 'i', 'n', 'i', 't', 'y' };
	static const uint16_t negative_infinity[] = { '-', 'i', 'n', 'f', 'i', 'n', 'i', 't', 'y' };
	static const uint16_t not_number[] = { 'N', 'a', 'N' };
	static const uint16_t px[] = { 'p', 'x' };
	static const uint16_t deg[] = { 'd', 'e', 'g' };
	static const uint16_t seconds[] = { 's' };
	static const uint16_t dppx[] = { 'd', 'p', 'p', 'x' };
	struct css_token token;

	token = *base;
	token.synthesized = 1;
	token.type = CSS_TOKEN_IDENT;
	if (isnan(fixed->value)) {
		token.text = not_number;
		token.length = 3;
	} else if (fixed->value > 0.0) {
		token.text = infinity;
		token.length = 8;
	} else {
		token.text = negative_infinity;
		token.length = 9;
	}
	out[made++] = token;
	if (fixed->type == VALUES_FIXED_NUMBER)
		return made;

	/* Times one of the unit. */
	token = *base;
	token.synthesized = 1;
	token.type = CSS_TOKEN_DELIM;
	token.delim = '*';
	out[made++] = token;
	token = *base;
	token.synthesized = 1;
	token.number = 1.0;
	token.integer = 1;
	if (fixed->type == VALUES_FIXED_PERCENT) {
		token.type = CSS_TOKEN_PERCENTAGE;
	} else if (fixed->type == VALUES_FIXED_LENGTH) {
		token.type = CSS_TOKEN_DIMENSION;
		token.text = px;
		token.length = 2;
	} else if (fixed->type == VALUES_FIXED_ANGLE) {
		token.type = CSS_TOKEN_DIMENSION;
		token.text = deg;
		token.length = 3;
	} else if (fixed->type == VALUES_FIXED_RESOLUTION) {
		token.type = CSS_TOKEN_DIMENSION;
		token.text = dppx;
		token.length = 4;
	} else {
		token.type = CSS_TOKEN_DIMENSION;
		token.text = seconds;
		token.length = 1;
	}
	out[made++] = token;
	return made;
}

/*
 * Writes the tokens a calculated value stands for in place of a math function: calc() of it at the top, the value
 * alone inside another calculation (in parentheses when it is not finite, as a constant times one of its unit).
 * Returns the new count of tokens written.
 */
static size_t
values_math_put(
	const struct css_token *span,
	size_t used,
	const struct values_fixed *fixed,
	int nested,
	struct css_token *out,
	size_t made)
{
	static const uint16_t calc_name[] = { 'c', 'a', 'l', 'c' };
	static const uint16_t px[] = { 'p', 'x' };
	static const uint16_t deg[] = { 'd', 'e', 'g' };
	static const uint16_t seconds[] = { 's' };
	static const uint16_t dppx[] = { 'd', 'p', 'p', 'x' };
	struct css_token base;
	struct css_token token;
	int finite;
	int wrap;

	/* The tokens stand where the function was written. */
	memset(&base, 0, sizeof(base));
	base.source_start = span[0].source_start;
	base.source_end = span[used - 1U].source_end;
	finite = isfinite(fixed->value);
	wrap = !nested || !finite;
	if (wrap) {
		token = base;
		token.synthesized = 1;
		if (nested) {
			token.type = CSS_TOKEN_OPEN_PAREN;
		} else {
			token.type = CSS_TOKEN_FUNCTION;
			token.text = calc_name;
			token.length = 4;
		}
		out[made++] = token;
	}

	if (finite) {
		/* A finite value is one number, percentage or dimension. */
		token = base;
		token.synthesized = 1;
		token.number = fixed->value;
		token.integer = token.number == floor(token.number);
		if (fixed->type == VALUES_FIXED_NUMBER) {
			token.type = CSS_TOKEN_NUMBER;
		} else if (fixed->type == VALUES_FIXED_PERCENT) {
			token.type = CSS_TOKEN_PERCENTAGE;
		} else if (fixed->type == VALUES_FIXED_LENGTH) {
			token.type = CSS_TOKEN_DIMENSION;
			token.text = px;
			token.length = 2;
		} else if (fixed->type == VALUES_FIXED_ANGLE) {
			token.type = CSS_TOKEN_DIMENSION;
			token.text = deg;
			token.length = 3;
		} else if (fixed->type == VALUES_FIXED_RESOLUTION) {
			token.type = CSS_TOKEN_DIMENSION;
			token.text = dppx;
			token.length = 4;
		} else {
			token.type = CSS_TOKEN_DIMENSION;
			token.text = seconds;
			token.length = 1;
		}
		out[made++] = token;
	} else {
		made = values_math_put_constant(&base, fixed, out, made);
	}
	if (wrap) {
		token = base;
		token.synthesized = 1;
		token.type = CSS_TOKEN_CLOSE_PAREN;
		out[made++] = token;
	}
	return made;
}

/*
 * Tells whether a value's functions and parentheses nest deeper than its
 * parsers follow, which is by recursion: a calculation may nest
 * VALUES_MATH_NEST_MAX deep, as in Chromium, and a value VALUES_NEST_MAX.
 */
int
css_value_nests_too_deeply(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t depth;
	size_t math;
	int calculation;

	/* math is the depth of the outermost math function open (0 for none). */
	depth = 0;
	math = 0;
	for (index = 0; index < count; index++) {
		/* A function or a parenthesis opens a level. */
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN) {
			depth++;

			/* The outermost math function open starts the calculation's count. */
			if (math == 0) {
				calculation = css_is_math_function(&tokens[index]);
				if (calculation)
					math = depth;
			}

			/* Too deep a value. */
			if (depth > VALUES_NEST_MAX)
				return 1;

			/* Too deep a calculation. */
			if (math != 0 && depth - math >= VALUES_MATH_NEST_MAX)
				return 1;
			continue;
		}

		/* A closing parenthesis ends a level, and the calculation when it closes that. */
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN && depth != 0) {
			if (depth == math)
				math = 0;
			depth--;
		}
	}

	/* It does not. */
	return 0;
}

/*
 * Copies a math function or a parenthesized sum (from its first token to its closing parenthesis) to the folded
 * tokens: its value when the whole calculation can be evaluated now, else its tokens with the math functions inside
 * folded in turn.  Returns the new count of tokens written.
 */
static size_t
values_math_fold_span(
	const struct css_token *span,
	size_t used,
	int nested,
	int fold_all,
	struct css_token *out,
	size_t made)
{
	struct values_fixed fixed;
	size_t index;
	size_t inner;
	size_t end;

	/* Nothing to fold. */
	if (!fold_all && !values_math_needs(span, used)) {
		memcpy(out + made, span, used * sizeof(*span));
		return made + used;
	}

	/* The value of the whole calculation. */
	if (used >= 2U && values_fixed_evaluate(span, used, &fixed) == 0)
		return values_math_put(span, used, &fixed, nested, out, made);

	/* Else each term of its sums by itself (its separators and spaces kept), or the calculations inside it. */
	out[made++] = span[0];
	index = 1;
	while (index + 1U < used) {
		/* Spaces and the +, - or comma between terms. */
		if (span[index].type == CSS_TOKEN_WHITESPACE || span[index].type == CSS_TOKEN_COMMA ||
		    (span[index].type == CSS_TOKEN_DELIM && (span[index].delim == '+' || span[index].delim == '-'))) {
			out[made++] = span[index++];
			continue;
		}

		/* The term, to the next of them outside parentheses (without the spaces before it). */
		end = values_math_term_end(span, used - 1U, index);
		if (end - index >= 2U && (fold_all || values_math_needs(span + index, end - index)) &&
		    values_fixed_evaluate(span + index, end - index, &fixed) == 0) {
			made = values_math_put(span + index, end - index, &fixed, 1, out, made);
			index = end;
			continue;
		}
		while (index < end) {
			if (css_is_math_function(&span[index]) || span[index].type == CSS_TOKEN_OPEN_PAREN) {
				inner = values_function_length(span + index, end - index);
				if (inner >= 2U && span[index + inner - 1U].type == CSS_TOKEN_CLOSE_PAREN) {
					made = values_math_fold_span(span + index, inner, 1, fold_all, out, made);
					index += inner;
					continue;
				}
			}
			out[made++] = span[index++];
		}
	}
	out[made++] = span[used - 1U];
	return made;
}

/*
 * Finds the end of the term of a calculation that starts at an index: the index of the next +, - or comma outside
 * parentheses, less the spaces before it (or the limit).
 */
static size_t
values_math_term_end(
	const struct css_token *tokens,
	size_t limit,
	size_t index)
{
	size_t end;
	int depth;

	depth = 0;
	for (end = index; end < limit; end++) {
		if (tokens[end].type == CSS_TOKEN_FUNCTION || tokens[end].type == CSS_TOKEN_OPEN_PAREN)
			depth++;
		else if (tokens[end].type == CSS_TOKEN_CLOSE_PAREN)
			depth--;
		else if (depth == 0 && (tokens[end].type == CSS_TOKEN_COMMA ||
		    (tokens[end].type == CSS_TOKEN_DELIM && (tokens[end].delim == '+' || tokens[end].delim == '-'))))
			break;
	}
	while (end > index && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	return end;
}

/*
 * Folds constant math expressions across a token slice into arena when requested:
 * fold_all 0 folds only extended math functions and typed divisions for value parsing,
 * while fold_all 1 folds every constant math expression for specified serialization.
 */
static int
values_math_fold_impl(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	int fold_all,
	const struct css_token **folded,
	size_t *folded_count)
{
	struct css_token *out;
	size_t index;
	size_t used;
	size_t made;
	int need;

	/* Only a value with an eligible math function is copied. */
	*folded = tokens;
	*folded_count = count;
	need = 0;
	for (index = 0; index < count && !need; index += used) {
		used = values_function_length(tokens + index, count - index);
		if (css_is_math_function(&tokens[index]))
			need = fold_all ? 1 : values_math_needs(tokens + index, used);
		else
			used = 1;
	}
	if (!need)
		return 0;

	/* Allocates room for worst-case expansion from constant folding. */
	out = wb_arena_alloc(arena, (count * 3U + 8U) * sizeof(*out));
	if (out == NULL)
		return ENOMEM;
	made = 0;
	index = 0;
	while (index < count) {
		if (css_is_math_function(&tokens[index])) {
			used = values_function_length(tokens + index, count - index);
			if (used >= 2U && tokens[index + used - 1U].type == CSS_TOKEN_CLOSE_PAREN) {
				made = values_math_fold_span(tokens + index, used, 0, fold_all, out, made);
				index += used;
				continue;
			}
		}
		out[made++] = tokens[index++];
	}

	/* Succeeded: the folded tokens. */
	*folded = out;
	*folded_count = made;
	return 0;
}

/*
 * Folds constant math expressions in a token sequence into out (allocated in arena).
 *
 * Returns 0 on success (pointing *out to in when nothing changed) or ENOMEM.
 */
int
css_math_fold_constants(
	struct wb_arena *arena,
	const struct css_token *in,
	size_t count,
	struct css_token **out,
	size_t *out_count)
{
	const struct css_token *folded;
	int error;

	/* Evaluates all constant math expressions using the shared folder. */
	folded = in;
	error = values_math_fold_impl(arena, in, count, 1, &folded, out_count);
	if (error != 0)
		return error;
	*out = (struct css_token *)(uintptr_t)folded;

	/* Succeeded: folded tokens are ready in *out. */
	return 0;
}

/*
 * Gives the next token of a value an element must measure before its math
 * can be worked out: a relative length in a math function that needs its
 * values, or a percentage in a sign() there.  Returns count after the last
 * one; *unit is its CSS_DUNIT_*.
 */
static size_t
values_math_relative(
	const struct css_token *tokens,
	size_t count,
	struct values_math_walk *walk,
	int *unit)
{
	const struct css_token *token;
	double pixels;
	size_t used;
	size_t at;
	int is_sign;
	int needed;
	int absolute;
	int found;

	/* Each token in turn. */
	while (walk->index < count) {
		at = walk->index;
		token = &tokens[at];

		/* Outside a function that needs its values, only the start of one is looked for. */
		if (at >= walk->end) {
			walk->end = 0U;
			walk->index++;
			if (!css_is_math_function(token))
				continue;
			used = values_function_length(token, count - at);
			needed = values_math_needs(token, used);
			if (!needed) {
				walk->index = at + used;
				continue;
			}
			walk->end = at + used;
			walk->depth = 0U;
			walk->sign = 0U;
			walk->index = at;
			continue;
		}
		walk->index++;

		/* The parentheses, and where a sign() starts and ends. */
		if (token->type == CSS_TOKEN_FUNCTION || token->type == CSS_TOKEN_OPEN_PAREN) {
			walk->depth++;
			is_sign = token->type == CSS_TOKEN_FUNCTION && css_ident_equal(token, "sign");
			if (is_sign && walk->sign == 0U)
				walk->sign = walk->depth;
			continue;
		}
		if (token->type == CSS_TOKEN_CLOSE_PAREN) {
			if (walk->sign == walk->depth)
				walk->sign = 0U;
			if (walk->depth > 0U)
				walk->depth--;
			continue;
		}

		/* A percentage sign() takes. */
		if (token->type == CSS_TOKEN_PERCENTAGE && walk->sign != 0U) {
			*unit = CSS_DUNIT_PERCENT;
			return at;
		}

		/* A length that is not absolute. */
		found = values_unit(token, unit);
		if (!found)
			continue;
		absolute = values_fixed_length(token, &pixels);
		if (!absolute)
			return at;
	}

	/* No more. */
	return count;
}

/* Tells whether css_math_measure() would replace a token. */
int
css_math_measurable(
	const struct css_token *tokens,
	size_t count)
{
	struct values_math_walk walk;
	size_t at;
	int unit;

	/* The first one decides. */
	memset(&walk, 0, sizeof(walk));
	at = values_math_relative(tokens, count, &walk, &unit);
	return at < count;
}

/* Copies tokens with the lengths and percentages an element measures as pixels (css/internal.h). */
int
css_math_measure(
	struct wb_arena *arena,
	const struct css_token *tokens,
	size_t count,
	css_math_measure_fn measure,
	void *context,
	const struct css_token **measured,
	int *found)
{
	static const uint16_t px[] = { 'p', 'x' };
	struct values_math_walk walk;
	struct css_token *copy;
	size_t at;
	int unit;

	/* Without one, the tokens stand as they are. */
	*measured = tokens;
	*found = 0;
	memset(&walk, 0, sizeof(walk));
	at = values_math_relative(tokens, count, &walk, &unit);
	if (at >= count)
		return 0;

	/* A copy in the arena takes the pixels. */
	copy = wb_arena_alloc(arena, count * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, tokens, count * sizeof(*copy));
	while (at < count) {
		copy[at].type = CSS_TOKEN_DIMENSION;
		copy[at].number = measure(context, unit, tokens[at].number);
		copy[at].integer = 0;
		copy[at].synthesized = 1;
		copy[at].text = px;
		copy[at].length = 2;
		at = values_math_relative(tokens, count, &walk, &unit);
	}

	/* Succeeded: the measured copy. */
	*measured = copy;
	*found = 1;
	return 0;
}

/*
 * Replaces each math function of a value that round(), a typed division or the like makes the parsers refuse, and
 * whose arguments are all known now (numbers, percentages, angles, times and absolute lengths), by calc() of its
 * value; the tokens are made in the parse's arena.  A value with none is left as it is.
 */
static int
values_math_fold(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	const struct css_token **folded,
	size_t *folded_count)
{
	int error;

	/* Uses the shared folder in parser mode without altering plain calc() terms. */
	error = values_math_fold_impl(parse->arena, tokens, count, 0, folded, folded_count);
	return error;
}

/*
 * Reads the constant a math function's identifier names: e, pi,
 * infinity, -infinity or NaN, in any ASCII case.  Returns whether the
 * token is one.
 */
static int
values_calc_constant(
	const struct css_token *token,
	float *number)
{
	/* Only an identifier names a constant. */
	if (token->type != CSS_TOKEN_IDENT)
		return 0;
	if (css_ident_equal(token, "e"))
		*number = 2.71828182845904523536f;
	else if (css_ident_equal(token, "pi"))
		*number = 3.14159265358979323846f;
	else if (css_ident_equal(token, "infinity"))
		*number = INFINITY;
	else if (css_ident_equal(token, "-infinity"))
		*number = -INFINITY;
	else if (css_ident_equal(token, "nan"))
		*number = NAN;
	else
		return 0;

	/* Succeeded: the constant is read. */
	return 1;
}

/* Skips whitespace tokens from index; returns the first other index (or count). */
static size_t
values_skip_space(
	const struct css_token *tokens,
	size_t count,
	size_t index)
{
	/* Moves past the whitespace. */
	while (index < count && tokens[index].type == CSS_TOKEN_WHITESPACE)
		index++;

	/* Reports where the rest starts. */
	return index;
}

/* Parses a two-sided logical shorthand (margin-inline and the like): one value for both sides, or one each. */
static int
values_pair(
	struct css_parse *parse,
	int first,
	int second,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value values[2];
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int error;

	/* One or two components. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, first, tokens + starts[index], lengths[index], &values[index]);
		if (error != 0)
			return error;
	}

	/* The second side copies the first when it is missing. */
	if (components < 2)
		values[1] = values[0];
	values_add(out, made, first, &values[0]);
	values_add(out, made, second, &values[1]);

	/* Succeeded: two longhands. */
	return 0;
}

/* The counter styles content knows by name (the ones that need no @counter-style rule). */

const struct css_counter_style_name css_counter_style_names[] = {
	{"decimal", CSS_COUNTER_STYLE_DECIMAL},
	{"decimal-leading-zero", CSS_COUNTER_STYLE_DECIMAL_LEADING_ZERO},
	{"lower-roman", CSS_COUNTER_STYLE_LOWER_ROMAN},
	{"upper-roman", CSS_COUNTER_STYLE_UPPER_ROMAN},
	{"lower-alpha", CSS_COUNTER_STYLE_LOWER_ALPHA},
	{"lower-latin", CSS_COUNTER_STYLE_LOWER_ALPHA},
	{"upper-alpha", CSS_COUNTER_STYLE_UPPER_ALPHA},
	{"upper-latin", CSS_COUNTER_STYLE_UPPER_ALPHA},
	{"lower-greek", CSS_COUNTER_STYLE_LOWER_GREEK},
	{"disc", CSS_COUNTER_STYLE_DISC},
	{"circle", CSS_COUNTER_STYLE_CIRCLE},
	{"square", CSS_COUNTER_STYLE_SQUARE},
	{"disclosure-open", CSS_COUNTER_STYLE_DISCLOSURE_OPEN},
	{"disclosure-closed", CSS_COUNTER_STYLE_DISCLOSURE_CLOSED},
	{"none", CSS_COUNTER_STYLE_NONE},
	{"cjk-decimal", CSS_COUNTER_STYLE_CJK_DECIMAL},
	{"cjk-ideographic", CSS_COUNTER_STYLE_CJK_IDEOGRAPHIC},
	{"trad-chinese-informal", CSS_COUNTER_STYLE_CJK_IDEOGRAPHIC},
	{"japanese-informal", CSS_COUNTER_STYLE_JAPANESE_INFORMAL},
	{"japanese-formal", CSS_COUNTER_STYLE_JAPANESE_FORMAL},
	{"simp-chinese-informal", CSS_COUNTER_STYLE_SIMP_CHINESE_INFORMAL},
	{"simp-chinese-formal", CSS_COUNTER_STYLE_SIMP_CHINESE_FORMAL},
	{"trad-chinese-formal", CSS_COUNTER_STYLE_TRAD_CHINESE_FORMAL},
	{"korean-hangul-formal", CSS_COUNTER_STYLE_KOREAN_HANGUL_FORMAL},
	{"korean-hanja-informal", CSS_COUNTER_STYLE_KOREAN_HANJA_INFORMAL},
	{"korean-hanja-formal", CSS_COUNTER_STYLE_KOREAN_HANJA_FORMAL},
	{"cjk-earthly-branch", CSS_COUNTER_STYLE_CJK_EARTHLY_BRANCH},
	{"cjk-heavenly-stem", CSS_COUNTER_STYLE_CJK_HEAVENLY_STEM},
	{"hebrew", CSS_COUNTER_STYLE_HEBREW},
	{"armenian", CSS_COUNTER_STYLE_ARMENIAN},
	{"upper-armenian", CSS_COUNTER_STYLE_ARMENIAN},
	{"lower-armenian", CSS_COUNTER_STYLE_LOWER_ARMENIAN},
	{"georgian", CSS_COUNTER_STYLE_GEORGIAN},
	{"hangul", CSS_COUNTER_STYLE_HANGUL},
	{"hangul-consonant", CSS_COUNTER_STYLE_HANGUL_CONSONANT},
	{"ethiopic-numeric", CSS_COUNTER_STYLE_ETHIOPIC_NUMERIC},
	{"ethiopic-halehame", CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME},
	{"ethiopic-halehame-am", CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_AM},
	{"ethiopic-halehame-ti-er", CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ER},
	{"ethiopic-halehame-ti-et", CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ET},
	{"hiragana", CSS_COUNTER_STYLE_HIRAGANA},
	{"hiragana-iroha", CSS_COUNTER_STYLE_HIRAGANA_IROHA},
	{"katakana", CSS_COUNTER_STYLE_KATAKANA},
	{"katakana-iroha", CSS_COUNTER_STYLE_KATAKANA_IROHA},
	{"arabic-indic", CSS_COUNTER_STYLE_DIGITS + 0x0660},
	{"persian", CSS_COUNTER_STYLE_DIGITS + 0x06f0},
	{"urdu", CSS_COUNTER_STYLE_DIGITS + 0x06f0},
	{"devanagari", CSS_COUNTER_STYLE_DIGITS + 0x0966},
	{"bengali", CSS_COUNTER_STYLE_DIGITS + 0x09e6},
	{"gurmukhi", CSS_COUNTER_STYLE_DIGITS + 0x0a66},
	{"gujarati", CSS_COUNTER_STYLE_DIGITS + 0x0ae6},
	{"oriya", CSS_COUNTER_STYLE_DIGITS + 0x0b66},
	{"tamil", CSS_COUNTER_STYLE_DIGITS + 0x0be6},
	{"telugu", CSS_COUNTER_STYLE_DIGITS + 0x0c66},
	{"kannada", CSS_COUNTER_STYLE_DIGITS + 0x0ce6},
	{"malayalam", CSS_COUNTER_STYLE_DIGITS + 0x0d66},
	{"thai", CSS_COUNTER_STYLE_DIGITS + 0x0e50},
	{"lao", CSS_COUNTER_STYLE_DIGITS + 0x0ed0},
	{"tibetan", CSS_COUNTER_STYLE_DIGITS + 0x0f20},
	{"myanmar", CSS_COUNTER_STYLE_DIGITS + 0x1040},
	{"khmer", CSS_COUNTER_STYLE_DIGITS + 0x17e0},
	{"cambodian", CSS_COUNTER_STYLE_DIGITS + 0x17e0},
	{"mongolian", CSS_COUNTER_STYLE_DIGITS + 0x1810},
	{NULL, 0}
};

/*
 * Non-gradient CSS <image> functions.
 *
 * Gradient functions are recognized via css_gradient_function so the gradient
 * name table lives in gradient.c alone.
 */
static const char *const values_image_functions[] = {
	"image-set",
	"-webkit-image-set",
	"cross-fade",
	"-webkit-cross-fade",
	"image",
	NULL
};

/*
 * Tells whether a token names a CSS <image> function (any gradient function or
 * non-gradient image function).
 */
int
css_is_image_function(
	const struct css_token *token)
{
	size_t index;
	int matched;

	/* Only a function token can name an image function. */
	if (token->type != CSS_TOKEN_FUNCTION)
		return 0;

	/* Accepts every gradient function known to the gradient parser. */
	matched = css_gradient_function(token);
	if (matched)
		return 1;

	/* Checks the non-gradient image functions. */
	for (index = 0U; values_image_functions[index] != NULL; index++) {
		matched = css_ident_equal(token, values_image_functions[index]);
		if (matched)
			return 1;
	}

	/* Not a recognized image function. */
	return 0;
}

/* The words that no counter or counter style is named. */
static const char *const values_content_reserved[] = {
	"initial",
	"inherit",
	"unset",
	"revert",
	"revert-layer",
	"default"
};

/* Tells whether an identifier is one of the words no counter or counter style may be named (none aside). */
static int
values_content_is_reserved(
	const struct css_token *token)
{
	size_t entry;

	for (entry = 0; entry < sizeof(values_content_reserved) / sizeof(values_content_reserved[0]); entry++) {
		if (css_ident_equal(token, values_content_reserved[entry]))
			return 1;
	}
	return 0;
}

/* Tells whether tokens are the value of container-name: none alone, or names with white space between them. */
static int
values_container_named(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	size_t names;
	int none;

	names = 0;
	none = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT || values_content_is_reserved(&tokens[index]))
			return 0;
		if (css_ident_equal(&tokens[index], "and") || css_ident_equal(&tokens[index], "or") || css_ident_equal(&tokens[index], "not"))
			return 0;
		if (css_ident_equal(&tokens[index], "none"))
			none = 1;
		names++;
	}
	return names != 0 && (!none || names == 1U);
}

/* Tells whether a token names a query container in an @container prelude: a word of container-name's other than none. */
int
css_container_name_word(
	const struct css_token *token)
{
	int named;
	int none;

	/* The words container-name takes, without none. */
	named = values_container_named(token, 1U);
	none = css_ident_equal(token, "none");
	return named && !none;
}

/* Parses the names of container-name: none, or one or more names, kept as one atom of them joined by spaces. */
static int
values_container_name(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct wb_units joined;
	uint16_t space;
	size_t index;
	int named;
	int none;
	int error;

	/* The words must be names, or none alone. */
	named = values_container_named(tokens, count);
	if (!named)
		return EINVAL;

	/* The names, one space between them; none leaves the list empty. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_KEYWORD;
	wb_units_init(&joined);
	space = ' ';
	error = 0;
	for (index = 0; index < count && error == 0; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		none = css_ident_equal(&tokens[index], "none");
		if (none)
			continue;
		if (joined.length != 0)
			error = wb_units_append(&joined, &space, 1U);
		if (error == 0)
			error = wb_units_append(&joined, tokens[index].text, tokens[index].length);
	}

	/* A list of names is kept as its atom. */
	if (error == 0 && joined.length != 0) {
		value->keyword = 2;
		value->ident = css_atom_from_units(parse->heap, joined.data, joined.length);
		if (value->ident == NULL)
			error = ENOMEM;
	}
	wb_units_release(&joined);
	return error;
}

/*
 * Reads the arguments of counter(name[, style]) or counters(name, "separator"[, style]) into an item.  The tokens are the function,
 * its arguments and the closing parenthesis (used of them, which may lack the parenthesis at the end of the input).
 */
static int
values_content_counter(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t used,
	int plural,
	struct css_content_item *item)
{
	size_t end;
	size_t index;
	size_t entry;

	/* The arguments end at the closing parenthesis, or at the end of the input. */
	end = used;
	if (end > 1U && tokens[end - 1U].type == CSS_TOKEN_CLOSE_PAREN)
		end--;

	/* The name (none is one too). */
	index = values_skip_space(tokens, end, 1U);
	if (index >= end || tokens[index].type != CSS_TOKEN_IDENT || values_content_is_reserved(&tokens[index]))
		return EINVAL;
	item->text = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
	if (item->text == NULL)
		return ENOMEM;
	index = values_skip_space(tokens, end, index + 1U);

	/* The separator of counters(). */
	if (plural) {
		if (index >= end || tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		index = values_skip_space(tokens, end, index + 1U);
		if (index >= end || tokens[index].type != CSS_TOKEN_STRING)
			return EINVAL;
		item->separator = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
		if (item->separator == NULL)
			return ENOMEM;
		index = values_skip_space(tokens, end, index + 1U);
	}

	/* The optional counter style. */
	item->counter_style = CSS_COUNTER_STYLE_DECIMAL;
	if (index < end) {
		if (tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		index = values_skip_space(tokens, end, index + 1U);
		if (index >= end || tokens[index].type != CSS_TOKEN_IDENT || values_content_is_reserved(&tokens[index]))
			return EINVAL;
		for (entry = 0; css_counter_style_names[entry].name != NULL; entry++) {
			if (css_ident_equal(&tokens[index], css_counter_style_names[entry].name)) {
				item->counter_style = css_counter_style_names[entry].style;
				break;
			}
		}

		/* decimal is the style left out; a style known is kept by its own name, another as written (it is drawn as decimal). */
		if (css_counter_style_names[entry].name != NULL) {
			if (entry != 0)
				item->style_name = css_atom_from_ascii(parse->heap, css_counter_style_names[entry].name);
		} else {
			item->style_name = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
		}
		if (entry != 0 && item->style_name == NULL)
			return ENOMEM;
		index = values_skip_space(tokens, end, index + 1U);
		if (index < end)
			return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads one component of a content value into an item; made tells whether it makes one (an image function is accepted and
 * drawn as nothing).  The alternative text after the slash takes strings, counters and attr() only.
 */
static int
values_content_component(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t used,
	int alt,
	struct css_content_item *item,
	int *made)
{
	struct css_value url;
	size_t name;
	int is_image;
	int faded;
	int error;

	memset(item, 0, sizeof(*item));
	item->is_alt = alt;
	*made = 1;

	/* A string. */
	if (tokens[0].type == CSS_TOKEN_STRING) {
		item->kind = CSS_CONTENT_ITEM_STRING;
		item->text = css_atom_from_units(parse->heap, tokens[0].text, tokens[0].length);
		return item->text == NULL ? ENOMEM : 0;
	}

	/* A word: the quotes. */
	if (tokens[0].type == CSS_TOKEN_IDENT) {
		if (alt)
			return EINVAL;
		if (css_ident_equal(&tokens[0], "open-quote"))
			item->kind = CSS_CONTENT_ITEM_OPEN_QUOTE;
		else if (css_ident_equal(&tokens[0], "close-quote"))
			item->kind = CSS_CONTENT_ITEM_CLOSE_QUOTE;
		else if (css_ident_equal(&tokens[0], "no-open-quote"))
			item->kind = CSS_CONTENT_ITEM_NO_OPEN_QUOTE;
		else if (css_ident_equal(&tokens[0], "no-close-quote"))
			item->kind = CSS_CONTENT_ITEM_NO_CLOSE_QUOTE;
		else
			return EINVAL;
		return 0;
	}

	/* A URL: the token, or url() with a string. */
	if (tokens[0].type == CSS_TOKEN_URL || (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url"))) {
		if (alt)
			return EINVAL;
		error = values_url(parse, tokens, used, &url);
		if (error != 0)
			return error;
		if (url.kind != CSS_VALUE_URL)
			return EINVAL;
		item->kind = CSS_CONTENT_ITEM_URL;
		item->text = url.url;
		return 0;
	}
	if (tokens[0].type != CSS_TOKEN_FUNCTION)
		return EINVAL;

	/* attr(name): plain attr(name) parses directly; fallback, raw-string, units or type() wait for the cascade. */
	if (css_ident_equal(&tokens[0], "attr")) {
		name = values_skip_space(tokens, used, 1U);
		if (name >= used || tokens[name].type != CSS_TOKEN_IDENT)
			return EINVAL;
		is_image = (int)values_skip_space(tokens, used, name + 1U);
		if ((size_t)is_image >= used || tokens[is_image].type != CSS_TOKEN_CLOSE_PAREN ||
		    (size_t)is_image + 1U != used)
			return EINVAL;
		item->kind = CSS_CONTENT_ITEM_ATTR;
		item->text = css_atom_from_units(parse->heap, tokens[name].text, tokens[name].length);
		return item->text == NULL ? ENOMEM : 0;
	}

	/* counter() and counters(). */
	if (css_ident_equal(&tokens[0], "counter")) {
		item->kind = CSS_CONTENT_ITEM_COUNTER;
		return values_content_counter(parse, tokens, used, 0, item);
	}
	if (css_ident_equal(&tokens[0], "counters")) {
		item->kind = CSS_CONTENT_ITEM_COUNTERS;
		return values_content_counter(parse, tokens, used, 1, item);
	}

	/* image-set() and -webkit-image-set() keep all options; cascade picks the candidate. */
	if (!alt && values_is_image_set_function(&tokens[0])) {
		error = values_image_set(parse, tokens, used, &url);
		if (error != 0)
			return error;
		item->kind = CSS_CONTENT_ITEM_URL;
		item->density = 1.0f;
		item->image_set = url.image_set;
		return 0;
	}

	/* A cross-fade of two images is a picture, as a url() is; one of gradients falls to the image functions below. */
	faded = 0;
	if (!alt)
		faded = values_cross_fade_function(&tokens[0]);
	if (faded) {
		is_image = css_gradient_image(tokens, used);
		if (is_image)
			faded = 0;
	}
	if (faded) {
		error = values_cross_fade(parse, tokens, used, &url);
		if (error != 0)
			return error;
		item->kind = CSS_CONTENT_ITEM_URL;
		item->text = url.url;
		return 0;
	}

	/* An image function is valid and draws nothing. */
	if (!alt) {
		is_image = css_is_image_function(&tokens[0]);
		if (is_image) {
			*made = 0;
			return 0;
		}
	}
	return EINVAL;
}

/*
 * Parses content: none or normal (no box), or a list of strings, attr(name), counter(), counters(), the quote words and url()
 * items, then optionally a slash and an alternative text.  Anything else makes the declaration invalid.  The list is kept in the
 * parse's arena.
 */
static int
values_content(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_content_item items[VALUES_CONTENT_ITEMS];
	struct css_content_item item;
	struct css_content_item *kept_items;
	struct css_content *kept;
	size_t made;
	size_t index;
	size_t used;
	size_t listed;
	size_t alternatives;
	int alt;
	int produced;
	int is_word;
	int error;

	/* none (keyword 1) and normal (keyword 0). */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		is_word = css_ident_equal(&tokens[0], "none");
		if (is_word) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 1;
			return 0;
		}
		is_word = css_ident_equal(&tokens[0], "normal");
		if (is_word) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
	}

	/* The items in order (up to the room there is; the rest is read for its validity only). */
	memset(items, 0, sizeof(items));
	made = 0;
	listed = 0;
	alternatives = 0;
	alt = 0;
	index = 0;
	while (index < count) {
		index = values_skip_space(tokens, count, index);
		if (index >= count)
			break;

		/* The slash starts the alternative text; the list before it is not empty. */
		if (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			if (alt || listed == 0)
				return EINVAL;
			alt = 1;
			index++;
			continue;
		}

		/* One component (a function's arguments with it). */
		used = values_function_length(tokens + index, count - index);
		error = values_content_component(parse, tokens + index, used, alt, &item, &produced);
		if (error != 0)
			return error;
		if (alt)
			alternatives++;
		else
			listed++;
		if (produced && made < VALUES_CONTENT_ITEMS)
			items[made++] = item;
		index += used;
	}

	/* A list and a slash take something on each side. */
	if (listed == 0 || (alt && alternatives == 0))
		return EINVAL;

	/* The list, kept in the arena. */
	kept = wb_arena_zalloc(parse->arena, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;
	kept_items = wb_arena_alloc(parse->arena, made * sizeof(*kept_items) + 1U);
	if (kept_items == NULL)
		return ENOMEM;
	memcpy(kept_items, items, made * sizeof(*kept_items));
	kept->items = kept_items;
	kept->count = made;

	/* Succeeded: the content is a list. */
	value->kind = CSS_VALUE_CONTENT;
	value->content = kept;
	return 0;
}

/*
 * Parses counter-reset, counter-increment or counter-set: none, or counter names each with an optional integer (the
 * fallback when it is left out: 1 for counter-increment, else 0), which may be a calculation.  A name that is none or a
 * reserved word, a number that is not an integer and any other token make it invalid.  Operations past the room there is are dropped.
 */
static int
values_counters(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int fallback,
	struct css_value *value)
{
	struct css_counter_list *list;
	struct css_value calculated;
	size_t index;
	size_t used;
	double number;
	int error;

	/* none. */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none")) {
		value->kind = CSS_VALUE_KEYWORD;
		value->keyword = 0;
		return 0;
	}

	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* The operations in order. */
	index = 0;
	while (index < count) {
		index = values_skip_space(tokens, count, index);
		if (index >= count)
			break;
		if (tokens[index].type != CSS_TOKEN_IDENT || css_ident_equal(&tokens[index], "none") || values_content_is_reserved(&tokens[index]))
			return EINVAL;

		/* The name, and the integer after it when there is one. */
		if (list->count < CSS_COUNTER_OPS) {
			list->ops[list->count].name = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
			if (list->ops[list->count].name == NULL)
				return ENOMEM;
			list->ops[list->count].value = fallback;
		}
		index = values_skip_space(tokens, count, index + 1U);
		used = 0;
		number = 0.0;
		if (index < count && tokens[index].type == CSS_TOKEN_NUMBER) {
			if (!tokens[index].integer)
				return EINVAL;
			number = tokens[index].number;
			used = 1;
		} else if (index < count && tokens[index].type == CSS_TOKEN_FUNCTION) {
			/* A calculation of numbers, rounded to an integer. */
			used = values_function_length(tokens + index, count - index);
			if (used == 0 || !values_unitless_function(tokens + index, used))
				return EINVAL;
			memset(&calculated, 0, sizeof(calculated));
			error = values_calc(parse, CSS_PROP_ORDER, tokens + index, used, &calculated);
			if (error != 0 || calculated.kind != CSS_VALUE_NUMBER)
				return EINVAL;
			number = floor((double)calculated.number + 0.5);
		}
		if (used != 0) {
			if (number > 2147483647.0)
				number = 2147483647.0;
			if (number < -2147483647.0)
				number = -2147483647.0;
			if (list->count < CSS_COUNTER_OPS)
				list->ops[list->count].value = (int)number;
			index += used;
		}
		if (list->count < CSS_COUNTER_OPS)
			list->count++;
	}

	/* At least one operation. */
	if (list->count == 0)
		return EINVAL;

	/* Succeeded: the list is parsed. */
	value->kind = CSS_VALUE_COUNTERS;
	value->counters = list;
	return 0;
}

/*
 * Parses quotes: auto, none, or an even number of strings (at least two) as pairs of the opening and closing quote of each
 * level.  Strings past the room there is are dropped (by pairs).
 */
static int
values_quotes(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_quotes *quotes;
	size_t index;
	size_t strings;

	/* auto and none. */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(&tokens[0], "auto")) {
			value->kind = CSS_VALUE_KEYWORD;
			value->keyword = 0;
			return 0;
		}
		if (css_ident_equal(&tokens[0], "none")) {
			quotes = wb_arena_zalloc(parse->arena, sizeof(*quotes));
			if (quotes == NULL)
				return ENOMEM;
			value->kind = CSS_VALUE_QUOTES;
			value->quotes = quotes;
			return 0;
		}
	}

	quotes = wb_arena_zalloc(parse->arena, sizeof(*quotes));
	if (quotes == NULL)
		return ENOMEM;

	/* The strings. */
	strings = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_STRING)
			return EINVAL;
		if (quotes->count < CSS_QUOTE_STRINGS) {
			quotes->strings[quotes->count] = css_atom_from_units(parse->heap, tokens[index].text, tokens[index].length);
			if (quotes->strings[quotes->count] == NULL)
				return ENOMEM;
			quotes->count++;
		}
		strings++;
	}

	/* Pairs, and at least one. */
	if (strings == 0 || strings % 2U != 0)
		return EINVAL;

	/* Succeeded: the pairs are parsed. */
	value->kind = CSS_VALUE_QUOTES;
	value->quotes = quotes;
	return 0;
}

/*
 * Parses the flex shorthand: none (0 0 auto), auto (1 1 auto), or a grow
 * factor, an optional shrink factor and an optional basis in any order
 * the grammar allows (a number alone makes the basis 0%).
 */
static int
values_flex(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value grow;
	struct css_value shrink;
	struct css_value basis;
	struct css_value candidate;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	size_t last_number;
	float factor;
	int is_number;
	int numbers;
	int basis_set;
	int is_word;
	int error;

	/* The defaults of a flex value that names some parts: 1 1 0%. */
	basis_set = 0;
	memset(&grow, 0, sizeof(grow));
	grow.kind = CSS_VALUE_NUMBER;
	grow.number = 1;
	shrink = grow;
	memset(&basis, 0, sizeof(basis));
	basis.kind = CSS_VALUE_LENGTH;
	basis.number = 0;
	basis.unit = CSS_DUNIT_PERCENT;

	/* none and auto. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 1 && tokens[starts[0]].type == CSS_TOKEN_IDENT) {
		is_word = css_ident_equal(&tokens[starts[0]], "none");
		if (is_word) {
			grow.number = 0;
			shrink.number = 0;
		} else {
			is_word = css_ident_equal(&tokens[starts[0]], "auto");
		}

		/* Both keep an auto basis (another word is a basis alone). */
		if (is_word) {
			basis.kind = CSS_VALUE_KEYWORD;
			basis.keyword = CSS_UNIT_AUTO;
			values_add(out, made, CSS_PROP_FLEX_GROW, &grow);
			values_add(out, made, CSS_PROP_FLEX_SHRINK, &shrink);
			values_add(out, made, CSS_PROP_FLEX_BASIS, &basis);
			return 0;
		}
	}

	/* One to three parts: numbers are the factors in order, anything else the basis. */
	if (components == 0 || components > 3)
		return EINVAL;
	numbers = 0;
	last_number = 0;
	for (index = 0; index < components; index++) {
		/* A factor is a number, or a calculation of numbers. */
		is_number = values_flex_number(parse, tokens + starts[index], lengths[index], &factor);
		if (is_number < 0)
			return EINVAL;

		/* The two factors are adjacent: a basis between them is invalid. */
		if (is_number) {
			if (numbers > 0 && index != last_number + 1U)
				return EINVAL;
			last_number = index;
		}
		if (is_number && factor != 0) {
			if (numbers == 0)
				grow.number = factor;
			else if (numbers == 1)
				shrink.number = factor;
			else
				return EINVAL;
			numbers++;
			continue;
		}

		/* A zero is a factor where one is expected, else a basis. */
		if (is_number && numbers < 2 && (numbers == 0 || index == 1)) {
			if (numbers == 0)
				grow.number = 0;
			else
				shrink.number = 0;
			numbers++;
			continue;
		}
		if (is_number && lengths[index] != 1)
			return EINVAL;

		/* The basis, once (a calculation without units is not one). */
		if (basis_set || values_unitless_function(tokens + starts[index], lengths[index]))
			return EINVAL;
		error = values_single(parse, CSS_PROP_FLEX_BASIS, tokens + starts[index], lengths[index], &candidate);
		if (error != 0)
			return error;
		basis = candidate;
		basis_set = 1;
	}

	/* The three longhands. */
	values_add(out, made, CSS_PROP_FLEX_GROW, &grow);
	values_add(out, made, CSS_PROP_FLEX_SHRINK, &shrink);
	values_add(out, made, CSS_PROP_FLEX_BASIS, &basis);

	/* Succeeded: the flex longhands are declared. */
	return 0;
}

/*
 * Parses place-items, place-self or place-content: the align value, then
 * the justify value (the align value again when there is none; nothing
 * for place-content's baseline, which leaves justify-content initial).  A value may be two words (last baseline,
 * safe center).
 * https://drafts.csswg.org/css-align-3/#place-items-property
 */
static int
values_place(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int align,
	int justify,
	struct css_declaration *out,
	size_t *made)
{
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t first_end;
	size_t second_end;
	size_t end;
	int error;

	/* The components, cut into the two values. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0 || components > 4)
		return EINVAL;
	first_end = values_place_value(tokens, starts, components, 0);
	second_end = first_end;
	if (first_end < components)
		second_end = values_place_value(tokens, starts, components, first_end);
	if (second_end != components)
		return EINVAL;

	/* The align value. */
	end = starts[first_end - 1U] + lengths[first_end - 1U];
	error = css_parse_value_as(parse, align, tokens + starts[0], end - starts[0], out, made);
	if (error != 0)
		return error;

	/* The justify value: its own, or the align value's. */
	if (first_end < components) {
		end = starts[second_end - 1U] + lengths[second_end - 1U];
		error = css_parse_value_as(parse, justify, tokens + starts[first_end], end - starts[first_end], out, made);
	} else if (align == CSS_PROP_ALIGN_CONTENT && css_ident_equal(&tokens[starts[first_end - 1U]], "baseline")) {
		/* A baseline has no justify meaning: justify-content stays at its initial value. */
		error = 0;
	} else {
		error = css_parse_value_as(parse, justify, tokens + starts[0], end - starts[0], out, made);
	}
	return error;
}

/* The component after one value of a place shorthand that starts at first (a value is one or two words). */
static size_t
values_place_value(
	const struct css_token *tokens,
	const size_t *starts,
	size_t components,
	size_t first)
{
	const struct css_token *token;

	/* A prefix word takes the word after it; legacy pairs with a side only in the justify (second) slot. */
	token = &tokens[starts[first]];
	if (first + 1U < components && token->type == CSS_TOKEN_IDENT &&
	    (css_ident_equal(token, "first") || css_ident_equal(token, "last") ||
	    css_ident_equal(token, "safe") || css_ident_equal(token, "unsafe") ||
	    (first > 0U && css_ident_equal(token, "legacy"))))
		return first + 2U;
	if (first > 0U && first + 1U < components && tokens[starts[first + 1U]].type == CSS_TOKEN_IDENT &&
	    css_ident_equal(&tokens[starts[first + 1U]], "legacy") &&
	    token->type == CSS_TOKEN_IDENT &&
	    (css_ident_equal(token, "left") || css_ident_equal(token, "right") || css_ident_equal(token, "center")))
		return first + 2U;

	/* One word. */
	return first + 1U;
}

/* Parses position-try: an optional position-try-order, then position-try-fallbacks. */
static int
values_position_try(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value order;
	struct css_value fallbacks;
	size_t first;
	int keyword;
	int error;

	/* The order, when the first word is one. */
	memset(&order, 0, sizeof(order));
	order.kind = CSS_VALUE_NUMBER;
	first = 0;
	while (first < count && tokens[first].type == CSS_TOKEN_WHITESPACE)
		first++;
	if (first < count && css_try_order_parse(tokens + first, 1, &keyword) == 0) {
		order.number = (float)keyword;
		first++;
	}

	/* The fallbacks. */
	memset(&fallbacks, 0, sizeof(fallbacks));
	error = css_try_fallbacks_parse(parse, tokens + first, count - first, &fallbacks.try_list);
	if (error != 0)
		return error;
	fallbacks.kind = CSS_VALUE_TRY;

	/* Succeeded: both longhands. */
	values_add(out, made, CSS_PROP_POSITION_TRY_ORDER, &order);
	values_add(out, made, CSS_PROP_POSITION_TRY_FALLBACKS, &fallbacks);
	return 0;
}

/*
 * Reads a flex factor from a component: a number token, or a calculation of numbers (negative ones are zero, as the
 * computed factor is).  Reports 1 for a factor, 0 for another component, -1 for a calculation that is not valid.
 */
static int
values_flex_number(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	float *number)
{
	struct css_value value;
	int error;

	if (count == 1 && tokens[0].type == CSS_TOKEN_NUMBER) {
		if (tokens[0].number < 0)
			return -1;
		*number = (float)tokens[0].number;
		return 1;
	}
	if (!values_unitless_function(tokens, count))
		return 0;
	memset(&value, 0, sizeof(value));
	error = values_calc(parse, CSS_PROP_FLEX_GROW, tokens, count, &value);
	if (error != 0 || value.kind != CSS_VALUE_NUMBER)
		return -1;
	*number = value.number < 0 ? 0.0f : value.number;
	return 1;
}

/* Tells whether a component is a function whose arguments have no dimension or percentage (a number). */
static int
values_unitless_function(
	const struct css_token *tokens,
	size_t count)
{
	size_t index;

	/* A function. */
	if (count < 2U || tokens[0].type != CSS_TOKEN_FUNCTION)
		return 0;

	/* Without units. */
	for (index = 1; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_DIMENSION || tokens[index].type == CSS_TOKEN_PERCENTAGE)
			return 0;
	}

	/* Succeeded: the function gives a number. */
	return 1;
}

/* Parses flex-flow: a direction and a wrap, in either order, each optional. */
static int
values_flex_flow(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value direction;
	struct css_value wrap;
	struct css_value candidate;
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int error;

	/* The defaults: row, nowrap. */
	memset(&direction, 0, sizeof(direction));
	direction.kind = CSS_VALUE_KEYWORD;
	direction.keyword = CSS_FLEX_ROW;
	wrap = direction;
	wrap.keyword = CSS_FLEX_NOWRAP;

	/* Each part is one or the other. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, CSS_PROP_FLEX_DIRECTION, tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			direction = candidate;
			continue;
		}

		/* Or a wrap. */
		error = values_single(parse, CSS_PROP_FLEX_WRAP, tokens + starts[index], lengths[index], &candidate);
		if (error != 0)
			return error;
		wrap = candidate;
	}

	/* The two longhands. */
	values_add(out, made, CSS_PROP_FLEX_DIRECTION, &direction);
	values_add(out, made, CSS_PROP_FLEX_WRAP, &wrap);

	/* Succeeded: both declared. */
	return 0;
}

/*
 * Parses border-radius: one to four horizontal radii (top
 * left, top right, bottom right, bottom left, the missing ones copied as
 * the four-sided shorthands copy them), then optionally a slash and one to
 * four vertical radii (otherwise the same as the horizontal ones).
 */
static int
values_border_radius(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value horizontal[4];
	struct css_value vertical[4];
	size_t slash;
	size_t corner;
	int depth;
	int error;

	/* The slash between the two lists, if there is one; a slash inside a calculation divides. */
	slash = count;
	depth = 0;
	for (corner = 0; corner < count; corner++) {
		if (tokens[corner].type == CSS_TOKEN_FUNCTION || tokens[corner].type == CSS_TOKEN_OPEN_PAREN) {
			depth++;
		} else if (tokens[corner].type == CSS_TOKEN_CLOSE_PAREN) {
			depth--;
		} else if (depth == 0 && tokens[corner].type == CSS_TOKEN_DELIM && tokens[corner].delim == '/') {
			slash = corner;
			break;
		}
	}

	/* The horizontal radii. */
	error = values_radii(parse, tokens, slash, horizontal);
	if (error != 0)
		return error;

	/* The vertical radii, or the horizontal ones again. */
	if (slash < count) {
		error = values_radii(parse, tokens + slash + 1U, count - slash - 1U, vertical);
		if (error != 0)
			return error;
	} else {
		memcpy(vertical, horizontal, sizeof(vertical));
	}

	/* Each corner's two longhands. */
	for (corner = 0; corner < 4U; corner++) {
		values_add(out, made, CSS_PROP_RADIUS_TOP_LEFT_X + 2 * (int)corner, &horizontal[corner]);
		values_add(out, made, CSS_PROP_RADIUS_TOP_LEFT_Y + 2 * (int)corner, &vertical[corner]);
	}

	/* Succeeded: eight longhands. */
	return 0;
}

/* Parses one to four radii into the four corners, the missing ones copied from their opposites. */
static int
values_radii(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *radii)
{
	size_t starts[5];
	size_t lengths[5];
	size_t components;
	size_t index;
	int error;

	/* One to four components, each a radius. */
	components = values_components(tokens, count, starts, lengths, 5);
	if (components == 0 || components > 4)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, CSS_PROP_RADIUS_TOP_LEFT_X, tokens + starts[index], lengths[index], &radii[index]);
		if (error != 0)
			return error;
	}

	/* The missing ones, as margin copies its sides. */
	if (components < 2)
		radii[1] = radii[0];
	if (components < 3)
		radii[2] = radii[0];
	if (components < 4)
		radii[3] = radii[1];

	/* Succeeded: four radii. */
	return 0;
}

/* Parses one corner's radius: a horizontal radius and optionally a vertical one (otherwise the same). */
static int
values_corner_radius(
	struct css_parse *parse,
	int corner,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	/* The pair of longhands of the corner. */
	return values_pair(parse, CSS_PROP_RADIUS_TOP_LEFT_X + 2 * corner, CSS_PROP_RADIUS_TOP_LEFT_Y + 2 * corner, tokens, count, out, made);
}

/* Parses -webkit-text-stroke: a width and a color in either order (the one left out takes its initial value). */
static int
values_text_stroke(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value width;
	struct css_value color;
	struct css_value candidate;
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int error;

	/* The initial values: no width, and currentcolor. */
	memset(&width, 0, sizeof(width));
	width.kind = CSS_VALUE_LENGTH;
	width.number = 0;
	width.unit = CSS_DUNIT_PX;
	memset(&color, 0, sizeof(color));
	color.kind = CSS_VALUE_COLOR;
	color.color = CSS_CURRENT_COLOR;
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, CSS_PROP_TEXT_STROKE_WIDTH, tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			width = candidate;
			continue;
		}
		error = values_single(parse, CSS_PROP_TEXT_STROKE_COLOR, tokens + starts[index], lengths[index], &candidate);
		if (error != 0)
			return EINVAL;
		color = candidate;
	}
	values_add(out, made, CSS_PROP_TEXT_STROKE_WIDTH, &width);
	values_add(out, made, CSS_PROP_TEXT_STROKE_COLOR, &color);
	return 0;
}

/*
 * Parses box-shadow, or text-shadow (text set): none, or a comma-separated
 * list of shadows (the first CSS_SHADOWS of them are kept), in the parse's
 * arena.  A text shadow has no inset and no spread (not even a zero one).
 * Every shadow of the list is checked, kept or not.
 */
static int
values_shadows(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value,
	int text)
{
	struct css_shadow_list *list;
	struct css_declared_shadow spare;
	struct css_declared_shadow *shadow;
	size_t start;
	size_t index;
	size_t used;
	int is_none;
	int error;

	/* The list, kept in the arena. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	value->kind = CSS_VALUE_SHADOWS;
	value->shadows = list;

	/* none is the empty list. */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		is_none = css_ident_equal(&tokens[0], "none");
		if (!is_none)
			return EINVAL;
		return 0;
	}

	/* Each shadow runs to a comma outside the functions. */
	start = 0;
	index = 0;
	while (index <= count) {
		if (index < count && tokens[index].type != CSS_TOKEN_COMMA) {
			used = 1;
			if (tokens[index].type == CSS_TOKEN_FUNCTION)
				used = values_function_length(tokens + index, count - index);
			index += used;
			continue;
		}

		/* One shadow from start to here, kept while there is room. */
		shadow = list->count < CSS_SHADOWS ? &list->shadows[list->count] : &spare;
		error = values_one_shadow(parse, tokens + start, index - start, shadow);
		if (error != 0)
			return error;
		if (text && (shadow->inset || shadow->written > 3))
			return EINVAL;
		if (list->count < CSS_SHADOWS)
			list->count++;

		/* The next shadow starts after the comma. */
		index++;
		start = index;
	}

	/* Succeeded: the shadows are parsed. */
	return 0;
}

/*
 * Parses backdrop-filter: none, or a list of filter functions (blur() takes a length, hue-rotate() an angle, the others a
 * number or a percentage; an argument may be left out).
 */
static int
values_filters(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	static const struct {
		const char *name;
		int kind;
	} names[] = {
		{ "blur", CSS_FILTER_BLUR }, { "brightness", CSS_FILTER_BRIGHTNESS }, { "contrast", CSS_FILTER_CONTRAST },
		{ "grayscale", CSS_FILTER_GRAYSCALE }, { "hue-rotate", CSS_FILTER_HUE_ROTATE }, { "invert", CSS_FILTER_INVERT },
		{ "opacity", CSS_FILTER_OPACITY }, { "saturate", CSS_FILTER_SATURATE }, { "sepia", CSS_FILTER_SEPIA },
		{ "drop-shadow", CSS_FILTER_DROP_SHADOW }
	};
	struct css_filter_list *list;
	struct css_declared_filter *filter;
	size_t index;
	size_t used;
	size_t name;
	size_t parts;
	size_t part_start;
	size_t part_length;
	size_t part_end;
	int found;
	int error;

	/* The list, kept in the arena. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	value->kind = CSS_VALUE_FILTERS;
	value->filters = list;

	/* none is the empty list. */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		if (!css_ident_equal(&tokens[0], "none"))
			return EINVAL;
		return 0;
	}

	/* Each function. */
	index = 0;
	while (index < count) {
		/* Whitespace between the functions. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* A reference to an SVG filter is kept by its URL; it filters nothing here. */
		if (tokens[index].type == CSS_TOKEN_URL || (tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[index], "url"))) {
			struct css_value reference;

			used = tokens[index].type == CSS_TOKEN_URL ? 1U : values_function_length(tokens + index, count - index);
			if (used == 0 || list->count >= CSS_FILTERS)
				return EINVAL;
			error = values_url(parse, tokens + index, used, &reference);
			if (error != 0)
				return error;
			list->filters[list->count].kind = CSS_FILTER_URL;
			list->filters[list->count].url = reference.url;
			list->count++;
			index += used;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_FUNCTION)
			return EINVAL;
		used = values_function_length(tokens + index, count - index);
		if (used < 2U || tokens[index + used - 1U].type != CSS_TOKEN_CLOSE_PAREN || list->count >= CSS_FILTERS)
			return EINVAL;
		found = 0;
		for (name = 0; name < sizeof(names) / sizeof(names[0]); name++) {
			if (css_ident_equal(&tokens[index], names[name].name)) {
				found = 1;
				break;
			}
		}
		if (!found)
			return EINVAL;
		filter = &list->filters[list->count];
		filter->kind = names[name].kind;

		/* drop-shadow() takes a shadow's offsets, an optional blur and a color (no inset, no spread). */
		if (filter->kind == CSS_FILTER_DROP_SHADOW) {
			if (used < 3U)
				return EINVAL;
			error = values_one_shadow(parse, tokens + index + 1U, used - 2U, &filter->shadow);
			if (error != 0)
				return error;
			if (filter->shadow.inset || filter->shadow.written > 3)
				return EINVAL;
			list->count++;
			index += used;
			continue;
		}

		/* No argument is the default (one, or zero for blur and hue-rotate). */
		memset(&filter->amount, 0, sizeof(filter->amount));
		filter->amount.kind = CSS_VALUE_LENGTH;
		filter->amount.unit = CSS_DUNIT_PX;
		if (filter->kind != CSS_FILTER_BLUR && filter->kind != CSS_FILTER_HUE_ROTATE)
			filter->amount.number = 1.0f;

		/* Otherwise one component (a token or a math function), with whitespace around it allowed. */
		parts = values_components(tokens + index + 1U, used - 2U, &part_start, &part_length, 1U);
		if (parts > 0) {
			part_end = index + 1U + part_start + part_length;
			while (part_end < index + used - 1U && tokens[part_end].type == CSS_TOKEN_WHITESPACE)
				part_end++;
			if (part_length < 1U || part_end != index + used - 1U)
				return EINVAL;
			error = values_filter_argument(parse, &tokens[index + 1U + part_start], part_length, filter->kind, &filter->amount);
			if (error != 0)
				return error;
		}
		list->count++;
		index += used;
	}

	/* Succeeded: the functions are parsed. */
	return 0;
}

/* Parses one filter function's argument: a length for blur, an angle in degrees for hue-rotate, else a non-negative number or percentage. */
static int
values_filter_argument(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int kind,
	struct css_value *amount)
{
	struct values_fixed fixed;
	const struct css_token *token;
	size_t index;
	double number;
	static const struct {
		const char *name;
		double scale;
	} angles[] = { { "deg", 1.0 }, { "grad", 0.9 }, { "rad", 57.29577951308232 }, { "turn", 360.0 } };

	token = &tokens[0];
	amount->kind = CSS_VALUE_LENGTH;
	if (count > 1U && token->type == CSS_TOKEN_FUNCTION) {
		if (kind == CSS_FILTER_BLUR) {
			if (parse == NULL || values_calc(parse, CSS_PROP_WIDTH, tokens, count, amount) != 0)
				return EINVAL;
			if (amount->unit == CSS_DUNIT_CALC && values_calc_has_percent(amount->calc))
				return EINVAL;
			return 0;
		}
		if (values_fixed_calc(tokens, count, &fixed) != 0)
			return EINVAL;
		amount->unit = CSS_DUNIT_PX;
		if (kind == CSS_FILTER_HUE_ROTATE) {
			if (fixed.type != VALUES_FIXED_ANGLE)
				return EINVAL;
			amount->number = (float)fixed.value;
			return 0;
		}
		if (fixed.type == VALUES_FIXED_NUMBER) {
			number = fixed.value;
		} else if (fixed.type == VALUES_FIXED_PERCENT) {
			number = fixed.value / 100.0;
		} else {
			return EINVAL;
		}
		if (number < 0.0)
			number = 0.0;
		if ((kind == CSS_FILTER_GRAYSCALE || kind == CSS_FILTER_INVERT ||
		     kind == CSS_FILTER_OPACITY || kind == CSS_FILTER_SEPIA) && number > 1.0)
			number = 1.0;
		amount->number = (float)number;
		return 0;
	}
	if (count != 1U)
		return EINVAL;
	if (kind == CSS_FILTER_BLUR) {
		/* A non-negative length. */
		if (values_length(token, 0, amount) != 0 || amount->unit == CSS_DUNIT_PERCENT || amount->number < 0)
			return EINVAL;
		return 0;
	}
	if (kind == CSS_FILTER_HUE_ROTATE) {
		/* An angle, or zero. */
		amount->unit = CSS_DUNIT_PX;
		if (token->type == CSS_TOKEN_NUMBER && token->number == 0) {
			amount->number = 0;
			return 0;
		}
		if (token->type != CSS_TOKEN_DIMENSION)
			return EINVAL;
		for (index = 0; index < sizeof(angles) / sizeof(angles[0]); index++) {
			if (css_ident_equal(token, angles[index].name)) {
				number = token->number * angles[index].scale;
				amount->number = (float)number;
				return 0;
			}
		}
		return EINVAL;
	}

	/* A non-negative number, or a percentage of one. */
	amount->unit = CSS_DUNIT_PX;
	if (token->type == CSS_TOKEN_NUMBER && token->number >= 0) {
		amount->number = (float)token->number;
		return 0;
	}
	if (token->type == CSS_TOKEN_PERCENTAGE && token->number >= 0) {
		amount->number = (float)(token->number / 100.0);
		return 0;
	}
	return EINVAL;
}

/*
 * Parses one shadow: inset, two to four lengths and a color, each at most once and in any order, the lengths written
 * together (nothing between them).
 */
static int
values_one_shadow(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_shadow *shadow)
{
	struct css_value candidate;
	size_t starts[7];
	size_t lengths[7];
	size_t components;
	size_t index;
	size_t lengths_seen;
	int lengths_closed;
	int colors_seen;
	int is_inset;
	int error;

	/* No shadow is the default: black, all lengths zero pixels. */
	memset(shadow, 0, sizeof(*shadow));
	shadow->color = CSS_CURRENT_COLOR;
	for (index = 0; index < 4U; index++) {
		shadow->lengths[index].kind = CSS_VALUE_LENGTH;
		shadow->lengths[index].unit = CSS_DUNIT_PX;
	}

	/* Each component is inset, a length or a color. */
	components = values_components(tokens, count, starts, lengths, 7);
	if (components < 2 || components > 6)
		return EINVAL;
	lengths_seen = 0;
	lengths_closed = 0;
	colors_seen = 0;
	for (index = 0; index < components; index++) {
		is_inset = 0;
		if (lengths[index] == 1 && tokens[starts[index]].type == CSS_TOKEN_IDENT)
			is_inset = css_ident_equal(&tokens[starts[index]], "inset");
		if (is_inset) {
			if (shadow->inset)
				return EINVAL;
			shadow->inset = 1;
			lengths_closed = lengths_seen > 0;
			continue;
		}

		/* A length (four at most). */
		memset(&candidate, 0, sizeof(candidate));
		error = EINVAL;
		if (lengths[index] == 1 && lengths_seen < 4U)
			error = values_length(&tokens[starts[index]], 0, &candidate);

		/* A calculation (calc(), min(), max(), clamp()) is a length too. */
		if (error != 0 && parse != NULL && lengths_seen < 4U && tokens[starts[index]].type == CSS_TOKEN_FUNCTION &&
		    (css_ident_equal(&tokens[starts[index]], "calc") || css_ident_equal(&tokens[starts[index]], "min") ||
		    css_ident_equal(&tokens[starts[index]], "max") || css_ident_equal(&tokens[starts[index]], "clamp"))) {
			memset(&candidate, 0, sizeof(candidate));
			error = values_calc(parse, CSS_PROP_TEXT_SHADOW, tokens + starts[index], lengths[index], &candidate);
		}
		if (error == 0) {
			/* A shadow's lengths take no percentage, not even in a calculation. */
			if (candidate.unit == CSS_DUNIT_PERCENT || (candidate.unit == CSS_DUNIT_CALC && values_calc_has_percent(candidate.calc)))
				return EINVAL;

			/* The lengths run together: none after an inset or a color that follows them. */
			if (lengths_closed)
				return EINVAL;
			shadow->lengths[lengths_seen] = candidate;
			lengths_seen++;
			continue;
		}

		/* Otherwise a color, written once. */
		if (colors_seen)
			return EINVAL;
		if (parse != NULL) {
			memset(&candidate, 0, sizeof(candidate));
			error = values_color_into(parse, tokens + starts[index], lengths[index], &candidate);
			if (error != 0)
				return error;
			shadow->color = candidate.color;
			shadow->spaced = candidate.spaced;
		} else {
			error = css_parse_color(tokens + starts[index], lengths[index], &shadow->color);
			if (error != 0)
				return error;
		}
		colors_seen = 1;
		lengths_closed = lengths_seen > 0;
	}

	/* The two offsets are required, and a blur written out cannot be negative. */
	shadow->written = (int)lengths_seen;
	if (lengths_seen < 2U)
		return EINVAL;
	if (lengths_seen > 2U && shadow->lengths[2].unit != CSS_DUNIT_CALC && shadow->lengths[2].number < 0)
		return EINVAL;

	/* Succeeded: the shadow is parsed. */
	return 0;
}

/* Parses the outline shorthand: a width, a style and a color in any order (medium, none and currentcolor when missing). */
static int
values_outline(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	return values_line(parse, values_outline_properties, tokens, count, out, made);
}

/*
 * Parses a shorthand of a line's width, style and color in any order (medium, none and currentcolor when missing);
 * properties names the width, style and color longhands.
 */
static int
values_line(
	struct css_parse *parse,
	const int *properties,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value width;
	struct css_value style;
	struct css_value color;
	struct css_value candidate;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	int error;

	/* The defaults: medium, none, currentcolor. */
	memset(&width, 0, sizeof(width));
	width.kind = CSS_VALUE_LENGTH;
	width.number = 3;
	width.unit = CSS_DUNIT_PX;
	memset(&style, 0, sizeof(style));
	style.kind = CSS_VALUE_KEYWORD;
	style.keyword = CSS_BORDER_NONE;
	memset(&color, 0, sizeof(color));
	color.kind = CSS_VALUE_COLOR;
	color.color = CSS_CURRENT_COLOR;

	/* Each component is a style, a width or a color. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0 || components > 3)
		return EINVAL;
	for (index = 0; index < components; index++) {
		error = values_single(parse, properties[1], tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			style = candidate;
			continue;
		}

		/* Or a width. */
		error = values_single(parse, properties[0], tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			width = candidate;
			continue;
		}

		/* Or a color. */
		error = values_single(parse, properties[2], tokens + starts[index], lengths[index], &candidate);
		if (error == 0) {
			color = candidate;
			continue;
		}

		/* Anything else spoils the shorthand. */
		return EINVAL;
	}

	/* The three longhands. */
	values_add(out, made, properties[0], &width);
	values_add(out, made, properties[1], &style);
	values_add(out, made, properties[2], &color);

	/* Succeeded: the longhands are declared. */
	return 0;
}

/* Parses contain-intrinsic-size: one or two of none, a length or auto with one of them; one is both of the sizes. */
static int
values_intrinsic_size(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value values[2];
	size_t starts[6];
	size_t lengths[6];
	size_t components;
	size_t index;
	size_t groups;
	size_t last;
	int error;

	/* Each size is a component, or auto and the component after it. */
	components = values_components(tokens, count, starts, lengths, 6);
	if (components == 0 || components > 4)
		return EINVAL;
	groups = 0;
	for (index = 0; index < components; index++) {
		if (groups >= 2U)
			return EINVAL;
		last = index;
		if (lengths[index] == 1U && tokens[starts[index]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[starts[index]], "auto")) {
			if (index + 1U >= components)
				return EINVAL;
			last = index + 1U;
		}
		error = values_single(parse, CSS_PROP_CONTAIN_INTRINSIC_WIDTH, tokens + starts[index],
		    starts[last] + lengths[last] - starts[index], &values[groups]);
		if (error != 0)
			return error;
		groups++;
		index = last;
	}

	/* One size is both. */
	if (groups < 2U)
		values[1] = values[0];
	values_add(out, made, CSS_PROP_CONTAIN_INTRINSIC_WIDTH, &values[0]);
	values_add(out, made, CSS_PROP_CONTAIN_INTRINSIC_HEIGHT, &values[1]);

	/* Succeeded: two longhands. */
	return 0;
}

/* Parses the marker shorthand (none or url()) into marker-start, marker-mid and marker-end. */
static int
values_marker(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value parsed;
	int error;

	/* Accepts none or a url() reference. */
	memset(&parsed, 0, sizeof(parsed));
	if (count == 1U && tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "none")) {
		parsed.kind = CSS_VALUE_KEYWORD;
		parsed.keyword = 0;
		error = 0;
	} else if (tokens[0].type == CSS_TOKEN_URL ||
	    (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url"))) {
		error = values_url(parse, tokens, count, &parsed);
	} else {
		error = EINVAL;
	}
	if (error != 0)
		return error;

	/* Expands the parsed reference to all three marker longhands. */
	values_add(out, made, CSS_PROP_MARKER_START, &parsed);
	values_add(out, made, CSS_PROP_MARKER_MID, &parsed);
	values_add(out, made, CSS_PROP_MARKER_END, &parsed);
	return 0;
}

/* Parses clip-path: a url() as the reference to a clipPath; none, a basic shape or a reference box as values_clip_shape does. */
static int
values_clip_path(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	/* A reference to a clipPath. */
	if (tokens[0].type == CSS_TOKEN_URL || (tokens[0].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[0], "url")))
		return values_url(parse, tokens, count, value);

	/* Any other value is a shape, a reference box, or both. */
	return values_clip_shape(parse, tokens, count, value);
}

/*
 * Parses clip-path: none, or a basic shape (circle(), ellipse(), inset(),
 * polygon(), path()) with a reference box (the border box when none is
 * given) as a shape in the parse's arena; a box alone is the box itself.
 */
static int
values_clip_shape(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_declared_shape *shape;
	const struct css_token *token;
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int have_box;
	int error;

	/* none is the keyword 0. */
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = 0;
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2U)
		return EINVAL;
	if (components == 1U && tokens[starts[0]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[starts[0]], "none"))
		return 0;

	/* The shape, in the parse's arena, in the border box unless a box names another. */
	shape = wb_arena_zalloc(parse->arena, sizeof(*shape));
	if (shape == NULL)
		return ENOMEM;
	shape->box = CSS_SHAPE_BORDER_BOX;
	have_box = 0;
	for (index = 0; index < components; index++) {
		token = &tokens[starts[index]];

		/* A reference box, kept as written (layout reads fill-box, stroke-box and view-box as CSS boxes). */
		if (token->type == CSS_TOKEN_IDENT) {
			if (have_box)
				return EINVAL;
			have_box = 1;
			if (css_ident_equal(token, "margin-box"))
				shape->box = CSS_SHAPE_MARGIN_BOX;
			else if (css_ident_equal(token, "padding-box"))
				shape->box = CSS_SHAPE_PADDING_BOX;
			else if (css_ident_equal(token, "content-box"))
				shape->box = CSS_SHAPE_CONTENT_BOX;
			else if (css_ident_equal(token, "fill-box"))
				shape->box = CSS_SHAPE_FILL_BOX;
			else if (css_ident_equal(token, "stroke-box"))
				shape->box = CSS_SHAPE_STROKE_BOX;
			else if (css_ident_equal(token, "view-box"))
				shape->box = CSS_SHAPE_VIEW_BOX;
			else if (!css_ident_equal(token, "border-box"))
				return EINVAL;
			continue;
		}

		/* One basic shape. */
		if (token->type != CSS_TOKEN_FUNCTION || shape->kind != 0)
			return EINVAL;
		if (css_ident_equal(token, "path"))
			error = values_clip_path_data(parse, token, lengths[index], shape);
		else
			error = values_shape_basic(parse, token, lengths[index], shape);
		if (error != 0)
			return error;
	}

	/* A box alone is the box, with its rounded corners. */
	if (shape->kind == 0)
		shape->kind = CSS_SHAPE_BOX;

	/* Succeeded: the shape is parsed. */
	value->kind = CSS_VALUE_SHAPE;
	value->shape = shape;
	return 0;
}

/*
 * Parses path(): an optional fill rule, then the path data as a string, kept
 * as the polygon of the rectangle around the path (pixels of the reference
 * box).
 */
static int
values_clip_path_data(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_shape *shape)
{
	const struct css_token *items[4];
	size_t spans[4];
	struct vec_path_view view;
	struct vec_path path;
	struct vec_rect bounds;
	char *text;
	size_t found;
	size_t index;
	int complete;
	int error;

	/* The arguments: a fill rule and its comma, then one string (a fourth item is too many). */
	if (count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	found = values_shape_items(tokens + 1, count - 2U, items, spans, 4);
	if (found == 3U) {
		if (items[0]->type != CSS_TOKEN_IDENT || items[1]->type != CSS_TOKEN_COMMA ||
		    (!css_ident_equal(items[0], "nonzero") && !css_ident_equal(items[0], "evenodd")))
			return EINVAL;
	} else if (found != 1U) {
		return EINVAL;
	}
	if (items[found - 1U]->type != CSS_TOKEN_STRING)
		return EINVAL;

	/* The data as text: path data is ASCII. */
	text = wb_arena_alloc(parse->arena, items[found - 1U]->length + 1U);
	if (text == NULL)
		return ENOMEM;
	for (index = 0; index < items[found - 1U]->length; index++) {
		if (items[found - 1U]->text[index] == 0 || items[found - 1U]->text[index] >= 0x80U)
			return EINVAL;
		text[index] = (char)items[found - 1U]->text[index];
	}
	text[index] = '\0';

	/* The rectangle around the path; data that draws nothing is an error. */
	vec_path_init(&path);
	error = svg_path_data_parse(text, &path, &complete);
	if (error == 0) {
		vec_path_view_of(&path, &view);
		error = vec_path_bounds(&view, &bounds);
	}
	vec_path_release(&path);
	if (error != 0 || !complete)
		return EINVAL;

	/* Its corners, clockwise from the top left. */
	shape->points = wb_arena_zalloc(parse->arena, 4U * sizeof(*shape->points));
	if (shape->points == NULL)
		return ENOMEM;
	shape->kind = CSS_SHAPE_POLYGON;
	shape->evenodd = found == 3U && css_ident_equal(items[0], "evenodd");
	shape->path_data = text;
	shape->point_count = 4;
	for (index = 0; index < 4U; index++) {
		shape->points[index][0].kind = CSS_VALUE_LENGTH;
		shape->points[index][0].unit = CSS_DUNIT_PX;
		shape->points[index][0].number = index == 0 || index == 3U ? bounds.left : bounds.right;
		shape->points[index][1].kind = CSS_VALUE_LENGTH;
		shape->points[index][1].unit = CSS_DUNIT_PX;
		shape->points[index][1].number = index < 2U ? bounds.top : bounds.bottom;
	}
	return 0;
}

/*
 * Collects the component values (a token, or a function such as calc() with
 * its arguments) that are not whitespace as items, each with its number of
 * tokens in spans; returns how many (up to max).
 */
static size_t
values_shape_items(
	const struct css_token *tokens,
	size_t count,
	const struct css_token **items,
	size_t *spans,
	size_t max)
{
	size_t index;
	size_t made;

	/* Each component that is not whitespace is an item. */
	made = 0;
	index = 0;
	while (index < count && made < max) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		items[made] = &tokens[index];
		spans[made] = values_function_length(&tokens[index], count - index);
		index += spans[made];
		made++;
	}

	/* Reports how many. */
	return made;
}

/*
 * Parses a length or percentage of span tokens, negative only when allowed,
 * or a calc(), min(), max() or clamp() of them (whose sign is known only
 * once it is computed).
 */
static int
values_shape_length(
	struct css_parse *parse,
	const struct css_token *token,
	size_t span,
	int allow_negative,
	struct css_value *value)
{
	int error;

	/* A calculation. */
	if (token->type == CSS_TOKEN_FUNCTION && (css_ident_equal(token, "calc") || css_ident_equal(token, "-webkit-calc") ||
	    css_ident_equal(token, "min") || css_ident_equal(token, "max") || css_ident_equal(token, "clamp")))
		return values_calc(parse, CSS_PROP_CLIP_PATH, token, span, value);

	/* A length or a percentage. */
	if (span != 1U)
		return EINVAL;
	error = values_length(token, 0, value);
	if (error != 0)
		return error;
	if (!allow_negative && value->number < 0)
		return EINVAL;
	return 0;
}

/* Sets a value to a percentage. */
static void
values_shape_percent(
	struct css_value *value,
	float percent)
{
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_LENGTH;
	value->number = percent;
	value->unit = CSS_DUNIT_PERCENT;
}

/* Parses the position after "at" in circle() and ellipse() into the shape's center. */
static int
values_shape_position(
	struct css_parse *parse,
	const struct css_token **items,
	const size_t *spans,
	size_t count,
	struct css_declared_shape *shape)
{
	struct css_value offset;
	size_t index;
	int axis;
	int set[2];
	int is_length;
	int end;
	int error;

	/* The center unless said otherwise. */
	values_shape_percent(&shape->at[0], 50.0f);
	values_shape_percent(&shape->at[1], 50.0f);
	set[0] = 0;
	set[1] = 0;
	if (count == 0 || count > 4U)
		return EINVAL;
	for (index = 0; index < count; index++) {
		is_length = items[index]->type != CSS_TOKEN_IDENT;

		/* A length or a percentage alone is the x, then the y. */
		if (is_length) {
			axis = set[0] ? 1 : 0;
			if (set[axis])
				return EINVAL;
			error = values_shape_length(parse, items[index], spans[index], 1, &shape->at[axis]);
			if (error != 0)
				return error;
			set[axis] = 1;
			continue;
		}

		/* A keyword names a side, or the center of the axis not yet set. */
		end = 0;
		axis = -1;
		if (css_ident_equal(items[index], "left")) {
			axis = 0;
		} else if (css_ident_equal(items[index], "right")) {
			axis = 0;
			end = 1;
		} else if (css_ident_equal(items[index], "top")) {
			axis = 1;
		} else if (css_ident_equal(items[index], "bottom")) {
			axis = 1;
			end = 1;
		} else if (css_ident_equal(items[index], "center")) {
			axis = set[0] ? 1 : 0;
			if (!set[0] && index + 1U < count && items[index + 1U]->type == CSS_TOKEN_IDENT &&
			    (css_ident_equal(items[index + 1U], "left") || css_ident_equal(items[index + 1U], "right")))
				axis = 1;
		} else {
			return EINVAL;
		}
		if (set[axis])
			return EINVAL;
		set[axis] = 1;
		if (css_ident_equal(items[index], "center")) {
			values_shape_percent(&shape->at[axis], 50.0f);
			continue;
		}

		/* The offset from that side: none is the side itself, 0%. */
		values_shape_percent(&offset, 0.0f);
		if (index + 1U < count && items[index + 1U]->type != CSS_TOKEN_IDENT) {
			error = values_shape_length(parse, items[index + 1U], spans[index + 1U], 1, &offset);
			if (error != 0)
				return error;
			index++;
		}
		shape->at[axis] = offset;
		shape->at_end[axis] = end;
	}

	/* Succeeded: the center is read. */
	return 0;
}

/* Parses a radius of circle() or ellipse(): a length, a percentage, or closest-side or farthest-side. */
static int
values_shape_radius(
	struct css_parse *parse,
	const struct css_token *token,
	size_t span,
	struct css_declared_shape *shape,
	size_t axis)
{
	if (token->type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(token, "closest-side")) {
			shape->radius_keyword[axis] = CSS_SHAPE_CLOSEST;
			return 0;
		}
		if (css_ident_equal(token, "farthest-side")) {
			shape->radius_keyword[axis] = CSS_SHAPE_FARTHEST;
			return 0;
		}
		return EINVAL;
	}
	return values_shape_length(parse, token, span, 0, &shape->radius[axis]);
}

/* Reads border-radius style lists (one to four values) into the four corners of one axis. */
static int
values_shape_corners(
	struct css_parse *parse,
	const struct css_token **items,
	const size_t *spans,
	size_t count,
	struct css_declared_shape *shape,
	size_t axis)
{
	struct css_value list[4];
	size_t index;
	int error;

	/* One to four non-negative lengths. */
	if (count == 0 || count > 4U)
		return EINVAL;
	for (index = 0; index < count; index++) {
		error = values_shape_length(parse, items[index], spans[index], 0, &list[index]);
		if (error != 0)
			return error;
	}

	/* The corners as border-radius gives them: top left, top right, bottom right, bottom left. */
	shape->round[0][axis] = list[0];
	shape->round[1][axis] = count > 1U ? list[1] : list[0];
	shape->round[2][axis] = count > 2U ? list[2] : list[0];
	shape->round[3][axis] = count > 3U ? list[3] : (count > 1U ? list[1] : list[0]);
	return 0;
}

/* Parses a basic shape function (circle, ellipse, inset, xywh, rect, polygon) into a declared shape. */
static int
values_shape_basic(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_shape *shape)
{
	const struct css_token *items[64];
	size_t spans[64];
	const struct css_token *args;
	size_t arg_count;
	size_t found;
	size_t at;
	size_t slash;
	size_t index;
	size_t point;
	size_t part;
	size_t span;
	size_t vertices;
	int error;

	/* The arguments between the parentheses. */
	if (count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	args = tokens + 1;
	arg_count = count - 2U;

	/* shape(): a fill rule, a start and the commands of a path. */
	if (css_ident_equal(&tokens[0], "shape"))
		return values_shape_function(parse, tokens, count, shape);

	/* circle() and ellipse(): radii, then "at" and a position. */
	if (css_ident_equal(&tokens[0], "circle") || css_ident_equal(&tokens[0], "ellipse")) {
		found = values_shape_items(args, arg_count, items, spans, 64);
		at = found;
		for (index = 0; index < found; index++) {
			if (items[index]->type == CSS_TOKEN_IDENT && css_ident_equal(items[index], "at")) {
				at = index;
				break;
			}
		}
		if (css_ident_equal(&tokens[0], "circle")) {
			shape->kind = CSS_SHAPE_CIRCLE;
			if (at > 1U)
				return EINVAL;
			shape->radius_keyword[0] = CSS_SHAPE_CLOSEST;
			if (at == 1U) {
				shape->radius_keyword[0] = 0;
				error = values_shape_radius(parse, items[0], spans[0], shape, 0);
				if (error != 0)
					return error;
			}
		} else {
			shape->kind = CSS_SHAPE_ELLIPSE;
			if (at != 0 && at != 2U)
				return EINVAL;
			shape->radius_keyword[0] = CSS_SHAPE_CLOSEST;
			shape->radius_keyword[1] = CSS_SHAPE_CLOSEST;
			for (index = 0; index < at; index++) {
				shape->radius_keyword[index] = 0;
				error = values_shape_radius(parse, items[index], spans[index], shape, index);
				if (error != 0)
					return error;
			}
		}
		if (at < found) {
			shape->at_given = 1;
			return values_shape_position(parse, items + at + 1U, spans + at + 1U, found - at - 1U, shape);
		}
		values_shape_percent(&shape->at[0], 50.0f);
		values_shape_percent(&shape->at[1], 50.0f);
		return 0;
	}

	/*
	 * inset(): up to four lengths, then "round" and the corner radii; xywh() and rect() are an inset() of four edges:
	 * xywh()'s width and height not negative, rect()'s edges each a length or auto.
	 */
	if (css_ident_equal(&tokens[0], "inset") || css_ident_equal(&tokens[0], "xywh") || css_ident_equal(&tokens[0], "rect")) {
		shape->kind = CSS_SHAPE_INSET;
		if (css_ident_equal(&tokens[0], "xywh"))
			shape->edges = CSS_SHAPE_EDGES_XYWH;
		else if (css_ident_equal(&tokens[0], "rect"))
			shape->edges = CSS_SHAPE_EDGES_RECT;
		found = values_shape_items(args, arg_count, items, spans, 64);
		at = found;
		for (index = 0; index < found; index++) {
			if (items[index]->type == CSS_TOKEN_IDENT && css_ident_equal(items[index], "round")) {
				at = index;
				break;
			}
		}
		if (at == 0 || at > 4U || (shape->edges != 0 && at != 4U))
			return EINVAL;
		for (index = 0; index < at; index++) {
			if (shape->edges == CSS_SHAPE_EDGES_RECT && items[index]->type == CSS_TOKEN_IDENT && css_ident_equal(items[index], "auto")) {
				shape->inset[index].kind = CSS_VALUE_KEYWORD;
				shape->inset[index].keyword = CSS_UNIT_AUTO;
				continue;
			}
			error = values_shape_length(parse, items[index], spans[index], shape->edges != CSS_SHAPE_EDGES_XYWH || index < 2U,
			    &shape->inset[index]);
			if (error != 0)
				return error;
		}
		if (at < 2U)
			shape->inset[1] = shape->inset[0];
		if (at < 3U)
			shape->inset[2] = shape->inset[0];
		if (at < 4U)
			shape->inset[3] = shape->inset[1];
		if (at == found)
			return 0;

		/* The radii: the horizontal list, then "/" and the vertical list. */
		slash = found;
		for (index = at + 1U; index < found; index++) {
			if (items[index]->type == CSS_TOKEN_DELIM && items[index]->delim == '/') {
				slash = index;
				break;
			}
		}
		shape->rounded = 1;
		error = values_shape_corners(parse, items + at + 1U, spans + at + 1U, slash - at - 1U, shape, 0);
		if (error != 0)
			return error;
		if (slash < found)
			return values_shape_corners(parse, items + slash + 1U, spans + slash + 1U, found - slash - 1U, shape, 1);
		for (index = 0; index < 4U; index++)
			shape->round[index][1] = shape->round[index][0];
		return 0;
	}

	/* polygon(): optional [ <fill-rule> || round <length> ] and comma, then comma-separated pairs of lengths. */
	if (css_ident_equal(&tokens[0], "polygon")) {
		int has_rule;
		int has_round;

		shape->kind = CSS_SHAPE_POLYGON;
		index = 0;
		point = 0;
		has_rule = 0;
		has_round = 0;

		/* Optional fill-rule, then optional round <length>, followed by a comma. */
		while (index < arg_count && args[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index < arg_count && args[index].type == CSS_TOKEN_IDENT &&
		    (css_ident_equal(&args[index], "nonzero") || css_ident_equal(&args[index], "evenodd"))) {
			shape->evenodd = css_ident_equal(&args[index], "evenodd");
			has_rule = 1;
			index++;
			while (index < arg_count && args[index].type == CSS_TOKEN_WHITESPACE)
				index++;
		}
		if (index < arg_count && args[index].type == CSS_TOKEN_IDENT && css_ident_equal(&args[index], "round")) {
			index++;
			while (index < arg_count && args[index].type == CSS_TOKEN_WHITESPACE)
				index++;
			if (index >= arg_count || args[index].type == CSS_TOKEN_COMMA)
				return EINVAL;
			span = values_function_length(&args[index], arg_count - index);
			error = values_shape_length(parse, &args[index], span, 0, &shape->round[0][0]);
			if (error != 0)
				return error;
			if (args[index].type == CSS_TOKEN_PERCENTAGE)
				return EINVAL;
			shape->rounded = 1;
			has_round = 1;
			index += span;
		}
		if (has_rule || has_round) {
			while (index < arg_count && args[index].type == CSS_TOKEN_WHITESPACE)
				index++;
			if (index >= arg_count || args[index].type != CSS_TOKEN_COMMA)
				return EINVAL;
			index++;
		}

		/* The vertices, one more than the commas after the fill rule (a function's own commas are inside it), in the arena. */
		vertices = 1;
		for (at = index; at < arg_count; at += values_function_length(&args[at], arg_count - at)) {
			if (args[at].type == CSS_TOKEN_COMMA)
				vertices++;
		}
		shape->points = wb_arena_zalloc(parse->arena, vertices * sizeof(*shape->points));
		if (shape->points == NULL)
			return ENOMEM;

		/* Each vertex: two lengths up to the next comma. */
		while (index < arg_count) {
			part = 0;
			while (index < arg_count && args[index].type != CSS_TOKEN_COMMA) {
				span = values_function_length(&args[index], arg_count - index);
				if (args[index].type != CSS_TOKEN_WHITESPACE) {
					if (part >= 2U || point >= vertices)
						return EINVAL;
					error = values_shape_length(parse, &args[index], span, 1, &shape->points[point][part]);
					if (error != 0)
						return error;
					part++;
				}
				index += span;
			}
			if (part != 2U)
				return EINVAL;
			point++;
			if (index < arg_count)
				index++;
		}
		if (point == 0)
			return EINVAL;
		shape->point_count = (unsigned)point;
		return 0;
	}

	/* Anything else is not a basic shape. */
	return EINVAL;
}

/* A keyword of hline or vline and the percentage it stands for. */
struct values_shape_stop {
	const char *name;
	float percent;
};

/* The most components of one command of shape(): a command with two control points, each a position, is the longest. */
#define VALUES_SHAPE_COMMAND_ITEMS 16U

/* Tells whether a component is the identifier a word names. */
static int
values_shape_word(
	const struct css_token *token,
	const char *word)
{
	return token->type == CSS_TOKEN_IDENT && css_ident_equal(token, word);
}

/* Reads a position of one to four components into the x and the y of a point. */
static int
values_shape_place(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t count,
	struct css_value *point)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	size_t index;

	/* One to four components make a position; three are not taken. */
	if (count == 0 || count > VALUES_POSITION_PARTS)
		return EINVAL;
	for (index = 0; index < count; index++) {
		parts[index].tokens = items[index];
		parts[index].count = spans[index];
	}
	return values_position_parts(parse, parts, count, 0, &point[0], &point[1]);
}

/* Reads the end point of a command: after "to" a position, after "by" two lengths (negative ones too). */
static int
values_shape_point(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t count,
	int by,
	struct css_value *point)
{
	size_t index;
	int error;

	/* A position. */
	if (!by)
		return values_shape_place(parse, items, spans, count, point);

	/* Two lengths. */
	if (count != 2U)
		return EINVAL;
	for (index = 0; index < 2U; index++) {
		if (items[index]->type == CSS_TOKEN_IDENT)
			return EINVAL;
		error = values_shape_length(parse, items[index], spans[index], 1, &point[index]);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Reads the one value of hline or vline: after "to" a length or an edge keyword (as a percentage), after "by" a length. */
static int
values_shape_axis(
	struct css_parse *parse,
	const struct css_token *item,
	size_t span,
	int by,
	int vertical,
	struct css_value *value)
{
	static const struct values_shape_stop horizontal[] = {
		{"left", 0.0f}, {"center", 50.0f}, {"right", 100.0f}, {"x-start", 0.0f}, {"x-end", 100.0f},
	};
	static const struct values_shape_stop vertical_stops[] = {
		{"top", 0.0f}, {"center", 50.0f}, {"bottom", 100.0f}, {"y-start", 0.0f}, {"y-end", 100.0f},
	};
	const struct values_shape_stop *stops;
	size_t index;

	/* A keyword is a place along the axis. */
	if (item->type == CSS_TOKEN_IDENT) {
		if (by)
			return EINVAL;
		stops = vertical ? vertical_stops : horizontal;
		for (index = 0; index < 5U; index++) {
			if (css_ident_equal(item, stops[index].name)) {
				values_shape_percent(value, stops[index].percent);
				return 0;
			}
		}
		return EINVAL;
	}

	/* A length, negative when it is relative. */
	return values_shape_length(parse, item, span, 1, value);
}

/* Reads a control point of curve or smooth: a position or two lengths, with the point they are from when "from" says one. */
static int
values_shape_control(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t count,
	int by,
	struct css_value *point,
	int *anchor)
{
	size_t index;
	int error;

	/* Two lengths and "from start", "from end" or "from origin". */
	if (count >= 3U && values_shape_word(items[count - 2U], "from")) {
		if (count != 4U)
			return EINVAL;
		if (values_shape_word(items[3], "start"))
			*anchor = CSS_SHAPE_FROM_START;
		else if (values_shape_word(items[3], "end"))
			*anchor = CSS_SHAPE_FROM_END;
		else if (values_shape_word(items[3], "origin"))
			*anchor = CSS_SHAPE_FROM_ORIGIN;
		else
			return EINVAL;
		for (index = 0; index < 2U; index++) {
			if (items[index]->type == CSS_TOKEN_IDENT)
				return EINVAL;
			error = values_shape_length(parse, items[index], spans[index], 1, &point[index]);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* Without "from", after "by" the start of the segment, after "to" the origin of the reference box. */
	*anchor = by ? CSS_SHAPE_FROM_START : CSS_SHAPE_FROM_ORIGIN;
	return values_shape_point(parse, items, spans, count, by, point);
}

/* Reads the end point and the control points of curve or smooth: "to" or "by", the end point, and after "with" the controls apart by slashes. */
static int
values_shape_curve(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t found,
	struct css_declared_shape_command *command)
{
	size_t with;
	size_t start;
	size_t index;
	int error;

	/* The end point, up to "with". */
	with = found;
	for (index = 2U; index < found; index++) {
		if (values_shape_word(items[index], "with")) {
			with = index;
			break;
		}
	}
	error = values_shape_point(parse, items + 2, spans + 2, with - 2U, command->by, command->point);
	if (error != 0)
		return error;

	/* A smooth may leave its control point out; a curve may not. */
	if (with == found) {
		if (command->kind == CSS_SHAPE_CURVE)
			return EINVAL;
		return 0;
	}

	/* The control points: one or two, each the components up to a slash. */
	command->controls = 0;
	index = with + 1U;
	for (;;) {
		start = index;
		while (index < found && !(items[index]->type == CSS_TOKEN_DELIM && items[index]->delim == '/'))
			index++;
		if (command->controls >= 2U)
			return EINVAL;
		error = values_shape_control(parse, items + start, spans + start, index - start, command->by,
		    command->control[command->controls], &command->anchor[command->controls]);
		if (error != 0)
			return error;
		command->controls++;
		if (index >= found)
			break;

		/* Past the slash. */
		index++;
	}
	if (command->kind == CSS_SHAPE_SMOOTH && command->controls != 1U)
		return EINVAL;
	return 0;
}

/* Tells whether a component is one of the words that follow the end point of an arc. */
static int
values_shape_arc_word(
	const struct css_token *token)
{
	return values_shape_word(token, "of") || values_shape_word(token, "cw") || values_shape_word(token, "ccw") ||
	    values_shape_word(token, "large") || values_shape_word(token, "small") || values_shape_word(token, "rotate");
}

/* Reads the end point of an arc and what follows it, in any order, each at most once: "of" and the radii (required), cw or ccw, large or small, and "rotate" and an angle. */
static int
values_shape_arc(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t found,
	struct css_declared_shape_command *command)
{
	struct values_fixed fixed;
	float degrees;
	size_t end;
	size_t index;
	size_t radii;
	int have_radii;
	int have_sweep;
	int have_size;
	int have_rotate;
	int error;

	/* The end point, up to the first of the words that follow it. */
	end = 2U;
	while (end < found && !values_shape_arc_word(items[end]))
		end++;
	error = values_shape_point(parse, items + 2, spans + 2, end - 2U, command->by, command->point);
	if (error != 0)
		return error;

	/* The words, each with what it takes. */
	have_radii = 0;
	have_sweep = 0;
	have_size = 0;
	have_rotate = 0;
	index = end;
	while (index < found) {
		if (values_shape_word(items[index], "of")) {
			if (have_radii)
				return EINVAL;
			have_radii = 1;
			index++;

			/* One or two radii, each a length that is not a keyword. */
			radii = 0;
			while (index < found && radii < 2U && items[index]->type != CSS_TOKEN_IDENT) {
				error = values_shape_length(parse, items[index], spans[index], 1, &command->radius[radii]);
				if (error != 0)
					return error;
				radii++;
				index++;
			}
			if (radii == 0)
				return EINVAL;
			command->radii = (unsigned)radii;
		} else if (values_shape_word(items[index], "cw") || values_shape_word(items[index], "ccw")) {
			if (have_sweep)
				return EINVAL;
			have_sweep = 1;
			command->sweep = values_shape_word(items[index], "cw");
			index++;
		} else if (values_shape_word(items[index], "large") || values_shape_word(items[index], "small")) {
			if (have_size)
				return EINVAL;
			have_size = 1;
			command->large = values_shape_word(items[index], "large");
			index++;
		} else if (values_shape_word(items[index], "rotate")) {
			if (have_rotate)
				return EINVAL;
			have_rotate = 1;
			index++;
			if (index >= found)
				return EINVAL;
			if (spans[index] == 1U) {
				error = values_angle(items[index], &degrees);
			} else {
				error = values_fixed_calc(items[index], spans[index], &fixed);
				if (error == 0 && fixed.type != VALUES_FIXED_ANGLE)
					error = EINVAL;
				if (error == 0)
					degrees = (float)fixed.value;
			}
			if (error != 0)
				return error;
			command->rotate = degrees;
			index++;
		} else {
			return EINVAL;
		}
	}
	if (!have_radii)
		return EINVAL;
	return 0;
}

/* Reads one command of shape() from its components: close, or a name, "to" or "by" and what the name takes. */
static int
values_shape_command(
	struct css_parse *parse,
	const struct css_token *const *items,
	const size_t *spans,
	size_t found,
	struct css_declared_shape_command *command)
{
	if (found == 0 || items[0]->type != CSS_TOKEN_IDENT)
		return EINVAL;

	/* close takes nothing. */
	if (values_shape_word(items[0], "close")) {
		if (found != 1U)
			return EINVAL;
		command->kind = CSS_SHAPE_CLOSE;
		return 0;
	}

	/* The others take "to" or "by" and at least one component. */
	if (found < 3U)
		return EINVAL;
	if (values_shape_word(items[1], "by"))
		command->by = 1;
	else if (!values_shape_word(items[1], "to"))
		return EINVAL;

	/* move and line: a point. */
	if (values_shape_word(items[0], "move") || values_shape_word(items[0], "line")) {
		command->kind = values_shape_word(items[0], "move") ? CSS_SHAPE_MOVE : CSS_SHAPE_LINE;
		return values_shape_point(parse, items + 2, spans + 2, found - 2U, command->by, command->point);
	}

	/* hline and vline: one value along an axis. */
	if (values_shape_word(items[0], "hline") || values_shape_word(items[0], "vline")) {
		if (found != 3U)
			return EINVAL;
		command->kind = values_shape_word(items[0], "hline") ? CSS_SHAPE_HLINE : CSS_SHAPE_VLINE;
		return values_shape_axis(parse, items[2], spans[2], command->by, command->kind == CSS_SHAPE_VLINE, &command->point[0]);
	}

	/* curve and smooth. */
	if (values_shape_word(items[0], "curve") || values_shape_word(items[0], "smooth")) {
		command->kind = values_shape_word(items[0], "curve") ? CSS_SHAPE_CURVE : CSS_SHAPE_SMOOTH;
		return values_shape_curve(parse, items, spans, found, command);
	}

	/* arc. */
	if (values_shape_word(items[0], "arc")) {
		command->kind = CSS_SHAPE_ARC;
		return values_shape_arc(parse, items, spans, found, command);
	}
	return EINVAL;
}

/*
 * Parses shape(): an optional fill rule, "from" and a position, then the commands, each after a comma (one comma may
 * end the list).  tokens is the function with its closing parenthesis.
 */
static int
values_shape_function(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_shape *shape)
{
	const struct css_token *items[VALUES_SHAPE_COMMAND_ITEMS + 1U];
	size_t spans[VALUES_SHAPE_COMMAND_ITEMS + 1U];
	const struct css_token *args;
	size_t arg_count;
	size_t sections;
	size_t begin;
	size_t end;
	size_t found;
	size_t index;
	size_t at;
	size_t made;
	int blank;
	int error;

	/* The sections the top-level commas make (a function's own commas are inside it). */
	args = tokens + 1;
	arg_count = count - 2U;
	sections = 1;
	begin = 0;
	for (at = 0; at < arg_count; at += values_function_length(&args[at], arg_count - at)) {
		if (args[at].type == CSS_TOKEN_COMMA) {
			sections++;
			begin = at + 1U;
		}
	}

	/* A last section of nothing but whitespace is a comma that ends the list. */
	blank = 1;
	for (at = begin; at < arg_count; at++) {
		if (args[at].type != CSS_TOKEN_WHITESPACE)
			blank = 0;
	}
	if (blank && sections > 1U)
		sections--;

	/* The fill rule and the start, then at least one command. */
	if (sections < 2U)
		return EINVAL;
	shape->kind = CSS_SHAPE_PATH;
	shape->commands = wb_arena_zalloc(parse->arena, (sections - 1U) * sizeof(*shape->commands));
	if (shape->commands == NULL)
		return ENOMEM;

	/* Each section, up to its comma. */
	begin = 0;
	made = 0;
	for (index = 0; index < sections; index++) {
		end = begin;
		while (end < arg_count && args[end].type != CSS_TOKEN_COMMA)
			end += values_function_length(&args[end], arg_count - end);
		if (index == 0) {
			/* The fill rule (nonzero is the default), "from" and the position. */
			found = values_shape_items(args + begin, end - begin, items, spans, 8);
			at = 0;
			if (found > 0 && values_shape_word(items[0], "evenodd")) {
				shape->evenodd = 1;
				at = 1;
			} else if (found > 0 && values_shape_word(items[0], "nonzero")) {
				at = 1;
			}
			if (found > 6U || at >= found || !values_shape_word(items[at], "from"))
				return EINVAL;
			error = values_shape_place(parse, items + at + 1U, spans + at + 1U, found - at - 1U, shape->from);
		} else {
			/* A command; more components than any command has are an error. */
			found = values_shape_items(args + begin, end - begin, items, spans, VALUES_SHAPE_COMMAND_ITEMS + 1U);
			if (found > VALUES_SHAPE_COMMAND_ITEMS)
				return EINVAL;
			error = values_shape_command(parse, items, spans, found, &shape->commands[made]);
			made++;
		}
		if (error != 0)
			return error;
		begin = end + 1U;
	}
	shape->command_count = (unsigned)made;
	return 0;
}

/*
 * Parses shape-outside: none, a shape box, a basic shape (with a shape box),
 * or a gradient; any other image is an error here.
 */
static int
values_shape_outside(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_declared_shape *shape;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	int have_box;
	int is_gradient;
	int error;

	/* None is the keyword 0. */
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = 0;
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0)
		return EINVAL;
	if (components == 1U && tokens[starts[0]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[starts[0]], "none"))
		return 0;

	/* The shape, in the parse's arena. */
	shape = wb_arena_zalloc(parse->arena, sizeof(*shape));
	if (shape == NULL)
		return ENOMEM;
	have_box = 0;
	for (index = 0; index < components; index++) {
		const struct css_token *token = &tokens[starts[index]];

		/* A reference box. */
		if (token->type == CSS_TOKEN_IDENT) {
			if (have_box)
				return EINVAL;
			have_box = 1;
			if (css_ident_equal(token, "margin-box")) {
				shape->box = CSS_SHAPE_MARGIN_BOX;
			} else if (css_ident_equal(token, "border-box")) {
				shape->box = CSS_SHAPE_BORDER_BOX;
			} else if (css_ident_equal(token, "padding-box")) {
				shape->box = CSS_SHAPE_PADDING_BOX;
			} else if (css_ident_equal(token, "content-box")) {
				shape->box = CSS_SHAPE_CONTENT_BOX;
			} else {
				return EINVAL;
			}
			continue;
		}

		/* A gradient, or a basic shape. */
		if (token->type != CSS_TOKEN_FUNCTION || shape->kind != 0)
			return EINVAL;
		is_gradient = css_gradient_image(token, lengths[index]);
		if (is_gradient) {
			shape->kind = CSS_SHAPE_GRADIENT;
			error = css_gradient_parse(parse, token, lengths[index], &shape->gradient);
		} else {
			error = values_shape_basic(parse, token, lengths[index], shape);
		}
		if (error != 0)
			return error;
	}

	/* A shape box alone is the box itself; a gradient has no box. */
	if (shape->kind == 0) {
		if (!have_box)
			return EINVAL;
		shape->kind = CSS_SHAPE_BOX;
	} else if (shape->kind == CSS_SHAPE_GRADIENT && have_box) {
		return EINVAL;
	}

	/* Succeeded: the shape is parsed. */
	value->kind = CSS_VALUE_SHAPE;
	value->shape = shape;
	return 0;
}

/*
 * Parses clip: auto, or rect() with four lengths or auto edges (top, right,
 * bottom, left; separated by commas or spaces) as an inset in the parse's
 * arena; anything else is an error.
 */
static int
values_clip(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_declared_inset *inset;
	size_t used;
	size_t index;
	size_t made;
	int error;

	/* auto: no clip. */
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = 0;
	if (tokens[0].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[0], "auto"))
		return 0;
	if (tokens[0].type != CSS_TOKEN_FUNCTION || !css_ident_equal(&tokens[0], "rect"))
		return EINVAL;

	/* The arguments, between the function's name and its closing parenthesis. */
	used = values_function_length(tokens, count);
	if (used < 2U)
		return EINVAL;
	inset = wb_arena_zalloc(parse->arena, sizeof(*inset));
	if (inset == NULL)
		return ENOMEM;
	made = 0;
	for (index = 1U; index + 1U < used; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE || tokens[index].type == CSS_TOKEN_COMMA)
			continue;
		if (made == 4U)
			return EINVAL;
		error = values_length(&tokens[index], 1U << CSS_UNIT_AUTO, &inset->lengths[made]);
		if (error != 0)
			return error;
		made++;
	}
	if (made != 4U)
		return EINVAL;

	/* Succeeded: the rectangle is parsed. */
	value->kind = CSS_VALUE_INSET;
	value->inset = inset;
	return 0;
}

/* Parses the auto-placement direction and optional dense packing. */
static int
values_grid_auto_flow(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t index;
	int direction;
	int dense;

	direction = -1;
	dense = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_IDENT)
			return EINVAL;
		if (css_ident_equal(&tokens[index], "row")) {
			if (direction >= 0)
				return EINVAL;
			direction = CSS_GRID_FLOW_ROW;
		} else if (css_ident_equal(&tokens[index], "column")) {
			if (direction >= 0)
				return EINVAL;
			direction = CSS_GRID_FLOW_COLUMN;
		} else if (css_ident_equal(&tokens[index], "dense")) {
			if (dense)
				return EINVAL;
			dense = CSS_GRID_FLOW_DENSE;
		} else {
			return EINVAL;
		}
	}
	if (direction < 0 && !dense)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = (direction == CSS_GRID_FLOW_COLUMN ? CSS_GRID_FLOW_COLUMN : CSS_GRID_FLOW_ROW) | dense;
	return 0;
}

/*
 * Parses a grid template: none, or a list of track sizes
 * (lengths, percentages, fr, auto, min-content and max-content,
 * minmax(), fit-content() as auto, and repeat() with a count), the line
 * names in brackets validated and passed by; kept in the parse's arena.
 */
static int
values_tracks(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_track_list *list;
	size_t index;
	int is_none;
	int error;

	/* The list, kept in the arena. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	value->kind = CSS_VALUE_TRACKS;
	value->tracks = list;

	/* none is the empty list. */
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		is_none = css_ident_equal(&tokens[0], "none");
		if (is_none)
			return 0;
	}

	/* subgrid and its line names. */
	index = values_skip_space(tokens, count, 0);
	if (index < count && tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "subgrid"))
		return values_subgrid(parse, tokens + index + 1U, count - index - 1U, list);

	/* The tracks. */
	error = values_track_list(parse, tokens, count, list, 0);
	if (error != 0)
		return error;

	/* An empty list is not a template. */
	if (list->count == 0)
		return EINVAL;

	/* A template with a repeat() keeps its text for an element that is not a grid container. */
	error = values_declared_text(parse, tokens, count, list);
	if (error != 0)
		return error;

	/* Succeeded: the template is parsed. */
	return 0;
}

/* Writes a number the way a serialization does (an integer without a point, else up to six significant digits). */
static int
values_declared_number(
	double number,
	struct wb_buffer *out)
{
	char text[40];
	int whole;

	/* A whole number that a 64-bit integer holds is written without a point (NaN and the infinities are not). */
	whole = 0;
	if (number >= -9223372036854775808.0 && number < 9223372036854775808.0) {
		if (number == floor(number))
			whole = 1;
	}

	if (whole)
		snprintf(text, sizeof(text), "%lld", (long long)number);
	else
		snprintf(text, sizeof(text), "%.6g", number);
	return wb_buffer_append_string(out, text);
}

/*
 * Keeps the text of a track list that has a repeat() (an element that is not a grid container reports its value
 * as written): the tokens with single spaces, ", " after commas and line names in brackets without inner padding.
 */
static int
values_declared_text(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_track_list *list)
{
	struct wb_buffer text;
	char *kept;
	size_t index;
	int repeats;
	int error;
	int space;

	/* Only a template with a repeat(). */
	repeats = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[index], "repeat"))
			repeats = 1;
		if (tokens[index].type == CSS_TOKEN_FUNCTION && !css_ident_equal(&tokens[index], "repeat") &&
		    !css_ident_equal(&tokens[index], "minmax") && !css_ident_equal(&tokens[index], "fit-content"))
			return 0;
	}
	if (!repeats)
		return 0;

	/* The tokens. */
	wb_buffer_init(&text);
	error = 0;
	space = 0;
	for (index = 0; error == 0 && index < count; index++) {
		switch (tokens[index].type) {
		case CSS_TOKEN_WHITESPACE:
			space = 1;
			continue;
		case CSS_TOKEN_COMMA:
			space = 0;
			error = wb_buffer_append_string(&text, ", ");
			continue;
		case CSS_TOKEN_CLOSE_SQUARE:
		case CSS_TOKEN_CLOSE_PAREN:
			space = 0;
			error = wb_buffer_append_byte(&text, tokens[index].type == CSS_TOKEN_CLOSE_SQUARE ? ']' : ')');
			continue;
		default:
			break;
		}
		if (space && text.length != 0 && text.data[text.length - 1U] != '[' && text.data[text.length - 1U] != '(' &&
		    !(text.length >= 2U && text.data[text.length - 1U] == ' ' && text.data[text.length - 2U] == ','))
			error = wb_buffer_append_byte(&text, ' ');
		space = 0;
		if (error != 0)
			break;
		switch (tokens[index].type) {
		case CSS_TOKEN_OPEN_SQUARE:
			error = wb_buffer_append_byte(&text, '[');
			break;
		case CSS_TOKEN_FUNCTION:
			error = values_token_utf8(&tokens[index], &text);
			if (error == 0)
				error = wb_buffer_append_byte(&text, '(');
			break;
		case CSS_TOKEN_NUMBER:
			error = values_declared_number(tokens[index].number, &text);
			break;
		case CSS_TOKEN_PERCENTAGE:
			error = values_declared_number(tokens[index].number, &text);
			if (error == 0)
				error = wb_buffer_append_byte(&text, '%');
			break;
		case CSS_TOKEN_DIMENSION:
			error = values_declared_number(tokens[index].number, &text);
			if (error == 0)
				error = values_token_utf8(&tokens[index], &text);
			break;
		default:
			error = values_token_utf8(&tokens[index], &text);
			break;
		}
	}
	if (error != 0) {
		wb_buffer_release(&text);
		return error;
	}

	/* Kept in the parse's arena. */
	kept = wb_arena_alloc(parse->arena, text.length + 1U);
	if (kept == NULL) {
		wb_buffer_release(&text);
		return ENOMEM;
	}
	memcpy(kept, text.data, text.length);
	kept[text.length] = '\0';
	list->declared = kept;
	wb_buffer_release(&text);
	return 0;
}

/* Appends a token's text to a buffer as UTF-8. */
static int
values_token_utf8(
	const struct css_token *token,
	struct wb_buffer *out)
{
	size_t index;
	int error;

	/* Each unit (the identifiers of line names are not split across surrogates here). */
	for (index = 0; index < token->length; index++) {
		error = wb_buffer_append_utf8(out, token->text[index]);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Parses one bracketed group of line names into its serialization ("[a b]"); *end is past it. */
static int
values_subgrid_names(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	size_t index,
	struct wb_buffer *out,
	struct css_line_names *group,
	size_t *end)
{
	struct vm_string *name;
	int first;
	int error;

	/* The group's names, each a custom identifier. */
	error = wb_buffer_append_byte(out, '[');
	first = 1;
	for (index++; error == 0 && index < count && tokens[index].type != CSS_TOKEN_CLOSE_SQUARE; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		error = values_custom_ident(parse, &tokens[index], &name);
		if (error == 0 && group != NULL && group->count < CSS_LINE_NAMES) {
			group->names[group->count] = name;
			group->count++;
		}
		if (error == 0 && !first)
			error = wb_buffer_append_byte(out, ' ');
		if (error == 0)
			error = values_token_utf8(&tokens[index], out);
		first = 0;
	}
	if (error != 0)
		return error;
	if (index == count)
		return EINVAL;

	/* Succeeded: the group is closed. */
	*end = index + 1U;
	return wb_buffer_append_byte(out, ']');
}

/*
 * Parses what follows subgrid in a grid template: line-name groups, and
 * repeat() of groups with a count or auto-fill (one at most), into the
 * value's serialization kept in the arena.  The subgrid has no tracks of
 * its own here.
 */
static int
values_subgrid(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_track_list *list)
{
	struct wb_buffer text;
	struct css_subgrid_names *parts;
	struct css_subgrid_part *part;
	char *kept;
	size_t index;
	size_t end;
	size_t inner;
	size_t comma;
	struct css_line_names *group;
	int automatic;
	int groups;
	int error;

	/* The names as parts too, for the layout. */
	parts = wb_arena_zalloc(parse->arena, sizeof(*parts));
	if (parts == NULL)
		return ENOMEM;

	/* subgrid, then each component after a space. */
	wb_buffer_init(&text);
	error = wb_buffer_append_string(&text, "subgrid");
	automatic = 0;
	index = 0;
	while (error == 0 && index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		error = wb_buffer_append_byte(&text, ' ');
		if (error != 0)
			break;

		/* A group of names. */
		if (tokens[index].type == CSS_TOKEN_OPEN_SQUARE) {
			part = NULL;
			if (parts->count < CSS_SUBGRID_PARTS) {
				part = &parts->parts[parts->count];
				parts->count++;
				part->repeat = 0;
				part->groups = 1;
			}
			error = values_subgrid_names(parse, tokens, count, index, &text, part != NULL ? &part->names[0] : NULL, &index);
			continue;
		}

		/* repeat() of groups: a positive count or auto-fill, a comma, then groups only. */
		if (tokens[index].type != CSS_TOKEN_FUNCTION || !css_ident_equal(&tokens[index], "repeat")) {
			error = EINVAL;
			break;
		}
		end = index + values_function_length(tokens + index, count - index);
		inner = values_skip_space(tokens, end, index + 1U);
		error = wb_buffer_append_string(&text, "repeat(");
		part = NULL;
		if (parts->count < CSS_SUBGRID_PARTS) {
			part = &parts->parts[parts->count];
			parts->count++;
			part->groups = 0;
		}
		if (error == 0 && inner < end && tokens[inner].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[inner], "auto-fill")) {
			if (automatic)
				error = EINVAL;
			automatic = 1;
			if (part != NULL)
				part->repeat = -1;
			if (error == 0)
				error = wb_buffer_append_string(&text, "auto-fill");
		} else if (error == 0 && inner < end && tokens[inner].type == CSS_TOKEN_NUMBER && tokens[inner].integer &&
		    tokens[inner].number >= 1 && tokens[inner].number <= 10000) {
			if (part != NULL)
				part->repeat = (int)tokens[inner].number;
			error = wb_buffer_printf(&text, "%d", (int)tokens[inner].number);
		} else if (error == 0) {
			error = EINVAL;
		}
		comma = values_skip_space(tokens, end, inner + 1U);
		if (error == 0 && (comma >= end || tokens[comma].type != CSS_TOKEN_COMMA))
			error = EINVAL;
		if (error == 0)
			error = wb_buffer_append_byte(&text, ',');
		groups = 0;
		for (inner = comma + 1U; error == 0 && inner + 1U < end;) {
			if (tokens[inner].type == CSS_TOKEN_WHITESPACE) {
				inner++;
				continue;
			}
			if (tokens[inner].type != CSS_TOKEN_OPEN_SQUARE) {
				error = EINVAL;
				break;
			}
			error = wb_buffer_append_byte(&text, ' ');
			if (error == 0) {
				group = NULL;
				if (part != NULL && part->groups < CSS_SUBGRID_GROUPS) {
					group = &part->names[part->groups];
					part->groups++;
				}
				error = values_subgrid_names(parse, tokens, end - 1U, inner, &text, group, &inner);
			}
			groups++;
		}
		if (error == 0 && groups == 0)
			error = EINVAL;
		if (error == 0)
			error = wb_buffer_append_byte(&text, ')');
		index = end;
	}

	/* The serialization, kept in the arena. */
	if (error == 0) {
		kept = wb_arena_alloc(parse->arena, text.length + 1U);
		if (kept == NULL) {
			error = ENOMEM;
		} else {
			memcpy(kept, text.data, text.length);
			kept[text.length] = '\0';
			list->subgrid = kept;
			list->subgrid_names = parts;
		}
	}
	wb_buffer_release(&text);
	return error;
}

/* Parses an implicit track cycle through the same single-breadth grammar as explicit tracks. */
static int
values_auto_tracks(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_track_list *list;
	struct css_declared_track track;
	size_t index;
	size_t end;
	int error;

	/* Keeps the scalar cycle in the parse arena for ordinary cascade ownership. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Consumes each single breadth while excluding repeated or named template syntax. */
	index = 0;
	while (index < count) {
		/* Whitespace alone cannot introduce another track. */
		index = values_skip_space(tokens, count, index);
		if (index == count)
			break;

		/* Bounded cycles use the same storage limit as explicit track lists. */
		if (list->count >= CSS_TRACKS)
			return EINVAL;

		/* A function forms one breadth; ordinary dimensions and keywords are one token. */
		end = index + 1U;
		if (tokens[index].type == CSS_TOKEN_FUNCTION)
			end = index + values_function_length(tokens + index, count - index);

		/* Incomplete functions cannot consume tokens beyond this declaration. */
		if (end <= index || end > count)
			return EINVAL;

		/* The common grammar retains intrinsic/minmax rules and rejects repeat or names. */
		error = values_one_track(parse, tokens + index, end - index, &track);
		if (error != 0)
			return error;

		/* Publishes one completely parsed breadth before consuming the next. */
		error = values_tracks_room(parse, list, list->count + 1U);
		if (error != 0)
			return error;
		list->tracks[list->count] = track;
		list->count++;
		index = end;
	}

	/* An implicit cycle must contain at least one breadth. */
	if (list->count == 0U)
		return EINVAL;

	/* Succeeded: cascade receives the repeating scalar implicit-track pattern. */
	value->kind = CSS_VALUE_TRACKS;
	value->tracks = list;
	return 0;
}

/* Appends the tracks of a track list (repeat() expanded, one level deep) to a list, up to its room. */
static int
values_track_list(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_track_list *list,
	int depth)
{
	struct css_declared_track track;
	struct vm_string *name;
	size_t index;
	size_t end;
	size_t inner;
	size_t comma;
	size_t times;
	size_t time;
	size_t first;
	size_t added;
	size_t used;
	size_t after_count;
	struct css_value calculated;
	int is_repeat;
	int last_was_names;
	int prefix;
	int body_end;
	int error;

	/* Walks the list: whitespace, bracketed names, repeat() and tracks. */
	index = 0;
	last_was_names = 0;
	while (index < count) {
		/* Whitespace between tracks. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* One group of line names, kept on the line before the next track. */
		if (tokens[index].type == CSS_TOKEN_OPEN_SQUARE) {
			if (last_was_names)
				return EINVAL;
			index++;
			while (index < count && tokens[index].type != CSS_TOKEN_CLOSE_SQUARE) {
				if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
					index++;
					continue;
				}

				/* Each name is a custom identifier. */
				error = values_custom_ident(parse, &tokens[index], &name);
				if (error != 0)
					return error;
				error = values_line_name(parse, list, list->count, name);
				if (error != 0)
					return error;
				index++;
			}
			if (index == count)
				return EINVAL;
			index++;
			last_was_names = 1;
			continue;
		}

		/* One component: a function with its arguments, or one token. */
		end = index + 1U;
		if (tokens[index].type == CSS_TOKEN_FUNCTION)
			end = index + values_function_length(tokens + index, count - index);

		/* repeat(count, tracks), expanded (auto-fill and auto-fit are not read in this pass). */
		is_repeat = 0;
		if (tokens[index].type == CSS_TOKEN_FUNCTION)
			is_repeat = css_ident_equal(&tokens[index], "repeat");
		if (is_repeat) {
			if (depth > 0)
				return EINVAL;
			inner = values_skip_space(tokens, end, index + 1U);
			if (inner < end && tokens[inner].type == CSS_TOKEN_IDENT &&
			    (css_ident_equal(&tokens[inner], "auto-fill") || css_ident_equal(&tokens[inner], "auto-fit"))) {
				/* One automatic repeat per list; layout chooses its count. */
				if (list->repeat_length != 0)
					return EINVAL;
				comma = inner + 1U + values_split_at(tokens + inner + 1U, end - inner - 1U, CSS_TOKEN_COMMA, 0);
				if (comma >= end)
					return EINVAL;
				first = list->count;
				prefix = values_line_name_count(list, first);
				error = values_track_list(parse, tokens + comma + 1U, end - comma - 2U, list, depth + 1);
				if (error != 0)
					return error;
				added = list->count - first;
				if (added == 0)
					return EINVAL;

				/* Which names of the repeat's first and last lines are its own (the ones around it follow later). */
				list->repeat_name_prefix = prefix;
				list->repeat_name_end = values_line_name_count(list, list->count);

				/* Every repeated track needs a definite size for layout to count the repeats. */
				for (inner = first; inner < list->count; inner++) {
					if (list->tracks[inner].kind != CSS_TRACK_LENGTH &&
					    list->tracks[inner].minimum_kind != CSS_TRACK_LENGTH)
						return EINVAL;
				}
				list->repeat_at = (int)first;
				list->repeat_length = (int)added;
				list->repeat_fit = css_ident_equal(&tokens[values_skip_space(tokens, end, index + 1U)], "auto-fit");
				index = end;
				last_was_names = 0;
				continue;
			}
			after_count = inner + 1U;
			if (inner < end && tokens[inner].type == CSS_TOKEN_FUNCTION) {
				/* A calculation of numbers, rounded to an integer. */
				used = values_function_length(tokens + inner, end - inner);
				memset(&calculated, 0, sizeof(calculated));
				if (used == 0 || !values_unitless_function(tokens + inner, used))
					return EINVAL;
				error = values_calc(parse, CSS_PROP_ORDER, tokens + inner, used, &calculated);
				if (error != 0 || calculated.kind != CSS_VALUE_NUMBER || calculated.number < 0.5f)
					return EINVAL;
				times = calculated.number > (float)CSS_TRACKS ? (size_t)CSS_TRACKS : (size_t)floorf(calculated.number + 0.5f);
				after_count = inner + used;
			} else {
				if (inner >= end || tokens[inner].type != CSS_TOKEN_NUMBER || !tokens[inner].integer || tokens[inner].number < 1)
					return EINVAL;
				times = tokens[inner].number > CSS_TRACKS ? (size_t)CSS_TRACKS : (size_t)tokens[inner].number;
			}
			comma = after_count + values_split_at(tokens + after_count, end - after_count, CSS_TOKEN_COMMA, 0);
			if (comma >= end)
				return EINVAL;

			/* The tracks once, then again until the count (or the room) runs out; their line names with them. */
			first = list->count;
			prefix = values_line_name_count(list, first);
			error = values_track_list(parse, tokens + comma + 1U, end - comma - 2U, list, depth + 1);
			if (error != 0)
				return error;
			added = list->count - first;
			if (added == 0)
				return EINVAL;
			body_end = values_line_name_count(list, first + added);

			/* Room for every repetition at once (the list keeps no more than CSS_TRACKS tracks). */
			error = values_tracks_room(parse, list, first + added * times);
			if (error != 0)
				return error;

			/* Each repetition after the one read. */
			for (time = 1; time < times && added != 0; time++) {
				for (inner = 0; inner < added && list->count < CSS_TRACKS; inner++) {
					list->tracks[list->count] = list->tracks[first + inner];

					/*
					 * The repeated lines' names: the body's own at its first line, all at the inner
					 * ones, and at its last only the body's own (not the next repetition's first ones).
					 */
					if (inner == 0) {
						error = values_copy_line_names(parse, list, first, list->count, prefix, CSS_LINE_NAMES);
						if (error != 0)
							return error;
					}
					error = values_copy_line_names(parse, list, first + inner + 1U, list->count + 1U, 0,
					    inner + 1U == added ? body_end : CSS_LINE_NAMES);
					if (error != 0)
						return error;
					list->count++;
				}
			}

			/* On past the function. */
			index = end;
			last_was_names = 0;
			continue;
		}

		/* One track. */
		error = values_one_track(parse, tokens + index, end - index, &track);
		if (error != 0)
			return error;
		if (list->count < CSS_TRACKS) {
			error = values_tracks_room(parse, list, list->count + 1U);
			if (error != 0)
				return error;
			list->tracks[list->count] = track;
			list->count++;
		}

		/* On past it. */
		index = end;
		last_was_names = 0;
	}

	/* Succeeded: the tracks are appended. */
	return 0;
}

/*
 * Makes room in a track list for count tracks and the count + 1 lines around
 * them, keeping what the list holds; no more than CSS_TRACKS are kept.
 * Returns 0 or ENOMEM.
 */
static int
values_tracks_room(
	struct css_parse *parse,
	struct css_track_list *list,
	size_t count)
{
	struct css_declared_track *tracks;
	struct css_line_names *names;
	size_t room;

	/* A list keeps no more than this. */
	if (count > CSS_TRACKS)
		count = CSS_TRACKS;

	/* Room that is there already stays; a list with none takes its first, so that a line can be named. */
	if (list->room > 0 && count <= list->room)
		return 0;

	/* Twice as much each time, from eight. */
	room = list->room * 2U;
	if (room < 8U)
		room = 8U;
	while (room < count)
		room *= 2U;
	if (room > CSS_TRACKS)
		room = CSS_TRACKS;

	/* The new tracks and lines, zeroed past what is kept. */
	tracks = wb_arena_zalloc(parse->arena, room * sizeof(*tracks));
	if (tracks == NULL)
		return ENOMEM;
	names = wb_arena_zalloc(parse->arena, (room + 1U) * sizeof(*names));
	if (names == NULL)
		return ENOMEM;

	/* What the list holds moves over: its tracks, and its lines with the one after the last. */
	if (list->room > 0) {
		memcpy(tracks, list->tracks, list->count * sizeof(*tracks));
		memcpy(names, list->names, (list->count + 1U) * sizeof(*names));
	}
	list->tracks = tracks;
	list->names = names;
	list->room = room;

	/* Succeeded: count tracks fit. */
	return 0;
}

/* Gives how many names a line of a track list has (none for a line past its room). */
static int
values_line_name_count(
	const struct css_track_list *list,
	size_t line)
{
	/* A list with no room names no line, and neither does one past it. */
	if (list->room == 0)
		return 0;
	if (line > list->room)
		return 0;

	/* Succeeded: the line's count. */
	return list->names[line].count;
}

/* Adds a name to one line of a track list (past the most tracks a list keeps it is dropped).  Returns 0 or ENOMEM. */
static int
values_line_name(
	struct css_parse *parse,
	struct css_track_list *list,
	size_t line,
	struct vm_string *name)
{
	struct css_line_names *names;
	int error;

	/* Lines past the last track the list keeps are not kept either. */
	if (line > CSS_TRACKS)
		return 0;

	/* The line's place, which room for as many tracks as its number has. */
	error = values_tracks_room(parse, list, line);
	if (error != 0)
		return error;

	/* The name after the line's others. */
	names = &list->names[line];
	if (names->count < CSS_LINE_NAMES) {
		names->names[names->count] = name;
		names->count++;
	}
	list->named = 1;

	/* Succeeded: the line has the name. */
	return 0;
}

/*
 * Appends the names of one line of a track list, from its skip-th to before
 * its end-th, to another (a repeated track's lines).  Returns 0 or ENOMEM.
 */
static int
values_copy_line_names(
	struct css_parse *parse,
	struct css_track_list *list,
	size_t from,
	size_t to,
	int skip,
	int end)
{
	int index;
	int count;
	int error;

	/* Lines past the last track the list keeps have no names. */
	if (from > CSS_TRACKS || to > CSS_TRACKS)
		return 0;

	/* Each name the source line has, as it is now. */
	count = values_line_name_count(list, from);
	if (count > end)
		count = end;
	for (index = skip; index < count; index++) {
		/* The line may move when the list grows, so it is read again each time. */
		error = values_line_name(parse, list, to, list->names[from].names[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names are on the line. */
	return 0;
}

/*
 * Parses grid-template-areas: none, or one string per row whose cell
 * tokens (names, or runs of full stops for no area) are separated by
 * whitespace; every row has the same number of cells and each name's
 * cells make one filled rectangle.  Kept in the parse's arena.
 */
static int
values_areas(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_grid_areas *areas;
	struct values_area_room room;
	size_t index;
	int is_none;
	int error;

	/* none is no areas. */
	value->kind = CSS_VALUE_AREAS;
	value->areas = NULL;
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT) {
		is_none = css_ident_equal(&tokens[0], "none");
		if (is_none)
			return 0;
	}

	/* The cells, kept in the arena. */
	areas = wb_arena_zalloc(parse->arena, sizeof(*areas));
	if (areas == NULL)
		return ENOMEM;

	/* Each string is a row. */
	room.room = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type != CSS_TOKEN_STRING)
			return EINVAL;
		error = values_area_row(parse, &tokens[index], areas, &room);
		if (error != 0)
			return error;
	}

	/* At least one row, and each name a rectangle. */
	if (areas->rows == 0)
		return EINVAL;
	error = values_areas_check(areas);
	if (error != 0)
		return error;

	/* Succeeded: the areas are parsed. */
	value->areas = areas;
	return 0;
}

/*
 * Appends one row of grid-template-areas from its string: its cells, which
 * must be as many as the earlier rows'.
 */
static int
values_area_row(
	struct css_parse *parse,
	const struct css_token *token,
	struct css_grid_areas *areas,
	struct values_area_room *room)
{
	struct vm_string *name;
	const uint16_t *text;
	size_t length;
	size_t at;
	size_t start;
	size_t first;
	uint16_t unit;
	int cells;
	int is_name;
	int error;

	/* Refuses more rows than the areas keep. */
	if (areas->rows >= CSS_TRACKS)
		return EINVAL;

	/* Walks the string's tokens; the row's cells follow the earlier rows'. */
	first = (size_t)areas->rows * (size_t)areas->columns;
	text = token->text;
	length = token->length;
	at = 0;
	cells = 0;
	while (at < length) {
		unit = text[at];

		/* Whitespace separates the tokens. */
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\r' || unit == '\f') {
			at++;
			continue;
		}

		/* A run of full stops is a cell of no area; a run of name characters names one. */
		start = at;
		if (unit == '.') {
			while (at < length && text[at] == '.')
				at++;
			name = NULL;
		} else {
			while (at < length) {
				is_name = values_area_name_unit(text[at]);
				if (!is_name)
					break;
				at++;
			}

			/* Any other character makes the value invalid. */
			if (at == start)
				return EINVAL;
			name = css_atom_from_units(parse->heap, text + start, at - start);
			if (name == NULL)
				return ENOMEM;
		}

		/* The cell, while the row has room: the first row's columns are counted, a later row has no more than them. */
		if (cells >= CSS_TRACKS)
			return EINVAL;
		if (areas->rows > 0 && cells >= areas->columns)
			return EINVAL;
		error = values_area_cell(parse, areas, room, first + (size_t)cells, name);
		if (error != 0)
			return error;
		cells++;
	}

	/* A row has cells, as many as the others. */
	if (cells == 0)
		return EINVAL;
	if (areas->rows > 0 && cells != areas->columns)
		return EINVAL;

	/* Succeeded: the row is appended. */
	areas->columns = cells;
	areas->rows++;
	return 0;
}

/* Puts a cell at a place of the areas' run, growing the run in the parse's arena when it is full.  Returns 0 or ENOMEM. */
static int
values_area_cell(
	struct css_parse *parse,
	struct css_grid_areas *areas,
	struct values_area_room *room,
	size_t at,
	struct vm_string *name)
{
	struct vm_string **cells;
	size_t wanted;

	/* A run twice as large when this one is full. */
	if (at >= room->room) {
		wanted = room->room * 2U;
		if (wanted < 16U)
			wanted = 16U;
		cells = wb_arena_zalloc(parse->arena, wanted * sizeof(*cells));
		if (cells == NULL)
			return ENOMEM;

		/* The cells so far move over. */
		if (room->room > 0)
			memcpy(cells, areas->cells, room->room * sizeof(*cells));
		areas->cells = cells;
		room->room = wanted;
	}

	/* Succeeded: the cell is in its place. */
	areas->cells[at] = name;
	return 0;
}

/* Tells whether a UTF-16 unit may be part of an area's name (an identifier code point). */
static int
values_area_name_unit(
	uint16_t unit)
{
	/* Letters, digits, the hyphen, the low line, and anything past ASCII. */
	if (unit >= 'a' && unit <= 'z')
		return 1;
	if (unit >= 'A' && unit <= 'Z')
		return 1;
	if (unit >= '0' && unit <= '9')
		return 1;
	if (unit == '-' || unit == '_')
		return 1;
	if (unit >= 0x80)
		return 1;

	/* Anything else ends the name. */
	return 0;
}

/*
 * Checks that the cells of each name in grid-template-areas make one filled
 * rectangle: each rectangle is taken once from its top left cell, and a name
 * with two rectangles is one that was in two places.  Each cell is looked at
 * a bounded number of times, however many names there are.  Returns 0,
 * EINVAL or ENOMEM.
 */
static int
values_areas_check(
	const struct css_grid_areas *areas)
{
	unsigned char *marked;
	struct vm_string **names;
	struct vm_string *name;
	size_t cells;
	size_t at;
	size_t found;
	size_t index;
	int row;
	int column;
	int error;

	/* Which cells a rectangle took already, and the name of each rectangle. */
	cells = (size_t)areas->rows * (size_t)areas->columns;
	marked = calloc(cells, sizeof(*marked));
	if (marked == NULL)
		return ENOMEM;
	names = malloc(cells * sizeof(*names));
	if (names == NULL) {
		free(marked);
		return ENOMEM;
	}

	/* Each cell in order, so that the first one met of a rectangle is its top left. */
	error = 0;
	found = 0;
	for (at = 0; error == 0 && at < cells; at++) {
		name = areas->cells[at];
		if (name == NULL || marked[at])
			continue;

		/* The rectangle from here, filled with the name. */
		row = (int)(at / (size_t)areas->columns);
		column = (int)(at % (size_t)areas->columns);
		error = values_area_rectangle(areas, marked, row, column);
		names[found] = name;
		found++;
	}

	/* The names in the order of their atoms, so that a name with two rectangles stands next to itself. */
	if (error == 0 && found > 1U) {
		qsort(names, found, sizeof(*names), values_area_name_order);
		for (index = 1; index < found; index++) {
			if (names[index] == names[index - 1U])
				error = EINVAL;
		}
	}
	free(names);
	free(marked);

	/* A name that is no rectangle, or two of them. */
	if (error != 0)
		return error;

	/* Succeeded: every name is a rectangle. */
	return 0;
}

/*
 * Takes the rectangle of a name from its top left cell: as wide as the name
 * runs to the right and as tall as it runs down, every cell in it the name's.
 * Marks them.  Returns 0 or EINVAL.
 */
static int
values_area_rectangle(
	const struct css_grid_areas *areas,
	unsigned char *marked,
	int row,
	int column)
{
	struct vm_string *name;
	struct vm_string *cell;
	int width;
	int height;
	int down;
	int across;

	/* How far the name runs to the right and down. */
	name = css_grid_area_at(areas, row, column);
	width = 1;
	cell = css_grid_area_at(areas, row, column + width);
	while (cell == name) {
		width++;
		cell = css_grid_area_at(areas, row, column + width);
	}
	height = 1;
	cell = css_grid_area_at(areas, row + height, column);
	while (cell == name) {
		height++;
		cell = css_grid_area_at(areas, row + height, column);
	}

	/* Every cell inside has the name. */
	for (down = row; down < row + height; down++) {
		for (across = column; across < column + width; across++) {
			cell = css_grid_area_at(areas, down, across);
			if (cell != name)
				return EINVAL;
			marked[(size_t)down * (size_t)areas->columns + (size_t)across] = 1;
		}
	}

	/* Succeeded: the rectangle is filled. */
	return 0;
}

/* Orders two names of areas by their atoms' places, for qsort. */
static int
values_area_name_order(
	const void *left,
	const void *right)
{
	uintptr_t first;
	uintptr_t second;

	/* The two atoms. */
	first = (uintptr_t)*(struct vm_string *const *)left;
	second = (uintptr_t)*(struct vm_string *const *)right;
	if (first < second)
		return -1;
	if (first > second)
		return 1;

	/* The same atom. */
	return 0;
}

/* Classifies a parsed minmax lower bound without collapsing its intrinsic keyword. */
static int
values_track_minimum_rule(
	const struct css_token *token,
	int kind)
{
	int same;

	/* Resolved lengths retain their existing cascade path and explicit lower bound. */
	if (kind == CSS_TRACK_LENGTH)
		return CSS_TRACK_MINIMUM_LENGTH;

	/* The existing parser has already accepted one of the three intrinsic keywords. */
	same = css_ident_equal(token, "min-content");
	if (same)
		return CSS_TRACK_MINIMUM_MIN_CONTENT;

	/* Max-content has a different intrinsic minimum from either auto or min-content. */
	same = css_ident_equal(token, "max-content");
	if (same)
		return CSS_TRACK_MINIMUM_MAX_CONTENT;

	/* Succeeded: the remaining accepted lower bound is the automatic minimum. */
	return CSS_TRACK_MINIMUM_AUTO;
}

/* Classifies an accepted intrinsic maximum without changing the track grammar. */
static int
values_track_maximum_rule(
	const struct css_token *token,
	int kind)
{
	int same;

	/* Lengths and flexible breadths retain their existing coarse kind. */
	if (kind != CSS_TRACK_AUTO)
		return CSS_TRACK_MAXIMUM_DEFAULT;

	/* A min-content maximum must not measure or stretch as an automatic breadth. */
	same = css_ident_equal(token, "min-content");
	if (same)
		return CSS_TRACK_MAXIMUM_MIN_CONTENT;

	/* A max-content maximum has the unbroken contribution but no auto stretch. */
	same = css_ident_equal(token, "max-content");
	if (same)
		return CSS_TRACK_MAXIMUM_MAX_CONTENT;

	/* Succeeded: the accepted ordinary intrinsic maximum is automatic. */
	return CSS_TRACK_MAXIMUM_DEFAULT;
}

/* Parses one track while preserving the minimum and maximum breadth rules. */
static int
values_one_track(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_track *track)
{
	struct css_value limit;
	size_t comma;
	size_t end;
	size_t start;
	size_t used;
	int is_minmax;
	int is_fit;
	int is_calc;
	int error;

	/* An ordinary track has no explicit minimum or intrinsic maximum keyword. */
	memset(track, 0, sizeof(*track));
	track->minimum_kind = CSS_TRACK_AUTO;

	/* Initializes every fit-bound field before either parser fills its active unit. */
	memset(&limit, 0, sizeof(limit));

	/* Functional breadths use their existing grammar before keyword classification. */
	if (tokens[0].type == CSS_TOKEN_FUNCTION) {
		/* A calculated length (calc(), min(), max() or clamp()) is an ordinary breadth without an explicit lower bound. */
		is_calc = values_position_function(&tokens[0]);
		if (is_calc) {
			error = values_track_size(parse, tokens, count, &track->kind, &track->size);
			if (error != 0)
				return error;

			/* Succeeded: the calculated breadth is parsed. */
			return 0;
		}

		/* Fit-content keeps its accepted grammar and existing automatic sizing path. */
		is_fit = css_ident_equal(&tokens[0], "fit-content");
		if (is_fit) {
			/* Its single length or percentage remains nonnegative. */
			if (count < 3U)
				return EINVAL;

			/* Excludes surrounding whitespace from the existing function argument. */
			start = values_skip_space(tokens, count - 1U, 1U);
			end = count - 1U;
			while (end > start && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
				end--;

			/* Simple arguments use the ordinary nonnegative length grammar. */
			if (end - start == 1U) {
				error = values_length(&tokens[start], 0, &limit);
				if (error != 0)
					return EINVAL;

				/* Negative fit limits are not track breadths. */
				if (limit.number < 0)
					return EINVAL;
			} else {
				/* Longer accepted arguments must be a single complete calc function. */
				if (tokens[start].type != CSS_TOKEN_FUNCTION)
					return EINVAL;

				/* A calculation: calc(), min(), max() or clamp(). */
				is_calc = values_position_function(&tokens[start]);
				if (!is_calc)
					return EINVAL;

				/* Rejects trailing tokens outside the accepted calculation. */
				used = values_function_length(tokens + start, end - start);
				if (used != end - start)
					return EINVAL;

				/* Validates and retains the calculation through the ordinary length parser. */
				error = values_calc(parse, CSS_PROP_GRID_TEMPLATE_COLUMNS, tokens + start, end - start, &limit);
				if (error != 0)
					return error;

				/* A fit limit is a length-percentage rather than another value kind. */
				if (limit.kind != CSS_VALUE_LENGTH)
					return EINVAL;
			}

			/* Succeeded: the fit limit remains on its existing layout path with its computed bound. */
			track->kind = CSS_TRACK_AUTO;
			track->maximum_rule = CSS_TRACK_MAXIMUM_FIT_CONTENT;
			track->size = limit;
			return 0;
		}

		/* Every remaining accepted track function is minmax. */
		is_minmax = css_ident_equal(&tokens[0], "minmax");
		if (!is_minmax || count < 3U)
			return EINVAL;

		/* Finds the lower breadth before the comma and excludes its leading spaces. */
		comma = 1U + values_split_at(tokens + 1, count - 2U, CSS_TOKEN_COMMA, 0);
		if (comma >= count - 1U)
			return EINVAL;

		/* Parses the existing lower-bound grammar before retaining its keyword. */
		start = values_skip_space(tokens, comma, 1U);
		error = values_track_size(parse, tokens + start, comma - start, &track->minimum_kind, &track->minimum);
		if (error != 0)
			return error;

		/* Flexible factors are never valid lower bounds. */
		if (track->minimum_kind == CSS_TRACK_FR)
			return EINVAL;

		/* Copies the semantic minimum before moving to the maximum argument. */
		track->minimum_rule = values_track_minimum_rule(&tokens[start], track->minimum_kind);
		start = values_skip_space(tokens, count - 1U, comma + 1U);
		error = values_track_size(parse, tokens + start, count - 1U - start, &track->kind, &track->size);
		if (error != 0)
			return error;

		/* Succeeded: both accepted bounds retain their distinct intrinsic meaning. */
		track->maximum_rule = values_track_maximum_rule(&tokens[start], track->kind);
		return 0;
	}

	/* Parses a plain breadth before interpreting its accepted intrinsic keyword. */
	error = values_track_size(parse, tokens, count, &track->kind, &track->size);
	if (error != 0)
		return error;

	/* Succeeded: a plain min-content or max-content breadth stays distinct from auto. */
	track->maximum_rule = values_track_maximum_rule(tokens, track->kind);
	return 0;
}

/* Parses a track size: fr, auto (min-content, max-content), or a length or percentage. */
static int
values_track_size(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int *kind,
	struct css_value *size)
{
	int same;
	int error;

	/* A calculated length (calc(), min(), max() or clamp()) uses the existing length calculation parser. */
	while (count > 1U && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (values_position_function(&tokens[0])) {
		if (values_function_length(tokens, count) != count)
			return EINVAL;
		*kind = CSS_TRACK_LENGTH;
		error = values_calc(parse, CSS_PROP_GRID_TEMPLATE_COLUMNS, tokens, count, size);
		if (error != 0 || size->kind != CSS_VALUE_LENGTH)
			return EINVAL;
		return 0;
	}

	/* An ordinary size is one token. */
	if (count != 1)
		return EINVAL;
	memset(size, 0, sizeof(*size));

	/* A share of the free space. */
	if (tokens[0].type == CSS_TOKEN_DIMENSION) {
		same = css_ident_equal(&tokens[0], "fr");
		if (same) {
			if (tokens[0].number < 0)
				return EINVAL;
			*kind = CSS_TRACK_FR;
			size->kind = CSS_VALUE_NUMBER;
			size->number = (float)tokens[0].number;
			return 0;
		}
	}

	/* The content's size. */
	if (tokens[0].type == CSS_TOKEN_IDENT) {
		same = css_ident_equal(&tokens[0], "auto");
		if (!same)
			same = css_ident_equal(&tokens[0], "min-content");
		if (!same)
			same = css_ident_equal(&tokens[0], "max-content");
		if (!same)
			return EINVAL;
		*kind = CSS_TRACK_AUTO;
		return 0;
	}

	/* A length or a percentage. */
	*kind = CSS_TRACK_LENGTH;
	error = values_length(&tokens[0], 0, size);
	if (error != 0)
		return error;
	if (size->number < 0)
		return EINVAL;
	return 0;
}

/* Finds the first token of a type (and a delimiter's character) outside functions and brackets; count when none. */
static size_t
values_split_at(
	const struct css_token *tokens,
	size_t count,
	int type,
	uint32_t delim)
{
	size_t index;
	int depth;

	/* Walks the tokens, keeping count of the open functions and parentheses. */
	depth = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_FUNCTION || tokens[index].type == CSS_TOKEN_OPEN_PAREN) {
			depth++;
			continue;
		}

		/* A closing parenthesis ends one. */
		if (tokens[index].type == CSS_TOKEN_CLOSE_PAREN) {
			depth--;
			continue;
		}

		/* A token of the type at the top. */
		if (depth == 0 && tokens[index].type == type && (type != CSS_TOKEN_DELIM || tokens[index].delim == delim))
			return index;
	}

	/* None. */
	return count;
}

/*
 * Parses a grid line: auto, a custom identifier (a named line), a line
 * number other than zero (negative from the end) with an optional name,
 * or span with a count, a name or both; anything else is invalid.
 */
static int
values_grid_line(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct css_value calculated;
	struct vm_string *name;
	size_t index;
	size_t used;
	int is_span;
	int has_number;
	int from_calc;
	int number;
	int same;
	int error;

	/* Starts from auto. */
	from_calc = 0;
	value->kind = CSS_VALUE_GRID_LINE;
	value->number = 0;
	value->keyword = 0;
	value->ident = NULL;
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	index = values_skip_space(tokens, count, 0);
	if (index == count)
		return EINVAL;

	/* auto stands alone. */
	same = 0;
	if (tokens[index].type == CSS_TOKEN_IDENT)
		same = css_ident_equal(&tokens[index], "auto");
	if (same) {
		index = values_skip_space(tokens, count, index + 1U);
		if (index != count)
			return EINVAL;
		return 0;
	}

	/* Takes span, a number and a name, each at most once and in any order. */
	is_span = 0;
	has_number = 0;
	number = 0;
	name = NULL;
	while (index < count) {
		same = 0;
		if (tokens[index].type == CSS_TOKEN_IDENT)
			same = css_ident_equal(&tokens[index], "span");
		if (same) {
			/* span comes first or last, never between the number and the name. */
			if (is_span)
				return EINVAL;
			if ((has_number || name != NULL) && values_skip_space(tokens, count, index + 1U) != count)
				return EINVAL;
			is_span = 1;
		} else if (tokens[index].type == CSS_TOKEN_FUNCTION) {
			/* A calculation of numbers: rounded to an integer, and a span counts at least one. */
			used = values_function_length(tokens + index, count - index);
			if (has_number || used == 0 || !values_unitless_function(tokens + index, used))
				return EINVAL;
			memset(&calculated, 0, sizeof(calculated));
			error = values_calc(parse, CSS_PROP_ORDER, tokens + index, used, &calculated);
			if (error != 0 || calculated.kind != CSS_VALUE_NUMBER)
				return EINVAL;
			if (calculated.number >= 2147483520.0f)
				number = 2147483647;
			else if (calculated.number <= -2147483520.0f)
				number = -2147483647;
			else
				number = (int)floorf(calculated.number + 0.5f);
			from_calc = 1;
			has_number = 1;
			index += used - 1U;
		} else if (tokens[index].type == CSS_TOKEN_NUMBER) {
			/* One integer other than zero. */
			if (has_number || !tokens[index].integer || tokens[index].number == 0)
				return EINVAL;
			if (tokens[index].number > 2147483647.0)
				number = 2147483647;
			else if (tokens[index].number < -2147483647.0)
				number = -2147483647;
			else
				number = (int)tokens[index].number;
			has_number = 1;
		} else {
			/* One custom identifier. */
			if (name != NULL)
				return EINVAL;
			error = values_custom_ident(parse, &tokens[index], &name);
			if (error != 0)
				return error;
		}
		index = values_skip_space(tokens, count, index + 1U);
	}

	/* A span counts at least one line; a line names its number, its name or both. */
	if (is_span) {
		if (has_number && number < 1) {
			if (!from_calc)
				return EINVAL;

			/* Preserve the non-positive calculated count for declared serialization while computing as 1. */
			value->integer = number > -2147483647 ? number - 1 : -2147483647 - 1;
			value->number = (float)value->integer;
			number = 1;
		}
		if (!has_number && name == NULL)
			return EINVAL;
		value->keyword = 1;
		if (has_number)
			value->keyword = number;
	} else {
		if (from_calc && number == 0)
			return EINVAL;
		value->integer = number;
		value->number = (float)number;
	}

	/* Succeeded: the line is parsed. */
	value->ident = name;
	return 0;
}

/* Parses a custom identifier: an identifier that is no CSS-wide keyword nor auto, span or default. */
static int
values_custom_ident(
	struct css_parse *parse,
	const struct css_token *token,
	struct vm_string **name)
{
	static const char *const reserved[] = {
		"auto", "span", "default", "inherit", "initial", "unset", "revert", "revert-layer", NULL
	};
	size_t index;
	int same;

	/* Only an identifier names something. */
	if (token->type != CSS_TOKEN_IDENT)
		return EINVAL;

	/* The reserved words are not names. */
	for (index = 0; reserved[index] != NULL; index++) {
		same = css_ident_equal(token, reserved[index]);
		if (same)
			return EINVAL;
	}

	/* The name, as an atom. */
	*name = css_atom_from_units(parse->heap, token->text, token->length);
	if (*name == NULL)
		return ENOMEM;

	/* Succeeded: the identifier is a name. */
	return 0;
}

/* Tells whether a parsed grid line is a custom identifier alone, which a shorthand copies to the missing lines. */
static int
values_grid_line_is_name(
	const struct css_value *line)
{
	/* A name with no number and no span. */
	if (line->ident == NULL)
		return 0;
	if (line->keyword != 0 || line->number != 0)
		return 0;

	/* Succeeded: the line is a name alone. */
	return 1;
}

/* Parses grid-column or grid-row: a start line, then optionally a slash and an end line. */
static int
values_grid_pair(
	struct css_parse *parse,
	int start,
	int end,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value first;
	struct css_value second;
	size_t slash;
	size_t index;
	int error;

	/* The start before the slash. */
	memset(&first, 0, sizeof(first));
	slash = values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
	error = values_grid_line(parse, tokens, slash, &first);
	if (error != 0)
		return error;

	/* The end after it, or the start's name alone, or auto. */
	memset(&second, 0, sizeof(second));
	second.kind = CSS_VALUE_GRID_LINE;
	if (slash < count) {
		index = values_skip_space(tokens, count, slash + 1U);
		error = values_grid_line(parse, tokens + index, count - index, &second);
		if (error != 0)
			return error;
	} else if (values_grid_line_is_name(&first)) {
		second.ident = first.ident;
	}

	/* The two longhands. */
	values_add(out, made, start, &first);
	values_add(out, made, end, &second);

	/* Succeeded: both are declared. */
	return 0;
}

/*
 * Parses grid-area: row start / column start / row end / column end.  A
 * missing column start or row end takes the row start's name alone, a
 * missing column end the column start's; otherwise a missing line is auto.
 */
static int
values_grid_area(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	static const int properties[4] = {
		CSS_PROP_GRID_ROW_START, CSS_PROP_GRID_COLUMN_START, CSS_PROP_GRID_ROW_END, CSS_PROP_GRID_COLUMN_END
	};
	static const int copied_from[4] = { -1, 0, 0, 1 };
	struct css_value lines[4];
	size_t start;
	size_t slash;
	size_t part;
	size_t given;
	int error;

	/* Each part up to its slash. */
	start = 0;
	given = 0;
	for (part = 0; part < 4U && start < count; part++) {
		memset(&lines[part], 0, sizeof(lines[part]));
		slash = start + values_split_at(tokens + start, count - start, CSS_TOKEN_DELIM, '/');
		error = values_grid_line(parse, tokens + start, slash - start, &lines[part]);
		if (error != 0)
			return error;
		given++;
		start = slash + 1U;
		if (slash < count && start >= count)
			return EINVAL;
	}

	/* More than four parts is not a grid area. */
	if (start < count)
		return EINVAL;

	/* The missing parts. */
	for (part = given; part < 4U; part++) {
		memset(&lines[part], 0, sizeof(lines[part]));
		lines[part].kind = CSS_VALUE_GRID_LINE;
		if (values_grid_line_is_name(&lines[copied_from[part]]))
			lines[part].ident = lines[copied_from[part]].ident;
	}

	/* The four longhands. */
	for (part = 0; part < 4U; part++)
		values_add(out, made, properties[part], &lines[part]);

	/* Succeeded: the four are declared. */
	return 0;
}

/* Parses the supported explicit grid shorthand as two complete track lists. */
static int
values_grid_explicit(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value rows;
	struct css_value columns;
	size_t slash;
	size_t row_end;
	size_t column_start;
	int error;

	/* A single top-level slash separates the explicit row and column tracks. */
	slash = values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
	if (slash == count)
		return EINVAL;
	row_end = slash;
	/* Trailing whitespace is not part of a single `none` row value. */
	while (row_end > 0 && tokens[row_end - 1U].type == CSS_TOKEN_WHITESPACE)
		row_end--;
	column_start = values_skip_space(tokens, count, slash + 1U);
	if (row_end == 0 || column_start == count)
		return EINVAL;

	/* Both sides must parse before either longhand is declared. */
	memset(&rows, 0, sizeof(rows));
	error = values_single(parse, CSS_PROP_GRID_TEMPLATE_ROWS, tokens, row_end, &rows);
	if (error != 0)
		return error;
	memset(&columns, 0, sizeof(columns));
	error = values_single(
	    parse,
	    CSS_PROP_GRID_TEMPLATE_COLUMNS,
	    tokens + column_start,
	    count - column_start,
	    &columns);
	if (error != 0)
		return error;

	/* The established longhand cascade handles order and leaves gaps alone. */
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, &rows);
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, &columns);

	/* Succeeded: both explicit track lists are declared. */
	return 0;
}

/*
 * Parses grid-template: none; rows / columns as two track lists; or the
 * areas form, rows of line names, a string and an optional size, then
 * optionally a slash and the columns.  It declares the three longhands.
 */
static int
values_grid_template(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value rows;
	struct css_value columns;
	struct css_value areas;
	size_t index;
	int is_none;
	int has_string;
	int error;

	/* The areas form has a string before any slash. */
	has_string = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/')
			break;
		if (tokens[index].type == CSS_TOKEN_STRING)
			has_string = 1;
	}
	if (has_string) {
		error = values_grid_template_areas(parse, tokens, count, out, made);
		if (error != 0)
			return error;

		/* Succeeded: the three longhands are declared. */
		return 0;
	}

	/* No areas in the other forms. */
	memset(&areas, 0, sizeof(areas));
	areas.kind = CSS_VALUE_AREAS;

	/* none alone resets both track lists; anything else is rows / columns. */
	is_none = 0;
	if (count == 1 && tokens[0].type == CSS_TOKEN_IDENT)
		is_none = css_ident_equal(&tokens[0], "none");
	if (!is_none) {
		error = values_grid_explicit(parse, tokens, count, out, made);
		if (error != 0)
			return error;
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, &areas);

		/* Succeeded: the three longhands are declared. */
		return 0;
	}

	/* A lone none resets both explicit track lists. */
	memset(&rows, 0, sizeof(rows));
	error = values_single(parse, CSS_PROP_GRID_TEMPLATE_ROWS, tokens, count, &rows);
	if (error != 0)
		return error;
	memset(&columns, 0, sizeof(columns));
	error = values_single(parse, CSS_PROP_GRID_TEMPLATE_COLUMNS, tokens, count, &columns);
	if (error != 0)
		return error;
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, &rows);
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, &columns);
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, &areas);

	/* Succeeded: the three longhands are declared. */
	return 0;
}

/*
 * Parses the areas form of grid-template: before the slash, rows of
 * [line names]? "string" track-size? [line names]?, the names between two
 * rows going to the line between them; after it an explicit track list
 * without repeat().
 */
static int
values_grid_template_areas(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_track_list *list;
	struct css_grid_areas *cells;
	struct css_value rows;
	struct css_value columns;
	struct css_value areas;
	struct values_area_room room;
	struct vm_string *name;
	size_t slash;
	size_t index;
	size_t end;
	size_t column_start;
	int state;
	int error;

	/* The rows' track list and the areas, in the arena. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	cells = wb_arena_zalloc(parse->arena, sizeof(*cells));
	if (cells == NULL)
		return ENOMEM;

	/* Each part of the rows before the slash. */
	slash = values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
	state = VALUES_ROW_START;
	room.room = 0;
	index = 0;
	while (index < slash) {
		/* Whitespace between the parts. */
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}

		/* Line names go on the line after the rows so far: one group before a row, one after it. */
		if (tokens[index].type == CSS_TOKEN_OPEN_SQUARE) {
			if (state == VALUES_ROW_LEADING_NAMES)
				return EINVAL;
			if (state == VALUES_ROW_STRING || state == VALUES_ROW_SIZE) {
				state = VALUES_ROW_TRAILING_NAMES;
			} else {
				state = VALUES_ROW_LEADING_NAMES;
			}
			index++;
			while (index < slash && tokens[index].type != CSS_TOKEN_CLOSE_SQUARE) {
				if (tokens[index].type != CSS_TOKEN_WHITESPACE) {
					error = values_custom_ident(parse, &tokens[index], &name);
					if (error != 0)
						return error;
					error = values_line_name(parse, list, list->count, name);
					if (error != 0)
						return error;
				}
				index++;
			}
			if (index == slash)
				return EINVAL;
			index++;
			continue;
		}

		/* A string starts a row, auto until a size follows it. */
		if (tokens[index].type == CSS_TOKEN_STRING) {
			if (list->count >= CSS_TRACKS)
				return EINVAL;
			error = values_area_row(parse, &tokens[index], cells, &room);
			if (error != 0)
				return error;
			error = values_tracks_room(parse, list, list->count + 1U);
			if (error != 0)
				return error;
			memset(&list->tracks[list->count], 0, sizeof(list->tracks[list->count]));
			list->tracks[list->count].kind = CSS_TRACK_AUTO;
			list->tracks[list->count].minimum_kind = CSS_TRACK_AUTO;
			list->count++;
			state = VALUES_ROW_STRING;
			index++;
			continue;
		}

		/* A size belongs to the row just before it, and to no other. */
		if (state != VALUES_ROW_STRING)
			return EINVAL;
		end = index + 1U;
		if (tokens[index].type == CSS_TOKEN_FUNCTION)
			end = index + values_function_length(tokens + index, slash - index);
		if (end > slash)
			return EINVAL;
		error = values_one_track(parse, tokens + index, end - index, &list->tracks[list->count - 1U]);
		if (error != 0)
			return error;
		state = VALUES_ROW_SIZE;
		index = end;
	}

	/* The rows end after a row (its size or its names), and each name's cells make one rectangle. */
	if (state == VALUES_ROW_START || state == VALUES_ROW_LEADING_NAMES)
		return EINVAL;
	if (cells->rows == 0)
		return EINVAL;
	error = values_areas_check(cells);
	if (error != 0)
		return error;

	/* The columns after the slash: a track list without repeat(), or none without one. */
	memset(&columns, 0, sizeof(columns));
	if (slash < count) {
		column_start = values_skip_space(tokens, count, slash + 1U);
		if (column_start == count)
			return EINVAL;
		for (index = column_start; index < count; index++) {
			if (tokens[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&tokens[index], "repeat"))
				return EINVAL;
		}
		error = values_tracks(parse, tokens + column_start, count - column_start, &columns);
		if (error != 0)
			return error;
		if (columns.tracks->count == 0)
			return EINVAL;
	} else {
		error = values_tracks_none(parse, &columns);
		if (error != 0)
			return error;
	}

	/* The three longhands. */
	memset(&rows, 0, sizeof(rows));
	rows.kind = CSS_VALUE_TRACKS;
	rows.tracks = list;
	memset(&areas, 0, sizeof(areas));
	areas.kind = CSS_VALUE_AREAS;
	areas.areas = cells;
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, &rows);
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, &columns);
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, &areas);

	/* Succeeded: the areas form is parsed. */
	return 0;
}

/* Makes the empty track list (none). */
static int
values_tracks_none(
	struct css_parse *parse,
	struct css_value *value)
{
	struct css_track_list *list;

	/* An empty list in the arena. */
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;

	/* Succeeded: the value is none. */
	memset(value, 0, sizeof(*value));
	value->kind = CSS_VALUE_TRACKS;
	value->tracks = list;
	return 0;
}

/*
 * Parses the grid shorthand: a grid-template value, or rows / auto-flow
 * (with dense) and implicit column sizes, or auto-flow (with dense) and
 * implicit row sizes / columns.  Every grid longhand it does not give goes
 * back to its initial value (the gaps are not among them).
 */
static int
values_grid(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value initial;
	struct css_value flow;
	struct css_value tracks;
	size_t slash;
	size_t side;
	size_t side_count;
	size_t index;
	size_t rest;
	int auto_flow;
	int dense;
	int on_left;
	int same;
	int error;

	/* Where the slash is, and on which side auto-flow is. */
	slash = values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
	on_left = -1;
	for (index = 0; index < count; index++) {
		same = 0;
		if (tokens[index].type == CSS_TOKEN_IDENT)
			same = css_ident_equal(&tokens[index], "auto-flow");
		if (same) {
			on_left = index < slash;
			break;
		}
	}

	/* Without auto-flow it is a grid-template value, with the implicit longhands initial. */
	memset(&initial, 0, sizeof(initial));
	initial.kind = CSS_VALUE_INITIAL;
	if (on_left < 0) {
		error = values_grid_template(parse, tokens, count, out, made);
		if (error != 0)
			return error;
		values_add(out, made, CSS_PROP_GRID_AUTO_FLOW, &initial);
		values_add(out, made, CSS_PROP_GRID_AUTO_ROWS, &initial);
		values_add(out, made, CSS_PROP_GRID_AUTO_COLUMNS, &initial);

		/* Succeeded: the template and the implicit longhands are declared. */
		return 0;
	}

	/* The auto-flow form needs the slash. */
	if (slash == count)
		return EINVAL;

	/* The auto-flow side: auto-flow and dense in either order, then the implicit sizes. */
	side = 0;
	side_count = slash;
	if (!on_left) {
		side = slash + 1U;
		side_count = count;
	}
	auto_flow = 0;
	dense = 0;
	index = values_skip_space(tokens, side_count, side);
	while (index < side_count && tokens[index].type == CSS_TOKEN_IDENT) {
		same = css_ident_equal(&tokens[index], "auto-flow");
		if (same && !auto_flow) {
			auto_flow = 1;
		} else {
			same = css_ident_equal(&tokens[index], "dense");
			if (!same || dense)
				break;
			dense = 1;
		}
		index = values_skip_space(tokens, side_count, index + 1U);
	}
	if (!auto_flow)
		return EINVAL;
	rest = index;

	/* The flow: rows when auto-flow is on the rows' side, else columns. */
	memset(&flow, 0, sizeof(flow));
	flow.kind = CSS_VALUE_KEYWORD;
	flow.keyword = CSS_GRID_FLOW_ROW;
	if (!on_left)
		flow.keyword = CSS_GRID_FLOW_COLUMN;
	if (dense)
		flow.keyword |= CSS_GRID_FLOW_DENSE;

	/* The implicit sizes on the auto-flow side, auto when none are given. */
	memset(&tracks, 0, sizeof(tracks));
	tracks.kind = CSS_VALUE_INITIAL;
	while (side_count > rest && tokens[side_count - 1U].type == CSS_TOKEN_WHITESPACE)
		side_count--;
	if (rest < side_count) {
		error = values_auto_tracks(parse, tokens + rest, side_count - rest, &tracks);
		if (error != 0)
			return error;
	}

	/* The explicit track list on the other side, the other axis none. */
	if (on_left) {
		error = values_grid_side(parse, CSS_PROP_GRID_TEMPLATE_COLUMNS, tokens + slash + 1U, count - slash - 1U, out, made);
		if (error != 0)
			return error;
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_ROWS, &initial);
		values_add(out, made, CSS_PROP_GRID_AUTO_ROWS, &tracks);
		values_add(out, made, CSS_PROP_GRID_AUTO_COLUMNS, &initial);
	} else {
		error = values_grid_side(parse, CSS_PROP_GRID_TEMPLATE_ROWS, tokens, slash, out, made);
		if (error != 0)
			return error;
		values_add(out, made, CSS_PROP_GRID_TEMPLATE_COLUMNS, &initial);
		values_add(out, made, CSS_PROP_GRID_AUTO_COLUMNS, &tracks);
		values_add(out, made, CSS_PROP_GRID_AUTO_ROWS, &initial);
	}
	values_add(out, made, CSS_PROP_GRID_TEMPLATE_AREAS, &initial);
	values_add(out, made, CSS_PROP_GRID_AUTO_FLOW, &flow);

	/* Succeeded: every grid longhand is declared. */
	return 0;
}

/* Parses the explicit track list of one side of the grid shorthand and declares it. */
static int
values_grid_side(
	struct css_parse *parse,
	int property,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value list;
	size_t start;
	int error;

	/* The side without its surrounding whitespace. */
	start = values_skip_space(tokens, count, 0);
	while (count > start && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (start == count)
		return EINVAL;

	/* Its track list. */
	memset(&list, 0, sizeof(list));
	error = values_single(parse, property, tokens + start, count - start, &list);
	if (error != 0)
		return error;

	/* Succeeded: the side is declared. */
	values_add(out, made, property, &list);
	return 0;
}

/* Parses the distinct text-decoration-line keywords into their computed bit set. */
static int
values_decoration_line(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t index;
	int bit;
	int lines;

	lines = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (css_ident_equal(&tokens[index], "none")) {
			if (count != 1U)
				return EINVAL;
			bit = 0;
		} else if (css_ident_equal(&tokens[index], "underline")) {
			bit = CSS_DECORATION_UNDERLINE;
		} else if (css_ident_equal(&tokens[index], "overline")) {
			bit = CSS_DECORATION_OVERLINE;
		} else if (css_ident_equal(&tokens[index], "line-through")) {
			bit = CSS_DECORATION_LINE_THROUGH;
		} else if (css_ident_equal(&tokens[index], "blink")) {
			bit = CSS_DECORATION_BLINK;
		} else if (css_ident_equal(&tokens[index], "spelling-error")) {
			if (count != 1U)
				return EINVAL;
			bit = CSS_DECORATION_SPELLING_ERROR;
		} else if (css_ident_equal(&tokens[index], "grammar-error")) {
			if (count != 1U)
				return EINVAL;
			bit = CSS_DECORATION_GRAMMAR_ERROR;
		} else {
			return EINVAL;
		}
		if (bit != 0 && (lines & bit) != 0)
			return EINVAL;
		lines |= bit;
	}

	/* Succeeded: no repeated lines, and error decorations occur alone. */
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = lines;
	return 0;
}

/* Parses every component of the text-decoration shorthand before publishing its longhands. */
static int
values_text_decoration(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value line_value;
	struct css_value style_value;
	struct css_value color_value;
	struct css_value thickness_value;
	struct css_value part_value;
	size_t starts[8];
	size_t lengths[8];
	size_t components;
	size_t index;
	int lines_seen;
	int line_ended;
	int style_seen;
	int color_seen;
	int thickness_seen;
	int error;

	components = values_components(tokens, count, starts, lengths, 8);
	if (components == 0 || components >= 8)
		return EINVAL;
	memset(&line_value, 0, sizeof(line_value));
	memset(&style_value, 0, sizeof(style_value));
	memset(&color_value, 0, sizeof(color_value));
	memset(&thickness_value, 0, sizeof(thickness_value));
	line_value.kind = CSS_VALUE_KEYWORD;
	style_value.kind = CSS_VALUE_KEYWORD;
	style_value.keyword = CSS_DECORATION_SOLID;
	color_value.kind = CSS_VALUE_COLOR;
	color_value.color = CSS_CURRENT_COLOR;
	thickness_value.kind = CSS_VALUE_KEYWORD;
	lines_seen = 0;
	line_ended = 0;
	style_seen = 0;
	color_seen = 0;
	thickness_seen = 0;

	for (index = 0; index < components; index++) {
		const struct css_token *part;
		size_t length;
		int keyword;

		part = tokens + starts[index];
		length = lengths[index];
		error = values_decoration_line(part, length, &part_value);
		if (error == 0) {
			if (line_ended ||
			    (lines_seen && (part_value.keyword == 0 || line_value.keyword == 0 ||
			    (line_value.keyword & part_value.keyword) != 0 ||
			    line_value.keyword >= CSS_DECORATION_SPELLING_ERROR ||
			    part_value.keyword >= CSS_DECORATION_SPELLING_ERROR)))
				return EINVAL;
			line_value.keyword |= part_value.keyword;
			lines_seen = 1;
			continue;
		}
		if (lines_seen)
			line_ended = 1;

		if (length == 1U && values_keyword(values_decoration_styles, part, &keyword)) {
			if (style_seen)
				return EINVAL;
			style_value.keyword = keyword;
			style_seen = 1;
			continue;
		}

		/* A math function is the thickness, kept as the longhand keeps it. */
		if (values_position_function(part) && values_function_length(part, length) == length) {
			if (thickness_seen)
				return EINVAL;
			error = values_calc(parse, CSS_PROP_TEXT_DECORATION_THICKNESS, part, length, &thickness_value);
			if (error != 0)
				return EINVAL;
			thickness_seen = 1;
			continue;
		}
		if (length == 1U &&
		    (css_ident_equal(part, "auto") || css_ident_equal(part, "from-font") ||
		    part->type == CSS_TOKEN_DIMENSION || part->type == CSS_TOKEN_PERCENTAGE ||
		    (part->type == CSS_TOKEN_NUMBER && part->number == 0))) {
			if (thickness_seen)
				return EINVAL;
			if (css_ident_equal(part, "auto")) {
				thickness_value.keyword = 0;
			} else if (css_ident_equal(part, "from-font")) {
				thickness_value.keyword = 1;
			} else {
				error = values_length(part, 0, &thickness_value);
				if (error != 0)
					return EINVAL;
			}
			thickness_seen = 1;
			continue;
		}
		if (color_seen)
			return EINVAL;
		error = values_color_into(parse, part, length, &color_value);
		if (error != 0)
			return EINVAL;
		color_seen = 1;
	}

	/* Every omitted subproperty takes its initial value. */
	values_add(out, made, CSS_PROP_TEXT_DECORATION_LINE, &line_value);
	values_add(out, made, CSS_PROP_TEXT_DECORATION_THICKNESS, &thickness_value);
	values_add(out, made, CSS_PROP_TEXT_DECORATION_STYLE, &style_value);
	values_add(out, made, CSS_PROP_TEXT_DECORATION_COLOR, &color_value);
	return 0;
}

/* Parses text-emphasis-style: none, a string, or filled or open and a shape, each at most once and in either order. */
static int
values_emphasis_style(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	const struct css_token *part;
	int fill_seen;
	int open;
	int shape;
	int keyword;
	int is_open;
	int is_filled;

	/* One or two words, or a string. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2U)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	part = &tokens[starts[0]];
	if (components == 1U && part->type == CSS_TOKEN_STRING) {
		value->keyword = CSS_EMPHASIS_STRING;
		value->ident = css_atom_from_units(parse->heap, part->text, part->length);
		if (value->ident == NULL)
			return ENOMEM;
		return 0;
	}
	if (components == 1U && part->type == CSS_TOKEN_IDENT && css_ident_equal(part, "none")) {
		value->keyword = CSS_EMPHASIS_NONE;
		return 0;
	}

	/* The fill and the shape. */
	fill_seen = 0;
	open = 0;
	shape = CSS_EMPHASIS_AUTO;
	for (index = 0; index < components; index++) {
		part = &tokens[starts[index]];
		if (lengths[index] != 1U || part->type != CSS_TOKEN_IDENT)
			return EINVAL;
		is_open = css_ident_equal(part, "open");
		is_filled = css_ident_equal(part, "filled");
		if (is_open || is_filled) {
			if (fill_seen)
				return EINVAL;
			fill_seen = 1;
			open = is_open;
			continue;
		}
		if (shape != CSS_EMPHASIS_AUTO || !values_keyword(values_emphasis_shapes, part, &keyword))
			return EINVAL;
		shape = keyword;
	}

	/* Succeeded: the mark, open or not. */
	value->keyword = shape;
	if (open)
		value->keyword |= CSS_EMPHASIS_VALUE_OPEN;
	return 0;
}

/* Parses text-emphasis-position: over or under, and right or left at most once, in either order (the keyword's bit 0 under, bit 1 left). */
static int
values_emphasis_position(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	const struct css_token *part;
	int vertical;
	int sideways;
	int under;
	int left;

	/* One or two words. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2U)
		return EINVAL;
	vertical = -1;
	sideways = -1;
	for (index = 0; index < components; index++) {
		part = &tokens[starts[index]];
		if (lengths[index] != 1U || part->type != CSS_TOKEN_IDENT)
			return EINVAL;
		under = css_ident_equal(part, "under");
		left = css_ident_equal(part, "left");
		if (under || css_ident_equal(part, "over")) {
			if (vertical >= 0)
				return EINVAL;
			vertical = under;
		} else if (left || css_ident_equal(part, "right")) {
			if (sideways >= 0)
				return EINVAL;
			sideways = left;
		} else {
			return EINVAL;
		}
	}

	/* over or under is not left out. */
	if (vertical < 0)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = vertical;
	if (sideways > 0)
		value->keyword |= 2;
	return 0;
}

/* Parses the text-emphasis shorthand: a style and a color, each at most once and in either order (an omitted one is its initial). */
static int
values_text_emphasis(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value style_value;
	struct css_value color_value;
	const struct css_token *part;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t index;
	size_t first;
	size_t last;
	size_t end;
	int color_seen;
	int style_word;
	int keyword;
	int error;

	/* At most two words of a style and a color. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0 || components > 3U)
		return EINVAL;
	memset(&style_value, 0, sizeof(style_value));
	memset(&color_value, 0, sizeof(color_value));
	style_value.kind = CSS_VALUE_KEYWORD;
	color_value.kind = CSS_VALUE_COLOR;
	color_value.color = CSS_CURRENT_COLOR;

	/* The style's words are in a row; any other component is the color. */
	first = components;
	last = components;
	color_seen = 0;
	for (index = 0; index < components; index++) {
		part = &tokens[starts[index]];
		style_word = lengths[index] == 1U && (part->type == CSS_TOKEN_STRING ||
		    (part->type == CSS_TOKEN_IDENT && (css_ident_equal(part, "none") || css_ident_equal(part, "filled") ||
		    css_ident_equal(part, "open") || values_keyword(values_emphasis_shapes, part, &keyword))));
		if (style_word) {
			if (first != components && last + 1U != index)
				return EINVAL;
			if (first == components)
				first = index;
			last = index;
			continue;
		}
		if (color_seen)
			return EINVAL;
		error = values_color_into(parse, part, lengths[index], &color_value);
		if (error != 0)
			return EINVAL;
		color_seen = 1;
	}
	if (first != components) {
		end = starts[last] + lengths[last];
		error = values_emphasis_style(parse, tokens + starts[first], end - starts[first], &style_value);
		if (error != 0)
			return error;
	}

	/* Succeeded: both longhands. */
	values_add(out, made, CSS_PROP_TEXT_EMPHASIS_STYLE, &style_value);
	values_add(out, made, CSS_PROP_TEXT_EMPHASIS_COLOR, &color_value);
	return 0;
}

/*
 * Reads one or two words, at most one from each of two tables and in either
 * order; a side not written keeps what *first or *second comes in with.
 */
static int
values_word_pair(
	const struct css_token *tokens,
	size_t count,
	const struct values_keyword *first_table,
	const struct values_keyword *second_table,
	int *first,
	int *second)
{
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	size_t index;
	int first_seen;
	int second_seen;
	int keyword;
	int found;

	/* One or two words. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2U)
		return EINVAL;

	/* Each word on its side, each side once. */
	first_seen = 0;
	second_seen = 0;
	for (index = 0; index < components; index++) {
		if (lengths[index] != 1U)
			return EINVAL;
		found = values_keyword(first_table, &tokens[starts[index]], &keyword);
		if (found) {
			if (first_seen)
				return EINVAL;
			first_seen = 1;
			*first = keyword;
			continue;
		}
		found = values_keyword(second_table, &tokens[starts[index]], &keyword);
		if (!found || second_seen)
			return EINVAL;
		second_seen = 1;
		*second = keyword;
	}
	return 0;
}

/* text-wrap: a mode and a style, each at most once and in either order. */
static int
values_text_wrap(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value value;
	int mode;
	int style;
	int error;

	/* The words, the unwritten ones initial. */
	mode = CSS_WHITE_SPACE_NORMAL;
	style = CSS_TEXT_WRAP_STYLE_AUTO;
	error = values_word_pair(tokens, count, values_text_wrap_mode, values_text_wrap_style, &mode, &style);
	if (error != 0)
		return error;

	/* Succeeded: both longhands. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = mode;
	values_add(out, made, CSS_PROP_TEXT_WRAP_MODE, &value);
	value.keyword = style;
	values_add(out, made, CSS_PROP_TEXT_WRAP_STYLE, &value);
	return 0;
}

/*
 * text-box: normal, or a trim and an edge, either of them first and either
 * of them left out.  A trim alone keeps the edge auto, and an edge alone
 * trims both.
 */
static int
values_text_box(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value value;
	size_t starts[4];
	size_t lengths[4];
	size_t components;
	size_t first;
	size_t words;
	int trim;
	int pair;
	int keyword;
	int found;
	int same;
	int error;

	/* One to three words. */
	components = values_components(tokens, count, starts, lengths, 4);
	if (components == 0 || components > 3U)
		return EINVAL;

	/* The trim that comes with neither word written is none (normal). */
	trim = CSS_TEXT_BOX_TRIM_NONE;
	pair = CSS_TEXT_BOX_EDGE_PAIR(CSS_TEXT_BOX_EDGE_AUTO, CSS_TEXT_BOX_EDGE_AUTO);
	same = 0;
	if (components == 1 && lengths[0] == 1U)
		same = css_ident_equal(&tokens[starts[0]], "normal");

	/* A trim may stand first or last; the other words are the edge, and make the trim both when no trim is written. */
	if (!same) {
		first = 0;
		words = components;
		found = 0;
		if (lengths[0] == 1U)
			found = values_keyword(values_text_box_trim, &tokens[starts[0]], &keyword);
		if (found) {
			first = 1;
			words--;
		} else if (components > 1U && lengths[components - 1U] == 1U) {
			found = values_keyword(values_text_box_trim, &tokens[starts[components - 1U]], &keyword);
			if (found)
				words--;
		}
		trim = CSS_TEXT_BOX_TRIM_BOTH;
		if (found)
			trim = keyword;

		/* The edge, when any word is left for it. */
		if (words != 0) {
			error = values_text_box_edge_words(tokens, starts + first, lengths + first, words, &pair);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: both longhands. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = trim;
	values_add(out, made, CSS_PROP_TEXT_BOX_TRIM, &value);
	value.keyword = pair;
	values_add(out, made, CSS_PROP_TEXT_BOX_EDGE, &value);
	return 0;
}

/* text-box-edge: one or two words, kept as a pair of metrics. */
static int
values_text_box_edge(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	size_t starts[3];
	size_t lengths[3];
	size_t components;
	int pair;
	int error;

	/* One or two words. */
	components = values_components(tokens, count, starts, lengths, 3);
	if (components == 0 || components > 2U)
		return EINVAL;

	/* The metrics they name. */
	error = values_text_box_edge_words(tokens, starts, lengths, components, &pair);
	if (error != 0)
		return error;

	/* Succeeded: the pair is the value. */
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = pair;
	return 0;
}

/*
 * Reads the words of an edge: auto, text (both sides), or a metric over the
 * text (text, cap, ex) followed by one under it (text, alphabetic).
 */
static int
values_text_box_edge_words(
	const struct css_token *tokens,
	const size_t *starts,
	const size_t *lengths,
	size_t count,
	int *pair)
{
	int over;
	int under;
	int found;
	int same;

	/* A word is one token, and there are at most two. */
	if (count == 0 || count > 2U || lengths[0] != 1U)
		return EINVAL;
	if (count == 2U && lengths[1] != 1U)
		return EINVAL;

	/* One word is auto or text; cap and ex need the metric under the text. */
	if (count == 1U) {
		same = css_ident_equal(&tokens[starts[0]], "auto");
		if (same) {
			*pair = CSS_TEXT_BOX_EDGE_PAIR(CSS_TEXT_BOX_EDGE_AUTO, CSS_TEXT_BOX_EDGE_AUTO);
			return 0;
		}
		same = css_ident_equal(&tokens[starts[0]], "text");
		if (!same)
			return EINVAL;
		*pair = CSS_TEXT_BOX_EDGE_PAIR(CSS_TEXT_BOX_EDGE_TEXT, CSS_TEXT_BOX_EDGE_TEXT);
		return 0;
	}

	/* The metric over the text, then the one under it. */
	found = values_keyword(values_text_box_over, &tokens[starts[0]], &over);
	if (!found)
		return EINVAL;
	found = values_keyword(values_text_box_under, &tokens[starts[1]], &under);
	if (!found)
		return EINVAL;

	/* Succeeded: the pair of the two words. */
	*pair = CSS_TEXT_BOX_EDGE_PAIR(over, under);
	return 0;
}

/* white-space: one of its six older words, or a collapse and a mode, each at most once and in either order. */
static int
values_white_space_shorthand(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value value;
	size_t starts[2];
	size_t lengths[2];
	size_t components;
	int collapse;
	int mode;
	int keyword;
	int found;
	int error;

	/* An older word alone stands for both parts. */
	found = 0;
	components = values_components(tokens, count, starts, lengths, 2);
	if (components == 1 && lengths[0] == 1U)
		found = values_keyword(values_white_space, &tokens[starts[0]], &keyword);

	/* Otherwise the words of the two longhands. */
	collapse = CSS_WHITE_SPACE_NORMAL;
	mode = CSS_WHITE_SPACE_NORMAL;
	if (found) {
		collapse = keyword & CSS_WHITE_SPACE_COLLAPSE_MASK;
		mode = keyword & CSS_WHITE_SPACE_NOWRAP;
	} else {
		error = values_word_pair(tokens, count, values_white_space_collapse, values_text_wrap_mode, &collapse, &mode);
		if (error != 0)
			return error;
	}

	/* Succeeded: both longhands. */
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = collapse;
	values_add(out, made, CSS_PROP_WHITE_SPACE_COLLAPSE, &value);
	value.keyword = mode;
	values_add(out, made, CSS_PROP_TEXT_WRAP_MODE, &value);
	return 0;
}

/* Appends a nonempty shorthand component with the CSS separator. */
static int
values_decoration_append(struct wb_units *out, const struct wb_units *part)
{
	int error;

	if (part->length == 0U)
		return 0;
	if (out->length != 0U) {
		error = wb_utf8_to_units((const unsigned char *)" ", 1U, out);
		if (error != 0)
			return error;
	}
	return wb_units_append(out, part->data, part->length);
}

/* Serializes one parsed text-decoration shorthand and its four longhands. */
int
css_decoration_shorthand_serialize(
	const uint16_t *units,
	size_t length,
	struct wb_units *shorthand,
	struct wb_units *line,
	struct wb_units *thickness,
	struct wb_units *style,
	struct wb_units *color)
{
	struct css_declaration declarations[4];
	struct css_token *tokens;
	struct css_parse parse;
	struct wb_arena arena;
	size_t starts[8];
	size_t lengths[8];
	size_t token_count;
	size_t component_count;
	size_t made;
	size_t start;
	size_t end;
	size_t index;
	size_t style_index;
	int keyword;
	int error;

	wb_arena_init(&arena, 0);
	error = css_tokenize(&arena, units, length, &tokens, &token_count);
	if (error != 0)
		goto cleanup;
	if (token_count == 0U) {
		error = EINVAL;
		goto cleanup;
	}
	start = 0U;
	end = token_count - 1U;
	while (start < end && tokens[start].type == CSS_TOKEN_WHITESPACE)
		start++;
	while (end > start && tokens[end - 1U].type == CSS_TOKEN_WHITESPACE)
		end--;
	if (start == end) {
		error = EINVAL;
		goto cleanup;
	}

	/* The production shorthand parser is the single validity decision. */
	parse.heap = NULL;
	parse.arena = &arena;
	parse.quirks = 0;
	made = 0U;
	error = values_text_decoration(&parse, tokens + start, end - start, declarations, &made);
	if (error != 0)
		goto cleanup;
	if (made != 4U) {
		error = EINVAL;
		goto cleanup;
	}
	component_count = values_components(tokens + start, end - start, starts, lengths, 8U);
	if (component_count == 0U || component_count >= 8U) {
		error = EINVAL;
		goto cleanup;
	}

	/* Each longhand keeps its specified component, or its initial value. */
	error = css_decoration_line_serialize(declarations[0].value.keyword, line);
	if (error != 0)
		goto cleanup;
	error = wb_utf8_to_units((const unsigned char *)"auto", 4U, thickness);
	if (error != 0)
		goto cleanup;
	error = wb_utf8_to_units((const unsigned char *)"solid", 5U, style);
	if (error != 0)
		goto cleanup;
	error = wb_utf8_to_units((const unsigned char *)"currentcolor", 12U, color);
	if (error != 0)
		goto cleanup;

	for (index = 0U; index < component_count; index++) {
		const struct css_token *part;
		size_t part_start;
		size_t part_end;
		struct css_value parsed;
		struct wb_units *destination;

		part = tokens + start + starts[index];
		part_start = part->source_start;
		part_end = part[lengths[index] - 1U].source_end;
		if (values_decoration_line(part, lengths[index], &parsed) == 0)
			continue;
		if (lengths[index] == 1U && values_keyword(values_decoration_styles, part, &keyword)) {
			style->length = 0U;
			for (style_index = 0U; values_decoration_styles[style_index].name != NULL; style_index++) {
				if (values_decoration_styles[style_index].value == keyword)
					break;
			}
			error = wb_utf8_to_units((const unsigned char *)values_decoration_styles[style_index].name,
			    strlen(values_decoration_styles[style_index].name), style);
			if (error != 0)
				goto cleanup;
			continue;
		}
		if (values_position_function(part) ||
		    (lengths[index] == 1U &&
		    (css_ident_equal(part, "auto") || css_ident_equal(part, "from-font") ||
		    part->type == CSS_TOKEN_DIMENSION || part->type == CSS_TOKEN_PERCENTAGE ||
		    (part->type == CSS_TOKEN_NUMBER && part->number == 0)))) {
			destination = thickness;
		} else {
			destination = color;
		}
		destination->length = 0U;
		error = wb_units_append(destination, units + part_start, part_end - part_start);
		if (error != 0)
			goto cleanup;
	}

	/* Initial components are omitted unless the entire value is initial. */
	if (declarations[0].value.keyword != 0 ||
	    (declarations[1].value.kind == CSS_VALUE_KEYWORD && declarations[1].value.keyword == 0 &&
	    declarations[2].value.keyword == CSS_DECORATION_SOLID &&
	    declarations[3].value.color == CSS_CURRENT_COLOR)) {
		error = values_decoration_append(shorthand, line);
		if (error != 0)
			goto cleanup;
	}
	if (!(declarations[1].value.kind == CSS_VALUE_KEYWORD && declarations[1].value.keyword == 0)) {
		error = values_decoration_append(shorthand, thickness);
		if (error != 0)
			goto cleanup;
	}
	if (declarations[2].value.keyword != CSS_DECORATION_SOLID) {
		error = values_decoration_append(shorthand, style);
		if (error != 0)
			goto cleanup;
	}
	if (declarations[3].value.color != CSS_CURRENT_COLOR)
		error = values_decoration_append(shorthand, color);

cleanup:
	wb_arena_release(&arena);
	return error;
}

/* How many arguments a transform function may take (matrix3d's sixteen numbers). */
#define VALUES_TRANSFORM_ARGUMENTS 16

/* Argument value categories for CSS transform functions. */
enum values_transform_arg_kind {
	VALUES_TARG_LENGTH = 0,
	VALUES_TARG_LENGTH_PERCENT = 1,
	VALUES_TARG_ANGLE = 2,
	VALUES_TARG_NUMBER = 3,
	VALUES_TARG_NUMBER_PERCENT = 4,
	VALUES_TARG_PERSPECTIVE = 5
};

/* Identifiers for every CSS transform function in values_transform_specs. */
enum values_transform_fn_id {
	VALUES_TFN_TRANSLATE,
	VALUES_TFN_TRANSLATEX,
	VALUES_TFN_TRANSLATEY,
	VALUES_TFN_TRANSLATEZ,
	VALUES_TFN_TRANSLATE3D,
	VALUES_TFN_SCALE,
	VALUES_TFN_SCALEX,
	VALUES_TFN_SCALEY,
	VALUES_TFN_SCALEZ,
	VALUES_TFN_SCALE3D,
	VALUES_TFN_ROTATE,
	VALUES_TFN_ROTATEX,
	VALUES_TFN_ROTATEY,
	VALUES_TFN_ROTATEZ,
	VALUES_TFN_ROTATE3D,
	VALUES_TFN_SKEW,
	VALUES_TFN_SKEWX,
	VALUES_TFN_SKEWY,
	VALUES_TFN_MATRIX,
	VALUES_TFN_MATRIX3D,
	VALUES_TFN_PERSPECTIVE
};

/*
 * Specification of one CSS transform function: name, argument count bounds,
 * and argument kinds shared by transform parsing, @property matching, and computed values.
 */
struct values_transform_spec {
	const char *name;
	enum values_transform_fn_id id;
	unsigned char min_args;
	unsigned char max_args;
	unsigned char arg_kind;
	unsigned char last_kind;
};

/* Single table of CSS transform functions and their argument counts and types. */
static const struct values_transform_spec values_transform_specs[] = {
	{ "translate",   VALUES_TFN_TRANSLATE,   1U,  2U, VALUES_TARG_LENGTH_PERCENT, VALUES_TARG_LENGTH_PERCENT },
	{ "translatex",  VALUES_TFN_TRANSLATEX,  1U,  1U, VALUES_TARG_LENGTH_PERCENT, VALUES_TARG_LENGTH_PERCENT },
	{ "translatey",  VALUES_TFN_TRANSLATEY,  1U,  1U, VALUES_TARG_LENGTH_PERCENT, VALUES_TARG_LENGTH_PERCENT },
	{ "translatez",  VALUES_TFN_TRANSLATEZ,  1U,  1U, VALUES_TARG_LENGTH,         VALUES_TARG_LENGTH },
	{ "translate3d", VALUES_TFN_TRANSLATE3D, 3U,  3U, VALUES_TARG_LENGTH_PERCENT, VALUES_TARG_LENGTH },
	{ "scale",       VALUES_TFN_SCALE,       1U,  2U, VALUES_TARG_NUMBER_PERCENT, VALUES_TARG_NUMBER_PERCENT },
	{ "scalex",      VALUES_TFN_SCALEX,      1U,  1U, VALUES_TARG_NUMBER_PERCENT, VALUES_TARG_NUMBER_PERCENT },
	{ "scaley",      VALUES_TFN_SCALEY,      1U,  1U, VALUES_TARG_NUMBER_PERCENT, VALUES_TARG_NUMBER_PERCENT },
	{ "scalez",      VALUES_TFN_SCALEZ,      1U,  1U, VALUES_TARG_NUMBER_PERCENT, VALUES_TARG_NUMBER_PERCENT },
	{ "scale3d",     VALUES_TFN_SCALE3D,     3U,  3U, VALUES_TARG_NUMBER_PERCENT, VALUES_TARG_NUMBER_PERCENT },
	{ "rotate",      VALUES_TFN_ROTATE,      1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "rotatex",     VALUES_TFN_ROTATEX,     1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "rotatey",     VALUES_TFN_ROTATEY,     1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "rotatez",     VALUES_TFN_ROTATEZ,     1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "rotate3d",    VALUES_TFN_ROTATE3D,    4U,  4U, VALUES_TARG_NUMBER,         VALUES_TARG_ANGLE },
	{ "skew",        VALUES_TFN_SKEW,        1U,  2U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "skewx",       VALUES_TFN_SKEWX,       1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "skewy",       VALUES_TFN_SKEWY,       1U,  1U, VALUES_TARG_ANGLE,          VALUES_TARG_ANGLE },
	{ "matrix",      VALUES_TFN_MATRIX,      6U,  6U, VALUES_TARG_NUMBER,         VALUES_TARG_NUMBER },
	{ "matrix3d",    VALUES_TFN_MATRIX3D,   16U, 16U, VALUES_TARG_NUMBER,         VALUES_TARG_NUMBER },
	{ "perspective", VALUES_TFN_PERSPECTIVE, 1U,  1U, VALUES_TARG_PERSPECTIVE,    VALUES_TARG_PERSPECTIVE }
};

static const struct values_transform_spec *values_transform_spec_find(const struct css_token *name);
static int values_transform_arg_kind_at(const struct values_transform_spec *spec, size_t index, size_t count);

/* Finds the specification entry for a CSS transform function token, or NULL. */
static const struct values_transform_spec *
values_transform_spec_find(
	const struct css_token *name)
{
	size_t index;
	int matched;

	/* Searches the single transform specification table by ASCII case-insensitive name. */
	for (index = 0U; index < sizeof(values_transform_specs) / sizeof(values_transform_specs[0]); index++) {
		matched = css_ident_equal(name, values_transform_specs[index].name);
		if (matched)
			return &values_transform_specs[index];
	}

	/* No transform function matches. */
	return NULL;
}

/* Reports the argument kind for the index-th argument of a transform function with count arguments. */
static int
values_transform_arg_kind_at(
	const struct values_transform_spec *spec,
	size_t index,
	size_t count)
{
	/* Functions whose final argument has a distinct type (translate3d, rotate3d) use last_kind there. */
	if (index + 1U == count)
		return (int)spec->last_kind;

	/* All earlier arguments use the primary argument kind. */
	return (int)spec->arg_kind;
}

/* Splits the arguments of a function into parts: the components, which one comma each separates (whitespace around it is skipped). */
static int
values_transform_split(
	const struct css_token *tokens,
	size_t count,
	struct values_part *parts,
	size_t *found)
{
	size_t index;
	size_t length;

	*found = 0;
	index = values_skip_space(tokens, count, 0);
	while (index < count) {
		/* A component, which is not a comma. */
		if (tokens[index].type == CSS_TOKEN_COMMA || *found == VALUES_TRANSFORM_ARGUMENTS)
			return EINVAL;
		length = values_function_length(tokens + index, count - index);
		parts[*found].tokens = tokens + index;
		parts[*found].count = length;
		(*found)++;
		index = values_skip_space(tokens, count, index + length);

		/* Then the end, or a comma and another component. */
		if (index >= count)
			break;
		if (tokens[index].type != CSS_TOKEN_COMMA)
			return EINVAL;
		index = values_skip_space(tokens, count, index + 1U);
		if (index >= count)
			return EINVAL;
	}

	/* Succeeded: the arguments are known. */
	return 0;
}

/* Reads an argument as a number (or, where a percentage is allowed, as its hundredth). */
static int
values_transform_number(
	const struct values_part *part,
	int percent,
	float *number)
{
	struct values_fixed fixed;
	int error;

	/* A number or a percentage alone. */
	if (part->count == 1U) {
		if (part->tokens[0].type == CSS_TOKEN_NUMBER) {
			*number = (float)part->tokens[0].number;
			return 0;
		}
		if (percent && part->tokens[0].type == CSS_TOKEN_PERCENTAGE) {
			*number = (float)(part->tokens[0].number / 100.0);
			return 0;
		}
		return EINVAL;
	}

	/* A calculation of a number (or of a percentage). */
	error = values_fixed_calc(part->tokens, part->count, &fixed);
	if (error != 0)
		return error;
	if (fixed.type == VALUES_FIXED_NUMBER)
		*number = fixed.value;
	else if (percent && fixed.type == VALUES_FIXED_PERCENT)
		*number = fixed.value / 100.0f;
	else
		return EINVAL;
	return 0;
}

/* Reads an argument as an angle in degrees (a transform takes a bare zero too). */
static int
values_transform_angle(
	const struct values_part *part,
	float *degrees)
{
	struct values_fixed fixed;
	int error;

	/* An angle, or a bare zero. */
	if (part->count == 1U) {
		if (part->tokens[0].type == CSS_TOKEN_NUMBER && part->tokens[0].number == 0) {
			*degrees = 0.0f;
			return 0;
		}
		return values_angle(&part->tokens[0], degrees);
	}

	/* A calculation of an angle: only the bare token may be a unitless zero, so calc(0) is a number and not an angle. */
	error = values_fixed_calc(part->tokens, part->count, &fixed);
	if (error != 0)
		return error;
	if (fixed.type == VALUES_FIXED_ANGLE)
		*degrees = fixed.value;
	else
		return EINVAL;
	return 0;
}

/* Reads an argument as a length, or (where it is allowed) a percentage, or a calculation. */
static int
values_transform_length(
	struct css_parse *parse,
	const struct values_part *part,
	int percent,
	struct css_value *value)
{
	int has_percent;
	int error;

	error = values_position_length(parse, part, value);
	if (error != 0)
		return error;

	/* A calculation is a length; a lone number (calc(0)) is not. */
	if (part->count > 1U && value->unit != CSS_DUNIT_CALC)
		return EINVAL;
	if (!percent) {
		if (value->unit == CSS_DUNIT_PERCENT)
			return EINVAL;
		if (value->unit == CSS_DUNIT_CALC) {
			has_percent = values_calc_has_percent(value->calc);
			if (has_percent)
				return EINVAL;
		}
	}

	/* Succeeded: the length value is valid for this transform argument. */
	return 0;
}

/* Reads the arguments of one transform function into the declared function (kind and numbers as css_transform_op keeps them). */
static int
values_transform_function(
	struct css_parse *parse,
	const struct css_token *name,
	const struct values_part *parts,
	size_t count,
	struct css_declared_transform *op)
{
	const struct values_transform_spec *spec;
	float matrix[VALUES_TRANSFORM_ARGUMENTS];
	size_t index;
	int is_none;
	int error;

	/* Validates the function name and argument count against the shared transform table. */
	spec = values_transform_spec_find(name);
	if (spec == NULL)
		return EINVAL;
	if (count < (size_t)spec->min_args || count > (size_t)spec->max_args)
		return EINVAL;

	/* Each length starts at zero pixels. */
	for (index = 0U; index < 3U; index++) {
		op->length[index].kind = CSS_VALUE_LENGTH;
		op->length[index].unit = CSS_DUNIT_PX;
	}

	/* Dispatches per transform function using the verified specification. */
	switch (spec->id) {
	case VALUES_TFN_TRANSLATE:
		op->kind = CSS_TRANSFORM_TRANSLATE;
		error = values_transform_length(parse, &parts[0], 1, &op->length[0]);
		if (error == 0 && count > 1U)
			error = values_transform_length(parse, &parts[1], 1, &op->length[1]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_TRANSLATEX:
		op->kind = CSS_TRANSFORM_TRANSLATE;
		error = values_transform_length(parse, &parts[0], 1, &op->length[0]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_TRANSLATEY:
		op->kind = CSS_TRANSFORM_TRANSLATE;
		error = values_transform_length(parse, &parts[0], 1, &op->length[1]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_TRANSLATEZ:
		op->kind = CSS_TRANSFORM_TRANSLATE;
		error = values_transform_length(parse, &parts[0], 0, &op->length[2]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_TRANSLATE3D:
		op->kind = CSS_TRANSFORM_TRANSLATE;
		error = values_transform_length(parse, &parts[0], 1, &op->length[0]);
		if (error == 0)
			error = values_transform_length(parse, &parts[1], 1, &op->length[1]);
		if (error == 0)
			error = values_transform_length(parse, &parts[2], 0, &op->length[2]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_SCALE:
		op->kind = CSS_TRANSFORM_SCALE;
		op->number[0] = 1.0f;
		op->number[1] = 1.0f;
		op->number[2] = 1.0f;
		error = values_transform_number(&parts[0], 1, &op->number[0]);
		op->number[1] = op->number[0];
		if (error == 0 && count > 1U)
			error = values_transform_number(&parts[1], 1, &op->number[1]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_SCALEX:
	case VALUES_TFN_SCALEY:
	case VALUES_TFN_SCALEZ:
		op->kind = CSS_TRANSFORM_SCALE;
		op->number[0] = 1.0f;
		op->number[1] = 1.0f;
		op->number[2] = 1.0f;
		index = spec->id == VALUES_TFN_SCALEX ? 0U : (spec->id == VALUES_TFN_SCALEY ? 1U : 2U);
		error = values_transform_number(&parts[0], 1, &op->number[index]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_SCALE3D:
		op->kind = CSS_TRANSFORM_SCALE;
		op->number[0] = 1.0f;
		op->number[1] = 1.0f;
		op->number[2] = 1.0f;
		for (index = 0U; index < 3U; index++) {
			error = values_transform_number(&parts[index], 1, &op->number[index]);
			if (error != 0)
				return error;
		}
		return 0;

	case VALUES_TFN_ROTATE:
	case VALUES_TFN_ROTATEZ:
		op->kind = CSS_TRANSFORM_ROTATE;
		error = values_transform_angle(&parts[0], &op->number[0]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_ROTATEX:
	case VALUES_TFN_ROTATEY:
		op->kind = CSS_TRANSFORM_ROTATE3D;
		op->number[spec->id == VALUES_TFN_ROTATEX ? 0U : 1U] = 1.0f;
		error = values_transform_angle(&parts[0], &op->number[3]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_ROTATE3D:
		op->kind = CSS_TRANSFORM_ROTATE3D;
		for (index = 0U; index < 3U; index++) {
			error = values_transform_number(&parts[index], 0, &op->number[index]);
			if (error != 0)
				return error;
		}
		error = values_transform_angle(&parts[3], &op->number[3]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_SKEW:
		op->kind = CSS_TRANSFORM_SKEW;
		error = values_transform_angle(&parts[0], &op->number[0]);
		if (error == 0 && count > 1U)
			error = values_transform_angle(&parts[1], &op->number[1]);
		if (error != 0)
			return error;
		return 0;

	case VALUES_TFN_SKEWX:
	case VALUES_TFN_SKEWY:
		op->kind = CSS_TRANSFORM_SKEW;
		index = spec->id == VALUES_TFN_SKEWX ? 0U : 1U;
		error = values_transform_angle(&parts[0], &op->number[index]);
		if (error != 0)
			return error;

		/* skewX() and skewY() pair only with themselves when two lists mix, so which one it is is kept. */
		op->number[2] = spec->id == VALUES_TFN_SKEWX ? 1.0f : 2.0f;
		return 0;

	case VALUES_TFN_MATRIX:
	case VALUES_TFN_MATRIX3D:
		op->kind = CSS_TRANSFORM_MATRIX;
		for (index = 0U; index < count; index++) {
			error = values_transform_number(&parts[index], 0, &matrix[index]);
			if (error != 0)
				return error;
		}
		if (count == 6U) {
			memcpy(op->number, matrix, sizeof(op->number));
			return 0;
		}
		op->number[0] = matrix[0];
		op->number[1] = matrix[1];
		op->number[2] = matrix[4];
		op->number[3] = matrix[5];
		op->number[4] = matrix[12];
		op->number[5] = matrix[13];
		op->depth[0] = matrix[2];
		op->depth[1] = matrix[3];
		op->depth[2] = matrix[6];
		op->depth[3] = matrix[7];
		op->depth[4] = matrix[8];
		op->depth[5] = matrix[9];
		op->depth[6] = matrix[10] - 1.0f;
		op->depth[7] = matrix[11];
		op->depth[8] = matrix[14];
		op->depth[9] = matrix[15] - 1.0f;
		return 0;

	case VALUES_TFN_PERSPECTIVE:
		op->kind = CSS_TRANSFORM_PERSPECTIVE;
		is_none = 0;
		if (parts[0].count == 1U && parts[0].tokens[0].type == CSS_TOKEN_IDENT)
			is_none = css_ident_equal(&parts[0].tokens[0], "none");
		if (is_none) {
			op->length[0].kind = CSS_VALUE_KEYWORD;
			return 0;
		}
		error = values_transform_length(parse, &parts[0], 0, &op->length[0]);
		if (error != 0)
			return error;
		/* Rejects negative literal lengths (a calc() is clamped to 0 at computed/used time). */
		if (parts[0].count == 1U && op->length[0].number < 0.0f)
			return EINVAL;
		return 0;
	}

	/* Unreachable when every enum value is handled. */
	return EINVAL;
}

/*
 * Tells whether a token span is a syntactically valid single CSS <transform-function>,
 * using the same splitter and argument parser as the transform property.
 *
 * Sets *valid_out to 1 when valid or 0 when syntactically invalid, and returns
 * ENOMEM on allocation failure rather than misreporting it as invalid syntax.
 */
int
css_transform_fn_valid(
	const struct css_token *tokens,
	size_t count,
	int *valid_out)
{
	struct values_part parts[VALUES_TRANSFORM_ARGUMENTS];
	struct css_declared_transform op;
	struct css_parse parse;
	struct wb_arena scratch;
	size_t span;
	size_t found;
	int too_deep;
	int error;

	*valid_out = 0;

	/* Requires a single complete function call token span. */
	if (count < 3U || tokens[0].type != CSS_TOKEN_FUNCTION)
		return 0;
	span = values_function_length(tokens, count);
	if (span != count || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;

	/* Refuses a value that nests too deeply for the recursive math evaluator. */
	too_deep = css_value_nests_too_deeply(tokens, count);
	if (too_deep)
		return 0;

	/* Folds round(), abs() and the like into calc(), as every property value is before it is parsed. */
	wb_arena_init(&scratch, 256U);
	memset(&parse, 0, sizeof(parse));
	parse.arena = &scratch;
	error = values_math_fold(&parse, tokens, count, &tokens, &count);

	/* Splits arguments with the transform property's comma splitter. */
	found = 0U;
	if (error == 0)
		error = values_transform_split(tokens + 1U, count - 2U, parts, &found);

	/* Validates the function name, argument count, and argument values via the transform parser. */
	memset(&op, 0, sizeof(op));
	if (error == 0)
		error = values_transform_function(&parse, &tokens[0], parts, found, &op);
	wb_arena_release(&scratch);

	/* Propagates allocation failure instead of reporting invalid syntax. */
	if (error == ENOMEM)
		return ENOMEM;

	/* Syntax rejection leaves *valid_out zero. */
	if (error != 0)
		return 0;

	/* Succeeded: the tokens form a valid <transform-function>. */
	*valid_out = 1;
	return 0;
}

/*
 * Parses transform into its functions, in order (none is no function); a function with the wrong arguments, an unknown function or
 * more than CSS_TRANSFORMS of them make the declaration invalid.
 */
static int
values_transform(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part parts[VALUES_TRANSFORM_ARGUMENTS];
	struct css_declared_transform *ops;
	struct css_transform_list *list;
	struct css_value set;
	struct css_value value;
	size_t functions;
	size_t index;
	size_t length;
	size_t found;
	size_t used;
	int none;
	int error;

	/* The functions are counted first (none stands alone). */
	functions = 0;
	none = 0;
	index = 0;
	while (index < count) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "none") && functions == 0 && !none) {
			none = 1;
			index++;
			continue;
		}
		if (none || tokens[index].type != CSS_TOKEN_FUNCTION)
			return EINVAL;
		length = values_function_length(tokens + index, count - index);
		if (index + length > count || tokens[index + length - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return EINVAL;
		if (++functions > CSS_TRANSFORMS)
			return EINVAL;
		index += length;
	}
	if (functions == 0 && !none)
		return EINVAL;

	/* The functions, kept in the arena. */
	ops = NULL;
	if (functions > 0) {
		ops = wb_arena_zalloc(parse->arena, functions * sizeof(*ops));
		if (ops == NULL)
			return ENOMEM;
	}
	used = 0;
	index = 0;
	while (index < count && used < functions) {
		if (tokens[index].type != CSS_TOKEN_FUNCTION) {
			index++;
			continue;
		}
		length = values_function_length(tokens + index, count - index);
		error = values_transform_split(tokens + index + 1U, length - 2U, parts, &found);
		if (error != 0)
			return error;
		error = values_transform_function(parse, &tokens[index], parts, found, &ops[used]);
		if (error != 0)
			return error;
		used++;
		index += length;
	}
	list = wb_arena_zalloc(parse->arena, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	list->ops = ops;
	list->count = functions;

	/* Succeeded: whether there is a transform, and the functions. */
	memset(&set, 0, sizeof(set));
	set.kind = CSS_VALUE_NUMBER;
	set.number = functions > 0 ? 1.0f : 0.0f;
	values_add(out, made, CSS_PROP_TRANSFORM_SET, &set);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_TRANSFORMS;
	value.transforms = list;
	values_add(out, made, CSS_PROP_TRANSFORM_LIST, &value);
	return 0;
}

/* Reads an angle (a number with deg, grad, rad or turn) in degrees. */
static int
values_angle(
	const struct css_token *token,
	float *degrees)
{
	/* Only a dimension, whose unit scales it. */
	if (token->type != CSS_TOKEN_DIMENSION)
		return EINVAL;
	if (css_ident_equal(token, "deg")) {
		*degrees = (float)token->number;
		return 0;
	}
	if (css_ident_equal(token, "grad")) {
		*degrees = (float)(token->number * 0.9);
		return 0;
	}
	if (css_ident_equal(token, "rad")) {
		*degrees = (float)(token->number * 57.29577951308232);
		return 0;
	}
	if (css_ident_equal(token, "turn")) {
		*degrees = (float)(token->number * 360.0);
		return 0;
	}
	return EINVAL;
}

/*
 * Reads the angle after oblique in font-style: an angle from -90deg to 90deg, or a calculation of an angle (which the
 * cascade holds in that range).  The keyword is CSS_FONT_STYLE_OBLIQUE_ANGLE, with the angle in degrees.
 */
static int
values_oblique_angle(
	const struct css_token *tokens,
	size_t count,
	int *keyword,
	float *degrees)
{
	int error;

	/* The angle, which the cascade makes upright when it is zero. */
	error = values_oblique_degrees(tokens, count, degrees);
	if (error != 0)
		return error;
	*keyword = CSS_FONT_STYLE_OBLIQUE_ANGLE;
	return 0;
}

/* Reads the angle after oblique in font-style, as values_oblique_angle does, in degrees. */
static int
values_oblique_degrees(
	const struct css_token *tokens,
	size_t count,
	float *degrees)
{
	struct values_fixed fixed;
	int error;

	/* One angle token, which must be in range. */
	if (count == 1U) {
		error = values_angle(&tokens[0], degrees);
		if (error != 0)
			return error;
		if (*degrees < -90.0f || *degrees > 90.0f)
			return EINVAL;
		return 0;
	}

	/* A calculation of an angle, held in range (a bare number is not an angle). */
	error = values_fixed_calc(tokens, count, &fixed);
	if (error != 0)
		return error;
	if (fixed.type != VALUES_FIXED_ANGLE)
		return EINVAL;
	*degrees = (float)fixed.value;
	return 0;
}

/*
 * Reads the angle that may follow oblique in a font shorthand: after any white space, the tokens up to the next white
 * space outside brackets, read as font-style reads them.  Returns 0 with used past the angle and the angle in degrees,
 * or EINVAL when those tokens are not such an angle.
 */
int
css_font_oblique_angle(
	const struct css_token *tokens,
	size_t count,
	size_t *used,
	float *degrees)
{
	size_t first;
	size_t end;
	int error;

	/* The run of tokens that would be the angle. */
	first = values_skip_space(tokens, count, 0);
	if (first >= count)
		return EINVAL;
	end = first + values_split_at(tokens + first, count - first, CSS_TOKEN_WHITESPACE, 0);
	error = values_oblique_degrees(tokens + first, end - first, degrees);
	if (error != 0)
		return error;
	*used = end;
	return 0;
}

/* Tells whether the parts are the lone keyword none. */
static int
values_lone_none(
	const struct values_part *parts,
	size_t found)
{
	return found == 1U && parts[0].count == 1U && parts[0].tokens[0].type == CSS_TOKEN_IDENT &&
	    css_ident_equal(&parts[0].tokens[0], "none");
}

/*
 * Parses translate: none, or one to three lengths or percentages (the
 * third a length).  Those left out are zero.
 */
static int
values_translate(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	struct css_value value[3];
	size_t found;
	size_t index;
	int error;

	/* Each axis starts at zero pixels. */
	memset(value, 0, sizeof(value));
	for (index = 0; index < 3U; index++) {
		value[index].kind = CSS_VALUE_LENGTH;
		value[index].unit = CSS_DUNIT_PX;
	}
	error = values_position_split(tokens, count, parts, &found);
	if (error != 0)
		return error;
	if (found == 0 || found > 3U)
		return EINVAL;

	/* none, or the lengths. */
	if (values_lone_none(parts, found)) {
		value[0].kind = CSS_VALUE_KEYWORD;
	} else {
		for (index = 0; index < found; index++) {
			error = values_position_length(parse, &parts[index], &value[index]);
			if (error != 0)
				return error;
		}

		/* A calculation is a length; a lone number (calc(0)) is not. */
		for (index = 0; index < found; index++) {
			if (parts[index].count > 1U && value[index].unit != CSS_DUNIT_CALC)
				return EINVAL;
		}

		/* The third is a length, with no percentage in it. */
		if (found == 3U && (value[2].unit == CSS_DUNIT_PERCENT ||
		    (value[2].unit == CSS_DUNIT_CALC && values_calc_has_percent(value[2].calc))))
			return EINVAL;
	}
	values_add(out, made, CSS_PROP_TRANSLATE_X, &value[0]);
	values_add(out, made, CSS_PROP_TRANSLATE_Y, &value[1]);
	values_add(out, made, CSS_PROP_TRANSLATE_Z, &value[2]);
	return 0;
}

/*
 * Parses scale: none, or one to three numbers or percentages.  A left out
 * second one is the first, a left out third is one.
 */
static int
values_scale(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	struct values_fixed fixed;
	struct css_value value[3];
	size_t found;
	size_t index;
	int error;

	/* Each factor starts at one. */
	memset(value, 0, sizeof(value));
	for (index = 0; index < 3U; index++) {
		value[index].kind = CSS_VALUE_NUMBER;
		value[index].number = 1.0f;
	}
	error = values_position_split(tokens, count, parts, &found);
	if (error != 0)
		return error;
	if (found == 0 || found > 3U)
		return EINVAL;

	/* none, or the factors. */
	if (values_lone_none(parts, found)) {
		value[0].kind = CSS_VALUE_KEYWORD;
		value[0].number = 0.0f;
	} else {
		for (index = 0; index < found; index++) {
			if (parts[index].count == 1U && parts[index].tokens[0].type == CSS_TOKEN_NUMBER) {
				value[index].number = (float)parts[index].tokens[0].number;
			} else if (parts[index].count == 1U && parts[index].tokens[0].type == CSS_TOKEN_PERCENTAGE) {
				value[index].number = (float)(parts[index].tokens[0].number / 100.0);
			} else if (parts[index].tokens[0].type == CSS_TOKEN_FUNCTION) {
				error = values_fixed_calc(parts[index].tokens, parts[index].count, &fixed);
				if (error != 0)
					return error;
				if (fixed.type == VALUES_FIXED_NUMBER)
					value[index].number = fixed.value;
				else if (fixed.type == VALUES_FIXED_PERCENT)
					value[index].number = fixed.value / 100.0f;
				else
					return EINVAL;
			} else {
				return EINVAL;
			}
		}
		if (found == 1U)
			value[1].number = value[0].number;
	}
	values_add(out, made, CSS_PROP_SCALE_X, &value[0]);
	values_add(out, made, CSS_PROP_SCALE_Y, &value[1]);
	values_add(out, made, CSS_PROP_SCALE_Z, &value[2]);
	return 0;
}

/*
 * Classifies a part of rotate: kind 'i' for a keyword, 'a' for an angle
 * (degrees in number) and 'n' for a number (in number).  A calculation
 * is an angle or a number by what it comes to.
 */
static int
values_rotate_part(
	const struct values_part *part,
	int *kind,
	float *number)
{
	struct values_fixed fixed;
	int error;

	/* A keyword, an angle or a number alone. */
	*number = 0.0f;
	if (part->count == 1U) {
		if (part->tokens[0].type == CSS_TOKEN_IDENT) {
			*kind = 'i';
			return 0;
		}
		if (part->tokens[0].type == CSS_TOKEN_NUMBER) {
			*kind = 'n';
			*number = (float)part->tokens[0].number;
			return 0;
		}
		error = values_angle(&part->tokens[0], number);
		if (error != 0)
			return error;
		*kind = 'a';
		return 0;
	}

	/* A calculation of an angle or of a number. */
	error = values_fixed_calc(part->tokens, part->count, &fixed);
	if (error != 0)
		return error;
	if (fixed.type == VALUES_FIXED_ANGLE)
		*kind = 'a';
	else if (fixed.type == VALUES_FIXED_NUMBER)
		*kind = 'n';
	else
		return EINVAL;
	*number = fixed.value;
	return 0;
}

/*
 * Parses rotate: none, an angle, an axis (x, y or z) and an angle, or three
 * numbers for an axis and an angle, the angle first or last.  Each of the
 * angles and numbers may be a calculation.
 */
static int
values_rotate(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part part[VALUES_POSITION_PARTS];
	struct css_value axis[3];
	struct css_value angle;
	float number[VALUES_POSITION_PARTS];
	int kind[VALUES_POSITION_PARTS];
	size_t parts;
	size_t index;
	size_t first;
	int error;

	/* The parts, each a token or a function with its arguments. */
	error = values_position_split(tokens, count, part, &parts);
	if (error != 0)
		return error;
	for (index = 0; index < parts; index++) {
		error = values_rotate_part(&part[index], &kind[index], &number[index]);
		if (error != 0)
			return error;
	}
	memset(axis, 0, sizeof(axis));
	for (index = 0; index < 3U; index++)
		axis[index].kind = CSS_VALUE_NUMBER;
	axis[2].number = 1.0f;
	memset(&angle, 0, sizeof(angle));
	angle.kind = CSS_VALUE_NUMBER;

	/* none. */
	if (parts == 1U && kind[0] == 'i' && css_ident_equal(&part[0].tokens[0], "none")) {
		angle.kind = CSS_VALUE_KEYWORD;
	} else if (parts == 1U) {
		/* An angle around the z axis. */
		if (kind[0] != 'a')
			return EINVAL;
		angle.number = number[0];
	} else if (parts == 2U) {
		/* An axis and an angle, in either order. */
		first = 0;
		if (kind[0] != 'i')
			first = 1;
		if (kind[first] != 'i' || kind[1U - first] != 'a')
			return EINVAL;
		axis[2].number = 0.0f;
		if (css_ident_equal(&part[first].tokens[0], "x"))
			axis[0].number = 1.0f;
		else if (css_ident_equal(&part[first].tokens[0], "y"))
			axis[1].number = 1.0f;
		else if (css_ident_equal(&part[first].tokens[0], "z"))
			axis[2].number = 1.0f;
		else
			return EINVAL;
		angle.number = number[1U - first];
	} else if (parts == 4U) {
		/* Three numbers and an angle, in either order. */
		first = kind[0] == 'n' ? 0 : 1;
		if (kind[first == 0 ? 3U : 0U] != 'a')
			return EINVAL;
		for (index = 0; index < 3U; index++) {
			if (kind[first + index] != 'n')
				return EINVAL;
			axis[index].number = number[first + index];
		}
		angle.number = number[first == 0 ? 3U : 0U];
	} else {
		return EINVAL;
	}
	values_add(out, made, CSS_PROP_ROTATE_X, &axis[0]);
	values_add(out, made, CSS_PROP_ROTATE_Y, &axis[1]);
	values_add(out, made, CSS_PROP_ROTATE_Z, &axis[2]);
	values_add(out, made, CSS_PROP_ROTATE_ANGLE, &angle);
	return 0;
}

/*
 * Parses offset-rotate: auto or reverse, an angle (which may be a
 * calculation, but not a bare zero), or a keyword and an angle in either
 * order.  The value is a number of degrees, its keyword 0 for the angle
 * alone, 1 for auto and 2 for reverse.
 */
static int
values_offset_rotate(
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	struct values_part part[VALUES_POSITION_PARTS];
	float number[2];
	int kind[2];
	size_t parts;
	size_t index;
	int keyword;
	int angles;

	/* One or two parts, each a keyword or an angle. */
	if (values_position_split(tokens, count, part, &parts) != 0 || parts == 0 || parts > 2U)
		return EINVAL;
	keyword = 0;
	angles = 0;
	value->kind = CSS_VALUE_NUMBER;
	value->number = 0.0f;
	for (index = 0; index < parts; index++) {
		if (values_rotate_part(&part[index], &kind[index], &number[index]) != 0)
			return EINVAL;
		if (kind[index] == 'i' && keyword == 0 && css_ident_equal(&part[index].tokens[0], "auto")) {
			keyword = 1;
		} else if (kind[index] == 'i' && keyword == 0 && css_ident_equal(&part[index].tokens[0], "reverse")) {
			keyword = 2;
		} else if (kind[index] == 'a' && angles == 0) {
			angles = 1;
			value->number = number[index];
		} else {
			return EINVAL;
		}
	}

	/* Succeeded: the keyword and the angle. */
	value->keyword = keyword;
	return 0;
}

/*
 * Parses offset-position (normal allowed) or offset-anchor into the two axes: normal or auto as a keyword (0 and 1) on
 * both, or a position of one to four parts (never three), as object-position takes it.
 */
static int
values_offset_position(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int first_property,
	int normal,
	struct css_declaration *out,
	size_t *made)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	struct css_value x;
	struct css_value y;
	size_t found;
	int error;

	error = values_position_split(tokens, count, parts, &found);
	if (error != 0)
		return error;
	if (found == 0)
		return EINVAL;

	/* A keyword alone stands for both axes. */
	if (found == 1U && parts[0].count == 1U && parts[0].tokens[0].type == CSS_TOKEN_IDENT &&
	    (css_ident_equal(&parts[0].tokens[0], "auto") || (normal && css_ident_equal(&parts[0].tokens[0], "normal")))) {
		memset(&x, 0, sizeof(x));
		x.kind = CSS_VALUE_KEYWORD;
		x.keyword = css_ident_equal(&parts[0].tokens[0], "auto") ? 1 : 0;
		y = x;
	} else {
		error = values_position_parts(parse, parts, found, 0, &x, &y);
		if (error != 0)
			return error;
	}
	values_add(out, made, first_property, &x);
	values_add(out, made, first_property + 1, &y);
	return 0;
}

/* Names the number of a reference box of offset-path (1 border-box ... 6 view-box), 0 for a word that is none (margin-box too). */
static int
values_offset_box(
	const struct css_token *token)
{
	static const char *const names[] = {
		"border-box", "padding-box", "content-box", "fill-box", "stroke-box", "view-box",
	};
	size_t index;

	if (token->type != CSS_TOKEN_IDENT)
		return 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if (css_ident_equal(token, names[index]))
			return (int)index + 1;
	}
	return 0;
}

/* Parses path(): one string of path data (a fill rule is not allowed), kept as written in the parse's arena. */
static int
values_offset_path_data(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_offset_path *path)
{
	const struct css_token *items[2];
	size_t spans[2];
	char *text;
	size_t index;

	if (count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	if (values_shape_items(tokens + 1, count - 2U, items, spans, 2) != 1U || items[0]->type != CSS_TOKEN_STRING)
		return EINVAL;

	/* The data as text: path data is ASCII. */
	text = wb_arena_alloc(parse->arena, items[0]->length + 1U);
	if (text == NULL)
		return ENOMEM;
	for (index = 0; index < items[0]->length; index++) {
		if (items[0]->text[index] == 0 || items[0]->text[index] >= 0x80U)
			return EINVAL;
		text[index] = (char)items[0]->text[index];
	}
	text[index] = '\0';
	if (css_offset_path_data_write(text, 0, NULL) != 0)
		return EINVAL;
	path->kind = CSS_OFFSET_PATH_DATA;
	path->data = text;
	return 0;
}

/* Parses ray(): an angle, a size and contain in any order, then "at" and a position. */
static int
values_offset_ray(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declared_offset_path *path)
{
	static const char *const sizes[] = {
		"closest-side", "closest-corner", "farthest-side", "farthest-corner", "sides",
	};
	const struct css_token *items[12];
	struct values_part places[VALUES_POSITION_PARTS];
	struct values_part part;
	size_t spans[12];
	size_t found;
	size_t index;
	size_t number;
	size_t rest;
	size_t places_found;
	size_t pos_end;
	float degrees;
	int kind;
	int have_angle;
	int have_size;
	int have_contain;
	int have_at;
	int error;

	if (count < 2U || tokens[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return EINVAL;
	found = values_shape_items(tokens + 1, count - 2U, items, spans, 12);
	have_angle = 0;
	have_size = 0;
	have_contain = 0;
	have_at = 0;
	path->kind = CSS_OFFSET_RAY;
	path->size = CSS_RAY_CLOSEST_SIDE;
	for (index = 0; index < found; index++) {
		if (items[index]->type == CSS_TOKEN_IDENT) {
			if (css_ident_equal(items[index], "at")) {
				/* The position takes 1 to 4 position-like components. */
				if (have_at || index + 1U >= found)
					return EINVAL;
				pos_end = index + 1U;
				while (pos_end < found && pos_end - (index + 1U) < 4U &&
				       values_offset_position_like(items[pos_end], spans[pos_end]))
					pos_end++;
				if (pos_end == index + 1U)
					return EINVAL;
				rest = (size_t)((items[pos_end - 1U] + spans[pos_end - 1U]) - items[index + 1U]);
				error = values_position_split(items[index + 1U], rest, places, &places_found);
				if (error != 0)
					return error;
				if (places_found == 0)
					return EINVAL;
				error = values_position_parts(parse, places, places_found, 0, &path->at[0], &path->at[1]);
				if (error != 0)
					return error;
				have_at = 1;
				path->at_given = 1;
				index = pos_end - 1U;
				continue;
			}
			if (css_ident_equal(items[index], "contain")) {
				if (have_contain)
					return EINVAL;
				have_contain = 1;
				path->contain = 1;
				continue;
			}
			for (number = 0; number < sizeof(sizes) / sizeof(sizes[0]); number++) {
				if (css_ident_equal(items[index], sizes[number]))
					break;
			}
			if (number == sizeof(sizes) / sizeof(sizes[0]) || have_size)
				return EINVAL;
			have_size = 1;
			path->size = (int)number;
			continue;
		}

		/* The angle, once. */
		if (have_angle)
			return EINVAL;
		part.tokens = items[index];
		part.count = spans[index];
		if (values_rotate_part(&part, &kind, &degrees) != 0 || kind != 'a')
			return EINVAL;
		have_angle = 1;
		path->angle = degrees;
	}
	if (!have_angle)
		return EINVAL;
	return 0;
}

/*
 * Parses offset-path: none, or a path(), ray(), basic shape or url() with a reference box (either first), or a
 * reference box alone (margin-box is none of them).
 */
static int
values_offset_path(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_value *value)
{
	const struct css_token *items[3];
	size_t spans[3];
	struct css_declared_offset_path *path;
	struct css_declared_shape *shape;
	struct css_value url;
	size_t found;
	size_t index;
	int box;
	int error;

	found = values_shape_items(tokens, count, items, spans, 3);
	if (found == 0 || found > 2U)
		return EINVAL;
	value->kind = CSS_VALUE_KEYWORD;
	value->keyword = 0;
	if (found == 1U && items[0]->type == CSS_TOKEN_IDENT && css_ident_equal(items[0], "none"))
		return 0;

	path = wb_arena_zalloc(parse->arena, sizeof(*path));
	if (path == NULL)
		return ENOMEM;
	for (index = 0; index < found; index++) {
		if (items[index]->type == CSS_TOKEN_IDENT) {
			box = values_offset_box(items[index]);
			if (box == 0 || path->box != 0)
				return EINVAL;
			path->box = box;
			continue;
		}
		if (path->kind != 0)
			return EINVAL;
		if (items[index]->type == CSS_TOKEN_URL ||
		    (items[index]->type == CSS_TOKEN_FUNCTION && css_ident_equal(items[index], "url"))) {
			error = values_url(parse, items[index], spans[index], &url);
			if (error != 0)
				return error;
			if (url.kind != CSS_VALUE_URL)
				return EINVAL;
			path->kind = CSS_OFFSET_URL;
			path->url = url.url;
		} else if (items[index]->type != CSS_TOKEN_FUNCTION) {
			return EINVAL;
		} else if (css_ident_equal(items[index], "path")) {
			error = values_offset_path_data(parse, items[index], spans[index], path);
		} else if (css_ident_equal(items[index], "ray")) {
			error = values_offset_ray(parse, items[index], spans[index], path);
		} else {
			shape = wb_arena_zalloc(parse->arena, sizeof(*shape));
			if (shape == NULL)
				return ENOMEM;
			shape->box = CSS_SHAPE_BORDER_BOX;
			error = values_shape_basic(parse, items[index], spans[index], shape);
			path->kind = CSS_OFFSET_SHAPE;
			path->shape = shape;
		}
		if (error != 0)
			return error;
	}
	if (path->kind == 0) {
		if (path->box == 0)
			return EINVAL;
		path->kind = CSS_OFFSET_BOX;
	}
	value->kind = CSS_VALUE_OFFSET_PATH;
	value->offset_path = path;
	return 0;
}

/* Tells whether a component can be a part of a position: an edge keyword, a length, a percentage or a calculation. */
static int
values_offset_position_like(
	const struct css_token *tokens,
	size_t span)
{
	struct css_value length;

	if (tokens[0].type == CSS_TOKEN_IDENT)
		return css_ident_equal(&tokens[0], "left") || css_ident_equal(&tokens[0], "right") ||
		    css_ident_equal(&tokens[0], "top") || css_ident_equal(&tokens[0], "bottom") ||
		    css_ident_equal(&tokens[0], "center");
	if (tokens[0].type == CSS_TOKEN_FUNCTION)
		return span > 0 && values_position_function(&tokens[0]);
	return values_length(&tokens[0], 0, &length) == 0;
}

/* Tells whether a component can be a part of an offset-path (a shape of one kind or a box; none is another matter). */
static int
values_offset_path_like(
	const struct css_token *tokens)
{
	static const char *const functions[] = {
		"path", "ray", "circle", "ellipse", "inset", "polygon", "rect", "xywh", "shape", "url",
	};
	size_t index;

	if (tokens[0].type == CSS_TOKEN_URL)
		return 1;
	if (tokens[0].type == CSS_TOKEN_IDENT)
		return values_offset_box(&tokens[0]) != 0;
	if (tokens[0].type != CSS_TOKEN_FUNCTION)
		return 0;
	for (index = 0; index < sizeof(functions) / sizeof(functions[0]); index++) {
		if (css_ident_equal(&tokens[0], functions[index]))
			return 1;
	}
	return 0;
}

/* Tells whether a component can be a part of offset-rotate: auto, reverse or an angle. */
static int
values_offset_rotate_like(
	const struct css_token *tokens,
	size_t span)
{
	struct values_fixed fixed;
	float degrees;

	if (tokens[0].type == CSS_TOKEN_IDENT)
		return css_ident_equal(&tokens[0], "auto") || css_ident_equal(&tokens[0], "reverse");
	if (tokens[0].type == CSS_TOKEN_FUNCTION)
		return values_fixed_calc(tokens, span, &fixed) == 0 && fixed.type == VALUES_FIXED_ANGLE;
	return values_angle(&tokens[0], &degrees) == 0;
}

/*
 * Finds where the parts of offset are: the position (normal, auto or one to four components), the path (up to a shape and
 * a box), what follows it (a distance and offset-rotate's components, in either order) and, after a slash, the anchor.
 */
int
css_offset_split(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_offset_ranges *out)
{
	struct values_part parts[VALUES_POSITION_PARTS];
	struct css_value x;
	struct css_value y;
	size_t starts[16];
	size_t lengths[16];
	size_t slash;
	size_t after;
	size_t components;
	size_t index;
	size_t run;
	size_t at;
	size_t taken;
	int shape;
	int box;

	memset(out, 0, sizeof(*out));
	while (count > 0 && tokens[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	slash = values_split_at(tokens, count, CSS_TOKEN_DELIM, '/');
	if (slash < count) {
		after = values_skip_space(tokens, count, slash + 1U);
		if (after >= count)
			return EINVAL;
		out->present[4] = 1;
		out->start[4] = after;
		out->end[4] = count;
	}
	components = values_components(tokens, slash, starts, lengths, 16);
	if (components == 0 || components >= 16U)
		return EINVAL;

	/* The position: normal or auto, or the longest run of components that reads as one. */
	index = 0;
	if (tokens[starts[0]].type == CSS_TOKEN_IDENT &&
	    (css_ident_equal(&tokens[starts[0]], "normal") || css_ident_equal(&tokens[starts[0]], "auto"))) {
		out->present[0] = 1;
		out->start[0] = starts[0];
		out->end[0] = starts[0] + 1U;
		index = 1;
	} else {
		run = 0;
		while (run < VALUES_POSITION_PARTS && run < components &&
		    values_offset_position_like(tokens + starts[run], lengths[run]))
			run++;
		for (; run > 0; run--) {
			for (at = 0; at < run; at++) {
				parts[at].tokens = tokens + starts[at];
				parts[at].count = lengths[at];
			}
			if (values_position_parts(parse, parts, run, 0, &x, &y) == 0)
				break;
		}
		if (run > 0) {
			out->present[0] = 1;
			out->start[0] = starts[0];
			out->end[0] = starts[run - 1U] + lengths[run - 1U];
			index = run;
		}
	}

	/* The path: none alone, or a shape and a box in either order. */
	if (index < components && tokens[starts[index]].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[starts[index]], "none")) {
		out->present[1] = 1;
		out->start[1] = starts[index];
		out->end[1] = starts[index] + 1U;
		index++;
	} else {
		shape = 0;
		box = 0;
		taken = 0;
		while (taken < 2U && index < components && values_offset_path_like(tokens + starts[index])) {
			if (tokens[starts[index]].type == CSS_TOKEN_IDENT) {
				if (box)
					break;
				box = 1;
			} else {
				if (shape)
					break;
				shape = 1;
			}
			if (taken == 0)
				out->start[1] = starts[index];
			out->end[1] = starts[index] + lengths[index];
			taken++;
			index++;
		}
		out->present[1] = taken != 0;
	}

	/* What follows a path: a distance, and offset-rotate's parts, the distance first or last. */
	if (out->present[1]) {
		if (index < components && !values_offset_rotate_like(tokens + starts[index], lengths[index]) &&
		    (tokens[starts[index]].type != CSS_TOKEN_IDENT)) {
			out->present[2] = 1;
			out->start[2] = starts[index];
			out->end[2] = starts[index] + lengths[index];
			index++;
		}
		taken = 0;
		while (taken < 2U && index < components && values_offset_rotate_like(tokens + starts[index], lengths[index])) {
			if (taken == 0)
				out->start[3] = starts[index];
			out->end[3] = starts[index] + lengths[index];
			taken++;
			index++;
		}
		out->present[3] = taken != 0;
		if (!out->present[2] && index < components && tokens[starts[index]].type != CSS_TOKEN_IDENT &&
		    !values_offset_rotate_like(tokens + starts[index], lengths[index])) {
			out->present[2] = 1;
			out->start[2] = starts[index];
			out->end[2] = starts[index] + lengths[index];
			index++;
		}
	}

	/* Something is left over, or there is neither a position nor a path. */
	if (index != components || (!out->present[0] && !out->present[1]))
		return EINVAL;
	return 0;
}

/* Parses offset: a position, a path with a distance and a rotation, and after a slash an anchor, each of them optional. */
static int
values_offset(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_offset_ranges ranges;
	struct css_value value;
	int error;

	error = css_offset_split(parse, tokens, count, &ranges);
	if (error != 0)
		return error;

	/* A part that is not written is its initial value. */
	if (ranges.present[0]) {
		error = values_offset_position(parse, tokens + ranges.start[0], ranges.end[0] - ranges.start[0],
		    CSS_PROP_OFFSET_POSITION_X, 1, out, made);
		if (error != 0)
			return error;
	} else {
		memset(&value, 0, sizeof(value));
		value.kind = CSS_VALUE_KEYWORD;
		values_add(out, made, CSS_PROP_OFFSET_POSITION_X, &value);
		values_add(out, made, CSS_PROP_OFFSET_POSITION_Y, &value);
	}
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	if (ranges.present[1]) {
		error = values_single(parse, CSS_PROP_OFFSET_PATH, tokens + ranges.start[1], ranges.end[1] - ranges.start[1], &value);
		if (error != 0)
			return error;
	}
	values_add(out, made, CSS_PROP_OFFSET_PATH, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_LENGTH;
	value.unit = CSS_DUNIT_PX;
	if (ranges.present[2]) {
		error = values_single(parse, CSS_PROP_OFFSET_DISTANCE, tokens + ranges.start[2], ranges.end[2] - ranges.start[2], &value);
		if (error != 0)
			return error;
	}
	values_add(out, made, CSS_PROP_OFFSET_DISTANCE, &value);
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_NUMBER;
	value.keyword = 1;
	if (ranges.present[3]) {
		memset(&value, 0, sizeof(value));
		error = values_offset_rotate(tokens + ranges.start[3], ranges.end[3] - ranges.start[3], &value);
		if (error != 0)
			return error;
	}
	values_add(out, made, CSS_PROP_OFFSET_ROTATE, &value);
	if (ranges.present[4]) {
		return values_offset_position(parse, tokens + ranges.start[4], ranges.end[4] - ranges.start[4],
		    CSS_PROP_OFFSET_ANCHOR_X, 0, out, made);
	}
	memset(&value, 0, sizeof(value));
	value.kind = CSS_VALUE_KEYWORD;
	value.keyword = 1;
	values_add(out, made, CSS_PROP_OFFSET_ANCHOR_X, &value);
	values_add(out, made, CSS_PROP_OFFSET_ANCHOR_Y, &value);
	return 0;
}

/*
 * Parses aspect-ratio: auto, a ratio (a number, optionally slash another),
 * or both in either order.  The ratio is 0 for none (a zero or infinite
 * ratio counts as none).
 */
static int
values_aspect_ratio(
	const struct css_token *tokens,
	size_t count,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value ratio;
	struct css_value automatic;
	double numerator;
	double denominator;
	size_t index;
	int have_ratio;
	int have_auto;

	memset(&ratio, 0, sizeof(ratio));
	ratio.kind = CSS_VALUE_NUMBER;
	automatic = ratio;
	numerator = 0;
	denominator = 1;
	have_ratio = 0;
	have_auto = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].type == CSS_TOKEN_WHITESPACE)
			continue;
		if (tokens[index].type == CSS_TOKEN_IDENT && css_ident_equal(&tokens[index], "auto")) {
			if (have_auto)
				return EINVAL;
			have_auto = 1;
			continue;
		}
		if (tokens[index].type != CSS_TOKEN_NUMBER || have_ratio || tokens[index].number < 0)
			return EINVAL;
		have_ratio = 1;
		numerator = tokens[index].number;
		for (index++; index < count && tokens[index].type == CSS_TOKEN_WHITESPACE; index++)
			;
		if (index < count && tokens[index].type == CSS_TOKEN_DELIM && tokens[index].delim == '/') {
			for (index++; index < count && tokens[index].type == CSS_TOKEN_WHITESPACE; index++)
				;
			if (index >= count || tokens[index].type != CSS_TOKEN_NUMBER || tokens[index].number < 0)
				return EINVAL;
			denominator = tokens[index].number;
		} else {
			index--;
		}
	}
	if (!have_ratio && !have_auto)
		return EINVAL;
	if (have_ratio && numerator > 0 && denominator > 0)
		ratio.number = (float)(numerator / denominator);
	automatic.number = (have_auto || !have_ratio) ? 1.0f : 0.0f;
	values_add(out, made, CSS_PROP_ASPECT_RATIO, &ratio);
	values_add(out, made, CSS_PROP_ASPECT_AUTO, &automatic);
	return 0;
}

/* Parses one component of transform-origin: left, center or right (top and bottom on the other axis), or a length or calculation. */
static int
values_transform_origin_component(
	struct css_parse *parse,
	const struct values_part *part,
	int *keyword,
	int *axis,
	struct css_value *value)
{
	const struct css_token *token;
	float percent;

	/* A keyword fixes its axis (center fits either). */
	*axis = -1;
	*keyword = 0;
	token = &part->tokens[0];
	if (part->count == 1U && token->type == CSS_TOKEN_IDENT) {
		if (css_ident_equal(token, "left")) {
			percent = 0.0f;
			*axis = 0;
		} else if (css_ident_equal(token, "right")) {
			percent = 100.0f;
			*axis = 0;
		} else if (css_ident_equal(token, "top")) {
			percent = 0.0f;
			*axis = 1;
		} else if (css_ident_equal(token, "bottom")) {
			percent = 100.0f;
			*axis = 1;
		} else if (css_ident_equal(token, "center")) {
			percent = 50.0f;
		} else {
			return EINVAL;
		}
		*keyword = 1;
		value->kind = CSS_VALUE_LENGTH;
		value->unit = CSS_DUNIT_PERCENT;
		value->number = percent;
		return 0;
	}
	return values_position_length(parse, part, value);
}

/* Parses transform-origin: one or two components, and a third, z, a length in depth that is zero when it is not given. */
static int
values_transform_origin(
	struct css_parse *parse,
	const struct css_token *tokens,
	size_t count,
	int first_property,
	struct css_declaration *out,
	size_t *made)
{
	struct css_value first;
	struct css_value second;
	struct css_value depth;
	struct values_part part[VALUES_POSITION_PARTS];
	size_t parts;
	int first_axis;
	int second_axis;
	int first_keyword;
	int second_keyword;
	int error;

	/* The components: single tokens, or calculations with their arguments. */
	error = values_position_split(tokens, count, part, &parts);
	if (error != 0)
		return error;
	if (parts == 0 || parts > 3U)
		return EINVAL;
	memset(&first, 0, sizeof(first));
	error = values_transform_origin_component(parse, &part[0], &first_keyword, &first_axis, &first);
	if (error != 0)
		return error;
	memset(&second, 0, sizeof(second));
	second.kind = CSS_VALUE_LENGTH;
	second.unit = CSS_DUNIT_PERCENT;
	second.number = 50.0f;
	second_axis = -1;
	second_keyword = 1;
	if (parts > 1U) {
		error = values_transform_origin_component(parse, &part[1], &second_keyword, &second_axis, &second);
		if (error != 0)
			return error;
	}

	/* The third is a length, with no percentage in it. */
	memset(&depth, 0, sizeof(depth));
	depth.kind = CSS_VALUE_LENGTH;
	depth.unit = CSS_DUNIT_PX;
	depth.number = 0.0f;
	if (parts == 3U) {
		error = values_position_length(parse, &part[2], &depth);
		if (error != 0)
			return error;
		if ((part[2].count > 1U && depth.unit != CSS_DUNIT_CALC) || depth.unit == CSS_DUNIT_PERCENT ||
		    (depth.unit == CSS_DUNIT_CALC && values_calc_has_percent(depth.calc)))
			return EINVAL;
	}

	/* A vertical keyword first (or a horizontal one second) swaps the two, which must then both be keywords. */
	if (first_axis == 1 || second_axis == 0) {
		if (first_axis == 0 || second_axis == 1 || !first_keyword || !second_keyword)
			return EINVAL;
		values_add(out, made, first_property, &second);
		values_add(out, made, first_property + 1, &first);
		values_add(out, made, first_property + 2, &depth);
		return 0;
	}
	values_add(out, made, first_property, &first);
	values_add(out, made, first_property + 1, &second);
	values_add(out, made, first_property + 2, &depth);
	return 0;
}

/* The texts a computed value of a registered custom property is written with (its tokens point at them). */
static const uint16_t values_computed_px[] = { 'p', 'x' };
static const uint16_t values_computed_deg[] = { 'd', 'e', 'g' };
static const uint16_t values_computed_s[] = { 's' };
static const uint16_t values_computed_dppx[] = { 'd', 'p', 'p', 'x' };
static const uint16_t values_computed_url_fn[] = { 'u', 'r', 'l' };
static const uint16_t values_computed_rgba[] = { 'r', 'g', 'b', 'a' };
static const uint16_t values_computed_calc[] = { 'c', 'a', 'l', 'c' };
static const uint16_t values_computed_currentcolor[] = { 'c', 'u', 'r', 'r', 'e', 'n', 't', 'c', 'o', 'l', 'o', 'r' };

static double values_computed_measure(const struct css_custom_metrics *metrics, int measure);
static double values_computed_root_measure(const struct css_custom_metrics *metrics, int measure);
static double values_computed_query(const struct css_custom_metrics *metrics, int unit);
static int values_computed_sum(const struct css_calc_sum *sum, const struct css_custom_metrics *metrics, double *px, double *percent, int *has_percent);
static int values_computed_pick(const struct css_calc *calc, const struct css_custom_metrics *metrics, double *px);
static int values_computed_resolution(const struct css_token *in, size_t count, struct css_token *out, size_t *out_count);
static int values_computed_url(const struct css_token *in, size_t count, struct css_token *out, size_t out_cap, size_t *out_count);
static int values_computed_transform_arg(const struct css_token *arg, size_t arg_count, int mode, const struct css_custom_metrics *metrics, struct wb_arena *arena, struct css_token *out, size_t out_cap, size_t *out_count);
static int values_computed_transform_fn(const struct css_token *in, size_t count, const struct css_custom_metrics *metrics, struct wb_arena *arena, struct css_token *out, size_t out_cap, size_t *out_count);
static int values_computed_transform(const struct css_token *in, size_t count, int list, const struct css_custom_metrics *metrics, struct wb_arena *arena, struct css_token *out, size_t out_cap, size_t *out_count);
static int values_computed_one(int syntax, const struct css_token *in, size_t count, const struct css_custom_metrics *metrics, struct wb_arena *arena, struct css_token *out, size_t out_cap, size_t *out_count);
static int values_computed_rule_emit(int syntax, const struct css_syntax_component *component, const struct css_token *in, size_t count, const struct css_custom_metrics *metrics, struct wb_arena *calc_arena, struct css_token *out, size_t out_cap, size_t *out_count);

/* Makes a token of a computed value. */
static void
values_computed_token(
	struct css_token *token,
	int type,
	double number,
	const uint16_t *text,
	size_t length)
{
	memset(token, 0, sizeof(*token));
	token->type = type;
	token->number = number;
	token->text = text;
	token->length = length;
}

/* Rounds a number to six significant digits, as many as a computed value keeps (a property keeps its number in single precision). */
static double
values_computed_round(
	double value)
{
	double scale;
	int exponent;

	if (value == 0.0 || !isfinite(value))
		return value == 0.0 ? 0.0 : value;
	exponent = (int)floor(log10(fabs(value)));
	if (exponent > 300 || exponent < -300)
		return value;
	scale = pow(10.0, (double)(5 - exponent));
	return floor(value * scale + 0.5) / scale;
}

/*
 * The CSS pixels of one ch, ex, cap or ic (measure, CSS_FONT_MEASURE_*) for a computed value: that measure of the
 * element's font, or a ratio of the font size when none tells it.
 */
static double
values_computed_measure(
	const struct css_custom_metrics *metrics,
	int measure)
{
	float measured;
	float ratio;

	/* Without an engine there is no font to ask. */
	if (metrics->engine == NULL) {
		switch (measure) {
		case CSS_FONT_MEASURE_CAP:
			ratio = CSS_FONT_CAP_RATIO;
			break;
		case CSS_FONT_MEASURE_IDEOGRAPH:
			ratio = CSS_FONT_IC_RATIO;
			break;
		default:
			ratio = CSS_FONT_EX_RATIO;
			break;
		}
		return metrics->font_size * (double)ratio;
	}

	/* The engine measures at the size in device pixels; the value is in CSS pixels. */
	measured = css_engine_font_measure(metrics->engine, measure, metrics->font_size * metrics->zoom);

	/* Succeeded: the measure without the zoom. */
	return (double)(measured / metrics->zoom);
}

/*
 * The CSS pixels of one rex, rcap, rch or ric (measure, CSS_FONT_MEASURE_*) for a computed value: that measure of the root
 * element's font, or a ratio of its font size when there is no engine to ask.
 */
static double
values_computed_root_measure(
	const struct css_custom_metrics *metrics,
	int measure)
{
	float measured;
	float ratio;

	/* Without an engine there is no font to ask. */
	if (metrics->engine == NULL) {
		switch (measure) {
		case CSS_FONT_MEASURE_CAP:
			ratio = CSS_FONT_CAP_RATIO;
			break;
		case CSS_FONT_MEASURE_IDEOGRAPH:
			ratio = CSS_FONT_IC_RATIO;
			break;
		default:
			ratio = CSS_FONT_EX_RATIO;
			break;
		}
		return metrics->root_font_size * (double)ratio;
	}

	/* The engine measures in CSS pixels already. */
	measured = css_engine_root_measure(metrics->engine, measure);

	/* Succeeded: the measure. */
	return (double)measured;
}

/* The size a container-relative unit (CSS_DUNIT_CQ*) is a hundredth of, asked only for the axes the unit takes. */
static double
values_computed_query(
	const struct css_custom_metrics *metrics,
	int unit)
{
	double width;
	double height;

	switch (unit) {
	case CSS_DUNIT_CQW:
		return (double)metrics->query_size(metrics->query_context, 0);
	case CSS_DUNIT_CQH:
		return (double)metrics->query_size(metrics->query_context, 1);
	case CSS_DUNIT_CQI:
		return (double)metrics->query_size(metrics->query_context, metrics->vertical);
	case CSS_DUNIT_CQB:
		return (double)metrics->query_size(metrics->query_context, !metrics->vertical);
	default:
		break;
	}

	/* cqmin and cqmax take the smaller or the larger of both. */
	width = (double)metrics->query_size(metrics->query_context, 0);
	height = (double)metrics->query_size(metrics->query_context, 1);
	if (unit == CSS_DUNIT_CQMIN)
		return fmin(width, height);
	return fmax(width, height);
}

/* The pixels a length of a unit (CSS_DUNIT_*) stands for; 0 when the unit is not one the value can be computed with. */
static int
values_computed_unit(
	int unit,
	double number,
	const struct css_custom_metrics *metrics,
	double *px)
{
	switch (unit) {
	case CSS_DUNIT_PX:
		*px = number;
		return 1;
	case CSS_DUNIT_PT:
		*px = number * 96.0 / 72.0;
		return 1;
	case CSS_DUNIT_PC:
		*px = number * 16.0;
		return 1;
	case CSS_DUNIT_IN:
		*px = number * 96.0;
		return 1;
	case CSS_DUNIT_CM:
		*px = number * 96.0 / 2.54;
		return 1;
	case CSS_DUNIT_MM:
		*px = number * 96.0 / 25.4;
		return 1;
	case CSS_DUNIT_Q:
		*px = number * 96.0 / 101.6;
		return 1;
	default:
		break;
	}

	/* The relative lengths need what they are measured from. */
	if (metrics == NULL)
		return 0;
	switch (unit) {
	case CSS_DUNIT_EM:
		*px = number * metrics->font_size;
		return 1;
	case CSS_DUNIT_EX:
		*px = number * values_computed_measure(metrics, CSS_FONT_MEASURE_X);
		return 1;
	case CSS_DUNIT_CH:
		*px = number * values_computed_measure(metrics, CSS_FONT_MEASURE_ZERO);
		return 1;
	case CSS_DUNIT_IC:
		*px = number * values_computed_measure(metrics, CSS_FONT_MEASURE_IDEOGRAPH);
		return 1;
	case CSS_DUNIT_REX:
		*px = number * values_computed_root_measure(metrics, CSS_FONT_MEASURE_X);
		return 1;
	case CSS_DUNIT_CAP:
		*px = number * values_computed_measure(metrics, CSS_FONT_MEASURE_CAP);
		return 1;
	case CSS_DUNIT_RCAP:
		*px = number * values_computed_root_measure(metrics, CSS_FONT_MEASURE_CAP);
		return 1;
	case CSS_DUNIT_RCH:
		*px = number * values_computed_root_measure(metrics, CSS_FONT_MEASURE_ZERO);
		return 1;
	case CSS_DUNIT_RIC:
		*px = number * values_computed_root_measure(metrics, CSS_FONT_MEASURE_IDEOGRAPH);
		return 1;
	case CSS_DUNIT_REM:
		*px = number * metrics->root_font_size;
		return 1;
	case CSS_DUNIT_LH:
		*px = number * metrics->line_height;
		return 1;
	case CSS_DUNIT_RLH:
		*px = number * metrics->root_line_height;
		return 1;
	case CSS_DUNIT_VW:
		*px = number * metrics->viewport_width / 100.0;
		return 1;
	case CSS_DUNIT_VH:
		*px = number * metrics->viewport_height / 100.0;
		return 1;
	case CSS_DUNIT_VI:
		*px = number * (metrics->vertical ? metrics->viewport_height : metrics->viewport_width) / 100.0;
		return 1;
	case CSS_DUNIT_VB:
		*px = number * (metrics->vertical ? metrics->viewport_width : metrics->viewport_height) / 100.0;
		return 1;
	case CSS_DUNIT_VMIN:
		*px = number * fmin(metrics->viewport_width, metrics->viewport_height) / 100.0;
		return 1;
	case CSS_DUNIT_VMAX:
		*px = number * fmax(metrics->viewport_width, metrics->viewport_height) / 100.0;
		return 1;
	case CSS_DUNIT_CQW:
	case CSS_DUNIT_CQH:
	case CSS_DUNIT_CQI:
	case CSS_DUNIT_CQB:
	case CSS_DUNIT_CQMIN:
	case CSS_DUNIT_CQMAX:
		if (metrics->query_size == NULL)
			return 0;
		*px = number * values_computed_query(metrics, unit) / 100.0;
		return 1;
	default:
		return 0;
	}
}

/*
 * The pixels and the percentage of one sum of a calculation of lengths (*has_percent: it has a percentage, even of zero); 0 when it
 * holds a length the value cannot be computed with (a relative one without the metrics, a container's without its size).
 */
static int
values_computed_sum(
	const struct css_calc_sum *sum,
	const struct css_custom_metrics *metrics,
	double *px,
	double *percent,
	int *has_percent)
{
	double nested;
	double small;
	double large;
	int queried;

	queried = sum->cqw != 0.0f || sum->cqh != 0.0f || sum->cqi != 0.0f || sum->cqb != 0.0f ||
	    sum->cqmin != 0.0f || sum->cqmax != 0.0f;
	if (queried && (metrics == NULL || metrics->query_size == NULL))
		return 0;
	*px = sum->px;

	/* Each container's unit asks its size only when the sum has it. */
	if (sum->cqw != 0.0f)
		*px += (double)sum->cqw * values_computed_query(metrics, CSS_DUNIT_CQW) / 100.0;
	if (sum->cqh != 0.0f)
		*px += (double)sum->cqh * values_computed_query(metrics, CSS_DUNIT_CQH) / 100.0;
	if (sum->cqi != 0.0f)
		*px += (double)sum->cqi * values_computed_query(metrics, CSS_DUNIT_CQI) / 100.0;
	if (sum->cqb != 0.0f)
		*px += (double)sum->cqb * values_computed_query(metrics, CSS_DUNIT_CQB) / 100.0;
	if (sum->cqmin != 0.0f)
		*px += (double)sum->cqmin * values_computed_query(metrics, CSS_DUNIT_CQMIN) / 100.0;
	if (sum->cqmax != 0.0f)
		*px += (double)sum->cqmax * values_computed_query(metrics, CSS_DUNIT_CQMAX) / 100.0;
	if (sum->em != 0.0f || sum->ex != 0.0f || sum->ch != 0.0f || sum->cap != 0.0f || sum->ic != 0.0f || sum->rem != 0.0f ||
	    sum->rex != 0.0f || sum->rcap != 0.0f || sum->rch != 0.0f || sum->ric != 0.0f ||
	    sum->vw != 0.0f || sum->vh != 0.0f || sum->vi != 0.0f ||
	    sum->vb != 0.0f || sum->vmin != 0.0f || sum->vmax != 0.0f) {
		if (metrics == NULL)
			return 0;
		small = fmin(metrics->viewport_width, metrics->viewport_height);
		large = fmax(metrics->viewport_width, metrics->viewport_height);
		*px += (double)sum->em * metrics->font_size +
		    (double)sum->rem * metrics->root_font_size +
		    (double)sum->vw * metrics->viewport_width / 100.0 + (double)sum->vh * metrics->viewport_height / 100.0 +
		    (double)sum->vi * (metrics->vertical ? metrics->viewport_height : metrics->viewport_width) / 100.0 +
		    (double)sum->vb * (metrics->vertical ? metrics->viewport_width : metrics->viewport_height) / 100.0 +
		    (double)sum->vmin * small / 100.0 + (double)sum->vmax * large / 100.0;

		/* Only a sum that has a ch, ex, cap or ic asks the font: a page without one keeps no measures. */
		if (sum->ch != 0.0f)
			*px += (double)sum->ch * values_computed_measure(metrics, CSS_FONT_MEASURE_ZERO);
		if (sum->ex != 0.0f)
			*px += (double)sum->ex * values_computed_measure(metrics, CSS_FONT_MEASURE_X);
		if (sum->cap != 0.0f)
			*px += (double)sum->cap * values_computed_measure(metrics, CSS_FONT_MEASURE_CAP);
		if (sum->ic != 0.0f)
			*px += (double)sum->ic * values_computed_measure(metrics, CSS_FONT_MEASURE_IDEOGRAPH);

		/* The same units of the root's font. */
		if (sum->rch != 0.0f)
			*px += (double)sum->rch * values_computed_root_measure(metrics, CSS_FONT_MEASURE_ZERO);
		if (sum->rex != 0.0f)
			*px += (double)sum->rex * values_computed_root_measure(metrics, CSS_FONT_MEASURE_X);
		if (sum->rcap != 0.0f)
			*px += (double)sum->rcap * values_computed_root_measure(metrics, CSS_FONT_MEASURE_CAP);
		if (sum->ric != 0.0f)
			*px += (double)sum->ric * values_computed_root_measure(metrics, CSS_FONT_MEASURE_IDEOGRAPH);
	}
	*percent = sum->percent;
	*has_percent = sum->has_percent || sum->percent != 0.0f;
	if (sum->nested != NULL) {
		if (!values_computed_pick(sum->nested, metrics, &nested))
			return 0;
		*px += nested * sum->nested_factor;
	}
	return 1;
}

/* The pixels a min(), max() or clamp() of lengths picks (a sum of functions adds them); 0 when one of them holds a percentage or cannot be computed. */
static int
values_computed_pick(
	const struct css_calc *calc,
	const struct css_custom_metrics *metrics,
	double *px)
{
	double values[CSS_CALC_ARGUMENTS];
	double percent;
	double result;
	size_t index;
	int has_percent;

	if (calc->count == 0 || calc->count > CSS_CALC_ARGUMENTS)
		return 0;
	for (index = 0; index < calc->count; index++) {
		if (!values_computed_sum(&calc->sums[index], metrics, &values[index], &percent, &has_percent) || has_percent)
			return 0;
	}
	result = values[0];
	if (calc->operation == CSS_CALC_SUM) {
		/* A sum of several arguments (functions a sum holds together) adds them. */
		for (index = 1; index < calc->count; index++)
			result += values[index];
	} else if (calc->operation == CSS_CALC_MIN) {
		for (index = 1; index < calc->count; index++)
			result = fmin(result, values[index]);
	} else if (calc->operation == CSS_CALC_MAX) {
		for (index = 1; index < calc->count; index++)
			result = fmax(result, values[index]);
	} else if (calc->operation == CSS_CALC_CLAMP) {
		if (calc->count != 3U)
			return 0;
		result = fmax(values[0], fmin(values[1], values[2]));
	} else if (calc->operation == CSS_CALC_ROUND) {
		if (calc->count != 2U)
			return 0;
		result = css_math_round(calc->round_strategy, values[0], values[1]);
	} else if (calc->operation == CSS_CALC_MOD || calc->operation == CSS_CALC_REM) {
		if (calc->count != 2U)
			return 0;
		result = css_math_modulo(calc->operation == CSS_CALC_MOD, values[0], values[1]);
	} else if (calc->operation == CSS_CALC_HYPOT) {
		result = fabs(values[0]);
		for (index = 1; index < calc->count; index++)
			result = hypot(result, values[index]);
	}
	*px = result;
	return 1;
}

/* The operation (CSS_CALC_*) of a math function's name token, or -1 for another token. */
static int
values_computed_operation(
	const struct css_token *token)
{
	return values_calc_operation(token);
}

/* The computed value of a color: currentcolor, or rgb() (rgba() with an alpha that is not 1). */
static int
values_computed_color(
	const struct css_token *in,
	size_t count,
	struct css_token *out,
	size_t *out_count)
{
	uint32_t color;
	size_t made;

	if ((count == 1U && in[0].type == CSS_TOKEN_IDENT && css_ident_equal(&in[0], "currentcolor")) ||
	    (css_parse_color(in, count, &color) == 0 && color == CSS_CURRENT_COLOR)) {
		values_computed_token(&out[0], CSS_TOKEN_IDENT, 0.0, values_computed_currentcolor,
		    sizeof(values_computed_currentcolor) / sizeof(values_computed_currentcolor[0]));
		*out_count = 1;
		return 1;
	}
	if (css_parse_color(in, count, &color) != 0)
		return 0;
	made = 0;
	values_computed_token(&out[made++], CSS_TOKEN_FUNCTION, 0.0, values_computed_rgba, (color >> 24) == 0xffU ? 3U : 4U);
	values_computed_token(&out[made++], CSS_TOKEN_NUMBER, (double)((color >> 16) & 0xffU), NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_NUMBER, (double)((color >> 8) & 0xffU), NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
	values_computed_token(&out[made++], CSS_TOKEN_NUMBER, (double)(color & 0xffU), NULL, 0);
	if ((color >> 24) != 0xffU) {
		values_computed_token(&out[made++], CSS_TOKEN_COMMA, 0.0, NULL, 0);
		values_computed_token(&out[made++], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
		values_computed_token(&out[made++], CSS_TOKEN_NUMBER, floor((double)(color >> 24) / 255.0 * 1000.0 + 0.5) / 1000.0, NULL, 0);
	}
	values_computed_token(&out[made++], CSS_TOKEN_CLOSE_PAREN, 0.0, NULL, 0);
	*out_count = made;
	return 1;
}

/* The computed value of a number, an integer, a percentage, an angle (in degrees) or a time (in seconds). */
static int
values_computed_fixed(
	int syntax,
	const struct css_token *in,
	size_t count,
	struct css_token *out,
	size_t *out_count)
{
	struct values_fixed fixed;
	float number;
	int type;
	int integer;

	/* One token, or one math function of the type. */
	integer = 0;
	if (count == 1U) {
		if (in[0].type == CSS_TOKEN_NUMBER) {
			fixed.type = VALUES_FIXED_NUMBER;
			fixed.value = (float)in[0].number;
			integer = in[0].integer;
		} else if (in[0].type == CSS_TOKEN_PERCENTAGE) {
			fixed.type = VALUES_FIXED_PERCENT;
			fixed.value = (float)in[0].number;
		} else if (values_time_token(&in[0], &number)) {
			fixed.type = VALUES_FIXED_TIME;
			fixed.value = number;
		} else if (values_angle(&in[0], &number) == 0) {
			fixed.type = VALUES_FIXED_ANGLE;
			fixed.value = number;
		} else {
			return 0;
		}
	} else if (!css_is_math_function(&in[0]) || values_function_length(in, count) != count ||
	    values_fixed_calc(in, count, &fixed) != 0) {
		return 0;
	}

	/* The type the syntax takes, in its canonical unit. */
	switch (syntax) {
	case CSS_SYNTAX_NUMBER:
	case CSS_SYNTAX_INTEGER:
		type = VALUES_FIXED_NUMBER;
		break;
	case CSS_SYNTAX_PERCENTAGE:
		type = VALUES_FIXED_PERCENT;
		break;
	case CSS_SYNTAX_ANGLE:
		type = VALUES_FIXED_ANGLE;
		break;
	default:
		type = VALUES_FIXED_TIME;
		break;
	}
	if (fixed.type != type)
		return 0;
	if (syntax == CSS_SYNTAX_INTEGER) {
		/* One number is taken as it is written, and a calculation at its double precision, so that a large integer is not rounded. */
		values_computed_token(&out[0], CSS_TOKEN_NUMBER, count == 1U ? floor(in[0].number + 0.5) : floor(fixed.value + 0.5), NULL, 0);
		out[0].integer = 1;
	} else if (syntax == CSS_SYNTAX_NUMBER) {
		/* An integer written as one is kept as it is; another number is rounded to six significant digits. */
		values_computed_token(&out[0], CSS_TOKEN_NUMBER,
		    count == 1U ? (integer ? in[0].number : values_computed_round(in[0].number)) : values_computed_round(fixed.value), NULL, 0);
		out[0].integer = integer;
	} else if (syntax == CSS_SYNTAX_PERCENTAGE) {
		values_computed_token(&out[0], CSS_TOKEN_PERCENTAGE, count == 1U ? values_computed_round(in[0].number) : values_computed_round(fixed.value), NULL, 0);
	} else if (syntax == CSS_SYNTAX_ANGLE) {
		values_computed_token(&out[0], CSS_TOKEN_DIMENSION, values_computed_round(fixed.value), values_computed_deg, 3U);
	} else {
		values_computed_token(&out[0], CSS_TOKEN_DIMENSION, values_computed_round(fixed.value), values_computed_s, 1U);
	}
	*out_count = 1;
	return 1;
}

/* The computed value of a length, or of a length-percentage (a percentage, or calc() of a percentage and pixels). */
static int
values_computed_length(
	int syntax,
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t *out_count)
{
	struct css_calc calc;
	double px;
	double percent;
	int has_percent;
	int operation;
	int unit;

	/* One token: a dimension, a zero or a percentage. */
	px = 0.0;
	percent = 0.0;
	has_percent = 0;
	if (count == 1U) {
		if (in[0].type == CSS_TOKEN_NUMBER && in[0].number == 0.0) {
			px = 0.0;
		} else if (in[0].type == CSS_TOKEN_PERCENTAGE && syntax == CSS_SYNTAX_LENGTH_PERCENTAGE) {
			percent = in[0].number;
			has_percent = 1;
		} else if (!values_unit(&in[0], &unit) || !values_computed_unit(unit, in[0].number, metrics, &px)) {
			return 0;
		}
	} else {
		/* One math function, whose sums are added up (a min(), max() or clamp() of percentages is not). */
		operation = values_computed_operation(&in[0]);
		if (operation < 0 || values_function_length(in, count) != count || in[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
			return 0;
		memset(&calc, 0, sizeof(calc));
		if (values_calc_arguments(arena, in + 1, count - 2U, operation, &calc) != 0)
			return 0;
		if (calc.count == 0) {
			if (calc.sums[0].px != 0.0f)
				return 0;
		} else if (operation == CSS_CALC_SUM || ((operation == CSS_CALC_MIN || operation == CSS_CALC_MAX) && calc.count == 1U)) {
			if (!values_computed_sum(&calc.sums[0], metrics, &px, &percent, &has_percent))
				return 0;
		} else if (!values_computed_pick(&calc, metrics, &px)) {
			return 0;
		}
	}

	/* Pixels alone, a percentage alone, or calc() of the two. */
	px = values_computed_round(px);
	percent = values_computed_round(percent);
	if (has_percent && syntax != CSS_SYNTAX_LENGTH_PERCENTAGE)
		return 0;
	if (!has_percent) {
		values_computed_token(&out[0], CSS_TOKEN_DIMENSION, px, values_computed_px, 2U);
		*out_count = 1;
		return 1;
	}
	if (px == 0.0) {
		values_computed_token(&out[0], CSS_TOKEN_PERCENTAGE, percent, NULL, 0);
		*out_count = 1;
		return 1;
	}
	values_computed_token(&out[0], CSS_TOKEN_FUNCTION, 0.0, values_computed_calc, 4U);
	values_computed_token(&out[1], CSS_TOKEN_PERCENTAGE, percent, NULL, 0);
	values_computed_token(&out[2], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
	values_computed_token(&out[3], CSS_TOKEN_DELIM, 0.0, NULL, 0);
	out[3].delim = px < 0.0 ? '-' : '+';
	values_computed_token(&out[4], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0);
	values_computed_token(&out[5], CSS_TOKEN_DIMENSION, fabs(px), values_computed_px, 2U);
	values_computed_token(&out[6], CSS_TOKEN_CLOSE_PAREN, 0.0, NULL, 0);
	*out_count = 7;
	return 1;
}

/* Computes the canonical dppx value of a <resolution> token or math function. */
static int
values_computed_resolution(
	const struct css_token *in,
	size_t count,
	struct css_token *out,
	size_t *out_count)
{
	struct values_fixed fixed;
	double dppx;
	size_t span;
	int matched;
	int error;

	/* Handles a single non-negative resolution dimension or a math function evaluating to a resolution. */
	if (count == 1U) {
		if (in[0].type != CSS_TOKEN_DIMENSION || in[0].number < 0.0)
			return 0;
		matched = values_resolution_token(&in[0], &dppx);
		if (!matched)
			return 0;
	} else {
		matched = css_is_math_function(&in[0]);
		if (!matched)
			return 0;
		span = values_function_length(in, count);
		if (span != count)
			return 0;
		error = values_fixed_calc(in, count, &fixed);
		if (error != 0 || fixed.type != VALUES_FIXED_RESOLUTION)
			return 0;
		dppx = fixed.value;
		if (dppx < 0.0)
			dppx = 0.0;
	}

	/* Emits the computed resolution in canonical dppx units. */
	values_computed_token(&out[0], CSS_TOKEN_DIMENSION, values_computed_round(dppx), values_computed_dppx, 4U);
	*out_count = 1U;
	return 1;
}

/* Normalizes a <url> token sequence into url("..."); writes into out when non-NULL and always sets *out_count. */
static int
values_computed_url(
	const struct css_token *in,
	size_t count,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	const uint16_t *text;
	size_t length;
	size_t index;
	size_t span;
	int from_attr;
	int is_url_fn;

	is_url_fn = 0;
	span = 0U;
	from_attr = 0;
	if (in[0].type == CSS_TOKEN_FUNCTION) {
		is_url_fn = css_ident_equal(&in[0], "url");
		if (is_url_fn)
			span = values_function_length(in, count);
	}
	if (count == 1U && in[0].type == CSS_TOKEN_URL) {
		text = in[0].text;
		length = in[0].length;
		from_attr = in[0].from_attr != 0;
	} else if (is_url_fn && span == count) {
		index = 1U;
		while (index < count && in[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index >= count || in[index].type != CSS_TOKEN_STRING)
			return 0;
		text = in[index].text;
		length = in[index].length;
		from_attr = in[0].from_attr != 0 || in[index].from_attr != 0;
		index++;
		while (index < count && in[index].type == CSS_TOKEN_WHITESPACE)
			index++;
		if (index + 1U != count || in[index].type != CSS_TOKEN_CLOSE_PAREN)
			return 0;
	} else {
		return 0;
	}
	if (out != NULL) {
		if (out_cap < 3U)
			return 0;
		values_computed_token(&out[0], CSS_TOKEN_FUNCTION, 0.0, values_computed_url_fn, 3U);
		values_computed_token(&out[1], CSS_TOKEN_STRING, 0.0, text, length);
		values_computed_token(&out[2], CSS_TOKEN_CLOSE_PAREN, 0.0, NULL, 0U);
		out[0].from_attr = from_attr;
		out[1].from_attr = from_attr;
		out[2].from_attr = from_attr;
	}
	*out_count = 3U;
	return 1;
}

/* Computes one argument of a transform function using enum values_transform_arg_kind; out may be NULL to measure length. */
static int
values_computed_transform_arg(
	const struct css_token *arg,
	size_t arg_count,
	int mode,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	struct css_token temp[CSS_CUSTOM_COMPUTED_TOKENS];
	size_t made;
	int computed;
	int is_none;

	while (arg_count > 0U && arg[0].type == CSS_TOKEN_WHITESPACE) {
		arg++;
		arg_count--;
	}
	while (arg_count > 0U && arg[arg_count - 1U].type == CSS_TOKEN_WHITESPACE)
		arg_count--;
	if (arg_count == 0U)
		return 0;

	/* perspective() accepts the keyword none or a non-negative length (clamping negative calc() to 0px). */
	is_none = 0;
	if (mode == VALUES_TARG_PERSPECTIVE && arg_count == 1U && arg[0].type == CSS_TOKEN_IDENT)
		is_none = css_ident_equal(&arg[0], "none");
	if (is_none) {
		if (out != NULL) {
			if (out_cap < 1U)
				return 0;
			out[0] = arg[0];
		}
		*out_count = 1U;
		return 1;
	}
	if (mode == VALUES_TARG_PERSPECTIVE && arg_count == 1U && arg[0].type == CSS_TOKEN_DIMENSION && arg[0].number < 0.0)
		return 0;

	/* Computes the argument according to its shared table kind. */
	made = 0U;
	computed = 0;
	if (mode == VALUES_TARG_LENGTH || mode == VALUES_TARG_PERSPECTIVE) {
		computed = values_computed_length(CSS_SYNTAX_LENGTH, arg, arg_count, metrics, arena, temp, &made);
		if (computed && mode == VALUES_TARG_PERSPECTIVE && made == 1U &&
		    temp[0].type == CSS_TOKEN_DIMENSION && temp[0].number < 0.0)
			temp[0].number = 0.0;
	} else if (mode == VALUES_TARG_LENGTH_PERCENT) {
		computed = values_computed_length(CSS_SYNTAX_LENGTH_PERCENTAGE, arg, arg_count, metrics, arena, temp, &made);
	} else if (mode == VALUES_TARG_ANGLE) {
		if (arg_count == 1U && arg[0].type == CSS_TOKEN_NUMBER && arg[0].number == 0.0) {
			values_computed_token(&temp[0], CSS_TOKEN_DIMENSION, 0.0, values_computed_deg, 3U);
			made = 1U;
			computed = 1;
		} else {
			computed = values_computed_fixed(CSS_SYNTAX_ANGLE, arg, arg_count, temp, &made);
		}
	} else if (mode == VALUES_TARG_NUMBER) {
		computed = values_computed_fixed(CSS_SYNTAX_NUMBER, arg, arg_count, temp, &made);
	} else if (mode == VALUES_TARG_NUMBER_PERCENT) {
		computed = values_computed_fixed(CSS_SYNTAX_NUMBER, arg, arg_count, temp, &made);
		if (!computed) {
			computed = values_computed_fixed(CSS_SYNTAX_PERCENTAGE, arg, arg_count, temp, &made);
			if (computed && made == 1U) {
				values_computed_token(&temp[0], CSS_TOKEN_NUMBER, values_computed_round(temp[0].number / 100.0), NULL, 0U);
			}
		}
	}
	if (!computed || made == 0U)
		return 0;
	if (out != NULL) {
		if (made > out_cap)
			return 0;
		memcpy(out, temp, made * sizeof(*out));
	}

	/* Succeeded: reports the token count for this argument. */
	*out_count = made;
	return 1;
}

/* Computes one <transform-function> token span using the shared transform specification table; out may be NULL to measure length. */
static int
values_computed_transform_fn(
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	struct values_part parts[VALUES_TRANSFORM_ARGUMENTS];
	const struct values_transform_spec *spec;
	struct css_token *dest;
	struct css_parse parse;
	size_t arg_count;
	size_t index;
	size_t made;
	size_t piece;
	size_t span;
	size_t remain;
	int mode;
	int too_deep;
	int split_error;
	int fold_error;
	int arg_ok;

	if (count < 3U || in[0].type != CSS_TOKEN_FUNCTION || in[count - 1U].type != CSS_TOKEN_CLOSE_PAREN)
		return 0;
	span = values_function_length(in, count);
	if (span != count)
		return 0;

	/* Looks up the function and splits its comma-separated arguments with the transform property's rules. */
	spec = values_transform_spec_find(&in[0]);
	if (spec == NULL)
		return 0;

	/* Folds round(), abs() and the like into calc(), as the check of the value's syntax did. */
	too_deep = css_value_nests_too_deeply(in, count);
	if (too_deep)
		return 0;
	memset(&parse, 0, sizeof(parse));
	parse.arena = arena;
	fold_error = values_math_fold(&parse, in, count, &in, &count);
	if (fold_error != 0)
		return 0;
	arg_count = 0U;
	split_error = values_transform_split(in + 1U, count - 2U, parts, &arg_count);
	if (split_error != 0)
		return 0;
	if (arg_count < (size_t)spec->min_args || arg_count > (size_t)spec->max_args)
		return 0;

	/* Emits or counts the function token, computed arguments, separators, and closing parenthesis. */
	made = 0U;
	if (out != NULL) {
		if (out_cap < 2U)
			return 0;
		out[made] = in[0];
	}
	made++;
	for (index = 0U; index < arg_count; index++) {
		if (index > 0U) {
			if (out != NULL) {
				if (made + 2U >= out_cap)
					return 0;
				values_computed_token(&out[made], CSS_TOKEN_COMMA, 0.0, NULL, 0U);
				values_computed_token(&out[made + 1U], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0U);
			}
			made += 2U;
		}
		mode = values_transform_arg_kind_at(spec, index, arg_count);
		dest = out != NULL ? out + made : NULL;
		remain = out != NULL && out_cap > made + 1U ? out_cap - made - 1U : 0U;
		piece = 0U;
		arg_ok = values_computed_transform_arg(parts[index].tokens, parts[index].count, mode, metrics, arena, dest, remain, &piece);
		if (!arg_ok)
			return 0;
		made += piece;
	}
	if (out != NULL) {
		if (made >= out_cap)
			return 0;
		values_computed_token(&out[made], CSS_TOKEN_CLOSE_PAREN, 0.0, NULL, 0U);
	}
	made++;

	/* Succeeded: reports the computed transform function token count. */
	*out_count = made;
	return 1;
}

/* Computes a <transform-function> (list == 0) or <transform-list> (list != 0); out may be NULL to measure length. */
static int
values_computed_transform(
	const struct css_token *in,
	size_t count,
	int list,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	struct css_token *dest;
	size_t index;
	size_t span;
	size_t made;
	size_t piece;
	size_t functions;
	size_t remain;
	int fn_ok;

	index = 0U;
	made = 0U;
	functions = 0U;
	while (index < count) {
		if (in[index].type == CSS_TOKEN_WHITESPACE) {
			index++;
			continue;
		}
		if (in[index].type != CSS_TOKEN_FUNCTION)
			return 0;
		if (!list && functions > 0U)
			return 0;
		span = values_function_length(in + index, count - index);
		if (span == 0U || index + span > count)
			return 0;
		if (functions > 0U) {
			if (out != NULL) {
				if (made >= out_cap)
					return 0;
				values_computed_token(&out[made], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0U);
			}
			made++;
		}
		dest = out != NULL ? out + made : NULL;
		remain = out != NULL && out_cap > made ? out_cap - made : 0U;
		piece = 0U;
		fn_ok = values_computed_transform_fn(in + index, span, metrics, arena, dest, remain, &piece);
		if (!fn_ok)
			return 0;
		made += piece;
		functions++;
		index += span;
	}
	if (functions == 0U)
		return 0;

	/* Succeeded: reports the computed transform list token count. */
	*out_count = made;
	return 1;
}

/* Computes one single-component value of a registered custom property syntax kind; out may be NULL to measure length. */
static int
values_computed_one(
	int syntax,
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	struct css_token temp[CSS_CUSTOM_COMPUTED_TOKENS];
	size_t made;
	int ok;

	*out_count = 0U;
	while (count > 0U && in[0].type == CSS_TOKEN_WHITESPACE) {
		in++;
		count--;
	}
	while (count > 0U && in[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0U)
		return 0;

	/* Each syntax kind computes its single item into out (or measures its length when out is NULL). */
	made = 0U;
	ok = 0;
	switch (syntax) {
	case CSS_SYNTAX_COLOR:
		ok = values_computed_color(in, count, temp, &made);
		break;
	case CSS_SYNTAX_NUMBER:
	case CSS_SYNTAX_INTEGER:
	case CSS_SYNTAX_PERCENTAGE:
	case CSS_SYNTAX_ANGLE:
	case CSS_SYNTAX_TIME:
		ok = values_computed_fixed(syntax, in, count, temp, &made);
		break;
	case CSS_SYNTAX_LENGTH:
	case CSS_SYNTAX_LENGTH_PERCENTAGE:
		ok = values_computed_length(syntax, in, count, metrics, arena, temp, &made);
		break;
	case CSS_SYNTAX_RESOLUTION:
		ok = values_computed_resolution(in, count, temp, &made);
		break;
	case CSS_SYNTAX_URL:
		ok = values_computed_url(in, count, out, out_cap, out_count);
		return ok;
	case CSS_SYNTAX_IMAGE:
		ok = values_computed_url(in, count, out, out_cap, out_count);
		if (ok)
			return 1;
		if (out != NULL) {
			if (count > out_cap)
				return 0;
			memcpy(out, in, count * sizeof(*out));
		}
		*out_count = count;
		return 1;
	case CSS_SYNTAX_TRANSFORM_FUNCTION:
		ok = values_computed_transform(in, count, 0, metrics, arena, out, out_cap, out_count);
		return ok;
	case CSS_SYNTAX_TRANSFORM_LIST:
		ok = values_computed_transform(in, count, 1, metrics, arena, out, out_cap, out_count);
		return ok;
	case CSS_SYNTAX_STRING:
	case CSS_SYNTAX_CUSTOM_IDENT:
	case CSS_SYNTAX_LITERAL:
		if (count != 1U)
			return 0;
		if (out != NULL) {
			if (out_cap < 1U)
				return 0;
			out[0] = in[0];
		}
		*out_count = 1U;
		return 1;
	default:
		return 0;
	}
	if (!ok || made == 0U)
		return 0;
	if (out != NULL) {
		if (made > out_cap)
			return 0;
		memcpy(out, temp, made * sizeof(*out));
	}

	/* Succeeded: reports the computed single-component token count. */
	*out_count = made;
	return 1;
}

/*
 * Makes the computed value of a registered custom property's single-component value (whitespace around it allowed) of a syntax
 * (CSS_SYNTAX_*) into out (at most CSS_CUSTOM_COMPUTED_TOKENS tokens; each token's text points into static storage or into in):
 * a color as rgb() or rgba() (or currentcolor), a number, a percentage, an angle in degrees or a time in seconds with its math
 * function worked out, an integer rounded, a resolution in dppx, a url() normalized, and a length in pixels (a percentage of a
 * length-percentage kept, beside the pixels in calc()).  The lengths relative to the element are measured with the metrics
 * (NULL: those are not computed).  The arena takes what a math function needs while it is read.  Returns 1 when it made the value,
 * 0 when the value is to be kept as it is: a syntax whose values are kept as written, or a value it cannot compute.
 */
int
css_custom_computed(
	int syntax,
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token *out,
	size_t *out_count)
{
	int ok;

	/* Computes one component into the caller's fixed buffer. */
	ok = values_computed_one(syntax, in, count, metrics, arena, out, CSS_CUSTOM_COMPUTED_TOKENS, out_count);
	return ok;
}

/* Measures (out == NULL) or emits (out != NULL) the computed tokens for one matched syntax component or bare kind. */
static int
values_computed_rule_emit(
	int syntax,
	const struct css_syntax_component *component,
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *calc_arena,
	struct css_token *out,
	size_t out_cap,
	size_t *out_count)
{
	struct css_token *dest;
	size_t index;
	size_t start;
	size_t end;
	size_t span;
	size_t made;
	size_t piece;
	size_t items;
	size_t remain;
	int kind;
	int item_ok;

	*out_count = 0U;
	if (component == NULL || component->multiplier == 0) {
		kind = component != NULL ? component->kind : syntax;
		item_ok = values_computed_one(kind, in, count, metrics, calc_arena, out, out_cap, out_count);
		return item_ok;
	}

	/* Space-separated (+) list of component values. */
	made = 0U;
	items = 0U;
	if (component->multiplier == '+') {
		index = 0U;
		while (index < count) {
			if (in[index].type == CSS_TOKEN_WHITESPACE) {
				index++;
				continue;
			}
			end = css_skip_block(in, count, index);
			if (end <= index || end > count)
				return 0;
			span = end - index;
			if (items > 0U) {
				if (out != NULL) {
					if (made >= out_cap)
						return 0;
					values_computed_token(&out[made], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0U);
				}
				made++;
			}
			dest = out != NULL ? out + made : NULL;
			remain = out != NULL && out_cap > made ? out_cap - made : 0U;
			piece = 0U;
			item_ok = values_computed_one(component->kind, in + index, span, metrics, calc_arena, dest, remain, &piece);
			if (!item_ok)
				return 0;
			made += piece;
			items++;
			index = end;
		}
		if (items == 0U)
			return 0;
		*out_count = made;
		return 1;
	}

	/* Comma-separated (#) list of component values. */
	start = 0U;
	index = 0U;
	while (index <= count) {
		if (index < count) {
			if (in[index].type == CSS_TOKEN_FUNCTION || in[index].type == CSS_TOKEN_OPEN_PAREN ||
			    in[index].type == CSS_TOKEN_OPEN_SQUARE || in[index].type == CSS_TOKEN_OPEN_CURLY) {
				end = css_skip_block(in, count, index);
				index = end > index ? end : index + 1U;
				continue;
			}
			if (in[index].type != CSS_TOKEN_COMMA) {
				index++;
				continue;
			}
		}
		if (items > 0U) {
			if (out != NULL) {
				if (made + 2U > out_cap)
					return 0;
				values_computed_token(&out[made], CSS_TOKEN_COMMA, 0.0, NULL, 0U);
				values_computed_token(&out[made + 1U], CSS_TOKEN_WHITESPACE, 0.0, NULL, 0U);
			}
			made += 2U;
		}
		dest = out != NULL ? out + made : NULL;
		remain = out != NULL && out_cap > made ? out_cap - made : 0U;
		piece = 0U;
		item_ok = values_computed_one(component->kind, in + start, index - start, metrics, calc_arena, dest, remain, &piece);
		if (!item_ok)
			return 0;
		made += piece;
		items++;
		start = index + 1U;
		index = start;
	}
	if (items == 0U)
		return 0;

	/* Succeeded: reports the computed list token count. */
	*out_count = made;
	return 1;
}

/* Tells whether a property number (css_property_lookup's) is the font shorthand's. */
int
css_property_is_font_shorthand(
	int property)
{
	/* The one shorthand that sets the font size and takes it from the same value. */
	return property == SHORT_FONT;
}

/*
 * Computes a registered custom property's value against its full parsed syntax rule (handling | unions and + / # multipliers).
 * Measures the output length first and allocates the exact token array from arena (no fixed token limit); each output token's
 * text points into static storage or into in.  Returns 0 with *converted_out set to 1 when computed or 0 when unchanged, or ENOMEM.
 */
int
css_custom_computed_rule(
	const struct css_property_rule *rule,
	const struct css_token *in,
	size_t count,
	const struct css_custom_metrics *metrics,
	struct wb_arena *arena,
	struct css_token **out_tokens,
	size_t *out_count,
	int *converted_out)
{
	const struct css_syntax_component *component;
	struct css_token *buffer;
	struct wb_arena calc_scratch;
	size_t branch;
	size_t needed;
	size_t written;
	int matched;
	int ok;
	int error;

	/* Initializes outputs to the unchanged state. */
	*out_tokens = NULL;
	*out_count = 0U;
	*converted_out = 0;
	if (rule == NULL || rule->syntax == CSS_SYNTAX_ANY)
		return 0;

	/* Trims surrounding whitespace before syntax branch matching. */
	while (count > 0U && in[0].type == CSS_TOKEN_WHITESPACE) {
		in++;
		count--;
	}
	while (count > 0U && in[count - 1U].type == CSS_TOKEN_WHITESPACE)
		count--;
	if (count == 0U)
		return 0;

	/* Finds the first |-branch that matches the value when parsed components exist. */
	component = NULL;
	if (rule->component_count > 0U) {
		for (branch = 0U; branch < rule->component_count; branch++) {
			matched = 0;
			error = css_syntax_matches_component(&rule->components[branch], in, count, &matched);
			if (error != 0)
				return error;
			if (matched) {
				component = &rule->components[branch];
				break;
			}
		}
		if (component == NULL)
			return 0;
	}

	/* First pass: measures the exact computed token count without allocating from the caller's arena. */
	wb_arena_init(&calc_scratch, 0U);
	needed = 0U;
	ok = values_computed_rule_emit(rule->syntax, component, in, count, metrics, &calc_scratch, NULL, 0U, &needed);
	wb_arena_release(&calc_scratch);
	if (!ok || needed == 0U)
		return 0;

	/* Allocates the exact output token array from the caller's arena. */
	if (needed > ((size_t)-1) / sizeof(*buffer))
		return ENOMEM;
	buffer = wb_arena_alloc(arena, needed * sizeof(*buffer));
	if (buffer == NULL)
		return ENOMEM;

	/* Second pass: writes the computed tokens into the arena buffer. */
	wb_arena_init(&calc_scratch, 0U);
	written = 0U;
	ok = values_computed_rule_emit(rule->syntax, component, in, count, metrics, &calc_scratch, buffer, needed, &written);
	wb_arena_release(&calc_scratch);
	if (!ok || written != needed)
		return 0;

	/* Succeeded: publishes the arena-backed computed token array. */
	*out_tokens = buffer;
	*out_count = written;
	*converted_out = 1;
	return 0;
}

/* Reports the quirks rewrite kind for a property: 1 length, 2 clip rect(), 3 color, 0 none. */
static int
values_quirks_kind(
	int property)
{
	/* Length, clip, and color properties eligible for quirks-mode token rewriting. */
	switch (property) {
	case CSS_PROP_WIDTH:
	case CSS_PROP_HEIGHT:
	case CSS_PROP_MIN_WIDTH:
	case CSS_PROP_MAX_WIDTH:
	case CSS_PROP_MIN_HEIGHT:
	case CSS_PROP_MAX_HEIGHT:
	case CSS_PROP_TOP:
	case CSS_PROP_RIGHT:
	case CSS_PROP_BOTTOM:
	case CSS_PROP_LEFT:
	case CSS_PROP_MARGIN_TOP:
	case CSS_PROP_MARGIN_RIGHT:
	case CSS_PROP_MARGIN_BOTTOM:
	case CSS_PROP_MARGIN_LEFT:
	case CSS_PROP_PADDING_TOP:
	case CSS_PROP_PADDING_RIGHT:
	case CSS_PROP_PADDING_BOTTOM:
	case CSS_PROP_PADDING_LEFT:
	case CSS_PROP_BORDER_TOP_WIDTH:
	case CSS_PROP_BORDER_RIGHT_WIDTH:
	case CSS_PROP_BORDER_BOTTOM_WIDTH:
	case CSS_PROP_BORDER_LEFT_WIDTH:
	case CSS_PROP_FONT_SIZE:
	case CSS_PROP_LETTER_SPACING:
	case CSS_PROP_WORD_SPACING:
	case CSS_PROP_TEXT_INDENT:
	case CSS_PROP_VERTICAL_ALIGN:
	case SHORT_MARGIN:
	case SHORT_PADDING:
	case SHORT_BORDER_WIDTH:
	case SHORT_BORDER_SPACING:
	case SHORT_BACKGROUND_POSITION:
	case SHORT_MASK_POSITION:
	case SHORT_WEBKIT_MASK_POSITION:
		return 1;
	case CSS_PROP_CLIP:
		return 2;
	case CSS_PROP_COLOR:
	case CSS_PROP_BACKGROUND_COLOR:
	case CSS_PROP_BORDER_TOP_COLOR:
	case CSS_PROP_BORDER_RIGHT_COLOR:
	case CSS_PROP_BORDER_BOTTOM_COLOR:
	case CSS_PROP_BORDER_LEFT_COLOR:
	case SHORT_BORDER_COLOR:
		return 3;
	default:
		return 0;
	}
}

/* Extracts 3 or 6 hex digits from a quirks hashless color token; returns 1 when eligible. */
static int
values_quirks_hex_digits(
	const struct css_token *token,
	uint16_t *hex,
	size_t *hex_length)
{
	char num_buf[16];
	size_t num_len;
	size_t unit_len;
	size_t total;
	size_t pad;
	size_t index;
	int written;

	/* An identifier must be 3 or 6 ASCII hex digits. */
	if (token->type == CSS_TOKEN_IDENT) {
		if (token->length != 3U && token->length != 6U)
			return 0;
		for (index = 0; index < token->length; index++) {
			if (values_hex_digit(token->text[index]) < 0)
				return 0;
			hex[index] = token->text[index];
		}
		*hex_length = token->length;
		return 1;
	}

	/* A number or dimension must be a non-negative integer with optional hex unit, up to 6 chars total. */
	if (token->type != CSS_TOKEN_NUMBER && token->type != CSS_TOKEN_DIMENSION)
		return 0;
	if (!token->integer || token->number < 0.0 || token->number > 999999.0)
		return 0;
	if (token->number == 0.0 && 1.0 / token->number < 0.0)
		return 0;
	written = snprintf(num_buf, sizeof(num_buf), "%lu", (unsigned long)token->number);
	if (written <= 0 || (size_t)written > 6U)
		return 0;
	num_len = (size_t)written;
	unit_len = token->type == CSS_TOKEN_DIMENSION ? token->length : 0U;
	if (token->type == CSS_TOKEN_DIMENSION && unit_len == 0U)
		return 0;
	total = num_len + unit_len;
	if (total > 6U)
		return 0;
	for (index = 0; index < unit_len; index++) {
		if (values_hex_digit(token->text[index]) < 0)
			return 0;
	}

	/* Left-pads numeric and dimension forms with zeros to 6 hex digits. */
	pad = 6U - total;
	for (index = 0; index < pad; index++)
		hex[index] = '0';
	for (index = 0; index < num_len; index++)
		hex[pad + index] = (uint16_t)(unsigned char)num_buf[index];
	for (index = 0; index < unit_len; index++)
		hex[pad + num_len + index] = token->text[index];
	*hex_length = 6U;
	return 1;
}

/* Rewrites top-level quirks length or color tokens into standard tokens in the parse arena. */
static int
values_quirks_rewrite(
	struct css_parse *parse,
	int property,
	const struct css_token **tokens,
	size_t count)
{
	static const uint16_t px_unit[2] = { 'p', 'x' };
	const struct css_token *src;
	struct css_token *copy;
	uint16_t hex[6];
	uint16_t *kept;
	size_t hex_length;
	size_t index;
	size_t depth;
	int in_rect;
	int kind;

	/* Properties outside the quirks list need no token rewrite. */
	kind = values_quirks_kind(property);
	if (kind == 0)
		return 0;

	/* Copies the token array lazily into the parse arena on the first rewrite. */
	src = *tokens;
	copy = NULL;
	depth = 0;
	in_rect = 0;
	for (index = 0; index < count; index++) {
		if (src[index].type == CSS_TOKEN_FUNCTION || src[index].type == CSS_TOKEN_OPEN_PAREN ||
		    src[index].type == CSS_TOKEN_OPEN_SQUARE || src[index].type == CSS_TOKEN_OPEN_CURLY) {
			if (depth == 0 && kind == 2 && src[index].type == CSS_TOKEN_FUNCTION && css_ident_equal(&src[index], "rect"))
				in_rect = 1;
			depth++;
			continue;
		}
		if (src[index].type == CSS_TOKEN_CLOSE_PAREN || src[index].type == CSS_TOKEN_CLOSE_SQUARE ||
		    src[index].type == CSS_TOKEN_CLOSE_CURLY) {
			if (depth != 0)
				depth--;
			if (depth == 0)
				in_rect = 0;
			continue;
		}
		if (((kind == 1 && depth == 0) || (kind == 2 && depth == 1 && in_rect)) &&
		    src[index].type == CSS_TOKEN_NUMBER) {
			if (copy == NULL) {
				copy = wb_arena_alloc(parse->arena, count * sizeof(*copy));
				if (copy == NULL)
					return ENOMEM;
				memcpy(copy, src, count * sizeof(*copy));
			}
			copy[index].type = CSS_TOKEN_DIMENSION;
			copy[index].text = px_unit;
			copy[index].length = 2U;
		} else if (kind == 3 && depth == 0 && values_quirks_hex_digits(&src[index], hex, &hex_length)) {
			if (copy == NULL) {
				copy = wb_arena_alloc(parse->arena, count * sizeof(*copy));
				if (copy == NULL)
					return ENOMEM;
				memcpy(copy, src, count * sizeof(*copy));
			}
			kept = wb_arena_alloc(parse->arena, hex_length * sizeof(*kept));
			if (kept == NULL)
				return ENOMEM;
			memcpy(kept, hex, hex_length * sizeof(*kept));
			copy[index].type = CSS_TOKEN_HASH;
			copy[index].text = kept;
			copy[index].length = hex_length;
			copy[index].hash_is_id = 0;
		}
	}
	if (copy != NULL)
		*tokens = copy;

	/* Succeeded: *tokens points to the rewritten sequence when any token changed. */
	return 0;
}

/* Tells whether two names name one font family, ignoring ASCII case. */
int
css_family_same(
	const struct vm_string *left,
	const struct vm_string *right)
{
	uint16_t one;
	uint16_t other;
	size_t index;

	/* One string names one family; two of different lengths do not. */
	if (left == right)
		return 1;
	if (left->length != right->length)
		return 0;

	/* Unit by unit, capital letters as small ones. */
	for (index = 0; index < left->length; index++) {
		one = vm_string_at(left, index);
		other = vm_string_at(right, index);
		if (one >= 'A' && one <= 'Z')
			one = (uint16_t)(one + 0x20U);
		if (other >= 'A' && other <= 'Z')
			other = (uint16_t)(other + 0x20U);
		if (one != other)
			return 0;
	}

	/* Succeeded: one family. */
	return 1;
}

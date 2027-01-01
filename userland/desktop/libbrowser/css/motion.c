/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The transitions of transform, translate, scale, opacity, the flex numbers
 * (flex-grow, flex-shrink and order), of the lengths (width, height, their
 * minimums and maximums, the margins, the paddings, the offsets of a
 * positioned box, flex-basis, the gaps, stroke-width, line-height,
 * text-indent, letter-spacing, word-spacing and shape-margin), of the color
 * and the background color, of the widths, the colors and the offset of the
 * border and the outline, of z-index, of the color of the text decoration,
 * of the SVG paints, colors and numbers (fill, stroke, their opacities, the
 * miter limit, and the stop, flood and lighting colors and opacities), of
 * font-size and font-weight, of orphans, widows and column-count, of the
 * box shadows, the text shadows and the filter functions, of the rectangle
 * of clip, of the radii of the border's corners and of the grid's track
 * lists (grid-template-columns and grid-template-rows), of visibility
 * (visible between the ends when one of them is visible)
 * (https://drafts.csswg.org/css-transitions-1/), and of the keywords of
 * display, float, clear, position and overflow, which only a transition that
 * allows the discrete values moves (they switch at its half; display holds
 * the value that is not none for the whole of it).  The
 * cascade gives a style the value it has now; this table remembers, for the
 * elements that have a transition, the value the cascade gave last time, and
 * when it finds the value changed it runs a transition from the old value to
 * the new one, which shows in the style as the value the clock gives it.  The
 * table belongs to the page and outlives the style engine (which is made
 * again from time to time), so that a transition goes on through that.
 *
 * Only these properties move here: the others take the
 * new value at once, except the few the page's script moves itself.  A length
 * moves only between two values of pixels, percentages or kept calculations:
 * from or to auto, none or a keyword it takes the new value at once.  Frames are asked for by
 * the page while any transition runs (css_motions_mark).
 *
 * The table also holds the clock of an element's @keyframes animation: when it
 * began, how long it was held paused, and whether the values it gives these
 * properties change, so that the page asks for frames as long as they do.  The
 * cascade reads the progress the clock gives (css_motions_animation_progress)
 * and mixes the keyframes with it.  An animation whose values only turn (a
 * spinner) asks for no frame of its own each time: it takes a step at a rate
 * that follows what the page's updates for the steps take (turn-pace.c), all of
 * them together.  The animations a script gives
 * an element (Element.animate) are kept here too, each as the sheet of its
 * keyframes, its timing and a clock the script sets; the cascade applies them
 * after the style's own, by the same progress.
 */

#include "css/css.h"
#include "css/intern.h"
#include "css/internal.h"
#include "css/turn-pace.h"
#include "base/os-time.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The opacity's channel and the flex numbers', after the keyframes' channels (transform, translate and scale),
 * and before the first channel of a length. */
enum {
	MOTION_OPACITY = CSS_MOTION_CHANNELS,
	MOTION_FLEX_GROW,
	MOTION_FLEX_SHRINK,
	MOTION_ORDER,
	MOTION_GRID_COLUMNS,
	MOTION_GRID_ROWS,
	MOTION_LENGTH_FIRST
};

/* The count of the serials given to CSS animations and transitions (motion_serial_next). */
static uint32_t css_motion_serial;

/*
 * A length property a transition moves: its name, the shorthands that name it too (separated by a space), where the style
 * keeps it, whether it is never negative, and whether two numbers move too (a line height of a number).
 */
struct motion_length {
	const char *name;
	const char *shorthands;
	size_t offset;
	int nonnegative;
	int numbers;
};

#define MOTION_SIDE(field, side) (offsetof(struct css_style, field) + (side) * sizeof(struct css_length))
static const struct motion_length motion_lengths[] = {
	{ "width", "", offsetof(struct css_style, width), 1, 0 },
	{ "height", "", offsetof(struct css_style, height), 1, 0 },
	{ "min-width", "", offsetof(struct css_style, min_width), 1, 0 },
	{ "max-width", "", offsetof(struct css_style, max_width), 1, 0 },
	{ "min-height", "", offsetof(struct css_style, min_height), 1, 0 },
	{ "max-height", "", offsetof(struct css_style, max_height), 1, 0 },
	{ "margin-top", "margin", MOTION_SIDE(margin, CSS_TOP), 0, 0 },
	{ "margin-right", "margin", MOTION_SIDE(margin, CSS_RIGHT), 0, 0 },
	{ "margin-bottom", "margin", MOTION_SIDE(margin, CSS_BOTTOM), 0, 0 },
	{ "margin-left", "margin", MOTION_SIDE(margin, CSS_LEFT), 0, 0 },
	{ "padding-top", "padding", MOTION_SIDE(padding, CSS_TOP), 1, 0 },
	{ "padding-right", "padding", MOTION_SIDE(padding, CSS_RIGHT), 1, 0 },
	{ "padding-bottom", "padding", MOTION_SIDE(padding, CSS_BOTTOM), 1, 0 },
	{ "padding-left", "padding", MOTION_SIDE(padding, CSS_LEFT), 1, 0 },
	{ "top", "inset", MOTION_SIDE(offset, CSS_TOP), 0, 0 },
	{ "right", "inset", MOTION_SIDE(offset, CSS_RIGHT), 0, 0 },
	{ "bottom", "inset", MOTION_SIDE(offset, CSS_BOTTOM), 0, 0 },
	{ "left", "inset", MOTION_SIDE(offset, CSS_LEFT), 0, 0 },
	{ "flex-basis", "flex", offsetof(struct css_style, flex_basis), 1, 0 },
	{ "row-gap", "gap grid-gap", offsetof(struct css_style, row_gap), 1, 0 },
	{ "column-gap", "gap grid-gap", offsetof(struct css_style, column_gap), 1, 0 },
	{ "stroke-width", "", offsetof(struct css_style, stroke_width), 1, 0 },
	{ "line-height", "font", offsetof(struct css_style, line_height), 1, 1 },
	{ "text-indent", "", offsetof(struct css_style, text_indent), 0, 0 },
	{ "letter-spacing", "", offsetof(struct css_style, letter_spacing), 0, 0 },
	{ "word-spacing", "", offsetof(struct css_style, word_spacing), 0, 0 },
	{ "shape-margin", "", offsetof(struct css_style, shape_margin), 1, 0 },
	{ "perspective", "", offsetof(struct css_style, perspective), 1, 0 },
	{ "offset-distance", "offset", offsetof(struct css_style, offset_distance), 0, 0 },
	{ "x", "", MOTION_SIDE(svg_geometry, 0), 0, 0 },
	{ "y", "", MOTION_SIDE(svg_geometry, 1), 0, 0 },
	{ "cx", "", MOTION_SIDE(svg_geometry, 2), 0, 0 },
	{ "cy", "", MOTION_SIDE(svg_geometry, 3), 0, 0 },
	{ "r", "", MOTION_SIDE(svg_geometry, 4), 1, 0 },
	{ "rx", "", MOTION_SIDE(svg_geometry, 5), 1, 0 },
	{ "ry", "", MOTION_SIDE(svg_geometry, 6), 1, 0 },
	{ "text-underline-offset", "", offsetof(struct css_style, text_underline_offset), 0, 0 },
	{ "stroke-dashoffset", "", offsetof(struct css_style, stroke_dashoffset), 0, 0 },
	{ "tab-size", "", offsetof(struct css_style, tab_size), 1, 1 }
};
/* The first channel of the other fields (the border, the outline and the others of motion_fields), after the lengths. */
#define MOTION_FIELD_FIRST (MOTION_LENGTH_FIRST + (int)(sizeof(motion_lengths) / sizeof(motion_lengths[0])))

/* What a channel of a field moves. */
enum motion_field_kind {
	MOTION_FIELD_BORDER_WIDTH,
	MOTION_FIELD_OUTLINE_WIDTH,
	MOTION_FIELD_OUTLINE_OFFSET,
	MOTION_FIELD_BORDER_COLOR,
	MOTION_FIELD_OUTLINE_COLOR,
	MOTION_FIELD_Z_INDEX,
	MOTION_FIELD_DECORATION_COLOR,
	MOTION_FIELD_EMPHASIS_COLOR,
	MOTION_FIELD_COLOR,
	MOTION_FIELD_BACKGROUND_COLOR,
	MOTION_FIELD_PAINT,
	MOTION_FIELD_SVG_COLOR,
	MOTION_FIELD_SVG_OPACITY,
	MOTION_FIELD_MITER_LIMIT,
	MOTION_FIELD_FONT_SIZE,
	MOTION_FIELD_FONT_WEIGHT,
	MOTION_FIELD_LINES,
	MOTION_FIELD_BOX_SHADOWS,
	MOTION_FIELD_TEXT_SHADOWS,
	MOTION_FIELD_FILTERS,
	MOTION_FIELD_COLUMN_COUNT,
	MOTION_FIELD_CLIP,
	MOTION_FIELD_COLUMN_WIDTH,
	MOTION_FIELD_RADIUS,
	MOTION_FIELD_LAYER_POS,
	MOTION_FIELD_LAYER_SIZE,
	MOTION_FIELD_MASK_REPEAT,
	MOTION_FIELD_MASK_IMAGE,
	MOTION_FIELD_ORIGIN,
	MOTION_FIELD_OFFSET_ROTATE,
	MOTION_FIELD_OFFSET_PATH,
	MOTION_FIELD_VISIBILITY,
	MOTION_FIELD_CONTENT_VISIBILITY,
	MOTION_FIELD_KEYWORD,
	MOTION_FIELD_STYLE_COLOR,
	MOTION_FIELD_STYLE_PIXELS,
	MOTION_FIELD_STRETCH,
	MOTION_FIELD_ASPECT,
	MOTION_FIELD_KIND_LENGTH,
	MOTION_FIELD_ROTATE,
	MOTION_FIELD_SHAPE,
	MOTION_FIELD_BORDER_IMAGE,
	MOTION_FIELD_FONT_ADJUST,
	MOTION_FIELD_CONTAIN_SIZE,
	MOTION_FIELD_DISPLAY
};

/*
 * A property of a style's own field a transition moves (a width, an offset or a color of the border or the outline, z-index, the
 * color of the text decoration, an SVG paint, color, opacity or the miter limit, the font's size or weight, orphans, widows, column-count, column-width,
 * the box shadows, the text shadows, the filter functions or a corner's radii): its name, the
 * shorthands that name it too (separated by a space), what it is and, for the border, the side (for an SVG property, which one;
 * 0 for orphans, 1 for widows; for a radius, the corner; for a keyword or visibility, where the style keeps it as an int).
 */
struct motion_field {
	const char *name;
	const char *shorthands;
	int kind;
	int side;
};

/* Which SVG property a field of the SVG paints, colors and opacities is (its side). */
enum motion_svg_which {
	MOTION_SVG_FILL,
	MOTION_SVG_STROKE,
	MOTION_SVG_STOP,
	MOTION_SVG_FLOOD,
	MOTION_SVG_LIGHTING
};

/* The keyword of a clip-path value that is a url(); above the kinds of offset-path, which motion_keep tells by the keyword. */
#define MOTION_SHAPE_URL	16

/* Which of the border image's longhands a field of MOTION_FIELD_BORDER_IMAGE is (its side). */
enum motion_image_which {
	MOTION_IMAGE_SLICE,
	MOTION_IMAGE_WIDTH,
	MOTION_IMAGE_OUTSET
};

/* Which color a field of MOTION_FIELD_STYLE_COLOR is (its side). */
enum motion_style_color {
	MOTION_STYLE_CARET,
	MOTION_STYLE_ACCENT,
	MOTION_STYLE_TEXT_FILL,
	MOTION_STYLE_TEXT_STROKE,
	MOTION_STYLE_COLUMN_RULE
};

/* Which number of pixels a field of MOTION_FIELD_STYLE_PIXELS is (its side). */
enum motion_style_pixels {
	MOTION_STYLE_SPACING_X,
	MOTION_STYLE_SPACING_Y,
	MOTION_STYLE_RULE_WIDTH
};

/* Which length with keywords a field of MOTION_FIELD_KIND_LENGTH is (its side). */
enum motion_kind_length {
	MOTION_KIND_THICKNESS,
	MOTION_KIND_VERTICAL_ALIGN
};

/* The kind of text-decoration-thickness that is a length (css_style.text_decoration_thickness_kind). */
#define MOTION_THICKNESS_LENGTH 2

/*
 * The color comes first: the channels apply in this order, and the colors that are currentcolor take the color it moved to (the shadows
 * and the filters, whose colors may be one, come after it).
 */
static const struct motion_field motion_fields[] = {
	{ "color", "", MOTION_FIELD_COLOR, 0 },
	{ "background-color", "background", MOTION_FIELD_BACKGROUND_COLOR, 0 },
	{ "border-top-width", "border-width border-top border", MOTION_FIELD_BORDER_WIDTH, CSS_TOP },
	{ "border-right-width", "border-width border-right border", MOTION_FIELD_BORDER_WIDTH, CSS_RIGHT },
	{ "border-bottom-width", "border-width border-bottom border", MOTION_FIELD_BORDER_WIDTH, CSS_BOTTOM },
	{ "border-left-width", "border-width border-left border", MOTION_FIELD_BORDER_WIDTH, CSS_LEFT },
	{ "outline-width", "outline", MOTION_FIELD_OUTLINE_WIDTH, 0 },
	{ "outline-offset", "", MOTION_FIELD_OUTLINE_OFFSET, 0 },
	{ "border-top-color", "border-color border-top border", MOTION_FIELD_BORDER_COLOR, CSS_TOP },
	{ "border-right-color", "border-color border-right border", MOTION_FIELD_BORDER_COLOR, CSS_RIGHT },
	{ "border-bottom-color", "border-color border-bottom border", MOTION_FIELD_BORDER_COLOR, CSS_BOTTOM },
	{ "border-left-color", "border-color border-left border", MOTION_FIELD_BORDER_COLOR, CSS_LEFT },
	{ "outline-color", "outline", MOTION_FIELD_OUTLINE_COLOR, 0 },
	{ "z-index", "", MOTION_FIELD_Z_INDEX, 0 },
	{ "text-decoration-color", "text-decoration", MOTION_FIELD_DECORATION_COLOR, 0 },
	{ "text-emphasis-color", "text-emphasis", MOTION_FIELD_EMPHASIS_COLOR, 0 },
	{ "fill", "", MOTION_FIELD_PAINT, MOTION_SVG_FILL },
	{ "stroke", "", MOTION_FIELD_PAINT, MOTION_SVG_STROKE },
	{ "fill-opacity", "", MOTION_FIELD_SVG_OPACITY, MOTION_SVG_FILL },
	{ "stroke-opacity", "", MOTION_FIELD_SVG_OPACITY, MOTION_SVG_STROKE },
	{ "stroke-miterlimit", "", MOTION_FIELD_MITER_LIMIT, 0 },
	{ "stop-color", "", MOTION_FIELD_SVG_COLOR, MOTION_SVG_STOP },
	{ "stop-opacity", "", MOTION_FIELD_SVG_OPACITY, MOTION_SVG_STOP },
	{ "flood-color", "", MOTION_FIELD_SVG_COLOR, MOTION_SVG_FLOOD },
	{ "flood-opacity", "", MOTION_FIELD_SVG_OPACITY, MOTION_SVG_FLOOD },
	{ "lighting-color", "", MOTION_FIELD_SVG_COLOR, MOTION_SVG_LIGHTING },
	{ "font-size", "font", MOTION_FIELD_FONT_SIZE, 0 },
	{ "font-weight", "font", MOTION_FIELD_FONT_WEIGHT, 0 },
	{ "orphans", "", MOTION_FIELD_LINES, 0 },
	{ "widows", "", MOTION_FIELD_LINES, 1 },
	{ "box-shadow", "", MOTION_FIELD_BOX_SHADOWS, 0 },
	{ "text-shadow", "", MOTION_FIELD_TEXT_SHADOWS, 0 },
	{ "filter", "", MOTION_FIELD_FILTERS, 0 },
	{ "backdrop-filter", "", MOTION_FIELD_FILTERS, 1 },
	{ "column-count", "columns", MOTION_FIELD_COLUMN_COUNT, 0 },
	{ "clip", "", MOTION_FIELD_CLIP, 0 },
	{ "column-width", "columns", MOTION_FIELD_COLUMN_WIDTH, 0 },
	{ "border-top-left-radius", "border-radius", MOTION_FIELD_RADIUS, CSS_TOP_LEFT },
	{ "border-top-right-radius", "border-radius", MOTION_FIELD_RADIUS, CSS_TOP_RIGHT },
	{ "border-bottom-right-radius", "border-radius", MOTION_FIELD_RADIUS, CSS_BOTTOM_RIGHT },
	{ "border-bottom-left-radius", "border-radius", MOTION_FIELD_RADIUS, CSS_BOTTOM_LEFT },
	{ "-webkit-mask-position-x", "mask mask-position -webkit-mask -webkit-mask-position mask-position-x", MOTION_FIELD_LAYER_POS, 0 },
	{ "-webkit-mask-position-y", "mask mask-position -webkit-mask -webkit-mask-position mask-position-y", MOTION_FIELD_LAYER_POS, 1 },
	{ "mask-size", "mask -webkit-mask -webkit-mask-size", MOTION_FIELD_LAYER_SIZE, 0 },
	{ "mask-repeat", "mask -webkit-mask -webkit-mask-repeat", MOTION_FIELD_MASK_REPEAT, 0 },
	{ "mask-image", "mask -webkit-mask -webkit-mask-image", MOTION_FIELD_MASK_IMAGE, 0 },
	{ "background-position-x", "background background-position", MOTION_FIELD_LAYER_POS, 2 },
	{ "background-position-y", "background background-position", MOTION_FIELD_LAYER_POS, 3 },
	{ "background-size", "background", MOTION_FIELD_LAYER_SIZE, 1 },
	{ "object-position", "", MOTION_FIELD_ORIGIN, 0 },
	{ "transform-origin", "", MOTION_FIELD_ORIGIN, 1 },
	{ "perspective-origin", "", MOTION_FIELD_ORIGIN, 2 },
	{ "offset-anchor", "offset", MOTION_FIELD_ORIGIN, 3 },
	{ "offset-position", "offset", MOTION_FIELD_ORIGIN, 4 },
	{ "offset-rotate", "offset", MOTION_FIELD_OFFSET_ROTATE, 0 },
	{ "rotate", "", MOTION_FIELD_ROTATE, 0 },
	{ "clip-path", "", MOTION_FIELD_SHAPE, 0 },
	{ "shape-outside", "", MOTION_FIELD_SHAPE, 1 },
	{ "offset-path", "offset", MOTION_FIELD_OFFSET_PATH, 0 },
	{ "float", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, float_side) },
	{ "clear", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, clear) },
	{ "position", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, position) },
	{ "overflow-x", "overflow", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, overflow_x) },
	{ "overflow-y", "overflow", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, overflow_y) },
	{ "visibility", "", MOTION_FIELD_VISIBILITY, (int)offsetof(struct css_style, visibility) },
	{ "content-visibility", "", MOTION_FIELD_CONTENT_VISIBILITY, 0 },
	{ "object-fit", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, object_fit) },
	{ "overflow-anchor", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, overflow_anchor) },
	{ "text-box-trim", "text-box", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, text_box_trim) },
	{ "text-box-edge", "text-box", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, text_box_edge) },
	{ "backface-visibility", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, backface_hidden) },
	{ "transform-style", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, transform_3d) },
	{ "isolation", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, isolation) },
	{ "mix-blend-mode", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, mix_blend_mode) },
	{ "box-sizing", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, box_sizing) },
	{ "flex-direction", "flex-flow", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, flex_direction) },
	{ "flex-wrap", "flex-flow", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, flex_wrap) },
	{ "text-overflow", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, text_overflow) },
	{ "table-layout", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, table_layout) },
	{ "transform-box", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, transform_box) },
	{ "caret-color", "", MOTION_FIELD_STYLE_COLOR, MOTION_STYLE_CARET },
	{ "accent-color", "", MOTION_FIELD_STYLE_COLOR, MOTION_STYLE_ACCENT },
	{ "-webkit-text-fill-color", "", MOTION_FIELD_STYLE_COLOR, MOTION_STYLE_TEXT_FILL },
	{ "-webkit-text-stroke-color", "-webkit-text-stroke", MOTION_FIELD_STYLE_COLOR, MOTION_STYLE_TEXT_STROKE },
	{ "column-rule-color", "column-rule", MOTION_FIELD_STYLE_COLOR, MOTION_STYLE_COLUMN_RULE },
	{ "-webkit-border-horizontal-spacing", "border-spacing", MOTION_FIELD_STYLE_PIXELS, MOTION_STYLE_SPACING_X },
	{ "-webkit-border-vertical-spacing", "border-spacing", MOTION_FIELD_STYLE_PIXELS, MOTION_STYLE_SPACING_Y },
	{ "column-rule-width", "column-rule", MOTION_FIELD_STYLE_PIXELS, MOTION_STYLE_RULE_WIDTH },
	{ "font-stretch", "font", MOTION_FIELD_STRETCH, 0 },
	{ "aspect-ratio", "", MOTION_FIELD_ASPECT, 0 },
	{ "text-decoration-thickness", "text-decoration", MOTION_FIELD_KIND_LENGTH, MOTION_KIND_THICKNESS },
	{ "vertical-align", "", MOTION_FIELD_KIND_LENGTH, MOTION_KIND_VERTICAL_ALIGN },
	{ "border-image-slice", "border-image", MOTION_FIELD_BORDER_IMAGE, MOTION_IMAGE_SLICE },
	{ "border-image-width", "border-image", MOTION_FIELD_BORDER_IMAGE, MOTION_IMAGE_WIDTH },
	{ "border-image-outset", "border-image", MOTION_FIELD_BORDER_IMAGE, MOTION_IMAGE_OUTSET },
	{ "font-size-adjust", "font", MOTION_FIELD_FONT_ADJUST, 0 },
	{ "contain-intrinsic-width", "contain-intrinsic-size", MOTION_FIELD_CONTAIN_SIZE, 0 },
	{ "contain-intrinsic-height", "contain-intrinsic-size", MOTION_FIELD_CONTAIN_SIZE, 1 },
	{ "overlay", "", MOTION_FIELD_KEYWORD, (int)offsetof(struct css_style, overlay) },
	{ "display", "", MOTION_FIELD_DISPLAY, 0 }
};

/* The channel of overlay, just before display's: like display, it shows auto for the whole of a transition between auto and none. */
#define MOTION_OVERLAY (MOTION_CHANNELS_ALL - 2)

/* The channel of display, the last one: it applies before the others, as a held display decides whether the style is one of display: none. */
#define MOTION_DISPLAY (MOTION_CHANNELS_ALL - 1)

/* visibility: visible (css_style.visibility's keyword; hidden and collapse are others). */
#define MOTION_VISIBLE 0.0

/* The bit of an outline color in a style's current_colors (the borders' are their sides). */
#define MOTION_OUTLINE_CURRENT 5
#define MOTION_BACKGROUND_CURRENT 4
#define MOTION_STOP_CURRENT 6
#define MOTION_FLOOD_CURRENT 7
#define MOTION_LIGHTING_CURRENT 8
#define MOTION_COLUMN_RULE_CURRENT 9

/* Whether a channel of a field is a color. */
static int
motion_field_color(
	int channel)
{
	int kind;

	if (channel < MOTION_FIELD_FIRST)
		return 0;
	kind = motion_fields[channel - MOTION_FIELD_FIRST].kind;
	return kind == MOTION_FIELD_BORDER_COLOR || kind == MOTION_FIELD_OUTLINE_COLOR || kind == MOTION_FIELD_DECORATION_COLOR ||
	    kind == MOTION_FIELD_EMPHASIS_COLOR ||
	    kind == MOTION_FIELD_COLOR || kind == MOTION_FIELD_BACKGROUND_COLOR || kind == MOTION_FIELD_PAINT || kind == MOTION_FIELD_SVG_COLOR ||
	    kind == MOTION_FIELD_STYLE_COLOR;
}

/* Whether a channel of a field is of pixels, which a new zoom scales (a width or an offset of the border or the outline, the font size, column-width). */
static int
motion_field_pixels(
	int channel)
{
	int kind;

	if (channel < MOTION_FIELD_FIRST)
		return 0;
	kind = motion_fields[channel - MOTION_FIELD_FIRST].kind;
	return kind == MOTION_FIELD_BORDER_WIDTH || kind == MOTION_FIELD_OUTLINE_WIDTH || kind == MOTION_FIELD_OUTLINE_OFFSET ||
	    kind == MOTION_FIELD_FONT_SIZE || kind == MOTION_FIELD_COLUMN_WIDTH || kind == MOTION_FIELD_STYLE_PIXELS;
}

/* The kind of a channel of a field (-1 for a channel that is not one). */
static int
motion_field_kind(
	int channel)
{
	return channel < MOTION_FIELD_FIRST ? -1 : motion_fields[channel - MOTION_FIELD_FIRST].kind;
}

/* Whether a channel of a field is a list of items (the box shadows, the text shadows or the filter functions). */
static int
motion_field_list(
	int channel)
{
	int kind;

	kind = motion_field_kind(channel);
	return kind == MOTION_FIELD_BOX_SHADOWS || kind == MOTION_FIELD_TEXT_SHADOWS || kind == MOTION_FIELD_FILTERS;
}

/* Whether a channel of a field is a list whose items may be of currentcolor that the style has already resolved (box shadows, filters). */
static int
motion_field_resolved(
	int channel)
{
	int kind;

	kind = motion_field_kind(channel);
	return kind == MOTION_FIELD_BOX_SHADOWS || kind == MOTION_FIELD_FILTERS;
}

/*
 * How many lengths of a value's edges a channel of a field keeps (the four sides of clip's rectangle and of a border image's
 * longhand, the two radii of a corner; 0 for the others).
 */
static int
motion_field_edges(
	int channel)
{
	switch (motion_field_kind(channel)) {
	case MOTION_FIELD_CLIP:
	case MOTION_FIELD_BORDER_IMAGE:
		return 4;
	case MOTION_FIELD_RADIUS:
	case MOTION_FIELD_LAYER_SIZE:
	case MOTION_FIELD_ORIGIN:
		return 2;
	default:
		return 0;
	}
}

/* Where a style keeps an SVG color (stop, flood or lighting), and the color's bit in its current_colors. */
static size_t
motion_svg_color_at(
	int which,
	int *bit)
{
	switch (which) {
	case MOTION_SVG_STOP:
		*bit = MOTION_STOP_CURRENT;
		return offsetof(struct css_style, stop_color);
	case MOTION_SVG_FLOOD:
		*bit = MOTION_FLOOD_CURRENT;
		return offsetof(struct css_style, flood_color);
	default:
		*bit = MOTION_LIGHTING_CURRENT;
		return offsetof(struct css_style, lighting_color);
	}
}

/* Where a style keeps an SVG opacity (fill, stroke, stop or flood). */
static size_t
motion_svg_opacity_at(
	int which)
{
	switch (which) {
	case MOTION_SVG_FILL:
		return offsetof(struct css_style, fill_opacity);
	case MOTION_SVG_STROKE:
		return offsetof(struct css_style, stroke_opacity);
	case MOTION_SVG_STOP:
		return offsetof(struct css_style, stop_opacity);
	default:
		return offsetof(struct css_style, flood_opacity);
	}
}

/* All the channels of a record: the keyframes' ones, the lengths, and the fields'. */
#define MOTION_CHANNELS_ALL (MOTION_FIELD_FIRST + (int)(sizeof(motion_fields) / sizeof(motion_fields[0])))

/* Every channel has a bit of its own in the sets of channels. */
typedef char motion_channel_bits_fit[MOTION_CHANNELS_ALL <= CSS_MOTION_MASK_WORDS * 64 ? 1 : -1];

/* How many items of a list of a transition's longhands are read, and the longest an item may be. */
#define MOTION_ITEMS 32
#define MOTION_TEXT 96

/* The longest value of a custom property a record keeps a copy of (tokens, and units of their texts): a longer one has no transition. */
#define MOTION_CUSTOM_TOKENS 256U
#define MOTION_CUSTOM_UNITS 4096U

/* The slots of the names of the lists of transition-property (a power of two). */
#define MOTION_NAMED 64U

/* The slots of an empty table. */
#define MOTION_SLOTS 64U

/*
 * How far a number scaled to another zoom may differ from the cascade's by its float's error, and be the same: device pixels, or
 * a part of a large number (a few roundings of a float, with room).
 */
#define MOTION_ZOOM_SLACK (1.0f / 64.0f)
#define MOTION_ZOOM_RELATIVE 1e-6f
#define MOTION_ZOOM_HUGE 16.0f

/*
 * How long before an animation's delay or time is over (seconds) it counts as over: its events come at times rounded another way
 * than the clock's, and are to find the value it starts and ends with.
 */
#define MOTION_SLACK 0.0001

/*
 * The longest rest (seconds) while an animation that asks for no frames waits for its delay or its end: one that goes on turning
 * meanwhile, after a pause or as it comes in sight, does not end the rest, and is to find a step no later.
 */
#define MOTION_WAIT 0.08

/*
 * The value of one of the properties.  A value of a record owns its functions (a copy), one made from a style or mixed borrows
 * them.  Only the part of the property is read: the functions of transform, the translate property's lengths, the scale's, the
 * opacity, a flex number or an integer (order and z-index, exactly in whole).
 */
struct motion_value {
	const struct css_transform_op *ops;
	int count;
	int set;
	struct css_length translate[2];
	float translate_z;
	float scale[3];
	int own;
	/* The rotate property's axis and angle in degrees (own says whether it is written; none is not). */
	float turn[4];
	struct css_length length;
	float opacity;
	float number;
	double whole;
	uint32_t color;
	int current;
	int keyword;
	const struct css_track *tracks;
	int track_count;
	/*
	 * A grid axis's line names, automatic repeat and written list.  An owned value's names and written list are its own
	 * copies: the engine whose arena holds the style's can go before the value does.
	 */
	const struct css_name_lines *track_names;
	struct css_track_repeat track_repeat;
	const char *track_declared;
	/*
	 * The items of a list of shadows or filter functions (item_size each, struct css_shadow or struct css_filter), and which of
	 * them were currentcolor before the style put the color in (a bit each; the text shadows keep CSS_CURRENT_COLOR themselves).
	 */
	const void *items;
	int item_count;
	size_t item_size;
	unsigned item_current;
	struct css_length edges[4];
	const struct css_offset_path *offset_path_ptr;
	struct css_offset_path offset_path;
	/*
	 * The basic shape of clip-path or shape-outside (an owned value's is one block with its points, commands and path() text),
	 * and the url() of a clip-path (keyword 0 a shape, 1 none, MOTION_SHAPE_URL a url()).
	 */
	const struct css_shape *shape;
	const struct vm_string *url;
};

/*
 * Where a mix writes the lists it makes: the functions of transform, a grid's tracks, the shadows, the filter functions or a shape.
 * The tracks and the path data are allocated, NULL until a mix makes them, and freed by the buffer's owner.
 */
struct motion_buffer {
	struct css_transform_op ops[CSS_TRANSFORMS];
	struct css_track *tracks;
	struct css_shadow shadows[CSS_SHADOWS];
	struct css_filter filters[CSS_FILTERS];
	char *path_data;
	struct css_shape shape;
	struct css_shape_room room;
	struct css_length positions[CSS_BACKGROUND_LAYERS];
};

/*
 * A transition that runs: its values, when it started (seconds of the clock) and its length, delay and timing function; one made
 * since the last frame is pending (its start follows the clock until the next frame fixes it).  One between values that cannot be
 * moved (its transition allows the discrete values) is discrete: it shows the first value until the half of its progress, then the second.
 * A change back to the value it left (back: its first value, or the end of the one it turned round) makes one that takes only the part
 * of the time the way back is of the whole (shorten, 1 for one that is no way back; the reversing shortening factor).
 */
struct motion_run {
	struct motion_value from;
	struct motion_value to;
	struct motion_value back;
	double shorten;
	double start;
	double duration;
	double delay;
	double held;
	double ahead;
	uint32_t serial;
	uint32_t generation;
	int has_held;
	int pending;
	int discrete;
	int cancelled;
	const struct css_timing *timing;
};

/*
 * What the table knows of one property of an element: the value the cascade gave last, whether the last computation found it
 * changed (0 or 1; -1 when that one saw the element first), and the transition that runs.
 */
struct motion_channel {
	struct motion_value last;
	int has_last;
	int moved;
	int animated;
	struct motion_run *run;
};

/*
 * The clock of one animation of an element: its name (a copy of the units of the atom), the time it began (seconds of the clock), how
 * long it had run when it was paused (-1 while it runs), the time it ends (infinity for an endless one), whether it is not paused and its time is not out (timed), and whether the page is to ask for frames
 * for it (live): its values move, it is timed.  One that began since the last frame is pending: its start follows the clock until the
 * next frame fixes it, and it asks for that frame.  So is one that goes on after a pause, as far on as it was held (ahead, 0 for one
 * that began): the clock may have stood still since long before, when nothing asked for frames meanwhile.  A clock with no name has no animation.  The time into the animation the last
 * computation of the style showed is kept (shown); one that is timed but asks for no frames (its values only turn) is still: it
 * shows the time it had when it became so (still_at) at every computation from then on, so that its style does not depend on
 * when it is computed again.  One whose values only turn (turns) is made to show the time of the clock again at each step the
 * table takes (css_motions_mark), and is still again from that computation on.  What one shows with no frames asked for changes once
 * more at a time the last computation gave (change: the end of its delay, begun being 0 until then, or its end; infinity for none),
 * when its style is computed again.
 */
struct motion_clock {
	uint16_t *name;
	size_t name_length;
	uint32_t serial;
	double start;
	double held;
	double ahead;
	double end;
	double shown;
	double still_at;
	double change;
	double delay;
	double duration;
	double iterations;
	double rate;
	int forwards;
	int has_held;
	/* A script's clock at a time of a progress timeline: held there, and the timeline stands at its boundary. */
	int held_edge;
	int has_progress;
	int cancelled;
	int seeked;
	int play_override;
	int last_css_paused;
	/* Whether the style wrote a time as the duration (0: auto). */
	int written;
	int begun;
	int timed;
	int live;
	int pending;
	int still;
	int turns;
	/* The scroll timeline it runs along (NULL: the document's time), and what it showed last. */
	struct css_timeline_state *timeline;
	/* Whether its keyframes have range names, whose offsets move when the ranges measured on the timeline do. */
	int ranged_keys;
	/* The shares of a progress timeline's range that the delay and the active time take, and what its events were last told. */
	double delay_share;
	double active_share;
	int told_phase;
	double told_iteration;
	/* animation-range's two edges: the style's, or the ones a script wrote (a bit of range_given each), which the style no longer changes. */
	struct css_range_edge range[2];
	unsigned char range_given;
	/* The playback rate a script wrote on a progress timeline, and the time it keeps at a rate of 0. */
	double progress_rate;
	double rate_time;
	unsigned char progress_rated;
	int direction;
	int backwards;
	int shown_phase;
	float shown_progress;
};

/*
 * The last change of the cascade's value of a property the page's script moves: the value before it (a copy), when its transition
 * started (seconds of the clock; it follows the clock while pending, until the next frame fixes it), how long it lasts from then
 * (delay and duration) and the number that tells it from the other changes.
 */
struct motion_script {
	uint16_t *from;
	size_t from_length;
	double start;
	double span;
	uint32_t serial;
	int pending;
};

/*
 * An animation a script gave an element (Element.animate): its number, the sheet whose first @keyframes rule its keyframes are, its
 * timing (as an animation of the style's, with no name and no timing function), the easing of its whole iteration, and its clock,
 * which the script sets (its start, or the time it is held at while it does not run).
 */
struct motion_scripted {
	uint32_t id;
	struct css_sheet *sheet;
	struct css_animation timing;
	const struct css_timing *easing;
	struct motion_clock clock;
};

/* A run of tokens the table keeps a copy of: the tokens and the units of their texts, in one piece. */
struct motion_tokens {
	struct css_token *items;
	size_t count;
};

/*
 * A registered custom property an element's transition names: its name (an atom), the syntax it mixes by, and the computed value the
 * cascade gave last (to), which a later change starts from.  While a transition of it runs, also the value it moves from, the one
 * before a change back (for the reversing shortening factor), its timing (run: one whose own values are unused; NULL when none
 * runs) and whether its time was over at a step of the table.
 */
struct motion_custom {
	struct vm_string *name;
	int syntax;
	int ended;
	struct motion_tokens from;
	struct motion_tokens to;
	struct motion_tokens back;
	struct motion_run *run;
};

/*
 * The element's record.  The animations' clocks, one for each name of the style's animation-name (anim_count of them, in its order),
 * the channels any of them gives a value now (anim_mask), and whether the style asked for animations in the computation under way
 * (anim_seen).  zoom is the zoom its values were taken under, the document's times the element's and its ancestors'
 * (css_style.zoom_eff; 0 before the first).
 *
 * The channels (MOTION_CHANNELS_ALL of them) are made only while the element needs them: a transition runs, an animation gives a
 * value, or the last computation found a value of a transition changed.  Without them, the style the cascade kept before holds the
 * values the cascade gave last, and moved tells what the last computation found changed (a bit each; known when moved_known).
 * looked is 1 once a computation looked at the element (that style is then taken as it is); idle that the last one showed the
 * cascade's values in every channel (the next one gives the channels back).  runs has the channels a transition may run on: every
 * one that has a run is in it, and one whose run ended may still be.  given is a copy of the style the cascade gave the last
 * computation that had channels (its bytes are compared, what it points to is not read; NULL when there was no memory), and
 * settled has the channels that computation left with nothing to do again for the same style (motion_note).  document is the
 * document the element was in when a script last gave it an animation.  held is 1 while the element is a root of its heap: an
 * element with a script's animation may be out of the document, where no removal tells the table that it goes, and the script
 * that would end the animation may be gone before it (motion_hold).
 */
struct motion_record {
	struct dom_element *element;
	/* The pseudo-element the record is of (CSS_PSEUDO_ELEMENT_BEFORE, _AFTER or _BACKDROP), or CSS_PSEUDO_ELEMENT_NONE for the element. */
	int pseudo;
	uint32_t born;
	float zoom;
	struct motion_channel *channel;
	struct css_motion_mask runs;
	struct css_style *given;
	struct css_motion_mask settled;
	struct css_motion_mask moved;
	int moved_known;
	int looked;
	int idle;
	struct motion_clock anim[CSS_ANIMATIONS];
	int anim_count;
	struct css_motion_mask anim_mask;
	/* Set while an animation of a pseudo-element gives a value of another property than its transform and those only painted (cleared with anim_mask). */
	int anim_unfollowed;
	int anim_seen;
	struct motion_script script[CSS_MOTION_SCRIPTS];
	struct motion_scripted *scripted;
	int scripted_count;
	const struct dom_document *document;
	int held;
	/* The transitions of registered custom properties that run. */
	struct motion_custom *customs;
	int custom_count;
};

/*
 * A name of a transition-property list and the channels it names (a name longer than any property's is not kept, and names none).
 * It depends on the name alone, so it never goes stale; the zeroed one is that of the empty name.
 */
struct motion_named {
	char name[CSS_TRANSITION_NAME];
	struct css_motion_mask mask;
};

/*
 * The table: open addressing on the element's address (a power of two of slots), a removal moving the ones behind it back.  The
 * animations whose values only turn take their next step together at turn_at (seconds of the clock; 0: none turned yet), and the
 * pace tells how long after the one before.  The transitions that went before their end are counted (cancels).
 */
struct css_motions {
	struct motion_record **slots;
	size_t capacity;
	size_t count;
	double (*clock)(void *context);
	void *clock_context;
	double turn_at;
	struct css_turn_pace turn_pace;
	/* Whether the last step was taken with none that turns known to be in sight (CSS_MOTIONS_SEEN_UNSURE). */
	int turn_unsure;
	uint32_t epoch;
	/* Monotonic style-change generation stamped onto newly started transitions. */
	uint32_t transition_generation;
	/* Monotonic revision bumped when animations or transitions change state (never 0). */
	uint32_t revision;
	/* The count of the serials of the changes the script moves (css_motions_script_change). */
	uint32_t serial;
	uint32_t cancels;
	/* How many records are of pseudo-elements. */
	size_t pseudo_count;
	/* How many animation clocks run along a scroll timeline, and who hears of each change of it. */
	unsigned timelines;
	void (*timelines_changed)(void *context, unsigned count);
	void *timelines_context;
	/* The number given last to a clock's timeline state. */
	uint32_t timeline_numbers;
	/* The page lays a view transition's tree out at every frame of its own: its pseudo-elements' animations mark no element. */
	int transition_framed;
	/* The names of the lists read lately, each in the slot of its hash (another name of the same slot takes it over). */
	struct motion_named named[MOTION_NAMED];
	/* The chunks of the table of kept calculations the values the table keeps may hold (they outlive the engines). */
	struct css_calc_holder calc_holder;
};

/* The transition a style asks of a property: the item of its lists that belongs to it, and whether it allows the discrete values. */
struct motion_item {
	int found;
	double duration;
	double delay;
	int discrete;
	const struct css_timing *timing;
};

/*
 * One entry in the temporary open-addressing map used by css_motions_list() to
 * assign pre-order DOM tree indices to target elements before sorting.
 */
struct motion_order_slot {
	const struct dom_node *node;
	uint32_t order;
};

/* The names of the properties, in the order of the channels. */
static const char *const motion_names[MOTION_LENGTH_FIRST] = {
	"transform", "translate", "scale", "opacity", "flex-grow", "flex-shrink", "order", "grid-template-columns", "grid-template-rows"
};

static unsigned motion_shape_lengths(const struct css_shape *shape);
static struct css_length *motion_shape_length(const struct css_shape *shape, unsigned index);
static struct css_shape *motion_shape_copy(const struct css_shape *from);
static void motion_mix_tracks(const struct motion_value *a, const struct motion_value *b, float t, struct css_calc_holder *holder, struct motion_value *out, struct motion_buffer *buffer);
static void motion_mix_minmax(const struct css_track *a, const struct css_track *b, float t, struct css_calc_holder *holder, struct css_track *out);
static void motion_mix_breadth(const struct css_track *a, const struct css_track *b, float t, struct css_calc_holder *holder, struct css_track *out);
static int motion_written_tracks(struct css_intern *intern, const struct motion_value *value, const char **declared);
static float motion_lerp(float a, float b, float t);
static struct css_length motion_mix_length_kept(const struct css_length *a, const struct css_length *b, float t, int nonnegative, struct css_calc_holder *holder);
static struct css_length *motion_image_sides(struct css_border_image *image, int which);
static int motion_image_alike(const struct motion_value *a, const struct motion_value *b, int which);
static void motion_image_mix(const struct motion_value *a, const struct motion_value *b, float t, int which, struct css_calc_holder *holder, struct motion_value *out);
static int motion_image_put(struct css_intern *intern, struct css_style *style, int which, const struct motion_value *value);
static int motion_contain_alike(const struct motion_value *a, const struct motion_value *b);
static void motion_contain_mix(const struct motion_value *a, const struct motion_value *b, float t, struct css_calc_holder *holder, struct motion_value *out);
static int motion_mask_axis(int channel);
static int motion_positions_count(const struct motion_value *a, const struct motion_value *b);
static int motion_positions_same(const struct motion_value *a, const struct motion_value *b);
static int motion_positions_alike(const struct motion_value *a, const struct motion_value *b);
static void motion_positions_mix(const struct motion_value *a, const struct motion_value *b, float t, struct css_calc_holder *holder, struct motion_value *out, struct motion_buffer *buffer);
static int motion_positions_put(struct css_intern *intern, struct css_style *style, int axis, const struct motion_value *value);
static int motion_mask_store(struct css_intern *intern, struct css_style *style, const struct css_mask_more *more);
static void motion_images_get(const struct css_style *style, struct motion_value *value);
static int motion_images_put(struct css_intern *intern, struct css_style *style, const struct motion_value *value);
static int motion_names_same(const struct css_name_lines *a, const struct css_name_lines *b);
static void motion_mix_shape(const struct motion_value *a, const struct motion_value *b, float t, struct css_calc_holder *holder, struct motion_value *out, struct motion_buffer *buffer);
static void motion_mix_offset_shape(const struct motion_value *a, const struct motion_value *b, float t, struct css_calc_holder *holder, struct motion_value *out, struct motion_buffer *buffer);
static void motion_scale_shape(struct motion_value *value, float ratio, const struct motion_value *near, struct css_calc_holder *holder);
static void motion_scale_length(struct css_length *length, float ratio, const struct css_length *near, struct css_calc_holder *holder);
static void motion_mix_rotate(const struct motion_value *a, const struct motion_value *b, float t, struct motion_value *out);
static void motion_style_color(int which, uint32_t color, int set, struct motion_value *value);
static void motion_style_color_get(const struct css_style *style, int which, struct motion_value *value);
static void motion_style_color_put(struct css_style *style, int which, const struct motion_value *value);
static uint32_t motion_serial_next(void);
static float motion_run_eased(const struct motion_run *run, double now);
static int motion_tokens_keep(struct motion_tokens *held, const struct css_token *tokens, size_t count);
static int motion_tokens_same(const struct css_token *held, size_t held_count, const struct css_token *tokens, size_t count);
static void motion_custom_clear(struct motion_custom *custom);
static void motion_custom_remove(struct motion_record *record, int index);
static void motion_customs_free(struct motion_record *record);
static int motion_custom_find(const struct motion_record *record, const struct vm_string *name);
static int motion_custom_over(const struct motion_run *run, double now);
static struct motion_record *motion_add(struct css_motions *motions, struct dom_element *element, int pseudo);
static int motion_tokens_fit(const struct css_token *tokens, size_t count);
static void motion_custom_drop(struct css_motions *motions, struct motion_record *record, int index);
static int motion_custom_rest(struct css_motions *motions, struct motion_record **record, struct dom_element *element, int index, const struct css_motion_custom *value);
static struct motion_item motion_custom_item(const struct css_style *style, const struct vm_string *name);
static int motion_custom_start(struct css_motions *motions, struct motion_record *record, int index, const struct css_motion_custom *value, const struct motion_item *item, const struct css_token *from, size_t from_count, double now);
static void motion_bump_revision(struct css_motions *motions);
static void motion_count_cancels(struct css_motions *motions, const struct motion_record *record);
static int motion_pseudo_transition(int pseudo);
static int motion_channels_take(struct css_calc_holder *holder, struct motion_record *record, const struct css_style *before, const struct css_style *style, const struct motion_item *items, int ticked);
static double motion_clock_span(const struct motion_clock *clock);
static double motion_clock_end_time(const struct motion_clock *clock);
static double motion_clock_elapsed(const struct motion_clock *clock, double now);
static double motion_clock_rate(const struct motion_clock *clock);
static double motion_clock_run(const struct motion_clock *clock, double now, double start);
static double motion_clock_origin(const struct motion_clock *clock, double now, double time);
static int motion_clock_finished(const struct motion_clock *clock, double elapsed, double end_time);
static double motion_clock_reported(const struct motion_clock *clock, double elapsed);
static int motion_clock_set_rate(struct motion_clock *clock, double now, double rate);
static double motion_clock_time(const struct motion_clock *clock, double now);
static int motion_clock_ticking(const struct motion_clock *clock);
static int motion_clock_show(const struct motion_clock *clock, double time, double span, float *progress);
static void motion_timeline_timing(const struct motion_clock *clock, int written, double iterations, double *delay, double *duration);
static void motion_timeline_share(struct motion_clock *clock, int written, double iterations, double delay, double duration);
static int motion_timeline_phase(const struct motion_clock *clock, double *iteration);
static void motion_timeline_retime(struct motion_clock *clock);
static void motion_timelines_count(struct css_motions *motions, int change);
static void motion_clock_release(struct css_motions *motions, struct motion_clock *clock);
static void motion_timelines_drop_tree(struct css_motions *motions, const struct dom_node *node);
static int motion_timeline_shows(const struct motion_clock *clock);
static int motion_timeline_moved(const struct css_timeline_state *before, const struct css_timeline_state *after);
static int motion_range_same(const struct css_range_edge *kept, const struct css_range_edge *edge);
static void motion_range_keep(struct css_range_edge *kept, const struct css_range_edge *edge);
static void motion_record_note(struct motion_record *record, int reshaped);
static double motion_run_elapsed(const struct motion_run *run, double now);
static void motion_fill_run_listed(const struct motion_record *record, int kind, const struct motion_run *run, double elapsed, struct css_motion_listed *item);
static void motion_fill_clock_listed(const struct motion_record *record, int kind, const struct motion_clock *clock, double now, struct css_motion_listed *item);
static double motion_timeline_start(const struct motion_clock *clock);
static double motion_clock_current(const struct motion_clock *clock, double now);
static int motion_clock_resolved(const struct motion_clock *clock);
static int motion_node_order(const struct dom_node *a, const struct dom_node *b);
static size_t motion_order_hash(const struct dom_node *node);
static struct motion_order_slot *motion_order_find(struct motion_order_slot *slots, size_t mask, const struct dom_node *node);
static void motion_order_walk(const struct dom_node *walk_root, struct motion_order_slot *slots, size_t mask, size_t distinct_count, uint32_t *assigned);
static int motion_ptr_compare(const void *left, const void *right);
static void motion_assign_tree_orders(const struct dom_node *root, struct wb_vector *out);
static int motion_listed_element_order(const struct css_motion_listed *a, const struct css_motion_listed *b);

static const char *
motion_name(
	int channel)
{
	if (channel >= MOTION_FIELD_FIRST)
		return motion_fields[channel - MOTION_FIELD_FIRST].name;
	return channel < MOTION_LENGTH_FIRST ? motion_names[channel] : motion_lengths[channel - MOTION_LENGTH_FIRST].name;
}

/* Whether a set has a channel. */
static int
motion_mask_has(
	const struct css_motion_mask *mask,
	int channel)
{
	return (mask->word[channel / 64] & ((uint64_t)1 << (channel % 64))) != 0;
}

/*
 * The first channel of a set that is channel or after it; MOTION_CHANNELS_ALL when there is none.  The walks of the running
 * transitions of every record go by it, as the channels of a record are too large to read them all for the few that run.
 */
static int
motion_mask_next(
	const struct css_motion_mask *mask,
	int channel)
{
	uint64_t rest;

	while (channel < MOTION_CHANNELS_ALL) {
		rest = mask->word[channel / 64] >> (channel % 64);
		if (rest == 0) {
			/* None in the rest of this word. */
			channel = (channel / 64 + 1) * 64;
			continue;
		}
		while ((rest & 1U) == 0) {
			rest >>= 1;
			channel++;
		}
		return channel;
	}
	return MOTION_CHANNELS_ALL;
}

/* Whether two sets have a channel in common (a set with itself: whether it has any). */
static int
motion_mask_meets(
	const struct css_motion_mask *mask,
	const struct css_motion_mask *other)
{
	int word;

	for (word = 0; word < CSS_MOTION_MASK_WORDS; word++) {
		if ((mask->word[word] & other->word[word]) != 0)
			return 1;
	}
	return 0;
}

/* The time a transition runs by: the page's clock when it gave one (seconds), else the monotonic clock. */
static double
motion_now(
	const struct css_motions *motions)
{
	if (motions->clock != NULL)
		return motions->clock(motions->clock_context);
	return (double)wb_os_monotonic_ns() / 1e9;
}

/* Frees the functions a value owns. */
static void
motion_value_clear(
	struct motion_value *value)
{
	free((void *)value->ops);
	free((void *)value->tracks);
	free((void *)value->track_names);
	free((void *)value->track_declared);
	free((void *)value->items);
	free((void *)value->shape);
	memset(value, 0, sizeof(*value));
}

/* Makes a holder hold the chunk of a length's kept calculation or mix (a length of another unit holds none). */
static void
motion_length_hold(
	const struct css_length *length,
	struct css_calc_holder *holder)
{
	if (length->unit == CSS_UNIT_CALC || length->unit == CSS_UNIT_CALC_MIX)
		css_calc_kept_hold((uint32_t)length->value, holder);
}

/*
 * Makes a holder hold the chunks of every kept calculation or mix a value has: its length, its translation, its edges, the
 * lengths of its functions and of its tracks.  An entry that nests others keeps them living itself.
 */
static void
motion_value_hold(
	const struct motion_value *value,
	struct css_calc_holder *holder)
{
	unsigned count;
	unsigned at;
	int index;

	motion_length_hold(&value->length, holder);
	motion_length_hold(&value->translate[0], holder);
	motion_length_hold(&value->translate[1], holder);
	for (index = 0; index < 4; index++)
		motion_length_hold(&value->edges[index], holder);
	for (index = 0; index < value->count; index++) {
		motion_length_hold(&value->ops[index].length[0], holder);
		motion_length_hold(&value->ops[index].length[1], holder);
	}
	/* The only lists of lengths are a mask's positions. */
	for (index = 0; value->item_size == sizeof(struct css_length) && index < value->item_count; index++)
		motion_length_hold(&((const struct css_length *)value->items)[index], holder);
	for (index = 0; index < value->track_count; index++) {
		motion_length_hold(&value->tracks[index].size, holder);
		motion_length_hold(&value->tracks[index].minimum, holder);
		motion_length_hold(&value->tracks[index].computed_maximum, holder);
	}
	if (value->shape == NULL)
		return;
	count = motion_shape_lengths(value->shape);
	for (at = 0; at < count; at++)
		motion_length_hold(motion_shape_length(value->shape, at), holder);
}

/* Makes a value of its own (the functions copied) from another, which may borrow; ENOMEM leaves it as it was. */
static int
motion_keep(
	struct motion_value *to,
	const struct motion_value *from,
	struct css_calc_holder *holder)
{
	struct css_transform_op *copy;
	struct css_track *tracks;
	struct css_shape *shape;
	void *items;
	char *declared;
	struct css_name_lines *names;
	size_t bytes;

	/* The kept calculations the value holds live while the table keeps it (css_motions_rehold holds them again). */
	motion_value_hold(from, holder);

	copy = NULL;
	if (from->count > 0) {
		copy = malloc((size_t)from->count * sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, from->ops, (size_t)from->count * sizeof(*copy));
	}
	tracks = NULL;
	if (from->track_count > 0) {
		tracks = malloc((size_t)from->track_count * sizeof(*tracks));
		if (tracks == NULL) {
			free(copy);
			return ENOMEM;
		}
		memcpy(tracks, from->tracks, (size_t)from->track_count * sizeof(*tracks));
	}
	items = NULL;
	if (from->item_count > 0) {
		items = malloc((size_t)from->item_count * from->item_size);
		if (items == NULL) {
			free(copy);
			free(tracks);
			return ENOMEM;
		}
		memcpy(items, from->items, (size_t)from->item_count * from->item_size);
	}
	shape = NULL;
	if (from->shape != NULL) {
		shape = motion_shape_copy(from->shape);
		if (shape == NULL) {
			free(copy);
			free(tracks);
			free(items);
			return ENOMEM;
		}
	}
	declared = NULL;
	if (from->track_declared != NULL) {
		declared = strdup(from->track_declared);
		if (declared == NULL) {
			free(copy);
			free(tracks);
			free(items);
			free(shape);
			return ENOMEM;
		}
	}
	names = NULL;
	if (from->track_names != NULL) {
		bytes = sizeof(*names) + (size_t)from->track_names->count * sizeof(names->lines[0]);
		names = malloc(bytes);
		if (names == NULL) {
			free(copy);
			free(tracks);
			free(items);
			free(shape);
			free(declared);
			return ENOMEM;
		}
		memcpy(names, from->track_names, bytes);
	}
	free((void *)to->ops);
	free((void *)to->tracks);
	free((void *)to->track_names);
	free((void *)to->track_declared);
	free((void *)to->items);
	free((void *)to->shape);
	*to = *from;
	to->track_names = names;
	to->track_declared = declared;
	to->ops = copy;
	to->tracks = tracks;
	to->items = items;
	to->shape = shape;
	to->offset_path_ptr = NULL;
	if (to->offset_path.kind == CSS_OFFSET_SHAPE)
		to->offset_path.shape = to->shape;
	if (to->keyword == CSS_OFFSET_PATH_DATA && to->item_size == 1U) {
		memset(&to->offset_path, 0, sizeof(to->offset_path));
		to->offset_path.kind = CSS_OFFSET_PATH_DATA;
		to->offset_path.box = to->set;
		to->offset_path.data = to->items;
	} else if (to->keyword == CSS_OFFSET_RAY) {
		memset(&to->offset_path, 0, sizeof(to->offset_path));
		to->offset_path.kind = CSS_OFFSET_RAY;
		to->offset_path.box = to->set;
		to->offset_path.angle = to->number;
		to->offset_path.size = to->own;
		to->offset_path.contain = to->current;
		to->offset_path.at_given = to->whole != 0.0 ? 1 : 0;
		if (to->offset_path.at_given) {
			to->offset_path.at[0] = to->edges[0];
			to->offset_path.at[1] = to->edges[1];
		}
	}
	return 0;
}

/* Frees a transition. */
static void
motion_run_free(
	struct motion_run *run)
{
	if (run == NULL)
		return;
	motion_value_clear(&run->from);
	motion_value_clear(&run->to);
	motion_value_clear(&run->back);
	free(run);
}

/* Frees the channels of a record (it keeps none then). */
static void
motion_channels_free(
	struct motion_record *record)
{
	int index;

	if (record->channel == NULL)
		return;
	for (index = 0; index < MOTION_CHANNELS_ALL; index++) {
		motion_value_clear(&record->channel[index].last);
		motion_run_free(record->channel[index].run);
	}
	free(record->channel);
	record->channel = NULL;
	memset(&record->runs, 0, sizeof(record->runs));
	free(record->given);
	record->given = NULL;
	memset(&record->settled, 0, sizeof(record->settled));
}

/*
 * Notes in a record's sets what a computation left on a channel: whether a transition runs, and whether the channel is settled.
 * It is when it has the cascade's value, which was no change, and no transition or animation: the same value changes nothing in
 * it, nor in the style.  One with a list never is, as the bytes of a style tell only where its list is; nor one whose
 * computation failed (error), as it may hold the value before.
 */
static void
motion_note(
	struct motion_record *record,
	int kind,
	int error)
{
	const struct motion_channel *channel;
	uint64_t bit;

	channel = &record->channel[kind];
	bit = (uint64_t)1 << (kind % 64);
	record->runs.word[kind / 64] &= ~bit;
	record->settled.word[kind / 64] &= ~bit;
	if (channel->run != NULL)
		record->runs.word[kind / 64] |= bit;
	else if (error == 0 && !channel->animated && channel->has_last && channel->moved == 0 &&
	    channel->last.count <= 0 && channel->last.track_count <= 0 && channel->last.item_count <= 0 &&
	    motion_field_kind(kind) != MOTION_FIELD_OFFSET_PATH && motion_field_kind(kind) != MOTION_FIELD_SHAPE)
		record->settled.word[kind / 64] |= bit;
}

/* Takes the style the cascade gave a record with channels: no channel is settled any more when it is another than the last one. */
static void
motion_given(
	struct motion_record *record,
	const struct css_style *style)
{
	if (record->given != NULL && memcmp(record->given, style, sizeof(*style)) == 0)
		return;
	memset(&record->settled, 0, sizeof(record->settled));
	if (record->given == NULL)
		record->given = malloc(sizeof(*record->given));
	if (record->given != NULL)
		memcpy(record->given, style, sizeof(*style));
}

/* Keeps the element of a record alive, or lets it go; ENOMEM when it cannot be kept. */
static int
motion_hold(
	struct motion_record *record,
	int hold)
{
	struct vm_heap *heap;
	int error;

	if (record->held == hold)
		return 0;
	heap = record->element->node.document->heap;
	if (hold) {
		error = vm_heap_add_root(heap, (struct vm_cell **)&record->element);
		if (error != 0)
			return error;
	} else {
		vm_heap_remove_root(heap, (struct vm_cell **)&record->element);
	}
	record->held = hold;
	return 0;
}

/* Frees a record. */
static void
motion_record_free(
	struct motion_record *record)
{
	int index;

	motion_channels_free(record);
	motion_customs_free(record);
	for (index = 0; index < record->anim_count; index++) {
		free(record->anim[index].name);
		free(record->anim[index].timeline);
	}
	for (index = 0; index < CSS_MOTION_SCRIPTS; index++)
		free(record->script[index].from);
	for (index = 0; index < record->scripted_count; index++)
		css_sheet_destroy(record->scripted[index].sheet);
	if (record->scripted_count != 0)
		record->element->animation_scripted = 0;
	(void)motion_hold(record, 0);
	free(record->scripted);
	free(record);
}

/* The clock of an element's animation by its number (CSS_ANIMATIONS and after: the script's); NULL for none. */
static struct motion_clock *
motion_clock_at(
	const struct motion_record *record,
	int index)
{
	struct motion_clock *clock;

	if (record == NULL || index < 0)
		return NULL;
	if (index >= CSS_ANIMATIONS) {
		index -= CSS_ANIMATIONS;
		return index < record->scripted_count ? &record->scripted[index].clock : NULL;
	}
	if (index >= record->anim_count)
		return NULL;
	clock = (struct motion_clock *)&record->anim[index];
	return clock->name != NULL ? clock : NULL;
}

/* Whether any change a record keeps of a property the script moves still has its transition to run, or waits for its first frame. */
static int
motion_script_live(
	const struct motion_record *record,
	double now)
{
	const struct motion_script *script;
	int index;

	for (index = 0; index < CSS_MOTION_SCRIPTS; index++) {
		script = &record->script[index];
		if (script->serial != 0U && (script->pending || now - script->start < script->span))
			return 1;
	}
	return 0;
}

/* An order or a z-index: the nearest integer (a half goes up), held within an int. */
static int
motion_z_index_round(double number)
{
	if (isnan(number))
		return 0;
	number = floor(number + 0.5);
	if (number >= (double)INT_MAX)
		return INT_MAX;
	if (number <= (double)INT_MIN)
		return INT_MIN;
	return (int)number;
}

/* How many items of a list a style has, held to what it keeps. */
static int
motion_count(
	int count,
	int most)
{
	return count < 0 ? 0 : (count > most ? most : count);
}

/*
 * Gives a value one of the inherited colors as a style keeps it, a color and whether it is set: caret-color and accent-color
 * that are not set are auto, which only changes at once, and -webkit-text-fill-color and -webkit-text-stroke-color that are
 * not set are currentcolor.
 */
static void
motion_style_color(
	int which,
	uint32_t color,
	int set,
	struct motion_value *value)
{
	value->color = color;
	value->current = 0;
	value->keyword = 0;
	if (!set && (which == MOTION_STYLE_CARET || which == MOTION_STYLE_ACCENT)) {
		value->keyword = 1;
		return;
	}
	if (!set || color == CSS_CURRENT_COLOR)
		value->current = 1;
}

/* Gives a value the color of MOTION_FIELD_STYLE_COLOR that a style shows. */
static void
motion_style_color_get(
	const struct css_style *style,
	int which,
	struct motion_value *value)
{
	switch (which) {
	case MOTION_STYLE_CARET:
		motion_style_color(which, style->caret_color, style->caret_set, value);
		break;
	case MOTION_STYLE_ACCENT:
		motion_style_color(which, style->accent_color, style->accent_set, value);
		break;
	case MOTION_STYLE_TEXT_FILL:
		motion_style_color(which, style->text_fill_color, style->text_fill_set, value);
		break;
	case MOTION_STYLE_TEXT_STROKE:
		motion_style_color(which, style->text_stroke_color, style->text_stroke_set, value);
		break;
	default:
		value->color = style->column_rule_color;
		value->current = (int)((style->current_colors >> MOTION_COLUMN_RULE_CURRENT) & 1U);
		break;
	}
}

/* Writes a value's color of MOTION_FIELD_STYLE_COLOR into a style, currentcolor and auto kept as the style keeps them. */
static void
motion_style_color_put(
	struct css_style *style,
	int which,
	const struct motion_value *value)
{
	uint32_t color;
	int set;

	/* auto is no color; currentcolor is kept as the keyword. */
	color = value->color;
	set = 1;
	if (value->keyword != 0) {
		color = 0U;
		set = 0;
	} else if (value->current && which != MOTION_STYLE_COLUMN_RULE) {
		color = CSS_CURRENT_COLOR;
		if (which == MOTION_STYLE_TEXT_FILL || which == MOTION_STYLE_TEXT_STROKE)
			set = 0;
	}

	/* Each color where the style keeps it. */
	switch (which) {
	case MOTION_STYLE_CARET:
		style->caret_color = color;
		style->caret_set = set;
		break;
	case MOTION_STYLE_ACCENT:
		style->accent_color = color;
		style->accent_set = set;
		break;
	case MOTION_STYLE_TEXT_FILL:
		style->text_fill_color = color;
		style->text_fill_set = set;
		break;
	case MOTION_STYLE_TEXT_STROKE:
		style->text_stroke_color = color;
		style->text_stroke_set = set;
		break;
	default:
		/* The layout and the paint read the color itself: currentcolor is told by its bit. */
		style->column_rule_color = color;
		if (value->current)
			style->current_colors |= 1U << MOTION_COLUMN_RULE_CURRENT;
		else
			style->current_colors &= ~(1U << MOTION_COLUMN_RULE_CURRENT);
		break;
	}
}

/* The value of a property in a style (borrowing its functions). */
static void
motion_get(
	const struct css_style *style,
	int channel,
	struct motion_value *value)
{
	const struct motion_field *field;
	struct css_border_image image;
	int kind;
	int bit;

	memset(value, 0, sizeof(*value));
	value->scale[0] = 1.0f;
	value->scale[1] = 1.0f;
	value->scale[2] = 1.0f;
	value->translate[0].unit = CSS_UNIT_PX;
	value->translate[1].unit = CSS_UNIT_PX;
	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		value->ops = style->transform_ops;
		value->count = style->transform_op_count;
		value->set = style->transform_set;
		break;
	case CSS_MOTION_TRANSLATE:
		if ((style->transform_own & CSS_OWN_TRANSLATE) != 0) {
			value->own = CSS_OWN_TRANSLATE;
			value->translate[0] = style->translate_own[0];
			value->translate[1] = style->translate_own[1];
			value->translate_z = style->translate_own_z;
		}
		break;
	case CSS_MOTION_SCALE:
		if ((style->transform_own & CSS_OWN_SCALE) != 0) {
			value->own = CSS_OWN_SCALE;
			memcpy(value->scale, style->scale_own, sizeof(value->scale));
		}
		break;
	case MOTION_OPACITY:
		value->opacity = style->opacity;
		break;
	case MOTION_FLEX_GROW:
		value->number = style->flex_grow;
		break;
	case MOTION_FLEX_SHRINK:
		value->number = style->flex_shrink;
		break;
	case MOTION_ORDER:
		value->whole = (double)style->order;
		break;
	case MOTION_GRID_COLUMNS:
		/* A list with an automatic repeat or a subgrid's changes at once (keyword). */
		value->tracks = style->columns;
		value->track_count = style->column_count;
		value->track_names = style->column_names;
		value->track_repeat = style->column_repeat;
		value->track_declared = style->column_declared;
		value->keyword = style->column_repeat.length > 0 || style->column_subgrid != NULL;
		break;
	case MOTION_GRID_ROWS:
		value->tracks = style->rows;
		value->track_count = style->row_count;
		value->track_names = style->row_names;
		value->track_repeat = style->row_repeat;
		value->track_declared = style->row_declared;
		value->keyword = style->row_repeat.length > 0 || style->row_subgrid != NULL;
		break;
	default:
		if (channel >= MOTION_FIELD_FIRST) {
			field = &motion_fields[channel - MOTION_FIELD_FIRST];
			switch (field->kind) {
			case MOTION_FIELD_BORDER_WIDTH:
				value->number = style->border_width_cascaded[field->side];
				break;
			case MOTION_FIELD_OUTLINE_WIDTH:
				value->number = style->outline_width_cascaded;
				break;
			case MOTION_FIELD_OUTLINE_OFFSET:
				value->number = style->outline_offset;
				break;
			case MOTION_FIELD_BORDER_COLOR:
				value->color = style->border_color[field->side];
				value->current = (int)((style->current_colors >> field->side) & 1U);
				break;
			case MOTION_FIELD_Z_INDEX:
				value->whole = (double)style->z_index;
				value->keyword = style->z_index_auto;
				break;
			case MOTION_FIELD_DECORATION_COLOR:
				value->color = style->text_decoration_color;
				value->current = style->text_decoration_current_color;
				break;
			case MOTION_FIELD_EMPHASIS_COLOR:
				value->color = style->text_emphasis_color;
				value->current = style->text_emphasis_current_color;
				break;
			case MOTION_FIELD_COLOR:
				value->color = style->color;
				break;
			case MOTION_FIELD_BACKGROUND_COLOR:
				value->color = style->background_color;
				value->current = (int)((style->current_colors >> MOTION_BACKGROUND_CURRENT) & 1U);
				break;
			case MOTION_FIELD_PAINT:
				/* none (1) and a paint server (2) only change at once; currentcolor is the color (each user resolves it). */
				kind = field->side == MOTION_SVG_FILL ? style->fill_kind : style->stroke_kind;
				value->color = field->side == MOTION_SVG_FILL ? style->fill_color : style->stroke_color;
				value->current = kind == CSS_PAINT_CURRENT;
				if ((field->side == MOTION_SVG_FILL ? style->fill_url : style->stroke_url) != NULL)
					value->keyword = 2;
				else if (kind == CSS_PAINT_NONE)
					value->keyword = 1;
				break;
			case MOTION_FIELD_SVG_COLOR:
				memcpy(&value->color, (const char *)style + motion_svg_color_at(field->side, &bit), sizeof(value->color));
				value->current = (int)((style->current_colors >> bit) & 1U);
				break;
			case MOTION_FIELD_SVG_OPACITY:
				memcpy(&value->number, (const char *)style + motion_svg_opacity_at(field->side), sizeof(value->number));
				break;
			case MOTION_FIELD_MITER_LIMIT:
				value->number = style->stroke_miterlimit;
				break;
			case MOTION_FIELD_FONT_SIZE:
				value->number = style->font_size;
				break;
			case MOTION_FIELD_FONT_WEIGHT:
				value->number = (float)style->font_weight;
				break;
			case MOTION_FIELD_LINES:
				value->number = (float)(field->side == 0 ? style->orphans : style->widows);
				break;
			case MOTION_FIELD_BOX_SHADOWS:
				value->items = style->shadows;
				value->item_count = style->shadows != NULL ? motion_count(style->shadow_count, CSS_SHADOWS) : 0;
				value->item_size = sizeof(struct css_shadow);
				value->item_current = style->current_shadows;
				break;
			case MOTION_FIELD_TEXT_SHADOWS:
				value->items = style->text_shadows;
				value->item_count = motion_count(style->text_shadow_count, CSS_SHADOWS);
				value->item_size = sizeof(struct css_shadow);
				break;
			case MOTION_FIELD_FILTERS:
				/* filter (side 0) or backdrop-filter (side 1). */
				if (field->side == 0) {
					value->items = style->filters;
					value->item_count = style->filters != NULL ? motion_count(style->filter_count, CSS_FILTERS) : 0;
					value->item_current = style->current_filters;
				} else {
					value->items = style->backdrop_filters;
					value->item_count = style->backdrop_filters != NULL ? motion_count(style->backdrop_filter_count, CSS_FILTERS) : 0;
					value->item_current = style->current_backdrops;
				}
				value->item_size = sizeof(struct css_filter);
				break;
			case MOTION_FIELD_COLUMN_COUNT:
				/* auto (0) does not move (a keyword). */
				value->number = (float)style->multicol_count;
				value->keyword = style->multicol_count == 0;
				break;
			case MOTION_FIELD_BORDER_IMAGE:
				/* The four sides of one longhand, and the slice's fill. */
				css_border_image_get(style, &image);
				memcpy(value->edges, motion_image_sides(&image, field->side), sizeof(value->edges));
				if (field->side == MOTION_IMAGE_SLICE)
					value->whole = (double)image.fill;
				break;
			case MOTION_FIELD_FONT_ADJUST:
				/* What it measures (none: 0) and the ratio. */
				value->keyword = style->font_adjust_metric;
				value->number = style->font_adjust;
				break;
			case MOTION_FIELD_CONTAIN_SIZE:
				/* The width or the height, and whether auto goes before it. */
				value->length = style->contain_intrinsic[field->side];
				value->keyword = style->contain_intrinsic_auto[field->side];
				break;
			case MOTION_FIELD_CLIP:
				/* auto (not a rectangle) changes at once. */
				value->keyword = !style->clip_rect;
				if (style->clip_rect)
					memcpy(value->edges, style->clip_edges, sizeof(value->edges));
				break;
			case MOTION_FIELD_COLUMN_WIDTH:
				/* auto (0) does not move (a keyword). */
				value->number = style->multicol_width;
				value->keyword = style->multicol_width <= 0.0f;
				break;
			case MOTION_FIELD_RADIUS:
				/* The horizontal radius, then the vertical one. */
				value->edges[0] = style->radius[field->side][0];
				value->edges[1] = style->radius[field->side][1];
				break;
			case MOTION_FIELD_LAYER_POS:
				/*
				 * A mask's axis is every layer's position (its list may be longer than the images'); a background of several
				 * layers keeps its lists in background_more and does not transition here.
				 */
				if (field->side < 2) {
					if (style->mask_more != NULL) {
						value->items = style->mask_more->position[field->side];
						value->item_count = style->mask_more->count[CSS_MASK_LIST_POSITION_X + field->side];
					} else {
						value->items = &style->mask_position[field->side];
						value->item_count = 1;
					}
					value->item_size = sizeof(struct css_length);
				} else {
					if (style->background_more != NULL)
						value->keyword = 1;
					else
						value->length = style->background_position[field->side - 2];
				}
				break;
			case MOTION_FIELD_LAYER_SIZE:
				/* Single-layer mask-size or background-size (keyword plus width and height); -1 marks multi-layer. */
				if (field->side == 0) {
					if (style->mask_more != NULL) {
						value->keyword = -1;
					} else {
						value->keyword = style->mask_size_keyword;
						value->edges[0] = style->mask_size[0];
						value->edges[1] = style->mask_size[1];
					}
				} else {
					if (style->background_more != NULL) {
						value->keyword = -1;
					} else {
						value->keyword = style->background_size_keyword;
						value->edges[0] = style->background_size[0];
						value->edges[1] = style->background_size[1];
					}
				}
				break;
			case MOTION_FIELD_MASK_REPEAT:
				/* Discrete single-layer mask-repeat; multi-layer masks keep repeat in mask_more. */
				if (style->mask_more != NULL) {
					value->keyword = -1;
				} else {
					value->whole = (double)style->mask_repeat_axes;
					value->keyword = 1;
				}
				break;
			case MOTION_FIELD_MASK_IMAGE:
				motion_images_get(style, value);
				break;
			case MOTION_FIELD_ORIGIN:
				/* Two-axis position/origin, plus the z offset for transform-origin or keyword for offset-anchor/position. */
				if (field->side == 0) {
					value->edges[0] = style->object_position[0];
					value->edges[1] = style->object_position[1];
				} else if (field->side == 1) {
					value->edges[0] = style->transform_origin[0];
					value->edges[1] = style->transform_origin[1];
					value->number = style->transform_origin_z;
				} else if (field->side == 2) {
					value->edges[0] = style->perspective_origin[0];
					value->edges[1] = style->perspective_origin[1];
				} else if (field->side == 3) {
					if (!style->offset_anchor_set) {
						value->keyword = 1;
					} else {
						value->edges[0] = style->offset_anchor[0];
						value->edges[1] = style->offset_anchor[1];
					}
				} else {
					if (style->offset_position_kind != 2) {
						value->keyword = style->offset_position_kind + 1;
					} else {
						value->edges[0] = style->offset_position[0];
						value->edges[1] = style->offset_position[1];
					}
				}
				break;
			case MOTION_FIELD_SHAPE:
				/* clip-path (side 0), which may be a url() in place of a shape, or shape-outside (side 1). */
				value->shape = field->side == 0 ? style->clip_shape : style->shape_outside;
				value->url = field->side == 0 ? style->clip_url : NULL;
				value->keyword = value->shape == NULL ? 1 : 0;
				if (value->url != NULL) {
					value->shape = NULL;
					value->keyword = MOTION_SHAPE_URL;
				}
				break;
			case MOTION_FIELD_ROTATE:
				if ((style->transform_own & CSS_OWN_ROTATE) != 0) {
					value->own = CSS_OWN_ROTATE;
					memcpy(value->turn, style->rotate_own, sizeof(value->turn));
				}
				break;
			case MOTION_FIELD_OFFSET_ROTATE:
				value->whole = style->offset_rotate_fixed ? 1.0 : 0.0;
				value->number = style->offset_rotate;
				break;
			case MOTION_FIELD_OFFSET_PATH:
				if (style->offset_path == NULL) {
					value->keyword = 0;
				} else if (style->offset_path->kind == CSS_OFFSET_PATH_DATA && style->offset_path->data != NULL) {
					value->keyword = CSS_OFFSET_PATH_DATA;
					value->set = style->offset_path->box;
					value->items = style->offset_path->data;
					value->item_count = (int)(strlen(style->offset_path->data) + 1U);
					value->item_size = 1U;
					value->offset_path_ptr = style->offset_path;
					memset(&value->offset_path, 0, sizeof(value->offset_path));
					value->offset_path.kind = CSS_OFFSET_PATH_DATA;
					value->offset_path.box = style->offset_path->box;
					value->offset_path.data = style->offset_path->data;
				} else if (style->offset_path->kind == CSS_OFFSET_RAY) {
					value->keyword = CSS_OFFSET_RAY;
					value->set = style->offset_path->box;
					value->number = style->offset_path->angle;
					value->own = style->offset_path->size;
					value->current = style->offset_path->contain;
					value->whole = style->offset_path->at_given ? 1.0 : 0.0;
					value->offset_path_ptr = style->offset_path;
					memset(&value->offset_path, 0, sizeof(value->offset_path));
					value->offset_path.kind = CSS_OFFSET_RAY;
					value->offset_path.box = style->offset_path->box;
					value->offset_path.angle = style->offset_path->angle;
					value->offset_path.size = style->offset_path->size;
					value->offset_path.contain = style->offset_path->contain;
					value->offset_path.at_given = style->offset_path->at_given;
					if (style->offset_path->at_given) {
						value->edges[0] = style->offset_path->at[0];
						value->edges[1] = style->offset_path->at[1];
						value->offset_path.at[0] = style->offset_path->at[0];
						value->offset_path.at[1] = style->offset_path->at[1];
					}
				} else if (style->offset_path->kind == CSS_OFFSET_SHAPE || style->offset_path->kind == CSS_OFFSET_BOX ||
				    style->offset_path->kind == CSS_OFFSET_URL) {
					/* A basic shape, a box alone or a url(), with the whole descriptor. */
					value->keyword = style->offset_path->kind;
					value->set = style->offset_path->box;
					value->shape = style->offset_path->shape;
					value->url = style->offset_path->url;
					value->offset_path_ptr = style->offset_path;
					memset(&value->offset_path, 0, sizeof(value->offset_path));
					value->offset_path.kind = style->offset_path->kind;
					value->offset_path.box = style->offset_path->box;
					value->offset_path.shape = style->offset_path->shape;
					value->offset_path.url = style->offset_path->url;
				} else {
					value->keyword = -1;
				}
				break;
			case MOTION_FIELD_KEYWORD:
				/* A keyword never mixes: it moves only by a transition that allows the discrete values. */
				memcpy(&kind, (const char *)style + field->side, sizeof(kind));
				value->whole = (double)kind;
				value->keyword = 1;
				break;
			case MOTION_FIELD_VISIBILITY:
				/*
				 * visibility moves when one of its values is visible (motion_interpolable).
				 * collapse is encoded as 2 so it stays distinct from hidden (1) during transitions.
				 */
				if (style->visibility == 0)
					value->whole = 0.0;
				else if (style->visibility_collapse != 0)
					value->whole = 2.0;
				else
					value->whole = 1.0;
				value->keyword = 0;
				break;
			case MOTION_FIELD_CONTENT_VISIBILITY:
				/* Moves only with allow-discrete; transitions with hidden (2) hold the non-hidden value across (0, 1). */
				value->whole = (double)style->content_visibility;
				value->keyword = 1;
				break;
			case MOTION_FIELD_DISPLAY:
				value->whole = (double)css_style_display(style);
				value->keyword = 1;
				break;
			case MOTION_FIELD_STYLE_COLOR:
				motion_style_color_get(style, field->side, value);
				break;
			case MOTION_FIELD_STYLE_PIXELS:
				if (field->side == MOTION_STYLE_RULE_WIDTH)
					value->number = style->column_rule_width;
				else
					value->number = style->border_spacing[field->side];
				break;
			case MOTION_FIELD_STRETCH:
				value->number = style->font_stretch;
				break;
			case MOTION_FIELD_ASPECT:
				/* The ratio, whether auto goes with it; a box of no ratio (auto alone, or a side of 0) only changes at once. */
				value->number = style->aspect_ratio;
				value->whole = (double)style->aspect_auto;
				value->keyword = !(style->aspect_ratio > 0.0f) || isinf(style->aspect_ratio);
				break;
			case MOTION_FIELD_KIND_LENGTH:
				/* A length, or a keyword (one more than the style's). */
				if (field->side == MOTION_KIND_THICKNESS) {
					if (style->text_decoration_thickness_kind == MOTION_THICKNESS_LENGTH)
						value->length = style->text_decoration_thickness;
					else
						value->keyword = style->text_decoration_thickness_kind + 1;
				} else {
					if (style->vertical_align == CSS_VALIGN_LENGTH)
						value->length = style->vertical_offset;
					else
						value->keyword = style->vertical_align + 1;
				}
				break;
			default:
				value->color = style->outline_color;
				value->current = (int)((style->current_colors >> MOTION_OUTLINE_CURRENT) & 1U);
				break;
			}
			break;
		}
		memcpy(&value->length, (const char *)style + motion_lengths[channel - MOTION_LENGTH_FIRST].offset, sizeof(value->length));
		break;
	}
}

/*
 * Makes a value motion_get read of an inherited property the one its transitions go to: the style's value without what running
 * transitions show (an inherited value's parent's after-change value; css_style.color_target, font_size_target, svg_target,
 * text_target, orphans_target and widows_target).  A paint server is the cascade's, as no transition runs to it.
 */
static void
motion_target(
	const struct css_style *style,
	int channel,
	struct motion_value *value)
{
	const struct motion_field *field;
	size_t offset;
	int kind;

	if (channel >= MOTION_LENGTH_FIRST && channel < MOTION_FIELD_FIRST) {
		offset = motion_lengths[channel - MOTION_LENGTH_FIRST].offset;
		if (offset == offsetof(struct css_style, stroke_width))
			value->length = style->svg_target.stroke_width;
		else if (offset == offsetof(struct css_style, line_height))
			value->length = style->text_target.line_height;
		else if (offset == offsetof(struct css_style, text_indent))
			value->length = style->text_target.text_indent;
		else if (offset == offsetof(struct css_style, letter_spacing))
			value->length = style->text_target.letter_spacing;
		else if (offset == offsetof(struct css_style, word_spacing))
			value->length = style->text_target.word_spacing;
		else if (offset == offsetof(struct css_style, text_underline_offset))
			value->length = style->text_target.text_underline_offset;
		else if (offset == offsetof(struct css_style, tab_size))
			value->length = style->text_target.tab_size;
		else if (offset == offsetof(struct css_style, stroke_dashoffset))
			value->length = style->svg_target.stroke_dashoffset;
		return;
	}
	if (channel < MOTION_FIELD_FIRST)
		return;
	field = &motion_fields[channel - MOTION_FIELD_FIRST];
	switch (field->kind) {
	case MOTION_FIELD_COLOR:
		value->color = style->color_target;
		break;
	case MOTION_FIELD_FONT_SIZE:
		value->number = style->font_size_target;
		break;
	case MOTION_FIELD_FONT_WEIGHT:
		value->number = style->text_target.font_weight;
		break;
	case MOTION_FIELD_FONT_ADJUST:
		value->keyword = style->text_target.font_adjust_metric;
		value->number = style->text_target.font_adjust;
		break;
	case MOTION_FIELD_PAINT:
		if (value->keyword == 2)
			break;
		kind = field->side == MOTION_SVG_FILL ? style->svg_target.fill_kind : style->svg_target.stroke_kind;
		value->color = field->side == MOTION_SVG_FILL ? style->svg_target.fill_color : style->svg_target.stroke_color;
		value->current = kind == CSS_PAINT_CURRENT;
		value->keyword = kind == CSS_PAINT_NONE ? 1 : 0;
		break;
	case MOTION_FIELD_SVG_OPACITY:
		if (field->side == MOTION_SVG_FILL)
			value->number = style->svg_target.fill_opacity;
		else if (field->side == MOTION_SVG_STROKE)
			value->number = style->svg_target.stroke_opacity;
		break;
	case MOTION_FIELD_MITER_LIMIT:
		value->number = style->svg_target.stroke_miterlimit;
		break;
	case MOTION_FIELD_LINES:
		value->number = (float)(field->side == 0 ? style->orphans_target : style->widows_target);
		break;
	case MOTION_FIELD_STYLE_COLOR:
		/* column-rule-color is not inherited. */
		if (field->side == MOTION_STYLE_CARET)
			motion_style_color(field->side, style->text_target.caret_color, style->text_target.caret_set, value);
		else if (field->side == MOTION_STYLE_ACCENT)
			motion_style_color(field->side, style->text_target.accent_color, style->text_target.accent_set, value);
		else if (field->side == MOTION_STYLE_TEXT_FILL)
			motion_style_color(field->side, style->text_target.text_fill_color, style->text_target.text_fill_set, value);
		else if (field->side == MOTION_STYLE_TEXT_STROKE)
			motion_style_color(field->side, style->text_target.text_stroke_color, style->text_target.text_stroke_set, value);
		break;
	case MOTION_FIELD_STYLE_PIXELS:
		if (field->side != MOTION_STYLE_RULE_WIDTH)
			value->number = style->text_target.border_spacing[field->side];
		break;
	case MOTION_FIELD_STRETCH:
		value->number = style->text_target.font_stretch;
		break;
	default:
		break;
	}
}

/*
 * Writes an offset-path's value into a style, as a value the engine's shared table keeps (without an intern the style borrows
 * the value's own); a shape or url() the cascade gave is left.  Returns 0, or ENOMEM, leaving the style as it was.
 */
static int
motion_put_offset_path(
	struct css_intern *intern,
	struct css_style *style,
	const struct motion_value *value)
{
	const struct css_offset_path *kept;
	const struct css_shape *kept_shape;
	const char *kept_data;
	struct css_offset_path path;
	int error;

	/* A value the motions do not hold is the cascade's. */
	if (value->keyword < 0)
		return 0;
	if (value->keyword == 0) {
		style->offset_path = NULL;
		return 0;
	}

	/* A style of no table borrows the value's own. */
	if (intern == NULL) {
		style->offset_path = &value->offset_path;
		if (value->offset_path_ptr != NULL)
			style->offset_path = value->offset_path_ptr;
		return 0;
	}

	/* Zeroed first, for the comparison of kept values. */
	memset(&path, 0, sizeof(path));
	path.kind = value->keyword;
	path.box = value->set;
	if (value->keyword == CSS_OFFSET_PATH_DATA) {
		/* The text is kept first, as the descriptor points at it. */
		if (value->items == NULL || value->item_count <= 0)
			return 0;
		error = css_intern_offset_data(intern, value->items, (size_t)(value->item_count - 1), &kept_data);
		if (error != 0)
			return error;
		path.data = kept_data;
	} else if (value->keyword == CSS_OFFSET_RAY) {
		path.angle = value->number;
		path.size = value->own;
		path.contain = value->current;
		if (value->whole != 0.0) {
			path.at_given = 1;
			path.at[0] = value->edges[0];
			path.at[1] = value->edges[1];
		}
	} else if (value->keyword == CSS_OFFSET_SHAPE) {
		/* The shape is kept first, as the descriptor points at it. */
		error = css_intern_shape(intern, value->shape, &kept_shape);
		if (error != 0)
			return error;
		path.shape = kept_shape;
	} else if (value->keyword == CSS_OFFSET_URL) {
		path.url = value->offset_path.url;
	} else if (value->keyword != CSS_OFFSET_BOX) {
		return 0;
	}

	/* The descriptor is kept in the table. */
	error = css_intern_offset_path(intern, &path, &kept);
	if (error != 0)
		return error;

	/* Succeeded: the style holds the shared value. */
	style->offset_path = kept;
	return 0;
}

/*
 * Writes a value into a style (the functions of transform become the engine's shared value; without an intern the style borrows
 * them); ENOMEM leaves the style as it was.
 */
static int
motion_put(
	struct css_intern *intern,
	struct css_style *style,
	int channel,
	const struct motion_value *value)
{
	const struct css_transform_op *items;
	const struct css_track *tracks;
	const struct css_shadow *shadows;
	const struct css_filter *filters;
	const struct css_shape *kept_shape;
	const struct css_name_lines *names;
	const struct motion_field *field;
	const char *declared;
	struct css_shadow copy[CSS_SHADOWS];
	int error;
	int side;
	int bit;

	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		items = value->ops;
		error = intern != NULL ? css_intern_transforms(intern, value->ops, value->count, &items) : 0;
		if (error != 0)
			return error;
		style->transform_ops = items;
		style->transform_op_count = value->count;
		style->transform_set = value->set;
		break;
	case CSS_MOTION_TRANSLATE:
		if ((value->own & CSS_OWN_TRANSLATE) != 0) {
			style->translate_own[0] = value->translate[0];
			style->translate_own[1] = value->translate[1];
			style->translate_own_z = value->translate_z;
			style->transform_own |= CSS_OWN_TRANSLATE;
		} else {
			style->transform_own &= ~CSS_OWN_TRANSLATE;
		}
		break;
	case CSS_MOTION_SCALE:
		if ((value->own & CSS_OWN_SCALE) != 0) {
			memcpy(style->scale_own, value->scale, sizeof(style->scale_own));
			style->transform_own |= CSS_OWN_SCALE;
		} else {
			style->transform_own &= ~CSS_OWN_SCALE;
		}
		break;
	case MOTION_OPACITY:
		style->opacity = value->opacity;
		break;
	case MOTION_FLEX_GROW:
		style->flex_grow = value->number;
		break;
	case MOTION_FLEX_SHRINK:
		style->flex_shrink = value->number;
		break;
	case MOTION_ORDER:
		style->order = motion_z_index_round(value->whole);
		break;
	case MOTION_GRID_COLUMNS:
	case MOTION_GRID_ROWS:
		tracks = value->tracks;
		error = intern != NULL ? css_intern_tracks(intern, value->tracks, value->track_count, &tracks) : 0;
		if (error != 0)
			return error;
		declared = value->track_declared;
		error = motion_written_tracks(intern, value, &declared);
		if (error != 0)
			return error;
		names = value->track_names;
		error = intern != NULL && names != NULL ? css_intern_name_lines(intern, value->track_names, &names) : 0;
		if (error != 0)
			return error;
		if (channel == MOTION_GRID_COLUMNS) {
			style->columns = tracks;
			style->column_count = value->track_count;
			style->column_names = names;
			style->column_repeat = value->track_repeat;
			style->column_declared = declared;
		} else {
			style->rows = tracks;
			style->row_count = value->track_count;
			style->row_names = names;
			style->row_repeat = value->track_repeat;
			style->row_declared = declared;
		}
		break;
	default:
		if (channel >= MOTION_FIELD_FIRST) {
			field = &motion_fields[channel - MOTION_FIELD_FIRST];
			switch (field->kind) {
			case MOTION_FIELD_BORDER_WIDTH:
				style->border_width_cascaded[field->side] = value->number;
				style->border_width[field->side] = style->border_style[field->side] == CSS_BORDER_NONE || style->border_style[field->side] == CSS_BORDER_HIDDEN ? 0.0f : value->number;
				break;
			case MOTION_FIELD_OUTLINE_WIDTH:
				style->outline_width_cascaded = value->number;
				style->outline_width = style->outline_style == CSS_BORDER_NONE ? 0.0f : value->number;
				break;
			case MOTION_FIELD_OUTLINE_OFFSET:
				style->outline_offset = value->number;
				break;
			case MOTION_FIELD_BORDER_COLOR:
				style->border_color[field->side] = value->color;
				if (value->current)
					style->current_colors |= 1U << field->side;
				else
					style->current_colors &= ~(1U << field->side);
				break;
			case MOTION_FIELD_Z_INDEX:
				style->z_index = motion_z_index_round(value->whole);
				style->z_index_auto = value->keyword;
				break;
			case MOTION_FIELD_DECORATION_COLOR:
				style->text_decoration_color = value->color;
				style->text_decoration_current_color = value->current;
				break;
			case MOTION_FIELD_EMPHASIS_COLOR:
				style->text_emphasis_color = value->color;
				style->text_emphasis_current_color = value->current;
				break;
			case MOTION_FIELD_COLOR:
				/* The colors that were currentcolor are the color, the visited link's paint color stays its own. */
				for (side = 0; side < 4; side++) {
					if ((style->current_colors & (1U << side)) != 0U)
						style->border_color[side] = value->color;
				}
				if ((style->current_colors & (1U << MOTION_BACKGROUND_CURRENT)) != 0U)
					style->background_color = value->color;
				if ((style->current_colors & (1U << MOTION_OUTLINE_CURRENT)) != 0U)
					style->outline_color = value->color;
				if ((style->current_colors & (1U << MOTION_STOP_CURRENT)) != 0U)
					style->stop_color = value->color;
				if ((style->current_colors & (1U << MOTION_FLOOD_CURRENT)) != 0U)
					style->flood_color = value->color;
				if ((style->current_colors & (1U << MOTION_LIGHTING_CURRENT)) != 0U)
					style->lighting_color = value->color;
				if ((style->current_colors & (1U << MOTION_COLUMN_RULE_CURRENT)) != 0U)
					style->column_rule_color = value->color;
				if (style->paint_color == style->color)
					style->paint_color = value->color;
				style->color = value->color;
				break;
			case MOTION_FIELD_BACKGROUND_COLOR:
				style->background_color = value->color;
				if (value->current)
					style->current_colors |= 1U << MOTION_BACKGROUND_CURRENT;
				else
					style->current_colors &= ~(1U << MOTION_BACKGROUND_CURRENT);
				break;
			case MOTION_FIELD_PAINT:
				/* Only a color or currentcolor is written (none and a paint server never run nor mix). */
				if (value->keyword != 0)
					break;
				if (field->side == MOTION_SVG_FILL) {
					style->fill_color = value->color;
					style->fill_kind = value->current ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
				} else {
					style->stroke_color = value->color;
					style->stroke_kind = value->current ? CSS_PAINT_CURRENT : CSS_PAINT_COLOR;
				}
				break;
			case MOTION_FIELD_SVG_COLOR:
				memcpy((char *)style + motion_svg_color_at(field->side, &bit), &value->color, sizeof(value->color));
				if (value->current)
					style->current_colors |= 1U << bit;
				else
					style->current_colors &= ~(1U << bit);
				break;
			case MOTION_FIELD_SVG_OPACITY:
				memcpy((char *)style + motion_svg_opacity_at(field->side), &value->number, sizeof(value->number));
				break;
			case MOTION_FIELD_MITER_LIMIT:
				style->stroke_miterlimit = value->number;
				break;
			case MOTION_FIELD_FONT_SIZE:
				/* Only the size: whether it follows the keyword scale stays the cascade's. */
				style->font_size = value->number;
				break;
			case MOTION_FIELD_FONT_WEIGHT:
				style->font_weight = value->number;
				break;
			case MOTION_FIELD_LINES:
				if (field->side == 0)
					style->orphans = (int)value->number;
				else
					style->widows = (int)value->number;
				break;
			case MOTION_FIELD_BOX_SHADOWS:
				shadows = value->items;
				error = intern != NULL ? css_intern_shadows(intern, value->items, value->item_count, &shadows) : 0;
				if (error != 0)
					return error;
				style->shadows = value->item_count > 0 ? shadows : NULL;
				style->shadow_count = value->item_count;
				style->current_shadows = value->item_current;
				break;
			case MOTION_FIELD_TEXT_SHADOWS:
				/* The list may be the style's own (a value taken from it): the items go through a copy. */
				memset(copy, 0, sizeof(copy));
				if (value->item_count > 0)
					memcpy(copy, value->items, (size_t)value->item_count * sizeof(copy[0]));
				memcpy(style->text_shadows, copy, sizeof(style->text_shadows));
				style->text_shadow_count = value->item_count;
				break;
			case MOTION_FIELD_FILTERS:
				filters = value->items;
				error = intern != NULL ? css_intern_filters(intern, value->items, value->item_count, &filters) : 0;
				if (error != 0)
					return error;
				if (field->side == 0) {
					style->filters = value->item_count > 0 ? filters : NULL;
					style->filter_count = value->item_count;
					style->current_filters = value->item_current;
				} else {
					style->backdrop_filters = value->item_count > 0 ? filters : NULL;
					style->backdrop_filter_count = value->item_count;
					style->current_backdrops = value->item_current;
				}
				break;
			case MOTION_FIELD_COLUMN_COUNT:
				style->multicol_count = value->keyword ? 0 : (int)value->number;
				break;
			case MOTION_FIELD_BORDER_IMAGE:
				error = motion_image_put(intern, style, field->side, value);
				if (error != 0)
					return error;
				break;
			case MOTION_FIELD_FONT_ADJUST:
				style->font_adjust_metric = value->keyword;
				style->font_adjust = value->number;
				break;
			case MOTION_FIELD_CONTAIN_SIZE:
				style->contain_intrinsic[field->side] = value->length;
				style->contain_intrinsic_auto[field->side] = (uint8_t)value->keyword;
				break;
			case MOTION_FIELD_CLIP:
				style->clip_rect = !value->keyword;
				if (!value->keyword)
					memcpy(style->clip_edges, value->edges, sizeof(style->clip_edges));
				break;
			case MOTION_FIELD_COLUMN_WIDTH:
				style->multicol_width = value->keyword ? 0.0f : value->number;
				break;
			case MOTION_FIELD_RADIUS:
				style->radius[field->side][0] = value->edges[0];
				style->radius[field->side][1] = value->edges[1];
				break;
			case MOTION_FIELD_LAYER_POS:
				if (field->side < 2) {
					error = motion_positions_put(intern, style, field->side, value);
					if (error != 0)
						return error;
					break;
				}
				if (value->keyword != 0)
					break;
				style->background_position[field->side - 2] = value->length;
				break;
			case MOTION_FIELD_LAYER_SIZE:
				if (value->keyword < 0)
					break;
				if (field->side == 0) {
					style->mask_size_keyword = value->keyword;
					style->mask_size[0] = value->edges[0];
					style->mask_size[1] = value->edges[1];
				} else {
					style->background_size_keyword = value->keyword;
					style->background_size[0] = value->edges[0];
					style->background_size[1] = value->edges[1];
				}
				break;
			case MOTION_FIELD_MASK_REPEAT:
				if (value->keyword < 0)
					break;
				side = (int)value->whole;
				style->mask_repeat_axes = side;
				style->mask_repeat = (CSS_REPEAT_AXES_X(side) != CSS_REPEAT_AXIS_NO_REPEAT) ?
				    (CSS_REPEAT_AXES_Y(side) != CSS_REPEAT_AXIS_NO_REPEAT ? CSS_REPEAT_BOTH : CSS_REPEAT_X) :
				    (CSS_REPEAT_AXES_Y(side) != CSS_REPEAT_AXIS_NO_REPEAT ? CSS_REPEAT_Y : CSS_REPEAT_NONE);
				break;
			case MOTION_FIELD_MASK_IMAGE:
				error = motion_images_put(intern, style, value);
				if (error != 0)
					return error;
				break;
			case MOTION_FIELD_ORIGIN:
				if (field->side == 0) {
					style->object_position[0] = value->edges[0];
					style->object_position[1] = value->edges[1];
				} else if (field->side == 1) {
					style->transform_origin[0] = value->edges[0];
					style->transform_origin[1] = value->edges[1];
					style->transform_origin_z = value->number;
				} else if (field->side == 2) {
					style->perspective_origin[0] = value->edges[0];
					style->perspective_origin[1] = value->edges[1];
				} else if (field->side == 3) {
					if (value->keyword != 0) {
						style->offset_anchor_set = 0;
						memset(style->offset_anchor, 0, sizeof(style->offset_anchor));
					} else {
						style->offset_anchor_set = 1;
						style->offset_anchor[0] = value->edges[0];
						style->offset_anchor[1] = value->edges[1];
					}
				} else {
					if (value->keyword != 0) {
						style->offset_position_kind = value->keyword - 1;
						memset(style->offset_position, 0, sizeof(style->offset_position));
					} else {
						style->offset_position_kind = 2;
						style->offset_position[0] = value->edges[0];
						style->offset_position[1] = value->edges[1];
					}
				}
				break;
			case MOTION_FIELD_SHAPE:
				kept_shape = value->keyword == 0 ? value->shape : NULL;
				if (kept_shape != NULL && intern != NULL) {
					error = css_intern_shape(intern, value->shape, &kept_shape);
					if (error != 0)
						return error;
				}
				if (field->side == 0) {
					style->clip_shape = kept_shape;
					style->clip_url = value->keyword == MOTION_SHAPE_URL ? (struct vm_string *)value->url : NULL;
				} else {
					style->shape_outside = kept_shape;
				}
				break;
			case MOTION_FIELD_ROTATE:
				/* none is the initial axis with no turn. */
				if (value->own != 0) {
					memcpy(style->rotate_own, value->turn, sizeof(style->rotate_own));
					style->transform_own |= CSS_OWN_ROTATE;
				} else {
					style->rotate_own[0] = 0.0f;
					style->rotate_own[1] = 0.0f;
					style->rotate_own[2] = 1.0f;
					style->rotate_own[3] = 0.0f;
					style->transform_own &= ~CSS_OWN_ROTATE;
				}
				break;
			case MOTION_FIELD_OFFSET_ROTATE:
				style->offset_rotate_fixed = value->whole != 0.0 ? 1 : 0;
				style->offset_rotate = value->number;
				break;
			case MOTION_FIELD_OFFSET_PATH:
				error = motion_put_offset_path(intern, style, value);
				if (error != 0)
					return error;
				break;
			case MOTION_FIELD_KEYWORD:
				side = (int)value->whole;
				memcpy((char *)style + field->side, &side, sizeof(side));
				break;
			case MOTION_FIELD_VISIBILITY:
				side = (int)value->whole;
				style->visibility = side != 0 ? 1 : 0;
				style->visibility_collapse = side == 2 ? 1 : 0;
				break;
			case MOTION_FIELD_CONTENT_VISIBILITY:
				style->content_visibility = (int)value->whole;
				break;
			case MOTION_FIELD_DISPLAY:
				side = (int)value->whole;
				css_style_display_set(style, side);
				break;
			case MOTION_FIELD_STYLE_COLOR:
				motion_style_color_put(style, field->side, value);
				break;
			case MOTION_FIELD_STYLE_PIXELS:
				if (field->side == MOTION_STYLE_RULE_WIDTH)
					style->column_rule_width = value->number;
				else
					style->border_spacing[field->side] = value->number;
				break;
			case MOTION_FIELD_STRETCH:
				style->font_stretch = value->number;
				break;
			case MOTION_FIELD_ASPECT:
				style->aspect_ratio = value->number;
				style->aspect_auto = (int)value->whole;
				break;
			case MOTION_FIELD_KIND_LENGTH:
				/* A keyword leaves the length of the style as it is. */
				if (field->side == MOTION_KIND_THICKNESS) {
					if (value->keyword != 0) {
						style->text_decoration_thickness_kind = value->keyword - 1;
					} else {
						style->text_decoration_thickness_kind = MOTION_THICKNESS_LENGTH;
						style->text_decoration_thickness = value->length;
					}
				} else {
					if (value->keyword != 0) {
						style->vertical_align = value->keyword - 1;
					} else {
						style->vertical_align = CSS_VALIGN_LENGTH;
						style->vertical_offset = value->length;
					}
				}
				break;
			default:
				style->outline_color = value->color;
				if (value->current)
					style->current_colors |= 1U << MOTION_OUTLINE_CURRENT;
				else
					style->current_colors &= ~(1U << MOTION_OUTLINE_CURRENT);
				break;
			}
			break;
		}
		memcpy((char *)style + motion_lengths[channel - MOTION_LENGTH_FIRST].offset, &value->length, sizeof(value->length));
		break;
	}
	return 0;
}

/* Whether two lists of shadows are the same (the colors of the items whose bit is set in current are the element's, and not compared). */
static int
motion_shadows_same(
	const struct css_shadow *a,
	const struct css_shadow *b,
	int count,
	unsigned current)
{
	int index;

	for (index = 0; index < count; index++) {
		if (a[index].x != b[index].x || a[index].y != b[index].y || a[index].blur != b[index].blur ||
		    a[index].spread != b[index].spread || a[index].inset != b[index].inset)
			return 0;
		if ((current & (1U << index)) == 0U && a[index].color != b[index].color)
			return 0;
	}
	return 1;
}

/* Whether two lists of filter functions are the same (the colors of the items whose bit is set in current are not compared). */
static int
motion_filters_same(
	const struct css_filter *a,
	const struct css_filter *b,
	int count,
	unsigned current)
{
	int index;

	for (index = 0; index < count; index++) {
		if (a[index].kind != b[index].kind || a[index].amount != b[index].amount || a[index].dx != b[index].dx ||
		    a[index].dy != b[index].dy || a[index].blur != b[index].blur || a[index].url != b[index].url)
			return 0;
		if ((current & (1U << index)) == 0U && a[index].color != b[index].color)
			return 0;
	}
	return 1;
}

/* Whether two templates give their lines the same names (the names are atoms, one for each text). */
static int
motion_names_same(
	const struct css_name_lines *a,
	const struct css_name_lines *b)
{
	int line;
	int name;

	if (a == NULL || b == NULL)
		return a == b;
	if (a->count != b->count)
		return 0;

	/* Line by line, name by name. */
	for (line = 0; line < a->count; line++) {
		if (a->lines[line].count != b->lines[line].count)
			return 0;
		for (name = 0; name < a->lines[line].count; name++) {
			if (a->lines[line].names[name] != b->lines[line].names[name])
				return 0;
		}
	}

	/* Succeeded: the names are the same. */
	return 1;
}

/* Whether two values of a property are the same. */
static int
motion_equal(
	int channel,
	const struct motion_value *a,
	const struct motion_value *b)
{
	int same;
	int index;
	int written;
	int named;

	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		return a->set == b->set && a->count == b->count &&
		    (a->count == 0 || memcmp(a->ops, b->ops, (size_t)a->count * sizeof(*a->ops)) == 0);
	case CSS_MOTION_TRANSLATE:
		return a->own == b->own && (a->own == 0 ||
		    (memcmp(a->translate, b->translate, sizeof(a->translate)) == 0 && a->translate_z == b->translate_z));
	case CSS_MOTION_SCALE:
		return a->own == b->own && (a->own == 0 || memcmp(a->scale, b->scale, sizeof(a->scale)) == 0);
	case MOTION_OPACITY:
		return a->opacity == b->opacity;
	case MOTION_FLEX_GROW:
	case MOTION_FLEX_SHRINK:
		return a->number == b->number;
	case MOTION_ORDER:
		return a->whole == b->whole;
	case MOTION_GRID_COLUMNS:
	case MOTION_GRID_ROWS:
		/* The line names and the written list are part of the value too. */
		if (a->track_declared == NULL || b->track_declared == NULL)
			written = a->track_declared == b->track_declared;
		else
			written = strcmp(a->track_declared, b->track_declared) == 0;
		named = motion_names_same(a->track_names, b->track_names);
		return written && named && a->keyword == b->keyword && a->track_count == b->track_count &&
		    memcmp(&a->track_repeat, &b->track_repeat, sizeof(a->track_repeat)) == 0 &&
		    (a->track_count == 0 || memcmp(a->tracks, b->tracks, (size_t)a->track_count * sizeof(*a->tracks)) == 0);
	default:
		if (motion_field_color(channel))
			return a->keyword == b->keyword && a->current == b->current && (a->current || a->color == b->color);
		if (motion_field_list(channel)) {
			if (a->item_count != b->item_count || a->item_current != b->item_current)
				return 0;
			if (motion_field_kind(channel) == MOTION_FIELD_FILTERS)
				return motion_filters_same(a->items, b->items, a->item_count, a->item_current);
			return motion_shadows_same(a->items, b->items, a->item_count, a->item_current);
		}
		if (motion_field_kind(channel) == MOTION_FIELD_MASK_IMAGE) {
			/* The URLs are atoms: the same address is the same pointer. */
			if (a->keyword != b->keyword || a->item_count != b->item_count)
				return 0;
			return a->item_count == 0 || memcmp(a->items, b->items, (size_t)a->item_count * a->item_size) == 0;
		}
		if (motion_field_edges(channel) > 0) {
			if (a->keyword != b->keyword)
				return 0;
			if (motion_field_kind(channel) == MOTION_FIELD_ORIGIN && a->number != b->number)
				return 0;
			if (motion_field_kind(channel) == MOTION_FIELD_BORDER_IMAGE && a->whole != b->whole)
				return 0;
			for (index = 0; !a->keyword && index < motion_field_edges(channel); index++) {
				if (a->edges[index].unit != b->edges[index].unit || a->edges[index].value != b->edges[index].value ||
				    a->edges[index].offset != b->edges[index].offset)
					return 0;
			}
			return 1;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_PATH) {
			if (a->keyword != b->keyword)
				return 0;
			if (a->keyword <= 0)
				return 1;
			if (a->set != b->set)
				return 0;
			if (a->keyword == CSS_OFFSET_PATH_DATA) {
				/* The same text, or the same commands and numbers written another way (the style's and the engine's). */
				if (a->item_count == b->item_count && (a->item_count == 0 || memcmp(a->items, b->items, (size_t)a->item_count) == 0))
					return 1;
				same = css_offset_path_data_same(a->items, b->items);
				return same;
			}
			if (a->keyword == CSS_OFFSET_SHAPE) {
				same = css_shape_same(a->shape, b->shape);
				return same;
			}
			if (a->keyword == CSS_OFFSET_BOX)
				return 1;
			if (a->keyword == CSS_OFFSET_URL)
				return a->url == b->url;
			if (a->number != b->number || a->own != b->own || a->current != b->current || a->whole != b->whole)
				return 0;
			if (a->whole != 0.0) {
				for (index = 0; index < 2; index++) {
					if (a->edges[index].unit != b->edges[index].unit || a->edges[index].value != b->edges[index].value ||
					    a->edges[index].offset != b->edges[index].offset)
						return 0;
				}
			}
			return 1;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_SHAPE) {
			if (a->keyword != b->keyword)
				return 0;
			/* The URLs are atoms: the same address is the same pointer. */
			if (a->keyword == MOTION_SHAPE_URL)
				return a->url == b->url;
			same = css_shape_same(a->shape, b->shape);
			return same;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_ROTATE)
			return a->own == b->own && (a->own == 0 || memcmp(a->turn, b->turn, sizeof(a->turn)) == 0);
		if (motion_field_kind(channel) == MOTION_FIELD_CONTAIN_SIZE)
			return a->keyword == b->keyword && a->length.unit == b->length.unit && a->length.value == b->length.value &&
			    a->length.offset == b->length.offset;
		if (motion_mask_axis(channel)) {
			same = motion_positions_same(a, b);
			return same;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_LAYER_POS || motion_field_kind(channel) == MOTION_FIELD_KIND_LENGTH) {
			if (a->keyword != b->keyword)
				return 0;
			if (a->keyword != 0)
				return 1;
			return a->length.unit == b->length.unit && a->length.value == b->length.value && a->length.offset == b->length.offset;
		}
		if (channel >= MOTION_FIELD_FIRST)
			return a->number == b->number && a->whole == b->whole && a->keyword == b->keyword;
		return a->length.unit == b->length.unit && a->length.value == b->length.value && a->length.offset == b->length.offset;
	}
}

/* Whether a length mixes with another: pixels, a percentage, or a kept calculation. */
static int
motion_mixable_length(
	const struct css_length *length)
{
	return length->unit == CSS_UNIT_PX || length->unit == CSS_UNIT_PERCENT || length->unit == CSS_UNIT_CALC ||
	    length->unit == CSS_UNIT_CALC_MIX;
}

/* The four sides of one of a border image's longhands (top, right, bottom, left). */
static struct css_length *
motion_image_sides(
	struct css_border_image *image,
	int which)
{
	if (which == MOTION_IMAGE_SLICE)
		return image->slice;
	if (which == MOTION_IMAGE_WIDTH)
		return image->width;
	return image->outset;
}

/*
 * Whether two values of a border image's longhand move: every side pairs (a number with a number, auto with auto, and for the width
 * a length or a percentage with one of them, for the others alike units), and the slices' fill is the same.
 */
static int
motion_image_alike(
	const struct motion_value *a,
	const struct motion_value *b,
	int which)
{
	const struct css_length *left;
	const struct css_length *right;
	int left_mixable;
	int right_mixable;
	int index;

	/* fill is part of the slice (0 for the other two). */
	if (a->whole != b->whole)
		return 0;

	/* Side by side: one side that does not pair keeps all four from moving. */
	for (index = 0; index < 4; index++) {
		left = &a->edges[index];
		right = &b->edges[index];
		if (left->unit == CSS_UNIT_NUMBER || right->unit == CSS_UNIT_NUMBER ||
		    left->unit == CSS_UNIT_AUTO || right->unit == CSS_UNIT_AUTO) {
			if (left->unit != right->unit)
				return 0;
			continue;
		}
		if (which != MOTION_IMAGE_WIDTH) {
			if (left->unit != right->unit || (left->unit != CSS_UNIT_PX && left->unit != CSS_UNIT_PERCENT))
				return 0;
			continue;
		}
		left_mixable = motion_mixable_length(left);
		right_mixable = motion_mixable_length(right);
		if (!left_mixable || !right_mixable)
			return 0;
	}

	/* Succeeded: the values move. */
	return 1;
}

/*
 * Mixes two values of a border image's longhand side by side, held at 0 (a timing function may overshoot); values that do not move
 * switch whole at the half.
 */
static void
motion_image_mix(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	int which,
	struct css_calc_holder *holder,
	struct motion_value *out)
{
	const struct motion_value *nearer;
	struct css_length *side;
	int alike;
	int index;

	nearer = t < 0.5f ? a : b;
	out->whole = nearer->whole;
	alike = motion_image_alike(a, b, which);
	if (!alike) {
		memcpy(out->edges, nearer->edges, sizeof(out->edges));
		return;
	}

	/* Numbers mix as numbers, the rest as lengths; auto on both ends stays. */
	for (index = 0; index < 4; index++) {
		side = &out->edges[index];
		if (a->edges[index].unit == CSS_UNIT_AUTO) {
			*side = a->edges[index];
		} else if (a->edges[index].unit == CSS_UNIT_NUMBER) {
			side->unit = CSS_UNIT_NUMBER;
			side->value = motion_lerp(a->edges[index].value, b->edges[index].value, t);
			side->offset = 0.0f;
		} else {
			*side = motion_mix_length_kept(&a->edges[index], &b->edges[index], t, 1, holder);
		}

		/* A percentage with pixels added to it and a kept calculation are left to the layout. */
		if (side->value < 0.0f &&
		    (side->unit == CSS_UNIT_NUMBER || side->unit == CSS_UNIT_PX ||
		     (side->unit == CSS_UNIT_PERCENT && side->offset == 0.0f)))
			side->value = 0.0f;
	}
}

/*
 * Writes a value of a border image's longhand into a style: the style's border image with that longhand replaced, none when it is
 * the initial one, otherwise the shared table's copy.  Without the table nothing is written.
 */
static int
motion_image_put(
	struct css_intern *intern,
	struct css_style *style,
	int which,
	const struct motion_value *value)
{
	/* A style with no border image, which reads as the initial one. */
	static const struct css_style blank;
	struct css_border_image image;
	struct css_border_image initial;
	const struct css_border_image *kept;
	int differs;
	int error;

	if (intern == NULL)
		return 0;

	/* The other longhands stay as the style has them. */
	css_border_image_get(style, &image);
	memcpy(motion_image_sides(&image, which), value->edges, sizeof(value->edges));
	if (which == MOTION_IMAGE_SLICE)
		image.fill = (int)value->whole;

	/* The initial border image takes no memory, as the cascade keeps it. */
	css_border_image_get(&blank, &initial);
	differs = memcmp(&image, &initial, sizeof(image));
	if (differs == 0) {
		style->border_image = NULL;
		return 0;
	}
	error = css_intern_border_image(intern, &image, &kept);
	if (error != 0)
		return error;

	/* Succeeded: the style points at the shared copy. */
	style->border_image = kept;
	return 0;
}

/* Whether two values of contain-intrinsic-width or -height move: two lengths with the same auto (none does not move). */
static int
motion_contain_alike(
	const struct motion_value *a,
	const struct motion_value *b)
{
	int left_mixable;
	int right_mixable;

	if (a->keyword != b->keyword)
		return 0;
	left_mixable = motion_mixable_length(&a->length);
	right_mixable = motion_mixable_length(&b->length);

	/* Both lengths. */
	return left_mixable && right_mixable;
}

/* Mixes two values of contain-intrinsic-width or -height, held at 0; values that do not move switch at the half. */
static void
motion_contain_mix(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out)
{
	const struct motion_value *nearer;
	int alike;

	nearer = t < 0.5f ? a : b;
	out->keyword = nearer->keyword;
	out->length = nearer->length;
	alike = motion_contain_alike(a, b);
	if (!alike)
		return;

	/* A percentage with pixels added to it and a kept calculation are left to the layout. */
	out->length = motion_mix_length_kept(&a->length, &b->length, t, 1, holder);
	if (out->length.value < 0.0f &&
	    (out->length.unit == CSS_UNIT_PX || (out->length.unit == CSS_UNIT_PERCENT && out->length.offset == 0.0f)))
		out->length.value = 0.0f;
}

/* Whether a channel is one of the two axes of a mask's position, whose value is the list of every layer's. */
static int
motion_mask_axis(
	int channel)
{
	if (motion_field_kind(channel) != MOTION_FIELD_LAYER_POS)
		return 0;

	/* The other two are the background's. */
	return motion_fields[channel - MOTION_FIELD_FIRST].side < 2;
}

/* The least common multiple of two position lists' lengths, or 0 when it is more layers than a mask keeps. */
static int
motion_positions_count(
	const struct motion_value *a,
	const struct motion_value *b)
{
	int count;

	if (a->item_count <= 0 || b->item_count <= 0)
		return 0;
	for (count = a->item_count; count <= CSS_BACKGROUND_LAYERS; count += a->item_count) {
		if (count % b->item_count == 0)
			return count;
	}

	/* Too many. */
	return 0;
}

/* Whether two lists of a mask's positions are the same. */
static int
motion_positions_same(
	const struct motion_value *a,
	const struct motion_value *b)
{
	const struct css_length *left;
	const struct css_length *right;
	int index;

	if (a->item_count != b->item_count)
		return 0;
	left = a->items;
	right = b->items;

	/* Layer by layer. */
	for (index = 0; index < a->item_count; index++) {
		if (left[index].unit != right[index].unit || left[index].value != right[index].value || left[index].offset != right[index].offset)
			return 0;
	}

	/* Succeeded: the lists are the same. */
	return 1;
}

/* Whether two lists of a mask's positions move: their common length fits and every position is a length. */
static int
motion_positions_alike(
	const struct motion_value *a,
	const struct motion_value *b)
{
	const struct css_length *left;
	const struct css_length *right;
	int mixable;
	int count;
	int index;

	count = motion_positions_count(a, b);
	if (count == 0)
		return 0;
	left = a->items;
	right = b->items;

	/* Every pair of the repeated lists. */
	for (index = 0; index < count; index++) {
		mixable = motion_mixable_length(&left[index % a->item_count]);
		if (!mixable)
			return 0;
		mixable = motion_mixable_length(&right[index % b->item_count]);
		if (!mixable)
			return 0;
	}

	/* Succeeded: the lists move. */
	return 1;
}

/* Mixes two lists of a mask's positions into the buffer; lists that do not move switch whole at the half. */
static void
motion_positions_mix(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	const struct motion_value *nearer;
	const struct css_length *left;
	const struct css_length *right;
	int alike;
	int count;
	int index;

	nearer = t < 0.5f ? a : b;
	out->items = nearer->items;
	out->item_count = nearer->item_count;
	out->item_size = sizeof(struct css_length);
	alike = motion_positions_alike(a, b);
	if (!alike)
		return;

	/* The lists repeated to their common length, pair by pair. */
	left = a->items;
	right = b->items;
	count = motion_positions_count(a, b);
	for (index = 0; index < count; index++)
		buffer->positions[index] = css_motion_length_mix(&left[index % a->item_count], &right[index % b->item_count], t, holder);
	out->items = buffer->positions;
	out->item_count = count;
}

/*
 * Writes a mask's position axis into a style: the style's own field for one layer of a mask without lists, otherwise the style's
 * lists with the axis replaced, which the shared table keeps.  Without the table the lists are left.
 */
static int
motion_positions_put(
	struct css_intern *intern,
	struct css_style *style,
	int axis,
	const struct motion_value *value)
{
	const struct css_length *positions;
	struct css_mask_more more;
	int index;
	int error;

	positions = value->items;
	if (value->item_count <= 0)
		return 0;
	if (style->mask_more == NULL && value->item_count == 1) {
		style->mask_position[axis] = positions[0];
		return 0;
	}
	if (intern == NULL)
		return 0;

	/* The slots past the list are zero, as the cascade's mix leaves them. */
	css_mask_lists(style, &more);
	for (index = 0; index < CSS_BACKGROUND_LAYERS; index++) {
		memset(&more.position[axis][index], 0, sizeof(more.position[axis][index]));
		if (index < value->item_count)
			more.position[axis][index] = positions[index];
	}
	more.count[CSS_MASK_LIST_POSITION_X + axis] = value->item_count;
	error = motion_mask_store(intern, style, &more);

	/* What the store reported. */
	return error;
}

/* Stores a mask's lists into a style: the first layer in its own fields, and the lists when the fields do not hold them all. */
static int
motion_mask_store(
	struct css_intern *intern,
	struct css_style *style,
	const struct css_mask_more *more)
{
	const struct css_mask_more *kept;
	int plain;
	int list;
	int error;

	/* Whether the style's own fields hold all of it, as the cascade decides. */
	plain = more->origin[0] == 0 && more->clip[0] == 0 && more->composite[0] == 0 && more->mode[0] == 0;
	for (list = 0; list < CSS_MASK_LISTS; list++) {
		if (more->count[list] > 1)
			plain = 0;
	}
	kept = NULL;
	if (!plain) {
		error = css_intern_mask_layers(intern, more, &kept);
		if (error != 0)
			return error;
	}

	/* Succeeded: the style holds the lists. */
	style->mask_more = kept;
	style->mask_image = more->image[0];
	style->mask_density = more->density[0];
	style->mask_gradient = more->gradient[0];
	style->mask_image_set = more->image_set[0];
	style->mask_repeat = more->repeat[0];
	style->mask_repeat_axes = more->repeat_axes[0];
	style->mask_position[0] = more->position[0][0];
	style->mask_position[1] = more->position[1][0];
	style->mask_size_keyword = more->size_keyword[0];
	style->mask_size[0] = more->size[0][0];
	style->mask_size[1] = more->size[1][0];
	return 0;
}

/*
 * Takes the images of every layer of a style's mask as a value: their URLs (atoms, which live as long as the heap) or
 * none.  A gradient or an image-set() is the engine's and does not outlive it, so a list with one is not held (keyword
 * -1) and changes at once.
 */
static void
motion_images_get(
	const struct css_style *style,
	struct motion_value *value)
{
	const struct css_mask_more *more;
	int index;

	/* A style without lists has one layer, in its own fields. */
	value->keyword = -1;
	more = style->mask_more;
	if (more == NULL) {
		if (style->mask_gradient != NULL || style->mask_image_set != NULL || style->mask_density != 1.0f)
			return;
		value->items = &style->mask_image;
		value->item_count = 1;
	} else {
		for (index = 0; index < more->count[CSS_MASK_LIST_IMAGE]; index++) {
			if (more->gradient[index] != NULL || more->image_set[index] != NULL || more->density[index] != 1.0f)
				return;
		}
		value->items = more->image;
		value->item_count = more->count[CSS_MASK_LIST_IMAGE];
	}

	/* Succeeded: every layer's image is held. */
	value->item_size = sizeof(style->mask_image);
	value->keyword = 1;
}

/*
 * Writes the images of the layers of a value into a style's mask, leaving its other lists.  Returns 0, or ENOMEM,
 * leaving the style as it was.
 */
static int
motion_images_put(
	struct css_intern *intern,
	struct css_style *style,
	const struct motion_value *value)
{
	struct vm_string *const *images;
	struct css_mask_more more;
	int index;
	int error;

	/* A list that was not held is the cascade's. */
	if (value->keyword < 0 || value->item_count <= 0)
		return 0;

	/* One layer of a style without lists is its own field. */
	images = value->items;
	if (style->mask_more == NULL && value->item_count == 1) {
		style->mask_image = images[0];
		style->mask_gradient = NULL;
		style->mask_image_set = NULL;
		style->mask_density = 1.0f;
		return 0;
	}
	if (intern == NULL)
		return 0;

	/* The image list is replaced; the slots past it are zero, as the cascade's lists are. */
	css_mask_lists(style, &more);
	for (index = 0; index < CSS_BACKGROUND_LAYERS; index++) {
		more.image[index] = NULL;
		more.density[index] = 0.0f;
		more.gradient[index] = NULL;
		more.image_set[index] = NULL;
		if (index < value->item_count) {
			more.image[index] = images[index];
			more.density[index] = 1.0f;
		}
	}
	more.count[CSS_MASK_LIST_IMAGE] = value->item_count;
	error = motion_mask_store(intern, style, &more);

	/* What the store reported. */
	return error;
}

/* Whether a length of a track moves: one of pixels or a percentage (the pixels it adds too). */
static int
motion_track_length(
	const struct css_length *length)
{
	return length->unit == CSS_UNIT_PX || length->unit == CSS_UNIT_PERCENT;
}

/*
 * Whether two tracks of a grid's list blend: of the same kind and minmax() rules, and each length they have (the size of a length
 * or of fit-content(), a minimum of minmax()) of pixels or a percentage in both.
 */
static int
motion_track_blends(
	const struct css_track *a,
	const struct css_track *b)
{
	if (a->kind != b->kind || a->minimum_rule != b->minimum_rule || a->maximum_rule != b->maximum_rule)
		return 0;
	if ((a->kind == CSS_TRACK_LENGTH || a->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT) &&
	    (!motion_track_length(&a->size) || !motion_track_length(&b->size)))
		return 0;
	return a->minimum_rule != CSS_TRACK_MINIMUM_LENGTH || (motion_track_length(&a->minimum) && motion_track_length(&b->minimum));
}

/*
 * Whether a channel's value can move from one value to the other (a length only between pixels, percentages and kept calculations, or between two
 * numbers where the property has them (line-height), z-index only between two numbers, a grid's tracks only between lists of the
 * same length written with the same repeats).
 */
static int
motion_interpolable(
	int channel,
	const struct motion_value *a,
	const struct motion_value *b)
{
	int shared;
	int kind;
	int index;
	int alike;

	if (motion_field_list(channel)) {
		/* Shadows blend when the ones the lists share are both inset or both not; filter functions when those are of a kind and none is a url. */
		shared = a->item_count < b->item_count ? a->item_count : b->item_count;
		kind = motion_field_kind(channel);
		if (kind == MOTION_FIELD_TEXT_SHADOWS)
			return 1;
		for (index = 0; kind == MOTION_FIELD_BOX_SHADOWS && index < shared; index++) {
			if (((const struct css_shadow *)a->items)[index].inset != ((const struct css_shadow *)b->items)[index].inset)
				return 0;
		}
		for (index = 0; kind == MOTION_FIELD_FILTERS && index < a->item_count; index++) {
			if (((const struct css_filter *)a->items)[index].kind == CSS_FILTER_URL)
				return 0;
		}
		for (index = 0; kind == MOTION_FIELD_FILTERS && index < b->item_count; index++) {
			if (((const struct css_filter *)b->items)[index].kind == CSS_FILTER_URL)
				return 0;
		}
		for (index = 0; kind == MOTION_FIELD_FILTERS && index < shared; index++) {
			if (((const struct css_filter *)a->items)[index].kind != ((const struct css_filter *)b->items)[index].kind)
				return 0;
		}
		return 1;
	}
	if (channel >= MOTION_FIELD_FIRST) {
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_PATH) {
			if (a->keyword != b->keyword || a->keyword <= 0 || a->set != b->set)
				return 0;
			if (a->keyword == CSS_OFFSET_PATH_DATA)
				return css_offset_path_data_compatible(a->items, b->items);
			if (a->keyword == CSS_OFFSET_SHAPE) {
				shared = css_shape_mixable(a->shape, b->shape, 0);
				return shared;
			}
			if (a->keyword == CSS_OFFSET_RAY) {
				if (a->own != b->own || a->current != b->current)
					return 0;
				for (index = 0; index < 2; index++) {
					if (a->whole != 0.0 && !motion_mixable_length(&a->edges[index]))
						return 0;
					if (b->whole != 0.0 && !motion_mixable_length(&b->edges[index]))
						return 0;
				}
				return 1;
			}
			return 0;
		}
		/* Any two rotations move (none is no turn about the other's axis). */
		if (motion_field_kind(channel) == MOTION_FIELD_ROTATE)
			return 1;
		/* font-size-adjust moves between two ratios of one measure; none does not. */
		if (motion_field_kind(channel) == MOTION_FIELD_FONT_ADJUST)
			return a->keyword == b->keyword && a->keyword != CSS_FONT_ADJUST_NONE;
		/* contain-intrinsic-size moves between two lengths with the same auto. */
		if (motion_field_kind(channel) == MOTION_FIELD_CONTAIN_SIZE) {
			alike = motion_contain_alike(a, b);
			return alike;
		}
		if (a->keyword || b->keyword)
			return 0;
		if (motion_field_kind(channel) == MOTION_FIELD_SHAPE) {
			shared = css_shape_mixable(a->shape, b->shape, 0);
			return shared;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_ROTATE)
			return a->whole == b->whole;
		/* Two ratios move only when auto goes with both or with neither. */
		if (motion_field_kind(channel) == MOTION_FIELD_ASPECT)
			return a->whole == b->whole;
		/* A length with keywords moves only between two lengths. */
		if (motion_field_kind(channel) == MOTION_FIELD_KIND_LENGTH)
			return motion_mixable_length(&a->length) && motion_mixable_length(&b->length);
		/* visibility moves only between visible and another value. */
		if (motion_field_kind(channel) == MOTION_FIELD_VISIBILITY)
			return a->whole == MOTION_VISIBLE || b->whole == MOTION_VISIBLE;
		/* A border image's longhand moves only when its four sides all pair. */
		if (motion_field_kind(channel) == MOTION_FIELD_BORDER_IMAGE) {
			alike = motion_image_alike(a, b, motion_fields[channel - MOTION_FIELD_FIRST].side);
			return alike;
		}
		/* Two rectangles of clip move only when their auto edges are the same ones. */
		for (index = 0; motion_field_kind(channel) == MOTION_FIELD_CLIP && index < 4; index++) {
			if ((a->edges[index].unit == CSS_UNIT_AUTO) != (b->edges[index].unit == CSS_UNIT_AUTO))
				return 0;
		}
		/* A corner's radii move only between pixels and percentages. */
		for (index = 0; motion_field_kind(channel) == MOTION_FIELD_RADIUS && index < 2; index++) {
			if (!motion_track_length(&a->edges[index]) || !motion_track_length(&b->edges[index]))
				return 0;
		}
		/* A mask's position axis moves between lists of mixable lengths, repeated to their common length. */
		if (motion_mask_axis(channel)) {
			alike = motion_positions_alike(a, b);
			return alike;
		}
		/* A single-layer background position axis moves between mixable lengths. */
		if (motion_field_kind(channel) == MOTION_FIELD_LAYER_POS)
			return motion_mixable_length(&a->length) && motion_mixable_length(&b->length);
		/* Single-layer mask-size and background-size mix only when both are lengths and matching axes are auto or mixable. */
		for (index = 0; motion_field_kind(channel) == MOTION_FIELD_LAYER_SIZE && index < 2; index++) {
			if (a->edges[index].unit == CSS_UNIT_AUTO && b->edges[index].unit == CSS_UNIT_AUTO)
				continue;
			if (!motion_mixable_length(&a->edges[index]) || !motion_mixable_length(&b->edges[index]))
				return 0;
		}
		/* Origins and object-position move when both axes are mixable lengths. */
		for (index = 0; motion_field_kind(channel) == MOTION_FIELD_ORIGIN && index < 2; index++) {
			if (!motion_mixable_length(&a->edges[index]) || !motion_mixable_length(&b->edges[index]))
				return 0;
		}
		return 1;
	}
	if (channel == MOTION_GRID_COLUMNS || channel == MOTION_GRID_ROWS) {
		/* Lists of the same length with the same repeats as written (motion_mix_tracks moves each track that blends). */
		if (a->keyword || b->keyword || a->track_count != b->track_count || a->track_count == 0)
			return 0;
		if (a->track_declared == NULL || b->track_declared == NULL)
			return a->track_declared == b->track_declared;
		alike = css_grid_declared_alike(a->track_declared, b->track_declared);
		return alike;
	}
	if (channel < MOTION_LENGTH_FIRST)
		return 1;
	if (motion_lengths[channel - MOTION_LENGTH_FIRST].numbers && a->length.unit == CSS_UNIT_NUMBER && b->length.unit == CSS_UNIT_NUMBER)
		return 1;
	return motion_mixable_length(&a->length) && motion_mixable_length(&b->length);
}

/* a + (b - a) * t. */
static float
motion_lerp(
	float a,
	float b,
	float t)
{
	return a + (b - a) * t;
}

/* An integer between two (order, z-index) at t: the nearest one (a half goes up), mixed in double so it stays exact. */
static double
motion_lerp_whole(
	double a,
	double b,
	float t)
{
	return (double)motion_z_index_round(a + (b - a) * (double)t);
}

/*
 * Mixes two lengths.  Alike units mix their numbers; a pixel length and a percentage give a percentage whose percent is the mix of
 * the two percents (a pixel length has none) and whose pixels are the mix of the pixels each has.  A calculation among them mixes as
 * the entry of the mix of the two, which is never negative when nonnegative is set.
 */
static struct css_length
motion_mix_length_kept(
	const struct css_length *a,
	const struct css_length *b,
	float t,
	int nonnegative,
	struct css_calc_holder *holder)
{
	struct css_length out;
	float percent_a;
	float percent_b;
	float pixels_a;
	float pixels_b;

	memset(&out, 0, sizeof(out));
	if (a->unit == CSS_UNIT_CALC || a->unit == CSS_UNIT_CALC_MIX || b->unit == CSS_UNIT_CALC || b->unit == CSS_UNIT_CALC_MIX) {
		/* Where the mix cannot be kept, the length goes from one end to the other at the half. */
		if (!css_length_mix_kept(a, b, t, nonnegative, 1, holder, &out))
			out = t < 0.5f ? *a : *b;
		return out;
	}
	if (a->unit == b->unit) {
		out.unit = a->unit;
		out.value = motion_lerp(a->value, b->value, t);
		out.offset = motion_lerp(a->offset, b->offset, t);
		return out;
	}
	percent_a = a->unit == CSS_UNIT_PERCENT ? a->value : 0.0f;
	percent_b = b->unit == CSS_UNIT_PERCENT ? b->value : 0.0f;
	pixels_a = a->unit == CSS_UNIT_PERCENT ? a->offset : a->value;
	pixels_b = b->unit == CSS_UNIT_PERCENT ? b->offset : b->value;
	out.unit = CSS_UNIT_PERCENT;
	out.value = motion_lerp(percent_a, percent_b, t);
	out.offset = motion_lerp(pixels_a, pixels_b, t);
	return out;
}

/*
 * Mixes two lengths, a calculation among them as one that may be negative.
 */
struct css_length
css_motion_length_mix(
	const struct css_length *a,
	const struct css_length *b,
	float t,
	struct css_calc_holder *holder)
{
	return motion_mix_length_kept(a, b, t, 0, holder);
}

/* Mixes two colors with their channels premultiplied by the alpha. */
static uint32_t
motion_mix_color(
	uint32_t a,
	uint32_t b,
	float t)
{
	float alpha_a;
	float alpha_b;
	float alpha;
	float value;
	uint32_t out;
	int shift;

	alpha_a = (float)(a >> 24) / 255.0f;
	alpha_b = (float)(b >> 24) / 255.0f;
	alpha = alpha_a + (alpha_b - alpha_a) * t;
	if (alpha <= 0.0f)
		return 0;
	if (alpha > 1.0f)
		alpha = 1.0f;
	out = (uint32_t)(alpha * 255.0f + 0.5f) << 24;
	for (shift = 0; shift <= 16; shift += 8) {
		value = (float)((a >> shift) & 0xffU) * alpha_a;
		value = (value + ((float)((b >> shift) & 0xffU) * alpha_b - value) * t) / alpha;
		out |= (uint32_t)(fminf(255.0f, fmaxf(0.0f, value)) + 0.5f) << shift;
	}

	/* Avoids colliding with the currentcolor sentinel on a mixed transparent color. */
	out = css_color_avoid_sentinel(out);

	/* Reports the mixed color. */
	return out;
}

/* Mixes a length of a track: one of pixels is never negative, past the ends of a timing function too. */
static struct css_length
motion_mix_track_length(
	const struct css_length *a,
	const struct css_length *b,
	float t,
	struct css_calc_holder *holder)
{
	struct css_length out;

	out = motion_mix_length_kept(a, b, t, 1, holder);
	if (out.unit == CSS_UNIT_PX && out.value < 0.0f)
		out.value = 0.0f;
	return out;
}

/*
 * Mixes two lists of a grid's tracks into out.  The line names, the written list and its repeats are those of the nearer end.
 * Each track that blends moves (motion_track_blends), and each bound of two minmax() on its own; the others change at the halfway
 * point.  The mixed tracks are in the buffer's own run.  Lists of different lengths or repeats, and no memory for the run, give
 * the nearer end as it is.
 */
static void
motion_mix_tracks(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	const struct motion_value *side;
	const struct css_track *from;
	const struct css_track *to;
	struct css_track *tracks;
	int alike;
	int index;
	int blends;

	/* The nearer end as it is, unless the two can be mixed. */
	side = t < 0.5f ? a : b;
	out->tracks = side->tracks;
	out->track_count = side->track_count;
	out->track_names = side->track_names;
	out->track_repeat = side->track_repeat;
	out->track_declared = side->track_declared;
	alike = a->track_count == b->track_count && b->track_count > 0 && !a->keyword && !b->keyword;
	if (alike && a->track_declared != NULL && b->track_declared != NULL)
		alike = css_grid_declared_alike(a->track_declared, b->track_declared);
	if (!alike)
		return;

	/* A run for the mixed tracks. */
	tracks = malloc((size_t)b->track_count * sizeof(*tracks));
	if (tracks == NULL)
		return;

	/* Each track of the two. */
	for (index = 0; index < b->track_count; index++) {
		from = &a->tracks[index];
		to = &b->tracks[index];
		tracks[index] = t < 0.5f ? *from : *to;

		/* Two minmax() mix their minimum and their maximum each. */
		if (from->minimum_rule != CSS_TRACK_MINIMUM_NONE && to->minimum_rule != CSS_TRACK_MINIMUM_NONE) {
			motion_mix_minmax(from, to, t, holder, &tracks[index]);
			continue;
		}
		blends = motion_track_blends(from, to);
		if (blends)
			motion_mix_breadth(from, to, t, holder, &tracks[index]);
	}

	/* The buffer's earlier run is freed only now, since a or b may have been in it. */
	free(buffer->tracks);
	buffer->tracks = tracks;
	out->tracks = tracks;
}

/*
 * Mixes two minmax() tracks into out, which is the nearer one: the minimum moves between two lengths, the maximum between two of
 * one kind, and the used size keeps at least a length minimum.
 */
static void
motion_mix_minmax(
	const struct css_track *a,
	const struct css_track *b,
	float t,
	struct css_calc_holder *holder,
	struct css_track *out)
{
	/* The minimum: two lengths of pixels or a percentage. */
	if (a->minimum_rule == CSS_TRACK_MINIMUM_LENGTH && b->minimum_rule == CSS_TRACK_MINIMUM_LENGTH &&
	    motion_track_length(&a->minimum) && motion_track_length(&b->minimum))
		out->minimum = motion_mix_track_length(&a->minimum, &b->minimum, t, holder);

	/* The maximum: shares, or lengths, or fit-content() limits. */
	if (a->kind == b->kind && a->maximum_rule == b->maximum_rule &&
	    ((a->kind != CSS_TRACK_LENGTH && a->maximum_rule != CSS_TRACK_MAXIMUM_FIT_CONTENT) ||
	     (motion_track_length(&a->size) && motion_track_length(&b->size))))
		motion_mix_breadth(a, b, t, holder, out);

	/* A used size below the minimum of pixels is the minimum, as the cascade has it. */
	if (out->kind == CSS_TRACK_LENGTH && out->minimum_rule == CSS_TRACK_MINIMUM_LENGTH &&
	    out->size.unit == CSS_UNIT_PX && out->minimum.unit == CSS_UNIT_PX && out->size.value < out->minimum.value)
		out->size = out->minimum;
}

/* Mixes the breadths of two tracks of one kind that blend into out: an fr share, or a length or fit-content() limit. */
static void
motion_mix_breadth(
	const struct css_track *a,
	const struct css_track *b,
	float t,
	struct css_calc_holder *holder,
	struct css_track *out)
{
	/* A share is never negative. */
	if (a->kind == CSS_TRACK_FR)
		out->fr = fmaxf(0.0f, motion_lerp(a->fr, b->fr, t));

	/* A length moves as written; the used size is it (motion_mix_minmax holds a minimum). */
	if (a->kind == CSS_TRACK_LENGTH || a->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT) {
		out->computed_maximum = motion_mix_track_length(&a->computed_maximum, &b->computed_maximum, t, holder);
		out->size = out->computed_maximum;
	}
}

/*
 * The written list of a grid axis's value with its tracks in place of the written ones, kept in the shared strings.  A value with
 * no written list, and no table (an endpoint's style), leave *declared as it is; so does a list the tracks cannot be written in.
 */
static int
motion_written_tracks(
	struct css_intern *intern,
	const struct motion_value *value,
	const char **declared)
{
	struct wb_units units;
	struct wb_buffer text;
	const char *kept;
	int error;

	/* Only a written list is written again. */
	if (value->track_declared == NULL || intern == NULL)
		return 0;

	/* The list with the value's tracks. */
	wb_units_init(&units);
	wb_buffer_init(&text);
	error = css_grid_declared_mixed(value->track_declared, value->tracks, value->track_count, &units);
	if (error == 0)
		error = wb_units_to_utf8(units.data, units.length, &text);
	if (error == 0)
		error = css_intern_offset_data(intern, wb_buffer_string(&text), text.length, &kept);
	if (error == 0)
		*declared = kept;
	wb_units_release(&units);
	wb_buffer_release(&text);
	if (error == EINVAL || error == ENOTSUP)
		return 0;
	return error;
}

/* A color that may be currentcolor of the text shadows, as the element's color. */
static uint32_t
motion_resolve_color(
	uint32_t color,
	uint32_t current)
{
	return color == CSS_CURRENT_COLOR ? current : color;
}

/*
 * Mixes two lists of shadows into out (CSS_SHADOWS items, zeroed first): the shorter list is made as long with transparent shadows of
 * no size (inset as the other's), and each pair mixes its offsets, spread and color, and its blur, which is never negative.  The color
 * of a box shadow was resolved by the style (a bit of item_current says it was currentcolor: kept when both ends have it); a text
 * shadow of currentcolor at both ends stays so, and any other is mixed with the element's color (color) in place of it.  Returns how
 * many it wrote, and which of them are of currentcolor at both ends in *current.
 */
static int
motion_mix_shadows(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	uint32_t color,
	int text,
	struct css_shadow *out,
	unsigned *current)
{
	const struct css_shadow *from;
	const struct css_shadow *to;
	const struct css_shadow *left;
	const struct css_shadow *right;
	struct css_shadow pad;
	int count;
	int both;
	int index;

	from = a->items;
	to = b->items;
	count = a->item_count > b->item_count ? a->item_count : b->item_count;
	if (count > CSS_SHADOWS)
		count = CSS_SHADOWS;
	memset(out, 0, (size_t)CSS_SHADOWS * sizeof(*out));
	*current = 0U;
	for (index = 0; index < count; index++) {
		both = index < a->item_count && index < b->item_count;
		memset(&pad, 0, sizeof(pad));
		if (index < a->item_count)
			pad.inset = from[index].inset;
		else
			pad.inset = to[index].inset;
		left = index < a->item_count ? &from[index] : &pad;
		right = index < b->item_count ? &to[index] : &pad;
		out[index].x = motion_lerp(left->x, right->x, t);
		out[index].y = motion_lerp(left->y, right->y, t);
		out[index].blur = fmaxf(0.0f, motion_lerp(left->blur, right->blur, t));
		out[index].spread = motion_lerp(left->spread, right->spread, t);
		out[index].inset = left->inset;
		if (text && both && left->color == CSS_CURRENT_COLOR && right->color == CSS_CURRENT_COLOR) {
			out[index].color = CSS_CURRENT_COLOR;
		} else if (!text && both && (a->item_current & b->item_current & (1U << index)) != 0U) {
			out[index].color = left->color;
			*current |= 1U << index;
		} else {
			out[index].color = motion_mix_color(motion_resolve_color(left->color, color), motion_resolve_color(right->color, color), t);
		}
	}
	return count;
}

/* The filter function of a kind that changes nothing: the amount of the identity, and a drop shadow of no offset, no blur and transparent. */
static struct css_filter
motion_filter_identity(
	int kind)
{
	struct css_filter identity;

	memset(&identity, 0, sizeof(identity));
	identity.kind = kind;
	if (kind == CSS_FILTER_BRIGHTNESS || kind == CSS_FILTER_CONTRAST || kind == CSS_FILTER_OPACITY || kind == CSS_FILTER_SATURATE)
		identity.amount = 1.0f;
	return identity;
}

/* Holds the amount of a filter function to what its kind allows: never negative, and for some of them not above 1 (a hue-rotate has no limit). */
static float
motion_filter_amount(
	int kind,
	float amount)
{
	switch (kind) {
	case CSS_FILTER_HUE_ROTATE:
		return amount;
	case CSS_FILTER_GRAYSCALE:
	case CSS_FILTER_INVERT:
	case CSS_FILTER_OPACITY:
	case CSS_FILTER_SEPIA:
		return fminf(1.0f, fmaxf(0.0f, amount));
	default:
		return fmaxf(0.0f, amount);
	}
}

/*
 * Mixes two lists of filter functions into out (CSS_FILTERS items, zeroed first): the shorter list is made as long with the functions
 * of the longer's kinds that change nothing, and each pair mixes its amount, and a drop shadow its offsets, blur and color (a bit of
 * item_current says it was currentcolor, kept when both ends have it).  Returns how many it wrote, and which of them are of
 * currentcolor at both ends in *current.
 */
static int
motion_mix_filters(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_filter *out,
	unsigned *current)
{
	const struct css_filter *from;
	const struct css_filter *to;
	struct css_filter left;
	struct css_filter right;
	int count;
	int index;

	from = a->items;
	to = b->items;
	count = a->item_count > b->item_count ? a->item_count : b->item_count;
	if (count > CSS_FILTERS)
		count = CSS_FILTERS;
	memset(out, 0, (size_t)CSS_FILTERS * sizeof(*out));
	*current = 0U;
	for (index = 0; index < count; index++) {
		left = index < a->item_count ? from[index] : motion_filter_identity(to[index].kind);
		right = index < b->item_count ? to[index] : motion_filter_identity(from[index].kind);
		if (left.kind != right.kind || left.kind == CSS_FILTER_URL) {
			out[index] = t < 0.5f ? left : right;
			continue;
		}
		out[index].kind = left.kind;
		out[index].amount = motion_filter_amount(left.kind, motion_lerp(left.amount, right.amount, t));
		if (left.kind != CSS_FILTER_DROP_SHADOW)
			continue;
		out[index].dx = motion_lerp(left.dx, right.dx, t);
		out[index].dy = motion_lerp(left.dy, right.dy, t);
		out[index].blur = fmaxf(0.0f, motion_lerp(left.blur, right.blur, t));
		if (index < a->item_count && index < b->item_count && (a->item_current & b->item_current & (1U << index)) != 0U) {
			out[index].color = left.color;
			*current |= 1U << index;
		} else {
			out[index].color = motion_mix_color(left.color, right.color, t);
		}
	}
	return count;
}

/*
 * Mixes two offset-path values at t: two path() of the same commands mix their numbers, two ray() their angles and centers;
 * a path() that does not mix takes the nearer value.
 */
static void
motion_mix_offset_path(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	const struct css_length *at_a;
	const struct css_length *at_b;
	struct css_length center;
	char *data;
	size_t length;
	int at_given;
	int index;
	int error;

	/* Two paths of the same commands mix their numbers into a text the buffer owns. */
	if (a->keyword == CSS_OFFSET_PATH_DATA) {
		error = css_offset_path_data_mix(a->items, b->items, t, &data, &length);
		if (error != 0) {
			*out = *a;
			if (t >= 0.5f)
				*out = *b;
			out->offset_path_ptr = NULL;
			return;
		}
		free(buffer->path_data);
		buffer->path_data = data;
		out->keyword = CSS_OFFSET_PATH_DATA;
		out->set = a->set;
		out->items = data;
		out->item_count = (int)(length + 1U);
		out->item_size = 1U;
		return;
	}
	if (a->keyword == CSS_OFFSET_SHAPE) {
		motion_mix_offset_shape(a, b, t, holder, out, buffer);
		return;
	}
	if (a->keyword != CSS_OFFSET_RAY)
		return;

	/* Two rays mix their angles. */
	out->keyword = CSS_OFFSET_RAY;
	out->set = a->set;
	out->own = a->own;
	out->current = a->current;
	out->number = motion_lerp(a->number, b->number, t);

	/* The centers; at an end of the time "at" is written only as that end wrote it. */
	at_given = 0;
	if (a->whole != 0.0 && t != 1.0f)
		at_given = 1;
	if (b->whole != 0.0 && t != 0.0f)
		at_given = 1;
	if (!at_given)
		return;
	out->whole = 1.0;
	center.value = 50.0f;
	center.unit = CSS_UNIT_PERCENT;
	center.offset = 0.0f;
	for (index = 0; index < 2; index++) {
		at_a = &center;
		if (a->whole != 0.0)
			at_a = &a->edges[index];
		at_b = &center;
		if (b->whole != 0.0)
			at_b = &b->edges[index];
		out->edges[index] = css_motion_length_mix(at_a, at_b, t, holder);
	}
}

/* Mixes two offset-paths of basic shapes at t into the buffer, as their shapes mix. */
static void
motion_mix_offset_shape(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	const struct css_shape *end;

	motion_mix_shape(a, b, t, holder, out, buffer);

	/* At an end of the time "at" is written only as that end wrote it, as an animation writes it. */
	if (out->shape == &buffer->shape && (t == 0.0f || t == 1.0f)) {
		end = t == 0.0f ? a->shape : b->shape;
		buffer->shape.at_given = end->at_given;
	}

	/* Succeeded: the value is a shape in the box both have. */
	out->keyword = CSS_OFFSET_SHAPE;
	out->set = a->set;
	out->offset_path_ptr = NULL;
	memset(&out->offset_path, 0, sizeof(out->offset_path));
	out->offset_path.kind = CSS_OFFSET_SHAPE;
	out->offset_path.box = a->set;
	out->offset_path.shape = out->shape;
}

/* How many lengths motion_shape_length gives of a shape. */
static unsigned
motion_shape_lengths(
	const struct css_shape *shape)
{
	return 18U + 2U * shape->point_count + 8U * shape->command_count;
}

/*
 * Gives a length of a shape by its place: the radii, the center, the insets, the corners' radii, the start of shape(), the
 * points of polygon() and then eight of each command (the end, the two control points and the two radii).  A place that the
 * shape's kind does not use holds zero.  The shape is one the caller owns when it writes the length.
 */
static struct css_length *
motion_shape_length(
	const struct css_shape *shape,
	unsigned index)
{
	const struct css_shape_command *command;
	const struct css_length *length;
	unsigned at;

	if (index < 2U) {
		length = &shape->radius[index];
	} else if (index < 4U) {
		length = &shape->at[index - 2U];
	} else if (index < 8U) {
		length = &shape->inset[index - 4U];
	} else if (index < 16U) {
		length = &shape->round[(index - 8U) / 2U][(index - 8U) % 2U];
	} else if (index < 18U) {
		length = &shape->from[index - 16U];
	} else if (index < 18U + 2U * shape->point_count) {
		length = &shape->points[(index - 18U) / 2U][(index - 18U) % 2U];
	} else {
		at = index - 18U - 2U * shape->point_count;
		command = &shape->commands[at / 8U];
		at %= 8U;
		if (at < 2U)
			length = &command->point[at];
		else if (at < 6U)
			length = &command->control[(at - 2U) / 2U][(at - 2U) % 2U];
		else
			length = &command->radius[at - 6U];
	}
	return (struct css_length *)length;
}

/* Copies a shape with its points, commands and path() text into one block of its own (NULL with no memory). */
static struct css_shape *
motion_shape_copy(
	const struct css_shape *from)
{
	struct css_shape *copy;
	unsigned char *at;
	size_t points;
	size_t commands;
	size_t text;

	points = (size_t)from->point_count * sizeof(*from->points);
	commands = (size_t)from->command_count * sizeof(*from->commands);
	text = from->path_data != NULL ? strlen(from->path_data) + 1U : 0U;
	copy = malloc(sizeof(*copy) + points + commands + text);
	if (copy == NULL)
		return NULL;
	memcpy(copy, from, sizeof(*copy));

	/* The parts follow the shape. */
	at = (unsigned char *)(copy + 1);
	if (points != 0U) {
		memcpy(at, from->points, points);
		copy->points = (const struct css_length (*)[2])at;
		at += points;
	}
	if (commands != 0U) {
		memcpy(at, from->commands, commands);
		copy->commands = (const struct css_shape_command *)at;
		at += commands;
	}
	if (text != 0U) {
		memcpy(at, from->path_data, text);
		copy->path_data = (const char *)at;
	}
	return copy;
}

/* Mixes two shapes at t into the buffer; a pair whose lengths do not mix takes the nearer value. */
static void
motion_mix_shape(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	const struct motion_value *near;
	int error;

	css_shape_room_free(&buffer->room);
	error = css_shape_mix(holder, a->shape, b->shape, t, 0, &buffer->shape, &buffer->room);
	if (error != 0) {
		near = t < 0.5f ? a : b;
		out->shape = near->shape;
		out->url = near->url;
		out->keyword = near->keyword;
		return;
	}
	out->shape = &buffer->shape;
}

/*
 * Scales the pixels of a shape the table owns, in place (the path() text is scaled by the layout): each that nears the same
 * one of another shape of the same parts (near) is taken as it.
 */
static void
motion_scale_shape(
	struct motion_value *value,
	float ratio,
	const struct motion_value *near,
	struct css_calc_holder *holder)
{
	const struct css_shape *other;
	const struct css_length *near_length;
	unsigned count;
	unsigned index;

	if (value->shape == NULL)
		return;
	other = near != NULL ? near->shape : NULL;
	if (other != NULL && (other->kind != value->shape->kind || other->point_count != value->shape->point_count || other->command_count != value->shape->command_count))
		other = NULL;
	count = motion_shape_lengths(value->shape);
	for (index = 0; index < count; index++) {
		near_length = other != NULL ? motion_shape_length(other, index) : NULL;
		motion_scale_length(motion_shape_length(value->shape, index), ratio, near_length, holder);
	}
}

/*
 * Mixes two values of the rotate property at t.  none is no turn about the other's axis; the rotations mix as two rotate3d()
 * do, at the ends too (the axis of the result has length one), and two nones stay none.
 */
static void
motion_mix_rotate(
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	struct motion_value *out)
{
	/* Neither is a rotation. */
	if (a->own == 0 && b->own == 0)
		return;

	/* A none reads as zeros, a turn of no angle. */
	out->own = CSS_OWN_ROTATE;
	css_rotation_mix(a->turn, b->turn, t, out->turn);
}

/*
 * Mixes two values of a property at t (0 is a, 1 is b; out gets the functions of transform, the tracks, the shadows or the filter
 * functions in buffer).  The color is the element's, which the text shadows of currentcolor take.
 */
static void
motion_mix(
	int channel,
	const struct motion_value *a,
	const struct motion_value *b,
	float t,
	uint32_t color,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	int index;

	memset(out, 0, sizeof(*out));
	out->scale[0] = 1.0f;
	out->scale[1] = 1.0f;
	out->scale[2] = 1.0f;
	out->translate[0].unit = CSS_UNIT_PX;
	out->translate[1].unit = CSS_UNIT_PX;
	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		out->count = css_transform_list_mix(a->ops, a->count, b->ops, b->count, t, holder, buffer->ops);
		out->ops = out->count > 0 ? buffer->ops : NULL;
		out->set = a->set || b->set;
		break;
	case CSS_MOTION_TRANSLATE:
		out->own = a->own | b->own;
		out->translate[0] = css_motion_length_mix(&a->translate[0], &b->translate[0], t, holder);
		out->translate[1] = css_motion_length_mix(&a->translate[1], &b->translate[1], t, holder);
		out->translate_z = motion_lerp(a->translate_z, b->translate_z, t);
		break;
	case CSS_MOTION_SCALE:
		out->own = a->own | b->own;
		for (index = 0; index < 3; index++)
			out->scale[index] = motion_lerp(a->scale[index], b->scale[index], t);
		break;
	case MOTION_OPACITY:
		/* A timing function that goes past its ends does not take the opacity out of 0 to 1. */
		out->opacity = fminf(1.0f, fmaxf(0.0f, motion_lerp(a->opacity, b->opacity, t)));
		break;
	case MOTION_FLEX_GROW:
	case MOTION_FLEX_SHRINK:
		/* Neither is ever negative, past the ends of a timing function too. */
		out->number = fmaxf(0.0f, motion_lerp(a->number, b->number, t));
		break;
	case MOTION_ORDER:
		out->whole = motion_lerp_whole(a->whole, b->whole, t);
		break;
	case MOTION_GRID_COLUMNS:
	case MOTION_GRID_ROWS:
		motion_mix_tracks(a, b, t, holder, out, buffer);
		out->keyword = t < 0.5f ? a->keyword : b->keyword;
		break;
	default:
		if (motion_field_color(channel)) {
			out->color = motion_mix_color(a->color, b->color, t);
			break;
		}
		if (motion_field_list(channel)) {
			if (motion_field_kind(channel) == MOTION_FIELD_FILTERS) {
				out->item_count = motion_mix_filters(a, b, t, buffer->filters, &out->item_current);
				out->items = out->item_count > 0 ? buffer->filters : NULL;
				out->item_size = sizeof(struct css_filter);
			} else {
				out->item_count = motion_mix_shadows(a, b, t, color, motion_field_kind(channel) == MOTION_FIELD_TEXT_SHADOWS,
				    buffer->shadows, &out->item_current);
				out->items = out->item_count > 0 ? buffer->shadows : NULL;
				out->item_size = sizeof(struct css_shadow);
			}
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_FONT_ADJUST) {
			/* Ratios of one measure mix, held at 0; others switch at the half. */
			out->keyword = t < 0.5f ? a->keyword : b->keyword;
			out->number = t < 0.5f ? a->number : b->number;
			if (a->keyword == b->keyword && a->keyword != CSS_FONT_ADJUST_NONE)
				out->number = fmaxf(0.0f, motion_lerp(a->number, b->number, t));
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_CONTAIN_SIZE) {
			motion_contain_mix(a, b, t, holder, out);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_BORDER_IMAGE) {
			motion_image_mix(a, b, t, motion_fields[channel - MOTION_FIELD_FIRST].side, holder, out);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_CLIP) {
			/* Edge by edge; an auto edge stays auto (only rectangles with the same auto edges move). */
			out->keyword = t < 0.5f ? a->keyword : b->keyword;
			for (index = 0; index < 4; index++) {
				if (a->edges[index].unit == CSS_UNIT_AUTO || b->edges[index].unit == CSS_UNIT_AUTO)
					out->edges[index] = t < 0.5f ? a->edges[index] : b->edges[index];
				else
					out->edges[index] = css_motion_length_mix(&a->edges[index], &b->edges[index], t, holder);
			}
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_RADIUS) {
			/* Each radius as a length; one of pixels or of a percentage alone is held at 0 (a timing function may overshoot). */
			for (index = 0; index < 2; index++) {
				out->edges[index] = css_motion_length_mix(&a->edges[index], &b->edges[index], t, holder);
				if (out->edges[index].value < 0.0f &&
				    (out->edges[index].unit == CSS_UNIT_PX || out->edges[index].offset == 0.0f))
					out->edges[index].value = 0.0f;
			}
			break;
		}
		if (motion_mask_axis(channel)) {
			motion_positions_mix(a, b, t, holder, out, buffer);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_LAYER_POS) {
			out->length = css_motion_length_mix(&a->length, &b->length, t, holder);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_LAYER_SIZE) {
			/* Each axis mixes as a nonnegative length, while paired auto axes stay auto. */
			out->keyword = CSS_BACKGROUND_SIZE_LENGTHS;
			for (index = 0; index < 2; index++) {
				if (a->edges[index].unit == CSS_UNIT_AUTO && b->edges[index].unit == CSS_UNIT_AUTO) {
					out->edges[index] = a->edges[index];
					continue;
				}
				out->edges[index] = motion_mix_length_kept(&a->edges[index], &b->edges[index], t, 1, holder);
				if (out->edges[index].value < 0.0f &&
				    (out->edges[index].unit == CSS_UNIT_PX ||
				     (out->edges[index].unit == CSS_UNIT_PERCENT && out->edges[index].offset == 0.0f)))
					out->edges[index].value = 0.0f;
			}
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_ORIGIN) {
			for (index = 0; index < 2; index++)
				out->edges[index] = css_motion_length_mix(&a->edges[index], &b->edges[index], t, holder);
			out->number = motion_lerp(a->number, b->number, t);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_SHAPE) {
			motion_mix_shape(a, b, t, holder, out, buffer);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_ROTATE) {
			motion_mix_rotate(a, b, t, out);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_ROTATE) {
			out->whole = a->whole;
			out->number = motion_lerp(a->number, b->number, t);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_PATH) {
			motion_mix_offset_path(a, b, t, holder, out, buffer);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_ASPECT) {
			/* Ratios mix by their logarithms (1/1 and 4/1 meet at 2/1); an end of the time is that ratio exactly. */
			out->whole = a->whole;
			out->number = expf(motion_lerp(logf(a->number), logf(b->number), t));
			if (t == 0.0f)
				out->number = a->number;
			else if (t == 1.0f)
				out->number = b->number;
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_KIND_LENGTH) {
			out->length = css_motion_length_mix(&a->length, &b->length, t, holder);
			break;
		}
		if (channel >= MOTION_FIELD_FIRST) {
			out->number = motion_lerp(a->number, b->number, t);
			switch (motion_fields[channel - MOTION_FIELD_FIRST].kind) {
			case MOTION_FIELD_Z_INDEX:
				out->whole = motion_lerp_whole(a->whole, b->whole, t);
				break;
			case MOTION_FIELD_VISIBILITY:
				/* Visible between the ends; a progress past an end (a timing function may overshoot) is that end. */
				out->whole = t <= 0.0f ? a->whole : (t >= 1.0f ? b->whole : MOTION_VISIBLE);
				break;
			case MOTION_FIELD_OUTLINE_OFFSET:
				break;
			case MOTION_FIELD_SVG_OPACITY:
				out->number = fminf(1.0f, out->number);
				if (out->number < 0.0f)
					out->number = 0.0f;
				break;
			case MOTION_FIELD_MITER_LIMIT:
				if (out->number < 1.0f)
					out->number = 1.0f;
				break;
			case MOTION_FIELD_FONT_WEIGHT:
				/* A real number from 1 to 1000 (CSS Fonts 4). */
				out->number = fminf(1000.0f, fmaxf(1.0f, out->number));
				break;
			case MOTION_FIELD_LINES:
				/* An integer of 1 to 32767 (what the parser keeps): the nearest one, a half going up. */
				out->number = fminf(32767.0f, fmaxf(1.0f, floorf(out->number + 0.5f)));
				break;
			case MOTION_FIELD_COLUMN_COUNT:
				/* An integer of 1 to 65535 (what other browsers keep): the nearest one, a half going up. */
				out->number = fminf(65535.0f, fmaxf(1.0f, floorf(out->number + 0.5f)));
				break;
			default:
				if (out->number < 0.0f)
					out->number = 0.0f;
				break;
			}
			break;
		}
		out->length = motion_mix_length_kept(&a->length, &b->length, t, motion_lengths[channel - MOTION_LENGTH_FIRST].nonnegative, holder);
		if (motion_lengths[channel - MOTION_LENGTH_FIRST].nonnegative && out->length.value < 0.0f &&
		    (out->length.unit == CSS_UNIT_PX || out->length.unit == CSS_UNIT_NUMBER ||
		     (out->length.unit == CSS_UNIT_PERCENT && out->length.offset == 0.0f)))
			out->length.value = 0.0f;
		break;
	}
}

/* Reads the items of a list of a transition's longhands (the items of a comma list, outside parentheses, without the spaces round them). */
static int
motion_split(
	const struct vm_string *string,
	char items[MOTION_ITEMS][MOTION_TEXT])
{
	size_t index;
	size_t length;
	int count;
	int depth;
	uint16_t unit;

	if (string == NULL)
		return 0;
	count = 0;
	length = 0;
	depth = 0;
	for (index = 0; index < string->length; index++) {
		unit = vm_string_at(string, index);
		if (unit == '(')
			depth++;
		else if (unit == ')' && depth > 0)
			depth--;
		if (unit == ',' && depth == 0) {
			while (length > 0 && items[count][length - 1U] == ' ')
				length--;
			items[count][length] = '\0';
			count++;
			length = 0;
			if (count == MOTION_ITEMS)
				return count;
			continue;
		}
		if (length == 0 && unit == ' ')
			continue;
		if (unit < 128U && length < MOTION_TEXT - 1U)
			items[count][length++] = (char)unit;
	}
	while (length > 0 && items[count][length - 1U] == ' ')
		length--;
	items[count][length] = '\0';
	return count + 1;
}

/* Reads a time (seconds, or milliseconds with ms). */
static double
motion_time(
	const char *text)
{
	char *end;
	double seconds;

	seconds = strtod(text, &end);
	if (end == text)
		return 0.0;
	if (end[0] == 'm' && end[1] == 's')
		seconds /= 1000.0;
	return seconds;
}

/* Whether a property name of a list is the name given or all (ASCII letters in either case). */
static int
motion_name_matches(
	const char *text,
	const char *name)
{
	size_t index;

	for (index = 0; name[index] != '\0'; index++) {
		if (text[index] == '\0' || (text[index] | 0x20) != name[index])
			return 0;
	}
	return text[index] == '\0';
}

/* Whether a property name names one of the words of a list (separated by a space). */
static int
motion_list_names(
	const char *text,
	const char *list)
{
	char word[32];
	size_t length;

	for (; *list != '\0'; list += length + (list[length] == ' ')) {
		length = strcspn(list, " ");
		if (length < sizeof(word)) {
			memcpy(word, list, length);
			word[length] = '\0';
			if (motion_name_matches(text, word))
				return 1;
		}
	}
	return 0;
}

/* Whether a property name of a list names a channel's property: its own name, all, or the shorthand that sets it. */
static int
motion_item_names(
	const char *text,
	int channel)
{
	if (motion_name_matches(text, motion_name(channel)) || motion_name_matches(text, "all"))
		return 1;
	if (channel == MOTION_FLEX_GROW || channel == MOTION_FLEX_SHRINK)
		return motion_name_matches(text, "flex");
	if (channel == MOTION_GRID_COLUMNS || channel == MOTION_GRID_ROWS)
		return motion_list_names(text, "grid-template grid");
	if (channel < MOTION_LENGTH_FIRST)
		return 0;
	if (channel >= MOTION_FIELD_FIRST)
		return motion_list_names(text, motion_fields[channel - MOTION_FIELD_FIRST].shorthands);
	return motion_list_names(text, motion_lengths[channel - MOTION_LENGTH_FIRST].shorthands);
}

/* The channels a property name of a list names; the last names asked are kept, as every style that has transitions asks each time. */
static const struct css_motion_mask *
motion_name_mask(
	struct css_motions *motions,
	const char *text)
{
	static const struct css_motion_mask none;
	struct motion_named *named;
	uint32_t hash;
	size_t length;
	int channel;

	hash = 2166136261U;
	for (length = 0; text[length] != '\0'; length++)
		hash = (hash ^ (unsigned char)text[length]) * 16777619U;
	if (length >= sizeof(named->name))
		return &none;
	named = &motions->named[(hash ^ (hash >> 16)) & (MOTION_NAMED - 1U)];
	if (strcmp(named->name, text) == 0)
		return &named->mask;
	memcpy(named->name, text, length + 1U);
	memset(&named->mask, 0, sizeof(named->mask));
	for (channel = 0; channel < MOTION_CHANNELS_ALL; channel++) {
		if (motion_item_names(text, channel))
			css_motion_mask_add(&named->mask, channel);
	}
	return &named->mask;
}

/* Finds the item of a style's transition lists that is each channel's property's (the last that names it or all); the lists are read once. */
static void
motion_items(
	struct css_motions *motions,
	const struct css_style *style,
	struct motion_item items[MOTION_CHANNELS_ALL])
{
	char properties[MOTION_ITEMS][MOTION_TEXT];
	char durations[MOTION_ITEMS][MOTION_TEXT];
	char delays[MOTION_ITEMS][MOTION_TEXT];
	char behaviors[MOTION_ITEMS][MOTION_TEXT];
	char physical[CSS_TRANSITION_PHYSICAL][CSS_TRANSITION_NAME];
	struct css_motion_mask mask;
	struct motion_item made;
	int physical_count;
	int property_count;
	int duration_count;
	int delay_count;
	int behavior_count;
	int channel;
	int index;
	int name;

	memset(items, 0, MOTION_CHANNELS_ALL * sizeof(*items));
	if (style->transition_duration == NULL && style->transition_delay == NULL)
		return;
	property_count = 0;
	if (style->transition_property != NULL)
		property_count = motion_split(style->transition_property, properties);
	duration_count = motion_split(style->transition_duration, durations);
	delay_count = motion_split(style->transition_delay, delays);
	behavior_count = motion_split(style->transition_behavior, behaviors);

	/* The item of each property of the list (one for every property, without a list); a later one takes the channels it names. */
	for (index = 0; index < (style->transition_property == NULL ? 1 : property_count); index++) {
		made.found = 1;
		made.duration = duration_count != 0 ? motion_time(durations[index % duration_count]) : 0.0;
		made.delay = delay_count != 0 ? motion_time(delays[index % delay_count]) : 0.0;
		made.discrete = behavior_count != 0 && strcmp(behaviors[index % behavior_count], "allow-discrete") == 0;
		made.timing = css_timing_item(style->transition_timing, (size_t)index);
		if (style->transition_property == NULL) {
			mask = *motion_name_mask(motions, "all");
		} else {
			memset(&mask, 0, sizeof(mask));
			physical_count = css_transition_physical(style, properties[index], physical);
			if (physical_count == 0)
				css_motion_mask_join(&mask, motion_name_mask(motions, properties[index]));
			for (name = 0; name < physical_count; name++)
				css_motion_mask_join(&mask, motion_name_mask(motions, physical[name]));
		}
		for (channel = motion_mask_next(&mask, 0); channel < MOTION_CHANNELS_ALL; channel = motion_mask_next(&mask, channel + 1))
			items[channel] = made;
	}
}

/* Keeps a copy of a run of tokens and of the units of their texts (their comments are let go); 0 when there is no memory. */
static int
motion_tokens_keep(
	struct motion_tokens *held,
	const struct css_token *tokens,
	size_t count)
{
	struct css_token *items;
	uint16_t *units;
	size_t length;
	size_t index;

	/* One block for the tokens and the texts. */
	length = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].text != NULL)
			length += tokens[index].length;
	}
	items = malloc(count * sizeof(*items) + length * sizeof(*units) + 1U);
	if (items == NULL)
		return 0;

	/* Copies each token, its text after the tokens. */
	units = (uint16_t *)(items + count);
	for (index = 0; index < count; index++) {
		items[index] = tokens[index];
		items[index].leading_comments = NULL;
		items[index].leading_comments_length = 0;
		if (tokens[index].text == NULL)
			continue;
		memcpy(units, tokens[index].text, tokens[index].length * sizeof(*units));
		items[index].text = units;
		units += tokens[index].length;
	}
	free(held->items);
	held->items = items;
	held->count = count;

	/* Succeeded. */
	return 1;
}

/* Whether two runs of tokens are the same value. */
static int
motion_tokens_same(
	const struct css_token *held,
	size_t held_count,
	const struct css_token *tokens,
	size_t count)
{
	size_t index;
	int differ;

	if (held_count != count)
		return 0;
	for (index = 0; index < count; index++) {
		if (held[index].type != tokens[index].type || held[index].number != tokens[index].number ||
		    held[index].delim != tokens[index].delim)
			return 0;
		if (held[index].text == NULL || tokens[index].text == NULL) {
			if (held[index].text != tokens[index].text)
				return 0;
			continue;
		}
		if (held[index].length != tokens[index].length)
			return 0;
		differ = memcmp(held[index].text, tokens[index].text, held[index].length * sizeof(uint16_t));
		if (differ != 0)
			return 0;
	}

	/* Succeeded: the same. */
	return 1;
}

/* Frees what a custom property's transition holds. */
static void
motion_custom_clear(
	struct motion_custom *custom)
{
	free(custom->from.items);
	free(custom->to.items);
	free(custom->back.items);
	motion_run_free(custom->run);
}

/* Takes one of a record's custom property transitions away. */
static void
motion_custom_remove(
	struct motion_record *record,
	int index)
{
	motion_custom_clear(&record->customs[index]);
	record->custom_count--;
	memmove(&record->customs[index], &record->customs[index + 1],
	    (size_t)(record->custom_count - index) * sizeof(*record->customs));
}

/* Frees all of a record's custom property transitions. */
static void
motion_customs_free(
	struct motion_record *record)
{
	int index;

	for (index = 0; index < record->custom_count; index++)
		motion_custom_clear(&record->customs[index]);
	free(record->customs);
	record->customs = NULL;
	record->custom_count = 0;
}

/* The index of a record's transition of a custom property; -1 for none. */
static int
motion_custom_find(
	const struct motion_record *record,
	const struct vm_string *name)
{
	int index;
	int same;

	for (index = 0; index < record->custom_count; index++) {
		same = vm_string_equal(record->customs[index].name, name);
		if (same)
			return index;
	}

	/* None. */
	return -1;
}

/* Whether a transition's time is over (one no frame has shown yet, or held by a script, is not). */
static int
motion_custom_over(
	const struct motion_run *run,
	double now)
{
	return !run->has_held && !run->pending && now - run->start - run->delay >= run->duration;
}

/*
 * The item of a style's transition lists that is a custom property's: the last that names it (the case of its letters as written)
 * or all, or the one item of a style with no list of properties.
 */
static struct motion_item
motion_custom_item(
	const struct css_style *style,
	const struct vm_string *name)
{
	char properties[MOTION_ITEMS][MOTION_TEXT];
	char durations[MOTION_ITEMS][MOTION_TEXT];
	char delays[MOTION_ITEMS][MOTION_TEXT];
	struct motion_item made;
	size_t unit;
	int property_count;
	int duration_count;
	int delay_count;
	int named;
	int index;

	memset(&made, 0, sizeof(made));
	if (style->transition_duration == NULL && style->transition_delay == NULL)
		return made;
	property_count = style->transition_property != NULL ? motion_split(style->transition_property, properties) : 1;
	duration_count = motion_split(style->transition_duration, durations);
	delay_count = motion_split(style->transition_delay, delays);

	/* The last item that names it. */
	for (index = property_count - 1; index >= 0; index--) {
		named = style->transition_property == NULL || motion_name_matches(properties[index], "all");
		if (!named && strlen(properties[index]) == name->length) {
			for (unit = 0; unit < name->length; unit++) {
				if ((uint16_t)(unsigned char)properties[index][unit] != vm_string_at(name, unit))
					break;
			}
			named = unit == name->length;
		}
		if (!named)
			continue;
		made.found = 1;
		made.duration = duration_count != 0 ? motion_time(durations[index % duration_count]) : 0.0;
		made.delay = delay_count != 0 ? motion_time(delays[index % delay_count]) : 0.0;
		made.timing = css_timing_item(style->transition_timing, (size_t)index);
		break;
	}

	/* Succeeded: the item, or none. */
	return made;
}

/* Whether a value is small enough for a record to keep a copy of. */
static int
motion_tokens_fit(
	const struct css_token *tokens,
	size_t count)
{
	size_t units;
	size_t index;

	if (count > MOTION_CUSTOM_TOKENS)
		return 0;
	units = 0;
	for (index = 0; index < count; index++) {
		if (tokens[index].text != NULL)
			units += tokens[index].length;
	}

	/* Within the units kept too. */
	return units <= MOTION_CUSTOM_UNITS;
}

/* Takes a custom property's entry away, with the transition it may run. */
static void
motion_custom_drop(
	struct css_motions *motions,
	struct motion_record *record,
	int index)
{
	if (record->customs[index].run != NULL)
		motion_bump_revision(motions);
	motion_custom_remove(record, index);
}

/*
 * Keeps the value the cascade gives a custom property (the entry at index, -1 for none, in the record, which is made when there is
 * none) with no transition: the one that ran ends.  0 when there is no memory.
 */
static int
motion_custom_rest(
	struct css_motions *motions,
	struct motion_record **record,
	struct dom_element *element,
	int index,
	const struct css_motion_custom *value)
{
	struct motion_custom *customs;
	struct motion_custom *custom;
	int same;
	int kept;

	if (*record == NULL) {
		*record = motion_add(motions, element, CSS_PSEUDO_ELEMENT_NONE);
		if (*record == NULL)
			return 0;
	}

	/* A new entry holds nothing yet. */
	if (index < 0) {
		customs = realloc((*record)->customs, (size_t)((*record)->custom_count + 1) * sizeof(*customs));
		if (customs == NULL)
			return 0;
		(*record)->customs = customs;
		index = (*record)->custom_count;
		memset(&customs[index], 0, sizeof(*customs));
		customs[index].name = value->name;
		customs[index].syntax = value->syntax;
		(*record)->custom_count++;
	}
	custom = &(*record)->customs[index];

	/* The transition that ran, and the values only it uses. */
	if (custom->run != NULL) {
		motion_run_free(custom->run);
		custom->run = NULL;
		custom->ended = 0;
		free(custom->from.items);
		memset(&custom->from, 0, sizeof(custom->from));
		free(custom->back.items);
		memset(&custom->back, 0, sizeof(custom->back));
		motion_bump_revision(motions);
	}

	/* The value, copied only when it is another one. */
	same = custom->to.items != NULL && motion_tokens_same(custom->to.items, custom->to.count, value->tokens, value->count);
	if (same)
		return 1;
	kept = motion_tokens_keep(&custom->to, value->tokens, value->count);
	if (!kept) {
		motion_custom_drop(motions, *record, index);
		return 0;
	}

	/* Succeeded: the value is kept. */
	return 1;
}

/*
 * Starts a custom property's transition from a value (the one shown) to the one the cascade gives, in the place of the one that runs
 * (index, -1 for none); a change back to the value that one left takes only the part of the time it had gone.  0 when there is no
 * memory (the one that ran is then gone).
 */
static int
motion_custom_start(
	struct css_motions *motions,
	struct motion_record *record,
	int index,
	const struct css_motion_custom *value,
	const struct motion_item *item,
	const struct css_token *from,
	size_t from_count,
	double now)
{
	struct motion_custom fresh;
	struct motion_custom *customs;
	const struct motion_custom *active;
	const struct css_token *back;
	size_t back_count;
	double shorten;
	int made;

	/* The reversing shortening factor, when the value goes back to the one the running transition left. */
	active = index >= 0 ? &record->customs[index] : NULL;
	shorten = 1.0;
	back = from;
	back_count = from_count;
	if (active != NULL && active->run != NULL && !motion_custom_over(active->run, now) &&
	    motion_tokens_same(active->back.items, active->back.count, value->tokens, value->count)) {
		shorten = fabs((double)motion_run_eased(active->run, now) * active->run->shorten + 1.0 - active->run->shorten);
		if (shorten > 1.0)
			shorten = 1.0;
		back = active->to.items;
		back_count = active->to.count;
	}

	/* The new transition, its values copied before the old one (which they may point into) goes. */
	memset(&fresh, 0, sizeof(fresh));
	fresh.name = value->name;
	fresh.syntax = value->syntax;
	fresh.run = calloc(1U, sizeof(*fresh.run));
	made = fresh.run != NULL && motion_tokens_keep(&fresh.from, from, from_count) &&
	    motion_tokens_keep(&fresh.to, value->tokens, value->count) && motion_tokens_keep(&fresh.back, back, back_count);
	if (index >= 0)
		motion_custom_remove(record, index);
	customs = made ? realloc(record->customs, (size_t)(record->custom_count + 1) * sizeof(*customs)) : NULL;
	if (customs == NULL) {
		motion_custom_clear(&fresh);
		motion_bump_revision(motions);
		return 0;
	}
	fresh.run->shorten = shorten;
	fresh.run->start = now;
	fresh.run->pending = 1;
	fresh.run->serial = motion_serial_next();
	fresh.run->generation = motions->transition_generation;
	fresh.run->duration = item->duration * shorten;
	fresh.run->delay = item->delay < 0.0 ? item->delay * shorten : item->delay;
	fresh.run->timing = item->timing;
	record->customs = customs;
	record->customs[record->custom_count] = fresh;
	record->custom_count++;
	motion_bump_revision(motions);

	/* Succeeded: the transition runs. */
	return 1;
}

/* The hash of an element's address and one of its pseudo-elements, in the slots of a table. */
static size_t
motion_slot_of(
	const struct dom_element *element,
	int pseudo,
	size_t capacity)
{
	uint64_t hash;

	hash = ((uint64_t)((uintptr_t)element >> 4) + (uint64_t)pseudo) * 0x9e3779b97f4a7c15ULL;
	return (size_t)(hash >> 32) & (capacity - 1U);
}

/* Finds the slot of the record of an element or of one of its pseudo-elements (the slot of the first free one when it has none). */
static size_t
motion_find_slot(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo)
{
	size_t slot;

	slot = motion_slot_of(element, pseudo, motions->capacity);
	while (motions->slots[slot] != NULL && (motions->slots[slot]->element != element || motions->slots[slot]->pseudo != pseudo))
		slot = (slot + 1U) & (motions->capacity - 1U);
	return slot;
}

/* Gives the slots room for one more record (the table is at most half full); ENOMEM when it cannot. */
static int
motion_grow(
	struct css_motions *motions)
{
	struct motion_record **grown;
	size_t capacity;
	size_t index;

	if (motions->capacity != 0U && (motions->count + 1U) * 2U <= motions->capacity)
		return 0;
	capacity = motions->capacity == 0U ? MOTION_SLOTS : motions->capacity * 2U;
	grown = calloc(capacity, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	for (index = 0; index < motions->capacity; index++) {
		struct motion_record *record;
		size_t slot;

		record = motions->slots[index];
		if (record == NULL)
			continue;
		slot = motion_slot_of(record->element, record->pseudo, capacity);
		while (grown[slot] != NULL)
			slot = (slot + 1U) & (capacity - 1U);
		grown[slot] = record;
	}
	free(motions->slots);
	motions->slots = grown;
	motions->capacity = capacity;
	return 0;
}

/* Finds the record of an element or of one of its pseudo-elements (NULL: none). */
static struct motion_record *
motion_find_pseudo(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo)
{
	if (motions->count == 0U)
		return NULL;
	return motions->slots[motion_find_slot(motions, element, pseudo)];
}

/* Finds an element's record (NULL: none). */
static struct motion_record *
motion_find(
	const struct css_motions *motions,
	const struct dom_element *element)
{
	return motion_find_pseudo(motions, element, CSS_PSEUDO_ELEMENT_NONE);
}

/* Makes the record of an element or of one of its pseudo-elements (it has none); NULL when it cannot. */
static struct motion_record *
motion_add(
	struct css_motions *motions,
	struct dom_element *element,
	int pseudo)
{
	struct motion_record *record;

	if (motion_grow(motions) != 0)
		return NULL;
	record = calloc(1U, sizeof(*record));
	if (record == NULL)
		return NULL;
	record->element = element;
	record->pseudo = pseudo;
	record->born = motions->epoch;
	motions->slots[motion_find_slot(motions, element, pseudo)] = record;
	motions->count++;
	if (pseudo != CSS_PSEUDO_ELEMENT_NONE)
		motions->pseudo_count++;
	return record;
}

/* Frees the record in a slot, and moves the ones behind it that belong before it back. */
static void
motion_remove_slot(
	struct css_motions *motions,
	size_t slot)
{
	size_t mask;
	size_t next;
	size_t home;
	int between;

	mask = motions->capacity - 1U;
	for (next = 0; next < (size_t)motions->slots[slot]->anim_count; next++)
		motion_clock_release(motions, &motions->slots[slot]->anim[next]);
	motions->slots[slot]->anim_count = 0;
	if (motions->slots[slot]->pseudo != CSS_PSEUDO_ELEMENT_NONE)
		motions->pseudo_count--;
	motion_record_free(motions->slots[slot]);
	motions->slots[slot] = NULL;
	motions->count--;
	next = slot;
	for (;;) {
		next = (next + 1U) & mask;
		if (motions->slots[next] == NULL)
			break;
		home = motion_slot_of(motions->slots[next]->element, motions->slots[next]->pseudo, motions->capacity);
		between = slot <= next ? (slot < home && home <= next) : (slot < home || home <= next);
		if (between)
			continue;
		motions->slots[slot] = motions->slots[next];
		motions->slots[next] = NULL;
		slot = next;
	}
}

/* Makes the table. */
int
css_motions_create(
	struct css_motions **motions)
{
	*motions = calloc(1U, sizeof(**motions));
	if (*motions == NULL)
		return ENOMEM;

	/* The animations that turn begin at the pace of a machine nothing is known of. */
	css_turn_pace_start(&(*motions)->turn_pace);
	(*motions)->revision = 1U;

	/* Succeeded: the caller owns the empty table. */
	return 0;
}

/* Sets the clock the transitions run by (seconds; the page's own, which a headless run moves by itself). */
void
css_motions_set_clock(
	struct css_motions *motions,
	double (*clock)(void *context),
	void *context)
{
	motions->clock = clock;
	motions->clock_context = context;
}

/* Frees the table and what it keeps. */
void
css_motions_destroy(
	struct css_motions *motions)
{
	size_t index;

	if (motions == NULL)
		return;
	for (index = 0; index < motions->capacity; index++) {
		if (motions->slots[index] != NULL)
			motion_record_free(motions->slots[index]);
	}
	free(motions->slots);
	css_calc_kept_release(&motions->calc_holder);
	free(motions);
}

/*
 * Holds again only the kept calculations the table's values have now: the values the cascade gave last and the ends of the
 * transitions that run.  The chunks that only the values it let go held are free once nothing else holds them.
 */
void
css_motions_rehold(
	struct css_motions *motions)
{
	struct css_calc_holder fresh;
	struct motion_record *record;
	struct motion_channel *channel;
	size_t index;
	int kind;

	if (motions == NULL)
		return;

	/* The new holder holds what the values have before the old one lets go, so that none of them is free between. */
	memset(&fresh, 0, sizeof(fresh));
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL || record->channel == NULL)
			continue;
		for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
			channel = &record->channel[kind];
			if (channel->has_last)
				motion_value_hold(&channel->last, &fresh);
			if (channel->run != NULL) {
				motion_value_hold(&channel->run->from, &fresh);
				motion_value_hold(&channel->run->to, &fresh);
				motion_value_hold(&channel->run->back, &fresh);
			}
		}
	}
	css_calc_kept_release(&motions->calc_holder);
	motions->calc_holder = fresh;
}

/* Tells whether the table is to hold its kept calculations again: it made many entries while the table of them has few free chunks. */
int
css_motions_calc_crowded(
	const struct css_motions *motions)
{
	return motions != NULL && css_calc_kept_crowded(&motions->calc_holder);
}

/*
 * Gives the next serial of a CSS animation or transition. The count is one for the whole process, so an animation is
 * never taken for one of another document's table; 0 is skipped, as it means none.
 */
static uint32_t
motion_serial_next(
	void)
{
	uint32_t serial;

	do {
		serial = portable_atomic_fetch_add(&css_motion_serial, 1U, PORTABLE_RELAXED) + 1U;
	} while (serial == 0U);
	return serial;
}

/* Advances the table's state revision while skipping zero so zero means unsynced. */
static void
motion_bump_revision(
	struct css_motions *motions)
{
	/* Ignores a missing table. */
	if (motions == NULL)
		return;

	/* Increments revision and wraps past zero so zero stays reserved for unsynced callers. */
	motions->revision++;
	if (motions->revision == 0U)
		motions->revision = 1U;
}

/* Returns the active duration of a CSS animation clock in seconds (HUGE_VAL when infinite). */
static double
motion_clock_span(
	const struct motion_clock *clock)
{
	/* Zero or negative duration collapses the active span to zero. */
	if (clock->duration <= 0.0)
		return 0.0;

	/* Negative iteration count marks an infinite animation. */
	if (clock->iterations < 0.0)
		return HUGE_VAL;

	/* Succeeded: finite active duration in seconds. */
	return clock->duration * clock->iterations;
}

/* Returns the Web Animations end time max(delay + active duration, 0) in seconds. */
static double
motion_clock_end_time(
	const struct motion_clock *clock)
{
	double span;
	double end_time;

	/* Computes delay plus active duration and clamps negative totals to zero. */
	span = motion_clock_span(clock);
	end_time = clock->delay + span;
	if (end_time < 0.0)
		return 0.0;

	/* Succeeded: non-negative end time in seconds. */
	return end_time;
}

/*
 * The playback rate a clock's time runs at: a script's may be other than 1.
 * The clock of a style's animation has one only on a progress timeline, where
 * a script may have written it (0 among them).
 */
static double
motion_clock_rate(
	const struct motion_clock *clock)
{
	if (clock->timeline != NULL && clock->progress_rated)
		return clock->progress_rate;
	if (clock->rate == 0.0)
		return 1.0;
	return clock->rate;
}

/* The time a clock that runs from a start has come to at a time of its timeline: a rate of 0 keeps the time it had. */
static double
motion_clock_run(
	const struct motion_clock *clock,
	double now,
	double start)
{
	double rate;

	rate = motion_clock_rate(clock);
	if (rate == 0.0)
		return clock->rate_time;
	return (now - start) * rate;
}

/* The start that gives a clock the time at a time of its timeline (a rate of 0 keeps no time by it). */
static double
motion_clock_origin(
	const struct motion_clock *clock,
	double now,
	double time)
{
	double rate;

	rate = motion_clock_rate(clock);
	if (rate == 0.0)
		return now;
	return now - time / rate;
}

/* Whether a time is at or past the end a clock runs towards: its end, or 0 running backwards (a standing one reaches none). */
static int
motion_clock_finished(
	const struct motion_clock *clock,
	double elapsed,
	double end_time)
{
	double rate;

	rate = motion_clock_rate(clock);
	if (rate < 0.0)
		return elapsed <= MOTION_SLACK;
	return rate > 0.0 && isfinite(end_time) && elapsed >= end_time - MOTION_SLACK;
}

/* The current time a script reads: one that ran backwards past its start stays at 0 unless it was sought there. */
static double
motion_clock_reported(
	const struct motion_clock *clock,
	double elapsed)
{
	if (clock->timeline != NULL && !clock->seeked && !clock->has_held && motion_clock_rate(clock) < 0.0 && elapsed < 0.0)
		return 0.0;
	return elapsed;
}

/*
 * Writes the playback rate of a clock on a progress timeline.  A start that
 * follows the attachment range is taken anew from the range, else the current
 * time stays as it was.  Returns EINVAL for a clock of the document's time.
 */
static int
motion_clock_set_rate(
	struct motion_clock *clock,
	double now,
	double rate)
{
	double current;

	if (clock->timeline == NULL)
		return EINVAL;
	current = NAN;
	if (motion_clock_resolved(clock))
		current = motion_clock_current(clock, now);
	clock->progress_rate = rate;
	clock->progress_rated = 1;
	if (rate == 0.0)
		clock->rate_time = isfinite(current) ? current : 0.0;
	if (!clock->has_held && !clock->timeline->aligned && isfinite(current)) {
		clock->start = motion_clock_origin(clock, clock->timeline->percent, current);
		clock->ahead = current;
	}
	clock->seeked = 0;
	return 0;
}

/* The time a clock runs by: the document's (now), or its scroll timeline's last sample, 1 second a percent. */
static double
motion_clock_time(
	const struct motion_clock *clock,
	double now)
{
	return clock->timeline != NULL ? clock->timeline->percent : now;
}

/* Tells whether a clock has a time: one of a scroll timeline once it was sampled on a scroller with a range. */
static int
motion_clock_ticking(
	const struct motion_clock *clock)
{
	return clock->timeline == NULL || (clock->timeline->sampled && clock->timeline->active);
}

/* The start of a clock on a progress timeline: one that follows the attachment range is at its end running backwards. */
static double
motion_timeline_start(
	const struct motion_clock *clock)
{
	if (clock->timeline->aligned && !clock->has_held)
		return motion_clock_rate(clock) < 0.0 ? clock->timeline->range_end : clock->timeline->range_start;
	return clock->start;
}

/* The current time of a clock: a start that follows the attachment range is taken from the range as it is now. */
static double
motion_clock_current(
	const struct motion_clock *clock,
	double now)
{
	struct motion_clock shifted;

	if (clock->timeline == NULL || clock->has_held || !clock->timeline->aligned)
		return motion_clock_elapsed(clock, motion_clock_time(clock, now));
	shifted = *clock;
	shifted.start = motion_timeline_start(clock);
	shifted.pending = 0;
	return motion_clock_elapsed(&shifted, clock->timeline->percent);
}

/* Tells whether a clock has a current time: a held one, or one whose timeline has one. */
static int
motion_clock_resolved(
	const struct motion_clock *clock)
{
	return clock->timeline == NULL || clock->has_held || motion_clock_ticking(clock);
}

/*
 * Whether a clock's progress timeline stands at its boundary: at 0 or 100
 * percent, or with a view timeline's scroller at its start or end; for a
 * script's clock, as the script last said.
 */
static int
motion_clock_edge(
	const struct motion_clock *clock)
{
	const struct css_timeline_state *state;

	state = clock->timeline;
	if (state == NULL)
		return clock->held_edge;
	if (!state->active)
		return 0;
	return state->limit || fabs(state->percent) <= MOTION_SLACK || fabs(state->percent - 100.0) <= MOTION_SLACK;
}

/*
 * What a clock shows at a time past its delay of an active duration span:
 * 0 nothing, 1 the start before its delay, 2 a time in it, 3 its end; the
 * progress with the animation's direction in *progress.  At a boundary of
 * a progress timeline the end value shows without fill.
 */
static int
motion_clock_show(
	const struct motion_clock *clock,
	double time,
	double span,
	float *progress)
{
	double rate;
	double whole;
	double at;
	double position;
	int ended;
	int edge;
	int reverse;
	int phase;

	/* Running backwards (a script's), the end itself is still in it. */
	rate = motion_clock_rate(clock);
	ended = rate < 0.0 ? time > span + MOTION_SLACK : time >= span - MOTION_SLACK;
	edge = motion_clock_edge(clock);
	if (time < 0.0 || (rate < 0.0 && time <= 0.0)) {
		/* Before its delay. */
		if (!clock->backwards)
			return 0;
		whole = 0.0;
		at = 0.0;
		phase = 1;
	} else if (ended || time >= span - MOTION_SLACK) {
		/* At its end or after it: the end of the last iteration, or where a fractional count stops. */
		if (ended && !clock->forwards && !(edge && time <= span + MOTION_SLACK))
			return 0;
		at = clock->iterations < 0.0 ? 1.0 : clock->iterations;
		whole = floor(at);
		at -= whole;
		if (at == 0.0 && whole > 0.0) {
			at = 1.0;
			whole -= 1.0;
		}
		phase = 3;
	} else {
		position = time / clock->duration;
		whole = floor(position);
		at = position - whole;
		phase = 2;
	}
	reverse = clock->direction == 1 || (clock->direction == 2 && fmod(whole, 2.0) != 0.0) ||
	    (clock->direction == 3 && fmod(whole, 2.0) == 0.0);
	if (reverse)
		at = 1.0 - at;
	*progress = (float)at;
	return phase;
}

/*
 * The delay and duration of a clock on a scroll timeline: the attachment
 * range shared as the written delay and duration share their total; an auto
 * duration splits it among the iterations.
 */
static void
motion_timeline_timing(
	const struct motion_clock *clock,
	int written,
	double iterations,
	double *delay,
	double *duration)
{
	double length;
	double total;
	double scale;

	/* Endless or no iterations have no length. */
	length = clock->timeline->range_end - clock->timeline->range_start;
	if (length < 0.0)
		length = 0.0;
	if (iterations <= 0.0) {
		*delay = 0.0;
		*duration = 0.0;
		return;
	}
	if (!written) {
		*delay = 0.0;
		*duration = length / iterations;
		return;
	}
	total = *delay + *duration * iterations;
	scale = total > 0.0 ? length / total : 0.0;
	*delay *= scale;
	*duration *= scale;
}

/* The shares of the range the written delay and duration take; an auto duration takes all of it. */
static void
motion_timeline_share(
	struct motion_clock *clock,
	int written,
	double iterations,
	double delay,
	double duration)
{
	double total;

	/* Endless or no iterations have no length. */
	clock->delay_share = 0.0;
	clock->active_share = 0.0;
	if (iterations <= 0.0)
		return;
	if (!written) {
		clock->active_share = 1.0;
		return;
	}
	total = delay + duration * iterations;
	if (total <= 0.0)
		return;
	clock->delay_share = delay / total;
	clock->active_share = duration * iterations / total;
}

/*
 * The phase a clock on a progress timeline is in (1 before, 2 active, 3 after)
 * on the range as it is now, whether or not it fills, and the iteration it is
 * in.  At a boundary of the timeline the ends of the active time are in it.
 */
static int
motion_timeline_phase(
	const struct motion_clock *clock,
	double *iteration)
{
	double length;
	double delay;
	double active;
	double each;
	double time;
	double rate;
	double whole;
	int backwards;
	int edge;
	int phase;

	/* The delay and the active time on the range measured last. */
	length = fmax(0.0, clock->timeline->range_end - clock->timeline->range_start);
	delay = clock->delay_share * length;
	active = clock->active_share * length;
	time = motion_clock_current(clock, 0.0) - delay;
	rate = motion_clock_rate(clock);
	backwards = rate < 0.0;
	edge = motion_clock_edge(clock);

	/* Running backwards the start is after the active time, forwards it is in it. */
	if (time < -MOTION_SLACK || (backwards && time <= MOTION_SLACK && !(edge && time >= -MOTION_SLACK)))
		phase = 1;
	else if ((backwards ? time > active + MOTION_SLACK : time >= active - MOTION_SLACK) && !(edge && time <= active + MOTION_SLACK))
		phase = 3;
	else
		phase = 2;

	/* The iteration: the one it is in, or the last one at the end. */
	*iteration = 0.0;
	if (phase == 1 || clock->iterations <= 0.0 || active <= 0.0)
		return phase;
	each = active / clock->iterations;
	whole = floor((phase == 3 ? active : fmax(0.0, time)) / each + 1e-9);
	if (whole >= clock->iterations - MOTION_SLACK)
		whole = ceil(clock->iterations) - 1.0;
	*iteration = fmax(0.0, whole);
	return phase;
}

/* Times a clock anew from the shares on the range its timeline has now. */
static void
motion_timeline_retime(
	struct motion_clock *clock)
{
	double length;

	if (!clock->has_progress)
		return;
	length = fmax(0.0, clock->timeline->range_end - clock->timeline->range_start);
	clock->delay = clock->delay_share * length;
	clock->duration = clock->iterations > 0.0 ? clock->active_share * length / clock->iterations : 0.0;
}

/* Counts the clocks on scroll timelines and tells whoever watches. */
static void
motion_timelines_count(
	struct css_motions *motions,
	int change)
{
	motions->timelines = (unsigned)((int)motions->timelines + change);
	if (motions->timelines_changed != NULL)
		motions->timelines_changed(motions->timelines_context, motions->timelines);
}

/* Frees what an animation's clock owns, its name and its timeline. */
static void
motion_clock_release(
	struct css_motions *motions,
	struct motion_clock *clock)
{
	free(clock->name);
	clock->name = NULL;
	if (clock->timeline != NULL) {
		free(clock->timeline);
		clock->timeline = NULL;
		motion_timelines_count(motions, -1);
	}
}

/* Returns the current elapsed time of a CSS animation clock in seconds, clamping natural finish at end time. */
static double
motion_clock_elapsed(
	const struct motion_clock *clock,
	double now)
{
	double elapsed;
	double end_time;
	int finite_end;

	/* A paused clock reports its held time directly (which may be negative). */
	if (clock->has_held)
		return clock->held;

	/* A pending play clock holds at ahead until the next frame fixes start. */
	if (clock->pending)
		return clock->ahead;

	/* Clamps naturally finished unseeked animations to their non-negative end time (the end is behind one running backwards). */
	elapsed = motion_clock_run(clock, now, clock->start);
	if (!clock->seeked && clock->has_progress && !(clock->timeline != NULL && motion_clock_rate(clock) <= 0.0)) {
		end_time = motion_clock_end_time(clock);
		finite_end = isfinite(end_time);
		if (finite_end && elapsed > end_time)
			return end_time;
	}

	/* Succeeded: elapsed time in seconds. */
	return elapsed;
}

/* Returns the current elapsed time of a CSS transition run in seconds. */
static double
motion_run_elapsed(
	const struct motion_run *run,
	double now)
{
	/* A paused transition reports its held time directly (which may be negative). */
	if (run->has_held)
		return run->held;

	/* A pending transition holds at ahead until the next frame fixes start. */
	if (run->pending)
		return run->ahead;

	/* Succeeded: running elapsed time in seconds. */
	return now - run->start;
}

/* Populates a listed record from an active CSS transition run. */
static void
motion_fill_run_listed(
	const struct motion_record *record,
	int kind,
	const struct motion_run *run,
	double elapsed,
	struct css_motion_listed *item)
{
	memset(item, 0, sizeof(*item));
	item->element = record->element;
	item->pseudo = record->pseudo;
	item->transition = 1;
	item->index = kind;
	item->property = motion_name(kind);
	item->timing = css_timing_text(run->timing);
	item->serial = run->serial;
	item->generation = run->generation;
	item->start = run->start;
	item->held = run->held;
	item->delay = run->delay;
	item->duration = run->duration;
	item->elapsed = elapsed;
	item->paused = run->has_held;
	item->finished = 0;
	item->pending = run->pending;
}

/* Populates a listed record from a CSS animation clock. */
static void
motion_fill_clock_listed(
	const struct motion_record *record,
	int kind,
	const struct motion_clock *clock,
	double now,
	struct css_motion_listed *item)
{
	const struct css_timeline_state *state;
	double elapsed;
	double span;
	double end_time;
	int ended;

	elapsed = motion_clock_current(clock, now);
	span = motion_clock_span(clock);
	ended = clock->has_progress && elapsed - clock->delay >= span - MOTION_SLACK;
	memset(item, 0, sizeof(*item));
	item->element = record->element;
	item->pseudo = record->pseudo;
	item->transition = 0;
	item->index = kind;
	item->name = clock->name;
	item->name_length = clock->name_length;
	item->serial = clock->serial;
	item->start = clock->start;
	item->held = clock->held;
	item->delay = clock->delay;
	item->duration = clock->duration;
	item->elapsed = motion_clock_reported(clock, elapsed);
	item->paused = clock->has_held;
	item->finished = 0;
	if (ended && !clock->has_held)
		item->finished = 1;
	item->pending = clock->pending;
	item->iterations = clock->iterations;
	item->written = clock->written;
	item->resolved = motion_clock_resolved(clock);
	item->range[0] = clock->range[0];
	item->range[1] = clock->range[1];
	item->range_zoom = 1.0;
	state = clock->timeline;
	if (state == NULL)
		return;
	if (state->zoom > 0.0)
		item->range_zoom = state->zoom;

	/* On a progress timeline the times are percent, and its end is the end time, delay included. */
	end_time = motion_clock_end_time(clock);
	item->finished = item->resolved && !clock->has_held && clock->has_progress && motion_clock_finished(clock, elapsed, end_time);
	item->start = motion_timeline_start(clock);
	if (!item->resolved) {
		item->start = NAN;
		item->elapsed = NAN;
	}
	item->timeline = state->number;
	item->boundary = motion_clock_edge(clock);
	item->timeline_kind = state->named;
	item->timeline_axis = state->axis;
	/* scroll(self)'s source is the element, whether or not it scrolls. */
	item->source = state->use.kind == CSS_TIMELINE_SCROLL && state->use.scroller == CSS_TIMELINE_SELF ? record->element : state->source;
	item->source_document = state->document;
	item->subject = state->use.kind == CSS_TIMELINE_VIEW ? record->element : state->subject;
	item->percent = state->sampled && state->active ? state->percent : NAN;
	item->edge_start = state->view && state->sampled && state->active ? state->edge[0] : NAN;
	item->edge_end = state->view && state->sampled && state->active ? state->edge[3] : NAN;
	item->sample = state->sampled && state->active ? state : NULL;
}

/* The timing function's progress of a transition at a time. */
static float
motion_run_eased(
	const struct motion_run *run,
	double now)
{
	double elapsed;
	double progress;

	/* Elapsed time respects a paused or pending transition. */
	elapsed = motion_run_elapsed(run, now);

	/* One with no duration shows its first value through its delay, and its second from then. */
	if (run->duration > 0.0)
		progress = (elapsed - run->delay) / run->duration;
	else
		progress = elapsed - run->delay < 0.0 ? 0.0 : 1.0;
	if (progress < 0.0)
		progress = 0.0;
	if (progress > 1.0)
		progress = 1.0;
	return css_timing_apply(run->timing, (float)progress);
}

/*
 * The value a transition has at a time: the values mixed by the timing function's progress (the lists in buffer; color is the
 * element's).  A discrete one gives one of its values as it is (borrowing the run's lists): the first before the half of that progress.
 */
static void
motion_current(
	int channel,
	const struct motion_run *run,
	double now,
	uint32_t color,
	struct css_calc_holder *holder,
	struct motion_value *out,
	struct motion_buffer *buffer)
{
	float eased;

	eased = motion_run_eased(run, now);
	if (run->discrete) {
		/* display shows the value that is not none between the ends (https://drafts.csswg.org/css-display-4/#display-animation). */
		if (motion_field_kind(channel) == MOTION_FIELD_DISPLAY && (int)run->from.whole == CSS_DISPLAY_NONE)
			*out = eased > 0.0f ? run->to : run->from;
		else if (motion_field_kind(channel) == MOTION_FIELD_DISPLAY && (int)run->to.whole == CSS_DISPLAY_NONE)
			*out = eased < 1.0f ? run->from : run->to;
		/* So does overlay with auto (https://drafts.csswg.org/css-position-4/#overlay). */
		else if (channel == MOTION_OVERLAY && (int)run->from.whole == 0)
			*out = eased > 0.0f ? run->to : run->from;
		else if (channel == MOTION_OVERLAY && (int)run->to.whole == 0)
			*out = eased < 1.0f ? run->from : run->to;
		/* And content-visibility with hidden (2) (https://drafts.csswg.org/css-contain-2/#content-visibility-animation). */
		else if (motion_field_kind(channel) == MOTION_FIELD_CONTENT_VISIBILITY && (int)run->from.whole == 2)
			*out = eased > 0.0f ? run->to : run->from;
		else if (motion_field_kind(channel) == MOTION_FIELD_CONTENT_VISIBILITY && (int)run->to.whole == 2)
			*out = eased < 1.0f ? run->from : run->to;
		else
			*out = eased < 0.5f ? run->from : run->to;
		return;
	}
	motion_mix(channel, &run->from, &run->to, eased, color, holder, out, buffer);
}

/*
 * Puts the element's color in for the items of a value of shadows or filter functions that were currentcolor (a bit of item_current).
 * A value that borrows its items (the one read from a style) is given a copy in the room, which the caller provides; one the table
 * owns takes it in place (no room).  Returns whether a color changed.
 */
static int
motion_current_color(
	struct motion_value *value,
	int channel,
	uint32_t color,
	struct css_shadow *shadow_room,
	struct css_filter *filter_room)
{
	struct css_shadow *shadows;
	struct css_filter *filters;
	int changed;
	int index;

	changed = 0;
	if (value->item_current == 0U || value->item_count <= 0)
		return 0;
	if (motion_field_kind(channel) == MOTION_FIELD_FILTERS) {
		filters = (struct css_filter *)value->items;
		if (filter_room != NULL) {
			memcpy(filter_room, value->items, (size_t)value->item_count * sizeof(*filters));
			filters = filter_room;
			value->items = filters;
		}
		for (index = 0; index < value->item_count; index++) {
			if ((value->item_current & (1U << index)) == 0U)
				continue;
			changed |= filters[index].color != color;
			filters[index].color = color;
		}
		return changed;
	}
	shadows = (struct css_shadow *)value->items;
	if (shadow_room != NULL) {
		memcpy(shadow_room, value->items, (size_t)value->item_count * sizeof(*shadows));
		shadows = shadow_room;
		value->items = shadows;
	}
	for (index = 0; index < value->item_count; index++) {
		if ((value->item_current & (1U << index)) == 0U)
			continue;
		changed |= shadows[index].color != color;
		shadows[index].color = color;
	}
	return changed;
}

/*
 * Brings the transition of one property of an element up to date with the value the cascade gave it: a changed value with a
 * transition starts one (from the value shown now when one runs), a transition that has ended or no longer fits goes, and a
 * running one writes the value it has now into the style.  A property an animation gives a value is left to it.
 */
static int
motion_channel_apply(
	struct css_motions *motions,
	struct motion_channel *channel,
	struct css_calc_holder *holder,
	int kind,
	struct css_intern *intern,
	struct css_style *style,
	const struct motion_item *item,
	int eligible,
	int animated,
	int ticked,
	double now,
	int *started)
{
	struct motion_buffer buffer;
	struct css_shadow base_shadows[CSS_SHADOWS];
	struct css_filter base_filters[CSS_FILTERS];
	struct motion_value base;
	struct motion_value from;
	struct motion_run *fresh;
	struct motion_run *run;
	struct motion_run *active_run;
	int smooth;
	int error;

	buffer.path_data = NULL;
	buffer.tracks = NULL;
	memset(&buffer.room, 0, sizeof(buffer.room));
	buffer.room.zoom = style->zoom_eff;
	motion_get(style, kind, &base);

	/* currentcolor is the element's color now, at either end of a transition and in the last value. */
	if (motion_field_color(kind)) {
		if (base.current)
			base.color = style->color;
		if (channel->last.current)
			channel->last.color = style->color;
		if (channel->run != NULL && channel->run->from.current)
			channel->run->from.color = style->color;
		if (channel->run != NULL && channel->run->to.current)
			channel->run->to.color = style->color;
		if (channel->run != NULL && channel->run->back.current)
			channel->run->back.color = style->color;
	}

	/* The shadows and the filters' drop shadows that were currentcolor have the element's color now too (the color moved first). */
	if (motion_field_resolved(kind)) {
		/* The style shows them too, whether a transition of their own runs or not. */
		if (motion_current_color(&base, kind, style->color, base_shadows, base_filters)) {
			error = motion_put(intern, style, kind, &base);
			if (error != 0)
				return error;
		}
		motion_current_color(&channel->last, kind, style->color, NULL, NULL);
		if (channel->run != NULL) {
			motion_current_color(&channel->run->from, kind, style->color, NULL, NULL);
			motion_current_color(&channel->run->to, kind, style->color, NULL, NULL);
			motion_current_color(&channel->run->back, kind, style->color, NULL, NULL);
		}
	}
	if (animated || channel->animated) {
		/* The animation's value is the style's: it is no change of the cascade's, and no transition runs from or to it. */
		if (channel->run != NULL) {
			motion_run_free(channel->run);
			channel->run = NULL;
			motion_bump_revision(motions);
		}

		/* Records the animation's value as the channel's latest baseline. */
		error = motion_keep(&channel->last, &base, holder);
		if (error != 0)
			return error;
		channel->has_last = 1;
		channel->moved = animated ? 0 : -1;
		channel->animated = animated;
		return 0;
	}

	/*
	 * An inherited property's transition goes to the value without the ones that run (an inherited value's from its parent's
	 * after-change value): while none of its own runs, the element shows what it inherits.
	 */
	motion_target(style, kind, &base);
	if (motion_field_color(kind) && base.current)
		base.color = style->color;
	if (!channel->has_last) {
		/* The first time the element is seen: there is no value to change from. */
		error = motion_keep(&channel->last, &base, holder);
		if (error != 0)
			return error;
		channel->has_last = 1;
		channel->moved = -1;
		return 0;
	}
	channel->moved = !motion_equal(kind, &channel->last, &base);
	run = channel->run;
	if (run != NULL && !eligible) {
		/* The property is no longer one that has a transition: the one that ran is cancelled. */
		motion_run_free(run);
		channel->run = NULL;
		run = NULL;
		motion_bump_revision(motions);
	}
	if (run == NULL || !motion_equal(kind, &run->to, &base)) {
		/* A cancelled run contributes no visual value and no reversing shortening. */
		active_run = run != NULL && !run->cancelled ? run : NULL;

		/*
		 * A new transition starts from what is shown now, or the last value when nothing runs, and only when that value can move
		 * to the new one (what is shown can hold items of the old start that the old end lacks), or the transition allows the
		 * discrete values (it switches at its half then).  When what is shown is the new value already (the one that runs is still
		 * in its delay, say), none starts and the one that runs is cancelled.  One with no duration but a delay starts too: it holds
		 * the value before through its delay.
		 */
		if (active_run != NULL)
			motion_current(kind, active_run, now, style->color, holder, &from, &buffer);
		else
			from = channel->last;
		smooth = motion_interpolable(kind, &from, &base);
		if (eligible && !ticked && item->duration >= 0.0 && item->duration + item->delay > 0.0 && channel->moved &&
		    (smooth || (item->discrete && motion_field_kind(kind) != MOTION_FIELD_LAYER_SIZE &&
		     !(motion_field_kind(kind) == MOTION_FIELD_LAYER_POS && !motion_mask_axis(kind)) &&
		     !(motion_field_kind(kind) == MOTION_FIELD_MASK_REPEAT && (from.keyword < 0 || base.keyword < 0)) &&
		     !(motion_field_kind(kind) == MOTION_FIELD_MASK_IMAGE && (from.keyword < 0 || base.keyword < 0)))) &&
		    (active_run == NULL || !motion_equal(kind, &from, &base))) {
			fresh = calloc(1U, sizeof(*fresh));
			if (fresh == NULL) {
				free(buffer.path_data);
				free(buffer.tracks);
				css_shape_room_free(&buffer.room);
				return ENOMEM;
			}
			error = motion_keep(&fresh->from, &from, holder);
			if (error == 0)
				error = motion_keep(&fresh->to, &base, holder);

			/* The way back of the one that runs takes the part of the time that one had gone of its whole way. */
			fresh->shorten = 1.0;
			if (active_run != NULL && motion_equal(kind, &active_run->back, &base)) {
				fresh->shorten = fabs((double)motion_run_eased(active_run, now) * active_run->shorten + 1.0 - active_run->shorten);
				if (fresh->shorten > 1.0)
					fresh->shorten = 1.0;
				if (error == 0)
					error = motion_keep(&fresh->back, &active_run->to, holder);
			} else if (error == 0) {
				error = motion_keep(&fresh->back, &from, holder);
			}
			if (error != 0) {
				free(buffer.path_data);
				free(buffer.tracks);
				css_shape_room_free(&buffer.room);
				motion_run_free(fresh);
				return error;
			}
			fresh->start = now;
			fresh->held = 0.0;
			fresh->has_held = 0;
			fresh->ahead = 0.0;
			fresh->cancelled = 0;
			fresh->serial = motion_serial_next();
			fresh->generation = motions->transition_generation;
			fresh->pending = 1;
			fresh->duration = item->duration * fresh->shorten;
			fresh->delay = item->delay < 0.0 ? item->delay * fresh->shorten : item->delay;
			fresh->discrete = !smooth;
			fresh->timing = item->timing;
			motion_run_free(run);
			channel->run = fresh;
			motion_bump_revision(motions);
			if (started != NULL)
				*started = 1;
		} else if (active_run != NULL && ticked && (active_run->discrete || motion_interpolable(kind, &active_run->from, &base))) {
			/*
			 * A value that only follows an animation's step (an ancestor's font-size, say) starts no transition: the one that
			 * runs keeps its time and runs on to the new value.
			 */
			error = motion_keep(&active_run->to, &base, holder);
			if (error != 0) {
				free(buffer.path_data);
				free(buffer.tracks);
				css_shape_room_free(&buffer.room);
				return error;
			}
		} else if (run != NULL) {
			motion_run_free(run);
			channel->run = NULL;
			motion_bump_revision(motions);
		}
		free(buffer.path_data);
		free(buffer.tracks);
		buffer.path_data = NULL;
		buffer.tracks = NULL;
		css_shape_room_free(&buffer.room);
	}
	if (channel->moved) {
		error = motion_keep(&channel->last, &base, holder);
		if (error != 0)
			return error;
	}
	run = channel->run;
	if (run == NULL)
		return 0;

	/* Keeps a cancelled run intact while the cascaded end value stays unchanged so script play() or seeking can revive it. */
	if (run->cancelled)
		return 0;
	if (!run->has_held) {
		if (run->pending)
			run->start = now - run->ahead;
		if (now - run->start - run->delay >= run->duration) {
			motion_run_free(run);
			channel->run = NULL;
			motion_bump_revision(motions);
			return 0;
		}
	}
	motion_current(kind, run, now, style->color, holder, &from, &buffer);
	error = motion_put(intern, style, kind, &from);
	free(buffer.path_data);
	free(buffer.tracks);
	css_shape_room_free(&buffer.room);
	return error;
}

/* Whether a number is infinite, or so large that a zoom (up to MOTION_ZOOM_HUGE times another) could make it infinite. */
static int
motion_huge(
	float value)
{
	return isinf(value * MOTION_ZOOM_HUGE);
}

/*
 * Takes a number scaled to another zoom as the one it nears by less than the float's error (MOTION_ZOOM_SLACK, or
 * MOTION_ZOOM_RELATIVE of a large one), which is no change.  When either is infinite (a zoom made it overflow, and what it was
 * is lost), two numbers of a sign that are both huge are taken as the same too.
 */
static void
motion_snap(
	float *value,
	float near)
{
	if (fabsf(*value - near) <= fmaxf(MOTION_ZOOM_SLACK, fabsf(near) * MOTION_ZOOM_RELATIVE) ||
	    ((isinf(*value) || isinf(near)) && motion_huge(*value) && motion_huge(near) && (*value > 0.0f) == (near > 0.0f)))
		*value = near;
}

/*
 * Scales the pixels of a kept calculation (each argument's, and those of the calculations it nests) and gives the entry of the
 * scaled one: its percentages, factors and operation stay, and a mix's share is in the length, so it stays too.  Each argument's
 * pixels that near those of the same argument of another entry of the same operation and count (near, 0 for none) are taken as
 * them, so that a calculation only scaled is the entry the cascade gives under the new zoom.  Gives 0 when an entry cannot be
 * read or kept.
 */
static uint32_t
motion_scale_kept(
	uint32_t entry,
	float ratio,
	uint32_t near,
	struct css_calc_holder *holder)
{
	struct css_calc_kept calc;
	struct css_calc_kept other;
	int same;
	int index;

	if (!css_calc_kept_get(entry, &calc))
		return 0;
	same = near != 0 && css_calc_kept_get(near, &other) && other.operation == calc.operation && other.count == calc.count;
	for (index = 0; index < calc.count; index++) {
		calc.px[index] *= ratio;
		if (same)
			motion_snap(&calc.px[index], other.px[index]);
		if (calc.nested[index] == 0)
			continue;
		calc.nested[index] = motion_scale_kept(calc.nested[index], ratio, same ? other.nested[index] : 0, holder);
		if (calc.nested[index] == 0)
			return 0;
	}
	return css_calc_keep(&calc, holder);
}

/*
 * Scales the pixels of a length (a percentage's added pixels too, and those of a kept calculation or mix), and snaps them to a
 * length of the same unit (NULL for none).  A kept calculation that cannot be scaled (the table is full) is left as it was.
 */
static void
motion_scale_length(
	struct css_length *length,
	float ratio,
	const struct css_length *near,
	struct css_calc_holder *holder)
{
	uint32_t entry;

	if (length->unit == CSS_UNIT_CALC || length->unit == CSS_UNIT_CALC_MIX) {
		entry = motion_scale_kept((uint32_t)length->value, ratio,
		    near != NULL && near->unit == length->unit ? (uint32_t)near->value : 0U, holder);
		if (entry == 0)
			return;
		/* The entry's number is exact in a float: it is below 2^24. */
		length->value = (float)entry;
		if (length->unit == CSS_UNIT_CALC)
			length->offset = css_calc_kept_at(entry, 0.0f);
	} else if (length->unit == CSS_UNIT_PX) {
		length->value *= ratio;
		if (near != NULL && near->unit == CSS_UNIT_PX)
			motion_snap(&length->value, near->value);
	} else if (length->unit == CSS_UNIT_PERCENT) {
		length->offset *= ratio;
		if (near != NULL && near->unit == CSS_UNIT_PERCENT)
			motion_snap(&length->offset, near->offset);
	}
}

/*
 * Scales the pixels of the items of a value of shadows or filter functions that the table owns (in place): the offsets, blur and
 * spread of the shadows, the blur of a filter and a drop shadow's offsets and blur.  Each that nears the same number of an item of
 * the same place of another value (near, NULL for none) with the same count is taken as it.
 */
static void
motion_scale_items(
	int channel,
	struct motion_value *value,
	float ratio,
	const struct motion_value *near)
{
	struct css_shadow *shadows;
	struct css_filter *filters;
	const struct css_shadow *near_shadows;
	const struct css_filter *near_filters;
	int same;
	int index;

	same = near != NULL && near->item_count == value->item_count;
	if (motion_field_kind(channel) == MOTION_FIELD_FILTERS) {
		filters = (struct css_filter *)value->items;
		near_filters = near != NULL ? near->items : NULL;
		for (index = 0; index < value->item_count; index++) {
			if (filters[index].kind == CSS_FILTER_BLUR) {
				filters[index].amount *= ratio;
				if (same && near_filters[index].kind == CSS_FILTER_BLUR)
					motion_snap(&filters[index].amount, near_filters[index].amount);
			} else if (filters[index].kind == CSS_FILTER_DROP_SHADOW) {
				filters[index].dx *= ratio;
				filters[index].dy *= ratio;
				filters[index].blur *= ratio;
				if (same && near_filters[index].kind == CSS_FILTER_DROP_SHADOW) {
					motion_snap(&filters[index].dx, near_filters[index].dx);
					motion_snap(&filters[index].dy, near_filters[index].dy);
					motion_snap(&filters[index].blur, near_filters[index].blur);
				}
			}
		}
		return;
	}
	shadows = (struct css_shadow *)value->items;
	near_shadows = near != NULL ? near->items : NULL;
	for (index = 0; index < value->item_count; index++) {
		shadows[index].x *= ratio;
		shadows[index].y *= ratio;
		shadows[index].blur *= ratio;
		shadows[index].spread *= ratio;
		if (!same)
			continue;
		motion_snap(&shadows[index].x, near_shadows[index].x);
		motion_snap(&shadows[index].y, near_shadows[index].y);
		motion_snap(&shadows[index].blur, near_shadows[index].blur);
		motion_snap(&shadows[index].spread, near_shadows[index].spread);
	}
}

/*
 * Scales the pixels of a value the table owns (the functions are copied, and scaled in the copy): the lengths, the translations
 * of the functions and of a matrix, and the distance of a perspective.  Each scaled number that nears the same number of another
 * value (near, NULL for none) is taken as it, so that a value only scaled is equal to the one the cascade gives under the new
 * zoom.  ENOMEM leaves the value as it was.
 */
static int
motion_scale(
	int channel,
	struct motion_value *value,
	float ratio,
	const struct motion_value *near,
	struct css_calc_holder *holder)
{
	struct css_length *positions;
	const struct css_length *near_positions;
	const struct css_transform_op *other;
	const struct css_track *near_track;
	struct css_transform_op *ops;
	struct css_track *tracks;
	int index;

	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		if (value->count <= 0)
			return 0;
		ops = malloc((size_t)value->count * sizeof(*ops));
		if (ops == NULL)
			return ENOMEM;
		memcpy(ops, value->ops, (size_t)value->count * sizeof(*ops));
		for (index = 0; index < value->count; index++) {
			other = near != NULL && near->count == value->count && near->ops[index].kind == ops[index].kind ? &near->ops[index] : NULL;
			switch (ops[index].kind) {
			case CSS_TRANSFORM_TRANSLATE:
				motion_scale_length(&ops[index].length[0], ratio, other != NULL ? &other->length[0] : NULL, holder);
				motion_scale_length(&ops[index].length[1], ratio, other != NULL ? &other->length[1] : NULL, holder);
				ops[index].number[0] *= ratio;
				if (other != NULL)
					motion_snap(&ops[index].number[0], other->number[0]);
				break;
			case CSS_TRANSFORM_MATRIX:
				ops[index].number[4] *= ratio;
				ops[index].number[5] *= ratio;
				ops[index].depth[8] *= ratio;
				ops[index].depth[1] /= ratio;
				ops[index].depth[3] /= ratio;
				ops[index].depth[7] /= ratio;
				if (other != NULL) {
					motion_snap(&ops[index].number[4], other->number[4]);
					motion_snap(&ops[index].number[5], other->number[5]);
				}
				break;
			case CSS_TRANSFORM_PERSPECTIVE:
				ops[index].number[0] *= ratio;
				if (other != NULL)
					motion_snap(&ops[index].number[0], other->number[0]);
				break;
			default:
				break;
			}
		}
		free((void *)value->ops);
		value->ops = ops;
		break;
	case CSS_MOTION_TRANSLATE:
		motion_scale_length(&value->translate[0], ratio, near != NULL ? &near->translate[0] : NULL, holder);
		motion_scale_length(&value->translate[1], ratio, near != NULL ? &near->translate[1] : NULL, holder);
		value->translate_z *= ratio;
		if (near != NULL)
			motion_snap(&value->translate_z, near->translate_z);
		break;
	case MOTION_GRID_COLUMNS:
	case MOTION_GRID_ROWS:
		if (value->track_count <= 0)
			return 0;
		tracks = malloc((size_t)value->track_count * sizeof(*tracks));
		if (tracks == NULL)
			return ENOMEM;
		memcpy(tracks, value->tracks, (size_t)value->track_count * sizeof(*tracks));
		for (index = 0; index < value->track_count; index++) {
			near_track = near != NULL && near->track_count == value->track_count ? &near->tracks[index] : NULL;
			motion_scale_length(&tracks[index].size, ratio, near_track != NULL ? &near_track->size : NULL, holder);
			motion_scale_length(&tracks[index].minimum, ratio, near_track != NULL ? &near_track->minimum : NULL, holder);
			motion_scale_length(&tracks[index].computed_maximum, ratio, near_track != NULL ? &near_track->computed_maximum : NULL, holder);
		}
		free((void *)value->tracks);
		value->tracks = tracks;
		break;
	case CSS_MOTION_SCALE:
	case MOTION_OPACITY:
	case MOTION_FLEX_GROW:
	case MOTION_FLEX_SHRINK:
	case MOTION_ORDER:
		break;
	default:
		if (motion_field_list(channel)) {
			motion_scale_items(channel, value, ratio, near);
			break;
		}
		if (motion_field_edges(channel) > 0) {
			for (index = 0; !value->keyword && index < motion_field_edges(channel); index++)
				motion_scale_length(&value->edges[index], ratio, near != NULL && !near->keyword ? &near->edges[index] : NULL, holder);
			if (motion_field_kind(channel) == MOTION_FIELD_ORIGIN) {
				value->number *= ratio;
				if (near != NULL)
					motion_snap(&value->number, near->number);
			}
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_SHAPE) {
			motion_scale_shape(value, ratio, near, holder);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_OFFSET_PATH) {
			/* Scales ray() at px and a shape on zoom change; path() data is scaled by layout, not here. */
			if (value->keyword == CSS_OFFSET_SHAPE)
				motion_scale_shape(value, ratio, near, holder);
			if (value->keyword == CSS_OFFSET_RAY && value->whole != 0.0) {
				for (index = 0; index < 2; index++) {
					motion_scale_length(&value->edges[index], ratio,
							    near != NULL && near->keyword == CSS_OFFSET_RAY && near->whole != 0.0 ? &near->edges[index] : NULL,
							    holder);
					value->offset_path.at[index] = value->edges[index];
				}
			}
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_CONTAIN_SIZE) {
			motion_scale_length(&value->length, ratio, near != NULL ? &near->length : NULL, holder);
			break;
		}
		if (motion_mask_axis(channel)) {
			positions = (struct css_length *)value->items;
			near_positions = near != NULL && near->item_count == value->item_count ? near->items : NULL;
			for (index = 0; index < value->item_count; index++)
				motion_scale_length(&positions[index], ratio, near_positions != NULL ? &near_positions[index] : NULL, holder);
			break;
		}
		if (motion_field_kind(channel) == MOTION_FIELD_LAYER_POS || motion_field_kind(channel) == MOTION_FIELD_KIND_LENGTH) {
			if (!value->keyword)
				motion_scale_length(&value->length, ratio, near != NULL && !near->keyword ? &near->length : NULL, holder);
			break;
		}
		if (channel >= MOTION_FIELD_FIRST) {
			if (motion_field_pixels(channel)) {
				value->number *= ratio;
				if (near != NULL)
					motion_snap(&value->number, near->number);
			}
			break;
		}
		motion_scale_length(&value->length, ratio, near != NULL ? &near->length : NULL, holder);
		break;
	}
	return 0;
}

/*
 * Makes the channels of an element's record that no animation gives a value forget the values the cascade gave and end their
 * transitions: the next computation takes its values as the first, and starts no transition from them.
 */
static void
motion_forget(
	struct motion_record *record)
{
	struct motion_channel *channel;
	int kind;

	memset(&record->settled, 0, sizeof(record->settled));
	for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
		channel = &record->channel[kind];
		if (channel->animated)
			continue;
		motion_run_free(channel->run);
		channel->run = NULL;
		channel->has_last = 0;
	}
}

/*
 * The zoom changed since an element's record took its values (the document's or the element's: a device pixel for a CSS pixel is another): the values
 * the cascade gave last and the ones of a transition that runs are scaled, so that they are the same CSS pixels.  A value only
 * scaled is then the one the cascade gives now, and starts no transition; one the same computation changed (a media query of the
 * resolution) differs from it, and moves as any change does (css_motions_apply goes on).  When there is no memory, the channels
 * forget their values and their transitions end: the next computation takes the values as the first, and nothing is scaled twice.
 */
static void
motion_rezoom(
	struct motion_record *record,
	const struct css_style *style,
	float ratio,
	struct css_calc_holder *holder)
{
	struct motion_channel *channel;
	struct motion_value base;
	int kind;
	int error;

	error = 0;
	for (kind = 0; kind < MOTION_CHANNELS_ALL && error == 0; kind++) {
		channel = &record->channel[kind];
		if (!channel->has_last || channel->animated)
			continue;
		motion_get(style, kind, &base);
		motion_target(style, kind, &base);
		error = motion_scale(kind, &channel->last, ratio, &base, holder);
		if (error == 0 && channel->run != NULL)
			error = motion_scale(kind, &channel->run->from, ratio, NULL, holder);
		if (error == 0 && channel->run != NULL)
			error = motion_scale(kind, &channel->run->to, ratio, &base, holder);
		if (error == 0 && channel->run != NULL)
			error = motion_scale(kind, &channel->run->back, ratio, &base, holder);
	}
	if (error == 0)
		return;
	motion_forget(record);
}

/* Counts live non-animated runs on a record that are about to be dropped so the event side emits transitioncancel. */
static void
motion_count_cancels(
	struct css_motions *motions,
	const struct motion_record *record)
{
	const struct motion_channel *channel;
	const struct motion_run *run;
	double now;
	int kind;

	/* Without channels there are no running transitions to count. */
	if (record == NULL || record->channel == NULL)
		return;

	/* Inspects every active transition channel against the current motion clock. */
	now = motion_now(motions);
	for (kind = motion_mask_next(&record->runs, 0);
	     kind < MOTION_CHANNELS_ALL;
	     kind = motion_mask_next(&record->runs, kind + 1)) {
		channel = &record->channel[kind];
		run = channel->run;
		if (!channel->animated && run != NULL && !run->cancelled &&
		    (run->has_held || run->pending || now - run->start - run->delay < run->duration)) {
			/* The page watches cancels to synchronize events even on gated layouts. */
			motions->cancels++;
		}
	}
}

/*
 * Gives a record that has no channels the ones the computation under way needs, with the values of the style the element had before
 * (NULL: none), or notes which values changed when it needs none.  A style of display: none is no style to take.  The record's first
 * computation takes the style only when it is of the same zoom (its lengths are the same device pixels); a later one takes it as it
 * is, as it holds the values the cascade gave last (the channels went only after a computation that showed those).  The channels are
 * needed when a transition may start (a value with a transition changed, not only by an animation's step), when the zoom changed
 * (the values are scaled first) and while an animation gives a value.
 */
static int
motion_channels_take(
	struct css_calc_holder *holder,
	struct motion_record *record,
	const struct css_style *before,
	const struct css_style *style,
	const struct motion_item *items,
	int ticked)
{
	struct motion_value was;
	struct motion_value value;
	struct css_motion_mask moved;
	struct css_motion_mask eligible;
	int usable;
	int need;
	int kind;
	int error;

	usable = before != NULL && before->display != CSS_DISPLAY_NONE;
	if (usable && !record->looked)
		usable = before->zoom_base == style->zoom_base;
	memset(&moved, 0, sizeof(moved));
	memset(&eligible, 0, sizeof(eligible));
	for (kind = 0; usable && kind < MOTION_CHANNELS_ALL; kind++) {
		motion_get(before, kind, &was);
		motion_get(style, kind, &value);
		motion_target(before, kind, &was);
		motion_target(style, kind, &value);
		if (!motion_equal(kind, &was, &value))
			css_motion_mask_add(&moved, kind);
		if (items[kind].found && items[kind].duration + items[kind].delay > 0.0)
			css_motion_mask_add(&eligible, kind);
	}
	record->moved = moved;
	record->moved_known = usable;
	need = record->anim_seen && motion_mask_meets(&record->anim_mask, &record->anim_mask);
	/* A style of display: none needs them too when its display may be held by a transition that allows the discrete values. */
	if (usable && (style->display != CSS_DISPLAY_NONE || (motion_mask_has(&moved, MOTION_DISPLAY) && items[MOTION_DISPLAY].discrete)) &&
	    (before->zoom_eff != style->zoom_eff || (!ticked && motion_mask_meets(&moved, &eligible))))
		need = 1;
	if (!need)
		return 0;
	record->channel = calloc(MOTION_CHANNELS_ALL, sizeof(*record->channel));
	if (record->channel == NULL)
		return ENOMEM;
	if (!usable)
		return 0;
	for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
		motion_get(before, kind, &was);
		motion_target(before, kind, &was);
		error = motion_keep(&record->channel[kind].last, &was, holder);
		if (error != 0)
			return error;
		record->channel[kind].has_last = 1;
	}
	record->zoom = before->zoom_eff;
	return 0;
}

/*
 * Reports whether a transition of an element began since the last frame.
 *
 * A pending run has not been committed to a frame's start time yet.
 */
int
css_motions_begun(
	struct css_motions *motions,
	const struct dom_element *element)
{
	struct motion_record *record;
	struct motion_run *run;
	int kind;

	/* No transition can be pending without a table. */
	if (motions == NULL)
		return 0;

	/* Looks up the element's motion record. */
	record = motion_find_pseudo(motions, (struct dom_element *)element, CSS_PSEUDO_ELEMENT_NONE);
	if (record == NULL || record->channel == NULL)
		return 0;

	/* Checks active transition channels for a run waiting for its first frame. */
	for (kind = motion_mask_next(&record->runs, 0);
	     kind < MOTION_CHANNELS_ALL;
	     kind = motion_mask_next(&record->runs, kind + 1)) {
		run = record->channel[kind].run;
		if (run != NULL && run->pending)
			return 1;
	}

	/* Succeeded: no transition of the element is waiting for its first frame. */
	return 0;
}

/*
 * Ends the transitions of an element that is not shown, and forgets the values a change would start from.
 *
 * Live runs dropped here increment the cancellation counter so the event side emits transitioncancel.
 */
void
css_motions_unshown(
	struct css_motions *motions,
	struct dom_element *element)
{
	struct motion_record *record;
	int has_animated;
	int kind;

	/* Nothing to forget without a table. */
	if (motions == NULL)
		return;

	/* Looks up the element's motion record. */
	record = motion_find_pseudo(motions, element, CSS_PSEUDO_ELEMENT_NONE);
	if (record != NULL && record->custom_count > 0) {
		motion_customs_free(record);
		motion_bump_revision(motions);
	}
	if (record == NULL || record->channel == NULL)
		return;

	/* Counts live transitions being cancelled before forgetting the channels. */
	motion_count_cancels(motions, record);

	/* Drops non-animated transitions and remembered cascade values. */
	motion_forget(record);

	/* Checks whether any channel still holds an animation value. */
	has_animated = 0;
	for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
		if (record->channel[kind].animated) {
			has_animated = 1;
			break;
		}
	}

	/* Releases an empty channel table so a following starting-style pass can seed fresh values. */
	if (!has_animated)
		motion_channels_free(record);

	/* Advances the motion revision so cached animation views see the dropped runs. */
	motion_bump_revision(motions);
}

/*
 * Starts, runs and ends the transitions of an element's style, which the cascade just computed.  An element is looked at once it
 * has a transition (a duration or a delay that makes a positive time) for one of the properties or an animation that gives values;
 * it is forgotten when it has none and nothing runs.  The style the element had before (NULL: none) gives the values a change
 * starts from while the record keeps no channels.  A style of display: none is no style to change from: its values are forgotten,
 * and what ran ends, so that the change that shows the element again starts no transition.
 */
int
css_motions_apply(
	struct css_motions *motions,
	struct css_intern *intern,
	struct dom_element *element,
	int pseudo,
	const struct css_style *before,
	struct css_style *style,
	int ticked,
	int starting,
	int *started)
{
	struct motion_record *record;
	struct motion_item items[MOTION_CHANNELS_ALL];
	const struct motion_run *run;
	double now;
	int eligible;
	int animated;
	int live;
	int any;
	int idle;
	int kind;
	int error;

	UNUSED_PARAMETER(starting);

	if (started != NULL)
		*started = 0;

	record = motion_find_pseudo(motions, element, pseudo);
	if (record == NULL && style->transition_duration == NULL && style->transition_delay == NULL)
		return 0;
	now = motion_now(motions);
	motion_items(motions, style, items);
	any = 0;
	for (kind = 0; kind < MOTION_CHANNELS_ALL && !any; kind++)
		any = items[kind].found && items[kind].duration + items[kind].delay > 0.0;
	if (record == NULL) {
		if (!any)
			return 0;
		record = motion_add(motions, element, pseudo);
		if (record == NULL)
			return ENOMEM;
	}

	/* The channels of a record whose last computation showed the cascade's values go: the style kept since has those values. */
	if (record->idle && before != NULL)
		motion_channels_free(record);
	record->idle = 0;
	if (record->channel == NULL && pseudo != CSS_PSEUDO_ELEMENT_NONE && any) {
		/*
		 * A pseudo-element keeps no style of its own to change from: its channels stay, holding the values of its last
		 * computation (the first one only takes them).
		 */
		record->channel = calloc(MOTION_CHANNELS_ALL, sizeof(*record->channel));
		if (record->channel == NULL)
			return ENOMEM;
	} else if (record->channel == NULL) {
		error = motion_channels_take(&motions->calc_holder, record, before, style, items, ticked);
		if (error != 0)
			return error;
	}

	/*
	 * display comes first: while its transition runs to none, the style shows the value before, and is no style of display: none
	 * for the checks below (the other transitions run on until it ends).  One that goes before its end is counted as the others are:
	 * going back to the value it holds changes no box, and the count is what tells the page to cancel its events.
	 */
	if (record->channel != NULL) {
		motion_given(record, style);
		eligible = items[MOTION_DISPLAY].found && items[MOTION_DISPLAY].duration + items[MOTION_DISPLAY].delay > 0.0;
		animated = record->anim_seen && motion_mask_has(&record->anim_mask, MOTION_DISPLAY);
		run = record->channel[MOTION_DISPLAY].run;
		live = run != NULL && !run->cancelled && (run->has_held || run->pending || now - run->start - run->delay < run->duration);
		error = motion_channel_apply(motions, &record->channel[MOTION_DISPLAY], &motions->calc_holder, MOTION_DISPLAY, intern, style, &items[MOTION_DISPLAY], eligible, animated, ticked, now, started);
		motion_note(record, MOTION_DISPLAY, error);
		if (error != 0)
			return error;
		if (live && (record->channel[MOTION_DISPLAY].run == NULL || record->channel[MOTION_DISPLAY].run->cancelled))
			motions->cancels++;
	}

	/*
	 * Nothing runs in a style of display: none, nor from one (one computed while the element was not displayed that the table did
	 * not see too); the values it seeds are forgotten below.
	 */
	if (record->channel != NULL && (style->display == CSS_DISPLAY_NONE || (before != NULL && before->display == CSS_DISPLAY_NONE))) {
		motion_forget(record);
		motion_bump_revision(motions);
		if (started != NULL)
			*started = 0;
	}

	/* A new zoom (the document's or the element's) scales the values first: one only scaled is no change of it, one changed with it is. */
	if (record->channel != NULL && record->zoom > 0.0f && style->zoom_eff > 0.0f && record->zoom != style->zoom_eff)
		motion_rezoom(record, style, style->zoom_eff / record->zoom, &motions->calc_holder);
	idle = record->channel != NULL;
	for (kind = 0; record->channel != NULL && kind < MOTION_CHANNELS_ALL; kind++) {
		if (kind == MOTION_DISPLAY) {
			/* Applied above. */
			if (record->channel[kind].run != NULL || record->channel[kind].animated)
				idle = 0;
			continue;
		}
		animated = record->anim_seen && motion_mask_has(&record->anim_mask, kind);

		/* The same value again: the channel stays as it is (most of them do in each frame of the few that run). */
		if (!animated && motion_mask_has(&record->settled, kind))
			continue;
		eligible = items[kind].found && items[kind].duration + items[kind].delay > 0.0;
		run = record->channel[kind].run;
		live = run != NULL && !run->cancelled && (run->has_held || run->pending || now - run->start - run->delay < run->duration);
		error = motion_channel_apply(motions, &record->channel[kind], &motions->calc_holder, kind, intern, style, &items[kind], eligible, animated, ticked, now, started);
		motion_note(record, kind, error);
		if (error != 0)
			return error;
		if (live && (record->channel[kind].run == NULL || record->channel[kind].run->cancelled))
			motions->cancels++;
		if (record->channel[kind].run != NULL || record->channel[kind].animated)
			idle = 0;
	}
	record->zoom = style->zoom_eff;
	if (record->channel != NULL && style->display == CSS_DISPLAY_NONE) {
		motion_forget(record);
		motion_bump_revision(motions);
		idle = 1;
		for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
			if (record->channel[kind].animated)
				idle = 0;
		}
	}
	record->looked = 1;
	record->idle = idle;

	/* An animation the style no longer asks for is forgotten (a new one with the same name begins again). */
	if (!record->anim_seen && record->anim_count > 0) {
		for (kind = 0; kind < record->anim_count; kind++)
			motion_clock_release(motions, &record->anim[kind]);
		memset(record->anim, 0, sizeof(record->anim));
		record->anim_count = 0;
		memset(&record->anim_mask, 0, sizeof(record->anim_mask));
		record->anim_unfollowed = 0;
		motion_bump_revision(motions);
	}

	/*
	 * Those a script gave stay until it ends them: their time runs on while the element is not displayed, but they ask for no
	 * frames until a style shows them again.
	 */
	if (!record->anim_seen) {
		for (kind = 0; kind < record->scripted_count; kind++)
			record->scripted[kind].clock.live = 0;
	}

	/* A record with nothing left goes. */
	if (!any && !record->anim_seen) {
		if ((record->channel == NULL || idle) && record->custom_count == 0 && record->scripted_count == 0 && !motion_script_live(record, now))
			motion_remove_slot(motions, motion_find_slot(motions, element, pseudo));
	} else {
		record->anim_seen = 0;
	}
	return 0;
}

/*
 * Notes the computed values an element's registered custom properties have now and before (values, those a transition of its style
 * names) and starts, reverses, retargets or ends their transitions as that asks: a value that changed starts one from the value
 * shown before, but in a step of the animations (ticked) a running one only goes on to the new value.  The value is kept for the
 * next change; a property not among values, and every one of an element that is not displayed, is forgotten.  Gives in shown, at
 * most size, the ends and the share of each that runs, and in started whether one began.  Returns 0 or ENOMEM.
 */
int
css_motions_customs(
	struct css_motions *motions,
	struct dom_element *element,
	const struct css_style *style,
	const struct css_motion_custom *values,
	int count,
	int ticked,
	struct css_motion_custom_shown *shown,
	int size,
	int *shown_count,
	int *started)
{
	struct motion_record *record;
	struct motion_custom *custom;
	const struct css_motion_custom *value;
	const struct css_token *from;
	struct motion_item item;
	size_t from_count;
	double now;
	int eligible;
	int changed;
	int running;
	int over;
	int index;
	int at;
	int made;
	int same;
	int fits;

	*shown_count = 0;
	*started = 0;
	record = motion_find_pseudo(motions, element, CSS_PSEUDO_ELEMENT_NONE);
	now = motion_now(motions);

	/* The entries of properties that are no longer registered or named, mix no longer, or are of an element that is not shown. */
	for (index = record != NULL ? record->custom_count - 1 : -1; index >= 0; index--) {
		custom = &record->customs[index];
		value = NULL;
		for (at = 0; at < count && value == NULL; at++) {
			same = vm_string_equal(values[at].name, custom->name);
			if (same && values[at].syntax == custom->syntax && style->display != CSS_DISPLAY_NONE)
				value = &values[at];
		}
		if (value == NULL)
			motion_custom_drop(motions, record, index);
	}

	/* Each property's value against the one it goes to (the running transition's end, or the value before). */
	for (at = 0; at < count && style->display != CSS_DISPLAY_NONE; at++) {
		value = &values[at];
		index = record != NULL ? motion_custom_find(record, value->name) : -1;
		custom = index >= 0 ? &record->customs[index] : NULL;

		/* Nothing is kept of a property that asks for no transition, or of a value too long to keep. */
		item = motion_custom_item(style, value->name);
		eligible = item.found && item.duration >= 0.0 && item.duration + item.delay > 0.0;
		fits = motion_tokens_fit(value->tokens, value->count);
		if (!eligible || !fits) {
			if (custom != NULL)
				motion_custom_drop(motions, record, index);
			continue;
		}
		running = custom != NULL && custom->run != NULL;
		from = value->before;
		from_count = value->before_count;
		over = 0;
		if (running) {
			if (custom->run->pending)
				custom->run->start = now - custom->run->ahead;
			over = motion_custom_over(custom->run, now);
			changed = !motion_tokens_same(custom->to.items, custom->to.count, value->tokens, value->count);
			if (over) {
				from = custom->to.items;
				from_count = custom->to.count;
			}
		} else {
			changed = from != NULL && !motion_tokens_same(from, from_count, value->tokens, value->count);
		}

		/* One that runs on to the same value stays as it is. */
		if (running && !over && !changed)
			continue;

		/* A step of the animations starts none: a running one goes on to the new value. */
		if (running && changed && ticked && value->mixable && motion_tokens_keep(&custom->to, value->tokens, value->count))
			continue;

		/*
		 * No transition begins: none changed, there is no value to start from (or one too long to keep), the two do not mix,
		 * or the value is the one shown already (a change back before the transition moved).
		 */
		same = !changed || motion_tokens_same(from, from_count, value->tokens, value->count);
		fits = !same && from != NULL && motion_tokens_fit(from, from_count);
		if (same || !fits || ticked || !value->mixable) {
			made = motion_custom_rest(motions, &record, element, index, value);
			if (!made)
				return ENOMEM;
			continue;
		}
		if (record == NULL) {
			record = motion_add(motions, element, CSS_PSEUDO_ELEMENT_NONE);
			if (record == NULL)
				return ENOMEM;
		}
		made = motion_custom_start(motions, record, index, value, &item, from, from_count, now);
		if (!made)
			return ENOMEM;
		*started = 1;
	}

	/* What runs now: its ends and share. */
	for (index = 0; record != NULL && index < record->custom_count && *shown_count < size; index++) {
		custom = &record->customs[index];
		if (custom->run == NULL)
			continue;
		if (custom->run->pending)
			custom->run->start = now - custom->run->ahead;
		shown[*shown_count].name = custom->name;
		shown[*shown_count].from = custom->from.items;
		shown[*shown_count].from_count = custom->from.count;
		shown[*shown_count].to = custom->to.items;
		shown[*shown_count].to_count = custom->to.count;
		shown[*shown_count].share = motion_run_eased(custom->run, now);
		(*shown_count)++;
	}

	/* A record with nothing left goes. */
	if (record != NULL && record->custom_count == 0 && record->channel == NULL && record->anim_count == 0 && !record->anim_seen &&
	    record->scripted_count == 0 && !motion_script_live(record, now))
		motion_remove_slot(motions, motion_find_slot(motions, element, CSS_PSEUDO_ELEMENT_NONE));

	/* Succeeded. */
	return 0;
}

/*
 * The value kept of an element's custom property for a change to start from (count tokens); NULL when none is kept, or while its
 * transition runs (the change then starts from the value shown).
 */
const struct css_token *
css_motions_custom_kept(
	struct css_motions *motions,
	const struct dom_element *element,
	const struct vm_string *name,
	size_t *count)
{
	const struct motion_record *record;
	const struct motion_custom *custom;
	int index;
	int over;

	record = motion_find(motions, element);
	if (record == NULL)
		return NULL;
	index = motion_custom_find(record, name);
	if (index < 0)
		return NULL;
	custom = &record->customs[index];
	over = custom->run == NULL || motion_custom_over(custom->run, motion_now(motions));
	if (!over)
		return NULL;

	/* Succeeded: the value kept. */
	*count = custom->to.count;
	return custom->to.items;
}

/* Whether a transition of a style names a custom property and gives it time to move. */
int
css_motions_custom_named(
	const struct css_style *style,
	const struct vm_string *name)
{
	struct motion_item item;

	item = motion_custom_item(style, name);

	/* A duration or a delay that makes a positive time. */
	return item.found && item.duration >= 0.0 && item.duration + item.delay > 0.0;
}

/* Tells whether a record keeps anything of an element's registered custom properties; reads only. */
int
css_motions_has_customs(
	const struct css_motions *motions,
	const struct dom_element *element)
{
	const struct motion_record *record;

	record = motion_find(motions, element);

	/* Whether one is kept or runs. */
	return record != NULL && record->custom_count > 0;
}

/*
 * Whether the element of a record with animations a script gave it went to another document (their ends are told to that one's page,
 * so this table would keep them, and the element, for ever).
 */
static int
motion_moved(
	const struct motion_record *record)
{
	return record->scripted_count != 0 && record->element->node.document != record->document;
}

/*
 * Frees the record in a slot whose element went to another document; the element's mark of script animations is left as it is (the
 * page of that document may have given it its own).
 */
static void
motion_forget_moved(
	struct css_motions *motions,
	size_t slot)
{
	struct motion_record *record;
	int index;

	record = motions->slots[slot];
	for (index = 0; index < record->scripted_count; index++)
		css_sheet_destroy(record->scripted[index].sheet);
	record->scripted_count = 0;
	motion_remove_slot(motions, slot);
}

/*
 * Forgets what the record in a slot keeps of an element that left the document: all of it, but the animations a script gave it, which
 * go on (the script holds the element while they are in force, and ends them itself); their element shows them when it comes back.
 * An element that went to another document is forgotten with them.
 */
static void
motion_drop_slot(
	struct css_motions *motions,
	size_t slot)
{
	struct motion_record *record;
	int index;

	record = motions->slots[slot];
	if (motion_moved(record)) {
		motion_forget_moved(motions, slot);
		return;
	}
	if (record->scripted_count == 0) {
		motion_remove_slot(motions, slot);
		return;
	}
	motion_channels_free(record);
	motion_customs_free(record);
	for (index = 0; index < record->anim_count; index++)
		motion_clock_release(motions, &record->anim[index]);
	memset(record->anim, 0, sizeof(record->anim));
	record->anim_count = 0;
	memset(&record->anim_mask, 0, sizeof(record->anim_mask));
	record->anim_unfollowed = 0;
	record->anim_seen = 0;
	for (index = 0; index < CSS_MOTION_SCRIPTS; index++)
		free(record->script[index].from);
	memset(record->script, 0, sizeof(record->script));
}

/*
 * Forgets the records of the elements of a subtree (the node and what is below it, in the flat tree too), and those of elements that
 * went to another document.
 */
void
css_motions_drop_tree(
	struct css_motions *motions,
	const struct dom_node *node)
{
	struct motion_record **found;
	size_t index;
	size_t count;

	if (motions->count == 0U)
		return;
	if (motions->timelines != 0U)
		motion_timelines_drop_tree(motions, node);
	found = malloc(motions->count * sizeof(*found));
	if (found == NULL)
		return;
	count = 0;
	for (index = 0; index < motions->capacity; index++) {
		if (motions->slots[index] == NULL)
			continue;
		if (motion_moved(motions->slots[index]) || dom_is_host_including_inclusive_ancestor(node, &motions->slots[index]->element->node))
			found[count++] = motions->slots[index];
	}
	for (index = 0; index < count; index++)
		motion_drop_slot(motions, motion_find_slot(motions, found[index]->element, found[index]->pseudo));
	if (count > 0U)
		motion_bump_revision(motions);
	free(found);
}

/* Forgets the scrollers of a removed subtree, which the next layout's sample finds again. */
static void
motion_timelines_drop_tree(
	struct css_motions *motions,
	const struct dom_node *node)
{
	struct css_timeline_state *state;
	struct motion_record *record;
	size_t index;
	int kind;

	/* Each clock's scroller, when it is below the node or went to another document. */
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			state = record->anim[kind].timeline;
			if (state == NULL)
				continue;
			if (state->source != NULL &&
			    (state->source->node.document != record->element->node.document ||
			     dom_is_host_including_inclusive_ancestor(node, &state->source->node))) {
				/* The sample is kept until then, so that the next layout sees what changed. */
				state->source = NULL;
				state->laid_serial = 0;
			}
			if (state->subject != NULL &&
			    (state->subject->node.document != record->element->node.document ||
			     dom_is_host_including_inclusive_ancestor(node, &state->subject->node))) {
				state->subject = NULL;
				state->laid_serial = 0;
			}
		}
	}
}

/*
 * Tells whether a channel is of a property a pseudo-element's box can take without a layout, as css_style_paint_only lets an
 * element's: a transform's, or one that is only painted.
 */
static int
motion_painted(
	int channel)
{
	/* The transform and the opacity. */
	if (channel == CSS_MOTION_TRANSFORM || channel == CSS_MOTION_TRANSLATE || channel == CSS_MOTION_SCALE || channel == MOTION_OPACITY)
		return 1;

	/* The color, the background, the border, the outline, the corners, the shadows and the rotate property (a transform). */
	switch (motion_field_kind(channel)) {
	case MOTION_FIELD_ROTATE:
	case MOTION_FIELD_COLOR:
	case MOTION_FIELD_BACKGROUND_COLOR:
	case MOTION_FIELD_BORDER_COLOR:
	case MOTION_FIELD_OUTLINE_WIDTH:
	case MOTION_FIELD_OUTLINE_OFFSET:
	case MOTION_FIELD_OUTLINE_COLOR:
	case MOTION_FIELD_DECORATION_COLOR:
	case MOTION_FIELD_EMPHASIS_COLOR:
	case MOTION_FIELD_RADIUS:
	case MOTION_FIELD_BOX_SHADOWS:
	case MOTION_FIELD_TEXT_SHADOWS:
	case MOTION_FIELD_STYLE_COLOR:
		return 1;
	default:
		return 0;
	}
}

/*
 * Tells whether a record of a ::before or an ::after moves nothing but its transform and what is only painted of it
 * (motion_painted), or nothing at all: the pseudo-element's box in the tree that stands can take its values without a new layout.
 * A script's animation, and one that gives a value of another property, may move anything.
 */
static int
motion_moves_only(
	const struct motion_record *record)
{
	int runs;
	int given;
	int painted;
	int kind;

	/* Only a ::before or an ::after has a box of its element's to take them. */
	if (record->pseudo != CSS_PSEUDO_ELEMENT_BEFORE && record->pseudo != CSS_PSEUDO_ELEMENT_AFTER)
		return 0;

	/* A script's animation may give any property. */
	if (record->scripted_count != 0 || record->anim_unfollowed)
		return 0;

	/* Each channel a transition or an animation moves (none: a transition only declared, cancelled, or ended). */
	for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
		runs = motion_mask_has(&record->runs, kind);
		if (runs) {
			if (record->channel == NULL ||
			    record->channel[kind].run == NULL ||
			    record->channel[kind].run->cancelled)
				runs = 0;
		}

		/* Checks whether the channel is driven by a running transition or an animation. */
		given = motion_mask_has(&record->anim_mask, kind);
		if (!runs && !given)
			continue;
		painted = motion_painted(kind);
		if (!painted)
			return 0;
	}

	/* Nothing else moves. */
	return 1;
}

/*
 * Tells what the table has of a pseudo-element: 0 when it has no record of it, 1 when the record moves nothing but its transform
 * and what is only painted of it (motion_moves_only), -1 otherwise.
 */
int
css_motions_pseudo_moves(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo)
{
	const struct motion_record *record;
	int moves;

	/* The pseudo-element's record. */
	if (motions == NULL)
		return 0;
	record = motion_find_pseudo(motions, element, pseudo);
	if (record == NULL)
		return 0;

	/* What it moves. */
	moves = motion_moves_only(record);
	if (moves)
		return 1;

	/* Something its box cannot take without a layout. */
	return -1;
}

/* Whether an animation's values only turn and it is between its delay and its end (it takes the steps of css_motions_mark). */
static int
motion_turning(
	const struct motion_clock *clock,
	double now)
{
	return clock->turns && clock->timed && clock->begun && now < clock->change;
}

/* Whether what an animation shows with no frames asked for is to change now, as its delay or its time is over. */
static int
motion_changes(
	const struct motion_clock *clock,
	double now)
{
	return !clock->live && clock->timed && now >= clock->change;
}

/*
 * Tells the document that every element with a running transition or animation changes (its style is computed again for the next
 * frame), and ends the transitions whose time is out (the next computation gives those elements the value the cascade does).  An
 * animation that asks for no frames changes once as its delay ends, and once as its time does, in sight or not.  When the step of
 * the animations that only turn is due, their elements change too, and they show the clock's time again; an element the test seen
 * says is out of sight (NULL: all are in sight) keeps the time it shows, and takes no step; when it cannot tell of any of the others
 * that it is in sight, the next step is the slowest one away.  Returns how many transitions and animations still run (the ones that
 * only turn not counted).
 */
int
css_motions_mark(
	struct css_motions *motions,
	int (*seen)(void *context, const struct dom_element *element),
	void *context)
{
	struct motion_record *record;
	struct motion_run *run;
	double now;
	size_t index;
	int running;
	int touched;
	int turning;
	int changes;
	int shown;
	int sure;
	int step;
	int kind;
	int changed;

	now = motion_now(motions);
	running = 0;
	turning = 0;
	sure = 0;
	changed = 0;
	step = css_turn_pace_due(motions->turn_at, now);
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		touched = 0;
		shown = -1;
		for (kind = motion_mask_next(&record->runs, 0); kind < MOTION_CHANNELS_ALL; kind = motion_mask_next(&record->runs, kind + 1)) {
			run = record->channel[kind].run;
			if (run == NULL || run->cancelled || run->has_held)
				continue;
			touched = 1;

			/* One no frame has shown yet has not begun: the clock may have stood still for longer than it lasts. */
			if (!run->pending && now - run->start - run->delay >= run->duration) {
				motion_run_free(run);
				record->channel[kind].run = NULL;
				changed = 1;
			} else {
				running++;
			}
		}
		for (kind = 0; kind < record->custom_count; kind++) {
			if (record->customs[kind].run == NULL || record->customs[kind].ended)
				continue;
			touched = 1;
			if (motion_custom_over(record->customs[kind].run, now)) {
				record->customs[kind].ended = 1;
				changed = 1;
			} else {
				running++;
			}
		}
		for (kind = 0; kind < record->anim_count; kind++) {
			/* A scroll timeline's clock is moved by its samples, not by frames. */
			if (record->anim[kind].timeline != NULL)
				continue;

			/* The delay of one that asks for no frames, or its time, is over: once, as it is timed anew when its style is computed. */
			changes = motion_changes(&record->anim[kind], now);
			if (changes) {
				record->anim[kind].timed = 0;
				record->anim[kind].still = 0;
				touched = 1;
				changed = 1;
				continue;
			}

			/* One that only turns takes the table's step. */
			if (!record->anim[kind].live && motion_turning(&record->anim[kind], now)) {
				if (shown < 0) {
					shown = 1;
					if (seen != NULL)
						shown = seen(context, record->element);
				}
				if (!shown)
					continue;
				turning = 1;
				if (shown != CSS_MOTIONS_SEEN_UNSURE)
					sure = 1;
				if (step && record->anim[kind].still) {
					record->anim[kind].still = 0;
					touched = 1;
				}
				continue;
			}
			if (!record->anim[kind].live)
				continue;
			/* An animation whose time is out is computed once more (it ends or fills), and asks for no more frames. */
			touched = 1;
			if (now >= record->anim[kind].end) {
				record->anim[kind].live = 0;
				changed = 1;
			} else {
				running++;
			}
		}

		/* The script's animations ask for frames as the style's do (their values that only turn take every frame). */
		for (kind = 0; kind < record->scripted_count; kind++) {
			if (!record->scripted[kind].clock.live)
				continue;
			/*
			 * Out of the document it asks for none: its style is computed again when it comes back.  Nor in another document
			 * (the record goes at the next removal or layout).
			 */
			if (!dom_is_connected(&record->element->node) || motion_moved(record)) {
				record->scripted[kind].clock.live = 0;
				continue;
			}
			touched = 1;
			if (now >= record->scripted[kind].clock.end)
				record->scripted[kind].clock.live = 0;
			else
				running++;
		}
		/* A view transition's pseudo-element is shown by the page's next frame of its tree, which its animations need not ask for. */
		if (touched && motions->transition_framed && motion_pseudo_transition(record->pseudo))
			touched = 0;
		if (touched)
			motion_record_note(record, 0);
	}
	if (turning && step) {
		motions->turn_at = css_turn_pace_next(&motions->turn_pace, motions->turn_at, now, sure);
		motions->turn_unsure = !sure;
	}

	/* With none that turns no frame is asked for after the other, however quick the pace is. */
	if (!turning)
		motions->turn_unsure = 1;
	if (changed)
		motion_bump_revision(motions);
	return running;
}

/* Tells whether an animation that asks for no frames is to change now, as its delay or its time is over (the next css_motions_mark notes it). */
int
css_motions_change_due(
	const struct css_motions *motions)
{
	const struct motion_record *record;
	double now;
	size_t index;
	int kind;
	int changes;

	/* The style's animations of each element. */
	now = motion_now(motions);
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			if (record->anim[kind].timeline != NULL)
				continue;
			changes = motion_changes(&record->anim[kind], now);
			if (changes)
				return 1;
		}
	}

	/* None. */
	return 0;
}

/*
 * Tells whether the next mark takes a step of the animations whose values only turn, when any of them is in sight (a mark that took
 * it moves the time of the next one on).
 */
int
css_motions_turn_due(
	const struct css_motions *motions)
{
	double now;
	int due;

	/* None turned yet. */
	if (motions->turn_at <= 0.0)
		return 0;

	/* Whether the time of the step came. */
	now = motion_now(motions);
	due = css_turn_pace_due(motions->turn_at, now);
	return due;
}

/*
 * Tells the table what the page's update for a step of the animations whose values only turn took (seconds), and whether it was for
 * the step alone: the time between the next steps follows it.
 */
void
css_motions_turn_cost(
	struct css_motions *motions,
	double cost,
	int alone)
{
	double now;

	/* The pace judges it with those before. */
	now = motion_now(motions);
	css_turn_pace_note(&motions->turn_pace, now, cost, alone);
}

/*
 * Tells whether the animations whose values only turn take a step at every frame (the page then asks for the next frame, not for a
 * rest).
 */
int
css_motions_turn_every_frame(
	const struct css_motions *motions)
{
	int every;

	/* Not when none is known to be in sight. */
	if (motions->turn_unsure)
		return 0;

	/* The pace knows. */
	every = css_turn_pace_every_frame(&motions->turn_pace);
	return every;
}

/*
 * The milliseconds until css_motions_mark has something to note of the animations that ask for no frames (at least 1): the next step
 * of the ones whose values only turn, or the end of one of them, whichever comes first.  0 when there is none, -1 when the test seen
 * (NULL: all are in sight) says that every element that turns is out of sight.  While one waits for its delay, or one whose values
 * stay for its end, the answer is no longer than MOTION_WAIT.
 */
int
css_motions_turn_rest(
	const struct css_motions *motions,
	int (*seen)(void *context, const struct dom_element *element),
	void *context)
{
	const struct motion_record *record;
	const struct motion_clock *clock;
	double now;
	double rest;
	double wait;
	size_t index;
	int unseen;
	int turning;
	int shown;
	int kind;
	int due;

	if (motions == NULL)
		return 0;
	now = motion_now(motions);
	unseen = 0;
	rest = HUGE_VAL;
	due = css_turn_pace_due(motions->turn_at, now);
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->timeline != NULL || clock->live || !clock->timed)
				continue;

			/* One that turns: the table's step (the end may come before it). */
			wait = clock->change - now;
			turning = motion_turning(clock, now);
			if (turning) {
				shown = 1;
				if (seen != NULL)
					shown = seen(context, record->element);
				if (!shown) {
					unseen = 1;
					continue;
				}
				if (due)
					return 1;
				if (wait > motions->turn_at - now)
					wait = motions->turn_at - now;
			} else {
				/* One that waits for its delay, or whose values stay until its end: not every one has an event then (one of no length has none). */
				if (clock->change == HUGE_VAL)
					continue;
				if (wait > MOTION_WAIT)
					wait = MOTION_WAIT;
			}
			if (wait < rest)
				rest = wait;
		}
	}

	/* None but what is out of sight, or none at all. */
	if (rest == HUGE_VAL)
		return unseen ? -1 : 0;

	/* Whole milliseconds, the time itself gone by when they are over. */
	rest = ceil(rest * 1000.0);
	if (rest < 1.0)
		return 1;
	return (int)rest;
}

/* Forgets the record of a pseudo-element of an element that has no box (the layout made none): what ran of it ends. */
void
css_motions_forget_pseudo(
	struct css_motions *motions,
	const struct dom_element *element,
	int pseudo)
{
	size_t slot;

	if (motions == NULL || motions->pseudo_count == 0U || pseudo == CSS_PSEUDO_ELEMENT_NONE)
		return;
	slot = motion_find_slot(motions, element, pseudo);
	if (motions->slots[slot] != NULL) {
		/* Counts live pseudo-element runs before dropping the slot. */
		motion_count_cancels(motions, motions->slots[slot]);
		motion_remove_slot(motions, slot);
		motion_bump_revision(motions);
	}
}

/*
 * Forgets every record of the view transition's pseudo-elements of an element, as its transition ends.
 */
void
css_motions_forget_transition(
	struct css_motions *motions,
	const struct dom_element *element)
{
	struct motion_record **found;
	struct motion_record *record;
	size_t index;
	size_t count;
	size_t slot;

	if (motions == NULL || motions->pseudo_count == 0U)
		return;

	/* The records first, as removing one moves others in the table. */
	found = malloc(motions->count * sizeof(*found));
	if (found == NULL)
		return;
	count = 0;
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record != NULL && record->element == element && motion_pseudo_transition(record->pseudo))
			found[count++] = record;
	}

	/* Each goes, its live runs counted as cancelled. */
	for (index = 0; index < count; index++) {
		slot = motion_find_slot(motions, found[index]->element, found[index]->pseudo);
		motion_count_cancels(motions, motions->slots[slot]);
		motion_remove_slot(motions, slot);
	}
	if (count > 0U)
		motion_bump_revision(motions);
	free(found);
}

/* Has the animations of view transition pseudo-elements mark no element (the page's frames lay the tree out). */
void
css_motions_transition_framed(
	struct css_motions *motions)
{
	motions->transition_framed = 1;
}

/* A layout begins: the records made from now on are of its epoch. */
void
css_motions_layout_begin(
	struct css_motions *motions)
{
	motions->epoch++;
	motions->transition_generation++;
	motion_bump_revision(motions);
}

/* Advances the transition generation for a standalone style change event outside a full layout. */
void
css_motions_generation_advance(
	struct css_motions *motions)
{
	if (motions == NULL)
		return;
	motions->transition_generation++;
}

/* Reports the table's monotonic state revision (0 when motions is NULL). */
uint32_t
css_motions_revision(
	const struct css_motions *motions)
{
	if (motions == NULL)
		return 0U;

	/* Succeeded: reports the current non-zero revision. */
	return motions->revision;
}

/* The layout is made again, as a container's size was not known: forgets the records the layout made, which came from values that were not final. */
void
css_motions_layout_retry(
	struct css_motions *motions)
{
	struct motion_record **found;
	size_t index;
	size_t count;

	if (motions->count == 0U)
		return;
	found = malloc(motions->count * sizeof(*found));
	if (found == NULL)
		return;
	count = 0;
	for (index = 0; index < motions->capacity; index++) {
		if (motions->slots[index] != NULL && motions->slots[index]->born == motions->epoch)
			found[count++] = motions->slots[index];
	}
	for (index = 0; index < count; index++)
		motion_remove_slot(motions, motion_find_slot(motions, found[index]->element, found[index]->pseudo));
	if (count > 0U)
		motion_bump_revision(motions);
	free(found);
}

/*
 * The physical side a flow-relative one is in a style: the block start is the top, the left (vertical-lr) or the right
 * (vertical-rl); the inline start is the left or the top, the right or the bottom for rtl (sideways-lr turns it); an end is the
 * side across from its start.
 */
static int
motion_flow_side(
	const struct css_style *style,
	int block,
	int end)
{
	int vertical;
	int side;

	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	if (block) {
		side = CSS_TOP;
		if (style->writing_mode == CSS_WRITING_VERTICAL_LR)
			side = CSS_LEFT;
		if (style->writing_mode == CSS_WRITING_VERTICAL_RL)
			side = CSS_RIGHT;
	} else {
		side = vertical ? CSS_TOP : CSS_LEFT;
		if ((style->direction == CSS_DIRECTION_RTL) != (vertical && style->writing_sideways == 1))
			side = vertical ? CSS_BOTTOM : CSS_RIGHT;
	}
	return end ? (side + 2) % 4 : side;
}

/*
 * Writes the properties an item of transition-property stands for in a style's flow, as other browsers start a transition by them:
 * an alias (-webkit-transform, grid-row-gap) its standard name, and a flow-relative longhand or shorthand (margin-inline-start,
 * border-inline, inline-size, border-start-end-radius) the physical longhands of the sides it names.  Gives how many it wrote; 0
 * for an item that names itself.
 */
int
css_transition_physical(
	const struct css_style *style,
	const char *item,
	char names[CSS_TRANSITION_PHYSICAL][CSS_TRANSITION_NAME])
{
	static const char *const sides[4] = { "top", "right", "bottom", "left" };
	static const char *const corners[4] = { "top-left", "top-right", "bottom-right", "bottom-left" };
	static const char *const families[4] = { "margin-", "padding-", "inset-", "border-" };
	static const char *const parts[3] = { "-width", "-style", "-color" };
	uint16_t units[CSS_TRANSITION_NAME];
	const char *standard;
	const char *rest;
	size_t length;
	size_t family;
	int block_side;
	int inline_side;
	int vertical;
	int block;
	int first;
	int last;
	int part;
	int parts_last;
	int edge;
	int side;
	int count;

	/* An alias. */
	length = strlen(item);
	if (length >= CSS_TRANSITION_NAME)
		return 0;
	for (count = 0; count < (int)length; count++)
		units[count] = (uint16_t)(unsigned char)item[count];
	standard = css_property_standard_name(units, length);
	if (standard != NULL) {
		snprintf(names[0], CSS_TRANSITION_NAME, "%s", standard);
		return 1;
	}

	/* The sizes: the inline size is the width when the lines are horizontal. */
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	rest = item;
	if (strncmp(rest, "min-", 4) == 0 || strncmp(rest, "max-", 4) == 0)
		rest += 4;
	if (strcmp(rest, "inline-size") == 0 || strcmp(rest, "block-size") == 0) {
		snprintf(names[0], CSS_TRANSITION_NAME, "%.*s%s", (int)(rest - item), item, (rest[0] == 'i') != vertical ? "width" : "height");
		return 1;
	}

	/* The corners: the block side's (the first word) and the inline side's, one of them top or bottom. */
	if (strncmp(item, "border-", 7) == 0) {
		rest = item + 7;
		first = strncmp(rest, "end-", 4) == 0;
		if (first || strncmp(rest, "start-", 6) == 0) {
			rest += first ? 4 : 6;
			last = strncmp(rest, "end-", 4) == 0;
			if (!last && strncmp(rest, "start-", 6) != 0)
				return 0;
			rest += last ? 4 : 6;
			if (strcmp(rest, "radius") != 0)
				return 0;
			block_side = motion_flow_side(style, 1, first);
			inline_side = motion_flow_side(style, 0, last);
			if (block_side == CSS_LEFT || block_side == CSS_RIGHT) {
				side = block_side;
				block_side = inline_side;
				inline_side = side;
			}
			if (block_side == CSS_TOP)
				side = inline_side == CSS_LEFT ? CSS_TOP_LEFT : CSS_TOP_RIGHT;
			else
				side = inline_side == CSS_LEFT ? CSS_BOTTOM_LEFT : CSS_BOTTOM_RIGHT;
			snprintf(names[0], CSS_TRANSITION_NAME, "border-%s-radius", corners[side]);
			return 1;
		}
	}

	/* The sides of margin, padding, inset and the border: the axis, the edges (both when it names none), then the border's parts. */
	for (family = 0; family < sizeof(families) / sizeof(families[0]); family++) {
		if (strncmp(item, families[family], strlen(families[family])) == 0)
			break;
	}
	if (family == sizeof(families) / sizeof(families[0]))
		return 0;
	rest = item + strlen(families[family]);
	block = strncmp(rest, "block", 5) == 0;
	if (!block && strncmp(rest, "inline", 6) != 0)
		return 0;
	rest += block ? 5 : 6;
	first = 0;
	last = 1;
	if (strncmp(rest, "-start", 6) == 0) {
		last = 0;
		rest += 6;
	} else if (strncmp(rest, "-end", 4) == 0) {
		first = 1;
		rest += 4;
	}
	part = 0;
	parts_last = 0;
	if (family == 3 && *rest == '\0') {
		parts_last = 2;
	} else if (family == 3) {
		for (part = 0; part < 3 && strcmp(rest, parts[part]) != 0; part++)
			continue;
		if (part == 3)
			return 0;
		parts_last = part;
	} else if (*rest != '\0') {
		return 0;
	}
	count = 0;
	for (; part <= parts_last; part++) {
		for (edge = first; edge <= last; edge++) {
			side = motion_flow_side(style, block, edge);
			if (family == 3)
				snprintf(names[count++], CSS_TRANSITION_NAME, "border-%s%s", sides[side], parts[part]);
			else if (family == 2)
				snprintf(names[count++], CSS_TRANSITION_NAME, "%s", sides[side]);
			else
				snprintf(names[count++], CSS_TRANSITION_NAME, "%s%s", families[family], sides[side]);
		}
	}
	return count;
}

/*
 * The channel of the name of a property the table moves (css_motion_mask_add gives it a set's bit); -1 for any other.
 */
int
css_motion_channel(
	const char *name)
{
	int kind;

	for (kind = 0; kind < MOTION_CHANNELS_ALL; kind++) {
		if (strcmp(name, motion_name(kind)) == 0)
			return kind;
	}
	return -1;
}

/* Adds a channel (css_motion_channel's, or the opacity's) to a set. */
void
css_motion_mask_add(
	struct css_motion_mask *mask,
	int channel)
{
	mask->word[channel / 64] |= (uint64_t)1 << (channel % 64);
}

/* Adds the channels of another set to a set. */
void
css_motion_mask_join(
	struct css_motion_mask *mask,
	const struct css_motion_mask *other)
{
	int word;

	for (word = 0; word < CSS_MOTION_MASK_WORDS; word++)
		mask->word[word] |= other->word[word];
}

/*
 * Tells what the last computation of an element's style found of a property's value from the cascade (a channel): 1 changed, 0 the
 * same; -1 when it is not known (the element has no record, or that computation saw it first).
 */
int
css_motions_moved(
	const struct css_motions *motions,
	const struct dom_element *element,
	int channel)
{
	const struct motion_record *record;

	if (motions == NULL || channel < 0 || channel >= MOTION_CHANNELS_ALL)
		return -1;
	record = motion_find(motions, element);
	if (record != NULL && record->channel == NULL)
		return record->moved_known ? motion_mask_has(&record->moved, channel) : -1;
	if (record == NULL || !record->channel[channel].has_last)
		return -1;
	return record->channel[channel].moved;
}

/* Whether a transition runs on a channel of an element or a pseudo-element of it (the styles show its value in place of the cascade's); reads only. */
int
css_motions_channel_runs(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int channel)
{
	const struct motion_record *record;

	if (motions == NULL || channel < 0 || channel >= MOTION_CHANNELS_ALL)
		return 0;
	record = motion_find_pseudo(motions, element, pseudo);
	return record != NULL && record->channel != NULL && record->channel[channel].run != NULL &&
	    !record->channel[channel].run->cancelled;
}

/* The part of its time a transition that runs on a channel of an element takes (1 for none, and for one that is no way back of another). */
double
css_motions_channel_shorten(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int channel)
{
	if (!css_motions_channel_runs(motions, element, pseudo, channel))
		return 1.0;
	return motion_find_pseudo(motions, element, pseudo)->channel[channel].run->shorten;
}

/* Gives the serial of the transition that runs on a channel of an element; 0 when none runs. */
uint32_t
css_motions_channel_serial(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int channel)
{
	if (!css_motions_channel_runs(motions, element, pseudo, channel))
		return 0U;
	return motion_find_pseudo(motions, element, pseudo)->channel[channel].run->serial;
}

/* Gives the serial of the clock of an animation of an element or a pseudo-element of it at a position of its animation-name; 0 when it has none. */
uint32_t
css_motions_clock_serial(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int index)
{
	const struct motion_record *record;

	/* The element may have no record, and the position no clock. */
	if (motions == NULL || index < 0)
		return 0U;
	record = motion_find_pseudo(motions, element, pseudo);
	if (record == NULL ||
	    index >= record->anim_count ||
	    record->anim[index].name == NULL)
		return 0U;
	return record->anim[index].serial;
}

/* Tells whether the clock of a position of an element's animations runs along a progress timeline. */
int
css_motions_clock_progress(
	const struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int index)
{
	const struct motion_record *record;

	/* The element may have no record, and the position no clock. */
	if (motions == NULL || index < 0)
		return 0;
	record = motion_find_pseudo(motions, element, pseudo);
	if (record == NULL || index >= record->anim_count || record->anim[index].name == NULL)
		return 0;
	return record->anim[index].timeline != NULL;
}

/*
 * Copies a style an element's running transitions changed, with the values the cascade gave in place of the transitions' (the copy
 * borrows the table's functions, so it is not to be kept past a change of the table).  Gives 0, and copies nothing, when none runs.
 */
int
css_motions_cascade_style(
	const struct css_motions *motions,
	const struct dom_element *element,
	const struct css_style *shown,
	struct css_style *out)
{
	const struct motion_record *record;
	int copied;
	int kind;

	record = motions != NULL ? motion_find(motions, element) : NULL;
	if (record == NULL || record->channel == NULL)
		return 0;
	copied = 0;
	for (kind = motion_mask_next(&record->runs, 0); kind < MOTION_CHANNELS_ALL; kind = motion_mask_next(&record->runs, kind + 1)) {
		if (record->channel[kind].run == NULL || record->channel[kind].run->cancelled)
			continue;
		if (!copied)
			*out = *shown;
		copied = 1;
		(void)motion_put(NULL, out, kind, &record->channel[kind].last);
	}
	return copied;
}

/*
 * Puts the values an element's running transitions show (in shown, the style css_motions_apply changed) in out, a style of the same
 * computation the cascade made again (the functions are borrowed from shown), and forgets the animations that cascade told the table
 * of again, as css_motions_apply forgot them.
 */
void
css_motions_keep_moved(
	struct css_motions *motions,
	const struct dom_element *element,
	const struct css_style *shown,
	struct css_style *out)
{
	struct motion_record *record;
	struct motion_value value;
	int kind;

	record = motion_find(motions, element);
	if (record == NULL)
		return;
	for (kind = motion_mask_next(&record->runs, 0); kind < MOTION_CHANNELS_ALL; kind = motion_mask_next(&record->runs, kind + 1)) {
		if (record->channel[kind].run == NULL || record->channel[kind].run->cancelled)
			continue;
		motion_get(shown, kind, &value);
		(void)motion_put(NULL, out, kind, &value);
	}
	record->anim_seen = 0;
}

/* Tells whether the motions have a record of an element (a transition or an animation it has or had); reads only. */
int
css_motions_has(
	const struct css_motions *motions,
	const struct dom_element *element)
{
	const struct motion_record *record;

	/* The record of the element, if the table has one. */
	record = motion_find(motions, element);

	/* Whether there is one. */
	return record != NULL;
}

/* How many transitions went before their end (a count that wraps): a change of it is one the page reports, whatever it shows. */
uint32_t
css_motions_cancels(
	const struct css_motions *motions)
{
	return motions != NULL ? motions->cancels : 0U;
}

/* Whether any transition runs, or an animation whose values move. */
int
css_motions_running(
	const struct css_motions *motions)
{
	const struct motion_record *record;
	size_t index;
	int kind;

	if (motions == NULL)
		return 0;
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			if (record->anim[kind].live)
				return 1;
		}
		for (kind = 0; kind < record->scripted_count; kind++) {
			if (record->scripted[kind].clock.live)
				return 1;
		}
		for (kind = motion_mask_next(&record->runs, 0); kind < MOTION_CHANNELS_ALL; kind = motion_mask_next(&record->runs, kind + 1)) {
			if (record->channel[kind].run != NULL && !record->channel[kind].run->cancelled && !record->channel[kind].run->has_held)
				return 1;
		}
		for (kind = 0; kind < record->custom_count; kind++) {
			if (record->customs[kind].run != NULL && !record->customs[kind].ended)
				return 1;
		}
		/* A change of a property the script moves waits for a frame to start its transition. */
		for (kind = 0; kind < CSS_MOTION_SCRIPTS; kind++) {
			if (record->script[kind].pending)
				return 1;
		}
	}
	return 0;
}

/*
 * Forgets the records of the elements a test says are not shown (they have no box): their transitions and animations are cancelled.
 * The animations a script gave go on, but those of an element that went to another document.
 */
void
css_motions_forget_unshown(
	struct css_motions *motions,
	int (*shown)(void *context, const struct dom_element *element),
	void *context)
{
	struct motion_record **found;
	size_t index;
	size_t count;

	if (motions == NULL || motions->count == 0U)
		return;
	found = malloc(motions->count * sizeof(*found));
	if (found == NULL)
		return;
	count = 0;
	for (index = 0; index < motions->capacity; index++) {
		if (motions->slots[index] == NULL)
			continue;
		if (motion_moved(motions->slots[index]) || (motions->slots[index]->scripted_count == 0 && !shown(context, motions->slots[index]->element)))
			found[count++] = motions->slots[index];
	}
	for (index = 0; index < count; index++) {
		size_t slot;

		slot = motion_find_slot(motions, found[index]->element, found[index]->pseudo);
		if (motion_moved(motions->slots[slot]))
			motion_forget_moved(motions, slot);
		else
			motion_remove_slot(motions, slot);
	}
	if (count > 0U)
		motion_bump_revision(motions);
	free(found);
}

/* Whether the name a clock has is the name. */
static int
motion_clock_named(
	const struct motion_clock *clock,
	const struct vm_string *name)
{
	size_t index;

	if (clock->name == NULL || clock->name_length != name->length)
		return 0;
	for (index = 0; index < name->length; index++) {
		if (clock->name[index] != vm_string_at(name, index))
			return 0;
	}
	return 1;
}

/*
 * Gives an element the clocks of the animations its style asks for (the names of its animation-name in order, NULL for one with no
 * animation to run): a name the element had a clock for keeps it (the last of the same name not yet taken, going from the last
 * name), any other begins one, and the clocks of names it no longer has are forgotten.  The element has a record from then on.
 * Returns ENOMEM when it has no room for the record.
 */
int
css_motions_animation_names(
	struct css_motions *motions,
	struct dom_element *element,
	int pseudo,
	const struct vm_string *const *names,
	int count)
{
	struct motion_clock fresh[CSS_ANIMATIONS];
	struct motion_clock *made;
	struct motion_record *record;
	double now;
	size_t index;
	int taken[CSS_ANIMATIONS];
	int found;
	int old;
	int at;
	int changed;

	record = motion_find_pseudo(motions, element, pseudo);
	if (record == NULL) {
		record = motion_add(motions, element, pseudo);
		if (record == NULL)
			return ENOMEM;
	}
	if (count > CSS_ANIMATIONS)
		count = CSS_ANIMATIONS;
	now = motion_now(motions);
	changed = 0;
	memset(fresh, 0, sizeof(fresh));
	memset(taken, 0, sizeof(taken));
	for (at = count - 1; at >= 0; at--) {
		if (names[at] == NULL)
			continue;

		/* The clock the element has of the name, if it has one. */
		found = -1;
		for (old = record->anim_count - 1; old >= 0 && found < 0; old--) {
			if (!taken[old] && motion_clock_named(&record->anim[old], names[at]))
				found = old;
		}
		if (found >= 0) {
			fresh[at] = record->anim[found];
			taken[found] = 1;

			/* Marks the table changed when an animation moved to a different list position. */
			if (found != at)
				changed = 1;

			continue;
		}

		/* A new one; with no memory for its name the animation has no clock. */
		made = &fresh[at];
		made->name = malloc((names[at]->length != 0U ? names[at]->length : 1U) * sizeof(*made->name));
		if (made->name == NULL)
			continue;
		made->name_length = names[at]->length;
		for (index = 0; index < made->name_length; index++)
			made->name[index] = vm_string_at(names[at], index);
		made->serial = motion_serial_next();
		made->start = now;
		made->held = 0.0;
		made->has_held = 0;
		made->pending = 1;
		changed = 1;
	}
	for (old = 0; old < record->anim_count; old++) {
		if (!taken[old]) {
			if (record->anim[old].name != NULL)
				changed = 1;
			motion_clock_release(motions, &record->anim[old]);
		}
	}
	memset(record->anim, 0, sizeof(record->anim));
	memcpy(record->anim, fresh, (size_t)count * sizeof(fresh[0]));
	record->anim_count = count;
	record->anim_seen = 1;
	memset(&record->anim_mask, 0, sizeof(record->anim_mask));
	record->anim_unfollowed = 0;
	if (changed)
		motion_bump_revision(motions);
	return 0;
}

/* Rounds a single-precision animation time in seconds to whole microseconds as milliseconds. */
double
css_animation_ms(
	float seconds)
{
	double ms;

	ms = (double)seconds * 1000.0;
	if (!isfinite(ms))
		return ms;
	return floor(ms * 1000.0 + 0.5) / 1000.0;
}

/*
 * Gives the progress (0 to 1, with the animation's direction) an element's animation (the index of its name) has by the clock: it
 * begins when the style first asks for an animation of the name, and its time stops while it is paused.  The timing functions act
 * between the keyframes, so the cascade applies them.  Gives 0 when the animation has no effect now (before its delay without
 * backwards fill, or after its end without forwards fill).  css_motions_animation_names comes first.
 */
int
css_motions_animation_progress(
	struct css_motions *motions,
	struct dom_element *element,
	int pseudo,
	int index,
	const struct css_animation *animation,
	float *progress)
{
	struct motion_record *record;
	struct motion_clock *clock;
	double delay_ms;
	double duration_ms;
	double span_ms;
	double now;
	double elapsed;
	double time;
	double span;
	double new_delay;
	double new_duration;
	double new_iterations;
	double rate;
	int infinite;
	int ended;
	int moving;
	int paused;
	int ticking;
	int state_changed;

	record = motion_find_pseudo(motions, element, pseudo);
	clock = motion_clock_at(record, index);
	if (clock == NULL)
		return 0;
	if (clock->cancelled) {
		/* Tracks CSS animation-play-state while cancelled so a later play() sees the current baseline. */
		clock->last_css_paused = animation->paused;
		clock->has_progress = 1;
		clock->timed = 0;
		clock->live = 0;
		clock->still = 0;
		return 0;
	}
	state_changed = 0;
	if (clock->has_progress && animation->paused != clock->last_css_paused)
		clock->play_override = 0;
	clock->last_css_paused = animation->paused;
	paused = clock->play_override == 1 ? 1 : (clock->play_override == 2 ? 0 : animation->paused);
	delay_ms = css_animation_ms(animation->delay);
	duration_ms = css_animation_ms(animation->duration);
	new_delay = delay_ms / 1000.0;
	new_duration = duration_ms / 1000.0;
	new_iterations = (double)animation->iterations;
	if (clock->timeline != NULL) {
		motion_timeline_share(clock, animation->timed, new_iterations, new_delay, new_duration);
		motion_timeline_timing(clock, animation->timed, new_iterations, &new_delay, &new_duration);
		delay_ms = new_delay * 1000.0;
		duration_ms = new_duration * 1000.0;
	}
	if (!clock->has_progress ||
	    clock->delay != new_delay ||
	    clock->duration != new_duration ||
	    clock->iterations != new_iterations ||
	    clock->forwards != animation->forwards)
		state_changed = 1;
	clock->delay = new_delay;
	clock->duration = new_duration;
	clock->iterations = new_iterations;
	clock->forwards = animation->forwards;
	clock->backwards = animation->backwards;
	clock->direction = animation->direction;
	clock->written = animation->timed;
	clock->has_progress = 1;
	ticking = motion_clock_ticking(clock);
	now = motion_clock_time(clock, motion_now(motions));
	if (clock->pending && !clock->has_held)
		clock->start = now - clock->ahead;

	/* A scroll timeline's start follows its range, the end of it when running backwards. */
	if (clock->timeline != NULL && clock->timeline->aligned && !clock->has_held)
		clock->start = motion_clock_rate(clock) < 0.0 ? clock->timeline->range_end : clock->timeline->range_start;
	if (paused) {
		if (!clock->has_held && ticking) {
			clock->held = clock->timeline != NULL ? motion_clock_run(clock, now, clock->start) : motion_clock_elapsed(clock, now);
			clock->has_held = 1;
			clock->pending = 1;
			state_changed = 1;
		}
	} else if (clock->has_held) {
		/* It goes on from there at the next frame. */
		clock->ahead = clock->held;
		clock->start = now - clock->ahead;
		clock->has_held = 0;
		clock->held = 0.0;
		clock->pending = 1;
		state_changed = 1;
		if (clock->timeline != NULL) {
			clock->timeline->aligned = 1;

			/* At another rate its time comes from the range at once. */
			if (clock->progress_rated)
				clock->start = motion_timeline_start(clock);
		}
	}

	/* A scroll timeline with no sample or no range gives no effect, but to a held time. */
	if (!ticking && !clock->has_held) {
		clock->timed = 0;
		clock->live = 0;
		clock->shown_phase = 0;
		if (state_changed)
			motion_bump_revision(motions);
		return 0;
	}
	rate = motion_clock_rate(clock);
	elapsed = clock->has_held ? clock->held : motion_clock_run(clock, now, clock->start);
	time = elapsed - clock->delay;
	infinite = animation->iterations < 0.0f;
	span_ms = duration_ms <= 0.0 ? 0.0 : (infinite ? HUGE_VAL : duration_ms * (double)animation->iterations);
	span = infinite && duration_ms > 0.0 ? HUGE_VAL : span_ms / 1000.0;

	/* Running backwards (a script's), the end itself is still in it, and it moves until it is back before its delay. */
	ended = time >= span - MOTION_SLACK;
	moving = !paused && !ended;
	clock->end = (infinite && duration_ms > 0.0) || rate == 0.0 ? HUGE_VAL : clock->start + (delay_ms + span_ms) / 1000.0 / rate;
	if (rate < 0.0) {
		ended = time > span + MOTION_SLACK;
		moving = !paused && time > 0.0;
		clock->end = clock->start;
	}
	/* One on a scroll timeline asks for no frames: a scroll moves it. */
	if (clock->timeline != NULL)
		moving = 0;
	if (clock->timed != moving)
		state_changed = 1;
	clock->timed = moving;
	if (state_changed)
		motion_bump_revision(motions);

	/* An event of the animation's start may come a rounding before the end of its delay: it has begun then. */
	if (time < 0.0 && time >= -MOTION_SLACK)
		time = 0.0;

	/* When what it shows changes though it asks for no frames: as its delay ends, or as its time does. */
	clock->begun = time >= 0.0;
	if (clock->begun)
		clock->change = clock->end - MOTION_SLACK;
	else
		clock->change = clock->start + clock->delay - MOTION_SLACK;

	/* A still clock shows the time it became still at, whenever the style is computed. */
	if (clock->timed && clock->still)
		time = clock->still_at;

	/* The time shown, for the clock to become still at. */
	clock->shown = time;

	clock->shown_phase = motion_clock_show(clock, time, span, &clock->shown_progress);
	if (clock->shown_phase == 0)
		return 0;

	/* A script's animation eases its whole iteration (its keyframes ease between them). */
	*progress = clock->shown_progress;
	if (index >= CSS_ANIMATIONS && record->scripted[index - CSS_ANIMATIONS].easing != NULL)
		*progress = css_timing_apply(record->scripted[index - CSS_ANIMATIONS].easing, *progress);
	return 1;
}

/*
 * Gives the time an element's animation (the index of its name) has run by the clock, in seconds, as css_motions_animation_progress
 * last left it: 0 while it waits for its first frame, the time it was held at while paused and until the first frame after that.
 * Returns 0, giving nothing, when the element has no clock there.
 */
int
css_motions_animation_elapsed(
	const struct css_motions *motions,
	const struct dom_element *element,
	int index,
	double *elapsed)
{
	const struct motion_record *record;
	const struct motion_clock *clock;

	record = motion_find(motions, element);
	clock = motion_clock_at(record, index);
	if (clock == NULL)
		return 0;
	if (clock->has_held)
		*elapsed = clock->held;
	else if (clock->pending)
		*elapsed = clock->ahead;
	else if (motion_clock_ticking(clock))
		*elapsed = motion_clock_run(clock, motion_clock_time(clock, motion_now(motions)), clock->start);
	else
		*elapsed = 0.0;
	return 1;
}

/* Tells whether node lies in the DOM tree rooted at root (without crossing a shadow boundary). */
static int
motion_in_tree(
	const struct dom_node *root,
	const struct dom_node *node)
{
	const struct dom_node *walk;

	if (root == NULL)
		return 1;
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk == root)
			return 1;
	}
	return 0;
}

/* Compares two nodes in the same DOM tree in document tree order (-1 if a precedes b, 1 if b precedes a, 0 if equal). */
static int
motion_node_order(
	const struct dom_node *a,
	const struct dom_node *b)
{
	const struct dom_node *pa;
	const struct dom_node *pb;
	const struct dom_node *sibling;
	int da;
	int db;
	int orig_da;
	int orig_db;

	if (a == b)
		return 0;

	/* Measures both depths in the tree. */
	da = 0;
	for (pa = a; pa != NULL; pa = pa->parent)
		da++;
	db = 0;
	for (pb = b; pb != NULL; pb = pb->parent)
		db++;

	/* Remembers the initial depths before equalizing them for ancestor checks. */
	orig_da = da;
	orig_db = db;

	/* Brings both pointers to the same depth. */
	pa = a;
	pb = b;
	while (da > db) {
		pa = pa->parent;
		da--;
	}
	while (db > da) {
		pb = pb->parent;
		db--;
	}

	/* One is an ancestor of the other: the shallower node precedes the deeper one. */
	if (pa == pb) {
		if (orig_da < orig_db)
			return -1;

		return 1;
	}

	/* Walks up to the children of the lowest common ancestor, or to the roots of distinct trees. */
	while (pa != NULL && pb != NULL && pa->parent != pb->parent) {
		pa = pa->parent;
		pb = pb->parent;
	}

	/* Nodes in distinct trees order consistently by their root addresses so qsort sees a strict total order. */
	if (pa == NULL || pb == NULL || pa->parent == NULL) {
		if ((uintptr_t)pa < (uintptr_t)pb)
			return -1;

		return 1;
	}

	/* Orders siblings by next traversal. */
	for (sibling = pa->next; sibling != NULL; sibling = sibling->next) {
		if (sibling == pb)
			return -1;
	}

	/* Succeeded: b precedes a among siblings. */
	return 1;
}

/* Computes a hash slot index for a DOM node pointer in the tree-order map. */
static size_t
motion_order_hash(
	const struct dom_node *node)
{
	uint64_t hash;

	/* Mixes the aligned node pointer into a spread 32-bit hash value. */
	hash = (uint64_t)((uintptr_t)node >> 4) * 0x9e3779b97f4a7c15ULL;

	/* Returns the upper bits so lower-order power-of-two masking is uniform. */
	return (size_t)(hash >> 32);
}

/* Finds the slot for node (or the first empty slot) in the open-addressing map. */
static struct motion_order_slot *
motion_order_find(
	struct motion_order_slot *slots,
	size_t mask,
	const struct dom_node *node)
{
	size_t slot;

	/* Linearly probes from the node's hashed start slot until a match or empty slot is found. */
	slot = motion_order_hash(node) & mask;
	while (slots[slot].node != NULL && slots[slot].node != node)
		slot = (slot + 1U) & mask;

	/* Returns the matching or insertion slot. */
	return &slots[slot];
}

/* Walks walk_root in pre-order DFS and stamps sequential tree-order numbers onto listed elements. */
static void
motion_order_walk(
	const struct dom_node *walk_root,
	struct motion_order_slot *slots,
	size_t mask,
	size_t distinct_count,
	uint32_t *assigned)
{
	const struct dom_node *node;
	struct motion_order_slot *slot;

	/* Iteratively visits every node in walk_root's tree in pre-order without recursion. */
	node = walk_root;
	while (node != NULL && (size_t)*assigned < distinct_count) {
		/* Stamps listed element nodes with their sequential pre-order rank. */
		if (node->type == DOM_ELEMENT) {
			slot = motion_order_find(slots, mask, node);

			/* Assigns the next pre-order rank on the first visit to a listed element. */
			if (slot->node == node && slot->order == 0U) {
				*assigned += 1U;
				slot->order = *assigned;

				/* Stops walking once every distinct target element has an index. */
				if ((size_t)*assigned >= distinct_count)
					break;
			}
		}

		/* Descends to the first child when present. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}

		/* Ascends until a sibling is available or walk_root is reached again. */
		while (node != NULL && node != walk_root && node->next == NULL)
			node = node->parent;

		/* Finishes once the walk returns to walk_root. */
		if (node == NULL || node == walk_root)
			break;

		/* Advances to the next sibling subtree. */
		node = node->next;
	}
}

/* Compares two DOM node pointers by address so distinct trees follow motion_node_order(). */
static int
motion_ptr_compare(
	const void *left,
	const void *right)
{
	const struct dom_node *const *a;
	const struct dom_node *const *b;

	a = left;
	b = right;

	/* Orders roots strictly by their pointer address. */
	if ((uintptr_t)*a < (uintptr_t)*b)
		return -1;
	if ((uintptr_t)*a > (uintptr_t)*b)
		return 1;

	/* Identical root pointers. */
	return 0;
}

/*
 * Assigns pre-order DOM tree indices to every entry in out with a single tree
 * walk so motion_listed_compare() avoids O(N) sibling traversals per comparison.
 */
static void
motion_assign_tree_orders(
	const struct dom_node *root,
	struct wb_vector *out)
{
	struct css_motion_listed *items;
	struct motion_order_slot *slots;
	struct motion_order_slot *slot;
	const struct dom_element *first;
	const struct dom_node **roots;
	const struct dom_node *walk;
	size_t capacity;
	size_t mask;
	size_t distinct_count;
	size_t root_count;
	size_t index;
	uint32_t assigned;
	int all_same;

	/* Skips indexing when fewer than two entries need sorting. */
	if (out->count <= 1U)
		return;

	/* Checks whether every entry targets the same element, which requires no tree walk. */
	items = out->items;
	first = items[0].element;
	all_same = 1;
	for (index = 1U; index < out->count; index++) {
		if (items[index].element != first) {
			all_same = 0;
			break;
		}
	}

	/* Nothing to index when every entry shares a single target element. */
	if (all_same)
		return;

	/* Guards against capacity overflow before sizing the open-addressing map. */
	if (out->count > (SIZE_MAX / 4U) / sizeof(*slots))
		return;

	/* Chooses a power-of-two map capacity keeping load factor at or below 50 percent. */
	capacity = 16U;
	while (capacity < out->count * 2U)
		capacity <<= 1U;

	/* Allocates the temporary node-to-order map; falls back to pairwise ordering on OOM. */
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL)
		return;

	/* Inserts each distinct target element into the map. */
	mask = capacity - 1U;
	distinct_count = 0U;
	for (index = 0U; index < out->count; index++) {
		slot = motion_order_find(slots, mask, &items[index].element->node);

		/* Records newly seen target elements and counts distinct nodes. */
		if (slot->node == NULL) {
			slot->node = &items[index].element->node;
			distinct_count++;
		}
	}

	/* Walks either root or every distinct tree root in address order to assign pre-order indices. */
	assigned = 0U;
	if (root != NULL) {
		motion_order_walk(root, slots, mask, distinct_count, &assigned);
	} else {
		/* Allocates a temporary list to collect and sort the distinct tree roots. */
		roots = malloc(distinct_count * sizeof(*roots));
		if (roots == NULL) {
			free(slots);
			return;
		}

		/* Resolves each unique element's top-level tree root. */
		root_count = 0U;
		for (index = 0U; index < capacity; index++) {
			if (slots[index].node == NULL)
				continue;

			/* Climbs parent links to the root of this node's tree. */
			walk = slots[index].node;
			while (walk->parent != NULL)
				walk = walk->parent;

			/* Records the resolved tree root. */
			roots[root_count] = walk;
			root_count++;
		}

		/* Orders roots by ascending address to match motion_node_order(). */
		if (root_count > 1U)
			qsort(roots, root_count, sizeof(*roots), motion_ptr_compare);

		/* Walks each unique tree root once in ascending address order. */
		for (index = 0U; index < root_count; index++) {
			if (index > 0U && roots[index] == roots[index - 1U])
				continue;

			/* Stamps target elements in this tree root. */
			motion_order_walk(roots[index], slots, mask, distinct_count, &assigned);

			/* Stops once every distinct target element has been stamped. */
			if ((size_t)assigned >= distinct_count)
				break;
		}

		/* Releases the temporary root array. */
		free(roots);
	}

	/* Copies the precomputed pre-order indices onto each listed item. */
	for (index = 0U; index < out->count; index++) {
		slot = motion_order_find(slots, mask, &items[index].element->node);

		/* Stores the stamped rank on the listed item when present. */
		if (slot->node == &items[index].element->node)
			items[index].tree_order = slot->order;
	}

	/* Releases the temporary node-to-order map. */
	free(slots);
}

/* Compares two listed items' owning elements using precomputed tree indices, falling back to pairwise walk. */
static int
motion_listed_element_order(
	const struct css_motion_listed *a,
	const struct css_motion_listed *b)
{
	int order;

	/* Identical target elements have equal tree order. */
	if (a->element == b->element)
		return 0;

	/* Compares precomputed pre-order indices when available. */
	if (a->tree_order != 0U && b->tree_order != 0U) {
		if (a->tree_order < b->tree_order)
			return -1;
		if (a->tree_order > b->tree_order)
			return 1;
	}

	/* Falls back to pairwise DOM ancestor comparison when indices were not computed. */
	order = motion_node_order(&a->element->node, &b->element->node);

	/* Reports the fallback comparison order. */
	return order;
}

/* Orders pseudo-elements of the same element: element first, then ::before, ::after, ::backdrop, others. */
static int
motion_pseudo_rank(
	int pseudo)
{
	if (pseudo == CSS_PSEUDO_ELEMENT_NONE)
		return 0;
	if (pseudo == CSS_PSEUDO_ELEMENT_BEFORE)
		return 1;
	if (pseudo == CSS_PSEUDO_ELEMENT_AFTER)
		return 2;
	if (pseudo == CSS_PSEUDO_ELEMENT_BACKDROP)
		return 3;

	/* The view transition's tree after those: ::view-transition, then the names in the order of their numbers, each's group, pair, old and new. */
	return 4 + (pseudo >> 8) * 8 + CSS_PSEUDO_KIND(pseudo);
}

/* Whether a number of a record stands for a pseudo-element of the view transition's tree. */
static int
motion_pseudo_transition(
	int pseudo)
{
	int kind;

	kind = CSS_PSEUDO_KIND(pseudo);
	return kind >= CSS_PSEUDO_ELEMENT_VT_ROOT && kind <= CSS_PSEUDO_ELEMENT_VT_NEW;
}

/* Compares two listed animations in composite order: transitions first, then CSS animations in tree order. */
static int
motion_listed_compare(
	const void *left,
	const void *right)
{
	const struct css_motion_listed *a;
	const struct css_motion_listed *b;
	int order;

	a = left;
	b = right;

	/* Transitions precede CSS animations in composite order. */
	if (a->transition != b->transition) {
		if (a->transition)
			return -1;

		return 1;
	}

	/* Transitions sort by owning element tree order, pseudo rank, transition generation, property name, and serial. */
	if (a->transition) {
		/* Orders transitions on different targets by owning element tree order and pseudo-element rank. */
		order = motion_listed_element_order(a, b);
		if (order != 0)
			return order;
		order = motion_pseudo_rank(a->pseudo) - motion_pseudo_rank(b->pseudo);
		if (order != 0)
			return order;

		/* Orders transitions on the same target by transition generation ascending. */
		if (a->generation < b->generation)
			return -1;
		if (a->generation > b->generation)
			return 1;

		/* Orders simultaneous transitions on the same target lexicographically by property name. */
		order = strcmp(a->property, b->property);
		if (order != 0)
			return order;
		if (a->serial < b->serial)
			return -1;
		if (a->serial > b->serial)
			return 1;

		/* Equal transition entries. */
		return 0;
	}

	/* CSS animations order by element tree order, pseudo-element rank, and animation-name list index. */
	order = motion_listed_element_order(a, b);
	if (order != 0)
		return order;
	order = motion_pseudo_rank(a->pseudo) - motion_pseudo_rank(b->pseudo);
	if (order != 0)
		return order;

	/* Succeeded: same target element and pseudo-element order by animation-name position. */
	return a->index - b->index;
}

/*
 * Lists the CSS transitions and animations the table currently runs under root (all when root is NULL), in composite order.
 * Entries are appended to out, which the caller initializes.  Returns 0 on success or ENOMEM.
 */
int
css_motions_list(
	const struct css_motions *motions,
	const struct dom_node *root,
	struct wb_vector *out)
{
	const struct motion_record *record;
	const struct motion_clock *clock;
	const struct motion_run *run;
	struct css_motion_listed item;
	double now;
	double elapsed;
	double span;
	int ended;
	size_t index;
	int kind;
	int error;

	if (motions == NULL)
		return 0;
	now = motion_now(motions);

	/* Collects every relevant transition and CSS animation under root. */
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL || record->element == NULL)
			continue;
		if (!motion_in_tree(root, &record->element->node))
			continue;

		/* Running or paused transitions on this record. */
		if (record->channel != NULL) {
			for (kind = motion_mask_next(&record->runs, 0);
			     kind < MOTION_CHANNELS_ALL;
			     kind = motion_mask_next(&record->runs, kind + 1)) {
				run = record->channel[kind].run;
				if (run == NULL || run->cancelled)
					continue;
				/* One the script holds past its end stays, as paused. */
				elapsed = motion_run_elapsed(run, now);
				if (!run->has_held && elapsed >= run->delay + run->duration)
					continue;
				motion_fill_run_listed(record, kind, run, elapsed, &item);
				error = wb_vector_push(out, &item);
				if (error != 0)
					return error;
			}
		}

		/* Active or forwards-filling CSS animations on this record. */
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->name == NULL || clock->cancelled)
				continue;
			elapsed = motion_clock_elapsed(clock, motion_clock_time(clock, now));
			span = motion_clock_span(clock);
			ended = 0;
			if (clock->has_progress && elapsed - clock->delay >= span - MOTION_SLACK)
				ended = 1;
			if (ended && !clock->forwards && clock->timeline == NULL)
				continue;
			motion_fill_clock_listed(record, kind, clock, now, &item);
			error = wb_vector_push(out, &item);
			if (error != 0)
				return error;
		}
	}

	/* Precomputes tree-order indices with a single walk and sorts into composite order. */
	if (out->count > 1U) {
		motion_assign_tree_orders(root, out);
		qsort(out->items, out->count, sizeof(struct css_motion_listed), motion_listed_compare);
	}

	/* Succeeded: all relevant entries are appended in composite order. */
	return 0;
}

/*
 * Queries the current state of one CSS animation or transition by serial without scanning a subtree
 * or sorting.  Includes finished non-forwards CSS animations still attached to their element so callers
 * can distinguish finished from removed animations.  Returns 1 when found, 0 otherwise.
 */
int
css_motions_query(
	const struct css_motions *motions,
	uint32_t serial,
	struct css_motion_listed *out)
{
	const struct motion_record *record;
	const struct motion_clock *clock;
	const struct motion_run *run;
	double now;
	double elapsed;
	size_t index;
	int kind;

	/* Rejects an empty table, zero serial, or missing output slot. */
	if (motions == NULL || serial == 0U || out == NULL)
		return 0;

	/* Searches every record for the clock or transition carrying serial. */
	now = motion_now(motions);
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL || record->element == NULL)
			continue;

		/* Checks CSS animations attached to this record. */
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->name == NULL || clock->cancelled || clock->serial != serial)
				continue;
			motion_fill_clock_listed(record, kind, clock, now, out);

			/* Succeeded: populated the matching CSS animation state. */
			return 1;
		}

		/* Checks active transitions attached to this record. */
		if (record->channel == NULL)
			continue;
		for (kind = motion_mask_next(&record->runs, 0);
		     kind < MOTION_CHANNELS_ALL;
		     kind = motion_mask_next(&record->runs, kind + 1)) {
			run = record->channel[kind].run;
			if (run == NULL || run->cancelled || run->serial != serial)
				continue;
			elapsed = motion_run_elapsed(run, now);
			if (!run->has_held && elapsed >= run->delay + run->duration)
				return 0;
			motion_fill_run_listed(record, kind, run, elapsed, out);

			/* Succeeded: populated the matching CSS transition state. */
			return 1;
		}
	}

	/* No active entry carries serial. */
	return 0;
}

/*
 * Controls a CSS animation or transition identified by serial.
 * operation: 0 query elapsed, 1 pause, 2 play, 3 set currentTime (seconds), 4 finish, 5 cancel,
 * 6 synchronous hold (startTime = null), 7 synchronous start (startTime = finite):
 * its time is the current time the start gives, and for a clock on a progress
 * timeline (whose times are percent) the start time itself.
 * Returns 0 on success, ENOENT when serial is not found, or EINVAL on invalid arguments or infinite finish.
 */
int
css_motions_animation_control(
	struct css_motions *motions,
	uint32_t serial,
	int operation,
	double time,
	double *elapsed)
{
	struct motion_record *record;
	struct motion_clock *clock;
	struct motion_run *run;
	double now;
	double span;
	double end_time;
	double total;
	double current;
	double clock_now;
	size_t index;
	int kind;
	int was_cancelled;
	int ended;
	int error;

	if (motions == NULL || serial == 0U)
		return ENOENT;

	/* Rejects non-finite seek or start times before modifying any clock or run. */
	if ((operation == 3 || operation == 7 || operation == 8) && !isfinite(time))
		return EINVAL;
	now = motion_now(motions);

	/* Searches for the clock or transition with the matching serial. */
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->name == NULL || clock->serial != serial)
				continue;
			if (clock->cancelled && operation == 0)
				return ENOENT;
			clock_now = motion_clock_time(clock, now);
			if (clock->timeline != NULL && (operation == 2 || operation == 3 || operation == 4 || operation == 7))
				clock->timeline->aligned = operation == 2;
			span = motion_clock_span(clock);
			end_time = motion_clock_end_time(clock);
			if (operation == 0) {
				current = motion_clock_resolved(clock) ? motion_clock_reported(clock, motion_clock_current(clock, now)) : NAN;
				if (elapsed != NULL)
					*elapsed = current;

				/* Succeeded: reported current elapsed time. */
				return 0;
			}
			if (operation == 1) {
				if (clock->cancelled)
					return 0;
				if (!clock->has_held && motion_clock_resolved(clock)) {
					clock->held = motion_clock_current(clock, now);
					clock->has_held = 1;
					clock->pending = 1;
				} else if (!clock->has_held) {
					/* One with no time is held once its timeline has one. */
					clock->pending = 1;
				}
				clock->timed = 0;
				clock->live = 0;
				clock->still = 0;
				clock->play_override = 1;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation paused. */
				return 0;
			}
			if (operation == 2) {
				was_cancelled = clock->cancelled;
				clock->cancelled = 0;
				clock->seeked = 0;
				if (was_cancelled) {
					clock->ahead = 0.0;
					clock->start = clock_now;
					clock->has_held = 0;
					clock->held = 0.0;
					clock->pending = 1;
				} else if (clock->has_held) {
					clock->ahead = clock->held;
					clock->rate_time = clock->held;
					clock->start = motion_clock_origin(clock, clock_now, clock->ahead);
					clock->has_held = 0;
					clock->held = 0.0;
					clock->pending = 1;
				} else if (clock->has_progress && isfinite(end_time) &&
					   (clock_now - clock->start) - clock->delay >= span - MOTION_SLACK) {
					clock->ahead = 0.0;
					clock->start = clock_now;
					clock->has_held = 0;
					clock->held = 0.0;
					clock->pending = 1;
				}
				clock->still = 0;
				clock->live = clock->timeline == NULL;
				clock->timed = clock->timeline == NULL;
				if (clock->timeline != NULL && !motion_clock_ticking(clock))
					clock->pending = 1;
				clock->play_override = 2;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation playing. */
				return 0;
			}
			if (operation == 3) {
				was_cancelled = clock->cancelled;
				clock->cancelled = 0;
				clock->seeked = 0;
				if (clock->has_progress && isfinite(end_time) && time > end_time)
					clock->seeked = 1;
				if (clock->timeline != NULL && time < 0.0 && motion_clock_rate(clock) < 0.0)
					clock->seeked = 1;
				clock->rate_time = time;
				if (was_cancelled) {
					clock->has_held = 1;
					clock->held = time;
					clock->ahead = time;
					clock->pending = 0;
					clock->timed = 0;
					clock->live = 0;
					clock->play_override = 1;
				} else if (clock->has_held) {
					clock->held = time;
					clock->pending = 0;
				} else if (!motion_clock_ticking(clock)) {
					/* A progress timeline without a time holds the time until a play. */
					clock->has_held = 1;
					clock->held = time;
					clock->ahead = time;
					clock->pending = 0;
					clock->play_override = 1;
				} else {
					/* Seeking a running animation preserves any pending play task. */
					clock->start = motion_clock_origin(clock, clock_now, time);
					clock->ahead = time;
					ended = 0;
					if (clock->has_progress && time - clock->delay >= span - MOTION_SLACK)
						ended = 1;
					clock->timed = !ended;
					clock->live = !ended;
				}
				clock->still = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation currentTime updated. */
				return 0;
			}
			if (operation == 4) {
				/* Running backwards it finishes at 0; a standing one has no end to finish at. */
				total = end_time;
				if (motion_clock_rate(clock) < 0.0)
					total = 0.0;
				if (!isfinite(total) || motion_clock_rate(clock) == 0.0)
					return EINVAL;
				clock->cancelled = 0;
				clock->seeked = 0;
				clock->has_held = 0;
				clock->held = 0.0;
				clock->start = motion_clock_origin(clock, clock_now, total);
				clock->ahead = total;
				clock->pending = 0;
				clock->still = 0;
				clock->timed = 0;
				clock->live = 0;
				clock->play_override = 2;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation finished. */
				return 0;
			}
			if (operation == 5) {
				clock->told_phase = 0;
				clock->cancelled = 1;
				clock->seeked = 0;
				clock->has_held = 0;
				clock->held = 0.0;
				clock->ahead = 0.0;
				clock->timed = 0;
				clock->live = 0;
				clock->still = 0;
				clock->pending = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation cancelled. */
				return 0;
			}
			if (operation == 6) {
				/* Holds the clock at its current time without scheduling a pending pause. */
				if (clock->cancelled)
					return 0;
				if (!clock->has_held && motion_clock_resolved(clock)) {
					clock->held = motion_clock_current(clock, now);
					clock->has_held = 1;
				}
				clock->pending = !clock->has_held;
				clock->timed = 0;
				clock->live = 0;
				clock->still = 0;
				clock->play_override = 1;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation synchronously held. */
				return 0;
			}
			if (operation == 8) {
				error = motion_clock_set_rate(clock, now, time);
				if (error != 0)
					return error;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: playback rate written. */
				return 0;
			}
			if (operation == 7) {
				/* Starts or seeks the clock from an explicit startTime without scheduling a pending play. */
				clock->cancelled = 0;
				clock->has_held = 0;
				clock->held = 0.0;
				/* On a progress timeline the start itself is given, as its time may not be known. */
				if (clock->timeline != NULL) {
					clock->start = time;
					time = motion_clock_run(clock, clock_now, time);
				} else {
					clock->start = clock_now - time;
				}
				clock->ahead = time;
				clock->pending = 0;
				clock->still = 0;
				clock->seeked = 0;
				if (clock->has_progress && isfinite(end_time) && time > end_time)
					clock->seeked = 1;
				ended = 0;
				if (clock->has_progress && time - clock->delay >= span - MOTION_SLACK)
					ended = 1;
				clock->timed = !ended;
				clock->live = !ended;
				clock->play_override = 2;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: animation startTime applied. */
				return 0;
			}
			return EINVAL;
		}
		if (record->channel == NULL)
			continue;
		for (kind = motion_mask_next(&record->runs, 0);
		     kind < MOTION_CHANNELS_ALL;
		     kind = motion_mask_next(&record->runs, kind + 1)) {
			run = record->channel[kind].run;
			if (run == NULL || run->serial != serial)
				continue;
			if (run->cancelled && operation == 0)
				return ENOENT;
			if (operation == 0) {
				current = motion_run_elapsed(run, now);
				if (elapsed != NULL)
					*elapsed = current;

				/* Succeeded: reported transition elapsed time. */
				return 0;
			}
			if (operation == 1) {
				if (run->cancelled)
					return 0;
				if (!run->has_held) {
					run->held = motion_run_elapsed(run, now);
					run->has_held = 1;
					run->pending = 1;
				}
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition paused. */
				return 0;
			}
			if (operation == 2) {
				was_cancelled = run->cancelled;
				run->cancelled = 0;
				if (was_cancelled) {
					run->ahead = 0.0;
					run->start = now;
					run->has_held = 0;
					run->held = 0.0;
					run->pending = 1;
				} else if (run->has_held) {
					run->ahead = run->held;
					run->start = now - run->ahead;
					run->has_held = 0;
					run->held = 0.0;
					run->pending = 1;
				}
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition playing. */
				return 0;
			}
			if (operation == 3) {
				was_cancelled = run->cancelled;
				run->cancelled = 0;
				if (was_cancelled) {
					run->has_held = 1;
					run->held = time;
					run->ahead = time;
					run->pending = 0;
				} else if (run->has_held) {
					run->held = time;
					run->pending = 0;
				} else {
					/* Seeking a running transition preserves any pending play task. */
					run->start = now - time;
					run->ahead = time;
				}
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition currentTime updated. */
				return 0;
			}
			if (operation == 4) {
				total = run->delay + run->duration;
				if (total < 0.0)
					total = 0.0;
				run->cancelled = 0;
				run->has_held = 0;
				run->held = 0.0;
				run->start = now - total;
				run->ahead = total;
				run->pending = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition finished. */
				return 0;
			}
			if (operation == 5) {
				if (!run->cancelled)
					motions->cancels++;
				run->cancelled = 1;
				run->has_held = 0;
				run->held = 0.0;
				run->ahead = 0.0;
				run->pending = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition cancelled. */
				return 0;
			}
			if (operation == 6) {
				/* Holds the transition at its current time without scheduling a pending pause. */
				if (run->cancelled)
					return 0;
				if (!run->has_held) {
					run->held = motion_run_elapsed(run, now);
					run->has_held = 1;
				}
				run->pending = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition synchronously held. */
				return 0;
			}
			if (operation == 7) {
				/* Starts or seeks the transition from an explicit startTime without scheduling a pending play. */
				run->cancelled = 0;
				run->has_held = 0;
				run->held = 0.0;
				run->start = now - time;
				run->ahead = time;
				run->pending = 0;
				motion_bump_revision(motions);
				dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
				dom_changes_mark_layout(&record->element->node);

				/* Succeeded: transition startTime applied. */
				return 0;
			}
			return EINVAL;
		}
	}
	return ENOENT;
}

/*
 * Populates from and to styles with the start and end values of the active transition
 * identified by serial, and writes its property name into *property.
 *
 * The caller supplies baseline styles (typically the element's current computed style)
 * so zoom, currentcolor, and border/outline styles match the element.
 */
int
css_motions_transition_endpoints(
	const struct css_motions *motions,
	uint32_t serial,
	struct css_style *from,
	struct css_style *to,
	const char **property)
{
	const struct motion_record *record;
	const struct motion_run *run;
	size_t index;
	int kind;
	int error;

	/* Rejects an empty table, an invalid serial, or missing outputs. */
	if (motions == NULL ||
	    serial == 0U ||
	    from == NULL ||
	    to == NULL ||
	    property == NULL)
		return ENOENT;

	/* Searches every active transition for the matching serial. */
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL || record->channel == NULL)
			continue;

		/* Scans the running channels of this element record. */
		for (kind = motion_mask_next(&record->runs, 0);
		     kind < MOTION_CHANNELS_ALL;
		     kind = motion_mask_next(&record->runs, kind + 1)) {
			run = record->channel[kind].run;
			if (run == NULL ||
			    run->cancelled ||
			    run->serial != serial)
				continue;

			/* Ensures both styles carry the element's zoom when the caller passed zeroed styles. */
			if (from->zoom_eff <= 0.0f)
				from->zoom_eff = record->zoom > 0.0f ? record->zoom : 1.0f;
			if (to->zoom_eff <= 0.0f)
				to->zoom_eff = record->zoom > 0.0f ? record->zoom : 1.0f;

			/* Writes the starting endpoint value into from. */
			error = motion_put(NULL, from, kind, &run->from);
			if (error != 0)
				return error;

			/* Writes the ending endpoint value into to. */
			error = motion_put(NULL, to, kind, &run->to);
			if (error != 0)
				return error;

			/* Succeeded: reports the transitioned property name and populated endpoints. */
			*property = motion_name(kind);
			return 0;
		}
	}

	/* No active transition matches serial. */
	return ENOENT;
}

/*
 * Notes a change of the cascade's value of a property the page's script moves (its number, below CSS_MOTION_SCRIPTS): the value
 * before it and how long its transition lasts from its start.  It starts at the next frame, as a transition of the table does.  Gives
 * ENOMEM, keeping nothing of it, when it cannot be kept.
 */
int
css_motions_script_change(
	struct css_motions *motions,
	struct dom_element *element,
	int property,
	const uint16_t *from,
	size_t length,
	double span)
{
	struct motion_record *record;
	struct motion_script *script;
	uint16_t *copy;

	if (property < 0 || property >= CSS_MOTION_SCRIPTS)
		return 0;
	copy = malloc((length != 0U ? length : 1U) * sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	if (length != 0U)
		memcpy(copy, from, length * sizeof(*copy));
	record = motion_find(motions, element);
	if (record == NULL) {
		record = motion_add(motions, element, CSS_PSEUDO_ELEMENT_NONE);
		if (record == NULL) {
			free(copy);
			return ENOMEM;
		}
	}
	script = &record->script[property];
	free(script->from);
	script->from = copy;
	script->from_length = length;
	script->start = motion_now(motions);
	script->span = span;
	script->pending = 1;
	motions->serial++;
	if (motions->serial == 0U)
		motions->serial = 1U;
	script->serial = motions->serial;
	return 0;
}

/* Ends the changes the table keeps of the properties of a mask (a bit each) of an element: their transitions are cancelled (the properties left its transition list). */
void
css_motions_script_cancel(
	struct css_motions *motions,
	const struct dom_element *element,
	int mask)
{
	struct motion_record *record;
	int index;

	if (motions == NULL || mask == 0)
		return;
	record = motion_find(motions, element);
	if (record == NULL)
		return;
	for (index = 0; index < CSS_MOTION_SCRIPTS; index++) {
		if ((mask & (1 << index)) != 0) {
			record->script[index].serial = 0U;
			record->script[index].pending = 0;
		}
	}
}

/*
 * Gives the last change the table keeps of a property the script moves of an element (css_motions_script_change), with the seconds its
 * transition has run by the time now (the caller's reading of the clock, which goes on between frames); 0 when it keeps none.
 */
int
css_motions_script_find(
	const struct css_motions *motions,
	const struct dom_element *element,
	int property,
	double now,
	uint32_t *serial,
	double *elapsed,
	const uint16_t **from,
	size_t *length)
{
	const struct motion_record *record;
	const struct motion_script *script;

	if (motions == NULL || property < 0 || property >= CSS_MOTION_SCRIPTS)
		return 0;
	record = motion_find(motions, element);
	if (record == NULL || record->script[property].serial == 0U)
		return 0;
	script = &record->script[property];
	*serial = script->serial;
	*elapsed = script->pending || now < script->start ? 0.0 : now - script->start;
	*from = script->from;
	*length = script->from_length;
	return 1;
}

/*
 * Tells the table what an element's animation (the index of its name) does to the style the cascade is computing (after
 * css_motions_animation_progress): the channels (a set of css_motion_channel's and the opacity's) it gives a
 * value now, and whether the values its keyframes give change over its time (moves 1: the page then asks for frames until
 * it ends or is paused), or change only where the layout does not look (2: they turn, and take the steps of
 * css_motions_mark).
 */
void
css_motions_animation_apply(
	struct css_motions *motions,
	const struct dom_element *element,
	int pseudo,
	int index,
	const struct css_motion_mask *mask,
	int moves)
{
	struct motion_record *record;
	struct motion_clock *clock;
	double now;
	int due;

	record = motion_find_pseudo(motions, element, pseudo);
	clock = motion_clock_at(record, index);
	if (clock == NULL)
		return;

	/* A script's animation asks for a frame each time while its time runs: the script may read or change it at any of them. */
	if (index >= CSS_ANIMATIONS)
		moves = 1;
	clock->live = clock->timed && (moves == 1 || clock->pending);
	clock->turns = moves == 2;

	/*
	 * Timed with no frames asked (past its delay), it stays at the time it shows now; it moves again when it asks for them, or at the
	 * table's next step when it turns (the first one that turns sets when that is).
	 */
	if (!clock->timed || moves == 1 || clock->pending) {
		clock->still = 0;
	} else if (!clock->still && clock->shown >= 0.0) {
		clock->still = 1;
		clock->still_at = clock->shown;
		now = motion_now(motions);
		due = css_turn_pace_due(motions->turn_at, now);
		if (clock->turns && due)
			motions->turn_at = css_turn_pace_next(&motions->turn_pace, now, now, 1);
	}

	/* The channels the element's animations give. */
	css_motion_mask_join(&record->anim_mask, mask);
}

/*
 * Tells the table that an animation of a pseudo-element gives a value of another property than its transform and those only
 * painted: its element is laid out again at each step of it (css_motions_pseudo_moves).
 */
void
css_motions_animation_unfollowed(
	struct css_motions *motions,
	const struct dom_element *element,
	int pseudo)
{
	struct motion_record *record;

	/* The record the animation's clock is in. */
	record = motion_find_pseudo(motions, element, pseudo);
	if (record != NULL)
		record->anim_unfollowed = 1;
}

/*
 * The animations and transitions that began since the last frame start at this one (the pending play of Web Animations): their
 * time runs from now.
 */
void
css_motions_start_pending(
	struct css_motions *motions)
{
	struct motion_record *record;
	struct motion_clock *clock;
	struct motion_run *run;
	double now;
	size_t index;
	int kind;
	int started;

	now = motion_now(motions);
	started = 0;
	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = motion_mask_next(&record->runs, 0); kind < MOTION_CHANNELS_ALL; kind = motion_mask_next(&record->runs, kind + 1)) {
			run = record->channel[kind].run;
			if (run != NULL && !run->cancelled && run->pending) {
				run->pending = 0;
				started = 1;
				if (!run->has_held)
					run->start = now - run->ahead;
			}
		}
		for (kind = 0; kind < record->custom_count; kind++) {
			run = record->customs[kind].run;
			if (run != NULL && run->pending) {
				run->pending = 0;
				started = 1;
				run->start = now - run->ahead;
			}
		}
		for (kind = 0; kind < CSS_MOTION_SCRIPTS; kind++) {
			if (record->script[kind].pending) {
				record->script[kind].pending = 0;
				record->script[kind].start = now;
				started = 1;
			}
		}
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (!clock->pending || !motion_clock_ticking(clock))
				continue;
			clock->pending = 0;
			started = 1;
			if (clock->has_held)
				continue;
			if (clock->timeline != NULL) {
				/* One whose start follows the range has it already. */
				if (!clock->timeline->aligned)
					clock->start = motion_clock_origin(clock, clock->timeline->percent, clock->ahead);
				continue;
			}
			clock->end += now - clock->ahead - clock->start;
			clock->start = now - clock->ahead;
		}
	}
	if (started)
		motion_bump_revision(motions);
}

/* How many animation clocks run along a scroll timeline. */
unsigned
css_motions_timelines(
	const struct css_motions *motions)
{
	return motions->timelines;
}

/* Has the count of clocks on scroll timelines told now and at each change. */
void
css_motions_watch_timelines(
	struct css_motions *motions,
	void (*changed)(void *context, unsigned count),
	void *context)
{
	motions->timelines_changed = changed;
	motions->timelines_context = context;
	motion_timelines_count(motions, 0);
}

/*
 * Gives an element's animation (the index of its name, after
 * css_motions_animation_names) the timeline its style asks for (NULL or
 * auto: the document's) and the edges of animation-range (NULL: normal).  A
 * new or changed timeline waits for a sample, and a changed range for the
 * timeline to be measured again.
 */
void
css_motions_animation_timeline(
	struct css_motions *motions,
	struct dom_element *element,
	int pseudo,
	int index,
	const struct css_timeline_use *use,
	const struct css_range_edge *start,
	const struct css_range_edge *end)
{
	struct css_timeline_state *state;
	struct motion_record *record;
	struct motion_clock *clock;
	int kept_start;
	int kept_end;

	record = motion_find_pseudo(motions, element, pseudo);
	clock = motion_clock_at(record, index);
	if (clock == NULL || clock->name == NULL)
		return;

	/* The clock keeps the range the style asks for, but for the edges a script wrote. */
	if ((clock->range_given & 1U) == 0U)
		motion_range_keep(&clock->range[0], start);
	if ((clock->range_given & 2U) == 0U)
		motion_range_keep(&clock->range[1], end);
	start = &clock->range[0];
	end = &clock->range[1];
	state = clock->timeline;
	if (use == NULL || use->kind == CSS_TIMELINE_AUTO) {
		if (state == NULL)
			return;

		/* It runs along the document's time again from the next frame. */
		free(state);
		clock->timeline = NULL;
		clock->start = motion_now(motions);
		clock->ahead = 0.0;
		clock->pending = 1;
		motion_timelines_count(motions, -1);
		motion_bump_revision(motions);
		return;
	}
	if (state != NULL && state->use.kind == use->kind && state->use.axis == use->axis && state->use.scroller == use->scroller &&
	    state->use.name == use->name && memcmp(state->use.inset, use->inset, sizeof(use->inset)) == 0) {
		kept_start = motion_range_same(&state->start, start);
		kept_end = motion_range_same(&state->end, end);
		if (kept_start && kept_end)
			return;

		/* Another range: the sample stands until the timeline is measured again, and gives the range in percent then. */
		motion_range_keep(&state->start, start);
		motion_range_keep(&state->end, end);
		state->laid_serial = 0;
		motion_bump_revision(motions);
		return;
	}

	/* A new timeline; without memory the animation keeps the document's time. */
	if (state == NULL) {
		state = malloc(sizeof(*state));
		if (state == NULL)
			return;
		clock->timeline = state;
		motion_timelines_count(motions, 1);
	}
	memset(state, 0, sizeof(*state));
	state->use = *use;
	motion_range_keep(&state->start, start);
	motion_range_keep(&state->end, end);
	state->range_end = 100.0;
	state->aligned = 1;
	state->number = ++motions->timeline_numbers;
	state->named = use->kind == CSS_TIMELINE_SCROLL ? 1 : (use->kind == CSS_TIMELINE_VIEW ? 2 : 0);
	state->axis = use->axis;
	motion_bump_revision(motions);
}

/*
 * Writes an edge (end nonzero: animation-range-end's) of the range of the CSS
 * animation of a serial, which the style no longer changes.  A sample taken
 * gives the new range and timing at once, so that a script reads them; the
 * next one measures again.  Gives ENOENT when no animation has the serial.
 */
int
css_motions_animation_range(
	struct css_motions *motions,
	uint32_t serial,
	int end,
	const struct css_range_edge *edge)
{
	struct css_timeline_state *state;
	struct motion_record *record;
	struct motion_clock *clock;
	size_t index;
	int kind;

	for (index = 0; serial != 0U && index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->name == NULL || clock->serial != serial)
				continue;
			motion_range_keep(&clock->range[end != 0], edge);
			clock->range_given |= (unsigned char)(end != 0 ? 2U : 1U);
			state = clock->timeline;
			if (state != NULL) {
				state->start = clock->range[0];
				state->end = clock->range[1];
				if (state->sampled) {
					state->range_start = css_timeline_edge(state, &state->start, 0);
					state->range_end = css_timeline_edge(state, &state->end, 1);
					motion_timeline_retime(clock);
				}
				state->laid_serial = 0;
			}
			motion_bump_revision(motions);
			dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
			dom_changes_mark_layout(&record->element->node);

			/* Succeeded: the edge is written. */
			return 0;
		}
	}

	/* No animation has the serial. */
	return ENOENT;
}

/* Tells whether a kept edge of animation-range is the one a style asks for (NULL: normal). */
static int
motion_range_same(
	const struct css_range_edge *kept,
	const struct css_range_edge *edge)
{
	/* No edge asked is normal, which has no offset. */
	if (edge == NULL)
		return kept->name == CSS_RANGE_NORMAL;
	if (kept->name != edge->name)
		return 0;
	if (edge->name == CSS_RANGE_NORMAL)
		return 1;

	/* The name's offset. */
	return kept->offset.unit == edge->offset.unit && kept->offset.value == edge->offset.value && kept->offset.offset == edge->offset.offset;
}

/* Keeps an edge of animation-range (NULL: normal). */
static void
motion_range_keep(
	struct css_range_edge *kept,
	const struct css_range_edge *edge)
{
	/* normal is all zeros. */
	memset(kept, 0, sizeof(*kept));
	if (edge != NULL)
		*kept = *edge;
}

/* Whether a new sample moves the parts of the timeline that the range names stand for. */
static int
motion_timeline_moved(
	const struct css_timeline_state *before,
	const struct css_timeline_state *after)
{
	int index;

	/* Whether it runs, and what of a scroll or view timeline it measures. */
	if (before->sampled != after->sampled || before->active != after->active || before->view != after->view)
		return 1;
	if (fabs(before->origin - after->origin) > 0.01 || fabs(before->range - after->range) > 0.01)
		return 1;
	if (fabs(before->port - after->port) > 0.01 || fabs(before->scroll_length - after->scroll_length) > 0.01)
		return 1;

	/* A view timeline's subject entering and leaving. */
	for (index = 0; index < 4; index++) {
		if (fabs(before->edge[index] - after->edge[index]) > 0.01)
			return 1;
	}

	/* Nothing moved. */
	return 0;
}

/*
 * What a clock on a scroll timeline would show at its sample now, or a held clock of a script at its time (as
 * css_motions_animation_progress shows it).
 */
static int
motion_timeline_shows(
	const struct motion_clock *clock)
{
	double time;
	double span;
	float progress;
	int phase;

	/* One with no time now shows nothing: a change when it showed a value. */
	if (!motion_clock_ticking(clock) && !clock->has_held)
		return clock->shown_phase != 0 ? 1 : 0;
	if (clock->has_held)
		time = clock->held;
	else
		time = motion_clock_run(clock, clock->timeline->percent, motion_timeline_start(clock));
	time -= clock->delay;
	span = motion_clock_span(clock);
	if (time < 0.0 && time >= -MOTION_SLACK)
		time = 0.0;
	progress = 0.0f;
	phase = motion_clock_show(clock, time, span, &progress);
	if (phase != clock->shown_phase || (phase != 0 && progress != clock->shown_progress))
		return phase + 1;
	return 0;
}

/*
 * Notes that an element's animations show other values: its style is
 * computed again.  A pseudo-element's style is computed as its element's
 * boxes are made: the element is laid out again, unless nothing but its
 * transform and what is only painted moves (and what it shows did not start
 * or stop, reshaped), which its box takes as the element's is painted again.
 */
static void
motion_record_note(
	struct motion_record *record,
	int reshaped)
{
	dom_note_change(&record->element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
	if (record->pseudo == CSS_PSEUDO_ELEMENT_NONE)
		return;
	if (!reshaped && motion_moves_only(record))
		dom_changes_mark_paint(&record->element->node);
	else
		dom_changes_mark_layout(&record->element->node);
}

/*
 * Samples the scroll timelines of the clocks.  A clock is measured on the
 * layout (its scroller, range and a view's subject) once an update, after it
 * (phase 1), when the layout is newer than the last measure, and takes a new
 * sample only when those changed; so one that its own animation moves steps
 * once an update and asks for no more.  Before the frame's callbacks (phase 0)
 * only one with no sample yet or a new range is measured, another just reads
 * where its scroller is.  After a layout a script forced (phase 2) one already
 * sampled takes the new sample only when it runs along something else or
 * starts or stops running, so that a script's questions do not step it.  A
 * clock whose values change marks its element, and sets *relayout after a
 * layout.
 */
void
css_motions_timelines_sample(
	struct css_motions *motions,
	int phase,
	css_timeline_measure_fn measure,
	void *context,
	uint32_t layout_serial,
	int *relayout)
{
	struct css_timeline_state measured;
	struct css_timeline_state *state;
	struct motion_record *record;
	struct motion_clock *clock;
	double position;
	size_t index;
	int shows;
	int ranged;
	int moved;
	int full;
	int kind;

	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			state = clock->timeline;
			if (state == NULL || clock->cancelled)
				continue;
			full = state->laid_serial != layout_serial;
			if (phase == 0 && state->sampled && state->laid_serial != 0U)
				full = 0;
			if (phase != 0 && !full)
				continue;
			measured = *state;
			position = 0.0;
			if (!measure(context, record->element, record->pseudo, &measured, full, &position))
				continue;
			measured.active = (measured.source != NULL || measured.document) && fabs(measured.range) > 0.01;

			/* The attachment range, on what was measured. */
			if (full) {
				measured.laid_serial = layout_serial;
				measured.range_start = css_timeline_edge(&measured, &measured.start, 0);
				measured.range_end = css_timeline_edge(&measured, &measured.end, 1);
			}
			ranged = fabs(measured.range_start - state->range_start) > MOTION_SLACK || fabs(measured.range_end - state->range_end) > MOTION_SLACK;

			/* A forced layout answers for what the clock runs along and whether it runs; the rest waits for the update. */
			if (phase == 2 && state->sampled && state->laid_serial != 0U && measured.active == state->active &&
			    measured.source == state->source && measured.document == state->document && measured.subject == state->subject)
				continue;

			/* Another scroller or subject is another timeline to a script. */
			if (measured.source != state->source || measured.document != state->document || measured.subject != state->subject ||
			    measured.named != state->named || measured.axis != state->axis) {
				measured.number = ++motions->timeline_numbers;
				motion_bump_revision(motions);
			}

			/* After a layout, a scroll alone waits for the next frame. */
			if (phase != 0 && state->sampled && !ranged && measured.active == state->active &&
			    measured.source == state->source && measured.document == state->document && measured.horizontal == state->horizontal &&
			    fabs(measured.origin - state->origin) <= 0.01 && fabs(measured.range - state->range) <= 0.01 &&
			    fabs(measured.edge[0] - state->edge[0]) <= 0.01 && fabs(measured.edge[1] - state->edge[1]) <= 0.01 &&
			    fabs(measured.edge[2] - state->edge[2]) <= 0.01 && fabs(measured.edge[3] - state->edge[3]) <= 0.01 &&
			    fabs(measured.port - state->port) <= 0.01) {
				*state = measured;
				continue;
			}
			measured.sampled = 1;
			measured.percent = 0.0;
			if (measured.active)
				measured.percent = (position - measured.origin) / measured.range * 100.0;

			/* A scroll() timeline ends where the scroller does; a view timeline goes on past its ends. */
			if (!measured.view)
				measured.percent = fmin(100.0, fmax(0.0, measured.percent));
			measured.limit = measured.view && (fabs(position) <= 0.5 || fabs(position) >= measured.scroll_length - 0.5);

			/* The keyframes with range names move with the subject and the scroller, whatever the value shown at once. */
			moved = 0;
			if (clock->ranged_keys)
				moved = motion_timeline_moved(state, &measured);
			*state = measured;

			/* A changed range times the animation anew, even where the value shown at once stays. */
			shows = motion_timeline_shows(clock);
			if (shows != 0 || ranged || moved) {
				motion_bump_revision(motions);
				motion_record_note(record, shows == 1 || clock->shown_phase == 0);
				if (relayout != NULL)
					*relayout = 1;
			}
		}
	}
}

/*
 * Gives the sample of the timeline that the keyframes with range names of an
 * element's animation (the index of its name) take their offsets on, and
 * notes that the animation has such keyframes.  Returns NULL while the
 * animation is on the document's time, or its timeline has no sample or is
 * inactive.
 */
const struct css_timeline_state *
css_motions_timeline_offsets(
	struct css_motions *motions,
	struct dom_element *element,
	int pseudo,
	int index)
{
	const struct css_timeline_state *state;
	struct motion_record *record;
	struct motion_clock *clock;

	record = motion_find_pseudo(motions, element, pseudo);
	clock = motion_clock_at(record, index);
	if (clock == NULL)
		return NULL;
	clock->ranged_keys = 1;
	state = clock->timeline;
	if (state == NULL || !state->sampled || !state->active)
		return NULL;
	return state;
}

/*
 * Gives the offset of a keyframe with a range name (a css_range_name and a
 * fraction of that part of the timeline) within the animation's range on a
 * sample: below 0 and past 1 outside it.  Returns 0 when the range has no
 * length, where the keyframe has no offset.
 */
int
css_timeline_keyframe_offset(
	const struct css_timeline_state *state,
	int range,
	float fraction,
	double *offset)
{
	struct css_range_edge edge;
	double length;
	double at;

	length = state->range_end - state->range_start;
	if (!(length > MOTION_SLACK))
		return 0;
	memset(&edge, 0, sizeof(edge));
	edge.name = (unsigned char)range;
	edge.offset.value = fraction * 100.0f;
	edge.offset.unit = CSS_UNIT_PERCENT;
	at = css_timeline_edge(state, &edge, 0);
	*offset = (at - state->range_start) / length;
	return 1;
}

/*
 * Appends to out (struct css_timeline_change) each clock on a progress timeline
 * whose phase or iteration is not the one told last, and takes it as told.  A
 * clock without a time keeps what it was told.  Gives ENOMEM when out cannot
 * grow.
 */
int
css_motions_timelines_changes(
	struct css_motions *motions,
	struct wb_vector *out)
{
	struct css_timeline_change change;
	struct motion_record *record;
	struct motion_clock *clock;
	double iteration;
	size_t index;
	int phase;
	int error;
	int kind;

	for (index = 0; index < motions->capacity; index++) {
		record = motions->slots[index];
		if (record == NULL)
			continue;
		for (kind = 0; kind < record->anim_count; kind++) {
			clock = &record->anim[kind];
			if (clock->timeline == NULL || clock->name == NULL || clock->cancelled || !clock->has_progress)
				continue;
			if (!motion_clock_ticking(clock) && !clock->has_held)
				continue;
			phase = motion_timeline_phase(clock, &iteration);
			if (phase == clock->told_phase && iteration == clock->told_iteration)
				continue;
			change.element = record->element;
			change.serial = clock->serial;
			change.phase = phase;
			change.iteration = iteration;
			error = wb_vector_push(out, &change);
			if (error != 0)
				return error;
			clock->told_phase = phase;
			clock->told_iteration = iteration;
		}
	}

	/* Succeeded: every change is listed. */
	return 0;
}

/* The index of an element's script animation of a number in its record; -1 for none. */
static int
motion_scripted_find(
	const struct motion_record *record,
	uint32_t id)
{
	int index;

	for (index = 0; record != NULL && index < record->scripted_count; index++) {
		if (record->scripted[index].id == id)
			return index;
	}
	return -1;
}

/*
 * Sets an element's script animation of a number (a new one goes in the order of the numbers; when the element has CSS_SCRIPTED already, the
 * one of the lowest number is let go): its keyframes (the table owns the sheet from now on, on a failure too), its timing,
 * the easing of its whole iteration, and its clock at the time current (seconds), which runs at the playback rate (negative
 * backwards; 0 is taken as 1) or is held there.  The element's style is computed again.  Gives ENOMEM when it cannot be kept.
 */
int
css_motions_scripted_set(
	struct css_motions *motions,
	struct dom_element *element,
	uint32_t id,
	struct css_sheet *sheet,
	const struct css_animation *timing,
	const char *easing,
	double current,
	double rate,
	int running)
{
	struct motion_record *record;
	struct motion_scripted *entry;
	struct motion_scripted *grown;
	double now;
	int index;
	int made;
	int at;

	record = motion_find(motions, element);
	made = record == NULL;
	if (made) {
		record = motion_add(motions, element, CSS_PSEUDO_ELEMENT_NONE);
		if (record == NULL) {
			css_sheet_destroy(sheet);
			return ENOMEM;
		}
	}

	/* The element lives while the record has any (see motion_record.held). */
	if (motion_hold(record, 1) != 0) {
		css_sheet_destroy(sheet);
		if (made)
			motion_remove_slot(motions, motion_find_slot(motions, element, CSS_PSEUDO_ELEMENT_NONE));
		return ENOMEM;
	}
	index = motion_scripted_find(record, id);
	if (index < 0) {
		/* A new one, kept in the order of the numbers; past the most an element keeps, the oldest (the lowest number) is let go. */
		if (record->scripted_count >= CSS_SCRIPTED) {
			css_sheet_destroy(record->scripted[0].sheet);
			record->scripted_count--;
			memmove(&record->scripted[0], &record->scripted[1], (size_t)record->scripted_count * sizeof(record->scripted[0]));
		}
		grown = realloc(record->scripted, (size_t)(record->scripted_count + 1) * sizeof(*grown));
		if (grown == NULL) {
			/* A record made for it alone keeps nothing (the element may be out of the document, where none would free it). */
			css_sheet_destroy(sheet);
			if (made)
				motion_remove_slot(motions, motion_find_slot(motions, element, CSS_PSEUDO_ELEMENT_NONE));
			return ENOMEM;
		}
		record->scripted = grown;
		for (at = record->scripted_count; at > 0 && record->scripted[at - 1].id > id; at--)
			record->scripted[at] = record->scripted[at - 1];
		index = at;
		memset(&record->scripted[index], 0, sizeof(record->scripted[index]));
		record->scripted[index].id = id;
		record->scripted_count++;
	} else {
		css_sheet_destroy(record->scripted[index].sheet);
	}
	entry = &record->scripted[index];
	entry->sheet = sheet;
	entry->timing = *timing;
	entry->timing.name = NULL;
	entry->timing.timing = NULL;
	entry->timing.paused = !running;
	entry->easing = NULL;
	if (easing != NULL && easing[0] != '\0' && strcmp(easing, "linear") != 0)
		entry->easing = css_timing_of(easing, strlen(easing));
	now = motion_now(motions);
	entry->clock.pending = 0;
	entry->clock.still = 0;
	entry->clock.rate = isfinite(rate) && rate != 0.0 ? rate : 1.0;
	entry->clock.start = now - current / entry->clock.rate;
	entry->clock.has_held = !running;
	entry->clock.held = running ? 0.0 : current;
	entry->clock.held_edge = 0;
	entry->clock.end = HUGE_VAL;
	entry->clock.live = running;
	record->document = element->node.document;
	element->animation_scripted = 1;
	dom_note_change(&element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
	return 0;
}

/*
 * Holds an element's script animation of a number at another time current (seconds), its progress timeline standing at its
 * boundary or not (edge); nothing else of it changes.  The element's style is computed again when it shows another value than
 * the computation before showed.  Gives whether it did.
 */
int
css_motions_scripted_time(
	struct css_motions *motions,
	struct dom_element *element,
	uint32_t id,
	double current,
	int edge)
{
	struct motion_record *record;
	struct motion_clock *clock;
	int changed;
	int index;

	record = motion_find(motions, element);
	index = motion_scripted_find(record, id);
	if (index < 0)
		return 0;
	clock = &record->scripted[index].clock;
	clock->held = current;
	clock->has_held = 1;
	clock->held_edge = edge;

	/* One no computation has shown yet is computed. */
	changed = !clock->has_progress || motion_timeline_shows(clock) != 0;
	if (!changed)
		return 0;
	motion_bump_revision(motions);
	dom_note_change(&element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
	return 1;
}

/*
 * Ends an element's script animation of a number (its style is computed again without it); gives whether it had one.  The record of
 * an element out of the document (or in another) that has no more goes too: no cascade would come to free it, and the element may be
 * freed after this.
 */
int
css_motions_scripted_remove(
	struct css_motions *motions,
	struct dom_element *element,
	uint32_t id)
{
	struct motion_record *record;
	int index;

	record = motion_find(motions, element);
	index = motion_scripted_find(record, id);
	if (index < 0)
		return 0;
	css_sheet_destroy(record->scripted[index].sheet);
	record->scripted_count--;
	memmove(&record->scripted[index], &record->scripted[index + 1], (size_t)(record->scripted_count - index) * sizeof(record->scripted[0]));
	if (record->scripted_count == 0) {
		element->animation_scripted = 0;
		(void)motion_hold(record, 0);
	}
	dom_note_change(&element->node, DOM_CHANGE_ANIMATION, NULL, NULL);
	if (record->scripted_count == 0 && (!dom_is_connected(&element->node) || element->node.document != record->document))
		motion_remove_slot(motions, motion_find_slot(motions, element, CSS_PSEUDO_ELEMENT_NONE));
	return 1;
}

/* How many script animations an element has. */
int
css_motions_scripted_count(
	const struct css_motions *motions,
	const struct dom_element *element)
{
	const struct motion_record *record;

	if (motions == NULL)
		return 0;
	record = motion_find(motions, element);
	return record != NULL ? record->scripted_count : 0;
}

/* The sheet of the keyframes of an element's script animation (the index of the ones it has), and its timing; NULL for none. */
const struct css_sheet *
css_motions_scripted_at(
	const struct css_motions *motions,
	const struct dom_element *element,
	int index,
	struct css_animation *timing)
{
	const struct motion_record *record;

	record = motion_find(motions, element);
	if (record == NULL || index < 0 || index >= record->scripted_count)
		return NULL;
	*timing = record->scripted[index].timing;
	return record->scripted[index].sheet;
}

/* Mixes the value a channel has in two styles at t (0 is a, 1 is b) into a style, as the engine's shared value; ENOMEM leaves it as it was. */
int
css_motion_style_mix(
	int channel,
	const struct css_style *a,
	const struct css_style *b,
	float t,
	struct css_intern *intern,
	struct css_calc_holder *holder,
	struct css_style *out)
{
	struct motion_buffer buffer;
	struct motion_value left;
	struct motion_value right;
	struct motion_value mixed;
	int error;

	buffer.path_data = NULL;
	buffer.tracks = NULL;
	memset(&buffer.room, 0, sizeof(buffer.room));
	buffer.room.zoom = a->zoom_eff;
	motion_get(a, channel, &left);
	motion_get(b, channel, &right);
	motion_mix(channel, &left, &right, t, a->color, holder, &mixed, &buffer);
	error = motion_put(intern, out, channel, &mixed);
	free(buffer.path_data);
	free(buffer.tracks);
	css_shape_room_free(&buffer.room);
	return error;
}

/*
 * Adds two lengths: alike units add their numbers, a pixel length and a percentage give a percentage with the pixels in
 * offset, a calculation among them gives a calculation.
 */
struct css_length
css_motion_length_add(
	const struct css_length *a,
	const struct css_length *b,
	struct css_calc_holder *holder)
{
	struct css_length out;

	if (a->unit == CSS_UNIT_CALC || a->unit == CSS_UNIT_CALC_MIX || b->unit == CSS_UNIT_CALC || b->unit == CSS_UNIT_CALC_MIX) {
		/* The value of a calculation is its entry, not a number to add: the sum is an entry too.  Where it cannot be kept, the upper length stands alone. */
		out = *b;
		(void)css_length_add_kept(a, &out, 1, holder);
		return out;
	}
	if (a->unit == b->unit) {
		out = *a;
		out.value = a->value + b->value;
		out.offset = a->offset + b->offset;
		return out;
	}
	if (a->unit == CSS_UNIT_PERCENT) {
		out = *a;
		out.offset = a->offset + b->value;
		return out;
	}
	out = *b;
	out.offset = b->offset + a->value;
	return out;
}

/* Whether the values two styles have of a channel mix smoothly (they switch at the half otherwise). */
int
css_motion_style_mixable(
	int channel,
	const struct css_style *a,
	const struct css_style *b)
{
	struct motion_value left;
	struct motion_value right;
	int smooth;

	motion_get(a, channel, &left);
	motion_get(b, channel, &right);
	smooth = motion_interpolable(channel, &left, &right);

	/* What the table says of the two. */
	return smooth;
}

/*
 * Composites the value a keyframe gives a channel in a style onto the value under it (the style before the keyframe applied):
 * accumulate 0 adds (the functions of transform after the ones under them, translations summed, scales multiplied), 1 accumulates
 * (matching functions' numbers summed, a scale as a + b - 1; lists that do not match are added).  The result is the engine's shared
 * value; ENOMEM leaves the keyframe's own value.
 */
int
css_motion_style_compose(
	int channel,
	int accumulate,
	const struct css_style *under,
	struct css_intern *intern,
	struct css_calc_holder *holder,
	struct css_style *value)
{
	struct css_transform_op buffer[CSS_TRANSFORMS];
	struct motion_value below;
	struct motion_value above;
	struct motion_value out;
	int kind;
	int index;
	int alike;

	motion_get(under, channel, &below);
	motion_get(value, channel, &above);
	out = above;
	switch (channel) {
	case CSS_MOTION_TRANSFORM:
		if (accumulate) {
			/* The functions pair as for a mix, and each pair adds what the two do. */
			out.count = css_transform_list_accumulate(below.ops, below.count, above.ops, above.count, holder, buffer);
		} else {
			if (below.count + above.count > CSS_TRANSFORMS)
				return 0;
			for (index = 0; index < below.count; index++)
				buffer[index] = below.ops[index];
			for (index = 0; index < above.count; index++)
				buffer[below.count + index] = above.ops[index];
			out.count = below.count + above.count;
		}
		out.ops = out.count > 0 ? buffer : NULL;
		out.set = below.set || above.set;
		break;
	case CSS_MOTION_TRANSLATE:
		out.own = below.own | above.own;
		out.translate[0] = css_motion_length_add(&below.translate[0], &above.translate[0], holder);
		out.translate[1] = css_motion_length_add(&below.translate[1], &above.translate[1], holder);
		out.translate_z = below.translate_z + above.translate_z;
		break;
	case CSS_MOTION_SCALE:
		out.own = below.own | above.own;
		for (index = 0; index < 3; index++)
			out.scale[index] = accumulate ? below.scale[index] + above.scale[index] - 1.0f : below.scale[index] * above.scale[index];
		break;
	default:
		kind = motion_field_kind(channel);
		if (kind == MOTION_FIELD_BORDER_IMAGE) {
			/* Side by side; where the sides do not all pair, the upper value stands alone. */
			alike = motion_image_alike(&below, &above, motion_fields[channel - MOTION_FIELD_FIRST].side);
			if (!alike)
				return 0;
			for (index = 0; index < 4; index++) {
				if (above.edges[index].unit == CSS_UNIT_NUMBER)
					out.edges[index].value = below.edges[index].value + above.edges[index].value;
				else if (above.edges[index].unit != CSS_UNIT_AUTO)
					out.edges[index] = css_motion_length_add(&below.edges[index], &above.edges[index], holder);
			}
			break;
		}
		if (kind == MOTION_FIELD_FONT_ADJUST) {
			/* Ratios of one measure add; otherwise the upper value stands alone. */
			if (below.keyword != above.keyword || above.keyword == CSS_FONT_ADJUST_NONE)
				return 0;
			out.number = below.number + above.number;
			break;
		}
		if (kind != MOTION_FIELD_ROTATE)
			return 0;

		/* The rotate property adds and accumulates alike; two nones stay none (none reads as zeros, a turn of no angle). */
		if (below.own == 0 && above.own == 0)
			return 0;
		out.own = CSS_OWN_ROTATE;
		css_rotation_add(below.turn, above.turn, out.turn);
		break;
	}
	return motion_put(intern, value, channel, &out);
}

/* Whether a channel has the same value in two styles. */
int
css_motion_style_equal(
	int channel,
	const struct css_style *a,
	const struct css_style *b)
{
	struct motion_value left;
	struct motion_value right;

	motion_get(a, channel, &left);
	motion_get(b, channel, &right);
	return motion_equal(channel, &left, &right);
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CSS: style sheets parsed into rules, selectors
 * matched against elements, and the cascade that gives every element its
 * computed style.
 *
 * The first pass covers the common case: type, class, id and attribute
 * selectors with the four combinators, the origins and specificity, the
 * inherited properties, and some thirty properties.  Names are atoms of
 * the document's heap, which live as long as the heap, so the style sheets
 * can keep them without being traced.
 */

#ifndef KEILAND_BROWSER_CSS_H
#define KEILAND_BROWSER_CSS_H

#include "dom/dom.h"

/* The four sides, in the order of the margin and padding shorthands. */
#define CSS_TOP 0
#define CSS_RIGHT 1
#define CSS_BOTTOM 2
#define CSS_LEFT 3

/* How many font families a computed style keeps. */
#define CSS_FAMILIES_MAX 8

/* The most media lists a sheet of the cascade is under (a <link>'s and its imports'). */
#define CSS_MEDIA_CHAIN_MAX 10

/* The most sources an @font-face rule keeps (the ones after are dropped). */
#define CSS_FONT_SOURCES 8

struct svg_filter_program;

/* The most filter functions a style keeps (the ones after are dropped). */
#define CSS_FILTERS 16

/* The kinds of filter function. */
enum css_filter_kind {
	CSS_FILTER_BLUR,
	CSS_FILTER_BRIGHTNESS,
	CSS_FILTER_CONTRAST,
	CSS_FILTER_GRAYSCALE,
	CSS_FILTER_HUE_ROTATE,
	CSS_FILTER_INVERT,
	CSS_FILTER_OPACITY,
	CSS_FILTER_SATURATE,
	CSS_FILTER_SEPIA,
	CSS_FILTER_DROP_SHADOW,
	CSS_FILTER_URL
};

/*
 * One filter function of a style: blur's amount is in pixels, hue-rotate's in degrees, the others' a number (1 is 100%);
 * drop-shadow's offsets, blur and color.
 */
struct css_filter {
	int kind;
	float amount;
	float dx;
	float dy;
	float blur;
	uint32_t color;
	const struct vm_string *url;
	/*
	 * The program of the <filter> a url() names, made for the box it is painted for (svg/svg-filter-program.h); a
	 * style's functions have none: only a display list's do, its own or its snapshot's.
	 */
	const struct svg_filter_program *program;
};

/* The most box shadows a style keeps (the ones after are dropped). */
#define CSS_SHADOWS 4

/* Reserved currentcolor encoding (no real color has it, alpha being zero), resolved against the text color. */
#define CSS_CURRENT_COLOR 0x00000001U

/* The corners of border-radius, in the order its shorthand lists them. */
#define CSS_TOP_LEFT 0
#define CSS_TOP_RIGHT 1
#define CSS_BOTTOM_RIGHT 2
#define CSS_BOTTOM_LEFT 3

/* The most tracks a grid template keeps (the ones after are dropped). */
#define CSS_TRACKS 10000

/* The most names one grid line keeps (the ones after are dropped). */
#define CSS_LINE_NAMES 8

/*
 * The pseudo-elements that make boxes, as numbers of the
 * cascade and as bits of a style's pseudo_elements.
 */
#define CSS_PSEUDO_ELEMENT_NONE 0
#define CSS_PSEUDO_ELEMENT_BEFORE 1
#define CSS_PSEUDO_ELEMENT_AFTER 2
#define CSS_PSEUDO_ELEMENT_OTHER 3
/* The view transition tree: ::view-transition and the group, image pair, old and new images of a name. */
#define CSS_PSEUDO_ELEMENT_VT_ROOT 4
#define CSS_PSEUDO_ELEMENT_VT_GROUP 5
#define CSS_PSEUDO_ELEMENT_VT_PAIR 6
#define CSS_PSEUDO_ELEMENT_VT_OLD 7
#define CSS_PSEUDO_ELEMENT_VT_NEW 8
/*
 * A view transition's pseudo-element of a name, as the motions know it: the kind (above) and the number of the name (0: ::view-transition),
 * which is above the kind so that the animations of two names, and of two transitions, are apart.
 */
#define CSS_PSEUDO_NAMED(pseudo, serial)	((pseudo) | (int)((serial) << 8))
#define CSS_PSEUDO_KIND(pseudo)		((pseudo) & 0xff)
/* The largest number of a name (it and the kind are a part of an event's number, which is a 32-bit integer with 4 bits more). */
#define CSS_PSEUDO_SERIAL_MAX		0x7ffffU
/* The box around a details element's content (everything but its first summary). */
#define CSS_PSEUDO_ELEMENT_DETAILS_CONTENT 9
/* The first letter and the first formatted line of a block container. */
#define CSS_PSEUDO_ELEMENT_FIRST_LETTER 10
#define CSS_PSEUDO_ELEMENT_FIRST_LINE 11
/* A list item's marker, whose style only scripts ask for (it makes no box of its own here). */
#define CSS_PSEUDO_ELEMENT_MARKER 12
/* The box drawn behind an element in the top layer (a modal dialog, an open popover), over the rest of the page. */
#define CSS_PSEUDO_ELEMENT_BACKDROP 13
/* The thumb and the track of a slider (<input type=range>): their styles are the slider's box's, and other elements have neither. */
#define CSS_PSEUDO_ELEMENT_SLIDER_THUMB 14
#define CSS_PSEUDO_ELEMENT_SLIDER_TRACK 15
/* The boxes inside a <progress> and a <meter>: the one around the bar, the bar, and the value in it (a meter's by how good it is). */
#define CSS_PSEUDO_ELEMENT_PROGRESS_INNER 16
#define CSS_PSEUDO_ELEMENT_PROGRESS_BAR 17
#define CSS_PSEUDO_ELEMENT_PROGRESS_VALUE 18
#define CSS_PSEUDO_ELEMENT_METER_INNER 19
#define CSS_PSEUDO_ELEMENT_METER_BAR 20
#define CSS_PSEUDO_ELEMENT_METER_OPTIMUM 21
#define CSS_PSEUDO_ELEMENT_METER_SUBOPTIMUM 22
#define CSS_PSEUDO_ELEMENT_METER_WORST 23
/* The hint an empty text field or textarea shows. */
#define CSS_PSEUDO_ELEMENT_PLACEHOLDER 24
/* The indicator of a date or time input, which opens its picker. */
#define CSS_PSEUDO_ELEMENT_CALENDAR_PICKER 25
/* The custom highlight of a name (::highlight()), which makes no box: a paint asks for its style. */
#define CSS_PSEUDO_ELEMENT_HIGHLIGHT 26
/* The selected text (::selection), which makes no box: a paint asks for its style, as a highlight's. */
#define CSS_PSEUDO_ELEMENT_SELECTION 27
/* The text a URL names (::target-text), which makes no box: a paint asks for its style, as a highlight's. */
#define CSS_PSEUDO_ELEMENT_TARGET_TEXT 28
/* What a highlight's style was given by its rules (css_style.highlight_declared). */
#define CSS_HIGHLIGHT_COLOR 0x01u
#define CSS_HIGHLIGHT_BACKGROUND 0x02u
#define CSS_HIGHLIGHT_DECORATION 0x04u
#define CSS_HIGHLIGHT_SHADOW 0x08u
#define CSS_HIGHLIGHT_STROKE 0x10u
#define CSS_HIGHLIGHT_FILL 0x20u
/* The color given is currentcolor, with no color of a highlight above: the paint takes that of the layer below. */
#define CSS_HIGHLIGHT_COLOR_CURRENT 0x40u
/* The places a view transition pseudo-element can have among its siblings (for :first-child, :last-child and :only-child). */
#define CSS_VT_FIRST 1
#define CSS_VT_LAST 2

/*
 * The units a length can have after the cascade: pixels, a percentage of
 * the containing block (resolved by the layout), or a keyword.
 */
enum css_unit {
	CSS_UNIT_PX,
	CSS_UNIT_PERCENT,
	CSS_UNIT_AUTO,
	CSS_UNIT_NONE,
	CSS_UNIT_NORMAL,
	CSS_UNIT_NUMBER,
	CSS_UNIT_MAX_CONTENT,
	CSS_UNIT_MIN_CONTENT,
	CSS_UNIT_FIT_CONTENT,
	CSS_UNIT_CONTENT,
	CSS_UNIT_STRETCH,
	/* A sum with anchor functions, in the style's anchor slot of the property (css_style.anchor). */
	CSS_UNIT_ANCHOR,
	/*
	 * A min(), max() or clamp() with a percentage, kept for the layout to measure: value is the number of its entry in the
	 * table of kept calculations, and offset what it is with the percentage taken as zero (its value where the whole is not known).
	 */
	CSS_UNIT_CALC,
	/*
	 * A value between two lengths of which one at least is a kept calculation, as a transition or an animation shows it: value
	 * is the number of an entry of CSS_CALC_KEPT_MIX, and offset the share of the way from its first argument to its second.
	 */
	CSS_UNIT_CALC_MIX
};

/* The most anchor functions in one value, and names in one anchor-name or anchor-scope. */
#define CSS_ANCHOR_TERMS	4
#define CSS_ANCHOR_MATH_ARGS	8

/* The functions a term of math is. */
enum css_anchor_math {
	CSS_ANCHOR_MATH_NONE,
	CSS_ANCHOR_MATH_MIN,
	CSS_ANCHOR_MATH_MAX,
	CSS_ANCHOR_MATH_CLAMP
};
#define CSS_ANCHOR_NAMES	8

/*
 * What an anchor() asks for (a side, a percentage along the axis, or the
 * side across or along the inset's own) and what an anchor-size() asks
 * for (from CSS_ANCHOR_WIDTH; CSS_ANCHOR_SIZE_DEFAULT is the property's
 * own axis).
 */
enum css_anchor_side {
	CSS_ANCHOR_TOP,
	CSS_ANCHOR_RIGHT,
	CSS_ANCHOR_BOTTOM,
	CSS_ANCHOR_LEFT,
	CSS_ANCHOR_START,
	CSS_ANCHOR_END,
	CSS_ANCHOR_SELF_START,
	CSS_ANCHOR_SELF_END,
	CSS_ANCHOR_CENTER,
	CSS_ANCHOR_PERCENT,
	CSS_ANCHOR_INSIDE,
	CSS_ANCHOR_OUTSIDE,
	CSS_ANCHOR_WIDTH,
	CSS_ANCHOR_HEIGHT,
	CSS_ANCHOR_BLOCK,
	CSS_ANCHOR_INLINE,
	CSS_ANCHOR_SELF_BLOCK,
	CSS_ANCHOR_SELF_INLINE,
	CSS_ANCHOR_SIZE_DEFAULT
};

/*
 * One anchor() or anchor-size(): the anchor's name (an atom; NULL for the
 * box's default anchor), what it asks for, the factor the sum gives it,
 * and its fallback (a length and a percentage) when it has one.
 */
struct css_anchor_expr;
struct css_anchor_query {
	struct vm_string *name;
	int side;
	float percent;
	float coef;
	int has_fallback;
	float fallback_px;
	float fallback_em;
	float fallback_rem;
	float fallback_percent;
	int fallback_has_percent;
	/* A fallback with anchor functions of its own (kept in the arena; the length fields above are then unused). */
	const struct css_anchor_expr *fallback_expr;
	/* A min(), max() or clamp() of sums (side is then -1): the arguments, kept in the arena; its value is the term's. */
	int math;
	int math_count;
	const struct css_anchor_expr *math_args;
};

/* A value with anchor functions: pixels (the relative lengths before the cascade), a percentage, and the functions times their factors. */
struct css_anchor_expr {
	float px;
	float em;
	float rem;
	float ex;
	float ch;
	float cap;
	float ic;
	float rex;
	float rcap;
	float rch;
	float ric;
	float lh;
	float rlh;
	float vw;
	float vh;
	float vi;
	float vb;
	float vmin;
	float vmax;
	float cqw;
	float cqh;
	float cqi;
	float cqb;
	float cqmin;
	float cqmax;
	float percent;
	int has_percent;
	int count;
	struct css_anchor_query terms[CSS_ANCHOR_TERMS];
};

/* The anchor names of anchor-name or anchor-scope (atoms). */
struct css_anchor_names {
	int count;
	struct vm_string *names[CSS_ANCHOR_NAMES];
};

/*
 * A computed length: a value and its unit.  A percentage may carry pixels
 * added to it (offset, from a calc() that mixes the two);
 * the layout resolves the percentage and adds them.
 */
struct css_length {
	float value;
	int unit;
	float offset;
};

/* A declared value (css/internal.h), which a gradient holds until the cascade computes it. */
struct css_value;

/*
 * The most entries of a gradient's stop list (its color stops and its
 * transition hints together; a stop with two positions is two entries), and
 * the directions of a linear gradient's "to" keywords (flags).
 */
#define CSS_GRADIENT_STOPS	32
#define CSS_GRADIENT_TOP	1
#define CSS_GRADIENT_RIGHT	2
#define CSS_GRADIENT_BOTTOM	4
#define CSS_GRADIENT_LEFT	8

/* How deep cross-fades of gradients are nested at most: one of two plain gradients is 1 deep. */
#define CSS_GRADIENT_FADES	8

/*
 * Where a color stop is: not given, in pixels, a percentage of the gradient
 * line, in ems (until the font size is known), an angle in degrees (a conic
 * gradient's stop), or a length that only one of pixels and percentage cannot
 * say (another unit or a math function).  Until the cascade computes it the
 * latter is a declared value; after that it is a computed length.
 */
enum css_gradient_unit {
	CSS_GRADIENT_AT_AUTO,
	CSS_GRADIENT_AT_PX,
	CSS_GRADIENT_AT_PERCENT,
	CSS_GRADIENT_AT_EM,
	CSS_GRADIENT_AT_DEGREES,
	CSS_GRADIENT_AT_LENGTH
};

/* The kinds of gradient: the three gradient functions, and a cross-fade of two gradients. */
enum css_gradient_kind {
	CSS_GRADIENT_LINEAR,
	CSS_GRADIENT_RADIAL,
	CSS_GRADIENT_CONIC,
	CSS_GRADIENT_CROSS_FADE
};

/*
 * How a radial gradient's ending shape is sized along one axis: by explicit
 * radii, or by the side or corner of the gradient box nearest or farthest
 * from the center.
 */
enum css_gradient_extent {
	CSS_GRADIENT_EXTENT_NONE,
	CSS_GRADIENT_CLOSEST_SIDE,
	CSS_GRADIENT_CLOSEST_CORNER,
	CSS_GRADIENT_FARTHEST_SIDE,
	CSS_GRADIENT_FARTHEST_CORNER
};

/*
 * What a position or a length of a gradient that pixels and a percentage alone
 * cannot say holds beside its value: the declared value until the cascade
 * computes it, then the unit and the offset of the computed length, whose value
 * is in the field beside this one.  It is all zero for every other position
 * and length, so that equal gradients keep equal bytes.
 */
union css_gradient_held {
	const struct css_value *declared;
	struct {
		int unit;
		float offset;
	} computed;
};

struct css_spaced_color;

/*
 * One entry of a gradient's stop list: a color stop, or (hint is 1) a
 * transition hint that sits between the two stops around it and has no
 * color.  The position of a hint is the place the transition is halfway.
 */
struct css_gradient_stop {
	uint32_t color;
	float position;
	int unit;
	int hint;
	/* CSS_GRADIENT_AT_LENGTH only; position is then the computed length's value. */
	union css_gradient_held held;
	/*
	 * A color written in a space of its own (color(), lab(), color-mix() and the like), which color rounds to 8 bits;
	 * NULL for a legacy color.  The engine shares one of equal contents, so that equal gradients keep equal bytes.
	 */
	const struct css_spaced_color *spaced;
};

/*
 * A length of a gradient's geometry as a sum: percent of the length it is
 * relative to, plus pixels, plus ems.  Parsing keeps the ems, and the cascade
 * turns them into pixels (ems 0 afterwards).  A length the sum cannot say
 * (another unit or a math function) is kept in place of the sum: kept is 1
 * and held is a declared calculation until the cascade computes it, then the
 * computed length, with its value in percent and the pixels and ems 0 (kept 0
 * again when that is pixels or a percentage alone).
 */
struct css_gradient_length {
	float percent;
	float pixels;
	float ems;
	int kept;
	union css_gradient_held held;
};

/* Flags describing how a -webkit- gradient was authored, for computed serialization. */
enum css_gradient_legacy_flag {
	CSS_GRADIENT_LEGACY_ANGLE = 1U << 0,
	CSS_GRADIENT_LEGACY_POS = 1U << 1,
	CSS_GRADIENT_LEGACY_SHAPE = 1U << 2,
	CSS_GRADIENT_LEGACY_CONTAIN = 1U << 3,
	CSS_GRADIENT_LEGACY_COVER = 1U << 4,
	CSS_GRADIENT_LEGACY_EXPLICIT_SIZE = 1U << 5,
	CSS_GRADIENT_LEGACY_POS_X_PCT = 1U << 6,
	CSS_GRADIENT_LEGACY_POS_Y_PCT = 1U << 7
};

/*
 * A gradient (CSS Images 3 and 4): linear, radial or conic, its geometry and
 * its stop list.  Only the fields of its kind are read.
 *
 * Linear: angle is in degrees (0 pointing up and turning clockwise), or
 * corner holds the sides of a "to" keyword (angle is 0 then).
 * Radial: circle is 1 for a circle and 0 for an ellipse; extent[0] and
 * extent[1] are a css_gradient_extent for the horizontal and vertical radius
 * (CSS_GRADIENT_EXTENT_NONE when the radius is explicit, then radius[0] and
 * radius[1] hold it; a circle uses extent[0] and radius[0] alone).
 * Conic: angle is the rotation in degrees.
 * Radial and conic: at is the center, x then y, from the gradient box's left
 * and top edges.
 * The stops of a conic gradient are in degrees (CSS_GRADIENT_AT_DEGREES) or
 * percentages of a turn; the others' are lengths or percentages.
 * Cross-fade: it has no stops (count is 0) and points to the two gradients it
 * mixes.
 */
struct css_gradient {
	int kind;
	float angle;
	unsigned corner;
	/* Whether the stops repeat along the line (repeating-*-gradient). */
	unsigned repeating;
	/* A -webkit- form: a linear one to a corner runs from the corner across to it rather than at the standard angle. */
	unsigned legacy;
	unsigned circle;
	unsigned extent[2];
	struct css_gradient_length radius[2];
	struct css_gradient_length at[2];
	unsigned count;
	/*
	 * The stops that were currentcolor before the cascade put the color in (bit n, the n-th stop): an element that inherits
	 * the gradient puts its own color in them.
	 */
	uint32_t current_stops;
	struct css_gradient_stop stops[CSS_GRADIENT_STOPS];
	/*
	 * The color space written for the colors between the stops (enum css_color_space) and, for a polar one, how the hue
	 * goes round (enum css_hue_method; 0, shorter, is the default); method is 1 when a space is written.  Without one,
	 * the stops give the space (css_gradient_space).
	 */
	int space;
	int hue;
	int method;
	/*
	 * How many bitmap pixels one pixel of the lengths the cascade kept is, for a bitmap smaller than the area it covers
	 * (0 means 1): the lengths that are only pixels are scaled themselves, the kept ones are scaled when they are read.
	 */
	float scale;
	/* Authoring flags for -webkit- gradients (enum css_gradient_legacy_flag). */
	unsigned legacy_flags;
	/* A cross-fade only: the two gradients mixed, the second's share (0 to 1), and how many cross-fades deep it is (1 for one of plain gradients). */
	const struct css_gradient *fade_from;
	const struct css_gradient *fade_to;
	float fade_share;
	unsigned fade_depth;
};

/*
 * Copies a gradient's color stops without its transition hints, for the
 * consumers that do not honor hints.  Returns the copy's stop count.
 */
unsigned css_gradient_color_stops(const struct css_gradient *gradient, struct css_gradient *stripped);
/* The computed length a position or a length of a gradient is, of its value and what it holds beside it. */
struct css_length css_gradient_held_length(float value, const union css_gradient_held *held);
/* Where a stop is in pixels along a gradient line of so many pixels (its unit is CSS_GRADIENT_AT_LENGTH). */
float css_gradient_stop_at(const struct css_gradient *gradient, const struct css_gradient_stop *stop, float line);
/* A length of a gradient's geometry in the pixels of its bitmap against a whole of so many pixels. */
float css_gradient_length_at(const struct css_gradient *gradient, const struct css_gradient_length *length, float whole);

/* The colors from one stop to the next in a ramp of css_gradient_ramp. */
#define CSS_GRADIENT_RAMP	256

/*
 * The colors between each two adjacent stops of a gradient (without hints) that mixes them in a space other than sRGB:
 * CSS_GRADIENT_RAMP colors (0xAARRGGBB) from one stop to the next for each pair, in the arena; *ramp is NULL when the
 * gradient mixes in sRGB, whose 8-bit channels are mixed as they are drawn.  0 or ENOMEM.
 */
int css_gradient_ramp(const struct css_gradient *gradient, struct wb_arena *arena, const uint32_t **ramp);

/* The space a gradient's colors mix in: the written one, or the default its stops give it (sRGB for legacy colors, else Oklab). */
int css_gradient_space(const struct css_gradient *gradient);
/* Writes a gradient's color interpolation method ("in oklab", "in hsl longer hue"); empty when it is the default. */
void css_gradient_method_text(const struct css_gradient *gradient, char *text, size_t size);

/* The most entries of position-try-fallbacks, and try-tactics (flip-block, flip-inline, flip-start, flip-x, flip-y) in one. */
#define CSS_TRY_ENTRIES	8
#define CSS_TRY_TACTICS	5

/* One entry of position-try-fallbacks: a position-area (area, -2 for none), or a @position-try name (an atom) and try-tactics in order. */
struct css_try_entry {
	struct vm_string *name;
	int tactics[CSS_TRY_TACTICS];
	int tactic_count;
	int area;
};

/* position-try-fallbacks' entries. */
struct css_try_list {
	int count;
	struct css_try_entry entries[CSS_TRY_ENTRIES];
};

/* The properties that can hold anchor functions: the slots of css_style.anchor. */
enum css_anchor_slot {
	CSS_ANCHOR_SLOT_TOP,
	CSS_ANCHOR_SLOT_RIGHT,
	CSS_ANCHOR_SLOT_BOTTOM,
	CSS_ANCHOR_SLOT_LEFT,
	CSS_ANCHOR_SLOT_WIDTH,
	CSS_ANCHOR_SLOT_HEIGHT,
	CSS_ANCHOR_SLOT_MIN_WIDTH,
	CSS_ANCHOR_SLOT_MIN_HEIGHT,
	CSS_ANCHOR_SLOT_MAX_WIDTH,
	CSS_ANCHOR_SLOT_MAX_HEIGHT,
	CSS_ANCHOR_SLOT_MARGIN_TOP,
	CSS_ANCHOR_SLOT_MARGIN_RIGHT,
	CSS_ANCHOR_SLOT_MARGIN_BOTTOM,
	CSS_ANCHOR_SLOT_MARGIN_LEFT,
	CSS_ANCHOR_SLOTS
};

/* The values of display. */
enum css_display {
	CSS_DISPLAY_INLINE,
	CSS_DISPLAY_BLOCK,
	CSS_DISPLAY_INLINE_BLOCK,
	CSS_DISPLAY_LIST_ITEM,
	CSS_DISPLAY_NONE,
	CSS_DISPLAY_TABLE,
	CSS_DISPLAY_TABLE_ROW,
	CSS_DISPLAY_TABLE_CELL,
	CSS_DISPLAY_FLEX,
	CSS_DISPLAY_CONTENTS,
	CSS_DISPLAY_GRID,
	CSS_DISPLAY_TABLE_ROW_GROUP,
	CSS_DISPLAY_TABLE_CAPTION,
	CSS_DISPLAY_INLINE_TABLE,
	CSS_DISPLAY_TABLE_COLUMN,
	CSS_DISPLAY_INLINE_GRID,
	CSS_DISPLAY_INLINE_FLEX,

	/* How many displays there are. */
	CSS_DISPLAYS
};

/*
 * The flag a parsed display value carries with block or list-item when its
 * inner type is flow-root; the cascade gives the rest as the display and
 * sets the style's display_root.
 */
#define CSS_DISPLAY_ROOT 0x100

/*
 * The flag a parsed display value carries with inline or inline-block when it
 * is also a list item (display: inline list-item, inline flow-root list-item);
 * the cascade gives the rest as the display and sets the style's display_item.
 * A block-level list item is CSS_DISPLAY_LIST_ITEM.
 */
#define CSS_DISPLAY_ITEM 0x1000

/*
 * The flags a parsed display value carries with inline or block when its
 * inner type is ruby (a ruby container), and with inline for ruby-text (an
 * annotation).  The cascade gives the rest as the display, so what is not
 * about ruby sees an inline box or a block, and sets the style's ruby.
 */
#define CSS_DISPLAY_RUBY 0x200
#define CSS_DISPLAY_RUBY_TEXT 0x400

/*
 * The flag a parsed display value carries with block or inline-block when it
 * is -webkit-box or -webkit-inline-box; the cascade gives the rest as the
 * display and sets the style's legacy_box.
 */
#define CSS_DISPLAY_LEGACY_BOX 0x800

/*
 * The flag a parsed display value carries with block or inline-block when
 * its inner type is math (the layout of MathML); the cascade gives the flow
 * display and keeps the flag as math.
 */
#define CSS_DISPLAY_MATH 0x8000

/* The values of math-style and math-shift: whether the parts of a formula are set in full (normal) or small or cramped (compact). */
enum css_math_style {
	CSS_MATH_STYLE_NORMAL,
	CSS_MATH_STYLE_COMPACT
};

/*
 * The flags a parsed display value carries with table-row-group when it is
 * table-header-group or table-footer-group; the cascade gives the rest as
 * the display and sets the style's table_group.
 */
#define CSS_DISPLAY_HEADER_GROUP 0x2000
#define CSS_DISPLAY_FOOTER_GROUP 0x4000

/* What a style's table_group says: which group of rows a table-row-group display is. */
enum css_table_group {
	CSS_TABLE_GROUP_BODY,
	CSS_TABLE_GROUP_HEADER,
	CSS_TABLE_GROUP_FOOTER
};

/* What a style's legacy_box says: whether the display was -webkit-box, and whether its -webkit-line-clamp applies. */
enum css_legacy_box {
	CSS_LEGACY_BOX_NONE,
	CSS_LEGACY_BOX_PLAIN,
	CSS_LEGACY_BOX_CLAMPS
};

/* The computed keywords of -webkit-box-orient (inline-axis is horizontal, block-axis is vertical). */
enum css_box_orient {
	CSS_BOX_ORIENT_HORIZONTAL,
	CSS_BOX_ORIENT_VERTICAL
};

/* What a style's ruby says of its box. */
enum css_ruby {
	CSS_RUBY_NONE,
	CSS_RUBY_CONTAINER,
	CSS_RUBY_TEXT
};

/* The values of ruby-position: the side of the base the annotation is on. */
enum css_ruby_position {
	CSS_RUBY_POSITION_OVER,
	CSS_RUBY_POSITION_UNDER
};

/*
 * The marks of text-emphasis-style (none first).  AUTO is filled or open
 * with no shape named: a dot in horizontal writing, a sesame in vertical.
 */
enum css_emphasis_mark {
	CSS_EMPHASIS_NONE,
	CSS_EMPHASIS_AUTO,
	CSS_EMPHASIS_DOT,
	CSS_EMPHASIS_CIRCLE,
	CSS_EMPHASIS_DOUBLE_CIRCLE,
	CSS_EMPHASIS_TRIANGLE,
	CSS_EMPHASIS_SESAME,
	CSS_EMPHASIS_STRING
};

/* The values of ruby-align: where the shorter of a base and its annotation leaves the room it has. */
enum css_ruby_align {
	CSS_RUBY_ALIGN_SPACE_AROUND,
	CSS_RUBY_ALIGN_START,
	CSS_RUBY_ALIGN_CENTER,
	CSS_RUBY_ALIGN_SPACE_BETWEEN
};

/* The values of ruby-overhang: what beside a ruby its annotation may reach over. */
enum css_ruby_overhang {
	CSS_RUBY_OVERHANG_AUTO,
	CSS_RUBY_OVERHANG_NONE,
	CSS_RUBY_OVERHANG_SPACES
};

/* The values of position. */
enum css_position {
	CSS_POSITION_STATIC,
	CSS_POSITION_RELATIVE,
	CSS_POSITION_ABSOLUTE,
	CSS_POSITION_FIXED,
	CSS_POSITION_STICKY
};

/* The values of float, and the sides clear clears (both is the two together). */
enum css_float {
	CSS_FLOAT_NONE,
	CSS_FLOAT_LEFT,
	CSS_FLOAT_RIGHT,
	CSS_CLEAR_BOTH
};

/*
 * The values of vertical-align: the baseline, the line box's
 * top or bottom, the middle (the parent's baseline plus half its
 * x-height), the parent's text top or bottom, the parent's subscript or
 * superscript position, the legacy baseline middle (the box's middle
 * aligned with the parent's baseline), or a length (vertical_offset:
 * pixels or a percentage of the line height) above the baseline.
 */
enum css_vertical_align {
	CSS_VALIGN_BASELINE,
	CSS_VALIGN_TOP,
	CSS_VALIGN_MIDDLE,
	CSS_VALIGN_BOTTOM,
	CSS_VALIGN_TEXT_TOP,
	CSS_VALIGN_TEXT_BOTTOM,
	CSS_VALIGN_SUB,
	CSS_VALIGN_SUPER,
	CSS_VALIGN_WEBKIT_BASELINE_MIDDLE,
	CSS_VALIGN_LENGTH
};

/*
 * The formats an @font-face source declares (format("...")), or unknown when it declares none; local tells a local() source,
 * which names a face of the system's fonts and is no URL.
 */
enum css_font_format {
	CSS_FONT_FORMAT_UNKNOWN,
	CSS_FONT_FORMAT_WOFF,
	CSS_FONT_FORMAT_WOFF2,
	CSS_FONT_FORMAT_TRUETYPE,
	CSS_FONT_FORMAT_OTHER,
	CSS_FONT_FORMAT_LOCAL
};

/* The kinds of grid track size: a length (or percentage), a share of the free space, or the content's. */
enum css_track_kind {
	CSS_TRACK_LENGTH,
	CSS_TRACK_FR,
	CSS_TRACK_AUTO
};

/* Retains the lower-bound sizing rule of minmax() through parsing and cascade. */
enum css_track_minimum_rule {
	CSS_TRACK_MINIMUM_NONE,
	CSS_TRACK_MINIMUM_LENGTH,
	CSS_TRACK_MINIMUM_AUTO,
	CSS_TRACK_MINIMUM_MIN_CONTENT,
	CSS_TRACK_MINIMUM_MAX_CONTENT
};

/* Retains intrinsic maxima and computed fit bounds without replacing the coarse native sizing kind. */
enum css_track_maximum_rule {
	CSS_TRACK_MAXIMUM_DEFAULT,
	CSS_TRACK_MAXIMUM_MIN_CONTENT,
	CSS_TRACK_MAXIMUM_MAX_CONTENT,
	CSS_TRACK_MAXIMUM_FIT_CONTENT
};

/* The values of container-type: not a container, a container of its width, or of both sizes. */
enum css_container_type {
	CSS_CONTAINER_NORMAL,
	CSS_CONTAINER_INLINE_SIZE,
	CSS_CONTAINER_SIZE
};

/* The values of direction: the inline base direction. */
enum css_direction {
	CSS_DIRECTION_LTR,
	CSS_DIRECTION_RTL
};

/* The values of unicode-bidi (embed and bidi-override are kept as written, laid out as normal). */
enum css_unicode_bidi {
	CSS_UNICODE_BIDI_NORMAL,
	CSS_UNICODE_BIDI_EMBED,
	CSS_UNICODE_BIDI_ISOLATE,
	CSS_UNICODE_BIDI_BIDI_OVERRIDE,
	CSS_UNICODE_BIDI_ISOLATE_OVERRIDE,
	CSS_UNICODE_BIDI_PLAINTEXT
};

/* Physical direction of the inline axis. Other vertical modes are not yet laid out. */
enum css_writing_mode {
	CSS_WRITING_HORIZONTAL_TB,
	CSS_WRITING_VERTICAL_LR,
	CSS_WRITING_VERTICAL_RL
};

/* Whether pairs of glyphs are moved together or apart (font-kerning). */
enum css_font_kerning {
	CSS_FONT_KERNING_AUTO,
	CSS_FONT_KERNING_NORMAL,
	CSS_FONT_KERNING_NONE
};

/*
 * Which letters are drawn as small capitals (font-variant-caps).  The first
 * two are the values computed.c's font shorthand compares against.
 */
enum css_font_caps {
	CSS_FONT_CAPS_NORMAL,
	CSS_FONT_CAPS_SMALL,
	CSS_FONT_CAPS_ALL_SMALL,
	CSS_FONT_CAPS_PETITE,
	CSS_FONT_CAPS_ALL_PETITE,
	CSS_FONT_CAPS_UNICASE,
	CSS_FONT_CAPS_TITLING
};

/*
 * The parts of font-variant, in the order the shorthand writes them, and all
 * of them (the shorthand itself); css_font_variant_write takes one.
 */
enum css_font_variant_part {
	CSS_FONT_VARIANT_LIGATURES,
	CSS_FONT_VARIANT_CAPS,
	CSS_FONT_VARIANT_ALTERNATES,
	CSS_FONT_VARIANT_NUMERIC,
	CSS_FONT_VARIANT_EAST_ASIAN,
	CSS_FONT_VARIANT_POSITION,
	CSS_FONT_VARIANT_EMOJI,
	CSS_FONT_VARIANT_ALL
};

/*
 * css_style keeps each of these longhands as the bits of its words (0 is
 * normal): two bits for each group of two opposite words, one for a word
 * alone.  These are the bits a reader outside the parser asks about.
 */
#define CSS_FONT_LIGATURES_NONE		0x100U	/* font-variant-ligatures: none */
#define CSS_FONT_EAST_ASIAN_WIDTHS	0x18U	/* font-variant-east-asian's width words */
#define CSS_FONT_EAST_ASIAN_PROPORTIONAL	0x10U	/* proportional-width */
#define CSS_FONT_ALTERNATES_OTHER	0x2U	/* a function of font-variant-alternates */

/* How glyphs are oriented in a vertical writing mode. */
enum css_text_orientation {
	CSS_TEXT_ORIENTATION_MIXED,
	CSS_TEXT_ORIENTATION_UPRIGHT,
	CSS_TEXT_ORIENTATION_SIDEWAYS
};

/* text-combine-upright (inherited): whether the text of a vertical line stands side by side in the room of one character. */
enum css_text_combine {
	CSS_TEXT_COMBINE_NONE,
	CSS_TEXT_COMBINE_ALL
};

/* The values of overflow-x and overflow-y. */
enum css_overflow {
	CSS_OVERFLOW_VISIBLE,
	CSS_OVERFLOW_HIDDEN,
	CSS_OVERFLOW_CLIP,
	CSS_OVERFLOW_SCROLL,
	CSS_OVERFLOW_AUTO
};

/* The values of text-align. */
enum css_text_align {
	CSS_TEXT_ALIGN_START,
	CSS_TEXT_ALIGN_LEFT,
	CSS_TEXT_ALIGN_RIGHT,
	CSS_TEXT_ALIGN_CENTER,
	CSS_TEXT_ALIGN_JUSTIFY,
	CSS_TEXT_ALIGN_END,
	CSS_TEXT_ALIGN_WEBKIT_LEFT,
	CSS_TEXT_ALIGN_WEBKIT_RIGHT,
	CSS_TEXT_ALIGN_WEBKIT_CENTER,
	/* The heading cell of a table (the user agent's): the centre, unless an alignment is inherited. */
	CSS_TEXT_ALIGN_INTERNAL_CENTER,
	/* text-align-last's alone: the last line takes text-align's. */
	CSS_TEXT_ALIGN_AUTO
};

/* The predefined cursor selected by computed style; images are not stored here. */
enum css_cursor {
	CSS_CURSOR_AUTO,
	CSS_CURSOR_DEFAULT,
	CSS_CURSOR_NONE,
	CSS_CURSOR_CONTEXT_MENU,
	CSS_CURSOR_HELP,
	CSS_CURSOR_POINTER,
	CSS_CURSOR_PROGRESS,
	CSS_CURSOR_WAIT,
	CSS_CURSOR_CELL,
	CSS_CURSOR_CROSSHAIR,
	CSS_CURSOR_TEXT,
	CSS_CURSOR_VERTICAL_TEXT,
	CSS_CURSOR_ALIAS,
	CSS_CURSOR_COPY,
	CSS_CURSOR_MOVE,
	CSS_CURSOR_NO_DROP,
	CSS_CURSOR_NOT_ALLOWED,
	CSS_CURSOR_E_RESIZE,
	CSS_CURSOR_N_RESIZE,
	CSS_CURSOR_NE_RESIZE,
	CSS_CURSOR_NW_RESIZE,
	CSS_CURSOR_S_RESIZE,
	CSS_CURSOR_SE_RESIZE,
	CSS_CURSOR_SW_RESIZE,
	CSS_CURSOR_W_RESIZE,
	CSS_CURSOR_EW_RESIZE,
	CSS_CURSOR_NS_RESIZE,
	CSS_CURSOR_NESW_RESIZE,
	CSS_CURSOR_NWSE_RESIZE,
	CSS_CURSOR_COL_RESIZE,
	CSS_CURSOR_ROW_RESIZE,
	CSS_CURSOR_ALL_SCROLL,
	CSS_CURSOR_GRAB,
	CSS_CURSOR_GRABBING,
	CSS_CURSOR_ZOOM_IN,
	CSS_CURSOR_ZOOM_OUT
};

/* The keywords of pointer-events: only none keeps a box from the pointer, the others say which paints of an SVG shape take it. */
enum css_pointer {
	CSS_POINTER_AUTO,
	CSS_POINTER_NONE,
	CSS_POINTER_VISIBLE_PAINTED,
	CSS_POINTER_VISIBLE_FILL,
	CSS_POINTER_VISIBLE_STROKE,
	CSS_POINTER_VISIBLE,
	CSS_POINTER_PAINTED,
	CSS_POINTER_FILL,
	CSS_POINTER_STROKE,
	CSS_POINTER_ALL,
	CSS_POINTER_BOUNDING_BOX
};

/* The keywords of user-select (the computed value: a selection leaves out only what is none and is not edited, and takes auto as it takes text). */
enum css_user_select {
	CSS_USER_SELECT_AUTO,
	CSS_USER_SELECT_TEXT,
	CSS_USER_SELECT_NONE,
	CSS_USER_SELECT_ALL
};

/*
 * The keywords of transform-box: the box an SVG element's transform-origin and percentages are measured in.  Any but the
 * view box is taken as the element's bounding box.
 */
enum css_transform_box {
	CSS_TRANSFORM_BOX_VIEW,
	CSS_TRANSFORM_BOX_CONTENT,
	CSS_TRANSFORM_BOX_BORDER,
	CSS_TRANSFORM_BOX_FILL,
	CSS_TRANSFORM_BOX_STROKE
};

/* The keywords of object-fit. */
enum css_object_fit {
	CSS_OBJECT_FIT_FILL,
	CSS_OBJECT_FIT_CONTAIN,
	CSS_OBJECT_FIT_COVER,
	CSS_OBJECT_FIT_NONE,
	CSS_OBJECT_FIT_SCALE_DOWN
};

/* The keywords of overflow-anchor. */
enum css_overflow_anchor {
	CSS_OVERFLOW_ANCHOR_AUTO,
	CSS_OVERFLOW_ANCHOR_NONE
};

/* The four CSS2 text-transform computed keywords retained by each native style. */
enum css_text_transform {
	CSS_TEXT_TRANSFORM_NONE,
	CSS_TEXT_TRANSFORM_CAPITALIZE,
	CSS_TEXT_TRANSFORM_UPPERCASE,
	CSS_TEXT_TRANSFORM_LOWERCASE,
	/* MathML's math-auto: a text of one letter is written in mathematical italic. */
	CSS_TEXT_TRANSFORM_MATH_AUTO
};

/* What a fill or stroke paints: nothing, a color, or currentcolor (kept as such, so that each element resolves it against its own color). */
enum css_paint_kind {
	CSS_PAINT_NONE,
	CSS_PAINT_COLOR,
	CSS_PAINT_CURRENT
};

/* The computed keywords of text-overflow retained by each native style. */
enum css_text_overflow {
	CSS_TEXT_OVERFLOW_CLIP,
	CSS_TEXT_OVERFLOW_ELLIPSIS
};

/* The computed keywords of appearance: a control drawn by the theme, none (drawn by its CSS alone), or a menu's button (its frame is its CSS's, its arrow the theme's). */
enum css_appearance {
	CSS_APPEARANCE_AUTO,
	CSS_APPEARANCE_NONE,
	CSS_APPEARANCE_MENULIST_BUTTON
};

/* field-sizing: a control of its own size, or one as large as what it shows. */
enum css_field_sizing {
	CSS_FIELD_SIZING_FIXED,
	CSS_FIELD_SIZING_CONTENT
};

/* The computed keywords of word-break retained by each native style. */
enum css_word_break {
	CSS_WORD_BREAK_NORMAL,
	CSS_WORD_BREAK_BREAK_ALL,
	CSS_WORD_BREAK_KEEP_ALL,
	CSS_WORD_BREAK_BREAK_WORD,
	CSS_WORD_BREAK_AUTO_PHRASE
};

/* The computed keywords of line-break retained by each native style. */
enum css_line_break {
	CSS_LINE_BREAK_AUTO,
	CSS_LINE_BREAK_LOOSE,
	CSS_LINE_BREAK_NORMAL,
	CSS_LINE_BREAK_STRICT,
	CSS_LINE_BREAK_ANYWHERE
};

/*
 * The computed keywords of hyphens.  There is no hyphenation dictionary, so
 * auto breaks a word only where manual does: at its soft hyphens.
 */
enum css_hyphens {
	CSS_HYPHENS_NONE,
	CSS_HYPHENS_MANUAL,
	CSS_HYPHENS_AUTO
};

/* The computed keywords of overflow-wrap (and its alias word-wrap) retained by each native style. */
enum css_overflow_wrap {
	CSS_OVERFLOW_WRAP_NORMAL,
	CSS_OVERFLOW_WRAP_BREAK_WORD,
	CSS_OVERFLOW_WRAP_ANYWHERE
};

/* Lines recorded by text-decoration-line; the four ordinary lines may combine. */
enum css_decoration_line {
	CSS_DECORATION_UNDERLINE = 1,
	CSS_DECORATION_OVERLINE = 2,
	CSS_DECORATION_LINE_THROUGH = 4,
	CSS_DECORATION_BLINK = 8,
	CSS_DECORATION_SPELLING_ERROR = 16,
	CSS_DECORATION_GRAMMAR_ERROR = 32
};

/* Computed keywords of the text decoration longhands. */
enum css_decoration_style {
	CSS_DECORATION_SOLID,
	CSS_DECORATION_DOUBLE,
	CSS_DECORATION_DOTTED,
	CSS_DECORATION_DASHED,
	CSS_DECORATION_WAVY
};

enum css_decoration_skip_ink {
	CSS_DECORATION_SKIP_AUTO,
	CSS_DECORATION_SKIP_NONE,
	CSS_DECORATION_SKIP_ALL
};

/*
 * The values of white-space: how white space collapses (white-space-collapse, the low two bits) and whether lines
 * are kept from wrapping (text-wrap-mode: nowrap, the bit above them).
 */
enum css_white_space {
	CSS_WHITE_SPACE_NORMAL = 0,
	CSS_WHITE_SPACE_PRE_WRAP = 1,
	CSS_WHITE_SPACE_PRE_LINE = 2,
	CSS_WHITE_SPACE_BREAK_SPACES = 3,
	CSS_WHITE_SPACE_NOWRAP = 4,
	CSS_WHITE_SPACE_PRE = 5,
	CSS_WHITE_SPACE_PRE_LINE_NOWRAP = 6,
	CSS_WHITE_SPACE_BREAK_SPACES_NOWRAP = 7
};

/* The two parts of a white-space value. */
#define CSS_WHITE_SPACE_COLLAPSE_MASK	3

/* The bits of text-box-trim: the edges of a block's text that are trimmed. */
enum css_text_box_trim {
	CSS_TEXT_BOX_TRIM_NONE = 0,
	CSS_TEXT_BOX_TRIM_START = 1,
	CSS_TEXT_BOX_TRIM_END = 2,
	CSS_TEXT_BOX_TRIM_BOTH = 3
};

/*
 * The metrics text-box-edge names.  A style keeps the one over the text and
 * the one under it (both auto for auto), and css_text_box_edge_pair packs them.
 */
enum css_text_box_edge {
	CSS_TEXT_BOX_EDGE_AUTO,
	CSS_TEXT_BOX_EDGE_TEXT,
	CSS_TEXT_BOX_EDGE_CAP,
	CSS_TEXT_BOX_EDGE_EX,
	CSS_TEXT_BOX_EDGE_ALPHABETIC
};

/* text-box-edge as one number: the metric over the text in the low bits, the one under it above them. */
#define CSS_TEXT_BOX_EDGE_PAIR(over, under)	((over) | ((under) << 4))
#define CSS_TEXT_BOX_EDGE_OVER(pair)		((pair) & 0xf)
#define CSS_TEXT_BOX_EDGE_UNDER(pair)		((pair) >> 4)

/* The values of text-wrap-style. */
enum css_text_wrap_style {
	CSS_TEXT_WRAP_STYLE_AUTO,
	CSS_TEXT_WRAP_STYLE_BALANCE,
	CSS_TEXT_WRAP_STYLE_STABLE,
	CSS_TEXT_WRAP_STYLE_PRETTY
};

/* The values of text-spacing-trim: how runs of full-width punctuation close up. */
enum css_text_spacing_trim {
	CSS_TEXT_SPACING_TRIM_NORMAL,
	CSS_TEXT_SPACING_TRIM_SPACE_ALL,
	CSS_TEXT_SPACING_TRIM_SPACE_FIRST,
	CSS_TEXT_SPACING_TRIM_TRIM_START
};

/*
 * The properties whose value is one keyword that a page may ask for and read
 * back (css_style.hints): what a kept style holds is the keyword's number, 0
 * for the initial one.  The order is the one of CSS_PROP_RESIZE and the
 * properties after it.
 */
enum css_hint {
	CSS_HINT_RESIZE,
	CSS_HINT_TEXT_RENDERING,
	CSS_HINT_PRINT_COLOR_ADJUST,
	CSS_HINT_FONT_SMOOTHING,
	CSS_HINT_FORCED_COLOR_ADJUST,
	CSS_HINT_EMPTY_CELLS,
	CSS_HINT_COUNT
};

/* The values of resize, as computed: auto computes to both. */
enum css_resize {
	CSS_RESIZE_NONE,
	CSS_RESIZE_BOTH,
	CSS_RESIZE_HORIZONTAL,
	CSS_RESIZE_VERTICAL,
	CSS_RESIZE_BLOCK,
	CSS_RESIZE_INLINE,
	CSS_RESIZE_AUTO
};

/* The values of empty-cells: whether an empty table cell draws its borders and background. */
enum css_empty_cells {
	CSS_EMPTY_CELLS_SHOW,
	CSS_EMPTY_CELLS_HIDE
};

/* Tells whether a white-space value keeps white space as written. */
static inline int
css_white_space_preserves(
	int white_space)
{
	int collapse;

	collapse = white_space & CSS_WHITE_SPACE_COLLAPSE_MASK;
	return collapse == CSS_WHITE_SPACE_PRE_WRAP || collapse == CSS_WHITE_SPACE_BREAK_SPACES;
}

/* Tells whether a white-space value breaks lines at line feeds. */
static inline int
css_white_space_breaks(
	int white_space)
{
	return (white_space & CSS_WHITE_SPACE_COLLAPSE_MASK) != 0;
}

/* Tells whether a white-space value lets lines wrap. */
static inline int
css_white_space_wraps(
	int white_space)
{
	return (white_space & CSS_WHITE_SPACE_NOWRAP) == 0;
}

/*
 * The values of border-style this pass tells apart (each style is drawn as itself, except that a rounded
 * border is drawn as one ring when its sides do not all divide into the same number of bands, or are
 * dotted or dashed beside others (a double beside a solid, a double under 3 pixels beside a wider one, a
 * groove of 1 pixel beside a thicker one, a dashed beside a solid), and a form control whose borders
 * are all inset or outset, as the user agent's sheet gives it, is drawn
 * the way the platform draws such a control).  Hidden is kept apart from none only for its computed
 * value: it is laid out and drawn as none (no width), and collapsed table borders do not resolve it yet.
 */
enum css_border_style {
	CSS_BORDER_NONE,
	CSS_BORDER_SOLID,
	CSS_BORDER_DASHED,
	CSS_BORDER_DOTTED,
	CSS_BORDER_DOUBLE,
	CSS_BORDER_INSET,
	CSS_BORDER_OUTSET,
	CSS_BORDER_GROOVE,
	CSS_BORDER_RIDGE,
	CSS_BORDER_HIDDEN
};

/* The values of box-sizing: what width and height size. */
enum css_box_sizing {
	CSS_BOX_SIZING_CONTENT,
	CSS_BOX_SIZING_BORDER
};

/* The values of box-decoration-break: whether a box split across lines keeps one border and padding (slice) or repeats them on every fragment (clone). */
enum css_box_decoration_break {
	CSS_BOX_DECORATION_SLICE,
	CSS_BOX_DECORATION_CLONE
};

/* The values of list-style-type. */
enum css_list_style {
	CSS_LIST_DISC,
	CSS_LIST_CIRCLE,
	CSS_LIST_SQUARE,
	CSS_LIST_DECIMAL,
	CSS_LIST_NONE,
	CSS_LIST_DISCLOSURE_CLOSED,
	CSS_LIST_DISCLOSURE_OPEN,
	CSS_LIST_STRING,		/* The characters of list_style_text. */
	CSS_LIST_NAMED,			/* A counter style this engine has not, named by list_style_text: numbered in decimals. */
	/* The numbered ones but for decimal: CSS_LIST_NUMBERED and the place of the name in css_counter_style_names. */
	CSS_LIST_NUMBERED
};

/* The values of background-repeat (the two axes together). */
enum css_background_repeat {
	CSS_REPEAT_BOTH,
	CSS_REPEAT_X,
	CSS_REPEAT_Y,
	CSS_REPEAT_NONE
};

/* Single-axis written repeat keywords (packed into repeat_axes without altering paint's css_background_repeat). */
enum css_repeat_axis {
	CSS_REPEAT_AXIS_REPEAT = 0,
	CSS_REPEAT_AXIS_SPACE = 1,
	CSS_REPEAT_AXIS_ROUND = 2,
	CSS_REPEAT_AXIS_NO_REPEAT = 3
};

#define CSS_REPEAT_AXES(across, down)	(((across) << 2) | (down))
#define CSS_REPEAT_AXES_X(code)		(((code) >> 2) & 3)
#define CSS_REPEAT_AXES_Y(code)		((code) & 3)

/* The box a layer of a background is placed in (background-origin); the padding box unless the style says so. */
enum css_background_origin {
	CSS_BACKGROUND_ORIGIN_PADDING,
	CSS_BACKGROUND_ORIGIN_BORDER,
	CSS_BACKGROUND_ORIGIN_CONTENT
};

/* The values of background-attachment that affect painting. */
enum css_background_attachment {
	CSS_BACKGROUND_SCROLL,
	CSS_BACKGROUND_FIXED,
	CSS_BACKGROUND_LOCAL
};

/*
 * The keywords of background-size (a size of lengths is none of them);
 * numbered past the units, as the declared width's keyword carries them.
 */
enum css_background_size {
	CSS_BACKGROUND_SIZE_LENGTHS = 0,
	CSS_BACKGROUND_SIZE_CONTAIN = 100,
	CSS_BACKGROUND_SIZE_COVER = 101
};

/*
 * The relative keywords of font-weight, as the declared value's keyword
 * carries them; a weight keyword is otherwise the weight itself.
 */
enum css_font_weight_relative {
	CSS_FONT_WEIGHT_BOLDER = -1,
	CSS_FONT_WEIGHT_LIGHTER = -2
};

/*
 * The forms of font-style, as the declared value's keyword carries them (an angle in its number for
 * CSS_FONT_STYLE_OBLIQUE_ANGLE) and as the style keeps them.
 */
enum css_font_style {
	CSS_FONT_STYLE_NORMAL = 0,
	CSS_FONT_STYLE_ITALIC = 1,
	/* oblique without an angle. */
	CSS_FONT_STYLE_OBLIQUE = 2,
	CSS_FONT_STYLE_OBLIQUE_ANGLE = 3
};

/*
 * How many layers of a multiple background are kept; the layers past it
 * are dropped, as a style with that many is far beyond what a page writes.
 */
#define CSS_BACKGROUND_LAYERS	8

/*
 * The comma separated lists of a background: one for each longhand that
 * takes a list (the position and the size have one list for each axis).
 */
enum css_background_list {
	CSS_BG_LIST_IMAGE,
	CSS_BG_LIST_REPEAT,
	CSS_BG_LIST_CLIP,
	CSS_BG_LIST_ORIGIN,
	CSS_BG_LIST_ATTACHMENT,
	CSS_BG_LIST_POSITION_X,
	CSS_BG_LIST_POSITION_Y,
	CSS_BG_LIST_SIZE_WIDTH,
	CSS_BG_LIST_SIZE_HEIGHT,
	CSS_BG_LISTS
};

/* What a ::before or ::after box holds: nothing, or a list of strings and attributes' values. */
enum css_content_kind {
	CSS_CONTENT_NONE,
	CSS_CONTENT_LIST
};

/* The values of flex-direction. */
enum css_flex_direction {
	CSS_FLEX_ROW,
	CSS_FLEX_ROW_REVERSE,
	CSS_FLEX_COLUMN,
	CSS_FLEX_COLUMN_REVERSE
};

/* The values of flex-wrap. */
enum css_flex_wrap {
	CSS_FLEX_NOWRAP,
	CSS_FLEX_WRAP,
	CSS_FLEX_WRAP_REVERSE
};

/*
 * The places of content and self alignment (auto belongs to self
 * alignment; normal can size a replaced Grid item differently from stretch).
 */
enum css_align {
	CSS_ALIGN_AUTO,
	CSS_ALIGN_NORMAL,
	CSS_ALIGN_STRETCH,
	CSS_ALIGN_START,
	CSS_ALIGN_END,
	CSS_ALIGN_CENTER,
	CSS_ALIGN_BASELINE,
	CSS_ALIGN_SPACE_BETWEEN,
	CSS_ALIGN_SPACE_AROUND,
	CSS_ALIGN_SPACE_EVENLY,
	CSS_ALIGN_LEFT,
	CSS_ALIGN_RIGHT,
	CSS_ALIGN_SELF_START,
	CSS_ALIGN_SELF_END,
	/* Parsed keywords only: the cascade stores them as start and end with a flex bit. */
	CSS_ALIGN_FLEX_START,
	CSS_ALIGN_FLEX_END,
	/* A box out of the flow centered on its anchor (align-self and justify-self only). */
	CSS_ALIGN_ANCHOR_CENTER
};

/* The generic font families. */
enum css_generic_family {
	CSS_FAMILY_SERIF,
	CSS_FAMILY_SANS_SERIF,
	CSS_FAMILY_MONOSPACE,
	/* math: the system's mathematical font first. */
	CSS_FAMILY_MATH
};

/* The language of an element's text, as far as the choice of its fonts depends on it. */
enum css_language {
	/* None declared, or one that does not choose the forms of the kanji: the user's language chooses them. */
	CSS_LANGUAGE_DEFAULT,
	/* Japanese: the kanji take the Japanese forms. */
	CSS_LANGUAGE_JAPANESE,
	/* Korean: the kanji take the forms of the general fallback. */
	CSS_LANGUAGE_KOREAN,
	/* Chinese: the kanji take the forms of the general fallback, and lines may break before a few more marks. */
	CSS_LANGUAGE_CHINESE
};

/* The css_language of a declared language tag (cascade.c). */
int css_language_kind(const struct vm_string *language);

/* The most arguments a min(), max() or clamp() keeps. */
#define CSS_CALC_ARGUMENTS 3

/* What a kept calculation does with its arguments. */
enum css_calc_kept_operation {
	CSS_CALC_KEPT_SUM,
	CSS_CALC_KEPT_MIN,
	CSS_CALC_KEPT_MAX,
	CSS_CALC_KEPT_CLAMP,
	CSS_CALC_KEPT_MIX,
	CSS_CALC_KEPT_ROUND,
	CSS_CALC_KEPT_MOD,
	CSS_CALC_KEPT_REM,
	CSS_CALC_KEPT_HYPOT
};

/*
 * A min(), max(), clamp(), round(), mod() or rem() with a percentage, kept for the layout to measure against the containing block (calckept.c).
 * Its arguments are sums of pixels, a percentage and a nested kept calculation times a factor; for CSS_CALC_KEPT_SUM the
 * arguments are added.  nonnegative says a negative result is zero (a property that cannot be negative).
 * round_strategy chooses nearest/up/down/to-zero when operation is CSS_CALC_KEPT_ROUND.
 * nested is the number of an entry kept before this one, or 0 for none.
 */
struct css_calc_kept {
	int operation;
	int count;
	int nonnegative;
	int round_strategy;
	float px[CSS_CALC_ARGUMENTS];
	float percent[CSS_CALC_ARGUMENTS];
	uint32_t nested[CSS_CALC_ARGUMENTS];
	float factor[CSS_CALC_ARGUMENTS];
};

/*
 * What holds kept calculations (an engine, a table of transitions): the chunks of the table it holds, which live until it
 * lets them go, and how many entries it made.  Only the table's functions change it.
 */
struct css_calc_holder {
	uint64_t pins;
	unsigned int made;
};

/*
 * The kept calculations (calckept.c): the process's table, shared by all engines, an entry never changed while its chunk
 * lives; a chunk no holder holds is taken again for new entries.  What keeps a length of a kept calculation holds it.
 */
uint32_t css_calc_keep(const struct css_calc_kept *calc, struct css_calc_holder *holder);
/* Makes a holder hold the chunk of an entry another gave it (a copy of a length kept elsewhere); a number that is none of the table's is passed over. */
void css_calc_kept_hold(uint32_t entry, struct css_calc_holder *holder);
/* Lets go of the chunks a holder holds: the holder that goes. */
void css_calc_kept_release(struct css_calc_holder *holder);
/* Tells whether the holder is to be made again: it made many entries while the table has few free chunks. */
int css_calc_kept_crowded(const struct css_calc_holder *holder);
/* Tells whether the table has few free chunks while the holder holds one (css_engine_calc_short). */
int css_calc_kept_short(const struct css_calc_holder *holder);
int css_calc_kept_get(uint32_t entry, struct css_calc_kept *out);

/* Tells whether a length is measured against a whole the layout knows: a percentage, or a kept calculation. */
int css_length_relative(const struct css_length *length);

/* Gives a length in pixels against a whole of basis pixels: a length in pixels as it is, 0 for the units that are not lengths. */
float css_length_at(const struct css_length *length, float basis_px);

/* Gives the pixels a kept calculation (CSS_UNIT_CALC, by its entry) comes to against a whole of basis pixels; 0 for an entry there is none of. */
float css_calc_kept_at(uint32_t entry, float basis_px);

/* Gives the pixels an entry of CSS_CALC_KEPT_MIX comes to at a share against a whole of basis pixels. */
float css_calc_kept_mix_at(uint32_t entry, float share, float basis_px);

/* Writes the sum an entry of CSS_CALC_KEPT_MIX is at a share (not kept); 0 for another entry. */
int css_calc_kept_mix_sum(uint32_t entry, float share, struct css_calc_kept *out);

/* Mixes two lengths of which one at least is a kept calculation; 0, writing nothing, when they do not mix or cannot be kept (a mix among them cannot unless freeze is set). */
int css_length_mix_kept(const struct css_length *a, const struct css_length *b, float share, int nonnegative, int freeze, struct css_calc_holder *holder, struct css_length *out);

/* Adds a length under another to it, one at least a kept calculation; 0, leaving the length as it was, when they do not add or cannot be kept (a mix among them cannot unless freeze is set). */
int css_length_add_kept(const struct css_length *below, struct css_length *length, int freeze, struct css_calc_holder *holder);

/* Whether any style read so far set a scroll-snap-type, so a page that uses none does no snapping work (values.c). */
int css_snap_seen(void);

/* How many functions one transform may hold (more makes the declaration invalid). */
#define CSS_TRANSFORMS 32

/* The kinds of transform function the computed style keeps (the other functions are written as one of these). */
enum css_transform_kind {
	CSS_TRANSFORM_TRANSLATE,
	CSS_TRANSFORM_SCALE,
	CSS_TRANSFORM_ROTATE,
	CSS_TRANSFORM_ROTATE3D,
	CSS_TRANSFORM_SKEW,
	CSS_TRANSFORM_MATRIX,
	CSS_TRANSFORM_PERSPECTIVE
};

/*
 * One function of a computed transform.  TRANSLATE keeps x and y in length (pixels, or a percentage of the border box that may
 * carry an offset) and z in number[0] (pixels); SCALE keeps x, y and z; ROTATE keeps the angle in degrees in number[0]; ROTATE3D
 * the axis x, y, z and the angle; SKEW the angles x and y, and in number[2] the function it was written with (0 skew(),
 * 1 skewX(), 2 skewY()); MATRIX a to f (e and f in pixels); PERSPECTIVE the distance in pixels
 * (zero for none; otherwise at least one pixel).  MATRIX keeps in depth the entries of a matrix3d that a matrix of the plane does
 * not have (m13, m14, m23, m24, m31, m32, m33, m34, m43, m44), each less the identity's, so a matrix of the plane has them zero.
 * Unused fields stay zero, so equal functions are equal bytes.
 */
struct css_transform_op {
	int kind;
	struct css_length length[2];
	float number[6];
	float depth[10];
};

/* A matrix of the plane: x' = a x + c y + e and y' = b x + d y + f (pixels). */
struct css_matrix {
	float a, b, c, d, e, f;
};

/* What a style's own transform is made of, with its origin and the zoom its lengths are under. */
struct css_transform_parts {
	const struct css_transform_op *ops;
	int op_count;
	int own;
	struct css_length translate[2];
	float rotate[4];
	float scale[3];
	struct css_length origin[2];
	float zoom;
};

/*
 * The shape of a float's shape-outside: a basic shape or a gradient, with
 * the reference box its coordinates are in.  Lengths are computed (pixels or
 * percentages, with the pixels a calculation adds in offset).
 * https://drafts.csswg.org/css-shapes-1/#shape-outside-property
 */
enum css_shape_kind {
	CSS_SHAPE_BOX = 1,
	CSS_SHAPE_CIRCLE,
	CSS_SHAPE_ELLIPSE,
	CSS_SHAPE_INSET,
	CSS_SHAPE_POLYGON,
	CSS_SHAPE_GRADIENT,
	CSS_SHAPE_PATH
};

/* The commands of shape(). */
enum css_shape_command_kind {
	CSS_SHAPE_MOVE = 1,
	CSS_SHAPE_LINE,
	CSS_SHAPE_HLINE,
	CSS_SHAPE_VLINE,
	CSS_SHAPE_CURVE,
	CSS_SHAPE_SMOOTH,
	CSS_SHAPE_ARC,
	CSS_SHAPE_CLOSE
};

/* What a control point of shape() is relative to. */
#define CSS_SHAPE_FROM_START	1
#define CSS_SHAPE_FROM_END	2
#define CSS_SHAPE_FROM_ORIGIN	3

/* One command of a computed shape(), zeroed before it is filled (kept copies are compared by their bytes). */
struct css_shape_command {
	int kind;
	/* Relative (by) rather than absolute (to). */
	int by;
	/* The end point; hline and vline use the first length alone. */
	struct css_length point[2];
	/* The control points of a curve (one or two) or a smooth (none or one), and what each is relative to. */
	unsigned controls;
	struct css_length control[2][2];
	int anchor[2];
	/* An arc: how many radii were written (one or two), their lengths, the direction, the size and the rotation in degrees. */
	unsigned radii;
	struct css_length radius[2];
	int sweep;
	int large;
	float rotate;
};

/*
 * The reference box of a shape as written; a basic shape without one is in the margin box.  For a CSS box, fill-box
 * stands for the content box and stroke-box and view-box for the border box (css-box-4).
 */
enum css_shape_box {
	CSS_SHAPE_MARGIN_BOX,
	CSS_SHAPE_BORDER_BOX,
	CSS_SHAPE_PADDING_BOX,
	CSS_SHAPE_CONTENT_BOX,
	CSS_SHAPE_FILL_BOX,
	CSS_SHAPE_STROKE_BOX,
	CSS_SHAPE_VIEW_BOX
};

/* The sizes closest-side and farthest-side name for a radius. */
#define CSS_SHAPE_CLOSEST	1
#define CSS_SHAPE_FARTHEST	2

struct css_shape {
	int kind;
	int box;
	/* circle() and ellipse(): the radii (circle uses the first), or the keyword in radius_keyword. */
	struct css_length radius[2];
	int radius_keyword[2];
	/* The center (x then y): the offset from the start side, or from the end side when at_end; at_given when "at" wrote it. */
	struct css_length at[2];
	int at_end[2];
	int at_given;
	/* inset(): top, right, bottom, left; and the rounded corners' radii (top left, top right, bottom right, bottom left; horizontal then vertical). */
	struct css_length inset[4];
	int rounded;
	struct css_length round[4][2];
	/* polygon(): the vertices (point_count of them, x then y), kept as the engine keeps the shape. */
	const struct css_length (*points)[2];
	unsigned point_count;
	/* A gradient (image): its transparency decides the shape. */
	const struct css_gradient *gradient;
	/* shape(): the fill rule, the starting point (x then y) and the commands (command_count of them), kept as the engine keeps the shape. */
	int evenodd;
	/* path(): raw ASCII SVG path data string kept in the engine arena (NULL for non-path shapes). */
	const char *path_data;
	struct css_length from[2];
	const struct css_shape_command *commands;
	unsigned command_count;
};

/* What an offset-path other than none is. */
enum css_offset_kind {
	CSS_OFFSET_PATH_DATA = 1,
	CSS_OFFSET_RAY,
	CSS_OFFSET_SHAPE,
	CSS_OFFSET_BOX,
	CSS_OFFSET_URL
};

/* The sizes of a ray(). */
#define CSS_RAY_CLOSEST_SIDE	0
#define CSS_RAY_CLOSEST_CORNER	1
#define CSS_RAY_FARTHEST_SIDE	2
#define CSS_RAY_FARTHEST_CORNER	3
#define CSS_RAY_SIDES		4

/*
 * A computed offset-path other than none (it has no padding bytes that differ: it is zeroed before it is filled).  box
 * is the reference box as written (0: none written, then 1 border-box, 2 padding-box, 3 content-box, 4 fill-box, 5
 * stroke-box, 6 view-box).
 */
struct css_offset_path {
	int kind;
	int box;
	/* path(): the data as written, NUL-terminated. */
	const char *data;
	/* ray(): the angle in degrees, the size, contain and the start (at_given when "at" wrote it). */
	float angle;
	int size;
	int contain;
	int at_given;
	struct css_length at[2];
	/* A basic shape. */
	const struct css_shape *shape;
	/* url(). */
	struct vm_string *url;
};

/*
 * The properties a @position-try rule can set, as an element's style has
 * them with the rule applied (the fallback the rule's name is in).
 */
struct css_try_style {
	struct css_length offset[4];
	struct css_length margin[4];
	struct css_length width;
	struct css_length height;
	struct css_length min_width;
	struct css_length min_height;
	struct css_length max_width;
	struct css_length max_height;
	const struct css_anchor_expr *anchor[CSS_ANCHOR_SLOTS];
	int position_area;
	struct vm_string *position_anchor;
	int justify_self;
	int align_self;
};


/* An element's custom properties (css/internal.h). */
struct css_custom;

/* A media query list (css/internal.h). */
struct css_media;

/* A range of code points of an @font-face rule's unicode-range, first to last inclusive. */
struct css_unicode_range {
	uint32_t first;
	uint32_t last;
};

/* An @font-face rule's font-display: how its text shows while the face loads. */
enum css_font_display {
	CSS_FONT_DISPLAY_AUTO,
	CSS_FONT_DISPLAY_BLOCK,
	CSS_FONT_DISPLAY_SWAP,
	CSS_FONT_DISPLAY_FALLBACK,
	CSS_FONT_DISPLAY_OPTIONAL
};

/*
 * One @font-face rule: the family it names (an atom), the
 * range of weights it covers, the range of widths (font-stretch or
 * font-width, in percent; both 0 when it gives none) and its
 * font-variation-settings (an atom in the form the property keeps, NULL for
 * normal), whether it is italic (or oblique), its
 * unicode-range (sorted, with the touching ranges joined, in the sheet's
 * arena; none for every code point), its font-display (a
 * css_font_display), the measures it overrides (ascent-override,
 * descent-override and line-gap-override as a share of the font size, 1.0
 * for 100%, below zero for normal or none given) and the share its glyphs
 * are scaled by (size-adjust, 1.0 for none), and its
 * sources in order of preference (URLs as atoms, resolved against the
 * sheet once the page resolves the sheet's URLs, each with its format; a
 * local() source is its name, of the format CSS_FONT_FORMAT_LOCAL).  media
 * is the @media the rule is nested in (NULL for none).
 */
struct css_font_face {
	struct vm_string *family;
	int weight_min;
	int weight_max;
	/* Whether the rule gives no weight (or auto): a variable font takes the weight asked for. */
	int weight_auto;
	float stretch_min;
	float stretch_max;
	struct vm_string *variation_settings;
	int italic;
	const struct css_unicode_range *ranges;
	size_t range_count;
	int display;
	float ascent_override;
	float descent_override;
	float line_gap_override;
	float size_adjust;
	struct vm_string *sources[CSS_FONT_SOURCES];
	int formats[CSS_FONT_SOURCES];
	size_t source_count;
	/* Descriptors other than src as written, joined by ';', in the sheet's arena (NULL when units were not kept). */
	const uint16_t *descriptors;
	size_t descriptors_length;
	const struct css_media *media;
};

/* The box overflow-clip-margin grows (its visual-box): the padding box unless the value names another. */
enum css_clip_box {
	CSS_CLIP_PADDING_BOX,
	CSS_CLIP_BORDER_BOX,
	CSS_CLIP_CONTENT_BOX
};

/*
 * One box shadow: its offset, blur radius and spread in
 * pixels, its color, and whether it is drawn inside the box.
 */
struct css_shadow {
	float x;
	float y;
	float blur;
	float spread;
	uint32_t color;
	int inset;
};

/*
 * One track of a grid template: its kind, its size (a
 * length or percentage of the grid's content box, or its fr share) and
 * the smallest it may be (minmax(); a length, or auto for none given).
 */
struct css_track {
	int kind;
	struct css_length size;
	float fr;
	struct css_length minimum;
	/* NONE identifies an ordinary track; other rules preserve the explicit minmax lower bound. */
	int minimum_rule;
	/* Intrinsic keywords remain distinct from an automatic maximum. */
	int maximum_rule;
	/* Explicit length minima keep this unfloored computed maximum while size retains legacy normalization. */
	struct css_length computed_maximum;
};

/*
 * An auto-fill or auto-fit repeat() in a template: the tracks it repeats
 * are template[at .. at + length) once; layout repeats them to fill the box.
 */
struct css_track_repeat {
	int length;
	int at;
	int fit;
	/* The times layout has put the tracks in the template (zero before). */
	int count;
	/*
	 * The names of the template's line at the repeat's start that come
	 * before the repeat's own, and how many of the line after it are the
	 * repeat's own (the others come after the repeat).
	 */
	int name_prefix;
	int name_end;
};

/* Auto-placement direction and optional dense packing (row is zero). */
enum css_grid_auto_flow {
	CSS_GRID_FLOW_ROW = 0,
	CSS_GRID_FLOW_COLUMN = 1,
	CSS_GRID_FLOW_DENSE = 2
};

/*
 * Where a grid item goes on one axis: its start and end,
 * each a line (0 for auto; a negative line counts from the end) or a span
 * (0 for none).  A named line or span keeps its name (an atom; NULL for
 * none): the line is then the start-th (or end-th) line of that name, or
 * the area of that name's line when the count is 0, and the span counts
 * lines of that name.
 */
struct css_grid_place {
	int start;
	int start_span;
	int end;
	int end_span;
	struct vm_string *start_name;
	struct vm_string *end_name;
};

/* The names of one grid line, as written in a template's brackets (atoms). */
struct css_line_names {
	struct vm_string *names[CSS_LINE_NAMES];
	int count;
};

/*
 * The names of the lines around a template's tracks: count lines from the
 * first one.  A template's is in the engine's arena, a subgrid's in the
 * layout's.
 */
struct css_name_lines {
	int count;
	struct css_line_names lines[];
};

/*
 * One component of a subgrid's list of line names: a bracketed group, or a
 * repeat() of groups (repeat is 0 for a plain group, the count, or -1 for
 * auto-fill).
 */
#define CSS_SUBGRID_GROUPS	4
#define CSS_SUBGRID_PARTS	16
struct css_subgrid_part {
	int repeat;
	int groups;
	struct css_line_names names[CSS_SUBGRID_GROUPS];
};

/* A subgrid's line names, in the order written (in the engine's arena). */
struct css_subgrid_names {
	int count;
	struct css_subgrid_part parts[CSS_SUBGRID_PARTS];
};

/*
 * A grid-template-areas value: its rows and columns, and the name of each
 * cell, row after row with no gap between the rows (atoms; NULL for a null
 * cell token).  The named areas are the rectangles the cells of one name
 * make.  No more than CSS_TRACKS rows and columns are taken (a larger value
 * is invalid).
 */
struct css_grid_areas {
	int rows;
	int columns;
	struct vm_string **cells;
};

/*
 * An explicit grid area's edges inherited by a subgrid along one axis,
 * clamped to the subgrid's lines (1 to track count + 1).
 */
struct css_grid_area_edge {
	struct vm_string *name;
	int start;
	int end;
};

/* The kinds of a generated content item. */
enum css_content_item_kind {
	CSS_CONTENT_ITEM_STRING,
	CSS_CONTENT_ITEM_ATTR,
	CSS_CONTENT_ITEM_COUNTER,
	CSS_CONTENT_ITEM_COUNTERS,
	CSS_CONTENT_ITEM_OPEN_QUOTE,
	CSS_CONTENT_ITEM_CLOSE_QUOTE,
	CSS_CONTENT_ITEM_NO_OPEN_QUOTE,
	CSS_CONTENT_ITEM_NO_CLOSE_QUOTE,
	CSS_CONTENT_ITEM_URL
};

/* The counter styles counter() and counters() draw with. */
enum css_counter_style {
	CSS_COUNTER_STYLE_DECIMAL,
	CSS_COUNTER_STYLE_DECIMAL_LEADING_ZERO,
	CSS_COUNTER_STYLE_LOWER_ROMAN,
	CSS_COUNTER_STYLE_UPPER_ROMAN,
	CSS_COUNTER_STYLE_LOWER_ALPHA,
	CSS_COUNTER_STYLE_UPPER_ALPHA,
	CSS_COUNTER_STYLE_LOWER_GREEK,
	CSS_COUNTER_STYLE_DISC,
	CSS_COUNTER_STYLE_CIRCLE,
	CSS_COUNTER_STYLE_SQUARE,
	CSS_COUNTER_STYLE_DISCLOSURE_OPEN,
	CSS_COUNTER_STYLE_DISCLOSURE_CLOSED,
	CSS_COUNTER_STYLE_NONE,
	/* Those that end their marker with a period (the Korean and Ethiopic ones with a sign of their own) come first. */
	CSS_COUNTER_STYLE_HEBREW,
	CSS_COUNTER_STYLE_ARMENIAN,
	CSS_COUNTER_STYLE_LOWER_ARMENIAN,
	CSS_COUNTER_STYLE_GEORGIAN,
	CSS_COUNTER_STYLE_HANGUL,
	CSS_COUNTER_STYLE_HANGUL_CONSONANT,
	CSS_COUNTER_STYLE_ETHIOPIC_NUMERIC,
	CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME,
	CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_AM,
	CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ER,
	CSS_COUNTER_STYLE_ETHIOPIC_HALEHAME_TI_ET,
	CSS_COUNTER_STYLE_KOREAN_HANGUL_FORMAL,
	CSS_COUNTER_STYLE_KOREAN_HANJA_INFORMAL,
	CSS_COUNTER_STYLE_KOREAN_HANJA_FORMAL,
	/* From here to the digits, an ideographic comma ends the marker. */
	CSS_COUNTER_STYLE_CJK_DECIMAL,
	CSS_COUNTER_STYLE_CJK_IDEOGRAPHIC,
	CSS_COUNTER_STYLE_JAPANESE_INFORMAL,
	CSS_COUNTER_STYLE_HIRAGANA,
	CSS_COUNTER_STYLE_HIRAGANA_IROHA,
	CSS_COUNTER_STYLE_KATAKANA,
	CSS_COUNTER_STYLE_KATAKANA_IROHA,
	CSS_COUNTER_STYLE_CJK_EARTHLY_BRANCH,
	CSS_COUNTER_STYLE_CJK_HEAVENLY_STEM,
	CSS_COUNTER_STYLE_SIMP_CHINESE_INFORMAL,
	CSS_COUNTER_STYLE_SIMP_CHINESE_FORMAL,
	CSS_COUNTER_STYLE_TRAD_CHINESE_FORMAL,
	CSS_COUNTER_STYLE_JAPANESE_FORMAL,
	/* Decimal in a script's own digits: this and the script's zero, which its other digits follow. */
	CSS_COUNTER_STYLE_DIGITS = 0x10000
};

/* The name of a counter style, as list-style-type and counter() write it. */
struct css_counter_style_name {
	const char *name;
	int style;
};

/* The names (values.c), decimal the first; ended by a NULL name. */
extern const struct css_counter_style_name css_counter_style_names[];

/* The most candidates an image-set() keeps. */
#define CSS_IMAGE_SET_OPTIONS	32

/*
 * One option of an image-set(): its image, the resolution it is made for and
 * the optional MIME type string this browser checks against its decoders.
 */
struct css_image_option {
	struct vm_string *url;			/* NULL: a gradient */
	const struct css_gradient *gradient;
	float resolution;			/* dppx, 0 or more */
	struct vm_string *type;			/* NULL: no type() */
};

/*
 * The parsed or cascaded list of options of an image-set(), kept in the
 * declaration's arena while parsing and in the style engine's arena once
 * cascaded.
 */
struct css_image_set {
	size_t count;
	struct css_image_option options[];	/* as written, all of them */
};

/*
 * One item of generated content (the atoms are interned): a string, the
 * name of an attribute whose value is shown, a counter's name, or a URL.
 */
struct css_content_item {
	int kind;			/* CSS_CONTENT_ITEM_*. */
	int counter_style;		/* CSS_COUNTER_STYLE_* (counter and counters). */
	int is_alt;			/* 1: after the slash, the alternative text (not drawn). */
	float density;			/* Resolution of a chosen image-set() option, or 1. */
	struct vm_string *text;		/* The string, attribute name, counter name or URL. */
	struct vm_string *separator;	/* The separator of counters(), else NULL. */
	struct vm_string *style_name;	/* The counter style as written; NULL for decimal or none written. */
	const struct css_image_set *image_set; /* Whole image-set() for computed serialization; else NULL. */
};

/*
 * The generated content of a ::before or ::after: its items in order, in
 * the engine's arena (copied from the declaration, which may be parsed
 * in an arena that ends before the style does).
 */
struct css_content {
	struct css_content_item *items;
	size_t count;
};

/* The most operations a counter-reset, counter-increment or counter-set keeps, and the most strings a quotes keeps. */
#define CSS_COUNTER_OPS 8
#define CSS_QUOTE_STRINGS 16

/* One counter operation: the counter's name (a string of the style engine's heap, compared by its text) and the number it is reset to, incremented by or set to. */
struct css_counter_op {
	struct vm_string *name;
	int value;
};

/* The operations of one counter-reset, counter-increment or counter-set, in order. */
struct css_counter_list {
	size_t count;
	struct css_counter_op ops[CSS_COUNTER_OPS];
};

/* A quotes value: the strings in pairs (open, close) from the outermost; count 0 is none. */
struct css_quotes {
	size_t count;
	struct vm_string *strings[CSS_QUOTE_STRINGS];
};

/* The most images of a cursor value kept; the later ones of a longer list are left out. */
#define CSS_CURSOR_IMAGES 8

/*
 * The images a cursor value names before its keyword, in order, each with
 * its hotspot when it gives one.  They are read and computed, not shown: the
 * pointer takes the keyword.
 */
struct css_cursor_images {
	size_t count;
	struct vm_string *urls[CSS_CURSOR_IMAGES];
	float x[CSS_CURSOR_IMAGES];
	float y[CSS_CURSOR_IMAGES];
	unsigned char has_hotspot[CSS_CURSOR_IMAGES];
};

/*
 * The layers of a multiple background beyond the first, with the lists they
 * come from.
 *
 * A style keeps the first entry of every list in its own background_*
 * fields, and points at one of these only when some list has more than one
 * entry.  The structure is kept once for each different content by the
 * engine, so two styles with the same lists share it and a byte comparison
 * of the styles stays right.  Every slot past a list's count is zero, and
 * slot 0 holds the same value as the style's field.
 */
struct css_background_more {
	/* How many entries each list has (at least one). */
	int count[CSS_BG_LISTS];
	struct vm_string *image[CSS_BACKGROUND_LAYERS];
	float density[CSS_BACKGROUND_LAYERS];
	const struct css_gradient *gradient[CSS_BACKGROUND_LAYERS];
	const struct css_image_set *image_set[CSS_BACKGROUND_LAYERS];
	int repeat[CSS_BACKGROUND_LAYERS];
	int repeat_axes[CSS_BACKGROUND_LAYERS];
	int clip[CSS_BACKGROUND_LAYERS];
	int origin[CSS_BACKGROUND_LAYERS];
	int attachment[CSS_BACKGROUND_LAYERS];
	struct css_length position[2][CSS_BACKGROUND_LAYERS];
	int size_keyword[CSS_BACKGROUND_LAYERS];
	struct css_length size[2][CSS_BACKGROUND_LAYERS];
};

/*
 * One layer of a background with every list resolved to the entry that
 * belongs to it: what the painter reads to draw the layer.
 */
struct css_background_layer {
	struct vm_string *image;
	float density;
	const struct css_gradient *gradient;
	const struct css_image_set *image_set;
	int repeat;
	int repeat_axes;
	int clip;
	int origin;
	int attachment;
	struct css_length position[2];
	int size_keyword;
	struct css_length size[2];
};

/* How many lists the layers of a mask have, and which each is (one for each longhand). */
enum {
	CSS_MASK_LIST_IMAGE,
	CSS_MASK_LIST_REPEAT,
	CSS_MASK_LIST_POSITION_X,
	CSS_MASK_LIST_POSITION_Y,
	CSS_MASK_LIST_SIZE_WIDTH,
	CSS_MASK_LIST_SIZE_HEIGHT,
	CSS_MASK_LIST_ORIGIN,
	CSS_MASK_LIST_CLIP,
	CSS_MASK_LIST_COMPOSITE,
	CSS_MASK_LIST_MODE,
	CSS_MASK_LISTS
};

/*
 * The boxes of mask-origin and mask-clip (no-clip is mask-clip's alone), the
 * operators of mask-composite and the modes of mask-mode; 0 is the initial
 * value of each.
 */
enum css_mask_box {
	CSS_MASK_BORDER,
	CSS_MASK_PADDING,
	CSS_MASK_CONTENT,
	CSS_MASK_NO_CLIP
};

enum css_mask_composite {
	CSS_MASK_ADD,
	CSS_MASK_SUBTRACT,
	CSS_MASK_INTERSECT,
	CSS_MASK_EXCLUDE
};

enum css_mask_mode {
	CSS_MASK_MATCH,
	CSS_MASK_ALPHA,
	CSS_MASK_LUMINANCE
};

/* The modes of mask-type (CSS Masking 1 §8.2); 0 is the initial luminance. */
enum css_mask_type {
	CSS_MASK_TYPE_LUMINANCE,
	CSS_MASK_TYPE_ALPHA
};

/*
 * The layers of a mask and the lists they come from, when they are not the
 * one plain layer the style's mask_* fields hold.
 *
 * A style keeps the first entry of the first six lists in its own mask_*
 * fields too, and points at one of these only when some list has more than
 * one entry or an origin, a clip, a composite or a mode is not the initial
 * one.  The structure is kept once for each different content by the
 * engine, so two styles with the same lists share it and a byte comparison
 * of the styles stays right.  Every slot past a list's count is zero.
 */
struct css_mask_more {
	/* How many entries each list has (at least one). */
	int count[CSS_MASK_LISTS];
	struct vm_string *image[CSS_BACKGROUND_LAYERS];
	float density[CSS_BACKGROUND_LAYERS];
	const struct css_gradient *gradient[CSS_BACKGROUND_LAYERS];
	const struct css_image_set *image_set[CSS_BACKGROUND_LAYERS];
	int repeat[CSS_BACKGROUND_LAYERS];
	int repeat_axes[CSS_BACKGROUND_LAYERS];
	struct css_length position[2][CSS_BACKGROUND_LAYERS];
	int size_keyword[CSS_BACKGROUND_LAYERS];
	struct css_length size[2][CSS_BACKGROUND_LAYERS];
	unsigned char origin[CSS_BACKGROUND_LAYERS];
	unsigned char clip[CSS_BACKGROUND_LAYERS];
	unsigned char composite[CSS_BACKGROUND_LAYERS];
	unsigned char mode[CSS_BACKGROUND_LAYERS];
};

/*
 * One layer of a mask with every list resolved to the entry that belongs to
 * it.  The base's clip is the clip box as a background's (the border box for
 * no-clip, which clip tells).
 */
struct css_mask_layer {
	struct css_background_layer base;
	int origin;
	int clip;
	int composite;
	int mode;
};

/* How many animations a style keeps (the entries of animation-name past this are left out). */
#define CSS_ANIMATIONS	8

/* What an entry of animation-timeline names: the document's timeline, none, a named one, or scroll() or view(). */
enum css_timeline_kind {
	CSS_TIMELINE_AUTO,
	CSS_TIMELINE_NONE,
	CSS_TIMELINE_NAME,
	CSS_TIMELINE_SCROLL,
	CSS_TIMELINE_VIEW
};

/* The axis of a scroll or view timeline, and the scroller of scroll(). */
enum css_timeline_axis {
	CSS_TIMELINE_BLOCK,
	CSS_TIMELINE_INLINE,
	CSS_TIMELINE_X,
	CSS_TIMELINE_Y
};
enum css_timeline_scroller {
	CSS_TIMELINE_NEAREST,
	CSS_TIMELINE_ROOT,
	CSS_TIMELINE_SELF
};

/* The name of an edge of animation-range: normal, an offset alone (PLAIN), or a range name. */
enum css_range_name {
	CSS_RANGE_NORMAL,
	CSS_RANGE_PLAIN,
	CSS_RANGE_COVER,
	CSS_RANGE_CONTAIN,
	CSS_RANGE_ENTRY,
	CSS_RANGE_EXIT,
	CSS_RANGE_ENTRY_CROSSING,
	CSS_RANGE_EXIT_CROSSING,
	CSS_RANGE_SCROLL
};

/* One entry of animation-timeline (name is an atom; scroller and axis of scroll(), axis and inset of view()). */
struct css_timeline_use {
	unsigned char kind;
	unsigned char axis;
	unsigned char scroller;
	const struct vm_string *name;
	struct css_length inset[2];
};

/* One entry of animation-range-start or -end (a css_range_name and its offset). */
struct css_range_edge {
	unsigned char name;
	struct css_length offset;
};

/*
 * The timelines an element's animations follow: the lists of animation-timeline and the range.  A count of 0 is
 * the initial value.  tree is the root of the tree of the rule that wrote animation-timeline (NULL for the
 * document), as css_style.animation_tree is.
 */
struct css_timeline_uses {
	uint8_t timeline_count;
	uint8_t start_count;
	uint8_t end_count;
	const struct dom_node *tree;
	struct css_timeline_use timelines[CSS_ANIMATIONS];
	struct css_range_edge start[CSS_ANIMATIONS];
	struct css_range_edge end[CSS_ANIMATIONS];
};

/*
 * The progress timeline of one animation's clock (css/motion.c): what its
 * style asked for, the scroller it found and the range measured on it, and
 * the sample taken of it last.  In the clock 1 second is 1 percent of the
 * timeline.
 */
struct css_timeline_state {
	struct css_timeline_use use;
	/*
	 * The number of what the clock runs along, new each time it is made again or finds another scroller or subject;
	 * what it is (0 none or no name, 1 scroll(), 2 view()), its axis and its view timeline's subject (NULL: not found).
	 */
	uint32_t number;
	int named;
	int axis;
	struct dom_element *subject;
	/* The scroller (NULL: none; cleared when it leaves the tree), or the document's. */
	struct dom_element *source;
	int document;
	/* The axis on the scroller, where 0 percent is and how far 100 percent is (CSS pixels, negative for a flipped axis). */
	int horizontal;
	double origin;
	double range;
	/*
	 * Of a view timeline (view nonzero): the scroll, counted from the start of the writing direction, at which the
	 * subject's start edge (E0) and end edge (E1) reach the end of what is seen, and its start (X0) and end (X1) edges
	 * the start of it; the length of the scrollport, and how far the scroller scrolls in all (CSS pixels).
	 */
	int view;
	double edge[4];
	double port;
	double scroll_length;
	/* The device pixels of the layout for each CSS pixel. */
	double zoom;
	/* The edges of animation-range the clock's animation asks for (normal where it asks for none). */
	struct css_range_edge start;
	struct css_range_edge end;
	/* The layout they were measured on (0: none yet). */
	uint32_t laid_serial;
	/* Whether there is a sample, whether it was active, and it (0 to 100). */
	int sampled;
	int active;
	double percent;
	/* Of a view timeline: whether the scroller stands at its start or end, where it scrolls no further. */
	int limit;
	/* The attachment range in percent, and whether the clock's start follows it. */
	double range_start;
	double range_end;
	int aligned;
};

/*
 * Measures a timeline's scroller for an element (or its pseudo-element): with
 * full, finds the scroller, its axis, origin and range too.  Gives where the
 * scroller is now in *position.  Returns 0 when it cannot say now.
 */
typedef int (*css_timeline_measure_fn)(void *context, struct dom_element *element, int pseudo, struct css_timeline_state *state, int full, double *position);

/*
 * The timelines an element names (scroll-timeline, view-timeline and timeline-scope).  A count of 0 is the initial
 * value; a NULL name is none.
 */
struct css_timeline_names {
	uint8_t scroll_count;
	uint8_t scroll_axes;
	uint8_t view_count;
	uint8_t view_axes;
	uint8_t insets;
	uint8_t scope_count;
	uint8_t scope_all;
	const struct vm_string *scroll[CSS_ANIMATIONS];
	const struct vm_string *view[CSS_ANIMATIONS];
	const struct vm_string *scope[CSS_ANIMATIONS];
	unsigned char scroll_axis[CSS_ANIMATIONS];
	unsigned char view_axis[CSS_ANIMATIONS];
	struct css_length inset[CSS_ANIMATIONS][2];
};

/* The text of a length or keyword of a timeline value, as its caller writes it. */
struct css_timeline_text {
	const uint16_t *units;
	size_t length;
};

/* Whether the scroll timeline properties are known (they are unless BROWSER_SCROLL_TIMELINE=off, read once). */
int css_timelines_enabled(void);
/*
 * The part of a timeline that a range name covers, as the scroll from the start of the writing direction (CSS pixels;
 * returns 0 when the timeline has no extent), and where an edge of animation-range is on the timeline in percent (end
 * nonzero for animation-range-end, whose normal is the timeline's end).
 */
int css_timeline_range(const struct css_timeline_state *state, int name, double *from, double *to);
double css_timeline_edge(const struct css_timeline_state *state, const struct css_range_edge *edge, int end);
/*
 * Write one entry of the timeline values as computed and declared values show it: an entry of animation-timeline
 * (kind, scroller, axis, name, and view()'s insets as texts), an entry of a range edge (start nonzero for the start),
 * a view-timeline-inset, and an axis.
 */
int css_timeline_write_use(int kind, int scroller, int axis, const struct vm_string *name, const struct css_timeline_text *insets, struct wb_units *out);
int css_timeline_write_edge(int name, const struct css_timeline_text *offset, int start, struct wb_units *out);
int css_timeline_write_inset(const struct css_timeline_text *insets, struct wb_units *out);
int css_timeline_write_axis(int axis, struct wb_units *out);
/* Writes a declared value of a timeline property in its canonical form; *handled is 0 for another property or a value this does not read. */
int css_timeline_canonical(struct vm_heap *heap, const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
/* The most longhands a scroll timeline shorthand has. */
#define CSS_TIMELINE_LONGHANDS	3
/*
 * The longhand's part of a timeline shorthand's value (css_timeline_shorthand_part), and the shorthand's value made
 * of its longhands' values (css_timeline_join, *found 0 when they cannot be written as one).
 */
int css_timeline_shorthand_part(struct vm_heap *heap, const struct vm_string *shorthand, const struct vm_string *value, const char *longhand, struct wb_units *out, int *found);
int css_timeline_join(struct vm_heap *heap, const char *shorthand, const struct css_timeline_text *values, unsigned count, struct wb_units *out, int *found);

/* The lists of the animations (each longhand that lists a value for every animation has one). */
enum {
	CSS_ANIM_LIST_NAME,
	CSS_ANIM_LIST_DURATION,
	CSS_ANIM_LIST_DELAY,
	CSS_ANIM_LIST_PLAY_STATE,
	CSS_ANIM_LIST_TIMING,
	CSS_ANIM_LIST_ITERATIONS,
	CSS_ANIM_LIST_DIRECTION,
	CSS_ANIM_LISTS
};

/*
 * The animations of a multiple animation-name, with the lists they come
 * from.
 *
 * A style keeps the first entry of every list in its own animation_*
 * fields, and points at one of these only when some list has more than one
 * entry.  The structure is kept once for each different content by the
 * engine, so two styles with the same lists share it and a byte comparison
 * of the styles stays right.  Every slot past a list's count is zero, and
 * slot 0 holds the same value as the style's field.
 */
struct css_animation_more {
	/* How many entries each list has (at least one). */
	int count[CSS_ANIM_LISTS];
	struct vm_string *name[CSS_ANIMATIONS];
	float duration[CSS_ANIMATIONS];
	float delay[CSS_ANIMATIONS];
	int paused[CSS_ANIMATIONS];
	struct vm_string *timing[CSS_ANIMATIONS];
	float iterations[CSS_ANIMATIONS];
	int direction[CSS_ANIMATIONS];
	/* Whether a time was written as the duration (0: auto). */
	unsigned char timed[CSS_ANIMATIONS];
};

/* One animation of a style with every list resolved to the entry that belongs to it. */
struct css_animation {
	struct vm_string *name;
	float duration;
	float delay;
	int paused;
	struct vm_string *timing;
	float iterations;
	int direction;
	int forwards;
	int backwards;
	int composite;
	/* Whether a time was written as the duration (0: auto, which a scroll timeline fills). */
	int timed;
};

/* How a border image's edge or middle tiles fill their area, along one axis. */
enum css_border_image_repeat {
	CSS_BORDER_IMAGE_STRETCH,
	CSS_BORDER_IMAGE_REPEAT,
	CSS_BORDER_IMAGE_ROUND,
	CSS_BORDER_IMAGE_SPACE
};

/*
 * The border image of a style: the five border-image longhands as the cascade
 * computed them.
 *
 * A style points at one of these only when some longhand is not its initial
 * value.  The engine keeps one for each different content, so two styles with
 * the same border image share it and a byte comparison of the styles stays
 * right.  Sides are top, right, bottom, left.
 */
struct css_border_image {
	/* The image's URL (an atom; NULL for none or a gradient). */
	struct vm_string *image;
	/* The gradient (in the engine's arena; NULL for none or a URL). */
	const struct css_gradient *gradient;
	/* Whole image-set() for computed border-image-source; NULL when declared directly. */
	const struct css_image_set *image_set;
	float density;
	/* The slice: CSS_UNIT_NUMBER (the image's pixels) or CSS_UNIT_PERCENT. */
	struct css_length slice[4];
	int fill;
	/* The width: CSS_UNIT_NUMBER (times the border width), CSS_UNIT_PX, CSS_UNIT_PERCENT or CSS_UNIT_AUTO. */
	struct css_length width[4];
	/* The outset: CSS_UNIT_NUMBER (times the border width) or CSS_UNIT_PX. */
	struct css_length outset[4];
	/* How the tiles repeat across and down. */
	int repeat[2];
};

/* The values of table-layout. */
enum css_table_layout {
	CSS_TABLE_LAYOUT_AUTO,
	CSS_TABLE_LAYOUT_FIXED
};

/* The individual transform properties that are not none (css_style.transform_own). */
#define CSS_OWN_TRANSLATE 1
#define CSS_OWN_ROTATE 2
#define CSS_OWN_SCALE 4

/*
 * The bits of color-scheme (css_style.color_scheme): the schemes the element supports, only (which keeps a browser from forcing
 * another), and that dark is written before light (the computed value keeps the order).
 */
#define CSS_COLOR_SCHEME_LIGHT 1
#define CSS_COLOR_SCHEME_DARK 2
#define CSS_COLOR_SCHEME_ONLY 4
#define CSS_COLOR_SCHEME_DARK_FIRST 8

/* The bytes of a style's bits of the properties an !important declaration sets (css_style.animation_held). */
#define CSS_STYLE_HELD_BYTES 56

/*
 * The inherited SVG properties a transition moves, without the values running transitions show: what an element's own
 * transitions of them go to (the after-change values), the cascade's and the animations' values, or an inherited one's parent's.
 */
struct css_svg_target {
	uint32_t fill_color;
	uint32_t stroke_color;
	int fill_kind;
	int stroke_kind;
	float fill_opacity;
	float stroke_opacity;
	struct css_length stroke_width;
	float stroke_miterlimit;
	struct css_length stroke_dashoffset;
};

/*
 * The inherited text properties a transition moves, without the values running transitions show: what an element's own
 * transitions of them go to (the after-change values), the cascade's and the animations' values, or an inherited one's parent's.
 */
struct css_text_target {
	float font_weight;
	struct css_length line_height;
	struct css_length text_indent;
	struct css_length letter_spacing;
	struct css_length word_spacing;
	struct css_length text_underline_offset;
	struct css_length tab_size;
	float font_stretch;
	int font_adjust_metric;
	float font_adjust;
	float border_spacing[2];
	uint32_t caret_color;
	uint32_t accent_color;
	uint32_t text_fill_color;
	uint32_t text_stroke_color;
	int caret_set;
	int accent_set;
	int text_fill_set;
	int text_stroke_set;
};

/*
 * The colors a style keeps the written space of (struct css_spaced_color), one for each property and one for each place in a
 * list of shadows or of filter functions (its drop-shadow()), the inherited ones first: those before
 * CSS_COLOR_SLOT_INHERITED_END pass to the children.
 */
enum css_color_slot {
	CSS_COLOR_SLOT_COLOR,
	CSS_COLOR_SLOT_TEXT_EMPHASIS,
	CSS_COLOR_SLOT_TEXT_FILL,
	CSS_COLOR_SLOT_TEXT_STROKE,
	CSS_COLOR_SLOT_ACCENT,
	CSS_COLOR_SLOT_CARET,
	CSS_COLOR_SLOT_FILL,
	CSS_COLOR_SLOT_STROKE,
	CSS_COLOR_SLOT_TEXT_SHADOW,
	CSS_COLOR_SLOT_INHERITED_END = CSS_COLOR_SLOT_TEXT_SHADOW + CSS_SHADOWS,
	CSS_COLOR_SLOT_BACKGROUND = CSS_COLOR_SLOT_INHERITED_END,
	CSS_COLOR_SLOT_BORDER_TOP,
	CSS_COLOR_SLOT_BORDER_RIGHT,
	CSS_COLOR_SLOT_BORDER_BOTTOM,
	CSS_COLOR_SLOT_BORDER_LEFT,
	CSS_COLOR_SLOT_OUTLINE,
	CSS_COLOR_SLOT_COLUMN_RULE,
	CSS_COLOR_SLOT_TEXT_DECORATION,
	CSS_COLOR_SLOT_STOP,
	CSS_COLOR_SLOT_FLOOD,
	CSS_COLOR_SLOT_LIGHTING,
	CSS_COLOR_SLOT_BOX_SHADOW,
	CSS_COLOR_SLOT_FILTER_SHADOW = CSS_COLOR_SLOT_BOX_SHADOW + CSS_SHADOWS,
	CSS_COLOR_SLOT_BACKDROP_SHADOW = CSS_COLOR_SLOT_FILTER_SHADOW + CSS_FILTERS,
	CSS_COLOR_SLOTS = CSS_COLOR_SLOT_BACKDROP_SHADOW + CSS_FILTERS
};

/*
 * A color written with currentcolor inside a color function, before it is worked out: the declaration's text, with its var()
 * and light-dark() replaced, the property it is the value of (a shorthand's whole value), the longhand of that value the
 * color is and, in a list of shadows or of filter functions, which item's it is (0 for a color of its own).  Kept by the
 * engine.
 */
struct css_color_formula {
	const uint16_t *text;
	size_t length;
	int property;
	int longhand;
	int item;
	int quirks;
};

/*
 * The color a property of a style was written in a space of its own (lab(), oklch(), color() and the like), kept for its
 * computed value; the style draws with its 8-bit color.  A style's nodes are a list, at most one for each slot, shared
 * between the styles of the same list and never changed.
 */
struct css_spaced_color {
	const struct css_spaced_color *next;
	/* The property's slot (enum css_color_slot) and the 8-bit color it draws with: a node whose color is not the style's is stale. */
	int slot;
	uint32_t packed;
	/* The space (enum css_color_space), a bit for each missing component (bit 3 the alpha), the components in the space, the alpha. */
	int space;
	unsigned none;
	double c[3];
	double alpha;
	/*
	 * What the color is worked out of again with an inheriting element's color (NULL: nothing), and the color it was worked
	 * out with.  A color with a formula and no space of its own has a space of -1.
	 */
	const struct css_color_formula *formula;
	uint32_t with;
};

/*
 * The computed style of one element: every property this pass knows, with
 * lengths in pixels where they do not depend on the layout.  Colors are
 * 0xAARRGGBB, not premultiplied.
 */
/* The bit of css_style.font_non_shorthand set for font-optical-sizing: none (the bit of its property, counted from font-kerning). */
#define CSS_FONT_OPTICAL_NONE	(1U << 7)

/* The bit of css_style.flex_keywords that says align-content was declared stretch (its initial normal is kept as stretch). */
#define CSS_FLEX_CONTENT_STRETCH	0x8000000U

struct css_style {
	/* The box; display_root is set when a block or list-item display's inner type is flow-root. */
	int display;
	int display_root;
	/* Whether an inline or inline-block display is also a list item. */
	int display_item;
	/* Whether the display is -webkit-box, and whether its -webkit-line-clamp applies (enum css_legacy_box). */
	int legacy_box;
	/* Whether a table-row-group display is a header or a footer group (enum css_table_group). */
	int table_group;
	/* Whether the display is ruby or ruby-text (enum css_ruby). */
	int ruby;
	/* Whether the inner display is math (CSS_DISPLAY_MATH), which only a MathML element keeps. */
	int math;
	int position;
	int float_side;
	int clear;
	int overflow_x;
	int overflow_y;
	int visibility;
	/* Nonzero when visibility was specified as collapse (visibility stays 1 for hidden-equivalent layout/paint). */
	int visibility_collapse;
	/* overlay: 1 (auto) while the element is in the top layer (an open popover, a modal dialog) or a transition keeps it there, else 0 (none). */
	int overlay;
	struct css_length width;
	struct css_length height;
	struct css_length min_width;
	struct css_length max_width;
	struct css_length min_height;
	struct css_length max_height;
	struct css_length margin[4];
	struct css_length padding[4];
	struct css_length offset[4];
	int box_sizing;
	int box_decoration_break;
	/* content-visibility: 0 visible, 1 auto, 2 hidden (the content is skipped and the box is size-contained). */
	int content_visibility;

	/*
	 * Anchor positioning: the sums of the insets and sizes whose unit is
	 * CSS_UNIT_ANCHOR (in the engine's arena), the box's anchor names, its
	 * default anchor (position-anchor; NULL for auto), and the names
	 * anchor-scope limits to its subtree (all of them when
	 * anchor_scope_all).
	 */
	const struct css_anchor_expr *anchor[CSS_ANCHOR_SLOTS];
	const struct css_anchor_names *anchor_names;
	struct vm_string *position_anchor;
	/* The keyword of a position-anchor that names no anchor: 0 normal, 1 none, 2 auto. */
	int position_anchor_kind;
	/* The shadow trees (their root nodes; NULL for the document's) the anchor names and the anchor references were declared in. */
	const void *anchor_names_tree;
	const void *anchor_tree;
	const void *anchor_scope_tree;
	const void *try_tree;
	/* view-transition-name: NULL for none, "match-element", or the custom identifier; view-transition-class: none (NULL) or the identifiers joined by spaces (atoms). */
	struct vm_string *view_transition_name;
	struct vm_string *view_transition_class;
	/* The one animation's name (NULL for none), its duration and delay in seconds, and whether it is paused. */
	struct vm_string *animation_name;
	/* The root of the tree of the style rule that wrote animation-name (NULL for the document); it is only compared, never read. */
	const void *animation_tree;
	float animation_duration;
	unsigned char animation_timed;
	float animation_delay;
	int animation_paused;
	/* The timing function as text: a keyword, "steps N position" or "bezier a b c d" (NULL for ease). */
	struct vm_string *animation_timing;
	/* animation-iteration-count (a negative number is infinite), animation-direction (normal, reverse, alternate, alternate-reverse) and isolation (1 isolate). */
	float animation_iterations;
	int animation_direction;
	int isolation;
	/* The transition and animation lists a script reads: each as the text of its comma-separated list (NULL for the initial value). */
	struct vm_string *transition_property;
	struct vm_string *transition_duration;
	struct vm_string *transition_delay;
	struct vm_string *transition_timing;
	struct vm_string *transition_behavior;
	struct vm_string *animation_fill_mode;
	struct vm_string *animation_composition;
	/* The animations past the first of a multiple animation-name (NULL when every list has one entry). */
	const struct css_animation_more *animation_more;
	/* mix-blend-mode: 0 normal, 1 plus-lighter, 2 and up the other blend modes (css_blend_names). */
	int mix_blend_mode;
	/* zoom: the factor the element's own declaration gives (1 for normal), and the product of it and its ancestors' that scales its lengths. */
	float zoom;
	float zoom_eff;
	/* The zoom the whole document is under: its engine's base zoom (1 when none). */
	float zoom_base;
	const struct css_anchor_names *anchor_scope;
	int anchor_scope_all;
	/* The timelines the element's animations follow, and those it names (NULL while all are initial). */
	const struct css_timeline_uses *timelines;
	const struct css_timeline_names *timeline_names;
	/* position-area's keywords (css_position_area_parse packs them; -1 for none). */
	int position_area;
	/* position-try-fallbacks (NULL for none), position-try-order, and position-visibility's bits (css_position_visibility_parse). */
	const struct css_try_list *position_try;
	/* The style of each entry with a @position-try name (NULL for the others, or a name no rule has). */
	const struct css_try_style *try_styles[CSS_TRY_ENTRIES];
	int position_try_order;
	int position_visibility;

	/*
	 * The box's decoration: each corner's radius, horizontal
	 * then vertical (pixels or a percentage of the border box), the opacity
	 * of the box and its content (0 to 1), its shadows, and its outline
	 * (width and offset in pixels, a border style, a color).
	 */
	struct css_length radius[4][2];
	float opacity;
	/* box-shadow: the shadows, the engine's shared values (css/intern.h; NULL for none) or a layout box's own copy. */
	const struct css_shadow *shadows;
	int shadow_count;
	/* backdrop-filter: the functions applied to what is painted behind the box (shared or the box's own, as the shadows). */
	const struct css_filter *backdrop_filters;
	int backdrop_filter_count;
	/* filter: the functions applied to the box's own painting (its border box, over what was painted; shared or the box's own). */
	const struct css_filter *filters;
	int filter_count;
	/* will-change: what the properties it names would make of the box, as the CSS_WILL_CHANGE_* bits (0 is auto). */
	int will_change_contains;
	/* The names will-change gives, with ", " between them, as an atom (NULL for auto). */
	struct vm_string *will_change_names;
	/* contain: size 1, layout 2, paint 4, style 8, inline-size 16. */
	unsigned contain;
	/* touch-action: the specified keywords as CSS_TOUCH_ACTION_* bits; 0 is auto. Not inherited. */
	unsigned touch_action;
	/* fill and stroke (inherited): the color, and whether the paint is none, a color or currentcolor (each user resolves currentcolor against its own color). */
	uint32_t fill_color;
	uint32_t stroke_color;
	int fill_kind;
	int stroke_kind;
	/*
	 * The paint server of fill and stroke (inherited): the atom of the url() as written, or NULL for none; when it is set, the kind and
	 * the color above are its fallback.  The SVG properties that go with them (all inherited): the opacities, the stroke's width and
	 * miter limit, the line cap (0 butt, 1 round, 2 square), the line join (0 miter, 1 round, 2 bevel), the fill rule (0 nonzero, 1
	 * evenodd), the text anchor (0 start, 1 middle, 2 end) and the dominant baseline (0 auto, 1 alphabetic, 2 middle, 3 central, 4
	 * hanging, 5 mathematical, 6 ideographic, 7 text-before-edge, 8 text-after-edge).
	 */
	float fill_opacity;
	float stroke_opacity;
	struct css_length stroke_width;
	float stroke_miterlimit;
	struct css_length stroke_dashoffset;
	const struct css_length *stroke_dashes;
	unsigned stroke_dash_count;
	int stroke_linecap;
	int stroke_linejoin;
	int fill_rule;
	int clip_rule;
	int mask_type;
	int text_anchor;
	int dominant_baseline;
	struct vm_string *fill_url;
	struct vm_string *stroke_url;
	/* What the transitions of the fill, the stroke and the properties that go with them go to (see css_svg_target). */
	struct css_svg_target svg_target;
	/* Whether a reference above names its fallback (none included): read only with the URL, it keeps url(...) alone apart from url(...) none. */
	int fill_url_fallback;
	int stroke_url_fallback;
	/* A gradient stop's color (currentcolor made the element's color) and opacity (neither inherited). */
	uint32_t stop_color;
	float stop_opacity;
	/* A filter primitive's flood color and opacity and its lighting color (currentcolor made the element's color; none inherited). */
	uint32_t flood_color;
	float flood_opacity;
	uint32_t lighting_color;
	/*
	 * text-shadow (inherited): the first text_shadow_count shadows in their declared order, the first drawn on top (the rest
	 * zeroed).  A color may be CSS_CURRENT_COLOR, which each user resolves against its own text's color.
	 */
	struct css_shadow text_shadows[CSS_SHADOWS];
	int text_shadow_count;
	/* The outline's width as used (0 for a style of none), and as the cascade gave it: what inherit passes on. */
	float outline_width;
	float outline_width_cascaded;
	/* -webkit-text-stroke-width, the width of the outline drawn over the glyphs (0: none). */
	float text_stroke_width;
	/* -webkit-text-stroke-color, the outline's color when set (not set: currentcolor, the color). */
	uint32_t text_stroke_color;
	int text_stroke_set;
	/* -webkit-text-fill-color, the color glyphs are filled with when set (not set: currentcolor, the color). */
	uint32_t text_fill_color;
	int text_fill_set;
	/* accent-color, what a checked checkbox or radio button and a slider's value are filled with when set (CSS_CURRENT_COLOR: the color; not set: auto, the control's own). */
	uint32_t accent_color;
	int accent_set;
	/* caret-color, what the text caret is drawn in (CSS_CURRENT_COLOR or not set: auto, the color). */
	uint32_t caret_color;
	int caret_set;
	int outline_style;
	/* Nonzero when outline-style was specified as auto (outline_style stays CSS_BORDER_SOLID for paint). */
	int outline_style_auto;
	uint32_t outline_color;
	float outline_offset;

	/* Whether a declaration of the cascade gave outline-style a value (the user agent's focus ring then yields to the author's outline). */
	int outline_style_declared;

	/* clip-path: url(): the reference as written (an atom; NULL for none), which the painting looks up. */
	struct vm_string *clip_url;
	/* marker-start, marker-mid, marker-end: url() atom, or NULL for none (inherited). */
	struct vm_string *marker_start_url;
	struct vm_string *marker_mid_url;
	struct vm_string *marker_end_url;
	/* clip-path: circle(), ellipse(), inset(), polygon() (path() as the polygon around it) or a box alone, with its reference box; NULL for none. */
	const struct css_shape *clip_shape;
	/*
	 * clip: rect() of a positioned box: whether it is clipped, and the
	 * rectangle's edges from the border box's top left (top, right, bottom,
	 * left; an auto edge is the box's own edge).
	 */
	int clip_rect;
	struct css_length clip_edges[4];
	/* shape-outside (NULL for none), shape-margin and shape-image-threshold of a float. */
	const struct css_shape *shape_outside;
	struct css_length shape_margin;
	float shape_threshold;
	int vertical_align;
	struct css_length vertical_offset;
	int z_index;
	int z_index_auto;
	/* The border widths as used: none for a side's style makes its width 0. */
	float border_width[4];
	/* The border widths as the cascade gave them, before a style of none made them 0: what inherit passes on. */
	float border_width_cascaded[4];
	int border_style[4];
	uint32_t border_color[4];
	/*
	 * The colors that were currentcolor before the cascade put the color in (a transition compares the keyword, not the color,
	 * and inherit passes on the keyword): bits 0 to 3 the border sides, bit 4 the background color, bit 5 the outline's color,
	 * bit 6 the stop color, bit 7 the flood color, bit 8 the lighting color, bit 9 the column rule's color; then bit n of each list, its n-th item's color (the box shadows, the filters' drop shadows, the
	 * backdrop filters' drop shadows).
	 */
	unsigned current_colors;
	unsigned current_shadows;
	unsigned current_filters;
	unsigned current_backdrops;
	/* The colors written in a space of their own, or NULL (their computed values are written in it). */
	const struct css_spaced_color *spaced_colors;

	/* The colors. */
	uint32_t color;
	/*
	 * The color without the values running transitions show (the after-change color its own transitions go to): what the cascade
	 * and the animations gave, or what an inherited color's parent has here.
	 */
	uint32_t color_target;
	/* Only painting uses visited link color; script-visible computed color stays unvisited. */
	uint32_t paint_color;
	uint32_t background_color;

	/*
	 * The background image: its URL as the style sheet wrote it (an atom,
	 * which lives as long as the heap; NULL for none), how it repeats,
	 * where it sits (x and y: pixels or a percentage of the room left in the
	 * padding box) and its size (contain, cover, or a width and height, each
	 * pixels, a percentage of the padding box or auto).
	 */
	struct vm_string *background_image;
	/* How many image pixels make a CSS pixel of the background image (image-set()'s resolution, 1 otherwise). */
	float background_density;
	/* The background image when it is a gradient (in the engine's arena; NULL for none). */
	const struct css_gradient *background_gradient;
	/* Whole image-set() for computed background-image of layer 0; else NULL. */
	const struct css_image_set *background_image_set;
	int background_repeat;
	int background_repeat_axes;
	/* background-clip: 0 border-box, 1 padding-box, 2 content-box, 3 text (the glyphs of the box's text). */
	int background_clip;
	/* background-origin: enum css_background_origin. */
	int background_origin;
	int background_attachment;
	struct css_length background_position[2];

	/* The functions of transform in order (the engine's shared values, css/intern.h, or a layout box's own copy; NULL for none). */
	const struct css_transform_op *transform_ops;
	int transform_op_count;

	/* transform-origin (pixels or a percentage of the border box); a box with no children and no lines is scaled about it. */
	struct css_length transform_origin[2];
	float transform_origin_z;
	/* perspective-origin: x and y (default 50% 50%). */
	struct css_length perspective_origin[2];

	/* backface-visibility: hidden, and transform-style: preserve-3d (0: the initial values). */
	int backface_hidden;
	int transform_3d;

	/* transform-box (enum css_transform_box); selects the reference box for transform-origin and transform percentages. */
	int transform_box;

	/* Whether transform is anything but none (the box then contains its descendants out of the flow). */
	int transform_set;

	/* perspective: pixels, not negative, or CSS_UNIT_NONE (any other value contains the descendants out of the flow, as a transform does). */
	struct css_length perspective;

	/*
	 * The individual transform properties, applied in the order translate, rotate, scale and then transform: the
	 * translation (x and y in pixels, or a percentage of the border box; z in pixels), the rotation (its axis and its
	 * angle in degrees; it is not painted), the scale (one is no scale), and which of them are not none.
	 */
	struct css_length translate_own[2];
	float translate_own_z;
	float rotate_own[4];
	float scale_own[3];
	int transform_own;

	/*
	 * offset-rotate: the angle in degrees (reverse is auto with 180 degrees more), and whether it is the angle alone
	 * rather than added to the direction of the path (zero, auto 0deg, is the initial value).
	 */
	float offset_rotate;
	int offset_rotate_fixed;

	/*
	 * offset-path (NULL: none), offset-distance, offset-position (0 normal, 1 auto, 2 the position) and offset-anchor
	 * (not set: auto); zero is the initial value of each.
	 */
	const struct css_offset_path *offset_path;
	struct css_length offset_distance;
	int offset_position_kind;
	struct css_length offset_position[2];
	int offset_anchor_set;
	struct css_length offset_anchor[2];

	/*
	 * scroll-margin (pixels; no percentage; top, right, bottom, left) and scroll-padding (not negative; pixels, a
	 * percentage, CSS_UNIT_CALC or CSS_UNIT_AUTO, the initial value).
	 */
	float scroll_margin[4];
	struct css_length scroll_padding[4];

	/*
	 * CSS Scroll Snap, none of them inherited: scroll-snap-type (CSS_SNAP_* axis and mandatory bit; 0 is none),
	 * scroll-snap-align (CSS_SNAP_ALIGN_* for the block and then the inline axis; the keywords name logical sides,
	 * resolved against the scroll container's writing mode) and scroll-snap-stop (CSS_SNAP_STOP_*).
	 */
	unsigned char scroll_snap_type;
	unsigned char scroll_snap_align[2];
	unsigned char scroll_snap_stop;

	/*
	 * overscroll-behavior-x and -y (CSS_OVERSCROLL_*), scrollbar-width (CSS_SCROLLBAR_*), scrollbar-gutter
	 * (CSS_GUTTER_*) and scroll-behavior (CSS_SCROLL_BEHAVIOR_*), none of them inherited.
	 */
	unsigned char overscroll_x;
	unsigned char overscroll_y;
	unsigned char scrollbar_width;
	unsigned char scrollbar_gutter;
	unsigned char scroll_behavior;

	/*
	 * column-rule: the width (pixels with the zoom applied; it stays 3 when the style is none), the style
	 * (CSS_BORDER_*) and the colour.
	 */
	float column_rule_width;
	int column_rule_style;
	uint32_t column_rule_color;

	/*
	 * contain-intrinsic-width and -height (not negative; pixels, CSS_UNIT_CALC or CSS_UNIT_NONE, the initial value)
	 * and whether auto came with each.
	 */
	struct css_length contain_intrinsic[2];
	uint8_t contain_intrinsic_auto[2];

	/* overflow-clip-margin: the box the clip of overflow: clip starts from (enum css_clip_box), and how far outside it the clip is, in pixels (not negative). */
	uint8_t clip_margin_box;
	float clip_margin;

	/* The SVG geometry properties x, y, cx, cy, r, rx and ry (rx and ry start as CSS_UNIT_AUTO, the others as 0px). */
	struct css_length svg_geometry[7];

	/*
	 * The pixels an <svg>'s width and height attributes give through var() (a unitless number or a length in px), which are
	 * its natural size: 0 for an attribute with no var(), negative for one whose var() gave no such value (not inherited).
	 */
	float svg_side[2];
	/*
	 * Which sides a presentational hint still holds with a length (1 << side): no later value took the side from it, so the
	 * attribute is a CSS size there like any other one's.
	 */
	int svg_side_hinted;

	/* aspect-ratio: the ratio as width over height (zero for none), and whether auto came with it (the initial value is auto alone). */
	float aspect_ratio;
	int aspect_auto;

	/* object-fit and object-position (pixels or a percentage of the free room; initially 50% 50%). */
	int object_fit;
	struct css_length object_position[2];
	/* overflow-anchor: whether the element and what is inside may hold the scroll in place (css_overflow_anchor). */
	int overflow_anchor;
	int background_size_keyword;
	struct css_length background_size[2];
	/* The layers past the first of a multiple background (NULL when every list has one entry). */
	const struct css_background_more *background_more;
	/*
	 * The mask's first layer (mask-image and the -webkit- names): its image's URL (an atom; NULL for none or a
	 * gradient), its resolution, its gradient (in the engine's arena; NULL for none), and how it repeats, is placed and
	 * is sized in the border box, as the background's fields are.
	 */
	struct vm_string *mask_image;
	float mask_density;
	const struct css_gradient *mask_gradient;
	const struct css_image_set *mask_image_set;
	int mask_repeat;
	int mask_repeat_axes;
	struct css_length mask_position[2];
	int mask_size_keyword;
	struct css_length mask_size[2];
	/* The layers of the mask (NULL when there is one layer and its origin, clip, composite and mode are the initial ones). */
	const struct css_mask_more *mask_more;
	/* The border image (NULL while all five of its longhands have their initial values). */
	const struct css_border_image *border_image;

	/*
	 * The font.  font_size_keyword tracks whether the size follows the
	 * keyword scale: 0 for an absolute size, 1 through 8 for the absolute
	 * size keywords xx-small through xxx-large (4 is initial medium), and
	 * 9 for a relative size (em, percentage, smaller, larger) derived from
	 * a keyword scale, which rescales on a change to or from monospace.
	 */
	float font_size;
	/*
	 * The size without the values running transitions show (the after-change size its own transitions go to): what the cascade
	 * and the animations gave, measured from the parent's after-change size.
	 */
	float font_size_target;
	int font_size_keyword;
	float font_weight;
	/* Whether the text is slanted (any font_style but normal), which picks the face. */
	int font_italic;
	/* The form of font-style (css_font_style), and for an oblique angle the angle in degrees (not zero). */
	int font_style;
	float font_oblique;
	/* font-variant-caps (css_font_caps), font-stretch (percentage, initial 100), and non-shorthand font-* mask. */
	uint8_t font_variant_caps;
	float font_stretch;
	uint16_t font_non_shorthand;
	/* font-kerning (css_font_kerning). */
	uint8_t font_kerning;
	/* The bits of the words of the other font-variant longhands (css_font_variant_write writes them back). */
	uint16_t font_ligatures;
	uint16_t font_numeric;
	uint8_t font_east_asian;
	uint8_t font_position;
	uint8_t font_emoji;
	uint8_t font_alternates;
	/* font-language-override's language system (NULL: normal). */
	struct vm_string *font_language_override;
	/* Whether font-variant-east-asian asks for proportional-width. */
	uint8_t font_east_asian_proportional;
	/* Resolved computed values for font-feature-settings and font-variation-settings (NULL for initial). */
	struct vm_string *font_feature_settings;
	struct vm_string *font_variation_settings;
	/* font-size-adjust: what of a face it measures (css_font_adjust; none: 0) and the ratio of the font size that measure takes. */
	int font_adjust_metric;
	float font_adjust;
	/* font-palette (css_font_palette), and the name of an @font-palette-values rule when it names one (else NULL). */
	int font_palette;
	struct vm_string *font_palette_name;
	int generic_family;
	struct vm_string *families[CSS_FAMILIES_MAX];
	int family_count;
	/* A bit for each family (the first the lowest) that is a generic family's keyword; a quoted name is not one. */
	uint32_t family_generics;
	/* The palette number (text/palette.h) of each family's colour glyphs, as font-palette and the rules decide (0: normal). */
	uint16_t font_palettes[CSS_FAMILIES_MAX];
	/* The language of the text (css_language): the nearest declaration of the element or its ancestors. */
	int language;

	/* The text. */
	struct css_length line_height;
	int text_align;
	/* Whether text-align was a -webkit- alignment keyword (blocks align too, and tables do not inherit it). */
	int text_align_webkit;
	/* text-align-last (css_text_align: auto, start, end, left, right, center or justify), for a block's last line and each before a forced break. */
	int text_align_last;
	struct css_length text_indent;
	/* The spacing added after each grapheme cluster (pixels, or a percentage of the font size; zero for normal). */
	struct css_length letter_spacing;
	/* The spacing added after each word-separator character (pixels, or a percentage of the font size; zero for normal). */
	struct css_length word_spacing;
	/* What the transitions of the font's weight, the line height, text-indent and the spacings go to (see css_text_target). */
	struct css_text_target text_target;
	/* The distance between tab stops: CSS_UNIT_NUMBER (times a space with its spacing) or CSS_UNIT_PX (not negative; inherited). */
	struct css_length tab_size;
	int direction;
	/* unicode-bidi (enum css_unicode_bidi; not inherited). */
	int unicode_bidi;
	int writing_mode;
	/* sideways-lr (1) or sideways-rl (2), reported as written; writing_mode is then vertical-lr or vertical-rl. */
	int writing_sideways;
	int text_orientation;
	/* text-combine-upright (enum css_text_combine). */
	int text_combine;
	int container_type;
	/* container-name: none (NULL) or the names joined by spaces (an atom). */
	struct vm_string *container_name;

	/* Tables: the spacing between the cells (across, then down, in pixels), and whether the borders collapse. */
	float border_spacing[2];
	int border_collapse;
	int caption_side;
	/* ruby-position, ruby-align and ruby-overhang. */
	int ruby_position;
	int ruby_align;
	int ruby_overhang;
	/* math-style, math-shift (both css_math_style) and math-depth (all inherited). */
	int math_style;
	int math_depth;
	int math_shift;
	/*
	 * text-emphasis (inherited): the mark (css_emphasis_mark), whether it is
	 * the open one, the string drawn when the mark is one, the color (or
	 * currentcolor), and text-emphasis-position: under, and left (else over
	 * and right).
	 */
	int text_emphasis_mark;
	int text_emphasis_open;
	struct vm_string *text_emphasis_text;
	uint32_t text_emphasis_color;
	int text_emphasis_current_color;
	int text_emphasis_under;
	int text_emphasis_left;
	/* table-layout (css_table_layout; not inherited). */
	int table_layout;
	/* Multiple columns: column-count (0 for auto), column-width in pixels (0 for auto), column-fill, column-span, and the breaks (css_break_*). */
	int multicol_count;
	float multicol_width;
	int multicol_fill;
	int multicol_span;
	int break_before;
	int break_after;
	int break_inside;
	/* orphans and widows: the fewest lines of a block before a break and after it (1 or more; inherited). */
	int orphans;
	int widows;
	/*
	 * orphans and widows without the values running transitions show (the after-change values their own transitions go to): what
	 * the cascade and the animations gave, or what an inherited value's parent has here.
	 */
	int orphans_target;
	int widows_target;
	int white_space;
	int text_wrap_style;
	/* text-box-trim (css_text_box_trim bits; not inherited) and text-box-edge (CSS_TEXT_BOX_EDGE_PAIR; inherited). */
	int text_box_trim;
	int text_box_edge;
	/* text-spacing-trim (css_text_spacing_trim). */
	uint8_t text_spacing_trim;
	/* The keyword properties of enum css_hint: all but the first (resize) are inherited. */
	uint8_t hints[CSS_HINT_COUNT];
	/* text-size-adjust: a percentage, negative for auto (inherited). */
	float text_size_adjust;
	int text_transform;
	int text_overflow;
	/* -webkit-box-orient (enum css_box_orient) and -webkit-line-clamp (the most lines shown; 0 is none). */
	int box_orient;
	int line_clamp;
	int appearance;
	/* field-sizing (css_field_sizing), which is not inherited. */
	int field_sizing;
	/* Of a <progress>, a <meter> and the boxes inside them: whether the theme's look stands (the appearance is not none, and the page's sheets give the element no background and no border). */
	int native_look;
	int word_break;
	int line_break;
	int hyphens;
	int overflow_wrap;
	int cursor;
	/* The images before cursor's keyword (in the engine's arena; NULL for none). */
	const struct css_cursor_images *cursor_images;
	/* pointer-events (css_pointer; inherited): a box of none is not the target of the pointer. */
	int pointer_events;
	/* user-select (css_user_select; inherited): whether the pointer and a copy take the text. */
	int user_select;
	/* Whether the element is inert (the inert attribute on it or above it, or a display a transition holds after the cascade gave none): no box of it is the target of the pointer. */
	int inert;
	/* image-rendering: 0 auto (and -webkit-optimize-contrast, which Chrome smooths like it), 1 pixelated, 2 crisp-edges (an image is scaled by its nearest texels), 3 -webkit-optimize-contrast (named apart only for the computed value). */
	int image_rendering;
	/* color-scheme: 0 for normal, else the CSS_COLOR_SCHEME_ bits; inherited. */
	int color_scheme;
	/* Nonzero when the color scheme this element is used in is dark (what light-dark() and the system colors read). */
	int scheme_dark;
	/* The lines of text decoration its text draws (CSS_DECORATION_UNDERLINE, _OVERLINE and _LINE_THROUGH): those its text-decoration-line sets, and those its parent carries on to it (the cascade decides where they stop). */
	int underline;
	int text_decoration_line;
	int text_decoration_thickness_kind;
	struct css_length text_decoration_thickness;
	/* text-underline-offset: CSS_UNIT_AUTO, or the distance of an underline below the baseline (a percentage is of the font size). */
	struct css_length text_underline_offset;
	int text_decoration_style;
	int text_decoration_skip_ink;
	uint32_t text_decoration_color;
	int text_decoration_current_color;
	int list_style;
	struct vm_string *list_style_text;	/* The string of CSS_LIST_STRING or the name of CSS_LIST_NAMED (an atom), else NULL. */
	/*
	 * list-style-image: the URL as written (an atom; NULL for none) with how
	 * many image pixels make a CSS pixel (image-set()), or a gradient (in the
	 * engine's arena).  A marker shows it in place of its characters.
	 */
	struct vm_string *list_style_image;
	const struct css_gradient *list_style_gradient;
	const struct css_image_set *list_style_image_set;
	float list_style_density;
	/* list-style-position: 1 for inside. */
	int list_style_inside;

	/*
	 * Generated content: what content gives a ::before or
	 * ::after (content_kind, and the list of its items, in the
	 * engine's arena), and for an element, which of its pseudo-elements some rule
	 * matches (1 << CSS_PSEUDO_ELEMENT_*), so the layout asks for their
	 * styles only then.
	 */
	int content_kind;
	const struct css_content *content;
	/* content: none as written, which normal is not: a ::marker shows nothing, where normal leaves it the list style's marker. */
	int content_none;
	/* quotes (NULL is auto), and the counter lists (NULL is none), in the engine's arena. */
	const struct css_quotes *quotes;
	const struct css_counter_list *counter_reset;
	const struct css_counter_list *counter_increment;
	const struct css_counter_list *counter_set;
	int pseudo_elements;
	/* A highlight's style: what its rules and those of the highlights above it gave (CSS_HIGHLIGHT_*); the rest is the text's own. */
	uint32_t highlight_declared;
	/*
	 * For an element: a sum that tells which rules for its pseudo-elements match it (it differs
	 * when the set differs, and on a page with shadow trees when the order of their sheets in a
	 * tree, or their trees, differ), so a change of that shows in a comparison of two styles; 0
	 * for a pseudo-element's own style.
	 */
	uint32_t pseudo_rules;
	/* The part of pseudo_rules of ::selection rules, which change no box. */
	uint32_t selection_rules;
	/* The part of pseudo_rules of ::target-text rules, which change no box either. */
	uint32_t target_rules;

	/* Flexible boxes: the container's, then the item's. */
	int flex_direction;
	int flex_wrap;
	int justify_content;
	int justify_items;
	int align_items;
	int align_content;
	struct css_length row_gap;
	struct css_length column_gap;

	/* Grids: the container's templates, then the item's places. */
	/* The templates' tracks: the engine's shared values (css/intern.h; NULL for none), or a layout box's own copy (layout_box_own_tracks). */
	const struct css_track *columns;
	int column_count;
	const struct css_track *rows;
	int row_count;
	struct css_track_repeat column_repeat;
	struct css_track_repeat row_repeat;
	/*
	 * The line names of the templates, column_count + 1 (and row_count + 1)
	 * lines from the first, and the named areas; all in the declaring
	 * sheet's arena, NULL for none.
	 */
	const struct css_name_lines *column_names;
	const struct css_name_lines *row_names;
	/* A subgrid axis's value as it serializes (in the engine's arena), or NULL. */
	const char *column_subgrid;
	const char *row_subgrid;
	/* The line names a subgrid axis lists, structured (NULL when it lists none or is no subgrid). */
	const struct css_subgrid_names *column_subgrid_names;
	const struct css_subgrid_names *row_subgrid_names;
	/* A template with a repeat() as written, ems in pixels (what an element that is not a grid container reports), or NULL. */
	const char *column_declared;
	const char *row_declared;
	const struct css_grid_areas *areas;
	/* A subgrid: area edges inherited from ancestor grids on each axis (in the layout tree's arena). */
	const struct css_grid_area_edge *column_outer_areas;
	int column_outer_area_count;
	const struct css_grid_area_edge *row_outer_areas;
	int row_outer_area_count;
	const struct css_track *auto_columns;
	int auto_column_count;
	const struct css_track *auto_rows;
	int auto_row_count;
	int grid_auto_flow;
	struct css_grid_place grid_column;
	struct css_grid_place grid_row;
	float flex_grow;
	float flex_shrink;
	struct css_length flex_basis;
	int align_self;
	/*
	 * Which of justify-content, align-content, align-items and align-self was written flex-start or flex-end (and safe or
	 * unsafe, and more); CSS_FLEX_CONTENT_STRETCH tells a declared align-content: stretch from the initial normal.
	 */
	unsigned flex_keywords;
	/* Which of align-items (4), align-self (8) and justify-self (0x100) is last baseline (stored as end). */
	unsigned last_baselines;
	int justify_self;
	int order;

	/*
	 * The element's custom properties (inherited; its own first, then its
	 * parent's), in the style engine's arena: good while the engine that
	 * computed the style lives.
	 */
	const struct css_custom *custom;
	/*
	 * The custom properties without the values running transitions show (the after-change values, which the transitions of the
	 * element's children go to), while transitions of registered ones change custom; NULL when none does.
	 */
	const struct css_custom *custom_after;

	/* The properties an !important declaration sets, one bit per property (by the cascade's number, a group by its first): animations leave them. */
	unsigned char animation_held[CSS_STYLE_HELD_BYTES];
};

/*
 * What a line is aligned by (css_text_align), last when no wrap ends it: the
 * value, which may be start or end, and the side it stands at by the style's
 * direction: left, right, center or justify (cascade.c).
 */
int css_text_align_value(const struct css_style *style, int last);
int css_text_align_line(const struct css_style *style, int last);

/* Whether a style is a list item, block-level or inline-level (cascade.c). */
int css_style_list_item(const struct css_style *style);

/*
 * The style sheets of a document and what the cascade needs: the user
 * agent's sheet and the author's, in document order.
 */
struct css_engine;
struct css_motions;
struct css_intern;

/*
 * One parsed author style sheet (a <style> element's text, or a sheet a
 * <link> or an @import fetched), with its rule index.  A page keeps the
 * sheets it parsed and lends them to each engine it makes, so a sheet is
 * parsed once however often the page is styled again.
 */
struct css_sheet;

/*
 * Resolves a URL a sheet's value names (an atom) against the sheet's own
 * location, into *resolved (an atom of the same heap); returns 0 or an
 * errno value (EINVAL leaves the URL as it is).
 */
typedef int (*css_url_resolver)(void *context, const struct vm_string *url, struct vm_string **resolved);

/*
 * The same for a URL a style attribute names, against the base URL its element's URLs belong to (the element is the one whose
 * attribute it is).
 */
typedef int (*css_element_url_resolver)(void *context, const struct dom_element *element, const struct vm_string *url, struct vm_string **resolved);

/*
 * The same against a base URL (an atom): the URLs a var() value ends with
 * belong to where the declaration that used var() was written.
 */
typedef int (*css_base_url_resolver)(void *context, const struct vm_string *base, const struct vm_string *url, struct vm_string **resolved);

/*
 * Finds a query container's content box size in pixels: the
 * page answers from its last layout; 0 when the container was not laid
 * out there, which the engine counts (css_engine_container_missed).
 */
typedef int (*css_container_lookup)(void *context, const struct dom_element *container, float *width, float *height);

/* What of a face font-size-adjust holds to a share of the font size (CSS_FONT_ADJUST_NONE: the property is none). */
enum css_font_adjust {
	CSS_FONT_ADJUST_NONE,
	CSS_FONT_ADJUST_EX_HEIGHT,
	CSS_FONT_ADJUST_CAP_HEIGHT,
	CSS_FONT_ADJUST_CH_WIDTH,
	CSS_FONT_ADJUST_IC_WIDTH,
	CSS_FONT_ADJUST_IC_HEIGHT
};

/* font-palette: normal, a palette for a light or a dark background, or the name of an @font-palette-values rule. */
enum css_font_palette {
	CSS_FONT_PALETTE_NORMAL,
	CSS_FONT_PALETTE_LIGHT,
	CSS_FONT_PALETTE_DARK,
	CSS_FONT_PALETTE_NAMED
};

/* One entry of override-colors: its number, its colour, and where the colour is written in the rule's body. */
struct css_palette_color {
	uint32_t entry;
	/* Straight 0xAARRGGBB. */
	uint32_t color;
	size_t start;
	size_t end;
};

/* An @font-palette-values rule. */
struct css_palette_rule {
	/* An atom, with the two hyphens. */
	struct vm_string *name;
	/* The families it names (atoms). */
	struct vm_string **families;
	size_t family_count;
	/* CSS_FONT_PALETTE_NORMAL: base-palette not given; LIGHT, DARK, or NAMED, which means base_index. */
	int base;
	uint32_t base_index;
	struct css_palette_color *colors;
	size_t color_count;
};

/* What of a font a font-relative length is measured by. */
enum css_font_measure {
	/* The advance of the digit 0 (ch), the height of the letter x (ex), of the capitals (cap) and the advance of an ideograph (ic). */
	CSS_FONT_MEASURE_ZERO,
	CSS_FONT_MEASURE_X,
	CSS_FONT_MEASURE_CAP,
	CSS_FONT_MEASURE_IDEOGRAPH,
	/* The ratio of the first face's measure (the key's font_adjust_metric) to its em, which font-size-adjust: from-font takes. */
	CSS_FONT_MEASURE_ASPECT,
	/* The shares of the size a MATH table gives scripts and scripts of scripts (1 is 100 %), which font-size: math takes. */
	CSS_FONT_MEASURE_SCRIPT,
	CSS_FONT_MEASURE_SCRIPT_SCRIPT
};

/*
 * Which measure is asked for, what picks the font a style draws text with,
 * and the size its characters are measured at (in device pixels).  It is the
 * key of a measure the engine keeps.
 */
struct css_zero_font {
	int measure;
	const struct vm_string *families[CSS_FAMILIES_MAX];
	int family_count;
	uint32_t family_generics;
	int generic_family;
	int weight;
	int italic;
	int language;
	float size;
	/* font-size-adjust of the style (css_font_adjust and its ratio), which changes the size the glyphs are measured at. */
	int font_adjust_metric;
	float font_adjust;
	/* What picks the instance of a variable font: font-stretch, font-variation-settings (an atom) and font-optical-sizing: auto. */
	float stretch;
	const struct vm_string *variation_settings;
	int optical;
};

/* Tells a measure (the key's) of a document's font in pixels; negative when no font tells it. */
typedef float (*css_zero_lookup)(void *context, const struct dom_document *document, const struct css_zero_font *font);

/*
 * One query container and the size of its content box, which the container-
 * relative units and the @container rules measure.  element is only compared
 * (the layout is gone by the time it is asked, and the element may be too); a
 * width below 0 says the element went out of the document, so none is known.
 * order is the box's place in tree order, by which the first box of an element
 * is kept.
 */
struct css_container_size {
	const struct dom_element *element;
	float width;
	float height;
	uint32_t order;
};

/* A native ordered top-level source list owns immutable entries until its final release. */
struct css_rule_model;

/*
 * A selector list a script gave (querySelector and the like), parsed once
 * and matched against elements (css_query_parse, css_engine_query_matches).
 */
struct css_query;

/* Structural sources, not normative CSSRule.cssText serialization (rule-model.c). */
int css_rule_model_create(struct css_rule_model **model, struct vm_heap *heap, const uint16_t *units, size_t length);
void css_rule_model_destroy(struct css_rule_model *model);
size_t css_rule_model_count(const struct css_rule_model *model);
uint32_t css_rule_model_id(const struct css_rule_model *model, size_t index);
int css_rule_model_source(const struct css_rule_model *model, uint32_t id, const uint16_t **units, size_t *length, int *type, int *present);
int css_rule_model_text(const struct css_rule_model *model, struct wb_units *units);
/* Gives the @namespace rules of a model, joined, as the text to be put before a rule that is parsed alone (nothing when it has none). */
int css_rule_model_namespaces(const struct css_rule_model *model, struct wb_units *out);
int css_rule_model_insert(struct css_rule_model *model, const uint16_t *units, size_t length, size_t index);
int css_rule_model_delete(struct css_rule_model *model, size_t index);
unsigned css_rule_model_closing(const struct css_rule_model *model, uint32_t id);
int css_rule_model_replace(struct css_rule_model *model, const uint16_t *units, size_t length, size_t index);
/*
 * The @import rules of a model: the one that begins at a place of the text the cascade parses (the original text, or the text
 * css_rule_model_text writes when edited); whether a rule is still listed; the URL one @import's text names; and a rewrite in
 * place with new text of the same URL.
 */
uint32_t css_rule_model_import_at(const struct css_rule_model *model, int edited, size_t start);
int css_rule_model_present(const struct css_rule_model *model, uint32_t id);
int css_rule_import_url(struct vm_heap *heap, const uint16_t *units, size_t length, struct wb_buffer *url, int *named);
int css_rule_model_rewrite_import(struct css_rule_model *model, const uint16_t *units, size_t length, uint32_t id);

/*
 * What of a sheet reaches past its tree, so that an engine cannot take the sheet in or out alone (css_sheet_wide): the
 * @keyframes, @font-face, @property, @layer, @position-try and @import rules and the counters and quotes; and, set by a
 * gatherer for a tree, a <link> element in it.
 */
#define CSS_SHEET_WIDE_KEYFRAMES	0x01U
#define CSS_SHEET_WIDE_FONT_FACE	0x02U
#define CSS_SHEET_WIDE_PROPERTY		0x04U
#define CSS_SHEET_WIDE_LAYER		0x08U
#define CSS_SHEET_WIDE_POSITION_TRY	0x10U
#define CSS_SHEET_WIDE_IMPORT		0x20U
#define CSS_SHEET_WIDE_COUNTERS		0x40U
#define CSS_SHEET_WIDE_LINK		0x80U
/* Told with those by css_engine_sheets_end: a sheet that differs has a style rule. */
#define CSS_SHEET_HAS_RULES		0x100U
/* Told too: a sheet of the document that differs has an @font-palette-values rule. */
#define CSS_SHEET_HAS_PALETTES		0x200U

/* Sheets (parser.c). */
int css_sheet_create(struct css_sheet **sheet, struct vm_heap *heap, const uint16_t *units, size_t length);
/*
 * A sheet of the keyframes of a script's animation: its keyframe selectors may be percentages below 0% or past 100%
 * (the offsets of a timeline's range names, computed), which the text of a page may not.
 */
int css_sheet_create_script(struct css_sheet **sheet, struct vm_heap *heap, const uint16_t *units, size_t length);
/* The same, of a document in quirks mode when quirks is nonzero; and whether a sheet was parsed so. */
int css_sheet_create_quirks(struct css_sheet **sheet, struct vm_heap *heap, const uint16_t *units, size_t length, int quirks);
int css_sheet_is_quirks(const struct css_sheet *sheet);
/* One more holder of a sheet; css_sheet_destroy lets one go, and the last one frees it. */
void css_sheet_destroy(struct css_sheet *sheet);
struct css_sheet *css_sheet_hold(struct css_sheet *sheet);
/* How many holders a sheet has. */
unsigned css_sheet_holds(const struct css_sheet *sheet);
/* What of a sheet reaches past its tree (CSS_SHEET_WIDE_*; 0: nothing). */
unsigned css_sheet_wide(const struct css_sheet *sheet);
int css_sheet_create_property(struct css_sheet **sheet, struct vm_heap *heap, const uint16_t *name, size_t name_length, const uint16_t *syntax, size_t syntax_length, int inherits, const uint16_t *initial, size_t initial_length);
size_t css_sheet_import_count(const struct css_sheet *sheet);
size_t css_sheet_font_face_count(const struct css_sheet *sheet);
const struct css_font_face *css_sheet_font_face(const struct css_sheet *sheet, size_t index);
struct vm_string *css_sheet_import(const struct css_sheet *sheet, size_t index);
size_t css_sheet_rule_count(const struct css_sheet *sheet);
const struct css_media *css_sheet_import_media(const struct css_sheet *sheet, size_t index);
/* Where an @import's at-keyword is in the text the sheet was parsed from. */
size_t css_sheet_import_start(const struct css_sheet *sheet, size_t index);
/* Resolves the URLs the sheet names; base (an atom, or NULL) is kept by the declarations whose values are known only per element. */
int css_sheet_resolve_urls(struct css_sheet *sheet, struct vm_string *base, css_url_resolver resolve, void *context);

/* A sheet whose first part (no heap) was parsed on another thread (parser.c); css_sheet_prepare asks stop now and then and ends with ECANCELED once it returns non-zero. */
struct css_prepared;
int css_sheet_prepare(const uint16_t *units, size_t length, int (*stop)(void *context), void *stop_context, struct css_prepared **prepared);
int css_sheet_finish(struct css_prepared *prepared, struct vm_heap *heap, int quirks, struct css_sheet **sheet);
void css_prepared_destroy(struct css_prepared *prepared);

/* The selector lists of scripts (parser.c, cascade.c). */
int css_query_parse(struct vm_heap *heap, const uint16_t *units, size_t length, struct css_query **query);
/* The same, of a document in quirks mode when quirks is nonzero: its class and id names are folded. */
int css_query_parse_quirks(struct vm_heap *heap, const uint16_t *units, size_t length, int quirks, struct css_query **query);
void css_query_destroy(struct css_query *query);
/* The states of the user's doings (DOM_USER_*) a list asks (index.c). */
unsigned css_query_user_states(const struct css_query *query);

/* The inline style of scripts (parser.c, values.c). */
int css_declaration_valid(struct vm_heap *heap, const uint16_t *units, size_t length, int *valid);
int css_declaration_valid_quirks(struct vm_heap *heap, const uint16_t *units, size_t length, int quirks, int *valid);
int css_quirks_value_serialize(const uint16_t *name, size_t name_length, const uint16_t *units, size_t length, struct wb_units *out, int *handled);
int css_supports_condition(struct vm_heap *heap, const uint16_t *units, size_t length, int *holds);
const char *css_property_name(size_t index);
const char *css_property_standard_name(const uint16_t *name, size_t length);
/* The standard longhand of a -webkit- longhand of a mask that takes words of its own, or NULL for any other name. */
const char *css_mask_legacy_standard(const struct vm_string *name);
/* Writes a valid value of such a -webkit- longhand in the standard words (one with a function as it is). */
int css_mask_legacy_words(const uint16_t *units, size_t length, struct wb_units *out);
int css_number_serialize(const uint16_t *units, size_t length, int integers, int zero_lengths, struct wb_units *out, int *handled);
int css_case_serialize(const uint16_t *name, size_t name_length, const uint16_t *units, size_t length, struct wb_units *out, int *handled);
int css_color_url_serialize(const uint16_t *units, size_t length, struct wb_units *out, int *handled);
/*
 * Writes the computed text of a style's color (the property's slot, the 8-bit color it has, whether that is currentcolor) in
 * the space it was written in, when the style has it (*handled 1); otherwise nothing is written.
 */
int css_computed_spaced_color(const struct css_style *style, int slot, uint32_t color, int current, struct wb_units *out, int *handled);
/* Writes a color in the space it was written in, as a computed value does ("lab(50 20 30)", "color(srgb 1 0 0)"). */
int css_spaced_color_text(const struct css_spaced_color *color, struct wb_units *out);
int css_decoration_line_parse(const uint16_t *units, size_t length, int *lines);
int css_serialize_ident(const struct vm_string *name, struct wb_units *out);
int css_serialize_ident_units(const uint16_t *units, size_t length, struct wb_units *out);
int css_line_names_serialize(const struct css_line_names *names, struct wb_units *out);

/* Whether two written track lists have the same tracks and repeats, so that they mix track by track. */
int css_grid_declared_alike(const char *a, const char *b);

/*
 * Writes a written track list again with the tracks of a mixed list (its repeats written out, count of them) in place of its own.
 * EINVAL for a list it does not fit, ENOTSUP for a length it cannot write, ENOMEM.
 */
int css_grid_declared_mixed(const char *declared, const struct css_track *tracks, int count, struct wb_units *out);
const struct css_line_names *css_name_line(const struct css_name_lines *names, int line);
void css_subgrid_lines(const struct css_subgrid_names *declared, int count, struct css_line_names *lines);
int css_grid_line_serialize(const struct css_grid_place *place, int end, struct wb_units *out);
int css_grid_lines_serialize(const struct css_grid_place *place, struct wb_units *out);
int css_grid_area_serialize(const struct css_grid_place *row, const struct css_grid_place *column, struct wb_units *out);
int css_grid_areas_serialize(const struct css_grid_areas *areas, struct wb_units *out);
struct vm_string *css_grid_area_at(const struct css_grid_areas *areas, int row, int column);
int css_grid_declaration_serialize(struct vm_heap *heap, const uint16_t *units, size_t length, struct wb_units *out, int *handled);
const char *const *css_grid_shorthand_longhands(const struct vm_string *name);
const char *const *css_flex_shorthand_longhands(const struct vm_string *name);
int css_flex_shorthand_parts(const struct vm_string *shorthand, const struct vm_string *value, struct wb_units *canonical, struct wb_units parts[3], int *found);
int css_position_area_serialize(int packed, struct wb_units *out);
int css_position_area_serialize_declared(int packed, struct wb_units *out);
int css_try_fallbacks_serialize(const struct css_try_list *list, struct wb_units *out);
int css_try_order_serialize(int order, struct wb_units *out);
const char *const *css_anchor_shorthand_longhands(const struct vm_string *name);
int css_anchor_shorthand_part(struct vm_heap *heap, const struct vm_string *value, const char *longhand, struct wb_units *out, int *found);
int css_filter_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_contain_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_shadow_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_shape_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_value_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_font_variant_write(const struct css_style *style, int part, struct wb_units *out);
int css_offset_path_data_write(const char *data, int absolute, struct wb_units *out);
int css_offset_path_data_compatible(const char *a, const char *b);
int css_offset_path_data_same(const char *a, const char *b);
int css_offset_path_data_mix(const char *a, const char *b, float share, char **out, size_t *out_length);
/* Makes the commands of shape() a path() is, its numbers times scale; EINVAL for text that is not a path.  The commands are the caller's. */
int css_offset_path_commands(const char *data, float scale, struct css_length *from, struct css_shape_command **commands, unsigned *count);

/* Room a shape mixed by css_shape_mix borrows its points, commands and path() text from (zeroed before, freed after). */
struct css_shape_room {
	struct css_length (*points)[2];
	struct css_shape_command *commands;
	char *path_data;
	/* The zoom a path()'s numbers are scaled by when it mixes with shape() (0 is 1); kept over css_shape_room_free. */
	float zoom;
};

/* The mix and the sum of two lengths, a calculation among them kept as one (css/motion.c). */
struct css_length css_motion_length_mix(const struct css_length *a, const struct css_length *b, float share, struct css_calc_holder *holder);
struct css_length css_motion_length_add(const struct css_length *a, const struct css_length *b, struct css_calc_holder *holder);

/* Two transform lists and two rotations between and on one another (css/transform-mix.c). */
/* Mixes two transform lists at share into out (room for CSS_TRANSFORMS); returns how many functions it wrote. */
int css_transform_list_mix(const struct css_transform_op *a, int a_count, const struct css_transform_op *b, int b_count, float share, struct css_calc_holder *holder, struct css_transform_op *out);
/* Accumulates a transform list onto the one under it into out (room for CSS_TRANSFORMS); returns how many functions it wrote. */
int css_transform_list_accumulate(const struct css_transform_op *under, int under_count, const struct css_transform_op *value, int value_count, struct css_calc_holder *holder, struct css_transform_op *out);
/* Mixes two rotations (an axis and an angle in degrees) at share. */
void css_rotation_mix(const float *a, const float *b, float share, float *out);
/* Puts one rotation on another: the angles summed about one axis, the product of the two otherwise. */
void css_rotation_add(const float *under, const float *value, float *out);

/* Basic shapes between two others (css/shape-mix.c). */
int css_shape_mixable(const struct css_shape *a, const struct css_shape *b, int add);
int css_shape_mix(struct css_calc_holder *holder, const struct css_shape *a, const struct css_shape *b, float share, int add, struct css_shape *out, struct css_shape_room *room);
void css_shape_room_free(struct css_shape_room *room);
int css_shape_same(const struct css_shape *a, const struct css_shape *b);
int css_offset_shorthand_part(struct vm_heap *heap, const struct vm_string *value, const char *longhand, struct wb_units *out, int *found);
int css_offset_canonical(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
/*
 * The longhands' values of a shorthand an element's style keeps as one
 * declaration, as css_whole_split reads them: names and absent are the
 * longhands' names and their words when nothing is said, layers how many
 * layers the value has, and wide whether it is a CSS-wide keyword.
 */
#define CSS_WHOLE_MAX	19U

enum {
	CSS_WHOLE_BACKGROUND,
	CSS_WHOLE_MASK,
	CSS_WHOLE_POSITION,
	CSS_WHOLE_TRANSITION,
	CSS_WHOLE_FONT,
	CSS_WHOLE_BORDER_IMAGE
};

struct css_whole {
	const char *const *names;
	const char *const *absent;
	size_t count;
	size_t layers;
	int kind;
	int wide;
	struct wb_units parts[CSS_WHOLE_MAX];
};

void css_whole_init(struct css_whole *whole);
void css_whole_release(struct css_whole *whole);
int css_border_image_tidy(const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
/* Writes the gradients of a declared value as they are serialized; *handled is 0 when the value stays as written. */
int css_gradient_tidy(const struct vm_string *value, struct wb_units *out, int *handled);
int css_whole_split(const struct vm_string *shorthand, const struct vm_string *value, int plain, struct css_whole *whole, int *found);
int css_whole_set(struct css_whole *whole, const struct vm_string *longhand, const struct vm_string *value, int *known, int *changed);
int css_whole_join(const struct css_whole *whole, struct wb_units *out, int *known);
int css_whole_position(const struct css_whole *whole, struct wb_units *out, const char **name);
int css_whole_size(const struct vm_string *value, struct wb_units *out, int *handled);
int css_position_part(const struct vm_string *shorthand, const struct vm_string *value, const struct vm_string *longhand, struct wb_units *out, int *found);
int css_anchor_canonical(struct vm_heap *heap, const struct vm_string *name, const struct vm_string *value, struct wb_units *out, int *handled);
int css_position_visibility_serialize(int bits, struct wb_units *out);
int css_position_area_regions(int packed, int cb_mode, int cb_direction, int self_mode, int self_direction, int *x0, int *x1, int *y0, int *y1);
int css_grid_shorthand_part(struct vm_heap *heap, const struct vm_string *shorthand, const struct vm_string *value, const char *longhand, struct wb_units *out, int *found);
int css_decoration_line_serialize(int lines, struct wb_units *out);
int css_decoration_shorthand_serialize(const uint16_t *units, size_t length, struct wb_units *shorthand, struct wb_units *line, struct wb_units *thickness, struct wb_units *style, struct wb_units *color);

/* The engine (cascade.c). */
int css_engine_create(struct css_engine **engine, struct vm_heap *heap);
void css_engine_set_visited_lookup(struct css_engine *engine, int (*lookup)(void *, struct dom_element *), void *context);
/*
 * Sets who judges what dom_control_validity cannot (:valid, :invalid, :user-valid and :user-invalid):
 * check is given in *flags the DOM_VALIDITY_* bits left unknown and writes
 * the ones of them that the control has.
 */
void css_engine_set_control_check(struct css_engine *engine, int (*check)(void *, struct dom_element *, unsigned *), void *context);
/* Tells how a control stands to the :valid, :invalid, :user-valid and :user-invalid of the engine's sheets: 0 neither (or no selector asks), 1 valid, 2 invalid, -1 not known. */
int css_engine_control_validity(struct css_engine *engine, struct dom_element *element);
void css_engine_destroy(struct css_engine *engine);
int css_engine_add_sheet(struct css_engine *engine, const uint16_t *units, size_t length);
int css_engine_add_sheet_origin(struct css_engine *engine, const uint16_t *units, size_t length, int origin);
/*
 * An engine holds each sheet added to it (css_engine_add_parsed, css_engine_add_layered) until it goes, so its adder may let its
 * own holder go at any time; css_engine_add_owned takes the caller's holder.  The media lists stay the adder's.
 */
int css_engine_add_parsed(struct css_engine *engine, struct css_sheet *sheet, const struct css_media *const *media, size_t media_count);
int css_engine_add_owned(struct css_engine *engine, struct css_sheet *sheet, const struct css_media *const *media, size_t media_count, size_t number);

/*
 * The cascade layers of a sheet with @import rules, which are ordered before and among those of the sheets it imports.  Before the
 * imported sheets are added, css_engine_layers_begin notes the sheet (imported itself by the import-th @import of the sheet
 * noted as within; 0 for none) and gives its number, 0 when it has no layers to note.  css_engine_layers_import then names
 * the layers that come before each @import's sheet, and css_engine_add_layered adds the sheet with the rest of its layers.
 * When one of these fails after the sheet was noted, css_engine_layers_drop forgets it before the sheet is freed.
 */
int css_engine_layers_begin(struct css_engine *engine, const struct css_sheet *sheet, const struct css_media *const *media, size_t media_count, size_t within, size_t import, size_t *number);
int css_engine_layers_import(struct css_engine *engine, size_t number, size_t import);
int css_engine_add_layered(struct css_engine *engine, struct css_sheet *sheet, const struct css_media *const *media, size_t media_count, size_t number);
void css_engine_layers_drop(struct css_engine *engine, size_t number);
void css_engine_set_owner(struct css_engine *engine, struct dom_element *owner);

/* Tells the engine that a page has shadow trees, so its selectors stay in their own tree. */
void css_engine_set_shadow_scopes(struct css_engine *engine);
size_t css_engine_sheet_count(const struct css_engine *engine);
const struct css_sheet *css_engine_sheet(const struct css_engine *engine, size_t index);
/* Tells whether the @font-face rules of one of the engine's sheets are the document's: a sheet of the document tree whose media hold. */
int css_engine_sheet_fonts(const struct css_engine *engine, size_t index);
/* A mark of what the media of the document tree's sheets with @font-face rules answer now (0: no media decides any). */
uint64_t css_engine_font_media(const struct css_engine *engine);
int css_engine_names_attribute(const struct css_engine *engine, const struct vm_string *name);
/* Tells whether an attr() of one of the engine's sheets may read the attribute (NULL: any attribute). */
int css_engine_names_generated_attribute(const struct css_engine *engine, const struct vm_string *name);
/* Tells whether the style attribute of an element (or the text its inline declarations came from) has an attr(). */
int css_engine_inline_reads_attributes(const struct css_engine *engine, const struct dom_element *element);
void css_engine_set_owner_from(struct css_engine *engine, size_t first, struct dom_element *owner);

/* Turns off (1) or on (0) the value an @keyframes animation gives to the filters and the grid tracks of a computed style (a script reading the unanimated value). */
void css_animation_off(int off);
int css_style_animation_held(const struct css_style *style, const char *name);
/* The bit of a property (by its CSS name) in a style's bits of the properties; -1 for an unknown name. */
int css_style_animation_bit(const struct css_style *style, const char *name);
/* The property whose bit a property name has in the bits (its first longhand; -1 for an unknown name), and the bit a property has in a style's bits (-1 for none). */
int css_animation_property(const char *name);
int css_style_animation_key(const struct css_style *style, int property);
/* Adds the bits of the properties an element's @keyframes animations declare (by its style): all of them to declared, those of the ones with an effect now to bits; gives whether it added one. */
int css_engine_animated_properties(const struct css_engine *engine, const struct dom_element *element, const struct css_style *style, unsigned char bits[CSS_STYLE_HELD_BYTES], unsigned char declared[CSS_STYLE_HELD_BYTES]);
int css_animation_is_off(void);
/* Forbids (1) or allows (0) the calling thread to compute styles; a compute on a thread that is forbidden stops at an assertion (it is the thread of a layout's subtree, not the one that holds the lend).  Reports what it was, to be put back. */
int css_compute_forbid(int forbid);
void css_engine_set_scope(struct css_engine *engine, struct dom_node *scope);
/*
 * Takes the sheets of shadow trees out of an engine (it holds them until it goes), the others keeping their order.  0, or
 * EBUSY while a lane is open or the engine is shared, or ENOMEM, with the engine as it was.
 */
int css_engine_remove_scopes(struct css_engine *engine, const struct dom_node *const *scopes, size_t count);
/*
 * Brings a kept engine up to the page's sheets as they are now.  begin takes the author's sheets out; the caller adds the
 * page's sheets again (with css_engine_add_* and the calls that note their owner and scope), and end, which must follow every
 * begin that returned 0, also after a failed add, compares the two lists.  Between them the list is half made: nothing may
 * read it or compute a style.  begin returns 0, or EBUSY (a lane is open or the engine is shared), EINVAL (a user agent's
 * sheet in a layer) or ENOMEM with the engine as it was.  end makes old the kept styles the differing sheets may reach, gives
 * how many styles the engine kept (*styles) and how many of them it made old (*retired), and returns the CSS_SHEET_WIDE_*
 * and CSS_SHEET_HAS_RULES bits of the differing sheets (0: nothing a style can see differs).
 */
int css_engine_sheets_begin(struct css_engine *engine);
unsigned css_engine_sheets_end(struct css_engine *engine, size_t *retired, size_t *styles);
int css_engine_parse_media(struct css_engine *engine, const uint16_t *units, size_t length, const struct css_media **media);

/* Computes a view timeline's inset given as text with a subject's style, and tells whether a text is one (0, EINVAL or ENOMEM). */
int css_engine_timeline_inset(struct css_engine *engine, const uint16_t *units, size_t length, const struct css_style *style, struct css_length *inset);
/*
 * Computes an edge of animation-range (end nonzero: animation-range-end) a
 * script wrote as text, on an element's style: EINVAL for another text.
 */
int css_engine_timeline_edge(struct css_engine *engine, const uint16_t *units, size_t length, const struct css_style *style, int end, struct css_range_edge *edge);
int css_timeline_inset_valid(struct vm_heap *heap, const uint16_t *units, size_t length);
int css_timeline_range_text(struct vm_heap *heap, const uint16_t *units, size_t length, int *name, size_t *from, size_t *to);
/* Tells whether a media list (with its parents; NULL for none) holds in the engine's environment now. */
int css_engine_media_holds(const struct css_engine *engine, const struct css_media *media);
/* The pixels an em is worth where no element has one (the initial font size), as in a media query. */
#define CSS_MEDIA_EM_PIXELS 16.0f

struct css_token;
struct css_style_query;

/* What a media query is tested against: the viewport (CSS pixels), the color scheme, the resolution (dppx) and the screen (CSS pixels; 0 or less: the viewport stands for it). */
struct css_media_env {
	float width;
	float height;
	int dark;
	/* Nonzero when the program's window is fullscreen (the display-mode media feature). */
	int fullscreen;
	float resolution;
	float device_width;
	float device_height;
	/* Nonzero when scripting is enabled for the document (the scripting media feature). */
	int scripting;
	/* The font sizes em (ex, ch, cap, ic) and rem (rch) are measured against: the initial one for @media. */
	float em;
	float rem;
	/* The line heights lh and rlh are measured against, or 0 for a normal one of em or rem (@media). */
	float lh;
	float rlh;
	/* The viewport the viewport units are measured against: width and height themselves for @media. */
	float viewport_width;
	float viewport_height;
	/* For a container condition, nonzero when the container has no size of its own: what its size features ask is unknown. */
	int sizeless;
	/* For a container condition, nonzero when the container's writing mode is vertical; only the inline-size and block-size features read it. */
	int vertical;
	/*
	 * Gives the CSS pixels of one font unit (measure, CSS_FONT_MEASURE_*; root: of the root's font) where there is a font to
	 * ask, as for a container condition; NULL or negative: the units are ratios of em and rem.  measure_context is handed to
	 * it.
	 */
	float (*measure)(void *context, int measure, int root);
	void *measure_context;
	/*
	 * Gives the width (vertical 0) or the height (1) in CSS pixels the container-relative units are measured against, as
	 * for a container condition, with measure_context too; NULL: the viewport's.
	 */
	float (*query_size)(void *context, int vertical);
	/* Answers a query inside a container condition's style() (1, 0, or -1 for unknown), with measure_context too; NULL: unknown. */
	int (*style)(void *context, const struct css_style_query *query);
};
int css_media_text_matches(const uint16_t *units, size_t length, const struct css_media_env *env, int *matches);
/*
 * Writes a media query list written as text as CSSOM serializes it into out
 * (the queries joined by ", "); ends (of size_t) gets where each query ends.
 * Returns 0, or ENOMEM.
 */
int css_media_text_canonical(const uint16_t *units, size_t length, struct wb_units *out, struct wb_vector *ends);
/*
 * Writes an @container prelude as CSSOM serializes it: for each query its
 * name and then its condition (either may be empty), ", " after each part;
 * ends (of size_t) gets where each part ends.  *valid is 0 for a prelude
 * that drops its rule.  Returns 0, or ENOMEM.
 */
int css_container_text_canonical(const uint16_t *units, size_t length, struct wb_units *out, struct wb_vector *ends, int *valid);
/*
 * Reads an @font-palette-values rule from its prelude and body text into *rule, whose names are atoms of heap and whose
 * lists are in arena.  *valid is 0 when the name is not one <dashed-ident>; a bad descriptor is only dropped.
 * Returns 0, or ENOMEM.
 */
int css_palette_rule_parse(struct vm_heap *heap, struct wb_arena *arena, const uint16_t *prelude, size_t prelude_length, const uint16_t *body, size_t body_length, struct css_palette_rule *rule, int *valid);

/* The navigation descriptor of an @view-transition rule: not written, auto, or none. */
enum css_view_transition_navigation {
	CSS_VIEW_TRANSITION_UNSET,
	CSS_VIEW_TRANSITION_AUTO,
	CSS_VIEW_TRANSITION_NONE
};
/*
 * Reads an @view-transition rule from its prelude and body text for the CSSOM: *navigation (enum
 * css_view_transition_navigation), *has_types (nonzero when a types descriptor reads) and the atoms of its types, pushed
 * to types (a vector of struct vm_string *).  *valid is 0 when the rule has a prelude; a bad descriptor is only dropped.
 * https://drafts.csswg.org/css-view-transitions-2/#view-transition-rule
 * Returns 0, or ENOMEM.
 */
int css_view_transition_rule_parse(struct vm_heap *heap, const uint16_t *prelude, size_t prelude_length, const uint16_t *body, size_t body_length, int *navigation, struct wb_vector *types, int *has_types, int *valid);
/*
 * Reads what the last @view-transition rule of the document that applies says: nonzero when a navigation makes a
 * transition (navigation: auto), and its types, the first capacity of them into types (the engine's atoms) and their
 * number into *count.  O(1) when no sheet has such a rule.
 */
int css_engine_navigation_transition(struct css_engine *engine, struct vm_string **types, size_t capacity, size_t *count);
/*
 * Writes a family name of an @font-palette-values rule as CSSOM shows it: as it is when it reads back as one identifier
 * that names a family, else as a string.  Returns 0, or ENOMEM.
 */
int css_palette_family_write(const struct vm_string *family, struct wb_units *out);
/* Parses an @property rule's prelude and body into its CSSOM descriptors; *valid is 0 when the rule is invalid. Returns 0, or ENOMEM. */
int css_property_rule_parse(struct vm_heap *heap, const uint16_t *prelude, size_t prelude_length, const uint16_t *body, size_t body_length, struct wb_units *name_out, struct wb_units *syntax_out, int *inherits_out, struct wb_units *initial_out, int *has_initial_out, int *valid_out);
/* Reads a sizes attribute written as text and gives the width in pixels of the source size it names for the environment (0, or ENOMEM). */
int css_sizes_text_width(const uint16_t *units, size_t length, const struct css_media_env *env, float *width);
void css_engine_set_viewport(struct css_engine *engine, float width, float height);
void css_engine_set_color_scheme(struct css_engine *engine, int dark);
/* Sets whether the program's window is fullscreen, which display-mode tests (an engine starts windowed). */
void css_engine_set_window_fullscreen(struct css_engine *engine, int fullscreen);
/* Sets the color scheme the document asks for (its color-scheme meta; the CSS_COLOR_SCHEME_ bits, 0 for none): the one an element whose color-scheme is normal is used in. */
void css_engine_set_page_color_scheme(struct css_engine *engine, unsigned bits);
/* Reads the content of a color-scheme meta (the value of the property, in UTF-16) as its CSS_COLOR_SCHEME_ bits; 0 for normal or a content that is not a color-scheme's. */
unsigned css_color_scheme_bits(const uint16_t *units, size_t length);
/* Tells the engine whether scripting is enabled for its document (an engine starts with it enabled). */
void css_engine_set_scripting(struct css_engine *engine, int scripting);
/* Tells the engine the screen's size in CSS pixels (device-width, device-height); 0 and 0 when not known. */
void css_engine_set_screen(struct css_engine *engine, float width, float height);
/* Sets how the URLs of the style attributes the engine reads are made absolute (NULL: as written). */
void css_engine_set_url_resolver(struct css_engine *engine, css_url_resolver resolve, void *context);
/* Sets how the URLs of an element's style attribute are made absolute, by the element (it is used in place of the resolver above when set). */
void css_engine_set_element_url_resolver(struct css_engine *engine, css_element_url_resolver resolve, void *context);
/* Sets how the URLs a var() value ends with are made absolute by the base of the declaration that used var(). */
void css_engine_set_base_url_resolver(struct css_engine *engine, css_base_url_resolver resolve, void *context);
int css_engine_has_keyframes(const struct css_engine *engine, const void *tree, const struct vm_string *name);
/* The node of a tree a style remembers (animation_tree), when it is among the trees whose rules reach the element; NULL otherwise. */
struct dom_node *css_element_tree(struct dom_element *element, const void *tree);
/* Tells whether any sheet has a rule inside @starting-style. */
int css_engine_has_starting(const struct css_engine *engine);
void css_engine_set_base_zoom(struct css_engine *engine, float zoom);
float css_engine_base_zoom(const struct css_engine *engine);
void css_engine_set_container_lookup(struct css_engine *engine, css_container_lookup lookup, void *context);
/*
 * Sets how the engine measures a font for the ch, ex, cap and ic units; without it
 * ch and ex are half an em, cap 0.66 of one and ic one.
 */
void css_engine_set_zero_lookup(struct css_engine *engine, css_zero_lookup lookup, void *context);
/*
 * Measures again the measures of fonts the engine keeps when the fonts' serial moved (serial names the faces the text
 * has now).  Returns 1 when one changed and every kept style was forgotten, else 0.  No lane may be open.
 */
int css_engine_zero_refresh(struct css_engine *engine, const struct dom_document *document, uint64_t serial);
/* Makes the key of a measure (CSS_FONT_MEASURE_ZERO, _X, _CAP or _IDEOGRAPH) of the initial font at its initial size, which the font units of media queries are measured by. */
void css_media_font_key(int measure, struct css_zero_font *key);
/* One ch, ex, cap or ic (measure, CSS_FONT_MEASURE_*) in pixels for the style being computed at a font size. */
float css_engine_font_measure(struct css_engine *engine, int measure, float font_size);
/* One rex, rcap, rch or ric (measure, CSS_FONT_MEASURE_*) in CSS pixels, measured by the root element's font (no zoom). */
float css_engine_root_measure(struct css_engine *engine, int measure);
/*
 * Keeps the sizes of a document's query containers, ordered by the elements'
 * addresses, for css_engine_container_size; the ones kept before go.  Without
 * memory none is kept and ENOMEM is reported.
 */
int css_engine_set_container_sizes(struct css_engine *engine, const struct css_container_size *sizes, size_t count);
/* A css_container_lookup over the sizes an engine keeps (context: the engine). */
int css_engine_container_size(void *context, const struct dom_element *container, float *width, float *height);
int css_engine_container_missed(const struct css_engine *engine);
size_t css_engine_container_uses(const struct css_engine *engine);
uint32_t css_engine_container_lookups(const struct css_engine *engine);
void css_engine_container_lookups_clear(struct css_engine *engine);
int css_engine_computed_contained(const struct css_engine *engine);
void css_engine_container_use(const struct css_engine *engine, size_t index, const struct dom_element **container, float *width, float *height);
void css_engine_forget_styles(struct css_engine *engine);

/*
 * Retires every kept style that asked for a query container when a container
 * among the ancestors it looked at differs now from what the style was made
 * with (its type, its name, its size as the lookup gives it, or the font size,
 * line height or zoom of one of a size; a height only counts for a container of
 * both sizes, and an unknown size counts as none),
 * and forgets the misses and the sizes used.  A retired style is computed
 * again and compared with the kept one.  Returns how many were retired.
 */
size_t css_engine_containers_retire(struct css_engine *engine, css_container_lookup lookup, void *context);

/*
 * Tells whether some style that met a query container since the styles were
 * last forgotten is not kept for its element (a pseudo-element's, a copy's,
 * or one there was no memory to keep), so css_engine_containers_retire cannot
 * reach it.
 */
int css_engine_container_unkept(const struct css_engine *engine);

/*
 * Frees the shared values (css/intern.h) no kept style holds any more, when
 * enough were added since the last time; to be called where no copy of a
 * style the engine computed is held outside its kept styles and the layout
 * trees (after a display list was built).  Returns how many were freed.
 */
size_t css_engine_sweep_values(struct css_engine *engine);
/* What a change of an element's attribute (kind DOM_CHANGE_ATTRIBUTE, the name given and the value it had), state (DOM_CHANGE_STATE) or children (the child that came in or went out) can restyle: CSS_RESTYLE_*. Elements a :has() is asked of are marked for a new style (dom_changes_mark_style). SELF is the element alone: what inherits from it is reached when its style comes out different. */
#define CSS_RESTYLE_NONE	DOM_RESTYLE_NONE
#define CSS_RESTYLE_SUBTREE	DOM_RESTYLE_SUBTREE
#define CSS_RESTYLE_SIBLINGS	DOM_RESTYLE_SIBLINGS
#define CSS_RESTYLE_ALL		DOM_RESTYLE_ALL
#define CSS_RESTYLE_SELF	DOM_RESTYLE_SELF
#define CSS_RESTYLE_MARKED	DOM_RESTYLE_MARKED
/* With the others: the attribute is one an attr() of a sheet reads, so the boxes generated from it are made again. */
#define CSS_RESTYLE_LAYOUT	DOM_RESTYLE_LAYOUT
/* With the others: drop the kept styles for good (an element that left the document) instead of keeping them to compare with the new ones. */
#define CSS_RESTYLE_DROP	0x10U
/* Alone: every kept style is retired (computed again when asked for and compared with the kept one), none is forgotten. */
#define CSS_RESTYLE_RETIRE_ALL	0x20U
/* With SELF: the element changes only because its animations or transitions moved. */
#define CSS_RESTYLE_TICK	0x80U
/* The states of the user's doings (DOM_USER_*) the engine's sheets name. */
unsigned css_engine_user_states(struct css_engine *engine);
unsigned css_engine_change_scope(struct css_engine *engine, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
void css_engine_invalidate(struct css_engine *engine, struct dom_element *element, unsigned scope);
/*
 * Drops from the engine's kept styles what the changes recorded on a document reach (dom_changes_take_style, which
 * takes the marks): each changed element's, its subtree's or following siblings' as its marks say, and every style when
 * a change asks for all of them.
 */
void css_engine_take_changes(struct css_engine *engine, struct dom_document *document);
/*
 * Tells whether the engine should be made again for the table of kept calculations: the table has few free chunks while
 * the engine holds one (what only its old values hold goes when it does).
 */
int css_engine_calc_short(const struct css_engine *engine);
int css_engine_style_current(struct css_engine *engine, const struct dom_element *element);
/* Brings an element's kept style up to date (computing it into scratch when stale or new) and gives the kept one: 0, ENOENT when the engine keeps none for it, or the error of the computation. */
int css_engine_restyle(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *scratch, const struct css_style **style);
/* Tells whether the walk that brings the styles current must visit every element (otherwise only those marked by dom_changes_mark_restyle, and the ones below an element computed); takes the answer. */
int css_engine_restyle_begin(struct css_engine *engine);
/* The walk stopped before its end: the next one visits every element. */
void css_engine_restyle_abort(struct css_engine *engine);
/* Sets whether the engine marks on the document's nodes the elements whose kept styles go stale (only the engine the page's layout walks does: the marks do not tell engines apart); one that does not makes every walk visit every element. */
void css_engine_set_marks(struct css_engine *engine, int marks);
/* How many styles css_engine_restyle found current. */
uint64_t css_engine_restyle_hits(const struct css_engine *engine);
/* The bytes the engine keeps until it goes: what it took of its arena for computed values, and the tables that find them. */
uint64_t css_engine_arena_bytes(const struct css_engine *engine);
/* Gives the style the engine keeps for an element as it is (nothing computed, no one told), or NULL when it keeps none or a stale one. */
const struct css_style *css_engine_kept_style(struct css_engine *engine, const struct dom_element *element);
/* Tells whether a style makes its box a stacking context without an integer z-index; contained: layout and paint containment apply to the box. */
int css_style_makes_context(const struct css_style *style, int contained);
/* Whether a style's transform-style keeps the depth of its children (what groups the element's painting makes it flat). */
int css_style_preserves_3d(const struct css_style *style);
/* Which way a style's own transform turns its front: 1 towards the viewer, -1 away, 0 when it has no area. */
int css_transform_facing(const struct css_style *style);
/*
 * Tells whether two styles of an element differ only in what is painted of its own box or in its transform (not in what any box is
 * made of); root: the element is the document's root; pseudo_takes: a pseudo-element of it took a value by an explicit inherit.
 */
int css_style_paint_only(const struct css_style *kept, const struct css_style *style, int root, int pseudo_takes);
/* The color a style's text caret is drawn in: caret-color's, or the color for auto and currentcolor. */
uint32_t css_caret_color(const struct css_style *style);
/* Tells whether a pseudo-element's box made of kept can take a style that differs from it only by properties that are only painted. */
int css_style_paint_fits(const struct css_style *kept, const struct css_style *style);
/* Gives a style another's fill and stroke and the properties that go with them (what an inline svg's picture is drawn of). */
void css_style_svg_paint_take(struct css_style *style, const struct css_style *from);
/* Tells whether two styles have the same values of all that css_style_svg_paint_take gives. */
int css_style_svg_paint_same(const struct css_style *style, const struct css_style *from);
/* Tells whether two styles have the same transform (its functions, its origin and the individual transform properties). */
int css_style_transform_same(const struct css_style *kept, const struct css_style *style);
/* Tells whether a style cuts or fades what is drawn inside it as a whole: a clip-path, a mask or an opacity under one. */
int css_style_covers(const struct css_style *style);
/* Sets the function told, in place of the changed one, of an element whose style came out different only in what is painted of its box (NULL: changed is told). */
void css_engine_set_painted(struct css_engine *engine, void (*painted)(void *context, struct dom_element *element), void *context);
/* Sets the function told of an element whose style came out different from the one kept (or had none kept). */
void css_engine_set_changed(struct css_engine *engine, void (*changed)(void *context, struct dom_element *element), void *context);
/*
 * Sets the function told, just before the engine keeps a style in place of another one it kept for an element, of both (the style
 * change of CSS transitions).  It does not run script, and it may be called on the style thread.
 */
void css_engine_set_restyling(struct css_engine *engine, void (*restyling)(void *context, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked), void *context);
/*
 * Sets the motions (the running transitions of the page's elements) the engine's computed styles are changed by.  They belong to
 * the page, which keeps them as it makes its engine again; NULL: the styles are the cascade's alone.
 */
void css_engine_set_motions(struct css_engine *engine, struct css_motions *motions);
/*
 * Sets the engine this one takes the place of: until css_engine_settle, a style the new engine keeps for the first time is told to the
 * restyling function with the style the previous engine kept for the element as the one before.  The previous engine must stay until then.
 */
void css_engine_set_previous(struct css_engine *engine, struct css_engine *previous);
/* The engine set previous (NULL: none), which may have one of its own. */
struct css_engine *css_engine_previous(const struct css_engine *engine);
/* Lets go of the styles kept for what the next ones change from (the engine set previous, and the styles of a whole drop): a layout is done. */
void css_engine_settle(struct css_engine *engine);
/* Tells whether the engine is to be made again: it made many entries of the table of kept calculations while the table has few free chunks. */
int css_engine_calc_crowded(const struct css_engine *engine);
/* How many styles the engine keeps now. */
uint64_t css_engine_kept_styles(const struct css_engine *engine);
uint64_t css_engine_detached_styles(const struct css_engine *engine);
/* Whether a style the engine keeps for an element, stale or not, names an animation (one of a pseudo-element is not kept). */
int css_engine_keeps_animated(const struct css_engine *engine);
/* How many styles the engine computed, how many it gave from the ones it kept and how many it dropped, since it was made. */
void css_engine_counts(const struct css_engine *engine, uint64_t *computed, uint64_t *hits, uint64_t *dropped);
/* A value that stays while every style the engine keeps for an SVG element stays the same and current (no two engines give the same). */
uint64_t css_engine_svg_epoch(const struct css_engine *engine);
/* A value of the engine and its settings: it moves when the engine forgets every style, and no two engines give the same. */
uint64_t css_engine_serial(const struct css_engine *engine);
void css_engine_set_view_transition(struct css_engine *engine, int active, const struct vm_string *const *types, int count);
/*
 * The user agent's rules for the pseudo-elements of the view transition that is shown, as text (length 0: none), read again only when
 * it changes.  They apply to those pseudo-elements alone (and their @keyframes are found), so no element's style is computed again.
 */
int css_engine_set_transition_rules(struct css_engine *engine, const uint16_t *units, size_t length);

/* The properties the table moves (css_motion_channel names them); css_motions_animation_apply's sets have a bit for each. */
enum css_motion_kind {
	CSS_MOTION_TRANSFORM,
	CSS_MOTION_TRANSLATE,
	CSS_MOTION_SCALE,
	CSS_MOTION_CHANNELS
};
/* The channel of the opacity, which an animation gives apart from those channels. */
#define CSS_MOTION_OPACITY_CHANNEL CSS_MOTION_CHANNELS
/* The words of 64 bits of a set of channels: every channel the table moves has a bit of its own. */
#define CSS_MOTION_MASK_WORDS 3
/* A set of channels (css_motion_channel's and the opacity's): a channel is the bit channel % 64 of the word channel / 64; all zero is empty. */
struct css_motion_mask {
	uint64_t word[CSS_MOTION_MASK_WORDS];
};
/* Adds a channel to a set. */
void css_motion_mask_add(struct css_motion_mask *mask, int channel);
/* Adds the channels of another set to a set. */
void css_motion_mask_join(struct css_motion_mask *mask, const struct css_motion_mask *other);

/*
 * The transitions of transform, translate, scale, opacity, flex-grow, flex-shrink, order, the lengths (width, height, their
 * minimums and maximums, margins, paddings, offsets, flex-basis, gaps, stroke-width, line-height, text-indent, letter-spacing,
 * word-spacing and shape-margin), the color and the background color, the widths, colors and offset of the border and the outline,
 * z-index, the color of the text decoration, the SVG paints, colors, opacities and miter limit, font-size, font-weight, orphans,
 * widows, column-count, column-width, box-shadow, text-shadow, filter, clip, grid-template-columns and grid-template-rows (css/motion.c).  A
 * table of the elements that have one, which the page keeps for as long as its document: css_motions_apply changes a computed
 * style to the value a running transition has now, from the time of the clock the page runs on.
 */
int css_motions_create(struct css_motions **motions);
void css_motions_destroy(struct css_motions *motions);
/*
 * Makes the table hold again only the kept calculations (css_calc_keep) its values have now, letting go of those only its old
 * values held; and tells whether it is to do so (it made many entries while the table of them has few free chunks).
 */
void css_motions_rehold(struct css_motions *motions);
int css_motions_calc_crowded(const struct css_motions *motions);
/* Sets the clock the transitions run by, in seconds (without one, the monotonic clock). */
void css_motions_set_clock(struct css_motions *motions, double (*clock)(void *context), void *context);
/* Whether every ancestor above an element is displayed, one is not, or one became displayed with this document change. */
#define CSS_MOTION_SHOWN	0
#define CSS_MOTION_HIDDEN	1
#define CSS_MOTION_CAME		2
/* Reports whether an element has a transition waiting for its first frame. */
int css_motions_begun(struct css_motions *motions, const struct dom_element *element);
/* Ends the transitions of an element that is not shown, and forgets the values a change would start from. */
void css_motions_unshown(struct css_motions *motions, struct dom_element *element);
/*
 * A registered custom property a transition names, whose syntax mixes: its computed values (tokens) now and before (NULL: none),
 * and whether the two mix.
 */
struct css_motion_custom {
	struct vm_string *name;
	int syntax;
	const struct css_token *tokens;
	size_t count;
	const struct css_token *before;
	size_t before_count;
	int mixable;
};

/* What a running transition of a registered custom property shows: its ends and the share between them. */
struct css_motion_custom_shown {
	struct vm_string *name;
	const struct css_token *from;
	size_t from_count;
	const struct css_token *to;
	size_t to_count;
	float share;
};

/* Starts, reverses and ends the transitions of an element's registered custom properties (motion.c). */
int css_motions_customs(struct css_motions *motions, struct dom_element *element, const struct css_style *style,
    const struct css_motion_custom *values, int count, int ticked, struct css_motion_custom_shown *shown, int size, int *shown_count,
    int *started);
int css_motions_has_customs(const struct css_motions *motions, const struct dom_element *element);
const struct css_token *css_motions_custom_kept(struct css_motions *motions, const struct dom_element *element, const struct vm_string *name,
    size_t *count);
int css_motions_custom_named(const struct css_style *style, const struct vm_string *name);

/*
 * Starts, runs and ends the transitions of an element's style (just computed from the cascade), the style it had before (NULL: none)
 * giving the values a first change starts from; gives ENOMEM when it cannot.  starting tells that before is the element's starting
 * style (@starting-style).
 */
int css_motions_apply(struct css_motions *motions, struct css_intern *intern, struct dom_element *element, int pseudo,
    const struct css_style *before, struct css_style *style, int ticked,
    int starting, int *started);
/* Forgets the record of a pseudo-element (CSS_PSEUDO_ELEMENT_*) of an element that has no box: what ran of it ends. */
void css_motions_forget_pseudo(struct css_motions *motions, const struct dom_element *element, int pseudo);
/* Forgets every record of the view transition's pseudo-elements of an element (its transition ended); their cancels are told as any other's. */
void css_motions_forget_transition(struct css_motions *motions, const struct dom_element *element);
/*
 * Has a table leave the elements alone as animations of view transition pseudo-elements run: the page's update of the transition lays its
 * tree out again at every frame, so their marks would only lay the whole page out again.
 */
void css_motions_transition_framed(struct css_motions *motions);
/* Forgets the elements of a subtree that went out of the document (the node and its descendants, shadow trees included). */
void css_motions_drop_tree(struct css_motions *motions, const struct dom_node *node);
/*
 * Notes the change of every element with a running transition (its style is to be computed again), and of the ones that only turn at
 * their step, but those a test says are out of sight (0; NULL: none is); gives how many still run.  When the test cannot tell of any
 * that it is in sight (CSS_MOTIONS_SEEN_UNSURE for all that are not out of it), their steps are the slowest.
 */
#define CSS_MOTIONS_SEEN_UNSURE 2
int css_motions_mark(struct css_motions *motions, int (*seen)(void *context, const struct dom_element *element), void *context);
/* Tells what the table has of a pseudo-element: 0 no record, 1 one that moves nothing but its transform and what is only painted of it, -1 any other. */
int css_motions_pseudo_moves(const struct css_motions *motions, const struct dom_element *element, int pseudo);
/* Whether an animation that asks for no frames is to change now, as its delay or its time is over (the next mark notes it). */
int css_motions_change_due(const struct css_motions *motions);
/*
 * The milliseconds until the next step of the animations that only turn, or the end of one (at least 1); 0 when there is none, -1 when
 * the test says all that turn are out of sight.
 */
int css_motions_turn_rest(const struct css_motions *motions, int (*seen)(void *context, const struct dom_element *element), void *context);
/* Whether the next mark takes a step of the animations that only turn, when any is in sight. */
int css_motions_turn_due(const struct css_motions *motions);
/* Notes what the page's update for one of those steps took (seconds), alone or with other work in it (0): the time between the next steps follows it. */
void css_motions_turn_cost(struct css_motions *motions, double cost, int alone);
/* Whether those steps come at every frame, and not after a rest. */
int css_motions_turn_every_frame(const struct css_motions *motions);
/* The animations and transitions that began since the last frame start at this one. */
void css_motions_start_pending(struct css_motions *motions);
/* Whether any transition runs. */
int css_motions_running(const struct css_motions *motions);
/* How many transitions the motions cancelled before their end (a count that wraps). */
uint32_t css_motions_cancels(const struct css_motions *motions);
/* Tells whether the motions have a record of an element (a transition or an animation it has or had); reads only. */
int css_motions_has(const struct css_motions *motions, const struct dom_element *element);
/* A layout begins: the records made from now on belong to it. */
void css_motions_layout_begin(struct css_motions *motions);
/* The layout is made again (a container's size was not known): forgets the records that layout made. */
void css_motions_layout_retry(struct css_motions *motions);
/* The channel of a property's name the table moves (transform, translate, scale, opacity or a length); -1 for any other. */
int css_motion_channel(const char *name);
/* The most physical longhands css_transition_physical gives for an item (border-inline: the width, style and color of two sides), and the room of each name. */
#define CSS_TRANSITION_PHYSICAL 6
#define CSS_TRANSITION_NAME 40
/* The properties an item of transition-property stands for in a style's flow: an alias its standard name, a flow-relative one the physical longhands; 0 for an item that names itself. */
int css_transition_physical(const struct css_style *style, const char *item, char names[CSS_TRANSITION_PHYSICAL][CSS_TRANSITION_NAME]);
/* What the last computation of an element's style found of a channel's value from the cascade: 1 changed, 0 the same, -1 not known. */
int css_motions_moved(const struct css_motions *motions, const struct dom_element *element, int channel);
/* Whether a transition runs on a channel of an element or of one of its pseudo-elements (CSS_PSEUDO_ELEMENT_NONE: the element's own). */
int css_motions_channel_runs(const struct css_motions *motions, const struct dom_element *element, int pseudo, int channel);
/* The part of its time a transition that runs on a channel takes: below 1 for one that goes back the way another had gone. */
double css_motions_channel_shorten(const struct css_motions *motions, const struct dom_element *element, int pseudo, int channel);
/* The serial of the transition that runs on a channel of an element (the one css_motions_control takes); 0 when none runs. */
uint32_t css_motions_channel_serial(const struct css_motions *motions, const struct dom_element *element, int pseudo, int channel);
/* The serial of an animation of an element or of one of its pseudo-elements (the index of its name in animation-name); 0 when it has no clock. */
uint32_t css_motions_clock_serial(const struct css_motions *motions, const struct dom_element *element, int pseudo, int index);
/* Copies a style with the cascade's values in place of the element's running transitions'; gives 0, copying nothing, when none runs. */
int css_motions_cascade_style(const struct css_motions *motions, const struct dom_element *element, const struct css_style *shown, struct css_style *out);
/* Forgets the elements a test says are not shown, the transitions and animations they have ended. */
void css_motions_forget_unshown(struct css_motions *motions, int (*shown)(void *context, const struct dom_element *element), void *context);
/* Rounds a single-precision animation time in seconds to whole microseconds as milliseconds. */
double css_animation_ms(float seconds);
/* Gives an element the clocks of the animations its style asks for (the names of its animation-name in order; NULL for one with no animation to run). */
int css_motions_animation_names(struct css_motions *motions, struct dom_element *element, int pseudo, const struct vm_string *const *names, int count);
/* The progress (0 to 1) an element's animation (the index of its name) has by the clock; 0 when it has no effect now. */
int css_motions_animation_progress(struct css_motions *motions, struct dom_element *element, int pseudo, int index, const struct css_animation *animation, float *progress);
/* The time an element's animation (the index of its name) has run by the clock, in seconds; 0 when the element has no clock there. */
int css_motions_animation_elapsed(const struct css_motions *motions, const struct dom_element *element, int index, double *elapsed);
/* One CSS animation or transition the table runs now, as getAnimations() lists it (times in seconds; duration may be 0, count infinity). */
struct css_motion_listed {
	const struct dom_element *element;
	int pseudo;
	int transition;
	int index;
	const char *property;
	const uint16_t *name;
	size_t name_length;
	const char *timing;
	uint32_t serial;
	uint32_t generation;
	uint32_t tree_order;
	double start;
	double held;
	double delay;
	double duration;
	double elapsed;
	int paused;
	int finished;
	int pending;
	double iterations;
	/* Whether a time was written as the duration of a CSS animation (0: auto). */
	int written;
	/* Whether its progress timeline stands at a boundary. */
	int boundary;
	/*
	 * Of a CSS animation on a progress timeline (timeline 0: on the document's), whose times are in percent: the
	 * number of its timeline state, what that is (css_timeline_state named), its axis, its scroller (or the
	 * document's), a view timeline's subject, its sample, and the pixels of a view timeline's ends (NaN without).
	 * resolved is 0 while such a clock has no time (no sample or no range, and none held).
	 */
	uint32_t timeline;
	int resolved;
	int timeline_kind;
	int timeline_axis;
	const struct dom_element *source;
	int source_document;
	const struct dom_element *subject;
	double percent;
	double edge_start;
	double edge_end;
	/* The timeline's active sample, which holds until the motions change (NULL without one). */
	const struct css_timeline_state *sample;
	/* animation-range's edges, and the layout pixels of each CSS pixel of their lengths. */
	struct css_range_edge range[2];
	double range_zoom;
};
/*
 * The scroll timelines: the clocks that run along one (css_motions_timelines),
 * whose owner hears each change of that count; the timeline an animation asks
 * for, after css_motions_animation_names; and the sample of them (phase 0
 * before the frame's callbacks, 1 after an update's layout, 2 after one a
 * script forced; 1 and 2 set *relayout when one more layout is wanted).
 */
unsigned css_motions_timelines(const struct css_motions *motions);
/* A change of the phase (1 before, 2 active, 3 after) or iteration of a clock on a progress timeline, for its events. */
struct css_timeline_change {
	struct dom_element *element;
	uint32_t serial;
	int phase;
	double iteration;
};
int css_motions_timelines_changes(struct css_motions *motions, struct wb_vector *out);
int css_motions_clock_progress(const struct css_motions *motions, const struct dom_element *element, int pseudo, int index);
void css_motions_watch_timelines(struct css_motions *motions, void (*changed)(void *context, unsigned count), void *context);
int css_motions_animation_range(struct css_motions *motions, uint32_t serial, int end, const struct css_range_edge *edge);
/*
 * The keyframes with range names (css/motion.c): the sample an element's animation takes their offsets on (NULL: none,
 * and they are left out), and an offset on it, a part of the animation's range (0 when the range has no length).
 */
const struct css_timeline_state *css_motions_timeline_offsets(struct css_motions *motions, struct dom_element *element, int pseudo, int index);
int css_timeline_keyframe_offset(const struct css_timeline_state *state, int range, float fraction, double *offset);
void css_motions_animation_timeline(struct css_motions *motions, struct dom_element *element, int pseudo, int index, const struct css_timeline_use *use, const struct css_range_edge *start, const struct css_range_edge *end);
void css_motions_timelines_sample(struct css_motions *motions, int phase, css_timeline_measure_fn measure, void *context, uint32_t layout_serial, int *relayout);
/* Lists the CSS transitions and animations the table runs under root (or all when root is NULL), in composite order, appending to out. */
int css_motions_list(const struct css_motions *motions, const struct dom_node *root, struct wb_vector *out);
/* Queries the current state of one CSS animation or transition by serial; returns 1 when found, 0 otherwise. */
int css_motions_query(const struct css_motions *motions, uint32_t serial, struct css_motion_listed *out);
/* Reports the table's monotonic state revision (never 0 when non-NULL). */
uint32_t css_motions_revision(const struct css_motions *motions);
/* Advances the transition generation for a new style change event outside a full layout. */
void css_motions_generation_advance(struct css_motions *motions);
/* Controls a CSS animation or transition by serial: 0 query elapsed, 1 pause, 2 play, 3 set currentTime (seconds), 4 finish, 5 cancel, 6 synchronous hold, 7 synchronous start. */
int css_motions_animation_control(struct css_motions *motions, uint32_t serial, int operation, double time, double *elapsed);
/* Populates from and to styles with the start and end values of a transition identified by serial, and reports its property name. */
int css_motions_transition_endpoints(const struct css_motions *motions, uint32_t serial, struct css_style *from, struct css_style *to, const char **property);
/* How many properties the page's script moves have their changes kept by the motions (numbered by the caller, from 0). */
#define CSS_MOTION_SCRIPTS 8
/* Notes a change of the cascade's value of such a property: the value before it (units, copied) and how long its transition lasts from its start (delay and duration, in seconds). */
int css_motions_script_change(struct css_motions *motions, struct dom_element *element, int property, const uint16_t *from, size_t length, double span);
/* The last change of such a property of an element: 1 with its number, the seconds since it started by the time now (seconds of the table's clock; 0 until its first frame) and the value before it (kept until the next change); 0 when none is kept. */
int css_motions_script_find(const struct css_motions *motions, const struct dom_element *element, int property, double now, uint32_t *serial, double *elapsed, const uint16_t **from, size_t *length);
/* Ends the changes kept of the properties of a mask (a bit each) of an element, so that their transitions stop (the properties left its transition list). */
void css_motions_script_cancel(struct css_motions *motions, const struct dom_element *element, int mask);
/* What an element's animation gives the style being computed: the channels (a bit each) it gives a value, and whether its values change over time. */
void css_motions_animation_apply(struct css_motions *motions, const struct dom_element *element, int pseudo, int index, const struct css_motion_mask *mask, int moves);
/* An animation of a pseudo-element gives a value of another property than its transform and those only painted (css_motions_pseudo_moves). */
void css_motions_animation_unfollowed(struct css_motions *motions, const struct dom_element *element, int pseudo);
/*
 * The animations a script gave an element (Element.animate), at most CSS_SCRIPTED of them in the order of their numbers.  Their clocks
 * are numbered after the animations of the style's names: CSS_ANIMATIONS + the index here.
 */
#define CSS_SCRIPTED 8
struct css_sheet;
/* Sets an element's script animation of a number: its keyframes (a sheet whose first @keyframes rule they are, which the table owns from then on, also on a failure), its timing (no name, no timing function: the keyframes' own easing), the easing of its whole iteration, the time it is at (seconds), the playback rate the time runs at (negative backwards) and whether it runs. */
int css_motions_scripted_set(struct css_motions *motions, struct dom_element *element, uint32_t id, struct css_sheet *sheet, const struct css_animation *timing, const char *easing, double current, double rate, int running);
/* Holds an element's script animation of a number at another time (seconds), at its progress timeline's boundary or not; gives whether it shows another value. */
int css_motions_scripted_time(struct css_motions *motions, struct dom_element *element, uint32_t id, double current, int edge);
/* Ends an element's script animation of a number; gives whether it had one left. */
int css_motions_scripted_remove(struct css_motions *motions, struct dom_element *element, uint32_t id);
/* How many script animations an element has. */
int css_motions_scripted_count(const struct css_motions *motions, const struct dom_element *element);
/* The sheet of the keyframes of an element's script animation (the index of the ones it has) and its timing. */
const struct css_sheet *css_motions_scripted_at(const struct css_motions *motions, const struct dom_element *element, int index, struct css_animation *timing);
/*
 * Puts the values an element's running transitions show (in shown, the style css_motions_apply changed) in out, a style of the same
 * computation the cascade made again, and forgets the animations that cascade told the table of again (css_motions_apply took them).
 */
void css_motions_keep_moved(struct css_motions *motions, const struct dom_element *element, const struct css_style *shown, struct css_style *out);

/* Mixes a channel's value in two styles into a style; ENOMEM leaves it as it was. */
int css_motion_style_mix(int channel, const struct css_style *a, const struct css_style *b, float t, struct css_intern *intern, struct css_calc_holder *holder, struct css_style *out);
/* Whether a channel has the same value in two styles. */
int css_motion_style_equal(int channel, const struct css_style *a, const struct css_style *b);
/* Whether the values two styles have of a channel mix smoothly (they switch at the half otherwise). */
int css_motion_style_mixable(int channel, const struct css_style *a, const struct css_style *b);
int css_motion_style_compose(int channel, int accumulate, const struct css_style *under, struct css_intern *intern, struct css_calc_holder *holder, struct css_style *value);
/* A timing function read once from its computed text; kept for the life of the program and shared by every engine. */
struct css_timing;
/* The timing function of a computed text (one item); NULL when there is no memory for a new one or the text is none (it then runs linearly). */
const struct css_timing *css_timing_of(const char *text, size_t length);
/* The same of an item of a list a style keeps (string NULL: ease); index counts from 0 and repeats past the list's end. */
const struct css_timing *css_timing_item(const struct vm_string *string, size_t index);
/* The computed text of a timing function (NULL: "linear"). */
const char *css_timing_text(const struct css_timing *timing);
/* Its value at a progress (NULL: the progress itself). */
float css_timing_apply(const struct css_timing *timing, float progress);
/* Reads an easing as a script writes it into its computed text; EINVAL when it is none, or ENOMEM. */
int css_timing_canonical(const uint16_t *units, size_t length, struct wb_buffer *out);
/* The value of a timing function (a transition-timing-function item as text) at a progress from 0 to 1. */
float css_timing_ease(float progress, const char *text);
int css_engine_compute(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style);

/* Why a cascade run on a lane gave its style up: it met what only the walk that keeps the styles may read or write. */
enum css_stop {
	CSS_STOP_NONE,		/* the style is good */
	CSS_STOP_CONTAINER,	/* a rule under @container, or a container-relative unit (cq*) */
	CSS_STOP_CLOCK,		/* an @keyframes animation run by the page's clock (css_motions) */
	CSS_STOP_VISITED,	/* the paint color of a visited link (the page's history) */
	CSS_STOP_ROOT,		/* the root element (its values are the engine's) */
	CSS_STOP_RECORD,	/* more node marks than a record holds */
	CSS_STOP_SUPPRESSED,	/* animations were suppressed on the thread (css_animation_off) */
	CSS_STOP_READONLY,	/* a table the lane may only read while lanes share the engine lacked an entry (css_engine_prepare_element, a ch of a new font) */
	CSS_STOP_FORM,		/* whether a control is valid only the page can tell (a pattern or a URL), and it keeps what it computed with the control */
	CSS_STOPS
};

/* How many marks on nodes a record holds. */
#define CSS_RECORD_FLAGS	16

/* One mark a cascade on a lane would have set on a node (node->flags |= flags). */
struct css_record_flag {
	struct dom_node *node;
	uint32_t flags;
};

/*
 * What a cascade leaves for css_engine_commit besides the style.  The caller provides it and the cascade fills it in.
 *  - flags, flag_count: the marks a lane did not set on nodes (the engine's own cascade sets them at once: count 0)
 *  - anchor_clear: a lane would have set the element's anchor_last to 0
 *  - takes: an explicit inherit took a value of the parent's that is not inherited otherwise (but box-sizing's): the style
 *    follows such a value of the parent's, which a style without it does not
 *  - contained, container_missed: the style asked for a query container's size (and there may have been no container) /
 *    a container's size was not known (never set by a lane)
 *  - contained_reach, contained_key: how many of the element's ancestors the style's container questions looked at
 *    (UINT32_MAX: all of them), and a hash of the containers among those as they were (their types, names, known sizes and,
 *    for one of a size, font size, line height and zoom)
 *  - stop: CSS_STOP_*; anything but CSS_STOP_NONE means the style is not to be used
 *  - em_size: the font size the lengths in font-relative units were measured from (0: the style's own, as a style given
 *    from another element's is)
 *  - font_inherited: the font size the element shows, measured from the size its parent shows, when that is not the size the
 *    parent goes to (a transition of the parent's runs); 0: the style's own
 *  - font_animated: the font size the animations started from when they gave the element another (the size it shows without
 *    them); 0: they did not
 */
struct css_cascade_record {
	struct css_record_flag flags[CSS_RECORD_FLAGS];
	unsigned flag_count;
	int anchor_clear;
	int takes;
	int contained;
	uint32_t contained_reach;
	uint64_t contained_key;
	int container_missed;
	int stop;
	float em_size;
	float font_inherited;
	float font_animated;
};

/* What a cascade's parts took, filled in while set (css_engine_set_times, css_lane_set_times): nanoseconds and counts. */
struct css_cascade_times {
	uint64_t collect_ns;	/* cascade_collect: the rules matched and the style attribute, both below included */
	uint64_t candidates_ns;	/* of which: the candidates gathered and sorted, sheet by sheet */
	uint64_t inline_ns;	/* of which: the style attribute parsed */
	uint64_t sort_ns;	/* the declarations sorted into cascade order */
	uint64_t custom_ns;	/* the custom properties and the declarations waiting for them */
	uint64_t apply_ns;	/* the declarations applied (font first, then the others, the background flushed) */
	uint64_t tail_ns;	/* the rest of the cascade: colors, try styles, animation, fix-ups, the root's values */
	uint64_t cascades;	/* cascades run (an element's, a pseudo-element's, a visited pass's) */
	uint64_t candidates;	/* candidates looked at */
	uint64_t matches;	/* declarations that applied, before sorting */
};

struct css_lane;

/*
 * Gives an element the style the engine keeps for it when it keeps one that is current: copies it into style,
 * counts a hit, sets what css_engine_computed_contained tells, and logs it (css_engine_style_log_begin).
 * Returns 1 when it did, 0 when it keeps none that is current (style untouched; no count).
 * Nothing is given while there is no table, or while animations are suppressed on the thread.
 */
int css_engine_kept(struct css_engine *engine, struct dom_element *element, struct css_style *style);

/*
 * The second half of css_engine_compute, for a style computed for element (by the engine itself or by a lane):
 *  - counts a computation
 *  - sets the record's marks on their nodes and the element's anchor_last as the record says
 *  - applies the page's running transitions (not when record->container_missed)
 *  - keeps the style or compares it with the one kept, retiring the kept styles of what inherits from it when it
 *    differs or is new, and the others when the root's values moved
 *  - tells the changed, painted and restyling functions, and logs it
 * style is the one computed and is changed in place as css_engine_compute changes it.
 * Precondition: record->stop is CSS_STOP_NONE; css_engine_kept gave 0 for the element just before.
 * Returns 0, or ENOMEM (css_motions_apply).
 */
int css_engine_commit(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *style,
    const struct css_cascade_record *record);

/*
 * Tells, writing nothing of the engine's, whether css_engine_commit of a style just computed for element would retire
 * the kept styles of what inherits from it.
 *  - 1 when: there is no table; the table has no entry of the element (an entry that is stale is an entry, and is
 *    compared, as css_engine_commit compares it); the entry's style differs; animations are suppressed; the page's
 *    motions have a record of the element (css_motions_has); or the style declares a transition (transition-duration
 *    or transition-delay): a transition may change the style before it is compared
 *  - 0 when the entry's style is the same
 * Before comparing it makes style->custom the entry's list when the two lists are equal, as css_engine_commit does
 * (only style is written).
 */
int css_engine_retires(struct css_engine *engine, const struct dom_element *element, struct css_style *style);

/*
 * Tells whether a style just computed for element may be changed by the page's motions before it is kept: the
 * element has a record in them (css_motions_has), or the style declares a transition (transition-duration or
 * transition-delay).  Writes nothing.
 */
int css_engine_moves(const struct css_engine *engine, const struct dom_element *element, const struct css_style *style);

/*
 * The miss half of css_engine_restyle for a style computed ahead into scratch:
 *  - ENOENT without a table or while animations are suppressed
 *  - otherwise css_engine_commit, then *style is the style the engine now keeps (ENOENT when it could not keep it)
 */
int css_engine_restyle_commit(struct css_engine *engine, struct dom_element *element, const struct css_style *parent, struct css_style *scratch,
    const struct css_cascade_record *record, const struct css_style **style);

/*
 * Tells whether two computed styles are the same: byte for byte, but for their lists of custom properties, which are
 * the same when their contents are (a list is made once for its content, but two cascades may have made two).
 */
int css_style_equal(const struct css_style *a, const struct css_style *b);

/* Gives and sets a style's display as one number, with the CSS_DISPLAY_* flags a parsed display value carries. */
int css_style_display(const struct css_style *style);
void css_style_display_set(struct css_style *style, int display);

/*
 * Starts logging every css_engine_kept and css_engine_commit, level 1 into a hash only, level 2 also a line on
 * standard error per entry.  Level 0 stops; nothing is logged by default.  The count and the hash start from zero.
 */
void css_engine_style_log_begin(struct css_engine *engine, int level);

/* Stops logging and gives how many entries were logged and their hash (64-bit FNV-1a; 0 entries: the offset basis). */
void css_engine_style_log_end(struct css_engine *engine, uint64_t *entries, uint64_t *hash);

/* Sets where the engine's own cascades add their times (NULL: none, the default). */
void css_engine_set_times(struct css_engine *engine, struct css_cascade_times *times);

/*
 * Opens a lane of an engine: a view of the engine whose cascades (css_lane_cascade) write nothing of the engine's
 * but its shared tables of values (through the engine) and keep their working state to themselves.
 * Preconditions:
 *  - called on the thread that uses the engine, with no computation of the engine under way
 *  - the engine is not changed but through the lane until css_lane_close
 * Returns 0, or ENOMEM.
 */
int css_lane_open(struct css_engine *engine, struct css_lane **lane);

/*
 * Closes a lane.  Returns 0, or EINVAL when the lane changed a field of the engine it copied: a fault of the engine,
 * told on standard error once per lane ("css-lane: shared state written at offset N"); what the lane computed is then
 * not to be used.  Only the fields are checked, not what they point to.  A NULL lane is nothing to close (0).
 */
int css_lane_close(struct css_lane *lane);

/*
 * Computes an element's style from the cascade and its parent's style (never NULL: a lane does not compute the root),
 * as css_engine_compute would compute it, but neither keeps it nor tells anyone.  What it would have changed outside
 * the style goes into record, and what it could not compute without reading or writing what only the walk that keeps
 * the styles may, gives it up (record->stop).
 * Returns 0 (record->stop telling whether the style is good), or ENOMEM.
 */
int css_lane_cascade(struct css_lane *lane, struct dom_element *element, const struct css_style *parent, struct css_style *style, struct css_cascade_record *record);

/* Sets where the lane's cascades add their times (NULL: none, the default). */
void css_lane_set_times(struct css_lane *lane, struct css_cascade_times *times);

/*
 * Gives a lane what its cascades read for a link's history instead of the engine's lookup: read returns 0 and sets
 * *visited, or ENOENT when it does not know the element (the cascade then gives the style up).  NULL: the lane gives
 * up every style that needs the history.
 */
void css_lane_set_visited(struct css_lane *lane, int (*read)(void *context, const struct dom_element *element, int *visited), void *context);

/*
 * Tells whether an element is an HTML hyperlink with an href that the page's history holds (*visited 1) or not (0).
 * Returns 0, or ENOENT when the engine has no history lookup or the element is not such a link.  On the thread that
 * uses the engine, not while it is shared.
 */
int css_engine_link_visited(struct css_engine *engine, struct dom_element *element, int *visited);

/* What the layout's computing ahead learned of the styles of this engine's document (moving averages; 0: none yet). */
struct css_ahead_memo {
	uint64_t own_ns;	/* the engine's own style of an element, sharing included */
	uint64_t miss_ns;	/* the engine's own style of an element sharing did not give */
	uint64_t lane_ns;	/* a lane's style of an element */
	uint32_t own_samples;
	uint32_t lane_samples;
	uint32_t own_elements;	/* how many elements own_ns was learned from (it stops growing at the most a uint32_t holds) */
	uint32_t own_stale;	/* how many builds in a row the gain decided learned nothing of own_ns */
	uint32_t own_measured;	/* how many builds skipped their walk to time styles of the whole page for own_ns */
};

/* The memo of the engine; written only by the thread that uses the engine while no lane is open. */
struct css_ahead_memo *css_engine_ahead_memo(struct css_engine *engine);

/* How many styles the engine's own cascade took from style sharing, since the engine was made. */
uint64_t css_engine_share_hits(const struct css_engine *engine);

/*
 * Shares an engine among lanes on several threads until css_engine_concurrent_end.  The lanes opened from now on take the
 * engine's lock around its tables of values (the arena, the kept values, areas and names, the custom property nodes,
 * the interned values), take the process's lock of the atoms around what they make in the heap (and the URL resolvers),
 * and only read the class table: an entry it lacks gives the style up (CSS_STOP_READONLY).
 * Preconditions: on the thread that uses the engine, with no computation of the engine under way and no lane open.
 * Returns 0, EBUSY (the engine is already shared: nothing changes), or ENOMEM (a lock could not be made: nothing is shared).
 */
int css_engine_concurrent_begin(struct css_engine *engine);

/* Ends what css_engine_concurrent_begin began; every lane's cascade is over.  A call without a begin does nothing. */
void css_engine_concurrent_end(struct css_engine *engine);

/*
 * Makes the entries a lane's cascade would add for an element to the tables a lane may only read while the engine is
 * shared: the class table's entry of the element's class attribute (and the hash kept in its string).
 * On the thread that uses the engine, not while it is shared.  Returns 0 or ENOMEM.
 */
int css_engine_prepare_element(struct css_engine *engine, struct dom_element *element);

/*
 * Tells how many kept styles were dropped or invalidated (css_engine_counts' dropped) since the mark was last set, and
 * sets the mark to now when set is not 0.  The mark starts at 0.
 */
uint64_t css_engine_drops_since(struct css_engine *engine, int set);

/* How many times the lane's cascades took the engine's lock (0 while the engine is not shared). */
uint64_t css_lane_locks(const struct css_lane *lane);

/* How many times the process's lock of the atoms was taken (only while an engine is shared), from the start of the process. */
uint64_t css_atom_locks(void);

/* The level of the engine's log of the styles (css_engine_style_log_begin; 0: none). */
int css_engine_style_log_level(const struct css_engine *engine);

/* Where the engine's own cascades add their times (css_engine_set_times; NULL: none). */
struct css_cascade_times *css_engine_times(const struct css_engine *engine);

/*
 * Computes the style of an element shown in a copy of the subtree under root (root itself or below it), as an
 * SVG <use> shows the element it names: the selectors see no parent and no sibling of root, it inherits from the
 * parent's style given, and the engine neither gives nor keeps a style for it.
 */
int css_engine_compute_copy(struct css_engine *engine, struct dom_element *element, const struct dom_element *root, const struct css_style *parent, struct css_style *style);
int css_engine_compute_pseudo(struct css_engine *engine, struct dom_element *element, int pseudo, const struct css_style *element_style, struct css_style *style);
/* Tells the engine that the layout made no box of an element's pseudo-element: its transitions and animations end, and no box takes a value of the element's through it. */
void css_engine_forget_pseudo(struct css_engine *engine, const struct dom_element *element, int pseudo);
/*
 * Computes the style of an element's highlight pseudo-element from the rules for it: pseudo is CSS_PSEUDO_ELEMENT_HIGHLIGHT
 * (::highlight(), with its name), _SELECTION (::selection) or _TARGET_TEXT (::target-text), the last two with no name (NULL).
 * It inherits from the same highlight of the element above (parent_highlight, NULL for none); custom properties are the
 * element's.  Only the properties a highlight takes apply, and highlight_declared tells which the style was given.  0, ENOMEM
 * or another error of the cascade.
 */
int css_engine_compute_highlight(struct css_engine *engine, struct dom_element *element, int pseudo, const struct vm_string *name, const struct css_style *element_style, const struct css_style *parent_highlight, struct css_style *style);

/* Tells whether a pseudo-element is one of the highlights (::highlight(), ::selection, ::target-text). */
int css_pseudo_is_highlight(int pseudo);

/* Tells whether a ::selection rule has matched an element the engine styled: without one a painting has no style to ask for. */
int css_engine_selection_seen(const struct css_engine *engine);
/*
 * Tells the engine whether a painting shows any text a URL names: while none does, a change of the ::target-text rules alone
 * shows nothing, and the engine tells nobody of it.
 */
void css_engine_target_marked(struct css_engine *engine, int marked);
/* The mix-blend-mode keywords after normal and plus-lighter, in the order of the style's mix_blend_mode numbers from 2. */
extern const char *const css_blend_names[];
int css_engine_apply_text(struct css_engine *engine, struct css_style *style, const struct css_style *parent, const char *text);
/*
 * The style of a view transition's pseudo-element of an element (of a name and its classes, with the places it has among its siblings).
 * serial is the name's number (0 for ::view-transition); its animations run by the motions' clocks, but with -1 (the tree is not shown,
 * or the document is a frame's and the style is only asked for) no clock is made or read.
 */
int css_engine_compute_vt_pseudo(struct css_engine *engine, struct dom_element *element, int pseudo, const struct vm_string *name, const struct vm_string *classes, int siblings, int serial, const struct css_style *parent, struct css_style *style);
void css_initial_style(struct css_style *style);

/* The matrices of transforms (css/transform.c); width and height are the border box in pixels, for the percentages. */
void css_matrix_identity(struct css_matrix *out);
/* out = left x right: right applies to a point first (out may be either of them). */
void css_matrix_multiply(const struct css_matrix *left, const struct css_matrix *right, struct css_matrix *out);
/* Gives 0 when the determinant is nearly zero (out is then not written). */
int css_matrix_invert(const struct css_matrix *matrix, struct css_matrix *out);
void css_matrix_point(const struct css_matrix *matrix, float x, float y, float *out_x, float *out_y);
/* Whether the matrix only scales (and moves) along the axes. */
int css_matrix_is_scale(const struct css_matrix *matrix);
/* The matrix of the functions in order alone (no individual property, no origin). */
void css_transform_list_matrix(const struct css_transform_op *ops, int count, float width, float height, struct css_matrix *out);
/* The same functions' matrix in depth: sixteen numbers in the order of matrix3d() (column by column). */
void css_transform_list_matrix3d(const struct css_transform_op *ops, int count, float width, float height, double *out);
/* The matrix of a style's own transform: translate, rotate, scale, then the functions of transform; with no origin. */
void css_transform_own_matrix(const struct css_style *style, float width, float height, struct css_matrix *out);
void css_transform_own_matrix_moved(const struct css_style *style, float width, float height, const struct css_matrix *offset, struct css_matrix *out);
/*
 * A style's own transform in depth: translate, rotate and scale, the motion-path offset (NULL: none), then the functions of
 * transform, about the depth of the transform-origin; sixteen numbers column by column.  The origin's place in the plane and the
 * parent's perspective are not in it.
 */
void css_transform_own_matrix3d(const struct css_style *style, float width, float height, const struct css_matrix *offset, double *out);
/* Whether the functions of a style's transform divide by depth: a perspective(), or a matrix3d() that does. */
int css_transform_divides(const struct css_style *style);
/* Takes a style's transform apart (the list of functions stays the style's). */
void css_transform_parts_of(const struct css_style *style, struct css_transform_parts *parts);
/*
 * The matrix of parts about their origin, as an SVG element's is: box is the reference box (x, y, width, height) without the
 * zoom, the origin measured from its corner, and so is the matrix.  Gives 0 when there is no transform (out is then not written).
 */
int css_transform_parts_matrix(const struct css_transform_parts *parts, const float box[4], struct css_matrix *out);
/* Whether a box of a style is the containing block of the fixed boxes inside it (root: the box is the document's root; contained: layout and paint containment apply to it). */
int css_style_contains_fixed(const struct css_style *style, int root, int contained);
/* How many layers a style's background has (the length of its background-image list; at least one). */
int css_background_layer_count(const struct css_style *style);
/* Resolves the entries of a style's background lists that belong to a layer (a list shorter than the layers repeats). */
void css_background_layer(const struct css_style *style, int index, struct css_background_layer *layer);
/* How many layers a style's mask has (the length of its mask-image list; at least one). */
int css_mask_layer_count(const struct css_style *style);
/* Resolves the entries of a style's mask lists that belong to a layer (a list shorter than the layers repeats). */
void css_mask_layer(const struct css_style *style, int index, struct css_mask_layer *layer);
/* Gives the lists of a style's mask (of a style without lists, one entry of each, of its own fields). */
void css_mask_lists(const struct css_style *style, struct css_mask_more *out);
/* Whether some layer of a style's mask has an image or a gradient. */
int css_style_masked(const struct css_style *style);
/* How many animations a style has: the entries of its animation-name list (at least one), cut at CSS_ANIMATIONS. */
int css_animation_count(const struct css_style *style);
/* Resolves the entries of a style's animation lists that belong to one animation (a list shorter than the names repeats). */
void css_animation_at(const struct css_style *style, int index, struct css_animation *out);
/* Whether some animation of a style has a name (is not none). */
int css_style_animates(const struct css_style *style);
/* Resolves a style's border image: the initial values when it has none. */
void css_border_image_get(const struct css_style *style, struct css_border_image *out);
int css_custom_value(const struct css_style *style, const struct vm_string *name, struct wb_units *out, int *found);

/*
 * What the properties a will-change declaration names would make of the box,
 * as the bits of css_style.will_change_contains: a containing block of fixed
 * and absolute boxes (a transform, perspective, a filter, a backdrop filter,
 * containment, an offset path), a backdrop root (a filter, a backdrop
 * filter, opacity, a clip-path, a mask, a blend mode), a stacking context of
 * an inline box (opacity, a filter, a backdrop filter: what gives one its
 * layer), a stacking context of a block (all of those, isolation, a
 * position, a view transition name), a containing block of absolute
 * boxes only (a position; the fixed ones contain those too), containment
 * (contain, which only applies where containment does), and a filter or
 * backdrop filter (which also makes an inline box a containing block of
 * fixed and absolute boxes).
 */
#define CSS_WILL_CHANGE_FIXED 0x01
#define CSS_WILL_CHANGE_BACKDROP 0x02
#define CSS_WILL_CHANGE_INLINE 0x04
#define CSS_WILL_CHANGE_CONTEXT 0x08
#define CSS_WILL_CHANGE_ABSOLUTE 0x10
#define CSS_WILL_CHANGE_CONTAIN 0x20
#define CSS_WILL_CHANGE_FILTER 0x40

/* scroll-snap-type (css_style.scroll_snap_type): the axis in the low three bits, mandatory added to it; 0 is none. */
#define CSS_SNAP_NONE 0
#define CSS_SNAP_X 1
#define CSS_SNAP_Y 2
#define CSS_SNAP_BLOCK 3
#define CSS_SNAP_INLINE 4
#define CSS_SNAP_BOTH 5
#define CSS_SNAP_AXIS 0x07
#define CSS_SNAP_MANDATORY 0x08

/* scroll-snap-align (css_style.scroll_snap_align) and scroll-snap-stop (css_style.scroll_snap_stop). */
#define CSS_SNAP_ALIGN_NONE 0
#define CSS_SNAP_ALIGN_START 1
#define CSS_SNAP_ALIGN_END 2
#define CSS_SNAP_ALIGN_CENTER 3
#define CSS_SNAP_STOP_NORMAL 0
#define CSS_SNAP_STOP_ALWAYS 1

/* overscroll-behavior-x and -y (css_style.overscroll_x, overscroll_y): 0 is auto, which chains; chain does too. */
enum { CSS_OVERSCROLL_AUTO, CSS_OVERSCROLL_CONTAIN, CSS_OVERSCROLL_NONE, CSS_OVERSCROLL_CHAIN };
/* scrollbar-width (css_style.scrollbar_width). */
enum { CSS_SCROLLBAR_AUTO, CSS_SCROLLBAR_THIN, CSS_SCROLLBAR_NONE };
/* scrollbar-gutter (css_style.scrollbar_gutter). */
enum { CSS_GUTTER_AUTO, CSS_GUTTER_STABLE, CSS_GUTTER_BOTH_EDGES };
/* scroll-behavior (css_style.scroll_behavior). */
enum { CSS_SCROLL_BEHAVIOR_AUTO, CSS_SCROLL_BEHAVIOR_SMOOTH };

/* The keywords a touch-action declaration names, as the bits of css_style.touch_action (0 is auto). */
#define CSS_TOUCH_ACTION_NONE 0x001U
#define CSS_TOUCH_ACTION_PAN_X 0x002U
#define CSS_TOUCH_ACTION_PAN_LEFT 0x004U
#define CSS_TOUCH_ACTION_PAN_RIGHT 0x008U
#define CSS_TOUCH_ACTION_PAN_Y 0x010U
#define CSS_TOUCH_ACTION_PAN_UP 0x020U
#define CSS_TOUCH_ACTION_PAN_DOWN 0x040U
#define CSS_TOUCH_ACTION_PINCH_ZOOM 0x080U
#define CSS_TOUCH_ACTION_MANIPULATION 0x100U

/* The movements a touch-action value leaves to the browser, as the bits of css_touch_action_allowed. */
#define CSS_TOUCH_ALLOW_PAN_LEFT 0x1U
#define CSS_TOUCH_ALLOW_PAN_RIGHT 0x2U
#define CSS_TOUCH_ALLOW_PAN_UP 0x4U
#define CSS_TOUCH_ALLOW_PAN_DOWN 0x8U
#define CSS_TOUCH_ALLOW_PINCH_ZOOM 0x10U
#define CSS_TOUCH_ALLOW_ALL 0x1FU

/* Maps the specified touch-action keyword bits to the CSS_TOUCH_ALLOW_* movements they allow: auto allows all, none allows none. */
unsigned css_touch_action_allowed(unsigned specified);
void css_engine_query_begin(struct css_engine *engine);
void css_engine_query_reuse(struct css_engine *engine);
void css_engine_query_scope(struct css_engine *engine, struct dom_element *element);
int css_engine_query_parse(struct css_engine *engine, const struct vm_string *text, uint32_t context_flags, int quirks, const struct css_query **query, int *cached);
unsigned css_engine_query_user_states(const struct css_query *query);
int css_engine_query_matches(struct css_engine *engine, struct dom_element *element, const struct css_query *query);
struct dom_node *css_engine_query_first(struct css_engine *engine, struct dom_node *root, const struct css_query *query);
int css_engine_query_all(struct css_engine *engine, struct dom_node *root, const struct css_query *query, struct wb_vector *found);

/* The keyword a font-family name is of a generic family (serif, sans-serif, monospace, cursive, fantasy, system-ui; in small letters), in any ASCII case, or NULL. */
const char *css_family_generic(const struct vm_string *family);

/* Tells whether two names name one font family, ignoring ASCII case. */
int css_family_same(const struct vm_string *left, const struct vm_string *right);

/* The generic family (css_generic_family) whose face the system draws a family name with, or -1 when it has none for the name. */
int css_family_face(const uint16_t *units, size_t length);

/* Parses the color string a canvas's fillStyle or strokeStyle was given: 0xAARRGGBB, or *current for currentcolor (canvas-values.c); EINVAL when it is not a color. */
int css_canvas_color(const uint16_t *units, size_t length, uint32_t *color, int *current);

/* The most families, the longest family name (in UTF-16 units) and the longest serialization a canvas font keeps. */
#define CSS_CANVAS_FAMILIES	8
#define CSS_CANVAS_FAMILY_UNITS	64
#define CSS_CANVAS_FONT_TEXT	320

/* A font a canvas's font attribute was given, parsed: the size in pixels, weight, style, family names and the text the attribute reads back as. */
struct css_canvas_font {
	float size;
	int weight;
	int italic;
	int monospace;
	int small_caps;
	/* A bit for each family (the first the lowest) that is a generic family's keyword; a quoted name is not one. */
	uint32_t family_generics;
	size_t family_count;
	size_t family_length[CSS_CANVAS_FAMILIES];
	uint16_t family[CSS_CANVAS_FAMILIES][CSS_CANVAS_FAMILY_UNITS];
	char text[CSS_CANVAS_FONT_TEXT];
};

/* Parses the font shorthand string a canvas's font attribute was given; relative and root are the pixel sizes an em and a rem stand for (canvas-values.c); EINVAL when it is not a font. */
int css_canvas_font(const uint16_t *units, size_t length, float relative, float root, struct css_canvas_font *font);

/*
 * The units of a length a canvas's letterSpacing or wordSpacing was given.
 * The first seven are absolute; what one of the others stands for is the
 * caller's to say from the font it draws with (those from the lh on have
 * no size a canvas knows).  The order is that of the table of names in
 * canvas-values.c.
 */
enum css_canvas_unit {
	CSS_CANVAS_UNIT_PX,
	CSS_CANVAS_UNIT_PT,
	CSS_CANVAS_UNIT_PC,
	CSS_CANVAS_UNIT_IN,
	CSS_CANVAS_UNIT_CM,
	CSS_CANVAS_UNIT_MM,
	CSS_CANVAS_UNIT_Q,
	CSS_CANVAS_UNIT_EM,
	CSS_CANVAS_UNIT_REM,
	CSS_CANVAS_UNIT_EX,
	CSS_CANVAS_UNIT_REX,
	CSS_CANVAS_UNIT_CH,
	CSS_CANVAS_UNIT_RCH,
	CSS_CANVAS_UNIT_IC,
	CSS_CANVAS_UNIT_RIC,
	CSS_CANVAS_UNIT_CAP,
	CSS_CANVAS_UNIT_RCAP,
	CSS_CANVAS_UNIT_LH
};

/* A length as it was written: its number and unit (one of css_canvas_unit, or past it for the other units).  All zeros is 0px. */
struct css_canvas_length {
	float value;
	int unit;
};

/* Parses the length string a canvas's letterSpacing or wordSpacing was given (canvas-values.c); EINVAL when it is not one length. */
int css_canvas_length(const uint16_t *units, size_t length, struct css_canvas_length *out);

/*
 * Parses the filter string a canvas's filter attribute was given into its
 * functions in canvas pixels (canvas-values.c): em and rem are the pixel
 * sizes an em and a rem stand for.  A drop-shadow color of currentcolor is
 * left as CSS_CURRENT_COLOR, and a function's url is always NULL.  *count is
 * 0 for none; EINVAL when it is not a filter.
 */
int css_canvas_filter(struct vm_heap *heap, const uint16_t *units, size_t length, float em, float rem, struct css_filter filters[CSS_FILTERS], int *count);

/* The name of a unit, in small letters, and how many pixels one of an absolute unit is (0 for any other). */
const char *css_canvas_unit_name(int unit);
double css_canvas_unit_pixels(int unit);

#endif

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the CSS module, shared by its files: the tokens of CSS
 * Syntax 3, the parsed rules, selectors and declarations, and the
 * property table.
 */

#ifndef KEILAND_BROWSER_CSS_INTERNAL_H
#define KEILAND_BROWSER_CSS_INTERNAL_H

#include "css/css.h"

/* How many families a declared font-family keeps. */
#define CSS_DECLARED_FAMILIES CSS_FAMILIES_MAX

/* The most items a content value keeps. */
#define VALUES_CONTENT_ITEMS	16

/*
 * The property of a custom property's declaration (--name: tokens): its
 * name is custom_name and its value the tokens raw.
 */
#define CSS_PROP_CUSTOM (-1)

/*
 * The property of a declaration whose value uses var(): its tokens raw
 * are parsed as pending_property (a longhand or a shorthand) once the
 * element's custom properties are known.
 */
#define CSS_PROP_PENDING (-2)

/* The origins of style sheets. */
#define CSS_ORIGIN_USER_AGENT 0
#define CSS_ORIGIN_AUTHOR 1

/*
 * The token types of CSS Syntax 3.
 */
enum css_token_type {
	CSS_TOKEN_IDENT,
	CSS_TOKEN_FUNCTION,
	CSS_TOKEN_AT_KEYWORD,
	CSS_TOKEN_HASH,
	CSS_TOKEN_STRING,
	CSS_TOKEN_BAD_STRING,
	CSS_TOKEN_URL,
	CSS_TOKEN_BAD_URL,
	CSS_TOKEN_DELIM,
	CSS_TOKEN_NUMBER,
	CSS_TOKEN_PERCENTAGE,
	CSS_TOKEN_DIMENSION,
	CSS_TOKEN_WHITESPACE,
	CSS_TOKEN_CDO,
	CSS_TOKEN_CDC,
	CSS_TOKEN_COLON,
	CSS_TOKEN_SEMICOLON,
	CSS_TOKEN_COMMA,
	CSS_TOKEN_OPEN_SQUARE,
	CSS_TOKEN_CLOSE_SQUARE,
	CSS_TOKEN_OPEN_PAREN,
	CSS_TOKEN_CLOSE_PAREN,
	CSS_TOKEN_OPEN_CURLY,
	CSS_TOKEN_CLOSE_CURLY,
	CSS_TOKEN_EOF
};

/* What namespace a selector asks for: it says nothing (or *|), none (|), or one that @namespace declares. */
#define CSS_NS_FREE	0
#define CSS_NS_NONE	1
#define CSS_NS_ONE	2

/*
 * The kinds of simple selector.
 */
enum css_simple_kind {
	CSS_SIMPLE_TYPE,
	CSS_SIMPLE_UNIVERSAL,
	CSS_SIMPLE_ID,
	CSS_SIMPLE_CLASS,
	CSS_SIMPLE_ATTRIBUTE,
	CSS_SIMPLE_PSEUDO_CLASS,
	CSS_SIMPLE_PSEUDO_ELEMENT,
	/* ::part(): the words of its argument are the simple's value (one atom, space separated). */
	CSS_SIMPLE_PART,
	/* ::slotted(): the selector list of its argument. */
	CSS_SIMPLE_SLOTTED,
	CSS_SIMPLE_NEVER
};

/*
 * How an attribute selector compares the value.
 */
enum css_attribute_match {
	CSS_MATCH_EXISTS,
	CSS_MATCH_EQUAL,
	CSS_MATCH_INCLUDES,
	CSS_MATCH_DASH,
	CSS_MATCH_PREFIX,
	CSS_MATCH_SUFFIX,
	CSS_MATCH_SUBSTRING
};

/*
 * The pseudo-classes this pass understands.
 */
enum css_pseudo_class {
	CSS_PSEUDO_ROOT,
	CSS_PSEUDO_FIRST_CHILD,
	CSS_PSEUDO_LAST_CHILD,
	CSS_PSEUDO_ONLY_CHILD,
	CSS_PSEUDO_EMPTY,
	CSS_PSEUDO_LINK,
	CSS_PSEUDO_VISITED,
	CSS_PSEUDO_ANY_LINK,
	CSS_PSEUDO_NEVER,
	CSS_PSEUDO_ACTIVE_VT,
	CSS_PSEUDO_ACTIVE_VT_TYPE,
	CSS_PSEUDO_NOT,
	CSS_PSEUDO_IS,
	CSS_PSEUDO_HAS,
	CSS_PSEUDO_NTH_CHILD,
	CSS_PSEUDO_NTH_LAST_CHILD,
	CSS_PSEUDO_NTH_OF_TYPE,
	CSS_PSEUDO_NTH_LAST_OF_TYPE,
	CSS_PSEUDO_FIRST_OF_TYPE,
	CSS_PSEUDO_LAST_OF_TYPE,
	CSS_PSEUDO_ONLY_OF_TYPE,
	CSS_PSEUDO_DISABLED,
	CSS_PSEUDO_ENABLED,
	CSS_PSEUDO_CHECKED,
	CSS_PSEUDO_PLACEHOLDER_SHOWN,
	CSS_PSEUDO_REQUIRED,
	CSS_PSEUDO_OPTIONAL,
	CSS_PSEUDO_READ_WRITE,
	CSS_PSEUDO_READ_ONLY,
	CSS_PSEUDO_DEFINED,
	CSS_PSEUDO_LANG,
	CSS_PSEUDO_DIR,
	CSS_PSEUDO_SCOPE,
	CSS_PSEUDO_SCOPE_NEST,
	CSS_PSEUDO_TARGET,
	CSS_PSEUDO_POPOVER_OPEN,
	CSS_PSEUDO_MODAL,
	CSS_PSEUDO_OPEN,
	CSS_PSEUDO_HOST,
	CSS_PSEUDO_HOST_FN,
	CSS_PSEUDO_HOST_CONTEXT,
	CSS_PSEUDO_DEFAULT,
	CSS_PSEUDO_INDETERMINATE,
	CSS_PSEUDO_VALID,
	CSS_PSEUDO_INVALID,
	CSS_PSEUDO_IN_RANGE,
	CSS_PSEUDO_OUT_OF_RANGE,
	CSS_PSEUDO_USER_VALID,
	CSS_PSEUDO_USER_INVALID,
	CSS_PSEUDO_FULLSCREEN,
	/* The user agent's sheet's own: the document element of a document with a fullscreen element below it. */
	CSS_PSEUDO_FULLSCREEN_ANCESTOR,
	/* The user agent's sheet's own: a box inside a <meter> that has the theme's look. */
	CSS_PSEUDO_NATIVE_LOOK,
	CSS_PSEUDO_HOVER,
	CSS_PSEUDO_ACTIVE,
	CSS_PSEUDO_FOCUS,
	CSS_PSEUDO_FOCUS_VISIBLE,
	CSS_PSEUDO_FOCUS_WITHIN,
	/* A custom element's state, by the name its CustomStateSet holds. */
	CSS_PSEUDO_STATE
};

/*
 * How a compound selector relates to the one on its left.
 */
enum css_combinator {
	CSS_COMBINATOR_NONE,
	CSS_COMBINATOR_DESCENDANT,
	CSS_COMBINATOR_CHILD,
	CSS_COMBINATOR_NEXT,
	CSS_COMBINATOR_SUBSEQUENT
};

/* What a calculation does with its sums. */
enum css_calc_operation {
	CSS_CALC_SUM,
	CSS_CALC_MIN,
	CSS_CALC_MAX,
	CSS_CALC_CLAMP,
	CSS_CALC_ROUND,
	CSS_CALC_MOD,
	CSS_CALC_REM,
	/* The square root of the sum of the squares of the arguments; one argument's is its size (abs() too). */
	CSS_CALC_HYPOT
};

/* The kinds of declared value. */
/*
 * The forms math-depth takes as a keyword value: auto-add, and add() of the
 * integer in the value's number.  A bare integer is a number value.
 */
#define CSS_MATH_DEPTH_AUTO_ADD 1
#define CSS_MATH_DEPTH_ADD 2

/* The largest math-depth kept (the smallest is its negation): the depth only scales the font size. */
#define CSS_MATH_DEPTH_LIMIT 32767

enum css_value_kind {
	CSS_VALUE_KEYWORD,
	CSS_VALUE_LENGTH,
	CSS_VALUE_NUMBER,
	CSS_VALUE_COLOR,
	CSS_VALUE_FAMILIES,
	CSS_VALUE_URL,
	CSS_VALUE_INHERIT,
	CSS_VALUE_INITIAL,
	CSS_VALUE_UNSET,
	CSS_VALUE_CONTENT,
	CSS_VALUE_SHADOWS,
	CSS_VALUE_FILTERS,
	CSS_VALUE_TRANSFORMS,
	CSS_VALUE_INSET,
	CSS_VALUE_SHAPE,
	CSS_VALUE_TRACKS,
	CSS_VALUE_GRID_LINE,
	CSS_VALUE_AREAS,
	CSS_VALUE_ANCHOR,
	CSS_VALUE_ANCHOR_NAMES,
	/* A list of a scroll timeline longhand (struct css_timeline_list; NULL for the initial value). */
	CSS_VALUE_TIMELINE,
	CSS_VALUE_GRADIENT,
	CSS_VALUE_TRY,
	/* A counter-reset, counter-increment or counter-set list. */
	CSS_VALUE_COUNTERS,
	/* A quotes list (an empty one is none). */
	CSS_VALUE_QUOTES,
	/* cursor with images: the keyword and the images before it. */
	CSS_VALUE_CURSOR,
	/* A comma separated list of values of one longhand (a background with several layers). */
	CSS_VALUE_LAYERS,
	/* An offset-path other than none. */
	CSS_VALUE_OFFSET_PATH,
	/* An image-set() or -webkit-image-set() candidate list. */
	CSS_VALUE_IMAGE_SET
};

/* The units a declared length can have (converted to pixels by the cascade). */
enum css_declared_unit {
	CSS_DUNIT_PX,
	CSS_DUNIT_EM,
	CSS_DUNIT_REM,
	CSS_DUNIT_EX,
	/* The width of the digit 0 of the font the text is drawn with (CSS Values 4). */
	CSS_DUNIT_CH,
	CSS_DUNIT_REX,
	CSS_DUNIT_CAP,
	CSS_DUNIT_RCAP,
	CSS_DUNIT_PERCENT,
	CSS_DUNIT_PT,
	CSS_DUNIT_PC,
	CSS_DUNIT_IN,
	CSS_DUNIT_CM,
	CSS_DUNIT_MM,
	CSS_DUNIT_VW,
	CSS_DUNIT_VH,
	CSS_DUNIT_FONT_KEYWORD,
	/* font-size: math, the parent's size scaled by the change of math-depth. */
	CSS_DUNIT_FONT_MATH,
	CSS_DUNIT_VMIN,
	CSS_DUNIT_VMAX,
	CSS_DUNIT_CALC,
	CSS_DUNIT_CQW,
	CSS_DUNIT_CQH,
	CSS_DUNIT_CQI,
	CSS_DUNIT_CQB,
	CSS_DUNIT_CQMIN,
	CSS_DUNIT_CQMAX,
	CSS_DUNIT_LH,
	CSS_DUNIT_RLH,
	CSS_DUNIT_VI,
	CSS_DUNIT_VB,
	CSS_DUNIT_Q,
	/* The advance of an ideograph of the font the text is drawn with (CSS Values 4). */
	CSS_DUNIT_IC,
	/* The advances of the digit zero and of an ideograph of the root's font. */
	CSS_DUNIT_RCH,
	CSS_DUNIT_RIC
};

/*
 * Ratios of the font-relative length units to an em, used only where no font
 * tells the measure (as in @media, a canvas font and the root's own font
 * size): ex, ch, rex and rch are half an em, cap and rcap 0.66, ic and ric
 * one.
 */
#define CSS_FONT_EX_RATIO	0.5f
#define CSS_FONT_CAP_RATIO	0.66f
#define CSS_FONT_IC_RATIO	1.0f

/*
 * The properties this pass knows (longhands; shorthands expand into
 * these while parsing).
 */
enum css_property {
	CSS_PROP_DISPLAY,
	CSS_PROP_POSITION,
	CSS_PROP_FLOAT,
	CSS_PROP_VISIBILITY,
	CSS_PROP_WIDTH,
	CSS_PROP_HEIGHT,
	CSS_PROP_MIN_WIDTH,
	CSS_PROP_MAX_WIDTH,
	CSS_PROP_MIN_HEIGHT,
	CSS_PROP_MAX_HEIGHT,
	CSS_PROP_MARGIN_TOP,
	CSS_PROP_MARGIN_RIGHT,
	CSS_PROP_MARGIN_BOTTOM,
	CSS_PROP_MARGIN_LEFT,
	CSS_PROP_PADDING_TOP,
	CSS_PROP_PADDING_RIGHT,
	CSS_PROP_PADDING_BOTTOM,
	CSS_PROP_PADDING_LEFT,
	CSS_PROP_BORDER_TOP_WIDTH,
	CSS_PROP_BORDER_RIGHT_WIDTH,
	CSS_PROP_BORDER_BOTTOM_WIDTH,
	CSS_PROP_BORDER_LEFT_WIDTH,
	CSS_PROP_BORDER_TOP_STYLE,
	CSS_PROP_BORDER_RIGHT_STYLE,
	CSS_PROP_BORDER_BOTTOM_STYLE,
	CSS_PROP_BORDER_LEFT_STYLE,
	CSS_PROP_BORDER_TOP_COLOR,
	CSS_PROP_BORDER_RIGHT_COLOR,
	CSS_PROP_BORDER_BOTTOM_COLOR,
	CSS_PROP_BORDER_LEFT_COLOR,
	CSS_PROP_COLOR,
	CSS_PROP_BACKGROUND_COLOR,
	CSS_PROP_FONT_SIZE,
	CSS_PROP_FONT_WEIGHT,
	CSS_PROP_FONT_STYLE,
	CSS_PROP_FONT_FAMILY,
	CSS_PROP_LINE_HEIGHT,
	CSS_PROP_TEXT_ALIGN,
	CSS_PROP_TEXT_INDENT,
	CSS_PROP_WHITE_SPACE_COLLAPSE,
	CSS_PROP_TEXT_WRAP_MODE,
	CSS_PROP_TEXT_WRAP_STYLE,
	CSS_PROP_TEXT_BOX_TRIM,
	CSS_PROP_TEXT_BOX_EDGE,
	CSS_PROP_CURSOR,
	CSS_PROP_POINTER_EVENTS,
	CSS_PROP_USER_SELECT,
	CSS_PROP_TEXT_DECORATION_LINE,
	CSS_PROP_TEXT_DECORATION_STYLE,
	CSS_PROP_TEXT_DECORATION_SKIP_INK,
	CSS_PROP_TEXT_DECORATION_COLOR,
	CSS_PROP_TEXT_DECORATION_THICKNESS,
	CSS_PROP_LIST_STYLE_TYPE,
	CSS_PROP_LIST_STYLE_POSITION,
	CSS_PROP_LIST_STYLE_IMAGE,
	CSS_PROP_CONTAIN,
	CSS_PROP_TOP,
	CSS_PROP_RIGHT,
	CSS_PROP_BOTTOM,
	CSS_PROP_LEFT,
	CSS_PROP_Z_INDEX,
	CSS_PROP_CLEAR,
	CSS_PROP_OVERFLOW,
	CSS_PROP_OVERFLOW_X,
	CSS_PROP_OVERFLOW_Y,
	CSS_PROP_BACKGROUND_IMAGE,
	CSS_PROP_BACKGROUND_REPEAT,
	CSS_PROP_BACKGROUND_ATTACHMENT,
	CSS_PROP_BACKGROUND_CLIP,
	CSS_PROP_BACKGROUND_ORIGIN,
	CSS_PROP_BACKGROUND_POSITION_X,
	CSS_PROP_BACKGROUND_POSITION_Y,
	CSS_PROP_BACKGROUND_SIZE_WIDTH,
	CSS_PROP_BACKGROUND_SIZE_HEIGHT,
	CSS_PROP_BOX_SIZING,
	CSS_PROP_BOX_DECORATION_BREAK,
	CSS_PROP_CONTENT,
	CSS_PROP_QUOTES,
	CSS_PROP_COUNTER_RESET,
	CSS_PROP_COUNTER_INCREMENT,
	CSS_PROP_COUNTER_SET,
	CSS_PROP_FLEX_DIRECTION,
	CSS_PROP_FLEX_WRAP,
	CSS_PROP_JUSTIFY_CONTENT,
	CSS_PROP_JUSTIFY_ITEMS,
	CSS_PROP_ALIGN_ITEMS,
	CSS_PROP_ALIGN_CONTENT,
	CSS_PROP_ROW_GAP,
	CSS_PROP_COLUMN_GAP,
	CSS_PROP_FLEX_GROW,
	CSS_PROP_FLEX_SHRINK,
	CSS_PROP_FLEX_BASIS,
	CSS_PROP_ALIGN_SELF,
	CSS_PROP_JUSTIFY_SELF,
	CSS_PROP_ORDER,
	CSS_PROP_VERTICAL_ALIGN,
	CSS_PROP_RADIUS_TOP_LEFT_X,
	CSS_PROP_RADIUS_TOP_LEFT_Y,
	CSS_PROP_RADIUS_TOP_RIGHT_X,
	CSS_PROP_RADIUS_TOP_RIGHT_Y,
	CSS_PROP_RADIUS_BOTTOM_RIGHT_X,
	CSS_PROP_RADIUS_BOTTOM_RIGHT_Y,
	CSS_PROP_RADIUS_BOTTOM_LEFT_X,
	CSS_PROP_RADIUS_BOTTOM_LEFT_Y,
	CSS_PROP_RADIUS_START_START_X,
	CSS_PROP_RADIUS_START_START_Y,
	CSS_PROP_RADIUS_START_END_X,
	CSS_PROP_RADIUS_START_END_Y,
	CSS_PROP_RADIUS_END_END_X,
	CSS_PROP_RADIUS_END_END_Y,
	CSS_PROP_RADIUS_END_START_X,
	CSS_PROP_RADIUS_END_START_Y,
	CSS_PROP_OPACITY,
	CSS_PROP_BOX_SHADOW,
	CSS_PROP_TEXT_SHADOW,
	CSS_PROP_OUTLINE_WIDTH,
	CSS_PROP_OUTLINE_STYLE,
	CSS_PROP_OUTLINE_COLOR,
	CSS_PROP_OUTLINE_OFFSET,
	CSS_PROP_TEXT_STROKE_WIDTH,
	CSS_PROP_TEXT_FILL_COLOR,
	CSS_PROP_TEXT_STROKE_COLOR,
	CSS_PROP_ACCENT_COLOR,
	CSS_PROP_CARET_COLOR,
	CSS_PROP_CLIP_PATH,
	CSS_PROP_CLIP,
	CSS_PROP_SHAPE_OUTSIDE,
	CSS_PROP_SHAPE_MARGIN,
	CSS_PROP_SHAPE_IMAGE_THRESHOLD,
	CSS_PROP_DIRECTION,
	CSS_PROP_WRITING_MODE,
	CSS_PROP_GRID_TEMPLATE_COLUMNS,
	CSS_PROP_GRID_TEMPLATE_ROWS,
	CSS_PROP_GRID_AUTO_FLOW,
	CSS_PROP_GRID_AUTO_COLUMNS,
	CSS_PROP_GRID_AUTO_ROWS,
	CSS_PROP_GRID_COLUMN_START,
	CSS_PROP_GRID_COLUMN_END,
	CSS_PROP_GRID_ROW_START,
	CSS_PROP_GRID_ROW_END,
	CSS_PROP_CONTAINER_TYPE,
	CSS_PROP_CONTAINER_NAME,
	CSS_PROP_BORDER_SPACING_X,
	CSS_PROP_BORDER_SPACING_Y,
	CSS_PROP_BORDER_COLLAPSE,
	CSS_PROP_CAPTION_SIDE,
	CSS_PROP_BACKDROP_FILTER,
	CSS_PROP_WILL_CHANGE,
	CSS_PROP_FILTER,
	CSS_PROP_TEXT_TRANSFORM,
	CSS_PROP_MARGIN_INLINE_START,
	CSS_PROP_MARGIN_INLINE_END,
	CSS_PROP_MARGIN_BLOCK_START,
	CSS_PROP_MARGIN_BLOCK_END,
	CSS_PROP_TEXT_ORIENTATION,
	CSS_PROP_TEXT_COMBINE,
	CSS_PROP_OVERFLOW_INLINE,
	CSS_PROP_OVERFLOW_BLOCK,
	CSS_PROP_TRANSFORM_LIST,
	CSS_PROP_TRANSFORM_ORIGIN_X,
	CSS_PROP_TRANSFORM_ORIGIN_Y,
	CSS_PROP_TRANSFORM_ORIGIN_Z,
	/* transform-box: the box an SVG element's transform is measured in. */
	CSS_PROP_TRANSFORM_BOX,
	CSS_PROP_ASPECT_RATIO,
	CSS_PROP_ASPECT_AUTO,
	CSS_PROP_OBJECT_FIT,
	CSS_PROP_OVERFLOW_ANCHOR,
	CSS_PROP_OBJECT_POSITION_X,
	CSS_PROP_OBJECT_POSITION_Y,
	CSS_PROP_GRID_TEMPLATE_AREAS,
	/*
	 * The logical sides and sizes, each group in the order inline-start,
	 * inline-end, block-start, block-end (or inline size, block size, and
	 * their minima and maxima): the cascade gives them their physical
	 * property once the writing mode and the direction are known.
	 */
	CSS_PROP_PADDING_INLINE_START,
	CSS_PROP_PADDING_INLINE_END,
	CSS_PROP_PADDING_BLOCK_START,
	CSS_PROP_PADDING_BLOCK_END,
	CSS_PROP_INSET_INLINE_START,
	CSS_PROP_INSET_INLINE_END,
	CSS_PROP_INSET_BLOCK_START,
	CSS_PROP_INSET_BLOCK_END,
	CSS_PROP_BORDER_INLINE_START_WIDTH,
	CSS_PROP_BORDER_INLINE_END_WIDTH,
	CSS_PROP_BORDER_BLOCK_START_WIDTH,
	CSS_PROP_BORDER_BLOCK_END_WIDTH,
	CSS_PROP_BORDER_INLINE_START_STYLE,
	CSS_PROP_BORDER_INLINE_END_STYLE,
	CSS_PROP_BORDER_BLOCK_START_STYLE,
	CSS_PROP_BORDER_BLOCK_END_STYLE,
	CSS_PROP_BORDER_INLINE_START_COLOR,
	CSS_PROP_BORDER_INLINE_END_COLOR,
	CSS_PROP_BORDER_BLOCK_START_COLOR,
	CSS_PROP_BORDER_BLOCK_END_COLOR,
	CSS_PROP_INLINE_SIZE,
	CSS_PROP_BLOCK_SIZE,
	CSS_PROP_MIN_INLINE_SIZE,
	CSS_PROP_MAX_INLINE_SIZE,
	CSS_PROP_MIN_BLOCK_SIZE,
	CSS_PROP_MAX_BLOCK_SIZE,
	CSS_PROP_ANCHOR_NAME,
	CSS_PROP_POSITION_ANCHOR,
	CSS_PROP_ANCHOR_SCOPE,
	CSS_PROP_TRANSFORM_SET,
	CSS_PROP_POSITION_AREA,
	CSS_PROP_POSITION_TRY_FALLBACKS,
	CSS_PROP_POSITION_TRY_ORDER,
	CSS_PROP_POSITION_VISIBILITY,
	CSS_PROP_VIEW_TRANSITION_NAME,
	CSS_PROP_VIEW_TRANSITION_CLASS,
	CSS_PROP_ZOOM,
	CSS_PROP_ANIMATION_NAME,
	CSS_PROP_ANIMATION_DURATION,
	CSS_PROP_ANIMATION_DELAY,
	CSS_PROP_ANIMATION_PLAY_STATE,
	CSS_PROP_ANIMATION_TIMING_FUNCTION,
	CSS_PROP_MIX_BLEND_MODE,
	CSS_PROP_ANIMATION_ITERATION_COUNT,
	CSS_PROP_ANIMATION_DIRECTION,
	CSS_PROP_ISOLATION,
	CSS_PROP_CONTENT_VISIBILITY,
	CSS_PROP_TRANSITION_PROPERTY,
	CSS_PROP_TRANSITION_DURATION,
	CSS_PROP_TRANSITION_DELAY,
	CSS_PROP_TRANSITION_TIMING_FUNCTION,
	CSS_PROP_TRANSITION_BEHAVIOR,
	CSS_PROP_ANIMATION_FILL_MODE,
	CSS_PROP_ANIMATION_COMPOSITION,
	CSS_PROP_COLUMN_COUNT,
	CSS_PROP_COLUMN_WIDTH,
	CSS_PROP_COLUMN_FILL,
	CSS_PROP_COLUMN_SPAN,
	CSS_PROP_BREAK_BEFORE,
	CSS_PROP_BREAK_AFTER,
	CSS_PROP_BREAK_INSIDE,
	CSS_PROP_TEXT_OVERFLOW,
	/* -webkit-line-clamp: none or a count of lines; -webkit-box-orient: the way a legacy box stacks. */
	CSS_PROP_LINE_CLAMP,
	CSS_PROP_BOX_ORIENT,
	CSS_PROP_WORD_BREAK,
	CSS_PROP_LINE_BREAK,
	CSS_PROP_WEBKIT_LINE_BREAK,
	CSS_PROP_HYPHENS,
	CSS_PROP_OVERFLOW_WRAP,
	CSS_PROP_RUBY_POSITION,
	CSS_PROP_RUBY_ALIGN,
	CSS_PROP_RUBY_OVERHANG,
	CSS_PROP_MATH_STYLE,
	CSS_PROP_MATH_DEPTH,
	CSS_PROP_TEXT_EMPHASIS_STYLE,
	CSS_PROP_TEXT_EMPHASIS_COLOR,
	CSS_PROP_TEXT_EMPHASIS_POSITION,
	CSS_PROP_TOUCH_ACTION,
	CSS_PROP_FILL,
	CSS_PROP_STROKE,
	CSS_PROP_FILL_OPACITY,
	CSS_PROP_STROKE_OPACITY,
	CSS_PROP_STROKE_WIDTH,
	CSS_PROP_STROKE_LINECAP,
	CSS_PROP_STROKE_LINEJOIN,
	CSS_PROP_STROKE_MITERLIMIT,
	CSS_PROP_STROKE_DASHOFFSET,
	CSS_PROP_STROKE_DASHARRAY,
	CSS_PROP_FILL_RULE,
	CSS_PROP_CLIP_RULE,
	CSS_PROP_MASK_TYPE,
	CSS_PROP_MARKER_START,
	CSS_PROP_MARKER_MID,
	CSS_PROP_MARKER_END,
	CSS_PROP_TEXT_ANCHOR,
	CSS_PROP_DOMINANT_BASELINE,
	CSS_PROP_STOP_COLOR,
	CSS_PROP_STOP_OPACITY,
	CSS_PROP_FLOOD_COLOR,
	CSS_PROP_FLOOD_OPACITY,
	CSS_PROP_LIGHTING_COLOR,
	CSS_PROP_TABLE_LAYOUT,
	/* The individual transform properties: translate (x, y, z), rotate (axis and angle) and scale (x, y, z). */
	CSS_PROP_TRANSLATE_X,
	CSS_PROP_TRANSLATE_Y,
	CSS_PROP_TRANSLATE_Z,
	CSS_PROP_ROTATE_X,
	CSS_PROP_ROTATE_Y,
	CSS_PROP_ROTATE_Z,
	CSS_PROP_ROTATE_ANGLE,
	CSS_PROP_SCALE_X,
	CSS_PROP_SCALE_Y,
	CSS_PROP_SCALE_Z,
	CSS_PROP_APPEARANCE,
	/*
	 * The mask's image, repeat, position (x, y) and size (width, height), as the background's; a value each layer (the style's mask_* fields hold the first).
	 * The ten mask longhands, to CSS_PROP_MASK_MODE, stand together: the parser and the cascade tell them by that range, and the last four have no field.
	 */
	CSS_PROP_MASK_IMAGE,
	CSS_PROP_MASK_REPEAT,
	CSS_PROP_MASK_POSITION_X,
	CSS_PROP_MASK_POSITION_Y,
	CSS_PROP_MASK_SIZE_WIDTH,
	CSS_PROP_MASK_SIZE_HEIGHT,
	/* The longhands of the mask's layers that have no field of their own in a style. */
	CSS_PROP_MASK_CLIP,
	CSS_PROP_MASK_ORIGIN,
	CSS_PROP_MASK_COMPOSITE,
	CSS_PROP_MASK_MODE,
	CSS_PROP_LETTER_SPACING,
	CSS_PROP_WORD_SPACING,
	/* The border image's five longhands, in this order (the shorthand writes them as one run). */
	CSS_PROP_BORDER_IMAGE_SOURCE,
	CSS_PROP_BORDER_IMAGE_SLICE,
	CSS_PROP_BORDER_IMAGE_WIDTH,
	CSS_PROP_BORDER_IMAGE_OUTSET,
	CSS_PROP_BORDER_IMAGE_REPEAT,
	CSS_PROP_IMAGE_RENDERING,
	/* The fewest lines of a block left at the end of a fragment (orphans) and at the start of the next (widows). */
	CSS_PROP_ORPHANS,
	CSS_PROP_WIDOWS,
	/* The distance between tab stops: a number of spaces or a length. */
	CSS_PROP_TAB_SIZE,
	/* The distance from the viewer to the plane z = 0 of the children, or none. */
	CSS_PROP_PERSPECTIVE,
	/* backface-visibility: visible or hidden; transform-style: flat or preserve-3d. */
	CSS_PROP_BACKFACE_VISIBILITY,
	CSS_PROP_TRANSFORM_STYLE,
	/* offset-rotate: auto or reverse and an angle, or an angle alone. */
	CSS_PROP_OFFSET_ROTATE,
	/* text-underline-offset: auto, or a length or percentage (of the font size), a negative one too. */
	CSS_PROP_TEXT_UNDERLINE_OFFSET,
	/* color-scheme: normal, or the bits of the color schemes the element supports (CSS_COLOR_SCHEME_*). */
	CSS_PROP_COLOR_SCHEME,
	/* offset-path: none, a path, a ray, a basic shape, a url or a reference box. */
	CSS_PROP_OFFSET_PATH,
	/* offset-distance: a length or percentage along the path. */
	CSS_PROP_OFFSET_DISTANCE,
	/* offset-position: normal, auto or a position (x then y). */
	CSS_PROP_OFFSET_POSITION_X,
	CSS_PROP_OFFSET_POSITION_Y,
	/* offset-anchor: auto or a position (x then y). */
	CSS_PROP_OFFSET_ANCHOR_X,
	CSS_PROP_OFFSET_ANCHOR_Y,
	/* unicode-bidi: how an inline box takes part in the bidirectional reordering. */
	CSS_PROP_UNICODE_BIDI,
	/* scroll-margin and scroll-padding: the four physical sides (top, right, bottom, left in this order), then the logical ones. */
	CSS_PROP_SCROLL_MARGIN_TOP,
	CSS_PROP_SCROLL_MARGIN_RIGHT,
	CSS_PROP_SCROLL_MARGIN_BOTTOM,
	CSS_PROP_SCROLL_MARGIN_LEFT,
	CSS_PROP_SCROLL_PADDING_TOP,
	CSS_PROP_SCROLL_PADDING_RIGHT,
	CSS_PROP_SCROLL_PADDING_BOTTOM,
	CSS_PROP_SCROLL_PADDING_LEFT,
	CSS_PROP_SCROLL_MARGIN_INLINE_START,
	CSS_PROP_SCROLL_MARGIN_INLINE_END,
	CSS_PROP_SCROLL_MARGIN_BLOCK_START,
	CSS_PROP_SCROLL_MARGIN_BLOCK_END,
	CSS_PROP_SCROLL_PADDING_INLINE_START,
	CSS_PROP_SCROLL_PADDING_INLINE_END,
	CSS_PROP_SCROLL_PADDING_BLOCK_START,
	CSS_PROP_SCROLL_PADDING_BLOCK_END,
	/* column-rule: its width, style and colour. */
	CSS_PROP_COLUMN_RULE_WIDTH,
	CSS_PROP_COLUMN_RULE_STYLE,
	CSS_PROP_COLUMN_RULE_COLOR,
	/* contain-intrinsic-size: the physical width and height, then the logical inline and block size. */
	CSS_PROP_CONTAIN_INTRINSIC_WIDTH,
	CSS_PROP_CONTAIN_INTRINSIC_HEIGHT,
	CSS_PROP_CONTAIN_INTRINSIC_INLINE_SIZE,
	CSS_PROP_CONTAIN_INTRINSIC_BLOCK_SIZE,
	/* overflow-clip-margin: a box and a length. */
	CSS_PROP_OVERFLOW_CLIP_MARGIN,
	/* The SVG geometry properties x, y, cx, cy, r, rx and ry. */
	CSS_PROP_SVG_X,
	CSS_PROP_SVG_Y,
	CSS_PROP_SVG_CX,
	CSS_PROP_SVG_CY,
	CSS_PROP_SVG_R,
	CSS_PROP_SVG_RX,
	CSS_PROP_SVG_RY,
	/* CSS Scroll Snap: the axis and strictness of a scroll container, and where each box snaps and whether it may be passed. */
	CSS_PROP_SCROLL_SNAP_TYPE,
	CSS_PROP_SCROLL_SNAP_ALIGN,
	CSS_PROP_SCROLL_SNAP_STOP,
	/* overscroll-behavior's axes (the flow-relative ones become physical in the cascade), scrollbar-width and -gutter, and scroll-behavior. */
	CSS_PROP_OVERSCROLL_X,
	CSS_PROP_OVERSCROLL_Y,
	CSS_PROP_OVERSCROLL_INLINE,
	CSS_PROP_OVERSCROLL_BLOCK,
	CSS_PROP_SCROLLBAR_WIDTH,
	CSS_PROP_SCROLLBAR_GUTTER,
	CSS_PROP_SCROLL_BEHAVIOR,
	/* overlay: UA-controlled top-layer participation (none or auto). */
	CSS_PROP_OVERLAY,
	/* perspective-origin: horizontal and vertical 2D origin. */
	CSS_PROP_PERSPECTIVE_ORIGIN_X,
	CSS_PROP_PERSPECTIVE_ORIGIN_Y,
	/* Font sub-properties tracked for computed font shorthand serialization. */
	CSS_PROP_FONT_VARIANT_CAPS,
	CSS_PROP_FONT_STRETCH,
	CSS_PROP_FONT_KERNING,
	CSS_PROP_FONT_VARIANT_LIGATURES,
	CSS_PROP_FONT_VARIANT_NUMERIC,
	CSS_PROP_FONT_VARIANT_EAST_ASIAN,
	CSS_PROP_FONT_VARIANT_ALTERNATES,
	CSS_PROP_FONT_VARIANT_POSITION,
	CSS_PROP_FONT_VARIANT_EMOJI,
	CSS_PROP_FONT_OPTICAL_SIZING,
	CSS_PROP_FONT_VARIATION_SETTINGS,
	CSS_PROP_FONT_FEATURE_SETTINGS,
	CSS_PROP_FONT_SIZE_ADJUST,
	CSS_PROP_FONT_LANGUAGE_OVERRIDE,
	/* font-palette: not a part of the font shorthand, so it stands outside the range above. */
	CSS_PROP_FONT_PALETTE,
	CSS_PROP_FIELD_SIZING,
	CSS_PROP_TEXT_ALIGN_LAST,
	CSS_PROP_TEXT_SPACING_TRIM,
	CSS_PROP_MATH_SHIFT,
	/* The scroll timelines (css/timeline.c; known only while css_timelines_enabled()). */
	CSS_PROP_ANIMATION_TIMELINE,
	CSS_PROP_ANIMATION_RANGE_START,
	CSS_PROP_ANIMATION_RANGE_END,
	CSS_PROP_SCROLL_TIMELINE_NAME,
	CSS_PROP_SCROLL_TIMELINE_AXIS,
	CSS_PROP_VIEW_TIMELINE_NAME,
	CSS_PROP_VIEW_TIMELINE_AXIS,
	CSS_PROP_VIEW_TIMELINE_INSET,
	CSS_PROP_TIMELINE_SCOPE,
	/* The keyword properties of css_style.hints, in the order of enum css_hint: all but the first are inherited. */
	CSS_PROP_RESIZE,
	CSS_PROP_TEXT_RENDERING,
	CSS_PROP_PRINT_COLOR_ADJUST,
	CSS_PROP_FONT_SMOOTHING,
	CSS_PROP_FORCED_COLOR_ADJUST,
	CSS_PROP_EMPTY_CELLS,
	CSS_PROP_TEXT_SIZE_ADJUST,
	CSS_PROP_COUNT
};

/*
 * One token: its type, its text (the name of an ident, function,
 * at-keyword or hash, the value of a string or URL, the unit of a
 * dimension; unescaped, in the sheet's arena), its number and, for a
 * delimiter, its code point.
 */
struct css_token {
	/* Original UTF16 half-open token extent, excluding skipped leading comments. */
	size_t source_start;
	size_t source_end;
	/* Comments skipped directly before this token, if any, stored in the arena. */
	const uint16_t *leading_comments;
	size_t leading_comments_length;
	int type;
	const uint16_t *text;
	size_t length;
	double number;
	int integer;
	/* Nonzero when a numeric token began with an explicit '+' or '-' sign in the source. */
	int signed_number;
	uint32_t delim;
	int hash_is_id;
	int synthesized;
	int from_attr;
};

/*
 * One simple selector: a name (an atom), and for attributes a value (an
 * atom), a comparison, and explicit attribute case flags.  A pseudo-class is
 * pseudo (CSS_PSEUDO_*); :not,
 * :is, :where and :has keep their argument selectors (in the sheet's
 * arena), the :nth-* ones the a and b of an+b.  A pseudo-element is pseudo
 * (CSS_PSEUDO_ELEMENT_*).
 */
struct css_simple {
	int kind;
	struct vm_string *name;
	/* A type or attribute selector's name as written (an XML document's names match it with case; name is folded). */
	struct vm_string *exact;
	struct vm_string *value;
	int match;
	/* An attribute selector's *|: the attribute may be in any namespace (otherwise only in none). */
	int any_namespace;
	/*
	 * What namespace a type, universal or attribute selector asks for (CSS_NS_*), for CSS_NS_ONE its DOM_NS_* class, and for
	 * a class of DOM_NS_OTHER the URI (an atom).
	 */
	int space;
	int space_class;
	struct vm_string *space_uri;
	int case_insensitive;
	int case_sensitive;
	int pseudo;
	const struct css_selector *arguments;
	size_t argument_count;
	/* :dir() keeps the direction it asks for here (CASCADE_DIR_LTR, CASCADE_DIR_RTL, CASCADE_DIR_NONE for another word). */
	int nth_a;
	int nth_b;
};

/*
 * One compound selector and the combinator that joins it to the compound
 * on its left.
 */
struct css_compound {
	struct css_simple *simples;
	size_t count;
	int combinator;
	int pseudo_element;
	/* A view transition pseudo-element's name (NULL for *) and the classes it asks for. */
	struct vm_string *pseudo_name;
	struct vm_string *pseudo_classes[2];
	int pseudo_class_count;
};

/*
 * A complex selector, compounds from left to right, its specificity
 * (ids << 16 | classes << 8 | types), and how deeply the selector lists
 * in its pseudo-classes nest (0 when it holds none).
 */
struct css_selector {
	struct css_compound *compounds;
	size_t count;
	uint32_t specificity;
	uint32_t depth;
};

/*
 * A sum of lengths of the kinds calc() mixes, each the number of its unit:
 * pixels (the absolute units converted), percentages, font-relative and
 * viewport-relative lengths, and at most one min(), max() or clamp()
 * inside it times a factor (nested, in the parse's arena; two or more
 * such functions are held as a sum of them, itself nested).
 * The cascade turns it into pixels and a percentage the layout resolves.
 */
struct css_calc_sum {
	float px;
	float percent;
	/* A direct percentage keeps its type even after its coefficient becomes zero. */
	int has_percent;
	/* Non-zero when a length sum was divided by a px length to form a unitless ratio. */
	int is_ratio;
	float em;
	float ex;
	float ch;
	float cap;
	float ic;
	float rem;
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
	const struct css_calc *nested;
	float nested_factor;
};

/*
 * A calc(), min(), max() or clamp() length: one sum, or the
 * least or greatest of several, or the middle one of three.  Nested in
 * a sum, a calculation of several sums adds them.
 */
struct css_calc {
	int operation;
	int round_strategy;
	size_t count;
	struct css_calc_sum sums[CSS_CALC_ARGUMENTS];
};

struct css_value_layers;
struct css_declared_offset_path;

/* In the keyword of a declared text-emphasis-style: the mark is the open one (the rest is its css_emphasis_mark). */
#define CSS_EMPHASIS_VALUE_OPEN	0x100

/*
 * A declared value, as parsed: a keyword, a length, a number, a color or
 * font families.  A length whose unit is CSS_DUNIT_CALC is the
 * calculation calc points at (in the arena the value was parsed into).
 * Every pointer is in the parse's arena or an atom.  A declaration holds
 * one of these for each longhand, so it is kept small: the pointers
 * only one kind of value uses share one slot, which is read only after
 * the kind is checked.
 */
struct css_value {
	int kind;
	int keyword;
	float number;
	int unit;
	uint32_t color;
	int family_count;
	/* The families in order (family_count of them). */
	struct vm_string *const *families;
	const struct css_calc *calc;
	/* A name (an atom): a grid line's (NULL for none), or the one a property's keyword form carries. */
	struct vm_string *ident;
	/* The kind's own part, as the kind says. */
	union {
		/* CSS_VALUE_NUMBER of z-index or order: the integer, exactly (number holds it only to a float's precision). */
		int integer;
		/* CSS_VALUE_FAMILIES. */
		struct {
			/* A bit for each family (the first the lowest) that is a generic family's keyword, not a string. */
			uint16_t family_generics;
			/* The generic family (css_generic_family) whose face draws the list: the first name's, kept or not, that the system has a face for, else the initial one. */
			uint16_t family_face;
		};
		/* CSS_VALUE_URL. */
		struct vm_string *url;
		/* CSS_VALUE_GRADIENT: a background image that is a gradient. */
		const struct css_gradient *gradient;
		/* CSS_VALUE_CONTENT. */
		const struct css_content *content;
		/* CSS_VALUE_COUNTERS. */
		const struct css_counter_list *counters;
		/* CSS_VALUE_QUOTES. */
		const struct css_quotes *quotes;
		/* CSS_VALUE_CURSOR. */
		const struct css_cursor_images *cursor_images;
		/* CSS_VALUE_SHADOWS. */
		const struct css_shadow_list *shadows;
		/* CSS_VALUE_FILTERS (the URLs of a sheet's references are resolved in place). */
		struct css_filter_list *filters;
		/* CSS_VALUE_TRANSFORMS. */
		const struct css_transform_list *transforms;
		/* CSS_VALUE_INSET. */
		const struct css_declared_inset *inset;
		/* CSS_VALUE_SHAPE. */
		const struct css_declared_shape *shape;
		/* CSS_VALUE_TRACKS. */
		const struct css_track_list *tracks;
		/* CSS_VALUE_AREAS: grid-template-areas' cells (none when NULL). */
		const struct css_grid_areas *areas;
		/* CSS_VALUE_ANCHOR: a sum with anchor functions. */
		const struct css_anchor_expr *anchor;
		/* CSS_VALUE_ANCHOR_NAMES: the names of anchor-name or anchor-scope. */
		const struct css_anchor_names *anchor_names;
		/* CSS_VALUE_TIMELINE. */
		const struct css_timeline_list *timeline;
		/* CSS_VALUE_TRY: position-try-fallbacks' entries. */
		const struct css_try_list *try_list;
		/* CSS_VALUE_LAYERS: the entries of a multiple background (the sheet's relative URLs are resolved in place). */
		struct css_value_layers *layers;
		/* CSS_VALUE_OFFSET_PATH (the sheet's relative URL is resolved in place). */
		struct css_declared_offset_path *offset_path;
		/* CSS_VALUE_IMAGE_SET (the sheet's relative URLs are resolved in place). */
		struct css_image_set *image_set;
		/* CSS_VALUE_COLOR: the color as written in a space of its own, or NULL. */
		const struct css_spaced_color *spaced;
	};
};

/*
 * One entry of a declared scroll timeline list: its kind (a css_timeline_kind, a css_range_name or a
 * css_timeline_axis, as the property says), the axis and scroller of scroll() and view(), its name (NULL for none),
 * and its lengths.  A length keeps its unit (CSS_VALUE_KEYWORD for auto) and the extent of its text in the text
 * that was read; a length not written has an empty extent.
 */
struct css_timeline_item {
	unsigned char kind;
	unsigned char axis;
	unsigned char scroller;
	const struct vm_string *name;
	struct css_value length[2];
	size_t from[2];
	size_t to[2];
};

/*
 * A declared list of a scroll timeline longhand as parsed (css/timeline.c): the first count entries of the total
 * written (at most CSS_ANIMATIONS are kept).
 */
struct css_timeline_list {
	size_t total;
	uint8_t count;
	/* timeline-scope: all. */
	uint8_t all;
	struct css_timeline_item items[CSS_ANIMATIONS];
};

/*
 * The declared entries of a comma separated list of a background longhand,
 * in order.  Each entry is a value of the longhand itself (none of them is
 * a list).
 */
struct css_value_layers {
	size_t count;
	struct css_value *items;
};

/* One declared grid track: its kind, its size (a length, or the fr share) and minmax()'s minimum. */
struct css_declared_track {
	int kind;
	struct css_value size;
	int minimum_kind;
	struct css_value minimum;
	/* The semantic minimum survives the legacy coarse track kind until cascade. */
	int minimum_rule;
	/* The maximum keyword survives parsing before computed lengths are resolved. */
	int maximum_rule;
};

/*
 * A declared grid template, kept in the parse's arena (none is an empty
 * list).  Its tracks and line names grow as they are read: room is 0 with
 * both NULL, or else tracks holds room of them and names room + 1, the ones
 * not used zero.
 */
struct css_track_list {
	struct css_declared_track *tracks;
	size_t room;
	size_t count;
	/* The one auto-fill or auto-fit repeat(): where its tracks start, how many, and whether it is auto-fit. */
	int repeat_at;
	int repeat_length;
	int repeat_fit;
	/* How many names the repeat's first line has before its own, and how many of its last line's are its own. */
	int repeat_name_prefix;
	int repeat_name_end;
	/* The names of the count + 1 lines around the tracks, and whether any line has one. */
	struct css_line_names *names;
	int named;
	/* A subgrid's value as it serializes ("subgrid" and its line-name lists), NUL-terminated in the arena; NULL otherwise. */
	const char *subgrid;
	/* The same line names as parts, in the parse's arena (NULL when none). */
	const struct css_subgrid_names *subgrid_names;
	/* A template with a repeat(): its text as written (spaces normalized, lengths in ems unresolved), NUL-terminated in the arena; NULL otherwise. */
	const char *declared;
};

/* The edges a declared inset() was written as: xywh() or rect(), which compute to the inset() they make. */
#define CSS_SHAPE_EDGES_XYWH	1
#define CSS_SHAPE_EDGES_RECT	2

/* One command of a declared shape(): as css_shape_command has it, with declared lengths. */
struct css_declared_shape_command {
	int kind;
	int by;
	struct css_value point[2];
	unsigned controls;
	struct css_value control[2][2];
	int anchor[2];
	unsigned radii;
	struct css_value radius[2];
	int sweep;
	int large;
	float rotate;
};

/* A declared shape-outside: the shape as css_shape has it, with declared lengths. */
struct css_declared_shape {
	int kind;
	int box;
	struct css_value radius[2];
	int radius_keyword[2];
	struct css_value at[2];
	int at_end[2];
	int at_given;
	/* inset()'s sides; or, by edges, xywh()'s x, y, width, height or rect()'s top, right, bottom, left (auto as the keyword). */
	struct css_value inset[4];
	int edges;
	int rounded;
	struct css_value round[4][2];
	struct css_value (*points)[2];
	unsigned point_count;
	const struct css_gradient *gradient;
	/* shape(): the fill rule, the starting point and the commands (in the parse's arena). */
	int evenodd;
	/* path(): raw ASCII SVG path data string (NULL for non-path shapes). */
	const char *path_data;
	struct css_value from[2];
	struct css_declared_shape_command *commands;
	unsigned command_count;
};

/*
 * A declared offset-path other than none.  box is the reference box as written (0: none written, then 1 border-box, 2
 * padding-box, 3 content-box, 4 fill-box, 5 stroke-box, 6 view-box); data (NUL-terminated, in the parse's arena) is
 * the path() of kind CSS_OFFSET_PATH_DATA as written; ray() has its angle in degrees, size, contain and at (at_given
 * tells whether it wrote one); a basic shape is in shape; url is the reference of kind CSS_OFFSET_URL.
 */
struct css_declared_offset_path {
	int kind;
	int box;
	const char *data;
	float angle;
	int size;
	int contain;
	int at_given;
	struct css_value at[2];
	const struct css_declared_shape *shape;
	struct vm_string *url;
};

/*
 * Four declared values, top, right, bottom, left: the lengths of clip-path's
 * inset() and of clip's rect(), or the components of border-image-slice,
 * -width and -outset.
 */
struct css_declared_inset {
	struct css_value lengths[4];
};

/*
 * One declared box shadow: its offset, blur and spread as
 * declared lengths (the missing ones zero pixels), how many of them were
 * written, its color (and the space it was written in, NULL for none) and
 * whether it is inset.
 */
struct css_declared_shadow {
	struct css_value lengths[4];
	int written;
	uint32_t color;
	const struct css_spaced_color *spaced;
	int inset;
};

/* One declared filter function: its kind and its argument (a number, a percentage, a length or an angle in degrees). */
struct css_declared_filter {
	int kind;
	struct css_value amount;
	struct css_declared_shadow shadow;
	struct vm_string *url;
};

/* A declared filter list, kept in the parse's arena (none is an empty list). */
struct css_filter_list {
	struct css_declared_filter filters[CSS_FILTERS];
	size_t count;
};

/*
 * One declared transform function, as css_transform_op has it (the lengths are declared: units not yet resolved; a perspective keeps
 * its distance in length[0], with the keyword none for no distance).
 */
struct css_declared_transform {
	int kind;
	struct css_value length[3];
	float number[6];
	float depth[10];
};

/* A declared transform: its functions in order, kept in the parse's arena (none is an empty list). */
struct css_transform_list {
	const struct css_declared_transform *ops;
	size_t count;
};

/* A declared box-shadow list, kept in the parse's arena (none is an empty list). */
struct css_shadow_list {
	struct css_declared_shadow shadows[CSS_SHADOWS];
	size_t count;
};

/*
 * One declaration: a property, its value and whether it is !important.
 */
struct css_declaration {
	int property;
	int important;
	struct css_value value;
	struct vm_string *custom_name;
	const struct css_token *raw;
	size_t raw_count;
	int pending_property;
	/* Nonzero for a pending declaration of a property that takes colors: a system color in its tokens is read as the element's used color scheme says. */
	int scheme_colors;
	/* Nonzero for a pending declaration parsed in quirks mode, so var() substitution re-parses it in quirks mode. */
	int quirks;
	/*
	 * The absolute URL of where a pending or custom declaration was written (an atom), which the URLs its value ends with are
	 * resolved by; NULL: the element's own base.  Only those two kinds read it.
	 */
	struct vm_string *base;
};

/*
 * One custom property an element has: its name, its value's
 * tokens with every var() replaced (none: the property is invalid), and
 * the next one of the element's list, which ends in its parent's list.
 */
struct css_custom {
	struct vm_string *name;
	const struct css_token *tokens;
	size_t count;
	const struct css_custom *next;
	int invalid;
	/* For a node the engine keeps, how many nodes its list has, itself and those after it (0 for another); not part of its content. */
	size_t length;
	/* For a draft, whether its references are replaced yet (cascade_custom_state); 0 (resolved) for a node the engine keeps. */
	unsigned char state;
	/* For a node being drafted, the base of the declaration that set it (NULL for a node the engine keeps); not part of its content. */
	const struct vm_string *base;
	/* For a node the engine keeps, the engine whose arena it is in (NULL for another); not part of its content. */
	struct css_engine *home;
};

/* How many custom properties with a value a style has, and the name of the one at a place of its list (NULL past the last). */
size_t css_custom_listed(const struct css_style *style, size_t place, struct vm_string **name);

/* The kinds of node a condition is made of (condition.c). */
enum css_condition_kind {
	CSS_CONDITION_LEAF,
	CSS_CONDITION_NOT,
	CSS_CONDITION_AND,
	CSS_CONDITION_OR,
	CSS_CONDITION_GROUP,
	CSS_CONDITION_UNKNOWN
};

/*
 * One node of a condition of parenthesized groups joined by and, or and not,
 * in the arena of the rule that owns it.  A leaf is what the reader of the
 * rule made of a group; an unknown group keeps only its place in the text.
 */
struct css_condition {
	int kind;
	/* The child of a NOT or a GROUP, or the first child of an AND or an OR. */
	const struct css_condition *first;
	/* The next child of the same parent. */
	const struct css_condition *next;
	const void *leaf;
	/* The text of an UNKNOWN group, as places in the tokenized text. */
	size_t source_start;
	size_t source_end;
	/* Nonzero when the node or one below it is UNKNOWN. */
	int unknown;
};

/* A reader's answer for a leaf it made of a group that has something in it it cannot read: the condition is unknown. */
#define CSS_CONDITION_PARTLY (-1)

/*
 * Reads a whole group (parentheses or a function) into a leaf in the arena:
 * 0, CSS_CONDITION_PARTLY, EINVAL for one it does not understand, or ENOMEM.
 * A leaf may not point at the tokens, which do not outlive the reading.  A
 * token copied into a leaf keeps its text in the tokenizer's arena, so the
 * leaf's arena must be that one or one that lives no longer.
 */
typedef int (*css_condition_reader)(void *context, struct wb_arena *arena, const struct css_token *tokens, size_t count, const void **leaf);

/* Answers for a leaf: 1 when it holds, 0 when it does not, -1 when that is unknown. */
typedef int (*css_condition_test)(void *context, const void *leaf);

/* The forms a query inside style() takes. */
enum css_style_form {
	CSS_STYLE_NAMED,
	CSS_STYLE_DECLARED,
	CSS_STYLE_RANGE
};

/* One query inside style(): the tokens are those it was read from, or a copy of them. */
struct css_style_query {
	int form;
	/* Written in parentheses of its own. */
	int grouped;
	/* The sides: the name; the name and the value; or the two or three values of a range (without the spaces around them). */
	const struct css_token *sides[3];
	size_t counts[3];
	/* A range's comparisons, as css_range_compare takes them. */
	int comparisons;
	int comparison[2];
};

/* Reads tokens as one query inside style() (--x, --x: value or a range), pointing into them; 0, or EINVAL when they are none. */
int css_style_query_read(const struct css_token *tokens, size_t count, struct css_style_query *query);

/* Tells whether left stands to right as a comparison of a range says. */
int css_range_compare(double left, int comparison, double right);

/* The word in front of a media query. */
enum css_media_restrictor {
	CSS_MEDIA_PLAIN,
	CSS_MEDIA_NOT,
	CSS_MEDIA_ONLY
};

/*
 * One media query: the word in front, whether it failed to read (it is then
 * not all), its media type when it has one (a copy of the token) and whether
 * that type is this browser's, and its condition (NULL for none).
 */
struct css_media_query {
	int restrictor;
	int invalid;
	int type_matches;
	const struct css_token *type;
	const struct css_condition *condition;
};

/* The features a condition may ask about: those of @media, or those of a query container. */
#define CSS_MEDIA_FEATURES_PAGE		0x1U
#define CSS_MEDIA_FEATURES_CONTAINER	0x2U

/*
 * A media query list: one of its queries must hold, and so must the list
 * it is nested in (parent, NULL at the top).
 */
struct css_media {
	struct css_media_query *queries;
	size_t query_count;
	const struct css_media *parent;
};

/*
 * The axes of a query container a condition or a unit measures.  INLINE is
 * the physical horizontal axis (the width) and BLOCK the physical vertical one
 * (the height); OWN_INLINE and OWN_BLOCK are the inline and block axes of the
 * container's own writing mode.
 */
#define CSS_CONTAINER_AXIS_INLINE	0x1U
#define CSS_CONTAINER_AXIS_BLOCK	0x2U
#define CSS_CONTAINER_AXIS_OWN_INLINE	0x4U
#define CSS_CONTAINER_AXIS_OWN_BLOCK	0x8U

/*
 * One query of an @container prelude: the container's name (NULL for any),
 * the condition on its size (NULL for a name alone) and the axes the
 * condition measures.  A condition with anything unknown in it never holds.
 */
struct css_container_query {
	struct vm_string *name;
	const struct css_condition *condition;
	unsigned axes;
};

/*
 * An @container prelude: one of its queries must hold, and so must the
 * prelude it is nested in (parent, NULL at the top), each against a
 * container of its own.
 */
struct css_container {
	const struct css_container_query *queries;
	size_t count;
	const struct css_container *parent;
};

/*
 * What parsing a value needs: the heap the names are atoms of, and the
 * arena a calculation is kept in.
 */
struct css_parse {
	struct vm_heap *heap;
	struct wb_arena *arena;
	int quirks;
};

/*
 * A style rule: its selectors and its declarations (in the sheet's arena).
 */
struct css_rule {
	struct css_selector *selectors;
	size_t selector_count;
	struct css_declaration *declarations;
	size_t declaration_count;
	const struct css_media *media;
	/* The @container preludes the rule is in (NULL for none): what they ask of its element's query containers. */
	const struct css_container *container;
	/* The @scope the rule is in (NULL for none). */
	const struct css_scope *scope;
	/* The cascade layer the rule is in: its place from 1 in the sheet's list (css_sheet.layers), 0 for none. */
	int layer;
	/* Nonzero for a rule inside @starting-style: it counts only in the starting style of an element with no style to change from. */
	int starting;
};

/*
 * An @scope rule's scope: the selectors of its roots (none for an implicit
 * scope, whose root is the parent of the sheet's owner, or the root element)
 * and of its limits (none for no limit), and the @scope it is nested in
 * (NULL for none), in the sheet's arena.  An element is in the scope when
 * it is a root or below one, and neither it nor an element between it and
 * the root matches a limit.
 */
struct css_scope {
	const struct css_selector *roots;
	size_t root_count;
	const struct css_selector *limits;
	size_t limit_count;
	const struct css_scope *parent;
};

/* How many names of a selector's ancestor compounds its index entry keeps for the cascade's ancestor filter. */
#define CSS_INDEX_ANCESTORS 4

/* The longest value of an attribute the ancestor filter tells from the others of its name. */
#define CSS_INDEX_VALUE_MAX 64U

/*
 * One selector of the rule index: the rule and which of its selectors, and
 * the hashes (css_index_name_hash) of up to CSS_INDEX_ANCESTORS ids,
 * classes, types and names of attributes (with the value, where a whole one is
 * asked: css_index_value_hash) its compounds ask of the element's ancestors
 * (0 ends them; none when the selector may reach anything but the ancestors).
 */
struct css_index_entry {
	uint32_t rule;
	uint32_t selector;
	uint32_t ancestors[CSS_INDEX_ANCESTORS];
};

/*
 * The run of index entries filed under one key (an atom; NULL marks an
 * empty slot of the table).
 */
struct css_index_bucket {
	struct vm_string *key;
	uint32_t start;
	uint32_t count;
};

/*
 * An open-addressed table of buckets by key; capacity is a power of two
 * (zero for a table with no key).
 */
struct css_index_table {
	struct css_index_bucket *slots;
	size_t capacity;
};

/*
 * The rule index of a sheet (index.c): its selectors grouped by the key
 * of their rightmost compound, the groups found by id, class, type or the
 * name of an attribute, the run of those only a root element can match, and
 * the run of selectors any element may match.  Each run is in rule order.
 */
struct css_rule_index {
	struct css_index_entry *entries;
	size_t entry_count;
	struct css_index_table ids;
	struct css_index_table classes;
	struct css_index_table tags;
	struct css_index_table attributes;
	uint32_t root_start;
	uint32_t root_count;
	uint32_t universal_start;
	uint32_t universal_count;
};

/*
 * A cascade layer a sheet names: its own name (an atom, the last word of its path; NULL for an anonymous layer) and the place
 * from 1 of the layer it is in (0 for none), which is before it in the sheet's list.
 */
struct css_layer {
	struct vm_string *name;
	int parent;
	/* Whether a place under no media list names it: its place in the order is then that one's or an earlier one's, whatever names it after. */
	int settled;
};

/* One place where a sheet names a layer (its place from 1 in the list), and the media list it is named under (NULL for none). */
struct css_layer_use {
	int layer;
	const struct css_media *media;
};

/*
 * A parsed style sheet: its rules (each with the @media lists it is
 * nested in), the URLs its @import rules name (atoms, in order) and their
 * media lists, its rule index and the arena all of them live in.
 */
/* An @font-palette-values rule of a sheet, and the @media it is nested in (NULL: none). */
struct css_sheet_palette {
	struct css_palette_rule rule;
	const struct css_media *media;
};

/*
 * An @view-transition rule of a sheet: its navigation descriptor (enum css_view_transition_navigation), the atoms of its
 * types (in the sheet's arena; none for types: none, and when it has no types), the @media it is nested in (NULL: none) and
 * its cascade layer (0 for none, which outranks every layer).  The document takes the last one that applies as a whole.
 */
struct css_sheet_transition {
	int navigation;
	struct vm_string **types;
	size_t type_count;
	const struct css_media *media;
	int layer;
};

/* A @position-try rule: its name (an atom) and its declarations (in the sheet's arena). */
struct css_try_rule {
	struct vm_string *name;
	struct css_declaration *declarations;
	size_t declaration_count;
	/* The cascade layer the rule is in (0 for none, which outranks every layer). */
	int layer;
};

/*
 * One keyframe of an @keyframes rule: its offset (0 to 1) and its declarations.  With a range name (an enum
 * css_range_name; CSS_RANGE_NORMAL, 0, without one) the offset is a fraction of that part of a view timeline, which the
 * cascade turns into an offset of the animation's range (and it may then be below 0 or past 1).
 */
struct css_keyframe {
	float offset;
	unsigned char range;
	struct css_declaration *declarations;
	size_t declaration_count;
};

/* An @keyframes rule: its name (an atom), its keyframes in the order written and the media list of the @media it is nested in (NULL: none). */
struct css_keyframes_rule {
	struct vm_string *name;
	struct css_keyframe *frames;
	size_t frame_count;
	const struct css_media *media;
	/* Whether a keyframe has a range name. */
	int ranged;
	/* The cascade layer the rule is in, by its number in the sheet (0: in none). */
	int layer;
};

/* The kinds of value the syntax of a registered custom property takes (an @property rule's syntax descriptor). */
#define CSS_SYNTAX_ANY			0	/* the universal syntax, * */
#define CSS_SYNTAX_NUMBER		1
#define CSS_SYNTAX_INTEGER		2
#define CSS_SYNTAX_LENGTH		3
#define CSS_SYNTAX_PERCENTAGE		4
#define CSS_SYNTAX_LENGTH_PERCENTAGE	5
#define CSS_SYNTAX_COLOR		6
#define CSS_SYNTAX_ANGLE		7
#define CSS_SYNTAX_TIME			8
#define CSS_SYNTAX_OTHER		9	/* any other valid syntax: its values are taken as written and do not mix */
#define CSS_SYNTAX_RESOLUTION		10
#define CSS_SYNTAX_STRING		11
#define CSS_SYNTAX_URL			12
#define CSS_SYNTAX_IMAGE		13
#define CSS_SYNTAX_TRANSFORM_FUNCTION	14
#define CSS_SYNTAX_TRANSFORM_LIST	15
#define CSS_SYNTAX_CUSTOM_IDENT		16
#define CSS_SYNTAX_LITERAL		17

/* One |-separated branch of an @property syntax definition, with its multiplier (0, '+', or '#') and literal ident text if CSS_SYNTAX_LITERAL. */
struct css_syntax_component {
	int kind;
	int multiplier;
	const uint16_t *ident;
	size_t ident_length;
};

/*
 * An @property rule: the custom property it registers (an atom), the kind of value its syntax takes (CSS_SYNTAX_*), whether
 * it inherits, its initial value (tokens in the sheet's arena; none for the universal syntax without one) and the media list
 * of the @media it is nested in (NULL: none).
 */
struct css_property_rule {
	struct vm_string *name;
	int syntax;
	int inherits;
	const struct css_syntax_component *components;
	size_t component_count;
	const struct css_token *initial;
	size_t initial_count;
	const struct css_media *media;
	/* The cascade layer the rule is in, by its number in the sheet (0: in none). */
	int layer;
};

/* What the selectors of a sheet look at (found once, when the sheet is indexed), which decides what a change of an attribute or a state can restyle. */
#define CASCADE_FEATURE_HAS		0x1U
#define CASCADE_FEATURE_SIBLING		0x2U
#define CASCADE_FEATURE_NTH_OF		0x4U
/* What the S of an :nth-child(of S) reads of an element besides its type and the attributes it names (css_sheet.nth_reads): a class, an id, and what no name tells (the states, the children). */
#define CASCADE_NTH_CLASS		0x1U
#define CASCADE_NTH_ID			0x2U
#define CASCADE_NTH_OTHER		0x4U
#define CASCADE_FEATURE_STRUCTURE	0x8U
#define CASCADE_FEATURE_UA_STRUCTURE	0x10U
/* A :has() whose change cannot be traced to its anchors: one inside another :has(), a :host(), ::slotted() or :nth-child(of S), an @scope root or limit, or a pseudo-class that looks at the document. */
#define CASCADE_FEATURE_HAS_NESTED	0x20U
/* A selector counts the siblings after an element by a number (:nth-last-child, :nth-last-of-type). */
#define CASCADE_FEATURE_NTH_LAST	0x40U
/* A selector asks for the directionality (:dir()): a dir attribute or the text of a dir=auto element changes it for the elements below. */
#define CASCADE_FEATURE_DIR		0x100U
/* A selector asks of the form a control is in (:default, :indeterminate, :valid, :invalid): a control or a button that comes in or goes out, or changes its form or type, can change the others. */
#define CASCADE_FEATURE_FORM		0x200U
/* A selector asks whether a control, a form or a fieldset is valid (:valid, :invalid, :user-valid, :user-invalid): a change that can answer otherwise restyles the form and the fieldsets around it, with all below them. */
#define CASCADE_FEATURE_VALIDITY	0x400U
/* A rule is inside @starting-style. */
#define CASCADE_FEATURE_STARTING	0x80U

/* The directions of an element's dir attribute, and AUTO for a dir=auto element and for a bdi without a valid dir. */
#define CASCADE_DIR_NONE	0
#define CASCADE_DIR_LTR		1
#define CASCADE_DIR_RTL		2
#define CASCADE_DIR_AUTO	3

/* What one :has() looks at (css_has_entry's flags). */
#define CSS_HAS_SIBLING		0x1U	/* a relative selector joins siblings (+ or ~) */
#define CSS_HAS_STATE		0x2U	/* a pseudo-class that reads the state of an element (:checked, :defined) */
#define CSS_HAS_TEXT		0x4U	/* :empty, which the text of an element decides */
#define CSS_HAS_ANYATTR		0x8U	/* attributes that cannot be listed (:disabled, :lang, :read-only, :link) */
#define CSS_HAS_ANYELEM		0x10U	/* a compound that names no tag, class, id or attribute (:has(> *)), which any element can match */
#define CSS_HAS_NESTED		0x20U	/* only while the arguments are read: the :has() cannot be traced */
#define CSS_HAS_STRUCT		0x40U	/* the place among siblings or whether there are children (:first-child, :nth-child, :empty), which a child coming in or going out changes */
#define CSS_HAS_SIBLINGS_ONLY	0x80U	/* every relative selector joins siblings only (each combinator + or ~): the anchor is a sibling of what it looks at */
#define CSS_HAS_ANCHOR_ALONE	0x100U	/* no + or ~ follows the anchor's compound in its selector: the anchor's following siblings match as they did */
#define CSS_HAS_SIBLING_LEAD	0x200U	/* a relative selector begins with + or ~: the anchor can be a sibling of what it looks at, or of an element above it */
#define CSS_HAS_CHILD_LEAD	0x400U	/* every relative selector begins with > and joins no siblings: the anchor is the parent of an element its first compound matches */
#define CSS_HAS_PEERS		0x800U	/* :default or :indeterminate, which the change of another control can alter */
#define CSS_HAS_COUNTED		0x1000U	/* an :nth-child(of S), which the change of a sibling, before or after, can alter */
#define CSS_HAS_OUTER		0x2000U	/* an :is(), :where(), :not() or :nth-child(of) inside :has() has a complex selector: anchor may be below or on the changed element */
#define CSS_HAS_DIR		0x8000U	/* :dir(), which the text and the dir of any element above the one it is asked of decide */
#define CSS_HAS_SUBJECT		0x10000U	/* the anchor is the element its rule styles: nothing else matches otherwise when the answer changes */
#define CSS_HAS_OUTER_SIBLING	0x4000U	/* that inner complex selector joins siblings (+ or ~): anchor may also be in or below a following sibling */

/* One name a :has() argument looks at: a tag (the element's local name), a class, an id or an attribute (all atoms). */
enum css_has_kind {
	CSS_HAS_TAG,
	CSS_HAS_CLASS,
	CSS_HAS_ID,
	CSS_HAS_ATTRIBUTE
};

struct css_has_name {
	int kind;
	struct vm_string *name;
};

/*
 * One :has() of a sheet (index.c): the compound it stands in (the element
 * it is asked of), with the compound around the :is() or :not() it is the
 * last compound of (outer, NULL for none: the element matches it too),
 * what it looks at (CSS_HAS_*), how deep below the anchor
 * its arguments reach when each of them is a chain of child combinators
 * (0 when one is not), and the names its arguments mention.  has is the
 * :has() itself, whose arguments' first compounds are read with
 * CSS_HAS_CHILD_LEAD, and user_states the states of the user's doings
 * (DOM_USER_*) its arguments name.  Everything lives in the sheet's arena.
 */
struct css_has_entry {
	const struct css_compound *anchor;
	const struct css_compound *outer;
	const struct css_simple *has;
	unsigned flags;
	unsigned child_depth;
	const struct css_has_name *names;
	size_t name_count;
	unsigned user_states;
};

/* Where a name stands in the selectors of a sheet, as the element it is matched against relates to the element styled (index.c). */
#define CSS_POSITION_SELF	0x1U
#define CSS_POSITION_SUBTREE	0x2U
#define CSS_POSITION_SIBLINGS	0x4U
#define CSS_POSITION_WIDE	0x8U

/*
 * One use of a name: where it stands, and the compound it is in (with the one around the :is() or :not() it is the last compound
 * of), which the element that changed must be able to match; a NULL compound needs no test.  subject is the key the rule index
 * files the use's selector under (the id, class or type of its last compound, an atom), or for one filed under none what its last
 * compound asks of the element: of the elements below or after the one that changed, only those looked up by it can match the
 * selector.  NULL is any element.
 */
struct css_name_use {
	const struct css_compound *compound;
	const struct css_compound *outer;
	struct vm_string *subject;
	unsigned position;
};

/* How many uses of one name at a position other than the element's own are tested one by one before they all count. */
#define CSS_NAME_USES_MAX 16U

/* What a css_name_test is on: the class, the id, another attribute (by its name), a pseudo-class that reads the element's attributes or states, or one of the user's doings. */
#define CSS_NAME_TEST_CLASS	0
#define CSS_NAME_TEST_ID	1
#define CSS_NAME_TEST_OTHER	2
#define CSS_NAME_TEST_STATE	3
#define CSS_NAME_TEST_USER	4

/*
 * One attribute selector or pseudo-class (the simple selector), the key of its selector's subject (as css_name_use has it), where
 * it stands, and what it is on (CSS_NAME_TEST_*).  One of the user's doings (CSS_NAME_TEST_USER) also has the compound it is in
 * and the one around the :is() or :not() that compound is the last one of (as css_name_use has them), which the element that
 * changed must be able to match, and the key (a class, id or type) it is looked up by.  The tests of attributes and states
 * have NULL in all three.
 */
struct css_name_test {
	const struct css_simple *simple;
	struct vm_string *subject;
	unsigned position;
	int kind;
	const struct css_compound *compound;
	const struct css_compound *outer;
	struct vm_string *key;
};

/*
 * The positions of the classes and ids a sheet's selectors name: each table's bucket for a name holds the run of its uses (start
 * and count).  The tests are in the order of their kinds: the ones on class and id come first (up to other_start), then the
 * attribute selectors on other attributes, which the table of attributes finds by their names (folded to lower case) as runs,
 * then the pseudo-classes (from state_start), then those of the user's doings (from user_start): first the user_keyless ones
 * without a key, then runs that the table of users finds by their keys.
 */
struct css_name_positions {
	struct css_index_table classes;
	struct css_index_table ids;
	struct css_index_table attributes;
	/* The attribute selectors and pseudo-classes, with their positions: a change counts at a position when one of them matches the value before and not after, or after and not before. */
	struct css_name_test *tests;
	size_t test_count;
	size_t other_start;
	size_t state_start;
	size_t user_start;
	size_t user_keyless;
	struct css_index_table users;
	struct css_name_use *uses;
	int valid;
};

struct css_sheet {
	/*
	 * How many holders the sheet has: the one who made it, and each engine and table that took one with css_sheet_hold.
	 * css_sheet_destroy lets one go, and the last one frees the sheet.
	 */
	unsigned holds;
	struct wb_arena arena;
	struct css_rule *rules;
	size_t rule_count;
	struct vm_string **imports;
	struct css_media **import_media;
	/* Where each @import's at-keyword is in the text that was parsed (a UTF-16 offset), which names its rule in the CSSOM's source model. */
	size_t *import_starts;
	size_t import_count;
	/*
	 * The cascade layers the sheet names, each once, and the places that name them, in the order written.  They are ordered
	 * only among those of the other sheets of the tree, by the engine.  Of each @import: the layer it puts the imported sheet
	 * in (0 for none), and how many of the places come before the imported sheet's own (the @import's own too).
	 */
	struct css_layer *layers;
	size_t layer_count;
	struct css_layer_use *layer_uses;
	size_t layer_use_count;
	int *import_layers;
	size_t *import_layer_uses;
	struct css_font_face *font_faces;
	size_t font_face_count;
	/* The sheet's @font-palette-values rules, in the order written. */
	struct css_sheet_palette *palettes;
	size_t palette_count;
	/* The sheet's @view-transition rules, in the order written. */
	struct css_sheet_transition *transitions;
	size_t transition_count;
	struct css_try_rule *try_rules;
	size_t try_rule_count;
	struct css_keyframes_rule *keyframes;
	size_t keyframe_count;
	struct css_property_rule *properties;
	size_t property_count;
	/* The heap whose atoms the sheet carries (used when resolving URLs in registered initial values). */
	struct vm_heap *heap;
	struct css_rule_index index;
	int origin;
	/* Whether it is a sheet of a document in quirks mode: its declarations take lengths without a unit and colors without a #. */
	int quirks;
	/* Whether it holds the keyframes of a script's animation, whose offsets may be any percentage (css_sheet_create_script). */
	int script;
	/*
	 * The identifiers of the sheet that may name a data-*, aria-*, role or
	 * tabindex attribute (in an attribute selector or attr()), copies of
	 * the tokens (in the arena): a change to such an attribute that
	 * none of the page's sheets names cannot change a style.
	 */
	struct css_token *data_names;
	size_t data_name_count;
	/*
	 * The identifiers of the sheet that name an attribute in attr() (whatever the attribute is),
	 * copies of the tokens (in the arena): a change to such an attribute can change the text
	 * of generated content.
	 */
	struct css_token *attr_names;
	size_t attr_name_count;
	/*
	 * Whether the sheet writes a counter or a quote (counter-reset, counter-increment, counter-set, counter(), counters() or
	 * a quote word): such a sheet counts as one that reaches past its tree (css_sheet_wide).
	 */
	int orders_content;
	/*
	 * What the sheet's selectors look at (CASCADE_FEATURE_*, the user agent's
	 * counting not told apart), found by css_index_build with the index: an
	 * engine that borrows the sheet adds the features up instead of walking
	 * every selector of the sheet again.
	 */
	unsigned features;
	/* The :has() of the sheet that can be traced (css_has_entry), found with the features. */
	struct css_has_entry *has_entries;
	size_t has_entry_count;
	struct css_name_positions positions;
	/* The states of the user's doings (DOM_USER_*) the selectors name, those named inside a :has() and those named in the S of an :nth-child(of S), found with the features. */
	unsigned user_states;
	unsigned has_user_states;
	unsigned nth_user_states;
	/* What else the S of an :nth-child(of S) reads: CASCADE_NTH_* and css_index_nth_name of each attribute it names, found with the features. */
	uint64_t nth_reads;
};

/*
 * What simple selector of a query selector's last compound is checked before
 * entering general cascade matching.
 */
enum css_query_fast_kind {
	CSS_QUERY_FAST_NONE = 0,
	CSS_QUERY_FAST_ID,
	CSS_QUERY_FAST_CLASS,
	CSS_QUERY_FAST_TYPE,
	CSS_QUERY_FAST_ATTR_EQ
};

/*
 * Pre-filter descriptor for one selector in a css_query list.
 *
 * When standalone is nonzero, the selector has one compound with one id, class,
 * type, or exact attribute simple selector, so matching the pre-filter is the
 * complete match.
 */
struct css_query_fast {
	uint8_t kind;
	uint8_t standalone;
	struct vm_string *name;
	struct vm_string *exact;
	struct vm_string *value;
	const struct css_simple *simple;
};

/*
 * A selector list a script gave (querySelector, matches and closest): its selectors and the arena they live in.  The names in it
 * are atoms, which live as long as the heap, so the list needs no tracing.
 */
struct css_query {
	struct wb_arena arena;
	struct css_selector *selectors;
	size_t count;
	/* Pre-filter descriptors parallel to selectors (in arena), or NULL until prepared. */
	struct css_query_fast *fast;
	/* Nonzero when count == 1 and fast[0].standalone is set. */
	uint8_t single_standalone;
	/* Nonzero once user_states has been computed for this selector list. */
	uint8_t user_states_known;
	unsigned user_states;
};

/* The user agent's style sheet (ua.c). */
extern const char css_user_agent_sheet[];
extern const char css_user_agent_any_sheet[];
extern const char css_user_agent_math_sheet[];
extern const char css_user_agent_quirks_sheet[];

/* The tokenizer (tokenizer.c). */
int css_tokenize(struct wb_arena *arena, const uint16_t *units, size_t length, struct css_token **tokens, size_t *count);
int css_tokenize_stop(struct wb_arena *arena, const uint16_t *units, size_t length, int (*stop)(void *context), void *stop_context, struct css_token **tokens, size_t *count);
int css_tokenize_loose(struct wb_arena *arena, const uint16_t *units, size_t length, int (*stop)(void *context), void *stop_context, struct css_token **tokens, size_t *count);

/* The parser (parser.c). */
int css_parse_sheet(struct vm_heap *heap, const uint16_t *units, size_t length, int origin, int quirks, struct css_sheet *sheet);
int css_parse_declarations(struct vm_heap *heap, struct wb_arena *arena, const uint16_t *units, size_t length, struct css_declaration **declarations, size_t *count);
int css_parse_declarations_quirks(struct vm_heap *heap, struct wb_arena *arena, const uint16_t *units, size_t length, int quirks, struct css_declaration **declarations, size_t *count);
int css_supports_tokens(struct vm_heap *heap, const struct css_token *tokens, size_t count, int *holds);
void css_sheet_release(struct css_sheet *sheet);
int css_ident_equal(const struct css_token *token, const char *ascii);
int css_layer_name_valid(const struct css_token *tokens, size_t count);
/* Where the longhands of an offset shorthand are in its tokens (0 position, 1 path, 2 distance, 3 rotate, 4 anchor): token indexes, end excluded. */
struct css_offset_ranges {
	int present[5];
	size_t start[5];
	size_t end[5];
};
struct css_parse;
int css_offset_split(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_offset_ranges *out);
int css_offset_shape_canonical(const uint16_t *source, size_t source_length, struct wb_units *out, int *handled);
/* What three components of a position are to css_position_canonical: none, a depth after it, or a background's. */
#define CSS_POSITION_PLAIN 0
#define CSS_POSITION_DEPTH 1
#define CSS_POSITION_LAYERS 2
int css_position_axes(const uint16_t *units, const struct css_token *tokens, size_t count, int layered, const char *absent,
    struct wb_units *x, struct wb_units *y, int *known);
int css_position_canonical(const uint16_t *units, const struct css_token *tokens, size_t start, size_t end, int third,
    struct wb_units *out, int *known);

/* The unicode-range descriptor of @font-face (urange.c). */
int css_urange_parse(const uint16_t *units, size_t length, uint32_t *first, uint32_t *last);
size_t css_urange_normalize(struct css_unicode_range *ranges, size_t count);

/* Anchor positioning's values (anchor.c). */
int css_anchor_mentioned(const struct css_token *tokens, size_t count);
int css_calc_unit(const struct css_token *token, struct css_calc_sum *sum);
int css_anchor_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, int sizes, const struct css_anchor_expr **expr);
int css_position_area_parse(const struct css_token *tokens, size_t count, int *packed);
int css_try_fallbacks_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_try_list **list);
int css_try_order_parse(const struct css_token *tokens, size_t count, int *order);
int css_position_visibility_parse(const struct css_token *tokens, size_t count, int *bits);
int css_timeline_parse(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_value *value);
/* The scroll timelines' shorthands, and the most longhands one has (timeline.c). */
enum css_timeline_shorthand {
	CSS_TIMELINE_SHORT_SCROLL,
	CSS_TIMELINE_SHORT_VIEW,
	CSS_TIMELINE_SHORT_RANGE
};
#define CSS_TIMELINE_SHORT_MOST	CSS_TIMELINE_LONGHANDS
int css_timeline_shorthand_parse(struct css_parse *parse, int shorthand, const struct css_token *tokens, size_t count, int *properties, struct css_value *values, size_t *made);
int css_anchor_names_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_anchor_names **names);
int css_units_equal_ascii(const uint16_t *units, size_t length, const char *ascii);

/* The rule index (index.c). */
int css_index_build(struct css_sheet *sheet);
const struct css_index_bucket *css_index_find(const struct css_index_table *table, const struct vm_string *key);
uint32_t css_index_name_hash(const struct vm_string *name);
uint32_t css_index_value_hash(const struct vm_string *name, const struct vm_string *value);
unsigned css_index_user_state(int pseudo);

/* The two bits that stand for an attribute's name (an atom) in css_sheet.nth_reads, the same in every run: other names may share them. */
uint64_t css_index_nth_name(const struct vm_string *name);

/* Writes a math function as style values are written (anchor.c); handled 0 when it is as it was. */
int css_math_canonical(const struct wb_units *source, struct wb_units *out, int *handled);

/* Conditions (condition.c). */
int css_condition_parse(struct wb_arena *arena, const struct css_token *tokens, size_t count, int allow_or, css_condition_reader read, void *context, const struct css_condition **out);
int css_condition_value(const struct css_condition *condition, css_condition_test test, void *context);

/* Media queries (media.c).  features is CSS_MEDIA_FEATURES_PAGE or CSS_MEDIA_FEATURES_CONTAINER. */
int css_resolution_unit(const struct css_token *token, double *dppx);
int css_media_parse(struct wb_arena *arena, const struct css_token *tokens, size_t count, const struct css_media *parent, unsigned features, struct css_media **media);
int css_media_matches(const struct css_media *media, const struct css_media_env *env);
int css_container_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_container *parent, struct css_container **out);
int css_container_condition_holds(const struct css_condition *condition, const struct css_media_env *env);
int css_container_name_word(const struct css_token *token);

/* Values (values.c). */
int css_property_lookup(const struct css_token *name);
int css_property_first_longhand(int property);
int css_property_takes_color(int property);
int css_wide_keyword(const struct css_token *token, struct css_value *value);
int css_parse_value(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_token *name, struct css_declaration *out, size_t *out_count, size_t out_capacity);
int css_parse_property(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *out_count);
int css_parse_color(const struct css_token *tokens, size_t count, uint32_t *color);
/* Parses a color as css_parse_color() does, and gives the space of its own it was written in (NULL: none), in the parse's arena. */
int css_parse_color_spaced(struct css_parse *parse, const struct css_token *tokens, size_t count, uint32_t *color, const struct css_spaced_color **spaced);
/*
 * Puts a color (0xAARRGGBB) in the place of each currentcolor inside the color functions of a value that compute with
 * it (color-mix(), contrast-color() and the relative colors): the token becomes #rrggbbaa, its text taken from the
 * arena.  *found (which may be NULL) tells whether there was any.  Returns 0 or ENOMEM.
 */
int css_current_color_tokens(struct wb_arena *arena, struct css_token *tokens, size_t count, uint32_t color, int *found);
/* Makes *out the #rrggbbaa token of a color (0xAARRGGBB) that stands where the token was; its text is taken from the arena.  Returns 0 or ENOMEM. */
int css_color_hash_token(struct wb_arena *arena, uint32_t argb, const struct css_token *was, struct css_token *out);
/* Looks up a CSS named color (ASCII case-insensitive); returns 0 and its 24-bit RGB, or ENOENT. */
int css_named_color_rgb(const uint16_t *text, size_t length, uint32_t *rgb);
/*
 * Reads one length or percentage, a single token or a calc(), min(), max() or clamp(), into a declared value (the
 * calculation in the parse's arena); EINVAL for another value, or ENOMEM.
 */
int css_parse_length_component(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
/*
 * Reads one angle, a dimension or a math function of angles, in degrees; with percent not NULL a math function of
 * percentages is read too, its number with *percent 1.  A NaN is zero and the result is held finite.  EINVAL for another value.
 */
int css_parse_angle_component(const struct css_token *tokens, size_t count, float *value, int *percent);
/* Reads a list of filter functions (or none) as the filter property does, into the parse's arena; EINVAL for another value, or ENOMEM. */
int css_parse_filters(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_value *value);
/* Reads a system color's name (Canvas, CanvasText, ...) as its color in the dark scheme (dark nonzero) or the light one; EINVAL for another word. */
int css_system_color(const struct css_token *token, int dark, uint32_t *color);

/* Tells whether a value's functions and parentheses nest deeper than its recursive parsers allow. */
int css_value_nests_too_deeply(const struct css_token *tokens, size_t count);
/* Tells whether a property number (css_property_lookup's) is the font shorthand's. */
int css_property_is_font_shorthand(int property);
int css_syntax_matches(int syntax, const struct css_token *tokens, size_t count, int *matched_out);
int css_syntax_matches_component(const struct css_syntax_component *component, const struct css_token *tokens, size_t count, int *matched_out);
int css_syntax_matches_rule(const struct css_property_rule *rule, const struct css_token *tokens, size_t count, int *matched_out);
/* Tells whether a registered property's syntax takes a URL (<url> or <image>). */
int css_property_rule_takes_url(const struct css_property_rule *rule);
/* Makes the URLs of a list of tokens absolute with resolve: *tokens becomes a copy in the arena when one changes. */
int css_resolve_token_urls(struct vm_heap *heap, struct wb_arena *arena, const struct css_token **tokens, size_t count, css_url_resolver resolve, void *context);
int css_syntax_parse_tokens(struct wb_arena *arena, const struct css_token *tokens, size_t count, int *kind_out, const struct css_syntax_component **components_out, size_t *count_out);
int css_transform_fn_valid(const struct css_token *tokens, size_t count, int *valid_out);
int css_is_math_function(const struct css_token *token);
int css_math_fold_constants(struct wb_arena *arena, const struct css_token *in, size_t count, struct css_token **out, size_t *out_count);

/*
 * Writes one math function, from its name to its closing parenthesis, in the form a declaration writes it
 * (math-text.c), appended to out.  *read is 0, with nothing appended, for a form that is not read.  Returns 0 or
 * ENOMEM.
 */
int css_math_text(struct wb_arena *arena, const struct css_token *tokens, size_t count, struct wb_units *out, int *read);

/* Gives the pixels of a number of a unit (CSS_DUNIT_*, CSS_DUNIT_PERCENT for %) as an element measures them. */
typedef double (*css_math_measure_fn)(void *context, int unit, double number);

/* Tells whether css_math_measure() would replace a token. */
int css_math_measurable(const struct css_token *tokens, size_t count);

/*
 * Copies tokens into the arena with each relative length in a math function
 * that needs its values worked out (and each percentage in a sign()) as
 * pixels; without one, *measured is the tokens themselves and *found 0.
 * ENOMEM.
 */
int css_math_measure(struct wb_arena *arena, const struct css_token *tokens, size_t count, css_math_measure_fn measure, void *context, const struct css_token **measured, int *found);
double css_math_round(int strategy, double value, double step);
double css_math_modulo(int is_mod, double first, double second);
int css_is_image_function(const struct css_token *token);
size_t css_skip_block(const struct css_token *tokens, size_t count, size_t index);
int css_property_text_valid(struct vm_heap *heap, const uint16_t *units, size_t length, int *valid_out);
/* Tells whether a whole "@font-palette-values <name> { ... }" rule text makes a rule (0, or ENOMEM). */
int css_palette_text_valid(struct vm_heap *heap, const uint16_t *units, size_t length, int *valid_out);
/* Tells whether an unquoted family name of an @font-palette-values rule is one it may not give. */
int css_palette_name_reserved(const uint16_t *units, size_t length);
int css_unit_known(const struct css_token *token);

/*
 * What the lengths of a value relative to an element are measured from, all in CSS pixels without the zoom: the element's font
 * size, the root's, the element's line height and the viewport's size.
 */
struct css_custom_metrics {
	float font_size;
	float root_font_size;
	float line_height;
	/* The root element's line height (rlh). */
	float root_line_height;
	float viewport_width;
	float viewport_height;
	/* The writing mode is a vertical one (vi, vb, cqi and cqb). */
	int vertical;
	/*
	 * One axis of the size the container-relative units are measured against (vertical: the height), asked only for a value
	 * that has one (NULL: such a value is not computed).
	 */
	float (*query_size)(void *context, int vertical);
	void *query_context;
	/* The engine that measures a font for ch, ex, cap and ic and the root's for rch, rex, rcap and ric (NULL: ratios of the em), and the zoom the lengths above are divided by. */
	struct css_engine *engine;
	float zoom;
};

/* The most tokens a single-component computed custom property value takes (css_custom_computed). */
#define CSS_CUSTOM_COMPUTED_TOKENS 16

int css_custom_computed(int syntax, const struct css_token *in, size_t count, const struct css_custom_metrics *metrics, struct wb_arena *arena,
    struct css_token *out, size_t *out_count);
int css_custom_computed_rule(const struct css_property_rule *rule, const struct css_token *in, size_t count, const struct css_custom_metrics *metrics,
    struct wb_arena *arena, struct css_token **out_tokens, size_t *out_count, int *converted_out);

/* The color spaces a color converts to and from (color-space.c); the rgb ones come first. */
enum css_color_space {
	CSS_COLOR_SPACE_SRGB,
	CSS_COLOR_SPACE_SRGB_LINEAR,
	CSS_COLOR_SPACE_DISPLAY_P3,
	CSS_COLOR_SPACE_DISPLAY_P3_LINEAR,
	CSS_COLOR_SPACE_A98_RGB,
	CSS_COLOR_SPACE_PROPHOTO_RGB,
	CSS_COLOR_SPACE_REC2020,
	CSS_COLOR_SPACE_XYZ_D65,
	CSS_COLOR_SPACE_XYZ_D50,
	CSS_COLOR_SPACE_LAB,
	CSS_COLOR_SPACE_LCH,
	CSS_COLOR_SPACE_OKLAB,
	CSS_COLOR_SPACE_OKLCH,
	CSS_COLOR_SPACE_HSL,
	CSS_COLOR_SPACE_HWB
};

/* Converts a color between sRGB (encoded, 0 to 1) and a space; a hue that means nothing is NaN, and the way back does not clip. */
void css_color_from_srgb(int space, double c[3]);
void css_color_to_srgb(int space, double c[3]);

/* Returns which component of a space is its hue (0 or 2), or -1 when it has none. */
int css_color_hue_index(int space);

/* How a polar space's hue goes round between two colors (the hue interpolation methods); shorter is the default. */
enum css_hue_method {
	CSS_HUE_SHORTER,
	CSS_HUE_LONGER,
	CSS_HUE_INCREASING,
	CSS_HUE_DECREASING
};

/*
 * Mixes two colors (each its encoded sRGB channels and its alpha) at a share of the way from the first to the second, in
 * a space with the alpha premultiplied (a hue is not), and gives the mix in encoded sRGB, not clipped.
 */
void css_color_interpolate(int space, int hue, const double from[4], const double to[4], double share, double out[4]);
/*
 * Mixes two colors already in a space (channels[0] to channels[1], each three components and the alpha) as
 * css_color_interpolate does, but a NaN is a missing component, which takes the other's, and one missing on both is NaN in
 * the mix; nothing is converted.
 */
void css_color_mix_channels(int space, int hue, double channels[2][4], double share, double out[4]);
/* Appends a number of a color's computed value: six significant digits, no trailing zeros, never an exponent. */
int css_color_number_append(double value, struct wb_units *out);

/*
 * Reads a color interpolation method from the token at *index ("in", a space, and for a polar space a hue
 * interpolation method and "hue") to before count, and moves *index past it; EINVAL when it is not one.
 */
int css_color_method(const struct css_token *tokens, size_t count, size_t *index, int *space, int *hue);

/* The names of a color space ("xyz-d65" for xyz) and of a hue interpolation method. */
const char *css_color_space_name(int space);
const char *css_hue_method_name(int hue);

/*
 * A color before it is packed: its channels in encoded sRGB, not clipped to
 * the gamut (a color of a wider space keeps its place outside it), its alpha
 * from 0 to 1, and whether it is currentcolor (whose channels mean nothing).
 */
struct css_color {
	double c[3];
	double alpha;
	int current;
	/*
	 * Set for a color written in a space of its own (lab(), oklch(), color(), color-mix() and relative colors): the space,
	 * a bit for each missing component (bit 3 the alpha), and the components in the space, which the computed value writes.
	 */
	int spaced;
	int space;
	unsigned none;
	double own[3];
};

/* Packs a color to 8-bit sRGB (0xAARRGGBB, each channel clipped to the gamut) and unpacks it; CSS_CURRENT_COLOR is currentcolor. */
uint32_t css_color_pack(const struct css_color *color);
void css_color_unpack(uint32_t packed, struct css_color *color);

/* Avoids turning a non-keyword transparent color into the currentcolor sentinel. */
static inline uint32_t
css_color_avoid_sentinel(
	uint32_t color)
{
	/* Clears the low bit when a packed transparent color matches currentcolor. */
	if (color == CSS_CURRENT_COLOR)
		return 0;

	/* Keeps any other packed color unchanged. */
	return color;
}

int css_gradient_function(const struct css_token *token);
int css_gradient_image(const struct css_token *tokens, size_t count);
int css_cross_fade_share(const struct css_token *tokens, size_t count, double *share);
int css_gradient_parse(struct css_parse *parse, const struct css_token *tokens, size_t count, const struct css_gradient **gradient);
int css_parse_value_as(struct css_parse *parse, int property, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *out_count);
int css_parse_font(struct css_parse *parse, const struct css_token *tokens, size_t count, struct css_declaration *out, size_t *out_count);
int css_font_oblique_angle(const struct css_token *tokens, size_t count, size_t *used, float *degrees);

/*
 * The atoms of the heap as the CSS module makes and finds them.  While an engine is shared (css_engine_concurrent_begin)
 * the heap is used by several threads at once, so each call takes the process's lock of the atoms then; otherwise it
 * calls the heap directly.  Every call of the module that makes or finds an atom goes through these (atom.c).
 *
 * While the engine is shared, every thread that makes something in its heap holds the lock, the one that shared the
 * engine too: the heap has no lock of its own, and one thread that does not take its turn breaks the lists of all.  Only
 * atoms and the strings that are never moved are made then, by the calls below or between css_atom_enter and
 * css_atom_leave.  The heap ends the program at an atom, or a string that is never moved, made without the lock; a cell
 * that may be moved it does not look at, and none is made then.
 */
struct vm_string *css_atom_from_units(struct vm_heap *heap, const uint16_t *units, size_t length);
struct vm_string *css_atom_find_units(struct vm_heap *heap, const uint16_t *units, size_t length);
struct vm_string *css_atom_from_ascii(struct vm_heap *heap, const char *ascii);

/* Counts one more shared engine, of a heap (makes the lock the first time: 0 or ENOMEM), and one fewer. */
int css_atom_concurrent_begin(struct vm_heap *heap);
void css_atom_concurrent_end(struct vm_heap *heap);

/* Takes the lock of the atoms when an engine is shared, around a call that may make atoms or strings in the heap (a URL resolver); returns what css_atom_leave is given. */
int css_atom_enter(void);
void css_atom_leave(int locked);

/* The lengths of two basic shapes mixed, and a shape's length added to another's (css/cascade.c, for css/shape-mix.c). */
int css_length_add_plain(struct css_calc_holder *holder, const struct css_length *below, struct css_length *length);
int css_length_mix_plain(struct css_calc_holder *holder, const struct css_length *a, const struct css_length *b, float share, int nonnegative, struct css_length *out);

#endif

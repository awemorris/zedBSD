/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the two files of the MathML layout share: what a box of a MathML
 * element is laid out as and the lengths of its font (math.c), and the
 * operators and the spaces around them (math-operator.c).  Only those two
 * files read this.
 */

#ifndef KEILAND_BROWSER_LAYOUT_MATH_H
#define KEILAND_BROWSER_LAYOUT_MATH_H

#include "layout/layout.h"

/* What a box of a MathML element is laid out as. */
enum math_kind {
	/* Not a box of a MathML element that is laid out here. */
	MATH_NONE,
	/* A token element, whose content is text (laid out as lines). */
	MATH_TOKEN,
	/* Its children side by side on one baseline. */
	MATH_ROW,
	MATH_FRACTION,
	MATH_SUB,
	MATH_SUP,
	MATH_SUBSUP,
	MATH_SQRT,
	MATH_ROOT,
	MATH_SPACE,
	MATH_UNDER,
	MATH_OVER,
	MATH_UNDEROVER,
	/* mmultiscripts. */
	MATH_SCRIPTS,
	MATH_PADDED
};

/* The lengths of an element's own font that the layout places by. */
struct math_measure {
	layout_unit em;
	layout_unit x_height;
	/* The constants of the font's MATH table, or of its other measures (math.c names them). */
	layout_unit constant[TEXT_MATH_VALUES];
	/* The share of a root's height its index is raised to (1 is 100%). */
	float raise;
	/* The font, whether it has a MATH table, and the least height of its large operators. */
	struct text_font font;
	int table;
	layout_unit large;
};

/* The forms of an operator, by where it stands in its row. */
enum math_form {
	MATH_FORM_PREFIX,
	MATH_FORM_INFIX,
	MATH_FORM_POSTFIX
};

/* The properties of an operator, which the dictionary gives and the attributes change. */
enum {
	MATH_STRETCHY = 1,
	MATH_SYMMETRIC = 2,
	MATH_LARGEOP = 4,
	MATH_MOVABLE_LIMITS = 8,
	MATH_HORIZONTAL = 16
};

/* The operator a box of a row is. */
struct math_operator {
	/* The mo it is about: the box itself, or the one inside a box that carries it (a script's base, say). */
	struct layout_box *core;
	int form;
	/* The room before and after it in its row. */
	layout_unit before;
	layout_unit after;
	/* The properties (MATH_STRETCHY and the rest). */
	unsigned flags;
	/* The character of an operator of one character, else 0. */
	uint32_t code_point;
};

/* The constants of a MATH table (MathConstants) the layout places by, at their places in a math_measure. */
enum math_constant {
	MATH_AXIS_HEIGHT = 1,
	MATH_ACCENT_BASE_HEIGHT = 2,
	MATH_SUBSCRIPT_SHIFT_DOWN = 4,
	MATH_SUBSCRIPT_TOP_MAX = 5,
	MATH_SUBSCRIPT_BASELINE_DROP_MIN = 6,
	MATH_SUPERSCRIPT_SHIFT_UP = 7,
	MATH_SUPERSCRIPT_SHIFT_UP_CRAMPED = 8,
	MATH_SUPERSCRIPT_BOTTOM_MIN = 9,
	MATH_SUPERSCRIPT_BASELINE_DROP_MAX = 10,
	MATH_SUB_SUPERSCRIPT_GAP_MIN = 11,
	MATH_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT = 12,
	MATH_SPACE_AFTER_SCRIPT = 13,
	MATH_UPPER_LIMIT_GAP_MIN = 14,
	MATH_UPPER_LIMIT_BASELINE_RISE_MIN = 15,
	MATH_LOWER_LIMIT_GAP_MIN = 16,
	MATH_LOWER_LIMIT_BASELINE_DROP_MIN = 17,
	MATH_STACK_TOP_SHIFT_UP = 18,
	MATH_STACK_TOP_DISPLAY_SHIFT_UP = 19,
	MATH_STACK_BOTTOM_SHIFT_DOWN = 20,
	MATH_STACK_BOTTOM_DISPLAY_SHIFT_DOWN = 21,
	MATH_STACK_GAP_MIN = 22,
	MATH_STACK_DISPLAY_GAP_MIN = 23,
	MATH_STRETCH_STACK_TOP_SHIFT_UP = 24,
	MATH_STRETCH_STACK_BOTTOM_SHIFT_DOWN = 25,
	MATH_STRETCH_STACK_GAP_ABOVE_MIN = 26,
	MATH_STRETCH_STACK_GAP_BELOW_MIN = 27,
	MATH_NUMERATOR_SHIFT_UP = 28,
	MATH_NUMERATOR_DISPLAY_SHIFT_UP = 29,
	MATH_DENOMINATOR_SHIFT_DOWN = 30,
	MATH_DENOMINATOR_DISPLAY_SHIFT_DOWN = 31,
	MATH_NUMERATOR_GAP_MIN = 32,
	MATH_NUMERATOR_DISPLAY_GAP_MIN = 33,
	MATH_FRACTION_RULE_THICKNESS = 34,
	MATH_DENOMINATOR_GAP_MIN = 35,
	MATH_DENOMINATOR_DISPLAY_GAP_MIN = 36,
	MATH_OVERBAR_VERTICAL_GAP = 39,
	MATH_OVERBAR_EXTRA_ASCENDER = 41,
	MATH_UNDERBAR_VERTICAL_GAP = 42,
	MATH_UNDERBAR_EXTRA_DESCENDER = 44,
	MATH_RADICAL_GAP = 45,
	MATH_RADICAL_DISPLAY_GAP = 46,
	MATH_RADICAL_RULE_THICKNESS = 47,
	MATH_RADICAL_EXTRA_ASCENDER = 48,
	MATH_RADICAL_KERN_BEFORE_DEGREE = 49,
	MATH_RADICAL_KERN_AFTER_DEGREE = 50
};

/* One child laid out: its margin box's width, and how far it reaches above and below its baseline. */
struct math_part {
	struct layout_box *box;
	layout_unit width;
	layout_unit above;
	layout_unit below;
};

/* What a box's content came to: its width, and how far it reaches above and below the baseline. */
struct math_extent {
	layout_unit width;
	layout_unit above;
	layout_unit below;
};

/* What a box of an element is laid out as (math.c). */
const struct dom_element *layout_math_element(const struct layout_box *box);
int layout_math_kind(const struct layout_box *box);
void layout_math_measure_font(const struct layout_tree *tree, const struct css_style *style, struct math_measure *measure);
layout_unit layout_math_length(const struct layout_box *box, const struct math_measure *measure, const char *name, layout_unit fallback);

/* Laying out and placing a child, and lengths held in range (math.c). */
int layout_math_take(struct layout_tree *tree, struct layout_box *child, const struct math_measure *measure, struct math_part *part);
void layout_math_part_of(struct layout_box *child, const struct math_measure *measure, struct math_part *part);
int layout_math_retake(struct layout_tree *tree, struct layout_box *child, struct layout_box *core, const struct math_measure *measure,
    struct math_part *part);
void layout_math_place(const struct math_part *part, layout_unit x, layout_unit baseline);
layout_unit layout_math_held(int64_t length);
layout_unit layout_math_larger(layout_unit first, layout_unit second);

/* Scripts and limits (math-scripts.c). */
int layout_math_splits(const struct layout_box *box);
void layout_math_shifts(const struct layout_box *box, const struct math_measure *measure, const struct math_part *base,
    const struct math_part *under, const struct math_part *over, layout_unit *down, layout_unit *up);
int layout_math_limits(struct layout_tree *tree, struct layout_box *box, int kind, const struct math_measure *measure,
    struct math_extent *extent);
int layout_math_multiscripts(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure,
    struct math_extent *extent);

/* The operators (math-operator.c). */
struct layout_box *layout_math_core(struct layout_box *box);
int layout_math_operator(const struct layout_tree *tree, struct layout_box *box, int leading, struct math_operator *found);
int layout_math_true(const struct layout_box *box, const char *name);

#endif

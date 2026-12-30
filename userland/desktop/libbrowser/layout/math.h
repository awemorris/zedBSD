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
	MATH_SPACE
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

/* What a box of an element is laid out as (math.c). */
const struct dom_element *layout_math_element(const struct layout_box *box);
int layout_math_kind(const struct layout_box *box);
void layout_math_measure_font(const struct layout_tree *tree, const struct css_style *style, struct math_measure *measure);
layout_unit layout_math_length(const struct layout_box *box, const struct math_measure *measure, const char *name, layout_unit fallback);

/* The operators (math-operator.c). */
struct layout_box *layout_math_core(struct layout_box *box);
int layout_math_operator(const struct layout_tree *tree, struct layout_box *box, int leading, struct math_operator *found);

#endif

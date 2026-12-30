/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of MathML (MathML Core, https://w3c.github.io/mathml-core/):
 * rows, fractions, subscripts and superscripts, roots and spaces.  A box of
 * display: math is laid out here when its children are boxes of their own;
 * one whose content is text is laid out as lines, and a token element (mi,
 * mn, mo, ms, mtext) of one line is then as tall as its text's ink.  Every
 * child is measured at its content's width (a formula never folds) and
 * placed by its baseline, an operator of a row with room around it
 * (math-operator.c).
 *
 * The lengths are the constants of the MATH table of the element's own font
 * (math_constant names them), a root's sign being 0.68em wide.  A font
 * without one gets these, with x the x-height and r the underline
 * thickness: the axis, which fraction bars are on, x / 2 above the baseline;
 * a fraction bar r of room (3r in display style), without a bar the
 * numerator and the denominator 3r apart (7r); a superscript raised by at
 * least x and a subscript lowered to keep them clear of the base, the two
 * 0.2em apart and 0.2em after them; 1.25r of room under a root's rule
 * (r + x/4 in display style), its index at 60% of the content's height.
 * A cell of a matrix (mtd) is a row, put in a wider cell where its
 * text-align says.
 */

#include "layout/math.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The room a child is measured in: so wide that no formula folds in it. */
#define MATH_ROOM		LAYOUT_MEASURE_ROOM

/* The longest length an attribute is read as, in characters. */
#define MATH_LENGTH_TEXT	32

/*
 * One MathML element and how it is laid out: children is the count of boxes
 * the layout takes (-1: any), and with another count the element is a row.
 * An element of no entry is a row.
 */
struct math_name {
	const char *name;
	int kind;
	int children;
};

/* The constants of a MATH table (MathConstants) the layout places by, at their places in a math_measure. */
enum math_constant {
	MATH_AXIS_HEIGHT = 1,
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
	MATH_STACK_TOP_SHIFT_UP = 18,
	MATH_STACK_TOP_DISPLAY_SHIFT_UP = 19,
	MATH_STACK_BOTTOM_SHIFT_DOWN = 20,
	MATH_STACK_BOTTOM_DISPLAY_SHIFT_DOWN = 21,
	MATH_STACK_GAP_MIN = 22,
	MATH_STACK_DISPLAY_GAP_MIN = 23,
	MATH_NUMERATOR_SHIFT_UP = 28,
	MATH_NUMERATOR_DISPLAY_SHIFT_UP = 29,
	MATH_DENOMINATOR_SHIFT_DOWN = 30,
	MATH_DENOMINATOR_DISPLAY_SHIFT_DOWN = 31,
	MATH_NUMERATOR_GAP_MIN = 32,
	MATH_NUMERATOR_DISPLAY_GAP_MIN = 33,
	MATH_FRACTION_RULE_THICKNESS = 34,
	MATH_DENOMINATOR_GAP_MIN = 35,
	MATH_DENOMINATOR_DISPLAY_GAP_MIN = 36,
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

/* The MathML elements whose layout is not a row's, and the token elements; the table is read and never written. */
static const struct math_name math_names[] = {
	{ "mi", MATH_TOKEN, -1 },
	{ "mn", MATH_TOKEN, -1 },
	{ "mo", MATH_TOKEN, -1 },
	{ "ms", MATH_TOKEN, -1 },
	{ "mtext", MATH_TOKEN, -1 },
	{ "mfrac", MATH_FRACTION, 2 },
	{ "msub", MATH_SUB, 2 },
	{ "msup", MATH_SUP, 2 },
	{ "msubsup", MATH_SUBSUP, 3 },
	{ "msqrt", MATH_SQRT, -1 },
	{ "mroot", MATH_ROOT, 2 },
	{ "mspace", MATH_SPACE, 0 }
};

static void math_measure_without_table(const struct layout_tree *tree, const struct text_font *font, struct math_measure *measure);
static layout_unit math_held(int64_t length);
static layout_unit math_larger(layout_unit first, layout_unit second);
static int math_take(struct layout_tree *tree, struct layout_box *child, const struct math_measure *measure, struct math_part *part);
static void math_place(const struct math_part *part, layout_unit x, layout_unit baseline);
static int math_row(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_parts(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_part *parts);
static void math_space(const struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_fraction(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_scripts(struct layout_tree *tree, struct layout_box *box, int kind, const struct math_measure *measure, struct math_extent *extent);
static int math_root(struct layout_tree *tree, struct layout_box *box, int kind, const struct math_measure *measure, struct math_extent *extent);
static layout_unit math_share(const struct layout_box *box, layout_unit spare);
static void math_settle(struct layout_box *box, const struct math_extent *extent);

/*
 * Tells whether this file places a box's content: a box of display: math of
 * a MathML element other than a token element, or a cell of a matrix, whose
 * children are boxes of their own (or that has none).
 */
int
layout_math_wanted(
	const struct layout_box *box)
{
	int kind;
	int columns;

	/* A box whose content is lines of text is laid out as lines. */
	if (box->children_inline && box->first_child != NULL)
		return 0;

	/* A token element is laid out as its lines, even when it has none. */
	kind = layout_math_kind(box);
	if (kind == MATH_NONE || kind == MATH_TOKEN)
		return 0;

	/* A box with columns is cut into them as any block is. */
	columns = layout_multicol_wanted(box);
	if (columns)
		return 0;

	/* Succeeded: the box is a formula's. */
	return 1;
}

/*
 * Places the content of a box of a formula: the children's places in the
 * content box, the fraction's bar or the root's line and sign, the baseline,
 * the content's width and the content box's height.
 */
int
layout_math(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct math_measure measure;
	struct math_extent extent;
	layout_unit origin_x;
	layout_unit origin_y;
	int kind;
	int error;

	/* The font's lengths, and no bar or sign left by an earlier layout. */
	kind = layout_math_kind(box);
	layout_math_measure_font(tree, box->style, &measure);
	memset(&extent, 0, sizeof(extent));
	memset(box->math_line, 0, sizeof(box->math_line));
	box->math_surd = 0;

	/* The children's layouts move the origin of the content, which is given back afterwards. */
	origin_x = tree->origin_x;
	origin_y = tree->origin_y;

	/* Places the content with its baseline at zero and its left edge at zero. */
	error = 0;
	switch (kind) {
	case MATH_SPACE:
		math_space(box, &measure, &extent);
		break;
	case MATH_FRACTION:
		error = math_fraction(tree, box, &measure, &extent);
		break;
	case MATH_SUB:
	case MATH_SUP:
	case MATH_SUBSUP:
		error = math_scripts(tree, box, kind, &measure, &extent);
		break;
	case MATH_SQRT:
	case MATH_ROOT:
		error = math_root(tree, box, kind, &measure, &extent);
		break;
	default:
		error = math_row(tree, box, &measure, &extent);
		break;
	}
	tree->origin_x = origin_x;
	tree->origin_y = origin_y;
	if (error != 0)
		return error;

	/* Moves the content down to the content box's top and into the middle of a wider box. */
	math_settle(box, &extent);

	/* Succeeded: the formula is placed. */
	return 0;
}

/*
 * Makes a token element of one line of text as tall as the ink of the text,
 * its baseline kept (a text with no ink is of no height).  Other boxes are
 * left as they are.
 */
int
layout_math_token(
	struct layout_tree *tree,
	struct layout_box *box)
{
	const struct layout_box *child;
	const struct layout_fragment *fragment;
	struct layout_line *line;
	struct text_glyph glyph;
	uint32_t code_point;
	size_t index;
	size_t at;
	size_t units;
	layout_unit above;
	layout_unit below;
	layout_unit glyph_above;
	layout_unit glyph_below;
	int kind;
	int inked;
	int error;

	/* Only a token element of one line. */
	kind = layout_math_kind(box);
	if (kind != MATH_TOKEN || box->line_count != 1U)
		return 0;

	/* Elements inside it (a <br>, say) keep it a block of lines. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->kind != LAYOUT_TEXT)
			return 0;
	}

	/* The highest and the lowest ink of the line's glyphs, from the baseline. */
	line = &box->lines[0];
	above = 0;
	below = 0;
	inked = 0;
	for (index = 0; index < line->fragment_count; index++) {
		fragment = &line->fragments[index];
		if (fragment->text == NULL)
			continue;

		/* Each character of the fragment, a surrogate pair as one. */
		for (at = 0; at < fragment->length; at += units) {
			units = wb_utf16_decode(fragment->text + at, fragment->length - at, &code_point);
			if (units == 0U)
				break;

			/* The glyph's measures (its bitmap is not needed). */
			error = text_glyph(tree->text, &fragment->font, code_point, 0, &glyph);
			if (error != 0 || glyph.height == 0)
				continue;

			/* The top is above the baseline; the bottom may be above it too (a minus sign's is). */
			glyph_above = math_held((int64_t)glyph.top * LAYOUT_UNIT);
			glyph_below = math_held((int64_t)(glyph.height - glyph.top) * LAYOUT_UNIT);
			if (!inked || glyph_above > above)
				above = glyph_above;
			if (!inked || glyph_below > below)
				below = glyph_below;
			inked = 1;
		}
	}

	/* The line moves so its baseline is below the ink's top, and the box is the ink's height. */
	line->y = math_held((int64_t)above - line->baseline);
	box->height = math_held((int64_t)above + below);

	/* Succeeded: the box fits its ink. */
	return 0;
}

/* Gives the element of a box that may be a formula's (a block of a MathML element, display: math or a cell), else NULL. */
const struct dom_element *
layout_math_element(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* The cheap tests first: every box of every page is asked.  A table cell may be a matrix's. */
	if (!box->style->math && box->style->display != CSS_DISPLAY_TABLE_CELL)
		return NULL;
	if (box->node == NULL || !box->node_element || box->kind != LAYOUT_BLOCK || box->pseudo != 0)
		return NULL;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_MATHML || element->local_name == NULL)
		return NULL;

	/* A MathML element. */
	return element;
}

/* Tells what a box is laid out as: MATH_NONE unless it is a block box of display: math of a MathML element, or an mtd's cell. */
int
layout_math_kind(
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct layout_box *child;
	size_t index;
	int count;
	int same;

	/* Only a box of a MathML element. */
	element = layout_math_element(box);
	if (element == NULL)
		return MATH_NONE;

	/* The only cell that is a formula's is mtd, a row. */
	if (!box->style->math) {
		same = vm_string_equal_ascii(element->local_name, "mtd");
		if (!same)
			return MATH_NONE;
		return MATH_ROW;
	}

	/* The element's entry, if it has one. */
	for (index = 0; index < sizeof(math_names) / sizeof(math_names[0]); index++) {
		same = vm_string_equal_ascii(element->local_name, math_names[index].name);
		if (same)
			break;
	}
	if (index == sizeof(math_names) / sizeof(math_names[0]))
		return MATH_ROW;
	if (math_names[index].children < 0)
		return math_names[index].kind;

	/* The children that are placed, which a fraction, a script or a root needs a given count of. */
	count = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			count++;
	}
	if (count != math_names[index].children)
		return MATH_ROW;

	/* Succeeded: the element's own layout. */
	return math_names[index].kind;
}

/* Takes the lengths of the font a style draws with: its MATH table's constants, or stand-ins made of its other measures. */
void
layout_math_measure_font(
	const struct layout_tree *tree,
	const struct css_style *style,
	struct math_measure *measure)
{
	struct text_font font;
	struct text_math math;
	float pixels;
	int index;
	int error;

	layout_font_of(tree, style, &font);
	measure->em = math_held(layout_from_px(style->font_size));

	/* The x-height the font tells, or half the size. */
	measure->x_height = measure->em / 2;
	error = text_font_x_height(tree->text, &font, &pixels);
	if (error == 0)
		measure->x_height = math_held(layout_from_px(pixels));

	/* A font without a MATH table gets stand-ins. */
	error = text_font_math(tree->text, &font, &math);
	if (error != 0) {
		math_measure_without_table(tree, &font, measure);
		return;
	}

	/* The table's values in the units of the layout, and the raise of a root's index. */
	for (index = 0; index < TEXT_MATH_VALUES; index++)
		measure->constant[index] = math_held(layout_from_px(math.value[index]));
	measure->raise = math.raise;
}

/*
 * Reads an attribute of a box's element as a length: a number with px, em,
 * ex, pt, pc, in, cm, mm or % (of the fallback), or a bare 0.  With no such
 * attribute, or one that is not a length, the fallback is given.
 */
layout_unit
layout_math_length(
	const struct layout_box *box,
	const struct math_measure *measure,
	const char *name,
	layout_unit fallback)
{
	static const struct {
		const char *unit;
		float pixels;
	} absolute[] = {
		{ "px", 1.0f },
		{ "pt", 96.0f / 72.0f },
		{ "pc", 16.0f },
		{ "in", 96.0f },
		{ "cm", 96.0f / 2.54f },
		{ "mm", 96.0f / 25.4f }
	};
	const struct vm_string *value;
	char text[MATH_LENGTH_TEXT];
	const char *at;
	const char *digits;
	char *end;
	double number;
	size_t length;
	size_t index;
	uint16_t unit;
	int same;

	/* The attribute's characters, which are ASCII in a length. */
	value = dom_attribute_ascii((const struct dom_element *)box->node, name);
	if (value == NULL || value->length >= sizeof(text))
		return fallback;
	length = value->length;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(value, index);
		if (unit == 0 || unit > 127U)
			return fallback;
		text[index] = (char)unit;
	}
	text[length] = '\0';

	/* The white space around it goes. */
	at = text;
	while (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r' || *at == '\f')
		at++;
	while (length > (size_t)(at - text) && strchr(" \t\n\r\f", text[length - 1U]) != NULL) {
		length--;
		text[length] = '\0';
	}

	/* A decimal number: no hexadecimal, infinity or NaN, which strtod would take. */
	digits = at;
	if (*digits == '+' || *digits == '-')
		digits++;
	if (*digits == '.')
		digits++;
	if (*digits < '0' || *digits > '9')
		return fallback;
	if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
		return fallback;
	number = strtod(at, &end);
	if (!isfinite(number))
		return fallback;

	/* A bare zero needs no unit; any other bare number is no length. */
	if (*end == '\0') {
		if (number == 0.0)
			return 0;
		return fallback;
	}

	/* The units of the element's own font, and the share of the fallback. */
	if (strcmp(end, "em") == 0)
		return math_held(layout_from_px((float)number * layout_to_px(measure->em)));
	if (strcmp(end, "ex") == 0)
		return math_held(layout_from_px((float)number * layout_to_px(measure->x_height)));
	if (strcmp(end, "%") == 0)
		return math_held(layout_from_px((float)number / 100.0f * layout_to_px(fallback)));

	/* The absolute units, in the element's zoom. */
	for (index = 0; index < sizeof(absolute) / sizeof(absolute[0]); index++) {
		same = strcmp(end, absolute[index].unit);
		if (same == 0)
			return math_held(layout_from_px((float)number * absolute[index].pixels * box->style->zoom_eff));
	}

	/* Any other unit is no length. */
	return fallback;
}

/* Gives the constants of a font without a MATH table, made of its x-height, underline thickness and size. */
static void
math_measure_without_table(
	const struct layout_tree *tree,
	const struct text_font *font,
	struct math_measure *measure)
{
	layout_unit *constant;
	layout_unit em;
	layout_unit x;
	layout_unit rule;
	float pixels;
	int error;

	/* The rule: the underline's thickness, or a twentieth of the size. */
	em = measure->em;
	x = measure->x_height;
	rule = em / 20;
	error = text_font_underline(tree->text, font, &pixels);
	if (error == 0)
		rule = math_held(layout_from_px(pixels));

	/* Those not named below are zero: a numerator, a denominator and the parts without a bar have no least shift. */
	constant = measure->constant;
	memset(constant, 0, sizeof(measure->constant));
	measure->raise = 0.6f;
	constant[MATH_AXIS_HEIGHT] = x / 2;

	/* The scripts. */
	constant[MATH_SUBSCRIPT_TOP_MAX] = math_held((int64_t)x * 4 / 5);
	constant[MATH_SUBSCRIPT_BASELINE_DROP_MIN] = x / 2;
	constant[MATH_SUPERSCRIPT_SHIFT_UP] = x;
	constant[MATH_SUPERSCRIPT_SHIFT_UP_CRAMPED] = x;
	constant[MATH_SUPERSCRIPT_BOTTOM_MIN] = x / 4;
	constant[MATH_SUPERSCRIPT_BASELINE_DROP_MAX] = x / 2;
	constant[MATH_SUB_SUPERSCRIPT_GAP_MIN] = em / 5;
	constant[MATH_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT] = math_held((int64_t)x * 4 / 5);
	constant[MATH_SPACE_AFTER_SCRIPT] = em / 5;

	/* The fractions, with and without a bar. */
	constant[MATH_STACK_GAP_MIN] = math_held((int64_t)rule * 3);
	constant[MATH_STACK_DISPLAY_GAP_MIN] = math_held((int64_t)rule * 7);
	constant[MATH_NUMERATOR_GAP_MIN] = rule;
	constant[MATH_NUMERATOR_DISPLAY_GAP_MIN] = math_held((int64_t)rule * 3);
	constant[MATH_FRACTION_RULE_THICKNESS] = rule;
	constant[MATH_DENOMINATOR_GAP_MIN] = rule;
	constant[MATH_DENOMINATOR_DISPLAY_GAP_MIN] = math_held((int64_t)rule * 3);

	/* The roots: the index 5/18em in, the sign 10/18em before its end. */
	constant[MATH_RADICAL_GAP] = math_held((int64_t)rule * 5 / 4);
	constant[MATH_RADICAL_DISPLAY_GAP] = math_held((int64_t)rule + x / 4);
	constant[MATH_RADICAL_RULE_THICKNESS] = rule;
	constant[MATH_RADICAL_EXTRA_ASCENDER] = rule;
	constant[MATH_RADICAL_KERN_BEFORE_DEGREE] = math_held((int64_t)em * 5 / 18);
	constant[MATH_RADICAL_KERN_AFTER_DEGREE] = math_held(-((int64_t)em * 5 / 9));
}

/* Holds a length the layout computed within the range that sums of two of them still fit in. */
static layout_unit
math_held(
	int64_t length)
{
	/* Past the longest, either way, is the longest. */
	if (length > LAYOUT_PEN_MAX)
		return LAYOUT_PEN_MAX;
	if (length < -(int64_t)LAYOUT_PEN_MAX)
		return -LAYOUT_PEN_MAX;

	/* The length as computed. */
	return (layout_unit)length;
}

/* Gives the larger of two lengths. */
static layout_unit
math_larger(
	layout_unit first,
	layout_unit second)
{
	return first > second ? first : second;
}

/*
 * Lays out a child at its content's width, and finds its margin box's width
 * and how far it reaches above and below its baseline: its first baseline, or
 * for one without a baseline the bottom of its margin box.  A table (a
 * matrix) has its middle on the axis of the row it is in.
 */
static int
math_take(
	struct layout_tree *tree,
	struct layout_box *child,
	const struct math_measure *measure,
	struct math_part *part)
{
	layout_unit first;
	layout_unit last;
	layout_unit top;
	layout_unit height;
	unsigned found;
	int error;

	/* The child at its content's width. */
	error = layout_shrink_to_fit(tree, child, MATH_ROOM);
	if (error != 0)
		return error;

	/* Its margin box. */
	part->box = child;
	part->width = math_held((int64_t)child->margin[CSS_LEFT] + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width +
	    child->padding[CSS_RIGHT] + child->border[CSS_RIGHT] + child->margin[CSS_RIGHT]);
	top = math_held((int64_t)child->margin[CSS_TOP] + child->border[CSS_TOP] + child->padding[CSS_TOP]);
	height = math_held((int64_t)top + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM] + child->margin[CSS_BOTTOM]);

	/* Where its baseline is below its top. */
	found = layout_inner_baselines(child, &first, &last);
	if (child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE) {
		part->above = math_held((int64_t)height / 2 + measure->constant[MATH_AXIS_HEIGHT]);
	} else if ((found & 1U) != 0U) {
		part->above = math_held((int64_t)top + first);
	} else {
		part->above = height;
	}
	part->below = math_held((int64_t)height - part->above);

	/* Succeeded: the child is measured. */
	return 0;
}

/* Puts a child's margin box at x, its baseline at a height of the content (down positive). */
static void
math_place(
	const struct math_part *part,
	layout_unit x,
	layout_unit baseline)
{
	/* A box's place is its border box's, in the content box of its parent. */
	part->box->x = math_held((int64_t)x + part->box->margin[CSS_LEFT]);
	part->box->y = math_held((int64_t)baseline - part->above + part->box->margin[CSS_TOP]);
}

/*
 * Places a box's children side by side on one baseline, an operator with its
 * room before and after it.  A child out of the flow takes no room, and its
 * static position is where it stood.
 */
static int
math_row(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	const struct dom_element *element;
	struct math_operator operator;
	struct layout_box *child;
	struct layout_box *core;
	struct math_part part;
	int leading;
	int spaced;
	int whole;
	int found;
	int error;

	/*
	 * A row that is itself an operator leaves the room to the row around
	 * it; math, mtd and msqrt are never one and always give it.
	 */
	element = (const struct dom_element *)box->node;
	whole = vm_string_equal_ascii(element->local_name, "math") || vm_string_equal_ascii(element->local_name, "mtd") ||
	    vm_string_equal_ascii(element->local_name, "msqrt");
	spaced = 1;
	if (!whole) {
		core = layout_math_core(box);
		spaced = core == NULL;
	}

	leading = 1;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->x = extent->width;
			child->y = 0;
			continue;
		}

		/* The child, and the room around it when it is an operator. */
		error = math_take(tree, child, measure, &part);
		if (error != 0)
			return error;
		found = 0;
		if (spaced)
			found = layout_math_operator(tree, child, leading, &operator);
		leading = 0;
		if (found)
			extent->width = math_held((int64_t)extent->width + operator.before);
		math_place(&part, extent->width, 0);
		extent->width = math_held((int64_t)extent->width + part.width);
		if (found)
			extent->width = math_held((int64_t)extent->width + operator.after);
		extent->above = math_larger(extent->above, part.above);
		extent->below = math_larger(extent->below, part.below);
	}

	/* Succeeded: the row is placed. */
	return 0;
}

/*
 * Measures the two or three children of a fraction, a script or a root
 * (layout_math_kind has counted them); a child out of the flow has its static
 * position at the content's start.
 */
static int
math_parts(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure,
	struct math_part *parts)
{
	struct layout_box *child;
	size_t count;
	int error;

	count = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->x = 0;
			child->y = 0;
			continue;
		}

		error = math_take(tree, child, measure, &parts[count]);
		if (error != 0)
			return error;
		count++;
	}

	/* Succeeded: the children are measured. */
	return 0;
}

/* Gives a space its attributes' width, height above the baseline and depth below it. */
static void
math_space(
	const struct layout_box *box,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	layout_unit width;
	layout_unit height;
	layout_unit depth;

	/* Each is zero when it is absent, unreadable or negative. */
	width = layout_math_length(box, measure, "width", 0);
	height = layout_math_length(box, measure, "height", 0);
	depth = layout_math_length(box, measure, "depth", 0);
	extent->width = math_larger(0, width);
	extent->above = math_larger(0, height);
	extent->below = math_larger(0, depth);
}

/*
 * Places a fraction: the numerator over the denominator, both in the middle,
 * and between them the bar on the axis (none when linethickness is zero).
 */
static int
math_fraction(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct math_part parts[2];
	const layout_unit *constant;
	layout_unit thickness;
	layout_unit axis;
	layout_unit gap;
	layout_unit short_of;
	layout_unit up;
	layout_unit down;
	layout_unit line_top;
	int display;
	int error;

	error = math_parts(tree, box, measure, parts);
	if (error != 0)
		return error;
	constant = measure->constant;
	axis = constant[MATH_AXIS_HEIGHT];
	thickness = math_larger(0, layout_math_length(box, measure, "linethickness", constant[MATH_FRACTION_RULE_THICKNESS]));
	display = box->style->math_style == CSS_MATH_STYLE_NORMAL;
	extent->width = math_larger(parts[0].width, parts[1].width);

	/* The numerator's baseline is up from the fraction's, the denominator's down from it. */
	up = 0;
	down = 0;
	line_top = 0;
	if (thickness > 0) {
		/* A bar on the axis, with room above and below it, the two at least their shifts from the baseline. */
		gap = constant[display ? MATH_NUMERATOR_DISPLAY_GAP_MIN : MATH_NUMERATOR_GAP_MIN];
		up = math_held((int64_t)axis + thickness / 2 + gap + parts[0].below);
		up = math_larger(up, constant[display ? MATH_NUMERATOR_DISPLAY_SHIFT_UP : MATH_NUMERATOR_SHIFT_UP]);
		gap = constant[display ? MATH_DENOMINATOR_DISPLAY_GAP_MIN : MATH_DENOMINATOR_GAP_MIN];
		down = math_held((int64_t)parts[1].above + gap + thickness / 2 - axis);
		down = math_larger(down, constant[display ? MATH_DENOMINATOR_DISPLAY_SHIFT_DOWN : MATH_DENOMINATOR_SHIFT_DOWN]);
		line_top = math_held(-(int64_t)axis - thickness / 2);
		box->math_line[0] = 0;
		box->math_line[1] = line_top;
		box->math_line[2] = extent->width;
		box->math_line[3] = thickness;
	} else {
		/* No bar: the two move by their shifts, then apart evenly until they are far enough from each other. */
		up = constant[display ? MATH_STACK_TOP_DISPLAY_SHIFT_UP : MATH_STACK_TOP_SHIFT_UP];
		down = constant[display ? MATH_STACK_BOTTOM_DISPLAY_SHIFT_DOWN : MATH_STACK_BOTTOM_SHIFT_DOWN];
		gap = constant[display ? MATH_STACK_DISPLAY_GAP_MIN : MATH_STACK_GAP_MIN];
		short_of = math_held((int64_t)gap - ((int64_t)up - parts[0].below) - ((int64_t)down - parts[1].above));
		if (short_of > 0) {
			up = math_held((int64_t)up + short_of / 2);
			down = math_held((int64_t)down + short_of - short_of / 2);
		}
	}
	math_place(&parts[0], (extent->width - parts[0].width) / 2, -up);
	math_place(&parts[1], (extent->width - parts[1].width) / 2, down);

	/* The extent of the two and of the bar. */
	extent->above = math_larger(math_held((int64_t)up + parts[0].above), -line_top);
	extent->below = math_larger(math_held((int64_t)down + parts[1].below), 0);

	/* Succeeded: the fraction is placed. */
	return 0;
}

/*
 * Places a base with a subscript, a superscript or both: the scripts after
 * the base, raised and lowered to keep clear of it and of each other, and
 * 0.2em of room after them.  The box holds the base, the superscript's top
 * and the subscript's bottom.
 */
static int
math_scripts(
	struct layout_tree *tree,
	struct layout_box *box,
	int kind,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct math_part parts[3];
	const layout_unit *constant;
	const struct math_part *under;
	const struct math_part *over;
	layout_unit shift;
	layout_unit up;
	layout_unit down;
	layout_unit short_of;
	layout_unit raise;
	layout_unit wide;
	int error;

	error = math_parts(tree, box, measure, parts);
	if (error != 0)
		return error;
	constant = measure->constant;

	/* msubsup's children are the base, the subscript and the superscript. */
	under = NULL;
	over = NULL;
	if (kind == MATH_SUB) {
		under = &parts[1];
	} else if (kind == MATH_SUP) {
		over = &parts[1];
	} else {
		under = &parts[1];
		over = &parts[2];
	}

	/* A subscript goes down by its shift at least, clear of the base's bottom and keeping its top low. */
	down = 0;
	if (under != NULL) {
		down = math_larger(math_held((int64_t)parts[0].below + constant[MATH_SUBSCRIPT_BASELINE_DROP_MIN]),
		    math_held((int64_t)under->above - constant[MATH_SUBSCRIPT_TOP_MAX]));
		down = math_larger(down, constant[MATH_SUBSCRIPT_SHIFT_DOWN]);
	}

	/* A superscript goes up by its shift at least (a smaller one when cramped), clear of the base's top and keeping its bottom high. */
	up = 0;
	if (over != NULL) {
		shift = constant[MATH_SUPERSCRIPT_SHIFT_UP];
		if (box->style->math_shift == CSS_MATH_STYLE_COMPACT)
			shift = constant[MATH_SUPERSCRIPT_SHIFT_UP_CRAMPED];
		up = math_larger(shift, math_held((int64_t)parts[0].above - constant[MATH_SUPERSCRIPT_BASELINE_DROP_MAX]));
		up = math_larger(up, math_held((int64_t)over->below + constant[MATH_SUPERSCRIPT_BOTTOM_MIN]));
	}

	/* The two are kept apart: the superscript rises first, as far as its bottom comes to its limit, then the subscript sinks. */
	if (under != NULL && over != NULL) {
		short_of = math_held((int64_t)constant[MATH_SUB_SUPERSCRIPT_GAP_MIN] - ((int64_t)up - over->below) + ((int64_t)under->above - down));
		if (short_of > 0) {
			raise = math_held((int64_t)constant[MATH_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT] - ((int64_t)up - over->below));
			raise = math_larger(raise, 0);
			if (raise > short_of)
				raise = short_of;
			up = math_held((int64_t)up + raise);
			down = math_held((int64_t)down + short_of - raise);
		}
	}

	/* The base, then the scripts beside it. */
	math_place(&parts[0], 0, 0);
	extent->above = parts[0].above;
	extent->below = parts[0].below;
	wide = 0;
	if (under != NULL) {
		math_place(under, parts[0].width, down);
		extent->below = math_larger(extent->below, math_held((int64_t)down + under->below));
		wide = under->width;
	}
	if (over != NULL) {
		math_place(over, parts[0].width, -up);
		extent->above = math_larger(extent->above, math_held((int64_t)up + over->above));
		wide = math_larger(wide, over->width);
	}
	extent->width = math_held((int64_t)parts[0].width + wide + constant[MATH_SPACE_AFTER_SCRIPT]);

	/* Succeeded: the scripts are placed. */
	return 0;
}

/*
 * Places a root: the content (msqrt's children as a row, mroot's first child)
 * under a line, the sign in front of it, and mroot's index on the sign.
 */
static int
math_root(
	struct layout_tree *tree,
	struct layout_box *box,
	int kind,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct math_part parts[2];
	const layout_unit *constant;
	struct layout_box *child;
	layout_unit rule;
	layout_unit gap;
	layout_unit surd;
	layout_unit start;
	layout_unit index_start;
	layout_unit index_up;
	layout_unit room;
	int display;
	int error;

	/* The content, placed from the start of the content box. */
	memset(parts, 0, sizeof(parts));
	if (kind == MATH_ROOT) {
		error = math_parts(tree, box, measure, parts);
		if (error != 0)
			return error;
		math_place(&parts[0], 0, 0);
		extent->width = parts[0].width;
		extent->above = parts[0].above;
		extent->below = parts[0].below;
	} else {
		error = math_row(tree, box, measure, extent);
		if (error != 0)
			return error;
	}

	/* The room under the line, the line, and the sign's width. */
	constant = measure->constant;
	display = box->style->math_style == CSS_MATH_STYLE_NORMAL;
	gap = constant[display ? MATH_RADICAL_DISPLAY_GAP : MATH_RADICAL_GAP];
	rule = constant[MATH_RADICAL_RULE_THICKNESS];
	surd = math_held((int64_t)measure->em * 17 / 25);

	/*
	 * The index starts after the kern before it, the sign the kern after it
	 * (a negative one) past the index's end (never left of the box's start),
	 * and the index's bottom is at its share of the content's height, room
	 * and line above the content's bottom.
	 */
	start = 0;
	index_up = 0;
	if (kind == MATH_ROOT) {
		index_start = math_larger(0, constant[MATH_RADICAL_KERN_BEFORE_DEGREE]);
		room = math_held((int64_t)extent->above + extent->below + gap + rule);
		index_up = math_held((int64_t)((double)room * measure->raise) - extent->below + parts[1].below);
		start = math_larger(0, math_held((int64_t)constant[MATH_RADICAL_KERN_BEFORE_DEGREE] + parts[1].width +
		    constant[MATH_RADICAL_KERN_AFTER_DEGREE]));
		math_place(&parts[1], index_start, -index_up);
	}

	/* The content goes after the sign. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || (kind == MATH_ROOT && child != parts[0].box))
			continue;
		child->x = math_held((int64_t)child->x + start + surd);
	}

	/* The line over the content, the sign's place, and the extent with them. */
	box->math_surd = surd;
	box->math_line[0] = math_held((int64_t)start + surd);
	box->math_line[1] = math_held(-(int64_t)extent->above - gap - rule);
	box->math_line[2] = extent->width;
	box->math_line[3] = rule;
	extent->width = math_held((int64_t)extent->width + start + surd);
	extent->above = math_held((int64_t)extent->above + gap + rule + constant[MATH_RADICAL_EXTRA_ASCENDER]);
	if (kind == MATH_ROOT)
		extent->above = math_larger(extent->above, math_held((int64_t)index_up + parts[1].above));

	/* Succeeded: the root is placed. */
	return 0;
}

/*
 * Turns places from the baseline and the content's start into places in the
 * content box, with the content in the middle of a wider box (a block
 * <math>'s), or in a wider cell where its text-align says.
 */
static void
math_settle(
	struct layout_box *box,
	const struct math_extent *extent)
{
	struct layout_box *child;
	layout_unit spare;

	/* The content's width is what a measurement of the box takes. */
	box->grid_content = extent->width;
	spare = 0;
	if (box->width > extent->width)
		spare = math_share(box, box->width - extent->width);

	/* The children and the line. */
	for (child = box->first_child; child != NULL; child = child->next) {
		child->x = math_held((int64_t)child->x + spare);
		child->y = math_held((int64_t)child->y + extent->above);
	}
	box->math_line[0] = math_held((int64_t)box->math_line[0] + spare);
	box->math_line[1] = math_held((int64_t)box->math_line[1] + extent->above);

	/* The baseline and the content box's height. */
	box->math_baseline = extent->above;
	box->height = math_held((int64_t)extent->above + extent->below);
}

/* Tells how much of a box's spare width is left of its content: half, but in a cell what its text-align puts there. */
static layout_unit
math_share(
	const struct layout_box *box,
	layout_unit spare)
{
	/* A formula's own box has its content in the middle. */
	if (box->style->math)
		return spare / 2;

	/* A cell's content is at its left, unless the text is aligned to the right or the middle. */
	switch (box->style->text_align) {
	case CSS_TEXT_ALIGN_RIGHT:
	case CSS_TEXT_ALIGN_END:
		return spare;
	case CSS_TEXT_ALIGN_CENTER:
	case CSS_TEXT_ALIGN_INTERNAL_CENTER:
		return spare / 2;
	default:
		return 0;
	}
}

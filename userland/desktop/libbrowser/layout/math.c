/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The layout of MathML (MathML Core, https://w3c.github.io/mathml-core/):
 * rows, fractions, subscripts and superscripts, limits (math-scripts.c),
 * roots, spaces and mpadded, each read from the right by turning it round
 * once placed.  A box of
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

/* The character of a root's sign. */
#define MATH_RADICAL_SIGN	0x221aU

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
	{ "munder", MATH_UNDER, 2 },
	{ "mover", MATH_OVER, 2 },
	{ "munderover", MATH_UNDEROVER, 3 },
	{ "mmultiscripts", MATH_SCRIPTS, -1 },
	{ "msqrt", MATH_SQRT, -1 },
	{ "mroot", MATH_ROOT, 2 },
	{ "mspace", MATH_SPACE, 0 },
	{ "mpadded", MATH_PADDED, -1 }
};

static void math_measure_without_table(const struct layout_tree *tree, const struct text_font *font, struct math_measure *measure);
static int math_fits(const struct layout_tree *tree, const struct layout_box *box);
static int math_moved(struct layout_tree *tree, struct layout_box *box, int kind);
static int math_pairs_whole(const struct layout_box *box);
static int math_length_read(const struct layout_box *box, const struct math_measure *measure, const char *name, layout_unit base,
    layout_unit *result);
static int math_stretches(const struct math_operator *operator);
static struct layout_math_glyph *math_sign(struct layout_tree *tree, const struct math_measure *measure, uint32_t code_point,
    int across, layout_unit target, layout_unit *height);
static int math_across_sign(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, uint32_t code_point,
    layout_unit *above, layout_unit *below);
static void math_operator_sign(struct layout_tree *tree, struct layout_box *box, layout_unit *above, layout_unit *below);
static int math_row_stretch(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure);
static int math_row(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_parts(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_part *parts);
static void math_space(const struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static void math_padded(struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_padded_length(const struct layout_box *box, const struct math_measure *measure, const char *name, layout_unit *result);
static int math_fraction(struct layout_tree *tree, struct layout_box *box, const struct math_measure *measure, struct math_extent *extent);
static int math_scripts(struct layout_tree *tree, struct layout_box *box, int kind, const struct math_measure *measure, struct math_extent *extent);
static int math_root(struct layout_tree *tree, struct layout_box *box, int kind, const struct math_measure *measure, struct math_extent *extent);
static layout_unit math_share(const struct layout_box *box, int kind, layout_unit spare);
static int math_starts(const struct layout_box *box, int kind);
static void math_mirror(struct layout_box *box, const struct math_extent *extent);
static void math_settle(struct layout_box *box, int kind, const struct math_extent *extent);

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
	if (box->style->math_style == CSS_MATH_STYLE_COMPACT && (kind == MATH_UNDER || kind == MATH_OVER || kind == MATH_UNDEROVER))
		kind = math_moved(tree, box, kind);
	layout_math_measure_font(tree, box->style, &measure);
	memset(&extent, 0, sizeof(extent));
	memset(box->math_line, 0, sizeof(box->math_line));
	box->math_surd = 0;
	box->math_glyph = NULL;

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
	case MATH_UNDER:
	case MATH_OVER:
	case MATH_UNDEROVER:
		error = layout_math_limits(tree, box, kind, &measure, &extent);
		break;
	case MATH_SCRIPTS:
		error = layout_math_multiscripts(tree, box, &measure, &extent);
		break;
	case MATH_SQRT:
	case MATH_ROOT:
		error = math_root(tree, box, kind, &measure, &extent);
		break;
	case MATH_PADDED:
		error = math_row(tree, box, &measure, &extent);
		if (error == 0)
			math_padded(box, &measure, &extent);
		break;
	default:
		error = math_row(tree, box, &measure, &extent);
		break;
	}
	tree->origin_x = origin_x;
	tree->origin_y = origin_y;
	if (error != 0)
		return error;

	/* Read from the right, everything goes to the other side; a space's children are not placed. */
	if (box->style->direction == CSS_DIRECTION_RTL && kind != MATH_SPACE)
		math_mirror(box, &extent);

	/* Moves the content down to the content box's top and into its place in a wider box. */
	math_settle(box, kind, &extent);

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
	if (kind != MATH_TOKEN)
		return 0;
	box->math_glyph = NULL;
	if (box->line_count != 1U)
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
			glyph_above = layout_math_held((int64_t)glyph.top * LAYOUT_UNIT);
			glyph_below = layout_math_held((int64_t)(glyph.height - glyph.top) * LAYOUT_UNIT);
			if (!inked || glyph_above > above)
				above = glyph_above;
			if (!inked || glyph_below > below)
				below = glyph_below;
			inked = 1;
		}
	}

	/* A stretched or large operator is as tall as the glyph it is drawn with. */
	math_operator_sign(tree, box, &above, &below);

	/* The line moves so its baseline is below the ink's top, and the box is the ink's height. */
	line->y = layout_math_held((int64_t)above - line->baseline);
	box->height = layout_math_held((int64_t)above + below);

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
	int paired;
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
	if (math_names[index].kind == MATH_SCRIPTS) {
		paired = math_pairs_whole(box);
		return paired ? MATH_SCRIPTS : MATH_ROW;
	}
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

/*
 * Gives the kind a compact munder, mover or munderover is placed as: a
 * script's when its base's operator moves its limits, else its own.
 */
static int
math_moved(
	struct layout_tree *tree,
	struct layout_box *box,
	int kind)
{
	struct math_operator operator;
	struct layout_box *base;
	int found;

	base = box->first_child;
	while (base != NULL && base->out_of_flow)
		base = base->next;
	if (base == NULL)
		return kind;
	found = layout_math_operator(tree, base, 1, &operator);
	if (!found || (operator.flags & MATH_MOVABLE_LIMITS) == 0U)
		return kind;

	/* The script's kind of the same children. */
	if (kind == MATH_UNDER)
		return MATH_SUB;
	if (kind == MATH_OVER)
		return MATH_SUP;
	return MATH_SUBSUP;
}

/*
 * Tells whether an mmultiscripts has a base and whole pairs of scripts, with
 * at most one mprescripts and that where a pair would start.
 */
static int
math_pairs_whole(
	const struct layout_box *box)
{
	const struct layout_box *child;
	int splits;
	int count;
	int split;

	count = 0;
	splits = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		count++;
		split = layout_math_splits(child);
		if (!split)
			continue;
		splits++;
		if (count % 2 != 0)
			return 0;
	}
	return splits < 2 && (count - splits) % 2 == 1;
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
	measure->em = layout_math_held(layout_from_px(style->font_size));

	/* The x-height the font tells, or half the size. */
	measure->x_height = measure->em / 2;
	error = text_font_x_height(tree->text, &font, &pixels);
	if (error == 0)
		measure->x_height = layout_math_held(layout_from_px(pixels));

	/* A font without a MATH table gets stand-ins. */
	measure->font = font;
	measure->table = 0;
	measure->large = 0;
	error = text_font_math(tree->text, &font, &math);
	if (error != 0) {
		math_measure_without_table(tree, &font, measure);
		return;
	}

	/* The table's values in the units of the layout, and the raise of a root's index. */
	for (index = 0; index < TEXT_MATH_VALUES; index++)
		measure->constant[index] = layout_math_held(layout_from_px(math.value[index]));
	measure->raise = math.raise;
	measure->table = 1;
	measure->large = layout_math_held(layout_from_px(math.large));
}

/*
 * Reads an attribute of a box's element as a length (math_length_read, with
 * % of the fallback).  With no such attribute, or one that is not a length,
 * the fallback is given.
 */
layout_unit
layout_math_length(
	const struct layout_box *box,
	const struct math_measure *measure,
	const char *name,
	layout_unit fallback)
{
	layout_unit length;
	int read;

	read = math_length_read(box, measure, name, fallback, &length);
	if (!read)
		return fallback;

	/* The attribute's length. */
	return length;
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
		rule = layout_math_held(layout_from_px(pixels));

	/* Those not named below are zero: a numerator, a denominator and the parts without a bar have no least shift. */
	constant = measure->constant;
	memset(constant, 0, sizeof(measure->constant));
	measure->raise = 0.6f;
	constant[MATH_AXIS_HEIGHT] = x / 2;

	/* The limits of a bar, and the accent height. */
	constant[MATH_ACCENT_BASE_HEIGHT] = x / 2;
	constant[MATH_OVERBAR_VERTICAL_GAP] = layout_math_held((int64_t)rule * 3);
	constant[MATH_OVERBAR_EXTRA_ASCENDER] = rule;
	constant[MATH_UNDERBAR_VERTICAL_GAP] = layout_math_held((int64_t)rule * 3);
	constant[MATH_UNDERBAR_EXTRA_DESCENDER] = rule;

	/* The scripts. */
	constant[MATH_SUBSCRIPT_TOP_MAX] = layout_math_held((int64_t)x * 4 / 5);
	constant[MATH_SUBSCRIPT_BASELINE_DROP_MIN] = x / 2;
	constant[MATH_SUPERSCRIPT_SHIFT_UP] = x;
	constant[MATH_SUPERSCRIPT_SHIFT_UP_CRAMPED] = x;
	constant[MATH_SUPERSCRIPT_BOTTOM_MIN] = x / 4;
	constant[MATH_SUPERSCRIPT_BASELINE_DROP_MAX] = x / 2;
	constant[MATH_SUB_SUPERSCRIPT_GAP_MIN] = em / 5;
	constant[MATH_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT] = layout_math_held((int64_t)x * 4 / 5);
	constant[MATH_SPACE_AFTER_SCRIPT] = em / 5;

	/* The fractions, with and without a bar. */
	constant[MATH_STACK_GAP_MIN] = layout_math_held((int64_t)rule * 3);
	constant[MATH_STACK_DISPLAY_GAP_MIN] = layout_math_held((int64_t)rule * 7);
	constant[MATH_NUMERATOR_GAP_MIN] = rule;
	constant[MATH_NUMERATOR_DISPLAY_GAP_MIN] = layout_math_held((int64_t)rule * 3);
	constant[MATH_FRACTION_RULE_THICKNESS] = rule;
	constant[MATH_DENOMINATOR_GAP_MIN] = rule;
	constant[MATH_DENOMINATOR_DISPLAY_GAP_MIN] = layout_math_held((int64_t)rule * 3);

	/* The roots: the index 5/18em in, the sign 10/18em before its end. */
	constant[MATH_RADICAL_GAP] = layout_math_held((int64_t)rule * 5 / 4);
	constant[MATH_RADICAL_DISPLAY_GAP] = layout_math_held((int64_t)rule + x / 4);
	constant[MATH_RADICAL_RULE_THICKNESS] = rule;
	constant[MATH_RADICAL_EXTRA_ASCENDER] = rule;
	constant[MATH_RADICAL_KERN_BEFORE_DEGREE] = layout_math_held((int64_t)em * 5 / 18);
	constant[MATH_RADICAL_KERN_AFTER_DEGREE] = layout_math_held(-((int64_t)em * 5 / 9));
}

/*
 * Reads an attribute of a box's element as a length: a number with px, em,
 * ex, pt, pc, in, cm, mm or % (of base), or a bare 0.  Returns 1 with it in
 * result, or 0 when there is no such attribute or it is no length.
 */
static int
math_length_read(
	const struct layout_box *box,
	const struct math_measure *measure,
	const char *name,
	layout_unit base,
	layout_unit *result)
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
	float pixels;
	size_t length;
	size_t index;
	uint16_t unit;
	int known;
	int same;

	/* The attribute's characters, which are ASCII in a length. */
	value = dom_attribute_ascii((const struct dom_element *)box->node, name);
	if (value == NULL || value->length >= sizeof(text))
		return 0;
	length = value->length;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(value, index);
		if (unit == 0 || unit > 127U)
			return 0;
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
		return 0;
	if (digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
		return 0;
	number = strtod(at, &end);
	if (!isfinite(number))
		return 0;

	/* A bare zero needs no unit; any other bare number is no length. */
	if (*end == '\0') {
		if (number != 0.0)
			return 0;
		*result = 0;
		return 1;
	}

	/* The units of the element's own font, and the share of the base. */
	pixels = 0.0f;
	known = 1;
	if (strcmp(end, "em") == 0) {
		pixels = (float)number * layout_to_px(measure->em);
	} else if (strcmp(end, "ex") == 0) {
		pixels = (float)number * layout_to_px(measure->x_height);
	} else if (strcmp(end, "%") == 0) {
		pixels = (float)number / 100.0f * layout_to_px(base);
	} else {
		known = 0;
	}

	/* The absolute units, in the element's zoom. */
	for (index = 0; index < sizeof(absolute) / sizeof(absolute[0]) && !known; index++) {
		same = strcmp(end, absolute[index].unit);
		if (same != 0)
			continue;
		pixels = (float)number * absolute[index].pixels * box->style->zoom_eff;
		known = 1;
	}
	if (known) {
		*result = layout_math_held(layout_from_px(pixels));
		return 1;
	}

	/* Any other unit is no length. */
	return 0;
}

/* Holds a length the layout computed within the range that sums of two of them still fit in. */
layout_unit
layout_math_held(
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
layout_unit
layout_math_larger(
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
int
layout_math_take(
	struct layout_tree *tree,
	struct layout_box *child,
	const struct math_measure *measure,
	struct math_part *part)
{
	int fits;
	int error;

	/*
	 * The child at its content's width: one this file places takes the width its content came out at, laid out once (measured
	 * first, each level of a formula would lay out all below it once more).
	 */
	fits = math_fits(tree, child);
	if (fits) {
		child->math_fit = 1;
		error = layout_block(tree, child, MATH_ROOM);
		child->math_fit = 0;
	} else {
		error = layout_shrink_to_fit(tree, child, MATH_ROOM);
	}
	if (error != 0)
		return error;
	layout_math_part_of(child, measure, part);

	/* Succeeded: the child is laid out and measured. */
	return 0;
}

/* Tells whether a child of a formula is as wide as the content this file places in it: no width, limit, ratio or writing mode of its own says otherwise. */
static int
math_fits(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct css_style *style;
	int wanted;

	/* An auto width with no limits. */
	style = box->style;
	if (style->width.unit != CSS_UNIT_AUTO || style->max_width.unit != CSS_UNIT_NONE || style->aspect_ratio > 0.0f)
		return 0;
	if (style->min_width.unit != CSS_UNIT_AUTO && (style->min_width.unit != CSS_UNIT_PX || style->min_width.value > 0.0f))
		return 0;

	/* In the writing mode of the tree, and not contained (its size would not be its content's). */
	wanted = layout_logical_wanted(tree, box);
	if (wanted || layout_containment(box) != 0)
		return 0;

	/* A box whose children this file places. */
	wanted = layout_math_wanted(box);
	return wanted;
}

/* Lays a child out again for its operator (the core) to be drawn at its target, the widths measured of it before forgotten. */
int
layout_math_retake(
	struct layout_tree *tree,
	struct layout_box *child,
	struct layout_box *core,
	const struct math_measure *measure,
	struct math_part *part)
{
	struct layout_box *inner;
	int error;

	/* The widths from the core to the child were of the glyph as it was. */
	core->math_stretched = 1;
	for (inner = core; inner != NULL; inner = inner->parent) {
		memset(inner->max_content, 0, sizeof(inner->max_content));
		if (inner == child)
			break;
	}
	error = layout_math_take(tree, child, measure, part);
	return error;
}

/* Measures a child laid out already (layout_math_take). */
void
layout_math_part_of(
	struct layout_box *child,
	const struct math_measure *measure,
	struct math_part *part)
{
	layout_unit first;
	layout_unit last;
	layout_unit top;
	layout_unit height;
	unsigned found;

	/* Its margin box. */
	part->box = child;
	part->width = layout_math_held((int64_t)child->margin[CSS_LEFT] + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width +
	    child->padding[CSS_RIGHT] + child->border[CSS_RIGHT] + child->margin[CSS_RIGHT]);
	top = layout_math_held((int64_t)child->margin[CSS_TOP] + child->border[CSS_TOP] + child->padding[CSS_TOP]);
	height = layout_math_held((int64_t)top + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM] + child->margin[CSS_BOTTOM]);

	/* Where its baseline is below its top. */
	found = layout_inner_baselines(child, &first, &last);
	if (child->style->display == CSS_DISPLAY_TABLE || child->style->display == CSS_DISPLAY_INLINE_TABLE) {
		part->above = layout_math_held((int64_t)height / 2 + measure->constant[MATH_AXIS_HEIGHT]);
	} else if ((found & 1U) != 0U) {
		part->above = layout_math_held((int64_t)top + first);
	} else {
		part->above = height;
	}
	part->below = layout_math_held((int64_t)height - part->above);
}

/* Tells whether an operator of one character stretches upwards to its row's height. */
static int
math_stretches(
	const struct math_operator *operator)
{
	if (operator->code_point == 0)
		return 0;
	return (operator->flags & MATH_STRETCHY) != 0U && (operator->flags & MATH_HORIZONTAL) == 0U;
}

/*
 * Makes the glyph a character is drawn with to be at least target tall, or
 * across to be about target wide (0: its smallest), kept in the tree's arena,
 * and gives its height.  Across, a character the font grows only as a
 * combining mark takes that mark's.  NULL when the font has no MATH table, no
 * construction for it or no glyph.
 */
static struct layout_math_glyph *
math_sign(
	struct layout_tree *tree,
	const struct math_measure *measure,
	uint32_t code_point,
	int across,
	layout_unit target,
	layout_unit *height)
{
	/* The characters pages write over and under, and the combining marks a math font grows across. */
	static const struct {
		uint32_t character;
		uint32_t combining;
	} marks[] = {
		{ 0x005eU, 0x0302U },
		{ 0x02c6U, 0x0302U },
		{ 0x007eU, 0x0303U },
		{ 0x02dcU, 0x0303U },
		{ 0x02c7U, 0x030cU },
		{ 0x00afU, 0x0305U },
		{ 0x203eU, 0x0305U },
		{ 0x005fU, 0x0332U },
		{ 0x2017U, 0x0333U }
	};
	struct text_math_shape shape;
	struct layout_math_glyph *sign;
	struct text_glyph glyph;
	float pixels;
	size_t mark;
	int size;
	int taller;
	int index;
	int error;

	/* The smallest glyph. */
	if (!measure->table)
		return NULL;
	error = text_math_stretch(tree->text, &measure->font, code_point, across, 0.0f, &shape);
	for (mark = 0; error != 0 && across && mark < sizeof(marks) / sizeof(marks[0]); mark++) {
		if (marks[mark].character != code_point)
			continue;
		code_point = marks[mark].combining;
		error = text_math_stretch(tree->text, &measure->font, code_point, across, 0.0f, &shape);
		break;
	}
	if (error != 0)
		return NULL;

	/*
	 * A taller one when its ink is shorter than the target, less 1/32 pixel
	 * so that the rounding to layout units does not take the next size.
	 */
	taller = 0;
	if (target > 0) {
		error = text_glyph(tree->text, &measure->font, shape.part[0].glyph, 0, &glyph);
		size = 0;
		if (error == 0)
			size = across ? glyph.width : glyph.height;
		if (error != 0 || layout_math_held((int64_t)size * LAYOUT_UNIT) < target)
			taller = 1;
	}
	if (taller) {
		pixels = layout_to_px(target) - 1.0f / 32.0f;
		error = text_math_stretch(tree->text, &measure->font, code_point, across, pixels, &shape);
		if (error != 0)
			return NULL;
	}

	/* The sign, its width the widest part's advance and its height the glyph's ink or the assembly's. */
	sign = wb_arena_alloc(&tree->arena, sizeof(*sign));
	if (sign == NULL)
		return NULL;
	memset(sign, 0, sizeof(*sign));
	sign->font = measure->font;
	sign->shape = shape;
	*height = layout_math_held(layout_from_px(shape.size));
	for (index = 0; index < shape.count; index++) {
		error = text_glyph(tree->text, &measure->font, shape.part[index].glyph, 0, &glyph);
		if (error != 0)
			return NULL;
		sign->width = layout_math_larger(sign->width, layout_math_held(glyph.advance_units));
		if (shape.count == 1)
			*height = layout_math_held((int64_t)glyph.height * LAYOUT_UNIT);
	}

	/* Succeeded: the sign is made. */
	return sign;
}

/*
 * Draws a box's character across at the width of its target: the box is as
 * wide as the glyph's ink (or the assembly) and reaches as high and as low as
 * the ink of its parts, below the baseline maybe less than nothing (an accent
 * floats).  Returns 1 when the glyph is made.
 */
static int
math_across_sign(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure,
	uint32_t code_point,
	layout_unit *above,
	layout_unit *below)
{
	struct layout_math_glyph *sign;
	struct text_glyph glyph;
	layout_unit height;
	layout_unit width;
	layout_unit up;
	layout_unit down;
	int index;
	int error;

	sign = math_sign(tree, measure, code_point, 1, box->math_target[0], &height);
	if (sign == NULL)
		return 0;

	/* The ink of the parts, from the baseline. */
	up = -LAYOUT_PEN_MAX;
	down = -LAYOUT_PEN_MAX;
	width = 0;
	for (index = 0; index < sign->shape.count; index++) {
		error = text_glyph(tree->text, &measure->font, sign->shape.part[index].glyph, 0, &glyph);
		if (error != 0)
			return 0;
		up = layout_math_larger(up, layout_math_held((int64_t)glyph.top * LAYOUT_UNIT));
		down = layout_math_larger(down, layout_math_held((int64_t)(glyph.height - glyph.top) * LAYOUT_UNIT));
		width = layout_math_held((int64_t)glyph.width * LAYOUT_UNIT);
	}
	if (sign->shape.count != 1)
		width = layout_math_held(layout_from_px(sign->shape.size));

	/* Drawn from its left, on the baseline. */
	sign->across = 1;
	sign->width = width;
	sign->bottom = up;
	box->math_glyph = sign;
	box->grid_content = width;
	*above = up;
	*below = down;
	return 1;
}

/*
 * Makes an mo that a row stretches, or a large operator of display style,
 * as tall as it is to be, with a glyph drawn in place of its text: above and
 * below become the glyph's, around the axis.  Any other token is left as it
 * is.
 */
static void
math_operator_sign(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *above,
	layout_unit *below)
{
	const struct dom_element *element;
	struct math_operator operator;
	struct math_measure measure;
	struct layout_math_glyph *sign;
	struct layout_box *top;
	struct layout_box *core;
	layout_unit height;
	layout_unit size;
	layout_unit least;
	layout_unit most;
	layout_unit limit;
	layout_unit up;
	layout_unit down;
	layout_unit axis;
	int stretched;
	int named;
	int found;
	int read;

	/* Only an mo that a row stretches, or one of display style, can be. */
	if (!box->math_stretched && box->style->math_style != CSS_MATH_STYLE_NORMAL)
		return;
	element = layout_math_element(box);
	if (element == NULL)
		return;
	named = vm_string_equal_ascii(element->local_name, "mo");
	if (!named)
		return;

	/* Its form is by the box in the row that carries it. */
	top = box;
	while (top->parent != NULL) {
		core = layout_math_core(top->parent);
		if (core != box)
			break;
		top = top->parent;
	}
	found = layout_math_operator(tree, top, top->math_leading, &operator);
	if (!found || operator.core != box || operator.code_point == 0)
		return;

	/* Read from the right, a bracket is shown by its mirror image; an arrow is not. */
	if (box->style->direction == CSS_DIRECTION_RTL)
		operator.code_point = text_mirrored(operator.code_point);

	layout_math_measure_font(tree, box->style, &measure);
	axis = measure.constant[MATH_AXIS_HEIGHT];

	/* One given a width by a limit's base is made across. */
	if (box->math_stretched && (operator.flags & MATH_STRETCHY) != 0U && (operator.flags & MATH_HORIZONTAL) != 0U) {
		(void)math_across_sign(tree, box, &measure, operator.code_point, above, below);
		return;
	}
	stretched = 0;
	if (box->math_stretched)
		stretched = math_stretches(&operator);

	/* A large operator of display style is at least the font's size for it, its middle on the axis. */
	if (!stretched) {
		if ((operator.flags & MATH_LARGEOP) == 0U || box->style->math_style != CSS_MATH_STYLE_NORMAL)
			return;
		sign = math_sign(tree, &measure, operator.code_point, 0, measure.large, &height);
		if (sign == NULL)
			return;
		up = layout_math_held((int64_t)height / 2 + axis);
	} else {
		/* The smallest glyph's size, which minsize and maxsize are of. */
		sign = math_sign(tree, &measure, operator.code_point, 0, 0, &height);
		if (sign == NULL)
			return;
		size = layout_math_held(layout_from_px(sign->shape.size));
		if (size == 0)
			size = layout_math_held((int64_t)*above + *below);
		least = layout_math_larger(0, layout_math_length(box, &measure, "minsize", size));
		read = math_length_read(box, &measure, "maxsize", size, &most);
		if (!read)
			most = LAYOUT_PEN_MAX;
		most = layout_math_larger(least, most);

		/* The reach from the axis of the row's other parts, both alike for a symmetric operator. */
		up = layout_math_held((int64_t)box->math_target[0] - axis);
		down = layout_math_held((int64_t)box->math_target[1] + axis);
		if ((operator.flags & MATH_SYMMETRIC) != 0U) {
			up = layout_math_larger(up, down);
			down = up;
		}
		if ((int64_t)box->math_target[0] + box->math_target[1] <= 0) {
			up = least / 2;
			down = up;
		}

		/* Held between minsize and maxsize, the two in the same share. */
		if ((int64_t)up + down < least || (int64_t)up + down > most) {
			limit = (int64_t)up + down < least ? least : most;
			up = layout_math_larger(0, up);
			down = layout_math_larger(0, down);
			size = layout_math_held((int64_t)up + down);
			if (size > 0)
				up = layout_math_held((int64_t)up * limit / size);
			down = layout_math_held((int64_t)limit - up);
		}

		/* The glyph of that height, its middle where the two reaches' is. */
		sign = math_sign(tree, &measure, operator.code_point, 0, layout_math_held((int64_t)up + down), &height);
		if (sign == NULL)
			return;
		up = layout_math_held(((int64_t)height + up - down) / 2 + axis);
	}

	/* The box is as wide as the glyph, drawn from its bottom. */
	sign->bottom = height;
	box->math_glyph = sign;
	box->grid_content = sign->width;
	*above = up;
	*below = layout_math_held((int64_t)height - up);
}

/* Puts a child's margin box at x, its baseline at a height of the content (down positive). */
void
layout_math_place(
	const struct math_part *part,
	layout_unit x,
	layout_unit baseline)
{
	/* A box's place is its border box's, in the content box of its parent. */
	part->box->x = layout_math_held((int64_t)x + part->box->margin[CSS_LEFT]);
	part->box->y = layout_math_held((int64_t)baseline - part->above + part->box->margin[CSS_TOP]);
}

/*
 * Places a box's children side by side on one baseline, an operator with its
 * room before and after it and a stretchy one as tall as the others.  A child
 * out of the flow takes no room, and its static position is where it stood.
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

	/* Every part as it is. */
	leading = 1;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		child->math_leading = (unsigned char)leading;
		leading = 0;
		error = layout_math_take(tree, child, measure, &part);
		if (error != 0)
			return error;
	}

	/* The operators that stretch, laid out again to the others' height. */
	if (spaced) {
		error = math_row_stretch(tree, box, measure);
		if (error != 0)
			return error;
	}

	/* The parts side by side. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->x = extent->width;
			child->y = 0;
			continue;
		}

		/* The child, and the room around it when it is an operator. */
		layout_math_part_of(child, measure, &part);
		found = 0;
		if (spaced)
			found = layout_math_operator(tree, child, child->math_leading, &operator);
		if (found)
			extent->width = layout_math_held((int64_t)extent->width + operator.before);
		layout_math_place(&part, extent->width, 0);
		extent->width = layout_math_held((int64_t)extent->width + part.width);
		if (found)
			extent->width = layout_math_held((int64_t)extent->width + operator.after);
		extent->above = layout_math_larger(extent->above, part.above);
		extent->below = layout_math_larger(extent->below, part.below);
	}

	/* Succeeded: the row is placed. */
	return 0;
}

/*
 * Lays out again the children of a row whose operator stretches, its mo given
 * how far the row's other parts reach above and below the baseline.
 */
static int
math_row_stretch(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure)
{
	struct math_operator operator;
	struct layout_box *child;
	struct math_part part;
	layout_unit above;
	layout_unit below;
	int stretchy;
	int stretches;
	int found;
	int any;
	int error;

	/* How far the parts that do not stretch reach. */
	above = 0;
	below = 0;
	any = 0;
	stretchy = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		stretches = 0;
		found = layout_math_operator(tree, child, child->math_leading, &operator);
		if (found)
			stretches = math_stretches(&operator);
		if (stretches) {
			stretchy = 1;
			continue;
		}
		layout_math_part_of(child, measure, &part);
		above = any ? layout_math_larger(above, part.above) : part.above;
		below = any ? layout_math_larger(below, part.below) : part.below;
		any = 1;
	}
	if (!stretchy)
		return 0;

	/* Each that stretches, with the widths measured from its mo to the child forgotten: they were of the glyph as it was. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		found = layout_math_operator(tree, child, child->math_leading, &operator);
		if (!found)
			continue;
		stretches = math_stretches(&operator);
		if (!stretches)
			continue;
		operator.core->math_target[0] = above;
		operator.core->math_target[1] = below;
		error = layout_math_retake(tree, child, operator.core, measure, &part);
		if (error != 0)
			return error;
	}

	/* Succeeded: the operators are stretched. */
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

		child->math_leading = (unsigned char)(count == 0);
		error = layout_math_take(tree, child, measure, &parts[count]);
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
	extent->width = layout_math_larger(0, width);
	extent->above = layout_math_larger(0, height);
	extent->below = layout_math_larger(0, depth);
}

/*
 * Gives an mpadded's row the width, the height above the baseline and the
 * depth below it that its attributes ask for, and moves the content by lspace
 * from its start and by voffset up, the box's size unchanged.  A value that is
 * no length, a percentage, or negative (voffset may be) changes nothing.
 */
static void
math_padded(
	struct layout_box *box,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct layout_box *child;
	layout_unit length;
	layout_unit start;
	layout_unit up;
	int read;

	/* The size. */
	read = math_padded_length(box, measure, "width", &length);
	if (read && length >= 0)
		extent->width = length;
	read = math_padded_length(box, measure, "height", &length);
	if (read && length >= 0)
		extent->above = length;
	read = math_padded_length(box, measure, "depth", &length);
	if (read && length >= 0)
		extent->below = length;

	/* Where the content is put. */
	start = 0;
	read = math_padded_length(box, measure, "lspace", &length);
	if (read && length > 0)
		start = length;
	up = 0;
	read = math_padded_length(box, measure, "voffset", &length);
	if (read)
		up = length;
	for (child = box->first_child; child != NULL; child = child->next) {
		child->x = layout_math_held((int64_t)child->x + start);
		child->y = layout_math_held((int64_t)child->y - up);
	}
}

/* Reads an mpadded's attribute as a length that is no percentage (math_length_read). */
static int
math_padded_length(
	const struct layout_box *box,
	const struct math_measure *measure,
	const char *name,
	layout_unit *result)
{
	const struct vm_string *value;
	size_t index;
	uint16_t unit;
	int read;

	value = dom_attribute_ascii((const struct dom_element *)box->node, name);
	if (value == NULL)
		return 0;
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit == '%')
			return 0;
	}
	read = math_length_read(box, measure, name, 0, result);
	return read;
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
	thickness = layout_math_larger(0, layout_math_length(box, measure, "linethickness", constant[MATH_FRACTION_RULE_THICKNESS]));
	display = box->style->math_style == CSS_MATH_STYLE_NORMAL;
	extent->width = layout_math_larger(parts[0].width, parts[1].width);

	/* The numerator's baseline is up from the fraction's, the denominator's down from it. */
	up = 0;
	down = 0;
	line_top = 0;
	if (thickness > 0) {
		/* A bar on the axis, with room above and below it, the two at least their shifts from the baseline. */
		gap = constant[display ? MATH_NUMERATOR_DISPLAY_GAP_MIN : MATH_NUMERATOR_GAP_MIN];
		up = layout_math_held((int64_t)axis + thickness / 2 + gap + parts[0].below);
		up = layout_math_larger(up, constant[display ? MATH_NUMERATOR_DISPLAY_SHIFT_UP : MATH_NUMERATOR_SHIFT_UP]);
		gap = constant[display ? MATH_DENOMINATOR_DISPLAY_GAP_MIN : MATH_DENOMINATOR_GAP_MIN];
		down = layout_math_held((int64_t)parts[1].above + gap + thickness / 2 - axis);
		down = layout_math_larger(down, constant[display ? MATH_DENOMINATOR_DISPLAY_SHIFT_DOWN : MATH_DENOMINATOR_SHIFT_DOWN]);
		line_top = layout_math_held(-(int64_t)axis - thickness / 2);
		box->math_line[0] = 0;
		box->math_line[1] = line_top;
		box->math_line[2] = extent->width;
		box->math_line[3] = thickness;
	} else {
		/* No bar: the two move by their shifts, then apart evenly until they are far enough from each other. */
		up = constant[display ? MATH_STACK_TOP_DISPLAY_SHIFT_UP : MATH_STACK_TOP_SHIFT_UP];
		down = constant[display ? MATH_STACK_BOTTOM_DISPLAY_SHIFT_DOWN : MATH_STACK_BOTTOM_SHIFT_DOWN];
		gap = constant[display ? MATH_STACK_DISPLAY_GAP_MIN : MATH_STACK_GAP_MIN];
		short_of = layout_math_held((int64_t)gap - ((int64_t)up - parts[0].below) - ((int64_t)down - parts[1].above));
		if (short_of > 0) {
			up = layout_math_held((int64_t)up + short_of / 2);
			down = layout_math_held((int64_t)down + short_of - short_of / 2);
		}
	}
	layout_math_place(&parts[0], (extent->width - parts[0].width) / 2, -up);
	layout_math_place(&parts[1], (extent->width - parts[1].width) / 2, down);

	/* The extent of the two and of the bar. */
	extent->above = layout_math_larger(layout_math_held((int64_t)up + parts[0].above), -line_top);
	extent->below = layout_math_larger(layout_math_held((int64_t)down + parts[1].below), 0);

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
	layout_unit up;
	layout_unit down;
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

	layout_math_shifts(box, measure, &parts[0], under, over, &down, &up);

	/* The base, then the scripts beside it. */
	layout_math_place(&parts[0], 0, 0);
	extent->above = parts[0].above;
	extent->below = parts[0].below;
	wide = 0;
	if (under != NULL) {
		layout_math_place(under, parts[0].width, down);
		extent->below = layout_math_larger(extent->below, layout_math_held((int64_t)down + under->below));
		wide = under->width;
	}
	if (over != NULL) {
		layout_math_place(over, parts[0].width, -up);
		extent->above = layout_math_larger(extent->above, layout_math_held((int64_t)up + over->above));
		wide = layout_math_larger(wide, over->width);
	}
	extent->width = layout_math_held((int64_t)parts[0].width + wide + constant[MATH_SPACE_AFTER_SCRIPT]);

	/* Succeeded: the scripts are placed. */
	return 0;
}

/*
 * Places a root: the content (msqrt's children as a row, mroot's first child)
 * under a line, the sign in front of it, and mroot's index on the sign.  With
 * a MATH table the sign is a glyph of its font, and the box reaches as far
 * down as the glyph does.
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
	struct layout_math_glyph *sign;
	struct layout_box *child;
	layout_unit height;
	layout_unit target;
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
		layout_math_place(&parts[0], 0, 0);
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
	surd = layout_math_held((int64_t)measure->em * 17 / 25);

	/*
	 * The font's glyph of the sign as tall as the content with the room and
	 * the line; a taller glyph lowers the bottom, not the content.  Read from
	 * the right, the sign is a polygon turned round, not a glyph.
	 */
	height = 0;
	target = layout_math_held((int64_t)extent->above + extent->below + gap + rule);
	sign = NULL;
	if (box->style->direction != CSS_DIRECTION_RTL)
		sign = math_sign(tree, measure, MATH_RADICAL_SIGN, 0, target, &height);
	if (sign != NULL) {
		surd = sign->width;
		extent->below = layout_math_larger(extent->below, layout_math_held((int64_t)height - extent->above - gap - rule));
	}

	/*
	 * The index starts after the kern before it, the sign the kern after it
	 * (a negative one) past the index's end (never left of the box's start),
	 * and the index's bottom is at its share of the content's height, room
	 * and line above the content's bottom.
	 */
	start = 0;
	index_up = 0;
	if (kind == MATH_ROOT) {
		index_start = layout_math_larger(0, constant[MATH_RADICAL_KERN_BEFORE_DEGREE]);
		room = layout_math_held((int64_t)extent->above + extent->below + gap + rule);
		index_up = layout_math_held((int64_t)((double)room * measure->raise) - extent->below + parts[1].below);
		start = layout_math_larger(0, layout_math_held((int64_t)constant[MATH_RADICAL_KERN_BEFORE_DEGREE] + parts[1].width +
		    constant[MATH_RADICAL_KERN_AFTER_DEGREE]));
		layout_math_place(&parts[1], index_start, -index_up);
	}

	/* The content goes after the sign. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || (kind == MATH_ROOT && child != parts[0].box))
			continue;
		child->x = layout_math_held((int64_t)child->x + start + surd);
	}

	/* The line over the content, the sign's place, and the extent with them. */
	box->math_surd = surd;
	box->math_line[0] = layout_math_held((int64_t)start + surd);
	box->math_line[1] = layout_math_held(-(int64_t)extent->above - gap - rule);
	box->math_line[2] = extent->width;
	box->math_line[3] = rule;
	if (sign != NULL) {
		sign->x = start;
		sign->bottom = layout_math_held((int64_t)box->math_line[1] + height);
		box->math_glyph = sign;
	}
	extent->width = layout_math_held((int64_t)extent->width + start + surd);
	extent->above = layout_math_held((int64_t)extent->above + gap + rule + constant[MATH_RADICAL_EXTRA_ASCENDER]);
	if (kind == MATH_ROOT)
		extent->above = layout_math_larger(extent->above, layout_math_held((int64_t)index_up + parts[1].above));

	/* Succeeded: the root is placed. */
	return 0;
}

/*
 * Turns places from the baseline and the content's start into places in the
 * content box, with the content in the middle of a wider box (a block
 * <math>'s; a row's content stays at its start), or in a wider cell where its
 * text-align says.
 */
static void
math_settle(
	struct layout_box *box,
	int kind,
	const struct math_extent *extent)
{
	struct layout_box *child;
	layout_unit spare;

	/* The content's width is what a measurement of the box takes, and the width of a box laid out to fit it. */
	box->grid_content = extent->width;
	if (box->math_fit)
		box->width = extent->width;
	spare = 0;
	if (box->width > extent->width)
		spare = math_share(box, kind, box->width - extent->width);

	/* The children and the line. */
	for (child = box->first_child; child != NULL; child = child->next) {
		child->x = layout_math_held((int64_t)child->x + spare);
		child->y = layout_math_held((int64_t)child->y + extent->above);
	}
	box->math_line[0] = layout_math_held((int64_t)box->math_line[0] + spare);
	box->math_line[1] = layout_math_held((int64_t)box->math_line[1] + extent->above);
	if (box->math_glyph != NULL) {
		box->math_glyph->x = layout_math_held((int64_t)box->math_glyph->x + spare);
		box->math_glyph->bottom = layout_math_held((int64_t)box->math_glyph->bottom + extent->above);
	}

	/* The baseline and the content box's height. */
	box->math_baseline = extent->above;
	box->height = layout_math_held((int64_t)extent->above + extent->below);
}

/*
 * Tells how much of a box's spare width is left of its content: of a formula's
 * own box half, or all of it or none for a row at its start; of a cell what its
 * text-align puts there.
 */
static layout_unit
math_share(
	const struct layout_box *box,
	int kind,
	layout_unit spare)
{
	int rtl;
	int starts;

	/* A formula's own box has its content in the middle, but a row's is at its start. */
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	if (box->style->math) {
		starts = math_starts(box, kind);
		if (!starts)
			return spare / 2;
		return rtl ? spare : 0;
	}

	/* A cell's content is at its start, unless the text is aligned elsewhere. */
	switch (box->style->text_align) {
	case CSS_TEXT_ALIGN_RIGHT:
		return spare;
	case CSS_TEXT_ALIGN_END:
		return rtl ? 0 : spare;
	case CSS_TEXT_ALIGN_CENTER:
	case CSS_TEXT_ALIGN_INTERNAL_CENTER:
		return spare / 2;
	case CSS_TEXT_ALIGN_LEFT:
		return 0;
	default:
		return rtl ? spare : 0;
	}
}

/*
 * Tells whether a box's content stays at its start in a wider box: a row's,
 * an mpadded's and an msqrt's, but not the math element's.
 */
static int
math_starts(
	const struct layout_box *box,
	int kind)
{
	const struct dom_element *element;
	int top;

	if (kind != MATH_ROW && kind != MATH_TOKEN && kind != MATH_PADDED && kind != MATH_SQRT)
		return 0;
	element = layout_math_element(box);
	if (element == NULL)
		return 1;
	top = vm_string_equal_ascii(element->local_name, "math");
	return !top;
}

/*
 * Turns a box's content read from the right: each child and the fraction's bar
 * or root's line go to the other side of the content.  What is inside a child
 * follows the child's own direction.
 */
static void
math_mirror(
	struct layout_box *box,
	const struct math_extent *extent)
{
	struct layout_box *child;
	layout_unit outer;

	/* Each child's margin box as far from the right end as it was from the left; a static position likewise. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->x = layout_math_held((int64_t)extent->width - child->x);
			continue;
		}
		outer = layout_math_held((int64_t)child->margin[CSS_LEFT] + child->border[CSS_LEFT] + child->padding[CSS_LEFT] +
		    child->width + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT] + child->margin[CSS_RIGHT]);
		child->x = layout_math_held((int64_t)extent->width - ((int64_t)child->x - child->margin[CSS_LEFT]) - outer +
		    child->margin[CSS_LEFT]);
	}
	if (box->math_line[2] != 0)
		box->math_line[0] = layout_math_held((int64_t)extent->width - box->math_line[0] - box->math_line[2]);
}

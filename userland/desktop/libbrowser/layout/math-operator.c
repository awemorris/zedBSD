/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operators of a MathML row and the room around them (MathML Core,
 * https://w3c.github.io/mathml-core/, embellished operators and the operator
 * dictionary).
 *
 * An mo is an operator, and so is a box that carries one, its core: a
 * fraction, a script or an under- or overscript whose first child is an
 * operator, and a row whose only child that is not space-like is one (math,
 * mtd, msqrt, mroot and token elements carry none).  Space-like are mtext,
 * mspace and a row of nothing but such boxes.
 *
 * The room is the core's lspace and rspace, in eighteenths of its em, of the
 * dictionary's entry for the core's text and form: the form attribute, else
 * prefix, infix or postfix by whether there are siblings before and after
 * the operator in its row (an operator without an entry of that form is
 * looked up as infix, postfix, prefix, and then gets 5 and 5).  The lspace,
 * rspace, stretchy, symmetric, largeop and movablelimits attributes replace
 * the dictionary's.
 */

#include "layout/math.h"

#include <string.h>

/* The room of an operator the dictionary does not know, on each side, in eighteenths of an em. */
#define MATH_UNKNOWN_SPACE	5

/* The most code points of an operator read: two are the most the dictionary has, so three say it has none. */
#define MATH_OPERATOR_TEXT	3

/* A run of characters of one form that have the same room (eighteenths of an em) and properties. */
struct math_operator_run {
	uint32_t first;
	uint32_t last;
	int before;
	int after;
	unsigned flags;
};

/* An operator of two characters (ASCII), in one form. */
struct math_operator_pair {
	const char *text;
	int form;
	int before;
	int after;
	unsigned flags;
};

/* The dictionary's tables, each form's runs in the order of their characters. */
#include "layout/math-operators.inc"

/* An element that carries its first child's operator, and the count of children it needs (-1: any). */
struct math_carrier {
	const char *name;
	int children;
};

/* The elements whose operator is their first child's; the table is read and never written. */
static const struct math_carrier math_carriers[] = {
	{ "mfrac", 2 },
	{ "msub", 2 },
	{ "msup", 2 },
	{ "msubsup", 3 },
	{ "munder", 2 },
	{ "mover", 2 },
	{ "munderover", 3 },
	{ "mmultiscripts", -1 }
};

static struct layout_box *operator_core(struct layout_box *box, int *space_like, int depth);
static struct layout_box *operator_carried(struct layout_box *box, int *space_like, int depth);
static struct layout_box *operator_first(struct layout_box *box, int children);
static int operator_named(const struct dom_element *element, const char *name);
static int operator_form(const struct layout_box *box, int leading);
static int operator_word(const struct vm_string *value, const char *word);
static int operator_text(const struct layout_box *core, uint32_t *code_points, size_t *count);
static int operator_find(int form, const uint32_t *code_points, size_t count, struct math_operator_run *entry);
static unsigned operator_flag(const struct dom_element *element, const char *name, unsigned bit, unsigned flags);

/* Gives the mo a box of a formula is about (the box itself, or one it carries), or NULL when it is no operator. */
struct layout_box *
layout_math_core(
	struct layout_box *box)
{
	int space_like;

	return operator_core(box, &space_like, 0);
}

/*
 * Tells whether a child of a row is an operator: 1 with its core, form, room,
 * properties and character in found, else 0.  leading says the child is the
 * row's first in the flow.
 */
int
layout_math_operator(
	const struct layout_tree *tree,
	struct layout_box *box,
	int leading,
	struct math_operator *found)
{
	static const int order[] = { MATH_FORM_INFIX, MATH_FORM_POSTFIX, MATH_FORM_PREFIX };
	const struct dom_element *element;
	const struct vm_string *value;
	struct math_operator_run entry;
	struct math_measure measure;
	struct layout_box *core;
	uint32_t code_points[MATH_OPERATOR_TEXT];
	size_t count;
	size_t index;
	layout_unit before;
	layout_unit after;
	int written;
	int matched;
	int named;
	int single;
	int form;

	/* Only an operator has room around it. */
	core = layout_math_core(box);
	if (core == NULL)
		return 0;
	element = (const struct dom_element *)core->node;

	/* The form: the one written, else by the operator's place in its row. */
	form = operator_form(box, leading);
	written = 0;
	value = dom_attribute_ascii(element, "form");
	if (value != NULL) {
		named = operator_word(value, "prefix");
		if (named) {
			form = MATH_FORM_PREFIX;
			written = 1;
		}
		named = operator_word(value, "infix");
		if (named) {
			form = MATH_FORM_INFIX;
			written = 1;
		}
		named = operator_word(value, "postfix");
		if (named) {
			form = MATH_FORM_POSTFIX;
			written = 1;
		}
	}

	/* The dictionary's entry for its text, in the form or, when none is written, in another. */
	memset(&entry, 0, sizeof(entry));
	matched = 0;
	count = 0;
	single = operator_text(core, code_points, &count);
	if (single && count > 0U && count < MATH_OPERATOR_TEXT) {
		matched = operator_find(form, code_points, count, &entry);
		for (index = 0; index < sizeof(order) / sizeof(order[0]) && !matched && !written; index++)
			matched = operator_find(order[index], code_points, count, &entry);
	}
	if (!matched) {
		entry.before = MATH_UNKNOWN_SPACE;
		entry.after = MATH_UNKNOWN_SPACE;
		entry.flags = 0;
	}

	/* What the operator is, the properties the attributes change included. */
	found->core = core;
	found->form = form;
	found->code_point = 0;
	if (single && count == 1U)
		found->code_point = code_points[0];
	found->flags = operator_flag(element, "stretchy", MATH_STRETCHY, entry.flags);
	found->flags = operator_flag(element, "symmetric", MATH_SYMMETRIC, found->flags);
	found->flags = operator_flag(element, "largeop", MATH_LARGEOP, found->flags);
	found->flags = operator_flag(element, "movablelimits", MATH_MOVABLE_LIMITS, found->flags);

	/* The room, in the core's font; an attribute replaces its side, and none is below zero. */
	layout_math_measure_font(tree, core->style, &measure);
	before = (layout_unit)((int64_t)measure.em * entry.before / 18);
	after = (layout_unit)((int64_t)measure.em * entry.after / 18);
	before = layout_math_length(core, &measure, "lspace", before);
	after = layout_math_length(core, &measure, "rspace", after);
	found->before = before > 0 ? before : 0;
	found->after = after > 0 ? after : 0;

	/* Succeeded: the box is an operator. */
	return 1;
}

/* Tells whether a box's element has an attribute of the value true. */
int
layout_math_true(
	const struct layout_box *box,
	const char *name)
{
	const struct dom_element *element;
	const struct vm_string *value;
	int named;

	element = layout_math_element(box);
	if (element == NULL)
		return 0;
	value = dom_attribute_ascii(element, name);
	if (value == NULL)
		return 0;
	named = operator_word(value, "true");
	return named;
}

/*
 * Finds the mo a box is about and whether the box is space-like, once for a
 * box: what they are follows from its content, and a formula's boxes are
 * built again when it changes.
 */
static struct layout_box *
operator_core(
	struct layout_box *box,
	int *space_like,
	int depth)
{
	struct layout_box *core;

	if (box->math_core_kept) {
		*space_like = box->math_space_like;
		return box->math_core;
	}
	core = operator_carried(box, space_like, depth);

	/* One found too deep to be walked through is not kept. */
	if (depth <= LAYOUT_DEPTH_MAX) {
		box->math_core = core;
		box->math_space_like = (unsigned char)*space_like;
		box->math_core_kept = 1;
	}
	return core;
}

/* Finds what operator_core keeps, by one walk of the box's content. */
static struct layout_box *
operator_carried(
	struct layout_box *box,
	int *space_like,
	int depth)
{
	const struct dom_element *element;
	struct layout_box *child;
	struct layout_box *first;
	struct layout_box *core;
	struct layout_box *found;
	size_t index;
	int others;
	int blank;
	int named;
	int kind;

	/* Only a box of a MathML element is an operator or space-like, down to the depth the layout stops at. */
	*space_like = 0;
	element = layout_math_element(box);
	if (element == NULL || depth > LAYOUT_DEPTH_MAX)
		return NULL;

	/* An mo is its own core; mtext and mspace are space-like. */
	named = operator_named(element, "mo");
	if (named)
		return box;
	named = operator_named(element, "mtext") || operator_named(element, "mspace");
	if (named) {
		*space_like = 1;
		return NULL;
	}

	/* A formula, a cell, a root and the other token elements carry nothing. */
	kind = layout_math_kind(box);
	named = operator_named(element, "math") || operator_named(element, "mtd") || operator_named(element, "msqrt") ||
	    operator_named(element, "mroot");
	if (named || kind == MATH_NONE || kind == MATH_TOKEN)
		return NULL;

	/* A fraction, a script or an under- or overscript of the children it needs carries its first child's. */
	for (index = 0; index < sizeof(math_carriers) / sizeof(math_carriers[0]); index++) {
		named = operator_named(element, math_carriers[index].name);
		if (!named)
			continue;
		first = operator_first(box, math_carriers[index].children);
		if (first == NULL)
			break;
		core = operator_core(first, &blank, depth + 1);
		return core;
	}

	/* A row carries its only child that is not space-like, and is space-like when it has none. */
	others = 0;
	found = NULL;
	for (child = box->first_child; child != NULL && others < 2; child = child->next) {
		if (child->out_of_flow)
			continue;
		core = operator_core(child, &blank, depth + 1);
		if (blank)
			continue;
		others++;
		found = core;
	}
	if (others == 0) {
		*space_like = 1;
		return NULL;
	}
	if (others > 1)
		return NULL;

	/* The only one's core, if it has one. */
	return found;
}

/* Gives a box's first child in the flow when it has the given count of them (-1: any), else NULL. */
static struct layout_box *
operator_first(
	struct layout_box *box,
	int children)
{
	struct layout_box *child;
	struct layout_box *first;
	int count;

	first = NULL;
	count = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		if (first == NULL)
			first = child;
		count++;
	}
	if (children >= 0 && count != children)
		return NULL;

	/* The first child, NULL when there is none. */
	return first;
}

/* Tells whether an element's local name is a name. */
static int
operator_named(
	const struct dom_element *element,
	const char *name)
{
	int same;

	same = vm_string_equal_ascii(element->local_name, name);
	return same;
}

/*
 * Gives the form of an operator by whether its box has siblings in the flow
 * before it (it is not the leading one) and after it.
 */
static int
operator_form(
	const struct layout_box *box,
	int leading)
{
	const struct layout_box *other;
	int before;
	int after;

	before = !leading;

	/* Whether a sibling in the flow follows. */
	other = box->next;
	while (other != NULL && other->out_of_flow)
		other = other->next;
	after = 0;
	if (other != NULL)
		after = 1;

	/* Alone or between others it is infix. */
	if (before == after)
		return MATH_FORM_INFIX;
	if (before)
		return MATH_FORM_POSTFIX;
	return MATH_FORM_PREFIX;
}

/* Tells whether an attribute's value is a word, in any ASCII case. */
static int
operator_word(
	const struct vm_string *value,
	const char *word)
{
	size_t index;
	uint16_t unit;

	for (index = 0; index < value->length && word[index] != '\0'; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit + ('a' - 'A'));
		if (unit != (unsigned char)word[index])
			return 0;
	}

	/* The same only when both end together. */
	return index == value->length && word[index] == '\0';
}

/*
 * Reads the text of an mo without white space into code_points (room for
 * MATH_OPERATOR_TEXT, the rest not read).  Returns 0 when the mo has boxes
 * other than text, which the dictionary does not know.
 */
static int
operator_text(
	const struct layout_box *core,
	uint32_t *code_points,
	size_t *count)
{
	const struct layout_box *child;
	uint32_t code_point;
	size_t offset;
	size_t units;

	*count = 0;
	for (child = core->first_child; child != NULL; child = child->next) {
		if (child->kind != LAYOUT_TEXT)
			return 0;
		for (offset = 0; offset < child->text_length && *count < MATH_OPERATOR_TEXT; offset += units) {
			units = wb_utf16_decode(child->text + offset, child->text_length - offset, &code_point);
			if (units == 0U)
				break;
			if (code_point == 0x20U || code_point == 0x09U || code_point == 0x0aU || code_point == 0x0cU || code_point == 0x0dU)
				continue;
			code_points[*count] = code_point;
			(*count)++;
		}
	}

	/* Succeeded: the content is text. */
	return 1;
}

/*
 * Looks an operator of one or two characters up in a form's entries: 1 with
 * the entry, else 0.  A second character that only crosses the first out
 * (U+0338, U+20D2) is not looked up.
 */
static int
operator_find(
	int form,
	const uint32_t *code_points,
	size_t count,
	struct math_operator_run *entry)
{
	static const struct {
		const struct math_operator_run *runs;
		size_t count;
	} tables[] = {
		{ math_prefix_operators, sizeof(math_prefix_operators) / sizeof(math_prefix_operators[0]) },
		{ math_infix_operators, sizeof(math_infix_operators) / sizeof(math_infix_operators[0]) },
		{ math_postfix_operators, sizeof(math_postfix_operators) / sizeof(math_postfix_operators[0]) }
	};
	const struct math_operator_pair *pair;
	const struct math_operator_run *run;
	size_t low;
	size_t high;
	size_t middle;
	size_t index;

	if (count == 2U && (code_points[1] == 0x338U || code_points[1] == 0x20d2U))
		count = 1U;

	/* One character: the form's runs, in the order of their characters, searched by halves. */
	if (count == 1U) {
		low = 0;
		high = tables[form].count;
		while (low < high) {
			middle = low + (high - low) / 2U;
			run = &tables[form].runs[middle];
			if (code_points[0] < run->first) {
				high = middle;
			} else if (code_points[0] > run->last) {
				low = middle + 1U;
			} else {
				*entry = *run;
				return 1;
			}
		}
		return 0;
	}

	/* Two characters: the few of them one by one. */
	for (index = 0; index < sizeof(math_pair_operators) / sizeof(math_pair_operators[0]); index++) {
		pair = &math_pair_operators[index];
		if (pair->form != form || code_points[0] != (unsigned char)pair->text[0] || code_points[1] != (unsigned char)pair->text[1])
			continue;
		entry->before = pair->before;
		entry->after = pair->after;
		entry->flags = pair->flags;
		return 1;
	}

	/* No entry. */
	return 0;
}

/* Gives the flags with a property's bit set or cleared by its attribute ("true" or "false"). */
static unsigned
operator_flag(
	const struct dom_element *element,
	const char *name,
	unsigned bit,
	unsigned flags)
{
	const struct vm_string *value;
	int named;

	value = dom_attribute_ascii(element, name);
	if (value == NULL)
		return flags;
	named = operator_word(value, "true");
	if (named)
		return flags | bit;
	named = operator_word(value, "false");
	if (named)
		return flags & ~bit;

	/* Any other value leaves the property as it was. */
	return flags;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scripts and limits of MathML (MathML Core,
 * https://w3c.github.io/mathml-core/): how far sub- and superscripts move,
 * the things under and over a base (munder, mover, munderover) and the
 * scripts before and after one (mmultiscripts).
 *
 * The base of limits picks the constants they are placed by: a large
 * operator's limits', a horizontal stretchy operator's (a brace or an
 * arrow), or else a bar's, where accent puts the thing over at the accent
 * height and accentunder leaves no room under.  An mo of one character that
 * stretches horizontally is made as wide as the widest of the parts that do
 * not stretch, what stands beside it in its own part included; an operator
 * at the base of an outer such element is stretched by that one.
 */

#include "layout/math.h"

#include <string.h>

static int math_across(const struct layout_tree *tree, struct layout_box *box, struct math_operator *operator);
static int math_stretched_outside(struct layout_box *box, const struct layout_box *core);
static layout_unit math_beside(const struct layout_box *part, const struct layout_box *core);
static struct layout_box *math_next(struct layout_box *child);

/* Tells whether a box is the mprescripts between the scripts after a base and those before it. */
int
layout_math_splits(
	const struct layout_box *box)
{
	const struct dom_element *element;
	int same;

	element = layout_math_element(box);
	if (element == NULL)
		return 0;
	same = vm_string_equal_ascii(element->local_name, "mprescripts");
	return same;
}

/*
 * Gives how far a subscript goes down and a superscript up beside a base;
 * either script may be NULL, and its shift is then zero.
 */
void
layout_math_shifts(
	const struct layout_box *box,
	const struct math_measure *measure,
	const struct math_part *base,
	const struct math_part *under,
	const struct math_part *over,
	layout_unit *down,
	layout_unit *up)
{
	const layout_unit *constant;
	layout_unit shift;
	layout_unit short_of;
	layout_unit raise;

	/* A subscript goes down by its shift at least, clear of the base's bottom and keeping its top low. */
	constant = measure->constant;
	*down = 0;
	if (under != NULL) {
		*down = layout_math_larger(layout_math_held((int64_t)base->below + constant[MATH_SUBSCRIPT_BASELINE_DROP_MIN]),
		    layout_math_held((int64_t)under->above - constant[MATH_SUBSCRIPT_TOP_MAX]));
		*down = layout_math_larger(*down, constant[MATH_SUBSCRIPT_SHIFT_DOWN]);
	}

	/* A superscript goes up by its shift at least (a smaller one when cramped), clear of the base's top and keeping its bottom high. */
	*up = 0;
	if (over != NULL) {
		shift = constant[MATH_SUPERSCRIPT_SHIFT_UP];
		if (box->style->math_shift == CSS_MATH_STYLE_COMPACT)
			shift = constant[MATH_SUPERSCRIPT_SHIFT_UP_CRAMPED];
		*up = layout_math_larger(shift, layout_math_held((int64_t)base->above - constant[MATH_SUPERSCRIPT_BASELINE_DROP_MAX]));
		*up = layout_math_larger(*up, layout_math_held((int64_t)over->below + constant[MATH_SUPERSCRIPT_BOTTOM_MIN]));
	}
	if (under == NULL || over == NULL)
		return;

	/* The two are kept apart: the superscript rises first, as far as its bottom comes to its limit, then the subscript sinks. */
	short_of = layout_math_held((int64_t)constant[MATH_SUB_SUPERSCRIPT_GAP_MIN] - ((int64_t)*up - over->below) +
	    ((int64_t)under->above - *down));
	if (short_of <= 0)
		return;
	raise = layout_math_held((int64_t)constant[MATH_SUPERSCRIPT_BOTTOM_MAX_WITH_SUBSCRIPT] - ((int64_t)*up - over->below));
	raise = layout_math_larger(raise, 0);
	if (raise > short_of)
		raise = short_of;
	*up = layout_math_held((int64_t)*up + raise);
	*down = layout_math_held((int64_t)*down + short_of - raise);
}

/*
 * Places a base with something under it, over it or both (munder, mover,
 * munderover, whose kind is given), all in the middle of the widest.
 */
int
layout_math_limits(
	struct layout_tree *tree,
	struct layout_box *box,
	int kind,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct math_part parts[3];
	struct math_part *under;
	struct math_part *over;
	struct math_operator operator;
	const layout_unit *constant;
	struct layout_box *child;
	struct layout_box *core;
	layout_unit wide;
	layout_unit widest;
	layout_unit inside;
	layout_unit gap;
	layout_unit shift;
	layout_unit width;
	int across[3];
	int gap_over;
	int gap_under;
	int rise;
	int drop;
	int stretchy_base;
	int fixed;
	int stretching;
	int found;
	int outside;
	int bar;
	int accent;
	int count;
	int index;
	int error;

	/* The children as they are: the base first. */
	memset(parts, 0, sizeof(parts));
	count = 0;
	for (child = box->first_child; child != NULL && count < 3; child = child->next) {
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

	/* The parts that stretch across, and the widest of what does not. */
	memset(across, 0, sizeof(across));
	wide = 0;
	fixed = 0;
	stretching = 0;
	stretchy_base = 0;
	for (index = 0; index < count; index++) {
		across[index] = math_across(tree, parts[index].box, &operator);
		if (index == 0 && across[0]) {
			stretchy_base = 1;
			outside = math_stretched_outside(box, operator.core);
			if (outside)
				across[0] = 0;
		}
		if (!across[index]) {
			wide = layout_math_larger(wide, parts[index].width);
			fixed = 1;
			continue;
		}
		stretching = 1;
		inside = math_beside(parts[index].box, operator.core);
		if (inside > 0) {
			wide = layout_math_larger(wide, inside);
			fixed = 1;
		}
	}

	/*
	 * With nothing else to take a width from, the glyphs as they are: at
	 * no width, so that a width of an earlier layout does not grow each time.
	 */
	widest = 0;
	for (index = 0; stretching && !fixed && index < count; index++) {
		found = math_across(tree, parts[index].box, &operator);
		if (!found)
			continue;
		operator.core->math_target[0] = 0;
		error = layout_math_retake(tree, parts[index].box, operator.core, measure, &parts[index]);
		if (error != 0)
			return error;
		widest = layout_math_larger(widest, parts[index].width);
	}
	if (fixed)
		widest = wide;

	/* Each that stretches, laid out again at that width. */
	for (index = 0; index < count; index++) {
		if (!across[index])
			continue;
		found = math_across(tree, parts[index].box, &operator);
		if (!found)
			continue;
		operator.core->math_target[0] = widest;
		operator.core->math_target[1] = 0;
		error = layout_math_retake(tree, parts[index].box, operator.core, measure, &parts[index]);
		if (error != 0)
			return error;
	}

	/* The constants by what the base is: a large operator, a horizontal stretchy one, or anything else (a bar's). */
	bar = 1;
	gap_over = MATH_OVERBAR_VERTICAL_GAP;
	rise = MATH_OVERBAR_VERTICAL_GAP;
	gap_under = MATH_UNDERBAR_VERTICAL_GAP;
	drop = MATH_UNDERBAR_VERTICAL_GAP;
	core = layout_math_core(parts[0].box);
	found = 0;
	if (core != NULL)
		found = layout_math_operator(tree, parts[0].box, 1, &operator);
	if (found && (operator.flags & MATH_LARGEOP) != 0U) {
		bar = 0;
		gap_over = MATH_UPPER_LIMIT_GAP_MIN;
		rise = MATH_UPPER_LIMIT_BASELINE_RISE_MIN;
		gap_under = MATH_LOWER_LIMIT_GAP_MIN;
		drop = MATH_LOWER_LIMIT_BASELINE_DROP_MIN;
	} else if (stretchy_base) {
		bar = 0;
		gap_over = MATH_STRETCH_STACK_GAP_ABOVE_MIN;
		rise = MATH_STRETCH_STACK_TOP_SHIFT_UP;
		gap_under = MATH_STRETCH_STACK_GAP_BELOW_MIN;
		drop = MATH_STRETCH_STACK_BOTTOM_SHIFT_DOWN;
	}

	/* The base's extent, and the widest of the parts. */
	under = NULL;
	over = NULL;
	if (kind == MATH_UNDER) {
		under = &parts[1];
	} else if (kind == MATH_OVER) {
		over = &parts[1];
	} else {
		under = &parts[1];
		over = &parts[2];
	}
	width = 0;
	for (index = 0; index < count; index++)
		width = layout_math_larger(width, parts[index].width);
	extent->width = width;
	extent->above = parts[0].above;
	extent->below = parts[0].below;

	/* What is under, below the base by the gap, or by the least drop. */
	constant = measure->constant;
	if (under != NULL) {
		gap = constant[gap_under];
		accent = layout_math_true(box, "accentunder");
		if (bar && accent)
			gap = 0;
		shift = layout_math_held((int64_t)parts[0].below + gap + under->above);
		if (!bar)
			shift = layout_math_larger(shift, layout_math_held((int64_t)parts[0].below + constant[drop]));
		layout_math_place(under, (width - under->width) / 2, shift);
		extent->below = layout_math_larger(extent->below, layout_math_held((int64_t)shift + under->below +
		    (bar ? constant[MATH_UNDERBAR_EXTRA_DESCENDER] : 0)));
	}

	/* What is over, above the base by the gap or the least rise; an accent at the accent height. */
	if (over != NULL) {
		gap = constant[gap_over];
		shift = layout_math_held((int64_t)parts[0].above + gap + over->below);
		accent = layout_math_true(box, "accent");
		if (bar && accent)
			shift = layout_math_held((int64_t)layout_math_larger(parts[0].above, constant[MATH_ACCENT_BASE_HEIGHT]) + over->below);
		if (!bar)
			shift = layout_math_larger(shift, layout_math_held((int64_t)parts[0].above + constant[rise]));
		layout_math_place(over, (width - over->width) / 2, -shift);
		extent->above = layout_math_larger(extent->above, layout_math_held((int64_t)shift + over->above +
		    (bar ? constant[MATH_OVERBAR_EXTRA_ASCENDER] : 0)));
	}
	layout_math_place(&parts[0], (width - parts[0].width) / 2, 0);

	/* Succeeded: the limits are placed. */
	return 0;
}

/*
 * Places a base with pairs of scripts after it and, past an mprescripts,
 * before it: every pair goes down and up by the same, the most any asks for.
 */
int
layout_math_multiscripts(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct math_measure *measure,
	struct math_extent *extent)
{
	struct math_part base;
	struct math_part under;
	struct math_part over;
	struct math_part empty;
	const layout_unit *constant;
	struct layout_box *child;
	struct layout_box *first;
	struct layout_box *second;
	layout_unit down;
	layout_unit up;
	layout_unit pair_down;
	layout_unit pair_up;
	layout_unit wide;
	layout_unit x;
	int before;
	int splits;
	int pass;
	int error;

	/* Every child as it is. */
	first = NULL;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->x = 0;
			child->y = 0;
			continue;
		}
		child->math_leading = (unsigned char)(first == NULL);
		if (first == NULL)
			first = child;
		error = layout_math_take(tree, child, measure, &under);
		if (error != 0)
			return error;
	}
	if (first == NULL)
		return 0;

	/* The shifts: a pair of no size's (with no pairs, the room of one), then the most of the pairs'. */
	layout_math_part_of(first, measure, &base);
	memset(&empty, 0, sizeof(empty));
	layout_math_shifts(box, measure, &base, &empty, &empty, &down, &up);
	before = 0;
	for (child = math_next(first); child != NULL; child = math_next(child)) {
		splits = layout_math_splits(child);
		if (splits)
			continue;
		second = math_next(child);
		if (second == NULL)
			break;
		layout_math_part_of(child, measure, &under);
		layout_math_part_of(second, measure, &over);
		layout_math_shifts(box, measure, &base, &under, &over, &pair_down, &pair_up);
		down = layout_math_larger(down, pair_down);
		up = layout_math_larger(up, pair_up);
		child = second;
	}

	/* The pairs before the base (the first pass), the base, then the pairs after it. */
	constant = measure->constant;
	extent->above = base.above;
	extent->below = base.below;
	x = 0;
	for (pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			layout_math_place(&base, x, 0);
			x = layout_math_held((int64_t)x + base.width);
		}
		before = 0;
		for (child = math_next(first); child != NULL; child = math_next(child)) {
			splits = layout_math_splits(child);
			if (splits) {
				before = 1;

				/* The mprescripts itself takes no room, and stands where the base starts. */
				if (pass == 1) {
					layout_math_part_of(child, measure, &under);
					layout_math_place(&under, base.box->x, 0);
				}
				continue;
			}
			second = math_next(child);
			if (second == NULL)
				break;
			layout_math_part_of(child, measure, &under);
			layout_math_part_of(second, measure, &over);
			child = second;
			if (before != (pass == 0))
				continue;

			/* Before the base the space comes first and the pair is flush right, after it the other way. */
			wide = layout_math_larger(under.width, over.width);
			if (before)
				x = layout_math_held((int64_t)x + constant[MATH_SPACE_AFTER_SCRIPT]);
			layout_math_place(&under, before ? layout_math_held((int64_t)x + wide - under.width) : x, down);
			layout_math_place(&over, before ? layout_math_held((int64_t)x + wide - over.width) : x, -up);
			x = layout_math_held((int64_t)x + wide);
			if (!before)
				x = layout_math_held((int64_t)x + constant[MATH_SPACE_AFTER_SCRIPT]);
			extent->above = layout_math_larger(extent->above, layout_math_held((int64_t)up + over.above));
			extent->below = layout_math_larger(extent->below, layout_math_held((int64_t)down + under.below));
		}
	}
	extent->width = x;
	extent->above = layout_math_larger(extent->above, up);
	extent->below = layout_math_larger(extent->below, down);

	/* Succeeded: the scripts are placed. */
	return 0;
}

/* Tells whether a part is an mo (or carries one) of one character that stretches horizontally. */
static int
math_across(
	const struct layout_tree *tree,
	struct layout_box *box,
	struct math_operator *operator)
{
	int found;

	found = layout_math_operator(tree, box, box->math_leading, operator);
	if (!found || operator->code_point == 0)
		return 0;
	return (operator->flags & MATH_STRETCHY) != 0U && (operator->flags & MATH_HORIZONTAL) != 0U;
}

/* Tells whether the operator a box's base carries is stretched by an outer munder, mover or munderover it is the base of. */
static int
math_stretched_outside(
	struct layout_box *box,
	const struct layout_box *core)
{
	struct layout_box *at;
	struct layout_box *carried;
	int kind;

	for (at = box->parent; at != NULL; at = at->parent) {
		carried = layout_math_core(at);
		if (carried != core)
			break;
		kind = layout_math_kind(at);
		if (kind == MATH_UNDER || kind == MATH_OVER || kind == MATH_UNDEROVER)
			return 1;
	}

	/* No outer one. */
	return 0;
}

/* Gives the widest of what stands beside an operator inside a part whose base it is. */
static layout_unit
math_beside(
	const struct layout_box *part,
	const struct layout_box *core)
{
	const struct layout_box *at;
	const struct layout_box *child;
	layout_unit wide;

	wide = 0;
	for (at = core; at != part && at->parent != NULL; at = at->parent) {
		for (child = at->parent->first_child; child != NULL; child = child->next) {
			if (child == at || child->out_of_flow)
				continue;
			wide = layout_math_larger(wide, child->width);
		}
	}
	return wide;
}

/* Gives the next sibling in the flow, or NULL. */
static struct layout_box *
math_next(
	struct layout_box *child)
{
	for (child = child->next; child != NULL && child->out_of_flow; child = child->next)
		;
	return child;
}

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Places in the text of the laid out page, the other way round from the
 * boxes: where a boundary point of the DOM (a node and an offset) is drawn,
 * which boundary point lies under a pixel, and what the rectangles of a part
 * of a text node are.
 *
 * Each fragment of a line knows where its text starts in its text node's data
 * (layout_fragment.source) and how many units of the data it stands for, and a
 * line ended by a forced break knows the box of the break.  So a position in
 * a text node is found by the fragment that holds it, and a position in an
 * element (before or after a <br>, a replaced box, an empty block) by the box
 * itself.  A position that is not drawn (collapsed whitespace, a node of no
 * box) is moved to the nearest one that is.
 */

#include "layout/layout.h"
#include "text/emoji.h"

#include <string.h>

/* An advance past either end of any line, where the point above or below one is taken. */
#define CARET_FAR (1 << 28)

/* Where a search for the line under a point has got to. */
struct caret_best {
	const struct layout_box *block;
	const struct layout_line *line;
	layout_unit vertical;
	layout_unit horizontal;
	int found;
};

static const struct layout_box *caret_box(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node);
static const struct layout_box *caret_letter_rest(const struct layout_box *box);
static size_t caret_block_rects(const struct layout_tree *tree, const struct layout_box *block, const struct dom_node *node, size_t start, size_t end, struct layout_rect *rects, size_t max, size_t first_line, size_t end_line);
static void caret_stand_up(const struct layout_box *block, struct layout_rect *rect);
static void caret_lay_down(const struct layout_box *block, layout_unit *x, layout_unit *y);
static size_t caret_index(const struct dom_node *node);
static size_t caret_text_length(const struct dom_node *node);
static const struct layout_box *caret_block_of(const struct layout_box *box);
static const struct layout_box *caret_block_node(const struct layout_box *box);
static int caret_inside(const struct dom_node *root, const struct layout_box *box);
static int caret_is_text(const struct layout_fragment *fragment);
static int caret_is_atom(const struct layout_fragment *fragment);
static int caret_is_atom_box(const struct layout_box *box);
static layout_unit caret_advance(const struct layout_tree *tree, const struct layout_fragment *fragment, size_t count);
static layout_unit caret_source_advance(const struct layout_tree *tree, const struct layout_fragment *fragment, size_t offset);
static layout_unit caret_part_advance(const struct layout_tree *tree, const struct layout_fragment *fragment, size_t offset);
static layout_unit caret_turn(const struct layout_fragment *fragment, layout_unit advance);
static void caret_origin(const struct layout_box *block, layout_unit *left, layout_unit *top);
static void caret_fragment_rect(const struct layout_box *block, const struct layout_line *line, const struct layout_fragment *fragment, layout_unit advance, struct layout_rect *rect);
static void caret_place(const struct layout_box *block, const struct layout_line *line, const struct layout_fragment *fragment, layout_unit advance, struct layout_rect *rect);
static void caret_upright(const struct layout_box *block, const struct layout_line *line, struct layout_rect *rect);
static void caret_strut_rect(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, layout_unit advance, struct layout_rect *rect);
static const struct layout_fragment *caret_line_edge(const struct layout_line *line, int last);
static void caret_line_end(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, struct layout_rect *rect);
static void caret_line_start(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, struct layout_rect *rect);
static int caret_text_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, size_t offset, struct layout_rect *rect);
static int caret_break_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, int after, struct layout_rect *rect);
static int caret_atom_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, int after, struct layout_rect *rect);
static int caret_empty_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, struct layout_rect *rect);
static int caret_edge_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, int after, struct layout_rect *rect, int depth);
static int caret_line_before(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, struct layout_rect *rect);
static int caret_is_block_stack(const struct layout_box *box);
static const struct layout_box *caret_block_child(const struct layout_box *box, const struct dom_node *root, layout_unit x, layout_unit y);
static const struct layout_box *caret_descend_blocks(const struct layout_box *box, const struct dom_node *root, layout_unit x, layout_unit y);
static void caret_scan(const struct layout_box *box, const struct dom_node *root, layout_unit x, layout_unit y, struct caret_best *best, int depth);
static void caret_nearest(const struct layout_box *block, const struct layout_line **line_out, layout_unit y);
static int caret_pick(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, layout_unit x, struct dom_node **node, size_t *offset);
static int caret_pick_text(const struct layout_tree *tree, const struct layout_fragment *fragment, layout_unit x, struct dom_node **node, size_t *offset);

/* Finds a node's first box: by the caller's finder when it has one, else by searching the tree. */
static const struct layout_box *
caret_box(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node)
{
	if (find != NULL && find->lookup != NULL)
		return find->lookup(find->context, node);
	return layout_box_of(tree, node);
}

/*
 * Finds the text box of the rest of a text whose first letter floats, from the letter's box: the letter is in lines of
 * its own.  NULL for any other box.
 */
static const struct layout_box *
caret_letter_rest(
	const struct layout_box *box)
{
	const struct layout_box *next;

	/* Only a first letter in a box that floats. */
	if (!box->first_letter || box->parent == NULL || box->parent->floating == CSS_FLOAT_NONE)
		return NULL;

	/* The rest comes after that box, maybe in an anonymous block. */
	next = box->parent->next;
	while (next != NULL && next->kind == LAYOUT_ANONYMOUS_BLOCK)
		next = next->first_child;
	if (next == NULL || next->kind != LAYOUT_TEXT || next->node != box->node)
		return NULL;

	/* Succeeded: the rest of the same text. */
	return next;
}

/* Counts the siblings before a node: its index among its parent's children. */
static size_t
caret_index(
	const struct dom_node *node)
{
	const struct dom_node *sibling;
	size_t index;

	index = 0;
	for (sibling = node->previous; sibling != NULL; sibling = sibling->previous)
		index++;
	return index;
}

/* Reports the length of a text node's data in UTF-16 units. */
static size_t
caret_text_length(
	const struct dom_node *node)
{
	return ((const struct dom_character_data *)node)->data.length;
}

/* Finds the block whose lines hold a box's fragments: its nearest ancestor (itself included) that is a block with inline children. */
static const struct layout_box *
caret_block_of(
	const struct layout_box *box)
{
	int depth;

	for (depth = 0; box != NULL && depth < LAYOUT_DEPTH_MAX; depth++) {
		if (box->children_inline && (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK))
			return box;
		box = box->parent;
	}
	return NULL;
}

/* Finds the nearest box of a node at or above a box: an anonymous block stands for its parent's node. */
static const struct layout_box *
caret_block_node(
	const struct layout_box *box)
{
	int depth;

	for (depth = 0; box != NULL && depth < LAYOUT_DEPTH_MAX; depth++) {
		if (box->node != NULL)
			return box;
		box = box->parent;
	}
	return NULL;
}

/* Tells whether a box belongs to the subtree of a root node (any box when the root is NULL). */
static int
caret_inside(
	const struct dom_node *root,
	const struct layout_box *box)
{
	box = caret_block_node(box);
	if (box == NULL)
		return 0;
	if (root == NULL)
		return 1;
	return dom_is_inclusive_ancestor(root, box->node);
}

/* Tells whether a fragment is drawn text of a text node, a place where a caret can stand inside the text. */
static int
caret_is_text(
	const struct layout_fragment *fragment)
{
	if (fragment->box == NULL || fragment->edge != 0)
		return 0;
	if (fragment->box->kind != LAYOUT_TEXT || fragment->box->node == NULL)
		return 0;
	if (fragment->box->node->type != DOM_TEXT)
		return 0;
	return fragment->text != NULL && fragment->source_length != 0;
}

/* Tells whether a fragment is an atomic piece of a line (a replaced box or an inline block). */
static int
caret_is_atom(
	const struct layout_fragment *fragment)
{
	if (fragment->box == NULL || fragment->edge != 0)
		return 0;
	return caret_is_atom_box(fragment->box);
}

/* Tells whether a box is replaced (an image, a control) or atomic (an inline block), which a caret stands before or after but not in. */
static int
caret_is_atom_box(
	const struct layout_box *box)
{
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	return box->replaced || box->kind == LAYOUT_REPLACED || box->atomic;
}

/* Measures how far into a fragment a place in its node's data is drawn: in a word, the units its data before the place became; in a collapsed run of whitespace, none or all of it. */
static layout_unit
caret_source_advance(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	size_t offset)
{
	size_t unit;

	if (offset <= fragment->source)
		return 0;
	if (fragment->unit == SIZE_MAX || offset >= fragment->source + fragment->source_length)
		return fragment->width;
	unit = layout_text_unit(fragment->box, offset);
	if (unit <= fragment->unit)
		return 0;
	return caret_advance(tree, fragment, unit - fragment->unit);
}

/*
 * Measures as caret_source_advance does, but a place inside a ligature is as
 * far across its glyph as the characters before it are of those it covers.
 */
static layout_unit
caret_part_advance(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	size_t offset)
{
	struct text_shape_walk walk;
	struct text_shaped shaped;
	layout_unit before;
	layout_unit after;
	layout_unit advance;
	int64_t across;
	size_t sequence;
	size_t unit;
	size_t count;
	size_t base;
	size_t at;
	int inside;
	int more;
	int kind;

	/* The places at the fragment's ends and before them, as caret_source_advance has them. */
	if (offset <= fragment->source)
		return 0;
	if (fragment->unit == SIZE_MAX || offset >= fragment->source + fragment->source_length)
		return fragment->width;
	unit = layout_text_unit(fragment->box, offset);
	if (unit <= fragment->unit)
		return 0;
	count = unit - fragment->unit;

	/* Looks for a glyph the count is inside of: it starts before the count and covers units past it. */
	inside = 0;
	at = 0;
	base = layout_fragment_shape(&walk, tree->text, fragment);
	for (more = text_shape_next(&walk, &shaped);
	     more > 0 && shaped.offset - base < count;
	     more = text_shape_next(&walk, &shaped)) {
		at = shaped.offset - base;
		if (count < at + shaped.units) {
			inside = 1;
			break;
		}
	}

	/* A place between two glyphs is measured as ever; so is one inside an emoji's sequence, which is not cut. */
	kind = TEXT_EMOJI_NONE;
	if (inside)
		kind = text_emoji_sequence(fragment->text, fragment->length, at, &sequence);
	if (!inside || kind != TEXT_EMOJI_NONE) {
		advance = caret_advance(tree, fragment, count);
		return advance;
	}

	/* The ligature's two sides, and between them an even share for each of its units. */
	before = caret_advance(tree, fragment, at);
	after = caret_advance(tree, fragment, at + shaped.units);
	across = (int64_t)(after - before) * (int64_t)(count - at) / (int64_t)shaped.units;

	/* Succeeded: the place is part of the way across the glyph. */
	return before + (layout_unit)across;
}

/*
 * Tells how far from a fragment's left an advance into its text is drawn: as far as the advance, but from the right
 * in a piece at a right-to-left level, whose characters the paint shows from the right (and whose hanging white
 * space, past its width, is past its left).
 */
static layout_unit
caret_turn(
	const struct layout_fragment *fragment,
	layout_unit advance)
{
	if ((fragment->level & 1) == 0)
		return advance;
	return fragment->width - advance;
}

/*
 * Starts a walk over a fragment's glyphs.  Where the fragment's text is a part
 * of its box's text (a word, or a piece of one cut at a line's end), the walk
 * goes over the box's text from there, so that an Arabic letter takes the form
 * its neighbours in the box give it, as the line breaking measured it; else
 * over the fragment's text.  Returns the unit the walk's offsets are counted
 * from.
 */
size_t
layout_fragment_shape(
	struct text_shape_walk *walk,
	struct text_system *system,
	const struct layout_fragment *fragment)
{
	const struct layout_box *box;
	const uint16_t *text;
	size_t length;
	size_t base;
	unsigned joins;

	/* The fragment's own text, unless it lies where the box's text has it. */
	box = fragment->box;
	text = fragment->text;
	length = fragment->length;
	base = 0;
	if (fragment->unit != SIZE_MAX &&
	    box->text != NULL &&
	    fragment->unit <= box->text_length &&
	    fragment->length <= box->text_length - fragment->unit &&
	    fragment->text == box->text + fragment->unit) {
		text = box->text;
		length = box->text_length;
		base = fragment->unit;
	}
	joins = layout_shape_joins(layout_letter_spacing(fragment->box->style), layout_stands_upright(fragment->box));
	text_shape_begin(walk, system, &fragment->font, text, length, base, base + fragment->length, joins);
	walk->beside = fragment->beside;
	return base;
}

/* Measures the advance of the first count units of a fragment's text as the paint places them (a tab as eight spaces). */
static layout_unit
caret_advance(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	size_t count)
{
	struct text_glyph glyph;
	struct text_shape_walk walk;
	struct text_shaped shaped;
	layout_unit pen;
	layout_unit letter;
	layout_unit word;
	size_t sequence;
	size_t base;
	size_t offset;
	int kind;
	int more;

	letter = layout_letter_spacing(fragment->box->style);
	word = layout_word_spacing(fragment->box->style);
	pen = 0;
	if (count > fragment->length)
		count = fragment->length;

	/*
	 * Adds up the glyphs that start before the count (a ligature is one glyph,
	 * at its first unit); a count inside an emoji's sequence is at the
	 * sequence's left.
	 */
	base = layout_fragment_shape(&walk, tree->text, fragment);
	for (more = text_shape_next(&walk, &shaped);
	     more > 0 && shaped.offset - base < count;
	     more = text_shape_next(&walk, &shaped)) {
		/* A sequence the count is inside of, drawn by one picture or several, is not passed. */
		if (shaped.starts) {
			offset = shaped.offset - base;
			kind = text_emoji_sequence(fragment->text, fragment->length, offset, &sequence);
			if (kind != TEXT_EMOJI_NONE && offset + sequence > count)
				break;
		}

		/* Each cluster begun before the count is followed by the letter-spacing (a ligature is one cluster). */
		if (shaped.starts)
			pen += layout_letter_after(letter, shaped.code_point);
		if (shaped.code_point == 0x09U) {
			/* A preserved tab is a fragment of its own, as wide as the line made it. */
			if (fragment->length == shaped.units)
				pen = fragment->width;
			else if (text_glyph(tree->text, &fragment->font, 0x20U, 0, &glyph) == 0)
				pen += layout_glyph_advance(tree->text, fragment->box, &fragment->font, 0x20U, &glyph) * 8;
			continue;
		}
		if (text_shaped_glyph(&walk, &shaped, &glyph) == 0)
			pen += layout_glyph_advance(tree->text, fragment->box, &fragment->font, shaped.code_point, &glyph);
		if (layout_word_separator(shaped.code_point))
			pen += word;
	}
	return pen;
}

/* Gives the origin a block's lines are placed from: its content box's top left. */
static void
caret_origin(
	const struct layout_box *block,
	layout_unit *left,
	layout_unit *top)
{
	*left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	*top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
}

/* Makes a rectangle of no width at an advance into a fragment, as tall as the fragment's font; a vertical block's is measured lying down. */
static void
caret_fragment_rect(
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	layout_unit advance,
	struct layout_rect *rect)
{
	layout_unit left;
	layout_unit top;

	caret_origin(block, &left, &top);
	rect->x = left + line->left + fragment->x + advance;
	rect->y = top + line->y + line->baseline + fragment->shift - fragment->ascent;
	rect->width = 0;
	rect->height = fragment->ascent + fragment->descent;
}

/* Makes the caret's rectangle at an advance into a fragment, where it is drawn: no width, or in a vertical line no height. */
static void
caret_place(
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	layout_unit advance,
	struct layout_rect *rect)
{
	caret_fragment_rect(block, line, fragment, advance, rect);
	caret_upright(block, line, rect);
}

/* Turns a caret's rectangle measured lying down to where a vertical block's line is drawn; one of a horizontal block stays. */
static void
caret_upright(
	const struct layout_box *block,
	const struct layout_line *line,
	struct layout_rect *rect)
{
	layout_unit left;
	layout_unit top;

	/* Horizontal lines are drawn as they are measured. */
	if (!block->vertical_inline)
		return;

	/* The line's ascent is toward the right of its band, but in sideways-lr. */
	caret_origin(block, &left, &top);
	if (block->vertical_inline == 1)
		rect->y = 2 * (top + line->y) + line->height - rect->y - rect->height;
	caret_stand_up(block, rect);
}

/* Makes the caret's rectangle at an advance into a line that has no fragment to take the height from: as tall as the block's font. */
static void
caret_strut_rect(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	layout_unit advance,
	struct layout_rect *rect)
{
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit left;
	layout_unit top;

	caret_origin(block, &left, &top);
	layout_strut(tree, block->style, &ascent, &descent, &above);
	rect->x = left + line->left + advance;
	rect->y = top + line->y + line->baseline - ascent;
	rect->width = 0;
	rect->height = ascent + descent;
	caret_upright(block, line, rect);
}

/*
 * Finds the piece of text or the atom a line begins with, or ends with, in
 * the order of the text, or NULL when it has none.  The fragments are in the
 * order they are shown from the left: from each level down, the ones of the
 * levels above it stand there as one, the other way round at an odd level.
 */
static const struct layout_fragment *
caret_line_edge(
	const struct layout_line *line,
	int last)
{
	const struct layout_fragment *fragment;
	const struct layout_fragment *edge;
	size_t from;
	size_t to;
	size_t index;
	size_t item;
	unsigned level;
	int at_left;
	int content;

	/* One level more each time, in the run that stands at the edge of the one before. */
	from = 0;
	to = line->fragment_count;
	for (level = 0;; level++) {
		at_left = !last;
		if ((level & 1U) != 0)
			at_left = last;

		/* From the edge, past a piece that is no content: the first one there, and how far its run above this level goes. */
		edge = NULL;
		for (item = from; item < to; item++) {
			index = item;
			if (!at_left)
				index = from + to - 1U - item;
			fragment = &line->fragments[index];
			content = caret_is_text(fragment) || caret_is_atom(fragment);
			if (!content)
				continue;
			if (edge == NULL)
				edge = fragment;
			if (fragment->level <= level)
				break;
		}
		if (edge == NULL || edge->level <= level)
			return edge;

		/* That run is the part looked in at the next level. */
		if (at_left)
			to = item;
		else
			from = from + to - item;
	}
}

/* Makes the caret's rectangle at the end of a line's content (where a forced break ends the line). */
static void
caret_line_end(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	struct layout_rect *rect)
{
	const struct layout_fragment *fragment;

	/* After the last of its content, in the order of the text, or where its text would begin. */
	fragment = caret_line_edge(line, 1);
	if (fragment == NULL) {
		caret_strut_rect(tree, block, line, 0, rect);
		return;
	}
	caret_place(block, line, fragment, caret_turn(fragment, fragment->width), rect);
}

/* Makes the caret's rectangle at the start of a line's content. */
static void
caret_line_start(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	struct layout_rect *rect)
{
	const struct layout_fragment *fragment;

	/* Before the first of its content, in the order of the text, or where its text would begin. */
	fragment = caret_line_edge(line, 0);
	if (fragment == NULL) {
		caret_strut_rect(tree, block, line, 0, rect);
		return;
	}
	caret_place(block, line, fragment, caret_turn(fragment, 0), rect);
}

/*
 * Finds the caret's rectangle at an offset of a text node: on the fragment
 * whose text holds the offset, else at the end of the last fragment before
 * it, else at the start of the first one after it.  A preserved line feed
 * ends its line, so the offset of it is at the line's end and the offset
 * after it at the next line's start.  Returns 0 when the text is not drawn.
 */
static int
caret_text_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	size_t offset,
	struct layout_rect *rect)
{
	const struct layout_box *text_box;
	const struct layout_box *rest;
	const struct layout_box *block;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_fragment *before;
	const struct layout_fragment *after;
	const struct layout_line *before_line;
	const struct layout_line *after_line;
	layout_unit advance;
	size_t index;
	size_t item;

	text_box = caret_box(tree, find, node);
	if (text_box == NULL || text_box->kind != LAYOUT_TEXT)
		return 0;

	/* Past a floating first letter, the place is in the lines of the rest. */
	rest = caret_letter_rest(text_box);
	if (rest != NULL && offset > text_box->text_source + text_box->text_length)
		text_box = rest;
	block = caret_block_of(text_box);
	if (block == NULL)
		return 0;

	/* The fragment that holds the offset, else the nearest ones around it. */
	before = NULL;
	before_line = NULL;
	after = NULL;
	after_line = NULL;
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (!caret_is_text(fragment) || fragment->box->node != node)
				continue;

			/* Within a word the advance of the units before the offset, within a collapsed run of spaces none or all of it. */
			if (offset >= fragment->source && offset < fragment->source + fragment->source_length) {
				advance = caret_turn(fragment, caret_source_advance(tree, fragment, offset));
				caret_place(block, line, fragment, advance, rect);
				return 1;
			}

			/* The nearest in the text, not on the line, whose pieces a right-to-left run puts the other way round. */
			if (fragment->source + fragment->source_length <= offset) {
				if (before == NULL || fragment->source >= before->source) {
					before = fragment;
					before_line = line;
				}
			} else if (after == NULL || fragment->source < after->source) {
				after = fragment;
				after_line = line;
			}
		}

		/* A preserved line feed of this text: before it is the line's end, after it the next line's start. */
		if (line->break_box != NULL && line->break_box->kind == LAYOUT_TEXT && line->break_box->node == node) {
			if (offset == line->break_source) {
				caret_line_end(tree, block, line, rect);
				return 1;
			}
			if (offset == line->break_source + 1U && index + 1U < block->line_count) {
				caret_line_start(tree, block, &block->lines[index + 1U], rect);
				return 1;
			}
		}
	}

	/* The end of the text before the offset, else the start of the text after it. */
	if (before != NULL) {
		caret_place(block, before_line, before, caret_turn(before, before->width), rect);
		return 1;
	}
	if (after != NULL) {
		caret_place(block, after_line, after, caret_turn(after, 0), rect);
		return 1;
	}
	return 0;
}

/* Finds the caret's rectangle before or after a <br>: at the end of the line it ends, or at the start of the next. */
static int
caret_break_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	int after,
	struct layout_rect *rect)
{
	const struct layout_box *box;
	const struct layout_box *block;
	size_t index;

	box = caret_box(tree, find, node);
	if (box == NULL || box->kind != LAYOUT_LINE_BREAK)
		return 0;
	block = caret_block_of(box);
	if (block == NULL)
		return 0;
	for (index = 0; index < block->line_count; index++) {
		if (block->lines[index].break_box != box)
			continue;
		if (after && index + 1U < block->line_count)
			caret_line_start(tree, block, &block->lines[index + 1U], rect);
		else
			caret_line_end(tree, block, &block->lines[index], rect);
		return 1;
	}
	return 0;
}

/* Finds the caret's rectangle before or after a replaced or atomic box: at its left or right edge (right or left at a right-to-left level), as tall as its box. */
static int
caret_atom_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	int after,
	struct layout_rect *rect)
{
	const struct layout_box *box;
	const struct layout_box *block;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit left;
	layout_unit top;
	size_t index;
	size_t item;
	int start;
	int over;

	box = caret_box(tree, find, node);
	if (box == NULL)
		return 0;

	/* Among a line's content it is a fragment of the line, whose margin box the fragment is. */
	block = NULL;
	if (box->parent != NULL && box->parent->children_inline && !box->floating && !box->out_of_flow)
		block = box->parent;
	if (block != NULL) {
		/* The sides its line starts at and its ascent is toward; the others are across from them. */
		start = CSS_LEFT;
		over = CSS_TOP;
		if (block->vertical_inline) {
			start = block->vertical_inline == 2 ? CSS_BOTTOM : CSS_TOP;
			over = block->vertical_inline == 2 ? CSS_LEFT : CSS_RIGHT;
		}

		/* The line that has it. */
		caret_origin(block, &left, &top);
		for (index = 0; index < block->line_count; index++) {
			line = &block->lines[index];
			for (item = 0; item < line->fragment_count; item++) {
				fragment = &line->fragments[item];
				if (fragment->box != box || fragment->edge != 0)
					continue;
				rect->x = left + line->left + fragment->x + box->margin[start];
				if (after != ((fragment->level & 1) != 0))
					rect->x += fragment->width - box->margin[start] - box->margin[(start + 2) % 4];
				rect->y = top + line->y + line->baseline + fragment->shift - fragment->ascent + box->margin[over];
				rect->width = 0;
				rect->height = fragment->ascent + fragment->descent - box->margin[over] - box->margin[(over + 2) % 4];
				caret_upright(block, line, rect);
				return 1;
			}
		}
	}

	/* Otherwise it stands as a block, and its border box is its place. */
	rect->x = box->x;
	if (after)
		rect->x += box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	rect->y = box->y;
	rect->width = 0;
	rect->height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	return 1;
}

/* Finds the caret's rectangle in a block that draws nothing: at the start of its content box's first line, as tall as its font. */
static int
caret_empty_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	struct layout_rect *rect)
{
	const struct layout_box *box;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit left;
	layout_unit top;

	if (node->type != DOM_ELEMENT)
		return 0;
	box = caret_box(tree, find, node);
	if (box == NULL || (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK))
		return 0;
	caret_origin(box, &left, &top);
	layout_strut(tree, box->style, &ascent, &descent, &above);
	rect->x = left;
	rect->y = top + above - ascent;
	rect->width = 0;
	rect->height = ascent + descent;
	if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		return 1;

	/* A vertical block's first line is at its right or its left edge, and sideways-lr's starts at the bottom. */
	rect->x = left + above - ascent;
	if (box->style->writing_mode == CSS_WRITING_VERTICAL_RL)
		rect->x = left + box->width - above - descent;
	rect->y = top;
	if (box->style->writing_mode == CSS_WRITING_VERTICAL_LR && box->style->writing_sideways == 1)
		rect->y = top + box->height;
	rect->width = ascent + descent;
	rect->height = 0;
	return 1;
}

/*
 * Finds the caret's rectangle at the start (after is 0) or the end of a node,
 * in the first descendant that is drawn: a text's first or last unit, a
 * line break, a replaced box's edge.  Returns 0 when nothing in the node is.
 */
static int
caret_edge_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	int after,
	struct layout_rect *rect,
	int depth)
{
	const struct dom_node *child;
	const struct dom_element *element;
	const struct layout_box *box;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (node->type == DOM_TEXT)
		return caret_text_rect(tree, find, node, after ? caret_text_length(node) : 0, rect);
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BR)
		return caret_break_rect(tree, find, node, after, rect);

	/* A replaced or atomic box is not entered. */
	box = caret_box(tree, find, node);
	if (box != NULL && caret_is_atom_box(box))
		return caret_atom_rect(tree, find, node, after, rect);

	/* The first (or last) child that is drawn. */
	if (!after) {
		for (child = node->first_child; child != NULL; child = child->next) {
			if (caret_edge_rect(tree, find, child, 0, rect, depth + 1))
				return 1;
		}
	} else {
		for (child = node->last_child; child != NULL; child = child->previous) {
			if (caret_edge_rect(tree, find, child, 1, rect, depth + 1))
				return 1;
		}
	}

	/* A block with nothing drawn in it has its own place. */
	return caret_empty_rect(tree, find, node, rect);
}

/*
 * Finds the caret's rectangle before a node where a line ends and a block
 * starts: the place after what the line holds is on that line, not in the
 * block.  Returns 0 where the node does not start a block, where no line is
 * before it, and where a line break has already ended that line.
 */
static int
caret_line_before(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	struct layout_rect *rect)
{
	const struct dom_node *before;
	const struct dom_node *after;
	const struct dom_node *last;
	const struct dom_element *element;
	const struct layout_box *box;
	struct layout_rect drawn;

	/* What comes next: the first box that is not white space drawn as nothing. */
	box = NULL;
	for (after = node; after != NULL; after = after->next) {
		box = caret_box(tree, find, after);
		if (box == NULL)
			continue;
		if (after->type != DOM_TEXT || caret_text_rect(tree, find, after, 0, &drawn))
			break;
	}
	if (after == NULL || box->parent == NULL || box->parent->children_inline || box->floating || box->out_of_flow)
		return 0;

	/* What came before it, in the same way. */
	for (before = node->previous; before != NULL; before = before->previous) {
		box = caret_box(tree, find, before);
		if (box == NULL || box->floating || box->out_of_flow)
			continue;
		if (before->type != DOM_TEXT || caret_text_rect(tree, find, before, 0, &drawn))
			break;
	}
	if (before == NULL || box->parent == NULL || !box->parent->children_inline)
		return 0;

	/* After a line break the place is the next line's. */
	last = before;
	while (last->type == DOM_ELEMENT && last->last_child != NULL)
		last = last->last_child;
	if (last->type == DOM_ELEMENT) {
		element = (const struct dom_element *)last;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BR)
			return 0;
	}
	return caret_edge_rect(tree, find, before, 1, rect, 0);
}

/*
 * Finds the caret's rectangle (zero wide, or in a vertical line zero tall)
 * at a boundary point, in layout units from the document's top left.  A text node's offset is the unit's
 * place in the text; an element's offset is between its children, which is
 * the start of the child at the offset, else the end of the one before it,
 * else the element's own place when it draws nothing.  What is not drawn is
 * moved to the nearest position that is.  Returns 0 when the page has none.
 */
int
layout_caret_rect(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	size_t offset,
	struct layout_rect *rect)
{
	const struct dom_node *child;
	const struct dom_node *skip;
	size_t index;
	int depth;

	memset(rect, 0, sizeof(*rect));
	if (tree->root == NULL)
		return 0;

	/* A text node's offset is a place in its text; a text that is not drawn is the place between its siblings. */
	if (node->type == DOM_TEXT) {
		if (caret_text_rect(tree, find, node, offset, rect))
			return 1;
		if (node->parent == NULL)
			return 0;
		offset = caret_index(node) + (offset > 0 ? 1U : 0U);
		node = node->parent;
	}

	/* The point between the children of the node, then between the node and its siblings, and so on up. */
	skip = NULL;
	for (depth = 0; node != NULL && depth < LAYOUT_DEPTH_MAX; depth++) {
		child = node->first_child;
		for (index = 0; child != NULL && index < offset; index++)
			child = child->next;

		/* The end of the line before a block. */
		if (child != NULL && child != skip && caret_line_before(tree, find, child, rect))
			return 1;

		/* The children from the offset on, from their start. */
		while (child != NULL) {
			if (child != skip && caret_edge_rect(tree, find, child, 0, rect, 0))
				return 1;
			child = child->next;
		}

		/* The children before the offset, from the one nearest, from its end. */
		child = node->first_child;
		for (index = 0; child != NULL && index < offset; index++)
			child = child->next;
		child = child != NULL ? child->previous : node->last_child;
		while (child != NULL) {
			if (child != skip && caret_edge_rect(tree, find, child, 1, rect, 0))
				return 1;
			child = child->previous;
		}

		/* A block that draws nothing is its own place. */
		if (caret_empty_rect(tree, find, node, rect))
			return 1;

		/* Nothing near is drawn: the place between the node and its siblings. */
		skip = node;
		offset = caret_index(node);
		node = node->parent;
	}
	return 0;
}

/* Lists the rectangles of the part [start, end) of a text node's data, one for each line (the union of that line's fragments' parts). */
size_t
layout_text_rects(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	size_t start,
	size_t end,
	struct layout_rect *rects,
	size_t max)
{
	/* Every line of the block is looked at: the caller does not know which of them hold the text. */
	return layout_text_rects_in(tree, find, node, start, end, rects, max, 0, SIZE_MAX);
}

/*
 * Lists those rectangles, looking only at the block's lines [first_line, end_line).
 *
 * The range must hold every line that has a piece of the text; a wider one
 * gives the same rectangles.
 */
size_t
layout_text_rects_in(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	size_t start,
	size_t end,
	struct layout_rect *rects,
	size_t max,
	size_t first_line,
	size_t end_line)
{
	const struct layout_box *text_box;
	const struct layout_box *rest;
	size_t count;

	/* The text's lines. */
	if (tree->root == NULL || node->type != DOM_TEXT || start >= end)
		return 0;
	text_box = caret_box(tree, find, node);
	if (text_box == NULL || text_box->kind != LAYOUT_TEXT)
		return 0;
	count = caret_block_rects(tree, caret_block_of(text_box), node, start, end, rects, max, first_line, end_line);

	/* A first letter that floats is in lines of its own: those of the rest follow. */
	rest = caret_letter_rest(text_box);
	if (rest != NULL)
		count += caret_block_rects(tree, caret_block_of(rest), node, start, end, rects + count, max - count, first_line, end_line);

	/* Succeeded: the rectangles of the lines. */
	return count;
}

/* Lists the rectangles of a part of a text node's data on the lines of one block (none for NULL), as layout_text_rects_in does. */
static size_t
caret_block_rects(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct dom_node *node,
	size_t start,
	size_t end,
	struct layout_rect *rects,
	size_t max,
	size_t first_line,
	size_t end_line)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	struct layout_rect piece;
	struct layout_rect line_rect;
	layout_unit from;
	layout_unit to;
	layout_unit turned;
	layout_unit right;
	layout_unit bottom;
	layout_unit pushed;
	layout_unit pulled;
	size_t count;
	size_t index;
	size_t item;
	int found;

	/* The block whose lines hold the text. */
	count = 0;
	if (block == NULL)
		return 0;

	/* Each line of the range. */
	for (index = first_line; index < block->line_count && index < end_line && count < max; index++) {
		line = &block->lines[index];
		found = 0;
		memset(&line_rect, 0, sizeof(line_rect));

		/*
		 * The white space hanging past the line's end covers its whole width: what hangs up to a fragment (to its
		 * left, itself included) pushes it right, and what hangs from it on in a right-to-left run (to its right)
		 * pulls it left; the fragment's own hang is counted once, so it comes off.
		 */
		pushed = 0;
		pulled = 0;
		for (item = 0; item < line->fragment_count; item++) {
			if ((line->fragments[item].level & 1) != 0)
				pulled += line->fragments[item].hang;
		}
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if ((fragment->level & 1) != 0)
				pulled -= fragment->hang;
			else
				pushed += fragment->hang;
			if (!caret_is_text(fragment) || fragment->box->node != node)
				continue;
			if (start >= fragment->source + fragment->source_length || end <= fragment->source)
				continue;

			/* The part of the fragment: all of it, or from and to the units of the range inside it. */
			from = 0;
			to = fragment->width + fragment->hang;
			if (fragment->unit != SIZE_MAX) {
				if (start > fragment->source)
					from = caret_source_advance(tree, fragment, start);
				if (end < fragment->source + fragment->source_length)
					to = caret_source_advance(tree, fragment, end);
			}

			/* At a right-to-left level the part runs from the right, from the hanging white space's left on. */
			if ((fragment->level & 1) != 0) {
				turned = fragment->hang + caret_turn(fragment, to);
				to = fragment->hang + caret_turn(fragment, from);
				from = turned;
			}
			caret_fragment_rect(block, line, fragment, from + pushed - pulled - fragment->hang, &piece);
			piece.width = to - from;

			/* A vertical line is measured lying down, across its band from the left: its ascent is toward the right, but in sideways-lr. */
			if (block->vertical_inline == 1)
				piece.y += line->height - 2 * (line->baseline + fragment->shift) + fragment->ascent - fragment->descent;

			/* The union with the line's other parts. */
			if (!found) {
				line_rect = piece;
				found = 1;
				continue;
			}
			right = line_rect.x + line_rect.width;
			bottom = line_rect.y + line_rect.height;
			if (piece.x + piece.width > right)
				right = piece.x + piece.width;
			if (piece.y + piece.height > bottom)
				bottom = piece.y + piece.height;
			if (piece.x < line_rect.x)
				line_rect.x = piece.x;
			if (piece.y < line_rect.y)
				line_rect.y = piece.y;
			line_rect.width = right - line_rect.x;
			line_rect.height = bottom - line_rect.y;
		}
		if (found) {
			if (block->vertical_inline)
				caret_stand_up(block, &line_rect);
			rects[count] = line_rect;
			count++;
		}
	}
	return count;
}

/* Turns a rectangle of a vertical block's line, measured lying down from the content box's corner, to where it is drawn: down the line's band, or up it (sideways-lr). */
static void
caret_stand_up(
	const struct layout_box *block,
	struct layout_rect *rect)
{
	layout_unit left;
	layout_unit top;
	layout_unit along;
	layout_unit length;

	caret_origin(block, &left, &top);
	along = rect->x - left;
	length = rect->width;
	if (block->vertical_inline == 2)
		along = block->height - along - length;
	rect->x = left + rect->y - top;
	rect->y = top + along;
	rect->width = rect->height;
	rect->height = length;
}

/*
 * Turns a point of the page to the measure of a vertical block's lines, the other way from caret_stand_up: along the
 * line in x and across the lines in y, both from the content box's corner.  A horizontal block's point stays.
 */
static void
caret_lay_down(
	const struct layout_box *block,
	layout_unit *x,
	layout_unit *y)
{
	layout_unit left;
	layout_unit top;
	layout_unit along;
	layout_unit across;

	/* Horizontal lines are measured as they are drawn. */
	if (!block->vertical_inline)
		return;

	/* Down the line, or up it (sideways-lr), and across the lines from the left. */
	caret_origin(block, &left, &top);
	along = *y - top;
	if (block->vertical_inline == 2)
		along = block->height - along;
	across = *x - left;
	*x = left + along;
	*y = top + across;
}

/*
 * Tells which part of a fragment the units [start, end) of its text node's
 * data cover, as distances from the fragment's left (its start in a vertical
 * line): all of it for a collapsed run of white space, and never the white
 * space hanging past the line's end.  A ligature is cut evenly between the
 * characters it covers.
 */
void
layout_fragment_part(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	size_t start,
	size_t end,
	layout_unit *from,
	layout_unit *to)
{
	layout_unit turned;

	/* All of it, or from and to the units of the range inside it (a clipped piece is no wider than its width). */
	*from = 0;
	*to = fragment->width;
	if (fragment->unit != SIZE_MAX) {
		if (start > fragment->source)
			*from = caret_part_advance(tree, fragment, start);
		if (end < fragment->source + fragment->source_length)
			*to = caret_part_advance(tree, fragment, end);
	}
	if (*from > fragment->width)
		*from = fragment->width;
	if (*to > fragment->width)
		*to = fragment->width;

	/* At a right-to-left level the part runs from the right. */
	if ((fragment->level & 1) != 0) {
		turned = caret_turn(fragment, *to);
		*to = caret_turn(fragment, *from);
		*from = turned;
	}
}

/*
 * Finds how far down the glyphs of the line above reach, for a rectangle of a
 * text node's line (one layout_text_rects gives).  Returns 0 when it is on the
 * block's first line, or the line above has no text.
 */
int
layout_line_above_reach(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_node *node,
	const struct layout_rect *rect,
	layout_unit *reach)
{
	const struct layout_box *text_box;
	const struct layout_box *block;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit left;
	layout_unit top;
	layout_unit middle;
	layout_unit bottom;
	size_t index;
	size_t item;
	int text;
	int found;

	/* The block of the node's text. */
	if (tree->root == NULL || node->type != DOM_TEXT)
		return 0;

	/* Its box, one of text. */
	text_box = caret_box(tree, find, node);
	if (text_box == NULL || text_box->kind != LAYOUT_TEXT)
		return 0;

	/* The block that lays it out, in horizontal lines. */
	block = caret_block_of(text_box);
	if (block == NULL || block->vertical_inline)
		return 0;

	/* Where the block stands. */
	caret_origin(block, &left, &top);

	/* The line whose band holds the rectangle's middle. */
	middle = rect->y + rect->height / 2;
	for (index = 1; index < block->line_count; index++) {
		line = &block->lines[index];

		/* The bands follow one another without overlap. */
		if (middle >= top + line->y && middle < top + line->y + line->height)
			break;
	}

	/* The first line, or none, has no line above. */
	if (index >= block->line_count)
		return 0;

	/* The lowest of the glyphs of the line above. */
	line = &block->lines[index - 1U];
	found = 0;
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];

		/* Only text has glyphs. */
		text = caret_is_text(fragment);
		if (!text)
			continue;

		/* The lowest of them so far. */
		bottom = top + line->y + line->baseline + fragment->shift + fragment->descent;
		if (!found || bottom > *reach)
			*reach = bottom;

		/* The line above has a glyph. */
		found = 1;
	}

	/* Succeeded: whether the line above has any. */
	return found;
}

/* Finds the line of a block whose band is nearest a y (the one holding it, when one does). */
static void
caret_nearest(
	const struct layout_box *block,
	const struct layout_line **line_out,
	layout_unit y)
{
	const struct layout_line *line;
	const struct layout_line *best;
	layout_unit top;
	layout_unit left;
	layout_unit distance;
	layout_unit best_distance;
	size_t index;

	caret_origin(block, &left, &top);
	best = NULL;
	best_distance = 0;
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		if (y < top + line->y)
			distance = top + line->y - y;
		else if (y >= top + line->y + line->height)
			distance = y - (top + line->y + line->height) + 1;
		else
			distance = 0;
		if (best == NULL || distance < best_distance) {
			best = line;
			best_distance = distance;
		}
	}
	*line_out = best;
}

/* Reports whether a box stacks its in-flow block children along its block-progression axis. */
static int
caret_is_block_stack(
	const struct layout_box *box)
{
	int display;

	/* Only a non-inline block box with children can stack block children. */
	if (box == NULL || box->children_inline || box->first_child == NULL)
		return 0;

	/* Rejects boxes that are not block containers. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;

	/* Anonymous blocks with no style still stack block children vertically. */
	if (box->style == NULL)
		return 1;

	/* Multi-column containers lay children across columns rather than a single stack. */
	if (box->style->multicol_count > 1 || box->style->multicol_width > 0.0f)
		return 0;

	/* Restricts the stack rule to block containers, leaving flex, grid, and table layouts unchanged. */
	display = box->style->display;
	if (display == CSS_DISPLAY_BLOCK ||
	    display == CSS_DISPLAY_INLINE_BLOCK ||
	    display == CSS_DISPLAY_LIST_ITEM ||
	    display == CSS_DISPLAY_TABLE_CELL ||
	    display == CSS_DISPLAY_TABLE_CAPTION)
		return 1;

	/* Not a stacked block container. */
	return 0;
}

/* Picks the in-flow child block that holds or follows a point along the container's block-progression direction. */
static const struct layout_box *
caret_block_child(
	const struct layout_box *box,
	const struct dom_node *root,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *child;
	const struct layout_box *last;
	layout_unit extent;
	int writing_mode;
	int inside;

	/* Reads the block-progression axis from the container's writing mode. */
	writing_mode = CSS_WRITING_HORIZONTAL_TB;
	if (box->style != NULL)
		writing_mode = box->style->writing_mode;

	/* Walks in-flow children in document order to find the first whose block-end edge lies past the point. */
	last = NULL;
	for (child = box->first_child; child != NULL; child = child->next) {
		/* Ignores out-of-flow and floated children so margin clicks follow the main block flow. */
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;

		/* Ignores children outside the requested selection root. */
		inside = caret_inside(root, child);
		if (!inside)
			continue;

		/* Measures the child's border-box size along the block-progression axis. */
		if (writing_mode == CSS_WRITING_HORIZONTAL_TB) {
			extent = child->border[CSS_TOP] + child->padding[CSS_TOP] +
			    child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
		} else {
			extent = child->border[CSS_LEFT] + child->padding[CSS_LEFT] +
			    child->width + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
		}

		/* Skips empty zero-extent boxes so a collapsed spacer does not capture the caret. */
		if (extent <= 0 && child->line_count == 0 && child->first_child == NULL)
			continue;

		/* Remembers the last eligible in-flow child in case the point lies past all children. */
		last = child;

		/* Selects the first child whose block-end edge has not been passed by the point. */
		if (writing_mode == CSS_WRITING_HORIZONTAL_TB) {
			if (child->y + extent > y)
				return child;
		} else if (writing_mode == CSS_WRITING_VERTICAL_LR) {
			if (child->x + extent > x)
				return child;
		} else if (child->x < x) {
			return child;
		}
	}

	/* Succeeded: returns the last eligible child when the point is past all of them, or NULL if none exist. */
	return last;
}

/* Descends through nested stacked block containers to the child block owning the point or the margin before it. */
static const struct layout_box *
caret_descend_blocks(
	const struct layout_box *box,
	const struct dom_node *root,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *current;
	const struct layout_box *next;
	int stack;
	int depth;

	/* Walks down nested block stacks until reaching an inline-holding, empty, or non-stack box. */
	current = box;
	for (depth = 0; depth < LAYOUT_DEPTH_MAX; depth++) {
		stack = caret_is_block_stack(current);
		if (!stack)
			break;

		next = caret_block_child(current, root, x, y);
		if (next == NULL)
			break;

		current = next;
	}

	/* Reports NULL when no descent took place. */
	if (current == box)
		return NULL;

	/* Succeeded: returns the descendant block chosen along the block-progression axis. */
	return current;
}

/* Walks the boxes for the line nearest a point, in the blocks inside the root: the one by the distance across the line, then along it. */
static void
caret_scan(
	const struct layout_box *box,
	const struct dom_node *root,
	layout_unit x,
	layout_unit y,
	struct caret_best *best,
	int depth)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit left;
	layout_unit top;
	layout_unit length;
	layout_unit along;
	layout_unit across;
	layout_unit vertical;
	layout_unit horizontal;
	size_t index;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	if (box->children_inline && box->line_count != 0 && caret_inside(root, box)) {
		/* The point measured as the box's lines are, and how long they are. */
		along = x;
		across = y;
		caret_lay_down(box, &along, &across);
		caret_origin(box, &left, &top);
		length = box->vertical_inline ? box->height : box->width;

		/* How far the point is past the ends of the lines, then across from each. */
		if (along < left)
			horizontal = left - along;
		else if (along >= left + length)
			horizontal = along - (left + length) + 1;
		else
			horizontal = 0;
		for (index = 0; index < box->line_count; index++) {
			line = &box->lines[index];
			if (across < top + line->y)
				vertical = top + line->y - across;
			else if (across >= top + line->y + line->height)
				vertical = across - (top + line->y + line->height) + 1;
			else
				vertical = 0;
			if (!best->found || vertical < best->vertical || (vertical == best->vertical && horizontal < best->horizontal)) {
				best->block = box;
				best->line = line;
				best->vertical = vertical;
				best->horizontal = horizontal;
				best->found = 1;
			}
		}
	}
	for (child = box->first_child; child != NULL; child = child->next)
		caret_scan(child, root, x, y, best, depth + 1);
}

/* Finds the boundary point in a text fragment nearest an x (from the line's start): the unit boundary whose place is closest. */
static int
caret_pick_text(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	layout_unit x,
	struct dom_node **node,
	size_t *offset)
{
	struct text_glyph glyph;
	struct text_shape_walk walk;
	struct text_shaped shaped;
	layout_unit pen;
	layout_unit advance;
	layout_unit letter;
	layout_unit word;
	size_t position;
	size_t covered;
	size_t base;
	int more;

	*node = fragment->box->node;

	/* At a right-to-left level the characters show from the right: the point is as far into the text from there. */
	x = fragment->x + caret_turn(fragment, x - fragment->x);

	/* Before the fragment's text, or past it. */
	if (x <= fragment->x) {
		*offset = fragment->source;
		return 1;
	}
	if (x >= fragment->x + fragment->width) {
		*offset = fragment->source + fragment->source_length;
		return 1;
	}

	/*
	 * The boundary before the first cluster whose middle the point has not passed (a cluster's first glyph holds the
	 * letter-spacing after it, and a caret never stands inside one).
	 */
	letter = layout_letter_spacing(fragment->box->style);
	word = layout_word_spacing(fragment->box->style);
	pen = 0;
	position = 0;
	base = layout_fragment_shape(&walk, tree->text, fragment);
	more = text_shape_next(&walk, &shaped);
	while (more > 0) {
		/* The cluster's room: its glyphs up to the one that starts the next (the characters a ligature covers take none). */
		position = shaped.offset - base;
		advance = 0;
		covered = 0;
		do {
			if (shaped.starts)
				advance += layout_letter_after(letter, shaped.code_point);
			if (shaped.code_point == 0x09U) {
				if (fragment->length == shaped.units)
					advance = fragment->width;
				else if (text_glyph(tree->text, &fragment->font, 0x20U, 0, &glyph) == 0)
					advance += layout_glyph_advance(tree->text, fragment->box, &fragment->font, 0x20U, &glyph) * 8;
			} else if (text_shaped_glyph(&walk, &shaped, &glyph) == 0) {
				advance += layout_glyph_advance(tree->text, fragment->box, &fragment->font, shaped.code_point, &glyph);
			}
			if (layout_word_separator(shaped.code_point))
				advance += word;
			covered += shaped.units;
			more = text_shape_next(&walk, &shaped);
		} while (more > 0 && !shaped.starts);

		/* The point before the cluster's middle stands before it. */
		if (x - fragment->x < pen + advance / 2)
			break;
		pen += advance;
		position += covered;
	}

	/* Maps the unit in the fragment's text to the node's data: where the text was collapsed, to the start or end of the run. */
	if (fragment->unit != SIZE_MAX) {
		*offset = layout_text_nearest(fragment->box, fragment->unit + position);
		if (*offset < fragment->source)
			*offset = fragment->source;
		if (*offset > fragment->source + fragment->source_length)
			*offset = fragment->source + fragment->source_length;
	} else if (position * 2U < fragment->length)
		*offset = fragment->source;
	else
		*offset = fragment->source + fragment->source_length;
	return 1;
}

/* Finds the boundary point on a line nearest an x (from the line's content box's left). */
static int
caret_pick(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	layout_unit x,
	struct dom_node **node,
	size_t *offset)
{
	const struct layout_fragment *fragment;
	const struct layout_fragment *last;
	const struct layout_box *owner;
	struct dom_node *atom;
	size_t item;

	/* The first drawn fragment whose right edge the point has not passed, else the last one. */
	last = NULL;
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];
		if (!caret_is_text(fragment) && !caret_is_atom(fragment))
			continue;
		last = fragment;
		if (x < fragment->x + fragment->width)
			break;
	}

	/* A line of nothing drawn: the line break that ends it, else the start of the block. */
	if (last == NULL) {
		if (line->break_box != NULL && line->break_box->kind == LAYOUT_LINE_BREAK && line->break_box->node != NULL && line->break_box->node->parent != NULL) {
			*node = line->break_box->node->parent;
			*offset = caret_index(line->break_box->node);
			return 1;
		}
		if (line->break_box != NULL && line->break_box->kind == LAYOUT_TEXT && line->break_box->node != NULL && line->break_box->node->type == DOM_TEXT) {
			*node = line->break_box->node;
			*offset = line->break_source;
			return 1;
		}
		owner = caret_block_node(block);
		if (owner == NULL)
			return 0;
		*node = owner->node;
		*offset = 0;
		return 1;
	}

	/* An atomic piece: before it, or after it when the point is on its right half (its left half at a right-to-left level). */
	if (caret_is_atom(last)) {
		atom = last->box->node;
		if (atom->parent == NULL)
			return 0;
		*node = atom->parent;
		*offset = caret_index(atom);
		if ((x >= last->x + last->width / 2) != ((last->level & 1) != 0))
			(*offset)++;
		return 1;
	}
	return caret_pick_text(tree, last, x, node, offset);
}

/*
 * Finds the boundary point nearest a point (document coordinates in layout
 * units), the one a click there puts a caret at: the line of the text under
 * the point, else the nearest line by its height and then its distance
 * across, looked for inside what the point is on first and then ever further
 * out; the fragment on it; the boundary of the units in it (a point above the
 * line goes to its start, one below it to its end; in vertical lines, above and
 * below are toward the line before and the line after).  A point on a box
 * a transform moves is taken back to where the box is laid out.  Only the
 * boxes inside the root node are looked at (all, when it is NULL).  A line
 * of nothing but a <br> is the point before the <br>, and a block of no lines
 * is its start.  Returns 0 when the page has no line there.
 */
int
layout_position_at(
	const struct layout_tree *tree,
	const struct dom_node *root,
	layout_unit x,
	layout_unit y,
	struct dom_node **node,
	size_t *offset)
{
	struct caret_best best;
	const struct layout_box *box;
	const struct layout_box *block;
	const struct layout_box *around;
	const struct layout_box *picked;
	const struct layout_line *line;
	struct dom_node *hit;
	layout_unit left;
	layout_unit top;
	layout_unit laid_x;
	layout_unit laid_y;
	int found;
	int rtl;
	int before;
	int past;

	if (tree->root == NULL)
		return 0;

	/* The box the point is on decides the block: a text or a replaced box among a line's content, or a block of lines. */
	block = NULL;
	hit = layout_hit_node(tree, x, y);
	box = NULL;
	if (hit != NULL && (root == NULL || dom_is_inclusive_ancestor(root, hit)))
		box = layout_box_of(tree, hit);

	/* What a transform moved is laid out elsewhere than it is drawn: the point is taken back to where it is laid out. */
	laid_x = x;
	laid_y = y;
	found = 0;
	if (box != NULL)
		found = layout_point_into(box, &laid_x, &laid_y);
	if (found) {
		x = laid_x;
		y = laid_y;
	}

	/* The block whose lines the point is on, or the place beside a box that stands for itself. */
	if (box != NULL) {
		if (box->kind == LAYOUT_TEXT || box->kind == LAYOUT_REPLACED || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK) {
			block = caret_block_of(box);
		} else if (box->replaced && box->kind == LAYOUT_BLOCK && hit->type == DOM_ELEMENT && hit->parent != NULL) {
			/* A replaced box that stands as a block: before it, or after it when the point is on its right half. */
			*node = hit->parent;
			*offset = caret_index(hit);
			if (x >= box->x + (box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]) / 2)
				(*offset)++;
			return 1;
		} else if ((box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK) && box->line_count == 0 &&
		    (box->children_inline || box->first_child == NULL) && hit->type == DOM_ELEMENT) {
			/* A block that draws nothing: its start. */
			*node = hit;
			*offset = 0;
			return 1;
		} else if (box->children_inline) {
			block = box;
		}
	}
	if (block != NULL && (block->line_count == 0 || !caret_inside(root, block)))
		block = NULL;

	/*
	 * A point on no line of its own: the nearest line inside what it is on, else inside what holds that, out to the
	 * whole tree (a box far away, fixed to the view, is not taken before the ones around the point).
	 */
	line = NULL;
	if (block == NULL) {
		memset(&best, 0, sizeof(best));
		around = box;
		if (around == NULL && root != NULL)
			around = layout_box_of(tree, root);

		/* In stacked block containers, descends to the next in-flow block along the block-progression axis. */
		picked = caret_descend_blocks(around, root, x, y);
		if (picked != NULL) {
			/* Places the caret beside a block-level replaced box chosen through a margin. */
			if (picked->replaced && picked->kind == LAYOUT_BLOCK &&
			    picked->node != NULL && picked->node->type == DOM_ELEMENT &&
			    picked->node->parent != NULL) {
				*node = picked->node->parent;
				*offset = caret_index(picked->node);
				if (x >= picked->x + (picked->border[CSS_LEFT] + picked->padding[CSS_LEFT] +
				    picked->width + picked->padding[CSS_RIGHT] + picked->border[CSS_RIGHT]) / 2)
					(*offset)++;

				/* Succeeded: placed the caret beside the picked replaced block. */
				return 1;
			}

			/* Searches the picked block first, before the enclosing ones. */
			caret_scan(picked, root, x, y, &best, 0);

			/* Places the caret at the start of a block with no line at all, not even in a float, so a textless child does not lose it. */
			if (!best.found && (picked->kind == LAYOUT_BLOCK || picked->kind == LAYOUT_ANONYMOUS_BLOCK) &&
			    picked->line_count == 0 && (picked->children_inline || picked->first_child == NULL) &&
			    picked->node != NULL && picked->node->type == DOM_ELEMENT) {
				*node = picked->node;
				*offset = 0;

				/* Succeeded: placed the caret inside the picked empty block. */
				return 1;
			}
		}

		for (; around != NULL && !best.found; around = around->parent)
			caret_scan(around, root, x, y, &best, 0);
		if (!best.found)
			caret_scan(tree->root, root, x, y, &best, 0);
		if (!best.found)
			return 0;
		block = best.block;
		line = best.line;
	}

	/* From here on the point is measured as the block's lines are: lying down in a vertical block. */
	caret_lay_down(block, &x, &y);
	if (line == NULL)
		caret_nearest(block, &line, y);
	if (line == NULL)
		return 0;

	/*
	 * The place along the line, from the content box's start less the line's own offset.  A point before the line
	 * across the lines goes to its start and one past it to its end (as browsers on Unix take them); the line's start
	 * is its end where the base direction is right to left.  In vertical-rl and sideways-rl the next line is to the
	 * left, so a point to the left of the line is past it.
	 */
	caret_origin(block, &left, &top);
	x -= left + line->left;
	rtl = block->style != NULL && block->style->direction == CSS_DIRECTION_RTL;
	before = y < top + line->y;
	past = y >= top + line->y + line->height;
	if (block->vertical_inline && block->style != NULL && block->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
		before = past;
		past = y < top + line->y;
	}
	if (before)
		x = rtl ? CARET_FAR : -CARET_FAR;
	else if (past)
		x = rtl ? -CARET_FAR : CARET_FAR;
	return caret_pick(tree, block, line, x, node, offset);
}

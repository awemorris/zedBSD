/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Layout: the box tree built from the DOM and its
 * computed styles, block and inline formatting, and the positions the
 * painting reads.
 *
 * Positions are in layout units, 1/64 of a pixel, so lengths add up without
 * the drift of floating point.  Normal flow stacks block boxes with their
 * margins collapsing and breaks inline content into line boxes; then
 * relatively positioned boxes are shifted, and absolutely positioned and
 * fixed boxes, taken out of the flow, are placed in their containing
 * blocks (position.c).  Floats, tables, flex and grid come later; until
 * then their boxes are laid out as blocks.  An <img> is a replaced box
 * (replaced.c): inline, an atomic piece of its line; otherwise a block
 * without content; either sized by its image and its width and height.
 * A form control (<input>, <textarea>, <select>) is a replaced box too,
 * sized by its text and attributes and standing on its text's baseline
 * (control.c).  An inline block is a block laid out on its
 * own and placed as one atomic piece of its line, standing on its last
 * line's baseline; vertical-align moves the pieces of a line up and down.
 */

#ifndef KEILAND_BROWSER_LAYOUT_H
#define KEILAND_BROWSER_LAYOUT_H

#include "css/css.h"
#include "image/image.h"
#include "text/text.h"
#include "vector/vec-base.h"

/* How many layout units make a pixel. */
#define LAYOUT_UNIT		64

/* The writing mode of sideways-lr in a tree's logical_mode (the three of the style are 0 to 2). */
#define LAYOUT_SIDEWAYS_LR	3

/*
 * The most layout units a length has, about 16.5 million pixels: one longer is endless.  The sum of two of them and of
 * ordinary sizes (a box's content between two such paddings) still fits a layout_unit, and no shorter length has more, so
 * that lengths compare as their pixels do.  An endless length is told as LAYOUT_ENDLESS_PX pixels (layout_to_px), so it
 * is a number of units a float in pixels does not come to.
 */
#define LAYOUT_ENDLESS_PX	33554428.0f
#define LAYOUT_LENGTH_MAX	(((layout_unit)1 << 30) - ((layout_unit)1 << 24) - 1)

/*
 * The most layout units a place has (a scroll, or an edge of what was laid out), about 33.3 million pixels.  A document
 * of many boxes is longer than any one length may be, and a view's height past this still fits a layout_unit.
 */
#define LAYOUT_PLACE_MAX	(INT32_MAX - ((layout_unit)1 << 24))

/*
 * The deepest element given boxes (deeper ones are dropped): a few levels past the deepest one the HTML parser makes (512
 * of open elements).  The layout of an element takes up to about 10 KiB of the stack of the thread it runs on, so it is
 * lower where the stacks are small.
 */
#define LAYOUT_ELEMENT_DEPTH_MAX	(sizeof(void *) < 8U ? 256 : 520)

/* The deepest box the walks over a tree go down to: an element may have boxes without an element around its own. */
#define LAYOUT_DEPTH_MAX	(sizeof(void *) < 8U ? 256 : 1024)

/* A containing width at least this wide is the room a max-content width is measured in, less the frames around the box: a percentage of it has no basis. */
#define LAYOUT_MEASURE_ROOM	((layout_unit)1 << 23)

/* How many bytes the tree of a page's document may hold beyond twice what its last whole layout took before the next is made whole (layout_build_reusing's slack). */
#define LAYOUT_REUSE_SLACK	((size_t)32 << 20)

/*
 * A length in layout units.
 */
typedef int32_t layout_unit;

/*
 * The kinds of box.
 */
enum layout_box_kind {
	LAYOUT_BLOCK,
	LAYOUT_ANONYMOUS_BLOCK,
	LAYOUT_INLINE,
	LAYOUT_TEXT,
	LAYOUT_LINE_BREAK,
	LAYOUT_REPLACED
};

/*
 * Special mask_layer value for layout_image_lookup: asks whether the element's
 * picture is missing or failed (*density receives 1.0f when broken and 0.0f
 * otherwise; the call always returns NULL).
 */
#define LAYOUT_IMAGE_BROKEN	(-1)

/*
 * Finds the decoded image an element shows (NULL when it has none); the
 * page supplies it, so that the layout needs no knowledge of loading.
 *
 * density (never NULL) is set to the picture's pixels per CSS pixel (1 when the
 * element has no picture, or for a kind of element that has none other than 1).
 * mask_layer is the number of the style's mask layer a <mask> element is asked
 * for (0 for any other element, or LAYOUT_IMAGE_BROKEN to query broken state).
 */
typedef const struct img_bitmap *(*layout_image_lookup)(void *context, struct css_engine *css, const struct dom_element *element, const struct css_style *style, int mask_layer, float *density);

struct layout_box;
struct svg_filter_program;
struct inline_balance;

/*
 * Finds a vector picture drawn at the pixel size it is shown at (the picture
 * itself when it cannot be), for the box that shows it; the page supplies it
 * for the painting.  The size is magnify times the one the box shows it at
 * (its transform scales what is painted), and so are an inline svg's user units.
 */
typedef const struct img_bitmap *(*layout_image_variant)(void *context, const struct layout_box *box, const struct img_bitmap *image, int width, int height, float magnify);

/*
 * Tells whether the image a style's URL names is still on its way (1), so
 * that the painting leaves out what needs it until it comes or fails; the
 * page supplies it for the painting.
 */
typedef int (*layout_image_pending)(void *context, const struct dom_document *document, const struct vm_string *url);

/*
 * Finds the decoded image a style's URL names (a background image; NULL
 * when it cannot be had), for the page to supply likewise.
 */
/* Finds a node's first box for a caller that keeps an index of them (NULL when the node has none). */
typedef const struct layout_box *(*layout_box_lookup)(void *context, const struct dom_node *node);

/* How the caret and text rectangles find a node's box: the lookup (NULL: search the tree) and its context. */
struct layout_finder {
	layout_box_lookup lookup;
	void *context;
};

typedef const struct img_bitmap *(*layout_url_lookup)(void *context, const struct dom_document *document, const struct vm_string *url);

/* What a fragment's edge says besides an inline box's start (1) and end (2): the two ends of a ruby annotation's base. */
#define LAYOUT_EDGE_RUBY_GAP	3
#define LAYOUT_EDGE_RUBY	4

/*
 * A piece of text on a line: a run of a text box's characters, with its
 * font, position and width, or an atomic piece (a replaced box or an
 * inline block).  x is from the line's left; the piece's baseline is the
 * line's moved down by shift (up when it is negative), as vertical-align
 * places it.
 */
struct layout_fragment {
	struct layout_box *box;
	const uint16_t *text;
	size_t length;
	struct text_font font;
	uint32_t color;
	/* The lines of text decoration drawn with it (CSS_DECORATION_UNDERLINE, _OVERLINE and _LINE_THROUGH; none for an edge). */
	int underline;
	layout_unit x;
	layout_unit width;
	layout_unit ascent;
	layout_unit descent;
	layout_unit shift;
	/*
	 * A fragment of no text that stands for an inline box's start or end margin, border and padding (1 start, 2 end: the left
	 * and the right, or the other way in a right-to-left box), or for the room beside a ruby annotation's base:
	 * LAYOUT_EDGE_RUBY_GAP before the base (of the ruby's box), LAYOUT_EDGE_RUBY after it (of the annotation's box).
	 */
	int edge;
	/* Its level in a line put in the bidirectional order (odd: right to left; even: left to right, 0 at a left-to-right paragraph's level; 3 and up inside isolating boxes), or 0 when its line was not reordered. */
	unsigned char level;
	/*
	 * Set when the line wraps after the soft hyphen its text ends in: a hyphen is drawn after the text (before it at a
	 * right-to-left level), in the room the width holds for it.  The text is the text node's, without the hyphen.
	 */
	unsigned char hyphen;
	/* Where the fragment's text starts in its text node's data, and how many units of the data it stands for (a collapsed space: its whole run). */
	size_t source;
	size_t source_length;
	/* Where the fragment's text starts in its text box's text (a word's), or SIZE_MAX (a collapsed space, an edge, an atomic piece). */
	size_t unit;
	/*
	 * How much of the preserved white space that ends a line hangs past its end and is taken off the width (the
	 * text is width + hang wide, past the right, or past the left in a right-to-left run).
	 */
	layout_unit hang;
	/* What stands beside the fragment's text in other boxes' text, and whether it heads its line (struct text_beside). */
	struct text_beside beside;
};

/*
 * What an inline box (with a background, borders or padding) takes of one
 * line: where its fragments start and end, how far they reach above and
 * below the baseline, and whether the line holds its left and right edges.
 */
struct layout_decoration {
	struct layout_box *box;
	layout_unit x;
	layout_unit width;
	layout_unit ascent;
	layout_unit descent;
	layout_unit shift;
	int has_left;
	int has_right;
};

/*
 * One line box of a block's inline content: where it is in the block's
 * content box, its height and baseline, and its fragments.
 */
struct layout_line {
	layout_unit y;
	layout_unit height;
	layout_unit baseline;
	/* The middle of the block's own font on the line, below its top: the baseline of vertical upright text. */
	layout_unit central;
	layout_unit left;
	/* How far the line went across when it was moved to its column (in left too), 0 outside columns. */
	layout_unit column_x;
	/* How far relatively positioned inline boxes move the line's fragments across the line, at most upward (<= 0) and downward (>= 0). */
	layout_unit relative_low;
	layout_unit relative_high;
	/* How far the line's text, replaced pieces and decorated inline boxes reach above its top (<= 0) and below its bottom (>= 0), where they are painted. */
	layout_unit reach_low;
	layout_unit reach_high;
	struct layout_fragment *fragments;
	size_t fragment_count;
	/* In a line put in the bidirectional order, the level what follows it in its paragraph takes (2 left-to-right text, else 1). */
	unsigned char after_level;
	struct layout_decoration *decorations;
	size_t decoration_count;
	/* The box whose forced break ended the line (a <br>, or a text box's preserved line feed at break_source), or NULL. */
	const struct layout_box *break_box;
	size_t break_source;
	/*
	 * Set when the line's content runs past its inline-end edge in a block that
	 * ends such a line with an ellipsis (LAYOUT_ELLIPSIS_*, 0 for none).  The
	 * layout is not changed by it: painting hides what is past the edge and
	 * draws the ellipsis in the font and colour given here.  ellipsis_edge is
	 * where the edge is, in the line's own coordinates (from line.left).
	 */
	int ellipsis;
	layout_unit ellipsis_edge;
	layout_unit ellipsis_width;
	struct text_font ellipsis_font;
	uint32_t ellipsis_color;
	/* How far a ruby annotation under the line reaches below the line's bottom (0 when none does): the next line keeps clear of it. */
	layout_unit ruby_under;
};

/* What layout_line.ellipsis says: the ellipsis stands at the line's right end, or at its left end. */
#define LAYOUT_ELLIPSIS_RIGHT	1
#define LAYOUT_ELLIPSIS_LEFT	2

/*
 * The memory a block's lines (the line array, their fragments and decorations)
 * are made in.  It is the block's own, taken from the arena and used again
 * whenever the block's lines are made again, so laying a block out over and
 * over does not take memory each time.
 */
struct layout_line_store {
	unsigned char *base;
	size_t capacity;
	size_t used;
};

/*
 * A box: a block (or anonymous block), an inline element, a run of text,
 * or a line break.
 *
 * x and y are the border box's position relative to the parent's content
 * box until the final pass makes them absolute; width and height are the
 * content box's.  A block whose children are inline has lines instead of
 * laid out children.  An absolutely positioned or fixed box is out of the
 * flow: its parent's layout passes it by and records its static position
 * (where it would have been, relative to the parent's content box, then
 * absolute), and position.c places it.  An atomic box (an inline block)
 * is a block among its parent's inline content: the line it is on places
 * it (x and y relative to that block's content box, like a float).
 */
/*
 * What layout_box.pseudo holds for the box of a ::before or ::after of an element of display: contents.  Such a box stands
 * among the children of a box of another element, so it must not read as that element's own ::before or ::after.
 */
#define LAYOUT_PSEUDO_CONTENTS	(-1)

/* What was found of whether the layout writes a box's style (layout_box.writable). */
#define LAYOUT_WRITABLE_NO	0	/* not found to be written when it was made */
#define LAYOUT_WRITABLE_YES	1	/* found to be written when it was made, or marked so before the layout */
#define LAYOUT_WRITABLE_LATE	2	/* not found, and written by the layout (counted once) */

/*
 * A collapsed vertical margin kept as its largest positive and most negative
 * contributions (pos >= 0, neg <= 0), so further collapsing stays exact.
 */
struct layout_margin_collapse {
	layout_unit pos;
	layout_unit neg;
};

/*
 * How many min-content widths a box keeps.  A ratio box is measured in turn with
 * its ratio and with it set aside, and a keyword limit sets a box's limits aside
 * for one measurement; were fewer kept, each would measure another's away, at
 * every level of a nest.
 */
#define LAYOUT_KEPT_NARROW	3

/* The natural size of an <svg>, in the coordinates its box is laid out in: each side where there is one, and the width over the height (0 for no ratio). */
struct layout_natural {
	layout_unit width;
	layout_unit height;
	int has_width;
	int has_height;
	float ratio;
};

/*
 * A min-content width a box was measured to have, with what it was measured
 * under: the box's own sizes that the measurement keeps, its box-sizing and
 * aspect-ratio, and the containing block's height.  box is the box's own width
 * as the measurement left it (a table's is at least its columns' least).
 */
struct layout_kept_narrow {
	int known;
	layout_unit width;
	struct css_length sizes[5];
	int sizing;
	float ratio;
	layout_unit containing;
	int definite;
	int indefinite;
	/* What is around the box (layout_given_around). */
	uint64_t around;
	layout_unit box;
};

/* What a layout of an item made of the item's own box, for another tree to put back without laying it out. */
struct layout_memo_out {
	layout_unit width;
	layout_unit height;
	layout_unit margin[4];
	layout_unit border[4];
	layout_unit padding[4];
	struct layout_margin_collapse collapsed_top;
	struct layout_margin_collapse collapsed_bottom;
	/* The item's first and last baselines below its content box's top, and which of them there are (layout_inner_baselines). */
	layout_unit first_baseline;
	layout_unit last_baseline;
	unsigned baselines;
	/* The width a grid's or a table's content takes, and a control's baseline and whether it has one. */
	layout_unit grid_content;
	layout_unit control_baseline;
	int has_baseline;
	/* The heights of a table's captions above and below its rows. */
	layout_unit table_caption_top;
	layout_unit table_caption_bottom;
	/*
	 * The narrowest width of the content and what it was measured under (layout_box.min_content[0]): a layout
	 * that shrinks the box to fit measures it, and the width an aspect-ratio carries over is floored by it.
	 */
	struct layout_kept_narrow min_content;
	/* Whether the layout was recorded for a later tree (layout_reuse_record), so that a later tree may put it back. */
	int recorded;
};

/*
 * How high a box was at a width at which it was too tall to stay beside a
 * float, which its next tries in the same pass go by (block.c).  One entry is
 * kept for each kind of layout, as the layout of a grid, a table or a flex
 * container goes from one to another: in a measurement or not, and with a
 * definite height for percentages or not.
 */
struct layout_tall {
	/* The pass that made the entries (layout_tree.memo_epoch). */
	uint64_t epoch;
	/* The width, the height (zero: none was found), and the containing block's height where percentages have it. */
	struct {
		layout_unit width;
		layout_unit height;
		layout_unit containing;
	} kinds[4];
};

/* What one layout of an item was given, and what it made of the item's own box (struct layout_memo). */
struct layout_memo_entry {
	/* The pass it was made in (layout_tree.memo_epoch), and the text system's font selection serial it was made under (0: not kept across trees). */
	uint64_t epoch;
	uint64_t font_prepared;
	/* What the layout was given: the call, and everything of the tree and the box it can read (key), the part of that not the item's style or its flag (context). */
	uint64_t key;
	uint64_t context;
	/* The item's style with the sizes a flex container gives it left out; and the item as the layout left it. */
	uint64_t core;
	uint64_t state;
	/* Whether it was measured with its height left to the content. */
	int measured;
	/* Whether laying the item out at its measured height is the same layout (0: not found out, 1: it is, 2: it is not). */
	int neutral;
	/* What the layout made of the item's own box. */
	struct layout_memo_out out;
	/*
	 * The width its content takes, laid out without a limit and as narrow as it goes (layout_measured_width),
	 * where the layout was the one that measures it; inner_known has bit 0 or 1 for those kept.
	 */
	layout_unit inner_width[2];
	unsigned inner_known;
	/* Set while the layout just made waits for the caller to give the item its own style back before its width is measured (flex_memo_keep_inner). */
	int inner_pending;
	/* Whether a size query below was answered while the layout was made: the sizes are right, but the content is not placed as a full layout places it. */
	int hollow;
};

/* The most layouts of an item a record keeps. */
#define LAYOUT_MEMO_ENTRIES	16

/*
 * What a flex container or a grid remembers of the layouts of one of its items (flex.c), so that measuring the item
 * again under the same things, or laying it out at the size it was measured at, leaves the item as the layout
 * did instead of laying out all below it again.  Within a tree it holds for one pass (epoch): a layout of any
 * box at or below the item ends what it knows of the content (layout_memo_touch), and so does the item being
 * changed by anything but the layout.  A later tree that takes the item's box from this one keeps the record
 * with it, and may put back what the last layout or the lead one made of the item when the item is given the
 * same and is as it was (state).  The record and its entries live in the arenas of the trees that made them,
 * which a later tree holds while it holds any box of them.
 */
struct layout_memo {
	/* The pass of the last layout, and whether nothing has touched the item or what is below it since (the content is then as that layout left it). */
	uint64_t epoch;
	int current;
	/* The layouts kept, the most recently used first. */
	struct layout_memo_entry *entries[LAYOUT_MEMO_ENTRIES];
	int count;
	/*
	 * The layout the content is of (last); the layout before it in a row of the container (lead: a row item is
	 * laid out at its width, and again at the height the line gives it; NULL for none), for another tree to put
	 * back; and the one the item's own box has now (applied).
	 */
	struct layout_memo_entry *last;
	struct layout_memo_entry *lead;
	const struct layout_memo_entry *applied;
	/* Whether the item has what lead made (not last), and so is not what the layout at the height of the line makes. */
	int stale;
};

/* The most columns a cell or a column element spans, and a table's column elements stand for. */
#define LAYOUT_TABLE_SPAN_MAX	1000

/*
 * A table's column elements (box.c, read by table.c): each one's width, the
 * width of the column group it is in (auto for none, which an auto layout
 * gives a column of no width of its own), the least width its min-width in
 * pixels asks for (0 for none), and the first of the columns it stands for
 * (it stands for span of them).
 */
struct layout_table_column {
	struct css_length width;
	struct css_length group;
	layout_unit least;
	int first;
	int span;
};

/* The column elements of a table in order, and the number of columns they stand for. */
struct layout_table_columns {
	struct layout_table_column *items;
	uint32_t count;
	uint32_t room;
	int columns;
};

/*
 * A row of a list box: an option or an optgroup as its own style lays it out, as the select's rows are drawn,
 * hit and measured.  The node is only compared, never read (a reused box may outlive it).  The border box
 * starts x from the content box's left and ends inset before the right of the rows' room (the content box less
 * the scroll bar); y is from the content box's top, unscrolled.  The label is set text_x and text_y from the
 * border box's left and top, in a line line tall.  An optgroup's height spans its label's row, its padding
 * and its options.
 */
struct layout_list_row {
	const struct dom_node *node;
	layout_unit x, inset, y, height;
	layout_unit text_x, text_y, line;
	layout_unit padding[4];
	float font_size;
	int font_weight;
	int align;		/* the side its label is at (left, right or center) */
	int rtl;
	layout_unit indent;	/* the label's text-indent, at its start */
	int group;
};

/* The rows of a list box in order (a row display: none keeps none). */
struct layout_list_rows {
	size_t count;
	layout_unit item;	/* the tallest option's border box or optgroup label's row */
	layout_unit total;	/* the rows' extent, the last margin included */
	layout_unit widest;	/* the widest margin box */
	uint64_t faces;		/* the text system's picks (text_select_serial) the labels were measured under */
	struct layout_list_row row[];
};

/*
 * A side of a border of a table whose borders collapse, as resolved where it is shared: the whole width of
 * the border that won, and the box whose style's side won it (its style and colour are painted; NULL when
 * the edge has no border, or a hidden one).
 */
struct layout_collapsed_side {
	layout_unit width;
	const struct layout_box *from;
	int from_side;
};

/*
 * The borders of a cell, or of the table itself, of a table whose borders collapse (table.c, made with the
 * box tree): each side as resolved, the widest of the edges it shares along the side (for the table, the
 * widest along its edge).  The box's border in the layout is half the width (a table has no paddings
 * then); a cell paints the whole width centred on its border box's edge, on the sides whose bit
 * (1 << side) is in paints, and the table paints none.
 */
struct layout_collapsed {
	struct layout_collapsed_side side[4];
	unsigned paints;
};

struct layout_transition_name;

/*
 * One transform between an svg and a foreignObject in it (the foreignObject's own and those of the groups around it):
 * the parts of the element's style's transform, and the next one out.  Its percentages and origin are of the svg's
 * viewport, or of the foreignObject's own rectangle when own_box is set (its transform-box is not the view box), known
 * only when the svg is laid out, so the matrix is made then.
 */
struct layout_svg_fo_step {
	const struct layout_svg_fo_step *outer;
	struct css_transform_parts parts;
	int own_box;
};

/*
 * What places the box of a foreignObject in its svg: its x, y, width and height as written (value and svg_unit),
 * the font size its em is of (user units), the transforms from it out to the svg (innermost first; NULL for none),
 * and the function of transform the box is made with (a pattern: box_new gives the box a copy of it, which the
 * layout of the svg writes).  cover is set when a clip path, a mask or an opacity around it covers it: the box is
 * then masked by what its svg's picture shows of it, cover_map (written by the layout of the svg) taking the svg's
 * user space to the pixels of the box's border box.
 */
struct layout_svg_fo {
	/* The rectangle's x, y, width and height from the element's computed style, and the zoom they are under. */
	struct css_length geometry[4];
	float zoom;
	/* Written by the layout of the svg: the rectangle and the viewport its percentages are of, in user units. */
	float rect[4];
	float view[2];
	const struct layout_svg_fo_step *step;
	struct css_transform_op op;
	int cover;
	struct vec_matrix cover_map;
};

/*
 * How many max-content widths a box keeps.  A box is measured in turn with
 * its maximum width and with that set aside, and with its height automatic,
 * as it is and flexed, before its parent settles; were fewer kept, each
 * would measure another's away, at every level of a nest.
 */
#define LAYOUT_KEPT_WIDTHS	4

/* The room of lines that run down a column or a row whose height is not fixed (a flex column's or an orthogonal grid item's): more than any line needs. */
#define LAYOUT_ROOM_UNBOUNDED	((layout_unit)1 << 23)

/*
 * A max-content width a box was measured to have, with a hash of what it was
 * measured under: the box's own sizes and the containing block's height,
 * but not the room, which it does not depend on.  rest is the hash without
 * the heights, which the content of many boxes does not read.
 */
struct layout_kept_width {
	layout_unit width;
	int known;
	uint64_t key;
	uint64_t rest;
};

/*
 * What a list item's ::marker content writes, worked out when the item's box was
 * built (the counters and the quotes are those at the marker's place): its
 * characters, or a picture when a url() stands with nothing but spaces.
 */
struct layout_marker_content {
	const uint16_t *text;		/* The characters, or NULL. */
	size_t length;			/* 0 with no url: there is no marker. */
	struct vm_string *url;		/* The picture, or NULL: a style's URL atom, which the heap's atom table keeps and never moves. */
	float density;			/* The picture's resolution. */
	int spaced;			/* A space follows the picture. */
};

/*
 * A counter that the content of a box read with counter() or counters() (box.c): its name (an atom, which the heap's atom
 * table keeps and never moves; NULL for list-item), and a hash of the values the counters of that name in scope had once
 * the box's element was built.  A later tree takes the box only where they are the same.  In the tree's arena.
 */
struct layout_counter_read {
	const struct vm_string *name;
	uint32_t values;
	const struct layout_counter_read *next;
};

/*
 * The glyph a stretched or large operator (upwards or across), or a root's
 * sign, is drawn with (math.c, in the tree's arena): the font and shape, its
 * place from the left of the content box and the height of its bottom below
 * the content box's top, and its width.
 */
struct layout_math_glyph {
	struct text_font font;
	struct text_math_shape shape;
	layout_unit x;
	layout_unit bottom;
	layout_unit width;
	/* Whether its parts go from left to right, bottom then being the baseline and x the left of the ink. */
	int across;
};

/*
 * What an orthogonal subgrid's own layouts sized its tracks to before its
 * parent gave it any, which the parent sizes its tracks by (in the tree's
 * arena): by the subgrid's own axis (0 its rows, 1 its columns), what the
 * last layout sized them to, and what the layouts with its lines broken
 * wherever they may and with none broken did (NULL when not measured, else as
 * many as the axis spans).
 */
struct layout_subgrid {
	const layout_unit *own[2];
	const layout_unit *least[2];
	const layout_unit *most[2];
};

/* The largest font and text stroke (layout pixels) whose glyphs stay near their lines (layout_box_paints_far). */
#define LAYOUT_NEAR_FONT	64.0f

/*
 * What a box and the boxes below it hold that a walk over the tree after its
 * layout looks for (layout_box.within).  A walk passes by a box whose bits have
 * none of what it looks for.  LAYOUT_WITHIN_UNKNOWN is set where the bits may be
 * stale (a new box, or one whose style was changed in place): no walk passes by
 * such a box.
 */
#define LAYOUT_WITHIN_MOTION	0x01U	/* a style with an animation or a transition, a transition record, or an inline svg (whose elements have no box) */
#define LAYOUT_WITHIN_CONTENTS	0x02U	/* a node whose parent element is of display: contents */
#define LAYOUT_WITHIN_CONTAINER	0x04U	/* a query container */
#define LAYOUT_WITHIN_FRAME	0x08U	/* an iframe, object or embed element */
#define LAYOUT_WITHIN_FAR	0x10U	/* a box whose painting may reach far out of it, or that shows what the page looks for in its list (layout_box_paints_far) */
#define LAYOUT_WITHIN_UNKNOWN	0x80U	/* the bits may not tell what is within */

struct layout_box {
	int kind;
	/* Whether the layout writes the box's style, as found when it was made (LAYOUT_WRITABLE_*). */
	unsigned char writable;
	/* Whether the box's node was an element when the box was made (a tree keeps no node alive itself: a page does those of its layout, but once a new tree is being made of a previous one, only the pointer of a previous box's node is compared). */
	unsigned char node_element;
	/* Whether the box has content-visibility hidden and its content was made anyway (in a tree built to answer a script's question), laid out as a contained box. */
	unsigned char unskipped;
	/* Whether the box has content-visibility auto and is one whose content is skipped now (the page judged it far, or not yet). */
	unsigned char auto_skipped;
	/* What the box and the boxes below it hold that a walk after the layout looks for (LAYOUT_WITHIN_*). */
	unsigned char within;
	/* Whether the box is the summary a details with no summary child shows in its place, which opens and closes it when clicked. */
	unsigned char made_summary;
	/* Whether a text box is the letter split off for a ::first-letter, whose style is the pseudo-element's and not its text's element's. */
	unsigned char first_letter;
	/* Whether an inline box holds the text between two bidirectional formatting characters (box.c). */
	unsigned char bidi_control;
	/* Whether a table's own width is that of its content, which keeps the automatic layout however wide its container's layout makes it. */
	unsigned char table_auto;
	struct dom_node *node;
	/* The computed style the box was built with, which the layout reads, in the tree's arena: its own copy (own_style), or one that boxes of the same style share. */
	const struct css_style *style;
	/*
	 * The box's own copy of its style, which the layout of the box writes through layout_style_w (style points at it), or NULL
	 * while the box shows a style that others share, which nothing writes.  The first write of such a box gives it a copy (layout_style_own).
	 * Only a pointer layout_style_w or layout_style_own returned writes own_style; ->own_style is written only in layout_style_own, box_new and layout_style_clone,
	 * and in layout_box_patch_paint, which gives a box of a tree that stands the new values of what is painted of it and of its transform.
	 * A whole copy of a box (the saved box of a placement, a paint's placed and snapped boxes) keeps pointing at the original's own_style, and nothing writes through it.
	 */
	struct css_style *own_style;
	/* The box's own copies of its style's template tracks (layout writes the repeats into them), or NULL, and how many each holds. */
	struct css_track *own_columns;
	struct css_track *own_rows;
	int own_column_room;
	int own_row_room;
	struct layout_box *parent;
	struct layout_box *first_child;
	struct layout_box *last_child;
	struct layout_box *next;
	/*
	 * How far up and down a point can hit a block or anything searched with it, in the coordinates the block is painted in
	 * (hit.c): from hit_top to above hit_bottom.  They stand while hit_serial is the tree's; hit_mapped tells that a box
	 * above maps what is painted in it, so that a point of the page is not in those coordinates.  Blocks alone have them.
	 */
	layout_unit hit_top;
	layout_unit hit_bottom;
	uint64_t hit_serial;
	unsigned char hit_mapped;
	int children_inline;
	int out_of_flow;
	int floating;
	int atomic;
	/*
	 * ruby_text: a ruby annotation in its ruby's lines, an atomic block of one line that the line puts over or under its base.
	 * ruby_spread: it is being laid out at its base's width, and its characters share the room (ruby-align).
	 */
	unsigned char ruby_text;
	unsigned char ruby_spread;
	/* An svg's box that has the boxes of its foreignObject elements under it (foreign.c), and the foreignObject's box: where it stands in its svg. */
	unsigned char svg_foreign;
	struct layout_svg_fo *svg_fo;
	layout_unit static_x;
	layout_unit static_y;
	/* A Grid absolute child's static_x names the right edge of its area. */
	int static_x_from_right;
	layout_unit static_x_area_width;
	int static_x_align;
	int static_x_align_from_right;
	/* Definite Grid block-axis area, used after an absolute child's height is known. */
	layout_unit static_y_area_height;
	int static_y_align;
	/* A flex container's static position centers and ends without clamping an overflow. */
	int static_unsafe;
	/* The alignment written safe: an overflowing box starts at the area's start instead. */
	int static_x_safe;
	int static_y_safe;
	/* The box is out of the flow and stands right before inline content that follows a block: at the start of its lines. */
	int static_before_lines;
	/*
	 * Height of the horizontal line box supplying an inline static-position rectangle; -1 for a line with nothing on it,
	 * where the struts of the inline boxes and the block around the box give it.
	 */
	layout_unit static_line_height;
	/* The static position is aligned in the content box of its Grid or Flex parent, whose final size is known only once the parent is placed. */
	int static_fills_parent;
	/* Definite Grid area supplies the containing block for explicit insets. */
	int static_grid_area;
	/*
	 * The containing block an absolute child takes from its Grid parent's
	 * lines (relative to the parent's content box); an edge flagged auto is
	 * the parent's padding edge.
	 */
	int cb_set;
	/* The static position is aligned in that whole area; its extent past an auto edge is known only once the grid has its final size. */
	int static_fills_cb;
	int cb_left_auto;
	int cb_right_auto;
	int cb_top_auto;
	int cb_bottom_auto;
	layout_unit cb_left;
	layout_unit cb_right;
	layout_unit cb_top;
	layout_unit cb_bottom;

	/* The box model, resolved. */
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit margin[4];
	layout_unit border[4];
	layout_unit padding[4];

	/* The margins after collapsing with the first and last children. */
	struct layout_margin_collapse collapsed_top;
	struct layout_margin_collapse collapsed_bottom;

	/* Whether a child in the flow keeps the box's top and bottom margins apart (a child whose margins do not collapse through it). */
	unsigned char margins_apart;

	/*
	 * A line clamp: the line, from 1, after which a block of lines was cut (0: none), whether the box's content was cut
	 * inside it, and whether the box is a child that comes after the cut.
	 */
	int clamp_line;
	unsigned char clamped;
	unsigned char clamp_after;

	/* The sides (css_text_box_trim bits) the box's own lines are trimmed at: its text-box-trim and what it takes from its ancestors. */
	unsigned char trim;

	/* The lines of a block with inline children. */
	struct layout_line *lines;
	size_t line_count;
	struct layout_line_store line_store;
	/* How much the lines of each paragraph are narrowed while the block's lines are being made (NULL at any other time). */
	struct inline_balance *balance;
	/*
	 * The room an empty line after the lines would have beside the floats:
	 * its left edge in the content box and its width (the first line's
	 * indent not taken out).  Set by the inline layout of horizontal lines
	 * (empty_line_set); a box out of the flow placed on that line uses it.
	 */
	layout_unit empty_line_left;
	layout_unit empty_line_room;
	int empty_line_set;
	/* A bounded vertical-lr text-only line mapping; line coordinates are logical until painted. */
	int vertical_inline;
	/* An in-flow item of a horizontal grid whose writing mode is vertical; its inline room is the row's height (negative: unbounded). */
	int grid_orthogonal;
	/*
	 * The least and the most margin box height such an item was measured to have in rows not yet sized: with its lines
	 * broken wherever they may, and with none broken (-1: not measured).
	 */
	layout_unit grid_least;
	layout_unit grid_most;
	/* The style of a block container's ::first-line (NULL when it has none); its first line takes the inherited colour and line height from it. */
	const struct css_style *first_line_style;
	/* The size of the grid area a grid item was placed in (its containing block); set when grid_area_set. */
	int grid_area_set;
	layout_unit grid_area_width;
	layout_unit grid_area_height;
	layout_unit grid_room;
	/*
	 * Where a grid or flex item was put: 1 + its grid row and column, or
	 * 1 + its flex line and its place in the line (0 when not known); the
	 * container's own baseline comes from its first row or line.
	 */
	int item_row;
	int item_column;
	/* The tracks a grid item spans in its grid (0 when not known). */
	int item_row_span;
	int item_column_span;
	/*
	 * A subgrid: how many of its parent's tracks it spans in each axis (0
	 * when that axis has tracks of its own), and the track sizes and gap the
	 * parent gave it (NULL until the parent has sized them; in the layout's arena).
	 */
	int subgrid_column_span;
	int subgrid_row_span;
	const layout_unit *subgrid_columns;
	const layout_unit *subgrid_rows;
	layout_unit subgrid_column_gap;
	layout_unit subgrid_row_gap;
	/* What an orthogonal subgrid sized its own tracks to (NULL for any other box). */
	struct layout_subgrid *subgrid_sized;

	/* The text of a text box, whitespace kept as it came (the lines collapse it). */
	const uint16_t *text;
	size_t text_length;
	/* Where text starts in the text node's data (past a ::first-letter's part). */
	size_t text_source;
	/*
	 * Where each unit of a text that text-transform changed came from in the text node's data (text_length + 1
	 * entries, the last the end; a unit inside what one character became has that character's offset), or NULL
	 * when the unit i stands for the unit text_source + i.
	 */
	const size_t *text_map;

	/* The list marker of a list item ("•" or "1."), empty when none. */
	const uint16_t *marker;
	size_t marker_length;
	/* The marker ends with no space before the content: a string, or a number that ends with an ideographic comma. */
	int marker_tight;
	/*
	 * The picture a marker shows in place of its characters
	 * (list-style-image): a loaded image, or a gradient, at this size; the
	 * width is 0 when the characters show.
	 */
	const struct img_bitmap *marker_image;
	const struct css_gradient *marker_gradient;
	layout_unit marker_picture_width;
	layout_unit marker_picture_height;
	/* The ::marker pseudo-element style of a list item when specified, or NULL to use the list item's own style. */
	const struct css_style *marker_style;
	/* What a list item's ::marker content gives in place of the list style's marker (content: none too), or NULL. */
	const struct layout_marker_content *marker_content;
	/* An ol, ul or menu's count of its items once they were built (its list-item counter's value), given to the counter again when the box is taken from the tree. */
	int list_end;
	/* The counters the content of the element's boxes reads (NULL: none): a tree takes the box only where they read the same. */
	const struct layout_counter_read *counter_reads;
	/*
	 * Whether the element's boxes, or what makes them, moved a quote, set a counter the build carries on past them, or read
	 * more counters than are kept: such a box is not taken from the tree.
	 */
	int ordered;
	/* Whether a slot of a shadow tree is among what makes the element's boxes: what it shows changes with no mark on the elements above it in its tree. */
	int slotted;

	/* A replaced box (an <img>), and the image it shows (NULL when it has none). */
	int replaced;
	const struct img_bitmap *image;
	/* For an <object> or <embed> that shows an SVG document: what the document tells of its size, a picture with no pixels, or NULL. */
	const struct img_bitmap *shape;
	/* The image's pixels per CSS pixel (its natural size is the bitmap's divided by it); 0 or less: 1. */
	float image_density;
	/* Nonzero when a box stands for a broken image (1 in standards mode, 2 in quirks mode). */
	unsigned char broken;

	/*
	 * A form control's box (control.c): its kind (DOM_CONTROL_*, NONE for
	 * other boxes), its natural size, and whether its text has a baseline
	 * and how far below its content box's top that is.  An inline block
	 * keeps its last line's baseline in the same two fields (inline.c).
	 */
	int control;
	layout_unit natural_width;
	layout_unit natural_height;
	int has_baseline;
	layout_unit control_baseline;

	/*
	 * A textarea sized by its content (field-sizing: content): the width of its longest line and of its longest word, and
	 * one line's height, 0 for any other box; and the inline size its lines were last counted at, with their number
	 * (0 before they are counted).
	 */
	layout_unit field_widest;
	layout_unit field_word;
	layout_unit field_line;
	layout_unit field_room;
	size_t field_rows;

	/* The background image the style names, decoded (NULL when there is none, or it could not be had). */
	const struct img_bitmap *background;

	/*
	 * The background images of every layer of a multiple background, decoded (in the tree's arena; one entry for each
	 * layer, NULL where the layer has none or its image is not there yet).  NULL when the background has one layer.
	 * Entry 0 is the same as background.
	 */
	const struct img_bitmap **background_layers;

	/* The picture of the mask's first layer, decoded (NULL when there is none, or it could not be had). */
	const struct img_bitmap *mask;

	/*
	 * The pictures of every layer of a mask with several (in the tree's arena; one entry for each layer, NULL where the
	 * layer has no URL or its picture is not there).  NULL when the mask has one layer.  Entry 0 is the same as mask.
	 */
	const struct img_bitmap **mask_layers;

	/*
	 * Bit n is set when layer n of the mask is a <mask> element of the document: that layer's picture is then its
	 * picture's record, which has no size or pixels, and the display list asks for a drawing of it at the size it covers.
	 */
	unsigned char mask_elements;

	/* The border image the style names, decoded (NULL when there is none, a gradient, or it could not be had). */
	const struct img_bitmap *border_image;

	/* A flex item's margin box along its container's main axis before it flexed (flex.c). */
	layout_unit flex_hypothetical;

	/* A flex item's max-content contribution to the row container being measured: what the container's content width sums (flex.c). */
	layout_unit flex_contribution;

	/* A column flex item's content height as measured in one layout (flex.c): the build and pass, the container's width, the key of what the measure reads, whether it stretched, and the height. */
	uint64_t content_serial;
	uint64_t content_epoch;
	layout_unit content_container;
	layout_unit content_height;
	uint32_t content_key;
	unsigned char content_stretch;

	/* A grid container's (or a table's) columns and gaps at their content's sizes, which its content is as wide as (grid.c, table.c). */
	layout_unit grid_content;

	/*
	 * A formula's box (math.c): its baseline below the content box's top; the width of a root's sign (0 for no sign),
	 * which ends where its line starts; and the line of a fraction or a root in the content box (x, y, width and height,
	 * a height of 0 for no line).  Its content's width is kept in grid_content.
	 */
	layout_unit math_baseline;
	layout_unit math_surd;
	layout_unit math_line[4];

	/*
	 * The glyph drawn in place of the box's text or of a root's polygon (NULL: none); the height above and depth below the
	 * baseline a row gives a stretchy operator, and whether it has; and whether the box is its formula's first in the flow
	 * (which its operator's form reads).
	 */
	struct layout_math_glyph *math_glyph;
	layout_unit math_target[2];
	unsigned char math_stretched;

	/* The box is being laid out as wide as the content math.c places (layout_math_take). */
	unsigned char math_fit;
	unsigned char math_leading;

	/* The mo the box is about and whether it is space-like, once found (math-operator.c). */
	struct layout_box *math_core;
	unsigned char math_core_kept;
	unsigned char math_space_like;

	/* Final horizontal Grid tracks in CSS pixels, owned by this layout tree's arena. */
	double *grid_used_columns;
	double *grid_used_rows;
	int grid_used_column_count;
	int grid_used_row_count;
	int grid_used_valid;
	/*
	 * Where a horizontal grid's tracks start and end, from the corner of its content box (left, top, right and bottom, as
	 * enum css_side has them): what a grid that scrolls has in its flow, its items' sizes aside.  Set when grid_flow_known.
	 */
	layout_unit grid_flow[4];
	int grid_flow_known;
	/* A box out of the flow's insets from the area it was placed in (top, right, bottom, left), when used_inset_known. */
	layout_unit used_inset[4];
	int used_inset_known;
	/* The pass of layout_position that placed the box out of the flow. */
	int placed_pass;
	/* The style the box had before any position-try fallback changed it (kept in the tree's arena on the first placement; NULL until then). */
	struct css_style *try_base;

	/* anchor-center keeps a box inside its containing block (the range across, then down, when anchor_clamp_x or _y). */
	int anchor_clamp_x;
	int anchor_clamp_y;
	layout_unit anchor_clamp[4];
	/*
	 * A position-area's normal alignment keeps a box that overflows its area
	 * inside the containing block (area_clamp_x or _y, the range left, right, top,
	 * bottom); area_overflow tells that it did overflow, so that a fallback is tried.
	 */
	/* A position-area aligns the box between insets on both sides (x or y). */
	/* The containing block is the position-area's (not a grid area), and the grid area it was cut from. */
	/* The box's max-width is set aside while its max-content width is measured (max_width_aside: the content width its pixel limit leaves). */
	int max_width_hidden;
	layout_unit max_width_aside;

	/* The same for a pixel min-width set aside while the content widths are measured. */
	int min_width_hidden;
	layout_unit min_width_aside;
	int area_from_anchor;
	int area_grid_known;
	layout_unit area_grid[4];
	int area_inset_x;
	int area_inset_y;
	int area_clamp_x;
	int area_clamp_y;
	int area_overflow;
	int area_scrolls;
	/* position-visibility hides the box and what is in it (its anchor is clipped or hidden, or it overflows). */
	int anchor_hidden;
	/* The inset-modified containing block the last placing used (left, right, top, bottom), which a fallback has to fit in. */
	layout_unit imcb[4];
	layout_unit area_clamp[4];
	layout_unit area_bounds[4];

	/* How a position-try fallback turned the box's position-area: 4 over the diagonal (first), then 1 down and 2 across. */
	int anchor_flip;

	/* The implicit tracks a Grid put before its explicit ones (grid-names.c). */
	int grid_leading_columns;
	int grid_leading_rows;

	/* The tracks each axis's template had with those in front: a template put back whole since has another number (grid-names.c). */
	int grid_prepended_columns;
	int grid_prepended_rows;

	/* A grid item's place (columns, rows) as its style gives it, and as the grid last left it in the style, once grid_placed is set (grid-names.c). */
	int grid_placed;
	struct css_grid_place grid_written[2];
	struct css_grid_place grid_settled[2];

	/* The row sizes of a first pass over a grid, which the columns of the second pass resolve percentage heights against (NULL outside it). */
	const layout_unit *grid_row_hint;
	int grid_row_hint_count;

	/* The widths the box's content takes laid out without a limit (its max-content width), once measured: the last used first. */
	struct layout_kept_width max_content[LAYOUT_KEPT_WIDTHS];

	/*
	 * The widths of the box's content laid out in no room (its min-content
	 * width before a flex row's sum of its items), once measured, the last
	 * measured or used first.  The first is the one read.  Nested
	 * shrink-to-fit boxes each measure their content again while their
	 * ancestors are measured; without the kept widths that is exponential in
	 * their depth.
	 */
	struct layout_kept_narrow min_content[LAYOUT_KEPT_NARROW];
	/* Set when the width is measured or taken; a flex container's record of an item clears it before a layout of the item, to tell whether that layout measures it. */
	unsigned char min_content_asked;

	/* A box of the view transition tree (transition.c): in the tree; the old or new image of a name. */
	int vt_tree;
	/* Which pseudo-element of the tree it is, with its name's number (CSS_PSEUDO_NAMED; 0 outside the tree). */
	int vt_pseudo;
	const struct layout_transition_name *vt_old;
	const struct layout_transition_name *vt_new;

	/* How far a sticky box is moved from where the flow put it (sticky.c). */
	layout_unit sticky_dx;
	layout_unit sticky_dy;
	/* How far down the content of a scroller stood scrolled when it was moved last (scroll.c); only one layout_scroll_offset gives an offset for has it. */
	layout_unit scrolled_y;
	/*
	 * What the box and all inside it cover, from its own corner, and the size of its border box then, while nothing in it
	 * was laid out or moved since (cover_known; scroll.c).
	 */
	layout_unit cover[4];
	layout_unit cover_width;
	layout_unit cover_height;
	int cover_known;
	/* The pin of a fixed or sticky box of the tree whose build is pin_serial (an index in layout_tree.pins; 0: none). */
	uint32_t pin;
	uint64_t pin_serial;
	/* A fixed box's static position was moved to the scroll the tree was built for (position.c). */
	int static_scrolled;
	/* A box placed by an anchor follows it when the page scrolls, even a fixed one (set by the anchor functions). */
	int anchored;
	/* The box its anchor function found (set when anchored): where a sticky anchor's move is followed. */
	const struct layout_box *anchor_box;
	/* How many floats the box's context had as the layout of its content started. */
	size_t floats_before;
	/* How many columns a multicol container's flow was cut into, those past its end edge too. */
	int multicol_used;
	/* A multicol container's flow cut the box between columns (it has more than one fragment). */
	int fragmented;
	/* The box of a ::before or ::after pseudo-element (CSS_PSEUDO_ELEMENT_BEFORE or _AFTER), in the element's box; LAYOUT_PSEUDO_CONTENTS for one of an element that has no box. */
	int pseudo;
	/* The element of display: contents the box of a ::before or ::after is of (LAYOUT_PSEUDO_CONTENTS), or NULL. */
	struct dom_element *contents_of;
	/* A copy of a box that stands for a later part of it (in the next column), with nothing inside it. */
	int continuation;
	/*
	 * An inline box that holds blocks is cut around them (CSS 2.1 9.2.1.1): the box itself keeps only its blocks, and its
	 * runs of inline content before, between and after them go in parts of it: boxes of the same node and style.
	 * split_part is the sides a part has no edge on (bit 1: start, bit 2: end; a lead part has 2, a tail part 1, one
	 * between blocks 3), split_of the cut box a part belongs to, split_lead and split_tail the parts a cut box has
	 * before and after its blocks, split_done that its parts are made.  A cut box's style loses what applies to a
	 * block and not to an inline box (its sizes, transform, overflow and containment); split_style keeps the style as
	 * given, for scripts and transitions (NULL in other boxes).
	 */
	int split_part;
	struct layout_box *split_of;
	struct layout_box *split_lead;
	struct layout_box *split_tail;
	int split_done;
	const struct css_style *split_style;
	/* A flex container gave a table its whole height (captions included), not its grid box's (set while it is laid out). */
	int table_wrapper_height;
	/* Total outer height of top and bottom captions placed outside a table's grid box (0 when none). */
	layout_unit table_caption_top;
	layout_unit table_caption_bottom;
	/* A table's column elements (NULL: none). */
	struct layout_table_columns *table_columns;
	/* A list box's rows (NULL: the box is not a list box). */
	const struct layout_list_rows *list_rows;
	/* The boxes of a slider's track and thumb that the page has rules for (NULL: no rules), which stand outside the tree: only their styles and images are read (layout_range_place). */
	const struct layout_box *range_track;
	const struct layout_box *range_thumb;
	/* A text field's placeholder that the page has rules for (NULL: no rules), outside the tree as above: only its style is read. */
	const struct layout_box *placeholder;
	/* A date input's picker indicator that the page has rules for (NULL: no rules), outside the tree: only its style is read. */
	const struct layout_box *picker_icon;
	/* A table whose borders collapse, or one of its cells: the borders as resolved (NULL otherwise). */
	struct layout_collapsed *collapsed;

	/*
	 * While a vertical writing mode's domain is laid out in logical
	 * coordinates (logical.c): the box's physical style, kept in the tree's
	 * arena while its style is the logical one (NULL otherwise), and whether
	 * the box is the root being laid out in coordinates of its own.
	 */
	struct css_style *physical_style;
	int logical_root;
	/*
	 * Set on a horizontal item of a vertical flex or grid container while the container is laid out in its logical
	 * coordinates: the item's style is the one of a vertical item seen from there (its physical style is kept), and the
	 * mode of those coordinates (LAYOUT_SIDEWAYS_LR included).
	 */
	int turned;
	int turned_mode;
	/* Set while a flex container lays the item out: its main size is not definite for its children's percentages. */
	int height_indefinite;
	/* Set while a column measures its width with a picture at the picture's own height: the picture's height limits count, which its flex container applies otherwise. */
	int own_limits;

	/*
	 * What a block's layout was last made with (layout_block records it): the containing block's width, the room the
	 * floats beside the box left of it, the containing block's height, and the flags layout_reuse_inputs makes; a later
	 * tree takes the block as it is when its element and what is below it did not change and the same things are given
	 * again (reuse.c).
	 */
	layout_unit reuse_width;
	layout_unit reuse_room;
	layout_unit reuse_height;
	unsigned reuse_inputs;
	int reuse_recorded;
	/* Whether the box and all below it is plain flow that another tree may use as it is (set with the record). */
	int reuse_plain;
	/* Set while the box's content is the one the previous layout made, to be moved to where the box is by the final pass. */
	int reuse_skipped;
	/* Set with reuse_skipped when a flex container put back what an earlier tree's layout of the item made, instead of the block keeping it (the item's record holds its baselines then). */
	int replayed;
	/*
	 * Set while the box's own fields are those of another layout of it than the one its content is of (a flex
	 * container answered a size query from its record): walks into the content take the record's answers
	 * instead.  hollow is set when the layout the content is of used such answers below, so the content is not
	 * placed as a full layout places it.  No box of a finished tree has either.
	 */
	int sized;
	int hollow;
	/* Whether the box and all below it lays out from what it is given alone, plain or not (set with the record). */
	int reuse_sealed;
	/* Whether a box out of the flow below it (or itself) has its containing block above it (set with the record). */
	int reuse_escape;
	/* Whether a box out of the flow is below it (set with the record). */
	int reuse_oof;
	/* How far below its top the floats before it in its parent's context reached as its layout started (layout_floats_reach). */
	layout_unit reuse_float_entry;
	/* How far above its top its content in its parent's context was placed (negative margins; 0: not above). */
	layout_unit rise;
	/* How far down its align-content (or a button's centring) moved the block's content. */
	layout_unit content_shift;
	/* The floats the block's content left in its parent's formatting context (set with the record; NULL: none). */
	struct layout_kept_floats *kept_floats;
	/* How high the box was where it was too tall beside a float (NULL: it never was). */
	struct layout_tall *tall;
	/* The build that made the box (layout_tree.serial), and where the box's content box started after the final pass. */
	uint64_t born;
	layout_unit abs_x;
	layout_unit abs_y;
	/* How far the box's own transform moved its border box from where the layout placed it: the translation. */
	layout_unit transform_dx;
	layout_unit transform_dy;
	/* Motion-path transform state (allocated in tree->arena when offset-path is active; NULL otherwise). */
	struct layout_motion *motion;
	/* What the flex container the box is an item of remembers of its last layout (flex.c; NULL: nothing). */
	struct layout_memo *memo;
	/* The words the block's text was cut into, kept for its next layout in this tree (NULL: none), and the tree that last cut them (0: never). */
	struct layout_cuts *cuts;
	uint64_t cut_serial;
	/* A hash of the operations laid on the box (layout_trace_operation), kept while the tree traces; 0 otherwise. */
	uint64_t trace;
	/* The weight and the height of the box and all below it, for the tasks of a parallel layout (0: not weighed yet). */
	uint32_t task_weight;
	uint32_t task_height;
};

/*
 * The words a block's inline content was cut into, kept on the block's box from one of its layouts to the next in the
 * same tree: in a block the words do not read the width of (inline.c, inline_cuts_plain) they come out the same each time,
 * so a flex or grid container that lays its items out several times cuts each one once.  The tree lists every record,
 * and releases them all when its layout ends (layout_cuts_release), as a box may go on to the next tree.
 */
struct layout_cuts {
	struct layout_cuts *next;
	/* The box the words are kept on, whose cuts points back while it holds the record. */
	struct layout_box *box;
	/* The pieces and the boxes noted beside them (inline.c); both empty while the record holds no words. */
	struct wb_vector pieces;
	struct wb_vector lone;
	/* The tree that cut the words (0: none held), and what the fonts' picks held under as it did (text_select_serial). */
	uint64_t tree_serial;
	uint64_t select_serial;
	/* The bytes of the two vectors, counted against the tree's limit. */
	size_t bytes;
	/* What the cut found: a box repeats its borders on each line, one isolates its content, the lines are reordered. */
	int clones;
	int isolates;
	int bidi;
};

/*
 * A rectangle of the page in layout units from the document's top left:
 * the place a node takes (layout_node_bounds).
 */
struct layout_rect {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
};

/*
 * What the painting lays on a part of a text node's glyphs: a ground over
 * that part of one of its lines, and the glyphs drawn on it again in another
 * colour (the text an input method composes in an editing host, or the
 * character a kana input's caret covers there, which caret says; middle is
 * then the middle of that character across the page, as the caret may be
 * wider than it).
 */
struct layout_mark {
	const struct dom_node *node;
	struct layout_rect rect;
	layout_unit middle;
	uint32_t ground;
	uint32_t ink;
	int caret;
};

/* The marks a tree keeps: more would need a line narrower than any field's. */
#define LAYOUT_MARKS 32

/* The most custom highlights painted over one another at one place of a text: of more, the lowest are left out. */
#define LAYOUT_HIGHLIGHT_LAYERS 16

/* What one custom highlight (::highlight()) paints over the text of an element. */
struct layout_highlight_style {
	/* What its rules gave (CSS_HIGHLIGHT_*). */
	uint32_t declared;
	uint32_t background;
	uint32_t color;
	struct css_shadow shadows[CSS_SHADOWS];
	int shadow_count;
	/* The lines it draws (CSS_DECORATION_*), and how. */
	int lines;
	int line_style;
	uint32_t line_color;
	/* Whether the lines take the color of the text where they are. */
	int line_current;
	int line_thickness_kind;
	struct css_length line_thickness;
	struct css_length line_offset;
};

/* One highlight over a part of a text: its style (an index into styles), and its rank in the painting order (the lowest first). */
struct layout_highlight_layer {
	uint32_t style;
	uint32_t rank;
};

/* A part of a text node's data, from up to to, that the same highlights cover: count layers from first, in ascending ranks. */
struct layout_highlight_span {
	uint32_t from;
	uint32_t to;
	size_t first;
	size_t count;
};

/* The parts of one text node, in order and apart: count spans from first. */
struct layout_highlight_text {
	const struct dom_node *node;
	size_t first;
	size_t count;
};

/* The custom highlights of a tree's texts, made for one painting; the texts are ordered by their nodes' addresses. */
struct layout_highlights {
	struct wb_vector texts;
	struct wb_vector spans;
	struct wb_vector layers;
	struct wb_vector styles;
};

struct paint_picture;

/*
 * One name of a view transition (https://drafts.csswg.org/css-view-transitions-1/): the root or an element, what
 * was captured of its old state (an image of what was painted and where the border box was) and where its new
 * state's border box is.  The name is an atom.  A rectangle is a border box's size without its own transform (its
 * place is not kept in it); a map puts that box, from its top left, where it is seen in the viewport.
 */
struct layout_transition_name {
	struct vm_string *name;
	struct vm_string *classes;
	/* Whether the old state's box and the new one's are the root's (another element may take the root's name between them). */
	int is_root;
	int new_is_root;
	int has_old;
	int has_new;
	struct layout_rect old_rect;
	struct layout_rect new_rect;
	/* 3 by 3 in row order, CSS px (the last row 0 0 1 but for a perspective). */
	double old_map[9];
	double new_map[9];
	/* The elements captured (only their addresses are compared, no node is kept alive; NULL: none). */
	const struct dom_node *old_node;
	const struct dom_node *new_node;
	struct paint_picture *old_image;
	/*
	 * The declarations of the captured properties the group's rule takes (the new state's, or the old one's without one), and the
	 * old state's backdrop-filter, which the group's animation starts from; allocated, NULL before the capture.
	 */
	char *look;
	char *old_backdrop;
	/* Declarations a script's animation of a pseudo-element gives now, by the group, pair, old and new pseudo-elements. */
	char animated[4][192];
	/* The number its pseudo-elements' animations are kept by (CSS_PSEUDO_NAMED), given as the tree is made. */
	uint32_t serial;
};

/*
 * A view transition's state the layout and the painting read: its names in order and whether the pseudo-element
 * tree is shown (from when the new state is made until the transition ends).
 */
struct layout_transition {
	struct layout_transition_name *names;
	size_t count;
	size_t capacity;
	int show;
	/* Whether the document is a frame's (its canvas is transparent where it has no background). */
	int framed;
	/* The heap the generated names (match-element's) are atoms of. */
	struct vm_heap *heap;
	/* The user agent's rules for the names' pseudo-elements while the tree is shown (css_engine_set_transition_rules), allocated. */
	uint16_t *rules;
	size_t rules_length;
	/* The count of the names' numbers, which goes on from one transition to the next (the page's; NULL: none are given). */
	uint32_t *serials;
};

/*
 * A laid out page: the box tree, the arena the boxes live in and the size
 * the layout was made for.  While a layout runs, floats is the current
 * block formatting context's list of floats (float.c) and origin_x,
 * origin_y the content box of the block being laid out in that context's
 * coordinates.  image_lookup and image_context find the image of an
 * <img>, url_lookup a background image's.  measuring counts the
 * measurements of content laid out at a very wide width that are in
 * progress (shrink-to-fit, a flex item's content size); while one is, a
 * percentage of the containing width is indefinite, and a flex basis given
 * in percent is the content's size instead.
 */
/* How a pin moves the boxes it holds with the page's scroll (sticky.c, pin.c). */
#define LAYOUT_PIN_NONE		0
#define LAYOUT_PIN_FIXED	1
#define LAYOUT_PIN_STICKY	2
/* The pins of the scroller the drawing may move the content of (roll.c): its content, and a box that sticks to it. */
#define LAYOUT_PIN_ROLL		3
#define LAYOUT_PIN_ROLL_STICKY	4

/*
 * A pin: how far the page's sticky pass moves a box down at a scroll of
 * the page (layout_pin_shift), and how far it had moved it (baked) when
 * the pin was taken.  A fixed box moves by the scroll plus lead (lead is
 * the tree's scroll, negated).  A sticky box moves as sticky_axis moves it
 * against the viewport: lead is its top offset less the top of its border
 * box where the flow put it (has_lead: a top offset), trail the viewport's
 * height less its bottom offset less the bottom of that box (has_trail),
 * low and high the limits its containing block's content box less its
 * margins gives.
 * The content of the rolled scroller (LAYOUT_PIN_ROLL) moves up as the
 * scroller scrolls on from rolled.  A box that sticks to that scroller
 * (LAYOUT_PIN_ROLL_STICKY) moves so too, less how far it sticks: lead and
 * trail are as a sticky box's, against the scroller's scroll in place of
 * the page's.
 */
struct layout_pin {
	int kind;
	int has_lead;
	int has_trail;
	layout_unit lead;
	layout_unit trail;
	layout_unit low;
	layout_unit high;
	layout_unit baked;
	/* For the two kinds of a rolled scroller: the tree's pin that moves the scroller itself (0: none), and the place of its scroll its content was laid out at. */
	uint32_t outer;
	layout_unit rolled;
	/* Set for a LAYOUT_PIN_ROLL_STICKY pin whose box is limited by the scroller itself: that content box does not move with the content, so low and high are the rooms at rolled before they are cut at 0, and are moved and cut as the scroller scrolls. */
	int port_block;
};

/*
 * Where a sticky box stands and how far it may move along one axis
 * (layout_sticky_limits): the scroll container it is held in (NULL: the
 * viewport), the start and end of its border box where the flow put it,
 * how far it may move back (low, not above 0) and on (high, not below 0),
 * and its offsets from the start (has_lead) and the end (has_trail) of the
 * scrollport.
 */
struct layout_sticky_limits {
	const struct layout_box *port;
	layout_unit start;
	layout_unit end;
	layout_unit low;
	layout_unit high;
	int has_lead;
	int has_trail;
	layout_unit lead;
	layout_unit trail;
};

/* Why the drawing may not move a tree's boxes by their pins (layout_tree.pin_flags). */
#define LAYOUT_PIN_NESTED	0x1U	/* a sticky box moved inside another moving box, or held by a scrollport another box moves the box against */
#define LAYOUT_PIN_FOLLOW	0x2U	/* a box an anchor inside a sticky box places (it follows the sticky box from outside it) */
#define LAYOUT_PIN_ODD		0x4U	/* a fixed or sticky box the painting does not paint as a layer of its own (not a block) inside a moving box */

/* Why the drawing may not move the content of the rolled scroller (layout_tree.roll_flags, paint_list.roll_flags). */
#define LAYOUT_ROLL_GROUP	0x1U	/* the scroller is painted scaled, or in a group that turns, filters or blends it */
#define LAYOUT_ROLL_NESTED	0x2U	/* a box that sticks to the scroller is inside another or a scaled one, or a group of the content holds items of several pins */
#define LAYOUT_ROLL_ANCHOR	0x4U	/* an anchor places a box that does not move as the anchor does */
#define LAYOUT_ROLL_BACKGROUND	0x8U	/* a background of the scroller or its content is placed against another box */
#define LAYOUT_ROLL_PAGE	0x10U	/* the page does not move the scroller by the person's distance alone (page.c) */
#define LAYOUT_ROLL_TRANSITION	0x20U	/* a view transition is shown */
#define LAYOUT_ROLL_PINS	0x40U	/* the list's own pins may not move its items (paint_list.pin_flags) */

struct layout_tree;
struct layout_ahead;
struct paint_frame;
typedef int (*layout_frame_paint)(void *context, const struct dom_element *element, layout_unit width, layout_unit height, float zoom, struct paint_frame **out);
typedef uint64_t (*layout_frame_remote)(void *context, const struct dom_element *element, layout_unit width, layout_unit height, float zoom);

/*
 * The rectangle a clip-path clips a box's painting to, in pixels from its
 * border box's top left, and the horizontal and vertical radius of each of
 * its corners (top left, top right, bottom right, bottom left; half its size
 * for an ellipse).
 */
struct layout_clip_shape {
	float x;
	float y;
	float width;
	float height;
	float radius[4][2];
	/* Set for a url() whose clipPath is more than this rectangle and its corners, which is then drawn by layout_clip_cover. */
	int around;
};

/* A rectangle drawn over the picture of a replaced element, in the picture's pixels, and its colour (0xAARRGGBB). */
struct layout_overlay_rect {
	int x;
	int y;
	int width;
	int height;
	uint32_t color;
	int radius;
};

/* One line of ASCII text drawn over a replaced element's overlay, in overlay pixels (x: left edge, y: vertical centre). */
struct layout_overlay_text {
	int x;
	int y;
	int size;
	uint32_t color;
	char text[32];
};

/* The most rectangles drawn over one picture. */
#define LAYOUT_OVERLAY_RECTS	40U

/*
 * Gives the rectangles drawn over the picture of a replaced element whose picture is of a size in pixels (a video's
 * or audio's controls), at most capacity, in painting order, and an optional line of text in *text; dark is nonzero
 * under a dark colour scheme.  Returns the count of rectangles (0: none).
 */
typedef size_t (*layout_overlay_lookup)(void *context, const struct dom_element *element, int width, int height, int dark, struct layout_overlay_rect *rects, size_t capacity, struct layout_overlay_text *text);

/*
 * One cue a video's captions show: its words, where VTTCue's members put it
 * (line and position may be auto), its size (percent) and its alignment (0
 * center, 1 left, 2 right).
 */
struct layout_caption {
	const uint16_t *units;
	size_t length;
	double line;
	int line_auto;
	int snap;
	double position;
	int position_auto;
	double size;
	int align;
};

/*
 * Gives the cues a <video>'s captions show now, in the order they are placed,
 * and in *reserved the height its controls take at its bottom, in the pixels
 * of its picture (0: none).  Returns the count of cues.
 */
typedef size_t (*layout_caption_lookup)(void *context, const struct dom_element *element, const struct layout_caption **captions, int *reserved);

/* Finds the shape a clip-path url() of an element names for its border box of a size in pixels; 0 when it names no clipPath (nothing is clipped). */
typedef int (*layout_clip_lookup)(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom, struct layout_clip_shape *out);

/*
 * Draws what of an area of a box the <clipPath> a clip-path url() of an element names shows: pixels (pixel_width by
 * pixel_height, over area: x, y, width, height from the box's border box's top left, in layout pixels) white with
 * the coverage in the alpha.  width and height are the border box's.  Returns 0, or an errno for one that cannot be
 * drawn.
 */
typedef int (*layout_clip_cover)(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom,
    const float area[4], int pixel_width, int pixel_height, uint32_t *pixels);

/*
 * Gives the outline of the <clipPath> a clip-path url() of an element names, when it shows one path, polygon or polyline
 * and nothing else: polylines in layout pixels from the box's border box's top left, and their fill rule.  width and
 * height are the border box's.  *found is 0, with no lines, for any other clipPath (layout_clip_cover draws those).
 * Returns 0 or ENOMEM; the caller releases lines.
 */
struct vec_lines;
typedef int (*layout_clip_outline)(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom,
    struct vec_lines *lines, int *evenodd, int *found);

/*
 * Makes the program of the <filter> a filter url() of an element names, for a box: its filter region's units are of
 * box (x, y, width, height, from its border box's top left) and a userSpaceOnUse percentage is of view (width,
 * height: its border box), both in layout pixels before the painting's scales, under a zoom.  The program's lengths
 * are the pixels of a painting scaled by scale_x and scale_y from that top left; the caller gives it back with
 * free().  NULL in program for a url() that names no <filter> with a primitive and a region; returns 0 or ENOMEM.
 */
typedef int (*layout_filter_lookup)(void *context, const struct dom_element *element, const struct vm_string *url, const float box[4], const float view[2],
    float zoom, float scale_x, float scale_y, struct svg_filter_program **program);

/* How many font-family lists a tree remembers the faces of (layout_font_of), a power of two. */
#define LAYOUT_FONT_MEMO	64

/*
 * What layout_font_of picked for a font-family list, a weight and a style from the default face it started with:
 * the face and the composite the families gave (the families are atoms, which keep their address for the heap's life).
 * It holds while the text system's select_serial is the one it was picked under.
 */
struct layout_font_memo {
	uint64_t serial;
	const struct vm_string *families[CSS_FAMILIES_MAX];
	int family_count;
	uint32_t family_generics;
	uint16_t palettes[CSS_FAMILIES_MAX];
	int weight;
	int italic;
	/* What picks a variable font's instance: font-stretch, the optical size (0: none, or no font takes one) and font-variation-settings. */
	float stretch;
	float optical;
	const struct vm_string *variation_settings;
	int default_face;
	int face;
	int composite;
};

/*
 * One counter in scope while the boxes are built: its name (an atom), its value, the depth of the element that made it (its
 * siblings and their descendants see it), whether it counts down (a reversed list's), and whether an ol, ul or menu started it.
 */
struct layout_counter {
	const struct vm_string *name;
	int value;
	int depth;
	int reversed;
	int list;
};

/* A part of a tree laid out as a task of a group (fork.c): the box it is laid out under. */
struct layout_task {
	/* The box the task lays out: nothing above it is written by the task. */
	struct layout_box *root;
	/* Whether a layout in the task would have ended what the flex containers above the root remember (the caller of the group ends it after the join). */
	int touched_above;
	/* The lane the task runs on, and whether it ran a group of its own. */
	unsigned lane;
	int forked;
};

/* The state of the parallel layout of a build (fork.c). */
struct layout_par;

/* A box with content-visibility auto in the list of its tree. */
struct layout_auto {
	struct layout_auto *next;
	struct layout_box *box;
};

/* A box whose mask names a <mask> element of the document, or no picture now, in the list of its tree. */
struct layout_mask_box {
	struct layout_mask_box *next;
	const struct layout_box *box;
};

/*
 * What a scroll container scrolls over (layout_scroll_measure): the size of its
 * content with the padding around it, in layout units, and whether each axis
 * scrolls from the right or the bottom end.  The caller keeps it on its stack.
 */
struct layout_scroll_extent {
	layout_unit width;
	layout_unit height;
	int flip_x;
	int flip_y;
};

/*
 * An element whose scroll was past the end of what its box scrolls over, and
 * the place it is held at, in its document's pixels.  It lives in the tree's
 * arena and keeps no node alive: the page writes it back as it takes the tree,
 * before a script runs.
 */
struct layout_scroll_clamp {
	struct dom_element *element;
	double x;
	double y;
};

/*
 * The lines a box with -webkit-line-clamp has left to count, in the blocks of
 * its own formatting context (layout_tree.clamp).  It lives on the stack of
 * the layout of that box's content.
 */
struct layout_clamp {
	/* The box with the clamp. */
	const struct layout_box *root;
	/* The lines left to count; 0 when the last one was met. */
	int left;
	/* Whether the content was cut there: something in the flow follows that line. */
	int cut;
	/* What the last line was made with: the width of its content, the room's start and width, and whether it is its block's first. */
	layout_unit content;
	layout_unit line_left;
	layout_unit line_width;
	int first_line;
};

struct layout_tree {
	/* Gives the painted document an <iframe> shows in a viewport of a size (a reference the caller releases; NULL for none), for the painting. */
	layout_frame_paint frame_paint;
	/* Gives the number of the frame an <iframe> shows when its document commits apart (0: none), told the viewport's size, for the painting. */
	layout_frame_remote frame_remote;
	/* Gives the shape a clip-path url() names, for the painting. */
	layout_clip_lookup clip_lookup;
	layout_clip_cover clip_cover;
	layout_clip_outline clip_outline;
	/* Makes the program of a filter url(), for the painting. */
	layout_filter_lookup filter_lookup;
	/* Gives what is drawn over the picture of a replaced element (a video's controls), for the painting. */
	layout_overlay_lookup overlay_lookup;
	/* Gives the cues drawn over a video (its captions), for the painting. */
	layout_caption_lookup caption_lookup;
	/* The lines of the boxes measured last (NULL: not kept); the tree's owner has it, and releases it. */
	struct layout_line_index *line_index;
	struct wb_arena arena;
	/*
	 * The styles that boxes share, found by their bytes: a hash table of shared_style_room slots (a power of two; a free slot
	 * is NULL), shared_style_count of them taken and at most half, in the arena as the styles are.  NULL before the first style.
	 */
	const struct css_style **shared_styles;
	size_t shared_style_count;
	size_t shared_style_room;
	struct layout_box *root;
	/* Whether the document is in quirks or limited-quirks mode, where an inline box without text brings no strut to its line. */
	int line_height_quirk;
	struct text_system *text;
	/* The scope of the document's web fonts, which its styles' families are looked up in. */
	uint32_t font_scope;
	/* The element that blocked the document when the tree was built, outside which nothing is a pointer's target (NULL: none; only its address is compared, the tree keeps no node alive). */
	const struct dom_element *modal;
	/* The fonts the families picked, LAYOUT_FONT_MEMO of them in the arena (NULL: none are remembered). */
	struct layout_font_memo *font_memo;
	/* The text system's select_serial the fonts of every box were prepared under (box_fonts_prepare; 0: not all were), and whether the build gave a list item taken from the previous tree another marker. */
	uint64_t font_prepared;
	int marker_taken;
	/* The counters in scope in the document order of the build, and how many quotes are open (freed when the walk ends). */
	struct layout_counter *counters;
	size_t counter_count;
	size_t counter_capacity;
	size_t counter_floor;
	int quote_depth;
	/* The number the list item built last took (its list-item counter's value), for its marker. */
	int list_value;
	/*
	 * Whether the build met content that moves a quote, or a style with a counter property: of the whole tree once built
	 * (box_unskip builds nothing apart in such a tree), and, while an element's boxes are built, of that part alone (each
	 * box keeps its own in ordered).
	 */
	int ordered_content;
	/* The same of a slot of a shadow tree (each box keeps its own in slotted). */
	int slotted_content;
	/*
	 * The names of the counters that the content built so far read, those of the element being built from read_mark on
	 * (box.c); each box keeps its own (counter_reads).  counter_read: anything built read one (box_unskip builds nothing
	 * apart then).
	 */
	const struct vm_string **read_names;
	size_t read_count;
	size_t read_capacity;
	size_t read_mark;
	int counter_read;
	/* The computing ahead of the styles while the boxes are built (NULL otherwise). */
	struct layout_ahead *ahead;
	/* Whether the parts of the build are timed (BROWSER_LAYOUT_PAR_PROFILE), read once when the build begins. */
	int construct_profile;
	layout_unit viewport_width;
	layout_unit viewport_height;
	layout_unit document_height;
	/* The document's height as its root's margin box and the boxes out of the flow take it, before what reaches below them is measured. */
	layout_unit document_base;
	/*
	 * The block whose inline boxes are being placed as containing blocks (NULL: none yet), the line of the last of them,
	 * and a piece of that line known to come before the boxes still to place (0: the line's first).
	 */
	const struct layout_box *inline_block;
	size_t inline_line;
	size_t inline_item;
	/* The lowest bottom of the boxes out of the flow that document_height leaves out, each lying before the side scrolled from. */
	layout_unit before_start_bottom;
	struct wb_vector *floats;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_image_lookup image_lookup;
	layout_url_lookup url_lookup;
	void *image_context;
	/* The document the tree is built from, whose style URLs url_lookup is asked for (the tree does not keep it alive). */
	const struct dom_document *document;
	/* The engine the tree is built with, which image_lookup is asked with for a box's <mask> element (read only while the boxes are made; not kept alive). */
	struct css_engine *css;
	layout_image_variant image_variant;
	/* Asked with a style's URL whose picture the tree has none of, for the painting (NULL: none is waited for). */
	layout_image_pending image_pending;
	int measuring;
	/* The min-content measurements in progress (a break at overflow-wrap: break-word does not count in one). */
	int narrowest;
	/* The min-content measurement innermost in progress (its measuring count, 0 when a max-content one is inside it or none is). */
	int narrowest_level;
	/* The max-content measurement in progress (its measuring count, 0 for none) and the box it measures. */
	int max_content_level;
	const struct layout_box *max_content_root;
	/* The content height of the current containing block, when it is definite. */
	layout_unit containing_height;
	int containing_height_definite;
	/* The scroll containers that snap, in tree order (snap.c), in the arena; none in a document no style of which snaps. */
	const struct layout_box **snappers;
	size_t snapper_count;
	/* The sticky boxes in tree order and the page scroll they are placed for (sticky.c). */
	struct layout_box **sticky;
	size_t sticky_count;
	layout_unit sticky_scroll;
	layout_unit sticky_scroll_x;
	/* Set by the page before it paints: the display list is to say whether the pins may move its items (paint_list.pins_apart). */
	int check_pins;
	/* The pins of the sticky boxes (pins[0] none, pins[i + 1] the sticky[i]'s), the index of each one's nearest sticky box above it (-1: none), and why the drawing may not move them (LAYOUT_PIN_*).  Set together with sticky and sticky_count: pins and pin_up are not NULL while sticky_count is not 0. */
	struct layout_pin *pins;
	uint32_t pin_count;
	int32_t *pin_up;
	unsigned pin_flags;
	/*
	 * The scroller the drawing may move the content of (roll.c; NULL: none) and its pins: roll_pins[0] its content, the
	 * others the boxes that stick to it.  Their numbers follow those of pins (layout_roll_base).  roll_of gives, for the
	 * pin of a box of sticky inside the scroller, the one that stands for it.  roll_flags tells why the drawing may not
	 * move the content (LAYOUT_ROLL_*).
	 */
	const struct layout_box *roll_box;
	struct layout_pin *roll_pins;
	uint32_t roll_count;
	uint32_t *roll_of;
	unsigned roll_flags;
	/* The box the anchors were last looked at for (NULL: none), and whether one ties a box it moves to one it does not. */
	const struct layout_box *roll_anchor_box;
	int roll_anchored;
	/* How far above and below its clip the content of the rolled scroller is painted (0: as of any scroller). */
	layout_unit roll_room[2];
	/* The scroll of the viewport the tree is built for (fixed boxes are placed in the viewport at that scroll); sticky.c moves them from it. */
	layout_unit scroll_x;
	layout_unit scroll_y;
	/* Whether a box may stand elsewhere for another scroll that sticky.c does not move it to (one an anchor places, a fixed one that is not a block): the tree stands for its own scroll only. */
	int scroll_apart;
	/* A layout a script forced placed a box by its position-try-fallbacks without remembering the option; the next rendering does (position.c). */
	int try_pending;
	/* The placing of the boxes out of the flow: which pass it is (layout_box.placed_pass names the pass that placed a box). */
	int position_pass;
	/* The writing mode whose logical coordinates the boxes are being laid out in (horizontal-tb outside any vertical domain). */
	int logical_mode;
	/* The view transition being shown or measured (not owned), and whether this build is the measuring one. */
	const struct layout_transition *transition;
	/* The line clamp the blocks being laid out count their lines for (NULL: none); a new formatting context has none. */
	struct layout_clamp *clamp;
	/* The sides of text-box-trim the block being laid out takes from its ancestors (0 but for the first or last child in the flow of one that trims). */
	unsigned char trim_inherited;
	/* The elements whose scroll was held at an end as their content was moved (scroll.c). */
	struct layout_scroll_clamp *scroll_clamps;
	size_t scroll_clamp_count;
	/* Whether a box was placed by an anchor that a scroll moves (it is placed again when a scroll was held). */
	int anchor_followed;
	/* Whether boxes that are not plain flow may be taken from the previous tree (it was laid out in a viewport of the same size). */
	int reuse_sealed_ok;
	/* How many boxes with columns are having their flow laid out (the cut reads the positions below them as the flow left them). */
	int in_columns;
	/* Which build made the tree (boxes carry it), and whether it records what its blocks were laid out with for a later tree. */
	uint64_t serial;
	/* The build of the previous tree whose boxes this one took and whose memory it has (0: it took none). */
	uint64_t adopted_serial;
	int cached;
	/* Whether the content of the boxes with content-visibility hidden is made (a tree built to answer what a script asks of a skipped content). */
	unsigned char unskip;
	/* The elements with a box that can skip its content, other than by content-visibility hidden (in the arena; for the page to judge the ones of content-visibility auto and to remember the sizes): the ones the build made in tree order, then the ones of the boxes taken from the previous tree. */
	struct layout_auto *auto_first;
	struct layout_auto *auto_last;
	/* The boxes whose masks may come, go or change with the document's elements (in the arena; the page marks them), listed as those of auto_first are. */
	struct layout_mask_box *mask_first;
	struct layout_mask_box *mask_last;
	/* How many trees of boxes the arena holds besides its own (each one that a tree took boxes from). */
	unsigned reuse_age;
	/* The bytes the last tree built whole took, which the arena holds besides what its dead boxes keep. */
	size_t reuse_base;
	/*
	 * The previous tree the boxes may be taken from (reuse.c; NULL: none), and how much of it was: the
	 * boxes that could be taken, the blocks that kept their layout, and the boxes that were taken.
	 */
	struct layout_reuse *reuse;
	uint64_t reuse_roots;
	uint64_t reuse_grafts;
	uint64_t reuse_boxes;
	/* The bytes of the arena counted as the process's layout memory when the tree was built (layout_release gives them back). */
	size_t stats_bytes;
	/* Whether a box of a vertical writing mode was made in this build (box_new): the build marks the boxes in one. */
	int vertical_seen;
	/* Whether a text box whose style has a text-transform was made in this build (box_new). */
	int transform_seen;
	/* Whether a text of a document with a bidirectional formatting character was put in a box in this build. */
	int bidi_controls_seen;
	/*
	 * Whether the flex containers remember the layouts of their items (during the layout of the root, and of the
	 * boxes out of the flow, in their passes), the number of the pass (a record of another is no record: the pass number is unique to the tree), how many
	 * items hold a record, and how often a layout was left out because the item was as the same layout leaves it
	 * (the same call again, or its measured height, or its stretch to the height it already has).
	 */
	int memo_on;
	uint64_t memo_epoch;
	size_t memo_live;
	uint64_t memo_same;
	uint64_t memo_measured;
	uint64_t memo_stretch;
	/* How many layouts of items the flex containers made (those not left out). */
	uint64_t memo_laid;
	/* Every record of the words kept for the blocks (struct layout_cuts), and the bytes they hold; released when the layout ends. */
	struct layout_cuts *cuts;
	size_t cuts_bytes;
	/*
	 * Set (counted) while a flex container measures an item's content height, when only the sizes of what is
	 * laid out are read; and how many size queries were answered without a layout (entries made above them are hollow).
	 */
	int sizing;
	uint64_t hollows;
	/* Set around the layout of a row item at its width (it is the lead one), and while a record may not stand in for a layout. */
	int replay_lead;
	int replay_off;
	/* How many of the boxes being laid out are tried beside floats, one in another. */
	int beside_depth;
	/* How many boxes of another writing mode than the system they are laid out in are being laid out, one inside the other (layout_block_kept). */
	int across_depth;
	/* Whether the boxes fold the operations laid on them into their trace (set when the tree is built; layout_trace_enable). */
	int trace;
	/* The build's state of its parallel layout (NULL: it is serial), and the task this copy of the tree is run by (NULL: it is the tree itself). */
	struct layout_par *par;
	struct layout_task *task;
	/* What the foreignObject whose box is being built is placed by (foreign.c hands it to the element's box; NULL: none). */
	struct layout_svg_fo *foreign_next;
	/*
	 * The painting order layout_stacking_kept made of the tree (in the arena: stack_count turns, room for stack_room), the
	 * index the normal flow is painted at in it, and whether it stands for the tree as it is (0: it is made again when asked).
	 */
	struct layout_stack_entry *stack_turns;
	size_t stack_count;
	size_t stack_room;
	size_t stack_flow;
	int stack_kept;
	/* How many times that order was made: an order asked for again after it was forgotten takes another number. */
	uint64_t stack_serial;
	/*
	 * The reaches hit.c keeps in the boxes: 0 when no point was searched since a box last moved, 1 when one was and there are
	 * no reaches, else the number of the reaches that stand (layout_box.hit_serial), which no other tree has.
	 */
	uint64_t hit_serial;
	/* How many boxes the searches looked at while hit_serial was 1, and how many the last making of the reaches walked (0: none was made). */
	uint64_t hit_looks;
	uint64_t hit_boxes;
	/* The focused element while the view has its program's focus (NULL: none), which the painting shows (a list box's chosen rows); the page sets it before each painting. */
	const struct dom_element *focused;
	/* The slider the main button is held on (NULL: none), which the painting shows pressed; set with focused. */
	const struct dom_element *range_pressed;
	/*
	 * The marks the painting draws on text, in their painting order, set with
	 * focused; composition_marked says they show the text composed in an
	 * editing host, whose caret then takes composition_ink.
	 */
	struct layout_mark marks[LAYOUT_MARKS];
	size_t mark_count;
	int composition_marked;
	uint32_t composition_ink;
	/* The custom highlights over the tree's texts, only while it is painted (NULL after, and without any). */
	const struct layout_highlights *highlights;
	/*
	 * The text nodes a ::selection rule paints (struct dom_node *, in the order of their addresses), kept from the last table
	 * until the next for the engine's own color not to be laid over them; freed with the tree.
	 */
	struct wb_vector selection_texts;
	/* The focused field whose selection a ::selection rule paints, and its style, kept as the texts are (NULL: none). */
	const struct dom_element *selection_control;
	struct layout_highlight_style selection_style;
	/*
	 * The caret of a kana input, set with focused: the text control whose
	 * caret is a block over the next character (NULL: none), and whether the
	 * editing host's caret stands at its line's end, where it is a block one
	 * character wide (a block over a character there is a mark).
	 */
	const struct dom_element *caret_block_control;
	int caret_block_end;
};

/*
 * The block formatting context a box's layout started a new one inside of
 * (float.c): its floats and the origin of the box's content box in it.
 */
struct layout_context {
	struct wb_vector *floats;
	layout_unit origin_x;
	layout_unit origin_y;
	/* The line clamp of the context outside, which the new one does not count. */
	struct layout_clamp *clamp;
};

/* The layout (box.c, block.c, inline.c, float.c, position.c, replaced.c, dump.c, hit.c). */
/*
 * Lays a document out as layout_build does, taking the content of the blocks of previous (the last complete tree
 * of the same document, laid out for the same style engine, fonts, images and size; NULL: none) that did not
 * change since: the elements whose DOM_CHANGED_LAYOUT and DOM_CHANGED_LAYOUT_BELOW bits are clear, whose styles
 * and layout inputs are the same.  The tree is what layout_build makes; previous is only read.  The tree takes the
 * memory of the boxes left behind with the ones it takes: it is built whole once it holds more than twice what the last
 * whole one took and slack bytes besides.
 */
int layout_build_reusing(struct layout_tree *tree, struct layout_tree *previous, int cached, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, size_t slack);
/* Lays the document out with the content of the boxes with content-visibility hidden made too, for what a script asks of a node in skipped content (it is not painted). */
int layout_build_unskipped(struct layout_tree *tree, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition);
/*
 * Lays out only the content of one box of a laid out tree whose content-visibility is hidden (holder: an element's box,
 * or a details element's ::details-content box), as layout_build_unskipped lays it out: the tree's root stands for
 * holder and goes up into holder's tree, which must stand as it is while the tree is kept.  *made is 0 when the content
 * cannot be laid out apart alike (nothing is left: the whole tree is to be made).
 */
int layout_build_unskipped_within(struct layout_tree *tree, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_box *holder, int *made);
/* Brings the style of every element a tree would be made of up to date (css_engine_restyle), before the tree is made; ENOENT when the engine keeps no styles (nothing was done). */
int layout_restyle(struct css_engine *css, struct dom_document *document);
/* Whether an element is a loaded <object>, whether it has no boxes of its children's (contents: its display is contents), and whether the restyle walk leaves its children alone. */
int layout_element_loaded_object(const struct dom_element *element);
int layout_element_sized_embed(const struct dom_element *element);
int layout_element_childless(const struct dom_element *element, int contents);
int layout_element_restyle_childless(const struct dom_element *element, int contents);

/* What box_build_element makes of an element of a style: its kind and how it stands. */
struct layout_kind {
	int kind;		/* LAYOUT_BLOCK, LAYOUT_INLINE, LAYOUT_LINE_BREAK or LAYOUT_REPLACED */
	int replaced;
	int is_control;
	int is_bare;		/* a checkbox or radio of appearance none: its own ::before and ::after only */
	int is_iframe;
	int is_loaded_object;
	int atomic;
	int out_of_flow;
	int floating;		/* CSS_FLOAT_* */
};

/*
 * Fills kind for an element of a style (the button's change made: layout_button_style).  root: the element has no
 * parent box.  imaged: an image was found for it (an <svg> or an <object>).
 */
void layout_kind_of(const struct dom_element *element, const struct css_style *style, int root, int imaged, struct layout_kind *kind);

/* The URL of the picture an element of a style shows in place of its content (content: url()), or NULL. */
const struct vm_string *layout_content_url(const struct dom_element *element, const struct css_style *style);

/* Makes an HTML button of an inline-level display an inline block (HTML's button layout), in place. */
void layout_button_style(const struct dom_element *element, struct css_style *style);
int layout_build(struct layout_tree *tree, struct css_engine *css, struct text_system *text, struct dom_document *document, layout_image_lookup image_lookup, layout_url_lookup url_lookup, void *image_context, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition);
void layout_box_model(struct layout_box *box, layout_unit containing_width);
void layout_auto_margins(struct layout_box *box, layout_unit containing_width);
int layout_replaced_is_canvas(const struct layout_box *box);
int layout_replaced_compressible(const struct layout_box *box);
/* Tells whether a percentage of a replaced box's style makes its narrowest width nothing. */
int layout_replaced_compressed(const struct layout_box *box);
/* Finds the width the percentages of a replaced box's widths are of: a control in the no room of a narrowest measurement has none. */
layout_unit layout_replaced_basis(const struct layout_tree *tree, const struct layout_box *box, layout_unit containing_width);
int layout_replaced_ratio(const struct layout_box *box, float *ratio);
int layout_svg_natural(const struct layout_box *box, struct layout_natural *natural);
int layout_replaced_sideways(const struct layout_box *box);
int layout_replaced_fills(const struct layout_box *box);
/* Builds the box of one element under a box, and of what is inside it (as the build of the children does): the boxes foreign.c makes of an svg's foreignObject elements. */
int layout_build_element(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *parent_style, struct layout_box *parent, int depth);
/* The <mask> element of a document that a url() of a mask names by its fragment (NULL: none). */
struct dom_element *layout_mask_element(struct dom_document *document, const struct vm_string *url);
int layout_url_names_fragment(const struct vm_string *url);
/*
 * Makes the boxes of the foreignObject elements of an svg whose picture the box shows (an absolute block each, under
 * the svg's box), and marks the box; element is the svg, style its style.
 */
int layout_svg_foreign_build(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, const struct css_style *style, struct layout_box *box, int depth);
/* Gives the style of a foreignObject's box what its svg's picture makes of it: an absolute block cut to its rectangle, moved and scaled by the svg_fo of fo (written by the layout of the svg). */
void layout_svg_foreign_style(struct css_style *style, struct layout_svg_fo *fo);
/* Places a foreignObject's box in its svg's content box, by the svg's viewBox and the transforms between them; svg is laid out (its size is known). */
int layout_svg_foreign_fit(struct layout_tree *tree, const struct layout_box *svg, struct layout_box *box);
/* Gives how far (CSS pixels: left, top, right, bottom) a covered foreignObject's filters reach out of its box, which its cover covers too. */
void layout_svg_cover_reach(const struct layout_box *box, float reach[4]);
void layout_replaced_size(struct layout_box *box, layout_unit containing_width, layout_unit room, layout_unit containing_height, int height_definite);
void layout_absolute(struct layout_box *box, layout_unit x, layout_unit y);
layout_unit layout_placed_top(const struct layout_box *box);
void layout_flow_shift(const struct layout_box *box, layout_unit *dx, layout_unit *dy);
int layout_is_positioned(const struct layout_box *box);
/* Tells whether a box and what is in it are neither painted nor hit: hidden with its anchor, or turned away with its backface hidden. */
int layout_box_unseen(const struct layout_box *box);
int layout_makes_context(const struct layout_box *box);
/* Tells whether a box of an element can take what a new style of the element paints of it, and its transform, and stay what a layout would make. */
int layout_box_paint_patchable(const struct layout_tree *tree, const struct layout_box *box, const struct css_style *from);
/* Tells whether a box's transform is not the one a style of its element has (layout_box_patch_paint moves the box then). */
int layout_box_transform_differs(const struct layout_box *box, const struct css_style *from);
/* Tells whether two boxes paint the same values of what layout_box_patch_paint gives a box. */
int layout_box_paint_same(const struct layout_box *box, const struct layout_box *other);
/* Gives a box the values a style of its element has of what is painted of it, and its transform (the box stays what it was made of, moved and scaled as a layout would): 0 or ENOMEM. */
int layout_box_patch_paint(struct layout_tree *tree, struct layout_box *box, const struct css_style *from);
/* Whether a box already has every value of what is painted of it but its transform that a style of its element has (layout_box_patch_paint would change nothing else). */
int layout_box_paint_alike(const struct layout_box *box, const struct css_style *from);
int layout_is_layered(const struct layout_box *box);
/* The innermost positioned inline box around a piece of a block's lines up to the block, whose turn paints it (NULL: the block's painting). */
const struct layout_box *layout_line_layer(const struct layout_box *piece, const struct layout_box *block);
/* Tells whether a line holds a piece of an inline box of its block (the box's own, or one of a box inside it). */
int layout_line_has(const struct layout_line *line, const struct layout_box *block, const struct layout_box *box);
/* Where the last run of lines of an inline box was found in a block: the next one is looked for from there. */
struct layout_run_hint {
	const struct layout_box *block;
	size_t line;
};
/* Finds the run of a block's lines that hold pieces of an inline box (consecutive lines), from the first to past the last: 1, or 0 when there is none.  The search starts at the hint and goes outwards, as the boxes' turns mostly come in tree order or its reverse. */
int layout_inline_line_run(const struct layout_box *block, const struct layout_box *box, struct layout_run_hint *hint, size_t *from, size_t *to);
/* The most clipping boxes a layer is clipped or searched inside of: what the renderers keep (PAINT_CLIP_DEPTH). */
#define LAYOUT_CLIP_DEPTH	64
int layout_z_index_applies(const struct layout_box *box);
int layout_in_top_layer(const struct layout_box *box);
struct layout_box *layout_above(const struct layout_box *box);
/* The axes layout_size_steady is asked of. */
#define LAYOUT_STEADY_WIDTH	0x1U
#define LAYOUT_STEADY_HEIGHT	0x2U
/* Tells whether a box of the tree that stands keeps its width or height whatever changes inside it, as long as nothing else does (steady.c). */
int layout_size_steady(struct css_engine *css, const struct layout_box *box, unsigned axes);
int layout_paint_scale(const struct layout_box *box, float *scale_x, float *scale_y, layout_unit *origin_x, layout_unit *origin_y);
/*
 * Motion-path state held by a box with an active offset-path (layout/motion.c).
 */
struct layout_motion {
	struct css_matrix matrix;
	float view_width;
	float view_height;
	int set;
};

struct vec_path;
int layout_motion_point(const struct vec_path *path, float distance, int percent, int *closed, float *x, float *y, float *angle);
void layout_motion_place(struct layout_box *box, layout_unit x, layout_unit y);

/*
 * The map the painting applies to a box and what is inside it, about the origin (in the document's layout units): for
 * d = p - origin, w = 1 + g d.x + h d.y and p' = origin + (a d.x + c d.y + e, b d.x + d d.y + f) / w.  e, f, g and h are
 * zero but under a perspective (e and f in layout units, g and h for each layout unit).
 */
struct layout_paint_map {
	float a, b, c, d;
	float e, f, g, h;
	layout_unit origin_x, origin_y;
};

/* The least w a point is divided by: what is nearer is behind the viewer. */
#define LAYOUT_MAP_NEAR	0.05f

/* Puts a point (layout units) where a map puts it; 0 when it is behind the viewer, its place then being that of the nearest depth drawn. */
int layout_map_point(const struct layout_paint_map *map, float x, float y, float *out_x, float *out_y);
/* Finds the point a map puts at a place; 0 when there is none. */
int layout_map_back(const struct layout_paint_map *map, float x, float y, float *out_x, float *out_y);
int layout_paint_map(const struct layout_box *box, struct layout_paint_map *out);
/* The map of a box's own transform to its parent's plane, leaving out the chain of a 3D rendering context. */
int layout_paint_map_own(const struct layout_box *box, struct layout_paint_map *out);
/* The box whose parent's plane a box's map leads to: the box itself, or the topmost box of the preserve-3d boxes it stands in. */
const struct layout_box *layout_map_root(const struct layout_box *box);
/* Tells whether a box is a plane of its own in a 3D rendering context (transformed, inside preserve-3d). */
int layout_box_in_3d(const struct layout_box *box);
/* The box whose maps go on from a box's: its parent, or the box above its 3D rendering context for a plane of it. */
struct layout_box *layout_map_above(const struct layout_box *box);
/* How far a box's middle is toward the viewer (CSS pixels), in the space of its map's root. */
float layout_map_depth(const struct layout_box *box);
int layout_paint_map_plain(const struct layout_box *box, const struct layout_paint_map *map);
void layout_map_bounds(const struct layout_paint_map *map, layout_unit *bounds);
int layout_layer_clips(const struct layout_box *layer, const struct layout_box **around, int max);
void layout_inline_offset(const struct layout_box *box, const struct layout_box *block, layout_unit *dx, layout_unit *dy);
int layout_contains_absolute(const struct layout_box *box);
/*
 * The containment of a box: its contain bits and what a container type and content-visibility add (size 1, layout 2,
 * paint 4, style 8, inline-size 16).  content-visibility auto brings layout, paint and style; hidden brings size too.
 * What applies goes by the box (css-contain-2): only style containment to a non-atomic inline box and to a table's
 * rows, row groups and columns, and no size containment to a table or a cell.  content-visibility hidden still skips
 * a cell's content and sizes it as empty, but not a table's: a table is laid out with its content, with the layout,
 * paint and style containment content-visibility brings.  A float, a box out of the flow and an item of a flex or grid
 * container are blockified: a cell or a row there is a block, an inline table a table.
 */
static inline unsigned
layout_containment(
	const struct layout_box *box)
{
	unsigned bits;
	int display;
	int above;

	/* The box's display as it is laid out. */
	display = box->style->display;
	above = box->parent != NULL ? box->parent->style->display : CSS_DISPLAY_BLOCK;
	if (box->floating != CSS_FLOAT_NONE || box->out_of_flow || above == CSS_DISPLAY_FLEX || above == CSS_DISPLAY_INLINE_FLEX ||
	    above == CSS_DISPLAY_GRID || above == CSS_DISPLAY_INLINE_GRID)
		display = display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_INLINE_TABLE ? CSS_DISPLAY_TABLE : CSS_DISPLAY_BLOCK;

	/* What the style asks for, without size containment where it does not apply. */
	bits = box->style->contain;
	if (box->style->container_type == CSS_CONTAINER_SIZE)
		bits |= 1U | 2U | 8U;
	else if (box->style->container_type == CSS_CONTAINER_INLINE_SIZE)
		bits |= 16U | 2U | 8U;
	if (display == CSS_DISPLAY_TABLE_CELL)
		bits &= ~(1U | 16U);
	if (box->style->content_visibility != 0)
		bits |= 2U | 4U | 8U;
	if (box->style->content_visibility == 2 || box->unskipped || box->auto_skipped)
		bits |= 1U | 2U | 4U | 8U;
	if (display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_INLINE_TABLE)
		bits &= ~(1U | 16U);

	/* Only style containment where no other applies. */
	if (box->kind == LAYOUT_INLINE || display == CSS_DISPLAY_TABLE_ROW || display == CSS_DISPLAY_TABLE_ROW_GROUP ||
	    display == CSS_DISPLAY_TABLE_COLUMN)
		bits &= 8U;
	return bits;
}

/*
 * Tells whether containment on the root element or its first HTML body child
 * stops propagation of body properties to the viewport, canvas, and initial
 * containing block (css-contain-2 section 2).
 */
static inline int
layout_propagation_stopped(
	const struct layout_box *root)
{
	const struct layout_box *child;

	if (root == NULL)
		return 0;

	/* Containment on the root element stops propagation from the body. */
	if (root->style != NULL &&
	    (root->style->contain != 0 ||
	     root->style->container_type != CSS_CONTAINER_NORMAL ||
	     root->style->content_visibility != 0))
		return 1;

	/* Containment on the first HTML body child also stops propagation. */
	for (child = root->first_child; child != NULL; child = child->next) {
		if (child->node == NULL || !dom_element_is(child->node, DOM_NS_HTML, DOM_TAG_BODY))
			continue;
		if (child->style != NULL &&
		    (child->style->contain != 0 ||
		     child->style->container_type != CSS_CONTAINER_NORMAL ||
		     child->style->content_visibility != 0))
			return 1;
		break;
	}
	return 0;
}

/*
 * Whether content-visibility of a style (hidden, or auto) can skip the content of a box of a kind (enum layout_box_kind), or
 * a contain-intrinsic-size with auto has the box remember its size; hidden always skips, auto while the content is not near
 * the viewport (layout_auto_skips).  item is 1 for an in-flow item of a flex or grid container, which is made a block
 * whatever its display (a table stays a table).
 * It applies where size containment can: not to an inline box that is not atomic, nor to a table's rows and row groups
 * (css-contain-2), nor to a table; a cell's content is skipped all the same.
 */
static inline int
layout_skippable(
	int kind,
	const struct css_style *style,
	int item)
{
	/* Neither content-visibility nor an auto size asks anything of the box. */
	if (style->content_visibility == 0 && style->contain_intrinsic_auto[0] == 0U && style->contain_intrinsic_auto[1] == 0U)
		return 0;

	if (style->display == CSS_DISPLAY_TABLE || style->display == CSS_DISPLAY_INLINE_TABLE)
		return 0;
	if (item)
		return 1;
	if (kind == LAYOUT_INLINE)
		return 0;
	return style->display != CSS_DISPLAY_TABLE_ROW && style->display != CSS_DISPLAY_TABLE_ROW_GROUP;
}

/* Whether content-visibility auto of a style skips the content of its element now: the page judges the elements of the document, and did not find it shown. */
static inline int
layout_auto_skips(
	const struct dom_element *element,
	const struct css_style *style)
{
	return style->content_visibility == 1 && element->node.document->auto_judged && element->auto_state != DOM_AUTO_SHOWN;
}

/* Whether the content of an element's box is skipped now (layout_skippable, by content-visibility hidden or auto). */
static inline int
layout_skips_content(
	const struct dom_element *element,
	int kind,
	const struct css_style *style,
	int item)
{
	int skippable;
	int skips;

	/* A style without content-visibility skips nothing. */
	if (style->content_visibility == 0)
		return 0;

	/* A box whose content can be skipped, by hidden always, */
	skippable = layout_skippable(kind, style, item);
	if (!skippable)
		return 0;
	if (style->content_visibility == 2)
		return 1;

	/* and by auto as the page judged the element. */
	skips = layout_auto_skips(element, style);
	return skips;
}

/* The density of the image a box shows (the image's pixels per CSS pixel; 1 unless the box's element named another). */
static inline float
layout_image_density(
	const struct layout_box *box)
{
	return box->image_density > 0 ? box->image_density : 1.0f;
}

/*
 * The picture a replaced box is sized by: its image, or what the SVG document it shows tells of its size, or NULL (also
 * under size containment, where the size and the ratio are not the picture's).
 */
static inline const struct img_bitmap *
layout_replaced_picture(
	const struct layout_box *box)
{
	unsigned contained;

	/* One under size containment, of either axis, is sized by no picture. */
	contained = layout_containment(box) & 17U;
	if (contained != 0U)
		return NULL;
	return box->image != NULL ? box->image : box->shape;
}

/* Whether the content of a laid out box is skipped (it has no boxes in a tree that is not an unskipped one). */
static inline int
layout_box_skips(
	const struct layout_box *box)
{
	return box->style->content_visibility == 2 || box->auto_skipped;
}

/* Tells whether the build skips the content of an element of a style, before its box is made. */
int layout_element_skips(const struct dom_element *element, const struct css_style *style, const struct css_style *parent_style);
/* Tells whether an element of a style is a closed details that has boxes for its first summary alone; 0 or the error of the computation. */
int layout_details_closed(struct css_engine *css, struct dom_element *element, const struct css_style *style, int *closed);
int layout_contains_fixed(const struct layout_box *box);
/* Whether a box is a fixed box that no ancestor contains: it stays where the viewport is as the page scrolls. */
int layout_fixed_to_viewport(const struct layout_box *box);
int layout_before_scroll_start(const struct layout_tree *tree, const struct layout_box *box);

/*
 * Records a write to the style of a box that was not found to be written when it was made (box.c): counted
 * once a box (layout.styles.late.count), and the process stops when BROWSER_LAYOUT_LATE_ABORT is 1 in the
 * environment.
 */
void layout_style_late(struct layout_box *box);

/*
 * Gives a box a copy of its style of its own, when it shows one that boxes share, and returns the copy (NULL when there
 * is no memory for it, and the box keeps the shared one).  A pointer to the box's style taken before is not to the copy.
 */
struct css_style *layout_style_own(struct layout_tree *tree, struct layout_box *box);

/*
 * Gives the style of a box for the layout to write: the box's own copy, made now when the box shares its
 * style.  A box not found to be written when it was made is recorded (layout_style_late).  NULL when there is no
 * memory for the copy.
 */
static inline struct css_style *
layout_style_w(
	struct layout_tree *tree,
	struct layout_box *box)
{
	if (box->writable == LAYOUT_WRITABLE_NO)
		layout_style_late(box);
	if (box->own_style == NULL)
		return layout_style_own(tree, box);
	return box->own_style;
}

/*
 * Ends what the flex containers remember of the boxes a layout of box changes: the box's own and its
 * ancestors' up to the first one out of the flow (flex.c holds the records; one is kept only while nothing at or
 * below its item is laid out).  A tree that takes boxes of an earlier tree has the records of those ended too, whether
 * or not it has any of its own yet.  A task stops at its root and tells its caller, which goes on from the
 * container after the join.
 */
static inline void
layout_memo_touch(
	const struct layout_tree *tree,
	struct layout_box *box)
{
	const struct layout_box *root;

	/* No record can hold: none was made by this tree, and it took none (a task cannot tell: its copy counts only its own). */
	if (tree->reuse == NULL && (!tree->memo_on || (tree->memo_live == 0 && tree->task == NULL)))
		return;

	/* A task stops at its root (the tree itself has none). */
	root = NULL;
	if (tree->task != NULL)
		root = tree->task->root;
	for (; box != NULL; box = box->parent) {
		if (box->memo != NULL)
			box->memo->current = 0;

		/* A layout out of the flow does not change the size of what holds it in the flow. */
		if (box->out_of_flow)
			break;

		/* What is above a task's box is not the task's to write. */
		if (box == root) {
			tree->task->touched_above = 1;
			break;
		}
	}
}

/*
 * Forgets every layout a flex container remembers of a box, when the box's
 * content or marker changed in place.
 */
static inline void
layout_memo_clear(
	struct layout_box *box)
{
	struct layout_memo *record;

	record = box->memo;
	if (record == NULL)
		return;
	record->current = 0;
	record->count = 0;
	record->last = NULL;
	record->lead = NULL;
	record->applied = NULL;
	record->stale = 0;
}

/* The operations a box's trace folds (layout_trace_operation). */
#define LAYOUT_TRACE_BLOCK		1U
#define LAYOUT_TRACE_NARROWEST		2U
#define LAYOUT_TRACE_MIN_CONTENT	3U
#define LAYOUT_TRACE_MAX_CONTENT	4U
#define LAYOUT_TRACE_KEPT		5U
#define LAYOUT_TRACE_INLINE		6U

/* Folds a word into a hash. */
static inline uint64_t
layout_trace_fold(
	uint64_t hash,
	uint64_t word)
{
	hash = (hash ^ word) * 0x100000001b3ULL;
	hash ^= hash >> 29;
	return hash;
}

/*
 * Folds an operation laid on a box into the box's trace, with what it was given: the width, the measurements in
 * progress and the containing block's height, and a value of the operation's own (extra).  Two layouts that do
 * the same to every box, in the same order, leave the same trace in each, whatever order the boxes of different
 * parts of the tree were visited in.  A tree that does not trace does nothing.
 */
static inline void
layout_trace_operation(
	const struct layout_tree *tree,
	struct layout_box *box,
	unsigned operation,
	layout_unit width,
	int extra)
{
	uint64_t hash;

	if (!tree->trace)
		return;
	hash = layout_trace_fold(box->trace, operation);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)width);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)tree->measuring);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)tree->narrowest);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)tree->narrowest_level);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)tree->max_content_level);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)(tree->containing_height_definite ? tree->containing_height : 0));
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)tree->containing_height_definite);
	hash = layout_trace_fold(hash, (uint64_t)(int64_t)extra);
	box->trace = hash;
}

/* Tells whether the trees built from now on trace their boxes' operations, and sets it (dump.c; the page's verify modes set it). */
int layout_trace_enabled(void);
void layout_trace_enable(int on);

/* Whether the layout may use threads (dump.c; the page's parallel mode sets it), and the layouts of a thread made on one thread whatever it may (a whole one made for a comparison). */
void layout_parallel_enable(int on);
void layout_serial_enter(void);
void layout_serial_leave(void);
int layout_serial_forced(void);

/* Gives a copy of a box (made with *clone = *box) a copy of the box's style of its own, and own tracks where the box has them.  0 or ENOMEM. */
int layout_style_clone(struct layout_tree *tree, struct layout_box *clone, const struct layout_box *box);

/* View transitions (transition.c). */
struct layout_transition_name *layout_transition_find(const struct layout_transition *transition, const struct vm_string *name);
int layout_transition_measure(const struct layout_tree *tree, struct layout_transition *transition, int old_state);
const struct layout_box *layout_transition_box(const struct layout_transition *transition, const struct layout_box *box, const struct vm_string *name, int depth);
int layout_transition_named(const struct layout_box *box);
int layout_transition_covers(const struct layout_transition *transition);
struct vm_string *layout_transition_name_of(const struct layout_transition *transition, const struct layout_box *box);
void layout_transition_release(struct layout_transition *transition);
int layout_transition_box_rect(const struct layout_box *box, struct layout_rect *rect);
int layout_transition_map(const struct layout_tree *tree, const struct layout_box *box, double map[9], struct layout_rect *size);
int layout_transition_captured(const struct layout_transition *transition, const struct dom_node *node);
const struct layout_box *layout_transition_live_box(const struct layout_transition *transition, const struct layout_box *root, const struct layout_transition_name *entry);

/*
 * Gives a box its own copies of its style's tracks in the tree's arena
 * (the templates and the implicit tracks as many as they are) and points
 * its style at them; a box that has them already is left as it is.
 * Returns 0 or ENOMEM.
 */
int layout_box_own_tracks(struct layout_tree *tree, struct layout_box *box);

/* Makes room for count tracks in a box's own copy of its template's columns or rows; the tracks there stay.  Returns 0 or ENOMEM. */
int layout_box_tracks_room(struct layout_tree *tree, struct layout_box *box, int columns, int count);

/* Makes a copy of a box's style that keeps its own tracks (a copy that is later put back with layout_box_put_tracks). */
int layout_style_keep_tracks(struct layout_tree *tree, struct css_style *copy, const struct layout_box *box);

/* Puts a kept copy's tracks back in the box's own copies and points its style at them.  0 or ENOMEM. */
int layout_box_put_tracks(struct layout_tree *tree, struct layout_box *box, const struct css_style *kept);

/* Anchor positioning (anchor.c). */
int layout_anchor_hides(const struct layout_tree *tree, const struct layout_box *box);
int layout_anchor_wanted(const struct layout_box *box);
int layout_anchor_try(struct layout_tree *tree, struct layout_box *box, int entry);
/* Each of these writes the box's style and returns 0 or ENOMEM. */
int layout_anchor_center(struct layout_tree *tree, struct layout_box *box, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
int layout_anchor_area(struct layout_tree *tree, struct layout_box *box, int cb_mode, int cb_direction, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
int layout_anchor_resolve(struct layout_tree *tree, struct layout_box *box, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
int layout_clips(const struct layout_box *box);
/* The axes a box that clips its overflow clips (layout_clip_axes). */
#define LAYOUT_CLIP_X	0x1U
#define LAYOUT_CLIP_Y	0x2U
unsigned layout_clip_axes(const struct layout_box *box);
/* The sides a box's resize grip changes (layout_grip). */
#define LAYOUT_GRIP_WIDTH	0x1
#define LAYOUT_GRIP_HEIGHT	0x2
/* What a box that clips its overflow leaves of its content: a rectangle (with round corners when rounded), on the axes it clips. */
struct layout_clip_area {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit radius[4][2];
	int rounded;
	unsigned axes;
};
unsigned layout_clip_area(const struct layout_box *box, struct layout_clip_area *area);
/* A box's corner radii (horizontal then vertical, CSS_TOP_LEFT and on) at its border box and at its padding box, and whether a rounded rectangle holds a point. */
int layout_border_radii(const struct layout_box *box, layout_unit radius[4][2]);
int layout_padding_radii(const struct layout_box *box, layout_unit radius[4][2]);
int layout_round_holds(layout_unit left, layout_unit top, layout_unit width, layout_unit height, const layout_unit radius[4][2], layout_unit x, layout_unit y);
int layout_position(struct layout_tree *tree);
int layout_position_box(struct layout_tree *tree, struct layout_box *box);
/* Scroll containers' offsets (scroll.c): the content of each moves by its scroll, and a box anchored inside one follows it. */
int layout_scroll_apply(struct layout_tree *tree);
/* Scroll anchoring (scroll-anchor.c): the box a scroller holds in place, the first one its view (left, top, right, bottom) meets. */
int layout_anchor_find(const struct layout_box *box, const layout_unit view[4], int depth, const struct layout_box **found);
/* What places and sizes an element's box and the ones around it up to a box (NULL: the root's), as one value to compare. */
uint64_t layout_anchor_path(const struct layout_box *box, const struct layout_box *last);
/* Adds a scroller's anchor to a list of notes that has room for one more. */
void layout_anchor_note(struct dom_scroll_anchor *notes, size_t *count, const struct dom_node *scroller, const struct layout_box *box, const layout_unit view[4], layout_unit base);
/* How far the anchor noted for a scroller moved in its content since, unless the page moved it itself. */
layout_unit layout_anchor_moved(const struct dom_document *document, const struct dom_node *scroller, const struct layout_box *box, layout_unit base);
/* Notes the anchor of a frame's viewport in its document, for the next layout. */
void layout_anchor_frame_note(struct dom_document *document, const struct layout_tree *tree, double zoom);
int layout_scroll_offset(const struct layout_box *box, double *x, double *y);
void layout_scroll_flow(const struct layout_box *box, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
void layout_scroll_measure(const struct layout_box *box, layout_unit moved_x, layout_unit moved_y, struct layout_scroll_extent *extent);
/* What a box and what is inside it cover (left, top, right, bottom) where they stand, as what a container scrolls over counts it (nothing: left is past right). */
void layout_scroll_cover(const struct layout_box *box, layout_unit bounds[4]);
const struct layout_box *layout_containing_box(const struct layout_box *box);
/* Tells which ends of the axes a style's scrolling starts at (flow runs from the right or the bottom). */
void layout_scroll_flows(const struct css_style *style, int *flip_x, int *flip_y);
/* CSS Scroll Snap (snap.c): how to choose among the positions of an axis. */
#define LAYOUT_SNAP_END		0	/* the nearest one */
#define LAYOUT_SNAP_AHEAD	1	/* the nearest past where the scroll began, not past one that may not be passed */
#define LAYOUT_SNAP_PAGE	2	/* as LAYOUT_SNAP_AHEAD, but the farthest one the scroll reaches, when it reaches any */
/* Where a scroll wants to be and where it began, in the layout's pixels from the scroll origin; axes: 1 across, 2 down. */
struct layout_snap_query {
	double x;
	double y;
	double from_x;
	double from_y;
	unsigned axes;
	int way;
};
/* Where it snaps (an axis that does not keeps the query's place), the axes that did, and the boxes chosen. */
struct layout_snap_answer {
	double x;
	double y;
	unsigned axes;
	const struct layout_box *area_x;
	const struct layout_box *area_y;
};
/*
 * A scroll container that snaps, as a search is told of it: the box of a scroll container element, which the tree
 * measures, or, with viewport set, the document's viewport, whose box is the root element's and whose scroll (x, y),
 * size and range the caller gives, all in the layout's pixels.
 */
struct layout_snap_scroller {
	const struct layout_box *box;
	int viewport;
	double x;
	double y;
	double width;
	double height;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
};
int layout_snap_find(const struct layout_snap_scroller *container, const struct layout_snap_query *query, struct layout_snap_answer *answer);
/*
 * An area a snapped scroll container is aligned with, by the element (or its
 * pseudo-element) of its box, so it can be found again in a later tree; at
 * most LAYOUT_SNAP_TARGETS of them are kept for one axis.
 */
#define LAYOUT_SNAP_TARGETS	16
struct layout_snap_target {
	struct dom_node *node;
	int pseudo;
};
size_t layout_snap_aligned(const struct layout_snap_scroller *container, double x, double y, int axis, const struct dom_node *focus,
    const struct dom_node *target, struct layout_snap_target *out, size_t room);
int layout_snap_follow(const struct layout_snap_scroller *container, double x, double y, const struct layout_snap_target *const targets[2],
    const size_t counts[2], const struct dom_node *focus, const struct dom_node *target, struct layout_snap_answer *answer);
int layout_snap_collect(struct layout_tree *tree);
void layout_snap_stops(const struct layout_snap_scroller *container, double x, double y, double *low_x, double *high_x, double *low_y, double *high_y);
void layout_scroll_padding(const struct css_style *style, double width, double height, double out[4]);
void layout_try_remember(int remember);
int layout_try_remembers(void);
int layout_sticky_build(struct layout_tree *tree);
int layout_sticky_apply(struct layout_tree *tree, layout_unit scroll_x, layout_unit scroll_y);
int layout_sticky_limits(const struct layout_box *box, int horizontal, struct layout_sticky_limits *limits);
int layout_sticky_port_rooms(const struct layout_box *box, const struct layout_sticky_limits *limits, layout_unit *back, layout_unit *on);
layout_unit layout_pin_shift(const struct layout_pin *pin, layout_unit scroll_y);
layout_unit layout_whole_scroll(layout_unit scroll_y);
int layout_pins_follow(const struct layout_pin *painted, const struct layout_pin *now, uint32_t count, layout_unit scroll_y);
int layout_sticky_scaled(const struct layout_tree *tree);
void layout_pin_sticky(struct layout_pin *pin, layout_unit start, layout_unit end, layout_unit viewport_height,
    int has_lead, layout_unit lead_inset, int has_trail, layout_unit trail_inset, layout_unit limit_start, layout_unit limit_end);
uint32_t layout_pin_of(const struct layout_tree *tree, const struct layout_box *box);
/* The number of the first pin of the rolled scroller in a tree's list: after the tree's own (pins[0], none, is always there). */
uint32_t layout_roll_base(const struct layout_tree *tree);
int layout_roll_apply(struct layout_tree *tree, const struct layout_box *box, unsigned flags);
int layout_roll_holds(const struct layout_tree *tree, const struct layout_box *box);
uint32_t layout_roll_pin(const struct layout_tree *tree, const struct layout_box *box, uint32_t pin);
uint32_t layout_pin_outer(const struct layout_tree *tree, uint32_t pin);
uint32_t layout_pin_tree_of(const struct layout_tree *tree, const struct layout_box *box);
layout_unit layout_pin_moved(const struct layout_pin *pins, uint32_t count, uint32_t pin, layout_unit scroll_y);
layout_unit layout_pin_rolled(const struct layout_pin *pin, layout_unit roll_y);

/* Reports a block container's align-content (a cell's vertical-align too) as a vertical-align, or -1 for none (block.c). */
int layout_content_valign(const struct layout_box *box);

/* Centers a button's content, or places a block container's by its align-content, in the height it has beyond content_height (block.c). */
void layout_place_content(struct layout_box *box, layout_unit content_height);

/* Moves down the floats and the inline blocks inside an inline box, with the lines of the block they are placed from (block.c). */
void layout_shift_inline_content(struct layout_box *box, layout_unit shift);
struct layout_box *layout_rendered_legend(const struct layout_box *box);
layout_unit layout_legend_shift(const struct layout_box *box);

/* Tells whether a box starts a block formatting context of its own (block.c). */
int layout_owns_context(const struct layout_box *box);

/* Resolves stretch content sizes against a definite room or height (block.c). */
layout_unit layout_stretch_width(const struct layout_box *box, layout_unit room);
layout_unit layout_stretch_height(const struct layout_box *box, layout_unit containing_height);

/* Collapsed vertical margin helpers and empty-block pass-through check (block.c). */
struct layout_margin_collapse layout_margin_from(layout_unit margin);
struct layout_margin_collapse layout_margin_zero(void);
struct layout_margin_collapse layout_margin_combine(struct layout_margin_collapse first, struct layout_margin_collapse second);
layout_unit layout_margin_value(struct layout_margin_collapse margin);
int layout_margins_collapse_through(const struct layout_box *box);

layout_unit layout_text_indent(const struct layout_box *box, int percent);
layout_unit layout_letter_spacing(const struct css_style *style);
layout_unit layout_letter_after(layout_unit letter, uint32_t code_point);
unsigned layout_shape_joins(layout_unit letter, int upright);
int layout_stands_upright(const struct layout_box *box);
/* Tells whether a text box's characters are combined upright: they stand side by side in the room of one character of its vertical line. */
int layout_combines(const struct layout_box *box);
/* Measures a combined fragment: how wide its characters are side by side (natural), and how wide they are shown, at most a tenth over the font size. */
int layout_combined_width(struct text_system *text, const struct layout_fragment *fragment, layout_unit *natural, layout_unit *shown);
layout_unit layout_glyph_advance(struct text_system *text, const struct layout_box *box, const struct text_font *font, uint32_t code_point, const struct text_glyph *glyph);
layout_unit layout_word_spacing(const struct css_style *style);
int layout_word_separator(uint32_t code_point);
void layout_context_begin(struct layout_tree *tree, struct layout_context *context, struct wb_vector *floats);
void layout_context_end(struct layout_tree *tree, const struct layout_context *context);
int layout_place_float(struct layout_tree *tree, struct layout_box *box, layout_unit y_min, layout_unit width);
int layout_floats_shaped(const struct layout_tree *tree);
layout_unit layout_floats_reach(const struct layout_tree *tree);
size_t layout_floats_count(const struct layout_tree *tree);
void layout_shift_floats(struct layout_tree *tree, size_t from, layout_unit dy);
int layout_floats_keep(struct layout_tree *tree, struct layout_box *box, const struct layout_box *replaced, size_t before);
int layout_floats_return(struct layout_tree *tree, const struct layout_box *box);
/* shape-outside (shape.c): the shape of a float in the coordinates of the tree's writing mode, and the extent it takes in a band. */
struct layout_shape;
int layout_shape_build(struct layout_tree *tree, const struct layout_box *box, layout_unit container_width, struct layout_shape **shape);
int layout_shape_extent(const struct layout_shape *shape, layout_unit top, layout_unit bottom, layout_unit *left, layout_unit *right);
/* clip: rect() (hit.c): the rectangle of the page it cuts a positioned box's painting to; 0 when it does not. */
int layout_clip_rect(const struct layout_box *box, struct layout_rect *out);
/* clip-path (shape.c): the rectangle with round corners a box's painting is clipped to; 0 when it is not clipped. */
int layout_clip_path_shape(const struct layout_tree *tree, const struct layout_box *box, struct layout_clip_shape *out);
/*
 * The outline a box's clip-path clips to when it is polygon(), path() or shape(), or a url() whose <clipPath> shows one
 * path, polygon or polyline (found 0 for any other).
 */
int layout_clip_path_outline(const struct layout_tree *tree, const struct layout_box *box, struct vec_lines *lines, int *evenodd, int *found);
/*
 * The path a shape() makes in a reference box (its top left and size in pixels), built into an initialized path; 0, or the
 * error the path met.
 */
struct vec_path;
int layout_shape_path(const struct css_shape *spec, float left, float top, float width, float height, struct vec_path *out);
/* An inline box of a block's lines as one piece over the union of the spans it has on them (a copy of the box, placed); 0 when it has none. */
int layout_inline_border_union(const struct layout_box *block, const struct layout_box *box, struct layout_box *placed);
/* The clip-path rectangle of an inline box over those spans, in the page's pixels. */
int layout_inline_clip_shape(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, struct layout_clip_shape *out);
void layout_marker_room(const struct layout_tree *tree, size_t count, layout_unit top, layout_unit width, layout_unit *left, layout_unit *right);
void layout_line_room(const struct layout_tree *tree, layout_unit top, layout_unit bottom, layout_unit width, layout_unit *left, layout_unit *right);
/* The bottom of a band below which no float starts. */
#define LAYOUT_BAND_ENDLESS	((layout_unit)1 << 30)
void layout_band_room(const struct layout_tree *tree, layout_unit top, layout_unit bottom, layout_unit width, layout_unit *left, layout_unit *right, layout_unit *until);
layout_unit layout_below_float(const struct layout_tree *tree, layout_unit top);
layout_unit layout_clearance(const struct layout_tree *tree, int clear);
layout_unit layout_float_floor(const struct layout_tree *tree, int clear);
layout_unit layout_floats_bottom(const struct layout_tree *tree);
int layout_shrink_to_fit(struct layout_tree *tree, struct layout_box *box, layout_unit room);
void layout_forget_widths(struct layout_box *box);
/* The words kept for blocks (inline.c): drop what a box holds, move a list of records onto another, release a tree's records. */
void layout_cuts_discard(struct layout_box *box);
void layout_cuts_join(struct layout_cuts **into, struct layout_cuts *list);
void layout_cuts_release(struct layout_tree *tree);
int layout_max_content(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
int layout_content_widths(struct layout_tree *tree, struct layout_box *box, layout_unit *most, layout_unit *least);
int layout_carried_width(const struct layout_tree *tree, const struct layout_box *box, layout_unit *width);
layout_unit layout_carried_limits(const struct layout_box *box, layout_unit basis, layout_unit width);
int layout_ratio_floors(const struct layout_box *box);
int layout_ratio_floor(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
int layout_length_keyword(const struct css_length *length);
int layout_measures_widths(const struct layout_tree *tree);
int layout_max_content_unlimited(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
int layout_min_content(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
int layout_narrowest(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
/*
 * One turn of a layer in the painting order: the box, and what of it is
 * painted in that turn.  A stacking context with layers of a negative
 * z-index has two turns: its own background and borders under them, and
 * its content over them; any other layer has one turn of the whole box.
 */
struct layout_stack_entry {
	const struct layout_box *box;
	int part;
};

/* What of a layer a turn paints (layout_stack_entry.part). */
#define LAYOUT_STACK_WHOLE		0
#define LAYOUT_STACK_BACKGROUND		1
#define LAYOUT_STACK_CONTENT		2

int layout_stacking_order(const struct layout_tree *tree, struct wb_vector *boxes, size_t *flow_index);
/*
 * Gives the order layout_stacking_order lists, made once for the tree and kept in its arena until a change to what it is
 * made of forgets it (stack_kept): *turns points at *count entries the tree owns (NULL when there are none).  The tree is
 * only read but for the order it keeps.  0 or ENOMEM.
 */
int layout_stacking_kept(const struct layout_tree *tree, const struct layout_stack_entry **turns, size_t *count, size_t *flow_index);
void layout_release(struct layout_tree *tree);
/* Combines again what every box of a tree holds for the walks (layout_box.within), and marks a box changed in place and those above it as not known. */
void layout_within_refresh(struct css_engine *css, const struct layout_tree *tree);
void layout_within_unknown(struct layout_box *box);

/* Tells whether what a box paints by itself may reach far out of it, or shows a picture whose place the page keeps count of. */
int layout_box_paints_far(const struct layout_box *box);
size_t layout_box_count(const struct layout_tree *tree);

/* Tells whether a box paints a background image or gradient in any layer (a background color is not asked). */
int layout_box_has_background(const struct layout_box *box);
int layout_block(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width);
int layout_block_beside(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room);
/* Taking boxes of the previous tree as they are, and recording what the blocks were laid out with (reuse.c). */
int layout_reuse_open(struct layout_tree *tree, const struct layout_tree *previous, size_t slack);
void layout_reuse_close(struct layout_tree *tree);
struct layout_box *layout_reuse_take(struct layout_tree *tree, struct css_engine *css, struct dom_element *element, struct layout_box *parent, int depth);
/* Tells whether the counters a box of the previous tree read would read the same where its element stands now, at a depth of the build (box.c). */
int layout_counter_reads_hold(struct layout_tree *tree, const struct dom_element *element, const struct layout_box *box, int depth);
void layout_reuse_expand(struct layout_tree *tree, const struct dom_node *node);
void layout_reuse_store(struct layout_tree *tree, struct layout_box *box);
/* How many line stores of the previous tree the box of a box's element still has to give to anonymous blocks (0: none). */
size_t layout_reuse_spares_left(const struct layout_tree *tree, const struct layout_box *box);
const struct layout_list_rows *layout_reuse_list_rows(struct layout_tree *tree, struct css_engine *css, const struct dom_element *select, const struct css_style *style);
int layout_reuse_graft(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room, int own_context, int *grafted);
void layout_reuse_record(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room, int own_context, size_t floats_before);
void layout_reuse_shift(struct layout_box *box, layout_unit x, layout_unit y);
int layout_reuse_adopt(struct layout_tree *tree, struct layout_tree *previous);
int layout_reuse_frozen(const struct layout_tree *tree, const struct layout_box *box);
int layout_reuse_replayable(const struct layout_tree *tree, const struct layout_box *box);
unsigned layout_inner_baselines(const struct layout_box *box, layout_unit *first, layout_unit *last);
layout_unit layout_measured_width(const struct layout_box *box, int narrow);
int layout_grid_item(struct layout_tree *tree, struct layout_box *child, layout_unit width);
int layout_block_kept(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width);
void layout_flex_memo_check(const struct layout_box *box);
/* Makes a number of what a layout of a box reads of its surroundings besides its room and its containing block's height (given.c). */
uint64_t layout_given_around(const struct layout_tree *tree, const struct layout_box *box);
/* Whether the layouts left out of a flex container are made all the same and compared (BROWSER_LAYOUT_MEMO_VERIFY). */
int layout_memo_verifying(void);
void layout_multicol_uncut(struct layout_box *box, int depth);
int layout_multicol_wanted(const struct layout_box *box);
void layout_multicol_geometry(const struct layout_box *box, layout_unit width, int *count, layout_unit *column, layout_unit *gap);
int layout_multicol_cut(struct layout_tree *tree, struct layout_box *box, layout_unit width, int columns, layout_unit column, layout_unit gap);
int layout_inline(struct layout_tree *tree, struct layout_box *box);
void layout_ruby_text_style(struct css_style *style);
int layout_ruby_measure(struct layout_tree *tree, struct layout_box *box, layout_unit room, layout_unit *width);
int layout_ruby_text(struct layout_tree *tree, struct layout_box *box, layout_unit room, layout_unit width);
layout_unit layout_ruby_share(int align, size_t gaps, layout_unit room, layout_unit edge);
int layout_ruby_em(const struct layout_tree *tree, const struct layout_fragment *fragment, layout_unit *over, layout_unit *under);
int layout_ruby_line_em(const struct layout_tree *tree, const struct layout_box *first_line_block, const struct layout_line *line, size_t first, size_t end, int *found, layout_unit *over, layout_unit *under);
int layout_ruby_text_extent(const struct layout_tree *tree, const struct layout_box *box, layout_unit *over, layout_unit *under);
layout_unit layout_ruby_baseline(const struct layout_box *box);
int layout_ruby_ends_space(const struct layout_box *box);
size_t layout_ruby_length(const struct layout_box *box);
/* Text emphasis marks (emphasis.c). */
const struct css_style *layout_emphasis_style(const struct layout_box *first_line_block, const struct layout_box *box);
uint32_t layout_emphasis_code_point(const struct css_style *style, int vertical);
int layout_emphasis_marked(uint32_t code_point);
void layout_emphasis_font(const struct text_font *base, struct text_font *font);
int layout_emphasis_reach(const struct layout_tree *tree, const struct css_style *style, const struct layout_fragment *fragment, layout_unit *over, layout_unit *under);
int layout_emphasis_line_reach(const struct layout_tree *tree, const struct layout_box *first_line_block, const struct layout_line *line, layout_unit *over, layout_unit *under);
int layout_vertical_baseline(const struct layout_box *box, int last, layout_unit *offset);
int layout_logical_central_baseline(const struct layout_box *box, int last, layout_unit *offset);
/* Finds where an item of a flex container (or a grid) has its baseline across an axis of the container's coordinates, and which end its group is flush to (inline.c).  Reports whether the baseline is one of the item's own lines, not a made one. */
int layout_item_baseline(const struct layout_box *container, const struct layout_box *item, int across, int last, layout_unit *offset, int *at_end);
int layout_first_baseline(const struct layout_box *box, layout_unit *baseline);
int layout_last_baseline(const struct layout_box *box, layout_unit *baseline);
int layout_flex(struct layout_tree *tree, struct layout_box *box);
int layout_grid(struct layout_tree *tree, struct layout_box *box);
/* The layout of a box of a formula: whether math.c places a box's content, the placing, and a token element's fit to its ink. */
int layout_math_wanted(const struct layout_box *box);
int layout_math(struct layout_tree *tree, struct layout_box *box);
int layout_math_token(struct layout_tree *tree, struct layout_box *box);
/* Finds the height a grid's percentage height limits are of (its parent's height as written, or the containing height): 0 when there is none. */
int layout_grid_parent_height(const struct layout_tree *tree, const struct layout_box *box, layout_unit *basis);

/* The most tracks a place reaches on a grid's axis: lines and spans past them are held at the last. */
#define LAYOUT_GRID_TRACKS	10000

/* Puts back what a layout before this one resolved: the children's lines as their styles give them, and the template without the implicit tracks put before it.  Returns 0 or ENOMEM. */
int layout_grid_names_restore(struct layout_tree *tree, struct layout_box *box);

/* Resolves the lines of a grid container's children.  Returns 0 or ENOMEM. */
int layout_grid_names(struct layout_tree *tree, struct layout_box *box);

/* Gives the names of a grid's line on an axis (counted from 0 with its implicit leading tracks and its repeats put in). */
void layout_grid_names_line(const struct layout_box *box, int columns, int line, struct css_line_names *out);
int layout_physical_mode(const struct layout_box *box);
int layout_logical_across(const struct layout_box *box);
/* Reorders four sides (top, right, bottom, left) of a box laid out in a writing mode's coordinates into physical ones. */
void layout_sides_physical(const layout_unit logical[4], int mode, layout_unit physical[4]);
/* A style's writing mode as position-area reads it (sideways-lr is the mode 3). */
int position_area_mode(const struct css_style *style);
int layout_logical_wanted(const struct layout_tree *tree, const struct layout_box *box);
int layout_logical(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room);
int layout_table(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width);
int layout_table_fixed(const struct layout_box *box);
int layout_table_collapse(struct layout_tree *tree, struct layout_box *box);
int layout_table_span(const struct dom_element *element, const char *name, int zero, int most);
int layout_item_scrolls(const struct layout_box *child, int horizontal);
int layout_item_holds(const struct layout_box *item, const struct css_length *limit);
layout_unit layout_flex_content_width(const struct layout_box *box);
int layout_flex_item_width(struct layout_tree *tree, const struct layout_box *box, struct layout_box *child, int (*measure)(struct layout_tree *, struct layout_box *, layout_unit *), layout_unit *width);
int layout_flex_picture_width(struct layout_tree *tree, const struct layout_box *container, struct layout_box *child, layout_unit *width);
void layout_font_of(const struct layout_tree *tree, const struct css_style *style, struct text_font *font);
void layout_font_features(const struct css_style *style, struct text_font *font);
/* Reads what a normalized font-variation-settings value (an atom, NULL for normal) gives each axis. */
void layout_variation_settings(const struct vm_string *settings, struct text_axes *axes);
/* The lines [first, end) of a block that hold every piece of one box inside it. */
struct layout_line_range {
	const struct layout_box *block;
	size_t first;
	size_t end;
};

/*
 * The lines of the boxes in one block (line-index.c): the block a box was last measured in (NULL: none) and the serial of
 * its tree, and a table of capacity slots by the box, NULL before a second box is measured.  All zero is an empty one.
 */
struct layout_line_index {
	uint64_t serial;
	const struct layout_box *block;
	struct layout_line_slot *slots;
	size_t capacity;
};

/* What a style asks of the axes of a variable font (optical 0: no optical size). */
void layout_font_variation(float stretch, float optical, const struct vm_string *settings, struct text_variation *variation);
/* The optical size a font size asks for under font-optical-sizing: auto (whole pixels). */
float layout_optical_size(float size);
void layout_font_language(const struct css_style *style, struct text_font *font);
/* The width in pixels of the digit 0 in a font (the ch unit); negative when the text cannot tell. */
float layout_zero_width(struct text_system *text, uint32_t scope, const struct css_zero_font *font);
/* The x-height, cap height or ideograph advance (font's measure) in pixels; negative when the font does not tell it. */
float layout_font_measure(struct text_system *text, uint32_t scope, const struct css_zero_font *font);
int layout_dump(const struct layout_tree *tree, struct wb_buffer *out);
int layout_dump_deep(const struct layout_tree *tree, struct wb_buffer *out);
const struct layout_box *layout_hit(const struct layout_tree *tree, layout_unit x, layout_unit y);
struct dom_node *layout_hit_node(const struct layout_tree *tree, layout_unit x, layout_unit y);
int layout_hit_elements(const struct layout_tree *tree, layout_unit x, layout_unit y, int all, struct wb_vector *elements, struct dom_node **target);
int layout_rect_covered(const struct layout_tree *tree, const struct layout_box *target, const struct layout_rect *rect);
struct dom_node *layout_hit_made_summary(const struct layout_tree *tree, layout_unit x, layout_unit y);
int layout_point_into(const struct layout_box *box, layout_unit *x, layout_unit *y);
int layout_node_bounds(const struct layout_tree *tree, const struct dom_node *node, struct layout_rect *rect);
int layout_node_bounds_from(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node, struct layout_rect *rect);
int layout_inline_split(const struct layout_box *box);
int layout_cell_blank(const struct layout_box *box);
int layout_grip(const struct layout_box *box, layout_unit *x, layout_unit *y, layout_unit *size);
size_t layout_inline_line_rects(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, size_t *line, size_t *item, struct layout_rect *rects, size_t max);
size_t layout_node_line_rects(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node, struct layout_rect *rects, size_t max);
int layout_line_index_find(const struct layout_tree *tree, const struct layout_box *box, struct layout_line_range *range);
void layout_line_index_release(struct layout_line_index *index);
const struct layout_box *layout_box_of(const struct layout_tree *tree, const struct dom_node *node);

/*
 * The shape a list item's marker is drawn as in place of a character: the list style (a CSS_LIST value), how wide it is
 * along the line, the room between it and the content, and how far its top and its bottom are above the baseline.
 */
struct layout_marker_symbol {
	int kind;
	layout_unit width;
	layout_unit gap;
	layout_unit top;
	layout_unit bottom;
};

int layout_has_marker(const struct layout_box *box);
int layout_marker_symbol(const struct layout_tree *tree, const struct layout_box *box, const struct text_font *font, struct layout_marker_symbol *symbol);
void layout_strut(const struct layout_tree *tree, const struct css_style *style, layout_unit *ascent, layout_unit *descent, layout_unit *above);
layout_unit layout_empty_line_height(const struct layout_tree *tree, const struct layout_box *box);
layout_unit layout_inline_empty_shift(const struct layout_tree *tree, const struct layout_line *line, const struct layout_box *box, int *edge);
layout_unit layout_leading_above(layout_unit leading);
int layout_caret_rect(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, size_t offset, struct layout_rect *rect);
int layout_position_at(const struct layout_tree *tree, const struct dom_node *root, layout_unit x, layout_unit y, struct dom_node **node, size_t *offset);
size_t layout_text_rects(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, size_t start, size_t end, struct layout_rect *rects, size_t max);
size_t layout_text_rects_in(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, size_t start, size_t end, struct layout_rect *rects, size_t max, size_t first_line, size_t end_line);
void layout_fragment_part(const struct layout_tree *tree, const struct layout_fragment *fragment, size_t start, size_t end, layout_unit *from, layout_unit *to);
int layout_line_above_reach(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_node *node, const struct layout_rect *rect, layout_unit *reach);
layout_unit layout_from_px(float px);
/* A place in layout units: no number is 0, and one past LAYOUT_PLACE_MAX is that, never an endless length. */
layout_unit layout_place_from_px(float px);
/* A number of layout units a calculation in floats gave: no number is 0, and one past what a length can be is an endless one. */
layout_unit layout_from_units(float units);
float layout_to_px(layout_unit value);
layout_unit layout_percent(layout_unit whole, float percent, float offset);
layout_unit layout_length_percent(layout_unit whole, const struct css_length *length);

/*
 * Finds the size of the content box that contain-intrinsic-width or -height (axis 0 or 1) gives a box under size
 * containment in place of its content's: a box whose content is skipped has its last remembered size where auto asks for
 * it, else the property's length.  Returns 1 with the size, or 0 where they give none.
 * https://drafts.csswg.org/css-sizing-4/#intrinsic-size-override
 */
static inline int
layout_contained_given(
	const struct layout_box *box,
	int axis,
	layout_unit *size)
{
	const struct dom_element *element;
	int logical;

	/* A box whose content is skipped has the size its element was last remembered with, when that is asked for (content-visibility auto always asks). */
	if (box->node_element && (box->auto_skipped || (box->style->content_visibility == 2 && box->style->contain_intrinsic_auto[axis] != 0U))) {
		/* The sizes are kept as inline and block ones: a box laid out in logical coordinates (physical_style) asks for those. */
		logical = box->physical_style == NULL && box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ? 1 - axis : axis;
		element = (const struct dom_element *)box->node;
		if ((element->auto_sized & (1U << logical)) != 0U) {
			*size = layout_from_px(element->auto_size[logical] * box->style->zoom_eff);
			return 1;
		}
	}

	/* The property's length, if it has one. */
	if (box->style->contain_intrinsic[axis].unit != CSS_UNIT_PX)
		return 0;

	/* Succeeded: that length. */
	*size = layout_from_px(box->style->contain_intrinsic[axis].value);
	return 1;
}

/*
 * The size of the content box that size containment gives a box along an axis (0 the width, 1 the height): what
 * layout_contained_given finds, else 0.
 */
static inline layout_unit
layout_contained_size(
	const struct layout_box *box,
	int axis)
{
	layout_unit size;
	int given;

	/* Nothing in place of the content is no size. */
	given = layout_contained_given(box, axis, &size);
	if (!given)
		return 0;

	/* Succeeded: what was given. */
	return size;
}

/* The text text-transform changes (text-transform.c). */
int layout_text_transform(struct layout_tree *tree, struct layout_box *root);
size_t layout_text_source(const struct layout_box *box, size_t unit, int after);
size_t layout_text_unit(const struct layout_box *box, size_t source);
size_t layout_text_nearest(const struct layout_box *box, size_t unit);

/* The walk over a fragment's glyphs as the lines measured them; returns the unit its offsets are counted from (caret.c). */
size_t layout_fragment_shape(struct text_shape_walk *walk, struct text_system *system, const struct layout_fragment *fragment);

/*
 * The text a form control shows of its value or label, which its text-transform made: map, when a character
 * became a different number of units, gives for each unit where in the run its character starts (text.length + 1
 * entries, malloc'd); NULL when unit i is drawn for the run's unit i.
 */
struct layout_shown {
	struct wb_units text;
	size_t *map;
};
void layout_shown_init(struct layout_shown *shown);
void layout_shown_release(struct layout_shown *shown);
int layout_shown_transform(int kind, const uint16_t *text, size_t length, struct layout_shown *shown);
size_t layout_shown_unit(const struct layout_shown *shown, size_t source);
size_t layout_shown_source(const struct layout_shown *shown, size_t unit);

/* The side of the square the theme draws a slider's thumb in (CSS pixels). */
#define LAYOUT_RANGE_THUMB	16

/*
 * Where a slider's track and thumb are for a value (layout_range_place), which the painting and the place of a press
 * share.  Each is a box of its own with its edges resolved, its border box's corner measured from the corner of the
 * slider's content box, where relative offsets and the translation of a transform put it; its style is NULL when the
 * page has no rule for it.  The thumb's border box goes along the slider from "from" to "from" and "travel" as the value
 * goes from the left (or the top) to the other end, before its own offsets and translation.
 */
struct layout_range {
	struct layout_box track;
	struct layout_box thumb;
	/* Whether the slider lies down the page, and whether its value grows from the right or the bottom. */
	int vertical;
	int reversed;
	/* Whether there is a thumb (not display: none), and whether the theme draws it. */
	int has_thumb;
	int native_thumb;
	/* Where the thumb's border box starts at the left (or the top) end of its way, and how long the way is. */
	layout_unit from;
	layout_unit travel;
	/* How far the thumb's translation moved it, which the theme's fill does not follow. */
	layout_unit moved_x;
	layout_unit moved_y;
};

/* The most UTF-16 units one field or separator of a date input shows. */
#define LAYOUT_DATETIME_UNITS	16

/* One field (by its index, -1 for a separator) of a date or time input as it is drawn: its text and its place from the content box's left. */
struct layout_datetime_part {
	int field;
	uint16_t units[LAYOUT_DATETIME_UNITS];
	size_t length;
	layout_unit x;
	layout_unit width;
	layout_unit pad;
};

/*
 * Where the content of a date or time input goes (layout_control_datetime), which its size, its painting and the place
 * of a press share: the fields and separators, the part of the box they show in, and the picker's indicator.
 */
struct layout_datetime {
	struct layout_datetime_part parts[DOM_DATETIME_PIECE_MAX];
	int count;
	/* The width the fields show in, from the content box's left (they are cut there), and their line. */
	layout_unit clip_width;
	layout_unit top;
	layout_unit line;
	layout_unit ascent;
	/* The indicator: whether it is drawn, a clock (a time) or a calendar, its square in the content box and its color. */
	int icon_drawn;
	int icon_clock;
	layout_unit icon_x;
	layout_unit icon_y;
	layout_unit icon_size;
	uint32_t icon_color;
	/* The room around the square, and whether a press anywhere in the box is on it (an indicator positioned out of the flow). */
	layout_unit icon_pad;
	int icon_whole;
	/* The size the content takes of itself. */
	layout_unit natural_width;
	layout_unit natural_height;
};

/* Lays out the content of a date input's box; returns 0 with *edit, ENOENT for a box that is not one with fields, or an error. */
int layout_control_datetime(const struct layout_tree *tree, struct text_system *text, const struct layout_box *box, struct layout_datetime *edit);

/*
 * Where the parts of a file input go (layout_control_file), which its size and its painting share: the button's place
 * from the content box's left, the start of its label, the text beside it (cut in its middle to the room there is), and
 * their baseline from the content box's top.  The caller lets the texts go (layout_file_release).
 */
struct layout_file {
	struct wb_units label;
	struct wb_units shown;
	layout_unit button_x;
	layout_unit button_width;
	layout_unit button_height;
	layout_unit label_x;
	layout_unit shown_x;
	layout_unit baseline;
	/* The width the box takes of itself, which is the same whatever is chosen. */
	layout_unit natural_width;
};

/* Lays out a file input's box; returns 0 with *file, ENOENT for a box that is not one, or an error (nothing is then to be let go). */
int layout_control_file(const struct layout_tree *tree, struct text_system *text, const struct layout_box *box, struct layout_file *file);
void layout_file_release(struct layout_file *file);

/* Form controls (control.c). */
#define LAYOUT_LIST_START	2	/* the room before a list box's row, in pixels */
#define LAYOUT_RANGE_TICK_ROOM	6	/* the room beside a slider's track for its datalist's ticks, in pixels */

/*
 * The scroll bar of a list box: where it lies from the box's content box, and its parts from its own top (layout units;
 * a bar of no width is none, a thumb of no length is none).
 */
struct layout_list_bar {
	layout_unit x;
	layout_unit width;
	layout_unit rows_x;	/* where the rows start: past the bar when it is at the left */
	layout_unit top;	/* the padding box's top, from the content box (0 or less) */
	layout_unit height;
	layout_unit button;	/* the room each arrow stands in, at either end */
	layout_unit track;	/* the room the thumb moves in, and where it starts */
	layout_unit track_at;
	layout_unit thumb;
	layout_unit thumb_at;
};

/* Finds the scroll bar of a list box scrolled to a place (in the layout's units). */
void layout_list_bar(const struct layout_box *box, layout_unit scrolled, struct layout_list_bar *bar);
int layout_control_measure(struct layout_tree *tree, struct layout_box *box);
void layout_control_contain(struct layout_box *box);
layout_unit layout_control_bar(const struct layout_box *box);
int layout_control_field_text(const struct layout_box *box, struct dom_element *element, struct layout_shown *shown, int *hinted);
int layout_control_textarea_placeholder(struct dom_element *element, struct wb_units *shown);
int layout_control_fit(const struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room);
void layout_control_font(const struct layout_tree *tree, const struct css_style *style, struct text_font *font);
int layout_control_line(const struct layout_tree *tree, const struct css_style *style, layout_unit *line, layout_unit *ascent);
int layout_control_text_line(const struct layout_tree *tree, const struct layout_box *box, layout_unit *line, layout_unit *ascent);
int layout_range_reversed(const struct css_style *style);
void layout_range_place(const struct layout_box *box, double ratio, struct layout_range *range);
int layout_control_list_row(const struct layout_tree *tree, const struct css_style *style, layout_unit *row);
int layout_list_rows_build(struct layout_tree *tree, struct css_engine *css, struct dom_element *select, const struct css_style *style, struct layout_box *box);
const struct layout_list_row *layout_list_row_find(const struct layout_list_rows *rows, const struct dom_node *node);
const struct layout_list_row *layout_list_row_match(const struct layout_list_rows *rows, const struct dom_node *node, size_t *cursor);
void layout_list_row_font(struct text_system *text, const struct css_style *select_style, const struct text_font *select_font, const struct layout_list_row *row, struct text_font *font);
void layout_control_select_inset(const struct css_style *style, layout_unit *start, layout_unit *end);

/*
 * The furthest a pen moves along the text of a control.  A text of millions of characters is wider than a length can tell:
 * the glyphs past here are all placed here, out of sight, and there is room to add a run's or the text's own place to it.
 */
#define LAYOUT_PEN_MAX		(((layout_unit)1 << 30) - ((layout_unit)1 << 24))

/* Moves a pen over a control's text by an advance, clamped to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static inline layout_unit
layout_pen_advance(
	layout_unit pen,
	layout_unit advance)
{
	/* Clamps negative advances so signed subtraction and addition stay within bounds. */
	if (advance < 0) {
		if (pen < -LAYOUT_PEN_MAX - advance)
			return -LAYOUT_PEN_MAX;

		/* Applies the in-range negative advance. */
		return pen + advance;
	}

	/* Clamps positive advances at the furthest pen position. */
	if (pen > LAYOUT_PEN_MAX - advance)
		return LAYOUT_PEN_MAX;

	/* Applies the in-range advance. */
	return pen + advance;
}

int layout_units_width(struct text_system *text, const struct text_font *font, const uint16_t *units, size_t length, layout_unit *width);

/*
 * A walk over a line of the text a control shows, which gives how far from the line's start its places are drawn
 * (layout_units_begin): it is the caller's, on its stack.  The last glyph read is held until a place passes it.
 */
struct layout_units_walk {
	struct text_shape_walk shape;
	/* Where the glyphs passed end. */
	layout_unit pen;
	/* Whether at least one glyph has been read and its cluster's trailing letter-spacing is pending. */
	int seen;
	/* The glyph held, with those drawn for the same characters: its first unit, its units and its advance. */
	int held;
	size_t offset;
	size_t units;
	layout_unit advance;
};
void layout_units_begin(struct layout_units_walk *walk, struct text_system *text, const struct text_font *font, const uint16_t *units, size_t length, size_t start, size_t end);
int layout_units_to(struct layout_units_walk *walk, size_t place, layout_unit *x);
int layout_units_place(struct text_system *text, const struct text_font *font, const uint16_t *units, size_t length, size_t start, size_t end, size_t place, layout_unit *x);

/*
 * A run of a control's line set at one level (odd: right to left), in the order the runs show from the left
 * (inline.c).
 */
struct layout_bidi_run {
	size_t start;
	size_t end;
	unsigned char level;
};
int layout_bidi_runs(const uint16_t *units, size_t length, size_t start, size_t end, int rtl, struct layout_bidi_run **runs, size_t *count);

/*
 * A line of the text a control shows, its runs in the order they show from the left, each with where it starts from the
 * line's left and how wide it is (control.c).  hang is the width of the white space that ends the line.  A line of one
 * run keeps it in one, so a line is not to be copied.
 */
struct layout_units_run {
	size_t start;
	size_t end;
	unsigned char level;
	layout_unit x;
	layout_unit width;
};
struct layout_units_line {
	struct text_system *text;
	const struct text_font *font;
	const uint16_t *units;
	size_t length;
	size_t start;
	size_t end;
	int rtl;
	struct layout_units_run one;
	struct layout_units_run *runs;
	size_t count;
	layout_unit width;
	layout_unit hang;
};
int layout_units_line_begin(struct layout_units_line *line, struct text_system *text, const struct text_font *font, const uint16_t *units, size_t length, size_t start, size_t end, int rtl);
void layout_units_line_end(struct layout_units_line *line);
int layout_units_line_x(const struct layout_units_line *line, size_t place, layout_unit *x);
int layout_units_run_span(const struct layout_units_line *line, size_t run, size_t from, size_t to, layout_unit *left, layout_unit *right);
size_t layout_units_line_run(const struct layout_units_line *line, layout_unit x);
size_t layout_units_line_edge(const struct layout_units_line *line, size_t run, int right);
int layout_control_rtl(const struct dom_element *element, const struct css_style *style, const uint16_t *units, size_t length, size_t start);
layout_unit layout_control_lead(const struct css_style *style, int rtl, layout_unit room, layout_unit indent, layout_unit width, layout_unit hang, int last);
layout_unit layout_control_row_lead(const struct css_style *style, const struct layout_units_line *line, layout_unit room, int soft, int wraps);

/*
 * A walk over the lines a textarea sets its text in: a line ends at a line
 * feed (which is on no line) or, when white-space lets lines wrap, where
 * the next word would pass the room; the spaces before a wrap stay on its
 * line.  A line's end is soft when the text goes on at that same offset on
 * the next line (a caret there stands on the next line).
 */
struct layout_text_lines {
	struct text_system *text;
	struct text_font font;
	const uint16_t *units;
	size_t length;
	layout_unit room;
	int wrap;
	int anywhere;
	int break_all;
	int keep_all;
	/* Whether ideographic spaces at a line's end hang past it, as the other white space does. */
	int ideographic_hangs;
	int break_flags;
	size_t next;
	/* The end of the hard line next is in: the offset of its line feed, or length (0 before the first line). */
	size_t hard;
	int done;
};
struct layout_text_line {
	size_t start;
	size_t end;
	int soft;
};
/* Maps style language and line-break strictness to TEXT_BREAK_* flags. */
int layout_break_flags(const struct css_style *style, int language);
void layout_text_lines_begin(struct layout_text_lines *lines, const struct layout_tree *tree, const struct css_style *style, layout_unit room, const uint16_t *units, size_t length);
int layout_text_lines_next(struct layout_text_lines *lines, struct layout_text_line *line, int *found);

#endif

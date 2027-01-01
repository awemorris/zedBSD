/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Inline layout: a block's inline content (its text boxes, through the
 * inline boxes that hold them) cut into pieces at the break opportunities,
 * whitespace collapsed as white-space asks, and packed greedily into line
 * boxes that are aligned and stacked.
 *
 * An inline replaced box (an <img>) is a piece of its own, as wide as its
 * margin box, standing on the baseline.  So is an inline block
 * (ws074-p060): laid out on its own, shrunk to fit, it stands on its last
 * line's baseline (on its bottom margin edge when it has no line or clips
 * its overflow).  vertical-align then moves each piece: to the line's top
 * or bottom, to the middle, the parent's text top or bottom, the sub- or
 * superscript position, or by a length; the line grows to hold them.
 *
 * The first pass sets every piece on the baseline; inline boxes contribute
 * their style (through the text they hold) but no borders or padding yet.
 * A float among the content goes to its side at the top of the line it
 * comes on when it fits beside what the line has, and below the line when
 * it does not; each line is as wide as the floats beside it leave.
 */

#include "layout/layout.h"
#include "base/stats.h"
#include "base/thread.h"
#include "base/unicode.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The alignment of what a line store hands out (the arena's), and the least size of a store. */
#define LAYOUT_STORE_ALIGN	16U
#define LAYOUT_STORE_MIN	256U

/* The bits of a word's faces outside its own: the fallback face, and the colour emoji face. */
#define INLINE_USES_FALLBACK	1
#define INLINE_USES_EMOJI	2

/* The most web fonts, outside its own face, a word remembers for its line's height (the files of one family mostly reach as far). */
#define INLINE_WEB_FACES	4

/*
 * The most bytes the words kept of one block, and of all the blocks of a tree, hold for the length of a layout: a long
 * text must not cost memory in proportion to it.  Past either, a block is cut again each time, which costs only time.
 */
#define INLINE_CUTS_BLOCK_MAX	((size_t)4 << 20)
#define INLINE_CUTS_TREE_MAX	((size_t)16 << 20)

/* The most lines of a paragraph that are balanced, and the most paragraphs of a block. */
#define INLINE_BALANCE_LINES		6U
#define INLINE_BALANCE_PARAGRAPHS	8U

/* The white space that hangs (struct inline_piece hangs): preserved spaces, or ideographic spaces, which a narrowest width still counts. */
#define INLINE_HANGS_SPACE		1
#define INLINE_HANGS_IDEOGRAPHIC	2

/* How the words kept of blocks are used (BROWSER_LAYOUT_CUTS: off, or verify to cut again and compare). */
enum inline_cuts_mode {
	INLINE_CUTS_ON,
	INLINE_CUTS_OFF,
	INLINE_CUTS_VERIFY
};

/*
 * One piece of inline content: a word (or a run that cannot break), a
 * collapsed space, a forced line break, or a replaced box.  A collapsed
 * space is drawn as one space however much whitespace it stands for.  Where
 * lines are put in the bidirectional order, a word is also cut where its
 * characters change class, so a piece has one class, and a paired bracket is
 * a piece of its own.
 */
struct inline_piece {
	struct layout_box *box;
	const uint16_t *text;
	size_t length;
	layout_unit width;
	int space;
	int forced_break;
	int replaced;
	int uses_fallback;
	/* The scripts' and signs' faces the word draws from (bit face - TEXT_FACE_SCRIPT). */
	uint64_t script_faces;
	/* The web fonts outside its own face the word draws from (0: no more). */
	uint16_t web_faces[INLINE_WEB_FACES];
	int edge;
	int wrap_before;
	struct text_font font;
	size_t source;
	size_t source_length;
	size_t unit;
	/* White space that hangs past the line's end rather than moving to the next line (INLINE_HANGS_*), or 0. */
	int hangs;
	/* A preserved tab, as wide as the line makes it to reach the next tab stop. */
	int tab;
	/* For a word that ends in a soft hyphen, the width of the hyphen a line that ends after it shows (0 for any other piece). */
	layout_unit hyphen;
	/* The state of the walk over grapheme clusters before the piece's first character, when that character continues a cluster begun before the piece (zeroed otherwise). */
	struct text_cluster cluster;
	/*
	 * A ruby annotation's base is the pieces between a piece of edge LAYOUT_EDGE_RUBY_GAP, as wide as the room before the
	 * base, and one of edge LAYOUT_EDGE_RUBY, as wide as the room after it: ruby is set for them and all between (the
	 * room piece of a column left unannotated has it clear).  ruby_width is such a room before what the annotation
	 * reaches over beside the base (ruby_over at most) is taken off, and ruby_wider, of the piece after the base, whether
	 * the annotation is wider than a base that is not empty.
	 */
	int ruby;
	layout_unit ruby_width;
	layout_unit ruby_over;
	int ruby_wider;
	/* What stands beside the piece's text in other boxes' text, and whether it heads a line (struct text_beside). */
	struct text_beside beside;
};

/*
 * One annotation on a line: the fragments of the two pieces around its base,
 * its box, the width of the two together and what of it is over the content
 * on each side, how many annotations deep its base is, and the baseline of its
 * text above the line's (negative under the line).
 *
 * The columns of a line are listed as their bases end, so those inside a base
 * come before its own: parent is the column whose base holds it closest (0
 * when none does, as that one is listed after it), and first is the first
 * listed of its own and of those inside its base.
 */
struct inline_ruby_column {
	size_t gap;
	size_t slot;
	size_t parent;
	size_t first;
	struct layout_box *text;
	layout_unit span;
	layout_unit over_start;
	layout_unit over_end;
	size_t level;
	int empty;
	layout_unit base_over;
	layout_unit base_under;
	layout_unit over;
	layout_unit under;
	layout_unit baseline;
};

/*
 * A box whose strut a line holds though it has no piece there: an inline
 * box with no piece at all (an empty one), or the forced break (brk) that
 * ends a line, which brings the strut of the box around it.  at is where
 * it is among the pieces: before the piece of that index (a forced break:
 * at its own piece).
 */
struct inline_lone {
	struct layout_box *box;
	size_t at;
	int brk;
	int wbr;
};

/*
 * The narrowing of a block's lines: how much each paragraph's lines are
 * narrowed, the lines each was given by the last making, the paragraph
 * being made, and what was taken off the room of the line being made.
 */
struct inline_balance {
	layout_unit narrow[INLINE_BALANCE_PARAGRAPHS];
	size_t lines[INLINE_BALANCE_PARAGRAPHS];
	size_t paragraph;
	layout_unit taken;
};

/*
 * The walk over a block's floats while its lines are made: the first placed
 * are placed, the first seen are met (those met and not placed wait to go
 * below the line), and the mark is where the walk was when the line being
 * made began, which a line made again goes back to.
 */
struct inline_float_walk {
	size_t placed;
	size_t seen;
	size_t mark_placed;
	size_t mark_seen;
	size_t mark_rects;
};

/*
 * The boxes on a line that have no fragment there and whose struts the
 * line holds: those noted while cutting (lone), and the boxes around the
 * trailing spaces the line drops (hang).
 */
struct inline_unseen {
	const struct inline_lone *lone;
	size_t lone_count;
	const struct inline_piece *hang;
	size_t hang_count;
};

/* The lengths from which lines may break inside a ruby annotation's base: the base's, or the annotation's, in UTF-16 units. */
#define INLINE_RUBY_BASE_LONG	5U
#define INLINE_RUBY_TEXT_LONG	9U

/* How a line meets a word that the lines cut (inline_finish_line). */
#define INLINE_LINE_REST	1U	/* it starts with the rest of the word the line before it cut */
#define INLINE_LINE_CUT		2U	/* it ends inside its last piece, which the next line goes on with */

/* A piece of a block as it was before the lines wrote over the rest of a word they cut, for it to be put back. */
struct inline_undone {
	size_t at;
	struct inline_piece was;
};

/*
 * The pieces the lines of one layout of a block wrote over (struct inline_undone), kept while the words are to be kept:
 * the latest one last.  failed says memory ran out, so the words are not kept.
 */
struct inline_undo {
	struct wb_vector pieces;
	int failed;
};

/*
 * The words kept that one layout of a block takes or will give: the record they were taken from (NULL: they were cut
 * here), whether they are to be kept, and what the fonts' picks held under as they were cut.
 */
struct inline_cuts_use {
	struct layout_cuts *record;
	int keep;
	uint64_t select_serial;
	struct inline_undo undo;
};

/*
 * The state of cutting a block's content into pieces: the block's width
 * (which replaced boxes are sized in), the pieces so far, the word being
 * gathered and whether the last character was collapsed whitespace.
 */
struct inline_cutter {
	struct layout_tree *tree;
	struct layout_box *block;
	/*
	 * The block's width.  In a block inline_cuts_plain admits, cutting does not read it: the words kept of one layout
	 * are used in another at another width.  Reading it in another place needs inline_cuts_plain changed too.
	 */
	layout_unit width;
	struct wb_vector pieces;
	/* The boxes the lines hold the struts of without a piece (struct inline_lone), in the order of the pieces. */
	struct wb_vector lone;
	/* The floats among the content (struct inline_lone, at where each is among the pieces), in order. */
	struct wb_vector floats;
	struct layout_box *box;
	struct layout_box *previous_box;
	struct layout_box *space_box;
	int previous_atomic;
	int soft_break;
	int word_wrap;
	size_t open_edge;
	/* Whether an inline box of the block repeats its borders and padding on each line (box-decoration-break: clone). */
	int clones;
	const uint16_t *word;
	size_t word_length;
	layout_unit word_width;
	int word_fallback;
	uint64_t word_script_faces;
	uint16_t word_web_faces[INLINE_WEB_FACES];
	/* Whether the word so far is all white space, and whether it is a preserved tab. */
	int word_blank;
	int word_tab;
	/* Whether the word so far is all ideographic spaces, in a box whose lines wrap and let them hang. */
	int word_ideographic;
	/*
	 * Whether the block's lines are put in the bidirectional order: a word is then cut where its characters change
	 * class (word_class: that of the word's last character), so each piece has one, and a paired bracket is a piece
	 * of its own.
	 */
	int bidi;
	/* Whether an inline box of the block isolates its content (inline_isolates). */
	int isolates;
	/* Whether a line of the block may be justified: a word is then cut wherever it may grow (text_justifies_beside). */
	int justifies;
	int word_class;
	uint32_t previous;
	struct text_cluster cluster;
	/* The cluster walk's state before the word's first character, when it continues a cluster (zeroed otherwise). */
	struct text_cluster word_cluster;
	int after_space;
	/*
	 * Whether anything but text has been met since the last forced break: the end edges after it then stay after the
	 * break, on the next line, rather than going before it.
	 */
	int after_break;
	/* Whether the last strong character since the last forced break is an Arabic letter (bidi), so digits are Arabic numbers. */
	int after_arabic;
	struct text_font font;
	/* How many ruby annotations' bases the content being cut is in: lines do not break there. */
	int column;
	/* The kind of mark the last text box ended with, its face and the piece holding it, while nothing has come between. */
	enum text_mark last_mark;
	int last_face;
	size_t last_piece;
	/* The kind of mark (enum text_mark) before the first character of the text box being cut. */
	uint8_t word_before;
	int error;
};

/*
 * How far a piece of a line reaches above and below its own baseline: an
 * atomic piece's margin box, or a text piece's line height.
 */
struct inline_reach {
	layout_unit above;
	layout_unit below;
};

/*
 * A box on a line for vertical-align: an inline box around some of its
 * pieces, or an atomic piece's own box.  Its parent is the inline box
 * around it (SIZE_MAX: the block); it reaches as far as its strut (when
 * it leaves its parent's baseline) and what it holds (held: anything at
 * all), and its shift is from its parent's baseline, then from the line's.
 * A box at the line's top or bottom is as tall as the tallest of the boxes
 * at the top and the bottom that go by it (tallest, and its vertical-align
 * in tallest_align, the first one's of those as tall).
 */
struct inline_align_node {
	const struct layout_box *box;
	size_t parent;
	struct inline_reach reach;
	layout_unit shift;
	int held;
	layout_unit tallest;
	int tallest_align;
	struct inline_reach mark;
	int marked;
	int edges;
};

/*
 * In quirks mode a box with no strut of its own around one at the line's
 * top or bottom marks its strut's top and bottom (mark, from its baseline)
 * for each box such a one goes by (edges: INLINE_EDGE_TOP when one at the
 * top does, INLINE_EDGE_BOTTOM when one at the bottom does).
 */
#define INLINE_EDGE_TOP		1
#define INLINE_EDGE_BOTTOM	2

/* The nodes and pieces of a short line fit on the stack; a longer line's go on the heap. */
#define INLINE_ALIGN_ROOM	32U

/*
 * The boxes that the walks of a line out to the block have met (the
 * latest INLINE_WALKED_ROOM of them): a walk that comes to one stops
 * there, as the walk that met it has held the struts from there out.
 */
#define INLINE_WALKED_ROOM	16U

struct inline_walked {
	const struct layout_box *boxes[INLINE_WALKED_ROOM];
	size_t count;
};

/*
 * A decorated inline box on a line, while inline_decorations goes along it: its
 * record, how deep its box is in the tree (found when the records are put in
 * order), and whether its own text is on the line.
 */
struct inline_decoration_work {
	struct layout_decoration record;
	size_t depth;
	int own;
};

/* A line of up to this many decorated boxes finds their records one by one; a line of more, through a table. */
#define INLINE_DECORATION_SCAN	8U

/* The records of a line's decorations so far, and the table they are found through (none while they are few). */
struct inline_decoration_list {
	struct inline_decoration_work *list;
	size_t used;
	size_t capacity;
	size_t *table;
	size_t mask;
};

/* The bidirectional classes the order of a line tells apart. */
#define INLINE_BIDI_NEUTRAL	WB_BIDI_NEUTRAL	/* whitespace, punctuation, symbols, marks */
#define INLINE_BIDI_LEFT	WB_BIDI_LEFT	/* L */
#define INLINE_BIDI_NUMBER	WB_BIDI_NUMBER	/* EN */
#define INLINE_BIDI_RIGHT	WB_BIDI_RIGHT	/* R and AL, and what only comes with them */
#define INLINE_BIDI_ARABIC	WB_BIDI_ARABIC	/* AN: the Arabic-Indic digits and their separators */
#define INLINE_CUT_BRACKET	5	/* a paired bracket, while the pieces are cut */
#define INLINE_ISOLATE_MAX	60	/* the deepest nesting of isolating boxes told apart (levels stop at 125) */

/*
 * For each piece of a block whose lines are put in the bidirectional order,
 * the last strong class before it in its paragraph (base at the paragraph's
 * start) and the first class that is not neutral from it to the paragraph's
 * end (NEUTRAL when none); each array has one entry more than the pieces.
 * base is the paragraphs' direction: RIGHT in a right-to-left block, else LEFT.  Where each paragraph takes its own
 * (unicode-bidi: plaintext), bases holds it for each piece and for the end; else it is NULL.
 */
struct inline_bidi_context {
	const unsigned char *before;
	const unsigned char *after;
	int base;
	const unsigned char *bases;
	/* Whether some inline box isolates its content, so the pieces are not all at the paragraph's level. */
	int isolates;
};

/* The one space a collapsed run of whitespace is drawn as. */
static const uint16_t inline_space[1] = { 0x20U };

/* How the words kept are used, read from the environment once for the process (inline_cuts_mode_get) and not written again. */
static struct wb_once inline_cuts_once = WB_ONCE_INIT;
static enum inline_cuts_mode inline_cuts_env;

static int inline_cut(struct layout_tree *tree, struct layout_box *box, struct inline_cutter *cutter);
static int inline_cuts_open(struct layout_tree *tree, struct layout_box *box, struct inline_cutter *cutter, struct inline_cuts_use *use);
static void inline_cuts_close(struct layout_tree *tree, struct layout_box *box, struct inline_cutter *cutter, struct inline_cuts_use *use, int error);
static enum inline_cuts_mode inline_cuts_mode_get(void);
static void inline_cuts_mode_read(void *argument);
static int inline_cuts_plain(const struct layout_tree *tree, const struct layout_box *box);
static int inline_cuts_content_plain(const struct layout_box *box);
static void inline_cuts_models(struct layout_box *box, layout_unit width);
static void inline_cuts_check(const struct layout_cuts *record, const struct inline_cutter *cutter, const struct layout_box *box);
static size_t inline_cuts_bytes(const struct inline_cutter *cutter);
static int inline_cuts_fits(const struct layout_tree *tree, const struct layout_box *box, const struct inline_cutter *cutter);
static void inline_undo_note(struct inline_undo *undo, size_t index, const struct inline_piece *was);
static void inline_undo_restore(const struct inline_undo *undo, struct inline_piece *pieces);
static layout_unit inline_pen_clamp(int64_t value);
static layout_unit inline_pen_add(layout_unit a, layout_unit b);
static layout_unit inline_pen_sub(layout_unit a, layout_unit b);
static void inline_collect(struct inline_cutter *cutter, struct layout_box *box);
static void inline_add_edge(struct inline_cutter *cutter, struct layout_box *box, int edge);
static void inline_add_lone(struct inline_cutter *cutter, struct layout_box *box, int brk, int wbr);
static size_t inline_edge_place(const struct inline_cutter *cutter, const struct layout_box *box);
static int inline_within(const struct layout_box *node, const struct layout_box *box);
static size_t inline_decoration_hash(const struct layout_box *box);
PORTABLE_NOINLINE static size_t inline_decoration_probe(const struct inline_decoration_work *list, const size_t *table, size_t mask, const struct layout_box *box);
static size_t inline_decoration_find(const struct inline_decoration_work *list, size_t used, const size_t *table, size_t mask, const struct layout_box *box);
PORTABLE_NOINLINE static void inline_decoration_insert(size_t *table, size_t mask, const struct inline_decoration_work *list, size_t at);
PORTABLE_NOINLINE static int inline_decoration_table(size_t **table, size_t *mask, const struct inline_decoration_work *list, size_t used);
static int inline_decoration_order(struct layout_decoration *out, struct inline_decoration_work *list, size_t used);
static int inline_decoration_add(struct inline_decoration_list *decorations, const struct layout_fragment *fragment, struct layout_box *node);
static int inline_decorations(struct layout_tree *tree, struct layout_box *box, struct layout_line *line, size_t count, const struct inline_align_node *nodes, size_t node_count);
static void *inline_store_take(struct layout_tree *tree, struct layout_box *box, size_t size, int clear);
static void inline_cut_text(struct inline_cutter *cutter, struct layout_box *box);
static int inline_add_combined(struct inline_cutter *cutter, struct layout_box *box);
static uint8_t inline_mark_join(struct inline_cutter *cutter, const struct layout_box *box);
static void inline_mark_leave(struct inline_cutter *cutter, const struct layout_box *box);
static int inline_mark_advance(struct layout_tree *tree, const struct inline_piece *piece, int last, layout_unit *advance);
static int inline_line_head(struct layout_tree *tree, struct inline_piece *pieces, size_t start, size_t count, int wrapped, struct inline_undo *undo);
static int inline_line_tail(struct layout_tree *tree, struct inline_piece *pieces, size_t index, size_t count, layout_unit room, struct inline_undo *undo, size_t *tailed);
static int inline_line_untail(struct layout_tree *tree, struct inline_piece *pieces, size_t *tailed);
static int inline_arabic_letter(uint32_t code_point);
static void inline_add_replaced(struct inline_cutter *cutter, struct layout_box *box);
static void inline_add_atomic(struct inline_cutter *cutter, struct layout_box *box);
static int inline_first_baseline(const struct layout_box *box, layout_unit *baseline, int depth, int placed);
static layout_unit inline_control_baseline(const struct layout_box *box);
static int inline_row_synthesized(const struct layout_box *row, layout_unit *baseline, int placed);
static const struct layout_box *inline_table_edge(const struct layout_box *table, int last, int placed);
static layout_unit inline_line_across(const struct layout_box *box, const struct layout_line *line, int logical);
static int inline_item_line_baseline(const struct layout_box *container, const struct layout_box *item, int last, layout_unit total, layout_unit *offset);
static layout_unit inline_item_made_baseline(const struct css_style *style, int across, layout_unit total);
static int inline_cell_unaligned(const struct layout_box *cell);
static int inline_items_baseline(const struct layout_box *box, layout_unit *baseline, int last, int vertical, int placed);
static int inline_is_legend(const struct layout_box *box, const struct layout_box *child);
static int inline_hides_baseline(const struct layout_box *box);
static int inline_last_baseline(const struct layout_box *box, layout_unit *baseline, int depth, int placed, int atomic);
static layout_unit inline_child_top(const struct layout_box *child, int placed);
static int inline_border_baseline(const struct layout_box *box, layout_unit *baseline, int last, int placed);
static void inline_reorder(struct layout_line *line, size_t count, const struct inline_bidi_context *bidi, size_t piece_start, size_t piece_end);
static int inline_reorders(const struct layout_box *box);
static int inline_edge_left(const struct layout_box *box, int edge);
static layout_unit inline_edge_width(const struct layout_box *box, int edge);
static layout_unit inline_clone_width(const struct inline_piece *pieces, size_t at, int edge);
static int inline_clone_edges(const struct inline_piece *pieces, size_t at, int edge, struct layout_box **boxes, size_t room);
static int inline_clone_own(const struct inline_piece *pieces, size_t at, const struct layout_box *node, int edge);
static int inline_fragment_in(const struct layout_fragment *fragment, const struct layout_box *box);
static void inline_place_edges(struct layout_line *line, size_t count, int reordered);
static int inline_bidi_terminator(uint32_t code_point);
static int inline_fragment_et(const struct layout_fragment *fragment);
static int inline_bidi_class(uint32_t code_point);
static const struct layout_box *inline_isolate_of(const struct layout_box *box, int edge, int *depth);
static int inline_isolates(const struct layout_box *box);
static int inline_overrides(const struct layout_box *box);
static const struct layout_box *inline_isolate_at(const struct layout_box *inner, int depth, int want);
static int inline_level_of(int class, int e);
static int inline_neutral_level(const unsigned char *kind, const unsigned char *depth, size_t from, size_t to, size_t index, size_t next, int d, int e, int sos, int eos);
static void inline_resolve(const struct layout_line *line, unsigned char *kind, const unsigned char *depth, const struct layout_box *const *inner, unsigned char *level, unsigned char *cut, size_t count, size_t from, size_t to, int d, int e, int sos, int eos, const struct layout_box *owner);
static void inline_bidi_scan(const uint16_t *text, size_t length, int *first, int *last_strong, int *kind);
static void inline_bidi_fill(const struct inline_piece *pieces, size_t count, int base, const unsigned char *bases, int isolates, unsigned char *before, unsigned char *after);
static int inline_plaintext(const struct layout_box *box);
static void inline_paragraph_bases(const struct inline_piece *pieces, size_t count, unsigned char *bases);
static int inline_first_strong(const uint16_t *text, size_t length);
static int inline_line_rtl(const struct layout_box *box, const struct inline_bidi_context *bidi, size_t bidi_start);
static int inline_holds_right(const struct layout_box *block);
static int inline_cut_class(const uint16_t *text, size_t length, size_t offset, size_t used, uint32_t code_point, int before);
static int inline_class_step(const uint16_t *text, size_t length, size_t offset, size_t used, uint32_t code_point, int before, int *after_arabic);
static size_t inline_bidi_cut(const uint16_t *units, size_t length, size_t start, size_t end, int after_arabic, struct layout_fragment *fragments);
static void inline_bidi_push(struct layout_bidi_run *runs, size_t *count, size_t start, size_t end, unsigned char level);
static int inline_bracket(const uint16_t *text, size_t length);
static int inline_bracket_match(uint16_t open, uint16_t close);
static void inline_reorder_pairs(const struct layout_line *line, size_t count, unsigned char *kind, int before, int base, const unsigned char *idepth, int d, size_t from, size_t to);
static int inline_align(struct layout_tree *tree, struct layout_box *box, const struct css_style *first, struct layout_line *line, struct inline_reach *reach, size_t count, const struct inline_unseen *unseen, layout_unit *above, layout_unit *below, struct inline_align_node *room, struct inline_align_node **nodes, size_t *node_count);
static int inline_align_grow(struct inline_align_node **list, struct inline_align_node *room, size_t *capacity, size_t used, size_t need);
static int inline_walked_met(struct inline_walked *walked, const struct layout_box *box);
static int inline_quirky(const struct layout_box *box);
static int inline_lone_covered(const struct layout_line *line, size_t count, const struct layout_box *base);
static const struct layout_box *inline_unseen_box(const struct inline_unseen *unseen, size_t index, int *kind);
static int inline_central(const struct layout_box *box);
static int inline_central_items(const struct inline_cutter *cutter, const struct layout_box *box, layout_unit *baseline);
static layout_unit inline_central_shift(const struct layout_tree *tree, const struct layout_box *parent, const struct layout_box *box);
static void inline_box_strut(struct layout_tree *tree, const struct layout_box *block, const struct css_style *first, const struct layout_box *inner, struct inline_reach *strut);
static layout_unit inline_shift(const struct layout_tree *tree, const struct layout_box *box, const struct css_style *style, const struct inline_reach *reach);
static layout_unit inline_half_x_height(const struct layout_tree *tree, const struct css_style *style);
static size_t inline_align_node(struct inline_align_node *nodes, size_t *used, size_t last, const struct layout_box *box, const struct layout_box *block, int own);
static void inline_align_hold(struct inline_reach *into, int *held, const struct inline_reach *reach, layout_unit shift);
static void inline_align_marks(struct layout_tree *tree, const struct layout_box *block, const struct css_style *first, struct inline_align_node *list, size_t used, int *line_edges);
static void inline_align_mark(struct inline_reach *into, int *held, const struct inline_reach *mark, int edges);
static int inline_at_edge(const struct css_style *style);
static size_t inline_align_gone_by(const struct inline_align_node *list, size_t index);
static void inline_align_fit(struct inline_reach *reach, int *held, layout_unit tallest, int align);
static int inline_mirrored(const struct layout_box *box);
static layout_unit inline_line_baseline(const struct layout_box *box, const struct layout_line *line);
static void inline_place_atomics(const struct layout_box *box, const struct layout_line *line);
static void inline_replaced_extent(const struct layout_box *box, layout_unit *above, layout_unit *below);
static layout_unit inline_margin_height(const struct layout_box *box);
static void inline_flush_word(struct inline_cutter *cutter);
static void inline_add_piece(struct inline_cutter *cutter, const uint16_t *text, size_t length, layout_unit width, int space, int forced_break);
static void inline_piece_source(struct inline_cutter *cutter, size_t source, size_t length);
static void inline_piece_units(struct inline_cutter *cutter, const struct layout_box *box, size_t unit, size_t length);
static void inline_piece_extend(struct inline_cutter *cutter, const struct layout_box *box, size_t source, size_t length);
static void inline_note_web_face(struct inline_cutter *cutter, int face);
static layout_unit inline_advance(struct inline_cutter *cutter, uint32_t code_point);
static layout_unit inline_shaped_advance(struct inline_cutter *cutter, struct text_shape_walk *shape, const struct text_shaped *shaped);
static layout_unit inline_space_advance(struct inline_cutter *cutter, const struct layout_box *box, size_t offset);
static layout_unit inline_glyph_advance(struct inline_cutter *cutter, uint32_t code_point, const struct text_glyph *glyph);
static int inline_wrap_before(struct inline_cutter *cutter, struct layout_box *box, uint32_t first, int atomic, int continues);
static void inline_mark_wrap(struct inline_cutter *cutter, int wrap);
static const struct layout_box *inline_common_ancestor(const struct layout_box *block, const struct layout_box *a, const struct layout_box *b);
static int inline_run_stops(const struct inline_piece *pieces, size_t index, size_t count);
static void inline_run_tabs(struct layout_tree *tree, const struct layout_box *box, struct inline_piece *pieces, size_t index, size_t count, layout_unit line_left, layout_unit line_width, layout_unit x);
static layout_unit inline_run_width(const struct inline_piece *pieces, size_t index, size_t count, layout_unit limit);
static size_t inline_run_end(const struct inline_piece *pieces, size_t index, size_t count, layout_unit limit);
static size_t inline_hyphen_piece(const struct inline_piece *pieces, size_t start, size_t end);
static layout_unit inline_run_hyphenated(struct layout_tree *tree, const struct inline_piece *pieces, size_t index, size_t count, layout_unit limit);
static int inline_run_splits(struct layout_tree *tree, const struct inline_piece *pieces, size_t index, size_t count, layout_unit limit);
static int inline_run_fills(const struct layout_tree *tree, const struct inline_piece *pieces, size_t index, size_t count, layout_unit limit);
static int inline_breaks_all(const struct layout_tree *tree, const struct inline_piece *piece);
static int inline_has_trailing_wbr(const struct wb_vector *lone, size_t at);
static int inline_is_wbr(const struct layout_box *box);
static int inline_build_lines(struct layout_tree *tree, struct layout_box *box, struct inline_piece *pieces, size_t count, const struct wb_vector *lone, const struct wb_vector *floats, int clones, int reorders, int isolates, struct inline_undo *undo);
static int inline_finish_line(struct layout_tree *tree, struct layout_box *box, const struct inline_piece *pieces, size_t begin, size_t start, size_t end, unsigned int cuts, const struct wb_vector *lone, const struct inline_bidi_context *bidi, layout_unit *cursor, struct wb_vector *lines, int first_line, layout_unit line_left, layout_unit line_width, int clones, int wrapped);
static int inline_dropped_space(const struct layout_tree *tree, const struct inline_piece *pieces, size_t index, size_t trim_from);
static int inline_justify_gap(const struct inline_piece *pieces, size_t index, size_t end);
static int inline_finish_pieces(struct layout_tree *tree, struct layout_box *box, const struct inline_piece *pieces, size_t start, size_t end, const struct inline_unseen *unseen, const struct inline_bidi_context *bidi, size_t bidi_start, size_t bidi_end, layout_unit *cursor, struct wb_vector *lines, int first_line, layout_unit line_left, layout_unit line_width, int wrapped);
static int inline_place_floats(struct layout_tree *tree, struct layout_box *box, const struct wb_vector *floats, struct inline_float_walk *walk, size_t upto, layout_unit top);
static int inline_meet_floats(struct layout_tree *tree, struct layout_box *box, const struct inline_piece *pieces, size_t start, size_t index, const struct wb_vector *floats, struct inline_float_walk *walk, layout_unit cursor, layout_unit x, layout_unit line_width, int content, int *moved);
static void inline_floats_undo(struct layout_tree *tree, struct inline_float_walk *walk);
static void inline_room(struct layout_tree *tree, struct layout_box *box, layout_unit cursor, layout_unit band, int first, layout_unit *left, layout_unit *width, layout_unit *room);
static void inline_indent(const struct layout_box *box, layout_unit *left, layout_unit *width);
static int inline_line_settled(struct layout_tree *tree, const struct layout_box *box, const struct wb_vector *lines, layout_unit before, layout_unit line_left, layout_unit line_width);
static int inline_narrowest(const struct layout_tree *tree);
static layout_unit inline_tab_width(struct layout_tree *tree, const struct layout_box *box, const struct inline_piece *piece, layout_unit line_left, layout_unit line_width, layout_unit x);
static int inline_wraps(const struct layout_box *box);
static int inline_balances(const struct layout_tree *tree, const struct layout_box *box, const struct inline_cutter *cutter);
static int inline_balance_again(struct layout_tree *tree, struct layout_box *box, struct inline_cutter *cutter, struct inline_cuts_use *cuts, const struct layout_clamp *saved, size_t floats);
static int inline_balance_lines(struct layout_tree *tree, struct layout_box *box, struct inline_cutter *cutter, struct inline_cuts_use *cuts, const struct layout_clamp *saved, size_t floats);
static int inline_breaks_anywhere(const struct layout_tree *tree, const struct inline_piece *piece);
static int inline_mark_ellipsis(struct layout_tree *tree, const struct layout_box *box, struct layout_line *line, int first_line, layout_unit x, layout_unit line_left, layout_unit line_width);
static int inline_set_ellipsis(struct layout_tree *tree, const struct layout_box *box, struct layout_line *line, int first_line, layout_unit line_left, layout_unit line_width);
static int inline_clamp(struct layout_tree *tree, struct layout_box *box);
static int inline_clamp_follows(const struct layout_box *box, const struct layout_box *root);
static int inline_clamp_mark(struct layout_tree *tree, const struct layout_box *box, struct layout_line *line, const struct layout_clamp *clamp);
static int inline_split_point(struct layout_tree *tree, const struct inline_piece *piece, layout_unit room, int least, size_t *units, layout_unit *width);
static void inline_line_height(const struct layout_tree *tree, const struct css_style *style, layout_unit *above, layout_unit *below);
static int inline_trimmable(const struct layout_box *box);
static void inline_trim_edges(const struct layout_tree *tree, const struct css_style *style, int edge, layout_unit *over, layout_unit *under);
static void inline_trim_end(const struct layout_tree *tree, struct layout_box *box);
static layout_unit inline_tab_interval(const struct css_style *style, layout_unit space);
static void inline_font_extent(const struct layout_tree *tree, const struct text_font *font, const struct css_style *style, layout_unit *above, layout_unit *below);
static int inline_pieces_alike(const struct inline_piece *one, const struct inline_piece *other);
static void inline_piece_extent(struct layout_tree *tree, const struct inline_piece *piece, layout_unit *above, layout_unit *below);
static void inline_raise_extent(struct layout_tree *tree, const struct inline_piece *piece, int face, layout_unit *above, layout_unit *below);
static int inline_vertical_absolute_grid(const struct layout_box *box);
static void inline_collect_ruby(struct inline_cutter *cutter, struct layout_box *ruby);
static void inline_ruby_space(struct inline_cutter *cutter, struct layout_box *box);
static size_t inline_ruby_open(struct inline_cutter *cutter, struct layout_box *ruby);
static void inline_ruby_close(struct inline_cutter *cutter, struct layout_box *ruby, struct layout_box *text, size_t at);
static void inline_ruby_slot(struct inline_cutter *cutter, struct layout_box *text, size_t at);
static int inline_ruby_too_long(const struct inline_cutter *cutter, const struct layout_box *ruby, const struct layout_box *text, size_t at, layout_unit width);
static void inline_ruby_unannotated(struct inline_cutter *cutter, struct layout_box *text, size_t at);
static void inline_ruby_spread(struct inline_cutter *cutter, struct layout_box *ruby, size_t at, layout_unit width);
static void inline_ruby_overhang(struct inline_piece *pieces, size_t count);
static layout_unit inline_ruby_reach(const struct inline_piece *beside, const struct layout_box *ruby, const struct layout_box *text, layout_unit room);
static void inline_ruby_widths(struct inline_piece *pieces, size_t start, size_t index, size_t count, int line_content, layout_unit line_width, layout_unit *x);
static int inline_ruby_stack(struct layout_tree *tree, struct layout_box *box, const struct inline_piece *pieces, size_t start, size_t end, int first_line, const struct layout_line *line, struct inline_ruby_column **columns, size_t *count, layout_unit *over, layout_unit *under);
static int inline_ruby_columns(struct layout_tree *tree, struct layout_box *box, const struct inline_piece *pieces, size_t start, size_t end, const struct layout_line *line, struct inline_ruby_column **columns, size_t *count);
static void inline_ruby_column(const struct inline_piece *pieces, const struct layout_line *line, size_t gap, size_t gap_piece, size_t slot, size_t slot_piece, struct inline_ruby_column *column);
static int inline_ruby_levels(struct layout_tree *tree, const struct layout_box *first_line_block, const struct layout_line *line, struct inline_ruby_column *columns, size_t count, layout_unit *over, layout_unit *under);
static int inline_ruby_bases(struct layout_tree *tree, const struct layout_box *first_line_block, const struct layout_line *line, struct inline_ruby_column *columns, size_t count, size_t *levels);
static int inline_ruby_level(struct layout_tree *tree, struct inline_ruby_column *columns, size_t count, size_t level, int side, layout_unit *over, layout_unit *under);
static void inline_ruby_grow(struct inline_ruby_column *columns, size_t index, int side, layout_unit *over, layout_unit *under);
static int inline_ruby_push(const struct layout_tree *tree, const struct layout_box *box, const struct layout_line *line, const struct layout_line *above, const struct layout_box *above_first_line, layout_unit cursor, layout_unit over, layout_unit *push);
static int inline_ruby_room_under(const struct layout_tree *tree, const struct layout_box *box, const struct layout_line *above, const struct layout_box *above_first_line, layout_unit cursor, layout_unit *room);
static void inline_ruby_place(const struct layout_line *line, const struct inline_ruby_column *columns, size_t count);
static int inline_vertical_simple(const struct layout_box *box, int depth, int mode, int direction);
static layout_unit inline_vertical_room(const struct layout_box *box);

/*
 * Lays out a block's inline content into lines; the block's content
 * height becomes the lines' total height.
 */
int
layout_inline(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct inline_cutter cutter;
	struct inline_cuts_use cuts;
	struct inline_undo *undo;
	struct inline_balance balance;
	struct layout_clamp clamp;
	const struct inline_piece *pieces;
	layout_unit room;
	layout_unit advance;
	size_t floats;
	size_t index;
	int balances;
	int rl_non_grid;
	int rl_fixed_grid;
	int rl_auto_grid;
	int rl_orthogonal;
	int vertical;
	int error;

	/* The lines laid in the box, with its width, are part of its trace. */
	layout_trace_operation(tree, box, LAYOUT_TRACE_INLINE, box->width, 0);

	/* Bounded text-only vertical blocks map logical lines to physical axes. */
	rl_non_grid = box->style->width.unit == CSS_UNIT_PX &&
	    box->style->height.unit == CSS_UNIT_PX &&
	    box->style->box_sizing == CSS_BOX_SIZING_CONTENT &&
	    (box->parent == NULL ||
	    (box->parent->style->display != CSS_DISPLAY_GRID &&
	    box->parent->style->display != CSS_DISPLAY_INLINE_GRID));
	rl_fixed_grid = box->parent != NULL &&
	    box->parent->style->display == CSS_DISPLAY_INLINE_GRID &&
	    (box->parent->style->writing_mode == CSS_WRITING_VERTICAL_RL ||
	    ((box->parent->style->writing_mode == CSS_WRITING_VERTICAL_LR ||
	    box->parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) &&
	    box->out_of_flow && inline_vertical_absolute_grid(box))) &&
	    box->parent->style->column_count != 0 &&
	    box->parent->style->row_count != 0;
	rl_orthogonal = box->grid_orthogonal && !box->out_of_flow;
	rl_auto_grid = box->parent != NULL &&
	    box->parent->style->display == CSS_DISPLAY_INLINE_GRID &&
	    box->parent->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    box->parent->style->column_count == 0 &&
	    box->parent->style->row_count == 0 &&
	    box->parent->style->width.unit == CSS_UNIT_PX &&
	    box->parent->style->height.unit == CSS_UNIT_PX &&
	    box->style->height.unit == CSS_UNIT_PX;
	vertical = (box->style->writing_mode == CSS_WRITING_VERTICAL_LR ||
	    (box->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    (rl_non_grid || rl_fixed_grid || rl_auto_grid || rl_orthogonal))) &&
	    (box->style->direction == CSS_DIRECTION_LTR ||
	    (box->style->direction == CSS_DIRECTION_RTL && box->out_of_flow &&
	    inline_vertical_absolute_grid(box))) &&
	    (box->style->text_align == CSS_TEXT_ALIGN_START || box->style->text_align == CSS_TEXT_ALIGN_LEFT) &&
	    box->style->text_align_last == CSS_TEXT_ALIGN_AUTO &&
	    inline_vertical_simple(box, 0, box->style->writing_mode, box->style->direction);

	/* Takes the words kept of the block's last layout, or cuts its content into them. */
	error = inline_cuts_open(tree, box, &cutter, &cuts);
	if (error != 0)
		return error;

	/* Only lines that fit a definite physical inline room use this unwrapped mapping. */
	if (vertical) {
		room = inline_vertical_room(box);
		advance = 0;
		pieces = cutter.pieces.items;
		for (index = 0; index < cutter.pieces.count; index++) {
			/* An explicit break starts a new line's inline advance. */
			if (pieces[index].forced_break) {
				advance = 0;
				continue;
			}

			/* A run beyond the room needs the established wrapping path. */
			advance += pieces[index].width;
			if (advance > room) {
				vertical = 0;
				break;
			}
		}
	}
	box->vertical_inline = vertical;

	/* Packs the pieces into lines, noting what they write over when the words are to be kept. */
	undo = NULL;
	if (cuts.keep)
		undo = &cuts.undo;

	/* A balanced block makes its lines again from the same words, so what they write over is always noted, and what they count is kept. */
	balances = inline_balances(tree, box, &cutter);
	floats = 0;
	memset(&clamp, 0, sizeof(clamp));
	if (balances) {
		undo = &cuts.undo;
		memset(&balance, 0, sizeof(balance));
		box->balance = &balance;
		if (tree->clamp != NULL)
			clamp = *tree->clamp;
		if (tree->floats != NULL)
			floats = tree->floats->count;
	}
	error = inline_build_lines(tree, box, cutter.pieces.items, cutter.pieces.count, &cutter.lone, &cutter.floats,
	    cutter.clones && !box->vertical_inline && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB,
	    cutter.bidi, cutter.isolates, undo);
	if (error == 0 && balances)
		error = inline_balance_lines(tree, box, &cutter, &cuts, &clamp, floats);
	box->balance = NULL;

	/* Keeps the words for the block's next layout, or releases them. */
	inline_cuts_close(tree, box, &cutter, &cuts, error);
	if (error != 0)
		return error;
	if (vertical && box->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
		/* The first block-axis line starts at the physical right edge. */
		for (index = 0; index < box->line_count; index++)
			box->lines[index].y = box->width - box->lines[index].y - box->lines[index].height;
	}

	/* Succeeded: the block has its lines and its height. */
	return 0;
}

/*
 * Tells whether a block's lines are balanced: a laid out block with
 * horizontal lines that wrap, asking for it, without shaped floats, ruby or
 * tabs (whose widths are made with the lines) and with no more paragraphs
 * than are kept.
 */
static int
inline_balances(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct inline_cutter *cutter)
{
	const struct inline_piece *pieces;
	size_t breaks;
	size_t index;

	/* A measuring layout takes the widest and narrowest content, which balancing does not change. */
	if (box->style->text_wrap_style != CSS_TEXT_WRAP_STYLE_BALANCE || tree->measuring != 0)
		return 0;
	if (box->vertical_inline || box->ruby_spread || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (!inline_wraps(box) || layout_floats_shaped(tree))
		return 0;

	/* Each forced break ends a paragraph. */
	pieces = cutter->pieces.items;
	breaks = 0;
	for (index = 0; index < cutter->pieces.count; index++) {
		if (pieces[index].ruby || pieces[index].tab)
			return 0;
		if (pieces[index].forced_break)
			breaks++;
	}
	if (breaks >= INLINE_BALANCE_PARAGRAPHS)
		return 0;

	/* Succeeded: the lines are balanced. */
	return 1;
}

/* Makes a balanced block's lines again, with the pieces, the line clamp and the floats as they were before the lines were made. */
static int
inline_balance_again(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_cutter *cutter,
	struct inline_cuts_use *cuts,
	const struct layout_clamp *saved,
	size_t floats)
{
	int error;

	/* What the last making wrote over and counted is taken back. */
	inline_undo_restore(&cuts->undo, cutter->pieces.items);
	wb_vector_clear(&cuts->undo.pieces);
	if (tree->clamp != NULL)
		*tree->clamp = *saved;
	box->clamp_line = 0;
	box->clamped = 0;
	if (tree->floats != NULL)
		tree->floats->count = floats;

	/* The lines are made as they were the first time, but for the narrowing. */
	error = inline_build_lines(tree, box, cutter->pieces.items, cutter->pieces.count, &cutter->lone, &cutter->floats,
	    cutter->clones && !box->vertical_inline && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB,
	    cutter->bidi, cutter->isolates, &cuts->undo);
	if (error != 0)
		return error;

	/* Without the notes the pieces cannot be put back. */
	if (cuts->undo.failed)
		return ENOMEM;

	/* Succeeded: the lines are made again. */
	return 0;
}

/*
 * Balances each paragraph of a block whose lines were made once: a
 * paragraph of two to INLINE_BALANCE_LINES lines is narrowed as far as it
 * keeps that many lines and the block grows no taller, found by halving.
 * The lines are left as made with the narrowing found.
 */
static int
inline_balance_lines(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_cutter *cutter,
	struct inline_cuts_use *cuts,
	const struct layout_clamp *saved,
	size_t floats)
{
	struct inline_balance *balance;
	const struct inline_piece *pieces;
	layout_unit height;
	layout_unit widest;
	layout_unit run;
	layout_unit low;
	layout_unit high;
	layout_unit middle;
	size_t paragraph;
	size_t count;
	size_t lines;
	size_t index;
	int starts;
	int stale;
	int error;

	/* A block its line clamp cuts, and one whose lines met shaped floats, keeps its lines. */
	if (tree->clamp != NULL && saved->left > 0 && box->line_count > (size_t)saved->left)
		return 0;
	if (layout_floats_shaped(tree))
		return 0;

	balance = box->balance;
	pieces = cutter->pieces.items;
	count = cutter->pieces.count;
	height = box->height;
	index = 0;
	for (paragraph = 0; paragraph < INLINE_BALANCE_PARAGRAPHS && index < count; paragraph++) {
		/* The widest run that cannot break, which no line may be narrower than; index is left after the paragraph's forced break. */
		widest = 0;
		starts = 1;
		for (; index < count && !pieces[index].forced_break; index++) {
			if (pieces[index].space || pieces[index].hangs) {
				starts = 1;
				continue;
			}
			if (starts || pieces[index].wrap_before) {
				run = inline_run_width(pieces, index, count, box->width);
				if (run > widest)
					widest = run;
			}
			starts = 0;
		}
		index++;

		/* A single line and a long paragraph are left as they are, and so is one a word overflows. */
		lines = balance->lines[paragraph];
		if (lines < 2U || lines > INLINE_BALANCE_LINES || widest > box->width)
			continue;

		/* The widest narrowing that keeps the lines and the height, to a pixel. */
		low = 0;
		high = box->width - widest;
		stale = 0;
		while (high - low > LAYOUT_UNIT) {
			middle = low + (high - low) / 2;
			balance->narrow[paragraph] = middle;
			error = inline_balance_again(tree, box, cutter, cuts, saved, floats);
			if (error != 0)
				return error;
			if (balance->lines[paragraph] == lines && box->height <= height) {
				low = middle;
				stale = 0;
			} else {
				high = middle;
				stale = 1;
			}
		}
		balance->narrow[paragraph] = low;

		/* The last lines made were of a narrowing that did not keep them: they are made with the one found. */
		if (stale) {
			error = inline_balance_again(tree, box, cutter, cuts, saved, floats);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the paragraphs are balanced. */
	return 0;
}

/*
 * Drops the words kept for a box, for a change to what its content is cut into.  The record stays on the tree's list.
 */
void
layout_cuts_discard(
	struct layout_box *box)
{
	/* A box that holds no record has nothing to drop. */
	if (box->cuts == NULL)
		return;

	/* The words go; the record is not of this tree until words are kept in it again. */
	wb_vector_release(&box->cuts->pieces);
	wb_vector_release(&box->cuts->lone);
	box->cuts->tree_serial = 0;
}

/*
 * Moves a list of records of words kept to the front of another, which takes them over.
 */
void
layout_cuts_join(
	struct layout_cuts **into,
	struct layout_cuts *list)
{
	struct layout_cuts *last;

	/* An empty list adds nothing. */
	if (list == NULL)
		return;

	/* The other list goes after the last record of this one, walked so that the longer list is not walked again. */
	for (last = list; last->next != NULL; last = last->next)
		continue;
	last->next = *into;
	*into = list;
}

/*
 * Releases every record of words kept for a tree's blocks, and takes them off their boxes.
 */
void
layout_cuts_release(
	struct layout_tree *tree)
{
	struct layout_cuts *record;
	struct layout_cuts *next;

	/* A box may go on to the next tree, so none keeps a pointer to its record. */
	for (record = tree->cuts; record != NULL; record = next) {
		next = record->next;
		if (record->box->cuts == record)
			record->box->cuts = NULL;
		wb_vector_release(&record->pieces);
		wb_vector_release(&record->lone);
		free(record);
	}

	/* The tree holds none. */
	tree->cuts = NULL;
	tree->cuts_bytes = 0;
}

/*
 * Puts the line from start to end of a control's text (length of it, its paragraphs ended by line feeds) in the order
 * the bidirectional algorithm shows it, with the block's own rules: the runs of one level each, from the left, in
 * *runs (malloc'd, the caller frees it).  rtl is the control's direction.  The white space that ends the line stands
 * at that direction's level (rule L1).  A left-to-right line without right-to-left text keeps its order: *count is 0.
 */
int
layout_bidi_runs(
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end,
	int rtl,
	struct layout_bidi_run **runs,
	size_t *count)
{
	struct layout_fragment *fragments;
	struct layout_bidi_run *made;
	struct inline_bidi_context bidi;
	struct layout_line line;
	unsigned char *context;
	uint32_t code_point;
	size_t offset;
	size_t used;
	size_t solid;
	size_t pieces;
	size_t made_count;
	size_t index;
	size_t from;
	int holds;
	int space;
	int class;
	int base;
	int before;
	int after;
	int after_arabic;

	*runs = NULL;
	*count = 0;
	if (end <= start)
		return 0;

	/* A left-to-right line with no right-to-left text shows as it stands. */
	if (!rtl) {
		holds = 0;
		for (offset = start; offset < end && !holds; offset += used) {
			used = 1;
			if (units[offset] < 0x0590U)
				continue;
			used = wb_utf16_decode(units + offset, end - offset, &code_point);
			class = inline_bidi_class(code_point);
			if (class == INLINE_BIDI_RIGHT || class == INLINE_BIDI_ARABIC)
				holds = 1;
		}
		if (!holds)
			return 0;
	}

	/* The white space that ends the line is set aside. */
	solid = end;
	while (solid > start) {
		space = text_is_space(units[solid - 1U]);
		if (!space)
			break;
		solid--;
	}

	/* What comes before the line in its paragraph: the last strong class, the control's direction when there is none. */
	base = INLINE_BIDI_LEFT;
	if (rtl)
		base = INLINE_BIDI_RIGHT;
	before = base;
	after_arabic = 0;
	offset = start;
	while (offset > 0 && units[offset - 1U] != 0x0aU) {
		/* Steps back one code point. */
		offset--;
		if (offset > 0 && (units[offset] & 0xfc00U) == 0xdc00U && (units[offset - 1U] & 0xfc00U) == 0xd800U)
			offset--;
		(void)wb_utf16_decode(units + offset, length - offset, &code_point);
		class = inline_bidi_class(code_point);
		if (class == INLINE_BIDI_LEFT) {
			before = class;
			break;
		}
		if (class == INLINE_BIDI_RIGHT) {
			before = class;
			after_arabic = inline_arabic_letter(code_point);
			break;
		}
	}

	/* What comes after it in its paragraph: the first class that is not neutral. */
	after = INLINE_BIDI_NEUTRAL;
	for (offset = end; offset < length && units[offset] != 0x0aU; offset += used) {
		used = wb_utf16_decode(units + offset, length - offset, &code_point);
		class = inline_bidi_class(code_point);
		if (class != INLINE_BIDI_NEUTRAL) {
			after = class;
			break;
		}
	}

	/* The pieces of the line, each with its one class, and the context of the line beside them. */
	pieces = inline_bidi_cut(units, length, start, solid, after_arabic, NULL);
	fragments = calloc(pieces + 1U, sizeof(*fragments) + 2U);
	made = malloc((pieces + 1U) * sizeof(*made));
	if (fragments == NULL || made == NULL) {
		free(fragments);
		free(made);
		return ENOMEM;
	}
	(void)inline_bidi_cut(units, length, start, solid, after_arabic, fragments);
	context = (unsigned char *)(fragments + pieces + 1U);
	context[0] = (unsigned char)before;
	context[pieces + 1U + pieces] = (unsigned char)after;

	/* Orders them as a line of a block is ordered (without the room to do it, they keep their order). */
	memset(&line, 0, sizeof(line));
	line.fragments = fragments;
	line.fragment_count = pieces;
	memset(&bidi, 0, sizeof(bidi));
	bidi.before = context;
	bidi.after = context + pieces + 1U;
	bidi.base = base;
	inline_reorder(&line, pieces, &bidi, 0, pieces);

	/* The runs from the left: the white space set aside is at the left of a right-to-left line, at the right of another. */
	made_count = 0;
	if (rtl && solid < end)
		inline_bidi_push(made, &made_count, solid, end, 1);
	for (index = 0; index < pieces; index++) {
		from = (size_t)(fragments[index].text - units);
		inline_bidi_push(made, &made_count, from, from + fragments[index].length, fragments[index].level);
	}
	if (!rtl && solid < end)
		inline_bidi_push(made, &made_count, solid, end, 0);
	free(fragments);

	/* Succeeded: the runs are the caller's. */
	*runs = made;
	*count = made_count;
	return 0;
}

/* A direct absolute child can borrow a definite Grid track's inline room. */
static int
inline_vertical_absolute_grid(
	const struct layout_box *box)
{
	const struct layout_box *parent;
	int index;
	int horizontal_lr;
	int horizontal_rl;
	int horizontal_rtl;
	int horizontal_auto;
	int horizontal_auto_rl;
	int framed_child;
	int framed_parent;

	/* Auto or temporarily resolved pixel widths enter positioned fixed-track Grids. */
	parent = box->parent;
	horizontal_lr = 0;
	horizontal_rl = 0;
	horizontal_rtl = 0;
	horizontal_auto = 0;
	horizontal_auto_rl = 0;
	framed_child = 0;
	framed_parent = 0;
	if (parent == NULL || box->style->position != CSS_POSITION_ABSOLUTE ||
	    (box->style->width.unit != CSS_UNIT_AUTO &&
	    box->style->width.unit != CSS_UNIT_PX) ||
	    box->style->height.unit != CSS_UNIT_AUTO ||
	    box->style->box_sizing != CSS_BOX_SIZING_CONTENT ||
	    parent->style->position != CSS_POSITION_RELATIVE ||
	    parent->style->display != CSS_DISPLAY_INLINE_GRID ||
	    (parent->style->direction != CSS_DIRECTION_LTR &&
	    !(parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    parent->style->direction == CSS_DIRECTION_RTL)) ||
	    parent->style->column_count == 0 || parent->style->row_count == 0 ||
	    parent->style->column_gap.value != 0 || parent->style->row_gap.value != 0)
		return 0;
	if (parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		/* A definite horizontal Grid row can bound one vertical absolute run. */
		horizontal_lr = box->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
		    box->style->grid_column.start == 1 &&
		    box->style->grid_column.end == 2 &&
		    box->style->offset[CSS_LEFT].unit == CSS_UNIT_PX &&
		    box->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO;
		horizontal_rl = box->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
		    box->style->grid_column.start == 2 &&
		    box->style->grid_column.end == 3 &&
		    box->style->offset[CSS_RIGHT].unit == CSS_UNIT_PX &&
		    box->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO;
		horizontal_rtl = box->style->writing_mode ==
		    (parent->style->direction == CSS_DIRECTION_RTL ?
		    CSS_WRITING_VERTICAL_RL : CSS_WRITING_VERTICAL_LR) &&
		    box->style->direction == CSS_DIRECTION_RTL &&
		    box->style->grid_column.start == 2 &&
		    box->style->grid_column.end == 3 &&
		    box->style->grid_row.start == 2 && box->style->grid_row.end == 3 &&
		    box->style->offset[CSS_LEFT].unit == CSS_UNIT_PX &&
		    box->style->offset[CSS_TOP].unit == CSS_UNIT_PX &&
		    box->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO;
		horizontal_auto = box->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
		    box->style->grid_column.start == 1 &&
		    box->style->grid_column.end == 2 &&
		    box->style->grid_row.start == 1 &&
		    box->style->grid_row.end == 2 &&
		    box->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO;
		horizontal_auto_rl = box->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
		    box->style->grid_column.start == 2 &&
		    box->style->grid_column.end == 3 &&
		    box->style->grid_row.start == 1 &&
		    box->style->grid_row.end == 2 &&
		    box->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
		    box->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO;
		if ((!horizontal_lr && !horizontal_rl && !horizontal_rtl &&
		    !horizontal_auto && !horizontal_auto_rl) ||
		    parent->style->column_count != 2 || parent->style->row_count != 2 ||
		    (!horizontal_rtl && (box->style->direction != parent->style->direction ||
		    box->style->grid_row.start != 1 || box->style->grid_row.end != 2 ||
		    box->style->offset[CSS_TOP].unit != CSS_UNIT_AUTO)) ||
		    box->style->offset[CSS_BOTTOM].unit != CSS_UNIT_AUTO)
			return 0;

		/* A framed vertical child can still use the row's inline room. */
		for (index = 0; index < 4; index++) {
			if (parent->border[index] != 0 || parent->padding[index] != 0)
				framed_parent = 1;
			if (framed_parent && !horizontal_auto && !horizontal_auto_rl)
				return 0;
			if (box->border[index] != 0 || box->padding[index] != 0)
				framed_child = 1;
		}
		if ((horizontal_auto || horizontal_auto_rl) &&
		    (!framed_parent || !framed_child))
			return 0;
		if (framed_child) {
			if (!horizontal_lr && !horizontal_rl && !horizontal_rtl &&
			    !horizontal_auto && !horizontal_auto_rl)
				return 0;
		}
	} else if (parent->style->writing_mode != box->style->writing_mode &&
	    !((parent->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
	    box->style->writing_mode == CSS_WRITING_VERTICAL_RL) ||
	    (parent->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    box->style->writing_mode == CSS_WRITING_VERTICAL_LR))) {
		return 0;
	}
	if (parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
	    parent->style->writing_mode != box->style->writing_mode &&
	    (parent->style->column_count != 2 || parent->style->row_count != 2 ||
	    box->style->direction != CSS_DIRECTION_LTR))
		return 0;
	if (box->style->direction == CSS_DIRECTION_RTL &&
	    !(parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    (horizontal_rtl || (parent->style->direction == CSS_DIRECTION_RTL &&
	    (horizontal_lr || horizontal_rl || horizontal_auto ||
	    horizontal_auto_rl)))) &&
	    (parent->style->writing_mode != box->style->writing_mode ||
	    parent->style->column_count != 2 || parent->style->row_count != 2))
		return 0;

	/* No percentage or flexible track can provide a definite inline room. */
	for (index = 0; index < parent->style->column_count; index++) {
		if (parent->style->columns[index].kind != CSS_TRACK_LENGTH ||
		    parent->style->columns[index].size.unit != CSS_UNIT_PX)
			return 0;
	}
	for (index = 0; index < parent->style->row_count; index++) {
		if (parent->style->rows[index].kind != CSS_TRACK_LENGTH ||
		    parent->style->rows[index].size.unit != CSS_UNIT_PX)
			return 0;
	}

	/* The positioned child can use the bounded sideways text path. */
	return 1;
}

/* Checks whether a vertical line has only text and explicit breaks. */
static int
inline_vertical_simple(
	const struct layout_box *box,
	int depth,
	int mode,
	int direction)
{
	const struct layout_box *child;
	size_t index;

	/* Other formatting contexts and markers retain their established layout. */
	if (depth > LAYOUT_DEPTH_MAX ||
	    (box->out_of_flow && (depth != 0 || !inline_vertical_absolute_grid(box))) ||
	    box->floating != CSS_FLOAT_NONE || box->atomic || box->replaced ||
	    box->marker_length != 0)
		return 0;

	/* Upright orientation, combined text and non-Latin shaping need a different glyph path. */
	if (box->style->text_orientation == CSS_TEXT_ORIENTATION_UPRIGHT || box->style->text_combine == CSS_TEXT_COMBINE_ALL)
		return 0;
	if (box->kind == LAYOUT_TEXT) {
		for (index = 0; index < box->text_length; index++) {
			if (box->text[index] > 0x7fU)
				return 0;
		}
		return 1;
	}

	/* A line break has no descendants to inspect. */
	if (box->kind == LAYOUT_LINE_BREAK)
		return 1;

	/* Only the root block and inline wrappers can contain these runs. */
	if (depth != 0 && box->kind != LAYOUT_INLINE)
		return 0;

	/* Every descendant must share the root's bounded vertical mapping. */
	if (box->style->writing_mode != mode ||
	    box->style->direction != direction)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!inline_vertical_simple(child, depth + 1, mode, direction))
			return 0;
	}

	/* The subtree can use one logical inline axis. */
	return 1;
}

/* Finds definite physical inline room for the bounded vertical-lr line. */
static layout_unit
inline_vertical_room(
	const struct layout_box *box)
{
	const struct layout_box *parent;
	layout_unit room;
	layout_unit track;
	int column;

	/* A grid item's inline room is its row's height; an auto row leaves it unbounded. */
	if (box->grid_orthogonal && box->style->height.unit != CSS_UNIT_PX) {
		if (box->grid_room < 0)
			return LAYOUT_UNIT * 100000;
		room = box->grid_room - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM] -
		    box->border[CSS_TOP] - box->padding[CSS_TOP] -
		    box->padding[CSS_BOTTOM] - box->border[CSS_BOTTOM];
		return room < 0 ? 0 : room;
	}

	/* A physical pixel height gives a non-Grid block its inline room. */
	room = 0;
	if (box->style->height.unit == CSS_UNIT_PX) {
		room = layout_from_px(box->style->height.value);

		/* Border sizing leaves less content room than its declared height. */
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			room -= box->border[CSS_TOP] + box->padding[CSS_TOP] +
			    box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

		/* A negative physical length supplies no inline room. */
		if (room < 0)
			room = 0;
		return room;
	}

	/* A fixed Grid track bounds the child's logical inline axis. */
	parent = box->parent;
	if (parent != NULL && parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    inline_vertical_absolute_grid(box)) {
		/* The child's logical inline axis is the row's physical height. */
		room = layout_from_px(parent->style->rows[box->style->grid_row.start - 1].size.value);
	} else {
		if (parent == NULL || parent->style->display != CSS_DISPLAY_INLINE_GRID ||
		    (parent->style->writing_mode != CSS_WRITING_VERTICAL_LR &&
		    parent->style->writing_mode != CSS_WRITING_VERTICAL_RL) ||
		    parent->style->direction != CSS_DIRECTION_LTR ||
		    parent->style->column_count == 0 || parent->style->column_gap.value != 0)
			return 0;
		for (column = 0; column < parent->style->column_count; column++) {
			/* A non-fixed column cannot guarantee that every child fits. */
			if (parent->style->columns[column].kind != CSS_TRACK_LENGTH ||
			    parent->style->columns[column].size.unit != CSS_UNIT_PX)
				return 0;

			/* The shortest fixed column bounds every simple grid item. */
			track = layout_from_px(parent->style->columns[column].size.value);
			if (column == 0 || track < room)
				room = track;
		}
	}

	/* The item's physical frame and margins reduce that room. */
	room -= box->margin[CSS_TOP] + box->margin[CSS_BOTTOM] +
	    box->border[CSS_TOP] + box->padding[CSS_TOP] +
	    box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* A negative content room cannot hold even an empty run. */
	if (room < 0)
		room = 0;
	return room;
}

/*
 * Takes the words kept of a block's last layout in this tree into the cutter, or cuts its content.  The words are kept
 * when the block may be laid out again: it is measured now, or was cut in this tree before.  0 or ENOMEM, with nothing
 * for inline_cuts_close after a failure.
 */
static int
inline_cuts_open(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_cutter *cutter,
	struct inline_cuts_use *use)
{
	struct layout_cuts *record;
	const struct inline_piece *pieces;
	enum inline_cuts_mode mode;
	uint64_t select_serial;
	size_t index;
	int again;
	int plain;
	int fits;
	int error;

	/* Nothing is taken or kept until the block is known to allow it. */
	memset(use, 0, sizeof(*use));
	wb_vector_init(&use->undo.pieces, sizeof(struct inline_undone));

	/* The words may be kept in a block whose cut does not read the width. */
	mode = inline_cuts_mode_get();
	plain = 0;
	if (mode != INLINE_CUTS_OFF)
		plain = inline_cuts_plain(tree, box);

	/* The record that still holds: of this tree, cut under the fonts there are now. */
	select_serial = text_select_serial(tree->text);
	record = NULL;
	if (plain &&
	    box->cuts != NULL &&
	    box->cuts->tree_serial == tree->serial &&
	    box->cuts->select_serial == select_serial)
		record = box->cuts;

	/* The words kept are taken out of the record, which holds none until they are put back. */
	if (record != NULL && mode == INLINE_CUTS_ON) {
		memset(cutter, 0, sizeof(*cutter));
		cutter->tree = tree;
		cutter->block = box;
		cutter->width = box->width;
		cutter->bidi = record->bidi;
		cutter->clones = record->clones;
		cutter->isolates = record->isolates;
		cutter->pieces = record->pieces;
		cutter->lone = record->lone;
		wb_vector_init(&cutter->floats, sizeof(struct inline_lone));
		wb_vector_init(&record->pieces, sizeof(struct inline_piece));
		wb_vector_init(&record->lone, sizeof(struct inline_lone));
		box->cuts = NULL;

		/* Cutting also sets the inline boxes' sides against the block's width, which drawing and rectangles read. */
		inline_cuts_models(box, box->width);
		use->record = record;
		use->keep = 1;
		wb_stats_add(WB_STAT_LAYOUT_CUTS_USED_COUNT, 1);
		return 0;
	}

	/* Cuts the content. */
	error = inline_cut(tree, box, cutter);
	if (error != 0)
		return error;
	if (!plain)
		return 0;

	/* A check: the words kept are those cut again. */
	if (record != NULL) {
		inline_cuts_check(record, cutter, box);
		return 0;
	}

	/* A block cut once in this tree, and not measured, is likely not cut again. */
	again = box->cut_serial == tree->serial;
	box->cut_serial = tree->serial;
	if (!tree->memo_on)
		return 0;
	if (!again && tree->measuring == 0)
		return 0;

	/* The lines write the width of a tab in its piece, which would not be put back. */
	pieces = cutter->pieces.items;
	for (index = 0; index < cutter->pieces.count; index++) {
		if (pieces[index].tab)
			return 0;
	}

	/* The words are not kept past the limits. */
	fits = inline_cuts_fits(tree, box, cutter);
	if (!fits)
		return 0;
	use->keep = 1;
	use->select_serial = select_serial;

	/* Succeeded: the content is cut, to be kept. */
	return 0;
}

/*
 * Keeps the words for the block's next layout in this tree, with the pieces the lines wrote over put back, or releases
 * them: after a failure (error) none are kept.
 */
static void
inline_cuts_close(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_cutter *cutter,
	struct inline_cuts_use *use,
	int error)
{
	struct layout_cuts *record;
	int keep;

	/* The words are kept when nothing failed, in the layout and in noting what it wrote over. */
	keep = use->keep;
	if (error != 0)
		keep = 0;
	if (use->undo.failed)
		keep = 0;

	/* The record the words came from, or the one the box already holds, or a new one; without memory they are not kept. */
	record = use->record;
	if (record == NULL)
		record = box->cuts;
	if (keep && record == NULL) {
		record = calloc(1U, sizeof(*record));
		if (record != NULL) {
			record->box = box;
			record->next = tree->cuts;
			tree->cuts = record;
			wb_vector_init(&record->pieces, sizeof(struct inline_piece));
			wb_vector_init(&record->lone, sizeof(struct inline_lone));
		} else {
			keep = 0;
		}
	}

	/* The words go into the record as they were cut; what the record held before is gone. */
	if (keep) {
		inline_undo_restore(&use->undo, cutter->pieces.items);
		tree->cuts_bytes -= record->bytes;
		wb_vector_release(&record->pieces);
		wb_vector_release(&record->lone);
		record->bytes = inline_cuts_bytes(cutter);
		tree->cuts_bytes += record->bytes;
		record->pieces = cutter->pieces;
		record->lone = cutter->lone;
		record->tree_serial = tree->serial;
		if (use->record == NULL)
			record->select_serial = use->select_serial;
		record->clones = cutter->clones;
		record->isolates = cutter->isolates;
		record->bidi = cutter->bidi;
		box->cuts = record;
		wb_vector_init(&cutter->pieces, sizeof(struct inline_piece));
		wb_vector_init(&cutter->lone, sizeof(struct inline_lone));
	} else if (use->record != NULL) {
		/* Words taken and not put back leave their record holding none. */
		tree->cuts_bytes -= use->record->bytes;
		use->record->bytes = 0;
		use->record->tree_serial = 0;
	}

	/* What the cutter and the notes still hold. */
	wb_vector_release(&cutter->pieces);
	wb_vector_release(&cutter->lone);
	wb_vector_release(&cutter->floats);
	wb_vector_release(&use->undo.pieces);
}

/* Tells how the words kept are used, as the environment asks, read once for the process. */
static enum inline_cuts_mode
inline_cuts_mode_get(void)
{
	/* The first call reads the environment; the value is not written again. */
	wb_once_run(&inline_cuts_once, inline_cuts_mode_read, NULL);
	return inline_cuts_env;
}

/* Reads BROWSER_LAYOUT_CUTS: off cuts every time, verify cuts again and stops at a difference; anything else keeps the words. */
static void
inline_cuts_mode_read(
	void *argument)
{
	const char *value;
	int same;

	UNUSED_PARAMETER(argument);

	/* Words are kept unless the environment says otherwise. */
	inline_cuts_env = INLINE_CUTS_ON;
	value = getenv("BROWSER_LAYOUT_CUTS");
	if (value == NULL)
		return;
	same = strcmp(value, "off") == 0;
	if (same)
		inline_cuts_env = INLINE_CUTS_OFF;
	same = strcmp(value, "verify") == 0;
	if (same)
		inline_cuts_env = INLINE_CUTS_VERIFY;
}

/*
 * Tells whether a block's cut does not read its width, so that the words may be kept from one of its layouts to another:
 * the lines run across the page, the block holds no annotation and is none, and its content is text, breaks and inline
 * boxes whose sides are not a share of the width (inline_cuts_content_plain).  A kind it does not know is left out.
 */
static int
inline_cuts_plain(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int plain;

	/* Lines down the page, a kept physical style and annotations size or write the pieces against the width. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (box->physical_style != NULL)
		return 0;
	if (box->style->ruby != CSS_RUBY_NONE)
		return 0;
	if (box->ruby_text || box->ruby_spread)
		return 0;

	/* The content, whatever its depth. */
	plain = inline_cuts_content_plain(box);
	return plain;
}

/* Tells whether the content of a block or an inline box in the lines is of the kinds inline_cuts_plain admits. */
static int
inline_cuts_content_plain(
	const struct layout_box *box)
{
	const struct layout_box *child;
	const struct css_style *style;
	int relative;
	int plain;

	/* Every child must be of a kind whose words do not read the width. */
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A box out of the flow is no part of the lines. */
		if (child->out_of_flow)
			continue;

		/* A float, an atomic or a replaced box is sized against the width. */
		if (child->floating != CSS_FLOAT_NONE)
			return 0;
		if (child->atomic)
			return 0;
		if (child->replaced)
			return 0;

		/* Text and a line break read no width. */
		if (child->kind == LAYOUT_TEXT || child->kind == LAYOUT_LINE_BREAK)
			continue;
		if (child->kind != LAYOUT_INLINE)
			return 0;

		/* An inline box in the lines, not a ruby's, whose left and right edges are not a share of the width. */
		style = child->style;
		if (style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			return 0;
		if (style->ruby != CSS_RUBY_NONE)
			return 0;
		relative = css_length_relative(&style->margin[CSS_LEFT]);
		if (relative)
			return 0;
		relative = css_length_relative(&style->margin[CSS_RIGHT]);
		if (relative)
			return 0;
		relative = css_length_relative(&style->padding[CSS_LEFT]);
		if (relative)
			return 0;
		relative = css_length_relative(&style->padding[CSS_RIGHT]);
		if (relative)
			return 0;

		/* And so is what it holds. */
		plain = inline_cuts_content_plain(child);
		if (!plain)
			return 0;
	}

	/* Succeeded: none of the content reads the width. */
	return 1;
}

/*
 * Sets the margin, border and padding of every inline box of a block against its width, as cutting does (inline_add_edge),
 * for words kept from another layout.  It passes over what inline_collect does not cut into edges.
 */
static void
inline_cuts_models(
	struct layout_box *box,
	layout_unit width)
{
	struct layout_box *child;
	int wbr;

	/* The inline boxes in the flow, at every depth. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->kind != LAYOUT_INLINE)
			continue;

		/* A word break opportunity element has no edges. */
		wbr = inline_is_wbr(child);
		if (wbr)
			continue;
		layout_box_model(child, width);
		inline_cuts_models(child, width);
	}
}

/*
 * Stops the program where the words kept differ from those just cut again (BROWSER_LAYOUT_CUTS=verify), naming the
 * box and the first piece that differs (the piece count when the pieces are the same).
 */
static void
inline_cuts_check(
	const struct layout_cuts *record,
	const struct inline_cutter *cutter,
	const struct layout_box *box)
{
	const struct inline_piece *kept;
	const struct inline_piece *made;
	size_t count;
	size_t index;
	int difference;
	int lone_difference;

	/* The first piece that differs, byte for byte. */
	kept = record->pieces.items;
	made = cutter->pieces.items;
	count = record->pieces.count;
	if (cutter->pieces.count < count)
		count = cutter->pieces.count;
	for (index = 0; index < count; index++) {
		difference = memcmp(&kept[index], &made[index], sizeof(*kept));
		if (difference != 0)
			break;
	}

	/* The boxes noted beside them, and what the cut found. */
	lone_difference = 0;
	if (record->lone.count != cutter->lone.count)
		lone_difference = 1;
	if (!lone_difference && cutter->lone.count != 0)
		lone_difference = memcmp(record->lone.items, cutter->lone.items, cutter->lone.count * sizeof(struct inline_lone));
	if (index == count &&
	    record->pieces.count == cutter->pieces.count &&
	    lone_difference == 0 &&
	    record->clones == cutter->clones &&
	    record->isolates == cutter->isolates &&
	    record->bidi == cutter->bidi)
		return;
	fprintf(stderr, "layout-cuts: the words kept of a block differ from those cut again (box %p, piece %zu)\n", (const void *)box, index);
	abort();
}

/* The bytes the vectors of a cut hold, as they would be kept. */
static size_t
inline_cuts_bytes(
	const struct inline_cutter *cutter)
{
	/* What the vectors allocated, not only what they use. */
	return cutter->pieces.capacity * cutter->pieces.item_size + cutter->lone.capacity * cutter->lone.item_size;
}

/* Tells whether the words of a cut may be kept without passing the limits of a block and of a tree. */
static int
inline_cuts_fits(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct inline_cutter *cutter)
{
	size_t bytes;
	size_t held;

	/* One block's words. */
	bytes = inline_cuts_bytes(cutter);
	if (bytes > INLINE_CUTS_BLOCK_MAX)
		return 0;

	/* What the box's record holds now is given back as the words take its place. */
	held = tree->cuts_bytes;
	if (box->cuts != NULL)
		held -= box->cuts->bytes;
	if (held + bytes > INLINE_CUTS_TREE_MAX)
		return 0;

	/* Succeeded: there is room. */
	return 1;
}

/* Notes a piece as it was before the rest of a word it cut is written over it; the first note of a piece is the one that counts. */
static void
inline_undo_note(
	struct inline_undo *undo,
	size_t index,
	const struct inline_piece *was)
{
	const struct inline_undone *last;
	struct inline_undone undone;
	int error;

	/* A piece cut again and again, a word over several lines, is noted once. */
	if (undo->failed)
		return;
	if (undo->pieces.count != 0) {
		last = wb_vector_at(&undo->pieces, undo->pieces.count - 1U);
		if (last->at == index)
			return;
	}

	/* The piece as it was. */
	undone.at = index;
	undone.was = *was;
	error = wb_vector_push(&undo->pieces, &undone);
	if (error != 0)
		undo->failed = 1;
}

/* Puts the pieces the lines wrote over back as they were cut, the latest note first. */
static void
inline_undo_restore(
	const struct inline_undo *undo,
	struct inline_piece *pieces)
{
	const struct inline_undone *noted;
	size_t index;

	/* The latest note of a piece first, so that the earliest one is what stays. */
	noted = undo->pieces.items;
	for (index = undo->pieces.count; index > 0; index--)
		pieces[noted[index - 1U].at] = noted[index - 1U].was;
}

/*
 * Cuts a block's content into pieces, with the boxes and floats noted beside them.  The vectors of the cutter are the
 * caller's to release; after a failure they are released already.  Returns 0 or the failure.
 */
static int
inline_cut(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_cutter *cutter)
{
	struct layout_box *child;

	/* The cut is counted for the diagnostic counters. */
	wb_stats_add(WB_STAT_LAYOUT_CUTS_MADE_COUNT, 1);

	/* The cutter starts at the block's start, where a space is dropped and no edge is open. */
	memset(cutter, 0, sizeof(*cutter));
	cutter->tree = tree;
	cutter->block = box;
	cutter->width = box->width;
	cutter->after_space = 1;
	cutter->open_edge = SIZE_MAX;
	cutter->bidi = inline_reorders(box) || (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && inline_holds_right(box));
	cutter->justifies =
	    css_text_align_line(box->style, 0) == CSS_TEXT_ALIGN_JUSTIFY ||
	    css_text_align_line(box->style, 1) == CSS_TEXT_ALIGN_JUSTIFY;
	wb_vector_init(&cutter->pieces, sizeof(struct inline_piece));
	wb_vector_init(&cutter->lone, sizeof(struct inline_lone));
	wb_vector_init(&cutter->floats, sizeof(struct inline_lone));

	/* Cuts the content of each child in turn, and ends the word the last one left open. */
	for (child = box->first_child; child != NULL; child = child->next)
		inline_collect(cutter, child);
	inline_flush_word(cutter);
	if (cutter->error != 0) {
		wb_vector_release(&cutter->pieces);
		wb_vector_release(&cutter->lone);
		wb_vector_release(&cutter->floats);
		return cutter->error;
	}

	/* How far annotations reach over what is beside their bases. */
	inline_ruby_overhang(cutter->pieces.items, cutter->pieces.count);

	/* Succeeded: the pieces are cut. */
	return 0;
}

/* Cuts an inline-level box's content: text, a line break, or an inline box's children. */
static void
inline_collect(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	struct layout_box *child;
	size_t lone_mark;
	size_t mark;

	/* An end edge closes on a forced break's line only right after it; text after it adds pieces or nothing. */
	if (box->kind != LAYOUT_TEXT)
		cutter->after_break = 1;

	/* A box out of the flow, or a float, is no part of the lines; a float is placed by the line it comes on. */
	if (box->out_of_flow)
		return;
	if (box->floating != CSS_FLOAT_NONE) {
		struct inline_lone lone;
		int error;

		lone.box = box;
		lone.at = cutter->pieces.count + (cutter->word != NULL ? 1U : 0U);
		lone.brk = 0;
		lone.wbr = 0;
		error = wb_vector_push(&cutter->floats, &lone);
		if (error != 0)
			cutter->error = error;
		return;
	}

	/* Text is cut into words and spaces. */
	if (box->kind == LAYOUT_TEXT) {
		inline_cut_text(cutter, box);
		return;
	}

	/* A replaced box is a piece of its own. */
	if (box->kind == LAYOUT_REPLACED) {
		inline_add_replaced(cutter, box);
		return;
	}

	/* So is an inline block, laid out on its own first. */
	if (box->atomic) {
		inline_add_atomic(cutter, box);
		return;
	}

	/* An inline box that isolates its content makes the lines' bidirectional order look at what each piece is inside. */
	if (inline_isolates(box))
		cutter->isolates = 1;

	/* A line break ends the line. */
	if (box->kind == LAYOUT_LINE_BREAK) {
		/* But not in a ruby's base or annotation, which are of one line. */
		if (cutter->column != 0 || cutter->block->ruby_text) {
			inline_ruby_space(cutter, box);
			return;
		}
		inline_flush_word(cutter);
		cutter->box = box;
		inline_add_piece(cutter, NULL, 0, 0, 0, 1);
		inline_add_lone(cutter, box, 1, 0);
		cutter->after_space = 1;
		cutter->previous = 0;
		cutter->last_mark = TEXT_MARK_NONE;
		cutter->previous_box = NULL;
		cutter->space_box = NULL;
		cutter->soft_break = 0;
		cutter->previous_atomic = 0;
		cutter->open_edge = SIZE_MAX;
		return;
	}

	/* A word break opportunity lets the line break where it is, whatever the white-space. */
	if (inline_is_wbr(box)) {
		inline_flush_word(cutter);
		inline_add_lone(cutter, box, 0, 1);
		cutter->soft_break = 1;
		cutter->previous = 0;
		cutter->last_mark = TEXT_MARK_NONE;
		cutter->open_edge = SIZE_MAX;
		/* A break opportunity given by the element ends the cluster. */
		memset(&cutter->cluster, 0, sizeof(cutter->cluster));
		return;
	}

	/* An inline box's children, in order, between the spacers of its horizontal margin, border and padding. */
	mark = cutter->pieces.count + (cutter->word != NULL ? 1U : 0U);
	lone_mark = cutter->lone.count;
	if (box->kind == LAYOUT_INLINE) {
		if (box->style->box_decoration_break == CSS_BOX_DECORATION_CLONE)
			cutter->clones = 1;
		inline_add_edge(cutter, box, 1);
	}

	/* A ruby's children make columns of bases and annotations; any other box's are cut in turn. */
	if (box->kind == LAYOUT_INLINE && box->style->ruby == CSS_RUBY_CONTAINER) {
		inline_collect_ruby(cutter, box);
	} else {
		for (child = box->first_child; child != NULL; child = child->next)
			inline_collect(cutter, child);
	}
	if (box->kind == LAYOUT_INLINE) {
		inline_add_edge(cutter, box, 2);

		/* An inline box that added nothing still brings its strut to the line it is on. */
		if (cutter->pieces.count + (cutter->word != NULL ? 1U : 0U) == mark && cutter->lone.count == lone_mark)
			inline_add_lone(cutter, box, 0, 0);
	}
}

/*
 * Cuts a ruby's children: each annotation, with the content before it since the annotation before (its base), makes
 * a column that lines do not break inside; what is after the last annotation is cut as any inline content.
 */
static void
inline_collect_ruby(
	struct inline_cutter *cutter,
	struct layout_box *ruby)
{
	struct layout_box *child;
	struct layout_box *text;
	size_t at;

	/* The children, a base and its annotation at a time. */
	child = ruby->first_child;
	while (child != NULL && cutter->error == 0) {
		/* The next annotation, if any. */
		for (text = child; text != NULL && !text->ruby_text; text = text->next)
			continue;

		/* What has no annotation after it is content of the line as any. */
		if (text == NULL) {
			for (; child != NULL; child = child->next)
				inline_collect(cutter, child);
			return;
		}

		/* Its base (empty, when the annotation comes right after another), between the two rooms beside it. */
		at = inline_ruby_open(cutter, ruby);
		cutter->column++;
		for (; child != text; child = child->next)
			inline_collect(cutter, child);
		cutter->column--;
		if (cutter->error != 0)
			return;

		/* The annotation ends the column. */
		inline_ruby_close(cutter, ruby, text, at);
		child = text->next;
	}
}

/* A forced break in a ruby's base or annotation, which are of one line, is a space there. */
static void
inline_ruby_space(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	layout_unit advance;

	/* The word before ends; white space there takes the break in. */
	inline_flush_word(cutter);
	if (cutter->after_space)
		return;

	/* A space of the box's font. */
	layout_font_of(cutter->tree, box->style, &cutter->font);
	cutter->box = box;
	advance = inline_advance(cutter, 0x20U);
	inline_add_piece(cutter, inline_space, 1, advance, 1, 0);

	/* What follows comes after a space. */
	cutter->space_box = box;
	cutter->open_edge = SIZE_MAX;
	cutter->after_space = 1;
	cutter->previous = 0x20U;
	cutter->last_mark = TEXT_MARK_NONE;
	memset(&cutter->cluster, 0, sizeof(cutter->cluster));
}

/* Starts a ruby annotation's base: the piece of the room before it, whose width the base's end gives.  Returns where it is. */
static size_t
inline_ruby_open(
	struct inline_cutter *cutter,
	struct layout_box *ruby)
{
	struct inline_piece *piece;

	/* The word before is not of the base. */
	inline_flush_word(cutter);

	/* The room before the base, as wide as nothing until the base's end. */
	cutter->box = ruby;
	inline_add_piece(cutter, NULL, 0, 0, 0, 0);
	if (cutter->error != 0)
		return 0;
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->edge = LAYOUT_EDGE_RUBY_GAP;
	piece->ruby = 1;
	layout_font_of(cutter->tree, ruby->style, &piece->font);

	/* It goes with the base: a break before the base is before it (or before the ruby's start edge). */
	if (cutter->open_edge == SIZE_MAX)
		cutter->open_edge = cutter->pieces.count - 1U;

	/* Where the room is among the pieces. */
	return cutter->pieces.count - 1U;
}

/*
 * Ends a ruby annotation's base, of the pieces after at: the shorter of the base and the annotation gets the room the
 * other leaves it by ruby-align, before it, between its characters and after it.
 */
static void
inline_ruby_close(
	struct inline_cutter *cutter,
	struct layout_box *ruby,
	struct layout_box *text,
	size_t at)
{
	struct inline_piece *slot;
	layout_unit width;
	int too_long;
	int error;

	/* The annotation's own width. */
	inline_flush_word(cutter);
	error = layout_ruby_measure(cutter->tree, text, cutter->width, &width);
	if (error != 0) {
		cutter->error = error;
		return;
	}

	/* The piece of the room after the base. */
	inline_ruby_slot(cutter, text, at);
	if (cutter->error != 0)
		return;

	/* A column too long for the lines is not kept as one. */
	too_long = inline_ruby_too_long(cutter, ruby, text, at, width);
	if (too_long) {
		inline_ruby_unannotated(cutter, text, at);
		return;
	}

	/* The base and the annotation share the room. */
	inline_ruby_spread(cutter, ruby, at, width);
	slot = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	layout_font_of(cutter->tree, text->style, &slot->font);

	/* White space after the annotation collapses with a space the annotation ends with, not with the base's. */
	cutter->after_space = layout_ruby_ends_space(text);
}

/*
 * Adds the piece after a base, of the annotation's box.  An annotation without a base (nothing was added since the
 * piece at) may break from what is before it as an inline block does.
 */
static void
inline_ruby_slot(
	struct inline_cutter *cutter,
	struct layout_box *text,
	size_t at)
{
	size_t open;
	int wrap;

	/* Whether nothing has taken the base's break opportunity yet. */
	open = cutter->open_edge;

	/* The room after the base, as wide as nothing until the base is measured. */
	cutter->box = text;
	inline_add_piece(cutter, NULL, 0, 0, 0, 0);
	if (cutter->error != 0)
		return;

	/* An empty base: the line may break before the annotation as before an inline block. */
	if (open != SIZE_MAX && cutter->pieces.count - 2U == at) {
		wrap = inline_wrap_before(cutter, text, 0, 1, 0);
		inline_mark_wrap(cutter, wrap);
		cutter->previous_atomic = 1;
		cutter->previous = 0;
		cutter->last_mark = TEXT_MARK_NONE;
		cutter->after_space = 0;
		memset(&cutter->cluster, 0, sizeof(cutter->cluster));
	}
}

/*
 * Tells whether a column is too long for the lines to keep whole: a base or an annotation wider than the block in a
 * ruby whose lines wrap, outside of any other column, with a base or an annotation long enough that lines would
 * break inside it.
 */
static int
inline_ruby_too_long(
	const struct inline_cutter *cutter,
	const struct layout_box *ruby,
	const struct layout_box *text,
	size_t at,
	layout_unit width)
{
	const struct inline_piece *pieces;
	layout_unit base;
	size_t units;
	size_t length;
	size_t count;
	size_t index;
	int wraps;

	/* The base's width and length, without the piece after it. */
	pieces = cutter->pieces.items;
	count = cutter->pieces.count - 1U;
	base = 0;
	units = 0;
	for (index = at + 1U; index < count; index++) {
		base += pieces[index].width;
		units += pieces[index].length;
	}

	/* What fits is not too long. */
	if (base <= cutter->width && width <= cutter->width)
		return 0;

	/* A column inside another, or one whose lines do not wrap, is kept. */
	wraps = inline_wraps(ruby);
	if (!wraps || cutter->column != 0)
		return 0;

	/* Only a long base or annotation would be broken inside. */
	length = layout_ruby_length(text);
	if (units >= INLINE_RUBY_BASE_LONG)
		return 1;
	if (length >= INLINE_RUBY_TEXT_LONG)
		return 1;

	/* It is short: it is kept whole and overflows. */
	return 0;
}

/*
 * Leaves a column too long for the lines unannotated: its base is cut into lines as any text, and its annotation
 * follows it as small text.  The room piece before the base stays, as an edge of no width that no column counts.
 */
static void
inline_ruby_unannotated(
	struct inline_cutter *cutter,
	struct layout_box *text,
	size_t at)
{
	struct inline_piece *piece;

	/* The room before the base is no column's. */
	piece = wb_vector_at(&cutter->pieces, at);
	piece->ruby = 0;

	/* The piece after the base is taken back, and the annotation is an inline block there. */
	cutter->pieces.count--;
	inline_add_atomic(cutter, text);
}

/*
 * Gives a column its widths: the pieces of its base are one unit for the lines, the one narrower of the base and the
 * annotation (width wide) takes the room the other leaves, and the pieces around the base take their share of it.
 */
static void
inline_ruby_spread(
	struct inline_cutter *cutter,
	struct layout_box *ruby,
	size_t at,
	layout_unit width)
{
	struct inline_piece *pieces;
	struct inline_piece *slot;
	layout_unit base;
	layout_unit room;
	layout_unit share;
	size_t count;
	size_t gaps;
	size_t index;
	int wraps;
	int gap;

	/* A line breaks before a base that starts with a space, at the room before it. */
	pieces = cutter->pieces.items;
	count = cutter->pieces.count - 1U;
	wraps = inline_wraps(ruby);
	if (at + 1U < count && pieces[at + 1U].space && at > 0 && wraps)
		pieces[at].wrap_before = 1;

	/* Lines break nowhere in the base, and a space in it is as wide as any character. */
	base = 0;
	gaps = 0;
	for (index = at + 1U; index < count; index++) {
		pieces[index].ruby = 1;
		pieces[index].wrap_before = 0;
		pieces[index].space = 0;
		pieces[index].hangs = 0;
		base += pieces[index].width;
		gap = inline_justify_gap(pieces, index, count);
		gaps += (size_t)gap;
	}

	/* The room goes into the base when the annotation is wider. */
	room = width - base;
	share = 0;
	if (room > 0) {
		share = layout_ruby_share(ruby->style->ruby_align, gaps, room, 0);
		for (index = at + 1U; index < count && share != 0; index++) {
			gap = inline_justify_gap(pieces, index, count);
			if (!gap)
				continue;
			pieces[index].width += share;
			room -= share;
		}
	}

	/* The piece after the base, which the lines do not break from it. */
	slot = &pieces[count];
	slot->edge = LAYOUT_EDGE_RUBY;
	slot->ruby = 1;
	slot->wrap_before = 0;

	/* An annotation wider than a base that is not empty may reach over what is beside it. */
	slot->ruby_wider = 0;
	if (width > base && at + 1U < count)
		slot->ruby_wider = 1;

	/* What is left goes before and after, all after it when the base starts the column. */
	if (room > 0) {
		if (ruby->style->ruby_align != CSS_RUBY_ALIGN_START)
			pieces[at].ruby_width = room / 2;
		slot->ruby_width = room - pieces[at].ruby_width;
	}
	pieces[at].width = pieces[at].ruby_width;
	slot->width = slot->ruby_width;
}

/*
 * Finds how far each annotation wider than its base reaches over the text beside it: at most half its font size, and
 * the room it leaves beside the base.  A line that starts or ends beside it takes no part of that.
 */
static void
inline_ruby_overhang(
	struct inline_piece *pieces,
	size_t count)
{
	const struct layout_box *ruby;
	const struct layout_box *text;
	size_t index;
	size_t gap;
	int depth;

	/* The columns, from the outermost room before a base to its annotation's piece. */
	gap = 0;
	depth = 0;
	for (index = 0; index < count; index++) {
		/* A room before a base opens a column (one left unannotated opens none). */
		if (pieces[index].edge == LAYOUT_EDGE_RUBY_GAP && pieces[index].ruby) {
			if (depth == 0)
				gap = index;
			depth++;
			continue;
		}

		/* The piece after the base of an outermost annotation that is wider than its base. */
		if (pieces[index].edge != LAYOUT_EDGE_RUBY)
			continue;
		depth--;
		if (depth != 0 || !pieces[index].ruby_wider)
			continue;

		/* One that spreads its base to its ends reaches over nothing. */
		ruby = pieces[gap].box;
		text = pieces[index].box;
		if (ruby->style->ruby_align == CSS_RUBY_ALIGN_SPACE_BETWEEN)
			continue;

		/* Over what is before the base and after it. */
		if (gap > 0)
			pieces[gap].ruby_over = inline_ruby_reach(&pieces[gap - 1U], ruby, text, pieces[gap].ruby_width);
		if (index + 1U < count)
			pieces[index].ruby_over = inline_ruby_reach(&pieces[index + 1U], ruby, text, pieces[index].ruby_width);
	}
}

/* How far an annotation reaches over the piece beside its base: over text outside of rubies no larger than the base's, by ruby-overhang. */
static layout_unit
inline_ruby_reach(
	const struct inline_piece *beside,
	const struct layout_box *ruby,
	const struct layout_box *text,
	layout_unit room)
{
	layout_unit half;

	/* Only text outside of rubies, no larger than the base's. */
	if (beside->edge != 0 || beside->text == NULL || beside->ruby)
		return 0;
	if (beside->box->style->font_size > ruby->style->font_size)
		return 0;

	/* ruby-overhang may forbid it, or allow it over white space only. */
	if (text->style->ruby_overhang == CSS_RUBY_OVERHANG_NONE)
		return 0;
	if (text->style->ruby_overhang == CSS_RUBY_OVERHANG_SPACES && !beside->space)
		return 0;

	/* No more than half the annotation's font size, nor the room it leaves. */
	half = layout_from_px(text->style->font_size / 2.0f);
	if (half < room)
		return half;

	/* All of the room. */
	return room;
}

/*
 * Gives the pieces beside a ruby annotation's base their widths as they come to a line: the annotation reaches over
 * the content before its base, but not at the start of a line, and over what comes after it when that is on the
 * line too.  *x is where the line is at, piece index being the next one.
 */
static void
inline_ruby_widths(
	struct inline_piece *pieces,
	size_t start,
	size_t index,
	size_t count,
	int line_content,
	layout_unit line_width,
	layout_unit *x)
{
	struct inline_piece *before;
	layout_unit run;
	int stays;

	/* The room before a base, less what the annotation reaches over after content. */
	if (pieces[index].edge == LAYOUT_EDGE_RUBY_GAP) {
		pieces[index].width = pieces[index].ruby_width;
		if (line_content)
			pieces[index].width -= pieces[index].ruby_over;
	}

	/* The room after a base is whole until the piece after it is found on the line. */
	if (pieces[index].edge == LAYOUT_EDGE_RUBY)
		pieces[index].width = pieces[index].ruby_width;

	/* Only the piece after such a room, which reaches over something and is not taken yet. */
	if (index <= start || pieces[index - 1U].edge != LAYOUT_EDGE_RUBY)
		return;
	before = &pieces[index - 1U];
	if (before->ruby_over <= 0 || pieces[index].forced_break || before->width != before->ruby_width)
		return;

	/* A space, or a piece the line cannot break before, stays on the line; another when its run fits with the reach. */
	stays = 0;
	if (pieces[index].space || !pieces[index].wrap_before)
		stays = 1;
	if (!stays) {
		run = inline_run_width(pieces, index, count, line_width);
		if (*x - before->ruby_over + run <= line_width)
			stays = 1;
	}

	/* The annotation reaches over it, and the line is that much shorter. */
	if (stays) {
		before->width -= before->ruby_over;
		*x -= before->ruby_over;
	}
}

/*
 * Notes a box whose strut the line it is on holds without a piece of it:
 * an empty inline box, before the next piece (the word being gathered is
 * one), or a forced break (brk), at its own piece, the last one.
 */
static void
inline_add_lone(
	struct inline_cutter *cutter,
	struct layout_box *box,
	int brk,
	int wbr)
{
	struct inline_lone lone;
	int error;

	lone.box = box;
	lone.brk = brk;
	lone.wbr = wbr;
	lone.at = cutter->pieces.count + (cutter->word != NULL ? 1U : 0U);
	if (brk)
		lone.at = cutter->pieces.count - 1U;
	error = wb_vector_push(&cutter->lone, &lone);
	if (error != 0)
		cutter->error = error;
}

/*
 * Adds the spacer of an inline box's start (1) or end (2) margin, border and padding: a piece of no text.  The start is
 * the left, or the right in a right-to-left box.
 */
static void
inline_add_edge(
	struct inline_cutter *cutter,
	struct layout_box *box,
	int edge)
{
	struct inline_piece *pieces;
	struct inline_piece piece;
	struct inline_lone *lone;
	layout_unit width;
	size_t index;
	size_t at;
	int error;

	/* The sides are resolved against the block's width. */
	layout_box_model(box, cutter->width);
	if ((box->split_part & edge) != 0)
		return;
	width = inline_edge_width(box, edge);
	if (width == 0)
		return;

	/* The word before belongs to the box before. */
	inline_flush_word(cutter);
	memset(&piece, 0, sizeof(piece));
	piece.box = box;
	piece.width = width;
	piece.edge = edge;
	piece.unit = SIZE_MAX;
	layout_font_of(cutter->tree, box->style, &piece.font);
	at = cutter->pieces.count;
	if (edge == 2)
		at = inline_edge_place(cutter, box);
	error = wb_vector_push(&cutter->pieces, &piece);
	if (error != 0) {
		cutter->error = error;
		return;
	}
	if (at + 1U < cutter->pieces.count) {
		pieces = cutter->pieces.items;
		memmove(&pieces[at + 1U], &pieces[at], (cutter->pieces.count - 1U - at) * sizeof(*pieces));
		pieces[at] = piece;

		/* The boxes noted from there on move along with the pieces. */
		lone = cutter->lone.items;
		for (index = cutter->lone.count; index > 0 && lone[index - 1U].at >= at; index--)
			lone[index - 1U].at++;
	}

	/* A start edge goes with the content after it; an end edge ends that. */
	if (edge == 1 && cutter->open_edge == SIZE_MAX)
		cutter->open_edge = cutter->pieces.count - 1U;
	if (edge == 2)
		cutter->open_edge = SIZE_MAX;
}

/*
 * Where an inline box's end edge goes among the pieces so far: after them, or, when they end with a forced break
 * inside the box and nothing but text has come after it, before that break and the collapsed spaces before it that
 * the line drops, so that the box ends on the line the break ends rather than at the start of the next.
 */
static size_t
inline_edge_place(
	const struct inline_cutter *cutter,
	const struct layout_box *box)
{
	const struct inline_piece *pieces;
	size_t at;

	at = cutter->pieces.count;
	pieces = cutter->pieces.items;
	if (at == 0 || !pieces[at - 1U].forced_break || cutter->after_break || !inline_within(pieces[at - 1U].box, box))
		return at;
	at--;
	while (at > 0 && pieces[at - 1U].space && inline_within(pieces[at - 1U].box, box))
		at--;
	return at;
}

/* Whether a box is inside another (or is it). */
static int
inline_within(
	const struct layout_box *node,
	const struct layout_box *box)
{
	for (; node != NULL; node = node->parent) {
		if (node == box)
			return 1;
	}
	return 0;
}

/* Clamps a 64-bit inline coordinate or width to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
inline_pen_clamp(
	int64_t value)
{
	/* Caps values past the furthest pen position in either direction. */
	if (value > LAYOUT_PEN_MAX)
		return LAYOUT_PEN_MAX;
	if (value < -LAYOUT_PEN_MAX)
		return -LAYOUT_PEN_MAX;
	return (layout_unit)value;
}

/* Adds two inline coordinates or widths, clamping to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
inline_pen_add(
	layout_unit a,
	layout_unit b)
{
	return inline_pen_clamp((int64_t)a + (int64_t)b);
}

/* Subtracts two inline coordinates or widths, clamping to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
inline_pen_sub(
	layout_unit a,
	layout_unit b)
{
	return inline_pen_clamp((int64_t)a - (int64_t)b);
}

/* Cuts a text box's text into words, collapsed spaces and forced breaks. */
static void
inline_cut_text(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	struct text_font font;
	uint32_t code_point;
	uint32_t marked;
	size_t offset;
	size_t used;
	size_t source;
	int font_changed;
	int preserve;
	int wrap_lines;
	int space;
	int opportunity;
	int joins;
	int continues;
	struct text_cluster before;
	layout_unit letter;
	layout_unit word;
	layout_unit space_width;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	const struct css_style *physical;
	size_t ligature_end;
	int more;
	int inside;
	int tab;
	int apart;
	int ideographic;
	int class;
	int break_flags;
	int combined;

	/* Text combined upright is one piece of the line, unless it is only white space. */
	combined = layout_combines(box);
	if (combined) {
		combined = inline_add_combined(cutter, box);
		if (combined)
			return;
	}

	/* The font, the letter-spacing and the white-space behaviour of the text. */
	layout_font_of(cutter->tree, box->style, &font);
	physical = cutter->block->physical_style;
	if (physical != NULL && physical->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		/* A vertical line takes the alternates its style asks for, along the line for the characters that stand. */
		layout_font_features(box->style, &font);
		if (physical->writing_sideways == 0 && box->style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS) {
			font.line = TEXT_LINE_MIXED;
			if (box->style->text_orientation == CSS_TEXT_ORIENTATION_UPRIGHT)
				font.line = TEXT_LINE_UPRIGHT;

			/* Its turned characters alone are kerned. */
			if (font.no_kern == TEXT_KERN_ALL)
				font.no_kern = TEXT_KERN_TURNED;
		}
	}
	letter = layout_letter_spacing(box->style);
	word = layout_word_spacing(box->style);
	preserve = css_white_space_preserves(box->style->white_space);
	wrap_lines = css_white_space_wraps(box->style->white_space);
	break_flags = layout_break_flags(box->style, box->style->language);

	/* A new box or font ends the word before it (pieces have one font). */
	font_changed = memcmp(&font, &cutter->font, sizeof(font));
	if (cutter->word != NULL) {
		if (cutter->box != box) {
			/* The word so far belongs to the box before. */
			inline_flush_word(cutter);
		} else if (font_changed != 0) {
			/* The word so far is in another font. */
			inline_flush_word(cutter);
		}
	}

	/* The characters that follow belong to this box and font. */
	cutter->box = box;
	cutter->font = font;

	/* A mark the box before ended with may adjoin the first character here. */
	cutter->word_before = inline_mark_join(cutter, box);
	if (cutter->error != 0)
		return;

	/* Walks the code points (none is inside a ligature yet), and the glyphs of the text beside them. */
	offset = 0;
	ligature_end = 0;
	text_shape_begin(&shape, cutter->tree->text, &cutter->font, box->text, box->text_length, 0, box->text_length, layout_shape_joins(letter, layout_stands_upright(box)));
	shape.beside.before = cutter->word_before;
	while (offset < box->text_length && cutter->error == 0) {
		used = wb_utf16_decode(box->text + offset, box->text_length - offset, &code_point);
		space = text_is_space(code_point);

		/* A line feed is a forced break where line breaks are kept. */
		if (code_point == 0x0aU && css_white_space_breaks(box->style->white_space)) {
			inline_flush_word(cutter);

			/* A ruby's base or annotation is of one line: the line feed is a space there. */
			if (cutter->column != 0 || cutter->block->ruby_text) {
				inline_ruby_space(cutter, box);
				offset += used;
				continue;
			}
			inline_add_piece(cutter, NULL, 0, 0, 0, 1);
			inline_add_lone(cutter, box, 1, 0);
			inline_piece_units(cutter, box, offset, used);
			cutter->after_space = 1;
			cutter->previous = 0;
			cutter->last_mark = TEXT_MARK_NONE;
			memset(&cutter->cluster, 0, sizeof(cutter->cluster));
			cutter->previous_box = NULL;
			cutter->space_box = NULL;
			cutter->soft_break = 0;
			cutter->previous_atomic = 0;
			cutter->open_edge = SIZE_MAX;
			offset += used;
			continue;
		}

		/* Collapsible whitespace becomes one space, and none after another. */
		if (space && !preserve) {
			inline_flush_word(cutter);
			if (!cutter->after_space) {
				space_width = layout_pen_advance(0, inline_space_advance(cutter, box, offset + used));
				space_width = layout_pen_advance(space_width, letter);
				space_width = layout_pen_advance(space_width, word);
				inline_add_piece(cutter, inline_space, 1, space_width, 1, 0);
				inline_piece_units(cutter, box, offset, used);
				cutter->space_box = box;
				cutter->open_edge = SIZE_MAX;
			} else {
				source = layout_text_source(box, offset, 0);
				inline_piece_extend(cutter, box, source, layout_text_source(box, offset + used, 1) - source);
			}
			cutter->after_space = 1;
			cutter->previous = 0x20U;
			cutter->last_mark = TEXT_MARK_NONE;
			memset(&cutter->cluster, 0, sizeof(cutter->cluster));
			offset += used;
			continue;
		}

		/* A break opportunity before this character ends the word (only where lines wrap), but never inside a grapheme cluster. */
		before = cutter->cluster;
		joins = text_cluster_add(&cutter->cluster, code_point);
		continues = joins && !text_is_space(cutter->previous);
		marked = text_break_next(code_point, box->text + offset + used, box->text_length - offset - used);
		if (box->style->word_break == CSS_WORD_BREAK_KEEP_ALL)
			opportunity = text_break_keep_all(cutter->previous, marked, break_flags);
		else
			opportunity = text_break_between(cutter->previous, marked, break_flags);
		inside = offset < ligature_end;
		if (continues || inside)
			opportunity = 0;
		if (cutter->word != NULL && opportunity && wrap_lines)
			inline_flush_word(cutter);

		/* Ideographic spaces hang where the lines wrap, unless each of them is kept on a line (break-spaces). */
		ideographic = code_point == 0x3000U && wrap_lines && box->style->white_space != CSS_WHITE_SPACE_BREAK_SPACES;

		/* In a justified block, and a ruby's base or annotation, each character that may be set apart from the one before it is a word of its own. */
		if (cutter->word != NULL && !continues && !inside && (cutter->justifies || cutter->column != 0 || cutter->block->ruby_text)) {
			apart = text_justifies_beside(cutter->previous);
			if (!apart)
				apart = text_justifies_beside(code_point);
			if (apart && !(ideographic && cutter->word_ideographic)) {
				/* No line breaks here, so an ideographic space before it does not hang. */
				cutter->word_ideographic = 0;
				inline_flush_word(cutter);
			}
		}

		/* A preserved tab is a piece of its own, and so is the white space after a word of a pre-wrap line, which hangs. */
		tab = code_point == 0x09U;
		if (cutter->word != NULL && (tab || (space && !cutter->word_blank && box->style->white_space == CSS_WHITE_SPACE_PRE_WRAP)))
			inline_flush_word(cutter);

		/* So are ideographic spaces that hang. */
		if (cutter->word != NULL && ideographic && !cutter->word_ideographic)
			inline_flush_word(cutter);

		/* Where lines are reordered, a change of class inside the word ends it, and a paired bracket is a word of its own. */
		if (cutter->bidi) {
			class = inline_class_step(box->text, box->text_length, offset, used, code_point,
			    cutter->word != NULL ? cutter->word_class : INLINE_BIDI_NEUTRAL, &cutter->after_arabic);
			if (cutter->word != NULL && !continues && !inside && (class != cutter->word_class || class == INLINE_CUT_BRACKET))
				inline_flush_word(cutter);
			if (!continues)
				cutter->word_class = class;
		}

		/* The character joins the word; a preserved tab is as wide as several spaces until the line places it. */
		if (cutter->word == NULL) {
			cutter->word_wrap = inline_wrap_before(cutter, box, marked, 0, continues);
			if (continues)
				cutter->word_cluster = before;
			else
				memset(&cutter->word_cluster, 0, sizeof(cutter->word_cluster));
			cutter->word = box->text + offset;
			cutter->word_length = 0;
			cutter->word_width = 0;
			cutter->word_fallback = 0;
			cutter->word_script_faces = 0;
			memset(cutter->word_web_faces, 0, sizeof(cutter->word_web_faces));
			cutter->word_blank = 1;
			cutter->word_ideographic = ideographic;
		}

		/* The character's advance widens the word. */
		cutter->word_length += used;
		if (!space)
			cutter->word_blank = 0;
		if (!ideographic)
			cutter->word_ideographic = 0;
		if (tab) {
			cutter->word_width = layout_pen_advance(cutter->word_width, inline_tab_interval(box->style, inline_advance(cutter, 0x20U)));
		} else if (inside) {
			/* A character the ligature before it covers adds nothing. */
		} else {
			/* This character's glyph, past those of the characters skipped above (a ligature's is for those after it too). */
			more = text_shape_next(&shape, &shaped);
			while (more > 0 && shaped.offset < offset)
				more = text_shape_next(&shape, &shaped);
			cutter->word_width = layout_pen_advance(cutter->word_width, inline_shaped_advance(cutter, &shape, &shaped));
			ligature_end = offset + shaped.units;

			/* The glyphs drawn for the same characters (a sign after its consonant) widen the word too. */
			while (more > 0 && shaped.tail) {
				more = text_shape_next(&shape, &shaped);
				if (more > 0)
					cutter->word_width = layout_pen_advance(cutter->word_width, inline_shaped_advance(cutter, &shape, &shaped));
			}
		}

		/* The letter-spacing follows each cluster (a ligature is one), counted from the word's start. */
		if (!inside && (!joins || cutter->word_length == used))
			cutter->word_width = layout_pen_advance(cutter->word_width, layout_letter_after(letter, code_point));

		/* The word-spacing follows a word separator (a preserved space or a no-break space). */
		if (!inside && layout_word_separator(code_point))
			cutter->word_width = layout_pen_advance(cutter->word_width, word);

		/* The next character follows a character that is not collapsed whitespace. */
		cutter->after_space = 0;
		cutter->previous = text_break_previous(cutter->previous, code_point);
		offset += used;

		/* A tab ends its piece. */
		if (tab) {
			cutter->word_tab = 1;
			inline_flush_word(cutter);
		}
	}

	/* A mark at the end of the text may adjoin the box after. */
	if (cutter->error == 0)
		inline_mark_leave(cutter, box);
}

/*
 * Adds the text of a box combined upright (text-combine-upright: all): its characters but the white space at its ends
 * make one piece as long as one em along the line, set side by side across it.  Returns 0 when there is nothing but
 * white space, leaving the box to be cut as any other; 1 when the box is done (or an error is recorded).
 * https://drafts.csswg.org/css-writing-modes-4/#text-combine-upright
 */
static int
inline_add_combined(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	struct inline_piece *piece;
	struct text_font font;
	size_t first;
	size_t last;
	int wrap;
	int space;

	/* The text between the white space at its ends. */
	first = 0;
	last = box->text_length;
	while (first < last) {
		space = text_is_space(box->text[first]);
		if (!space)
			break;
		first++;
	}
	while (last > first) {
		space = text_is_space(box->text[last - 1U]);
		if (!space)
			break;
		last--;
	}
	if (first == last)
		return 0;

	/* The word before it ends; its characters take the forms of a horizontal line. */
	inline_flush_word(cutter);
	layout_font_of(cutter->tree, box->style, &font);
	layout_font_features(box->style, &font);
	cutter->box = box;
	cutter->font = font;

	/* One piece of one em, which the lines may break around as around a replaced box. */
	wrap = inline_wrap_before(cutter, box, 0, 1, 0);
	inline_add_piece(cutter, box->text + first, last - first, layout_from_px(box->style->font_size), 0, 0);
	if (cutter->error != 0)
		return 1;
	inline_piece_units(cutter, box, first, last - first);
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->unit = first;
	inline_mark_wrap(cutter, wrap);
	cutter->previous_atomic = 1;

	/* What follows is not after a space, and starts a new word. */
	cutter->after_space = 0;
	cutter->previous = 0;
	cutter->last_mark = TEXT_MARK_NONE;
	memset(&cutter->cluster, 0, sizeof(cutter->cluster));

	/* Succeeded: the box's text is in the line. */
	return 1;
}

/*
 * Looks at the first character of a text box after one that ended in a mark: a closing mark before it closes up when it
 * is a closing or middle mark or a closing quotation mark, and an opening mark here closes up after it.  Both must be
 * drawn by one face.  Returns the kind of mark before the box's first character (enum text_mark), TEXT_MARK_NONE when
 * nothing adjoins it.
 */
static uint8_t
inline_mark_join(
	struct inline_cutter *cutter,
	const struct layout_box *box)
{
	struct inline_piece *piece;
	uint32_t first;
	enum text_mark kind;
	enum text_mark last;
	layout_unit before;
	layout_unit after;
	int face;
	int error;

	/* Only after a mark, and only for a box with text (an empty one leaves the mark where it is). */
	last = cutter->last_mark;
	if (last == TEXT_MARK_NONE || box->text_length == 0)
		return TEXT_MARK_NONE;
	cutter->last_mark = TEXT_MARK_NONE;
	(void)wb_utf16_decode(box->text, box->text_length, &first);
	kind = text_mark_of(cutter->tree->text, &cutter->font, first, &face);
	if (kind == TEXT_MARK_NONE || face != cutter->last_face || cutter->last_piece >= cutter->pieces.count)
		return TEXT_MARK_NONE;

	/* A closing mark before it closes up, and its piece is as much narrower. */
	if (last == TEXT_MARK_CLOSE && (kind == TEXT_MARK_CLOSE || kind == TEXT_MARK_MIDDLE || kind == TEXT_MARK_QUOTE_CLOSE)) {
		piece = wb_vector_at(&cutter->pieces, cutter->last_piece);
		error = inline_mark_advance(cutter->tree, piece, 1, &before);
		if (error == 0) {
			piece->beside.after = (uint8_t)kind;
			error = inline_mark_advance(cutter->tree, piece, 1, &after);
		}
		if (error != 0) {
			cutter->error = error;
			return TEXT_MARK_NONE;
		}
		piece->width = inline_pen_add(piece->width, inline_pen_sub(after, before));
	}

	/* Succeeded: what the first character follows. */
	return (uint8_t)last;
}

/* Keeps the kind of mark a text box ends with, its face and the piece that holds it, for the box after. */
static void
inline_mark_leave(
	struct inline_cutter *cutter,
	const struct layout_box *box)
{
	uint32_t last;
	enum text_mark kind;
	size_t at;
	int face;

	/* Only a word the text ends in can end in a mark. */
	if (cutter->word == NULL || box->text_length == 0)
		return;
	at = box->text_length - 1U;
	if (box->text[at] >= 0xdc00U && box->text[at] <= 0xdfffU && at > 0U)
		at--;
	(void)wb_utf16_decode(box->text + at, box->text_length - at, &last);
	kind = text_mark_of(cutter->tree->text, &cutter->font, last, &face);
	cutter->last_mark = TEXT_MARK_NONE;
	if (kind == TEXT_MARK_NONE)
		return;

	/* The word ends here, so that its piece is known. */
	inline_flush_word(cutter);
	if (cutter->error != 0)
		return;
	cutter->last_mark = kind;
	cutter->last_face = face;
	cutter->last_piece = cutter->pieces.count - 1U;
}

/*
 * Reports the advance of the first glyph of a piece's text, or with last the advance of its last one, as the walk over
 * the box's text gives it with what stands beside the piece.
 */
static int
inline_mark_advance(
	struct layout_tree *tree,
	const struct inline_piece *piece,
	int last,
	layout_unit *advance)
{
	struct text_shape_walk shape;
	struct text_shaped shaped;
	struct text_glyph glyph;
	const uint16_t *text;
	size_t length;
	size_t base;
	layout_unit letter;
	int more;
	int error;

	/* The glyphs are walked over the box's whole text where the piece is a part of it, else over the piece's own. */
	*advance = 0;
	text = piece->text;
	length = piece->length;
	base = 0;
	if (piece->unit != SIZE_MAX) {
		text = piece->box->text;
		length = piece->box->text_length;
		base = piece->unit;
	}
	letter = layout_letter_spacing(piece->box->style);
	text_shape_begin(&shape, tree->text, &piece->font, text, length, base, base + piece->length, layout_shape_joins(letter, layout_stands_upright(piece->box)));
	shape.beside = piece->beside;

	/* The first glyph, or each up to the last. */
	for (more = text_shape_next(&shape, &shaped);
	     more > 0;
	     more = text_shape_next(&shape, &shaped)) {
		error = text_shaped_glyph(&shape, &shaped, &glyph);
		if (error != 0)
			return error;
		*advance = layout_glyph_advance(tree->text, piece->box, &piece->font, shaped.code_point, &glyph);
		if (!last)
			break;
	}

	/* Succeeded: its advance. */
	return 0;
}

/*
 * Gives the first character of a line, when it is an opening mark, the width the head of a line gives it, by its
 * text-spacing-trim: full (nothing is before it on the line), or half with trim-start and, on a line the one before
 * wrapped into, with space-first.  The piece is noted before it is changed, for the words to be kept.
 */
static int
inline_line_head(
	struct layout_tree *tree,
	struct inline_piece *pieces,
	size_t start,
	size_t count,
	int wrapped,
	struct inline_undo *undo)
{
	struct inline_piece *piece;
	uint32_t first;
	enum text_mark kind;
	size_t at;
	layout_unit before;
	layout_unit after;
	uint8_t head;
	int trim;
	int face;
	int error;

	/* The first piece past the sides of the boxes the line starts in. */
	for (at = start; at < count && pieces[at].edge != 0; at++)
		continue;
	if (at >= count)
		return 0;
	piece = &pieces[at];
	if (piece->text == NULL || piece->length == 0 || piece->space || piece->beside.head != 0U || !piece->font.trims)
		return 0;

	/* Only an opening mark takes its half-width form after another. */
	(void)wb_utf16_decode(piece->text, piece->length, &first);
	kind = text_mark_of(tree->text, &piece->font, first, &face);
	if (kind != TEXT_MARK_OPEN)
		return 0;

	/* Whole, or half where the property trims the start of this line. */
	trim = piece->box->style->text_spacing_trim;
	head = TEXT_HEAD_WHOLE;
	if (trim == CSS_TEXT_SPACING_TRIM_TRIM_START)
		head = TEXT_HEAD_HALF;
	if (trim == CSS_TEXT_SPACING_TRIM_SPACE_FIRST && wrapped)
		head = TEXT_HEAD_HALF;

	/* As wide as at the head of the line. */
	error = inline_mark_advance(tree, piece, 0, &before);
	if (error != 0)
		return error;
	if (undo != NULL)
		inline_undo_note(undo, at, piece);
	piece->beside.head = head;
	error = inline_mark_advance(tree, piece, 0, &after);
	if (error != 0)
		return error;
	piece->width = inline_pen_add(piece->width, inline_pen_sub(after, before));

	/* Succeeded: the line starts with it at that width. */
	return 0;
}

/*
 * Gives the closing bracket or quotation mark that ends the unbreakable run at index its half-width form where that
 * alone lets the run fit in a room narrower than it.  An ideographic comma or full stop keeps its width there, and so
 * does a mark with a space or a forced break after it; else the line must be able to break after the run, or the content
 * end with it.  The piece changed is noted, for the words to be kept, and its number is given in *tailed.
 */
static int
inline_line_tail(
	struct layout_tree *tree,
	struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit room,
	struct inline_undo *undo,
	size_t *tailed)
{
	struct inline_piece trial;
	struct inline_piece *piece;
	uint32_t last;
	enum text_mark kind;
	size_t end;
	size_t at;
	size_t next;
	size_t unit;
	layout_unit width;
	layout_unit before;
	layout_unit after;
	layout_unit narrower;
	int breaks;
	int face;
	int error;

	/* A run that fits keeps the width of its marks. */
	width = inline_run_width(pieces, index, count, LAYOUT_PEN_MAX);
	if (width <= room)
		return 0;

	/* The last text of the run, past the sides of the boxes it ends. */
	end = inline_run_end(pieces, index, count, LAYOUT_PEN_MAX);
	for (at = end; at > index && pieces[at].edge != 0; at--)
		continue;
	piece = &pieces[at];
	if (piece->edge != 0 || piece->text == NULL || piece->length == 0 || piece->space || !piece->font.trims)
		return 0;

	/* It ends in a closing mark, not the comma or full stop that closes a clause. */
	unit = piece->length - 1U;
	if (piece->text[unit] >= 0xdc00U && piece->text[unit] <= 0xdfffU && unit > 0U)
		unit--;
	(void)wb_utf16_decode(piece->text + unit, piece->length - unit, &last);
	kind = text_mark_of(tree->text, &piece->font, last, &face);
	if (kind != TEXT_MARK_CLOSE || last == 0x3001U || last == 0x3002U || last == 0xff0cU || last == 0xff0eU)
		return 0;

	/* The content ends with the run, or goes on past it where the line may break. */
	breaks = 0;
	for (next = end + 1U; next < count && pieces[next].edge != 0; next++) {
		if (pieces[next].wrap_before)
			breaks = 1;
	}
	if (next < count) {
		if (pieces[next].space || pieces[next].hangs || pieces[next].forced_break || pieces[next].tab)
			return 0;
		if (!breaks && !pieces[next].wrap_before)
			return 0;
	}

	/* How much narrower the mark is at the end of the line. */
	trial = *piece;
	error = inline_mark_advance(tree, &trial, 1, &before);
	if (error != 0)
		return error;
	trial.beside.tail = 1U;
	error = inline_mark_advance(tree, &trial, 1, &after);
	if (error != 0)
		return error;
	narrower = inline_pen_sub(before, after);
	if (narrower <= 0 || inline_pen_sub(width, narrower) > room)
		return 0;

	/* The run fits with it. */
	if (undo != NULL)
		inline_undo_note(undo, at, piece);
	piece->beside.tail = 1U;
	piece->width = inline_pen_sub(piece->width, narrower);
	*tailed = at;

	/* Succeeded: the mark ends the line half wide. */
	return 0;
}

/* Gives the mark inline_line_tail narrowed its width back, for its line to be made again. */
static int
inline_line_untail(
	struct layout_tree *tree,
	struct inline_piece *pieces,
	size_t *tailed)
{
	struct inline_piece *piece;
	layout_unit before;
	layout_unit after;
	int error;

	piece = &pieces[*tailed];
	*tailed = SIZE_MAX;
	error = inline_mark_advance(tree, piece, 1, &before);
	if (error != 0)
		return error;
	piece->beside.tail = 0U;
	error = inline_mark_advance(tree, piece, 1, &after);
	if (error != 0)
		return error;
	piece->width = inline_pen_add(piece->width, inline_pen_sub(after, before));

	/* Succeeded: it is as wide as inside a line. */
	return 0;
}

/*
 * Sizes an inline replaced box in the block's width and adds it as a
 * piece as wide as its margin box; the lines may break before and after
 * it.
 */
static void
inline_add_replaced(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	struct inline_piece *piece;
	layout_unit width;
	int wrap;
	int error;

	/* Its margins, borders, paddings and size. */
	layout_box_model(box, cutter->width);
	error = layout_control_fit(cutter->tree, box, cutter->width, cutter->width);
	if (error != 0) {
		cutter->error = error;
		return;
	}
	layout_replaced_size(box, cutter->width, cutter->width, cutter->tree->containing_height, cutter->tree->containing_height_definite);
	width = inline_pen_clamp((int64_t)box->margin[CSS_LEFT] + (int64_t)box->border[CSS_LEFT] +
	    (int64_t)box->padding[CSS_LEFT] + (int64_t)box->width +
	    (int64_t)box->padding[CSS_RIGHT] + (int64_t)box->border[CSS_RIGHT] + (int64_t)box->margin[CSS_RIGHT]);

	/* The word before it ends, and the box is a piece of its own. */
	inline_flush_word(cutter);
	wrap = inline_wrap_before(cutter, box, 0, 1, 0);
	cutter->box = box;
	inline_add_piece(cutter, NULL, 0, width, 0, 0);
	if (cutter->error != 0)
		return;
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->replaced = 1;
	inline_mark_wrap(cutter, wrap);
	cutter->previous_atomic = 1;

	/* What follows is not after a space, and starts a new word. */
	cutter->after_space = 0;
	cutter->previous = 0;
	cutter->last_mark = TEXT_MARK_NONE;
	memset(&cutter->cluster, 0, sizeof(cutter->cluster));
}

/* Tells whether a box is an HTML button's. */
static int
inline_is_button(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* Only an element's box can be one. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON;
}

/*
 * Lays an inline block out, shrunk to fit the block's width in a
 * formatting context of its own, finds its baseline, and adds it as a
 * piece as wide as its margin box; the lines may break before and after it.
 */
static void
inline_add_atomic(
	struct inline_cutter *cutter,
	struct layout_box *box)
{
	struct inline_piece *piece;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit baseline;
	layout_unit width;
	int found;
	int box_clips;
	int clips;
	int scrolls;
	int first;
	int centered;
	int error;
	int wrap;

	/* The inline block's own layout, which leaves the origin of the block around it as it was. */
	origin_x = cutter->tree->origin_x;
	origin_y = cutter->tree->origin_y;
	error = layout_shrink_to_fit(cutter->tree, box, cutter->width);
	cutter->tree->origin_x = origin_x;
	cutter->tree->origin_y = origin_y;
	if (error != 0) {
		cutter->error = error;
		return;
	}

	/* Its baseline is its last line's, unless it is a scroll container (overflow hidden, scroll, or auto). */
	box->has_baseline = 0;
	box->control_baseline = 0;
	box_clips = layout_clips(box);
	scrolls = 0;
	if (box_clips != 0 &&
	    ((box->style->overflow_x != CSS_OVERFLOW_VISIBLE && box->style->overflow_x != CSS_OVERFLOW_CLIP) ||
	     (box->style->overflow_y != CSS_OVERFLOW_VISIBLE && box->style->overflow_y != CSS_OVERFLOW_CLIP)))
		scrolls = 1;

	/* What a button cuts off does not make it a scroll container: it stands on its label. */
	if (inline_is_button(box))
		scrolls = 0;

	/* An inline flex, grid, or table container stands on its first baseline, even when it is a scroll container. */
	first = box->style->display == CSS_DISPLAY_INLINE_FLEX || box->style->display == CSS_DISPLAY_INLINE_GRID ||
	    box->style->display == CSS_DISPLAY_INLINE_TABLE;
	clips = scrolls && !first;
	/* An orthogonal inline block has no baseline along the line: its bottom margin edge stands on it. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB && cutter->tree->logical_mode == CSS_WRITING_HORIZONTAL_TB)
		clips = 1;
	if (!clips) {
		centered = inline_central_items(cutter, box, &baseline);
		if (centered) {
			found = 1;
		} else if (first && scrolls) {
			/* One that scrolls stands no lower than its border box reaches. */
			found = inline_border_baseline(box, &baseline, 0, 0);
			if (found)
				baseline -= box->border[CSS_TOP] + box->padding[CSS_TOP];
		} else if (first) {
			found = inline_first_baseline(box, &baseline, 0, 0);
		} else {
			found = inline_last_baseline(box, &baseline, 0, 0, 1);
		}
		if (found) {
			box->has_baseline = 1;
			box->control_baseline = baseline;
		}
	}

	/* Its margin box's width. */
	width = inline_pen_clamp((int64_t)box->margin[CSS_LEFT] + (int64_t)box->border[CSS_LEFT] +
	    (int64_t)box->padding[CSS_LEFT] + (int64_t)box->width +
	    (int64_t)box->padding[CSS_RIGHT] + (int64_t)box->border[CSS_RIGHT] + (int64_t)box->margin[CSS_RIGHT]);

	/* The word before it ends, and the box is a piece of its own. */
	inline_flush_word(cutter);
	wrap = inline_wrap_before(cutter, box, 0, 1, 0);
	cutter->box = box;
	inline_add_piece(cutter, NULL, 0, width, 0, 0);
	if (cutter->error != 0)
		return;
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->replaced = 1;
	inline_mark_wrap(cutter, wrap);
	cutter->previous_atomic = 1;

	/* What follows is not after a space, and starts a new word. */
	cutter->after_space = 0;
	cutter->previous = 0;
	cutter->last_mark = TEXT_MARK_NONE;
	memset(&cutter->cluster, 0, sizeof(cutter->cluster));
}

/* Tells whether a child is the legend of a fieldset (its baselines are not the fieldset's), or a caption of a table. */
static int
inline_is_legend(
	const struct layout_box *box,
	const struct layout_box *child)
{
	const struct dom_element *element;

	/* A table's captions are outside its rows: its baselines are its rows'. */
	if ((box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) &&
	    child->style->display == CSS_DISPLAY_TABLE_CAPTION)
		return 1;
	if (box->node == NULL || box->node->type != DOM_ELEMENT || child->node == NULL || child->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_FIELDSET)
		return 0;
	element = (const struct dom_element *)child->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_LEGEND;
}

/*
 * Tells whether layout containment keeps a box's baseline from the outside.
 * A container type isolates the layout of its content too, but the baseline
 * is still the content's.
 */
static int
inline_hides_baseline(
	const struct layout_box *box)
{
	unsigned contain;

	/* A box without layout containment shows its baseline. */
	contain = layout_containment(box);
	if ((contain & 2U) == 0U)
		return 0;

	/* So does one that has it only as a query container. */
	if (box->style->container_type != CSS_CONTAINER_NORMAL && (box->style->contain & 2U) == 0U &&
	    box->style->content_visibility == 0 && !box->unskipped && !box->auto_skipped)
		return 0;

	/* The box is contained: it has no baseline for the others. */
	return 1;
}

/*
 * Finds the baseline of a laid out block's last line in the normal flow,
 * searching its last blocks that have one, as a distance below the top of
 * its content box.  placed is 1 for a block inside one that kept the layout of
 * an earlier tree (inline_child_top).  atomic is 1 for the baseline an inline
 * block stands on its line with, which a table in it has no part in.  Reports
 * whether there is one.
 */
static int
inline_last_baseline(
	const struct layout_box *box,
	layout_unit *baseline,
	int depth,
	int placed,
	int atomic)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit inner;
	int contained;
	int found;
	int math;
	int any;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* A box with layout containment exports no baseline. */
	contained = inline_hides_baseline(box);
	if (contained)
		return 0;

	/* An item a flex container put back from a layout of an earlier tree, or answered a size query of from its record, has the baseline kept with the answer (its content is not where this layout would put it). */
	if ((box->sized || (box->replayed && box->reuse_skipped)) && box->memo != NULL && box->memo->applied != NULL &&
	    (box->memo->applied->out.baselines & 4U) != 0U) {
		if ((box->memo->applied->out.baselines & 2U) == 0U)
			return 0;
		*baseline = box->memo->applied->out.last_baseline;
		return 1;
	}

	/* What a block that kept its layout holds is where the final pass of that tree put it. */
	placed = placed || box->reuse_skipped;

	/* A formula's baseline is the one math.c found. */
	math = layout_math_wanted(box);
	if (math) {
		*baseline = box->math_baseline;
		return 1;
	}

	/* A form control drawn as a replaced box: its text's (a textarea gives a block around it none, as a box that scrolls). */
	if (box->replaced && box->control != DOM_CONTROL_NONE) {
		if (!box->has_baseline || box->control == DOM_CONTROL_TEXTAREA)
			return 0;
		*baseline = inline_control_baseline(box);
		return 1;
	}

	/* A flex or grid container's: its last row's or line's (when its items know where they were put). */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		found = inline_items_baseline(box, baseline, 1, 0, placed);
		if (found >= 0)
			return found;
	}

	/* A table row's baseline is the one its baseline-aligned cells are aligned on: their first lines'. */
	if (box->style->display == CSS_DISPLAY_TABLE_ROW) {
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->out_of_flow || (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK))
				continue;
			if (inline_cell_unaligned(child))
				continue;
			if (inline_first_baseline(child, &inner, depth + 1, placed)) {
				*baseline = inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP] + inner;
				return 1;
			}
		}
		return inline_row_synthesized(box, baseline, placed);
	}

	/* A block of lines: its last line's baseline, or that of the line a clamp cut at (a box with columns: the lowest one, which ends a column). */
	if (box->children_inline) {
		if (box->line_count == 0)
			return 0;
		line = &box->lines[box->line_count - 1U];
		if (box->clamp_line != 0)
			line = &box->lines[box->clamp_line - 1];
		*baseline = line->y + inline_line_baseline(box, line);
		if (layout_multicol_wanted(box)) {
			size_t at;

			for (at = 0; at < box->line_count; at++) {
				if (box->lines[at].y + inline_line_baseline(box, &box->lines[at]) > *baseline)
					*baseline = box->lines[at].y + inline_line_baseline(box, &box->lines[at]);
			}
		}
		return 1;
	}

	/* A table's last baseline is its lowest row's, as the rows are seen. */
	if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) {
		child = inline_table_edge(box, 1, placed);
		if (child != NULL) {
			found = inline_last_baseline(child, &inner, depth + 1, placed, atomic);
			if (!found)
				return 0;
			*baseline = inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP] + inner;
			return 1;
		}
	}

	/* A block of blocks: the last child in the flow that has a baseline, below where that child's content starts. */
	any = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE || child->clamp_after)
			continue;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;
		if (inline_is_legend(box, child))
			continue;
		if (atomic && child->style->display == CSS_DISPLAY_TABLE)
			continue;

		/* The child's own last baseline, moved into this box's content box. */
		found = inline_last_baseline(child, &inner, depth + 1, placed, atomic);
		if (found) {
			inner += inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP];
			if (!any || !layout_multicol_wanted(box) || inner > *baseline)
				*baseline = inner;
			any = 1;
		}
	}

	/* Reports whether any child had one. */
	return any;
}

/*
 * Measures how far an inline replaced box reaches above and below the
 * baseline: an image's whole margin box stands on it, a checkbox's or a
 * radio button's border box; a form control's text's baseline is on it,
 * the rest of its margin box below.
 */
static void
inline_replaced_extent(
	const struct layout_box *box,
	layout_unit *above,
	layout_unit *below)
{
	layout_unit height;

	/* The margin box. */
	height = inline_margin_height(box);

	/*
	 * An image, or a control without text, is all above the baseline; so is
	 * a textarea, whose bottom margin edge stands on the line's baseline as
	 * a box that scrolls does.
	 */
	if (!box->has_baseline || box->control == DOM_CONTROL_TEXTAREA) {
		*above = height;
		*below = 0;

		/* A checkbox, a radio button or a slider stands on its border box's bottom: its bottom margin is below the baseline. */
		if (box->control == DOM_CONTROL_CHECKBOX || box->control == DOM_CONTROL_RADIO || box->control == DOM_CONTROL_RANGE) {
			*below = box->margin[CSS_BOTTOM];
			*above = height - *below;
		}
		return;
	}

	/* A control's text baseline is its margin, border and padding above its content, and its text's baseline in it. */
	*above = box->margin[CSS_TOP] + box->border[CSS_TOP] + box->padding[CSS_TOP] + inline_control_baseline(box);
	*below = height - *above;

	/* In a vertical-lr line that distance is from the left edge, which is under the glyphs. */
	if (box->control == DOM_CONTROL_NONE && inline_mirrored(box)) {
		*below = *above;
		*above = height - *below;
	}
}

/*
 * Finds a control's text baseline below its content box's top: a
 * textarea's first line is at the top, the one line of any other control
 * drawn as a replaced box is centered in the content box's height (a
 * <button>'s baseline is its laid out content's already).
 */
static layout_unit
inline_control_baseline(
	const struct layout_box *box)
{
	layout_unit room;

	if (!box->replaced || box->control == DOM_CONTROL_TEXTAREA)
		return box->control_baseline;

	/* A select too short for its line keeps the line at its top. */
	room = box->height - box->natural_height;
	if (room < 0 && box->control == DOM_CONTROL_SELECT)
		room = 0;
	return box->control_baseline + room / 2;
}

/* Measures a box's margin box height. */
static layout_unit
inline_margin_height(
	const struct layout_box *box)
{
	layout_unit height;

	/* The margins, borders and paddings above and below the content. */
	height = box->margin[CSS_TOP] + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height +
	    box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM] + box->margin[CSS_BOTTOM];
	return height;
}

/* Ends the word being gathered and adds it as a piece. */
static void
inline_flush_word(
	struct inline_cutter *cutter)
{
	struct inline_piece *piece;
	size_t unit;

	/* Nothing gathered is nothing to add. */
	if (cutter->word == NULL)
		return;

	/* Adds the word, which starts where it is in its box's text. */
	unit = (size_t)(cutter->word - cutter->box->text);
	inline_add_piece(cutter, cutter->word, cutter->word_length, cutter->word_width, 0, 0);
	if (cutter->error == 0) {
		inline_piece_units(cutter, cutter->box, unit, cutter->word_length);
		piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
		piece->unit = unit;
		piece->cluster = cutter->word_cluster;
		piece->beside.before = cutter->word_before;
		piece->hangs = cutter->word_blank && cutter->box->style->white_space == CSS_WHITE_SPACE_PRE_WRAP;
		if (cutter->word_ideographic) {
			piece->hangs = INLINE_HANGS_IDEOGRAPHIC;

			/* After a preserved space, they are part of the white space it begins. */
			if (cutter->pieces.count > 1U && (piece - 1)->hangs == INLINE_HANGS_SPACE)
				piece->hangs = INLINE_HANGS_SPACE;
		}
		piece->tab = cutter->word_tab;

		/* A soft hyphen at the word's end is where the word may be cut, with a hyphen shown. */
		if (cutter->word[cutter->word_length - 1U] == 0x00adU && cutter->box->style->hyphens != CSS_HYPHENS_NONE)
			piece->hyphen = inline_advance(cutter, '-');
	}
	inline_mark_wrap(cutter, cutter->word_wrap);
	cutter->previous_atomic = 0;
	cutter->word = NULL;
	cutter->word_length = 0;
	cutter->word_width = 0;
	cutter->word_fallback = 0;
	cutter->word_script_faces = 0;
	memset(cutter->word_web_faces, 0, sizeof(cutter->word_web_faces));
	cutter->word_tab = 0;
	cutter->word_ideographic = 0;
}

/* Adds a piece of the current box and font. */
static void
inline_add_piece(
	struct inline_cutter *cutter,
	const uint16_t *text,
	size_t length,
	layout_unit width,
	int space,
	int forced_break)
{
	struct inline_piece piece;
	int error;

	/* Fills the piece. */
	memset(&piece, 0, sizeof(piece));
	piece.box = cutter->box;
	piece.unit = SIZE_MAX;
	piece.text = text;
	piece.length = length;
	piece.width = width;
	piece.space = space;
	piece.forced_break = forced_break;
	piece.font = cutter->font;
	if (forced_break) {
		cutter->after_break = 0;
		cutter->after_arabic = 0;
	}

	/* A word drawn partly in the fallback, a script's face or another web font remembers it for the line's height. */
	if (text != NULL && !space) {
		piece.uses_fallback = cutter->word_fallback;
		piece.script_faces = cutter->word_script_faces;
		memcpy(piece.web_faces, cutter->word_web_faces, sizeof(piece.web_faces));
	}

	/* Appends it. */
	error = wb_vector_push(&cutter->pieces, &piece);
	if (error != 0)
		cutter->error = error;
}

/* Records where the last piece's text is in its text node's data. */
static void
inline_piece_source(
	struct inline_cutter *cutter,
	size_t source,
	size_t length)
{
	struct inline_piece *piece;

	if (cutter->error != 0 || cutter->pieces.count == 0)
		return;
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->source = source;
	piece->source_length = length;
}

/* Records where the last piece's text, length units of a text box's text from unit, came from in its text node's data. */
static void
inline_piece_units(
	struct inline_cutter *cutter,
	const struct layout_box *box,
	size_t unit,
	size_t length)
{
	size_t source;

	source = layout_text_source(box, unit, 0);
	inline_piece_source(cutter, source, layout_text_source(box, unit + length, 1) - source);
}

/* Lets the last piece, a collapsed space of the same box, stand for one more character of whitespace. */
static void
inline_piece_extend(
	struct inline_cutter *cutter,
	const struct layout_box *box,
	size_t source,
	size_t length)
{
	struct inline_piece *piece;

	if (cutter->error != 0 || cutter->pieces.count == 0)
		return;
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	if (!piece->space || piece->box != box || piece->source + piece->source_length != source)
		return;
	piece->source_length += length;
}

/* Remembers a web font the word draws from outside its own face, once each, up to the most a word holds. */
static void
inline_note_web_face(
	struct inline_cutter *cutter,
	int face)
{
	size_t index;

	for (index = 0; index < INLINE_WEB_FACES; index++) {
		if (cutter->word_web_faces[index] == (uint16_t)face)
			return;
		if (cutter->word_web_faces[index] == 0) {
			cutter->word_web_faces[index] = (uint16_t)face;
			return;
		}
	}
}

/* Measures a code point's advance in the current font, in layout units. */
static layout_unit
inline_advance(
	struct inline_cutter *cutter,
	uint32_t code_point)
{
	struct text_glyph glyph;
	int error;

	/* Asks the text system for the glyph. */
	error = text_glyph(cutter->tree->text, &cutter->font, code_point, 0, &glyph);
	if (error != 0) {
		cutter->error = error;
		return 0;
	}

	/* Reports its advance. */
	return inline_glyph_advance(cutter, code_point, &glyph);
}

/* Measures the advance of a glyph of a walk over the current box's text, with its kerning. */
static layout_unit
inline_shaped_advance(
	struct inline_cutter *cutter,
	struct text_shape_walk *shape,
	const struct text_shaped *shaped)
{
	struct text_glyph glyph;
	int error;

	/* Asks the text system for the glyph. */
	error = text_shaped_glyph(shape, shaped, &glyph);
	if (error != 0) {
		cutter->error = error;
		return 0;
	}

	/* Reports its advance. */
	return inline_glyph_advance(cutter, shaped->code_point, &glyph);
}

/* Measures a collapsed space of the current box, with its kerning before the character that follows its run, which goes on at offset. */
static layout_unit
inline_space_advance(
	struct inline_cutter *cutter,
	const struct layout_box *box,
	size_t offset)
{
	struct text_glyph glyph;
	struct text_glyph other;
	uint32_t code_point;
	uint32_t space;
	uint32_t next;
	size_t used;
	int error;

	/* The space's glyph, a small capital's when the font draws them for every character. */
	space = text_glyph_small(&cutter->font, 0x20U);
	error = text_glyph(cutter->tree->text, &cutter->font, space, 0, &glyph);
	if (error != 0) {
		cutter->error = error;
		return 0;
	}

	/* The first character that is not white space; a run at the text's end has none. */
	code_point = 0x20U;
	while (offset < box->text_length && text_is_space(code_point)) {
		used = wb_utf16_decode(box->text + offset, box->text_length - offset, &code_point);
		offset += used;
	}
	if (!text_is_space(code_point)) {
		next = text_glyph_small(&cutter->font, code_point);
		glyph.advance_units += text_kern_pair(cutter->tree->text, &cutter->font, space, &glyph, next, &other);
	}

	/* Reports its advance. */
	return inline_glyph_advance(cutter, space, &glyph);
}

/* Reports the advance of a glyph found for the current box, in layout units, and notes the face it came from. */
static layout_unit
inline_glyph_advance(
	struct inline_cutter *cutter,
	uint32_t code_point,
	const struct text_glyph *glyph)
{
	/*
	 * A glyph the font's own face lacks came from the colour emoji face, from
	 * a script's face, from another web font of the font-family list (each
	 * remembered by itself) or from the fallback face.
	 */
	if (glyph->face == TEXT_FACE_EMOJI) {
		cutter->word_fallback |= INLINE_USES_EMOJI;
	} else if (glyph->face >= TEXT_FACE_SCRIPT && glyph->face < TEXT_FACE_WEB) {
		cutter->word_script_faces |= (uint64_t)1 << (glyph->face - TEXT_FACE_SCRIPT);
	} else if (glyph->face != cutter->font.face && glyph->face < TEXT_FACE_WEB) {
		cutter->word_fallback |= INLINE_USES_FALLBACK;
	} else if (glyph->face != cutter->font.face) {
		inline_note_web_face(cutter, glyph->face);
	}

	/* Reports the advance in layout units. */
	return layout_glyph_advance(cutter->tree->text, cutter->box, &cutter->font, code_point, glyph);
}

/*
 * Tells whether lines may break before the piece about to be added.  A
 * collapsed space before it breaks where the space's own white-space says.
 * Otherwise the break is where the characters on both sides allow one
 * (always beside a replaced or inline-block box), and the nearest box that
 * holds both sides decides whether lines wrap there.
 */
static int
inline_wrap_before(
	struct inline_cutter *cutter,
	struct layout_box *box,
	uint32_t first,
	int atomic,
	int continues)
{
	int opportunity;
	int break_flags;

	/* A line starts with the first piece, whatever comes before it. */
	if (cutter->previous_box == NULL)
		return 0;

	/* The language of the text before the place and the active line-break strictness decide which marks may begin a line. */
	break_flags = layout_break_flags(box->style, cutter->previous_box->style->language);

	/* A space breaks where its own box lets lines wrap. */
	if (cutter->space_box != NULL)
		return inline_wraps(cutter->space_box);

	/* A word break opportunity element. */
	if (cutter->soft_break)
		return 1;

	/* A character that continues a grapheme cluster stays with the one before it, whatever box holds it. */
	if (continues)
		return 0;

	/* Beside a replaced or inline-block box a break is always allowed. */
	if (atomic || cutter->previous_atomic)
		opportunity = 1;
	else if (box->style->word_break == CSS_WORD_BREAK_KEEP_ALL)
		opportunity = text_break_keep_all(cutter->previous, first, break_flags);
	else
		opportunity = text_break_between(cutter->previous, first, break_flags);
	if (!opportunity)
		return 0;

	/* Between two boxes, the nearest box around both decides. */
	if (cutter->previous_box == box)
		return inline_wraps(box);
	return inline_wraps(inline_common_ancestor(cutter->block, cutter->previous_box, box));
}

/*
 * Records on the piece just added whether lines may break before it.  A
 * left edge of an inline box before it goes with it, so the break is
 * before the edge.
 */
static void
inline_mark_wrap(
	struct inline_cutter *cutter,
	int wrap)
{
	struct inline_piece *piece;

	if (cutter->error != 0)
		return;
	if (cutter->open_edge != SIZE_MAX) {
		piece = wb_vector_at(&cutter->pieces, cutter->open_edge);
		piece->wrap_before = wrap;
		wrap = 0;
	}
	piece = wb_vector_at(&cutter->pieces, cutter->pieces.count - 1U);
	piece->wrap_before = wrap;
	cutter->open_edge = SIZE_MAX;
	cutter->space_box = NULL;
	cutter->soft_break = 0;
	cutter->previous_box = piece->box;
}

/* Finds the nearest box, below the block, that holds both boxes (the block when none does). */
static const struct layout_box *
inline_common_ancestor(
	const struct layout_box *block,
	const struct layout_box *a,
	const struct layout_box *b)
{
	const struct layout_box *p;
	size_t depth_a;
	size_t depth_b;

	/* The depth of each below the block. */
	depth_a = 0;
	for (p = a; p != NULL && p != block; p = p->parent)
		depth_a++;
	depth_b = 0;
	for (p = b; p != NULL && p != block; p = p->parent)
		depth_b++;

	/* The deeper one comes up to the other's depth, then both come up together. */
	while (depth_a > depth_b && a != NULL) {
		a = a->parent;
		depth_a--;
	}
	while (depth_b > depth_a && b != NULL) {
		b = b->parent;
		depth_b--;
	}
	while (a != NULL && b != NULL && a != b && a != block) {
		a = a->parent;
		b = b->parent;
	}
	if (a == NULL || a != b)
		return block;
	return a;
}

/*
 * Tells whether an unbreakable run ends before a piece.  A space ends it
 * unless what follows the space stays on the line with it, as inside a
 * nowrap box.
 */
static int
inline_run_stops(
	const struct inline_piece *pieces,
	size_t index,
	size_t count)
{
	size_t next;

	/* A forced break, hanging white space or a place lines may break ends the run. */
	if (pieces[index].hangs || pieces[index].forced_break || pieces[index].wrap_before)
		return 1;
	if (!pieces[index].space)
		return 0;

	/* What follows the space, past the edges of boxes, decides: the break is before an edge that begins it. */
	for (next = index + 1U; next < count; next++) {
		if (pieces[next].space || pieces[next].hangs || pieces[next].forced_break || pieces[next].wrap_before)
			return 1;
		if (pieces[next].edge == 0)
			return 0;
	}

	/* A space at the content's end hangs. */
	return 1;
}

/*
 * Measures the preserved tabs of the unbreakable run that starts at a piece
 * at x where the run would put them on the line, so that the run is
 * measured with them; a tab is measured again where it is placed.
 */
static void
inline_run_tabs(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit line_left,
	layout_unit line_width,
	layout_unit x)
{
	layout_unit sum;
	size_t k;

	sum = inline_pen_clamp(pieces[index].width);
	for (k = index + 1U; k < count && sum <= line_width; k++) {
		if (inline_run_stops(pieces, k, count))
			break;
		if (pieces[k].tab)
			pieces[k].width = inline_tab_width(tree, box, &pieces[k], line_left, line_width, inline_pen_add(x, sum));
		sum = inline_pen_add(sum, pieces[k].width);
	}
}

/*
 * Measures the width of the unbreakable run that starts at a piece: it
 * goes on until a space lines may break after, a forced break or a piece
 * lines may break before, and stops adding once it is wider than a limit.
 */
static layout_unit
inline_run_width(
	const struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit limit)
{
	layout_unit sum;
	size_t k;

	sum = inline_pen_clamp(pieces[index].width);
	for (k = index + 1U; k < count && sum <= limit; k++) {
		if (inline_run_stops(pieces, k, count))
			break;
		sum = inline_pen_add(sum, pieces[k].width);
	}
	return sum;
}

/* Finds the last piece of the run inline_run_width measures. */
static size_t
inline_run_end(
	const struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit limit)
{
	layout_unit sum;
	size_t k;

	sum = inline_pen_clamp(pieces[index].width);
	for (k = index + 1U; k < count && sum <= limit; k++) {
		if (inline_run_stops(pieces, k, count))
			break;
		sum = inline_pen_add(sum, pieces[k].width);
	}
	return k - 1U;
}

/*
 * Finds the piece of [start, end) whose hyphen a line that ends at end shows:
 * the last one that is not a space, a box's edge or a forced break, when it
 * ends in a soft hyphen (end when no hyphen shows).
 */
static size_t
inline_hyphen_piece(
	const struct inline_piece *pieces,
	size_t start,
	size_t end)
{
	size_t k;

	/* Looks back past what has no text of its own. */
	for (k = end; k > start; k--) {
		if (pieces[k - 1U].space || pieces[k - 1U].hangs || pieces[k - 1U].forced_break || pieces[k - 1U].edge != 0)
			continue;

		/* The last word ends the line: its soft hyphen shows, a word without one shows none. */
		if (pieces[k - 1U].hyphen != 0)
			return k - 1U;
		break;
	}

	/* No hyphen. */
	return end;
}

/*
 * Measures the run inline_run_width measures as a line would hold it: with
 * the hyphen of its soft hyphen where the line would end after the run, which
 * is where what follows it does not fit on the line either.
 */
static layout_unit
inline_run_hyphenated(
	struct layout_tree *tree,
	const struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit limit)
{
	layout_unit width;
	layout_unit follow;
	layout_unit hyphen;
	size_t end;
	size_t mark;
	layout_unit room;
	layout_unit head;
	size_t next;
	size_t last;
	size_t word;
	size_t units;
	int fills;
	int error;

	/* A run too wide without a hyphen is too wide. */
	width = inline_run_width(pieces, index, count, limit);
	if (width > limit)
		return width;

	/* A run that shows no hyphen, or has room for it, is as it is. */
	end = inline_run_end(pieces, index, count, limit);
	mark = inline_hyphen_piece(pieces, index, end + 1U);
	if (mark > end)
		return width;
	hyphen = pieces[mark].hyphen;
	if (inline_pen_add(width, hyphen) <= limit)
		return width;

	/* The spaces after it stay on its line; a line that ends there anyway, by a break or the content's end, shows no hyphen. */
	follow = width;
	for (next = end + 1U; next < count && (pieces[next].space || pieces[next].hangs); next++)
		follow = inline_pen_add(follow, pieces[next].width);
	if (next >= count || pieces[next].forced_break)
		return width;

	/* The line goes on past the run into a next one that break-all cuts to fill it, where a letter of it fits. */
	room = inline_pen_sub(limit, follow);
	fills = inline_run_fills(tree, pieces, next, count, room);
	if (fills) {
		/* The first text of the next run, after the edges of the boxes it starts in. */
		for (word = next; word + 1U < count && pieces[word].edge != 0; word++)
			room = inline_pen_sub(room, pieces[word].width);

		/* A letter of it that the line takes leaves the soft hyphen inside the line. */
		if (inline_breaks_all(tree, &pieces[word])) {
			error = inline_split_point(tree, &pieces[word], room, 0, &units, &head);
			if (error == 0 && units != 0)
				return width;
		}
	}

	/* The line goes on past the run when the next one fits, with its own hyphen. */
	follow = inline_pen_add(follow, inline_run_width(pieces, next, count, inline_pen_sub(limit, follow)));
	last = inline_run_end(pieces, next, count, limit);
	mark = inline_hyphen_piece(pieces, next, last + 1U);
	if (mark <= last)
		follow = inline_pen_add(follow, pieces[mark].hyphen);
	if (follow <= limit)
		return width;

	/* The line would end after the run, with the hyphen. */
	return inline_pen_add(width, hyphen);
}

/*
 * Tells whether the unbreakable run that starts at a piece is wider than a
 * limit at a piece that is broken inside, after some content of the run
 * that fits.
 */
static int
inline_run_splits(
	struct layout_tree *tree,
	const struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit limit)
{
	layout_unit sum;
	size_t k;
	int content;

	sum = 0;
	content = 0;
	for (k = index; k < count; k++) {
		if (k > index && inline_run_stops(pieces, k, count))
			return 0;
		sum = inline_pen_add(sum, pieces[k].width);
		if (sum > limit)
			return content && inline_breaks_anywhere(tree, &pieces[k]);
		if (pieces[k].edge == 0)
			content = 1;
	}
	return 0;
}

/*
 * Tells whether the unbreakable run that starts at a piece is wider than a
 * limit at a word that breaks between any two letters (word-break:
 * break-all): that word is broken to fill the line rather than moved with
 * the run to the next one.
 */
static int
inline_run_fills(
	const struct layout_tree *tree,
	const struct inline_piece *pieces,
	size_t index,
	size_t count,
	layout_unit limit)
{
	layout_unit sum;
	size_t k;

	sum = 0;
	for (k = index; k < count; k++) {
		if (k > index && inline_run_stops(pieces, k, count))
			return 0;
		sum = inline_pen_add(sum, pieces[k].width);
		if (sum > limit)
			return inline_breaks_all(tree, &pieces[k]);
	}
	return 0;
}

/* Tells whether a word may break between any two letters (word-break: break-all) where it overflows a line. */
static int
inline_breaks_all(
	const struct layout_tree *tree,
	const struct inline_piece *piece)
{
	return inline_breaks_anywhere(tree, piece) && piece->box->style->word_break == CSS_WORD_BREAK_BREAK_ALL;
}

/* Tells whether a word-break opportunity sits at the given piece position. */
static int
inline_has_trailing_wbr(
	const struct wb_vector *lone,
	size_t at)
{
	const struct inline_lone *notes;
	size_t index;

	notes = lone->items;
	for (index = 0; index < lone->count; index++) {
		if (notes[index].wbr && notes[index].at == at)
			return 1;
	}

	/* No word-break opportunity at that position. */
	return 0;
}

/* Tells whether a box is a word break opportunity element. */
static int
inline_is_wbr(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_WBR;
}

/* Tells whether the lines are laid out to measure the narrowest width (min-content) of a box. */
static int
inline_narrowest(
	const struct layout_tree *tree)
{
	return tree->narrowest_level != 0 && tree->narrowest_level == tree->measuring;
}

/*
 * Measures a preserved tab at x on a line: it reaches the next tab stop,
 * the stops being tab-size apart from the block's start edge, or the one
 * after when the next is nearer than half a space.
 */
static layout_unit
inline_tab_width(
	struct layout_tree *tree,
	const struct layout_box *box,
	const struct inline_piece *piece,
	layout_unit line_left,
	layout_unit line_width,
	layout_unit x)
{
	struct text_glyph glyph;
	layout_unit space;
	layout_unit interval;
	int64_t at;
	int64_t stops;
	int64_t next_stop;

	/* The space's advance, with the spacing after it, makes the stops' interval. */
	if (text_glyph(tree->text, &piece->font, 0x20U, 0, &glyph) != 0)
		return piece->width;
	space = layout_glyph_advance(tree->text, piece->box, &piece->font, 0x20U, &glyph);
	interval = inline_tab_interval(piece->box->style, space);
	if (interval <= 0)
		return 0;

	/* Where the tab starts, from the start edge; the next stop is after it. */
	at = (int64_t)line_left + (int64_t)x;
	if (box->style->direction == CSS_DIRECTION_RTL)
		at = (int64_t)box->width - (int64_t)line_left - (int64_t)line_width + (int64_t)x;
	stops = at / (int64_t)interval;
	if (at < 0 && at % (int64_t)interval != 0)
		stops--;
	next_stop = (stops + 1) * (int64_t)interval;
	if (next_stop - at < (int64_t)(space / 2))
		next_stop += (int64_t)interval;
	return inline_pen_clamp(next_stop - at);
}

/* Tells whether a box's white-space lets lines wrap. */
static int
inline_wraps(
	const struct layout_box *box)
{
	/* text-wrap-mode: nowrap (pre and nowrap among them) keeps a line whole. */
	if (!css_white_space_wraps(box->style->white_space))
		return 0;

	/* The others wrap. */
	return 1;
}

/* Maps style language, line-break strictness and hyphens to TEXT_BREAK_* flags. */
int
layout_break_flags(
	const struct css_style *style,
	int language)
{
	int flags;

	flags = 0;
	if (language == CSS_LANGUAGE_CHINESE)
		flags |= TEXT_BREAK_CHINESE;
	else if (language == CSS_LANGUAGE_JAPANESE)
		flags |= TEXT_BREAK_JAPANESE;
	if (style->line_break == CSS_LINE_BREAK_LOOSE)
		flags |= TEXT_BREAK_LOOSE;
	else if (style->line_break == CSS_LINE_BREAK_NORMAL)
		flags |= TEXT_BREAK_NORMAL;
	else if (style->line_break == CSS_LINE_BREAK_STRICT)
		flags |= TEXT_BREAK_STRICT;
	else if (style->line_break == CSS_LINE_BREAK_ANYWHERE)
		flags |= TEXT_BREAK_ANYWHERE;
	if (style->hyphens == CSS_HYPHENS_NONE)
		flags |= TEXT_BREAK_NO_SOFT_HYPHEN;
	return flags;
}

/*
 * Tells whether a word may be broken at any character where it overflows a
 * line: it is text in a box whose white-space lets lines wrap, and its
 * word-break is break-word or its overflow-wrap is anywhere, or break-word
 * (which does not count in the narrowest width of a box).
 */
static int
inline_breaks_anywhere(
	const struct layout_tree *tree,
	const struct inline_piece *piece)
{
	const struct css_style *style;

	/* Only a word of text breaks inside. */
	if (piece->text == NULL || piece->space || piece->replaced || piece->forced_break || piece->edge != 0)
		return 0;

	/* A line that does not wrap keeps its words whole. */
	if (!inline_wraps(piece->box))
		return 0;

	/* The values that let a word break anywhere. */
	style = piece->box->style;
	if (style->word_break == CSS_WORD_BREAK_BREAK_ALL || style->word_break == CSS_WORD_BREAK_BREAK_WORD ||
	    style->overflow_wrap == CSS_OVERFLOW_WRAP_ANYWHERE || style->line_break == CSS_LINE_BREAK_ANYWHERE)
		return 1;
	if (style->overflow_wrap == CSS_OVERFLOW_WRAP_BREAK_WORD && tree->narrowest == 0)
		return 1;

	/* Everything else breaks only where it may. */
	return 0;
}

/*
 * Finds where a word is broken to fill a room: the longest front part that
 * fits, as a number of UTF-16 units and a width, cut between grapheme
 * clusters (a character with its marks, a flag's pair of regional
 * indicators, a joined emoji sequence, a Hangul syllable's jamo).
 * It holds at least the first character, however narrow the room, when
 * least is set, and may hold none otherwise.
 */
static int
inline_split_point(
	struct layout_tree *tree,
	const struct inline_piece *piece,
	layout_unit room,
	int least,
	size_t *units,
	layout_unit *width)
{
	struct text_glyph glyph;
	uint32_t code_point;
	layout_unit whole;
	layout_unit cluster;
	layout_unit advance;
	size_t offset;
	size_t end;
	size_t used;
	layout_unit letter;
	layout_unit word;
	struct text_cluster walk;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	const uint16_t *text;
	uint32_t previous;
	uint32_t next;
	size_t length;
	size_t base;
	size_t fit;
	size_t ligature_end;
	layout_unit fit_width;
	int letters;
	int joined;
	int covered;
	int tail;
	int more;
	int ends;
	int whole_mark;
	int error;

	/* A word that breaks between any letters still keeps closing punctuation off a line's start and opening punctuation off its end. */
	letters = inline_breaks_all(tree, piece);
	whole_mark = 0;
	if (letters && piece->box->style->overflow_wrap == CSS_OVERFLOW_WRAP_NORMAL)
		whole_mark = 1;
	previous = 0;
	fit = 0;
	fit_width = 0;

	/* The glyphs are walked over the box's whole text where the piece is a part of it, else over the piece's own. */
	text = piece->text;
	length = piece->length;
	base = 0;
	if (piece->unit != SIZE_MAX) {
		text = piece->box->text;
		length = piece->box->text_length;
		base = piece->unit;
	}
	letter = layout_letter_spacing(piece->box->style);
	text_shape_begin(&shape, tree->text, &piece->font, text, length, base, base + piece->length, layout_shape_joins(letter, layout_stands_upright(piece->box)));
	shape.beside = piece->beside;
	more = text_shape_next(&shape, &shaped);

	/* The walk goes on from the cluster the piece's first character may continue. */
	word = layout_word_spacing(piece->box->style);
	walk = piece->cluster;
	used = wb_utf16_decode(piece->text, piece->length, &code_point);
	joined = text_cluster_add(&walk, code_point);
	offset = 0;
	whole = 0;
	while (offset < piece->length) {
		/* The cluster: this character and the ones that continue it (and those a ligature from them covers), and the letter-spacing after it. */
		end = offset;
		cluster = inline_pen_clamp(layout_letter_after(letter, code_point));
		ligature_end = 0;
		for (;;) {
			/* The glyph that starts here, when one does: a character a ligature covers takes no room. */
			covered = 1;
			tail = 0;
			if (more > 0 && shaped.offset == base + end) {
				covered = 0;
				code_point = text_glyph_unsmall(shaped.code_point);
				ligature_end = end + shaped.units;
				tail = shaped.tail;
				error = text_shaped_glyph(&shape, &shaped, &glyph);
				more = text_shape_next(&shape, &shaped);
			} else {
				error = text_glyph(tree->text, &piece->font, code_point, 0, &glyph);
			}
			if (error != 0)
				return error;
			advance = layout_glyph_advance(tree->text, piece->box, &piece->font, code_point, &glyph);
			if (covered)
				advance = 0;
			if (code_point == 0x09U) {
				error = text_glyph(tree->text, &piece->font, 0x20U, 0, &glyph);
				if (error != 0)
					return error;
				advance = inline_tab_interval(piece->box->style, layout_glyph_advance(tree->text, piece->box, &piece->font, 0x20U, &glyph));
			}

			/* The glyphs drawn for the same characters (a sign after its consonant) take their room with it. */
			while (more > 0 && tail) {
				error = text_shaped_glyph(&shape, &shaped, &glyph);
				if (error != 0)
					return error;
				advance = inline_pen_add(advance, layout_glyph_advance(tree->text, piece->box, &piece->font, shaped.code_point, &glyph));
				tail = shaped.tail;
				more = text_shape_next(&shape, &shaped);
			}
			cluster = inline_pen_add(cluster, advance);
			if (layout_word_separator(code_point))
				cluster = inline_pen_add(cluster, word);
			previous = text_break_previous(previous, code_point);
			end += used;
			if (end >= piece->length)
				break;
			used = wb_utf16_decode(piece->text + end, piece->length - end, &code_point);
			if (!text_cluster_add(&walk, code_point) && end >= ligature_end)
				break;
		}

		/*
		 * The first cluster is taken when it must be, or when it continues one begun before the piece; a later one only
		 * when it fits, or when the front part cannot end before it and overflow breaks no word.
		 */
		if ((offset != 0 || (!least && !joined)) && (int64_t)whole + (int64_t)cluster > (int64_t)room) {
			if (!least || !whole_mark || fit != 0)
				break;
		}

		whole = inline_pen_add(whole, cluster);
		offset = end;
		ends = 1;
		if (letters && offset < piece->length) {
			/* Whether the punctuation on both sides lets a line end here. */
			next = text_break_next(code_point, piece->text + offset + used, piece->length - offset - used);
			ends = text_break_letters(previous, next, layout_break_flags(piece->box->style, piece->box->style->language));
		}

		/* The front part may end after this cluster. */
		if (ends) {
			fit = offset;
			fit_width = whole;
		}
	}

	/* Reports the front part (where the punctuation lets it end, unless none does and one character must be taken). */
	if (fit != 0 || !least) {
		offset = fit;
		whole = fit_width;
	}
	*units = offset;
	*width = whole;
	return 0;
}

/*
 * Takes size bytes of a block's line store (zeroed when clear is set).  The
 * store is the block's own memory for its lines: a layout starts it again
 * from its beginning.  When it is too small, a larger one (at least twice the
 * size, so the memory taken over many layouts stays within twice the most one
 * needs) is taken from the arena; what was made in the old one stays where it is
 * until the lines are made again.  Returns NULL when memory runs out.
 */
static void *
inline_store_take(
	struct layout_tree *tree,
	struct layout_box *box,
	size_t size,
	int clear)
{
	struct layout_line_store *store;
	unsigned char *piece;
	size_t rounded;
	size_t capacity;

	/* Rounds the size to the arena's alignment, and refuses one whose rounding overflows. */
	if (size > (SIZE_MAX / 2U) - LAYOUT_STORE_ALIGN)
		return NULL;
	rounded = (size + LAYOUT_STORE_ALIGN - 1U) & ~(size_t)(LAYOUT_STORE_ALIGN - 1U);

	/* A block made again first takes the store of the block it stands for in the previous tree; a larger one when it has no room. */
	store = &box->line_store;
	if (store->base == NULL)
		layout_reuse_store(tree, box);
	if (store->base == NULL || store->capacity - store->used < rounded) {
		capacity = store->capacity * 2U;
		if (capacity < rounded)
			capacity = rounded;
		if (capacity < LAYOUT_STORE_MIN)
			capacity = LAYOUT_STORE_MIN;
		store->base = wb_arena_alloc(&tree->arena, capacity);
		if (store->base == NULL) {
			store->capacity = 0;
			store->used = 0;
			return NULL;
		}
		store->capacity = capacity;
		store->used = 0;
	}

	/* Carves the piece from the free end. */
	piece = store->base + store->used;
	store->used += rounded;
	if (clear)
		memset(piece, 0, size);
	return piece;
}

/* Packs pieces into lines greedily and stores the lines in the block. */
static int
inline_build_lines(
	struct layout_tree *tree,
	struct layout_box *box,
	struct inline_piece *pieces,
	size_t count,
	const struct wb_vector *lone,
	const struct wb_vector *floats,
	int clones,
	int reorders,
	int isolates,
	struct inline_undo *undo)
{
	struct inline_piece whole;
	size_t units;
	layout_unit head;
	int line_content;
	struct wb_vector lines;
	const struct layout_line *line;
	const struct layout_fragment *last;
	struct inline_bidi_context bidi_context;
	const struct inline_bidi_context *bidi;
	unsigned char *bidi_store;
	int plaintext;
	layout_unit cursor;
	layout_unit x;
	layout_unit line_left;
	layout_unit line_width;
	layout_unit line_room;
	layout_unit below;
	layout_unit advance;
	layout_unit before;
	layout_unit band;
	layout_unit close;
	layout_unit avail;
	layout_unit run_width;
	size_t begin;
	size_t start;
	size_t index;
	size_t tailed;
	struct inline_float_walk walk;
	unsigned int rest;
	int opened;
	int retries;
	int wrap_lines;
	int wraps;
	int after_wrap;
	int moved;
	int error;

	/* A narrowing counts the lines of this making from the first paragraph. */
	if (box->balance != NULL) {
		memset(box->balance->lines, 0, sizeof(box->balance->lines));
		box->balance->paragraph = 0;
		box->balance->taken = 0;
	}

	/* The block's lines are made again from the start of its store; the lines it had are gone. */
	box->line_store.used = 0;
	box->lines = NULL;
	box->line_count = 0;
	box->empty_line_set = 0;

	/* Lines wrap unless the block's white-space forbids it, or it is vertical or a ruby's annotation laid out at its base's width. */
	wrap_lines = inline_wraps(box);
	if (box->vertical_inline || box->ruby_spread)
		wrap_lines = 0;

	/*
	 * The pieces of a right-to-left block, or of a horizontal left-to-right one with right-to-left text, know their
	 * bidirectional context in their paragraph (kept in the block's store, like its lines); their lines are reordered.
	 */
	bidi = NULL;
	if (count != 0 && reorders) {
		plaintext = inline_plaintext(box);
		bidi_store = inline_store_take(tree, box, (count + 1U) * (plaintext ? 3U : 2U), 0);
		if (bidi_store == NULL)
			return ENOMEM;
		bidi_context.base = inline_reorders(box) ? INLINE_BIDI_RIGHT : INLINE_BIDI_LEFT;
		bidi_context.bases = NULL;
		if (plaintext) {
			inline_paragraph_bases(pieces, count, bidi_store + 2U * (count + 1U));
			bidi_context.bases = bidi_store + 2U * (count + 1U);
		}
		inline_bidi_fill(pieces, count, bidi_context.base, bidi_context.bases, isolates, bidi_store, bidi_store + count + 1U);
		bidi_context.before = bidi_store;
		bidi_context.after = bidi_store + count + 1U;
		bidi_context.isolates = isolates;
		bidi = &bidi_context;
	}

	/* Walks the pieces, ending a line at a forced break or when the next word does not fit. */
	wb_vector_init(&lines, sizeof(struct layout_line));
	cursor = 0;
	begin = 0;
	start = 0;
	rest = 0;
	x = 0;
	opened = 0;
	line_content = 0;
	index = 0;
	band = 0;
	retries = 0;
	after_wrap = 0;
	tailed = SIZE_MAX;

	/* The floats of vertical lines all go to their sides at the top; the others as the lines meet them. */
	memset(&walk, 0, sizeof(walk));
	error = box->vertical_inline ? inline_place_floats(tree, box, floats, &walk, floats->count, cursor) : 0;
	if (error != 0) {
		wb_vector_release(&lines);
		return error;
	}
	inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
	while (index < count || start < count) {
		/* A line made again in another room measures its last mark anew. */
		if (index == start && tailed != SIZE_MAX && tailed >= start) {
			error = inline_line_untail(tree, pieces, &tailed);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
		}

		/* The floats before the piece go to their sides, or wait for the line's end; a line made again starts after those at its start. */
		error = inline_meet_floats(tree, box, pieces, start, index, floats, &walk, cursor, x, line_width, line_content, &moved);
		if (error != 0) {
			wb_vector_release(&lines);
			return error;
		}
		if (moved)
			inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
		if (index == start) {
			walk.mark_placed = walk.placed;
			walk.mark_seen = walk.seen;
			walk.mark_rects = tree->floats != NULL ? tree->floats->count : 0U;
		}

		/* The last line, when no piece is left. */
		if (index >= count) {
			before = cursor;
			error = inline_finish_line(tree, box, pieces, begin, start, count, rest, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 0);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
			if (retries < 3 && !inline_line_settled(tree, box, &lines, before, line_left, line_width)) {
				band = ((const struct layout_line *)lines.items)[lines.count - 1U].height;
				lines.count--;
				cursor = before;
				retries++;
				inline_floats_undo(tree, &walk);
				index = start;
				x = 0;
				opened = 0;
				line_content = 0;
				inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
				continue;
			}
			start = count;
			break;
		}

		/* Spaces at the start of a line are dropped (begin stays where the line began, before them). */
		if (pieces[index].space && index == start) {
			start++;
			index++;
			continue;
		}

		/* The first character of a line has none before it: an opening mark there takes the width the line's head gives it. */
		if (index == start) {
			error = inline_line_head(tree, pieces, start, count, after_wrap, undo);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
		}

		/*
		 * A line that starts inside boxes that repeat their borders and padding starts with their start sides; their end
		 * sides count against the room only where a word is cut between any two letters.
		 */
		close = 0;
		if (clones) {
			if (!opened) {
				x = inline_pen_add(x, inline_clone_width(pieces, start, 1));
				opened = 1;
			}
			if (inline_breaks_all(tree, &pieces[index]))
				close = inline_clone_width(pieces, index, 2);
		}

		/* A preserved tab reaches the next tab stop. */
		if (pieces[index].tab)
			pieces[index].width = inline_tab_width(tree, box, &pieces[index], line_left, line_width, x);

		/* The rooms beside a ruby's base take what the annotation reaches over off them. */
		inline_ruby_widths(pieces, start, index, count, line_content, line_width, &x);

		/* The tabs of the run that starts here are measured where they would be. */
		if ((wrap_lines && index == start) || (index > start && pieces[index].wrap_before))
			inline_run_tabs(tree, box, pieces, index, count, line_left, line_width, x);

		/* A closing mark that ends the run starting here is half wide where only that fits the run on the line. */
		if (wrap_lines && !pieces[index].space && !pieces[index].hangs && !pieces[index].tab &&
		    (index == start || pieces[index].wrap_before)) {
			avail = inline_pen_sub(line_width, inline_pen_add(x, close));
			error = inline_line_tail(tree, pieces, index, count, avail, undo, &tailed);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
		}

		/*
		 * A word wider than the room, at a line's start or inside a run that cannot break and
		 * that starts the line, where it may break anywhere, is cut where the room ends, and
		 * the rest of it starts the next line; a word that breaks between any two letters
		 * (break-all) is cut so wherever it is on the line.  Where no character of it fits
		 * after the content the line has, the line ends before it.
		 */
		if (wrap_lines && !pieces[index].space && !pieces[index].hangs && !pieces[index].tab &&
		    (int64_t)x + (int64_t)pieces[index].width + (int64_t)close > (int64_t)line_width &&
		    (index == start || !pieces[index].wrap_before || inline_breaks_all(tree, &pieces[index])) &&
		    inline_breaks_anywhere(tree, &pieces[index])) {
			whole = pieces[index];
			avail = inline_pen_sub(line_width, inline_pen_add(x, close));
			error = inline_split_point(tree, &whole, avail, !line_content, &units, &head);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}

			/* A front part that is all of it, or a character that is too wide for the room beside a float, is left to the rules below. */
			if (units < whole.length && !(head > avail && line_room < box->width && !line_content)) {
				before = cursor;
				if (units == 0) {
					/* A left edge that the run continues after goes to the next line with what follows it. */
					while (index > start && pieces[index - 1U].edge == 1)
						index--;
					error = inline_finish_line(tree, box, pieces, begin, start, index, rest, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 1);
				} else {
					pieces[index].length = units;
					pieces[index].width = head;
					pieces[index].hyphen = 0;
					if (whole.unit != SIZE_MAX)
						pieces[index].source_length = layout_text_source(whole.box, whole.unit + units, 1) - whole.source;
					error = inline_finish_line(tree, box, pieces, begin, start, index + 1U, rest | INLINE_LINE_CUT, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 1);
					pieces[index] = whole;
				}
				if (error != 0) {
					wb_vector_release(&lines);
					return error;
				}
				if (retries < 3 && !inline_line_settled(tree, box, &lines, before, line_left, line_width)) {
					band = ((const struct layout_line *)lines.items)[lines.count - 1U].height;
					lines.count--;
					cursor = before;
					retries++;
					inline_floats_undo(tree, &walk);
					index = start;
					x = 0;
					opened = 0;
					line_content = 0;
					inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
					continue;
				}

				/* The floats that waited go below the line; the rest of the word starts the next line. */
				error = inline_place_floats(tree, box, floats, &walk, walk.seen, cursor);
				if (error != 0) {
					wb_vector_release(&lines);
					return error;
				}

				/* The piece as it was is noted before the rest of the word is written over it, for the words to be kept. */
				if (undo != NULL)
					inline_undo_note(undo, index, &whole);
				pieces[index].text += units;
				pieces[index].length -= units;
				pieces[index].width = inline_pen_sub(pieces[index].width, head);
				/* The rest starts at a boundary between clusters, and is not yet known to head its line. */
				memset(&pieces[index].cluster, 0, sizeof(pieces[index].cluster));
				pieces[index].beside.head = 0U;
				if (whole.unit != SIZE_MAX) {
					pieces[index].unit += units;
					pieces[index].source = layout_text_source(whole.box, pieces[index].unit, 0);
					pieces[index].source_length = whole.source + whole.source_length - pieces[index].source;
				}
				begin = index;
				start = index;
				rest = units != 0 ? INLINE_LINE_REST : 0U;
				after_wrap = 1;
				x = 0;
				opened = 0;
				line_content = 0;
				band = 0;
				retries = 0;
				inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
				continue;
			}
		}

		/* A word that does not fit beside the floats at a line's start moves the line below the next one to end (a forced break fits anywhere). */
		if (wrap_lines && index == start && !pieces[index].forced_break &&
		    inline_run_width(pieces, index, count, line_width) > line_width && line_room < box->width &&
		    !inline_run_splits(tree, pieces, index, count, line_width)) {
			below = layout_below_float(tree, cursor);
			if (below > cursor) {
				cursor = below;
				band = 0;
				retries = 0;
				inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
				continue;
			}
		}

		/* A forced break ends the line with what came before it. */
		if (pieces[index].forced_break) {
			before = cursor;
			error = inline_finish_line(tree, box, pieces, begin, start, index, rest, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 0);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
			((struct layout_line *)lines.items)[lines.count - 1U].break_box = pieces[index].box;
			((struct layout_line *)lines.items)[lines.count - 1U].break_source = pieces[index].source;

			/* A line whose own height narrows the room beside shaped floats is made again in the room its height has. */
			if (retries < 3 && !inline_line_settled(tree, box, &lines, before, line_left, line_width)) {
				band = ((const struct layout_line *)lines.items)[lines.count - 1U].height;
				lines.count--;
				cursor = before;
				retries++;
				inline_floats_undo(tree, &walk);
				index = start;
				x = 0;
				opened = 0;
				line_content = 0;
				inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
				continue;
			}

			/* The floats that waited go below the line; a break that clears floats starts the next line below them. */
			error = inline_place_floats(tree, box, floats, &walk, walk.seen, cursor);
			if (error != 0) {
				wb_vector_release(&lines);
				return error;
			}
			if (pieces[index].box != NULL && pieces[index].box->kind == LAYOUT_LINE_BREAK &&
			    pieces[index].box->style->clear != CSS_FLOAT_NONE) {
				below = layout_clearance(tree, pieces[index].box->style->clear);
				if (below > cursor)
					cursor = below;
			}

			/* The next line starts after the break. */
			index++;
			begin = index;
			start = index;
			rest = 0;
			after_wrap = 0;
			x = 0;
			opened = 0;
			line_content = 0;
			band = 0;
			retries = 0;
			if (box->balance != NULL)
				box->balance->paragraph++;
			inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
			continue;
		}

		/*
		 * A word that overflows a line that has something ends the line
		 * before it, where lines may break before it, when the unbreakable
		 * run that starts with it does not fit (unless the run overflows at
		 * a word that break-all cuts to fill the line).
		 */
		wraps = 0;
		if (!box->vertical_inline && !box->ruby_spread && index > start &&
		    (!pieces[index].hangs || (pieces[index].hangs == INLINE_HANGS_IDEOGRAPHIC && pieces[index - 1U].space)))
			wraps = pieces[index].wrap_before;
		if (wraps && clones && inline_breaks_all(tree, &pieces[index]))
			close = inline_clone_width(pieces, inline_run_end(pieces, index, count, inline_pen_sub(line_width, x)), 2);
		if (wraps && !pieces[index].space) {
			avail = inline_pen_sub(line_width, inline_pen_add(x, close));
			run_width = inline_run_hyphenated(tree, pieces, index, count, avail);
			if ((int64_t)x + (int64_t)run_width + (int64_t)close > (int64_t)line_width &&
			    !inline_run_fills(tree, pieces, index, count, avail)) {
				before = cursor;
				error = inline_finish_line(tree, box, pieces, begin, start, index, rest, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 1);
				if (error != 0) {
					wb_vector_release(&lines);
					return error;
				}
				if (retries < 3 && !inline_line_settled(tree, box, &lines, before, line_left, line_width)) {
					band = ((const struct layout_line *)lines.items)[lines.count - 1U].height;
					lines.count--;
					cursor = before;
					retries++;
					inline_floats_undo(tree, &walk);
					index = start;
					x = 0;
					opened = 0;
					line_content = 0;
					inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
					continue;
				}

				/* The floats that waited go below the line; the next line starts with the word. */
				error = inline_place_floats(tree, box, floats, &walk, walk.seen, cursor);
				if (error != 0) {
					wb_vector_release(&lines);
					return error;
				}
				begin = index;
				start = index;
				rest = 0;
				after_wrap = 1;
				x = 0;
				opened = 0;
				line_content = 0;
				band = 0;
				retries = 0;
				inline_room(tree, box, cursor, band, lines.count == 0, &line_left, &line_width, &line_room);
				continue;
			}
		}

		/* The piece goes on the line. */
		x = inline_pen_add(x, pieces[index].width);
		if (!pieces[index].space && (pieces[index].edge == 0 || pieces[index].edge == LAYOUT_EDGE_RUBY))
			line_content = 1;
		index++;
	}

	/* An empty block with an inside list marker still makes a line for the marker. */
	if (lines.count == 0 && box->marker_length != 0 && box->style->list_style_inside) {
		error = inline_place_floats(tree, box, floats, &walk, floats->count, cursor);
		if (error != 0) {
			wb_vector_release(&lines);
			return error;
		}
		inline_room(tree, box, cursor, 0, 1, &line_left, &line_width, &line_room);
		error = inline_finish_line(tree, box, pieces, 0, 0, 0, 0, lone, bidi, &cursor, &lines, 1, line_left, line_width, clones, 0);
		if (error != 0) {
			wb_vector_release(&lines);
			return error;
		}
	}

	/* A word-break opportunity alone in a block, or after a trailing forced break, makes an empty line with its strut. */
	if ((lines.count == 0 || (count != 0 && pieces[count - 1U].forced_break)) &&
	    inline_has_trailing_wbr(lone, count)) {
		error = inline_place_floats(tree, box, floats, &walk, floats->count, cursor);
		if (error != 0) {
			wb_vector_release(&lines);
			return error;
		}
		inline_room(tree, box, cursor, 0, lines.count == 0, &line_left, &line_width, &line_room);
		error = inline_finish_line(tree, box, pieces, count, count, count, 0, lone, bidi, &cursor, &lines, lines.count == 0, line_left, line_width, clones, 0);
		if (error != 0) {
			wb_vector_release(&lines);
			return error;
		}
	}

	/* The floats left (those that waited, and those after the last piece) go below the last line. */
	error = inline_place_floats(tree, box, floats, &walk, floats->count, cursor);
	if (error != 0) {
		wb_vector_release(&lines);
		return error;
	}

	/* Moves the lines into the arena. */
	box->line_count = lines.count;
	box->lines = NULL;
	if (lines.count != 0) {
		box->lines = inline_store_take(tree, box, lines.count * sizeof(struct layout_line), 0);
		if (box->lines == NULL) {
			wb_vector_release(&lines);
			return ENOMEM;
		}

		/* Copies the lines out of the growing vector. */
		memcpy(box->lines, lines.items, lines.count * sizeof(struct layout_line));
	}

	/* The lines now live in the arena. */
	wb_vector_release(&lines);

	/* The room of an empty line after them, beside the floats there (not narrowed). */
	if (box->balance != NULL)
		box->balance->paragraph = INLINE_BALANCE_PARAGRAPHS;
	if (!box->vertical_inline) {
		inline_room(tree, box, cursor, 0, 0, &line_left, &line_width, &line_room);
		box->empty_line_left = line_left;
		box->empty_line_room = line_width;
		box->empty_line_set = 1;
	}

	/* Horizontal lines stack downwards; vertical lines take the longest inline advance. */
	box->height = cursor;
	if (box->vertical_inline) {
		box->height = 0;
		for (index = 0; index < box->line_count; index++) {
			line = &box->lines[index];
			if (line->fragment_count == 0)
				continue;
			last = &line->fragments[line->fragment_count - 1U];
			advance = last->x + last->width;
			if (advance > box->height)
				box->height = advance;
		}
	} else if (box->line_count != 0 && box->lines[box->line_count - 1U].ruby_under > box->padding[CSS_BOTTOM]) {
		/* An annotation under the last line is inside the block. */
		box->height += box->lines[box->line_count - 1U].ruby_under - box->padding[CSS_BOTTOM];
	}

	/* A line clamp around the block counts these lines, and may end the block's content at one of them. */
	error = inline_clamp(tree, box);
	if (error != 0)
		return error;

	/* text-box-trim takes the room under the text of the block's last formatted line. */
	inline_trim_end(tree, box);

	/* Succeeded: the lines are stored. */
	return 0;
}

/*
 * Makes one line of pieces [start, end).  begin is where the line began, before the spaces at its start that it drops.
 * cuts says whether the line starts with the rest of a word the line before it cut (INLINE_LINE_REST) and whether it
 * ends inside a word that the next line goes on with (INLINE_LINE_CUT).  The boxes that repeat their borders and padding
 * on each line (clones) get the edges that open them at the line's start and close them at its end, as pieces around the
 * line's own.  wrapped is set for a line that ends where the lines wrap (neither the last line nor one a forced break
 * ends), which justification stretches.
 */
static int
inline_finish_line(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct inline_piece *pieces,
	size_t begin,
	size_t start,
	size_t end,
	unsigned int cuts,
	const struct wb_vector *lone,
	const struct inline_bidi_context *bidi,
	layout_unit *cursor,
	struct wb_vector *lines,
	int first_line,
	layout_unit line_left,
	layout_unit line_width,
	int clones,
	int wrapped)
{
	const struct inline_lone *notes;
	struct inline_unseen unseen;
	struct layout_box **boxes;
	struct inline_piece *local;
	struct inline_piece edge;
	size_t opening;
	size_t closing;
	size_t used;
	size_t index;
	size_t low;
	size_t high;
	size_t first;
	size_t last;
	int error;

	/* A narrowed line is finished in the room it had before: its narrowing only chose where it ends. */
	if (box->balance != NULL) {
		line_width += box->balance->taken;
		if (inline_reorders(box))
			line_left -= box->balance->taken;
		if (box->balance->paragraph < INLINE_BALANCE_PARAGRAPHS)
			box->balance->lines[box->balance->paragraph]++;
	}

	/*
	 * The boxes the line holds the struts of without pieces: the empty ones
	 * after where it began up to the next line's first piece (those before
	 * where it began too, at the block's start or after a forced break), and
	 * the forced break that ends it.  A word cut across lines holds the boxes
	 * before it on its first line and those after it on its last.
	 */
	notes = lone->items;
	low = 0;
	high = lone->count;
	while (low < high) {
		index = low + (high - low) / 2U;
		if (notes[index].at < begin)
			low = index + 1U;
		else
			high = index;
	}
	first = low;
	while (first < lone->count && notes[first].at == begin && !notes[first].brk &&
	    ((cuts & INLINE_LINE_REST) != 0 || (begin != 0 && !pieces[begin - 1U].forced_break)))
		first++;
	for (last = first; last < lone->count && (notes[last].at < end || (notes[last].at == end && (cuts & INLINE_LINE_CUT) == 0)); last++)
		continue;
	unseen.lone = last > first ? notes + first : NULL;
	unseen.lone_count = last - first;

	/* Trailing spaces hang past the line and are dropped (the boxes around them stay on it). */
	unseen.hang_count = 0;
	while (end > start && (pieces[end - 1U].space || (pieces[end - 1U].hangs == INLINE_HANGS_SPACE && inline_narrowest(tree)))) {
		end--;
		unseen.hang_count++;
	}
	unseen.hang = pieces != NULL ? pieces + end : NULL;
	if (!clones || end == start)
		return inline_finish_pieces(tree, box, pieces, start, end, &unseen, bidi, start, end, cursor, lines, first_line, line_left, line_width, wrapped);
	opening = (size_t)inline_clone_edges(pieces, start, 1, NULL, 0);
	closing = (size_t)inline_clone_edges(pieces, end - 1U, 2, NULL, 0);
	if (opening == 0 && closing == 0)
		return inline_finish_pieces(tree, box, pieces, start, end, &unseen, bidi, start, end, cursor, lines, first_line, line_left, line_width, wrapped);

	/* The edges to add, and room for them and the line's pieces. */
	boxes = malloc((opening + closing) * sizeof(*boxes));
	local = malloc((opening + closing + (end - start)) * sizeof(*local));
	if (boxes == NULL || local == NULL) {
		free(boxes);
		free(local);
		return ENOMEM;
	}
	used = 0;

	/* The boxes opened come outermost first. */
	inline_clone_edges(pieces, start, 1, boxes, opening);
	for (index = opening; index > 0; index--) {
		memset(&edge, 0, sizeof(edge));
		edge.box = boxes[index - 1U];
		edge.width = inline_edge_width(edge.box, 1);
		edge.edge = 1;
		edge.unit = SIZE_MAX;
		layout_font_of(tree, edge.box->style, &edge.font);
		local[used++] = edge;
	}
	for (index = start; index < end; index++)
		local[used++] = pieces[index];

	/* The boxes closed come innermost first. */
	inline_clone_edges(pieces, end - 1U, 2, boxes, closing);
	for (index = 0; index < closing; index++) {
		memset(&edge, 0, sizeof(edge));
		edge.box = boxes[index];
		edge.width = inline_edge_width(edge.box, 2);
		edge.edge = 2;
		edge.unit = SIZE_MAX;
		layout_font_of(tree, edge.box->style, &edge.font);
		local[used++] = edge;
	}
	error = inline_finish_pieces(tree, box, local, 0, used, &unseen, bidi, start, end, cursor, lines, first_line, line_left, line_width, wrapped);
	free(boxes);
	free(local);
	return error;
}

/* Tells whether piece index is a collapsible trailing space dropped at the end of a line, even before closing inline edges. */
static int
inline_dropped_space(
	const struct layout_tree *tree,
	const struct inline_piece *pieces,
	size_t index,
	size_t trim_from)
{
	if (index < trim_from)
		return 0;
	if (pieces[index].space)
		return 1;
	if (pieces[index].hangs == INLINE_HANGS_SPACE && inline_narrowest(tree))
		return 1;

	/* Not a dropped trailing space. */
	return 0;
}

/*
 * Tells whether a justified line grows after a piece: after a space, and
 * after a piece whose last character or whose next piece's first character
 * (past the edges of inline boxes) is CJK.  The line's last piece does not
 * grow, nor does the gap before a space (the space grows) or after one.
 */
static int
inline_justify_gap(
	const struct inline_piece *pieces,
	size_t index,
	size_t end)
{
	const uint16_t *text;
	uint32_t code_point;
	size_t length;
	size_t next;

	/* A space grows (including a preserved space before trailing hanging spaces, or a ruby space between characters); an edge and a forced break do not. */
	if (pieces[index].space ||
	    (pieces[index].hangs && pieces[index].length == 1 && pieces[index].text != NULL && pieces[index].text[0] == 0x20U) ||
	    (pieces[index].ruby && pieces[index].text == inline_space && index + 1U < end))
		return 1;
	if (pieces[index].edge != 0 || pieces[index].forced_break)
		return 0;

	/* The next piece on the line past the edges, if any. */
	for (next = index + 1U; next < end; next++) {
		if (pieces[next].edge == 0 && !pieces[next].forced_break)
			break;
	}
	if (next == end)
		return 0;

	/* The piece's last character (an atomic piece has none). */
	text = pieces[index].text;
	length = pieces[index].length;
	if (text != NULL && length != 0) {
		code_point = text[length - 1U];
		if (length >= 2U && code_point >= 0xdc00U && code_point <= 0xdfffU && text[length - 2U] >= 0xd800U && text[length - 2U] <= 0xdbffU)
			wb_utf16_decode(text + length - 2U, 2U, &code_point);
		if (text_justifies_beside(code_point))
			return 1;
	}

	/* The next piece's first character. */
	if (pieces[next].space || pieces[next].text == NULL || pieces[next].length == 0)
		return 0;
	wb_utf16_decode(pieces[next].text, pieces[next].length, &code_point);
	return text_justifies_beside(code_point);
}

/*
 * Makes one line of pieces [start, end): its fragments, their vertical
 * alignment, the line's height, baseline and horizontal alignment, and
 * the places of the inline blocks on it.  bidi_start and bidi_end are where the
 * line's own pieces stand in the block's, for the bidirectional context.
 * A wrapped line of a justified block spreads the room it leaves over its
 * spaces and the gaps beside its CJK characters.
 */
static int
inline_finish_pieces(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct inline_piece *pieces,
	size_t start,
	size_t end,
	const struct inline_unseen *unseen,
	const struct inline_bidi_context *bidi,
	size_t bidi_start,
	size_t bidi_end,
	layout_unit *cursor,
	struct wb_vector *lines,
	int first_line,
	layout_unit line_left,
	layout_unit line_width,
	int wrapped)
{
	struct layout_line line;
	struct layout_fragment *fragment;
	struct inline_reach *reach;
	struct inline_reach strut;
	struct inline_align_node node_room[INLINE_ALIGN_ROOM];
	struct inline_align_node *nodes;
	struct text_metrics metrics;
	struct text_font font;
	struct text_glyph glyph;
	struct css_length saved_line_height;
	struct css_style *written;
	const struct layout_box *marker_owner;
	const struct layout_box *ruby;
	const struct css_style *marker_style;
	struct layout_marker_symbol symbol;
	int symbolic;
	layout_unit above;
	layout_unit below;
	layout_unit x;
	layout_unit aligned_width;
	layout_unit room;
	size_t count;
	size_t piece_count;
	size_t node_count;
	size_t index;
	size_t at;
	size_t gaps;
	size_t hang_piece;
	size_t measured;
	size_t measured_fragment;
	size_t hang_fragment;
	size_t trim_from;
	size_t hyphenated;
	layout_unit share;
	layout_unit grow;
	layout_unit shift;
	layout_unit hung;
	layout_unit limit;
	struct inline_ruby_column *columns;
	const struct layout_line *line_above;
	size_t column_count;
	size_t ruby_count;
	layout_unit ruby_over;
	layout_unit ruby_under;
	layout_unit ruby_share;
	layout_unit push;
	layout_unit marker_gap;
	layout_unit marker_left;
	layout_unit marker_right;
	int align;
	int apart;
	int rtl;
	layout_unit middle;
	layout_unit font_ascent;
	layout_unit font_descent;
	layout_unit unused;
	layout_unit over;
	layout_unit under;
	int trimmable;
	int has_marker;
	int marker_rtl;
	int central;
	int error;

	/* Trailing spaces hang past the line and are dropped (even before closing inline edges, and preserved ones in narrowest width). */
	while (end > start && (pieces[end - 1U].space || (pieces[end - 1U].hangs == INLINE_HANGS_SPACE && inline_narrowest(tree))))
		end--;
	trim_from = end;
	while (trim_from > start &&
	    (pieces[trim_from - 1U].space ||
	    (pieces[trim_from - 1U].hangs == INLINE_HANGS_SPACE && inline_narrowest(tree)) ||
	    pieces[trim_from - 1U].edge == 1 ||
	    pieces[trim_from - 1U].edge == 2))
		trim_from--;

	/* The strut: the block's own font and line height (the first line's are the ::first-line's). */
	inline_line_height(tree, first_line && box->first_line_style != NULL ? box->first_line_style : box->style, &above, &below);

	/* Whether its boxes line up by their middles, and how far above the baseline the middle of the strut's font is. */
	central = inline_central(box);
	middle = (above - below) / 2;
	if (central) {
		layout_strut(tree, first_line && box->first_line_style != NULL ? box->first_line_style : box->style, &font_ascent, &font_descent, &unused);
		middle = (font_ascent - font_descent) / 2;
	}

	/* Counts the fragments: every piece but the forced breaks and dropped trailing spaces. */
	memset(&line, 0, sizeof(line));
	line.central = -middle;
	count = 0;
	for (index = start; index < end; index++) {
		if (!pieces[index].forced_break && !inline_dropped_space(tree, pieces, index, trim_from))
			count++;
	}

	/* A list item's first line holds its marker too. */
	if (first_line)
		count++;

	/* Allocates the fragments of a line that has any. */
	reach = NULL;
	if (count != 0) {
		line.fragments = inline_store_take(tree, box, count * sizeof(struct layout_fragment), 1);
		if (line.fragments == NULL)
			return ENOMEM;

		/* And how far each reaches, which the alignment reads (the marker reaches nowhere). */
		reach = calloc(count, sizeof(*reach));
		if (reach == NULL)
			return ENOMEM;
	}

	/*
	 * Sets one fragment per piece along the line, and how far it reaches above and below its baseline.  The preserved
	 * white space that ends the line (past the edges of inline boxes) starts at piece hang_piece and fragment
	 * hang_fragment.
	 */
	x = 0;
	ruby_count = 0;
	hang_piece = end;
	hang_fragment = SIZE_MAX;
	measured = SIZE_MAX;
	measured_fragment = 0;

	/* A line that wraps after a soft hyphen shows a hyphen at the end of that word. */
	hyphenated = end;
	if (wrapped)
		hyphenated = inline_hyphen_piece(pieces, start, end);
	for (index = start; index < end; index++) {
		/* A forced break or a dropped trailing space before closing edges has no fragment. */
		if (pieces[index].forced_break || inline_dropped_space(tree, pieces, index, trim_from))
			continue;

		/* Preserved white space and edges may end the line; anything else ends the run of them. */
		if ((pieces[index].hangs && !inline_narrowest(tree)) || pieces[index].edge == 1 || pieces[index].edge == 2) {
			if (hang_fragment == SIZE_MAX) {
				hang_piece = index;
				hang_fragment = line.fragment_count;
			}
		} else {
			hang_piece = end;
			hang_fragment = SIZE_MAX;
		}

		/* The fragment's text, font and place. */
		fragment = &line.fragments[line.fragment_count];
		line.fragment_count++;
		fragment->box = pieces[index].box;
		fragment->text = pieces[index].text;
		fragment->length = pieces[index].length;
		fragment->font = pieces[index].font;
		fragment->color = pieces[index].box->style->paint_color;
		if (first_line && box->first_line_style != NULL && pieces[index].box->style->paint_color == box->style->paint_color)
			fragment->color = box->first_line_style->paint_color;
		fragment->underline = pieces[index].edge == 0 ? pieces[index].box->style->underline : 0;
		fragment->edge = pieces[index].edge;
		fragment->source = pieces[index].source;
		fragment->source_length = pieces[index].source_length;
		fragment->unit = pieces[index].unit;
		fragment->beside = pieces[index].beside;
		fragment->x = x;
		fragment->width = pieces[index].width;
		if (index == hyphenated) {
			/* The hyphen follows the word's text, so what comes after moves along with it. */
			fragment->width = inline_pen_add(fragment->width, pieces[index].hyphen);
			fragment->hyphen = 1;
		}

		/*
		 * A replaced box stands on the baseline: all of its margin box is above
		 * it, unless it is a control with text, whose text's baseline is the
		 * line's.
		 */
		if (pieces[index].replaced) {
			inline_replaced_extent(pieces[index].box, &fragment->ascent, &fragment->descent);

			/*
			 * In a vertical line of upright-or-mixed text the central baseline is
			 * the one that aligns: an atomic inline without a baseline is centered
			 * on the strut's middle.
			 */
			if (central &&
			    !pieces[index].box->has_baseline &&
			    pieces[index].box->control == DOM_CONTROL_NONE) {
				layout_unit whole;

				whole = fragment->ascent + fragment->descent;
				fragment->ascent = whole / 2 + middle;
				fragment->descent = whole - fragment->ascent;
			}
			reach[line.fragment_count - 1U].above = fragment->ascent;
			reach[line.fragment_count - 1U].below = fragment->descent;
			x = inline_pen_add(x, pieces[index].width);
			continue;
		}

		/*
		 * The room beside a ruby's base reaches nowhere: its annotation is placed when the line is aligned.  It does
		 * not keep the line up to the baseline either, where the ruby's own strut stops short of that.
		 */
		if (pieces[index].edge == LAYOUT_EDGE_RUBY_GAP || pieces[index].edge == LAYOUT_EDGE_RUBY) {
			ruby = pieces[index].box;
			if (pieces[index].edge == LAYOUT_EDGE_RUBY) {
				ruby_count++;
				ruby = ruby->parent;
			}
			inline_box_strut(tree, box, first_line ? box->first_line_style : NULL, ruby, &strut);
			if (strut.above < 0)
				reach[line.fragment_count - 1U].above = strut.above;
			if (strut.below < 0)
				reach[line.fragment_count - 1U].below = strut.below;
			x = inline_pen_add(x, pieces[index].width);
			continue;
		}

		/* A word of the same box and faces as the last one measured reaches as far (most lines are one box's words). */
		if (measured != SIZE_MAX && inline_pieces_alike(&pieces[measured], &pieces[index])) {
			fragment->ascent = line.fragments[measured_fragment].ascent;
			fragment->descent = line.fragments[measured_fragment].descent;
			reach[line.fragment_count - 1U] = reach[measured_fragment];
			x = inline_pen_add(x, fragment->width);
			continue;
		}
		measured = index;
		measured_fragment = line.fragment_count - 1U;

		/* The font's ascent and descent, which the painting places the glyphs by. */
		error = text_font_metrics(tree->text, &pieces[index].font, &metrics);
		if (error != 0) {
			free(reach);
			return error;
		}

		/* In layout units. */
		fragment->ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT;
		fragment->descent = (layout_unit)metrics.descent * LAYOUT_UNIT;

		/* The piece's line reaches above and below its baseline (the first line's inherited line height is the ::first-line's). */
		if (first_line && box->first_line_style != NULL &&
		    pieces[index].box->style->line_height.unit == box->style->line_height.unit &&
		    pieces[index].box->style->line_height.value == box->style->line_height.value) {
			written = layout_style_w(tree, pieces[index].box);
			if (written == NULL) {
				free(reach);
				return ENOMEM;
			}
			saved_line_height = written->line_height;
			written->line_height = box->first_line_style->line_height;
			inline_piece_extent(tree, &pieces[index], &reach[line.fragment_count - 1U].above, &reach[line.fragment_count - 1U].below);
			written->line_height = saved_line_height;
		} else {
			inline_piece_extent(tree, &pieces[index], &reach[line.fragment_count - 1U].above, &reach[line.fragment_count - 1U].below);
		}

		/* The next piece starts where this one ends. */
		x = inline_pen_add(x, fragment->width);
	}

	/* The pieces' fragments come before the marker's. */
	piece_count = line.fragment_count;
	has_marker = 0;
	marker_owner = NULL;
	marker_rtl = 0;
	marker_gap = 0;

	/* A list item's marker hangs outside its first line's start edge, using the list item's (or ::marker's) style. */
	if (first_line && box->marker_length != 0) {
		marker_owner = box;
		while (marker_owner != NULL && marker_owner->style->display != CSS_DISPLAY_LIST_ITEM)
			marker_owner = marker_owner->parent;
		if (marker_owner == NULL)
			marker_owner = box;
		marker_style = marker_owner->marker_style != NULL ? marker_owner->marker_style : marker_owner->style;
		has_marker = 1;
		if (!box->vertical_inline &&
		    box->physical_style == NULL &&
		    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    marker_owner->physical_style == NULL &&
		    marker_owner->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    marker_owner->style->direction == CSS_DIRECTION_RTL)
			marker_rtl = 1;
		fragment = &line.fragments[line.fragment_count];
		line.fragment_count++;
		layout_font_of(tree, marker_style, &font);
		fragment->box = box;
		fragment->text = box->marker;
		fragment->length = box->marker_length;
		fragment->font = font;
		fragment->color = marker_style->text_fill_set ? marker_style->text_fill_color : marker_style->paint_color;
		fragment->width = 0;

		/* The marker is as wide as its picture, or else its characters. */
		fragment->width = box->marker_picture_width;
		symbolic = layout_marker_symbol(tree, box, &font, &symbol);
		for (index = 0; index < box->marker_length && box->marker_picture_width == 0 && !symbolic; index++) {
			error = text_glyph(tree->text, &font, box->marker[index], 0, &glyph);
			if (error != 0) {
				free(reach);
				return error;
			}

			/* The character widens the marker. */
			fragment->width = layout_pen_advance(fragment->width, layout_glyph_advance(tree->text, box, &font, box->marker[index], &glyph));
		}

		/* It ends a space's width before the content's start edge. */
		error = text_glyph(tree->text, &font, 0x20U, 0, &glyph);
		if (error != 0) {
			free(reach);
			return error;
		}
		if (!box->marker_tight)
			marker_gap = layout_glyph_advance(tree->text, box, &font, 0x20U, &glyph);

		/* A bullet or a triangle has a shape and a room of its own. */
		if (symbolic) {
			fragment->width = symbol.width;
			marker_gap = symbol.gap;
		}

		/* Its right edge is that space before the content in left-to-right; RTL placement finishes once line alignment is known. */
		fragment->x = -inline_pen_add(fragment->width, marker_gap);

		/* An inside marker starts the line, and the content follows it. */
		if (box->style->list_style_inside) {
			layout_unit inside_shift;

			inside_shift = inline_pen_add(fragment->width, marker_gap);
			if (!marker_rtl) {
				for (index = 0; index < piece_count; index++)
					line.fragments[index].x = inline_pen_add(line.fragments[index].x, inside_shift);
				fragment->x = 0;
			} else {
				fragment->x = inline_pen_add(x, marker_gap);
			}
			x = inline_pen_add(x, inside_shift);
		}

		/* The font's ascent and descent, which the painting places the glyphs by. */
		error = text_font_metrics(tree->text, &font, &metrics);
		if (error != 0) {
			free(reach);
			return error;
		}

		/* In layout units. */
		fragment->ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT;
		fragment->descent = (layout_unit)metrics.descent * LAYOUT_UNIT;

		/* A picture stands on the baseline. */
		if (box->marker_picture_width != 0) {
			fragment->ascent = box->marker_picture_height;
			fragment->descent = 0;
		}
	}

	/*
	 * Measure the preserved white space that ends the line so justification distributes the room left before it,
	 * and trimming then clamps any hanging white space past the line's end.
	 */
	hung = 0;
	if (hang_fragment != SIZE_MAX) {
		for (index = hang_fragment; index < piece_count; index++) {
			if (line.fragments[index].edge == 0)
				hung = inline_pen_add(hung, line.fragments[index].width);
		}
	}

	/* What this line is aligned by; a line no wrap ends is a last line, which text-align-last may align. */
	rtl = inline_line_rtl(box, bidi, bidi_start);
	align = css_text_align_value(box->style, !wrapped);
	if (align == CSS_TEXT_ALIGN_START)
		align = rtl ? CSS_TEXT_ALIGN_RIGHT : CSS_TEXT_ALIGN_LEFT;
	else if (align == CSS_TEXT_ALIGN_END)
		align = rtl ? CSS_TEXT_ALIGN_LEFT : CSS_TEXT_ALIGN_RIGHT;

	/*
	 * A justified line (a wrapped one of a justified block, or a last one that text-align-last justifies) fills its
	 * room: its spaces and the gaps beside its CJK characters share what is left, the first ones a unit more where it
	 * does not divide evenly, and what follows each moves along by its growth.  The preserved white space that ends
	 * the line does not grow, nor does a line measured for its natural width.
	 */
	gaps = 0;
	if (align == CSS_TEXT_ALIGN_JUSTIFY && !box->vertical_inline && line_width < LAYOUT_MEASURE_ROOM / 2 &&
	    line_width > inline_pen_sub(x, hung)) {
		for (index = start; index < hang_piece; index++) {
			if (!inline_dropped_space(tree, pieces, index, trim_from))
				gaps += (size_t)inline_justify_gap(pieces, index, hang_piece);
		}
	}

	/* A ruby's annotation narrower than its base spreads its characters over it. */
	ruby_share = 0;
	if (box->ruby_spread && line_width > inline_pen_sub(x, hung)) {
		for (index = start; index < hang_piece; index++) {
			if (!inline_dropped_space(tree, pieces, index, trim_from))
				gaps += (size_t)inline_justify_gap(pieces, index, hang_piece);
		}
		ruby_share = layout_ruby_share(box->style->ruby_align, gaps, inline_pen_sub(line_width, inline_pen_sub(x, hung)), layout_from_px(box->style->font_size));
		if (ruby_share == 0)
			gaps = 0;
	}
	if (gaps != 0) {
		room = inline_pen_sub(line_width, inline_pen_sub(x, hung));
		if (box->ruby_spread)
			room = ruby_share * (layout_unit)gaps;
		share = room / (layout_unit)gaps;
		room -= share * (layout_unit)gaps;
		shift = 0;
		at = 0;
		for (index = start; index < end && at < piece_count; index++) {
			if (pieces[index].forced_break || inline_dropped_space(tree, pieces, index, trim_from))
				continue;
			line.fragments[at].x = inline_pen_add(line.fragments[at].x, shift);
			if (index < hang_piece && inline_justify_gap(pieces, index, hang_piece)) {
				grow = share;
				if (room > 0) {
					grow++;
					room--;
				}
				line.fragments[at].width = inline_pen_add(line.fragments[at].width, grow);
				shift = inline_pen_add(shift, grow);
			}
			at++;
		}
		x = inline_pen_add(x, shift);
	}

	/*
	 * The preserved white space that ends the line hangs where it does not fit: it reaches no further than the line's
	 * end, or than the content before it where that overflows, so that it neither overflows nor moves the alignment.
	 * On a line aligned to its center or its end all of it hangs, but for the preserved spaces of a last line.
	 */
	if (hang_fragment != SIZE_MAX) {
		limit = inline_pen_sub(x, hung);
		apart = align == CSS_TEXT_ALIGN_CENTER || (align == CSS_TEXT_ALIGN_RIGHT && !rtl);
		if (!wrapped && box->style->white_space == CSS_WHITE_SPACE_PRE_WRAP)
			apart = 0;
		if (limit < line_width && (!apart || line_width >= LAYOUT_MEASURE_ROOM / 2))
			limit = line_width;
		if (x > limit) {
			shift = inline_pen_sub(x, limit);
			for (index = piece_count; index > hang_fragment && shift > 0; index--) {
				fragment = &line.fragments[index - 1U];
				if (fragment->edge != 0)
					continue;
				grow = fragment->width < shift ? fragment->width : shift;
				fragment->width = inline_pen_sub(fragment->width, grow);
				fragment->hang = grow;
				shift = inline_pen_sub(shift, grow);
			}
			for (index = hang_fragment + 1U; index < piece_count; index++)
				line.fragments[index].x = inline_pen_add(line.fragments[index - 1U].x, line.fragments[index - 1U].width);
			x = limit;
		}
	}

	/* vertical-align places the pieces, and the line grows to hold them over the strut. */
	error = inline_align(tree, box, first_line ? box->first_line_style : NULL, &line, reach, piece_count, unseen, &above, &below, node_room, &nodes, &node_count);
	free(reach);
	if (error != 0)
		return error;

	/* The line holds a marker's picture over its baseline too. */
	if (has_marker && box->marker_picture_width != 0 && box->marker_picture_height > above)
		above = box->marker_picture_height;

	/* The ruby annotations are laid out at the width their bases have on the line, and stacked over and under them. */
	columns = NULL;
	column_count = 0;
	ruby_over = 0;
	ruby_under = 0;
	if (ruby_count != 0 && !box->vertical_inline) {
		error = inline_ruby_stack(tree, box, pieces, start, end, first_line, &line, &columns, &column_count, &ruby_over, &ruby_under);
		if (error != 0) {
			if (nodes != node_room)
				free(nodes);
			return error;
		}
	}

	/* Emphasis marks reach past the text too, and are given the room annotations are. */
	if (!box->vertical_inline) {
		error = layout_emphasis_line_reach(tree, first_line ? box : NULL, &line, &ruby_over, &ruby_under);
		if (error != 0) {
			if (nodes != node_room)
				free(nodes);
			free(columns);
			return error;
		}
	}

	/* The pieces of a line with a bidirectional context stand in the order the algorithm gives them, and each box's edges at their sides. */
	if (bidi != NULL)
		inline_reorder(&line, piece_count, bidi, bidi_start, bidi_end);
	inline_place_edges(&line, piece_count, bidi != NULL);

	/* The inline boxes with a background, borders or padding take their share of the line. */
	error = inline_decorations(tree, box, &line, piece_count, nodes, node_count);
	if (nodes != node_room)
		free(nodes);
	if (error != 0) {
		free(columns);
		return error;
	}

	/* Aligns the line in the room the floats leave it: start and end are the right and the left in a right-to-left block. */
	aligned_width = x;
	if (aligned_width < 0)
		aligned_width = 0;
	room = inline_pen_sub(line_width, aligned_width);
	line.left = line_left;

	/* A justified line stands at its start, which one with nothing to grow keeps. */
	if (align == CSS_TEXT_ALIGN_JUSTIFY) {
		align = CSS_TEXT_ALIGN_LEFT;
		if (rtl)
			align = CSS_TEXT_ALIGN_RIGHT;
	}

	/* A ruby's annotation has the room it did not spread half at each side. */
	if (box->ruby_spread && box->style->ruby_align != CSS_RUBY_ALIGN_START)
		align = CSS_TEXT_ALIGN_CENTER;

	/* A line too long for its room starts at its start edge and overflows its end edge, whatever its alignment. */
	if (room < 0) {
		align = CSS_TEXT_ALIGN_LEFT;
		if (rtl)
			align = CSS_TEXT_ALIGN_RIGHT;
	}

	/* The room goes half to each side, or all to the left (a right-to-left line too long for it overflows to the left). */
	if (room > 0 && align == CSS_TEXT_ALIGN_CENTER)
		line.left = inline_pen_add(line_left, room / 2);
	if (align == CSS_TEXT_ALIGN_RIGHT)
		line.left = inline_pen_add(line_left, room);

	/* An outside marker hangs from the edge of the box, or of a float beside the whole item, whatever the item's own floats and the content's alignment and indent. */
	marker_left = 0;
	marker_right = box->width;
	if (has_marker && !box->style->list_style_inside)
		layout_marker_room(tree, marker_owner->floats_before, *cursor, box->width, &marker_left, &marker_right);
	if (has_marker && !marker_rtl && !box->style->list_style_inside) {
		fragment = &line.fragments[piece_count];
		fragment->x = inline_pen_add(fragment->x, inline_pen_sub(marker_left, line.left));
	}

	/* Places a horizontal right-to-left marker on the right side: at the line's right end when inside, or outside the box's right edge when outside. */
	if (has_marker && marker_rtl) {
		if (box->style->list_style_inside)
			line.fragments[piece_count].x = inline_pen_sub(x, line.fragments[piece_count].width);
		else
			line.fragments[piece_count].x = inline_pen_sub(inline_pen_add(marker_right, marker_gap), line.left);
	}

	/* A line that runs past its end edge in a block with text-overflow: ellipsis is marked for painting. */
	error = inline_mark_ellipsis(tree, box, &line, first_line, x, line_left, line_width);
	if (error != 0) {
		free(columns);
		return error;
	}

	/* The last line a line clamp counts here keeps what it was made with, for its ellipsis (a line made again writes over it). */
	if (tree->clamp != NULL && tree->clamp->left > 0 && lines->count + 1U == (size_t)tree->clamp->left) {
		tree->clamp->content = x;
		tree->clamp->line_left = line_left;
		tree->clamp->line_width = line_width;
		tree->clamp->first_line = first_line;
	}

	/* Stacks the line under the ones before, clear of the ruby annotations between them. */
	line.height = above + below;
	line.baseline = above;
	line.central += above;
	push = 0;
	line_above = NULL;
	if (lines->count != 0)
		line_above = wb_vector_at(lines, lines->count - 1U);
	if (!box->vertical_inline && !box->ruby_text) {
		/* The line above is measured by the ::first-line style when it is the block's first. */
		error = inline_ruby_push(tree, box, &line, line_above, lines->count == 1 ? box : NULL, *cursor, ruby_over, &push);
		if (error != 0) {
			free(columns);
			return error;
		}
	}

	/* What an annotation under the line reaches past its bottom, which a small line height puts above the baseline. */
	line.ruby_under = 0;
	if (ruby_under > 0 && ruby_under > below)
		line.ruby_under = ruby_under - below;
	line.y = *cursor + push;

	/*
	 * text-box-trim takes the room over the text of the block's first formatted line (css-inline-3): the line moves up
	 * by it, with no room kept for what stands over it, and the lines after it follow.
	 */
	trimmable = inline_trimmable(box);
	if (lines->count == 0 && (box->trim & CSS_TEXT_BOX_TRIM_START) != 0 && trimmable) {
		inline_trim_edges(tree, first_line && box->first_line_style != NULL ? box->first_line_style : box->style, box->style->text_box_edge, &over, &under);
		line.y = *cursor - (above - over);
	}
	*cursor = line.y + line.height;

	/* The inline blocks on the line now know where they are, and the annotations. */
	inline_place_atomics(box, &line);
	inline_ruby_place(&line, columns, column_count);
	free(columns);

	/* Adds it. */
	error = wb_vector_push(lines, &line);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the line is made. */
	return 0;
}

/*
 * Finds the ruby annotations of a line from its pieces [start, end) and stacks them over and under it.
 * Gives the list (the caller's to free, NULL after an error) and how far they reach over and under its baseline.
 */
static int
inline_ruby_stack(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct inline_piece *pieces,
	size_t start,
	size_t end,
	int first_line,
	const struct layout_line *line,
	struct inline_ruby_column **columns,
	size_t *count,
	layout_unit *over,
	layout_unit *under)
{
	int error;

	/* The columns of the line, each laid out. */
	error = inline_ruby_columns(tree, box, pieces, start, end, line, columns, count);
	if (error != 0) {
		free(*columns);
		*columns = NULL;
		return error;
	}

	/* Their baselines. */
	error = inline_ruby_levels(tree, first_line ? box : NULL, line, *columns, *count, over, under);
	if (error != 0) {
		free(*columns);
		*columns = NULL;
		return error;
	}

	/* Succeeded: the annotations are stacked. */
	return 0;
}

/*
 * Finds the ruby annotations of a line from its pieces [start, end), whose fragments stand in the order of the pieces:
 * each is laid out at the width of its base with the rooms beside it, and what it covers beside them.  An annotation
 * inside another's base comes before it.  The list is the caller's to free, whatever is returned.
 */
static int
inline_ruby_columns(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct inline_piece *pieces,
	size_t start,
	size_t end,
	const struct layout_line *line,
	struct inline_ruby_column **columns,
	size_t *count)
{
	struct inline_ruby_column *column;
	size_t *open;
	size_t depth;
	size_t index;
	size_t own;
	size_t at;
	int error;

	/* Room for as many as there are fragments. */
	*count = 0;
	*columns = calloc(line->fragment_count, sizeof(**columns));
	if (*columns == NULL)
		return ENOMEM;

	/* And for where each base being walked began (fragment, then piece). */
	open = malloc(line->fragment_count * 2U * sizeof(*open));
	if (open == NULL)
		return ENOMEM;

	/* Each base ends at its annotation. */
	depth = 0;
	at = 0;
	error = 0;
	for (index = start; index < end && error == 0; index++) {
		if (pieces[index].forced_break)
			continue;

		/* A room before a base opens a column; the piece after the base closes it. */
		if (pieces[index].edge == LAYOUT_EDGE_RUBY_GAP && pieces[index].ruby) {
			open[depth * 2U] = at;
			open[depth * 2U + 1U] = index;
			depth++;
		} else if (pieces[index].edge == LAYOUT_EDGE_RUBY && depth != 0) {
			depth--;
			own = *count;
			column = &(*columns)[own];
			(*count)++;
			inline_ruby_column(pieces, line, open[depth * 2U], open[depth * 2U + 1U], at, index, column);

			/* The columns listed just before it whose bases began inside its own are held by it. */
			column->first = own;
			while (column->first != 0 && (*columns)[column->first - 1U].gap > column->gap) {
				(*columns)[column->first - 1U].parent = own;
				column->first = (*columns)[column->first - 1U].first;
			}

			/* A measurement needs no annotation laid out: its line is as wide without. */
			if (tree->measuring == 0)
				error = layout_ruby_text(tree, column->text, box->width, column->span);
		}
		at++;
	}

	/* The stack of bases is done with. */
	free(open);
	if (error != 0)
		return error;

	/* Succeeded: the columns are listed. */
	return 0;
}

/* Describes the column whose room before the base is fragment gap (piece gap_piece) and whose piece after it is fragment slot (piece slot_piece). */
static void
inline_ruby_column(
	const struct inline_piece *pieces,
	const struct layout_line *line,
	size_t gap,
	size_t gap_piece,
	size_t slot,
	size_t slot_piece,
	struct inline_ruby_column *column)
{
	const struct layout_fragment *first;
	const struct layout_fragment *last;

	/* The fragments around the base and the annotation's box. */
	column->gap = gap;
	column->slot = slot;
	column->text = pieces[slot_piece].box;

	/* What the annotation reaches over beside them. */
	column->over_start = pieces[gap_piece].ruby_width - pieces[gap_piece].width;
	column->over_end = pieces[slot_piece].ruby_width - pieces[slot_piece].width;

	/* The annotation is as wide as the base with its rooms and what it reaches over. */
	first = &line->fragments[gap];
	last = &line->fragments[slot];
	column->span = last->x + last->width - first->x + column->over_start + column->over_end;
}

/*
 * Stacks a line's annotations: those whose bases hold as many annotations deep share a baseline over (and one under)
 * the em boxes of what is in all their bases.  Reports how far they reach over and under the line's baseline (0 when
 * there is none on that side).
 */
static int
inline_ruby_levels(
	struct layout_tree *tree,
	const struct layout_box *first_line_block,
	const struct layout_line *line,
	struct inline_ruby_column *columns,
	size_t count,
	layout_unit *over,
	layout_unit *under)
{
	size_t levels;
	size_t level;
	int side;
	int error;

	/* What each base holds, and how deep it is. */
	error = inline_ruby_bases(tree, first_line_block, line, columns, count, &levels);
	if (error != 0)
		return error;

	/* The deepest first: each side's annotations of one level share a baseline. */
	for (level = 0; level < levels; level++) {
		for (side = CSS_RUBY_POSITION_OVER; side <= CSS_RUBY_POSITION_UNDER; side++) {
			error = inline_ruby_level(tree, columns, count, level, side, over, under);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: every annotation knows its baseline. */
	return 0;
}

/*
 * Finds what each column's base holds of its own (the em boxes over and under the baseline) and its level: one more
 * than the deepest annotation inside it (those come before it).  Gives how many levels there are.
 */
static int
inline_ruby_bases(
	struct layout_tree *tree,
	const struct layout_box *first_line_block,
	const struct layout_line *line,
	struct inline_ruby_column *columns,
	size_t count,
	size_t *levels)
{
	const struct layout_fragment *fragment;
	struct inline_ruby_column *column;
	size_t index;
	int found;
	int error;

	/* Each column in turn. */
	*levels = 0;
	for (index = 0; index < count; index++) {
		column = &columns[index];

		/* The em boxes of what is in its base. */
		error = layout_ruby_line_em(tree, first_line_block, line, column->gap + 1U, column->slot, &found, &column->base_over, &column->base_under);
		if (error != 0)
			return error;

		/* Those inside it, listed before, have raised its level; it raises that of the one that holds it. */
		if (column->level + 1U > *levels)
			*levels = column->level + 1U;
		if (column->parent != 0 && columns[column->parent].level <= column->level)
			columns[column->parent].level = column->level + 1U;

		/* An empty base is as tall as its ruby's line. */
		column->empty = !found;
		if (!found) {
			fragment = &line->fragments[column->gap];
			inline_line_height(tree, fragment->box->style, &column->base_over, &column->base_under);
			column->base_over -= fragment->shift;
			column->base_under += fragment->shift;
		}
	}

	/* Succeeded: the bases are measured. */
	return 0;
}

/* Puts the annotations of one level and one side on their shared baseline, and reports how far they reach. */
static int
inline_ruby_level(
	struct layout_tree *tree,
	struct inline_ruby_column *columns,
	size_t count,
	size_t level,
	int side,
	layout_unit *over,
	layout_unit *under)
{
	struct inline_ruby_column *column;
	layout_unit base;
	layout_unit edge;
	layout_unit em_over;
	layout_unit em_under;
	size_t index;
	int any;
	int empty;
	int error;

	/* The furthest of the bases' edges and of the annotations' em boxes. */
	any = 0;
	empty = 0;
	edge = 0;
	em_over = 0;
	em_under = 0;
	for (index = 0; index < count; index++) {
		column = &columns[index];
		if (column->level != level || column->text->style->ruby_position != side)
			continue;

		/* How far this annotation reaches from its baseline. */
		error = layout_ruby_text_extent(tree, column->text, &column->over, &column->under);
		if (error != 0)
			return error;

		/* The base's edge on this side; an empty base counts only among empty ones. */
		base = column->base_under;
		if (side == CSS_RUBY_POSITION_OVER)
			base = column->base_over;
		if (!any || (column->empty == empty && base > edge) || (empty && !column->empty)) {
			edge = base;
			empty = column->empty;
		}

		/* The annotations' em boxes. */
		if (!any || column->over > em_over)
			em_over = column->over;
		if (!any || column->under > em_under)
			em_under = column->under;
		any = 1;
	}

	/* A level with nothing on this side. */
	if (!any)
		return 0;

	/* The baseline, and what the annotations add to the bases around them. */
	for (index = 0; index < count; index++) {
		column = &columns[index];
		if (column->level != level || column->text->style->ruby_position != side)
			continue;

		/* Over the base, or under it. */
		column->baseline = -(edge + em_over);
		if (side == CSS_RUBY_POSITION_OVER)
			column->baseline = edge + em_under;
		inline_ruby_grow(columns, index, side, over, under);
	}

	/* Succeeded: the level is placed. */
	return 0;
}

/*
 * Widens how far the line's annotations reach on a side, and the bases that hold the one at index, by where that one
 * stands.
 */
static void
inline_ruby_grow(
	struct inline_ruby_column *columns,
	size_t index,
	int side,
	layout_unit *over,
	layout_unit *under)
{
	const struct inline_ruby_column *column;
	layout_unit up;
	layout_unit down;
	size_t at;

	/* How far it reaches from the line's baseline. */
	column = &columns[index];
	up = column->baseline + column->over;
	down = column->under - column->baseline;
	if (side == CSS_RUBY_POSITION_OVER && up > *over)
		*over = up;
	if (side == CSS_RUBY_POSITION_UNDER && down > *under)
		*under = down;

	/* Every base around it holds it. */
	for (at = column->parent; at != 0; at = columns[at].parent) {
		if (side == CSS_RUBY_POSITION_OVER && up > columns[at].base_over)
			columns[at].base_over = up;
		if (side == CSS_RUBY_POSITION_UNDER && down > columns[at].base_under)
			columns[at].base_under = down;
	}
}

/*
 * Finds how far a line moves down for the ruby annotations between it and what is above it: those over it that reach
 * past its top (over, above its baseline) into more than the room the line above leaves under its text, or the
 * block's padding leaves over the first line, and those under the line above that reach past its bottom into more
 * than the room this line leaves over its own text.
 */
static int
inline_ruby_push(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct layout_line *line,
	const struct layout_line *above,
	const struct layout_box *above_first_line,
	layout_unit cursor,
	layout_unit over,
	layout_unit *push)
{
	layout_unit room;
	layout_unit past;
	layout_unit top;
	layout_unit bottom;
	layout_unit reach;
	int owns;
	int found;
	int error;

	/* What is over the line past its top (nothing without an annotation, even when a small line height puts the top under the baseline). */
	*push = 0;
	past = 0;
	if (over > 0 && over > line->baseline)
		past = over - line->baseline;

	/* Nothing is over this line, and nothing under the line above. */
	if (past == 0 && (above == NULL || above->ruby_under <= 0))
		return 0;

	/* The room over the line: under the text of the line above, or the block's own over its first line. */
	room = box->padding[CSS_TOP];

	/* The margin over a block in a flow is room too, when no border is between. */
	owns = layout_owns_context(box);
	if (box->border[CSS_TOP] == 0 && box->margin[CSS_TOP] > 0 && !owns)
		room += box->margin[CSS_TOP];
	if (above != NULL) {
		error = inline_ruby_room_under(tree, box, above, above_first_line, cursor, &room);
		if (error != 0)
			return error;
	}
	if (room < 0)
		room = 0;

	/* What the room does not take moves the line down. */
	if (past > room)
		*push = past - room;

	/* The room this line leaves over its text, for the annotations under the line above. */
	if (above == NULL || above->ruby_under <= 0)
		return 0;
	error = layout_ruby_line_em(tree, NULL, line, 0, line->fragment_count, &found, &reach, &bottom);
	if (error != 0)
		return error;
	top = over;
	if (found && reach > top)
		top = reach;
	room = line->baseline - top;
	if (room < 0)
		room = 0;
	if (above->ruby_under > room)
		*push += above->ruby_under - room;

	/* Succeeded: the push is known. */
	return 0;
}

/* Gives the room under the text of the line above, the gap from it to the cursor included (0 when an annotation is under it). */
static int
inline_ruby_room_under(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct layout_line *above,
	const struct layout_box *above_first_line,
	layout_unit cursor,
	layout_unit *room)
{
	struct layout_fragment strut;
	layout_unit up;
	layout_unit down;
	layout_unit bottom;
	layout_unit least;
	int found;
	int error;

	/* How far the line above's text reaches under its baseline. */
	error = layout_ruby_line_em(tree, above_first_line, above, 0, above->fragment_count, &found, &up, &bottom);
	if (error != 0)
		return error;

	/* The block's own font. */
	memset(&strut, 0, sizeof(strut));
	strut.edge = 1;
	layout_font_of(tree, box->style, &strut.font);
	error = layout_ruby_em(tree, &strut, &up, &down);
	if (error != 0)
		return error;

	/* One of no text has the room that font leaves. */
	if (!found)
		bottom = down;

	/*
	 * Text raised off the baseline leaves no more than the baseline does: the middle of the font in a vertical line of
	 * upright-or-mixed text.
	 */
	least = 0;
	if (box->physical_style != NULL && box->physical_style->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
	    box->physical_style->writing_sideways == 0 && box->style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS)
		least = (down - up) / 2;
	if (bottom < least)
		bottom = least;

	/* What is under the text, unless an annotation is there, and the gap below the line. */
	*room = above->height - above->baseline - bottom;
	if (above->ruby_under > 0)
		*room = 0;
	*room += cursor - above->y - above->height;

	/* Succeeded: the room is known. */
	return 0;
}

/* Places the annotations of a stacked line: each on its baseline, over its base and the rooms beside it. */
static void
inline_ruby_place(
	const struct layout_line *line,
	const struct inline_ruby_column *columns,
	size_t count)
{
	const struct layout_fragment *slot;
	struct layout_box *text;
	layout_unit x;
	layout_unit baseline;
	size_t index;
	size_t at;

	/* Each annotation. */
	for (index = 0; index < count; index++) {
		/* The fragment after the base stands where it was listed, unless the bidirectional order moved it: then it is found. */
		text = columns[index].text;
		at = columns[index].slot;
		if (at >= line->fragment_count || line->fragments[at].box != text) {
			for (at = 0; at < line->fragment_count && line->fragments[at].box != text; at++)
				continue;
		}
		if (at == line->fragment_count)
			continue;

		/* The annotation is at that fragment's left in a right-to-left run. */
		slot = &line->fragments[at];

		/* It ends where that fragment ends with what it reaches over, or in a right-to-left run starts there. */
		if ((slot->level & 1U) != 0)
			x = slot->x - columns[index].over_end;
		else
			x = slot->x + slot->width + columns[index].over_end - columns[index].span;
		text->x = line->left + x + text->margin[CSS_LEFT];

		/* Its text's baseline is where the stacking put it. */
		baseline = layout_ruby_baseline(text);
		text->y = line->y + line->baseline - columns[index].baseline - baseline;
	}
}

/*
 * Marks a line whose content runs past its inline-end edge when its block
 * ends such lines with an ellipsis (text-overflow: ellipsis on a clipping
 * block container; an anonymous block takes it from its parent, unless that
 * is a flex or grid container).  x is the width of the line's content.  Only
 * horizontal, left-to-right lines are marked.  The layout is not changed:
 * the line keeps its full width, and painting hides what is past the edge.
 */
static int
inline_mark_ellipsis(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_line *line,
	int first_line,
	layout_unit x,
	layout_unit line_left,
	layout_unit line_width)
{
	const struct layout_box *owner;
	unsigned clip_axes;
	int error;

	/* The block whose text-overflow and overflow say whether the line ends with an ellipsis. */
	owner = box;
	if (box->kind == LAYOUT_ANONYMOUS_BLOCK && box->parent != NULL &&
	    box->parent->style->display != CSS_DISPLAY_FLEX && box->parent->style->display != CSS_DISPLAY_INLINE_FLEX &&
	    box->parent->style->display != CSS_DISPLAY_GRID && box->parent->style->display != CSS_DISPLAY_INLINE_GRID)
		owner = box->parent;

	/* Finds which axes the owning block clips, including paint containment. */
	clip_axes = layout_clip_axes(owner);

	/* Nothing to mark unless the line overflows a clipping block that asks for it, in a left-to-right horizontal line. */
	if (owner->style->text_overflow != CSS_TEXT_OVERFLOW_ELLIPSIS || (clip_axes & LAYOUT_CLIP_X) == 0U)
		return 0;
	if (box->vertical_inline || box->physical_style != NULL || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (box->style->direction != CSS_DIRECTION_LTR || x <= line_width)
		return 0;

	/* The ellipsis, at the end edge. */
	error = inline_set_ellipsis(tree, box, line, first_line, line_left, line_width);
	return error;
}

/* Writes the ellipsis of a line that ends with one: its font, width, colour and the edge the content stops at. */
static int
inline_set_ellipsis(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_line *line,
	int first_line,
	layout_unit line_left,
	layout_unit line_width)
{
	const struct css_style *style;
	struct text_glyph glyph;
	int error;

	/* The ellipsis is drawn in the block's own font and colour (the first line's are the ::first-line's). */
	style = first_line && box->first_line_style != NULL ? box->first_line_style : box->style;
	layout_font_of(tree, style, &line->ellipsis_font);
	error = text_glyph(tree->text, &line->ellipsis_font, 0x2026U, 0, &glyph);
	if (error != 0)
		return error;
	line->ellipsis_width = (layout_unit)glyph.advance_units;
	line->ellipsis_color = style->paint_color;

	/* A right-to-left line ends at its left, where the room's left side is. */
	if (box->style->direction == CSS_DIRECTION_RTL) {
		line->ellipsis_edge = line_left - line->left;
		line->ellipsis = LAYOUT_ELLIPSIS_LEFT;
		return 0;
	}

	/* An overflowing left-to-right line starts at the line's left, so its end edge is the room's right side. */
	line->ellipsis_edge = line_left + line_width - line->left;
	line->ellipsis = LAYOUT_ELLIPSIS_RIGHT;
	return 0;
}

/*
 * Counts a block's lines for the line clamp around it, and ends the block's content at the clamp's last line when
 * something in the flow follows that line: the lines are all made, and painting shows them as before.
 */
static int
inline_clamp(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_clamp *clamp;
	struct layout_line *line;
	size_t count;
	size_t last;
	int follows;
	int error;

	/* Nothing to count without a clamp around the block, or with its last line met. */
	clamp = tree->clamp;
	if (clamp == NULL || clamp->left <= 0)
		return 0;

	/* A vertical text-only mapping is not counted: its height is the advance along its lines, not across them. */
	if (box->vertical_inline)
		return 0;

	/* A single line with no piece and no forced break is no line. */
	count = box->line_count;
	if (count == 1U && box->lines[0].fragment_count == 0 && box->lines[0].break_box == NULL)
		count = 0;

	/* Lines short of the last one are counted. */
	if (count < (size_t)clamp->left) {
		clamp->left -= (int)count;
		return 0;
	}

	/* The last line is here; the content is cut at it only when more lines or a box in the flow follow. */
	last = (size_t)clamp->left;
	clamp->left = 0;
	follows = 1;
	if (count == last)
		follows = inline_clamp_follows(box, clamp->root);
	if (!follows)
		return 0;

	/* The block ends under that line (with what an annotation under it needs). */
	clamp->cut = 1;
	box->clamp_line = (int)last;
	box->clamped = 1;
	line = &box->lines[last - 1U];
	box->height = line->y + line->height;
	if (line->ruby_under > box->padding[CSS_BOTTOM])
		box->height += line->ruby_under - box->padding[CSS_BOTTOM];

	/* The line ends with the ellipsis. */
	error = inline_clamp_mark(tree, box, line, clamp);
	if (error != 0)
		return error;

	/* Succeeded: the block is cut. */
	return 0;
}

/* Tells whether a box in the flow comes after a block, up to the block with the line clamp. */
static int
inline_clamp_follows(
	const struct layout_box *box,
	const struct layout_box *root)
{
	const struct layout_box *node;
	const struct layout_box *next;

	/* The boxes after each one from the block to the clamp's child. */
	for (node = box; node != NULL && node != root; node = node->parent) {
		for (next = node->next; next != NULL; next = next->next) {
			if (!next->out_of_flow && next->floating == CSS_FLOAT_NONE)
				return 1;
		}
	}

	/* Succeeded: nothing follows. */
	return 0;
}

/* Puts the ellipsis on the line a clamp cuts at: right after its content when it fits there, else at the end edge. */
static int
inline_clamp_mark(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_line *line,
	const struct layout_clamp *clamp)
{
	layout_unit start;
	size_t index;
	int error;

	/* Only a horizontal line takes it. */
	if (box->physical_style != NULL || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* The ellipsis, at the end edge. */
	error = inline_set_ellipsis(tree, box, line, clamp->first_line, clamp->line_left, clamp->line_width);
	if (error != 0)
		return error;

	/* A line without room for it after its content stops its content where the ellipsis begins. */
	if (clamp->content + line->ellipsis_width > clamp->line_width)
		return 0;

	/* A left-to-right line with room keeps all of its content: the edge is then past it. */
	if (line->ellipsis == LAYOUT_ELLIPSIS_RIGHT) {
		if (clamp->content + line->ellipsis_width > line->ellipsis_edge)
			line->ellipsis_edge = clamp->content + line->ellipsis_width;
		return 0;
	}

	/* A right-to-left one does too: the edge is left of its leftmost piece (a list marker is no content). */
	start = 0;
	for (index = 0; index < line->fragment_count; index++) {
		if (box->marker_length != 0 && line->fragments[index].text == box->marker)
			continue;
		start = line->fragments[index].x;
		break;
	}
	if (start - line->ellipsis_width < line->ellipsis_edge)
		line->ellipsis_edge = start - line->ellipsis_width;

	/* Succeeded: the line is marked. */
	return 0;
}


/* Whether a block is horizontal and right-to-left: its lines run from the right and are always put in the bidirectional order. */
static int
inline_reorders(const struct layout_box *box)
{
	return box->style->direction == CSS_DIRECTION_RTL && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB;
}

/* Whether an inline box's start (1) or end (2) edge is its left side: a right-to-left box on a horizontal line starts at its right. */
static int
inline_edge_left(
	const struct layout_box *box,
	int edge)
{
	if (inline_reorders(box))
		return edge == 2;
	return edge == 1;
}

/* The width of an inline box's start (1) or end (2) edge: the margin, border and padding of its side. */
static layout_unit
inline_edge_width(
	const struct layout_box *box,
	int edge)
{
	if (inline_edge_left(box, edge))
		return box->margin[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	return box->margin[CSS_RIGHT] + box->border[CSS_RIGHT] + box->padding[CSS_RIGHT];
}

/*
 * Whether a line's piece is a box's own edge that keeps the box from taking a repeated one: any of its edges at the start of
 * a line (an end edge there, after a forced break, closes the box rather than opening it again), its end edge at the end.
 */
static int
inline_clone_own(
	const struct inline_piece *pieces,
	size_t at,
	const struct layout_box *node,
	int edge)
{
	if (node != pieces[at].box)
		return 0;
	if (edge == 1)
		return pieces[at].edge != 0;
	return pieces[at].edge == edge;
}

/*
 * Lists the inline boxes that repeat their borders and padding on each line (box-decoration-break: clone) and have an edge
 * to add around a line's piece: the boxes the piece is inside, from the innermost out, except the box whose own edge the piece
 * is.  An opening line (edge 1) takes the boxes that began before its first piece; a closing one (edge 2), the boxes that end
 * after its last.  Returns how many, and stores up to room of them.
 */
static int
inline_clone_edges(
	const struct inline_piece *pieces,
	size_t at,
	int edge,
	struct layout_box **boxes,
	size_t room)
{
	struct layout_box *node;
	size_t used;

	used = 0;
	node = pieces[at].box;
	if (node->kind != LAYOUT_INLINE)
		node = node->parent;
	for (; node != NULL && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (node->style->box_decoration_break != CSS_BOX_DECORATION_CLONE)
			continue;
		if (inline_clone_own(pieces, at, node, edge))
			continue;
		if (inline_edge_width(node, edge) == 0)
			continue;
		if (used < room)
			boxes[used] = node;
		used++;
	}
	return (int)used;
}

/* The width of the edges inline_clone_edges lists. */
static layout_unit
inline_clone_width(
	const struct inline_piece *pieces,
	size_t at,
	int edge)
{
	struct layout_box *node;
	layout_unit sum;

	sum = 0;
	node = pieces[at].box;
	if (node->kind != LAYOUT_INLINE)
		node = node->parent;
	for (; node != NULL && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (node->style->box_decoration_break != CSS_BOX_DECORATION_CLONE)
			continue;
		if (inline_clone_own(pieces, at, node, edge))
			continue;
		sum = inline_pen_add(sum, inline_edge_width(node, edge));
	}
	return sum;
}

/* Whether a fragment is of an inline box, or of what is inside it. */
static int
inline_fragment_in(
	const struct layout_fragment *fragment,
	const struct layout_box *box)
{
	const struct layout_box *up;

	for (up = fragment->box; up != NULL; up = up->parent) {
		if (up == box)
			return 1;
		if (up != fragment->box && up->kind != LAYOUT_INLINE)
			break;
	}
	return 0;
}

/*
 * Puts each edge of an inline box on a line at the side it stands for: at the left or the right end of the run of the
 * box's fragments around it.  A right-to-left box starts at its right, and the bidirectional order (reordered set) may
 * leave an edge inside the run.  A move puts an outer box's edge out of an inner box's run, so the passes go on until
 * one moves nothing (a pass settles the boxes one level deeper; there are no more levels than fragments).
 */
static void
inline_place_edges(
	struct layout_line *line,
	size_t count,
	int reordered)
{
	struct layout_fragment moving;
	const struct layout_box *box;
	layout_unit x;
	size_t index;
	size_t first;
	size_t last;
	size_t at;
	size_t pass;
	int moved;

	moved = 1;
	for (pass = 0; moved && pass <= count; pass++) {
		moved = 0;
		for (index = 0; index < count; index++) {
			/* The rooms beside a ruby's base are no box's sides: they stay where their levels put them. */
			if (line->fragments[index].edge != 1 && line->fragments[index].edge != 2)
				continue;

			/* A left-to-right box's edges are at its sides already, unless the line was reordered. */
			box = line->fragments[index].box;
			if (!reordered && !inline_reorders(box))
				continue;

			/* The run of the box's fragments around the edge, and the end of it the edge belongs at. */
			first = index;
			while (first > 0 && inline_fragment_in(&line->fragments[first - 1U], box))
				first--;
			last = index;
			while (last + 1U < count && inline_fragment_in(&line->fragments[last + 1U], box))
				last++;
			at = inline_edge_left(box, line->fragments[index].edge) ? first : last;
			if (at == index)
				continue;

			/* The edge moves there, and the run's fragments take their places in turn from where it began. */
			x = line->fragments[first].x;
			moving = line->fragments[index];
			if (at < index)
				memmove(&line->fragments[at + 1U], &line->fragments[at], (index - at) * sizeof(moving));
			else
				memmove(&line->fragments[index], &line->fragments[index + 1U], (at - index) * sizeof(moving));
			line->fragments[at] = moving;
			for (; first <= last; first++) {
				line->fragments[first].x = x;
				x = inline_pen_add(x, line->fragments[first].width);
			}
			moved = 1;
		}
	}
}

/*
 * Whether a right-to-left code point is an Arabic letter (class AL rather than R): one of the Arabic, Syriac and Thaana
 * blocks, their extensions and the Arabic presentation forms.
 */
static int
inline_arabic_letter(uint32_t code_point)
{
	return (code_point >= 0x0600U && code_point <= 0x07BFU) || (code_point >= 0x0860U && code_point <= 0x08FFU) ||
	    (code_point >= 0xFB50U && code_point <= 0xFDFFU) || (code_point >= 0xFE70U && code_point <= 0xFEFEU) ||
	    (code_point >= 0x10D00U && code_point <= 0x10D3FU) || (code_point >= 0x10EC0U && code_point <= 0x10EFFU) ||
	    (code_point >= 0x10F30U && code_point <= 0x10F6FU) || (code_point >= 0x1EC70U && code_point <= 0x1ECBFU) ||
	    (code_point >= 0x1ED00U && code_point <= 0x1ED4FU) || (code_point >= 0x1EE00U && code_point <= 0x1EEFFU);
}

/* Tells whether a code point has bidirectional class European Number Terminator (ET). */
static int
inline_bidi_terminator(
	uint32_t code_point)
{
	/* ASCII and Latin-1 terminators including currency, degree, and plus-minus. */
	if (code_point == '#' || code_point == '$' || code_point == '%' ||
	    code_point == 0xA2U || code_point == 0xA3U || code_point == 0xA4U ||
	    code_point == 0xA5U || code_point == 0xB0U || code_point == 0xB1U)
		return 1;

	/* Arabic and regional percent and currency terminators. */
	if (code_point == 0x0609U || code_point == 0x060AU || code_point == 0x066AU ||
	    code_point == 0x09F2U || code_point == 0x09F3U || code_point == 0x0AF1U ||
	    code_point == 0x0BF9U || code_point == 0x0E3FU || code_point == 0x17DBU)
		return 1;

	/* Per-mille, primes, currency symbols, estimated sign, and compatibility forms. */
	if ((code_point >= 0x2030U && code_point <= 0x2034U) ||
	    (code_point >= 0x20A0U && code_point <= 0x20CFU) ||
	    code_point == 0x212EU || code_point == 0x2212U ||
	    code_point == 0xFE5FU || code_point == 0xFE69U || code_point == 0xFE6AU ||
	    code_point == 0xFF03U || code_point == 0xFF04U || code_point == 0xFF05U ||
	    code_point == 0xFFE0U || code_point == 0xFFE1U || code_point == 0xFFE5U ||
	    code_point == 0xFFE6U)
		return 1;

	/* Not a European number terminator. */
	return 0;
}

/* Tells whether a text fragment consists solely of European number terminators. */
static int
inline_fragment_et(
	const struct layout_fragment *fragment)
{
	uint32_t code_point;
	size_t offset;
	size_t used;

	if (fragment->edge != 0 || fragment->text == NULL || fragment->length == 0)
		return 0;
	for (offset = 0; offset < fragment->length; offset += used) {
		used = wb_utf16_decode(fragment->text + offset, fragment->length - offset, &code_point);
		if (!inline_bidi_terminator(code_point))
			return 0;
	}

	/* Every code point in the fragment is a terminator. */
	return 1;
}

/* The bidirectional class of a code point; what no range holds is left-to-right. */
static int
inline_bidi_class(uint32_t code_point)
{
	return wb_bidi_class(code_point);
}

/*
 * Reads the classes of a text: the first one that is not neutral, the last
 * strong one (left or right, or neutral when there is none) and the text's
 * class as a whole (right if any code point is right, else left if any is left,
 * else an Arabic number if any is an Arabic digit, else number if any is a
 * digit, else neutral).
 */
static void
inline_bidi_scan(
	const uint16_t *text,
	size_t length,
	int *first,
	int *last_strong,
	int *kind)
{
	uint32_t code_point;
	size_t offset;
	size_t used;
	int class;
	int arabic;
	int left;
	int number;
	int right;

	*first = INLINE_BIDI_NEUTRAL;
	*last_strong = INLINE_BIDI_NEUTRAL;
	arabic = 0;
	left = 0;
	number = 0;
	right = 0;
	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		class = inline_bidi_class(code_point);
		if (class == INLINE_BIDI_NEUTRAL)
			continue;
		if (*first == INLINE_BIDI_NEUTRAL)
			*first = class;
		if (class == INLINE_BIDI_LEFT) {
			left = 1;
			*last_strong = class;
		} else if (class == INLINE_BIDI_RIGHT) {
			right = 1;
			*last_strong = class;
		} else if (class == INLINE_BIDI_ARABIC) {
			arabic = 1;
		} else {
			number = 1;
		}
	}
	if (right)
		*kind = INLINE_BIDI_RIGHT;
	else if (left)
		*kind = INLINE_BIDI_LEFT;
	else if (arabic)
		*kind = INLINE_BIDI_ARABIC;
	else if (number)
		*kind = INLINE_BIDI_NUMBER;
	else
		*kind = INLINE_BIDI_NEUTRAL;
}

/* Whether the text of a block's own inline content (not that of atomic boxes in it) holds right-to-left text or Arabic numbers. */
static int
inline_holds_right(
	const struct layout_box *block)
{
	const struct layout_box *box;
	uint32_t code_point;
	size_t offset;
	size_t used;
	int class;

	box = block->first_child;
	while (box != NULL) {
		if (box->kind == LAYOUT_TEXT && box->text != NULL) {
			for (offset = 0; offset < box->text_length; offset += used) {
				used = 1;
				if (box->text[offset] < 0x0590U)
					continue;
				used = wb_utf16_decode(box->text + offset, box->text_length - offset, &code_point);
				class = inline_bidi_class(code_point);
				if (class == INLINE_BIDI_RIGHT || class == INLINE_BIDI_ARABIC)
					return 1;
			}
		}
		if (inline_isolates(box) && box->style->direction == CSS_DIRECTION_RTL)
			return 1;
		if (box->first_child != NULL && box->kind != LAYOUT_TEXT && box->kind != LAYOUT_REPLACED && !box->atomic &&
		    !box->out_of_flow && box->floating == CSS_FLOAT_NONE) {
			box = box->first_child;
			continue;
		}
		while (box != block && box->next == NULL)
			box = box->parent;
		if (box == block)
			break;
		box = box->next;
	}
	return 0;
}

/*
 * The class a character of a text cuts a word at where lines are reordered: its own, but a paired bracket's
 * own, a separator between two digits (rule W4; between two Arabic digits only a common one, not a plus or minus)
 * the digits', or a currency or percent sign beside a European digit (W5) a digit's.  before is the class of the
 * character before it in the word.
 */
static int
inline_cut_class(
	const uint16_t *text,
	size_t length,
	size_t offset,
	size_t used,
	uint32_t code_point,
	int before)
{
	uint32_t next;
	int class;
	int separator;
	int terminator;

	if (code_point == '(' || code_point == ')' || code_point == '[' || code_point == ']' || code_point == '{' || code_point == '}')
		return INLINE_CUT_BRACKET;
	class = inline_bidi_class(code_point);
	if (class != INLINE_BIDI_NEUTRAL)
		return class;
	separator = code_point == ',' || code_point == '.' || code_point == ':' || code_point == '/' || code_point == '+' ||
	    code_point == '-' || code_point == 0x060CU;
	terminator = inline_bidi_terminator(code_point);
	if (!separator && !terminator)
		return class;
	if (terminator && before == INLINE_BIDI_NUMBER)
		return INLINE_BIDI_NUMBER;
	next = 0;
	if (offset + used < length)
		wb_utf16_decode(text + offset + used, length - offset - used, &next);
	if (separator && code_point != '+' && code_point != '-' && before == INLINE_BIDI_ARABIC &&
	    inline_bidi_class(next) == INLINE_BIDI_ARABIC)
		return INLINE_BIDI_ARABIC;
	if (inline_bidi_class(next) != INLINE_BIDI_NUMBER)
		return class;
	if (terminator || before == INLINE_BIDI_NUMBER)
		return INLINE_BIDI_NUMBER;
	return class;
}

/*
 * The class a character cuts a word at where lines are reordered (inline_cut_class), read with rule W2.  before is
 * the class of the word so far; *after_arabic is whether the last strong character is an Arabic letter, which this
 * one updates when it is strong.
 */
static int
inline_class_step(
	const uint16_t *text,
	size_t length,
	size_t offset,
	size_t used,
	uint32_t code_point,
	int before,
	int *after_arabic)
{
	int class;

	class = inline_cut_class(text, length, offset, used, code_point, before);

	/*
	 * After an Arabic letter a European digit is an Arabic number (rule W2): only a common separator between
	 * two digits joins them, not a plus or minus sign (W4), nor a currency or percent sign (W5).
	 */
	if (*after_arabic && class == INLINE_BIDI_NUMBER && inline_bidi_class(code_point) == INLINE_BIDI_NEUTRAL &&
	    code_point != ',' && code_point != '.' && code_point != ':' && code_point != '/' && code_point != 0x060CU)
		class = INLINE_BIDI_NEUTRAL;

	/* A strong character decides how the digits after it are read. */
	if (class == INLINE_BIDI_LEFT)
		*after_arabic = 0;
	else if (class == INLINE_BIDI_RIGHT)
		*after_arabic = inline_arabic_letter(code_point);
	return class;
}

/*
 * Cuts the units from start to end of a text where their class changes, a paired bracket a piece of its own and never
 * inside a grapheme cluster (as a block's words are cut), and returns how many pieces there are.  Their text and length
 * are written in fragments, unless it is NULL.  after_arabic is whether the last strong character before start is an
 * Arabic letter.
 */
static size_t
inline_bidi_cut(
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end,
	int after_arabic,
	struct layout_fragment *fragments)
{
	struct text_cluster cluster;
	uint32_t code_point;
	uint32_t previous;
	size_t offset;
	size_t used;
	size_t from;
	size_t count;
	int joins;
	int space;
	int class;
	int piece_class;

	memset(&cluster, 0, sizeof(cluster));
	previous = 0;
	piece_class = INLINE_BIDI_NEUTRAL;
	from = start;
	count = 0;

	/* Walks the code points, ending a piece before the one that changes the class. */
	for (offset = start; offset < end; offset += used) {
		used = wb_utf16_decode(units + offset, end - offset, &code_point);
		joins = text_cluster_add(&cluster, code_point);
		space = text_is_space(previous);
		previous = code_point;
		class = inline_class_step(units, length, offset, used, code_point, piece_class, &after_arabic);

		/* A character that continues its cluster stays in the piece and does not change its class. */
		if (joins && !space)
			continue;

		/* A change of class ends the piece before the character, and a paired bracket is a piece of its own. */
		if (offset > start && (class != piece_class || class == INLINE_CUT_BRACKET)) {
			if (fragments != NULL) {
				fragments[count].text = units + from;
				fragments[count].length = offset - from;
			}
			count++;
			from = offset;
		}
		piece_class = class;
	}

	/* The last piece runs to the end. */
	if (end > start) {
		if (fragments != NULL) {
			fragments[count].text = units + from;
			fragments[count].length = end - from;
		}
		count++;
	}
	return count;
}

/*
 * Adds a run to the runs of a control's line, which stand in the order they show from the left; one at the level of the
 * run before it that goes on from it (for a right-to-left level, the one before it in the text) is joined to it.
 */
static void
inline_bidi_push(
	struct layout_bidi_run *runs,
	size_t *count,
	size_t start,
	size_t end,
	unsigned char level)
{
	struct layout_bidi_run *last;

	/* Joins it to the run before it when the two show as one. */
	if (*count > 0) {
		last = &runs[*count - 1U];
		if (last->level == level && (level & 1) == 0 && last->end == start) {
			last->end = end;
			return;
		}
		if (last->level == level && (level & 1) != 0 && end == last->start) {
			last->start = start;
			return;
		}
	}

	/* Else it is a run of its own. */
	runs[*count].start = start;
	runs[*count].end = end;
	runs[*count].level = level;
	(*count)++;
}

/* Whether a closing bracket closes an opening one. */
static int
inline_bracket_match(
	uint16_t open,
	uint16_t close)
{
	return (open == '(' && close == ')') || (open == '[' && close == ']') || (open == '{' && close == '}');
}

/* Whether a piece's text is one paired bracket: 1 an opening one, 2 a closing one, else 0. */
static int
inline_bracket(
	const uint16_t *text,
	size_t length)
{
	if (text == NULL || length != 1)
		return 0;
	if (text[0] == '(' || text[0] == '[' || text[0] == '{')
		return 1;
	if (text[0] == ')' || text[0] == ']' || text[0] == '}')
		return 2;
	return 0;
}

/*
 * Whether each paragraph of a block's lines takes the direction of its own text (unicode-bidi: plaintext on the block,
 * or on the block an anonymous block is in).
 */
static int
inline_plaintext(const struct layout_box *box)
{
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (box->kind == LAYOUT_ANONYMOUS_BLOCK && box->parent != NULL)
		box = box->parent;
	return box->style->unicode_bidi == CSS_UNICODE_BIDI_PLAINTEXT;
}

/*
 * Gives each piece, and the end, the direction of its paragraph (a forced break ends one): that of its first strong
 * character outside isolated inline boxes, and left-to-right when it has none, an empty one too (UAX #9 rules P2 and
 * P3).
 */
static void
inline_paragraph_bases(
	const struct inline_piece *pieces,
	size_t count,
	unsigned char *bases)
{
	const struct layout_box *up;
	size_t start;
	size_t index;
	int found;

	start = 0;
	found = INLINE_BIDI_NEUTRAL;
	for (index = 0; index <= count; index++) {
		if (index < count && found == INLINE_BIDI_NEUTRAL && pieces[index].edge == 0 && pieces[index].text != NULL) {
			for (up = pieces[index].box->parent; up != NULL && up->kind == LAYOUT_INLINE; up = up->parent) {
				if (up->style->unicode_bidi == CSS_UNICODE_BIDI_ISOLATE || up->style->unicode_bidi == CSS_UNICODE_BIDI_ISOLATE_OVERRIDE ||
				    up->style->unicode_bidi == CSS_UNICODE_BIDI_PLAINTEXT)
					break;
			}
			if (up == NULL || up->kind != LAYOUT_INLINE)
				found = inline_first_strong(pieces[index].text, pieces[index].length);
		}
		if (index < count && !pieces[index].forced_break)
			continue;

		/* The paragraph ends here: its pieces, and the end after the last one, take its direction. */
		for (; start <= index; start++)
			bases[start] = (unsigned char)(found != INLINE_BIDI_NEUTRAL ? found : INLINE_BIDI_LEFT);
		found = INLINE_BIDI_NEUTRAL;
	}
}

/* The first strong class of a text (left or right), or neutral when it has none. */
static int
inline_first_strong(
	const uint16_t *text,
	size_t length)
{
	uint32_t code_point;
	size_t offset;
	size_t used;
	int class;

	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		class = inline_bidi_class(code_point);
		if (class == INLINE_BIDI_LEFT || class == INLINE_BIDI_RIGHT)
			return class;
	}
	return INLINE_BIDI_NEUTRAL;
}

/* Whether a line runs from the right: by its paragraph's direction where paragraphs take their own, else by its block's. */
static int
inline_line_rtl(
	const struct layout_box *box,
	const struct inline_bidi_context *bidi,
	size_t bidi_start)
{
	if (bidi != NULL && bidi->bases != NULL)
		return bidi->bases[bidi_start] == INLINE_BIDI_RIGHT;
	return box->style->direction == CSS_DIRECTION_RTL;
}

/*
 * Fills the bidirectional context of a block's pieces (see struct
 * inline_bidi_context) in one pass forwards and one backwards, so a line asks
 * for it without reading the pieces around it again.  A forced break ends a
 * paragraph; inline box edges and atomic boxes carry no class.  base is the
 * paragraphs' direction, or bases holds each one's when not NULL.  The text of an isolating box (when isolates) is
 * no part of the context outside it.
 */
static void
inline_bidi_fill(
	const struct inline_piece *pieces,
	size_t count,
	int base,
	const unsigned char *bases,
	int isolates,
	unsigned char *before,
	unsigned char *after)
{
	size_t index;
	int state;
	int first;
	int last;
	int kind;

	/* The last strong class before each piece. */
	state = bases != NULL ? bases[0] : base;
	for (index = 0; index < count; index++) {
		before[index] = (unsigned char)state;
		if (pieces[index].forced_break) {
			state = bases != NULL ? bases[index + 1U] : base;
			continue;
		}
		if (pieces[index].edge != 0 || pieces[index].text == NULL)
			continue;
		if (isolates && inline_isolate_of(pieces[index].box, 0, &first) != NULL)
			continue;
		inline_bidi_scan(pieces[index].text, pieces[index].length, &first, &last, &kind);
		if (last != INLINE_BIDI_NEUTRAL)
			state = last;
	}
	before[count] = (unsigned char)state;

	/* The first class that is not neutral from each piece on. */
	state = INLINE_BIDI_NEUTRAL;
	after[count] = (unsigned char)state;
	for (index = count; index > 0; index--) {
		if (pieces[index - 1U].forced_break) {
			state = INLINE_BIDI_NEUTRAL;
		} else if (pieces[index - 1U].edge == 0 && pieces[index - 1U].text != NULL &&
		    (!isolates || inline_isolate_of(pieces[index - 1U].box, 0, &first) == NULL)) {
			inline_bidi_scan(pieces[index - 1U].text, pieces[index - 1U].length, &first, &last, &kind);
			if (first != INLINE_BIDI_NEUTRAL)
				state = first;
		}
		after[index - 1U] = (unsigned char)state;
	}
}

/*
 * Gives the paired brackets on a line, which are pieces of their own, a strong
 * class (rule N0, for the pairs on the line): taken in the order they open, a
 * pair around a strong class of the paragraph's direction (base) takes it; one
 * around only the other direction takes that when the last strong class before
 * the pair is that too (before when the line has none), else base.  A number,
 * European or Arabic, counts as right-to-left.  kind holds the pieces' classes
 * after rule W7.
 */
static void
inline_reorder_pairs(
	const struct layout_line *line,
	size_t count,
	unsigned char *kind,
	int before,
	int base,
	const unsigned char *idepth,
	int d,
	size_t from,
	size_t to)
{
	size_t stack[63];
	size_t *partner;
	size_t depth;
	size_t index;
	size_t at;
	int bracket;
	int class;
	int same;
	int other;

	partner = malloc(count * sizeof(*partner));
	if (partner == NULL)
		return;

	/* Pairs each closing bracket with the nearest open one of its kind, closing those opened after it. */
	depth = 0;
	for (index = 0; index < count; index++)
		partner[index] = SIZE_MAX;
	for (index = from; index < to; index++) {
		if (idepth[index] != d)
			continue;
		bracket = line->fragments[index].edge == 0 ? inline_bracket(line->fragments[index].text, line->fragments[index].length) : 0;
		if (bracket == 1) {
			if (depth == sizeof(stack) / sizeof(stack[0]))
				break;
			stack[depth++] = index;
		} else if (bracket == 2) {
			for (at = depth; at > 0; at--) {
				if (inline_bracket_match(line->fragments[stack[at - 1U]].text[0], line->fragments[index].text[0]))
					break;
			}
			if (at > 0) {
				partner[stack[at - 1U]] = index;
				depth = at - 1U;
			}
		}
	}

	/* Resolves the pairs in the order they open. */
	for (index = from; index < to; index++) {
		if (partner[index] == SIZE_MAX)
			continue;
		same = 0;
		other = 0;
		for (at = index + 1U; at < partner[index]; at++) {
			if (idepth[at] != d)
				continue;
			class = kind[at] == INLINE_BIDI_NUMBER || kind[at] == INLINE_BIDI_ARABIC ? INLINE_BIDI_RIGHT : kind[at];
			if (class == base)
				same = 1;
			else if (class != INLINE_BIDI_NEUTRAL)
				other = 1;
		}
		if (same) {
			class = base;
		} else if (other) {
			class = before == INLINE_BIDI_NUMBER || before == INLINE_BIDI_ARABIC ? INLINE_BIDI_RIGHT : before;
			for (at = index; at > from; at--) {
				if (idepth[at - 1U] == d && kind[at - 1U] != INLINE_BIDI_NEUTRAL) {
					class = kind[at - 1U] == INLINE_BIDI_NUMBER || kind[at - 1U] == INLINE_BIDI_ARABIC ? INLINE_BIDI_RIGHT :
					    kind[at - 1U];
					break;
				}
			}
			if (class == base || class == INLINE_BIDI_NEUTRAL)
				class = base;
		} else {
			continue;
		}
		kind[index] = (unsigned char)class;
		kind[partner[index]] = (unsigned char)class;
	}
	free(partner);
}

/*
 * Whether an inline box isolates its content from the text around it (any unicode-bidi but normal: embed, bidi-override and
 * plaintext are laid out like isolates of their direction) on a horizontal line.
 */
static int
inline_isolates(const struct layout_box *box)
{
	if (box == NULL || box->kind != LAYOUT_INLINE || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	return box->style->unicode_bidi != CSS_UNICODE_BIDI_NORMAL;
}

/* Whether the text of a box takes the box's direction whatever its characters are (unicode-bidi: bidi-override or isolate-override). */
static int
inline_overrides(const struct layout_box *box)
{
	return box->style->unicode_bidi == CSS_UNICODE_BIDI_BIDI_OVERRIDE || box->style->unicode_bidi == CSS_UNICODE_BIDI_ISOLATE_OVERRIDE;
}

/*
 * The innermost isolating inline box a fragment of a box is in (an edge of a box is outside the box's own isolate, so it is
 * in those around it), or NULL; depth is how many isolating boxes it is in.
 */
static const struct layout_box *
inline_isolate_of(const struct layout_box *box, int edge, int *depth)
{
	const struct layout_box *up;
	const struct layout_box *inner;

	*depth = 0;
	inner = NULL;
	up = edge == 0 && box->kind == LAYOUT_INLINE ? box : box->parent;
	for (; up != NULL && up->kind == LAYOUT_INLINE; up = up->parent) {
		if (inline_isolates(up)) {
			if (inner == NULL)
				inner = up;
			(*depth)++;
		}
	}

	/* Boxes nested deeper than the levels reach are not told apart. */
	if (*depth > INLINE_ISOLATE_MAX) {
		*depth = 0;
		return NULL;
	}
	return inner;
}

/* The want-th isolating box from the outside (1 the outermost) around inner, the innermost one, which is in depth of them. */
static const struct layout_box *
inline_isolate_at(const struct layout_box *inner, int depth, int want)
{
	const struct layout_box *up;

	up = inner;
	while (depth > want) {
		up = up->parent;
		while (!inline_isolates(up))
			up = up->parent;
		depth--;
	}
	return up;
}

/*
 * The level of a piece of a class in text at embedding level e: right-to-left text goes to the next odd level, left-to-right
 * text to the next even one, a number (European or Arabic) two above an even level and one above an odd one.
 */
static int
inline_level_of(
	int class,
	int e)
{
	if (class == INLINE_BIDI_RIGHT)
		return (e & 1) ? e : e + 1;
	if (class == INLINE_BIDI_LEFT)
		return (e & 1) ? e + 1 : e;
	return (e & 1) ? e + 1 : e + 2;
}

/*
 * The level of the neutrals from index up to next (of depth d, in from up to to): the left-to-right one between left-to-right
 * text, the right-to-left one between the rest, else the embedding level; sos and eos stand for the text beyond the range.
 */
static int
inline_neutral_level(
	const unsigned char *kind,
	const unsigned char *depth,
	size_t from,
	size_t to,
	size_t index,
	size_t next,
	int d,
	int e,
	int sos,
	int eos)
{
	size_t at;
	int left_kind;
	int right_kind;

	left_kind = sos;
	for (at = index; at > from; at--) {
		if (depth[at - 1U] == d && kind[at - 1U] != INLINE_BIDI_NEUTRAL) {
			left_kind = kind[at - 1U];
			break;
		}
	}
	right_kind = eos;
	for (at = next; at < to; at++) {
		if (depth[at] == d && kind[at] != INLINE_BIDI_NEUTRAL) {
			right_kind = kind[at];
			break;
		}
	}
	if (left_kind == INLINE_BIDI_LEFT && right_kind == INLINE_BIDI_LEFT)
		return inline_level_of(INLINE_BIDI_LEFT, e);
	if (left_kind != INLINE_BIDI_LEFT && right_kind != INLINE_BIDI_LEFT)
		return inline_level_of(INLINE_BIDI_RIGHT, e);
	return e;
}

/*
 * Gives the pieces from up to to (of the count of the line's pieces) that are d isolating boxes deep (owner is the innermost of them, the block at depth 0) their
 * levels at embedding level e, between sos and eos.  The pieces deeper in are skipped as neutrals; each run of them in one
 * isolating box is resolved in turn inside it, and the levels of the isolate's start and end are put in cut (the one at the
 * start of a piece, lowered if one is there already).
 */
static void
inline_resolve(
	const struct layout_line *line,
	unsigned char *kind,
	const unsigned char *depth,
	const struct layout_box *const *inner,
	unsigned char *level,
	unsigned char *cut,
	size_t count,
	size_t from,
	size_t to,
	int d,
	int e,
	int sos,
	int eos,
	const struct layout_box *owner)
{
	const struct layout_box *isolate;
	size_t index;
	size_t next;
	int strong;
	int dir;
	int inner_e;

	/* Inside an override box (bdo), every piece takes the box's direction. */
	if (owner != NULL && inline_overrides(owner)) {
		for (index = from; index < to; index++) {
			if (depth[index] == d && line->fragments[index].edge == 0)
				kind[index] = owner->style->direction == CSS_DIRECTION_RTL ? INLINE_BIDI_RIGHT : INLINE_BIDI_LEFT;
		}
	}

	/* European number terminators adjacent to European numbers become European numbers (rule W5). */
	for (index = from; index < to; index = next) {
		next = index + 1U;
		if (depth[index] != d || kind[index] != INLINE_BIDI_NEUTRAL || !inline_fragment_et(&line->fragments[index]))
			continue;
		while (next < to && depth[next] == d &&
		    (line->fragments[next].edge != 0 || (kind[next] == INLINE_BIDI_NEUTRAL && inline_fragment_et(&line->fragments[next]))))
			next++;
		strong = 0;
		for (dir = (int)index - 1; dir >= (int)from; dir--) {
			if (depth[dir] != d || line->fragments[dir].edge != 0)
				continue;
			if (kind[dir] == INLINE_BIDI_NUMBER)
				strong = 1;
			break;
		}
		if (!strong) {
			for (dir = (int)next; dir < (int)to; dir++) {
				if (depth[dir] != d || line->fragments[dir].edge != 0)
					continue;
				if (kind[dir] == INLINE_BIDI_NUMBER)
					strong = 1;
				break;
			}
		}
		if (strong) {
			for (dir = (int)index; dir < (int)next; dir++) {
				if (depth[dir] == d && line->fragments[dir].edge == 0)
					kind[dir] = INLINE_BIDI_NUMBER;
			}
		}
	}

	/* A European number after left-to-right text is left-to-right text; one after right-to-left text, and an Arabic one, stay numbers. */
	strong = sos;
	for (index = from; index < to; index++) {
		if (depth[index] != d)
			continue;
		if (kind[index] == INLINE_BIDI_LEFT || kind[index] == INLINE_BIDI_RIGHT)
			strong = kind[index];
		else if (kind[index] == INLINE_BIDI_NUMBER && strong == INLINE_BIDI_LEFT)
			kind[index] = INLINE_BIDI_LEFT;
	}

	/* The paired brackets take a strong class from what they hold (rule N0). */
	inline_reorder_pairs(line, count, kind, sos, (e & 1) ? INLINE_BIDI_RIGHT : INLINE_BIDI_LEFT, depth, d, from, to);

	/* What follows: a European number is read with the last strong class, an Arabic one as right-to-left, a neutral as the level's direction. */
	if (eos == INLINE_BIDI_ARABIC)
		eos = INLINE_BIDI_RIGHT;
	else if (eos == INLINE_BIDI_NUMBER)
		eos = strong == INLINE_BIDI_LEFT ? INLINE_BIDI_LEFT : INLINE_BIDI_RIGHT;
	else if (eos == INLINE_BIDI_NEUTRAL)
		eos = (e & 1) ? INLINE_BIDI_RIGHT : INLINE_BIDI_LEFT;
	for (index = from; index < to; index++) {
		if (depth[index] != d)
			continue;
		if (kind[index] != INLINE_BIDI_NEUTRAL)
			level[index] = (unsigned char)inline_level_of(kind[index], e);
		else
			level[index] = (unsigned char)inline_neutral_level(kind, depth, from, to, index, index + 1U, d, e, sos, eos);
	}

	/* Each run inside one isolating box: its ends are cut at the level of a neutral there, and it is resolved inside. */
	for (index = from; index < to; index = next) {
		next = index + 1U;
		if (depth[index] <= d)
			continue;
		isolate = inline_isolate_at(inner[index], depth[index], d + 1);
		while (next < to && depth[next] > d && inline_isolate_at(inner[next], depth[next], d + 1) == isolate)
			next++;
		strong = inline_neutral_level(kind, depth, from, to, index, next, d, e, sos, eos);
		if (strong < cut[index])
			cut[index] = (unsigned char)strong;
		if (strong < cut[next])
			cut[next] = (unsigned char)strong;
		dir = isolate->style->direction == CSS_DIRECTION_RTL ? INLINE_BIDI_RIGHT : INLINE_BIDI_LEFT;
		inner_e = dir == INLINE_BIDI_RIGHT ? ((e & 1) ? e + 2 : e + 1) : ((e & 1) ? e + 1 : e + 2);
		inline_resolve(line, kind, depth, inner, level, cut, count, index, next, d + 1, inner_e, dir, dir, isolate);
	}
}

/*
 * Puts the pieces of a line in their visual order (the bidirectional
 * algorithm's rules W7, N0, N1, N2, I1, I2 and L2 for the pieces, which are
 * whole runs of text or atomic boxes, each of one class except a run of
 * neutrals; the paired brackets of the line are solved by rule N0 first, the
 * ones whose pair is on another line are neutral).  The context beside the
 * line, up to the paragraph's ends, and the paragraph's direction come from
 * bidi.  The pieces in an isolating inline box (unicode-bidi: isolate) are
 * resolved apart from the text around it, inside it at a level of its own
 * direction (inline_resolve), and the box counts as a neutral outside it.
 * At a level, a European number after left-to-right text is left-to-right
 * text (an Arabic one stays a number); what is neutral between two
 * left-to-right pieces is left-to-right, between two right-to-left ones (a
 * number counts as one) right-to-left, and the rest takes the level's
 * direction.  A piece at an odd level runs from the right (the painting turns
 * the characters of a piece at an odd level); an even level is left to
 * right, 0 in a left-to-right paragraph, and a number is above the text of
 * its level.  Isolates push the levels up (3 and more).  piece_start and
 * piece_end bound the line's pieces.
 */
static void
inline_reorder(
	struct layout_line *line,
	size_t count,
	const struct inline_bidi_context *bidi,
	size_t piece_start,
	size_t piece_end)
{
	struct layout_fragment *copy;
	const struct layout_box *block;
	const struct layout_box **inner;
	unsigned char *depth;
	unsigned char *cut;
	unsigned char *vlevel;
	unsigned char swapped;
	size_t vcount;
	unsigned char *kind;
	unsigned char *level;
	size_t *order;
	size_t index;
	size_t at;
	size_t start;
	size_t end;
	layout_unit x;
	int strong;
	int before;
	int after;
	int first;
	int last;
	int class;
	int top;
	int lowest;
	int base;
	int low;

	if (count == 0)
		return;
	kind = malloc(count * 3U);
	if (kind == NULL)
		return;
	level = kind + count;
	order = NULL;
	copy = NULL;

	/* Each piece's class: right-to-left text, left-to-right text, a European or Arabic number, or neutral (a piece cut where its class changes has one). */
	for (index = 0; index < count; index++) {
		kind[index] = INLINE_BIDI_NEUTRAL;
		if (line->fragments[index].edge != 0 || line->fragments[index].text == NULL)
			continue;
		inline_bidi_scan(line->fragments[index].text, line->fragments[index].length, &first, &last, &class);
		kind[index] = (unsigned char)class;
	}

	/* The paragraph's level. */
	base = bidi != NULL ? bidi->base : INLINE_BIDI_RIGHT;
	if (bidi != NULL && bidi->bases != NULL)
		base = bidi->bases[piece_start];
	low = base == INLINE_BIDI_RIGHT ? 1 : 0;

	/* How many isolating inline boxes each piece is in, and the innermost; the cuts are where the isolated runs start and end. */
	depth = malloc(count + 1U);
	cut = malloc(count + 1U);
	inner = malloc(count * sizeof(*inner));
	if (depth == NULL || inner == NULL || cut == NULL) {
		free(depth);
		free(cut);
		free(inner);
		free(kind);
		return;
	}
	for (index = 0; index < count; index++) {
		int d;

		d = 0;
		inner[index] = NULL;
		if (bidi == NULL || bidi->isolates)
			inner[index] = inline_isolate_of(line->fragments[index].box, line->fragments[index].edge, &d);
		depth[index] = (unsigned char)d;
	}
	memset(cut, 255, count + 1U);
	before = bidi != NULL ? bidi->before[piece_start] : base;
	after = bidi != NULL ? bidi->after[piece_end] : INLINE_BIDI_NEUTRAL;
	strong = before;
	for (index = 0; index < count; index++) {
		if (depth[index] != 0)
			continue;
		if (kind[index] == INLINE_BIDI_LEFT || kind[index] == INLINE_BIDI_RIGHT)
			strong = kind[index];
	}

	/* What follows the line in its paragraph: a European number there is read with the last strong class of this line, an Arabic one as right-to-left. */
	if (after == INLINE_BIDI_ARABIC)
		after = INLINE_BIDI_RIGHT;
	else if (after == INLINE_BIDI_NUMBER)
		after = strong == INLINE_BIDI_LEFT ? INLINE_BIDI_LEFT : INLINE_BIDI_RIGHT;
	else if (after == INLINE_BIDI_NEUTRAL)
		after = base;
	/* The pieces of a control's text (layout_bidi_runs) come from no box. */
	block = line->fragments[0].box;
	if (block != NULL)
		block = block->parent;
	while (block != NULL && block->kind == LAYOUT_INLINE)
		block = block->parent;
	inline_resolve(line, kind, depth, inner, level, cut, count, 0, count, 0, low, before, after, block);

	/*
	 * An inline box's edge is no character: it goes with the content next to it inside the box (or the edge of an isolating
	 * box there, which was given its level as a neutral outside the isolate); an isolate's content next to it is the cut at its end.  The edges of isolating boxes keep their level.
	 * The room before a ruby's base goes with what follows it as a start edge does, the room after it with what precedes it.
	 */
	for (index = 0; index < count; index++) {
		if (line->fragments[index].edge == 0 || inline_isolates(line->fragments[index].box))
			continue;
		if (line->fragments[index].edge == 1 || line->fragments[index].edge == LAYOUT_EDGE_RUBY_GAP) {
			for (at = index + 1U; at < count && line->fragments[at].edge != 0 && !inline_isolates(line->fragments[at].box); at++)
				;
			if (at < count) {
				level[index] = depth[at] > depth[index] && cut[at] != 255 ? cut[at] : level[at];
				continue;
			}
		}
		for (at = index; at > 0 && line->fragments[at - 1U].edge != 0 && !inline_isolates(line->fragments[at - 1U].box); at--)
			;
		if (at > 0) {
			level[index] = depth[at - 1U] > depth[index] && cut[at] != 255 ? cut[at] : level[at - 1U];
			continue;
		}
		for (at = index + 1U; at < count && line->fragments[at].edge != 0 && !inline_isolates(line->fragments[at].box); at++)
			;
		if (at < count)
			level[index] = depth[at] > depth[index] && cut[at] != 255 ? cut[at] : level[at];
	}

	order = malloc((count * 2U + 1U) * sizeof(*order));
	copy = malloc(count * sizeof(*copy));
	vlevel = malloc(count * 2U + 1U);
	if (order == NULL || copy == NULL || vlevel == NULL) {
		free(order);
		free(copy);
		free(vlevel);
		free(kind);
		free(depth);
		free(cut);
		free(inner);
		return;
	}
	vcount = 0;
	for (index = 0; index <= count; index++) {
		if (cut[index] != 255) {
			order[vcount] = count + index;
			vlevel[vcount] = cut[index];
			vcount++;
		}
		if (index < count) {
			order[vcount] = index;
			vlevel[vcount] = level[index];
			vcount++;
		}
	}
	top = 0;
	for (index = 0; index < vcount; index++)
		if (vlevel[index] > top)
			top = vlevel[index];
	lowest = 1;
	for (; top >= lowest; top--) {
		index = 0;
		while (index < vcount) {
			if (vlevel[index] < top) {
				index++;
				continue;
			}
			start = index;
			while (index < vcount && vlevel[index] >= top)
				index++;
			end = index;
			while (start + 1U < end) {
				at = order[start];
				order[start] = order[end - 1U];
				order[end - 1U] = at;
				swapped = vlevel[start];
				vlevel[start] = vlevel[end - 1U];
				vlevel[end - 1U] = swapped;
				start++;
				end--;
			}
		}
	}
	at = 0;
	for (index = 0; index < vcount; index++)
		if (order[index] < count)
			order[at++] = order[index];
	free(vlevel);

	/* The pieces take the places in turn, from where the first one began. */
	x = line->fragments[0].x;
	for (index = 0; index < count; index++) {
		copy[index] = line->fragments[order[index]];
		copy[index].level = level[order[index]];
	}
	line->after_level = after == INLINE_BIDI_LEFT ? 2 : 1;
	for (index = 0; index < count; index++) {
		line->fragments[index] = copy[index];
		line->fragments[index].x = x;
		x = inline_pen_add(x, line->fragments[index].width);
	}
	free(copy);
	free(order);
	free(kind);
	free(depth);
	free(cut);
	free(inner);
}

/*
 * Aligns the pieces of a line vertically (vertical-align): each piece's
 * shift from the line's baseline, and how far the line reaches above and
 * below its baseline (above and below come in as the strut's).  Each box
 * moves from its parent's baseline by its own vertical-align and carries
 * what it holds along, so the shifts of nested boxes add up; a box's
 * reach, which middle and the others measure it by, takes in its strut
 * and what it holds where it has put it (an inline box holding no text
 * still reaches as far as its strut).  A box aligned with the line's top
 * or bottom then makes the line (or the nearest box around it also so
 * aligned) tall enough for it and is put at that edge.  first is the
 * ::first-line's style on a block's first line that has one, else NULL.
 * The boxes are reported for the decorations of the line: in room (which has
 * INLINE_ALIGN_ROOM of them) when they fit, else on the heap (freed by
 * the caller), and none when no box on the line leaves its parent's
 * baseline.  Fails only when memory runs out.
 */
static int
inline_align(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *first,
	struct layout_line *line,
	struct inline_reach *reach,
	size_t count,
	const struct inline_unseen *unseen,
	layout_unit *above,
	layout_unit *below,
	struct inline_align_node *room,
	struct inline_align_node **nodes,
	size_t *node_count)
{
	struct inline_align_node *list;
	struct inline_align_node *node;
	const struct layout_fragment *fragment;
	const struct layout_box *start;
	const struct layout_box *up;
	struct inline_walked walked;
	struct inline_reach line_reach;
	struct inline_reach block_strut;
	struct inline_reach strut;
	struct inline_reach line_mark;
	layout_unit tallest;
	layout_unit height;
	layout_unit shift;
	size_t owner_room[INLINE_ALIGN_ROOM];
	size_t *owner;
	size_t capacity;
	size_t need;
	size_t used;
	size_t last;
	size_t index;
	size_t at;
	int align;
	size_t unseen_count;
	int central;
	int moved;
	int held;
	int own;
	int quirk;
	int kind;
	int tallest_align;
	int line_marked;
	int line_edges;

	/* Does any box on the line leave its parent's baseline?  In a line of central baselines one of another font does. */
	central = inline_central(box);
	moved = 0;
	for (index = 0; index < count && !moved; index++) {
		fragment = &line->fragments[index];
		own = fragment->box->kind != LAYOUT_TEXT;
		start = own ? fragment->box : fragment->box->parent;
		for (up = start; up != NULL && up != box && (up->kind == LAYOUT_INLINE || (own && up == start)); up = up->parent) {
			if (up->style->vertical_align != CSS_VALIGN_BASELINE || (central && up->style->font_size != up->parent->style->font_size))
				moved = 1;
		}
	}
	unseen_count = unseen->lone_count + unseen->hang_count;
	for (index = 0; index < unseen_count && !moved; index++) {
		start = inline_unseen_box(unseen, index, &kind);
		for (up = start; up != NULL && up != box && up->kind == LAYOUT_INLINE; up = up->parent) {
			if (up->style->vertical_align != CSS_VALIGN_BASELINE || (central && up->style->font_size != up->parent->style->font_size))
				moved = 1;
		}
	}

	/*
	 * In quirks mode an inline box, and the block, brings its strut only
	 * where it has text (or a forced break as its first content on the line)
	 * or horizontal borders or padding; a line of nothing else is as tall as
	 * its atomic pieces.
	 */
	quirk = tree->line_height_quirk;
	block_strut.above = *above;
	block_strut.below = *below;

	/*
	 * When none does, every piece stands on the line's baseline, and the line reaches as far as the strut, its pieces
	 * and the struts of the inline boxes around them (a text's own box reaches as far as the text, an edge's as itself).
	 * Each box's strut is held once: a walk out to the block stops at a box an earlier walk has met.
	 */
	line_reach.above = *above;
	line_reach.below = *below;
	held = !quirk;
	if (!moved) {
		walked.count = 0;
		for (index = 0; index < count; index++) {
			line->fragments[index].shift = 0;
			fragment = &line->fragments[index];
			if (!quirk || fragment->edge == 0 || !inline_quirky(fragment->box))
				inline_align_hold(&line_reach, &held, &reach[index], 0);
			start = fragment->box->parent;
			if (fragment->box->kind == LAYOUT_TEXT && start != NULL && start != box && fragment->box->style == start->style)
				start = start->parent;
			for (up = start; up != NULL && up != box && up->kind == LAYOUT_INLINE; up = up->parent) {
				if (inline_walked_met(&walked, up))
					break;
				if (quirk && inline_quirky(up))
					continue;
				inline_box_strut(tree, box, first, up, &strut);
				inline_align_hold(&line_reach, &held, &strut, 0);
			}
		}

		/* The boxes on the line with no piece: an empty one and those around it, the box around a forced break and those around that. */
		for (index = 0; index < unseen_count; index++) {
			up = inline_unseen_box(unseen, index, &kind);
			if (kind == 2 && quirk)
				continue;
			if (kind == 1) {
				if (!quirk || !inline_lone_covered(line, count, up)) {
					if (up == box)
						strut = block_strut;
					else
						inline_box_strut(tree, box, first, up, &strut);
					inline_align_hold(&line_reach, &held, &strut, 0);
				}
				if (up != box)
					up = up->parent;
			}
			for (; up != NULL && up != box && up->kind == LAYOUT_INLINE; up = up->parent) {
				if (inline_walked_met(&walked, up))
					break;
				if (quirk && inline_quirky(up))
					continue;
				inline_box_strut(tree, box, first, up, &strut);
				inline_align_hold(&line_reach, &held, &strut, 0);
			}
		}
		if (!held) {
			line_reach.above = 0;
			line_reach.below = 0;
		}
		*above = line_reach.above;
		*below = line_reach.below;
		*nodes = NULL;
		*node_count = 0;
		return 0;
	}

	/* Each piece's box. */
	owner = owner_room;
	if (count > INLINE_ALIGN_ROOM) {
		owner = malloc(count * sizeof(*owner));
		if (owner == NULL)
			return ENOMEM;
	}

	/* Each piece goes into its box: text into the inline box around it, an edge into its own box, an atomic piece is one. */
	list = room;
	capacity = INLINE_ALIGN_ROOM;
	used = 0;
	last = SIZE_MAX;
	for (index = 0; index < count; index++) {
		fragment = &line->fragments[index];

		/* Room for the piece's own box and every inline box around it. */
		need = 1;
		for (up = fragment->box->parent; up != NULL && up != box && up->kind == LAYOUT_INLINE; up = up->parent)
			need++;
		if (inline_align_grow(&list, room, &capacity, used, used + need) != 0) {
			if (owner != owner_room)
				free(owner);
			return ENOMEM;
		}
		if (fragment->box->kind == LAYOUT_TEXT)
			owner[index] = inline_align_node(list, &used, last, fragment->box->parent, box, 0);
		else
			owner[index] = inline_align_node(list, &used, last, fragment->box, box, 1);
		last = owner[index];
		if (quirk && fragment->edge != 0 && inline_quirky(fragment->box))
			continue;
		if (owner[index] == SIZE_MAX)
			inline_align_hold(&line_reach, &held, &reach[index], 0);
		else
			inline_align_hold(&list[owner[index]].reach, &list[owner[index]].held, &reach[index], 0);
	}

	/*
	 * The boxes on the line with no piece go in after the pieces' boxes,
	 * under the nearest box around them already in: an empty box, and the
	 * box around a forced break, which holds its strut.
	 */
	for (index = 0; index < unseen_count; index++) {
		start = inline_unseen_box(unseen, index, &kind);
		if (kind == 2 && quirk)
			continue;
		need = 0;
		last = SIZE_MAX;
		for (up = start; up != NULL && up != box && up->kind == LAYOUT_INLINE && last == SIZE_MAX; up = up->parent) {
			for (at = 0; at < used && list[at].box != up; at++)
				continue;
			if (at < used)
				last = at;
			else
				need++;
		}
		if (inline_align_grow(&list, room, &capacity, used, used + need) != 0) {
			if (owner != owner_room)
				free(owner);
			return ENOMEM;
		}
		at = start == box ? SIZE_MAX : inline_align_node(list, &used, last, start, box, 0);
		if (kind != 1 || (quirk && inline_lone_covered(line, count, start)))
			continue;
		if (at == SIZE_MAX) {
			inline_align_hold(&line_reach, &held, &block_strut, 0);
		} else {
			inline_box_strut(tree, box, first, start, &strut);
			inline_align_hold(&list[at].reach, &list[at].held, &strut, 0);
		}
	}

	/* An inline box reaches at least as far as its strut, whether or not it holds text (in quirks mode, where it counts). */
	for (index = 0; index < used; index++) {
		node = &list[index];
		if (node->box->kind == LAYOUT_INLINE && (!quirk || !inline_quirky(node->box))) {
			inline_box_strut(tree, box, first, node->box, &strut);
			inline_align_hold(&node->reach, &node->held, &strut, 0);
		}
	}

	/* In quirks mode, the marks of the boxes with no strut around one at the top or bottom. */
	line_edges = 0;
	line_marked = 0;
	if (quirk)
		inline_align_marks(tree, box, first, list, used, &line_edges);

	/*
	 * Inner boxes first (each comes after its parent): its shift from its
	 * parent's baseline, and its reach into its parent's.  Marks go out to
	 * the line with the shifts, and into each box at the top or bottom on
	 * the way, without moving the boxes they pass (one holding nothing moves
	 * as an empty one).
	 */
	tallest = 0;
	tallest_align = CSS_VALIGN_BASELINE;
	for (index = used; index > 0; index--) {
		node = &list[index - 1U];
		align = node->box->style->vertical_align;
		up = node->parent != SIZE_MAX ? list[node->parent].box : box;
		if (node->marked && inline_at_edge(node->box->style))
			inline_align_mark(&node->reach, &node->held, &node->mark, node->edges);
		if (inline_at_edge(node->box->style))
			inline_align_fit(&node->reach, &node->held, node->tallest, node->tallest_align);
		if (!node->held) {
			if (node->marked && align != CSS_VALIGN_BASELINE && !inline_at_edge(node->box->style))
				node->shift = inline_shift(tree, up, node->box->style, &node->reach);
			if (node->marked && central && !inline_at_edge(node->box->style))
				node->shift += inline_central_shift(tree, up, node->box);
		} else if (align == CSS_VALIGN_TOP || align == CSS_VALIGN_BOTTOM) {
			/*
			 * One at the top or bottom needs the box it goes by (the line, or the nearest around it also at the top or
			 * bottom) at least as tall as itself, and waits for that box's height; the boxes come last first, so of
			 * those as tall the first one stays.
			 */
			height = node->reach.above + node->reach.below;
			at = inline_align_gone_by(list, index - 1U);
			if (at == SIZE_MAX && height >= tallest) {
				tallest = height;
				tallest_align = align;
			} else if (at != SIZE_MAX && height >= list[at].tallest) {
				list[at].tallest = height;
				list[at].tallest_align = align;
			}
		} else {
			/* The others go by their parent's font and their own reach. */
			if (align != CSS_VALIGN_BASELINE)
				node->shift = inline_shift(tree, up, node->box->style, &node->reach);
			if (central)
				node->shift += inline_central_shift(tree, up, node->box);
			if (node->parent == SIZE_MAX)
				inline_align_hold(&line_reach, &held, &node->reach, node->shift);
			else
				inline_align_hold(&list[node->parent].reach, &list[node->parent].held, &node->reach, node->shift);
		}
		if (!node->marked)
			continue;
		if (node->parent == SIZE_MAX)
			inline_align_hold(&line_mark, &line_marked, &node->mark, node->shift);
		else
			inline_align_hold(&list[node->parent].mark, &list[node->parent].marked, &node->mark, node->shift);
	}
	if (line_marked)
		inline_align_mark(&line_reach, &held, &line_mark, line_edges);
	inline_align_fit(&line_reach, &held, tallest, tallest_align);
	if (!held) {
		line_reach.above = 0;
		line_reach.below = 0;
	}
	*above = line_reach.above;
	*below = line_reach.below;

	/*
	 * Outer boxes first: one at the top or the bottom goes to that edge of the box it goes by (the line, or the
	 * nearest around it also at the top or bottom) as though it stood on that box's baseline, and then moves with the
	 * boxes between them as well; the others add their parents' shifts.
	 */
	for (index = 0; index < used; index++) {
		node = &list[index];
		align = node->box->style->vertical_align;
		shift = node->parent != SIZE_MAX ? list[node->parent].shift : 0;
		if (!node->held || !inline_at_edge(node->box->style)) {
			node->shift += shift;
			continue;
		}
		at = inline_align_gone_by(list, index);
		if (align == CSS_VALIGN_TOP)
			node->shift = node->reach.above - (at != SIZE_MAX ? list[at].reach.above : *above) + shift;
		else
			node->shift = (at != SIZE_MAX ? list[at].reach.below : *below) - node->reach.below + shift;
	}

	/* Each piece stands on its box's baseline. */
	for (index = 0; index < count; index++)
		line->fragments[index].shift = owner[index] != SIZE_MAX ? list[owner[index]].shift : 0;
	if (owner != owner_room)
		free(owner);
	*nodes = list;
	*node_count = used;
	return 0;
}

/* Tells whether a block's lines are vertical ones of upright-or-mixed text, whose boxes line up by their central baselines. */
static int
inline_central(
	const struct layout_box *box)
{
	if (box->physical_style == NULL || box->physical_style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		return 0;
	return box->physical_style->writing_sideways == 0 && box->style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS;
}

/*
 * Finds where an inline flex or grid container on a line of central baselines has the line's alphabetic baseline, below its
 * content box's top, for its own central baseline (an item's middle, when no item has a line) to go to the middle of the
 * line's font.  Reports whether it is such a container and has one.
 */
static int
inline_central_items(
	const struct inline_cutter *cutter,
	const struct layout_box *box,
	layout_unit *baseline)
{
	layout_unit ascent;
	layout_unit descent;
	layout_unit middle;
	layout_unit unused;
	int central;
	int found;

	/* A container whose own lines run as the line's, on a line of upright-or-mixed text. */
	if (box->style->display != CSS_DISPLAY_INLINE_FLEX && box->style->display != CSS_DISPLAY_INLINE_GRID)
		return 0;
	central = inline_central(cutter->block) && inline_central(box);
	if (!central)
		return 0;

	/* Its central baseline. */
	found = layout_logical_central_baseline(box, 0, &middle);
	if (!found)
		return 0;

	/* The alphabetic baseline is half of what the ascent has more than the descent under the middle, toward the line's start in vertical-lr. */
	layout_strut(cutter->tree, cutter->block->style, &ascent, &descent, &unused);
	if (inline_mirrored(box))
		middle -= (ascent - descent) / 2;
	else
		middle += (ascent - descent) / 2;
	*baseline = middle - box->border[CSS_TOP] - box->padding[CSS_TOP];
	return 1;
}

/*
 * Finds how far down a box on a line of central baselines moves from where its vertical-align puts it by the alphabetic ones:
 * the middle of its font goes to the middle of its parent's, which vertical-align: middle too goes by.
 */
static layout_unit
inline_central_shift(
	const struct layout_tree *tree,
	const struct layout_box *parent,
	const struct layout_box *box)
{
	layout_unit ascent;
	layout_unit descent;
	layout_unit outer;
	layout_unit unused;
	int align;

	/* The parent's text's top and bottom are where they were. */
	align = box->style->vertical_align;
	if (align == CSS_VALIGN_TEXT_TOP || align == CSS_VALIGN_TEXT_BOTTOM)
		return 0;
	layout_strut(tree, parent->style, &ascent, &descent, &unused);
	outer = (ascent - descent) / 2;
	if (align == CSS_VALIGN_MIDDLE || align == CSS_VALIGN_WEBKIT_BASELINE_MIDDLE)
		return -outer;

	/* A box of its own was centered on the line's font, or stands on its text's baseline. */
	if (box->kind != LAYOUT_INLINE)
		return 0;
	layout_strut(tree, box->style, &ascent, &descent, &unused);
	return (ascent - descent) / 2 - outer;
}

/*
 * Measures an inline box's strut on a line of block: its font under its
 * line-height, which on the first line (first is the ::first-line's style,
 * else NULL) is the ::first-line's where the box has the block's, as its
 * text's is.
 */
static void
inline_box_strut(
	struct layout_tree *tree,
	const struct layout_box *block,
	const struct css_style *first,
	const struct layout_box *inner,
	struct inline_reach *strut)
{
	struct css_style lined;

	if (first != NULL && inner->style->line_height.unit == block->style->line_height.unit &&
	    inner->style->line_height.value == block->style->line_height.value) {
		lined = *inner->style;
		lined.line_height = first->line_height;
		inline_line_height(tree, &lined, &strut->above, &strut->below);
		return;
	}
	inline_line_height(tree, inner->style, &strut->above, &strut->below);
}

/* Makes room for need nodes, moving them off the stack (room) the first time they do not fit. */
static int
inline_align_grow(
	struct inline_align_node **list,
	struct inline_align_node *room,
	size_t *capacity,
	size_t used,
	size_t need)
{
	struct inline_align_node *grown;

	if (need <= *capacity)
		return 0;
	*capacity = *capacity * 2U > need ? *capacity * 2U : need;
	if (*list == room) {
		grown = malloc(*capacity * sizeof(*grown));
		if (grown != NULL)
			memcpy(grown, room, used * sizeof(*grown));
	} else {
		grown = realloc(*list, *capacity * sizeof(*grown));
	}
	if (grown == NULL) {
		if (*list != room)
			free(*list);
		return ENOMEM;
	}
	*list = grown;
	return 0;
}

/* Whether a walk of a line has met a box before (the struts from it out are then held), noting it when it has not. */
static int
inline_walked_met(
	struct inline_walked *walked,
	const struct layout_box *box)
{
	size_t have;
	size_t index;

	have = walked->count < INLINE_WALKED_ROOM ? walked->count : INLINE_WALKED_ROOM;
	for (index = 0; index < have; index++) {
		if (walked->boxes[index] == box)
			return 1;
	}
	walked->boxes[walked->count % INLINE_WALKED_ROOM] = box;
	walked->count++;
	return 0;
}

/* Whether an inline box has no horizontal borders or padding, which in quirks mode leaves its strut out where it has no text. */
static int
inline_quirky(
	const struct layout_box *box)
{
	return box->border[CSS_LEFT] == 0 && box->border[CSS_RIGHT] == 0 && box->padding[CSS_LEFT] == 0 && box->padding[CSS_RIGHT] == 0;
}

/*
 * Whether any of a line's pieces is inside a box (or is it), which then
 * brings no strut for the forced break in it in quirks mode; for an inline
 * box not itself at the line's top or bottom, one inside a box at the top
 * or bottom within it does not count (when the box is at the top or
 * bottom, those within it go by it and so count).
 */
static int
inline_lone_covered(
	const struct layout_line *line,
	size_t count,
	const struct layout_box *base)
{
	const struct layout_box *up;
	size_t index;
	int skip;

	skip = base->kind == LAYOUT_INLINE && !inline_at_edge(base->style);
	for (index = 0; index < count; index++) {
		for (up = line->fragments[index].box; up != NULL && up != base && (!skip || !inline_at_edge(up->style)); up = up->parent)
			continue;
		if (up == base)
			return 1;
	}
	return 0;
}

/*
 * Gives the innermost box an unseen box of a line brings the strut of, and
 * its kind: an empty inline box itself (0), the box around a forced break
 * (1), the box around a dropped trailing space (2).
 */
static const struct layout_box *
inline_unseen_box(
	const struct inline_unseen *unseen,
	size_t index,
	int *kind)
{
	if (index >= unseen->lone_count) {
		*kind = 2;
		return unseen->hang[index - unseen->lone_count].box->parent;
	}
	*kind = unseen->lone[index].brk;
	if (*kind)
		return unseen->lone[index].box->parent;
	return unseen->lone[index].box;
}

/*
 * Finds the node of a box on the line: an inline box up to the block, or
 * a piece's own box (own); SIZE_MAX stands for the block.  A new box goes
 * in with those around it not met before, each after its parent's (the
 * nodes have room for them).  last is the node of the line's previous
 * piece (SIZE_MAX: the block): the pieces come in the document's order,
 * so a box met before on the line is one around that piece, and is found
 * among the nodes from last outwards.
 */
static size_t
inline_align_node(
	struct inline_align_node *nodes,
	size_t *used,
	size_t last,
	const struct layout_box *box,
	const struct layout_box *block,
	int own)
{
	const struct layout_box *up;
	struct inline_align_node swap;
	size_t first;
	size_t parent;
	size_t index;
	size_t at;

	/* From the box outwards up to one around the previous piece, or to the block. */
	first = *used;
	parent = SIZE_MAX;
	for (up = box; up != NULL && up != block && (up->kind == LAYOUT_INLINE || (own && up == box)); up = up->parent) {
		for (at = last; at != SIZE_MAX && nodes[at].box != up; at = nodes[at].parent)
			continue;
		if (at != SIZE_MAX) {
			parent = at;
			break;
		}
		nodes[(*used)++].box = up;
	}

	/* The new ones go outermost first, each the parent of the next. */
	for (index = first, at = *used; index + 1U < at; index++, at--) {
		swap = nodes[index];
		nodes[index] = nodes[at - 1U];
		nodes[at - 1U] = swap;
	}
	for (index = first; index < *used; index++) {
		nodes[index].parent = index == first ? parent : index - 1U;
		nodes[index].reach.above = 0;
		nodes[index].reach.below = 0;
		nodes[index].shift = 0;
		nodes[index].held = 0;
		nodes[index].tallest = 0;
		nodes[index].tallest_align = CSS_VALIGN_BASELINE;
		nodes[index].marked = 0;
		nodes[index].edges = 0;
	}
	return *used > first ? *used - 1U : parent;
}

/* Grows a reach to hold another one, moved down by shift (the first one held sets it). */
static void
inline_align_hold(
	struct inline_reach *into,
	int *held,
	const struct inline_reach *reach,
	layout_unit shift)
{
	if (!*held || reach->above - shift > into->above)
		into->above = reach->above - shift;
	if (!*held || reach->below + shift > into->below)
		into->below = reach->below + shift;
	*held = 1;
}

/*
 * Marks, in quirks mode, the boxes with no strut of their own (no text,
 * no horizontal borders or padding) between each box at the line's top or
 * bottom and the box that one goes by (the nearest around it also at the
 * top or bottom, else the line): each takes its strut as its mark.  The
 * box gone by notes which edges go by it (line_edges for the line).  A box
 * with text is marked too, but its mark lies within its text's reach and
 * moves with it, so it changes nothing.
 */
static void
inline_align_marks(
	struct layout_tree *tree,
	const struct layout_box *block,
	const struct css_style *first,
	struct inline_align_node *list,
	size_t used,
	int *line_edges)
{
	struct inline_align_node *node;
	size_t index;
	size_t at;
	int edge;

	for (index = 0; index < used; index++) {
		if (!inline_at_edge(list[index].box->style))
			continue;
		edge = list[index].box->style->vertical_align == CSS_VALIGN_TOP ? INLINE_EDGE_TOP : INLINE_EDGE_BOTTOM;
		for (at = list[index].parent; at != SIZE_MAX && !inline_at_edge(list[at].box->style); at = list[at].parent) {
			node = &list[at];
			if (node->marked || node->box->kind != LAYOUT_INLINE || !inline_quirky(node->box))
				continue;
			inline_box_strut(tree, block, first, node->box, &node->mark);
			node->marked = 1;
		}
		if (at == SIZE_MAX)
			*line_edges |= edge;
		else
			list[at].edges |= edge;
	}
}

/* Holds the top of the marks where one at the top goes by, and their bottom where one at the bottom does, each as a point. */
static void
inline_align_mark(
	struct inline_reach *into,
	int *held,
	const struct inline_reach *mark,
	int edges)
{
	struct inline_reach point;

	if ((edges & INLINE_EDGE_TOP) != 0) {
		point.above = mark->above;
		point.below = -mark->above;
		inline_align_hold(into, held, &point, 0);
	}
	if ((edges & INLINE_EDGE_BOTTOM) != 0) {
		point.above = -mark->below;
		point.below = mark->below;
		inline_align_hold(into, held, &point, 0);
	}
}

/* Whether a style puts its box at the line's top or bottom. */
static int
inline_at_edge(
	const struct css_style *style)
{
	return style->vertical_align == CSS_VALIGN_TOP || style->vertical_align == CSS_VALIGN_BOTTOM;
}

/* The nearest box around a node that is also at the line's top or bottom (SIZE_MAX: none, the line). */
static size_t
inline_align_gone_by(
	const struct inline_align_node *list,
	size_t index)
{
	size_t at;

	for (at = list[index].parent; at != SIZE_MAX && !inline_at_edge(list[at].box->style); at = list[at].parent)
		continue;
	return at;
}

/*
 * Grows a reach (nothing when none is held yet) to be as tall as the tallest box at its top or bottom going by it:
 * downwards for one at the top, upwards for one at the bottom.  The others are then no taller than the reach.  When
 * one goes by, even one with no height, the reach is held; when none does (align is baseline), nothing changes.
 */
static void
inline_align_fit(
	struct inline_reach *reach,
	int *held,
	layout_unit tallest,
	int align)
{
	if (align == CSS_VALIGN_BASELINE)
		return;
	if (!*held) {
		reach->above = 0;
		reach->below = 0;
	}
	if (tallest > reach->above + reach->below && align == CSS_VALIGN_TOP)
		reach->below = tallest - reach->above;
	else if (tallest > reach->above + reach->below)
		reach->above = tallest - reach->below;
	*held = 1;
}

/*
 * Finds how far a piece's baseline sits below the line's (negative: above)
 * for vertical-align relative to the parent, which is the block holding
 * the line in this pass.
 */
static layout_unit
inline_shift(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct css_style *style,
	const struct inline_reach *reach)
{
	struct text_metrics metrics;
	struct text_font font;
	layout_unit half_x;
	layout_unit line_above;
	layout_unit line_below;
	layout_unit shift;
	int error;

	/* Each keyword moves the piece its own way. */
	shift = 0;
	switch (style->vertical_align) {
	case CSS_VALIGN_MIDDLE:
		/* The piece's middle goes to half the parent's x-height above the baseline. */
		half_x = inline_half_x_height(tree, box->style);
		shift = (reach->above - reach->below) / 2 - half_x;
		break;
	case CSS_VALIGN_WEBKIT_BASELINE_MIDDLE:
		/* The piece's middle goes to the parent's baseline. */
		shift = (reach->above - reach->below) / 2;
		break;
	case CSS_VALIGN_TEXT_TOP:
	case CSS_VALIGN_TEXT_BOTTOM:
		/* The parent's font's ascent and descent are its text's top and bottom. */
		layout_font_of(tree, box->style, &font);
		error = text_font_metrics(tree->text, &font, &metrics);
		if (error != 0)
			break;

		/* The piece's top goes to the text's top, or its bottom to the text's bottom. */
		if (style->vertical_align == CSS_VALIGN_TEXT_TOP) {
			shift = reach->above - (layout_unit)metrics.ascent * LAYOUT_UNIT;
		} else {
			shift = (layout_unit)metrics.descent * LAYOUT_UNIT - reach->below;
		}

		/* The shift is found. */
		break;
	case CSS_VALIGN_SUB:
		/* Lowered by a fifth of the parent's font size, as Chromium does. */
		shift = layout_from_px(box->style->font_size / 5.0f + 1.0f);
		break;
	case CSS_VALIGN_SUPER:
		/* Raised by a third of the parent's font size, as Chromium does. */
		shift = -layout_from_px(box->style->font_size / 3.0f + 1.0f);
		break;
	case CSS_VALIGN_LENGTH:
		/* Raised by a length, or by a percentage of the piece's own line height. */
		if (style->vertical_offset.unit == CSS_UNIT_PX) {
			shift = -layout_from_px(style->vertical_offset.value);
		} else if (style->vertical_offset.unit == CSS_UNIT_PERCENT) {
			inline_line_height(tree, style, &line_above, &line_below);
			shift = -layout_percent((line_above + line_below), style->vertical_offset.value, style->vertical_offset.offset);
		}

		/* The shift is found. */
		break;
	default:
		break;
	}

	/* Reports the shift. */
	return shift;
}

/*
 * Finds how far the baseline of an inline box with no piece on a line sits below its parent's (negative: above), as the
 * line put it: its strut is all it reaches.  One at the line's top or bottom goes by the line instead, and edge is set.
 */
layout_unit
layout_inline_empty_shift(
	const struct layout_tree *tree,
	const struct layout_line *line,
	const struct layout_box *box,
	int *edge)
{
	struct inline_reach reach;

	inline_line_height(tree, box->style, &reach.above, &reach.below);
	*edge = inline_at_edge(box->style);
	if (box->style->vertical_align == CSS_VALIGN_TOP)
		return reach.above - line->baseline;
	if (box->style->vertical_align == CSS_VALIGN_BOTTOM)
		return line->height - line->baseline - reach.below;
	return inline_shift(tree, box->parent, box->style, &reach);
}

/*
 * Measures half of a style's font's x-height: how far the middle of an
 * "x" is above the baseline.  The x-height is the font's own measure,
 * unrounded, as Chromium takes it; when the font has none, the top of the
 * drawn "x" stands for it, or a quarter of the font size when the glyph
 * cannot be drawn.
 */
static layout_unit
inline_half_x_height(
	const struct layout_tree *tree,
	const struct css_style *style)
{
	struct text_font font;
	struct text_glyph glyph;
	float x_height;
	int error;

	/* The font's own x-height, halved and rounded to a layout unit. */
	layout_font_of(tree, style, &font);
	if (text_font_x_height(tree->text, &font, &x_height) == 0)
		return layout_from_px(x_height / 2.0f);

	/* Otherwise the drawn "x" of the style's font, its top above the baseline. */
	error = text_glyph(tree->text, &font, 'x', 1, &glyph);
	if (error != 0 || glyph.top <= 0)
		return layout_from_px(style->font_size / 4.0f);
	return (layout_unit)glyph.top * LAYOUT_UNIT / 2;
}

/*
 * Tells whether a box's lines, laid out in the logical frame, are painted
 * mirrored: a vertical-lr block's lines run from its left, but its glyphs' tops
 * are on the right (sideways-lr turns them the other way).
 */
static int
inline_mirrored(
	const struct layout_box *box)
{
	const struct css_style *style;

	style = box->physical_style;
	if (style == NULL || style->writing_mode != CSS_WRITING_VERTICAL_LR)
		return 0;
	return style->writing_sideways != 1;
}

/* The distance from a line's start to its baseline, in the frame its box is laid out in. */
static layout_unit
inline_line_baseline(
	const struct layout_box *box,
	const struct layout_line *line)
{
	if (inline_mirrored(box))
		return line->height - line->baseline;
	return line->baseline;
}

/*
 * Places the inline blocks and the replaced pieces of a stacked line: each border box relative to
 * the block's content box, from the line's left and its piece's baseline.
 */
static void
inline_place_atomics(
	const struct layout_box *box,
	const struct layout_line *line)
{
	const struct layout_fragment *fragment;
	struct layout_box *atomic;
	size_t index;
	int mirrored;

	/* Whether the pieces' tops are at the lines' ends. */
	mirrored = inline_mirrored(box);

	/* Each one's margin box starts at its piece, its top its reach above the piece's baseline. */
	for (index = 0; index < line->fragment_count; index++) {
		fragment = &line->fragments[index];
		atomic = fragment->box;
		if ((!atomic->atomic && atomic->kind != LAYOUT_REPLACED) || fragment->edge != 0)
			continue;
		atomic->x = line->left + fragment->x + atomic->margin[CSS_LEFT];
		atomic->y = line->y + line->baseline + fragment->shift - fragment->ascent + atomic->margin[CSS_TOP];
		if (mirrored)
			atomic->y = line->y + line->height - line->baseline - fragment->shift - fragment->descent + atomic->margin[CSS_TOP];
	}
}

/* Measures how far a style's line reaches above and below the baseline, half-leading included. */
static void
inline_line_height(
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit *above,
	layout_unit *below)
{
	struct text_font font;

	/* The style's own font under the style's line-height. */
	layout_font_of(tree, style, &font);
	inline_font_extent(tree, &font, style, above, below);
}

/* Tells whether a block's lines can be trimmed: horizontal lines of its own, not those of a ruby annotation. */
static int
inline_trimmable(
	const struct layout_box *box)
{
	/* A vertical mapping, a vertical domain's logical frame and an annotation are left as they are. */
	if (box->vertical_inline || box->ruby_text)
		return 0;
	if (box->physical_style != NULL || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Succeeded: the lines are horizontal ones. */
	return 1;
}

/*
 * Tells how far above and below the baseline text-box-trim keeps a line: to
 * the metrics of the style's font that text-box-edge names (css-inline-3).
 * auto is text.
 */
static void
inline_trim_edges(
	const struct layout_tree *tree,
	const struct css_style *style,
	int edge,
	layout_unit *over,
	layout_unit *under)
{
	struct text_metrics metrics;
	struct text_font font;
	float height;
	int metric;
	int error;

	/* The font's ascent and descent, as the line's strut takes them (a font of no size has none). */
	layout_font_of(tree, style, &font);
	memset(&metrics, 0, sizeof(metrics));
	if (style->font_size != 0.0f) {
		error = text_font_metrics(tree->text, &font, &metrics);
		if (error != 0) {
			metrics.ascent = (int)style->font_size;
			metrics.descent = 0;
		}
	}

	/* Over the text: the ascent, unless a metric of the letters is named. */
	*over = (layout_unit)metrics.ascent * LAYOUT_UNIT;
	metric = CSS_TEXT_BOX_EDGE_OVER(edge);
	if (metric == CSS_TEXT_BOX_EDGE_CAP && style->font_size != 0.0f) {
		/* The cap height, or else the height of H. */
		error = text_font_cap_height(tree->text, &font, &height);
		if (error != 0)
			error = text_letter_height(tree->text, &font, 0x48U, &height);
		if (error == 0)
			*over = layout_from_px(height);
	} else if (metric == CSS_TEXT_BOX_EDGE_EX && style->font_size != 0.0f) {
		/* The x-height, or else the height of x. */
		error = text_font_x_height(tree->text, &font, &height);
		if (error != 0)
			error = text_letter_height(tree->text, &font, 0x78U, &height);
		if (error == 0)
			*over = layout_from_px(height);
	}

	/* Under the text: the baseline itself, or else the descent. */
	*under = (layout_unit)metrics.descent * LAYOUT_UNIT;
	metric = CSS_TEXT_BOX_EDGE_UNDER(edge);
	if (metric == CSS_TEXT_BOX_EDGE_ALPHABETIC)
		*under = 0;
}

/*
 * Takes from a block's height the room under the text of its last formatted
 * line, the one a line clamp ends it at when it has one.  The lines stay
 * where they are, and what is cut overflows the block.
 */
static void
inline_trim_end(
	const struct layout_tree *tree,
	struct layout_box *box)
{
	const struct layout_line *line;
	const struct css_style *style;
	layout_unit over;
	layout_unit under;
	layout_unit below;
	size_t count;
	int trimmable;

	/* Nothing to trim without the end side or without lines. */
	trimmable = inline_trimmable(box);
	if ((box->trim & CSS_TEXT_BOX_TRIM_END) == 0 || box->line_count == 0 || !trimmable)
		return;

	/* The last formatted line; a single line with no piece and no forced break is no line. */
	count = box->line_count;
	if (box->clamp_line != 0)
		count = (size_t)box->clamp_line;
	line = &box->lines[count - 1U];
	if (count == 1U && line->fragment_count == 0 && line->break_box == NULL)
		return;

	/* The metric under the text of the font of that line (the first line's is the ::first-line's). */
	style = box->style;
	if (count == 1U && box->first_line_style != NULL)
		style = box->first_line_style;
	inline_trim_edges(tree, style, box->style->text_box_edge, &over, &under);

	/* What the line keeps under its baseline past that metric goes (a line shorter than its glyphs grows the block). */
	below = line->height - line->baseline;
	box->height -= below - under;
	if (box->height < 0)
		box->height = 0;
}

/*
 * Measures the shape of a marker whose list style is a bullet or a disclosure triangle, for the block that carries it
 * and the font the marker is of.  Returns 0 for a picture, a number, a string or no marker, whose characters are drawn.
 */
int
layout_marker_symbol(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct text_font *font,
	struct layout_marker_symbol *symbol)
{
	const struct layout_box *owner;
	struct text_metrics metrics;
	int offset;
	int size;
	int error;

	/* The list item the marker is of, whose style names the shape. */
	memset(symbol, 0, sizeof(*symbol));
	if (box->marker_length == 0 || box->marker_picture_width != 0)
		return 0;
	owner = box;
	while (owner->style->display != CSS_DISPLAY_LIST_ITEM && owner->parent != NULL)
		owner = owner->parent;

	/* ::marker's content is drawn as its characters, whatever the list style. */
	if (owner->marker_content != NULL)
		return 0;
	symbol->kind = owner->style->list_style;

	/* A triangle is as large as two thirds of the font, and stands on the baseline. */
	if (symbol->kind == CSS_LIST_DISCLOSURE_CLOSED || symbol->kind == CSS_LIST_DISCLOSURE_OPEN) {
		symbol->width = (layout_unit)(font->size * 0.66f * (float)LAYOUT_UNIT);
		symbol->top = symbol->width;
		symbol->gap = 8 * LAYOUT_UNIT;
		if (box->style->list_style_inside)
			symbol->gap = (layout_unit)(font->size / box->style->zoom_eff * 0.4f * (float)LAYOUT_UNIT);
		return 1;
	}
	if (symbol->kind != CSS_LIST_DISC && symbol->kind != CSS_LIST_CIRCLE && symbol->kind != CSS_LIST_SQUARE)
		return 0;

	/* A bullet is a third of the font's ascent in whole pixels, at half of it. */
	error = text_font_metrics(tree->text, font, &metrics);
	if (error != 0)
		return 0;
	offset = metrics.ascent * 2 / 3;
	size = (offset + 1) / 2;
	symbol->width = size * LAYOUT_UNIT;
	symbol->top = (metrics.ascent - 3 * (metrics.ascent - offset) / 2) * LAYOUT_UNIT;
	symbol->bottom = symbol->top - symbol->width;
	symbol->gap = (offset + 7 - size) * LAYOUT_UNIT;
	if (box->style->list_style_inside)
		symbol->gap = ((int)font->size + 1) * LAYOUT_UNIT;

	/* Succeeded: the bullet's shape. */
	return 1;
}

/*
 * Measures a style's strut for the caret: the font's ascent and descent, and how far the style's line reaches
 * above the baseline (the caret's top is that far above the baseline less the ascent).
 */
void
layout_strut(
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit *ascent,
	layout_unit *descent,
	layout_unit *above)
{
	struct text_metrics metrics;
	struct text_font font;
	layout_unit below;

	/* The style's own font and line height. */
	layout_font_of(tree, style, &font);
	inline_font_extent(tree, &font, style, above, &below);

	/* The glyphs' own extent, as the fragments carry it. */
	*ascent = 0;
	*descent = 0;
	if (style->font_size == 0.0f || text_font_metrics(tree->text, &font, &metrics) != 0)
		return;
	*ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT;
	*descent = (layout_unit)metrics.descent * LAYOUT_UNIT;
}

/*
 * The height of a line with nothing on it around a box: the furthest reaches above and below the baseline of the struts of
 * the inline boxes around the box and of the block containing them, added.  A line height smaller than the glyphs puts one
 * of a strut's reaches on the other side of the baseline (it is negative), so the first strut is taken as it is.
 */
layout_unit
layout_empty_line_height(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *owner;
	layout_unit above;
	layout_unit below;
	layout_unit over;
	layout_unit under;
	int held;

	/* The inline boxes around it, and the first box outside them. */
	above = 0;
	below = 0;
	held = 0;
	for (owner = box->parent; owner != NULL; owner = owner->parent) {
		inline_line_height(tree, owner->style, &over, &under);
		if (!held || over > above)
			above = over;
		if (!held || under > below)
			below = under;
		held = 1;
		if (owner->kind != LAYOUT_INLINE)
			break;
	}

	/* Succeeded: the two reaches together. */
	return above + below;
}

/* Tells whether two pieces of text are of one box and drawn from the same faces, so that their lines reach as far. */
static int
inline_pieces_alike(
	const struct inline_piece *one,
	const struct inline_piece *other)
{
	int index;

	/* The box gives the line height, the font the metrics; an edge is no text. */
	if (one->box != other->box || one->edge != 0 || other->edge != 0)
		return 0;
	if (memcmp(&one->font, &other->font, sizeof(one->font)) != 0)
		return 0;

	/* The other faces the words draw from raise the line. */
	if (one->uses_fallback != other->uses_fallback || one->script_faces != other->script_faces)
		return 0;
	for (index = 0; index < INLINE_WEB_FACES; index++) {
		if (one->web_faces[index] != other->web_faces[index])
			return 0;
	}

	/* Succeeded: what one reaches the other does. */
	return 1;
}

/*
 * Measures how far a piece's line reaches above and below the baseline.
 *
 * With line-height: normal, a word drawn partly in the fallback face, the
 * colour emoji face, a script's face or another web font of its font-family
 * list also reaches as far as that face's own line does, as in Chromium,
 * where every font a run uses counts toward a normal line's height.
 */
static void
inline_piece_extent(
	struct layout_tree *tree,
	const struct inline_piece *piece,
	layout_unit *above,
	layout_unit *below)
{
	int face;
	int script;
	size_t index;

	/* The line of the piece's own style. */
	inline_line_height(tree, piece->box->style, above, below);

	/* A given line height is not raised by the fonts used. */
	if (piece->box->style->line_height.unit != CSS_UNIT_NORMAL)
		return;

	/* The fallback face at the piece's size raises the extent where it reaches further. */
	if ((piece->uses_fallback & INLINE_USES_FALLBACK) != 0) {
		face = TEXT_FACE_FALLBACK;
		if (piece->font.japanese && text_face_open(tree->text, TEXT_FACE_FALLBACK_JA))
			face = TEXT_FACE_FALLBACK_JA;
		inline_raise_extent(tree, piece, face, above, below);
	}

	/* The emoji face, the same way. */
	if ((piece->uses_fallback & INLINE_USES_EMOJI) != 0)
		inline_raise_extent(tree, piece, TEXT_FACE_EMOJI, above, below);

	/* So does each script's face the word draws from. */
	for (script = 0; script < TRUETYPE_SCRIPTS; script++) {
		if ((piece->script_faces & ((uint64_t)1 << script)) != 0)
			inline_raise_extent(tree, piece, TEXT_FACE_SCRIPT + script, above, below);
	}

	/* And each web font of the list it draws from. */
	for (index = 0; index < INLINE_WEB_FACES && piece->web_faces[index] != 0; index++)
		inline_raise_extent(tree, piece, (int)piece->web_faces[index], above, below);
}

/* Raises a piece's reach above and below the baseline to the line of a face at the piece's size, where that goes further. */
static void
inline_raise_extent(
	struct layout_tree *tree,
	const struct inline_piece *piece,
	int face,
	layout_unit *above,
	layout_unit *below)
{
	struct text_font font;
	layout_unit face_above;
	layout_unit face_below;

	/* The piece's font drawn from that face alone. */
	font = piece->font;
	font.face = face;
	font.composite = 0;
	inline_font_extent(tree, &font, piece->box->style, &face_above, &face_below);

	/* The further of the two on each side. */
	if (face_above > *above)
		*above = face_above;
	if (face_below > *below)
		*below = face_below;
}

/* Measures how far a font's line reaches above and below the baseline under a style's line-height. */
static void
inline_font_extent(
	const struct layout_tree *tree,
	const struct text_font *font,
	const struct css_style *style,
	layout_unit *above,
	layout_unit *below)
{
	struct text_metrics metrics;
	layout_unit content;
	layout_unit height;
	layout_unit leading;
	int error;

	/* A zero-sized font has no ascent or descent, even if rasterization uses a minimum glyph size. */
	if (style->font_size == 0.0f) {
		memset(&metrics, 0, sizeof(metrics));
		error = 0;
	} else {
		error = text_font_metrics(tree->text, font, &metrics);
	}
	if (error != 0) {
		metrics.ascent = (int)style->font_size;
		metrics.descent = 0;
		metrics.line_height = (int)style->font_size;
	}

	/* The glyphs' own height, from the ascent to the descent. */
	content = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;

	/* The used line height: normal, a multiple of the font size, or a length. */
	height = (layout_unit)metrics.line_height * LAYOUT_UNIT;
	if (style->line_height.unit == CSS_UNIT_NUMBER)
		height = layout_from_px(style->line_height.value * style->font_size);
	if (style->line_height.unit == CSS_UNIT_PX)
		height = layout_from_px(style->line_height.value);

	/* Half the leading goes above (to whole pixels), the rest below. */
	leading = height - content;
	*above = (layout_unit)metrics.ascent * LAYOUT_UNIT + layout_leading_above(leading);
	*below = height - *above;
}

/*
 * Returns the part of a line's leading (its height less the glyphs' own
 * height, negative when the line is shorter) that goes above the ascent:
 * half of it, floored to a whole pixel as in Chromium, so a baseline sits on
 * the same pixel there; the rest goes below.
 */
layout_unit
layout_leading_above(layout_unit leading)
{
	layout_unit half;

	half = leading / 2;
	if (half >= 0)
		return half / LAYOUT_UNIT * LAYOUT_UNIT;
	return -((-half + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT);
}

/*
 * Places the floats among a block's inline content (not inside boxes out of
 * the flow, inline blocks or other floats) from the first not placed up to
 * upto, each at its side no higher than top; those not met yet are laid out
 * (shrunk to fit) first.
 */
static int
inline_place_floats(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct wb_vector *floats,
	struct inline_float_walk *walk,
	size_t upto,
	layout_unit top)
{
	const struct inline_lone *items;
	layout_unit origin_x;
	layout_unit origin_y;
	int error;

	items = floats->items;
	origin_x = tree->origin_x;
	origin_y = tree->origin_y;
	for (; walk->placed < upto; walk->placed++) {
		error = 0;
		if (walk->placed >= walk->seen) {
			error = layout_shrink_to_fit(tree, items[walk->placed].box, box->width);
			tree->origin_x = origin_x;
			tree->origin_y = origin_y;
		}
		if (error == 0)
			error = layout_place_float(tree, items[walk->placed].box, top, box->width);
		if (error != 0)
			return error;
	}
	if (walk->seen < upto)
		walk->seen = upto;

	/* Succeeded: those floats are placed. */
	return 0;
}

/*
 * Meets the floats that come before the piece index on the line being made
 * (from start, at cursor, x wide so far, in line_width): each is laid out
 * and goes to its side at the line's top when the line has no content yet,
 * or when it fits beside what the line has (without the spaces at its end),
 * no float before it waits and nothing holds it below the line's top;
 * otherwise it waits to go below the line.  moved tells whether a float was
 * placed, which changes the line's room.
 */
static int
inline_meet_floats(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct inline_piece *pieces,
	size_t start,
	size_t index,
	const struct wb_vector *floats,
	struct inline_float_walk *walk,
	layout_unit cursor,
	layout_unit x,
	layout_unit line_width,
	int content,
	int *moved)
{
	const struct inline_lone *items;
	struct layout_box *side;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit outer;
	size_t back;
	int error;

	*moved = 0;
	items = floats->items;
	origin_x = tree->origin_x;
	origin_y = tree->origin_y;
	while (walk->seen < floats->count && items[walk->seen].at <= index) {
		side = items[walk->seen].box;
		error = layout_shrink_to_fit(tree, side, box->width);
		tree->origin_x = origin_x;
		tree->origin_y = origin_y;
		if (error != 0)
			return error;
		walk->seen++;

		/* A float after one that waits waits too. */
		if (walk->placed + 1U != walk->seen)
			continue;

		/* Beside the line's content, without its collapsed spaces at the end, and no lower than the line's top. */
		if (content) {
			for (back = index; back > start && (pieces[back - 1U].space || pieces[back - 1U].edge != 0); back--) {
				if (pieces[back - 1U].space)
					x = inline_pen_sub(x, pieces[back - 1U].width);
			}
			outer = inline_pen_clamp((int64_t)side->margin[CSS_LEFT] + (int64_t)side->border[CSS_LEFT] +
			    (int64_t)side->padding[CSS_LEFT] + (int64_t)side->width +
			    (int64_t)side->padding[CSS_RIGHT] + (int64_t)side->border[CSS_RIGHT] + (int64_t)side->margin[CSS_RIGHT]);
			if ((int64_t)x + (int64_t)outer > (int64_t)line_width || layout_float_floor(tree, side->style->clear) > cursor)
				continue;
		}
		error = layout_place_float(tree, side, cursor, box->width);
		if (error != 0)
			return error;
		walk->placed++;
		*moved = 1;
	}

	/* Succeeded: the floats met are placed or wait. */
	return 0;
}

/* Takes back the floats placed since the line being made began, which is made again. */
static void
inline_floats_undo(
	struct layout_tree *tree,
	struct inline_float_walk *walk)
{
	walk->placed = walk->mark_placed;
	walk->seen = walk->mark_seen;
	if (tree->floats != NULL && tree->floats->count > walk->mark_rects)
		tree->floats->count = walk->mark_rects;
}

/*
 * Tells whether the line just made (at before) has the room it was made in
 * once its own height is known: beside the shaped floats the room depends on
 * the band the line takes, which is known only after the line is made.
 */
static int
inline_line_settled(
	struct layout_tree *tree,
	const struct layout_box *box,
	const struct wb_vector *lines,
	layout_unit before,
	layout_unit line_left,
	layout_unit line_width)
{
	const struct layout_line *line;
	layout_unit left;
	layout_unit right;
	layout_unit width;

	/* Floats of plain boxes take the same room whatever the band. */
	if (lines->count == 0 || !layout_floats_shaped(tree))
		return 1;

	/* The room for the line's own height. */
	line = (const struct layout_line *)lines->items + (lines->count - 1U);
	layout_line_room(tree, before, before + (line->height > 0 ? line->height : 1), box->width, &left, &right);
	width = right - left;
	if (width < 0)
		width = 0;
	if (lines->count == 1U)
		inline_indent(box, &left, &width);
	return left == line_left && width == line_width;
}

/* Finds the room of a line starting at cursor: its left edge and width between the floats beside a line's height (the first line's indented); room is the width before the indent. */
static void
inline_room(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit cursor,
	layout_unit band,
	int first,
	layout_unit *left,
	layout_unit *width,
	layout_unit *room)
{
	layout_unit above;
	layout_unit below;
	layout_unit right;
	layout_unit taken;

	/* The band of a line of the block's own font, or of the height a line was found to have. */
	inline_line_height(tree, box->style, &above, &below);
	if (band < above + below)
		band = above + below;
	layout_line_room(tree, cursor, cursor + band, box->width, left, &right);

	/* The width between the edges. */
	*width = right - *left;
	if (*width < 0)
		*width = 0;
	*room = *width;
	if (first)
		inline_indent(box, left, width);

	/* A balanced paragraph's lines are narrowed (the room stays the one beside the floats). */
	if (box->balance == NULL)
		return;
	box->balance->taken = 0;
	if (box->balance->paragraph >= INLINE_BALANCE_PARAGRAPHS)
		return;
	taken = box->balance->narrow[box->balance->paragraph];
	if (taken > *width)
		taken = *width;
	box->balance->taken = taken;
	*width -= taken;
	if (inline_reorders(box))
		*left += taken;
}

/*
 * Indents the room of a block's first line by its text-indent, from the
 * start edge (the right one of a right-to-left block).
 */
static void
inline_indent(
	const struct layout_box *box,
	layout_unit *left,
	layout_unit *width)
{
	layout_unit indent;

	/* The indent, if the block's first line is its own. */
	indent = layout_text_indent(box, 1);
	if (indent == 0)
		return;

	/* The line starts that much further in. */
	if (box->style->direction != CSS_DIRECTION_RTL)
		*left += indent;
	*width -= indent;
	if (*width < 0)
		*width = 0;
}

/*
 * Finds the text-indent of a block's first line: pixels, or a percentage of
 * the block's width (none when the width is being measured, percent 0).  An
 * anonymous block after another box of its parent does not hold its
 * parent's first line, and a vertical line is not indented.
 */
layout_unit
layout_text_indent(
	const struct layout_box *box,
	int percent)
{
	const struct css_length *length;

	/* Only the first line of the block container. */
	if (box->vertical_inline)
		return 0;
	if (box->kind == LAYOUT_ANONYMOUS_BLOCK && box->parent != NULL && box->parent->first_child != box)
		return 0;

	/* Pixels, or a percentage (or a calculation with one) of the width. */
	length = &box->style->text_indent;
	if (!css_length_relative(length))
		return layout_from_px(length->value);
	if (!percent)
		return 0;
	return layout_length_percent(box->width, length);
}

/*
 * Finds the letter-spacing of a text's style, in layout units: pixels, or a
 * percentage of the font size.  The spacing follows each grapheme cluster of
 * a fragment's text (the last one too), the clusters counted from the
 * fragment's start.
 */
layout_unit
layout_letter_spacing(
	const struct css_style *style)
{
	const struct css_length *length;

	length = &style->letter_spacing;
	if (css_length_relative(length))
		return layout_from_px(css_length_at(length, style->font_size));
	return layout_from_px(length->value);
}

/*
 * Gives the letter-spacing that follows a cluster starting with a code point:
 * none after one drawn as nothing with no width, such as a soft hyphen or a
 * zero width space.
 */
layout_unit
layout_letter_after(
	layout_unit letter,
	uint32_t code_point)
{
	uint32_t character;
	int ignorable;

	/* Without letter-spacing there is nothing to ask the table about. */
	if (letter == 0)
		return 0;
	character = text_glyph_unsmall(code_point);
	ignorable = text_ignorable(character);
	if (ignorable)
		return 0;

	/* Succeeded: the spacing follows the cluster. */
	return letter;
}

/*
 * Gives the joins text_shape_begin takes for text set with a letter-spacing or
 * standing upright in a vertical line: either takes the face's optional
 * ligatures apart.  Every walk that measures or draws CSS text asks here, so
 * that they agree.
 * https://drafts.csswg.org/css-text-3/#letter-spacing-property
 */
unsigned
layout_shape_joins(
	layout_unit letter,
	int upright)
{
	/* The letters kept apart form no optional ligature. */
	if (letter != 0 || upright)
		return TEXT_SHAPE_NO_OPTIONAL_LIGATURES;
	return 0U;
}

/*
 * Tells whether a box's characters all stand upright: it is in a vertical line
 * whose glyphs may stand and its text-orientation is upright.
 * https://drafts.csswg.org/css-writing-modes-4/#text-orientation
 */
int
layout_stands_upright(
	const struct layout_box *box)
{
	const struct css_style *style;
	int combined;

	/* A combined box's characters advance side by side, not down the line. */
	combined = layout_combines(box);
	if (combined)
		return 0;

	/* A box of a vertical domain is laid out with a horizontal style; its own is kept. */
	style = box->style;
	if (box->physical_style != NULL)
		style = box->physical_style;

	/* A horizontal line has no upright text, and a sideways mode turns every glyph. */
	if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB || style->writing_sideways != 0)
		return 0;
	if (style->text_orientation != CSS_TEXT_ORIENTATION_UPRIGHT)
		return 0;

	/* Succeeded: every glyph stands. */
	return 1;
}

/*
 * Tells whether a text box's characters are combined upright: its
 * text-combine-upright is all and it is in a vertical line whose glyphs may stand.
 * https://drafts.csswg.org/css-writing-modes-4/#text-combine-upright
 */
int
layout_combines(
	const struct layout_box *box)
{
	const struct css_style *style;

	/* Only a text box that asks for it. */
	if (box->kind != LAYOUT_TEXT || box->style->text_combine != CSS_TEXT_COMBINE_ALL)
		return 0;

	/* A box of a vertical domain is laid out with a horizontal style; its own is kept. */
	style = box->style;
	if (box->physical_style != NULL)
		style = box->physical_style;

	/* A horizontal line and a sideways mode have nothing to combine. */
	if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB || style->writing_sideways != 0)
		return 0;

	/* Succeeded: its characters stand side by side. */
	return 1;
}

/*
 * Measures a combined fragment: the advances of its characters set side by
 * side (natural), and the width they are shown in (shown), which is at most a
 * tenth over the font size.  Returns 0 or an errno.
 */
int
layout_combined_width(
	struct text_system *text,
	const struct layout_fragment *fragment,
	layout_unit *natural,
	layout_unit *shown)
{
	struct text_glyph glyph;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	layout_unit wide;
	layout_unit most;
	int more;
	int error;

	/* The advances of the fragment's own characters, shaped as they are drawn. */
	wide = 0;
	text_shape_begin(&shape, text, &fragment->font, fragment->text, fragment->length, 0, fragment->length, layout_shape_joins(0, 0));
	for (more = text_shape_next(&shape, &shaped);
	     more > 0;
	     more = text_shape_next(&shape, &shaped)) {
		error = text_shaped_glyph(&shape, &shaped, &glyph);
		if (error != 0)
			return error;
		wide = layout_pen_advance(wide, (layout_unit)glyph.advance_units);
	}

	/* Wider characters are narrowed to fit. */
	most = layout_from_px(fragment->box->style->font_size * 1.1f);
	*natural = wide;
	*shown = wide;
	if (wide > most)
		*shown = most;

	/* Succeeded: both widths are known. */
	return 0;
}

/*
 * Gives how far the pen moves past a glyph of a box's text: the glyph's own
 * advance, or an em for a character standing upright in a vertical line (the
 * faces read here have no vertical metrics).  A mark of no advance adds none,
 * and an emoji's picture keeps its own.
 */
layout_unit
layout_glyph_advance(
	struct text_system *text,
	const struct layout_box *box,
	const struct text_font *font,
	uint32_t code_point,
	const struct text_glyph *glyph)
{
	int upright;

	/* Only an upright character advances by the em. */
	if (glyph->advance_units == 0 || TEXT_GLYPH_IS_EMOJI(code_point))
		return (layout_unit)glyph->advance_units;
	upright = layout_stands_upright(box);
	if (!upright)
		return (layout_unit)glyph->advance_units;

	/* The em of the face that draws the glyph, and what its alternates add down the line. */
	return (layout_unit)(text_face_size(text, glyph->face, font) * 64.0f + 0.5f) + (layout_unit)glyph->alternate_units;
}

/*
 * Finds the word-spacing of a text's style, in layout units: pixels, or a
 * percentage of the font size.  The spacing follows each word-separator
 * character (layout_word_separator), after its advance.
 */
layout_unit
layout_word_spacing(
	const struct css_style *style)
{
	const struct css_length *length;

	length = &style->word_spacing;
	if (css_length_relative(length))
		return layout_from_px(css_length_at(length, style->font_size));
	return layout_from_px(length->value);
}

/*
 * Finds the distance between the tab stops of a text's style, in layout
 * units, from the advance of its space: tab-size's number of spaces, each
 * with the letter-spacing and the word-spacing after it, or its length.
 */
static layout_unit
inline_tab_interval(
	const struct css_style *style,
	layout_unit space)
{
	double scaled;

	if (style->tab_size.unit == CSS_UNIT_PX)
		return inline_pen_clamp(layout_from_px(style->tab_size.value));
	scaled = ((double)space + (double)layout_letter_spacing(style) + (double)layout_word_spacing(style)) *
	    (double)style->tab_size.value;
	if (scaled != scaled)
		return 0;
	if (scaled >= (double)LAYOUT_PEN_MAX)
		return LAYOUT_PEN_MAX;
	if (scaled <= -(double)LAYOUT_PEN_MAX)
		return -LAYOUT_PEN_MAX;
	return (layout_unit)scaled;
}

/* Tells whether a character is a word separator, which the word-spacing follows (CSS Text: the space, the no-break space and five others). */
int
layout_word_separator(
	uint32_t code_point)
{
	/* A small capital's code point stands for its character. */
	code_point = text_glyph_unsmall(code_point);
	return code_point == 0x20U || code_point == 0xa0U || code_point == 0x1361U || code_point == 0x10100U ||
	    code_point == 0x10101U || code_point == 0x1039fU || code_point == 0x1091fU;
}

/* Tells whether an inline box paints something of its own (a background, a border, padding, an outline or a shadow) or clips what it holds (clip-path). */
static int
inline_decorated(
	const struct layout_box *box)
{
	int masked;
	int side;

	/* A clip-path or a mask. */
	masked = css_style_masked(box->style);
	if (box->style->clip_url != NULL || box->style->clip_shape != NULL || masked)
		return 1;

	if ((box->style->background_color >> 24) != 0 || layout_box_has_background(box))
		return 1;
	if (box->style->outline_width > 0 || box->style->shadow_count != 0)
		return 1;
	for (side = 0; side < 4; side++) {
		if (box->border[side] != 0 || box->padding[side] != 0)
			return 1;
	}
	return 0;
}

/* Hashes a box for the table of a line's decorations. */
static size_t
inline_decoration_hash(
	const struct layout_box *box)
{
	return (size_t)((((uintptr_t)box >> 4) * 0x9e3779b97f4a7c15ULL) >> 20);
}

/* Finds a box's record through the table of a line's decorations, or SIZE_MAX when it has none. */
PORTABLE_NOINLINE static size_t
inline_decoration_probe(
	const struct inline_decoration_work *list,
	const size_t *table,
	size_t mask,
	const struct layout_box *box)
{
	size_t slot;

	for (slot = inline_decoration_hash(box) & mask; table[slot] != 0; slot = (slot + 1U) & mask) {
		if (list[table[slot] - 1U].record.box == box)
			return table[slot] - 1U;
	}
	return SIZE_MAX;
}

/* Finds a box's record among a line's decorations (through the table when it has one), or SIZE_MAX when it has none. */
static size_t
inline_decoration_find(
	const struct inline_decoration_work *list,
	size_t used,
	const size_t *table,
	size_t mask,
	const struct layout_box *box)
{
	size_t at;

	if (table != NULL)
		return inline_decoration_probe(list, table, mask, box);
	for (at = 0; at < used; at++) {
		if (list[at].record.box == box)
			return at;
	}
	return SIZE_MAX;
}

/* Puts a record in the table of a line's decorations. */
PORTABLE_NOINLINE static void
inline_decoration_insert(
	size_t *table,
	size_t mask,
	const struct inline_decoration_work *list,
	size_t at)
{
	size_t slot;

	for (slot = inline_decoration_hash(list[at].record.box) & mask; table[slot] != 0; slot = (slot + 1U) & mask)
		continue;
	table[slot] = at + 1U;
}

/*
 * Makes room in the table of a line's decorations for one more record: a line of a few records has no table, and a
 * table is made (of all the records so far) when it gets more, and made again twice as big when it is half full.
 */
PORTABLE_NOINLINE static int
inline_decoration_table(
	size_t **table,
	size_t *mask,
	const struct inline_decoration_work *list,
	size_t used)
{
	size_t *grown;
	size_t size;
	size_t at;

	if (used < INLINE_DECORATION_SCAN || (*table != NULL && (used + 1U) * 2U <= *mask + 1U))
		return 0;
	size = *table == NULL ? INLINE_DECORATION_SCAN * 4U : (*mask + 1U) * 2U;
	grown = calloc(size, sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	free(*table);
	*table = grown;
	*mask = size - 1U;
	for (at = 0; at < used; at++)
		inline_decoration_insert(grown, *mask, list, at);
	return 0;
}

/*
 * Writes a line's records in the order they are painted in: by the depth of their boxes, an outer box before the
 * boxes inside it, and the boxes of one depth in the order the line met them.
 */
static int
inline_decoration_order(
	struct layout_decoration *out,
	struct inline_decoration_work *list,
	size_t used)
{
	size_t room[INLINE_ALIGN_ROOM];
	const struct layout_box *walker;
	size_t *start;
	size_t low;
	size_t high;
	size_t total;
	size_t count;
	size_t at;
	int sorted;

	/* A line of one record is in order already. */
	if (used == 1) {
		out[0] = list[0].record;
		return 0;
	}

	/* A box's depth is how many boxes it is inside. */
	for (at = 0; at < used; at++) {
		for (walker = list[at].record.box->parent; walker != NULL; walker = walker->parent)
			list[at].depth++;
	}

	/* Finds the shallowest and the deepest of the boxes, and whether they are in order already. */
	low = list[0].depth;
	high = low;
	sorted = 1;
	for (at = 1; at < used; at++) {
		if (list[at].depth < list[at - 1U].depth)
			sorted = 0;
		if (list[at].depth < low)
			low = list[at].depth;
		if (list[at].depth > high)
			high = list[at].depth;
	}

	/* Records already in order are copied as they are. */
	if (sorted) {
		for (at = 0; at < used; at++)
			out[at] = list[at].record;
		return 0;
	}

	/* Takes room to count the records of each depth (on the stack when the depths are few). */
	start = room;
	if (high - low + 1U > INLINE_ALIGN_ROOM) {
		start = malloc((high - low + 1U) * sizeof(*start));
		if (start == NULL)
			return ENOMEM;
	}
	memset(start, 0, (high - low + 1U) * sizeof(*start));

	/* Counts the records of each depth. */
	for (at = 0; at < used; at++)
		start[list[at].depth - low]++;

	/* Each depth's records start after those of the depths above it. */
	total = 0;
	for (at = 0; at <= high - low; at++) {
		count = start[at];
		start[at] = total;
		total += count;
	}

	/* Writes each record at the place of its depth, the records of one depth in the order they came. */
	for (at = 0; at < used; at++)
		out[start[list[at].depth - low]++] = list[at].record;

	/* Gives back the room taken for the counts. */
	if (start != room)
		free(start);

	/* Succeeded: the records are in painting order. */
	return 0;
}

/*
 * Takes a fragment into the record of a decorated inline box around it on a
 * line (made at the box's first fragment): the record's span grows to hold the
 * fragment, and the box's own text on the line sets how far it reaches.
 */
static int
inline_decoration_add(
	struct inline_decoration_list *decorations,
	const struct layout_fragment *fragment,
	struct layout_box *node)
{
	struct inline_decoration_work *found;
	layout_unit start;
	layout_unit end;
	layout_unit frag_end;
	size_t capacity;
	size_t at;
	int error;

	at = inline_decoration_find(decorations->list, decorations->used, decorations->table, decorations->mask, node);
	if (at == SIZE_MAX) {
		error = inline_decoration_table(&decorations->table, &decorations->mask, decorations->list, decorations->used);
		if (error != 0)
			return error;
		if (decorations->used == decorations->capacity) {
			capacity = decorations->capacity == 0 ? 4U : decorations->capacity * 2U;
			found = realloc(decorations->list, capacity * sizeof(*found));
			if (found == NULL)
				return ENOMEM;
			decorations->list = found;
			decorations->capacity = capacity;
		}
		at = decorations->used++;
		found = &decorations->list[at];
		memset(found, 0, sizeof(*found));
		found->record.box = node;
		found->record.x = fragment->x;
		found->record.width = fragment->width;
		if (decorations->table != NULL)
			inline_decoration_insert(decorations->table, decorations->mask, decorations->list, at);

		/* A box that repeats its borders and padding on each line has both of its sides on every one. */
		if (node->style->box_decoration_break == CSS_BOX_DECORATION_CLONE) {
			found->record.has_left = 1;
			found->record.has_right = 1;
		}
	}
	found = &decorations->list[at];

	/* Its span grows to hold the fragment. */
	start = found->record.x;
	end = inline_pen_add(found->record.x, found->record.width);
	if (fragment->x < start)
		start = fragment->x;
	frag_end = inline_pen_add(fragment->x, fragment->width);
	if (frag_end > end)
		end = frag_end;
	found->record.x = start;
	found->record.width = inline_pen_sub(end, start);
	if (fragment->box == node && (fragment->edge == 1 || fragment->edge == 2)) {
		if (inline_edge_left(node, fragment->edge))
			found->record.has_left = 1;
		else
			found->record.has_right = 1;
	}

	/* Its own text on the line reaches as far as the font its glyphs are in, on their baseline. */
	if (fragment->box->kind == LAYOUT_TEXT && fragment->box->parent == node) {
		if (!found->own || fragment->ascent > found->record.ascent)
			found->record.ascent = fragment->ascent;
		if (!found->own || fragment->descent > found->record.descent)
			found->record.descent = fragment->descent;
		if (!found->own)
			found->record.shift = fragment->shift;
		found->own = 1;
	}
	return 0;
}

/*
 * Finds, for a laid-out line, what each decorated inline box on it covers: the
 * span of its fragments (its left and right edges when the line holds them),
 * and how far they reach above and below the baseline.
 */
static int
inline_decorations(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_line *line,
	size_t count,
	const struct inline_align_node *nodes,
	size_t node_count)
{
	struct inline_decoration_list decorations;
	struct inline_decoration_work *list;
	struct layout_fragment *fragment;
	struct layout_box *node;
	layout_unit unused;
	size_t index;
	size_t at;
	int decorated;
	int error;

	/* A line of no inline boxes with decoration has none. */
	line->decorations = NULL;
	line->decoration_count = 0;
	memset(&decorations, 0, sizeof(decorations));
	error = 0;
	for (index = 0; index < count; index++) {
		fragment = &line->fragments[index];
		node = fragment->box;
		if (node->kind != LAYOUT_INLINE)
			node = node->parent;
		for (; node != NULL && node->kind == LAYOUT_INLINE; node = node->parent) {
			decorated = inline_decorated(node);
			if (!decorated)
				continue;
			error = inline_decoration_add(&decorations, fragment, node);
			if (error != 0)
				goto out;
		}
	}
	list = decorations.list;
	if (decorations.used == 0)
		goto out;

	/* A box with none of its own text on the line reaches as far as its style's font, on the baseline vertical-align gave it (at its first node). */
	for (at = 0; at < decorations.used; at++) {
		if (!list[at].own)
			layout_strut(tree, list[at].record.box->style, &list[at].record.ascent, &list[at].record.descent, &unused);
	}
	for (index = node_count; index > 0; index--) {
		at = inline_decoration_find(list, decorations.used, decorations.table, decorations.mask, nodes[index - 1U].box);
		if (at != SIZE_MAX && !list[at].own)
			list[at].record.shift = nodes[index - 1U].shift;
	}

	/* The records move into the arena with the line, an outer box's before those of the boxes inside it. */
	line->decorations = inline_store_take(tree, box, decorations.used * sizeof(*line->decorations), 0);
	if (line->decorations == NULL) {
		error = ENOMEM;
		goto out;
	}
	error = inline_decoration_order(line->decorations, list, decorations.used);
	if (error != 0) {
		line->decorations = NULL;
		goto out;
	}
	line->decoration_count = decorations.used;
out:
	free(decorations.table);
	free(decorations.list);

	/* Reports why the line's decorations could not be made. */
	if (error != 0)
		return error;

	/* Succeeded: the line holds its decorations (none when no box on it is decorated). */
	return 0;
}

/*
 * Finds a flex or grid container's first (or last) baseline below its content box's
 * top: the baseline its first (last) row's or line's baseline-aligned items
 * share, else the one of its startmost (endmost) item of that row, which a flex
 * container takes as the one at the physical start (a reversed direction or a right to left row
 * puts the start at the other end) (synthesized from its border
 * box's bottom when it has none).  Reports 1 when found, 0 when the
 * container has no item, and -1 when its items do not know their rows.
 */
static int
inline_items_baseline(
	const struct layout_box *box,
	layout_unit *baseline,
	int last,
	int vertical,
	int placed)
{
	const struct layout_box *child;
	const struct layout_box *best;
	layout_unit inner;
	int aligned;
	int best_aligned;
	int wanted_row;
	int flex;
	int row;
	int column;
	int reversed;
	int reversed_lines;
	int last_line;
	int last_item;
	int better;
	int any;
	int align;
	int item_last;
	int best_last;

	/*
	 * Where a flex container's start is: its lines and its items run the other way when its direction (or a right to
	 * left row, or a wrapped column's lines) is reversed.  The first baseline is the one of the line at the physical
	 * start and the item at its start; the last baseline the one at the other ends.
	 */
	flex = box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX;
	reversed = 0;
	reversed_lines = 0;
	column = 0;
	if (flex) {
		row = box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE;
		column = !row;
		reversed = box->style->flex_direction == CSS_FLEX_ROW_REVERSE || box->style->flex_direction == CSS_FLEX_COLUMN_REVERSE;
		reversed_lines = box->style->flex_wrap == CSS_FLEX_WRAP_REVERSE;
		if (row && box->style->direction == CSS_DIRECTION_RTL)
			reversed = !reversed;
		if (!row && box->style->direction == CSS_DIRECTION_RTL)
			reversed_lines = !reversed_lines;
	}
	last_line = last != reversed_lines;
	last_item = last != reversed;

	/* The line that holds an item at that end. */
	wanted_row = 0;
	any = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		any = 1;
		if (child->item_row > 0 && (wanted_row == 0 || (last_line ? child->item_row > wanted_row : child->item_row < wanted_row)))
			wanted_row = child->item_row;
	}

	/* Its items, one aligned by the baseline asked for first, then one aligned by the other baseline (a grid's), then the one at that end. */
	best = NULL;
	best_aligned = 0;
	best_last = last != 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || wanted_row == 0 || child->item_row != wanted_row)
			continue;
		align = child->style->align_self;
		item_last = (child->style->last_baselines & 8u) != 0;
		if (align == CSS_ALIGN_AUTO) {
			align = box->style->align_items;
			item_last = (box->style->last_baselines & 4u) != 0;
		}
		/* A last baseline is stored as the end alignment with its flag. */
		aligned = 0;
		if (align == CSS_ALIGN_BASELINE || (item_last && align == CSS_ALIGN_END))
			aligned = item_last == (last != 0) ? 2 : (child->item_row_span > 1 ? 0 : 1);
		if (flex && last && item_last && align != CSS_ALIGN_BASELINE)
			aligned = 2;

		/* A column has no item aligned across it by a baseline: its end item is the one. */
		if (column)
			aligned = 0;
		better = best == NULL || (last_item ? child->item_column > best->item_column : child->item_column < best->item_column);
		if (best == NULL || aligned > best_aligned || (aligned == best_aligned && better)) {
			best = child;
			best_aligned = aligned;
			best_last = aligned == 1 ? item_last : last != 0;
		}
	}
	if (best == NULL)
		return any ? -1 : 0;

	/* In a vertical container's logical frame the central baseline is a distance below the content box's top. */
	if (vertical == 2) {
		if (!layout_logical_central_baseline(best, best_last, &inner))
			inner = (best->border[CSS_TOP] + best->padding[CSS_TOP] + best->height + best->padding[CSS_BOTTOM] +
			    best->border[CSS_BOTTOM]) / 2;
		*baseline = best->y + inner;
		return 1;
	}

	/* In a vertical container the central baseline is a distance right of the content box's left edge. */
	if (vertical) {
		if (best->style->writing_mode != box->style->writing_mode || !layout_vertical_baseline(best, best_last, &inner))
			inner = best->border[CSS_LEFT] + best->padding[CSS_LEFT] + best->width + best->padding[CSS_RIGHT] +
			    best->border[CSS_RIGHT];
		*baseline = best->x + inner;
		return 1;
	}

	/* Its baseline, or its border box's bottom (an orthogonal item's always), below the container's content box's top. */
	if (best->style->writing_mode != box->style->writing_mode ||
	    !inline_border_baseline(best, &inner, best_last, placed)) {
		inner = best->border[CSS_TOP] + best->padding[CSS_TOP] + best->height + best->padding[CSS_BOTTOM] +
		    best->border[CSS_BOTTOM];
		if (box->physical_style != NULL && box->physical_style->writing_sideways != 1)
			inner = inline_item_made_baseline(box->physical_style, 0, inner);
	}
	*baseline = inline_child_top(best, placed) + inner;
	return 1;
}

/*
 * Tells how far below its parent's content box's top the layout put the top of a box.  The place of a box is that until
 * the final pass, which makes it one in the document and adds the box's offsets; placed is 1 for a box inside a block
 * that kept the layout of an earlier tree, which that tree's final pass did it to.
 */
static layout_unit
inline_child_top(
	const struct layout_box *child,
	int placed)
{
	return placed ? layout_placed_top(child) : child->y;
}

/*
 * Tells whether a table cell stays out of its row's baseline: one aligned to
 * the top, the middle or the bottom (any other vertical alignment is the
 * baseline's in a cell, CSS 2.2 section 17.5.3).
 */
static int
inline_cell_unaligned(
	const struct layout_box *cell)
{
	return cell->style->vertical_align == CSS_VALIGN_TOP || cell->style->vertical_align == CSS_VALIGN_MIDDLE ||
	    cell->style->vertical_align == CSS_VALIGN_BOTTOM;
}

/*
 * A row without baseline-aligned cells that have lines: the baseline is the lowest of its cells' content boxes' bottoms
 * (CSS 2.2 section 17.5.3), no lower than the row for a cell that spans others, or the row's top edge without a cell.
 */
static int
inline_row_synthesized(
	const struct layout_box *row,
	layout_unit *baseline,
	int placed)
{
	const struct layout_box *cell;
	layout_unit bottom;
	layout_unit lowest;

	*baseline = 0;
	for (cell = row->first_child; cell != NULL; cell = cell->next) {
		if (cell->out_of_flow || (cell->kind != LAYOUT_BLOCK && cell->kind != LAYOUT_ANONYMOUS_BLOCK))
			continue;
		bottom = inline_child_top(cell, placed) + cell->border[CSS_TOP] + cell->padding[CSS_TOP] + cell->height;
		lowest = row->height - cell->padding[CSS_BOTTOM] - cell->border[CSS_BOTTOM];
		if (row->height > 0 && bottom > lowest)
			bottom = lowest;
		if (bottom > *baseline)
			*baseline = bottom;
	}
	return 1;
}

/*
 * The row, or the group of rows, a table's first (or last) baseline comes
 * from: the one seen highest (or lowest), whatever the order in the
 * document.  NULL when the table has no row.
 */
static const struct layout_box *
inline_table_edge(
	const struct layout_box *table,
	int last,
	int placed)
{
	const struct layout_box *child;
	const struct layout_box *row;
	const struct layout_box *found;
	layout_unit top;
	layout_unit found_top;
	int rows;
	int better;

	found = NULL;
	found_top = 0;
	for (child = table->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;

		/* A row, or a group of rows with a row in it: a caption or an empty group has no baseline to give. */
		rows = child->style->display == CSS_DISPLAY_TABLE_ROW;
		if (child->style->display == CSS_DISPLAY_TABLE_ROW_GROUP) {
			for (row = child->first_child; row != NULL; row = row->next) {
				if (row->style->display == CSS_DISPLAY_TABLE_ROW)
					rows = 1;
			}
		}
		if (!rows)
			continue;

		/* The highest (or lowest) one; of two at one height, the first (or the last). */
		top = inline_child_top(child, placed);
		if (last)
			better = found == NULL || top >= found_top;
		else
			better = found == NULL || top < found_top;
		if (better) {
			found = child;
			found_top = top;
		}
	}
	return found;
}

/* Finds a laid out box's first and last baselines below its content box's top: the result has bit 1 for the first, bit 2 for the last, and bit 4 (it was looked for, for a record of the answer). */
unsigned
layout_inner_baselines(
	const struct layout_box *box,
	layout_unit *first,
	layout_unit *last)
{
	unsigned found;

	found = 4U;
	*first = 0;
	*last = 0;
	if (inline_first_baseline(box, first, 0, 0))
		found |= 1U;
	if (inline_last_baseline(box, last, 0, 0, 0))
		found |= 2U;
	return found;
}

/* Finds a laid out box's first baseline below its content box's top (a control's text, or its first line in the flow); placed is 1 for a box inside one that kept the layout of an earlier tree (inline_child_top). */
static int
inline_first_baseline(
	const struct layout_box *box,
	layout_unit *baseline,
	int depth,
	int placed)
{
	const struct layout_box *child;
	layout_unit inner;
	int contained;
	int found;
	int math;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* A box with layout containment exports no baseline. */
	contained = inline_hides_baseline(box);
	if (contained)
		return 0;

	/* An item a flex container put back from a layout of an earlier tree, or answered a size query of from its record, has the baseline kept with the answer (its content is not where this layout would put it). */
	if ((box->sized || (box->replayed && box->reuse_skipped)) && box->memo != NULL && box->memo->applied != NULL &&
	    (box->memo->applied->out.baselines & 4U) != 0U) {
		if ((box->memo->applied->out.baselines & 1U) == 0U)
			return 0;
		*baseline = box->memo->applied->out.first_baseline;
		return 1;
	}

	/* What a block that kept its layout holds is where the final pass of that tree put it. */
	placed = placed || box->reuse_skipped;

	/* A formula's baseline is the one math.c found. */
	math = layout_math_wanted(box);
	if (math) {
		*baseline = box->math_baseline;
		return 1;
	}

	/* A form control's text. */
	if (box->control != DOM_CONTROL_NONE) {
		if (!box->has_baseline)
			return 0;
		*baseline = inline_control_baseline(box);
		return 1;
	}

	/* A flex or grid container's: its first row's or line's (when its items know where they were put). */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		found = inline_items_baseline(box, baseline, 0, 0, placed);
		if (found >= 0)
			return found;
	}

	/* A table row's baseline is its baseline-aligned cells' first lines' (otherwise its first cell's bottom content edge). */
	if (box->style->display == CSS_DISPLAY_TABLE_ROW) {
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->out_of_flow || (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK))
				continue;
			if (inline_cell_unaligned(child))
				continue;
			if (inline_first_baseline(child, &inner, depth + 1, placed)) {
				*baseline = inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP] + inner;
				return 1;
			}
		}
		return inline_row_synthesized(box, baseline, placed);
	}

	/* A block of lines: its first line's baseline. */
	if (box->children_inline) {
		if (box->line_count == 0)
			return 0;
		*baseline = box->lines[0].y + inline_line_baseline(box, &box->lines[0]);
		return 1;
	}

	/* A table's first baseline is its highest row's, as the rows are seen. */
	if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) {
		child = inline_table_edge(box, 0, placed);
		if (child != NULL) {
			found = inline_first_baseline(child, &inner, depth + 1, placed);
			if (!found)
				return 0;
			*baseline = inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP] + inner;
			return 1;
		}
	}

	/* A block of blocks: the first child in the flow that has one (of the replaced ones, a control), below where that child's content starts. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE || (child->replaced && child->control == DOM_CONTROL_NONE))
			continue;
		if (inline_is_legend(box, child))
			continue;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;
		if (inline_first_baseline(child, &inner, depth + 1, placed)) {
			*baseline = inline_child_top(child, placed) + child->border[CSS_TOP] + child->padding[CSS_TOP] + inner;
			return 1;
		}
	}

	/* None. */
	return 0;
}

/* Counts the lines of a textarea's current value and reports the height of one line. */
static size_t
inline_textarea_lines(
	const struct layout_box *box,
	layout_unit *line_height)
{
	struct dom_element *element;
	const struct vm_string *attr;
	struct wb_units units;
	size_t lines;
	size_t index;
	int rows;
	uint16_t ch;

	/* Reads the rows attribute (default 2) to recover one line's height from natural_height. */
	rows = 2;
	if (box->node != NULL && box->node->type == DOM_ELEMENT) {
		element = (struct dom_element *)box->node;
		attr = dom_attribute_ascii(element, "rows");
		if (attr != NULL) {
			int parsed;

			parsed = 0;
			for (index = 0; index < attr->length; index++) {
				ch = vm_string_at(attr, index);
				if (ch < '0' || ch > '9')
					break;
				if (parsed < 10000)
					parsed = parsed * 10 + (int)(ch - '0');
			}
			if (parsed > 0)
				rows = parsed;
		}
	}
	*line_height = rows > 0 ? box->natural_height / (layout_unit)rows : 0;

	/* A textarea sized by its content has its line's height, whatever rows says. */
	if (box->field_line != 0)
		*line_height = box->field_line;

	/* Counts hard line breaks in the textarea's value (at least one line). */
	lines = 1U;
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return lines;
	wb_units_init(&units);
	if (dom_control_value((struct dom_element *)box->node, &units) == 0) {
		for (index = 0; index < units.length; index++) {
			ch = units.data[index];
			if (ch == '\n') {
				lines++;
			} else if (ch == '\r') {
				lines++;
				if (index + 1U < units.length && units.data[index + 1U] == '\n')
					index++;
			}
		}
	}
	wb_units_release(&units);

	/* Succeeded: reports the line count. */
	return lines;
}

/*
 * Finds a replaced box's baseline as a distance below the top of its border
 * box: a control's text's (its first or last line's in a textarea or list-box
 * select).  Reports whether it has one (an image or a control without text has
 * none).
 */
static int
inline_replaced_baseline(
	const struct layout_box *box,
	layout_unit *baseline,
	int last)
{
	const struct layout_list_row *row;
	layout_unit extent;
	layout_unit line_height;
	layout_unit y;
	size_t lines;

	/* A list-box select exports its first or last option's baseline, clamped to its border box. */
	if (box->control == DOM_CONTROL_SELECT && box->list_rows != NULL && box->list_rows->count > 0U) {
		row = &box->list_rows->row[last ? box->list_rows->count - 1U : 0U];
		y = box->border[CSS_TOP] + box->padding[CSS_TOP] + row->y + row->text_y + (row->line * 79) / 100;
		extent = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (y < 0)
			y = 0;
		if (y > extent)
			y = extent;
		*baseline = y;
		return 1;
	}
	if (box->control == DOM_CONTROL_NONE || !box->has_baseline)
		return 0;

	/* A textarea's last baseline is its last line's, clamped to its border box when scrolling. */
	y = box->border[CSS_TOP] + box->padding[CSS_TOP] + inline_control_baseline(box);
	if (last && box->control == DOM_CONTROL_TEXTAREA) {
		lines = inline_textarea_lines(box, &line_height);
		if (lines > 1U && line_height > 0)
			y += (layout_unit)(lines - 1U) * line_height;
		extent = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (y < 0)
			y = 0;
		if (y > extent)
			y = extent;
	}
	*baseline = y;
	return 1;
}

/*
 * Finds a laid out box's first baseline as a distance below the top of its
 * border box.  Reports whether it has one (an image, a control without
 * text or a box without lines has none).
 */
int
layout_first_baseline(
	const struct layout_box *box,
	layout_unit *baseline)
{
	return inline_border_baseline(box, baseline, 0, 0);
}

/* Finds a laid out box's first (or last) baseline as a distance below the top of its border box; placed as inline_child_top. */
static int
inline_border_baseline(
	const struct layout_box *box,
	layout_unit *baseline,
	int last,
	int placed)
{
	layout_unit extent;
	layout_unit inner;
	int contained;
	int found;

	/* A box with layout containment exports no baseline. */
	contained = inline_hides_baseline(box);
	if (contained)
		return 0;

	/* A replaced box has no baseline of its own, but a control's text does. */
	if (box->replaced)
		return inline_replaced_baseline(box, baseline, last);
	if (last)
		found = inline_last_baseline(box, &inner, 0, placed, 0);
	else
		found = inline_first_baseline(box, &inner, 0, placed);
	if (!found)
		return 0;

	/* Below the border and the padding, and no further than a box that scrolls reaches. */
	*baseline = box->border[CSS_TOP] + box->padding[CSS_TOP] + inner;
	if (layout_clips(box)) {
		extent = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (*baseline < 0)
			*baseline = 0;
		if (*baseline > extent)
			*baseline = extent;
	}
	return 1;
}

/*
 * Finds the first (or last) line's central baseline of a vertical box as a
 * distance right of its border box's left edge.  Reports whether it has one.
 */
static int inline_vertical_baseline(const struct layout_box *box, int last, layout_unit *offset);
static int inline_logical_central(const struct layout_box *box, int last, layout_unit *offset);

/* The central baseline of a vertical box as a distance right of its border box's left edge, no further than a box that scrolls reaches. */
int
layout_vertical_baseline(
	const struct layout_box *box,
	int last,
	layout_unit *offset)
{
	layout_unit extent;

	if (!inline_vertical_baseline(box, last, offset))
		return 0;
	if (layout_clips(box)) {
		extent = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		if (*offset < 0)
			*offset = 0;
		if (*offset > extent)
			*offset = extent;
	}
	return 1;
}

static int
inline_vertical_baseline(
	const struct layout_box *box,
	int last,
	layout_unit *offset)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit centre;
	layout_unit inner;
	int contained;
	int found;

	/* A box with layout containment exports no baseline. */
	contained = inline_hides_baseline(box);
	if (contained)
		return 0;

	/* A replaced box has no baseline. */
	if (box->replaced)
		return 0;

	/* A flex or grid container's: its items' (when they know where they were put). */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		found = inline_items_baseline(box, &inner, last, 1, 0);
		if (found > 0) {
			*offset = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + inner;
			return 1;
		}
		if (found == 0)
			return 0;
	}

	/* A block of lines: the line's baseline across it (a vertical box's lines keep their physical offset from the content box's left edge). */
	if (box->children_inline) {
		if (box->line_count == 0)
			return 0;
		line = last ? &box->lines[box->line_count - 1] : &box->lines[0];
		centre = line->y + inline_line_across(box, line, 0);
		*offset = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + centre;
		return 1;
	}

	/* A block of blocks: the first (or last) child in the flow that has one. */
	found = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE || child->replaced)
			continue;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;
		if (inline_is_legend(box, child))
			continue;
		if (!layout_vertical_baseline(child, last, &inner))
			continue;
		*offset = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + child->x + inner;
		found = 1;
		if (!last)
			break;
	}
	return found;
}

/*
 * Finds the first (or last) line's central baseline of a box laid out in its writing mode's logical frame
 * (a vertical box's grid layout) as a distance below the top of its border box.  Reports whether it has one.
 */
int
layout_logical_central_baseline(
	const struct layout_box *box,
	int last,
	layout_unit *offset)
{
	layout_unit extent;

	if (!inline_logical_central(box, last, offset))
		return 0;
	if (layout_clips(box)) {
		extent = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (*offset < 0)
			*offset = 0;
		if (*offset > extent)
			*offset = extent;
	}
	return 1;
}

static int
inline_logical_central(
	const struct layout_box *box,
	int last,
	layout_unit *offset)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit inner;
	int contained;
	int found;

	/* A box with layout containment exports no baseline. */
	contained = inline_hides_baseline(box);
	if (contained)
		return 0;

	if (box->replaced)
		return 0;

	/* A flex or grid container's: its items'. */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		found = inline_items_baseline(box, &inner, last, 2, 0);
		if (found > 0) {
			*offset = box->border[CSS_TOP] + box->padding[CSS_TOP] + inner;
			return 1;
		}
		if (found == 0)
			return 0;
	}
	if (box->children_inline) {
		if (box->line_count == 0)
			return 0;
		line = last ? &box->lines[box->line_count - 1] : &box->lines[0];
		*offset = box->border[CSS_TOP] + box->padding[CSS_TOP] + line->y + inline_line_across(box, line, 1);
		if (last && layout_multicol_wanted(box)) {
			layout_unit below;
			size_t at;

			for (at = 0; at < box->line_count; at++) {
				below = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->lines[at].y + inline_line_across(box, &box->lines[at], 1);
				if (below > *offset)
					*offset = below;
			}
		}
		return 1;
	}
	found = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE || child->replaced)
			continue;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;
		if (inline_is_legend(box, child))
			continue;
		if (!layout_logical_central_baseline(child, last, &inner))
			continue;
		inner += box->border[CSS_TOP] + box->padding[CSS_TOP] + child->y;
		if (!found || !last || !layout_multicol_wanted(box) || inner > *offset)
			*offset = inner;
		found = 1;
		if (!last)
			break;
	}
	return found;
}

/*
 * Finds a laid out box's last baseline as a distance below the top of its
 * border box.  Reports whether it has one.
 */
int
layout_last_baseline(
	const struct layout_box *box,
	layout_unit *baseline)
{
	return inline_border_baseline(box, baseline, 1, 0);
}

/*
 * Finds where an item of a flex container (or a grid) has its first (or last)
 * baseline across an axis of the container's coordinates (across is 1 for its
 * horizontal one), as a distance from the item's border box's left (or top)
 * edge, and whether its group is flush to the axis's end.  An axis across the
 * item's lines takes the item's line; one along them, or an item without a
 * line, takes a made baseline of the container's kind.  Reports whether the
 * baseline is one of the item's own lines, not a made one.
 */
int
layout_item_baseline(
	const struct layout_box *container,
	const struct layout_box *item,
	int across,
	int last,
	layout_unit *offset,
	int *at_end)
{
	const struct css_style *style;
	layout_unit total;
	int item_mode;
	int vertical;
	int item_vertical;
	int physical_across;
	int found;

	/* The container's physical style, and the two writing modes. */
	style = container->style;
	if (container->physical_style != NULL)
		style = container->physical_style;
	item_mode = layout_physical_mode(item);
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	item_vertical = item_mode != CSS_WRITING_HORIZONTAL_TB;

	/* The item's length along the axis. */
	total = item->border[CSS_TOP] + item->padding[CSS_TOP] + item->height + item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM];
	if (across)
		total = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->width + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];

	/* Whether the physical axis aligned is the one the item's lines follow one another on. */
	physical_across = across;
	if (vertical)
		physical_across = !across;

	found = 0;
	if (physical_across == item_vertical) {
		/* The item's own line, its group at the item's block start. */
		found = inline_item_line_baseline(container, item, last, total, offset);
		if (!vertical)
			*at_end = item_vertical && item_mode == CSS_WRITING_VERTICAL_RL;
		else if (item_vertical)
			*at_end = item_mode != style->writing_mode;
		else
			*at_end = style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1;
	} else {
		/* No line across: its group is at the container's start of the axis. */
		*at_end = across && style->direction == CSS_DIRECTION_RTL;
	}

	/* An item without a line there has a made baseline. */
	if (!found)
		*offset = inline_item_made_baseline(style, across, total);

	/* The last baselines' group is at the other end. */
	if (last)
		*at_end = !*at_end;
	return found;
}

/*
 * The distance from a vertical line's box's start to its baseline: the middle
 * of the block's font on it for upright text, the line's alphabetic baseline for sideways
 * text (logical is 1 for a box laid out in the logical frame).
 */
static layout_unit
inline_line_across(
	const struct layout_box *box,
	const struct layout_line *line,
	int logical)
{
	const struct css_style *style;
	layout_unit below;

	/* The style of the box whose line it is. */
	style = box->style;
	if (box->physical_style != NULL)
		style = box->physical_style;

	/* Below the glyphs' tops: the middle of the block's font for upright text, else the alphabetic baseline. */
	below = line->baseline;
	if (style->writing_sideways == 0 && style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS)
		below = line->central;

	/* sideways-lr turns the glyphs' top to the left, where its lines start. */
	if (style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1)
		return below;

	/* Turned clockwise, the glyphs' bottom is on the left: a vertical-rl line's end, a vertical-lr line's start. */
	if (logical && style->writing_mode == CSS_WRITING_VERTICAL_RL)
		return below;
	return line->height - below;
}

/*
 * The baseline of an item's own line across the axis aligned, as a distance
 * from its border box's start (total long).  Reports whether it has one.
 */
static int
inline_item_line_baseline(
	const struct layout_box *container,
	const struct layout_box *item,
	int last,
	layout_unit total,
	layout_unit *offset)
{
	const struct css_style *style;
	layout_unit first_inner;
	layout_unit last_inner;
	layout_unit inner;
	unsigned found;
	int central;
	int item_mode;
	int vertical;
	int item_vertical;

	/* The container's physical style, and the two writing modes. */
	style = container->style;
	if (container->physical_style != NULL)
		style = container->physical_style;
	item_mode = layout_physical_mode(item);
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	item_vertical = item_mode != CSS_WRITING_HORIZONTAL_TB;

	/* A horizontal item of a horizontal container: its first or last line (a control's text too). */
	if (!vertical && !item_vertical) {
		if (last)
			return layout_last_baseline(item, offset);
		return layout_first_baseline(item, offset);
	}

	/* A replaced box has no line across. */
	if (item->replaced)
		return 0;

	/* A vertical item of a horizontal container. */
	if (!vertical)
		return layout_vertical_baseline(item, last, offset);

	/* A vertical item of a vertical container, measured from its own block start. */
	if (item_vertical) {
		central = layout_logical_central_baseline(item, last, offset);
		if (!central)
			return 0;
		if (item_mode != style->writing_mode)
			*offset = total - (*offset - item->border[CSS_TOP] - item->padding[CSS_TOP] +
			    item->border[CSS_BOTTOM] + item->padding[CSS_BOTTOM]);
		return 1;
	}

	/* A horizontal item of a vertical container: its content's top is the frame's left (its right in sideways-lr). */
	found = layout_inner_baselines(item, &first_inner, &last_inner);
	inner = first_inner;
	if (last)
		inner = last_inner;
	if (last && (found & 2U) == 0U)
		return 0;
	if (!last && (found & 1U) == 0U)
		return 0;
	*offset = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + inner;
	if (style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1)
		*offset = total - (item->border[CSS_RIGHT] + item->padding[CSS_RIGHT] + inner);
	return 1;
}

/*
 * The baseline made for an item without one, by the container's writing mode:
 * the middle of its border box for upright vertical text, else its left edge
 * across a physical horizontal axis and its bottom edge along a vertical one.
 */
static layout_unit
inline_item_made_baseline(
	const struct css_style *style,
	int across,
	layout_unit total)
{
	/* A horizontal container: the left edge, or the bottom one. */
	if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		if (across)
			return 0;
		return total;
	}

	/* Upright vertical text is centred. */
	if (style->writing_sideways == 0 && style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS)
		return total / 2;

	/* The frame's horizontal axis is physical down (up in sideways-lr): its bottom edge. */
	if (across) {
		if (style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1)
			return 0;
		return total;
	}

	/* The frame's vertical axis is physical across, from the right in vertical-rl: the left edge. */
	if (style->writing_mode == CSS_WRITING_VERTICAL_RL)
		return total;
	return 0;
}

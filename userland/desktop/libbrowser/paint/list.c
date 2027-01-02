/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display list: a laid out page walked in painting order into
 * rectangles and runs of glyphs, and its text dump for the tests.
 *
 * The walk is CSS 2's painting order simplified: the canvas, then each
 * block's background and borders before its content, a block's children
 * in document order, and a block's lines after its own background.  The
 * positioned boxes, and the blocks whose opacity is under one (stacking
 * contexts stacked as positioned boxes with z-index 0, unless a scale, a
 * filter or a clip around them would not reach them), are painted apart,
 * each with its descendants that are not layers of their own, in the order
 * layout_stacking_order gives: those with a negative z-index before the
 * normal flow, the others after it.  A stacking context other than the
 * page's is painted in two turns when it holds negative layers: its own
 * background and borders, then (after those layers) its content.  A box that clips its overflow puts
 * its content between a clip to its padding box and the clip's end; a
 * positioned box is clipped by the clipping boxes around it that it does
 * not escape (an absolute box escapes those outside its containing block,
 * a fixed one up to the box that contains it, or all of them in the viewport, and a box
 * inside one escapes what it escapes).
 * A replaced box paints its background and borders, then its image over
 * its content box: a block one as a block does, an inline one where its
 * fragment is.  An inline block is painted as a block in its place among
 * its line's text.
 *
 * The decoration is made of the same rectangles, so that both
 * renderers draw it alike: a box with rounded corners fills its background
 * with one rounded rectangle (its corners anti-aliased by area, the same
 * formula in both renderers) and its borders are one such ring, or what the
 * border box's shape covers outside the padding box's, in rectangles a side
 * that turn the corners on the diagonals; a shadow is its box's shape spread and
 * offset, blurred by the renderer (it computes each pixel's share of the
 * shape under a Gaussian of half the blur radius); an outline is four rectangles around the border box (rows of
 * its corners as a border's around a round one); and
 * a box's opacity makes
 * a group of what is painted for it and its content, whose picture is drawn with
 * it; when none of the group's items covers another (a line of text, an icon) it
 * scales the alpha of each instead, which looks the same and takes no picture.  A
 * box of no opacity paints nothing.  A clip-path inset() clips the box's
 * painting, its shadows included, to its border box moved in (or out) by the
 * inset.
 */

#include "paint/paint.h"
#include "base/stats.h"
#include "canvas/canvas-log.h"
#include "svg/svg-filter-program.h"
#include "vector/vec-raster.h"
#include "paint/instance.h"
#include "paint/mapping.h"
#include "vector/vec-rrect.h"
#include "userland/desktop/artwork/compose.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The canvas color when neither the root nor the body has a background: white, or the dark scheme's. */
#define LIST_CANVAS_DEFAULT	0xffffffffU
#define LIST_CANVAS_DEFAULT_DARK	0xff121212U

/* The ground of the date field being edited, drawn as the highlight of selected text is. */
#define LIST_FIELD_HIGHLIGHT	0x59338fffU

/* How many spaces a tab stands for in preserved whitespace (as in the layout). */
#define LIST_TAB_SPACES		8

/* Pi, for the wave of a wavy decoration. */
#define LIST_PI			3.14159265f

/* The most a decoration line keeps away from the ink it skips on each side, in pixels (its thickness when thinner). */
#define LIST_SKIP_INK_MARGIN	13.0f

/* The coverage at which a glyph's pixel is ink that an underline or an overline skips. */
#define LIST_SKIP_INK_COVERAGE	64U

/* The visibility value that hides a box's own painting. */
#define LIST_VISIBILITY_HIDDEN	1

/* The largest font size a text item's glyphs are drawn at (the rasterizer draws none larger). */
#define LIST_TEXT_PIXELS_MAX	1024.0f

/* The most parts of a stretched operator's glyph drawn: taller ones end past any window. */
#define LIST_MATH_PARTS		512

/* The corners of a root's sign, and the lines through each row of pixels its coverage is sampled on. */
#define LIST_SURD_POINTS	9
#define LIST_SURD_LINES		4

/* The left of the least ink of a root's sign and its width, in em. */
#define LIST_SURD_LEAST		0.051f
#define LIST_SURD_WIDTH		0.71f

/* The most bands of pixel rows a root's sign is painted in (a taller one has bands of several rows), and the widest em it is drawn at. */
#define LIST_SURD_BANDS		4096
#define LIST_SURD_EM		2048.0f

/* The deepest boxes the search for the columns in use looks into. */
#define LIST_COLUMN_DEPTH	64

/* The most items of a faded group that are looked at for covering one another (each against the ones before it). */
#define LIST_FADE_BOXES		64

/* The color of the dots of a resize grip. */
#define LIST_GRIP_COLOR	0xff666666U

/* An opacity at or under which a box and its content are not painted at all. */
#define LIST_OPACITY_NONE	0.002f

/* The block of the arena of a run painted again alone (paint_regions_make): runs are small and many. */
#define LIST_REGION_BLOCK	4096U

/* How many stacking contexts that hold a blend are kept in a table (more are searched for). */
#define LIST_ISOLATORS_MAX	16

/* The deepest groups paint_list_remap looks through. */
#define PAINT_REMAP_DEPTH	256U

/* The most tiles one background image, or one box's border image, is painted in (a tiny tile over a huge page stops there). */
#define LIST_TILES_MAX		16384U

/* The largest drawing the page keeps of a vector picture, on a side and in all (a larger one is drawn smaller and stretched). */
#define LIST_VECTOR_SIDE	4096.0f
#define LIST_VECTOR_PIXELS	(2.0f * 1024.0f * 1024.0f)

/* The largest bitmap a border image's gradient is drawn in, on a side and in all (a larger area takes a smaller one, stretched). */
#define LIST_BORDER_GRADIENT_SIDE	4096.0f
#define LIST_BORDER_GRADIENT_PIXELS	(2.0f * 1024.0f * 1024.0f)

/* The pixels of the bitmap a gradient's tile is drawn in when it has more than a bitmap may (IMG_PIXELS_MAX), stretched over the tile. */
#define LIST_LARGE_GRADIENT_PIXELS	(2.0f * 1024.0f * 1024.0f)

/* The most pixels a clip-path's coverage is drawn in (stretched over a larger shape), and the longest side of a shape drawn at all. */
#define LIST_CLIP_PIXELS		(4.0f * 1024.0f * 1024.0f)
#define LIST_CLIP_SIDE			65536

/* The most rows a corner where two borders meet is drawn in (a taller one's rows are taller), and the most dashes along a side (a longer one's are further apart). */
#define LIST_CORNER_ROWS	16384
#define LIST_DASHES_MAX		262144

/* A gradient's tile of this many pixels or more is painted from a color ramp; a smaller one is drawn whole. */
#define LIST_RAMP_GRADIENT_PIXELS	(128 * 128)

/* How near a slice's edge comes to a whole texel to be taken as on it. */
#define LIST_BORDER_IMAGE_SLACK	0.01f

/* The farthest a border image's place or size reaches, in layout units (a farther one is off any screen and kept from the integer conversions). */
#define LIST_BORDER_IMAGE_REACH	1.0e9f

/* The farthest a shadow's offset or spread reaches, in pixels (a farther one is off any screen, and the shape's sums stay within a layout unit). */
#define LIST_SHADOW_LENGTH_MAX	1048576.0f

/* The farthest past its border box, in CSS pixels, that a <mask> element's drawing covers for a box's shadows and outline. */
#define LIST_MASK_REACH_MAX	1024.0f

/*
 * The background-clip of a layer that cuts nothing (mask-clip: no-clip), known in this file only.  A background layer's
 * 3 is text and CSS_MASK_NO_CLIP is 3 too, so a mask layer's no-clip is not copied into its base's clip as it is.
 */
#define LIST_CLIP_OPEN		4

/*
 * Which part of a block is being painted: the whole box; its own background
 * and borders, or what is inside it, while a stacking context's content waits
 * for its negative layers; or one painting phase of a block of a flow, whose
 * phases run across the whole flow (the backgrounds and borders of the in-flow
 * blocks, then the floats, then the inline content with the inline blocks and
 * the flex or grid items).
 * https://drafts.csswg.org/css2/#elaborate-stacking-contexts
 */
#define LIST_BOX_FULL		0
#define LIST_BOX_DECORATION	1
#define LIST_BOX_INLINE		2
#define LIST_FLOW_BLOCKS	3
#define LIST_FLOW_FLOATS	4
#define LIST_FLOW_INLINE	5

/*
 * The colors of the form controls' own look, as Chromium draws them
 * (0xAARRGGBB): a checkbox's frame and inside, a checked one's fill, and a
 * field's placeholder.
 */
#define LIST_PLACEHOLDER_COLOR	0xff757575U

/* Inner frame color drawn around sized broken-image placeholders without alt text. */
#define LIST_BROKEN_FRAME_COLOR	0xffc0c0c0U

/*
 * Four-color palette for the 16x16 broken-image icon: gray 1px border, white
 * interior, green bottom mountain triangles, and dark-gray diagonal crack.
 */
static const uint32_t list_broken_palette[4] = {
	0xff808080U,
	0xffffffffU,
	0xff4f8f57U,
	0xff505050U
};

/*
 * Original 16x16 broken-image glyph rows indexed into list_broken_palette ('0'..'3').
 * Emitted as horizontal run rectangles scaled by the box's effective zoom.
 */
static const char *const list_broken_rows[16] = {
	"0000000000000000",
	"0111111111111130",
	"0111111111111310",
	"0111111111113110",
	"0111111111131110",
	"0111111111131110",
	"0111111111311110",
	"0111111113111110",
	"0111111131111110",
	"0111211131121110",
	"0112221311222110",
	"0122222312222210",
	"0122222122222210",
	"0122222222222210",
	"0122222222222210",
	"0000000000000000"
};

/* The colors of those controls in one color scheme: a checkbox's frame, inside, checked fill, mark, disabled variants, and a list's rows. */
struct list_control_colors {
	uint32_t button_frame;
	uint32_t button_disabled;
	uint32_t frame;
	uint32_t field;
	uint32_t checked;
	uint32_t mark;
	uint32_t disabled_frame;
	uint32_t disabled_field;
	uint32_t disabled_checked;
	uint32_t row_chosen;
	uint32_t row_chosen_text;
	uint32_t row_disabled_text;
	uint32_t row_active;
	uint32_t row_active_text;
};

/* The strokes of a checked checkbox's tick, and of a select's arrow, in shares of the square they are drawn in (list_strokes). */
static const float list_tick[2][4][2] = {
	{ { 0.2566f, 0.4434f }, { 0.4300f, 0.6168f }, { 0.4066f, 0.8198f }, { 0.1434f, 0.5566f } },
	{ { 0.3934f, 0.5802f }, { 0.7375f, 0.1500f }, { 0.8625f, 0.2500f }, { 0.4066f, 0.8198f } }
};
static const float list_select_mark[2][4][2] = {
	{ { 0.19f, 0.22f }, { 0.55f, 0.60f }, { 0.50f, 0.82f }, { 0.04f, 0.34f } },
	{ { 0.81f, 0.22f }, { 0.50f, 0.55f }, { 0.50f, 0.82f }, { 0.96f, 0.34f } }
};

/* How round the corners of the theme's buttons and fields are, in its pixels. */
#define LIST_CONTROL_RADIUS	2

/* The colors of a file input's button: its ground, its frame and its label. */
struct list_file_colors {
	uint32_t ground;
	uint32_t frame;
	uint32_t label;
};

/* Those colors in the light and in the dark scheme, then the same ones disabled (at three tenths of their alpha). */
static const struct list_file_colors list_file_palette[2][2] = {
	{ { 0xffefefefU, 0xff767676U, 0xff000000U }, { 0xff6b6b6bU, 0xff6b6b6bU, 0xffffffffU } },
	{ { 0x4defefefU, 0x4d767676U, 0x4d101010U }, { 0x4d6b6b6bU, 0x4d6b6b6bU, 0x4dffffffU } }
};

/* The controls' colors in the light scheme and in the dark one. */
static const struct list_control_colors list_control_light = {
	0xff767676U, 0x4dc6c6c6U, 0xff767676U, 0xffffffffU, 0xff0075ffU, 0xffffffffU, 0xffc5c5c5U, 0xfff5f5f5U, 0xffcbcbcbU,
	0xffcececeU, 0xff101010U, 0xff808080U, 0xff1967d2U, 0xffffffffU
};
static const struct list_control_colors list_control_dark = {
	0xff6b6b6bU, 0xff363636U, 0xff858585U, 0xff3b3b3bU, 0xff99c8ffU, 0xff3b3b3bU, 0xff626262U, 0xff363636U, 0xff757575U,
	0xff545454U, 0xffffffffU, 0xffaaaaaaU, 0xff99c8ffU, 0xff3b3b3bU
};

/* The colors a control takes while the pointer is on it or presses it: its frame, a checkbox's checked fill, a button's frame and its ground. */
struct list_state_colors {
	uint32_t frame;
	uint32_t checked;
	uint32_t button_frame;
	uint32_t button;
};

/* Those colors in the light and in the dark scheme, hovered, then pressed. */
static const struct list_state_colors list_state_palette[2][2] = {
	{ { 0xff4f4f4fU, 0xff005cc8U, 0xff4f4f4fU, 0xffe5e5e5U }, { 0xff8d8d8dU, 0xff3793ffU, 0xff8d8d8dU, 0xfff5f5f5U } },
	{ { 0xffacacacU, 0xffd1e6ffU, 0xff7b7b7bU, 0xff7b7b7bU }, { 0xff6e6e6eU, 0xff61a9ffU, 0xff616161U, 0xff616161U } }
};

/*
 * A slider's colors in the light scheme and in the dark one: its track, the
 * part of it before the thumb (and the thumb), and the track's frame, at
 * rest, disabled, with the main button held on it, and with the pointer on
 * it (LIST_RANGE_*).
 */
struct list_range_colors {
	uint32_t track[4];
	uint32_t value[4];
	uint32_t frame[4];
};

/* How much a fill and what lies next to it have to differ for a control to keep its own scheme, and how far the lightness of a hovered or a pressed one's fill moves. */
#define LIST_ACCENT_CONTRAST	3.0
#define LIST_ACCENT_STEP	0.11

static const struct list_range_colors list_range_light = {
	{ 0xffefefefU, 0x4defefefU, 0xfff5f5f5U, 0xffe5e5e5U }, { 0xff0075ffU, 0xffcbcbcbU, 0xff3793ffU, 0xff005cc8U }, { 0x80767676U, 0x4d767676U, 0x808d8d8dU, 0x804f4f4fU }
};
static const struct list_range_colors list_range_dark = {
	{ 0xff3b3b3bU, 0xff363636U, 0xff3b3b3bU, 0xff3b3b3bU }, { 0xff99c8ffU, 0xff757575U, 0xff61a9ffU, 0xffd1e6ffU }, { 0xff858585U, 0xff626262U, 0xff6e6e6eU, 0xffacacacU }
};

/* How many of the moving block of an indeterminate progress bar its length is. */
#define LIST_PROGRESS_BLOCKS	5

/* How thick a slider's track is and how wide its thumb, in pixels at its zoom. */
#define LIST_RANGE_TRACK	8

/* Which of a slider's colors it is drawn in. */
#define LIST_RANGE_REST		0
#define LIST_RANGE_DISABLED	1
#define LIST_RANGE_PRESSED	2
#define LIST_RANGE_HOVERED	3

/* A slider's track or thumb being painted (list_part_begin): where its items start, its group and its clip-path. */
struct list_part {
	size_t group_at;
	size_t first;
	int grouped;
	int clipped;
};

/*
 * A video's captions: the most cues placed and lines of one cue, the most code
 * units one line holds, the letters' size as a share of the video's height,
 * a line's box, and the colors of a line's ground and words.
 */
#define LIST_CAPTIONS		32U
#define LIST_CAPTION_LINES	16U
#define LIST_CAPTION_UNITS	512U
#define LIST_CAPTION_FONT	0.05f
/*
 * A caption line's box, as a share of the letters' size: the line height of the
 * sans-serif other browsers on Linux draw captions with, so that a cue's line
 * number stands for the same place as in them (the system's font has a lower
 * line height).
 */
#define LIST_CAPTION_BOX	(10.0f / 9.0f)
#define LIST_CAPTION_GROUND	0xcc000000U
#define LIST_CAPTION_COLOR	0xffffffffU

/* One line of a caption: the code units of the cue it shows and how wide they are. */
struct list_caption_line {
	size_t start;
	size_t end;
	layout_unit width;
};

/* The place a caption's cue took, from the video's top left, which the cues after it keep out of. */
struct list_caption_place {
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
};


/* A select's arrow: how far the square it is drawn in is from the padding box's side, and the side of that square, in pixels. */
#define LIST_ARROW_GAP		3
#define LIST_ARROW_WIDTH	10

/*
 * A list box's scroll bar: its track and its arrows and thumb in the light
 * and the dark scheme, and the arrow's base and rows and the thumb's width in
 * pixels (scrollbar-width auto, then thin), as in Chromium's Linux theme.
 */
#define LIST_BAR_TRACK		0xfffcfcfcU
#define LIST_BAR_TRACK_DARK	0xff2c2c2cU
#define LIST_BAR_MARK		0xff8b8b8bU
#define LIST_BAR_MARK_DARK	0xff9f9f9fU
#define LIST_BAR_ARROW		9
#define LIST_BAR_ARROW_ROWS	5
#define LIST_BAR_THUMB		9
#define LIST_BAR_THIN_ARROW	6
#define LIST_BAR_THIN_ARROW_ROWS	3
#define LIST_BAR_THIN_THUMB	6

/* An open select picker's frame, ground and scroll thumb. */
#define LIST_PICKER_FRAME	0xff767676U

/* The room a field with suggestions keeps for their indicator, in CSS pixels. */
#define LIST_SUGGEST_ROOM	18

/* The most ticks a slider draws, and their colour. */
#define LIST_RANGE_TICKS	1000
#define LIST_RANGE_TICK	0xff858585U
#define LIST_PICKER_GROUND	0xffffffffU
#define LIST_PICKER_THUMB	0xff9e9e9eU

/* A calendar's ground under the pointer, a day of another month and one that cannot be chosen. */
#define LIST_CALENDAR_HOVER	0xffe6e6e6U
#define LIST_CALENDAR_DIM	0xff767676U
#define LIST_CALENDAR_DISABLED	0xffbdbdbdU

/* The bubble of an invalid control's message: its frame, ground, mark and text. */
#define LIST_BUBBLE_FRAME	0xff6b6b6bU
#define LIST_BUBBLE_GROUND	0xffffffffU
#define LIST_BUBBLE_MARK	0xfff29900U
#define LIST_BUBBLE_TEXT	0xff202124U

/* The smallest video, in pixels, that a layer below the window shows. */
#define LIST_VIDEO_WIDTH_MIN	160.0f
#define LIST_VIDEO_HEIGHT_MIN	90.0f

/*
 * What a walk of the box tree carries: the list being filled, the text
 * system that measures the glyphs, the box whose background went to the
 * canvas (and is not painted again), and the first error.
 */
struct list_text_fill;

/* How many of the gradients drawn last a walk keeps for the boxes after them. */
#define LIST_GRADIENTS_KEPT	8

/* A gradient drawn, the list its bitmap lasts as long as (NULL: an empty place), and the bitmap. */
struct list_gradient_kept {
	const struct paint_list *list;
	const struct css_gradient *gradient;
	const struct img_bitmap *bitmap;
};

struct list_walk {
	struct paint_list *list;
	struct text_system *text;
	const struct layout_box *canvas_box;
	layout_unit viewport_width;
	layout_unit viewport_height;
	int error;
	/* Whether a box painted has a clip-path url() or a <mask> element's mask (paint_list.url_clips). */
	int url_clips;
	/* While a view transition is painted: the tree, its transition, whether the named boxes are left out, and the box captured. */
	const struct layout_tree *tree;
	const struct layout_tree *source;
	const struct layout_transition *transition;
	int vt_hide;
	/* How many boxes of the tree blend with what is under them (mix-blend-mode): only then do stacking contexts isolate what they hold. */
	int blends;
	/* The stacking contexts (not the root) that hold a box that blends, as many as fit; when more do, isolators_full is set and the tree is searched for each. */
	const struct layout_box *isolators[LIST_ISOLATORS_MAX];
	int isolator_count;
	int isolators_full;
	int vt_capturing;
	const struct layout_box *vt_capture;
	/* The box painted without its own transform, which the transition's group gives it: the one captured (NULL: none). */
	const struct layout_box *vt_plain;
	/* Whether the loop over the layers opens and closes a layer's filter group (so its positioned descendants are inside it). */
	int loop_groups;
	/* The layers whose filter groups are open in that loop. */
	const struct layout_box *groups[16];
	/* The gradients drawn last, and the place the next one takes. */
	struct list_gradient_kept gradients[LIST_GRADIENTS_KEPT];
	unsigned gradient_next;
	/* The index of each open group's PAINT_GROUP item, which is fitted to what it holds when it ends. */
	size_t group_items[16];
	/* How many clips were added around each open group (those of the boxes around its box, which cut it after it is filtered or turned). */
	int group_clips[16];
	/* The box of the innermost overflow clip that cuts all an open group holds: added around it or around a group it is in (NULL: none). */
	const struct layout_box *group_cut[16];
	/* Past the last turn of the painting order walked, in which a group that opens looks for what it will hold. */
	const struct layout_stack_entry *turns_end;
	/* Where an open group's box of a line (an inline replaced box) was placed by its line (group_placed: it was). */
	layout_unit group_x[16];
	layout_unit group_y[16];
	int group_placed[16];
	int group_depth;
	/* Whether the walk gives the items the pins of their boxes (only the normal pass of paint_build_items; a copy of the walk and a walk without a source tree never do), the runs of items that have one pin, and the pin of the run now. */
	int pinning;
	struct wb_vector pin_runs;
	uint32_t pin_now;
	/* The backgrounds cut to the text of their boxes, the last recorded first (in the list's arena: a copy of the walk adds its own in front and leaves these as they are), and the box whose background is being painted (NULL: a background cut to text paints its border box). */
	struct list_text_fill *fills;
	const struct layout_box *fill_owner;
	/*
	 * The layers of the text shadows of a box's fragments on a line, one to each shadow up to the last blurred one
	 * (blur_layers of them, in the order they are drawn; a blurred one is a group that blurs it, a sharp one its
	 * items as they are): the box and the line (its baseline and whether it is vertical), the index where each
	 * layer starts (a group's PAINT_GROUP) and where the next fragment's items go into it (a group's
	 * PAINT_GROUP_END, past a sharp one's last item), the list's length after the last of those fragments and the
	 * pin runs when the layers were made (a run started since would be moved).  The next fragment of the box on the
	 * line puts each of those shadows into its layer when nothing came between (NULL box: no layers).
	 */
	const struct layout_box *blur_box;
	layout_unit blur_line;
	int blur_vertical;
	int blur_layers;
	size_t blur_start[CSS_SHADOWS];
	size_t blur_end[CSS_SHADOWS];
	size_t blur_tail;
	size_t blur_pins;
	/* While the first line of a block with a ::first-line style is painted, the block (NULL otherwise). */
	const struct layout_box *first_line;
	/* While a positioned inline replaced box is painted in its own turn, the box (NULL otherwise). */
	const struct layout_box *replaced_turn;
	/* While a positioned inline box is painted in its own turn, the box (NULL: the lines paint what no such box holds). */
	const struct layout_box *inline_turn;
	/* The block whose lines that box's turn paints (what is inside a box of its lines is painted as a block of its own). */
	const struct layout_box *inline_block;
	/* Where the last run of lines of such a box started (where the next one is looked for first). */
	struct layout_run_hint run;
	/*
	 * While the content of a scroller is painted in its box's turn (shown_set): the part of the page that may show it, its
	 * clip and those around it in the turn with room for what reaches out of a box (left, top, right, bottom).
	 */
	int shown_set;
	layout_unit shown[4];
};

/* How far outside a scroller's clip what it holds is still painted (layout pixels): farther than a box near its place paints out of it. */
#define LIST_SHOWN_ROOM	256

/* The most items after a text shadow group that a fragment's shadow is moved in front of to join it (past it, a new group starts). */
#define LIST_BLUR_JOIN_MAX	64

/*
 * A background layer (image set) or a background color (image NULL) that its box's background-clip cuts to the
 * glyphs of the text the box paints: the tile and its place (from the first tile at or before the painting area),
 * the painting area (rounded as the border box is) and, for an image that does not repeat on an axis, the tile's
 * extent that bounds it (bounded).  A box's fills are dropped from the walk's list when its background is painted
 * again (an inline box's, on each line).
 */
struct list_text_fill {
	struct list_text_fill *next;
	const struct layout_box *owner;
	const struct img_bitmap *image;
	uint32_t color;
	layout_unit tile_x;
	layout_unit tile_y;
	layout_unit tile_width;
	layout_unit tile_height;
	layout_unit area_x;
	layout_unit area_y;
	layout_unit area_width;
	layout_unit area_height;
	int rounded;
	layout_unit radius[4][2];
	int bounded;
	layout_unit bound_x;
	layout_unit bound_y;
	layout_unit bound_width;
	layout_unit bound_height;
};

/* The most backgrounds cut to text that one run of glyphs shows (the first recorded, those of the outer boxes, are left out). */
#define LIST_TEXT_FILLS_MAX	8

/* Where in the list the items of one pin start (list_walk.pin_runs). */
struct list_pin_run {
	size_t first;
	uint32_t pin;
};

/* A run of turns of a painting order painted again alone: from the turn first to end (not included), and its places in the list. */
struct list_region_run {
	size_t first;
	size_t end;
	struct paint_cut start;
	struct paint_cut stop;
};

/*
 * A box's rounded shape in layout units: its rectangle and each corner's
 * radius, horizontal then vertical (CSS_TOP_LEFT and on, clockwise).
 */
struct list_shape {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit radius[4][2];
};

/* What an item of a faded group covers, and how thin a part of it another may cover without counting (list_fade_apart). */
struct list_fade_box {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit thin;
};

/*
 * A rectangle of the page in layout units: a background's positioning
 * area or its painting area.
 */
struct list_area {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
};

/*
 * How one line of a text's decoration looks: its style (CSS_DECORATION_*), its
 * color already faded, its thickness (the kind and the length, as
 * css_style's) and the distance of an underline from the baseline
 * (text-underline-offset).
 */
struct list_line_look {
	int style;
	uint32_t color;
	int thickness_kind;
	struct css_length thickness;
	struct css_length offset;
};

/*
 * A part of a highlighted fragment's text that is drawn one way, over the units
 * [start, end) of its node's data: as the element draws it, or, where the
 * highlights change that, in the color ink (0 when not).
 */
struct list_piece {
	size_t start;
	size_t end;
	int recolored;
	uint32_t ink;
};

/*
 * The spans of the custom highlights over one fragment, and where each of
 * their edges falls along its line, measured once for all that draws them: the
 * unit offsets[i] of the node's data is distances[i] from the fragment's left
 * (its start in a vertical line), for the start and the end of each span's part
 * in the fragment, in order.
 */
struct list_reach {
	const struct layout_highlight_span *spans;
	size_t count;
	size_t *offsets;
	layout_unit *distances;
};

/*
 * One of the nine parts of a border image: the area of the border image area
 * it is drawn in (layout units, as floats so that scaled sums stay exact) and
 * the rectangle of the image's pixels it shows.
 */
struct list_border_part {
	float x;
	float y;
	float width;
	float height;
	float source_x;
	float source_y;
	float source_width;
	float source_height;
	/* The size of the whole picture the source rectangle is in: its natural size, or the concrete size it is given. */
	float image_width;
	float image_height;
	/* Set when a vector picture is drawn at that whole size itself (its concrete size), not at a size a tile scales it to. */
	int drawn_whole;
};

static layout_unit list_pen_clamp(int64_t value);
static layout_unit list_pen_add(layout_unit a, layout_unit b);
static layout_unit list_pen_sub(layout_unit a, layout_unit b);
static const struct layout_box *list_canvas(const struct layout_tree *tree, uint32_t *color);
static uint32_t list_canvas_default(const struct layout_tree *tree);
static uint32_t list_canvas_scheme(const struct css_style *style);
static int paint_build_items(struct paint_list *list, const struct layout_tree *tree);
static void list_turn_paint(struct list_walk *walk, const struct layout_stack_entry *turn);
static struct paint_cuts *list_cuts_new(struct paint_list *list, const struct layout_tree *tree, const struct layout_box *canvas_box, size_t count);
static void list_cut_note(const struct list_walk *walk, struct paint_cut *cut);
static void list_cuts_grow(struct paint_cuts *cuts, size_t at, size_t added);
static void list_cut_grow(struct paint_cut *cut, size_t at, size_t added);
static int list_holds_layers(const struct paint_list *list);
static int list_region_runs(const struct paint_list *list, const struct layout_tree *tree, const struct layout_box *const *boxes, size_t count,
    const struct layout_stack_entry **order, struct wb_vector *runs);
static int list_region_lends_border(const struct layout_box *box);
static const struct layout_box *list_region_cut_line(const struct layout_box *context);
static int list_region_run_of(const struct paint_cuts *cuts, const struct layout_stack_entry *order, size_t flow_index, const struct layout_box *box,
    struct list_region_run *run);
static int list_region_fill_outside(const struct layout_box *box);
static int list_region_holds_turn(const struct layout_box *box);
static int list_region_scattered(const struct layout_stack_entry *order, size_t count, size_t first, size_t end, const struct layout_box *box);
static int list_region_inside(const struct layout_box *box, const struct layout_box *context);
static int list_region_run_compare(const void *first, const void *second);
static int list_region_paint(const struct paint_list *list, const struct layout_tree *tree, const struct layout_stack_entry *order,
    const struct list_region_run *run, struct paint_region **out);
static int list_region_unmove(const struct paint_list *list, struct paint_list *painted, const struct layout_tree *tree);
static int list_region_check(const struct paint_list *list, const struct paint_list *painted, const struct list_region_run *run);
static int list_region_fill(struct paint_list *painted, const struct list_region_run *run);
static int list_region_images(struct paint_region *region, struct paint_list *painted);
static void list_region_free(struct paint_region *region);
static void list_box(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth);
static void list_box_part(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, int part);
static void list_box_own(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, int part);
static void list_layer_turn(struct list_walk *walk, const struct layout_stack_entry *turn);
static void list_replaced_turn(struct list_walk *walk, const struct layout_box *box);
static void list_inline_turn(struct list_walk *walk, const struct layout_box *box);
static void list_shown_enter(struct list_walk *walk, const struct layout_box *box);
static void list_roll_shown(struct list_walk *walk, const struct layout_box *box);
static void list_shown_measure(const struct layout_box *box);
static int list_shown_past(const struct list_walk *walk, const struct layout_box *box);
static int list_turn_past(struct list_walk *walk, const struct layout_box *box);
static void list_flow(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, int phase);
static const struct layout_box **list_children_ordered(const struct layout_box *box);
static const struct layout_box *list_child(const struct layout_box *from, const struct layout_box **ordered, size_t index);
static void list_backdrop(struct list_walk *walk, const struct layout_box *box);
static void list_group_end(struct list_walk *walk, size_t start, const struct layout_box *box, const struct layout_box *placed, int layered, float opacity);
static int list_filter_url(const struct layout_box *box);
static int list_filter_programs(struct list_walk *walk, size_t start, const struct layout_box *box, const struct layout_box *placed, int layered);
static int list_filter_bounds(struct list_walk *walk, size_t start, layout_unit bounds[4]);
static void list_filter_unpainted(const struct layout_box *box, const float scale[2], const float offset[2], layout_unit bounds[4], int *found, int depth);
static void list_filter_cover(layout_unit bounds[4], int *found, layout_unit left, layout_unit top, layout_unit right, layout_unit bottom);
static void list_filter_scale(const struct layout_box *box, int layered, float scale[2], float offset[2]);
static void list_group_lengths(struct list_walk *walk, size_t start, const struct layout_box *box, int layered);
static void list_program_grow(struct svg_filter_program *program, const struct paint_item *group, float origin_x, float origin_y);
static int list_filter_lengths(const struct css_filter *filters, int count);
static void list_filter_stretch(struct css_filter *filter, float scale_x, float scale_y);
static int list_item_filters_scale(struct wb_arena *arena, struct paint_item *item, float scale_x, float scale_y);
static struct css_filter *list_filters_copy(struct wb_arena *arena, const struct css_filter *filters, int count);
static void list_blur_begin(struct list_walk *walk, const struct paint_item *inside, float blur);
static int list_text_shadows(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *item, layout_unit baseline, int vertical, float opacity, int lined);
static int list_blur_join(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit baseline, int vertical, const struct paint_item *shadows, const float *blurs, int count, int lined);
static void list_shadow_draw(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *shadow, int vertical, int lined);
static int list_glyphs_blank(const struct paint_glyph *glyphs, size_t count);
static void list_glyphs_turn(struct paint_glyph *glyphs, const layout_unit *ends, size_t count, layout_unit width);
static void list_group_fit(struct list_walk *walk, size_t start, size_t end);
static int list_remap_boxes(struct paint_list *list, const struct layout_tree *tree, const struct layout_box *const *boxes, struct layout_paint_map *maps, size_t count, size_t *found, struct wb_vector *edits);
static int list_remap_run(struct paint_list *list, const struct layout_tree *tree, size_t first, size_t end, const struct layout_box *const *boxes,
    const struct layout_paint_map *maps, size_t count, size_t *found, struct wb_vector *edits);
static void list_group_turned_bounds(const struct paint_item *group, layout_unit *x, layout_unit *y, layout_unit *width, layout_unit *height);
static void list_group_map(struct paint_item *group, const struct layout_paint_map *map);
static void list_group_map_scale(struct paint_item *group, float scale_x, float scale_y);
static void list_group_begin(struct list_walk *walk, const struct layout_box *box);
static int list_backdrop_before(const struct list_walk *walk, const struct layout_box *box);
static void list_group_backdrop(struct list_walk *walk, const struct layout_box *box, int around);
static void list_groups_close(struct list_walk *walk, const struct layout_box *layer);
static void list_layer_groups(struct list_walk *walk, const struct layout_stack_entry *turn);
static int list_group_escaped(const struct list_walk *walk, const struct layout_box *box, const struct layout_stack_entry *turn, const struct layout_box *const *around, int count);
static int list_filter_grouped(const struct layout_box *box);
static int list_opacity_grouped(const struct list_walk *walk, const struct layout_box *box);
static int list_group_holds(const struct list_walk *walk, const struct layout_box *box);
static int list_box_turns(const struct list_walk *walk, const struct layout_box *box);
static int list_effect_grouped(const struct list_walk *walk, const struct layout_box *box);
static int list_box_isolates(const struct list_walk *walk, const struct layout_box *box);
static int list_box_blends(const struct layout_box *box);
static int list_box_holds_blend(const struct layout_box *box);
static void list_isolators_collect(struct list_walk *walk, const struct layout_box *root);
static int list_mask_grouped(const struct list_walk *walk, const struct layout_box *box);
static int list_clip_shaped(const struct list_walk *walk, const struct layout_box *box);
static void list_mask_clip(struct list_walk *walk, const struct layout_box *box, size_t at);
static void list_mask_clip_draw(struct list_walk *walk, const struct layout_box *box, const struct layout_clip_shape *shape, const struct vec_lines *lines, int evenodd, size_t at);
static void list_group_mask(struct list_walk *walk, const struct layout_box *box, size_t at);
static void list_mask_cover(struct list_walk *walk, const struct layout_box *box, size_t at, const struct list_area *area);
static void list_mask_element(struct list_walk *walk, const struct layout_box *box, const struct img_bitmap *base);
static void list_mask_layers(struct list_walk *walk, const struct layout_box *box, const struct list_area *area);
static int list_mask_pending(const struct list_walk *walk, const struct layout_box *box);
static const struct img_bitmap *list_mask_source(const struct layout_box *box, int index);
static void list_mask_mark(struct list_walk *walk, const struct paint_mask_area *whole, int composite, int luminance);
static void list_mask_origin(const struct layout_box *box, int origin, const struct list_area *area, struct list_area *placed);
static int list_mask_border(const struct layout_box *box, struct list_area *area);
static void list_mask_picture(struct list_walk *walk, const struct list_area *area, const struct img_bitmap *picture);
static void list_mask_layer(const struct layout_box *box, struct css_background_layer *layer);
static int list_mask_solid(const struct layout_box *box);
static const struct layout_box *list_group_open(const struct list_walk *walk);
static int list_paints_whole(const struct list_walk *walk, const struct layout_box *box);
static int list_box_grouped(const struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int part);
static void list_filter_items(struct list_walk *walk, const struct layout_box *box, const struct css_filter *filters, int filter_count, int kind);
static void list_fade(struct list_walk *walk, size_t first, float opacity);
static int list_fade_apart(const struct list_walk *walk, size_t start);
static int list_fade_area(const struct paint_item *item, struct list_fade_box *area);
static int list_fade_meets(const struct list_fade_box *one, const struct list_fade_box *other);
static void list_scale(struct list_walk *walk, size_t first, const struct layout_box *box);
static layout_unit list_scale_side(const struct paint_item *item, layout_unit length, float scale, layout_unit origin, layout_unit *start);
static int list_border_shape(const struct layout_box *box, struct list_shape *shape);
static int list_clip_shape(const struct layout_box *box, int clip, struct list_shape *shape);
static int list_inset_shape(const struct list_shape *shape, const layout_unit inset[4], struct list_shape *inner);
static void list_round_fill(struct list_walk *walk, const struct list_shape *shape, uint32_t color);
static void list_round_ring(struct list_walk *walk, const struct list_shape *outer, const layout_unit widths[4], const uint32_t colors[4]);
static int list_ring_even(const layout_unit widths[4], const uint32_t colors[4]);
static void list_ring_sides(struct list_walk *walk, const struct list_shape *outer, const struct list_shape *inner, const layout_unit widths[4], const uint32_t colors[4], const struct paint_shadow *hole);
static layout_unit list_ring_reach(layout_unit width, layout_unit first, layout_unit second);
static void list_ring_split(const struct list_shape *outer, const struct list_shape *inner, const layout_unit widths[4], const uint32_t colors[4], int across, layout_unit y, layout_unit depth, layout_unit *left, layout_unit *right);
static void list_ring_band(struct list_walk *walk, const struct list_shape *outer, const struct list_shape *inner, const layout_unit edges[4], const uint32_t colors[4], int across, const struct paint_shadow *hole);
static void list_ring_part(struct list_walk *walk, const struct list_area *area, uint32_t color, const struct list_shape *inner, const struct paint_shadow *hole);
static void list_round_item(struct list_walk *walk, const struct list_shape *shape, uint32_t color, layout_unit ring);
static void list_rect_around(struct list_walk *walk, const struct list_area *area, uint32_t color, const struct list_shape *hole);
static void list_rect_beside(struct list_walk *walk, const struct list_area *area, layout_unit top, layout_unit bottom, layout_unit cut_left, layout_unit cut_right, uint32_t color);
static layout_unit list_snap_pixel(layout_unit value, int up);
static void list_round_span(const struct list_shape *shape, layout_unit y, layout_unit *left, layout_unit *right);
static void list_round_borders(struct list_walk *walk, const struct layout_box *box, const struct list_shape *outer);
static void list_background_color(struct list_walk *walk, const struct layout_box *box);
static void list_shadows(struct list_walk *walk, const struct layout_box *box, int open);
static void list_shadow(struct list_walk *walk, const struct list_shape *border, const struct css_shadow *shadow, int open, int opaque);
static void list_shadow_sharp(struct list_walk *walk, const struct list_shape *moved, const struct list_shape *border, uint32_t color, int opaque);
static int list_shape_round(const struct list_shape *shape);
static void list_round_clip(struct list_walk *walk, const struct list_shape *shape, unsigned open);
static struct paint_shadow *list_hole_shape(struct list_walk *walk, const struct list_shape *hole, layout_unit deviation);
static void list_hole_around(struct list_walk *walk, const struct list_area *area, uint32_t color, const struct list_shape *hole, const struct paint_shadow *shape);
static void list_shadow_open(layout_unit *x, layout_unit *y, layout_unit *width, layout_unit *height, const struct list_shape *border, int open,
    layout_unit beyond);
static layout_unit list_shadow_unit(int64_t value);
static layout_unit list_shadow_length(float px);
static void list_whole_shape(struct list_shape *shape);
static layout_unit list_whole_pixel(int64_t position);
static void list_inset_shadows(struct list_walk *walk, const struct layout_box *box, int open);
static void list_inset_shadow(struct list_walk *walk, const struct list_shape *padding, const struct css_shadow *shadow, int open);
static struct paint_shadow *list_shadow_scaled(struct wb_arena *arena, const struct paint_shadow *source, float scale_x, float scale_y);
static void list_grow_shape(const struct list_shape *shape, layout_unit amount, struct list_shape *grown);
static void list_outline(struct list_walk *walk, const struct layout_box *box);
static const struct layout_box *list_table_grid(const struct layout_box *box, struct layout_box *grid);
static const struct layout_box *list_fieldset(const struct layout_box *box, struct layout_box *framed, const struct layout_box **legend);
static float list_inline_opacity(const struct list_walk *walk, const struct layout_box *box);
static float list_inline_own_opacity(const struct list_walk *walk, const struct layout_box *box);
static float list_layer_opacity(const struct list_walk *walk, const struct layout_box *layer, const struct layout_box *top);
static void list_layer_scale(struct list_walk *walk, size_t first, const struct layout_box *layer, const struct layout_box *top);
static int list_clip_path(struct list_walk *walk, const struct layout_box *box);
static void list_clip_push(struct list_walk *walk, const struct layout_clip_shape *shape, layout_unit origin_x, layout_unit origin_y);
static int list_inline_clips(struct list_walk *walk, const struct layout_box *block, const struct layout_box *from);
static void list_unclips(struct list_walk *walk, int count);
struct list_clipset;
static void list_inline_clip_to(struct list_walk *walk, struct list_clipset *set, const struct layout_box *block, const struct layout_box *from);
static int list_inline_paints(const struct layout_box *box, int outline);
static uint32_t list_side_color(const struct layout_box *box, int side);
static void list_borders(struct list_walk *walk, const struct layout_box *box);
static void list_column_rules(struct list_walk *walk, const struct layout_box *box);
static void list_math(struct list_walk *walk, const struct layout_box *box);
static void list_math_glyph(struct list_walk *walk, const struct layout_box *box);
static void list_surd(struct list_walk *walk, const struct layout_box *box, layout_unit left, layout_unit line_top, layout_unit bottom);
static size_t list_surd_crossings(float points[LIST_SURD_POINTS][2], float height, float *crossings);
static float list_surd_cover(float crossings[LIST_SURD_LINES][LIST_SURD_POINTS], const size_t *counts, int column);
static int list_columns_used(const struct layout_box *box, const struct list_area *run, layout_unit pitch, int mirror, int depth);
static void list_cut_borders(struct list_walk *walk, const struct layout_box *box, const struct layout_box *legend, const struct list_shape *rounded);
static void list_collapsed_borders(struct list_walk *walk, const struct layout_box *box);
static int list_border_image(struct list_walk *walk, const struct layout_box *box);
static float list_border_image_length(const struct css_length *length, layout_unit border, float whole, float automatic);
static void list_border_image_axis(int mode, float length, float tile, float *first, float *step, float *size, size_t *count);
static void list_border_image_part(struct list_walk *walk, const struct layout_box *box, const struct img_bitmap *image, const struct list_border_part *part, int mode_x, int mode_y, float tile_width, float tile_height, size_t *tiles);
static void list_border_image_tile(struct list_walk *walk, const struct layout_box *box, const struct img_bitmap *image, const struct list_border_part *part, float x, float y, float right, float bottom);
static void list_border_image_texels(float start, float end, int count, int *first, int *width);
static void list_border_image_concrete(const struct img_bitmap *image, float area_width, float area_height, float *width, float *height);
static layout_unit list_border_image_snap(float value);
static float list_fit(float width, float height, float side, float pixels);
static int list_fit_side(float pixels);
static int list_point_borders(struct list_walk *walk, const struct layout_box *box);
static void list_inline_floats(struct list_walk *walk, const struct layout_box *block, const struct layout_box *box, const struct layout_box *layer, int depth);
static void list_lines(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, size_t from, size_t to);
static int list_marker_baseline(const struct layout_box *box, int vertical, int depth, layout_unit *baseline);
static layout_unit list_marker_relative_shift(const struct layout_box *box, int vertical);
static void list_block_marker(struct list_walk *walk, const struct layout_box *box);
static int list_marker_symbol(struct list_walk *walk, const struct layout_box *box, const struct layout_fragment *fragment, layout_unit x, layout_unit y, int vertical);
static void list_triangle(struct list_walk *walk, layout_unit x, layout_unit y, layout_unit size, int side, uint32_t color);
static float list_triangle_cover(float whole, int side, int column, float top);
static layout_unit list_marker_edge(const struct layout_box *box, int vertical);
static int list_line_holds(const struct list_walk *walk, const struct layout_box *piece, const struct layout_box *block);
static const struct layout_box *list_block_turn(const struct list_walk *walk, const struct layout_box *block);
static void list_line_fragment(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, const struct layout_line *line, const struct layout_fragment *fragment, layout_unit left, layout_unit top);
static int list_fit_prefix(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit room, int least, size_t *units, layout_unit *width);
static void list_line_ellipsis(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, const struct layout_line *line, layout_unit left, layout_unit top);
static layout_unit list_ellipsis_from_right(struct list_walk *walk, const struct layout_box *box, const struct layout_box *layer, int depth, const struct layout_line *line, layout_unit left, layout_unit top);
static void list_ellipsis_mark(struct list_walk *walk, const struct layout_box *box, const struct layout_line *line, layout_unit x, layout_unit baseline);
static void list_inline_decoration(struct list_walk *walk, const struct layout_box *block, size_t line_index, size_t item, layout_unit left,
    layout_unit baseline, int outline);
static layout_unit list_inline_span(const struct layout_decoration *decoration);
static int list_inline_breaks(const struct layout_box *block, size_t line_index, size_t item);
static void list_inline_open(struct layout_box *placed, struct css_style *square, int open);
static void list_inline_paint(struct list_walk *walk, const struct layout_box *placed, int open, const struct list_area *area, const struct list_area *painting);
static void list_inline_decoration_vertical(struct list_walk *walk, const struct layout_decoration *decoration, const struct layout_line *line,
    layout_unit left, layout_unit top, layout_unit height, int mode, int outline, int breaks);
static int list_push_text(struct list_walk *walk, const struct paint_item *item);
static void list_text_ink(struct list_walk *walk, struct paint_item *item, int face);
static float list_larger_size(struct list_walk *walk, const struct text_font *font, int face);
static void list_fragment(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit x, layout_unit baseline, int vertical);
static void list_combined(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit x, layout_unit y);
static void list_fragment_marks(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *item, float opacity, int hidden, int vertical);
static int list_mark_vertical(const struct layout_mark *mark, const struct paint_item *item, int vertical, struct list_area *area);
static void list_mark_draw(struct list_walk *walk, const struct layout_mark *mark, const struct paint_item *item, const struct list_area *area, float opacity, int hidden);
static uint32_t list_glyphs_draw(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *item, const struct paint_item *marks, int hidden, float opacity);
static uint32_t list_caret_clear(uint32_t color);
static uint32_t list_faded_color(uint32_t color, float opacity);
static size_t list_highlight_spans(const struct list_walk *walk, const struct layout_fragment *fragment, const struct layout_highlight_span **spans);
static int list_highlight_measure(struct list_walk *walk, const struct layout_fragment *fragment, struct list_reach *reach);
static layout_unit list_highlight_edge(const struct layout_fragment *fragment, const struct list_reach *reach, size_t offset);
static void list_highlight_along(const struct layout_fragment *fragment, const struct list_reach *reach, size_t start, size_t end, layout_unit *from, layout_unit *to);
static void list_highlight_area(const struct layout_fragment *fragment, const struct list_reach *reach, layout_unit x, layout_unit baseline, int vertical, size_t start, size_t end, struct list_area *area);
static void list_highlight_grounds(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit x, layout_unit baseline, int vertical, float opacity, const struct list_reach *reach,
    const struct paint_item *item, int hidden);
static void list_highlight_shadows(struct list_walk *walk, const struct layout_fragment *fragment, const struct list_reach *reach, const struct paint_item *item, const struct layout_highlight_span *span,
    const struct layout_highlight_style *style, float opacity);
static const struct layout_highlights *list_highlights(const struct list_walk *walk);
static int list_highlight_rank(const struct layout_highlights *highlights, const struct layout_highlight_span *spans, size_t count, int after, uint32_t painted, uint32_t *rank);
static const struct layout_highlight_style *list_highlight_of(const struct layout_highlights *highlights, const struct layout_highlight_span *span, uint32_t rank);
static int list_highlight_ink(const struct layout_highlights *highlights, const struct layout_highlight_span *span, uint32_t *ink);
static void list_highlight_part(const struct list_walk *walk, const struct layout_fragment *fragment, const struct layout_highlight_span *spans, size_t count, int lines, size_t at, size_t *index, struct list_piece *part);
static int list_highlight_piece(const struct list_walk *walk, const struct layout_fragment *fragment, const struct layout_highlight_span *spans, size_t count, int lines, size_t at, size_t *index, struct list_piece *piece);
static int list_highlight_cut(const struct layout_fragment *fragment, const struct list_reach *reach, layout_unit x, layout_unit baseline, int vertical, size_t start, size_t end, struct list_area *area);
static void list_highlight_narrow(const struct layout_fragment *fragment, int vertical, layout_unit x, const struct list_area *area, size_t *first, struct paint_item *item);
static uint32_t list_highlight_draw(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *item, const struct paint_item *marks, layout_unit x, layout_unit baseline, int vertical, int hidden, float opacity,
    const struct list_reach *reach);
static void list_highlight_lines(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *item, layout_unit x, layout_unit baseline, uint32_t color, float opacity, int vertical,
    const struct list_reach *reach);
static int list_emphasis(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_item *text, const uint8_t *starts, float opacity, struct paint_item *marks);
static const struct css_style *list_shadow_style(const struct list_walk *walk, const struct layout_fragment *fragment);
static int list_upright(struct list_walk *walk, const struct layout_fragment *fragment, uint32_t code_point);
static uint32_t list_vertical_glyph(struct list_walk *walk, const struct layout_fragment *fragment, const struct text_shaped *shaped);
static void list_rect(struct list_walk *walk, layout_unit x, layout_unit y, layout_unit width, layout_unit height, uint32_t color);
struct list_deco;
static const struct layout_box *list_deco_box(const struct layout_fragment *fragment, int line);
static void list_deco_rect(struct list_walk *walk, const struct list_deco *deco, layout_unit x, layout_unit y, layout_unit width, layout_unit height, uint32_t color);
static void list_deco_column(struct list_walk *walk, const struct list_deco *deco, layout_unit x, layout_unit width, float top, float bottom, uint32_t color);
static void list_deco_fade(struct list_walk *walk, const struct list_deco *deco, layout_unit x, layout_unit width, float row, float cover, uint32_t color);
static void list_deco_line(struct list_walk *walk, const struct list_deco *deco, layout_unit left, layout_unit right, layout_unit edge, int away);
static int list_ink_kept(uint32_t code_point);
static int list_glyph_ink(struct text_system *text, const struct text_font *font, uint32_t code_point, int64_t pen, int across, float top, float bottom, int *left, int *right);
static void list_deco_skipping(struct list_walk *walk, const struct list_deco *deco, const struct layout_fragment *fragment,
    const struct paint_glyph *glyphs, size_t count, layout_unit x, layout_unit baseline, layout_unit edge, int away);
static void list_text_decoration(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_glyph *glyphs, size_t count,
    layout_unit x, layout_unit baseline, uint32_t color, float opacity, int vertical, layout_unit middle, const uint32_t *forced);
static void list_deco_draw(struct list_walk *walk, const struct layout_fragment *fragment, const struct paint_glyph *glyphs, size_t count,
    layout_unit x, layout_unit baseline, int vertical, layout_unit middle, int line, const struct list_line_look *look);
static void list_replaced(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static void list_replaced_vertical(struct list_walk *walk, const struct layout_fragment *fragment, layout_unit baseline_x, layout_unit top);
static void list_image(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static void list_pdf(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static int list_clip_content(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static int list_image_overflows(const struct layout_box *box);
static void list_image_fit(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y, int clipped);
static void list_image_shown(struct list_walk *walk, const struct layout_box *box, const struct list_area *content, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static void list_captions(struct list_walk *walk, const struct layout_box *box, const struct list_area *content, layout_unit image_top, layout_unit image_height);
static int list_caption_top(const struct layout_caption *caption, size_t count, layout_unit step, layout_unit room, double *top);
static size_t list_caption_wrap(struct list_walk *walk, const struct text_font *font, const struct layout_caption *caption, layout_unit most, struct list_caption_line *lines);
static size_t list_caption_fit(struct list_walk *walk, const struct text_font *font, const struct layout_caption *caption, size_t start, size_t end, layout_unit most);
static int list_caption_breaks(const uint16_t *units, size_t at);
static size_t list_caption_trim(const uint16_t *units, size_t start, size_t end);
static layout_unit list_caption_width(struct list_walk *walk, const struct text_font *font, const struct layout_caption *caption, size_t start, size_t end);
static void list_image_overlay(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static layout_unit list_overlay_at(layout_unit origin, layout_unit length, int pixel, int pixels);
static void list_control(struct list_walk *walk, const struct layout_box *box);
static void list_grip(struct list_walk *walk, const struct layout_box *box);
static void list_check(struct list_walk *walk, const struct layout_box *box, layout_unit width, layout_unit height);
static void list_check_round(struct list_walk *walk, layout_unit x, layout_unit y, layout_unit width, layout_unit height, layout_unit radius, uint32_t color);
static void list_strokes(struct list_walk *walk, const float strokes[][4][2], int count, layout_unit x, layout_unit y, layout_unit side, uint32_t color);
static void list_native_frame(struct list_walk *walk, const struct layout_box *box);
static layout_unit list_control_pixel(const struct layout_box *box);
static void list_color_swatch(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content);
static void list_range_ticks(struct list_walk *walk, const struct layout_box *box, const struct dom_element *element,
    const struct layout_range *range, layout_unit left, layout_unit top);
static void list_range(struct list_walk *walk, const struct layout_box *box, layout_unit width, layout_unit height);
static void list_range_clipped(struct list_walk *walk, const struct layout_box *box, layout_unit width, layout_unit height);
static int list_accent_scheme(const struct layout_box *box, uint32_t light, uint32_t dark, uint32_t *accent);
static double list_contrast(uint32_t first, uint32_t second);
static double list_luminance(uint32_t color);
static uint32_t list_accent_moved(uint32_t accent, double step);
static const struct list_state_colors *list_state_find(const struct layout_box *box);
static void list_progress(struct list_walk *walk, const struct layout_box *box);
static void list_range_theme(struct list_walk *walk, const struct layout_box *box, layout_unit width, layout_unit height, const struct layout_range *range, const struct list_range_colors *colors, int state);
static int list_part_begin(struct list_walk *walk, struct layout_box *part, struct list_part *begun);
static void list_part_end(struct list_walk *walk, const struct layout_box *part, const struct list_part *begun);
static void list_suggest_indicator(struct list_walk *walk, const struct layout_box *box, const struct dom_element *element,
    struct list_area *content);
static void list_control_text(struct list_walk *walk, const struct layout_box *box);
static int list_datetime(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content, const struct text_font *font, uint32_t color);
static int list_file(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content, const struct text_font *font, uint32_t color);
static void list_file_text(struct list_walk *walk, const struct text_font *font, const struct wb_units *units, int rtl, uint32_t color, layout_unit x, layout_unit baseline);
static void list_calendar_icon(struct list_walk *walk, layout_unit x, layout_unit y, layout_unit side, layout_unit pixel, uint32_t color);
static void list_clock_icon(struct list_walk *walk, layout_unit x, layout_unit y, layout_unit side, layout_unit pixel, uint32_t color);
static int list_control_shown(const struct layout_box *box, struct dom_element *element, const struct dom_control *control, struct layout_shown *shown, uint32_t *color, int *hinted);
static const struct css_style *list_placeholder_style(const struct layout_box *box);
static uint32_t list_placeholder_color(const struct layout_box *box);
static uint32_t list_control_color(const struct css_style *style);
static int list_caret_offset(const struct layout_units_line *line, struct dom_element *element, struct dom_control *control, const struct layout_shown *shown, layout_unit *offset);
static void list_textarea(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content, const struct text_font *font, layout_unit line, layout_unit ascent);
static void list_list_box(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content, const struct text_font *font);
static layout_unit list_corner_step(layout_unit tall);
static layout_unit list_row_lead(const struct layout_list_row *entry, layout_unit wide, layout_unit label);
static void list_list_bar(struct list_walk *walk, const struct layout_box *box, const struct list_area *content, const struct layout_list_bar *bar);
static void list_select(struct list_walk *walk, const struct layout_box *box, struct dom_element *element, const struct list_area *content, const struct text_font *font, layout_unit line, layout_unit ascent);
static void list_control_record(struct list_walk *walk, const struct layout_box *box, struct dom_control *control, const struct list_area *content, const struct text_font *font, layout_unit text_x, layout_unit caret_x, layout_unit line_top, layout_unit ascent);
static int list_composing(const struct layout_box *box, const struct dom_control *control, size_t length);
static void list_preedit_underline(struct list_walk *walk, const struct layout_units_line *line, const struct dom_control *control, const struct layout_shown *shown, layout_unit text_x, layout_unit baseline, uint32_t color);
static void list_compose_ground(struct list_walk *walk, const struct layout_units_line *line, const struct dom_control *control, const struct layout_shown *shown, layout_unit text_x, layout_unit baseline, layout_unit pitch, uint32_t color);
static void list_compose_part(struct list_walk *walk, const struct layout_units_line *line, size_t start, size_t end, layout_unit text_x, layout_unit baseline, const struct list_area *band, uint32_t ground, uint32_t ink);
static const struct layout_highlight_style *list_control_highlight(const struct list_walk *walk, const struct dom_element *element);
static void list_control_selected(const struct dom_control *control, size_t length, const struct layout_shown *shown, size_t *start, size_t *end);
static void list_control_line(struct list_walk *walk, const struct layout_units_line *line, const struct layout_highlight_style *selection, size_t start, size_t end, layout_unit text_x, layout_unit baseline, layout_unit pitch, uint32_t color);
static void list_compose_caret(struct dom_control *control, uint32_t color);
static size_t list_compose_place(const struct dom_control *control, int composing);
static int list_caret_blocks(const struct list_walk *walk, const struct layout_box *box, const struct dom_element *element);
static void list_caret_cell(struct list_walk *walk, const struct layout_units_line *line, const struct text_font *font, size_t unit, layout_unit caret, layout_unit *left, layout_unit *right);
static void list_caret_block(struct list_walk *walk, const struct layout_box *box, const struct layout_units_line *line, const struct text_font *font, layout_unit text_x, layout_unit baseline, layout_unit left, layout_unit right, const struct list_area *clip);
static double list_linear_channel(uint32_t channel);
static void list_style_font(struct list_walk *walk, const struct css_style *style, struct text_font *font);
static void list_text_run(struct list_walk *walk, const struct text_font *font, uint32_t color, const uint16_t *units, size_t length, size_t start, size_t end, layout_unit x, layout_unit baseline, int turned);
static void list_units_line(struct list_walk *walk, const struct layout_units_line *line, uint32_t color, layout_unit x, layout_unit baseline);
static int list_picker_aside(struct list_walk *walk, const struct paint_picker *picker, const struct paint_picker_row *entry,
    const struct list_area *inner, layout_unit top, layout_unit baseline);
static float list_magnify(const struct layout_box *box);
static void list_marker_picture(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y, int vertical);
static void list_image_item(struct list_walk *walk, const struct layout_box *box, const struct img_bitmap *image, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static void list_broken_icon(struct list_walk *walk, layout_unit x, layout_unit y, float zoom);
static void list_broken_image(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static int list_image_live(const struct layout_box *box, const struct img_bitmap *image);
static int list_image_nearest(const struct layout_box *box);
static void list_video_item(struct list_walk *walk, const struct img_bitmap *image, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static int list_video_context_ok(const struct list_walk *walk);
static int list_video_eligible(const struct list_walk *walk, layout_unit width, layout_unit height);
static void list_video_backdrops(struct paint_list *list);
static void list_box_background(struct list_walk *walk, const struct layout_box *box);
static void list_fill_begin(struct list_walk *walk, const struct layout_box *owner);
static struct list_text_fill *list_fill_add(struct list_walk *walk, const struct layout_box *box);
static int list_fill_reaches(const struct layout_box *owner, const struct layout_box *box);
static int list_text_fills(struct list_walk *walk, const struct layout_box *box, const struct paint_item *item, float opacity);
static void list_canvas_background(struct list_walk *walk, const struct layout_tree *tree);
static int list_vt_left_out(const struct list_walk *walk, const struct layout_box *box);
static int list_vt_inline_left_out(const struct list_walk *walk, const struct layout_box *node, const struct layout_box *block);
static void list_vt_image(struct list_walk *walk, const struct layout_box *box);
static int list_vt_paint(struct list_walk *walk, const struct layout_box *capture);
static void list_picture_let_go(void *owner);
static int list_picture_keep(struct paint_list *list, struct paint_scene *scene);
static int list_picture_settle(struct paint_list *list, paint_frame_lookup lookup, void *context);
static void list_picture_view(struct paint_list *list, size_t first, const struct layout_tree *tree);
static int list_picture_order(const void *first, const void *second);
static int list_picture_bytes(const struct paint_list *list, size_t *bytes);
static void list_vt_group_open(struct list_walk *walk, const struct layout_stack_entry *turn);
static void list_vt_group_close(struct list_walk *walk);
static void list_background_image(struct list_walk *walk, const struct layout_box *box, const struct list_area *area, const struct list_area *painting, const struct layout_box *clip_box, const struct layout_box *origin_box);
static void list_background_origin(const struct layout_box *box, int origin, const struct list_area *area, struct list_area *placed);
static void list_background_layer(struct list_walk *walk, const struct layout_box *box, const struct css_background_layer *layer, const struct img_bitmap *image, const struct list_area *area, const struct list_area *painting, const struct layout_box *clip_box, uint32_t tint);
static int list_mask_solid(const struct layout_box *box);
static void list_mask(struct list_walk *walk, const struct layout_box *box);
static const struct img_bitmap *list_gradient(struct list_walk *walk, const struct css_gradient *gradient, layout_unit width, layout_unit height, int axis);
static const struct img_bitmap *list_gradient_ramp(struct list_walk *walk, const struct css_gradient *gradient, layout_unit width, layout_unit height);
static int list_gradient_large(layout_unit width, layout_unit height);
static int list_gradient_side(layout_unit length);
static void list_background_size(const struct layout_box *box, const struct css_background_layer *layer, const struct img_bitmap *image, int gradient, const struct list_area *area, layout_unit *width, layout_unit *height);
static layout_unit list_background_length(const struct css_length *length, layout_unit whole);
static layout_unit list_background_offset(const struct css_length *position, layout_unit room);
static void list_clip_rect(struct list_walk *walk, const struct list_area *area);
static void list_frame(struct list_walk *walk, const struct layout_box *box, layout_unit x, layout_unit y);
static void list_frame_none(struct list_walk *walk, const struct layout_box *box, uint64_t remote);
static int list_frame_canvas(const struct paint_frame *frame, layout_unit width, layout_unit height, uint32_t base);
static void list_frame_item(const struct paint_frame *frame, const struct paint_frame_slot *slot, size_t index, struct paint_item *item);
static void list_frame_slots_check(struct paint_list *list);
static int list_text_large(const struct paint_item *item);
static int list_large_text(struct list_walk *walk, struct paint_cuts *cuts);
static int list_large_text_push(struct list_walk *walk, const struct paint_item *text);
static void list_clip_item(const struct layout_box *box, struct paint_item *item);
static void list_clip(struct list_walk *walk, const struct layout_box *box);
static void list_unclip(struct list_walk *walk);
static int list_layer_clips(struct list_walk *walk, const struct layout_box *layer, const struct layout_box *top, const struct layout_stack_entry *turn);
static int list_layer_cuts(struct list_walk *walk, const struct layout_box *layer, const struct layout_box *top);
static void list_clip_scale(struct list_walk *walk, size_t at, const struct layout_box *box, const struct layout_box *top);
static void list_pin_set(struct list_walk *walk, uint32_t pin);
static void list_pin_box(struct list_walk *walk, const struct layout_box *box);
static void list_pin_finish(struct list_walk *walk, uint32_t before);
static int list_pin_moving(const struct layout_tree *tree, uint32_t pin);
static int list_pins_apart(const struct paint_list *list, const struct layout_tree *tree);
static unsigned list_roll_apart(const struct paint_list *list, const struct layout_tree *tree);
static int list_pin_moved(const struct paint_list *list, const struct layout_tree *tree, uint32_t pin, layout_unit *moved);
static void list_color(struct wb_buffer *out, uint32_t color);

/*
 * Lets go of a reference to a painted frame: the last frees its list.
 */
void
paint_frame_release(
	struct paint_frame *frame)
{
	unsigned refs;

	/* Nothing held, or held by others still. */
	if (frame == NULL)
		return;
	refs = portable_atomic_sub_fetch(&frame->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: its list. */
	paint_release(&frame->list);
	free(frame);
}

/*
 * Builds the display list of a laid out page, and counts what it holds as
 * the process's list memory (paint_release gives it back).
 */
int
paint_build(
	struct paint_list *list,
	const struct layout_tree *tree)
{
	int error;

	/* The list. */
	error = paint_build_items(list, tree);
	if (error != 0)
		return error;

	/* Succeeded: its arena and its items are counted. */
	list->stats_bytes = wb_arena_bytes(&list->arena) + list->items.capacity * list->items.item_size;
	wb_stats_memory_add(WB_MEMORY_LIST, (int64_t)list->stats_bytes);
	return 0;
}

/* Builds the display list of a laid out page (paint_build without the counting). */
static int
paint_build_items(
	struct paint_list *list,
	const struct layout_tree *tree)
{
	struct list_walk walk;
	struct layout_pin *pins;
	uint32_t count;
	uint32_t base;
	int rolled;
	const struct layout_stack_entry *order;
	struct paint_cuts *cuts;
	size_t order_count;
	struct wb_vector order_vt;
	const struct layout_stack_entry *turn;
	const struct layout_box *layer;
	const struct layout_box *up;
	size_t first;
	float fade;
	size_t flow_index;
	size_t index;
	int held;
	int clips;
	int apart;
	int error;

	/* Starts an empty list the size of the document, at least the viewport. */
	paint_list_init(list);
	list->width = tree->viewport_width;
	list->height = tree->document_height;
	if (list->height < tree->viewport_height)
		list->height = tree->viewport_height;

	/* The drawing may move the items with another scroll by their pins, unless a box has none that says so or a view transition is shown. */
	list->pin_flags = tree->pin_flags;
	if (tree->transition != NULL && tree->transition->show)
		list->pin_flags |= PAINT_PIN_TRANSITION;

	/* The rolled scroller's pins follow the tree's, unless a view transition is shown. */
	count = tree->pin_count;
	base = layout_roll_base(tree);
	rolled = 0;
	if (tree->roll_box != NULL && (list->pin_flags & PAINT_PIN_TRANSITION) == 0U)
		rolled = 1;
	if (rolled)
		count = base + tree->roll_count;

	/* The pins of the boxes that stay with the viewport, which the drawing reads (the pin 0 moves nothing). */
	if (count != 0) {
		pins = wb_arena_alloc(&list->arena, count * sizeof(struct layout_pin));
		if (pins == NULL) {
			paint_release(list);
			return ENOMEM;
		}
		memset(pins, 0, count * sizeof(struct layout_pin));
		if (tree->pin_count != 0)
			memcpy(pins, tree->pins, tree->pin_count * sizeof(struct layout_pin));
		if (rolled)
			memcpy(pins + base, tree->roll_pins, tree->roll_count * sizeof(struct layout_pin));
		list->pins = pins;
		list->pin_count = count;
	}
	if (rolled)
		list->roll = base;
	list->roll_flags = tree->roll_flags;
	if (tree->roll_box != NULL && tree->pin_flags != 0U)
		list->roll_flags |= LAYOUT_ROLL_PINS;

	/* The canvas takes the root's background, or the body's. */
	memset(&walk, 0, sizeof(walk));
	wb_vector_init(&walk.pin_runs, sizeof(struct list_pin_run));
	walk.list = list;
	walk.text = tree->text;
	walk.source = tree;
	walk.canvas_box = list_canvas(tree, &list->canvas_color);
	if (walk.canvas_box != NULL)
		list->canvas_own = walk.canvas_box->style->background_color;
	list->canvas_base = list_canvas_default(tree);
	walk.viewport_width = tree->viewport_width;
	walk.viewport_height = tree->viewport_height;

	/* An empty document paints only the canvas. */
	if (tree->root == NULL) {
		wb_vector_release(&walk.pin_runs);
		return 0;
	}
	list_isolators_collect(&walk, tree->root);
	wb_vector_init(&order_vt, sizeof(struct layout_stack_entry));

	/* While a view transition is shown the boxes it names are painted by its images; with the root named, only its tree is painted (over the white page). */
	if (tree->transition != NULL && tree->transition->show) {
		walk.tree = tree;
		walk.transition = tree->transition;
		walk.vt_hide = 1;
		walk.loop_groups = 1;
	}
	if (tree->transition != NULL && tree->transition->show && layout_transition_covers(tree->transition)) {
		list->canvas_color = list_canvas_default(tree);
		if (tree->transition->framed)
			list->canvas_own = 0U;
		walk.canvas_box = NULL;
		error = layout_stacking_order(tree, &order_vt, &flow_index);
		if (error != 0) {
			wb_vector_release(&order_vt);
			wb_vector_release(&walk.pin_runs);
			paint_release(list);
			return error;
		}
		/* The turns end where they begin when there are none: nothing is added to a pointer to no array. */
		walk.turns_end = order_vt.items;
		if (order_vt.count != 0)
			walk.turns_end += order_vt.count;
		for (index = 0; index < order_vt.count; index++) {
			turn = wb_vector_at(&order_vt, index);
			layer = turn->box;
			if (!layer->vt_tree)
				continue;

			/* The boxes of the tree are layers of their own, so their parents' opacity is applied here. */
			fade = 1.0f;
			for (up = layer->parent; up != NULL && up->vt_tree; up = up->parent)
				fade *= up->style->opacity;
			if (fade <= LIST_OPACITY_NONE)
				continue;
			list_layer_groups(&walk, turn);
			fade = 1.0f;
			for (up = layer->parent; up != NULL && up->vt_tree; up = up->parent) {
				held = list_group_holds(&walk, up);
				if (!held)
					fade *= up->style->opacity;
			}
			clips = list_layer_clips(&walk, layer, NULL, NULL);
			first = list->items.count;

			list_layer_turn(&walk, turn);
			/* A group's scale, which its pictures are in (its turn is a group of its own, opened above). */
			list_layer_scale(&walk, first, layer, NULL);
			if (fade < 1.0f)
				list_fade(&walk, first, fade);
			while (clips > 0) {
				list_unclip(&walk);
				clips--;
			}
		}
		list_groups_close(&walk, NULL);
		wb_vector_release(&order_vt);
		if (walk.error != 0) {
			wb_vector_release(&walk.pin_runs);
			paint_release(list);
			return walk.error;
		}
		list_pin_finish(&walk, 0U);
		list_video_backdrops(list);
		return 0;
	}

	/* The items of a page that shows no view transition carry the pins of their boxes (one that is shown is drawn at its own scroll, which its flag says). */
	walk.pinning = tree->transition == NULL || !tree->transition->show;
	/* The loop over the layers makes the layers' filter groups, so their positioned descendants are inside them. */
	walk.loop_groups = 1;

	/* The canvas's background image, under everything. */
	list_canvas_background(&walk, tree);

	/* The positioned boxes in painting order (kept by the tree), and where the normal flow goes among them. */
	error = layout_stacking_kept(tree, &order, &order_count, &flow_index);
	if (error != 0) {
		wb_vector_release(&walk.pin_runs);
		paint_release(list);
		return error;
	}

	/*
	 * The places the list may be cut at, so that the turns of a box may be painted again alone: not while a view
	 * transition is shown.
	 */
	cuts = NULL;
	if (walk.pinning)
		cuts = list_cuts_new(list, tree, walk.canvas_box, order_count);
	if (cuts != NULL)
		cuts->blends = walk.blends;

	/* The turns end where they begin when there are none: nothing is added to a pointer to no array. */
	walk.turns_end = order;
	if (order_count != 0)
		walk.turns_end += order_count;

	/* The positioned boxes below the flow, the flow from the root, then the ones above it. */
	for (index = 0; index < order_count; index++) {
		if (index == flow_index) {
			list_groups_close(&walk, NULL);
			list_pin_set(&walk, 0);
			if (cuts != NULL)
				list_cut_note(&walk, &cuts->flow);
			list_box(&walk, tree->root, NULL, 0);
		}
		turn = &order[index];

		/* The turn's items start after the groups that do not hold its box end, whether or not it paints any. */
		list_groups_close(&walk, turn->box);
		if (cuts != NULL)
			list_cut_note(&walk, &cuts->turns[index]);
		list_turn_paint(&walk, turn);
	}

	/* The flow is last when no box is above it. */
	list_groups_close(&walk, NULL);
	if (cuts != NULL)
		list_cut_note(&walk, &cuts->end);
	if (flow_index == order_count) {
		list_pin_set(&walk, 0);
		if (cuts != NULL)
			list_cut_note(&walk, &cuts->flow);
		list_box(&walk, tree->root, NULL, 0);
	}
	if (walk.error != 0) {
		wb_vector_release(&walk.pin_runs);
		paint_release(list);
		return walk.error;
	}

	/* The items of each run of boxes get the pin of the run. */
	list_pin_finish(&walk, 0U);

	/* The videos a backdrop filter reaches are not left to a layer. */
	list_video_backdrops(list);

	/* The frames whose items stand as they were put in. */
	list_frame_slots_check(list);
	list->url_clips = walk.url_clips;

	/* Whether moving the items by their pins would draw something else than painting again. */
	apart = list_pins_apart(list, tree);
	if (apart)
		list->pins_apart = 1;

	/* And whether moving the rolled scroller's content would. */
	list->roll_flags |= list_roll_apart(list, tree);

	/* Text larger than the rasterizer draws is drawn as smaller text in a group that enlarges it (the cuts move with the items). */
	error = list_large_text(&walk, cuts);
	if (error != 0) {
		paint_release(list);
		return error;
	}

	/* The cuts are kept with the list. */
	if (cuts != NULL) {
		cuts->built = list->items.count;
		cuts->layers = list_holds_layers(list);
		list->cuts = cuts;
	}

	/* Succeeded: the list holds the page's painting. */
	return 0;
}

/* Paints one turn of the loop over the layers: the groups and clips around its box, its pin, and the layer faded and scaled as its ancestors have it. */
static void
list_turn_paint(
	struct list_walk *walk,
	const struct layout_stack_entry *turn)
{
	const struct layout_box *layer;
	size_t first;
	float fade;
	int clips;
	int past;

	/* A layer is painted apart from its ancestors, so their opacity is applied here; one of none paints nothing. */
	layer = turn->box;
	fade = list_layer_opacity(NULL, layer, NULL);
	if (fade <= LIST_OPACITY_NONE)
		return;

	/* One the scroller around it does not show is left out. */
	past = list_turn_past(walk, layer);
	if (past)
		return;

	/* The groups and clips around it, and the pin that moves it; a group applies its box's opacity when it ends. */
	list_layer_groups(walk, turn);
	fade = list_layer_opacity(walk, layer, NULL);
	clips = list_layer_clips(walk, layer, NULL, NULL);
	list_pin_box(walk, layer);

	/* The turn, scaled and faded as the boxes around it are. */
	first = walk->list->items.count;
	list_layer_turn(walk, turn);
	list_layer_scale(walk, first, layer, NULL);
	if (fade < 1.0f)
		list_fade(walk, first, fade);

	/* The clips end. */
	while (clips > 0) {
		list_unclip(walk);
		clips--;
	}
}

/*
 * Frees a display list.
 */
void
paint_release(
	struct paint_list *list)
{
	struct paint_frame **frame;
	struct paint_keep *keep;
	size_t index;

	/* What the items point into that others keep (such as the tiles of a PDF's pages). */
	for (index = 0; index < list->keeps.count; index++) {
		keep = wb_vector_at(&list->keeps, index);
		keep->release(keep->owner);
	}
	wb_vector_release(&list->keeps);

	/* The frames' documents the items point into. */
	for (index = 0; index < list->frames.count; index++) {
		frame = wb_vector_at(&list->frames, index);
		paint_frame_release(*frame);
	}
	wb_vector_release(&list->frames);
	wb_vector_release(&list->slots);

	/* The items and the glyphs they point at, and the bytes counted for them. */
	wb_stats_memory_add(WB_MEMORY_LIST, -(int64_t)list->stats_bytes);
	list->stats_bytes = 0;
	wb_vector_release(&list->items);
	wb_arena_release(&list->arena);
	memset(list, 0, sizeof(*list));
}

/* Makes an empty list: no items, no frames, an empty arena. */
void
paint_list_init(
	struct paint_list *list)
{
	/* Nothing in it. */
	memset(list, 0, sizeof(*list));
	wb_arena_init(&list->arena, 0);
	wb_vector_init(&list->items, sizeof(struct paint_item));
	wb_vector_init(&list->frames, sizeof(struct paint_frame *));
	wb_vector_init(&list->slots, sizeof(struct paint_frame_slot));
	wb_vector_init(&list->keeps, sizeof(struct paint_keep));
}

/*
 * Makes the list of an empty page, which draws the canvas alone: white, or
 * the dark scheme's color (dark).
 */
void
paint_list_empty_page(
	struct paint_list *list,
	int dark)
{
	/* No items over the color a page has when it gives none. */
	paint_list_init(list);
	list->canvas_color = LIST_CANVAS_DEFAULT;
	if (dark)
		list->canvas_color = LIST_CANVAS_DEFAULT_DARK;
}

/*
 * Paints again the runs of the turns of the stacking contexts around some
 * boxes of the tree a list was painted of, each as the whole list has it,
 * into a region pushed to regions.  A run has as many items as it has in
 * the list (filled up with items that draw nothing).  list may have no
 * items left; its cuts and its slots are read.  Reports 0, EAGAIN when the
 * list cannot be painted so (the page is painted whole), or ENOMEM; regions
 * is left empty then.
 */
int
paint_regions_make(
	const struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *const *boxes,
	size_t count,
	struct wb_vector *regions)
{
	const struct layout_stack_entry *order;
	const struct list_region_run *run;
	struct paint_region *region;
	struct paint_region **made;
	struct wb_vector runs;
	int64_t started;
	size_t index;
	size_t items;
	uint32_t roll;
	int error;

	/* A list whose rolled scroller is not the tree's is painted whole. */
	roll = 0;
	if (tree->roll_box != NULL)
		roll = layout_roll_base(tree);
	if (list->roll != roll)
		return EAGAIN;
	if (roll != 0U && list->pin_count != roll + tree->roll_count)
		return EAGAIN;

	/* The runs of turns around the boxes. */
	started = wb_stats_now_us();
	wb_vector_init(&runs, sizeof(struct list_region_run));
	error = list_region_runs(list, tree, boxes, count, &order, &runs);

	/* Each run painted again. */
	items = 0;
	for (index = 0; error == 0 && index < runs.count; index++) {
		run = wb_vector_at(&runs, index);
		error = list_region_paint(list, tree, order, run, &region);
		if (error != 0)
			break;
		error = wb_vector_push(regions, &region);
		if (error != 0) {
			paint_region_release(region);
			break;
		}
		items += region->items.count;
	}
	wb_vector_release(&runs);

	/* A failure leaves no region. */
	if (error != 0) {
		for (index = 0; index < regions->count; index++) {
			made = wb_vector_at(regions, index);
			paint_region_release(*made);
		}
		wb_vector_clear(regions);
		return error;
	}

	/* Succeeded: the runs are painted. */
	wb_stats_add(WB_STAT_PAINT_REGION_COUNT, (int64_t)regions->count);
	wb_stats_add(WB_STAT_PAINT_REGION_ITEMS, (int64_t)items);
	wb_stats_add(WB_STAT_PAINT_REGION_US, wb_stats_now_us() - started);
	return 0;
}

/*
 * Takes the places of the turns inside regions that a scene now shows, so
 * that a context inside one of them is painted again alone next time.
 */
void
paint_regions_settle(
	const struct paint_list *list,
	const struct wb_vector *regions)
{
	struct paint_region *const *made;
	const struct paint_region *region;
	struct paint_cut *cut;
	size_t index;
	size_t turn;

	/* Each region's turns, at their places in the list. */
	for (index = 0; index < regions->count; index++) {
		made = wb_vector_at(regions, index);
		region = *made;
		for (turn = 0; turn < region->turn_count; turn++) {
			cut = &list->cuts->turns[region->first_turn + turn];
			if (region->turns[turn] == PAINT_CUT_NONE)
				cut->first = PAINT_CUT_NONE;
			else
				cut->first = region->at + region->turns[turn];
		}
	}
}

/* Lets go of a region, from any thread (NULL is nothing); the last holder frees it. */
void
paint_region_release(
	struct paint_region *region)
{
	unsigned refs;

	/* Nothing held. */
	if (region == NULL)
		return;

	/* Held by others still. */
	refs = portable_atomic_sub_fetch(&region->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last one. */
	list_region_free(region);
}

/*
 * Finds where a replaced box's image stands in its content box, under
 * object-fit and object-position.
 *
 * The rectangle is from the content box's top left and may reach beyond it.
 * A box without an image, or with object-fit: fill, gives its content box.
 */
void
paint_image_place(
	const struct layout_box *box,
	layout_unit *left,
	layout_unit *top,
	layout_unit *width,
	layout_unit *height)
{
	const struct css_length *position;
	layout_unit image_width;
	layout_unit image_height;
	float scale;
	float scale_height;
	int fit;

	/* The whole content box, unless the image is fitted in it. */
	*left = 0;
	*top = 0;
	*width = box->width;
	*height = box->height;

	/* Without a picture, or with fill, the image is stretched over the content box. */
	fit = box->style->object_fit;
	if (box->image == NULL ||
	    fit == CSS_OBJECT_FIT_FILL ||
	    box->width <= 0 ||
	    box->height <= 0 ||
	    box->image->width <= 0 ||
	    box->image->height <= 0)
		return;

	/* The image's own size; one without a size is stretched too. */
	image_width = layout_from_px((float)img_natural_width(box->image) * box->style->zoom_eff);
	image_height = layout_from_px((float)img_natural_height(box->image) * box->style->zoom_eff);
	if (image_width <= 0 || image_height <= 0)
		return;

	/* The size the fit gives the image: none keeps it, contain fits inside, cover covers, scale-down is the smaller of none and contain. */
	scale = (float)box->width / (float)image_width;
	scale_height = (float)box->height / (float)image_height;
	if (fit == CSS_OBJECT_FIT_COVER) {
		if (scale_height > scale)
			scale = scale_height;
	} else if (fit == CSS_OBJECT_FIT_CONTAIN || fit == CSS_OBJECT_FIT_SCALE_DOWN) {
		if (scale_height < scale)
			scale = scale_height;
		if (fit == CSS_OBJECT_FIT_SCALE_DOWN && scale > 1.0f)
			scale = 1.0f;
	} else {
		scale = 1.0f;
	}
	*width = (layout_unit)((float)image_width * scale);
	*height = (layout_unit)((float)image_height * scale);

	/* object-position places it in the content box: a percentage of the free room, or a length from the edge. */
	position = box->style->object_position;
	*left = list_background_offset(&position[0], box->width - *width);
	*top = list_background_offset(&position[1], box->height - *height);
}

/*
 * Finds the area a <mask> element's drawing covers for a box: its border box (an inline box's spans as one piece), grown
 * on each side to where its outer shadows and its outline reach, at most LIST_MASK_REACH_MAX pixels.  The mask's drawing
 * and the display list's item both take it.
 */
int
paint_mask_area(
	const struct layout_box *box,
	struct paint_mask_area *area)
{
	const struct css_shadow *shadow;
	struct list_area border;
	layout_unit reach[4];
	layout_unit grow;
	layout_unit moved_x;
	layout_unit moved_y;
	layout_unit blur;
	layout_unit deviation;
	layout_unit limit;
	float zoom;
	int index;
	int side;
	int found;

	/* The border box, which an inline box without spans has none of. */
	found = list_mask_border(box, &border);
	if (!found)
		return 0;
	for (side = 0; side < 4; side++)
		reach[side] = 0;

	/* As far as each outer shadow that shows reaches: its spread and blur, moved by its offset. */
	for (index = 0; index < box->style->shadow_count; index++) {
		shadow = &box->style->shadows[index];
		if (shadow->inset || (shadow->color >> 24) == 0)
			continue;
		grow = list_shadow_length(shadow->spread);
		blur = list_shadow_length(shadow->blur);
		if (blur >= LAYOUT_UNIT / 2) {
			deviation = blur / 2;
			if (deviation > PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT)
				deviation = PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT;
			grow += deviation * PAINT_SHADOW_REACH;
		}
		moved_x = list_shadow_length(shadow->x);
		moved_y = list_shadow_length(shadow->y);
		if (grow - moved_x > reach[CSS_LEFT])
			reach[CSS_LEFT] = grow - moved_x;
		if (grow + moved_x > reach[CSS_RIGHT])
			reach[CSS_RIGHT] = grow + moved_x;
		if (grow - moved_y > reach[CSS_TOP])
			reach[CSS_TOP] = grow - moved_y;
		if (grow + moved_y > reach[CSS_BOTTOM])
			reach[CSS_BOTTOM] = grow + moved_y;
	}

	/* As far as the outline reaches, its width past its offset. */
	if (box->style->outline_width > 0.0f) {
		grow = list_shadow_length(box->style->outline_width) + list_shadow_length(box->style->outline_offset);
		for (side = 0; side < 4; side++) {
			if (grow > reach[side])
				reach[side] = grow;
		}
	}

	/* A reach past the limit stops at it. */
	zoom = box->style->zoom_eff;
	if (zoom <= 0.0f)
		zoom = 1.0f;
	limit = list_shadow_length(LIST_MASK_REACH_MAX * zoom);
	for (side = 0; side < 4; side++) {
		if (reach[side] > limit)
			reach[side] = limit;
	}

	/* The border box and the area around it. */
	area->box_x = border.x;
	area->box_y = border.y;
	area->box_width = border.width;
	area->box_height = border.height;
	area->x = border.x - reach[CSS_LEFT];
	area->y = border.y - reach[CSS_TOP];
	area->width = list_shadow_unit((int64_t)border.width + reach[CSS_LEFT] + reach[CSS_RIGHT]);
	area->height = list_shadow_unit((int64_t)border.height + reach[CSS_TOP] + reach[CSS_BOTTOM]);

	/* Succeeded: the area. */
	return 1;
}

/*
 * Adds a ring around a rectangle on top of everything painted so far: four
 * filled rectangles of a thickness just outside it (the focus ring of the
 * focused element).
 */
int
paint_add_ring(
	struct paint_list *list,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	layout_unit thickness,
	uint32_t color)
{
	struct paint_item edges[4];
	size_t index;
	int error;

	/* The four edges, all of one color. */
	memset(edges, 0, sizeof(edges));
	for (index = 0; index < 4U; index++) {
		edges[index].kind = PAINT_RECT;
		edges[index].color = color;
	}

	/* The top edge, across the corners. */
	edges[0].x = x - thickness;
	edges[0].y = y - thickness;
	edges[0].width = width + 2 * thickness;
	edges[0].height = thickness;

	/* The bottom edge, across the corners. */
	edges[1].x = x - thickness;
	edges[1].y = y + height;
	edges[1].width = width + 2 * thickness;
	edges[1].height = thickness;

	/* The left edge, between the top and the bottom. */
	edges[2].x = x - thickness;
	edges[2].y = y;
	edges[2].width = thickness;
	edges[2].height = height;

	/* The right edge, between the top and the bottom. */
	edges[3].x = x + width;
	edges[3].y = y;
	edges[3].width = thickness;
	edges[3].height = height;

	/* The items, last in the list so they are drawn over the page. */
	for (index = 0; index < 4U; index++) {
		error = wb_vector_push(&list->items, &edges[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the ring is in the list. */
	return 0;
}

/*
 * Adds a filled rectangle on top of everything painted so far (the caret
 * of a focused text control).
 */
int
paint_add_rect(
	struct paint_list *list,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	uint32_t color)
{
	struct paint_item item;
	int error;

	/* The rectangle. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = x;
	item.y = y;
	item.width = width;
	item.height = height;
	item.color = color;

	/* The item, last in the list so it is drawn over the page. */
	error = wb_vector_push(&list->items, &item);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is in the list. */
	return 0;
}

/*
 * Adds the start of a clip to the padding box of a box of a tree that clips
 * its content, after everything painted so far (around what is drawn over
 * the page inside that box), moved as the box is.
 */
int
paint_add_box_clip(
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	struct paint_item item;

	/* The clip, with the pin of the box. */
	list_clip_item(box, &item);
	item.pin = layout_pin_of(tree, box);
	return wb_vector_push(&list->items, &item);
}

/*
 * Adds the end of the last clip started after everything painted so far,
 * with a pin (that of what it ends around).
 */
int
paint_add_unclip(
	struct paint_list *list,
	uint32_t pin)
{
	struct paint_item item;

	/* The end of the clip. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_UNCLIP;
	item.pin = pin;
	return wb_vector_push(&list->items, &item);
}

/*
 * Opens what a box's drawing over a list after everything painted so far
 * (box NULL: nothing) is drawn in, as the box's content is in the walk: the
 * box and each ancestor, the outermost first, turn or filter it in a group or
 * scale it (paint_around_end), and cut it by their clip-path or clip: rect()
 * (the rectangle around a polygon) and when it is a clipping box around the box
 * that the box does not get out of, or the box itself when own and it clips.
 * Their opacity fades it at the end.
 */
int
paint_around_begin(
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *box,
	int own,
	struct paint_around *around)
{
	const struct layout_box *clips[LAYOUT_CLIP_DEPTH];
	const struct layout_box *chain[PAINT_AROUND_DEPTH];
	unsigned char cuts[PAINT_AROUND_DEPTH];
	unsigned char filters[PAINT_AROUND_DEPTH];
	unsigned char shapes[PAINT_AROUND_DEPTH];
	struct paint_around_box *level;
	struct layout_paint_map map;
	const struct layout_box *up;
	struct list_walk walk;
	struct paint_item *item;
	size_t at;
	int count;
	int clip;
	int maps;
	int cut;
	int mapped;
	int shaped;
	int filtered;
	int error;

	/* Nothing is opened yet. */
	around->count = 0;
	around->first = list->items.count;
	around->fade = 1.0f;
	if (box == NULL)
		return 0;

	/* The opacity of the box and of its ancestors (a text's box, and a cut box's part between its blocks, are in a box of the same style). */
	for (up = box; up != NULL; up = layout_map_above(up)) {
		if (up->kind != LAYOUT_TEXT && up->split_part != 3)
			around->fade *= up->style->opacity;
	}

	/* The box and its ancestors that cut, map or filter it, the nearest first. */
	count = layout_layer_clips(box, clips, LAYOUT_CLIP_DEPTH);
	clip = 0;
	maps = 0;
	for (up = box; up != NULL && around->count < PAINT_AROUND_DEPTH; up = layout_map_above(up)) {
		cut = up == box ? own && layout_clip_axes(up) != 0U : clip < count && clips[clip] == up;
		if (up != box && cut)
			clip++;
		mapped = maps < 16 && layout_paint_map(up, &map);

		/* A text's box has the style of the element it is in, whose clip-path is the element's box's. */
		shaped = up->kind != LAYOUT_TEXT && (up->style->clip_url != NULL || up->style->clip_shape != NULL || up->style->clip_rect);
		filtered = up->kind != LAYOUT_TEXT && up->split_part != 3 && list_filter_grouped(up);
		if (!cut && !mapped && !shaped && !filtered)
			continue;
		maps += mapped;
		chain[around->count] = up;
		filters[around->count] = (unsigned char)filtered;
		shapes[around->count] = (unsigned char)shaped;
		cuts[around->count++] = (unsigned char)cut;
	}

	/* Each, the outermost first: its group or its scale, then its clips inside. */
	memset(&walk, 0, sizeof(walk));
	walk.list = list;
	walk.source = tree;
	for (count = 0; count < around->count; count++) {
		up = chain[around->count - 1 - count];
		level = &around->boxes[count];
		memset(level, 0, sizeof(*level));
		level->box = up;
		level->start = list->items.count;
		mapped = layout_paint_map(up, &map);
		if (mapped)
			level->scaled = (unsigned char)layout_paint_map_plain(up, &map);
		filtered = filters[around->count - 1 - count];
		if (filtered || (mapped && !level->scaled)) {
			/* The group, with the box's filters: one that filters is just as large as what is drawn in it (its picture is drawn apart). */
			level->group = list->items.count;
			list_filter_items(&walk, up, up->style->filters, filtered ? up->style->filter_count : 0, PAINT_GROUP);
			if (walk.error != 0)
				return walk.error;
			level->grouped = 1;
			item = wb_vector_at(&list->items, level->group);
			item->pin = layout_pin_of(tree, up);
			if (filtered) {
				item->width = 0;
				item->height = 0;
			}

			/* The map of a transform that turns. */
			if (mapped && !level->scaled) {
				item->transformed = 1;
				list_group_map(item, &map);
				item->turned_by = up;
				item->magnify = list_magnify(up);
			}
		}
		at = list->items.count;
		if (shapes[around->count - 1 - count])
			level->clipped = (unsigned char)list_clip_path(&walk, up);
		if (walk.error != 0)
			return walk.error;
		if (level->clipped)
			paint_pin_items(list, at, layout_pin_of(tree, up));
		if (cuts[around->count - 1 - count]) {
			error = paint_add_box_clip(list, tree, up);
			if (error != 0)
				return error;
			level->clipped++;
		}
	}

	/* Succeeded: the drawing goes in. */
	return 0;
}

/*
 * Ends what paint_around_begin opened, the innermost first, with the pin of
 * what was drawn inside: each clip ends, each group is fitted to what it
 * holds and ends, and each scale is done to what was added for its box.  What
 * was drawn is then faded by the opacity of the boxes.
 */
int
paint_around_end(
	struct paint_list *list,
	struct paint_around *around,
	uint32_t pin)
{
	struct paint_around_box *level;
	struct list_walk walk;
	struct paint_item item;
	int error;

	memset(&walk, 0, sizeof(walk));
	walk.list = list;
	while (around->count > 0) {
		level = &around->boxes[--around->count];
		for (; level->clipped > 0; level->clipped--) {
			error = paint_add_unclip(list, pin);
			if (error != 0)
				return error;
		}
		if (level->grouped) {
			list_group_fit(&walk, level->group, list->items.count);
			memset(&item, 0, sizeof(item));
			item.kind = PAINT_GROUP_END;
			item.pin = pin;
			error = wb_vector_push(&list->items, &item);
			if (error != 0)
				return error;
		}
		if (level->scaled) {
			list_scale(&walk, level->start, level->box);
			if (walk.error != 0)
				return walk.error;
		}
	}

	/* The opacity of the boxes, which nothing opened applied. */
	if (around->fade < 1.0f)
		list_fade(&walk, around->first, around->fade);

	/* Succeeded: everything opened is ended. */
	return 0;
}

/*
 * Adds a filled rectangle with the same rounded corners on top of everything
 * painted so far (the place of a scroller).
 */
int
paint_add_round_rect(
	struct paint_list *list,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	layout_unit radius,
	uint32_t color)
{
	struct paint_item item;
	int corner;
	int error;

	/* The rectangle, its four corners the same. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = x;
	item.y = y;
	item.width = width;
	item.height = height;
	item.color = color;
	item.rounded = 1;
	for (corner = 0; corner < 4; corner++) {
		item.radius[corner][0] = radius;
		item.radius[corner][1] = radius;
	}

	/* The item, last in the list so it is drawn over the page. */
	error = wb_vector_push(&list->items, &item);
	if (error != 0)
		return error;

	/* Succeeded: the rectangle is in the list. */
	return 0;
}

/*
 * Writes a display list as text, one item a line, in pixels.
 */
int
paint_dump(
	const struct paint_list *list,
	struct wb_buffer *out)
{
	const struct paint_item *item;
	const struct svg_filter_program *program;
	uint32_t code_point;
	size_t index;
	size_t glyph;
	int index_filter;
	int corner;
	int error;

	/* The canvas: its size and color. */
	wb_buffer_printf(out, "canvas %.2f x %.2f ", (double)layout_to_px(list->width), (double)layout_to_px(list->height));
	list_color(out, list->canvas_color);
	wb_buffer_append_string(out, "\n");

	/* Each item in painting order. */
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);

		/* A clip: the rectangle the items until its end are drawn inside. */
		if (item->kind == PAINT_CLIP) {
			wb_buffer_printf(out, "clip %.2f %.2f %.2f %.2f", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height));
			if ((item->open & PAINT_CLIP_OPEN_X) != 0U)
				wb_buffer_append_string(out, " open-x");
			if ((item->open & PAINT_CLIP_OPEN_Y) != 0U)
				wb_buffer_append_string(out, " open-y");
			wb_buffer_append_string(out, "\n");
			continue;
		}

		/* The end of the last clip. */
		if (item->kind == PAINT_UNCLIP) {
			wb_buffer_append_string(out, "unclip\n");
			continue;
		}

		/* A rectangle: its position, size and color. */
		if (item->kind == PAINT_RECT) {
			wb_buffer_printf(out, "rect %.2f %.2f %.2f %.2f ", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height));
			list_color(out, item->color);
			if (item->mask_layer != 0)
				wb_buffer_printf(out, " mask-layer %d", item->mask_layer - 1);
			if (item->mask_luminance)
				wb_buffer_append_string(out, " luminance");
			if (item->rounded) {
				wb_buffer_append_string(out, " radius");
				for (corner = 0; corner < 4; corner++)
					wb_buffer_printf(out, " %.2f/%.2f", (double)layout_to_px(item->radius[corner][0]),
					    (double)layout_to_px(item->radius[corner][1]));
				if (item->ring != 0)
					wb_buffer_printf(out, " ring %.2f", (double)layout_to_px(item->ring));
			}
			if (item->shadow != NULL) {
				wb_buffer_printf(out, " shadow %.2f %.2f %.2f %.2f deviation %.2f radius",
				    (double)layout_to_px(item->shadow_x), (double)layout_to_px(item->shadow_y),
				    (double)layout_to_px(item->shadow->width), (double)layout_to_px(item->shadow->height),
				    (double)layout_to_px(item->shadow->deviation));
				for (corner = 0; corner < 4; corner++)
					wb_buffer_printf(out, " %.2f/%.2f", (double)layout_to_px(item->shadow->radius[corner][0]),
					    (double)layout_to_px(item->shadow->radius[corner][1]));
				if (item->shadow->inset)
					wb_buffer_append_string(out, " inset");
			}
			wb_buffer_append_string(out, "\n");
			continue;
		}

		/* A backdrop filter: its rectangle and the number of functions. */
		if (item->kind == PAINT_BACKDROP) {
			wb_buffer_printf(out, "backdrop %.2f %.2f %.2f %.2f %d\n", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height), item->filter_count);
			continue;
		}

		/* A filtered group: its rectangle and the number of functions. */
		if (item->kind == PAINT_GROUP) {
			wb_buffer_printf(out, "group %.2f %.2f %.2f %.2f %d%s", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height), item->filter_count, item->masked ? " mask" : "");
			for (index_filter = 0; index_filter < item->filter_count; index_filter++) {
				program = item->filters[index_filter].program;
				if (program == NULL)
					continue;
				wb_buffer_printf(out, " program %d region %.2f %.2f %.2f %.2f from %.2f %.2f", program->step_count,
				    (double)program->region[0], (double)program->region[1], (double)program->region[2], (double)program->region[3],
				    (double)layout_to_px(item->filter_x), (double)layout_to_px(item->filter_y));
			}
			if (item->faded)
				wb_buffer_printf(out, " fade %.2f", (double)item->fade);
			wb_buffer_append_string(out, "\n");
			continue;
		}
		if (item->kind == PAINT_GROUP_END) {
			wb_buffer_append_string(out, "endgroup\n");
			continue;
		}

		/* A view transition's picture: the box it is drawn over (its scene is named by its address, not written). */
		if (item->kind == PAINT_FRAME && (item->frame & PAINT_FRAME_HELD) != 0U) {
			wb_buffer_printf(out, "picture %.2f %.2f %.2f %.2f\n", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height));
			continue;
		}

		/* A frame committed apart: its number and content box. */
		if (item->kind == PAINT_FRAME) {
			wb_buffer_printf(out, "frame %.2f %.2f %.2f %.2f %llu\n", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height), (unsigned long long)item->frame);
			continue;
		}

		/* An image: its rectangle and its image's size. */
		if (item->kind == PAINT_IMAGE) {
			wb_buffer_printf(out, "image %.2f %.2f %.2f %.2f %dx%d", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height), item->image->width, item->image->height);
			if (item->texel_width > 0)
				wb_buffer_printf(out, " texels %d %d %d %d", item->texel_x, item->texel_y, item->texel_width, item->texel_height);
			if (item->tint)
				wb_buffer_printf(out, " mask #%08x", (unsigned)item->color);
			if (item->nearest)
				wb_buffer_printf(out, " nearest");
			wb_buffer_printf(out, "\n");
			continue;
		}

		/* A video: its rectangle, its layer, whether the layer may show it and the video's size. */
		if (item->kind == PAINT_VIDEO) {
			wb_buffer_printf(out, "video %.2f %.2f %.2f %.2f layer %u ok %d %dx%d\n", (double)layout_to_px(item->x), (double)layout_to_px(item->y),
			    (double)layout_to_px(item->width), (double)layout_to_px(item->height), (unsigned)item->layer, item->layer_ok,
			    item->video_width, item->video_height);
			continue;
		}

		/* A text run: its origin, font, color and characters. */
		wb_buffer_printf(out, "text %.2f %.2f %upx face %d bold %d ", (double)layout_to_px(item->x),
		    (double)layout_to_px(item->y), item->font.pixels, item->font.face, item->font.bold);
		list_color(out, item->color);
		if (item->image != NULL)
			wb_buffer_printf(out, " fill %dx%d %.2f %.2f %.2f %.2f", item->image->width, item->image->height,
			    (double)layout_to_px(item->fill_x), (double)layout_to_px(item->fill_y),
			    (double)layout_to_px(item->fill_width), (double)layout_to_px(item->fill_height));
		wb_buffer_append_string(out, " \"");
		for (glyph = 0; glyph < item->glyph_count; glyph++) {
			code_point = item->glyphs[glyph].code_point;
			if (TEXT_GLYPH_IS_UPRIGHT(code_point))
				code_point -= TEXT_GLYPH_UPRIGHT;
			if (TEXT_GLYPH_IS_PLAIN(code_point))
				code_point -= TEXT_GLYPH_PLAIN;
			code_point = text_glyph_unsmall(code_point);
			wb_buffer_append_utf8(out, code_point);
		}
		wb_buffer_append_string(out, "\"\n");
	}

	/* Reports a buffer that could not grow. */
	error = wb_buffer_reserve(out, 1);
	if (error != 0)
		return error;

	/* Succeeded: the dump is written. */
	return 0;
}

/*
 * Starts a clip stack for a target of a size: only the whole target.
 */
void
paint_clips_init(
	struct paint_clips *clips,
	int width,
	int height)
{
	struct paint_clip *whole;

	/* The target's rectangle is the first clip. */
	memset(clips, 0, sizeof(*clips));
	whole = &clips->stack[0];
	whole->right = (float)width;
	whole->bottom = (float)height;
	whole->pixel_right = width;
	whole->pixel_bottom = height;
}

/*
 * Gives the scroll one item of a list is drawn at: the drawing's scroll,
 * less how far the item's pin moves its box at the pin scroll beyond what
 * the list was painted with (an item without a pin is at the drawing's
 * scroll).
 */
layout_unit
paint_item_scroll(
	const struct paint_scroll *scroll,
	const struct paint_item *item)
{
	const struct layout_pin *pin;
	layout_unit moved;
	layout_unit rolled;
	layout_unit at;

	/* An item no pin holds is at the drawing's scroll. */
	if (scroll->pins == NULL || item->pin == 0 || item->pin >= scroll->pin_count)
		return scroll->scroll_y;

	/* The box's move down at this scroll beyond the move it was painted with. */
	moved = layout_pin_moved(scroll->pins, scroll->pin_count, item->pin, scroll->pin_scroll);
	at = scroll->scroll_y - moved;

	/* An item of the rolled scroller moves up as that scroller scrolls on. */
	if (scroll->roll_set) {
		pin = &scroll->pins[item->pin];
		rolled = layout_pin_rolled(pin, scroll->roll_y);
		at += rolled;
	}

	/* Succeeded: the scroll the item is drawn at. */
	return at;
}

/*
 * Adds the open picker of a select on top of everything painted so far: a
 * frame, the rows it shows (the highlighted one shaded, a disabled option's
 * label grey), and a scroll thumb when not all rows show.  It is drawn in the
 * light scheme on white, whatever the select's colors.
 */
int
paint_add_select_picker(
	struct paint_list *list,
	struct text_system *text,
	const struct paint_picker *picker)
{
	struct list_walk walk;
	struct list_area inner;
	const struct paint_picker_row *entry;
	const struct text_font *font;
	struct layout_units_line ordered;
	struct text_metrics metrics;
	layout_unit line;
	layout_unit top;
	layout_unit track;
	layout_unit length;
	layout_unit at;
	layout_unit baseline;
	layout_unit x;
	layout_unit y;
	uint32_t color;
	long long position;
	long index;
	long shown;
	int error;

	memset(&walk, 0, sizeof(walk));
	walk.list = list;
	walk.text = text;

	/* The frame, and the ground inside it. */
	list_rect(&walk, picker->x, picker->y, picker->width, picker->height, LIST_PICKER_FRAME);
	inner.x = picker->x + picker->border;
	inner.y = picker->y + picker->border;
	inner.width = picker->width - 2 * picker->border;
	inner.height = picker->height - 2 * picker->border;
	list_rect(&walk, inner.x, inner.y, inner.width, inner.height, LIST_PICKER_GROUND);

	/* The rows, clipped to the ground, each as tall as the next. */
	list_clip_rect(&walk, &inner);
	line = picker->row - layout_from_px(picker->zoom);
	error = text_font_metrics(walk.text, &picker->plain, &metrics);
	for (index = 0; index < picker->count && error == 0; index++) {
		entry = &picker->rows[index];
		top = inner.y + (layout_unit)index * picker->row - picker->offset;
		color = 0xff000000U;
		if (entry->active) {
			list_rect(&walk, inner.x, top, inner.width - picker->thumb, picker->row, list_control_light.row_active);
			color = list_control_light.row_active_text;
		}
		if (entry->disabled)
			color = list_control_light.row_disabled_text;
		font = entry->bold ? &picker->bold : &picker->plain;
		error = layout_units_line_begin(&ordered, walk.text, font, entry->text, entry->length, 0, entry->length, picker->rtl);
		if (error != 0)
			break;
		baseline = top + layout_leading_above(line - (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT) +
		    (layout_unit)metrics.ascent * LAYOUT_UNIT;
		list_units_line(&walk, &ordered, color, inner.x + entry->indent, baseline);
		layout_units_line_end(&ordered);

		/* A colour's swatch before its text, in a thin frame. */
		if (entry->has_swatch) {
			x = inner.x + layout_from_px((float)LAYOUT_LIST_START * picker->zoom);
			y = top + (picker->row - layout_from_px(12.0f * picker->zoom)) / 2;
			list_rect(&walk, x, y, layout_from_px(16.0f * picker->zoom), layout_from_px(12.0f * picker->zoom), LIST_PICKER_FRAME);
			list_rect(&walk, x + layout_from_px(picker->zoom), y + layout_from_px(picker->zoom), layout_from_px(14.0f * picker->zoom),
			    layout_from_px(10.0f * picker->zoom), entry->swatch);
		}
		if (entry->aside != NULL)
			error = list_picker_aside(&walk, picker, entry, &inner, top, baseline);
	}

	/* The thumb, at the right, as far down as the list is scrolled. */
	shown = picker->shown;
	if (picker->thumb > 0 && picker->total > shown && shown > 0) {
		track = inner.height;
		length = (layout_unit)((long long)track * shown / picker->total);
		if (length < picker->row)
			length = picker->row;
		position = (long long)picker->first * picker->row + picker->offset;
		at = (layout_unit)((long long)(track - length) * position / ((long long)(picker->total - shown) * picker->row));
		list_rect(&walk, picker->x + picker->width - picker->border - picker->thumb, inner.y + at, picker->thumb, length, LIST_PICKER_THUMB);
	}
	list_unclip(&walk);
	if (error != 0)
		return error;

	/* Succeeded: the picker is in the list (or the first error of the walk). */
	return walk.error;
}

/*
 * Draws a row's label at its right in grey, clear of the row's text: a label
 * too long for the room starts after the text and is cut at the end.
 */
static int
list_picker_aside(
	struct list_walk *walk,
	const struct paint_picker *picker,
	const struct paint_picker_row *entry,
	const struct list_area *inner,
	layout_unit top,
	layout_unit baseline)
{
	struct layout_units_line ordered;
	struct list_area area;
	layout_unit right;
	layout_unit left;
	layout_unit x;
	int error;

	/* Where it goes: ending at the row's right, but not over the text. */
	right = inner->x + inner->width - picker->thumb - layout_from_px(8.0f * picker->zoom);
	left = inner->x + entry->indent + entry->text_width + layout_from_px(16.0f * picker->zoom);
	x = right - entry->aside_width;
	if (x < left)
		x = left;
	if (x >= right)
		return 0;

	/* The label, cut to that room. */
	error = layout_units_line_begin(&ordered, walk->text, &picker->plain, entry->aside, entry->aside_length, 0, entry->aside_length,
	    picker->rtl);
	if (error != 0)
		return error;
	area.x = x;
	area.y = top;
	area.width = right - x;
	area.height = picker->row;
	list_clip_rect(walk, &area);
	list_units_line(walk, &ordered, 0xff757575U, x, baseline);
	list_unclip(walk);
	layout_units_line_end(&ordered);
	return 0;
}

/*
 * Adds the open calendar of a date input on top of everything painted so far:
 * a frame and its cells, each a ground, a frame for today or for the keys, and
 * its text, cut to the cell.  It is drawn in the light scheme, as a select's
 * picker is.
 */
int
paint_add_calendar_picker(
	struct paint_list *list,
	struct text_system *text,
	const struct paint_picker *picker,
	const struct paint_calendar_cell *cells,
	size_t count)
{
	struct list_walk walk;
	struct list_area area;
	const struct paint_calendar_cell *cell;
	struct layout_units_line ordered;
	struct text_metrics metrics;
	layout_unit pixel;
	layout_unit baseline;
	layout_unit x;
	layout_unit y;
	uint32_t color;
	uint32_t ring;
	size_t index;
	int error;

	memset(&walk, 0, sizeof(walk));
	walk.list = list;
	walk.text = text;

	/* The frame, and the ground inside it; the cells stay within it. */
	list_rect(&walk, picker->x, picker->y, picker->width, picker->height, LIST_PICKER_FRAME);
	area.x = picker->x + picker->border;
	area.y = picker->y + picker->border;
	area.width = picker->width - 2 * picker->border;
	area.height = picker->height - 2 * picker->border;
	list_rect(&walk, area.x, area.y, area.width, area.height, LIST_PICKER_GROUND);
	list_clip_rect(&walk, &area);

	/* Each cell. */
	pixel = layout_from_px(picker->zoom);
	if (pixel < 1)
		pixel = 1;
	error = text_font_metrics(walk.text, &picker->plain, &metrics);
	for (index = 0; index < count && error == 0; index++) {
		cell = &cells[index];
		x = picker->x + cell->x;
		y = picker->y + cell->y;
		color = 0xff000000U;
		if ((cell->flags & PAINT_CALENDAR_DIM) != 0U)
			color = LIST_CALENDAR_DIM;
		if ((cell->flags & PAINT_CALENDAR_DISABLED) != 0U)
			color = LIST_CALENDAR_DISABLED;
		if ((cell->flags & PAINT_CALENDAR_ACTIVE) != 0U) {
			list_rect(&walk, x, y, cell->width, cell->height, list_control_light.row_active);
			color = list_control_light.row_active_text;
		} else if ((cell->flags & PAINT_CALENDAR_HOVER) != 0U) {
			list_rect(&walk, x, y, cell->width, cell->height, LIST_CALENDAR_HOVER);
		}

		/* Today's thin frame, and a thicker one where the keys are. */
		ring = 0;
		if ((cell->flags & PAINT_CALENDAR_TODAY) != 0U)
			ring = LIST_PICKER_FRAME;
		if ((cell->flags & PAINT_CALENDAR_FOCUS) != 0U)
			ring = list_control_light.row_active;
		if (ring != 0U) {
			list_rect(&walk, x, y, cell->width, pixel, ring);
			list_rect(&walk, x, y + cell->height - pixel, cell->width, pixel, ring);
			list_rect(&walk, x, y, pixel, cell->height, ring);
			list_rect(&walk, x + cell->width - pixel, y, pixel, cell->height, ring);
		}
		if (cell->length == 0U)
			continue;

		/* The text, in the middle of the cell's height. */
		error = layout_units_line_begin(&ordered, walk.text, &picker->plain, cell->text, cell->length, 0, cell->length, 0);
		if (error != 0)
			break;
		baseline = y + layout_leading_above(cell->height - (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT) +
		    (layout_unit)metrics.ascent * LAYOUT_UNIT;
		list_units_line(&walk, &ordered, color, x + cell->text_x, baseline);
		layout_units_line_end(&ordered);
	}
	list_unclip(&walk);
	if (error != 0)
		return error;

	/* Succeeded: the calendar is in the list (or the first error of the walk). */
	return walk.error;
}

/*
 * Adds the bubble of an invalid control's message to a list, over what is in
 * it: the framed card on white, the arrow to the control, an orange mark and
 * the lines of the message.
 */
int
paint_add_validation_bubble(
	struct paint_list *list,
	struct text_system *text,
	const struct paint_bubble *bubble)
{
	struct list_walk walk;
	struct layout_units_line ordered;
	const struct layout_text_line *line;
	struct text_metrics metrics;
	layout_unit border;
	layout_unit step;
	layout_unit half;
	layout_unit top;
	layout_unit left;
	layout_unit mark;
	long index;
	long count;
	int error;

	memset(&walk, 0, sizeof(walk));
	walk.list = list;
	walk.text = text;

	/* The frame, and the white ground inside it. */
	border = layout_from_px(bubble->zoom);
	list_rect(&walk, bubble->x, bubble->y, bubble->width, bubble->height, LIST_BUBBLE_FRAME);
	list_rect(&walk, bubble->x + border, bubble->y + border, bubble->width - 2 * border, bubble->height - 2 * border, LIST_BUBBLE_GROUND);

	/* The arrow toward the control: rows that widen toward the card, a pixel each. */
	step = layout_from_px(bubble->zoom);
	count = step > 0 ? (long)(bubble->arrow / step) : 0;
	for (index = 0; index < count; index++) {
		half = (layout_unit)(index + 1) * step;
		top = bubble->above ? bubble->y + bubble->height + (layout_unit)(count - 1 - index) * step
		    : bubble->y - bubble->arrow + (layout_unit)index * step;
		list_rect(&walk, bubble->arrow_x - half, top, 2 * half, step, LIST_BUBBLE_FRAME);
	}

	/* The orange mark with its exclamation point. */
	left = bubble->x + bubble->pad;
	top = bubble->y + bubble->pad;
	list_rect(&walk, left, top, bubble->icon, bubble->icon, LIST_BUBBLE_MARK);
	mark = bubble->icon / 8;
	list_rect(&walk, left + bubble->icon / 2 - mark / 2, top + 2 * mark, mark, 3 * mark, LIST_BUBBLE_GROUND);
	list_rect(&walk, left + bubble->icon / 2 - mark / 2, top + 6 * mark, mark, mark, LIST_BUBBLE_GROUND);

	/* The lines of the message. */
	left += bubble->icon + bubble->gap;
	error = text_font_metrics(walk.text, &bubble->font, &metrics);
	for (index = 0; index < bubble->count && error == 0; index++) {
		line = &bubble->lines[index];
		if (line->end <= line->start)
			continue;
		top = bubble->y + bubble->pad + (layout_unit)index * bubble->row;
		error = layout_units_line_begin(&ordered, walk.text, &bubble->font, bubble->units, bubble->length, line->start, line->end, 0);
		if (error != 0)
			break;
		list_units_line(&walk, &ordered, LIST_BUBBLE_TEXT, left, top + (layout_unit)metrics.ascent * LAYOUT_UNIT);
		layout_units_line_end(&ordered);
	}
	if (error != 0)
		return error;

	/* Succeeded: the bubble is in the list (or the first error of the walk). */
	return walk.error;
}

/*
 * Gives the items of a list from an index on the pin of a box (0: none), for
 * the items added to a painted list (a focus ring, a caret).
 */
void
paint_pin_items(
	struct paint_list *list,
	size_t first,
	uint32_t pin)
{
	struct paint_item *item;
	size_t index;

	/* Every item added since the index. */
	for (index = first; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		item->pin = pin;
	}
}

/*
 * Starts a clip (a PAINT_CLIP item, the document scrolled up by
 * scroll_y): the top of the stack becomes its intersection with the clip
 * around it.
 */
void
paint_clips_push(
	struct paint_clips *clips,
	const struct paint_item *item,
	layout_unit scroll_y)
{
	const struct paint_clip *outer;
	struct paint_clip_round *round;
	struct paint_clip *inner;
	float edges[4];
	int corner;
	int edge;

	/* A clip past the stack's depth is only counted. */
	if (clips->depth >= PAINT_CLIP_DEPTH) {
		clips->ignored++;
		return;
	}

	/* The new clip starts as the one around it. */
	outer = &clips->stack[clips->depth];
	clips->depth++;
	inner = &clips->stack[clips->depth];
	*inner = *outer;

	/*
	 * A box's clip has its edges on whole pixels, rounded as a rectangle's are, so that it covers just what the box's
	 * background does; that of a clip-path keeps its own.
	 */
	edges[0] = layout_to_px(item->x);
	edges[1] = layout_to_px(item->y - scroll_y);
	edges[2] = layout_to_px(item->x + item->width);
	edges[3] = layout_to_px(item->y - scroll_y + item->height);
	for (edge = 0; edge < 4 && (item->open & PAINT_CLIP_EXACT) == 0U; edge++)
		edges[edge] = floorf(edges[edge] + 0.5f);

	/* Each edge on an axis the clip cuts moves in to the item's edge when that is further in. */
	if ((item->open & PAINT_CLIP_OPEN_X) == 0U) {
		if (edges[0] > inner->left)
			inner->left = edges[0];
		if (edges[2] < inner->right)
			inner->right = edges[2];
	}
	if ((item->open & PAINT_CLIP_OPEN_Y) == 0U) {
		if (edges[1] > inner->top)
			inner->top = edges[1];
		if (edges[3] < inner->bottom)
			inner->bottom = edges[3];
	}

	/* A clip with rounded corners also cuts by its shape (one past the most kept does not). */
	if (item->rounded && inner->round_count < PAINT_CLIP_ROUNDS) {
		round = &inner->round[inner->round_count];
		round->left = edges[0];
		round->top = edges[1];
		round->right = edges[2];
		round->bottom = edges[3];
		for (corner = 0; corner < 4; corner++) {
			round->radius[corner][0] = layout_to_px(item->radius[corner][0]);
			round->radius[corner][1] = layout_to_px(item->radius[corner][1]);
		}
		inner->round_count++;
	}

	/* The same edges on whole pixels (rounded to the nearest), for glyphs. */
	inner->pixel_left = (int)floorf(inner->left + 0.5f);
	inner->pixel_top = (int)floorf(inner->top + 0.5f);
	inner->pixel_right = (int)floorf(inner->right + 0.5f);
	inner->pixel_bottom = (int)floorf(inner->bottom + 0.5f);
}

/*
 * Finds where a rounded clip's row at a height (in pixels) starts and ends:
 * the curves of the corners beside it at that height.
 */
void
paint_clip_round_span(
	const struct paint_clip_round *round,
	float y,
	float *left,
	float *right)
{
	float inset;
	float down;
	int corner;
	int bottom;

	*left = round->left;
	*right = round->right;
	for (corner = 0; corner < 4; corner++) {
		if (round->radius[corner][0] <= 0.0f || round->radius[corner][1] <= 0.0f)
			continue;
		bottom = corner == CSS_BOTTOM_RIGHT || corner == CSS_BOTTOM_LEFT;
		if (bottom ? y <= round->bottom - round->radius[corner][1] : y >= round->top + round->radius[corner][1])
			continue;
		down = bottom ? (y - (round->bottom - round->radius[corner][1])) / round->radius[corner][1] :
		    (round->top + round->radius[corner][1] - y) / round->radius[corner][1];
		if (down > 1.0f)
			down = 1.0f;
		inset = round->radius[corner][0] * (1.0f - sqrtf(1.0f - down * down));
		if (corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT) {
			if (round->left + inset > *left)
				*left = round->left + inset;
		} else if (round->right - inset < *right) {
			*right = round->right - inset;
		}
	}
}

/*
 * Measures how much of a pixel one corner of a clip's rounded rectangle
 * leaves (1 outside the corner's box): the formula of the fragment shader's
 * corner function, which the rectangle clip's own edges do not repeat.  The
 * corner's box reaches from the ellipse's centre out past the rectangle's
 * edges, so a pixel whose centre is outside the rectangle beside the corner
 * (a fractional edge) is cut by the curve, not only by the edge's overlap.
 */
static float
paint_clip_corner_cover(
	const struct paint_clip_round *round,
	int corner,
	float cx,
	float cy)
{
	float rx;
	float ry;
	float ex;
	float ey;
	float u;
	float v;
	float g;
	float q;
	float d;
	float smaller;
	float share;
	int far_x;
	int far_y;

	/* A square corner leaves everything. */
	rx = round->radius[corner][0];
	ry = round->radius[corner][1];
	if (!(rx > 0.0f) || !(ry > 0.0f))
		return 1.0f;

	/* The ellipse's centre, by the side the corner is on, and the corner's box from it out on that side. */
	far_x = corner == CSS_TOP_RIGHT || corner == CSS_BOTTOM_RIGHT;
	far_y = corner == CSS_BOTTOM_RIGHT || corner == CSS_BOTTOM_LEFT;
	ex = far_x ? round->right - rx : round->left + rx;
	ey = far_y ? round->bottom - ry : round->top + ry;
	if (far_x ? cx < ex : cx >= ex)
		return 1.0f;
	if (far_y ? cy < ey : cy >= ey)
		return 1.0f;

	/* The distance of the centre to the ellipse to first order, as a ramp of half a pixel each side of the curve. */
	u = (cx - ex) / rx;
	v = (cy - ey) / ry;
	g = u * u + v * v - 1.0f;
	q = u * u / (rx * rx) + v * v / (ry * ry);
	if (q > 0.0f) {
		d = g / (2.0f * sqrtf(q));
	} else {
		smaller = rx < ry ? rx : ry;
		d = -0.5f * smaller;
	}
	share = 0.5f - d;
	if (!(share > 0.0f))
		return 0.0f;
	return share > 1.0f ? 1.0f : share;
}

/*
 * Gives the whole pixels of a rounded rectangle's ring as a shape of a width
 * and height (on whole pixels) draws it: at least one, and 0 when the item is
 * no ring or the ring leaves no hole.
 */
float
paint_ring_pixels(
	const struct paint_item *item,
	float width,
	float height)
{
	float ring;

	/* A rectangle without a ring covers the whole. */
	if (!item->rounded || item->ring <= 0)
		return 0.0f;

	/* The width in whole pixels (a scale may leave it in between). */
	ring = floorf(layout_to_px(item->ring) + 0.5f);
	if (ring < 1.0f)
		ring = 1.0f;

	/* A ring as wide as half the shape leaves no hole. */
	if (width <= 2.0f * ring || height <= 2.0f * ring)
		return 0.0f;

	/* Succeeded: the ring's width. */
	return ring;
}

/*
 * Measures how much of a pixel the rounded corners of the clips around it
 * leave (1 with none): the least of the clips' corners' coverages of the
 * pixel, each by the closed formula of a rounded corner (the distance of the
 * pixel's centre to the curve to first order, as the fragment shader
 * computes it).  The straight edges are the clip rectangle's, which cuts
 * the pixel by its own overlap.
 */
float
paint_clip_cover(
	const struct paint_clip *clip,
	int x,
	int y)
{
	float cover;
	float one;
	int index;
	int corner;

	cover = 1.0f;
	for (index = 0; index < clip->round_count; index++) {
		for (corner = 0; corner < 4; corner++) {
			one = paint_clip_corner_cover(&clip->round[index], corner, (float)x + 0.5f, (float)y + 0.5f);
			if (one < cover)
				cover = one;
		}
	}
	return cover;
}

/*
 * Tells whether a point of the target (in pixels) is inside a clip: inside
 * its rectangle and inside the curves of the rounded corners it keeps.
 */
static int
paint_clip_holds(
	const struct paint_clip *clip,
	float x,
	float y)
{
	float from;
	float to;
	int index;

	/* Outside the rectangle. */
	if (x < clip->left || x >= clip->right || y < clip->top || y >= clip->bottom)
		return 0;

	/* Outside a rounded corner's curve on the point's row. */
	for (index = 0; index < clip->round_count; index++) {
		paint_clip_round_span(&clip->round[index], y, &from, &to);
		if (x < from || x >= to)
			return 0;
	}

	/* Inside every edge and curve. */
	return 1;
}

/*
 * Finds the frame item (PAINT_FRAME) a point of the target (in pixels, the
 * list drawn at a scroll) is on: the last painted there whose box and
 * clips (with their rounded corners, as the renderers cut it) hold the
 * point; NULL when none does.
 */
const struct paint_item *
paint_frame_at(
	const struct paint_list *list,
	const struct paint_scroll *scroll,
	float x,
	float y)
{
	const struct paint_item *found;
	const struct paint_item *item;
	struct paint_clips clips;
	layout_unit item_scroll;
	float left;
	float top;
	size_t index;

	/* The clips are followed over the whole list, which the target does not bound. */
	paint_clips_init(&clips, INT_MAX, INT_MAX);
	found = NULL;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		item_scroll = paint_item_scroll(scroll, item);
		if (item->kind == PAINT_CLIP) {
			paint_clips_push(&clips, item, item_scroll);
			continue;
		}
		if (item->kind == PAINT_UNCLIP) {
			paint_clips_pop(&clips);
			continue;
		}
		if (item->kind != PAINT_FRAME || (item->frame & PAINT_FRAME_HELD) != 0U)
			continue;

		/* A frame whose box or clips leave the point out does not take it. */
		left = layout_to_px(item->x);
		top = layout_to_px(item->y - item_scroll);
		if (x < left || x >= left + layout_to_px(item->width) || y < top || y >= top + layout_to_px(item->height))
			continue;
		if (!paint_clip_holds(paint_clips_top(&clips), x, y))
			continue;
		found = item;
	}

	/* The frame painted last there, or none. */
	return found;
}

/*
 * Ends the last clip started (a PAINT_UNCLIP item).
 */
void
paint_clips_pop(
	struct paint_clips *clips)
{
	/* A clip past the depth was only counted. */
	if (clips->ignored > 0) {
		clips->ignored--;
		return;
	}

	/* The clip around it is the top again. */
	if (clips->depth > 0)
		clips->depth--;
}

/*
 * Reports the clip the items are drawn inside now.
 */
const struct paint_clip *
paint_clips_top(
	const struct paint_clips *clips)
{
	/* The top of the stack. */
	return &clips->stack[clips->depth];
}

/* The canvas color when nothing gives one: white, or the dark scheme's when the root is used in it. */
static uint32_t
list_canvas_default(
	const struct layout_tree *tree)
{
	if (tree->root != NULL && tree->root->style != NULL)
		return list_canvas_scheme(tree->root->style);
	return LIST_CANVAS_DEFAULT;
}

/* The canvas color of the scheme a style is used in. */
static uint32_t
list_canvas_scheme(
	const struct css_style *style)
{
	if (style->scheme_dark)
		return LIST_CANVAS_DEFAULT_DARK;
	return LIST_CANVAS_DEFAULT;
}

/*
 * Finds the canvas color: the root's background, or when the root has
 * none, the body's.  Reports the box whose background it took, so the walk
 * does not paint that background again, or NULL.
 */
static const struct layout_box *
list_canvas(
	const struct layout_tree *tree,
	uint32_t *color)
{
	const struct layout_box *body;
	const struct dom_element *element;
	int is_body;

	/* White (the dark scheme's color in the dark scheme) unless a background is found. */
	*color = list_canvas_default(tree);
	if (tree->root == NULL)
		return NULL;

	/* The root's own background (a color or an image) wins. */
	if ((tree->root->style->background_color >> 24) != 0 || layout_box_has_background(tree->root)) {
		*color = tree->root->style->background_color;
		if ((*color >> 24) == 0)
			*color = list_canvas_default(tree);
		return tree->root;
	}

	/* Containment on the root or body stops background propagation from the body. */
	if (layout_propagation_stopped(tree->root))
		return NULL;

	/* Otherwise the body's, when the root's first block is the body. */
	body = tree->root->first_child;
	while (body != NULL && body->node == NULL)
		body = body->next;
	if (body == NULL || body->node->type != DOM_ELEMENT)
		return NULL;

	/* Only the body element gives the canvas its background. */
	element = (const struct dom_element *)body->node;
	is_body = vm_string_equal_ascii(element->local_name, "body");
	if (!is_body)
		return NULL;

	/* A body without a background leaves the canvas white. */
	if ((body->style->background_color >> 24) == 0 && !layout_box_has_background(body))
		return NULL;

	/* The body's background is the canvas's. */
	*color = body->style->background_color;
	if ((*color >> 24) == 0)
		*color = list_canvas_default(tree);
	return body;
}

/*
 * Adds a box's painting and its descendants' to the list, its outline over
 * them and its opacity applied to them all; positioned boxes other than
 * the layer being painted wait for their turn.
 */
static void
list_box(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth)
{
	/* The complete box in its normal turn. */
	list_box_part(walk, box, layer, depth, LIST_BOX_FULL);
}

/*
 * Paints one turn of a layer: the whole box, its background and borders under its negative layers, or its content over
 * them.  An inline box paints nothing under them: its lines paint all of it over them.
 */
static void
list_layer_turn(
	struct list_walk *walk,
	const struct layout_stack_entry *turn)
{
	if (turn->box->kind == LAYOUT_REPLACED)
		list_replaced_turn(walk, turn->box);
	else if (turn->box->kind == LAYOUT_INLINE) {
		if (turn->part != LAYOUT_STACK_BACKGROUND)
			list_inline_turn(walk, turn->box);
	}
	else if (turn->part == LAYOUT_STACK_BACKGROUND)
		list_box_part(walk, turn->box, turn->box, 0, LIST_BOX_DECORATION);
	else if (turn->part == LAYOUT_STACK_CONTENT)
		list_box_part(walk, turn->box, turn->box, 0, LIST_BOX_INLINE);
	else
		list_box(walk, turn->box, turn->box, 0);
}

/*
 * Paints a positioned inline replaced box in its own turn, where its line put
 * it (its line skipped it).  The layer's ancestors' opacity, the inline boxes'
 * around it among them, is applied by the loop over the layers.
 */
static void
list_replaced_turn(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *block;
	const struct layout_line *line;
	size_t index;
	size_t item;
	int clips;

	/* The block whose lines hold it. */
	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL || list_vt_inline_left_out(walk, box, block))
		return;

	/* Its fragment, painted as its line paints it, inside the clip-paths of the inline boxes around it. */
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		for (item = 0; item < line->fragment_count; item++) {
			if (line->fragments[item].box != box)
				continue;
			clips = list_inline_clips(walk, block, box->parent);
			walk->replaced_turn = box;
			list_line_fragment(walk, block, box, 0, line, &line->fragments[item],
			    block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT], block->y + block->border[CSS_TOP] + block->padding[CSS_TOP]);
			walk->replaced_turn = NULL;
			list_unclips(walk, clips);
			return;
		}
	}
}

/*
 * Paints a positioned inline box in its own turn: what the lines of the block
 * that holds it paint for it and for what is inside it (its backgrounds and
 * borders, text, inline blocks and outlines), where the lines put them.  The
 * opacity of the box's ancestors is applied by the loop over the layers.
 */
static void
list_inline_turn(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *block;
	const struct layout_box *saved;
	const struct layout_box *saved_block;
	size_t from;
	size_t to;

	/* The block whose lines hold it. */
	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL || layout_box_unseen(box))
		return;

	/* The floats inside it, then its lines, painting only what the box's turn holds. */
	saved = walk->inline_turn;
	saved_block = walk->inline_block;
	walk->inline_turn = box;
	walk->inline_block = block;
	list_inline_floats(walk, block, box, box, 1);
	if (layout_inline_line_run(block, box, &walk->run, &from, &to))
		list_lines(walk, block, box, 1, from, to);
	walk->inline_turn = saved;
	walk->inline_block = saved_block;
}

/* Adds all or one painting-order part of a block and applies its common clipping, outline and opacity. */
static void
list_box_part(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	int part)
{
	size_t first;
	size_t group_at;
	int held;
	int positioned;
	int clipped;
	int grouped;

	/* A box position-visibility hides paints nothing, nor does what is in it. */
	if (layout_box_unseen(box))
		return;

	/* Stops at the depth the layout stops at, or after an error. */
	if (depth > LAYOUT_DEPTH_MAX || walk->error != 0)
		return;

	/* Only blocks paint a box of their own; inline content is painted through their lines. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return;

	/* While a view transition is shown the boxes it names are painted by its images only, and its own boxes are not part of the page. */
	if (walk->vt_hide && list_vt_left_out(walk, box))
		return;

	/* A positioned box (not the root) is painted in its own turn. */
	positioned = layout_is_layered(box);
	if (positioned && box != layer && box->parent != NULL)
		return;

	/* A box of no opacity paints nothing, nor does its content. */
	if (box->style->opacity <= LIST_OPACITY_NONE)
		return;

	/* The box's filter works on its painting apart from the page: the group starts here and ends after it. */
	grouped = list_box_grouped(walk, box, layer, part);
	if (grouped && (part == LIST_BOX_FULL || part == LIST_BOX_DECORATION || part == LIST_FLOW_BLOCKS))
		list_group_backdrop(walk, box, 0);
	group_at = walk->list->items.count;
	if (grouped)
		list_group_begin(walk, box);

	/* The box and its content inside its clip-path, then its outline over them. */
	first = walk->list->items.count;
	clipped = list_clip_path(walk, box);
	list_box_own(walk, box, layer, depth, part);
	if ((part == LIST_BOX_FULL || part == LIST_BOX_INLINE || part == LIST_FLOW_INLINE) && box->style->visibility != LIST_VISIBILITY_HIDDEN &&
	    !(layout_inline_split(box) && (box->split_lead != NULL || box->split_tail != NULL)))
		list_outline(walk, box);
	if (clipped)
		list_unclip(walk);

	/* A transformed box scales what was painted for it. */
	list_scale(walk, first, box);

	/* A translucent box fades what was painted for it: its group at its end (the loop's group of a layer when that ends), or each item. */
	held = list_group_holds(walk, box);
	if (grouped)
		list_group_end(walk, group_at, box, box, 0, box->style->opacity);
	else if (box->style->opacity < 1.0f && !held)
		list_fade(walk, first, box->style->opacity);
}

/* Tells whether a box's painting is its own filter group (a layer's is the loop's when the loop makes the groups). */
static int
list_box_grouped(
	const struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int part)
{
	if ((part == LIST_BOX_DECORATION && box != layer) || !list_effect_grouped(walk, box))
		return 0;
	if (walk->loop_groups && box == layer)
		return 0;
	return 1;
}

/* Starts the group of a box (its filter, or its transform that turns what is in it): its border box. */
static void
list_group_begin(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct layout_paint_map map;
	struct paint_item *item;
	const struct css_filter *filters;
	size_t at;
	int count;

	/* The filter the group applies. */
	filters = NULL;
	count = 0;
	if (list_filter_grouped(box)) {
		filters = box->style->filters;
		count = box->style->filter_count;
	}
	at = walk->list->items.count;
	list_filter_items(walk, box, filters, count, PAINT_GROUP);
	if (walk->error != 0 || walk->list->items.count == at)
		return;
	if (list_mask_grouped(walk, box)) {
		/* The mask is scaled as what it covers is, which is painted after it and scaled at its end. */
		list_group_mask(walk, box, at);
		list_scale(walk, at + 1U, box);
	}
	if (walk->error != 0)
		return;
	item = wb_vector_at(&walk->list->items, at);
	if (walk->blends != 0 && list_box_blends(box))
		item->blend = (uint8_t)box->style->mix_blend_mode;
	item->isolate = list_box_isolates(walk, box);
	if (!list_box_turns(walk, box))
		return;

	/* The map of the box's transform. */
	layout_paint_map(box, &map);
	item = wb_vector_at(&walk->list->items, at);
	item->transformed = 1;
	list_group_map(item, &map);
	item->turned_by = box;
	item->magnify = list_magnify(box);
}

/* Ends the groups of the layers that are not ancestors of a layer (NULL: all of them). */
static void
list_groups_close(
	struct list_walk *walk,
	const struct layout_box *layer)
{
	const struct layout_box *up;
	const struct layout_box *box;
	const struct layout_box *placed;
	struct layout_box lined;
	int clips;

	while (walk->group_depth > 0) {
		for (up = layer; up != NULL; up = layout_map_above(up)) {
			if (up == walk->groups[walk->group_depth - 1])
				break;
		}
		if (up != NULL)
			return;
		walk->group_depth--;
		if (walk->error != 0)
			continue;

		/* The items of its layers are scaled by its ancestors' scales already. */
		box = walk->groups[walk->group_depth];
		placed = NULL;
		if (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK) {
			placed = box;
		} else if (box->kind == LAYOUT_REPLACED && walk->group_placed[walk->group_depth]) {
			lined = *box;
			lined.x = walk->group_x[walk->group_depth];
			lined.y = walk->group_y[walk->group_depth];
			placed = &lined;
		}
		list_group_end(walk, walk->group_items[walk->group_depth], box, placed, 1, box->style->opacity);

		/* The clips around a group that turns what is in it end after it. */
		for (clips = walk->group_clips[walk->group_depth]; clips > 0; clips--)
			list_unclip(walk);
	}
}

/* Tells whether a box's filter makes a group of its painting (not the root's). */
static int
list_filter_grouped(const struct layout_box *box)
{
	return box->style->filter_count != 0 && box->parent != NULL;
}

/* Tells whether a box's opacity makes a group of its painting (not the root's; in a capture of a view transition, whose loop makes no groups, the box's own painting makes it). */
static int
list_opacity_grouped(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	return (walk->loop_groups || walk->vt_capturing) && box->style->opacity < 1.0f && box->parent != NULL;
}

/* Tells whether the loop over the layers has a box's group open: the group applies the box's opacity when it ends. */
static int
list_group_holds(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	int open;

	/* Each open group. */
	for (open = 0; open < walk->group_depth; open++) {
		if (walk->groups[open] == box)
			return 1;
	}

	/* None is the box's. */
	return 0;
}

/* Tells whether a box's backdrop is drawn before its filter group starts (a group is drawn apart and sees nothing under it); one that turns keeps it inside. */
static int
list_backdrop_before(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	int grouped;
	int turns;

	/* Only a box with a backdrop filter whose own filter makes a group. */
	if (box->style->backdrop_filter_count == 0)
		return 0;
	grouped = list_filter_grouped(box) || (box->kind != LAYOUT_INLINE && list_opacity_grouped(walk, box));
	if (!grouped)
		return 0;

	/* A group that turns what is in it keeps the backdrop inside. */
	turns = list_box_turns(walk, box);
	if (turns)
		return 0;

	/* So does a mask's group that only masks and fades: it is drawn onto the page, and its backdrop is masked there. */
	if (!list_filter_grouped(box) && !(walk->blends != 0 && list_box_blends(box)) && !list_box_isolates(walk, box) && list_mask_grouped(walk, box))
		return 0;
	return 1;
}

/*
 * Adds the backdrop of a box whose filter makes a group, before the group:
 * the backdrop filter, then the box's own filter over the same shape, as
 * the group filters what is painted inside it.  around tells that the
 * clips, the scales and the opacity of the box's ancestors are not in force
 * here (a layer's group opened by the loop) and are applied to it.
 */
static void
list_group_backdrop(
	struct list_walk *walk,
	const struct layout_box *box,
	int around)
{
	size_t first;
	size_t at;
	int clips;
	int clipped;
	int before;
	float fade;

	/*
	 * Only a box whose backdrop goes before its group, and that paints its own.  An inline box has no border box of
	 * its own here (its spans are where its lines put them, and its group is fitted to them): it draws none.
	 */
	before = list_backdrop_before(walk, box);
	if (!before || box->kind == LAYOUT_INLINE || box->style->visibility == LIST_VISIBILITY_HIDDEN || walk->error != 0)
		return;

	/* A layer's backdrop is cut by the clips around it, as its painting is; one faded away paints none. */
	fade = 1.0f;
	clips = 0;
	if (around) {
		fade = list_layer_opacity(walk, box, NULL);
		if (fade <= LIST_OPACITY_NONE)
			return;
		clips = list_layer_clips(walk, box, NULL, NULL);
		list_pin_box(walk, box);
	}

	/* The backdrop filter inside the box's clip-path, then its own filter where a backdrop was drawn. */
	first = walk->list->items.count;
	clipped = list_clip_path(walk, box);
	at = walk->list->items.count;
	list_backdrop(walk, box);
	if (walk->list->items.count > at && list_filter_grouped(box))
		list_filter_items(walk, box, box->style->filters, box->style->filter_count, PAINT_BACKDROP);
	if (clipped)
		list_unclip(walk);

	/* Scaled and faded as the box's painting is. */
	list_scale(walk, first, box);
	if (around)
		list_layer_scale(walk, first, box, NULL);
	fade *= box->style->opacity;
	if (fade < 1.0f)
		list_fade(walk, first, fade);
	while (clips > 0) {
		list_unclip(walk);
		clips--;
	}
}

/* Tells whether a box's transform maps what is painted for it and inside it by more than a plain scale (a group maps it). */
static int
list_box_turns(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	struct layout_paint_map map;

	/* The captured box keeps its own transform off. */
	if (box == walk->vt_plain)
		return 0;
	return layout_paint_map(box, &map) && !layout_paint_map_plain(box, &map);
}

/* Finds the box of the innermost open group of the loop (NULL: none). */
static const struct layout_box *
list_group_open(const struct list_walk *walk)
{
	if (walk->group_depth == 0)
		return NULL;
	return walk->groups[walk->group_depth - 1];
}

/* Tells whether a box's painting is a group: a filter's or a transform's that turns it, a blend with what is under it, an isolated stacking context, or a mask. */
static int
list_effect_grouped(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	return list_filter_grouped(box) || list_opacity_grouped(walk, box) || list_box_turns(walk, box) || (walk->blends != 0 && list_box_blends(box)) || list_box_isolates(walk, box) || list_mask_grouped(walk, box);
}

/* Tells whether a box's mask makes its painting a group (one that paints only its background color is masked by list_mask instead). */
static int
list_mask_grouped(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	int masked;

	/* A covered foreignObject's box is masked by its cover. */
	if (box->svg_fo != NULL && box->svg_fo->cover)
		return 1;
	masked = css_style_masked(box->style);
	if (!masked)
		return list_clip_shaped(walk, box);
	return box->parent != NULL && !list_mask_solid(box);
}

/*
 * Tells whether a box's clip-path is more than the rectangle list_clip_path clips to, which its group's mask then
 * draws: a polygon(), a path(), a shape(), or a url() whose clipPath is more than one rect, circle or ellipse.  Not
 * the root's nor an inline box's, and not a box with a CSS mask of its own (one mask is all a group has).
 */
static int
list_clip_shaped(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	const struct css_style *style;
	const struct layout_tree *tree;
	struct layout_clip_shape shape;
	int masked;

	style = box->style;
	if ((style->clip_url == NULL && style->clip_shape == NULL) || box->parent == NULL || box->kind == LAYOUT_INLINE)
		return 0;
	masked = css_style_masked(style);
	if (masked)
		return 0;

	/* A url(): as its clipPath says, when the tree can draw it. */
	if (style->clip_url != NULL) {
		tree = walk->source != NULL ? walk->source : walk->tree;
		if (tree == NULL || tree->clip_cover == NULL || !layout_clip_path_shape(tree, box, &shape))
			return 0;
		return shape.around;
	}
	return style->clip_shape->kind == CSS_SHAPE_POLYGON || style->clip_shape->kind == CSS_SHAPE_PATH;
}

/*
 * Marks a box's group (the item at) as masked and pushes its mask's layers right after it, as items that cover
 * the group rather than paint: placed in the border box, or for an inline box in the union of its spans.  A mask
 * image that is not there leaves the group with no mask items, which shows nothing.  An inline box whose spans cannot
 * be found is painted as if it had no mask.
 */
static void
list_group_mask(
	struct list_walk *walk,
	const struct layout_box *box,
	size_t at)
{
	struct css_background_layer layer;
	struct list_area area;
	struct paint_item *item;
	const struct layout_box *fill_owner;
	size_t first;
	size_t index;
	int found;
	int shaped;

	/* A clip-path more than a rectangle masks the group by its shape, over its own area. */
	shaped = box->svg_fo == NULL || !box->svg_fo->cover ? list_clip_shaped(walk, box) : 0;
	if (shaped) {
		list_mask_clip(walk, box, at);
		return;
	}

	/* The mask's area: the border box, or an inline box's spans as one piece. */
	found = list_mask_border(box, &area);
	if (!found)
		return;
	item = wb_vector_at(&walk->list->items, at);
	item->masked = 1;

	/* A covered foreignObject's box is masked by what its svg shows of it. */
	if (box->svg_fo != NULL && box->svg_fo->cover) {
		list_mask_cover(walk, box, at, &area);
		return;
	}

	/* Several layers, or an operator, a clip, an origin or a mode of their own, are joined as they are painted. */
	if (box->style->mask_more != NULL) {
		list_mask_layers(walk, box, &area);
		return;
	}

	/* A <mask> element's drawing covers the box, its shadows and outline, whatever the other mask properties say. */
	if ((box->mask_elements & 1U) != 0U) {
		list_mask_element(walk, box, box->mask);
		return;
	}
	if (box->style->mask_gradient == NULL && box->mask == NULL)
		return;

	/* The layer's tiles in white, their alpha kept (a box's background-clip: text does not take them). */
	list_mask_layer(box, &layer);
	first = walk->list->items.count;
	fill_owner = walk->fill_owner;
	walk->fill_owner = NULL;
	list_background_layer(walk, box, &layer, box->style->mask_gradient != NULL ? NULL : box->mask, &area, &area, NULL, 0xffffffffU);
	walk->fill_owner = fill_owner;
	for (index = first; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);
		item->masking = 1;
	}
}

/*
 * Pushes the mask of a box's shaped clip-path (its group at at): the coverage of the shape over the rectangle around
 * it.  A shape that cannot be drawn leaves the group unmasked, clipped to the rectangle alone.
 */
static void
list_mask_clip(
	struct list_walk *walk,
	const struct layout_box *box,
	size_t at)
{
	const struct layout_tree *tree;
	struct layout_clip_shape shape;
	struct vec_lines lines;
	float low_x;
	float low_y;
	float high_x;
	float high_y;
	size_t index;
	int evenodd;
	int found;
	int error;

	/* An outline's rectangle is around it; a url() whose clipPath has none has the clipPath's. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	vec_lines_init(&lines);
	evenodd = 0;
	error = layout_clip_path_outline(tree, box, &lines, &evenodd, &found);
	if (error != 0) {
		vec_lines_release(&lines);
		walk->error = error;
		return;
	}
	if (!found && box->style->clip_url != NULL) {
		if (!layout_clip_path_shape(tree, box, &shape)) {
			vec_lines_release(&lines);
			return;
		}
	} else {
		if (!found) {
			vec_lines_release(&lines);
			return;
		}
		low_x = 0.0f;
		low_y = 0.0f;
		high_x = 0.0f;
		high_y = 0.0f;
		for (index = 0; index < lines.vertex_count; index++) {
			if (index == 0) {
				low_x = lines.vertices[index].x;
				low_y = lines.vertices[index].y;
				high_x = low_x;
				high_y = low_y;
			}
			low_x = fminf(low_x, lines.vertices[index].x);
			low_y = fminf(low_y, lines.vertices[index].y);
			high_x = fmaxf(high_x, lines.vertices[index].x);
			high_y = fmaxf(high_y, lines.vertices[index].y);
		}
		memset(&shape, 0, sizeof(shape));
		shape.x = low_x;
		shape.y = low_y;
		shape.width = high_x - low_x;
		shape.height = high_y - low_y;
	}

	/* The coverage over the rectangle. */
	list_mask_clip_draw(walk, box, &shape, &lines, evenodd, at);
	vec_lines_release(&lines);
}

/*
 * Draws the coverage of a clip shape over its rectangle (whole pixels of the layout around it, at the size the box is
 * shown at), from the outline's polylines or from the clipPath a url() names, and pushes it as the group's mask.
 */
static void
list_mask_clip_draw(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_clip_shape *shape,
	const struct vec_lines *lines,
	int evenodd,
	size_t at)
{
	const struct layout_tree *tree;
	const struct layout_box *owner;
	struct paint_item *group;
	struct img_bitmap *bitmap;
	struct vec_coverage coverage;
	struct vec_lines scaled;
	struct vec_irect clip;
	struct list_area area;
	float covered[4];
	float magnify;
	float fit;
	float scale_x;
	float scale_y;
	float right;
	float bottom;
	size_t index;
	size_t count;
	uint64_t hash;
	int width;
	int height;
	int x;
	int y;
	int error;

	/* The rectangle in whole pixels; one of no area shows nothing, and the group is masked by no items. */
	covered[0] = floorf(shape->x);
	covered[1] = floorf(shape->y);
	right = ceilf(shape->x + shape->width);
	bottom = ceilf(shape->y + shape->height);
	covered[2] = right - covered[0];
	covered[3] = bottom - covered[1];
	group = wb_vector_at(&walk->list->items, at);
	if (!(shape->width > 0.0f) || !(shape->height > 0.0f)) {
		group->masked = 1;
		return;
	}
	if (!(covered[2] < (float)LIST_CLIP_SIDE) || !(covered[3] < (float)LIST_CLIP_SIDE))
		return;

	/* The bitmap's size at the scale the box is shown at, fewer pixels (stretched) for a large one. */
	magnify = list_magnify(box);
	fit = (covered[2] * magnify) * (covered[3] * magnify);
	if (fit > LIST_CLIP_PIXELS)
		magnify *= sqrtf(LIST_CLIP_PIXELS / fit);
	width = list_fit_side(covered[2] * magnify + 0.5f);
	height = list_fit_side(covered[3] * magnify + 0.5f);
	count = (size_t)width * (size_t)height;
	bitmap = wb_arena_alloc(&walk->list->arena, sizeof(*bitmap));
	if (bitmap == NULL) {
		walk->error = ENOMEM;
		return;
	}
	memset(bitmap, 0, sizeof(*bitmap));
	bitmap->pixels = wb_arena_alloc(&walk->list->arena, count * sizeof(*bitmap->pixels));
	if (bitmap->pixels == NULL) {
		walk->error = ENOMEM;
		return;
	}
	bitmap->width = width;
	bitmap->height = height;

	/* A url() with no outline has its coverage drawn from its clipPath by the tree. */
	if (lines->contour_count == 0) {
		tree = walk->source != NULL ? walk->source : walk->tree;
		owner = box;
		while (owner != NULL && owner->node == NULL)
			owner = owner->parent;
		if (owner == NULL || owner->node->type != DOM_ELEMENT)
			return;
		error = tree->clip_cover(tree->image_context, (const struct dom_element *)owner->node, box->style->clip_url,
		    layout_to_px(box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]),
		    layout_to_px(box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]),
		    box->style->zoom_eff, covered, width, height, bitmap->pixels);
		if (error == ENOMEM)
			walk->error = error;
		if (error != 0)
			return;
	} else {
		/* The outline rasterized at the bitmap's pixels. */
		scale_x = (float)width / covered[2];
		scale_y = (float)height / covered[3];
		vec_lines_init(&scaled);
		vec_coverage_init(&coverage);
		error = 0;
		for (index = 0; index < lines->contour_count && error == 0; index++) {
			for (count = 0; count < lines->contours[index].count && error == 0; count++) {
				const struct vec_vertex *vertex;

				vertex = &lines->vertices[lines->contours[index].first + count];
				if (count == 0)
					error = vec_lines_begin(&scaled, (vertex->x - covered[0]) * scale_x, (vertex->y - covered[1]) * scale_y, vertex->flags);
				else
					error = vec_lines_add(&scaled, (vertex->x - covered[0]) * scale_x, (vertex->y - covered[1]) * scale_y, vertex->flags);
			}
			if (error == 0)
				vec_lines_close(&scaled);
		}
		clip.left = 0;
		clip.top = 0;
		clip.right = width;
		clip.bottom = height;
		if (error == 0)
			error = vec_rasterize(&scaled, evenodd ? VEC_FILL_EVENODD : VEC_FILL_NONZERO, 0.0f, 0.0f, &clip, &coverage);
		if (error == 0) {
			for (y = 0; y < height; y++) {
				for (x = 0; x < width; x++)
					bitmap->pixels[(size_t)y * (size_t)width + (size_t)x] = ((uint32_t)vec_coverage_at(&coverage, x, y) << 24) | 0x00ffffffU;
			}
		}
		vec_lines_release(&scaled);
		vec_coverage_release(&coverage);
		if (error == ENOMEM)
			walk->error = error;
		if (error != 0)
			return;
	}

	/* Its serial, which a GPU knows its pixels by: of the size and the pixels. */
	hash = 0xcbf29ce484222325ULL;
	hash ^= (uint64_t)(uint32_t)width << 32 | (uint64_t)(uint32_t)height;
	hash *= 0x100000001b3ULL;
	count = (size_t)width * (size_t)height;
	for (index = 0; index < count; index++) {
		hash ^= bitmap->pixels[index];
		hash *= 0x100000001b3ULL;
	}
	bitmap->serial = hash | 1ULL << 63;

	/* The coverage over the rectangle, at the box's place. */
	area.x = box->x + layout_from_px(covered[0]);
	area.y = box->y + layout_from_px(covered[1]);
	area.width = layout_from_px(covered[2]);
	area.height = layout_from_px(covered[3]);
	group = wb_vector_at(&walk->list->items, at);
	group->masked = 1;
	list_mask_picture(walk, &area, bitmap);
}

/*
 * Pushes the mask of a covered foreignObject's box (its group at at): what its svg's picture shows of it, drawn at the
 * size the box is shown at.  A cover that cannot be drawn leaves the group unmasked.
 */
static void
list_mask_cover(
	struct list_walk *walk,
	const struct layout_box *box,
	size_t at,
	const struct list_area *area)
{
	struct paint_item *group;
	const struct img_bitmap *cover;
	struct list_area grown;
	float reach[4];
	float magnify;

	/* The box and what its filters reach out of it, which the cover spans. */
	layout_svg_cover_reach(box, reach);
	grown = *area;
	grown.x -= layout_from_px(reach[CSS_LEFT]);
	grown.y -= layout_from_px(reach[CSS_TOP]);
	grown.width += layout_from_px(reach[CSS_LEFT]) + layout_from_px(reach[CSS_RIGHT]);
	grown.height += layout_from_px(reach[CSS_TOP]) + layout_from_px(reach[CSS_BOTTOM]);

	/* The cover, asked for of the svg's picture at that size as the box's transform scales it. */
	cover = NULL;
	if (walk->source != NULL && walk->source->image_variant != NULL && box->parent->image != NULL) {
		magnify = list_magnify(box);
		cover = walk->source->image_variant(walk->source->image_context, box, box->parent->image,
		    (int)(layout_to_px(grown.width) * magnify + 0.5f), (int)(layout_to_px(grown.height) * magnify + 0.5f), magnify);
	}

	/* Without one the box is painted unmasked. */
	if (cover == NULL) {
		group = wb_vector_at(&walk->list->items, at);
		group->masked = 0;
		return;
	}

	/* The cover over the border box and its filters' reach. */
	list_mask_picture(walk, &grown, cover);
}

/*
 * Pushes the mask of a box's layer that is a <mask> element (the group pushed last), base its record's picture: a drawing
 * of the element over the area it covers, at the size the box is shown at.  A box of no size, or a drawing that cannot be
 * made, shows nothing.
 */
static void
list_mask_element(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct img_bitmap *base)
{
	struct paint_mask_area covered;
	struct list_area area;
	const struct img_bitmap *picture;
	float magnify;
	int width;
	int height;
	int found;

	/* The element drawn is elsewhere: a change to it alone is painted only by painting the whole list again. */
	walk->url_clips = 1;

	/* The area: the border box, its shadows and outline; an empty one covers nothing. */
	found = paint_mask_area(box, &covered);
	if (!found)
		return;
	if (covered.width <= 0 || covered.height <= 0)
		return;
	area.x = covered.x;
	area.y = covered.y;
	area.width = covered.width;
	area.height = covered.height;

	/* The drawing at the size the area is shown at, at least a pixel. */
	picture = NULL;
	if (walk->source != NULL && walk->source->image_variant != NULL) {
		magnify = list_magnify(box);
		width = (int)(layout_to_px(area.width) * magnify + 0.5f);
		height = (int)(layout_to_px(area.height) * magnify + 0.5f);
		if (width < 1)
			width = 1;
		if (height < 1)
			height = 1;
		picture = walk->source->image_variant(walk->source->image_context, box, base, width, height, magnify);
	}

	/* Without one the group has no mask items, which shows nothing. */
	if (picture == NULL)
		return;

	/* The drawing over the area. */
	list_mask_picture(walk, &area, picture);
}

/*
 * Pushes the mask of a box whose mask has several layers, or an operator, a clip, an origin or a mode of its own (the group
 * pushed last): each layer that has a picture or a gradient, from the bottom one (the last of the list), after a mark of
 * how it is read and joined onto those under it.  A layer of none, of a picture that cannot be had, or that draws nothing
 * (a size of zero) is left out of the joining.  While a picture a layer names is on its way, nothing is pushed, so the box
 * shows nothing; while one waits for its pixels, only the layers that wait are, which draw nothing and tell the page where
 * the picture is needed.  area is the border box, or an inline box's spans as one piece.
 */
static void
list_mask_layers(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_area *area)
{
	struct paint_mask_area whole;
	struct css_mask_layer layer;
	struct list_area reached;
	struct list_area placed;
	const struct list_area *painting;
	const struct layout_box *clip_box;
	const struct layout_box *fill_owner;
	const struct img_bitmap *picture;
	struct paint_item *item;
	size_t first;
	size_t marked;
	size_t at;
	uint32_t tint;
	int layers;
	int index;
	int composite;
	int element;
	int luminance;
	int pending;
	int waiting;
	int found;

	/* A box shows nothing while a picture its mask names is on its way: the layout is made again when it comes or fails. */
	pending = list_mask_pending(walk, box);
	if (pending)
		return;

	/* Whether a picture that has its size waits for its pixels: the page is painted again when they come (images_pixels_moved). */
	layers = css_mask_layer_count(box->style);
	waiting = 0;
	for (index = 0; index < layers; index++) {
		picture = list_mask_source(box, index);
		if (picture != NULL && picture->waiting && (box->mask_elements & (1U << index)) == 0U)
			waiting = 1;
	}

	/* What a <mask> element's drawing and no-clip cover: the border box, its shadows and outline. */
	found = paint_mask_area(box, &whole);
	if (!found)
		return;
	reached.x = whole.x;
	reached.y = whole.y;
	reached.width = whole.width;
	reached.height = whole.height;

	/* The layers' tiles are not taken by a box's background-clip: text. */
	first = walk->list->items.count;
	fill_owner = walk->fill_owner;
	walk->fill_owner = NULL;

	/* Each layer, from the bottom one, which those above are joined onto. */
	for (index = layers - 1; index >= 0; index--) {
		css_mask_layer(box->style, index, &layer);
		picture = list_mask_source(box, index);

		/* A layer with nothing to show takes no part. */
		if (layer.base.gradient == NULL && picture == NULL)
			continue;

		/* While one waits, only those that wait. */
		if (waiting && (picture == NULL || !picture->waiting || (box->mask_elements & (1U << index)) != 0U))
			continue;

		/* The bottom layer of the list has nothing under it for its operator to act on: it is added. */
		composite = layer.composite;
		if (index == layers - 1)
			composite = CSS_MASK_ADD;

		/* A <mask> element's mode is read into its drawing; another layer of luminance keeps its colors. */
		element = 0;
		if ((box->mask_elements & (1U << index)) != 0U)
			element = 1;
		luminance = 0;
		if (!element && layer.mode == CSS_MASK_LUMINANCE)
			luminance = 1;

		/* The mark, then the layer's items. */
		marked = walk->list->items.count;
		list_mask_mark(walk, &whole, composite, luminance);
		if (element) {
			list_mask_element(walk, box, picture);
			continue;
		}

		/* Placed in its mask-origin box, painted in its mask-clip box (no-clip: the whole area, its corners not rounded). */
		list_mask_origin(box, layer.origin, area, &placed);
		painting = area;
		clip_box = box;
		if (layer.clip == CSS_MASK_NO_CLIP) {
			painting = &reached;
			clip_box = NULL;
			layer.base.clip = LIST_CLIP_OPEN;
		}

		/* A layer of alpha is painted white, its alpha covering; one of luminance in its own colors. */
		tint = 0xffffffffU;
		if (luminance)
			tint = 0U;
		list_background_layer(walk, box, &layer.base, layer.base.gradient != NULL ? NULL : picture, &placed, painting, clip_box, tint);

		/* A layer that drew nothing (a tile or a painting area of no size) takes no part: its mark goes with it. */
		if (walk->list->items.count == marked + 1)
			wb_vector_pop(&walk->list->items);
	}

	/* All that was pushed is the group's mask. */
	walk->fill_owner = fill_owner;
	for (at = first; at < walk->list->items.count; at++) {
		item = wb_vector_at(&walk->list->items, at);
		if (item->masking == 0)
			item->masking = 1;
	}
}

/* Tells whether a picture a layer of a box's mask names by URL is still on its way (a <mask> element is no picture). */
static int
list_mask_pending(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	struct css_mask_layer layer;
	const struct img_bitmap *picture;
	int layers;
	int index;
	int pending;

	/* Without a page that fetches the pictures none is waited for. */
	if (walk->source == NULL || walk->source->image_pending == NULL || walk->source->document == NULL)
		return 0;

	/* Each layer that names a URL and has no picture of it. */
	layers = css_mask_layer_count(box->style);
	for (index = 0; index < layers; index++) {
		css_mask_layer(box->style, index, &layer);
		picture = list_mask_source(box, index);
		if (layer.base.image == NULL || picture != NULL || (box->mask_elements & (1U << index)) != 0U)
			continue;
		pending = walk->source->image_pending(walk->source->image_context, walk->source->document, layer.base.image);
		if (pending)
			return 1;
	}

	/* Succeeded: every picture that will come has come. */
	return 0;
}

/* Gives the picture the box has for a layer of its mask (a <mask> element's record, or a URL's image; NULL for none). */
static const struct img_bitmap *
list_mask_source(
	const struct layout_box *box,
	int index)
{
	/* The first layer's is kept apart. */
	if (index == 0)
		return box->mask;
	if (box->mask_layers == NULL)
		return NULL;
	return box->mask_layers[index];
}

/* Pushes the mark that begins a layer of a mask: a masking rectangle of no color over the whole area, which draws nothing. */
static void
list_mask_mark(
	struct list_walk *walk,
	const struct paint_mask_area *whole,
	int composite,
	int luminance)
{
	struct paint_item item;
	int error;

	/* The rectangle, carrying how the layer is read and joined. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = whole->x;
	item.y = whole->y;
	item.width = whole->width;
	item.height = whole->height;
	item.masking = 1;
	item.mask_layer = (uint8_t)(1 + composite);
	item.mask_luminance = (uint8_t)luminance;

	/* Pushed as it is (list_rect would drop a rectangle of no color). */
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Takes the box of a mask-origin in a mask's area: the border box, or the padding or the content box inside it. */
static void
list_mask_origin(
	const struct layout_box *box,
	int origin,
	const struct list_area *area,
	struct list_area *placed)
{
	/* The border box is the area. */
	*placed = *area;
	if (origin == CSS_MASK_BORDER)
		return;

	/* Within the border. */
	placed->x += box->border[CSS_LEFT];
	placed->y += box->border[CSS_TOP];
	placed->width -= box->border[CSS_LEFT] + box->border[CSS_RIGHT];
	placed->height -= box->border[CSS_TOP] + box->border[CSS_BOTTOM];
	if (origin != CSS_MASK_CONTENT)
		return;

	/* Within the padding too. */
	placed->x += box->padding[CSS_LEFT];
	placed->y += box->padding[CSS_TOP];
	placed->width -= box->padding[CSS_LEFT] + box->padding[CSS_RIGHT];
	placed->height -= box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
}

/* Takes a box's border box as its mask's area, or an inline box's spans as one piece; 0 for an inline box with none found. */
static int
list_mask_border(
	const struct layout_box *box,
	struct list_area *area)
{
	struct layout_box placed;
	const struct layout_box *block;
	int found;

	/* The box's own border box. */
	area->x = box->x;
	area->y = box->y;
	area->width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	area->height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (box->kind != LAYOUT_INLINE)
		return 1;

	/* An inline box's spans, in the block whose lines hold them. */
	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		continue;
	if (block == NULL)
		return 0;
	found = layout_inline_border_union(block, box, &placed);
	if (!found)
		return 0;
	area->x = placed.x;
	area->y = placed.y;
	area->width = placed.border[CSS_LEFT] + placed.padding[CSS_LEFT] + placed.width + placed.padding[CSS_RIGHT] + placed.border[CSS_RIGHT];
	area->height = placed.border[CSS_TOP] + placed.padding[CSS_TOP] + placed.height + placed.padding[CSS_BOTTOM] + placed.border[CSS_BOTTOM];

	/* Succeeded: the area. */
	return 1;
}

/* Pushes a picture that masks a group: a white picture over the area, whose alpha covers. */
static void
list_mask_picture(
	struct list_walk *walk,
	const struct list_area *area,
	const struct img_bitmap *picture)
{
	struct paint_item item;
	int error;

	/* One white picture over the area, whose alpha covers. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_IMAGE;
	item.color = 0xffffffffU;
	item.x = area->x;
	item.y = area->y;
	item.width = area->width;
	item.height = area->height;
	item.image = picture;
	item.tint = 1;
	item.masking = 1;

	/* A cover with shapes painted over the box has the mask in its upper rows. */
	if (picture->front_row > 0) {
		item.texel_width = picture->width;
		item.texel_height = picture->front_row;
	}
	error = wb_vector_push(&walk->list->items, &item);

	/* Then those shapes, its lower rows, in their colors over the same area. */
	if (error == 0 && picture->front_row > 0) {
		item.tint = 0;
		item.masking = 2;
		item.texel_y = picture->front_row;
		item.texel_height = picture->height - picture->front_row;
		error = wb_vector_push(&walk->list->items, &item);
	}
	if (error != 0)
		walk->error = error;
}

/* Tells whether a box blends with what is under it (an image of a view transition does, over the other of its pair). */
static int
list_box_blends(
	const struct layout_box *box)
{
	return box->parent != NULL && box->style->mix_blend_mode != 0;
}

/* Tells whether a box is a stacking context (not the root). */
static int
list_box_context(
	const struct layout_box *box)
{
	return box->parent != NULL && (layout_z_index_applies(box) || layout_makes_context(box));
}

/* Tells whether a stacking context holds a box that blends with what it paints (searching down through the boxes that are not stacking contexts). */
static int
list_box_holds_blend(
	const struct layout_box *box)
{
	const struct layout_box *node;
	int blends;
	int top;

	/* Walk the boxes the context holds, but not those of the contexts inside it. */
	node = box->first_child;
	while (node != NULL && node != box) {
		/* One that blends does so within this context, unless it is in the top layer: it blends with the page. */
		blends = 0;
		if (node->style != NULL)
			blends = list_box_blends(node);
		if (blends) {
			top = layout_in_top_layer(node);
			if (!top)
				return 1;
		}
		if (node->first_child != NULL && !layout_z_index_applies(node) && !layout_makes_context(node)) {
			node = node->first_child;
			continue;
		}
		while (node != box && node->next == NULL)
			node = node->parent;
		if (node == box)
			break;
		node = node->next;
	}
	return 0;
}

/* Tells whether a stacking context (not the root) holds a box that blends, so that it is drawn apart over nothing and the blends inside see only what it holds. */
static int
list_box_isolates(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	int index;

	if (walk->blends == 0 || !list_box_context(box))
		return 0;
	if (walk->isolators_full)
		return list_box_holds_blend(box);

	/* Look it up in the table. */
	for (index = 0; index < walk->isolator_count; index++) {
		if (walk->isolators[index] == box)
			return 1;
	}
	return 0;
}

/* Finds the boxes of a tree that blend, and for each the stacking context it blends within, once. */
static void
list_isolators_collect(
	struct list_walk *walk,
	const struct layout_box *root)
{
	const struct layout_box *node;
	const struct layout_box *up;
	int index;

	/* Walk every box of the tree. */
	node = root;
	while (node != NULL) {
		if (node != root && node->style != NULL && list_box_blends(node)) {
			walk->blends++;

			/* The nearest stacking context above it (none when it is the root's). */
			up = layout_above(node);
			while (up != NULL && !list_box_context(up))
				up = layout_above(up);
			for (index = 0; up != NULL && index < walk->isolator_count; index++) {
				if (walk->isolators[index] == up)
					up = NULL;
			}
			if (up != NULL && walk->isolator_count < LIST_ISOLATORS_MAX)
				walk->isolators[walk->isolator_count++] = up;
			else if (up != NULL)
				walk->isolators_full = 1;
		}
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}
}

/* Tells whether a block's background and content are painted together (an effect over them all), not split around the floats. */
static int
list_paints_whole(const struct list_walk *walk, const struct layout_box *box)
{
	return box->style->opacity < 1.0f || box->style->filter_count != 0 || box->style->backdrop_filter_count != 0 ||
	    list_box_turns(walk, box) || list_mask_grouped(walk, box);
}

/* Opens the filter groups a layer is painted in: those of the boxes that are not its ancestors end first, then each filtered ancestor (or the layer itself) whose group is not open is opened, the outermost first.  A group in the flow ended with its box's painting, so a filtered box around a layer is opened again for it. */
static void
list_layer_groups(
	struct list_walk *walk,
	const struct layout_stack_entry *turn)
{
	const struct layout_box *chain[16];
	const struct layout_box *layer;
	const struct layout_box *up;
	int count;
	int open;

	layer = turn->box;
	list_groups_close(walk, layer);
	count = 0;
	for (up = layer; up != NULL; up = layout_map_above(up)) {
		if (!list_effect_grouped(walk, up))
			continue;
		for (open = 0; open < walk->group_depth; open++) {
			if (walk->groups[open] == up)
				break;
		}
		if (open < walk->group_depth)
			break;
		if (count < 16)
			chain[count++] = up;
	}
	while (count > 0 && walk->group_depth < 16 && walk->error == 0) {
		count--;

		/* The backdrop of the layer's own group (a group opened again for a layer inside has had it), cut by the clips around the box itself. */
		if (chain[count] == layer)
			list_group_backdrop(walk, chain[count], 1);

		/* A group is cut by the clips around its box after it is filtered or turned: they start before it (those not already around a group open, and that nothing in it escapes). */
		walk->group_clips[walk->group_depth] = list_layer_clips(walk, chain[count], NULL, turn);
		list_pin_box(walk, chain[count]);
		walk->group_items[walk->group_depth] = walk->list->items.count;
		walk->group_placed[walk->group_depth] = 0;
		list_group_begin(walk, chain[count]);
		if (walk->error != 0)
			return;

		/* The group of a box that turns what is in it is mapped as the scales around it map it, and a mask is scaled by them. */
		if (list_box_turns(walk, chain[count]) || list_mask_grouped(walk, chain[count]))
			list_layer_scale(walk, walk->group_items[walk->group_depth], chain[count], NULL);
		walk->groups[walk->group_depth++] = chain[count];
	}
}

/*
 * Counts the clips, the nearest of the count around a box whose group opens at
 * a turn, that something painted in the group escapes: a box out of the flow
 * whose containing block is outside them, among the turns that follow inside
 * the box.  A mask or a clip-path cuts what is in its box inside the clips
 * around that box, as other browsers have it: none escapes them.
 */
static int
list_group_escaped(
	const struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_stack_entry *turn,
	const struct layout_box *const *around,
	int count)
{
	const struct layout_box *own[LAYOUT_CLIP_DEPTH];
	const struct layout_box *up;
	int escaped;
	int kept;
	int at;

	/* No clip to escape, or a box nothing gets out of. */
	if (count == 0 || layout_contains_fixed(box) || list_mask_grouped(walk, box) || box->style->clip_url != NULL || box->style->clip_shape != NULL)
		return 0;

	/* Each turn the group holds: the nearest clip around it that cuts the turn too, as every one outside that does. */
	escaped = 0;
	for (; turn < walk->turns_end && escaped < count; turn++) {
		for (up = turn->box; up != NULL && up != box; up = layout_map_above(up))
			;
		if (up == NULL)
			break;
		if (!turn->box->out_of_flow)
			continue;
		kept = layout_layer_clips(turn->box, own, LAYOUT_CLIP_DEPTH);
		for (; escaped < count; escaped++) {
			for (at = 0; at < kept && own[at] != around[escaped]; at++)
				;
			if (at < kept)
				break;
		}
	}
	return escaped;
}

/* Starts the clip of a box's clip: rect() or clip-path, and reports whether there is one to end. */
static int
list_clip_path(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_tree *tree;
	struct layout_clip_shape shape;
	struct layout_rect rect;
	struct list_area area;
	float right;
	float bottom;
	int shaped;
	int cut;

	/* clip: rect() of a positioned box. */
	cut = layout_clip_rect(box, &rect);
	if (cut) {
		area.x = rect.x;
		area.y = rect.y;
		area.width = rect.width;
		area.height = rect.height;
		list_clip_rect(walk, &area);
		return 1;
	}

	/* The shape url() names, a circle, an ellipse, inset(), the reference box, or the rectangle around a polygon. */
	if (box->style->clip_url != NULL)
		walk->url_clips = 1;
	if (walk->error != 0)
		return 0;

	/* An inline box's stands over its spans on the page. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	if (box->kind == LAYOUT_INLINE) {
		cut = layout_inline_clip_shape(tree, NULL, box, &shape);
		if (cut)
			list_clip_push(walk, &shape, 0, 0);
		return cut;
	}
	if (!layout_clip_path_shape(tree, box, &shape))
		return 0;

	/* A shape the group's mask draws has its edges there: the rectangle only holds the whole pixels of it (as the mask's does), so that no edge is thinned twice. */
	shaped = box->svg_fo == NULL || !box->svg_fo->cover ? list_clip_shaped(walk, box) : 0;
	if (shaped) {
		right = ceilf(shape.x + shape.width);
		bottom = ceilf(shape.y + shape.height);
		shape.x = floorf(shape.x);
		shape.y = floorf(shape.y);
		shape.width = right - shape.x;
		shape.height = bottom - shape.y;
	}
	list_clip_push(walk, &shape, box->x, box->y);

	/* The clip is started. */
	return 1;
}

/* Adds the start of a clip to a shape's rectangle (and round corners) that stands from a point. */
static void
list_clip_push(
	struct list_walk *walk,
	const struct layout_clip_shape *shape,
	layout_unit origin_x,
	layout_unit origin_y)
{
	struct paint_item item;
	int side;

	memset(&item, 0, sizeof(item));
	item.kind = PAINT_CLIP;
	item.open = PAINT_CLIP_EXACT;
	item.x = origin_x + layout_from_px(shape->x);
	item.y = origin_y + layout_from_px(shape->y);
	item.width = layout_from_px(shape->width);
	item.height = layout_from_px(shape->height);
	for (side = 0; side < 4; side++) {
		if (shape->radius[side][0] > 0.0f && shape->radius[side][1] > 0.0f) {
			item.rounded = 1;
			item.radius[side][0] = layout_from_px(shape->radius[side][0]);
			item.radius[side][1] = layout_from_px(shape->radius[side][1]);
		}
	}
	walk->error = wb_vector_push(&walk->list->items, &item);
}

/*
 * Starts the clips of the inline boxes from one up to a block (the box itself and the inline boxes around it) that
 * have a clip-path, and reports how many were started: what a line paints for the box stands inside them.
 */
static int
list_inline_clips(
	struct list_walk *walk,
	const struct layout_box *block,
	const struct layout_box *from)
{
	struct layout_clip_shape shape;
	const struct layout_box *node;
	int count;

	count = 0;
	for (node = from; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (node->style->clip_url == NULL && node->style->clip_shape == NULL)
			continue;
		if (walk->error != 0)
			break;
		if (node->style->clip_url != NULL)
			walk->url_clips = 1;
		if (!layout_inline_clip_shape(walk->source != NULL ? walk->source : walk->tree, block, node, &shape))
			continue;
		list_clip_push(walk, &shape, 0, 0);
		count++;
	}
	return count;
}

/* The clip-paths of a block's inline boxes already worked out, and the clips a run of its lines' pieces stands in. */
struct list_clipset {
	struct {
		const struct layout_box *box;
		struct layout_clip_shape shape;
		int valid;
	} *entries;
	size_t count;
	size_t capacity;
	const struct layout_box *key;
	int open;
};

/* Tells whether an inline box has a clip-path. */
static int
list_inline_clipped(
	const struct layout_box *box)
{
	return box->style->clip_url != NULL || box->style->clip_shape != NULL;
}

/* Tells whether an inline box paints a background, borders, a shadow (or, for the outline pass, an outline) over its spans. */
static int
list_inline_paints(
	const struct layout_box *box,
	int outline)
{
	int side;

	if (outline)
		return box->style->outline_width > 0;
	if ((box->style->background_color >> 24) != 0 || layout_box_has_background(box))
		return 1;
	if (box->style->shadow_count != 0)
		return 1;
	for (side = 0; side < 4; side++) {
		if (box->border[side] != 0)
			return 1;
	}
	return 0;
}

/*
 * Moves the clips of a run of a block's lines' pieces to those of the inline boxes from one up to the block (NULL
 * for a piece that is not clipped): the clips stay open while the innermost clipped box stays the same, and each
 * box's shape is worked out once.
 */
static void
list_inline_clip_to(
	struct list_walk *walk,
	struct list_clipset *set,
	const struct layout_box *block,
	const struct layout_box *from)
{
	const struct layout_box *key;
	const struct layout_box *node;
	size_t index;
	void *grown;

	/* The innermost clipped box. */
	key = NULL;
	for (node = from; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (list_inline_clipped(node)) {
			key = node;
			break;
		}
	}
	if (key == set->key)
		return;

	/* The clips of the run before end. */
	list_unclips(walk, set->open);
	set->open = 0;
	set->key = key;

	/* Those of the clipped boxes from the innermost out. */
	for (node = key; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (!list_inline_clipped(node) || walk->error != 0)
			continue;
		for (index = 0; index < set->count; index++) {
			if (set->entries[index].box == node)
				break;
		}
		if (index == set->count) {
			if (set->count == set->capacity) {
				grown = realloc(set->entries, (set->capacity == 0 ? 8U : set->capacity * 2U) * sizeof(*set->entries));
				if (grown == NULL) {
					walk->error = ENOMEM;
					return;
				}
				set->entries = grown;
				set->capacity = set->capacity == 0 ? 8U : set->capacity * 2U;
			}
			if (node->style->clip_url != NULL)
				walk->url_clips = 1;
			set->entries[index].box = node;
			set->entries[index].valid = layout_inline_clip_shape(walk->source != NULL ? walk->source : walk->tree, block, node, &set->entries[index].shape);
			set->count++;
		}
		if (!set->entries[index].valid)
			continue;
		list_clip_push(walk, &set->entries[index].shape, 0, 0);
		set->open++;
	}
}

/* Ends a number of clips. */
static void
list_unclips(
	struct list_walk *walk,
	int count)
{
	while (count-- > 0)
		list_unclip(walk);
}

/* Adds a box's own painting (its shadows, background, borders and image or content) to the list. */
static void
list_box_own(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	int part)
{
	struct layout_box grid;
	const struct layout_box *paint_box;
	const struct layout_box *legend;
	struct list_shape shape;
	int rounded;
	int imaged;
	int visible;
	int own;
	int themed;
	int framed;
	int before;
	int clips;
	int blank;
	int shown_set;
	layout_unit shown[4];
	size_t clip_at;
	int rolled;
	uint32_t pin_outside;
	uint32_t pin_content;

	/* A hidden box paints nothing of its own, but its children may be visible. */
	visible = 1;
	if (box->style->visibility == LIST_VISIBILITY_HIDDEN)
		visible = 0;

	/* The box's own painting is in its whole turn, its decoration turn and the first phase of its flow. */
	own = visible && (part == LIST_BOX_FULL || part == LIST_BOX_DECORATION || part == LIST_FLOW_BLOCKS) && !layout_inline_split(box);

	/* empty-cells: hide leaves an empty cell of a table with separate borders without its background and borders. */
	if (own &&
	    box->style->display == CSS_DISPLAY_TABLE_CELL &&
	    box->style->hints[CSS_HINT_EMPTY_CELLS] == CSS_EMPTY_CELLS_HIDE &&
	    !box->style->border_collapse) {
		blank = layout_cell_blank(box);
		if (blank)
			own = 0;
	}

	/* A progress bar with the theme's look is drawn by the theme, with no background and no border of its own. */
	themed = 0;
	if (box->style->native_look &&
	    box->node_element &&
	    ((const struct dom_element *)box->node)->tag == DOM_TAG_PROGRESS)
		themed = 1;

	/* A <button> with the theme's look has the theme's frame and ground in place of its own. */
	framed = 0;
	if (box->style->native_look &&
	    box->node_element &&
	    ((const struct dom_element *)box->node)->tag == DOM_TAG_BUTTON) {
		themed = 1;
		framed = 1;
	}

	/* A form control standing as a block draws itself from its state. */
	if (own && box->control != DOM_CONTROL_NONE) {
		list_control(walk, box);
		return;
	}

	/* A table with captions paints its border, background, shadow and radius on the grid box alone. */
	paint_box = list_table_grid(box, &grid);

	/* A fieldset paints them from the middle of its legend down. */
	legend = NULL;
	if (paint_box == box)
		paint_box = list_fieldset(box, &grid, &legend);

	/* The shadows go under the box. */
	if (own)
		list_shadows(walk, paint_box, 0);

	/* The backdrop filter works on what is drawn so far, under the box's own background (one whose filter makes a group drew it before the group). */
	before = list_backdrop_before(walk, box);
	if (own && box->style->backdrop_filter_count != 0 && box->parent != NULL && !before)
		list_backdrop(walk, paint_box);

	/* The background fills the area its background-clip leaves of the border box, rounded as that is, unless it went to the canvas. */
	rounded = list_border_shape(paint_box, &shape);
	/* A box painted by its background color alone, under a mask, paints the mask's shape in that color. */
	if (own && !themed && box != walk->canvas_box && list_mask_solid(box)) {
		list_mask(walk, paint_box);
		return;
	}
	if (own && !themed && box != walk->canvas_box) {
		list_fill_begin(walk, box);
		list_background_color(walk, paint_box);

		/* The background image over the color, unless it went to the canvas. */
		list_box_background(walk, paint_box);
		walk->fill_owner = NULL;
	}

	/* The theme's frame of a button, with its ground. */
	if (own && framed)
		list_native_frame(walk, paint_box);

	/* The inset shadows go over the background, under the borders. */
	if (own)
		list_inset_shadows(walk, paint_box, 0);

	/* The borders go over the background, or the border image in their place (it is not cut by rounded corners). */
	imaged = 0;
	if (own && !themed && box->collapsed == NULL)
		imaged = list_border_image(walk, paint_box);
	if (own && !themed && !imaged && legend != NULL) {
		list_cut_borders(walk, paint_box, legend, rounded ? &shape : NULL);
	} else if (own && !themed && !imaged && rounded && box->collapsed == NULL) {
		list_round_borders(walk, paint_box, &shape);
	} else if (own && !themed && !imaged) {
		list_borders(walk, paint_box);
	}

	/* The lines between its columns. */
	if (own && box->style->column_rule_style != CSS_BORDER_NONE && box->style->column_rule_style != CSS_BORDER_HIDDEN)
		list_column_rules(walk, box);

	/* The grip of a box that can be resized, at its corner. */
	if (own)
		list_grip(walk, box);

	/*
	 * A formula's fraction bar, a root's line and sign, or a stretched operator's glyph (math.c keeps a line of no
	 * height and no glyph when there is none).
	 */
	if (own && box->style->math && (box->math_line[3] > 0 || box->math_glyph != NULL))
		list_math(walk, box);

	/* The theme draws the progress bar. */
	if (own && themed && !framed)
		list_progress(walk, box);

	/* The old or new image of a view transition name. */
	if (own && (box->vt_old != NULL || box->vt_new != NULL)) {
		clips = layout_clip_axes(box) != 0U;
		if (clips)
			list_clip(walk, box);
		list_vt_image(walk, box);
		if (clips)
			list_unclip(walk);
		return;
	}

	/* A replaced block's image, or the document an <iframe> shows, fills its content box. */
	if (own && box->replaced) {
		list_image(walk, box, box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], box->y + box->border[CSS_TOP] + box->padding[CSS_TOP]);
		list_pdf(walk, box, box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], box->y + box->border[CSS_TOP] + box->padding[CSS_TOP]);
		list_frame(walk, box, box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], box->y + box->border[CSS_TOP] + box->padding[CSS_TOP]);
		return;
	}

	/* The decoration pass stops before the content, which is painted after sibling floats. */
	if (part == LIST_BOX_DECORATION)
		return;

	/* A box that clips its overflow, or whose painting is contained, clips its content to its padding box. */
	clips = layout_clip_axes(box) != 0U;
	clip_at = walk->list->items.count;
	shown_set = walk->shown_set;
	memcpy(shown, walk->shown, sizeof(shown));
	if (clips) {
		list_clip(walk, box);
		list_shown_enter(walk, box);
		if (walk->shown_set)
			list_shown_measure(box);
	}

	/* The content of the rolled scroller, inside its clip, has the roll's pin, which moves as the scroller scrolls. */
	rolled = 0;
	pin_outside = walk->pin_now;
	if (walk->source != NULL && box == walk->source->roll_box) {
		rolled = 1;
		pin_content = layout_roll_base(walk->source);
		list_pin_set(walk, pin_content);
		list_roll_shown(walk, box);
	}

	/* Paints an outside marker carried by a block that has no lines of its own (such as a list item wrapping a nested list or replaced block). */
	if (box->marker_length != 0 &&
	    box->line_count == 0 &&
	    !box->style->list_style_inside &&
	    walk->inline_turn == NULL &&
	    (part == LIST_BOX_FULL || part == LIST_BOX_INLINE || part == LIST_FLOW_INLINE))
		list_block_marker(walk, box);

	/* One phase of a block of a flow paints that phase of its content. */
	if (part == LIST_FLOW_BLOCKS || part == LIST_FLOW_FLOATS || part == LIST_FLOW_INLINE) {
		list_flow(walk, box, layer, depth, part);
	} else if (box->children_inline) {
		/* A block of lines paints the floats among its content, then its text and inline blocks. */
		list_inline_floats(walk, box, box, layer, depth + 1);
		list_lines(walk, box, layer, depth + 1, 0, box->line_count);
	} else {
		/* Its flow, phase by phase: the backgrounds of the in-flow blocks, the floats over them, and the inline content over both. */
		list_flow(walk, box, layer, depth, LIST_FLOW_BLOCKS);
		list_flow(walk, box, layer, depth, LIST_FLOW_FLOATS);
		list_flow(walk, box, layer, depth, LIST_FLOW_INLINE);
	}

	/* Past the content, what shows the box itself counts again. */
	walk->shown_set = shown_set;
	memcpy(walk->shown, shown, sizeof(shown));

	/* The content of the rolled scroller ends: its clip ends with the pin it began with. */
	if (rolled)
		list_pin_set(walk, pin_outside);

	/* The clip ends with the content; a phase that painted nothing inside it drops it. */
	if (clips && walk->error == 0 && walk->list->items.count == clip_at + 1U)
		wb_vector_pop(&walk->list->items);
	else if (clips)
		list_unclip(walk);
}

/*
 * Enters the content of a box that clips it: when the box is a scroller, what stands farther out of its clip than
 * LIST_SHOWN_ROOM is left out of the list from here on (further above and below for the rolled scroller, as the tree
 * says).  The scroller and what its turn paints of its content move, turn and scale together, and the list is painted
 * again when the scroller scrolls.
 */
static void
list_shown_enter(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct paint_item item;
	layout_unit room;
	layout_unit above;
	layout_unit below;
	layout_unit edge[4];
	int index;

	/* Only in the painting of the page. */
	if (!walk->pinning)
		return;

	/* Only for a box that scrolls on both axes (as one that scrolls on one does). */
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE || box->style->overflow_x == CSS_OVERFLOW_CLIP)
		return;
	if (box->style->overflow_y == CSS_OVERFLOW_VISIBLE || box->style->overflow_y == CSS_OVERFLOW_CLIP)
		return;

	/* The room above and below: more for the rolled scroller on the side the person moves it. */
	room = LIST_SHOWN_ROOM * LAYOUT_UNIT;
	above = room;
	below = room;
	if (walk->source != NULL && box == walk->source->roll_box) {
		if (walk->source->roll_room[0] > above)
			above = walk->source->roll_room[0];
		if (walk->source->roll_room[1] > below)
			below = walk->source->roll_room[1];
	}

	/* The clip, with the room around it. */
	list_clip_item(box, &item);
	edge[0] = list_pen_sub(item.x, room);
	edge[1] = list_pen_sub(item.y, above);
	edge[2] = list_pen_add(list_pen_add(item.x, item.width), room);
	edge[3] = list_pen_add(list_pen_add(item.y, item.height), below);

	/* Cut by what shows the scroller itself: the farther of the left and top edges, the nearer of the right and bottom ones. */
	for (index = 0; index < 4; index++) {
		if (!walk->shown_set ||
		    (index < 2 && edge[index] > walk->shown[index]) ||
		    (index >= 2 && edge[index] < walk->shown[index]))
			walk->shown[index] = edge[index];
	}

	/* The content is painted for that part from here on. */
	walk->shown_set = 1;
}

/*
 * Notes in the list the places of the rolled scroller's scroll its content is
 * painted for, from the box's clip and what is shown of it.
 */
static void
list_roll_shown(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct paint_item item;
	layout_unit rolled;
	layout_unit low;
	layout_unit high;
	layout_unit reach;

	/* Without a shown part, only where it was painted. */
	rolled = walk->source->roll_pins[0].rolled;
	low = rolled;
	high = rolled;

	/* Succeeded: as far back and on as the shown part reaches past the clip. */
	if (walk->shown_set) {
		list_clip_item(box, &item);
		reach = list_pen_add(rolled, list_pen_sub(walk->shown[1], item.y));
		if (reach < low)
			low = reach;
		reach = list_pen_add(rolled, list_pen_sub(walk->shown[3], list_pen_add(item.y, item.height)));
		if (reach > high)
			high = reach;
	}
	walk->list->roll_low = low;
	walk->list->roll_high = high;
}

/*
 * Has what the children of a scroller cover measured and kept (layout_box.cover) when the layout did not: it measures
 * only a scroller that is scrolled.
 */
static void
list_shown_measure(
	const struct layout_box *box)
{
	struct layout_scroll_extent extent;
	const struct layout_box *child;
	double x;
	double y;
	int scrolled;

	/* A block of lines looks at its lines, and one that is scrolled was measured. */
	if (box->children_inline)
		return;
	scrolled = layout_scroll_offset(box, &x, &y);
	if (scrolled)
		return;

	/* The first child in the flow tells for all. */
	child = box->first_child;
	while (child != NULL && child->out_of_flow)
		child = child->next;
	if (child == NULL || child->cover_known)
		return;
	layout_scroll_measure(box, 0, 0, &extent);
}

/*
 * Tells whether a box and all inside it stand where the scroller around them shows nothing: what it covers was measured
 * for its last layout (layout_box.cover, kept when nothing inside is placed or moved apart from it), and nothing in it
 * paints far out of its box.
 */
static int
list_shown_past(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	layout_unit width;
	layout_unit height;
	layout_unit low;
	layout_unit high;

	/* Only in a scroller. */
	if (!walk->shown_set)
		return 0;

	/* Only with what is inside known, and near. */
	if (!box->cover_known || (box->within & (LAYOUT_WITHIN_FAR | LAYOUT_WITHIN_FRAME | LAYOUT_WITHIN_UNKNOWN)) != 0U)
		return 0;

	/* Only when it was measured at the size it has. */
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (box->cover_width != width || box->cover_height != height)
		return 0;

	/* Wholly past the left or the right side. */
	low = list_pen_add(box->x, box->cover[0]);
	high = list_pen_add(box->x, box->cover[2]);
	if (high < walk->shown[0] || low > walk->shown[2])
		return 1;

	/* Wholly past the top or the bottom. */
	low = list_pen_add(box->y, box->cover[1]);
	high = list_pen_add(box->y, box->cover[3]);
	if (high < walk->shown[1] || low > walk->shown[3])
		return 1;

	/* Some of it may show. */
	return 0;
}

/*
 * Tells whether a box painted in its own turn stands, with all inside it, where the scroller around it shows nothing
 * (list_shown_past).  Only one that is in the flow of the scroller, as a relative box is, with nothing between them that
 * moves, turns, filters or groups what is painted: what is there may reach into the clip from outside it.
 */
static int
list_turn_past(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *up;
	unsigned axes;
	int grouped;
	int past;

	/* Only in the painting of the page, for a box whose reach is known. */
	if (!walk->pinning || !box->cover_known)
		return 0;

	/* The box and the ones around it, up to the nearest that clips. */
	for (up = box; up != NULL; up = up->parent) {
		if (up != box) {
			axes = layout_clip_axes(up);
			if (axes != 0U)
				break;
		}

		/* One placed out of the flow or moved by a pin, one that turns or scales, and one cut in columns. */
		if (up->out_of_flow ||
		    up->style->position == CSS_POSITION_STICKY ||
		    up->style->transform_set ||
		    up->style->transform_own != 0 ||
		    up->multicol_used != 0 ||
		    up->fragmented ||
		    up->continuation)
			return 0;

		/* One whose effect works on all that is painted in it. */
		grouped = list_effect_grouped(walk, up);
		if (grouped)
			return 0;
	}
	if (up == NULL)
		return 0;

	/* What the scroller shows, for this question alone (a turn starts with nothing known to be shown). */
	list_shown_enter(walk, up);
	past = list_shown_past(walk, box);
	walk->shown_set = 0;

	/* Succeeded: whether the scroller shows none of it. */
	return past;
}

/*
 * Paints one phase of the content of a block of a flow (its own background
 * and borders are its part's): a block of lines its floats or its lines; a
 * flex or grid container its items, each as a whole as an inline block is,
 * with the inline content; other blocks the phase of their in-flow children,
 * a float as a whole in the floats' phase, and a block whose effect is over
 * all its painting (or that draws itself) as a whole in the first phase.
 */
static void
list_flow(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	int phase)
{
	const struct layout_box *child;
	const struct layout_box **ordered;
	size_t index;
	int unseen;

	/* A block of lines. */
	if (box->children_inline) {
		if (phase == LIST_FLOW_FLOATS)
			list_inline_floats(walk, box, box, layer, depth + 1);
		else if (phase == LIST_FLOW_INLINE)
			list_lines(walk, box, layer, depth + 1, 0, box->line_count);
		return;
	}

	/* The items of a flex or grid container, in order-modified document order. */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		if (phase != LIST_FLOW_INLINE)
			return;
		ordered = list_children_ordered(box);
		for (index = 0, child = list_child(box, ordered, 0); child != NULL; child = list_child(child, ordered, ++index)) {
			unseen = list_shown_past(walk, child);
			if (!unseen)
				list_box(walk, child, layer, depth + 1);
		}
		free(ordered);
		return;
	}

	/* The children in tree order (a positioned one paints in its own turn). */
	for (child = box->first_child; child != NULL; child = child->next) {
		unseen = list_shown_past(walk, child);
		if (unseen)
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			if (phase == LIST_FLOW_FLOATS)
				list_box(walk, child, layer, depth + 1);
		} else if (list_paints_whole(walk, child) || child->control != DOM_CONTROL_NONE || child->replaced || child->vt_old != NULL || child->vt_new != NULL) {
			if (phase == LIST_FLOW_BLOCKS)
				list_box(walk, child, layer, depth + 1);
		} else {
			list_box_part(walk, child, layer, depth + 1, phase);
		}
	}
}

/*
 * Lists a flex or grid container's children in order-modified document
 * order (a stable sort by order), ending with NULL; NULL when they are
 * painted in tree order (or the list cannot be made).
 * https://drafts.csswg.org/css-flexbox-1/#order-property
 */
static const struct layout_box **
list_children_ordered(
	const struct layout_box *box)
{
	const struct layout_box **ordered;
	const struct layout_box *child;
	const struct layout_box *moving;
	size_t count;
	size_t index;
	size_t place;
	int display;
	int reordered;

	/* Only a flex or grid container whose children change places. */
	display = box->style->display;
	if (display != CSS_DISPLAY_FLEX && display != CSS_DISPLAY_INLINE_FLEX &&
	    display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID)
		return NULL;
	count = 0;
	reordered = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->order != 0)
			reordered = 1;
		count++;
	}
	if (!reordered)
		return NULL;

	/* The children, sorted. */
	ordered = calloc(count + 1U, sizeof(*ordered));
	if (ordered == NULL)
		return NULL;
	index = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		moving = child;
		place = index;
		while (place > 0 && ordered[place - 1U]->style->order > moving->style->order) {
			ordered[place] = ordered[place - 1U];
			place--;
		}
		ordered[place] = moving;
		index++;
	}

	/* Succeeded: the list ends with NULL. */
	return ordered;
}

/*
 * The index-th child in painting order: from the ordered list when there
 * is one, else the first child of the box (index 0) or the next sibling of
 * the previous child.
 */
static const struct layout_box *
list_child(
	const struct layout_box *from,
	const struct layout_box **ordered,
	size_t index)
{
	/* The ordered list. */
	if (ordered != NULL)
		return ordered[index];

	/* Tree order. */
	if (index == 0)
		return from->first_child;
	return from->next;
}

/* Paints the floats among a block's inline content (inline boxes are searched through). */
static void
list_inline_floats(
	struct list_walk *walk,
	const struct layout_box *block,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth)
{
	const struct layout_box *child;
	size_t first;
	float opacity;
	int clips;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/*
	 * A float paints itself; an inline box is searched; a box out of the
	 * flow is painted in its own turn, and an inline block with its line.
	 */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->atomic)
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			opacity = list_inline_opacity(walk, child);
			if (opacity <= LIST_OPACITY_NONE)
				continue;
			clips = list_inline_clips(walk, block, box);
			first = walk->list->items.count;
			list_box(walk, child, layer, depth + 1);
			if (opacity < 1.0f)
				list_fade(walk, first, opacity);
			list_unclips(walk, clips);
			continue;
		}

		/* An inline box's content (a positioned one's is painted in its own turn). */
		if (child->kind == LAYOUT_INLINE && layout_is_layered(child))
			continue;
		list_inline_floats(walk, block, child, layer, depth + 1);
	}
}

/*
 * The edges of a border or an outline around a rectangle: each side's
 * width, style and color.
 */
struct list_edges {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit side[4];
	int style[4];
	uint32_t color[4];
};

/* A band of a side, from depth from to depth to below the outer edge, in one color. */
struct list_band {
	layout_unit from;
	layout_unit to;
	uint32_t color;
};

/*
 * Scales a color's red, green and blue by a factor of their largest, as
 * Chromium shades an inset, outset, groove or ridge border: darker (the
 * largest less a third) or lighter (the largest plus a third, at most
 * full).  The alpha is kept.
 */
static uint32_t
list_shade(
	uint32_t color,
	int lighter)
{
	float channel[3];
	float largest;
	float factor;
	uint32_t shaded;
	int index;

	/* The channels from 0 to 1, and the largest. */
	largest = 0.0f;
	for (index = 0; index < 3; index++) {
		channel[index] = (float)((color >> (16 - 8 * index)) & 0xffU) / 255.0f;
		if (channel[index] > largest)
			largest = channel[index];
	}

	/* Black lightens to a fixed gray and stays black darkened. */
	if (largest <= 0.0f)
		return lighter ? (color & 0xff000000U) | 0x545454U : color;
	if (lighter)
		factor = (largest + 0.33f > 1.0f ? 1.0f : largest + 0.33f) / largest;
	else
		factor = (largest - 0.33f < 0.0f ? 0.0f : largest - 0.33f) / largest;

	/* The channels scaled, cut to 255. */
	shaded = color & 0xff000000U;
	for (index = 0; index < 3; index++) {
		channel[index] = channel[index] * factor * 255.99f;
		if (channel[index] > 255.0f)
			channel[index] = 255.0f;
		shaded |= (uint32_t)channel[index] << (16 - 8 * index);
	}
	return shaded;
}

/*
 * Finds the dark and light colors of an inset, outset, groove or ridge
 * edge of a color: a color too dark to darken is lightened first, and
 * one too light to lighten is its own light color.
 */
static void
list_shades(
	uint32_t color,
	uint32_t *dark,
	uint32_t *light)
{
	int32_t red;
	int32_t green;
	int32_t blue;
	uint32_t base;

	/* Near black (#202020 or darker): the shades start one step lighter. */
	red = (int32_t)((color >> 16) & 0xffU);
	green = (int32_t)((color >> 8) & 0xffU);
	blue = (int32_t)(color & 0xffU);
	base = color;
	if (red * red + green * green + blue * blue <= 3 * 0x20 * 0x20) {
		base = list_shade(color, 1);
		*dark = base;
	} else {
		*dark = list_shade(color, 0);
	}

	/* Near white (closer than #ebebeb): it is its own light color. */
	red = 255 - (int32_t)((base >> 16) & 0xffU);
	green = 255 - (int32_t)((base >> 8) & 0xffU);
	blue = 255 - (int32_t)(base & 0xffU);
	*light = base;
	if (red * red + green * green + blue * blue >= 3 * 0x14 * 0x14)
		*light = list_shade(base, 1);
}

/*
 * Divides a side of an edge into bands of color from its outer edge in:
 * one band for solid, inset and outset (and double under 3 pixels), two
 * lines with a gap for double, two halves for groove and ridge.  Gives
 * the number of bands (0 for a dotted or dashed side, drawn otherwise).
 */
static int
list_bands(
	const struct list_edges *edges,
	int side,
	struct list_band *bands)
{
	layout_unit width;
	layout_unit part;
	uint32_t dark;
	uint32_t light;
	uint32_t near;
	uint32_t far;
	int style;
	int lit;

	/* The style; a double too thin for two lines is solid. */
	width = edges->side[side];
	style = edges->style[side];
	if (style == CSS_BORDER_DOUBLE && width < 3 * LAYOUT_UNIT)
		style = CSS_BORDER_SOLID;
	if (style == CSS_BORDER_DOTTED || style == CSS_BORDER_DASHED || style == CSS_BORDER_NONE)
		return 0;

	/* Double: two lines of a third (whole pixels) with the gap between. */
	if (style == CSS_BORDER_DOUBLE) {
		part = (width + 3 * LAYOUT_UNIT / 2) / (3 * LAYOUT_UNIT) * LAYOUT_UNIT;
		bands[0].from = 0;
		bands[0].to = part;
		bands[1].from = width - part;
		bands[1].to = width;
		bands[0].color = edges->color[side];
		bands[1].color = edges->color[side];
		return 2;
	}

	/* Solid. */
	if (style != CSS_BORDER_INSET && style != CSS_BORDER_OUTSET && style != CSS_BORDER_GROOVE && style != CSS_BORDER_RIDGE) {
		bands[0].from = 0;
		bands[0].to = width;
		bands[0].color = edges->color[side];
		return 1;
	}

	/* The shades: an inset (or a groove's outer half) is dark at the top and left, light at the bottom and right. */
	list_shades(edges->color[side], &dark, &light);
	lit = side == CSS_BOTTOM || side == CSS_RIGHT;
	if (style == CSS_BORDER_OUTSET || style == CSS_BORDER_RIDGE)
		lit = !lit;
	near = lit ? light : dark;
	far = lit ? dark : light;
	if (style == CSS_BORDER_INSET || style == CSS_BORDER_OUTSET) {
		bands[0].from = 0;
		bands[0].to = width;
		bands[0].color = near;
		return 1;
	}

	/* Groove and ridge: the outer half (the larger, in whole pixels) in one shade, the inner in the other. */
	part = width / 2 / LAYOUT_UNIT * LAYOUT_UNIT;
	bands[0].from = 0;
	bands[0].to = width - part;
	bands[0].color = near;
	bands[1].from = width - part;
	bands[1].to = width;
	bands[1].color = far;
	return part > 0 ? 2 : 1;
}

/*
 * Chooses how many dashes (or dots) a side of a length takes, as Chromium
 * does: one at each end and gaps between as near the wanted gap as a whole
 * number of dashes allows.  One means the side is drawn solid.
 */
static int64_t
list_dash_count(
	int64_t length,
	int64_t dash,
	int64_t gap)
{
	int64_t fewer;
	int64_t more;
	double fewer_gap;
	double more_gap;

	/* The two counts around the length over a dash and a gap. */
	fewer = (length + gap) / (dash + gap);
	if (fewer > LIST_DASHES_MAX)
		return LIST_DASHES_MAX;
	more = fewer + 1;
	if (more < 2)
		return 1;
	more_gap = (double)(length - more * dash) / (double)(more - 1);
	if (fewer < 2)
		return more_gap > 0.0 ? more : 1;

	/* The one whose gaps are nearer the wanted gap (fewer when more would leave none). */
	fewer_gap = (double)(length - fewer * dash) / (double)(fewer - 1);
	if (more_gap <= 0.0 || fabs(fewer_gap - (double)gap) < fabs(more_gap - (double)gap))
		return fewer;
	return more;
}

/*
 * Finds the dash and the gap a dotted or dashed side of a width wants, and
 * whether its dots are round (a dotted side wider than 3 pixels).  A dotted
 * dash and gap are the width; a dashed side of 3 pixels or more has dashes
 * of twice it and gaps of it, a thinner one dashes of three times and gaps
 * of twice.
 */
static void
list_dash_size(
	int style,
	layout_unit width,
	int64_t *dash,
	int64_t *gap,
	int *round)
{
	*round = 0;
	if (style == CSS_BORDER_DOTTED) {
		*dash = width;
		*gap = width;
		*round = width > 3 * LAYOUT_UNIT;
	} else if (width >= 3 * LAYOUT_UNIT) {
		*dash = 2 * (int64_t)width;
		*gap = width;
	} else {
		*dash = 3 * (int64_t)width;
		*gap = 2 * (int64_t)width;
	}
}

/*
 * Draws a dotted or dashed side along its whole length, the dashes at the
 * corners included; a left or right side leaves the corners to the top and
 * bottom (from begin to end along it).  Dots of a side wider than 3 pixels
 * are round, and a round dot not wholly between begin and end is left out.
 */
static void
list_dashes(
	struct list_walk *walk,
	const struct list_edges *edges,
	int side,
	layout_unit begin,
	layout_unit end)
{
	struct list_shape dot;
	layout_unit width;
	int64_t length;
	int64_t dash;
	int64_t gap;
	int64_t count;
	int64_t index;
	int64_t start;
	int64_t stop;
	int round;
	int corner;

	/* The length along the side, and the dash and the gap it wants. */
	width = edges->side[side];
	length = side == CSS_TOP || side == CSS_BOTTOM ? edges->width : edges->height;
	list_dash_size(edges->style[side], width, &dash, &gap, &round);
	count = list_dash_count(length, dash, gap);
	if (count < 2) {
		dash = length;
		count = 1;
		round = 0;
	}

	/* Each dash, spread evenly from one end to the other. */
	for (index = 0; index < count && walk->error == 0; index++) {
		start = index * dash;
		if (count > 1)
			start += (length - count * dash) * index / (count - 1);
		stop = start + dash;
		if (round && (start < begin || stop > end))
			continue;
		if (start < begin)
			start = begin;
		if (stop > end)
			stop = end;
		if (stop <= start)
			continue;

		/* Its rectangle on the side. */
		dot.width = side == CSS_TOP || side == CSS_BOTTOM ? (layout_unit)(stop - start) : width;
		dot.height = side == CSS_TOP || side == CSS_BOTTOM ? width : (layout_unit)(stop - start);
		dot.x = list_shadow_unit((int64_t)edges->x + (side == CSS_TOP || side == CSS_BOTTOM ? start : 0));
		dot.y = list_shadow_unit((int64_t)edges->y + (side == CSS_TOP || side == CSS_BOTTOM ? 0 : start));
		if (side == CSS_RIGHT)
			dot.x = list_shadow_unit((int64_t)edges->x + (int64_t)edges->width - (int64_t)width);
		if (side == CSS_BOTTOM)
			dot.y = list_shadow_unit((int64_t)edges->y + (int64_t)edges->height - (int64_t)width);
		if (!round) {
			list_rect(walk, dot.x, dot.y, dot.width, dot.height, edges->color[side]);
			continue;
		}
		for (corner = 0; corner < 4; corner++) {
			dot.radius[corner][0] = width / 2;
			dot.radius[corner][1] = width / 2;
		}
		list_round_fill(walk, &dot, edges->color[side]);
	}
}

/*
 * Tells whether a corner is mitered: both sides there are drawn in bands
 * and they differ (other than one band of one color each), so that each
 * side's bands turn the corner on the diagonal from its outer to its inner
 * point.
 */
static int
list_mitered(
	const struct list_edges *edges,
	int across,
	int down)
{
	struct list_band rows[2];
	struct list_band columns[2];
	int row_count;
	int column_count;

	/* Both sides in bands, not one band of the same color. */
	if (edges->side[across] <= 0 || edges->side[down] <= 0)
		return 0;
	row_count = list_bands(edges, across, rows);
	column_count = list_bands(edges, down, columns);
	if (row_count == 0 || column_count == 0)
		return 0;
	return row_count != 1 || column_count != 1 || rows[0].color != columns[0].color;
}

/* Tells how tall the rows are that a corner (tall) is drawn in: a pixel, or more for one too tall for so many. */
static layout_unit
list_corner_step(
	layout_unit tall)
{
	/* The rows of a corner of this height, a pixel each. */
	if (tall / LAYOUT_UNIT <= LIST_CORNER_ROWS)
		return LAYOUT_UNIT;

	/* So many rows, and no more. */
	return tall / LIST_CORNER_ROWS;
}

/*
 * Draws a mitered corner (across: the top or bottom, down: the left or
 * right), a pixel row at a time: the part of a row nearer the outer edge
 * than the diagonal is the left or right side's (its bands across the
 * row), the rest the top or bottom's (its band at the row's depth).
 */
static void
list_corner(
	struct list_walk *walk,
	const struct list_edges *edges,
	int across,
	int down)
{
	struct list_band rows[2];
	struct list_band columns[2];
	layout_unit tall;
	layout_unit wide;
	layout_unit row;
	layout_unit step;
	layout_unit next;
	layout_unit split;
	layout_unit from;
	layout_unit to;
	layout_unit x;
	layout_unit y;
	int row_count;
	int column_count;
	int band;

	/* The corner's size and the bands of its two sides. */
	tall = edges->side[across];
	wide = edges->side[down];
	row_count = list_bands(edges, across, rows);
	column_count = list_bands(edges, down, columns);
	step = list_corner_step(tall);
	for (row = 0; row < tall && walk->error == 0; row = next) {
		next = row + step;
		if (next > tall)
			next = tall;
		split = (layout_unit)((int64_t)wide * (row + next) / 2 / tall);
		y = across == CSS_TOP ? list_shadow_unit((int64_t)edges->y + (int64_t)row) :
		    list_shadow_unit((int64_t)edges->y + (int64_t)edges->height - (int64_t)next);

		/* Beside the outer edge: the left or right side's bands. */
		for (band = 0; band < column_count; band++) {
			from = columns[band].from;
			to = columns[band].to < split ? columns[band].to : split;
			if (to <= from)
				continue;
			x = down == CSS_LEFT ? list_shadow_unit((int64_t)edges->x + (int64_t)from) :
			    list_shadow_unit((int64_t)edges->x + (int64_t)edges->width - (int64_t)to);
			list_rect(walk, x, y, to - from, next - row, columns[band].color);
		}

		/* Past the diagonal: the top or bottom's band at this depth. */
		for (band = 0; band < row_count; band++) {
			from = rows[band].from > row ? rows[band].from : row;
			to = rows[band].to < next ? rows[band].to : next;
			if (to <= from)
				continue;
			x = down == CSS_LEFT ? list_shadow_unit((int64_t)edges->x + (int64_t)split) :
			    list_shadow_unit((int64_t)edges->x + (int64_t)edges->width - (int64_t)wide);
			list_rect(walk, x,
			    across == CSS_TOP ? list_shadow_unit((int64_t)edges->y + (int64_t)from) :
			    list_shadow_unit((int64_t)edges->y + (int64_t)edges->height - (int64_t)to),
			    wide - split, to - from, rows[band].color);
		}
	}
}

/*
 * Draws the edges around a rectangle.  The top and bottom sides own the
 * corners and the left and right run between them, but a mitered corner
 * (list_mitered) is drawn on its own, both sides turning it.
 */
static void
list_edges(
	struct list_walk *walk,
	const struct list_edges *edges)
{
	struct list_band bands[2];
	layout_unit length;
	layout_unit begin;
	layout_unit end;
	size_t first;
	int count;
	int band;
	int side;

	/* Each side, the top and bottom first. */
	first = walk->list->items.count;
	for (side = 0; side < 4 && walk->error == 0; side++) {
		if (edges->side[side] <= 0 || edges->style[side] == CSS_BORDER_NONE)
			continue;

		/* Its run: a top or bottom across, short of a mitered corner; a left or right between the top and bottom. */
		if (side == CSS_TOP || side == CSS_BOTTOM) {
			length = edges->width;
			begin = list_mitered(edges, side, CSS_LEFT) ? edges->side[CSS_LEFT] : 0;
			end = length - (list_mitered(edges, side, CSS_RIGHT) ? edges->side[CSS_RIGHT] : 0);
		} else {
			length = edges->height;
			begin = edges->style[CSS_TOP] != CSS_BORDER_NONE ? edges->side[CSS_TOP] : 0;
			end = length - (edges->style[CSS_BOTTOM] != CSS_BORDER_NONE ? edges->side[CSS_BOTTOM] : 0);
		}

		/* A dotted or dashed side. */
		count = list_bands(edges, side, bands);
		if (count == 0) {
			list_dashes(walk, edges, side, begin, end);
			continue;
		}

		/* Its bands. */
		for (band = 0; band < count; band++) {
			if (side == CSS_TOP || side == CSS_BOTTOM) {
				list_rect(walk, list_shadow_unit((int64_t)edges->x + (int64_t)begin),
				    side == CSS_TOP ? list_shadow_unit((int64_t)edges->y + (int64_t)bands[band].from) :
				    list_shadow_unit((int64_t)edges->y + (int64_t)edges->height - (int64_t)bands[band].to),
				    end - begin, bands[band].to - bands[band].from, bands[band].color);
			} else {
				list_rect(walk,
				    side == CSS_LEFT ? list_shadow_unit((int64_t)edges->x + (int64_t)bands[band].from) :
				    list_shadow_unit((int64_t)edges->x + (int64_t)edges->width - (int64_t)bands[band].to),
				    list_shadow_unit((int64_t)edges->y + (int64_t)begin),
				    bands[band].to - bands[band].from, end - begin, bands[band].color);
			}
		}
	}

	/* The mitered corners. */
	for (side = 0; side < 4 && walk->error == 0; side++) {
		if (list_mitered(edges, side < 2 ? CSS_TOP : CSS_BOTTOM, side == 0 || side == 3 ? CSS_LEFT : CSS_RIGHT))
			list_corner(walk, edges, side < 2 ? CSS_TOP : CSS_BOTTOM, side == 0 || side == 3 ? CSS_LEFT : CSS_RIGHT);
	}

	/* Marks them as edges, which a scale keeps seen (list_scale). */
	for (; first < walk->list->items.count; first++)
		((struct paint_item *)wb_vector_at(&walk->list->items, first))->edge = 1;
}

/*
 * Adds the borders of a cell of a table whose borders collapse: each side it
 * paints, as wide as resolved and in the style and colour of the border that
 * won, centred on its border box's edge (half of it is the cell's border).
 */
static void
list_collapsed_borders(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_collapsed_side *resolved;
	struct list_edges edges;
	layout_unit outside[4];
	int order[4];
	int side;
	int other;
	int swap;
	int style;

	/* What lies outside the border box. */
	for (side = 0; side < 4; side++)
		outside[side] = box->collapsed->side[side].width - box->collapsed->side[side].width / 2;

	/* The box the whole borders go around, and the sides the cell paints. */
	edges.x = box->x - outside[CSS_LEFT];
	edges.y = box->y - outside[CSS_TOP];
	edges.width = outside[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] +
	    box->border[CSS_RIGHT] + outside[CSS_RIGHT];
	edges.height = outside[CSS_TOP] + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] +
	    box->border[CSS_BOTTOM] + outside[CSS_BOTTOM];
	/* Each side whole across the box, the narrower first: where two meet, the wider covers the corner (no mitre). */
	order[0] = CSS_RIGHT;
	order[1] = CSS_LEFT;
	order[2] = CSS_TOP;
	order[3] = CSS_BOTTOM;
	for (side = 1; side < 4; side++) {
		for (other = side; other > 0 && box->collapsed->side[order[other - 1]].width > box->collapsed->side[order[other]].width; other--) {
			swap = order[other];
			order[other] = order[other - 1];
			order[other - 1] = swap;
		}
	}
	for (other = 0; other < 4 && walk->error == 0; other++) {
		side = order[other];
		resolved = &box->collapsed->side[side];
		if ((box->collapsed->paints & (1U << side)) == 0 || resolved->from == NULL || resolved->width <= 0)
			continue;
		for (swap = 0; swap < 4; swap++) {
			edges.side[swap] = 0;
			edges.style[swap] = CSS_BORDER_NONE;
			edges.color[swap] = 0;
		}
		/* In the collapsing border model, inset renders as ridge and outset as groove. */
		style = resolved->from->style->border_style[resolved->from_side];
		if (style == CSS_BORDER_INSET)
			style = CSS_BORDER_RIDGE;
		else if (style == CSS_BORDER_OUTSET)
			style = CSS_BORDER_GROOVE;
		edges.side[side] = resolved->width;
		edges.style[side] = style;
		edges.color[side] = resolved->from->style->border_color[resolved->from_side];
		list_edges(walk, &edges);
	}
}

/*
 * Finds the color a side of a box's border is painted from.  As Chromium
 * does, a side with two shades whose color was left to currentcolor is
 * shaded from a light gray, not from the text's color, but for a table's
 * and a cell's (the default <hr>'s and <fieldset>'s lines are so).
 */
static uint32_t
list_side_color(
	const struct layout_box *box,
	int side)
{
	const struct css_style *style;

	/* A color of its own, and one of a table or a cell. */
	style = box->style;
	if ((style->current_colors & (1U << side)) == 0U)
		return style->border_color[side];
	if (style->display == CSS_DISPLAY_TABLE || style->display == CSS_DISPLAY_INLINE_TABLE || style->display == CSS_DISPLAY_TABLE_CELL)
		return style->border_color[side];

	/* The styles of two shades. */
	switch (style->border_style[side]) {
	case CSS_BORDER_INSET:
	case CSS_BORDER_OUTSET:
	case CSS_BORDER_GROOVE:
	case CSS_BORDER_RIDGE:
		return 0xffeeeeeeU;
	default:
		return style->border_color[side];
	}
}

/*
 * Returns a copy of a table box trimmed to exclude its top and bottom captions
 * so that borders, backgrounds, shadows and rounded corners paint only around
 * the table grid box; returns the box itself otherwise.
 */
static const struct layout_box *
list_table_grid(
	const struct layout_box *box,
	struct layout_box *grid)
{
	layout_unit trim;

	/* Only a table or inline-table with at least one caption needs trimming. */
	if (box->style->display != CSS_DISPLAY_TABLE && box->style->display != CSS_DISPLAY_INLINE_TABLE)
		return box;
	if (box->table_caption_top == 0 && box->table_caption_bottom == 0)
		return box;

	/* Copies the box and shifts its top and height to exclude the captions. */
	*grid = *box;
	grid->y += box->table_caption_top;
	trim = box->table_caption_top + box->table_caption_bottom;
	if (grid->height > trim)
		grid->height -= trim;
	else
		grid->height = 0;

	/* Succeeded: reports the trimmed table grid box. */
	return grid;
}

/*
 * Tells how many of a run's columns a box's content reaches: run is the
 * content box's width and the run's top and height, pitch the way from one
 * column to the next, from the right when mirror is set.
 */
static int
list_columns_used(
	const struct layout_box *box,
	const struct list_area *run,
	layout_unit pitch,
	int mirror,
	int depth)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit x;
	layout_unit y;
	size_t index;
	int nested;
	int used;
	int most;

	/* The column of each line in the run. */
	most = 0;
	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];
		x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + line->left;
		y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + line->y;
		if (y < run->y || y >= run->y + run->height)
			continue;
		used = (int)((mirror ? run->x + run->width - x - 1 : x - run->x) / pitch) + 1;
		if (used > most)
			most = used;
	}

	/* The column of each block in it, and of what it holds, but for the columns of its own. */
	for (child = box->first_child; child != NULL && depth < LIST_COLUMN_DEPTH; child = child->next) {
		if (child->out_of_flow || child->kind == LAYOUT_TEXT || child->kind == LAYOUT_INLINE)
			continue;
		used = 0;
		if (child->y >= run->y && child->y < run->y + run->height)
			used = (int)((mirror ? run->x + run->width - child->x - 1 : child->x - run->x) / pitch) + 1;
		if (used > most)
			most = used;
		nested = layout_multicol_wanted(child);
		used = 0;
		if (!nested)
			used = list_columns_used(child, run, pitch, mirror, depth + 1);
		if (used > most)
			most = used;
	}
	return most;
}

/* Adds the lines between a box's columns (column-rule): in the middle of each gap with content at both sides, as long as the columns between the boxes that span them. */
static void
list_column_rules(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *spanning;
	struct list_edges edges;
	struct list_area run;
	layout_unit column;
	layout_unit gap;
	layout_unit bottom;
	int columns;
	int wanted;
	int mirror;
	int used;
	int index;

	/* Only the columns of a horizontal box. */
	wanted = layout_multicol_wanted(box);
	if (!wanted || box->physical_style != NULL || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return;
	layout_multicol_geometry(box, box->width, &columns, &column, &gap);
	mirror = box->style->direction == CSS_DIRECTION_RTL;

	/* The rule is one side of a box of its own width; its two shades are swapped as it stands between and not around. */
	memset(&edges, 0, sizeof(edges));
	edges.width = layout_from_px(box->style->column_rule_width);
	edges.side[CSS_LEFT] = edges.width;
	edges.style[CSS_LEFT] = box->style->column_rule_style;
	if (box->style->column_rule_style == CSS_BORDER_INSET)
		edges.style[CSS_LEFT] = CSS_BORDER_RIDGE;
	if (box->style->column_rule_style == CSS_BORDER_OUTSET)
		edges.style[CSS_LEFT] = CSS_BORDER_GROOVE;
	edges.color[CSS_LEFT] = box->style->column_rule_color;

	/* Each run of columns: down to the next box that spans them, or to the end of the content. */
	run.x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	run.y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	run.width = box->width;
	bottom = run.y + box->height;
	spanning = box->first_child;
	for (;;) {
		while (spanning != NULL && (spanning->out_of_flow || spanning->floating != CSS_FLOAT_NONE || spanning->style->multicol_span != 1))
			spanning = spanning->next;
		run.height = (spanning != NULL ? spanning->y - spanning->margin[CSS_TOP] : bottom) - run.y;
		used = 0;
		if (run.height > 0)
			used = list_columns_used(box, &run, column + gap, mirror, 0);
		if (used > box->multicol_used)
			used = box->multicol_used;
		for (index = 1; index < used; index++) {
			edges.x = index * (column + gap) - gap / 2;
			edges.x = (mirror ? run.x + run.width - edges.x : run.x + edges.x) - edges.width / 2;
			edges.y = run.y;
			edges.height = run.height;
			list_edges(walk, &edges);
		}
		if (spanning == NULL)
			return;
		run.y = spanning->y + spanning->border[CSS_TOP] + spanning->padding[CSS_TOP] + spanning->height + spanning->padding[CSS_BOTTOM] + spanning->border[CSS_BOTTOM] +
		    spanning->margin[CSS_BOTTOM];
		spanning = spanning->next;
	}
}

/*
 * Draws the glyph of a stretched operator or of a root's sign, the parts of
 * an assembly one over the other from the bottom up, or across one after the
 * other on the baseline.
 */
static void
list_math_glyph(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_math_glyph *sign;
	const struct text_math_part *part;
	struct paint_glyph *drawn;
	struct paint_item item;
	struct text_glyph glyph;
	float bottom;
	float left;
	int repeats;
	int drawn_parts;
	int index;
	int again;
	int error;

	/* What every part shares: the font, the element's color and the place from the left. */
	sign = box->math_glyph;
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_TEXT;
	item.font = sign->font;
	item.color = box->style->color;
	item.width = sign->width;
	item.x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + sign->x;
	bottom = layout_to_px(box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + sign->bottom);

	/*
	 * Each part with the bottom (across, the left) of its ink on that of its
	 * place; no more of them than the limit.
	 */
	left = layout_to_px(item.x);
	drawn_parts = 0;
	for (index = 0; index < sign->shape.count; index++) {
		part = &sign->shape.part[index];
		repeats = part->extender ? sign->shape.repeat : 1;
		for (again = 0; again < repeats && drawn_parts < LIST_MATH_PARTS; again++) {
			error = text_glyph(walk->text, &sign->font, part->glyph, 0, &glyph);
			if (error != 0) {
				walk->error = error;
				return;
			}
			drawn = wb_arena_alloc(&walk->list->arena, sizeof(*drawn));
			if (drawn == NULL) {
				walk->error = ENOMEM;
				return;
			}
			memset(drawn, 0, sizeof(*drawn));
			drawn->code_point = part->glyph;
			item.glyphs = drawn;
			item.glyph_count = 1;
			if (sign->across) {
				item.x = layout_from_px(left) - (layout_unit)glyph.left * LAYOUT_UNIT;
				item.y = layout_from_px(bottom);
				left += part->length - sign->shape.overlap;
			} else {
				item.y = layout_from_px(bottom) - (layout_unit)(glyph.height - glyph.top) * LAYOUT_UNIT;
				bottom -= part->length - sign->shape.overlap;
			}
			error = list_push_text(walk, &item);
			if (error != 0) {
				walk->error = error;
				return;
			}
			drawn_parts++;
		}
	}
}

/* Adds the line of a fraction or of a root, and the root's sign, in the box's text color. */
static void
list_math(
	struct list_walk *walk,
	const struct layout_box *box)
{
	layout_unit left;
	layout_unit top;
	layout_unit line_top;
	layout_unit line_bottom;
	layout_unit sign_left;

	/* The line, where math.c placed it in the content box. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Its edges on whole pixels, at least one pixel of them: a line thinner than a pixel is not lost. */
	line_top = list_snap_pixel(top + box->math_line[1] + LAYOUT_UNIT / 2, 0);
	line_bottom = list_snap_pixel(top + box->math_line[1] + box->math_line[3] + LAYOUT_UNIT / 2, 0);
	if (line_bottom <= line_top)
		line_bottom = line_top + LAYOUT_UNIT;
	if (box->math_line[3] > 0)
		list_rect(walk, left + box->math_line[0], line_top, box->math_line[2], line_bottom - line_top, box->style->color);

	/* A sign drawn with a glyph: a stretched operator's or a root's. */
	if (box->math_glyph != NULL) {
		list_math_glyph(walk, box);
		return;
	}

	/*
	 * A root's sign ends where its line starts (read from the right, starts
	 * where its line ends), and reaches from the line to the content's bottom.
	 */
	if (box->math_surd == 0)
		return;
	sign_left = left + box->math_line[0] - box->math_surd;
	if (box->style->direction == CSS_DIRECTION_RTL)
		sign_left = left + box->math_line[0] + box->math_line[2];
	list_surd(walk, box, sign_left, line_top, top + box->height);
}

/*
 * Paints a root's sign: a polygon given in em, its two top corners at the
 * line's top and the others above the content's bottom (drawn shorter when
 * the sign is less than 1em tall), rasterized by pixel runs of rows.  Read
 * from the right, it is turned round.
 */
static void
list_surd(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit left,
	layout_unit line_top,
	layout_unit bottom)
{
	/* The corners, x from the sign's left and y up from its bottom, in em; a y of 1 stands for the line's top. */
	static const float shape[LIST_SURD_POINTS][2] = {
		{ 0.274f, 0.0f },
		{ 0.139f, 0.38f },
		{ 0.051f, 0.38f },
		{ 0.051f, 0.45f },
		{ 0.194f, 0.45f },
		{ 0.307f, 0.121f },
		{ 0.639f, 1.0f },
		{ 0.71f, 1.0f },
		{ 0.339f, 0.0f }
	};
	float points[LIST_SURD_POINTS][2];
	float crossings[LIST_SURD_LINES][LIST_SURD_POINTS];
	size_t counts[LIST_SURD_LINES];
	uint32_t color;
	uint32_t alpha;
	float em;
	float high;
	float low;
	float reach;
	float cover;
	float next;
	float height;
	size_t corner;
	int first;
	int last;
	int step;
	int rows;
	int row;
	int sample;
	int column;
	int columns_first;
	int columns_last;
	int start;
	int rtl;

	/* The size of the sign, and how far it reaches. */
	em = box->style->font_size;
	if (em > LIST_SURD_EM)
		em = LIST_SURD_EM;
	high = layout_to_px(line_top);
	low = layout_to_px(bottom);
	if (em <= 0.0f || low <= high)
		return;
	reach = low - high;
	if (reach > em)
		reach = em;

	/* The corners in pixels, x from the sign's left and y down the page. */
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	for (corner = 0; corner < LIST_SURD_POINTS; corner++) {
		points[corner][0] = shape[corner][0] * em;
		if (rtl)
			points[corner][0] = (LIST_SURD_WIDTH - shape[corner][0]) * em;
		points[corner][1] = low - shape[corner][1] * reach;
		if (shape[corner][1] == 1.0f)
			points[corner][1] = high;
	}

	/* The rows of pixels it is on, in bands when there are very many, and the columns it reaches. */
	first = (int)floorf(high);
	last = (int)ceilf(low);
	step = (last - first + LIST_SURD_BANDS - 1) / LIST_SURD_BANDS;
	if (step < 1)
		step = 1;
	columns_first = (int)floorf(LIST_SURD_LEAST * em);
	columns_last = (int)ceilf(LIST_SURD_WIDTH * em);
	if (rtl) {
		columns_first = 0;
		columns_last = (int)ceilf((LIST_SURD_WIDTH - LIST_SURD_LEAST) * em);
	}
	color = box->style->color;

	/* The runs of each band's pixels. */
	for (row = first; row < last && walk->error == 0; row += step) {
		/* Where the lines through the band cross the sign's edges. */
		for (sample = 0; sample < LIST_SURD_LINES; sample++) {
			height = (float)row + ((float)sample + 0.5f) * (float)step / (float)LIST_SURD_LINES;
			counts[sample] = list_surd_crossings(points, height, crossings[sample]);
		}

		/* The band is of the rows left when it is the last one. */
		rows = last - row;
		if (rows > step)
			rows = step;

		/* Each run of pixels of one coverage is one rectangle. */
		start = columns_first;
		cover = list_surd_cover(crossings, counts, columns_first);
		for (column = columns_first + 1; column <= columns_last; column++) {
			next = 0.0f;
			if (column < columns_last)
				next = list_surd_cover(crossings, counts, column);
			if (next == cover && column < columns_last)
				continue;

			/* A pixel the edges cut is as faint as it is little covered. */
			alpha = (uint32_t)((float)(color >> 24) * cover + 0.5f);
			list_rect(walk, left + start * LAYOUT_UNIT, row * LAYOUT_UNIT, (column - start) * LAYOUT_UNIT, rows * LAYOUT_UNIT,
			    (alpha << 24) | (color & 0x00ffffffU));
			start = column;
			cover = next;
		}
	}
}

/* Gives the places, in order, where a level line crosses the edges of a root's sign, and how many there are. */
static size_t
list_surd_crossings(
	float points[LIST_SURD_POINTS][2],
	float height,
	float *crossings)
{
	float crossing;
	size_t count;
	size_t corner;
	size_t next;
	size_t at;
	int above;
	int next_above;

	count = 0;
	for (corner = 0; corner < LIST_SURD_POINTS; corner++) {
		/* An edge is crossed when its ends are on the two sides of the line. */
		next = (corner + 1U) % LIST_SURD_POINTS;
		above = points[corner][1] <= height;
		next_above = points[next][1] <= height;
		if (above == next_above)
			continue;
		crossing = points[corner][0] +
		    (height - points[corner][1]) * (points[next][0] - points[corner][0]) / (points[next][1] - points[corner][1]);

		/* Kept in order. */
		for (at = count; at > 0U && crossings[at - 1U] > crossing; at--)
			crossings[at] = crossings[at - 1U];
		crossings[at] = crossing;
		count++;
	}

	/* The count of crossings. */
	return count;
}

/* Tells how much of the pixel at a column (from 0 to 1) a root's sign covers, by the crossings of the lines through the row. */
static float
list_surd_cover(
	float crossings[LIST_SURD_LINES][LIST_SURD_POINTS],
	const size_t *counts,
	int column)
{
	float cover;
	float from;
	float to;
	size_t at;
	int sample;

	cover = 0.0f;
	for (sample = 0; sample < LIST_SURD_LINES; sample++) {
		/* The sign is between each pair of crossings (the even-odd rule). */
		for (at = 0; at + 1U < counts[sample]; at += 2U) {
			from = fmaxf((float)column, crossings[sample][at]);
			to = fminf((float)column + 1.0f, crossings[sample][at + 1U]);
			if (to > from)
				cover += (to - from) / (float)LIST_SURD_LINES;
		}
	}

	/* No more than the whole pixel. */
	return fminf(cover, 1.0f);
}

/*
 * Returns a copy of a fieldset's box whose top edge runs through the middle of
 * its rendered legend, for the background, borders and shadows, and gives the
 * legend; returns the box itself, and no legend, for any other box.
 */
static const struct layout_box *
list_fieldset(
	const struct layout_box *box,
	struct layout_box *framed,
	const struct layout_box **legend)
{
	const struct layout_box *found;
	layout_unit height;
	layout_unit cut;

	/* Only a fieldset with a legend. */
	found = layout_rendered_legend(box);
	*legend = found;
	if (found == NULL)
		return box;

	/* A legend taller than the border has the border at its middle, in whole pixels. */
	height = found->border[CSS_TOP] + found->padding[CSS_TOP] + found->height + found->padding[CSS_BOTTOM] + found->border[CSS_BOTTOM];
	cut = layout_from_px(roundf(layout_to_px((height - box->border[CSS_TOP]) / 2)));
	if (cut <= 0)
		return box;

	/* The box without what is above that. */
	*framed = *box;
	framed->y += cut;
	framed->height -= cut;
	if (framed->height < 0)
		framed->height = 0;
	return framed;
}

/* Adds a fieldset's borders (rounded ones by their shape, else NULL) around the room its legend stands in: left of it, right of it and below it. */
static void
list_cut_borders(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *legend,
	const struct list_shape *rounded)
{
	struct list_area areas[3];
	struct list_shape whole;
	struct list_shape hole;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	size_t index;

	/* The border box, and the legend's in whole pixels so the parts meet without a seam. */
	list_border_shape(box, &whole);
	list_border_shape(legend, &hole);
	left = layout_from_px(roundf(layout_to_px(hole.x)));
	right = layout_from_px(roundf(layout_to_px(hole.x + hole.width)));
	top = whole.y + box->border[CSS_TOP];
	if (top < hole.y + hole.height)
		top = hole.y + hole.height;

	/* The parts around it. */
	areas[0] = (struct list_area){ .x = whole.x, .y = whole.y, .width = left - whole.x, .height = whole.height };
	areas[1] = (struct list_area){ .x = right, .y = whole.y, .width = whole.x + whole.width - right, .height = whole.height };
	areas[2] = (struct list_area){ .x = left, .y = top, .width = right - left, .height = whole.y + whole.height - top };
	for (index = 0; index < 3U; index++) {
		if (areas[index].width <= 0 || areas[index].height <= 0)
			continue;
		list_clip_rect(walk, &areas[index]);
		if (rounded != NULL)
			list_round_borders(walk, box, rounded);
		else
			list_borders(walk, box);
		list_unclip(walk);
	}
}

/* Adds a box's borders around its border box, each side in its style. */
static void
list_borders(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct list_edges edges;
	int side;
	int pointed;

	/* A table whose borders collapse: its cells paint the borders as resolved, the table none. */
	if (box->collapsed != NULL) {
		list_collapsed_borders(walk, box);
		return;
	}

	/* Four borders around an empty point meet diagonally instead of covering one another as bands. */
	pointed = list_point_borders(walk, box);
	if (pointed)
		return;

	/* The border box and its sides. */
	edges.x = box->x;
	edges.y = box->y;
	edges.width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	edges.height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	for (side = 0; side < 4; side++) {
		edges.side[side] = box->border[side];
		edges.style[side] = box->style->border_style[side];
		edges.color[side] = list_side_color(box, side);
	}
	list_edges(walk, &edges);
}

/*
 * Paints a box's border image in place of its borders; reports 0 when the box
 * has none or its image is not there to draw (the borders are drawn then).
 *
 * The image is cut into nine parts by its slice; the corners are drawn as
 * they are, the edges and the middle (the middle only with fill) are tiled
 * as border-image-repeat says.
 */
static int
list_border_image(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct css_border_image *style_image;
	const struct img_bitmap *image;
	struct list_border_part part;
	struct css_gradient scaled;
	size_t tiles;
	float outset[4];
	float slice[4];
	float width[4];
	float border_x;
	float border_y;
	float border_width;
	float border_height;
	float area_x;
	float area_y;
	float area_width;
	float area_height;
	float image_width;
	float image_height;
	float middle_width;
	float middle_height;
	float scale;
	float shrink;
	float scale_x;
	float scale_y;
	float zoom;
	float fit;
	float pixels_x;
	float pixels_y;
	int side;

	/* Only a box whose style names a border image. */
	style_image = box->style->border_image;
	if (style_image == NULL)
		return 0;

	/* The image: a gradient drawn at the border image area's size, or the decoded picture (not there yet: the borders). */
	border_x = (float)box->x;
	border_y = (float)box->y;
	border_width = (float)(box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]);
	border_height = (float)(box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);
	image = NULL;
	if (style_image->gradient == NULL) {
		if (style_image->image == NULL || box->border_image == NULL)
			return 0;
		image = box->border_image;
		if (img_natural_width(image) <= 0 || img_natural_height(image) <= 0)
			return 0;
	}

	/* The border image area: the border box grown by the outset. */
	for (side = 0; side < 4; side++)
		outset[side] = list_border_image_length(&style_image->outset[side], box->border[side], 0.0f, 0.0f);
	area_x = border_x - outset[CSS_LEFT];
	area_y = border_y - outset[CSS_TOP];
	area_width = border_width + outset[CSS_LEFT] + outset[CSS_RIGHT];
	area_height = border_height + outset[CSS_TOP] + outset[CSS_BOTTOM];
	if (!(area_width > 0.0f) || !(area_height > 0.0f))
		return 1;
	if (!(area_width <= LIST_BORDER_IMAGE_REACH) || !(area_height <= LIST_BORDER_IMAGE_REACH))
		return 1;

	/* The zoom, which makes an image's CSS pixel more than one of the page's. */
	zoom = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;

	/*
	 * A gradient is drawn once, over the whole area; a large area in a smaller
	 * bitmap (its lengths scaled with it), stretched over the area.
	 */
	pixels_x = 1.0f;
	pixels_y = 1.0f;
	if (style_image->gradient != NULL) {
		fit = list_fit(area_width / (float)LAYOUT_UNIT, area_height / (float)LAYOUT_UNIT, LIST_BORDER_GRADIENT_SIDE, LIST_BORDER_GRADIENT_PIXELS);
		if (fit < 1.0f) {
			paint_gradient_scale(style_image->gradient, fit, &scaled);
			image = list_gradient(walk, &scaled, (layout_unit)(area_width * fit), (layout_unit)(area_height * fit), 0);
		} else
			image = list_gradient(walk, style_image->gradient, (layout_unit)area_width, (layout_unit)area_height, 0);
		if (image == NULL)
			return walk->error != 0;

		/* The bitmap's pixels in a CSS pixel of the gradient (the area's size, unzoomed). */
		pixels_x = (float)image->width * zoom * (float)LAYOUT_UNIT / area_width;
		pixels_y = (float)image->height * zoom * (float)LAYOUT_UNIT / area_height;
	}

	/*
	 * The image's size in its own pixels: a vector picture with no size of
	 * its own, or only a ratio or one side, takes it from the border image
	 * area (CSS Images 3's default sizing).
	 */
	image_width = (float)img_natural_width(image);
	image_height = (float)img_natural_height(image);
	if (style_image->gradient != NULL) {
		image_width = (float)image->width;
		image_height = (float)image->height;
	}
	memset(&part, 0, sizeof(part));
	if (style_image->gradient == NULL && image->vector && (image->no_ratio || image->view_ratio > 0.0f)) {
		list_border_image_concrete(image, area_width / (float)LAYOUT_UNIT / zoom, area_height / (float)LAYOUT_UNIT / zoom,
		    &image_width, &image_height);
		part.drawn_whole = 1;
	}
	part.image_width = image_width;
	part.image_height = image_height;

	/*
	 * The slice: numbers are the image's pixels (a gradient's CSS pixels, in
	 * its bitmap's), percentages a part of its size, neither more than the image.
	 */
	for (side = 0; side < 4; side++) {
		scale = side == CSS_TOP || side == CSS_BOTTOM ? image_height : image_width;
		slice[side] = style_image->slice[side].value;
		if (style_image->slice[side].unit == CSS_UNIT_PERCENT)
			slice[side] = slice[side] / 100.0f * scale;
		else
			slice[side] *= side == CSS_TOP || side == CSS_BOTTOM ? pixels_y : pixels_x;
		if (slice[side] > scale)
			slice[side] = scale;
		if (slice[side] < 0.0f)
			slice[side] = 0.0f;
	}
	middle_width = image_width - slice[CSS_LEFT] - slice[CSS_RIGHT];
	middle_height = image_height - slice[CSS_TOP] - slice[CSS_BOTTOM];
	if (middle_width < 0.0f)
		middle_width = 0.0f;
	if (middle_height < 0.0f)
		middle_height = 0.0f;

	/* The width of each edge: auto is the slice's own size. */
	if (style_image->density > 0.0f)
		zoom /= style_image->density;
	for (side = 0; side < 4; side++) {
		scale = (float)layout_from_px(slice[side] / (side == CSS_TOP || side == CSS_BOTTOM ? pixels_y : pixels_x) * zoom);
		width[side] = list_border_image_length(&style_image->width[side], box->border[side],
		    side == CSS_TOP || side == CSS_BOTTOM ? area_height : area_width, scale);
	}

	/* Widths that do not fit into the area shrink together. */
	shrink = 1.0f;
	if (width[CSS_LEFT] + width[CSS_RIGHT] > area_width)
		shrink = area_width / (width[CSS_LEFT] + width[CSS_RIGHT]);
	if (width[CSS_TOP] + width[CSS_BOTTOM] > area_height && area_height / (width[CSS_TOP] + width[CSS_BOTTOM]) < shrink)
		shrink = area_height / (width[CSS_TOP] + width[CSS_BOTTOM]);
	if (shrink < 1.0f) {
		for (side = 0; side < 4; side++)
			width[side] *= shrink;
	}

	/* The four corners, each as it is; the tiles of all nine parts count against one limit. */
	tiles = 0;
	for (side = 0; side < 4; side++) {
		part.x = side == 0 || side == 3 ? area_x : area_x + area_width - width[CSS_RIGHT];
		part.y = side < 2 ? area_y : area_y + area_height - width[CSS_BOTTOM];
		part.width = side == 0 || side == 3 ? width[CSS_LEFT] : width[CSS_RIGHT];
		part.height = side < 2 ? width[CSS_TOP] : width[CSS_BOTTOM];
		part.source_x = side == 0 || side == 3 ? 0.0f : image_width - slice[CSS_RIGHT];
		part.source_y = side < 2 ? 0.0f : image_height - slice[CSS_BOTTOM];
		part.source_width = side == 0 || side == 3 ? slice[CSS_LEFT] : slice[CSS_RIGHT];
		part.source_height = side < 2 ? slice[CSS_TOP] : slice[CSS_BOTTOM];
		list_border_image_part(walk, box, image, &part, CSS_BORDER_IMAGE_STRETCH, CSS_BORDER_IMAGE_STRETCH, part.width, part.height, &tiles);
	}

	/* The top and bottom edges, tiled along the horizontal axis at the edge's height. */
	for (side = 0; side < 2; side++) {
		part.x = area_x + width[CSS_LEFT];
		part.y = side == 0 ? area_y : area_y + area_height - width[CSS_BOTTOM];
		part.width = area_width - width[CSS_LEFT] - width[CSS_RIGHT];
		part.height = side == 0 ? width[CSS_TOP] : width[CSS_BOTTOM];
		part.source_x = slice[CSS_LEFT];
		part.source_y = side == 0 ? 0.0f : image_height - slice[CSS_BOTTOM];
		part.source_width = middle_width;
		part.source_height = side == 0 ? slice[CSS_TOP] : slice[CSS_BOTTOM];
		if (part.source_height > 0.0f)
			list_border_image_part(walk, box, image, &part, style_image->repeat[0], CSS_BORDER_IMAGE_STRETCH,
			    part.source_width * part.height / part.source_height, part.height, &tiles);
	}

	/* The left and right edges, tiled along the vertical axis at the edge's width. */
	for (side = 0; side < 2; side++) {
		part.x = side == 0 ? area_x : area_x + area_width - width[CSS_RIGHT];
		part.y = area_y + width[CSS_TOP];
		part.width = side == 0 ? width[CSS_LEFT] : width[CSS_RIGHT];
		part.height = area_height - width[CSS_TOP] - width[CSS_BOTTOM];
		part.source_x = side == 0 ? 0.0f : image_width - slice[CSS_RIGHT];
		part.source_y = slice[CSS_TOP];
		part.source_width = side == 0 ? slice[CSS_LEFT] : slice[CSS_RIGHT];
		part.source_height = middle_height;
		if (part.source_width > 0.0f)
			list_border_image_part(walk, box, image, &part, CSS_BORDER_IMAGE_STRETCH, style_image->repeat[1],
			    part.width, part.source_height * part.width / part.source_width, &tiles);
	}

	/*
	 * The middle, only with fill, scaled as the edges around it are (the top's and the left's, or the bottom's and
	 * the right's); without such an edge it keeps its own size.
	 */
	if (style_image->fill != 0 && middle_width > 0.0f && middle_height > 0.0f) {
		part.x = area_x + width[CSS_LEFT];
		part.y = area_y + width[CSS_TOP];
		part.width = area_width - width[CSS_LEFT] - width[CSS_RIGHT];
		part.height = area_height - width[CSS_TOP] - width[CSS_BOTTOM];
		part.source_x = slice[CSS_LEFT];
		part.source_y = slice[CSS_TOP];
		part.source_width = middle_width;
		part.source_height = middle_height;
		scale_x = (float)layout_from_px(middle_width / pixels_x * zoom);
		if (slice[CSS_TOP] > 0.0f && width[CSS_TOP] > 0.0f)
			scale_x = middle_width * width[CSS_TOP] / slice[CSS_TOP];
		else if (slice[CSS_BOTTOM] > 0.0f && width[CSS_BOTTOM] > 0.0f)
			scale_x = middle_width * width[CSS_BOTTOM] / slice[CSS_BOTTOM];
		scale_y = (float)layout_from_px(middle_height / pixels_y * zoom);
		if (slice[CSS_LEFT] > 0.0f && width[CSS_LEFT] > 0.0f)
			scale_y = middle_height * width[CSS_LEFT] / slice[CSS_LEFT];
		else if (slice[CSS_RIGHT] > 0.0f && width[CSS_RIGHT] > 0.0f)
			scale_y = middle_height * width[CSS_RIGHT] / slice[CSS_RIGHT];
		list_border_image_part(walk, box, image, &part, style_image->repeat[0], style_image->repeat[1], scale_x, scale_y, &tiles);
	}

	/* The border image took the place of the borders. */
	return 1;
}

/*
 * Gives a vector picture with a side of no size the size a border image area
 * (CSS pixels) gives it: a ratio fits the area as contain does, and a side
 * with no size is the area's.
 */
static void
list_border_image_concrete(
	const struct img_bitmap *image,
	float area_width,
	float area_height,
	float *width,
	float *height)
{
	int missing;

	/* Only a ratio: the largest size of that ratio inside the area. */
	if (image->view_ratio > 0.0f) {
		*width = area_width;
		*height = area_width / image->view_ratio;
		if (*height > area_height) {
			*height = area_height;
			*width = area_height * image->view_ratio;
		}
		return;
	}

	/* Each side its own where it has one, else the area's. */
	missing = image->missing_sides;
	if ((missing & IMG_NO_WIDTH) != 0)
		*width = area_width;
	if ((missing & IMG_NO_HEIGHT) != 0)
		*height = area_height;
}

/* Resolves a border image width or outset to layout units: a number times the border's width, pixels, a part of the whole, or the automatic size. */
static float
list_border_image_length(
	const struct css_length *length,
	layout_unit border,
	float whole,
	float automatic)
{
	/* A multiple of the border's own width. */
	if (length->unit == CSS_UNIT_NUMBER)
		return length->value * (float)border;

	/* A part of the border image area: a percentage with the pixels a calc() adds, or a kept min(), max() or clamp(). */
	if (css_length_relative(length))
		return (float)layout_length_percent((layout_unit)whole, length);

	/* A calculation whose percentages are of that area. */
	if (css_length_relative(length))
		return (float)layout_length_percent((layout_unit)whole, length);

	/* The image's own size. */
	if (length->unit == CSS_UNIT_AUTO)
		return automatic;

	/* Pixels. */
	return (float)layout_from_px(length->value);
}

/*
 * Lays tiles of one length along an axis of an area of one length: where the
 * first starts, the step to the next, how long each is and how many there are.
 * A tile that cannot be laid (no length to repeat) gives no tile.
 */
static void
list_border_image_axis(
	int mode,
	float length,
	float tile,
	float *first,
	float *step,
	float *size,
	size_t *count)
{
	float gap;
	float rounds;

	/* Stretch: one tile over the whole length. */
	*first = 0.0f;
	*step = length;
	*size = length;
	*count = 1;
	if (mode == CSS_BORDER_IMAGE_STRETCH)
		return;

	/* The other modes need a tile of some length. */
	*count = 0;
	if (tile <= 0.0f || length <= 0.0f)
		return;
	*size = tile;
	*step = tile;
	if (mode == CSS_BORDER_IMAGE_REPEAT) {
		/* Centered, and repeated out to both ends. */
		*first = (length - tile) / 2.0f;
		if (*first > 0.0f)
			*first -= ceilf(*first / tile) * tile;
		rounds = ceilf((length - *first) / tile);
	} else if (mode == CSS_BORDER_IMAGE_ROUND) {
		/* Scaled so that a whole number of them fill the length. */
		rounds = floorf(length / tile + 0.5f);
		if (rounds < 1.0f)
			rounds = 1.0f;
		*size = length / rounds;
		*step = *size;
	} else {
		/* Space: as many whole tiles as fit, with equal gaps between and around them. */
		rounds = floorf(length / tile);
		if (rounds < 1.0f)
			return;
		gap = (length - rounds * tile) / (rounds + 1.0f);
		*first = gap;
		*step = tile + gap;
	}

	/* No more than a page needs (nor a count from a NaN). */
	if (!(rounds <= (float)LIST_TILES_MAX))
		rounds = (float)LIST_TILES_MAX;
	*count = (size_t)rounds;
}

/*
 * Draws one of the nine parts: its tiles of the given natural size, each
 * showing the part of the image, while the box's count of tiles is under
 * the limit.
 */
static void
list_border_image_part(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct img_bitmap *image,
	const struct list_border_part *part,
	int mode_x,
	int mode_y,
	float tile_width,
	float tile_height,
	size_t *tiles)
{
	float first_x;
	float first_y;
	float step_x;
	float step_y;
	float size_x;
	float size_y;
	size_t count_x;
	size_t count_y;
	size_t across;
	size_t down;
	float x;
	float y;
	float right;
	float bottom;

	/* Nothing to show from an empty part of the image or in an empty area. */
	if (!(part->width > 0.0f) || !(part->height > 0.0f))
		return;
	if (!(part->source_width > 0.0f) || !(part->source_height > 0.0f))
		return;

	/* The tiles along each axis. */
	list_border_image_axis(mode_x, part->width, tile_width, &first_x, &step_x, &size_x, &count_x);
	list_border_image_axis(mode_y, part->height, tile_height, &first_y, &step_y, &size_y, &count_y);

	/*
	 * Each tile, up to a number no page needs in a box.  Where tiles touch,
	 * the far edge of one is the near edge of the next, worked out alike,
	 * so that the two meet on the same pixel.
	 */
	for (down = 0; down < count_y && *tiles < LIST_TILES_MAX; down++) {
		y = part->y + first_y + (float)down * step_y;
		bottom = step_y == size_y ? part->y + first_y + (float)(down + 1) * step_y : y + size_y;
		for (across = 0; across < count_x && *tiles < LIST_TILES_MAX; across++) {
			x = part->x + first_x + (float)across * step_x;
			right = step_x == size_x ? part->x + first_x + (float)(across + 1) * step_x : x + size_x;
			list_border_image_tile(walk, box, image, part, x, y, right, bottom);
			(*tiles)++;
		}
	}
}

/*
 * Draws one tile: the part's slice of the image stretched over the tile,
 * the image's other texels never sampled.  A tile that reaches out of the
 * part's area is cut to the area, on whole pixels as the renderers place
 * an image.  A tile out of the reach of layout units is not drawn.
 */
static void
list_border_image_tile(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct img_bitmap *image,
	const struct list_border_part *part,
	float x,
	float y,
	float right,
	float bottom)
{
	const struct img_bitmap *drawn;
	struct paint_item item;
	struct list_area cut;
	float pixel_width;
	float pixel_height;
	float texels_x;
	float texels_y;
	float round;
	float fit;
	int clipped;
	int error;

	/* Only what layout units hold (a NaN fails the tests too), and a tile with some of it inside the part's area. */
	if (!(x >= -LIST_BORDER_IMAGE_REACH && right <= LIST_BORDER_IMAGE_REACH && y >= -LIST_BORDER_IMAGE_REACH &&
	    bottom <= LIST_BORDER_IMAGE_REACH))
		return;
	if (right <= part->x || x >= part->x + part->width || bottom <= part->y || y >= part->y + part->height)
		return;

	/*
	 * A vector picture is drawn again at the size its whole is shown at (no
	 * larger than the page keeps a drawing at); a picture's natural pixels
	 * are its bitmap's.
	 */
	drawn = image;
	pixel_width = part->image_width * (right - x) / part->source_width / (float)LAYOUT_UNIT;
	pixel_height = part->image_height * (bottom - y) / part->source_height / (float)LAYOUT_UNIT;

	/* One given a concrete size draws its content at that size, which the tile then stretches. */
	if (part->drawn_whole) {
		pixel_width = part->image_width;
		pixel_height = part->image_height;
	}
	if (image->vector && walk->source != NULL && walk->source->image_variant != NULL && isfinite(pixel_width) &&
	    isfinite(pixel_height) && pixel_width >= 1.0f && pixel_height >= 1.0f) {
		/* A size made smaller to fit is rounded down, so the drawing stays within the limit. */
		fit = list_fit(pixel_width, pixel_height, LIST_VECTOR_SIDE, LIST_VECTOR_PIXELS);
		round = fit < 1.0f ? 0.0f : 0.5f;
		drawn = walk->source->image_variant(walk->source->image_context, box, image, list_fit_side(pixel_width * fit + round),
		    list_fit_side(pixel_height * fit + round), 1.0f);
	}
	if (drawn == NULL || drawn->width <= 0 || drawn->height <= 0)
		return;

	/* The slice in the drawn bitmap's texels. */
	memset(&item, 0, sizeof(item));
	texels_x = (float)drawn->width / part->image_width;
	texels_y = (float)drawn->height / part->image_height;
	list_border_image_texels(part->source_x * texels_x, (part->source_x + part->source_width) * texels_x, drawn->width,
	    &item.texel_x, &item.texel_width);
	list_border_image_texels(part->source_y * texels_y, (part->source_y + part->source_height) * texels_y, drawn->height,
	    &item.texel_y, &item.texel_height);
	if (item.texel_width <= 0 || item.texel_height <= 0)
		return;

	/* The tile's rectangle, whose edges are the edges of the tiles it touches. */
	item.kind = PAINT_IMAGE;
	item.color = 0xff000000U;
	item.x = (layout_unit)floorf(x + 0.5f);
	item.y = (layout_unit)floorf(y + 0.5f);
	item.width = (layout_unit)floorf(right + 0.5f) - item.x;
	item.height = (layout_unit)floorf(bottom + 0.5f) - item.y;
	item.image = drawn;
	item.nearest = list_image_nearest(box);
	if (item.width <= 0 || item.height <= 0)
		return;

	/* A tile that reaches out of the part's area is cut to it. */
	clipped = x < part->x || y < part->y || right > part->x + part->width || bottom > part->y + part->height;
	if (clipped) {
		cut.x = list_border_image_snap(part->x);
		cut.y = list_border_image_snap(part->y);
		cut.width = list_border_image_snap(part->x + part->width) - cut.x;
		cut.height = list_border_image_snap(part->y + part->height) - cut.y;
		if (cut.width <= 0 || cut.height <= 0)
			return;
		list_clip_rect(walk, &cut);
	}
	if (walk->error == 0) {
		error = wb_vector_push(&walk->list->items, &item);
		if (error != 0)
			walk->error = error;
	}
	if (clipped)
		list_unclip(walk);
}

/*
 * Puts a slice's span of texels, from start to end, on whole texels inside
 * it: a texel the slice's edge cuts through (a vector picture drawn at a
 * size between its pixels mixes the colors on both sides of the edge in
 * it) is left out, unless the span is less than one whole texel, which
 * then takes the texel under its middle.  Gives none (width 0) for a span
 * outside the bitmap's count of texels.
 */
static void
list_border_image_texels(
	float start,
	float end,
	int count,
	int *first,
	int *width)
{
	float low;
	float high;

	/* Whole texels inside, give or take what single precision loses. */
	low = ceilf(start - LIST_BORDER_IMAGE_SLACK);
	high = floorf(end + LIST_BORDER_IMAGE_SLACK);
	if (high <= low) {
		low = floorf((start + end) / 2.0f);
		high = low + 1.0f;
	}
	if (low < 0.0f)
		low = 0.0f;
	if (high > (float)count)
		high = (float)count;
	*first = 0;
	*width = 0;
	if (!(high > low))
		return;
	*first = (int)low;
	*width = (int)high - *first;
}

/* A place in layout units on the whole pixel the renderers put an image's edge at. */
static layout_unit
list_border_image_snap(
	float value)
{
	return layout_from_px(floorf(layout_to_px((layout_unit)floorf(value + 0.5f)) + 0.5f));
}

/*
 * The factor, at most 1, that brings a size in pixels within a largest side
 * and a largest count of pixels, its shape kept.
 */
static float
list_fit(
	float width,
	float height,
	float side,
	float pixels)
{
	float fit;
	float other;

	/* The side, then the count. */
	fit = 1.0f;
	if (width > side)
		fit = side / width;
	if (height * fit > side)
		fit = side / height;
	if (width * fit * height * fit > pixels) {
		other = sqrtf(pixels / (width * height));
		if (other < fit)
			fit = other;
	}
	return fit;
}

/* The pixels of a fitted side: whole, and at least one. */
static int
list_fit_side(
	float pixels)
{
	/* Less than a pixel is one; more is cut to the whole pixels under it. */
	if (pixels < 1.0f)
		return 1;
	return (int)pixels;
}

/*
 * Paints borders whose padding box is a point as four triangles, one
 * pixel row at a time.  This is the CSS border construction used for
 * arrows and other generated shapes; ordinary boxes use the rectangular
 * fast path above.
 */
static int
list_point_borders(
	struct list_walk *walk,
	const struct layout_box *box)
{
	layout_unit width;
	layout_unit height;
	layout_unit row;
	layout_unit row_height;
	layout_unit step;
	layout_unit left;
	layout_unit right;
	layout_unit distance;
	layout_unit span;
	uint32_t middle;

	/* Only a zero-sized padding box has all four border edges meet at one point. */
	if (box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] != 0)
		return 0;
	if (box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] != 0)
		return 0;

	/* Its outer dimensions; an entirely empty border needs no special painting. */
	width = box->border[CSS_LEFT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->border[CSS_BOTTOM];
	if (width <= 0 || height <= 0)
		return 0;

	/* Each row is split at the diagonals from the outer corners to the padding point. */
	step = list_corner_step(height);
	for (row = 0; row < height; row += step) {
		row_height = step;
		if (row + row_height > height)
			row_height = height - row;

		/* Above the point the top border narrows; below it the bottom border widens. */
		if (row < box->border[CSS_TOP]) {
			distance = row;
			span = box->border[CSS_TOP];
			left = (layout_unit)((int64_t)box->border[CSS_LEFT] * distance / span);
			right = width - (layout_unit)((int64_t)box->border[CSS_RIGHT] * distance / span);
			middle = box->style->border_color[CSS_TOP];
		} else {
			distance = row - box->border[CSS_TOP];
			span = box->border[CSS_BOTTOM];
			left = box->border[CSS_LEFT] - (layout_unit)((int64_t)box->border[CSS_LEFT] * distance / span);
			right = box->border[CSS_LEFT] + (layout_unit)((int64_t)box->border[CSS_RIGHT] * distance / span);
			middle = box->style->border_color[CSS_BOTTOM];
		}

		/* The left, vertical, and right triangles partition the row without overlap. */
		list_rect(walk, box->x, box->y + row, left, row_height, box->style->border_color[CSS_LEFT]);
		list_rect(walk, box->x + left, box->y + row, right - left, row_height, middle);
		list_rect(walk, box->x + right, box->y + row, width - right, row_height, box->style->border_color[CSS_RIGHT]);
	}

	/* The point-border path painted the box. */
	return 1;
}

/*
 * Adds one fragment of a block's line: an inline block paints itself where
 * the line put it, faded by the inline boxes around it; text and replaced
 * boxes stand on the line's baseline.
 */
static void
list_line_fragment(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	layout_unit left,
	layout_unit top)
{
	layout_unit x;
	layout_unit y;
	size_t first;
	float opacity;
	int vertical;
	int drawn;
	int combined;

	/* An inline block paints itself where the line put it, faded by the inline boxes around it. */
	if (fragment->box->atomic) {
		opacity = list_inline_opacity(walk, fragment->box);
		if (opacity <= LIST_OPACITY_NONE)
			return;
		first = walk->list->items.count;
		list_box(walk, fragment->box, layer, depth);
		if (opacity < 1.0f)
			list_fade(walk, first, opacity);
		return;
	}

	/* Text and replaced boxes. */
	if (box->vertical_inline == 2) {
		/* sideways-lr: the glyphs turn counterclockwise and the line runs up from the content box's bottom. */
		x = list_pen_add(list_pen_add(left, line->y), list_pen_add(line->baseline, fragment->shift));
		y = list_pen_sub(list_pen_sub(list_pen_add(top, box->height), line->left), fragment->x);
		vertical = 2;
	} else if (box->vertical_inline) {
		x = list_pen_sub(list_pen_sub(list_pen_add(list_pen_add(left, line->y), line->height), line->baseline), fragment->shift);
		y = list_pen_add(list_pen_add(top, line->left), fragment->x);
		vertical = 1;
	} else {
		x = list_pen_add(list_pen_add(left, line->left), fragment->x);
		y = list_pen_add(list_pen_add(top, line->y), list_pen_add(line->baseline, fragment->shift));
		vertical = 0;
	}

	/* An outside marker stands past the list item's own edge, not that of the block that holds the line. */
	if (box->marker_length != 0 && fragment->text == box->marker && !box->style->list_style_inside) {
		if (vertical == 0)
			x = list_pen_add(x, list_marker_edge(box, vertical));
		else
			y = list_pen_add(y, list_marker_edge(box, vertical));
	}

	/* A marker's picture stands for its characters. */
	if (box->marker_picture_width != 0 && fragment->text == box->marker) {
		list_marker_picture(walk, box, x, y, vertical);
		return;
	}

	/* So does the shape of a bullet or a triangle. */
	if (box->marker_length != 0 && fragment->text == box->marker) {
		drawn = list_marker_symbol(walk, box, fragment, x, y, vertical);
		if (drawn)
			return;
	}

	/* Text combined upright stands side by side across the vertical line. */
	combined = 0;
	if (vertical == 1 && fragment->text != NULL && fragment->edge == 0)
		combined = layout_combines(fragment->box);
	if (combined) {
		list_combined(walk, fragment, x, y);
		return;
	}
	list_fragment(walk, fragment, x, y, vertical);
}

/*
 * Draws a fragment combined upright: its characters set side by side as on a
 * horizontal line, in the middle of the vertical line's band (x is the line's
 * baseline, y where the fragment starts along the line), and narrowed to the
 * width they are shown in when they are wider.
 * https://drafts.csswg.org/css-writing-modes-4/#text-combine-upright
 */
static void
list_combined(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit x,
	layout_unit y)
{
	struct layout_fragment copy;
	struct paint_item group;
	struct paint_item end;
	layout_unit natural;
	layout_unit shown;
	layout_unit middle;
	layout_unit left;
	layout_unit base;
	size_t start;
	int narrowed;
	int error;

	/* How wide the characters are, and how wide they show. */
	error = layout_combined_width(walk->text, fragment, &natural, &shown);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/* The line's middle across is the font's own, its ascent toward the right; the em's middle along it holds the baseline alike. */
	middle = list_pen_add(x, (fragment->ascent - fragment->descent) / 2);
	left = list_pen_sub(middle, shown / 2);
	base = list_pen_add(y, list_pen_add(fragment->width / 2, (fragment->ascent - fragment->descent) / 2));

	/* A copy with no decoration lines: they are not drawn along a horizontal text in a vertical line. */
	copy = *fragment;
	copy.underline = 0;
	copy.width = natural;

	/* Characters wider than the room are narrowed by a group about their left end. */
	narrowed = natural > shown;
	start = walk->list->items.count;
	if (narrowed) {
		memset(&group, 0, sizeof(group));
		group.kind = PAINT_GROUP;
		group.x = left;
		group.y = base;
		group.transformed = 1;
		group.map[0] = (float)shown / (float)natural;
		group.map[3] = 1.0f;
		group.map_x = left;
		group.map_y = base;
		group.magnify = 1.0f;
		error = wb_vector_push(&walk->list->items, &group);
		if (error != 0) {
			walk->error = error;
			return;
		}
	}
	list_fragment(walk, &copy, left, base, 0);
	if (!narrowed || walk->error != 0)
		return;

	/* The group is fitted to what it holds, and ends. */
	list_group_fit(walk, start, walk->list->items.count);
	memset(&end, 0, sizeof(end));
	end.kind = PAINT_GROUP_END;
	error = wb_vector_push(&walk->list->items, &end);
	if (error != 0)
		walk->error = error;
}

/*
 * Finds how much of a text fragment fits a room: the longest front part
 * that is no wider, as a number of UTF-16 units and a width, cut between
 * grapheme clusters (a character with its marks, a flag's pair of regional
 * indicators, a joined emoji sequence, a Hangul syllable's jamo).  The
 * width is measured as list_fragment sets the pen.  When none fits, a front
 * part of one character is taken if least is set.
 */
static int
list_fit_prefix(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit room,
	int least,
	size_t *units,
	layout_unit *width)
{
	struct text_glyph glyph;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	layout_unit whole;
	layout_unit cluster;
	layout_unit advance;
	layout_unit letter;
	layout_unit after;
	layout_unit word;
	uint32_t code_point;
	size_t offset;
	size_t end;
	size_t base;
	int more;
	int error;

	/* Takes the glyphs one cluster at a time. */
	letter = layout_letter_spacing(fragment->box->style);
	word = layout_word_spacing(fragment->box->style);
	offset = 0;
	whole = 0;
	base = layout_fragment_shape(&shape, walk->text, fragment);
	more = text_shape_next(&shape, &shaped);
	while (offset < fragment->length) {
		/* The cluster: a character and the ones that continue it, and the letter-spacing after it. */
		end = text_cluster_end(fragment->text, fragment->length, offset);
		after = 0;
		if (letter != 0) {
			(void)wb_utf16_decode(fragment->text + offset, fragment->length - offset, &code_point);
			after = layout_letter_after(letter, code_point);
		}
		cluster = list_pen_clamp(after);

		/* Its glyphs; a ligature is the whole of the characters it covers. */
		for (;
		     more > 0 && shaped.offset - base < end;
		     more = text_shape_next(&shape, &shaped)) {
			if (end < shaped.offset - base + shaped.units)
				end = shaped.offset - base + shaped.units;

			/* A preserved tab is a fragment of its own, as wide as the line made it, its spacing included. */
			if (shaped.code_point == 0x09U && fragment->length == shaped.units) {
				cluster = list_pen_clamp(fragment->width);
				continue;
			}
			error = text_shaped_glyph(&shape, &shaped, &glyph);
			if (error != 0)
				return error;
			advance = layout_glyph_advance(walk->text, fragment->box, &fragment->font, shaped.code_point, &glyph);
			if (shaped.code_point == 0x09U) {
				error = text_glyph(walk->text, &fragment->font, 0x20U, 0, &glyph);
				if (error != 0)
					return error;
				advance = list_pen_clamp((int64_t)layout_glyph_advance(walk->text, fragment->box, &fragment->font, 0x20U, &glyph) * (int64_t)LIST_TAB_SPACES);
			}
			cluster = list_pen_add(cluster, advance);
			if (layout_word_separator(shaped.code_point))
				cluster = list_pen_add(cluster, word);
		}

		/* A cluster that does not fit ends the front part (the first one is taken only when least asks). */
		if ((int64_t)whole + (int64_t)cluster > (int64_t)room && (offset != 0 || !least))
			break;
		whole = list_pen_add(whole, cluster);
		offset = end;

		/* Only the first cluster may be taken past the room. */
		if (whole > room)
			break;
	}

	/* Reports the front part. */
	*units = offset;
	*width = whole;
	return 0;
}

/* The ellipsis character, as the text of a fragment. */
static const uint16_t list_ellipsis[1] = { 0x2026U };

/*
 * Adds the text of a line that runs past the end edge of a block with
 * text-overflow: ellipsis: what fits before the room for the ellipsis, the
 * front of the text that is cut by it, and the ellipsis in the block's own
 * font and colour.  The first character or inline block of the line stays
 * (and is clipped) when nothing else fits.
 */
static void
list_line_ellipsis(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	const struct layout_line *line,
	layout_unit left,
	layout_unit top)
{
	const struct layout_fragment *fragment;
	struct layout_fragment cut;
	layout_unit limit;
	layout_unit end;
	layout_unit width;
	size_t item;
	size_t units;
	int any;
	int crossed;
	int error;

	/* A line that ends at its left is painted from its right, the ellipsis left of what is painted. */
	if (line->ellipsis == LAYOUT_ELLIPSIS_LEFT) {
		end = list_ellipsis_from_right(walk, box, layer, depth, line, left, top) - line->ellipsis_width;
		if (walk->error != 0)
			return;
		list_ellipsis_mark(walk, box, line, left + line->left + end, top + line->y + line->baseline);
		return;
	}

	/* The ellipsis stands where the content ends, and the content stops where it would no longer leave room for it. */
	limit = line->ellipsis_edge - line->ellipsis_width;
	end = 0;
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];
		if (box->marker_length != 0 && fragment->text == box->marker)
			continue;
		end = fragment->x;
		break;
	}
	any = 0;
	crossed = 0;

	/* The fragments in order: the ones that fit, the one that is cut, and none after it. */
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];
		if (list_vt_inline_left_out(walk, fragment->box, box))
			continue;

		/* A list item's marker hangs outside the line's content. */
		if (box->marker_length != 0 && fragment->text == box->marker) {
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			continue;
		}
		if (crossed)
			continue;

		/* What ends before the room for the ellipsis is painted whole. */
		if (fragment->x + fragment->width <= limit) {
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			end = fragment->x + fragment->width;
			if (!fragment->edge)
				any = 1;
			continue;
		}

		/* The first that does not: text keeps its front part. */
		crossed = 1;
		if (!fragment->box->atomic && fragment->box->kind == LAYOUT_TEXT && fragment->edge == 0) {
			error = list_fit_prefix(walk, fragment, limit - fragment->x, !any, &units, &width);
			if (error != 0) {
				walk->error = error;
				return;
			}
			if (units != 0) {
				cut = *fragment;
				cut.length = units;
				cut.width = width;
				cut.hyphen = 0;
				list_line_fragment(walk, box, layer, depth, line, &cut, left, top);
				end = fragment->x + width;
				any = 1;
			}
		} else if ((fragment->box->atomic || fragment->box->kind == LAYOUT_REPLACED) && !any) {
			/* An inline block or image that starts the line is kept whole (the block's clip cuts it). */
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			end = fragment->x + fragment->width;
			any = 1;
		}
	}

	/* The ellipsis, after what is painted. */
	list_ellipsis_mark(walk, box, line, left + line->left + end, top + line->y + line->baseline);
}

/*
 * Adds the text of a right-to-left line that ends with an ellipsis at its
 * left: the pieces from the right that stay clear of the room for it, and
 * the front (the right side) of the right-to-left text that is cut by it.
 * Left-to-right text or an inline block that is cut is painted, whole, only
 * when nothing else is.  Returns where what is painted starts, in the line's
 * coordinates.
 */
static layout_unit
list_ellipsis_from_right(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	const struct layout_line *line,
	layout_unit left,
	layout_unit top)
{
	const struct layout_fragment *fragment;
	struct layout_fragment cut;
	layout_unit limit;
	layout_unit start;
	layout_unit width;
	size_t item;
	size_t units;
	int any;
	int crossed;
	int error;

	/* The content stops where it would no longer leave room for the ellipsis at its left. */
	limit = line->ellipsis_edge + line->ellipsis_width;

	/* With nothing painted the ellipsis stands at the right end of the content. */
	start = 0;
	for (item = line->fragment_count; item > 0; item--) {
		fragment = &line->fragments[item - 1U];
		if (box->marker_length != 0 && fragment->text == box->marker)
			continue;
		start = fragment->x + fragment->width;
		break;
	}
	any = 0;
	crossed = 0;

	/* The fragments from the right: the ones that fit, the one that is cut, and none after it. */
	for (item = line->fragment_count; item > 0; item--) {
		fragment = &line->fragments[item - 1U];
		if (list_vt_inline_left_out(walk, fragment->box, box))
			continue;

		/* A list item's marker hangs outside the line's content. */
		if (box->marker_length != 0 && fragment->text == box->marker) {
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			continue;
		}
		if (crossed)
			continue;

		/* What starts after the room for the ellipsis is painted whole. */
		if (fragment->x >= limit) {
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			start = fragment->x;
			if (!fragment->edge)
				any = 1;
			continue;
		}

		/* The first that does not: right-to-left text keeps its front part, at its right. */
		crossed = 1;
		if (!fragment->box->atomic && fragment->box->kind == LAYOUT_TEXT && fragment->edge == 0 && (fragment->level & 1) != 0) {
			error = list_fit_prefix(walk, fragment, fragment->x + fragment->width - limit, !any, &units, &width);
			if (error != 0) {
				walk->error = error;
				break;
			}
			if (units != 0) {
				cut = *fragment;
				cut.x = fragment->x + fragment->width - width;
				cut.length = units;
				cut.width = width;
				cut.hyphen = 0;
				list_line_fragment(walk, box, layer, depth, line, &cut, left, top);
				start = cut.x;
				any = 1;
			}
		} else if (fragment->edge == 0 && !any) {
			/* Anything else that starts the line is kept whole (the block's clip cuts it). */
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
			start = fragment->x;
			any = 1;
		}
	}

	/* Succeeded: the ellipsis goes left of this. */
	return start;
}

/* Adds the ellipsis of a line, in the block's font and colour, and with its underline and shadow. */
static void
list_ellipsis_mark(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_line *line,
	layout_unit x,
	layout_unit baseline)
{
	struct layout_fragment mark;

	/* The ellipsis is a fragment of its own. */
	memset(&mark, 0, sizeof(mark));
	mark.box = (struct layout_box *)box;
	mark.text = list_ellipsis;
	mark.length = 1;
	mark.font = line->ellipsis_font;
	mark.color = line->ellipsis_color;
	mark.underline = box->style->underline & CSS_DECORATION_UNDERLINE;
	mark.width = line->ellipsis_width;
	list_fragment(walk, &mark, x, baseline, 0);
}

/*
 * Tells whether a walk paints a piece of a block's lines now: in the turn of
 * the innermost positioned inline box around it, or in the block's painting
 * when there is none.  The capture of a named inline box paints all of it.
 */
static int
list_line_holds(
	const struct list_walk *walk,
	const struct layout_box *piece,
	const struct layout_box *block)
{
	if (walk->vt_capturing && walk->vt_capture != NULL && walk->vt_capture->kind == LAYOUT_INLINE)
		return 1;
	return layout_line_layer(piece, block) == list_block_turn(walk, block);
}

/* The positioned inline box whose turn is painting the lines of a block (NULL: none, the block's own painting). */
static const struct layout_box *
list_block_turn(
	const struct list_walk *walk,
	const struct layout_box *block)
{
	return block == walk->inline_block ? walk->inline_turn : NULL;
}

/* Computes a box's own relative-positioning shift along the block axis so an outside marker stays at the unshifted flow baseline. */
static layout_unit
list_marker_relative_shift(
	const struct layout_box *box,
	int vertical)
{
	const struct css_length *offset;
	const struct layout_box *parent;
	layout_unit basis;
	int definite;

	/* Only a relatively positioned box shifts from its normal-flow position. */
	if (box->style->position != CSS_POSITION_RELATIVE)
		return 0;
	offset = box->style->offset;
	parent = box->parent;

	/* In vertical writing modes the block axis is horizontal (left/right). */
	if (vertical != 0) {
		basis = parent != NULL ? parent->width : 0;
		if (offset[CSS_LEFT].unit == CSS_UNIT_PX)
			return layout_from_px(offset[CSS_LEFT].value);
		if (css_length_relative(&offset[CSS_LEFT]))
			return layout_length_percent(basis, &offset[CSS_LEFT]);
		if (offset[CSS_RIGHT].unit == CSS_UNIT_PX)
			return -layout_from_px(offset[CSS_RIGHT].value);
		if (css_length_relative(&offset[CSS_RIGHT]))
			return -layout_length_percent(basis, &offset[CSS_RIGHT]);
		return 0;
	}

	/* In horizontal writing modes the block axis is vertical (top/bottom). */
	basis = 0;
	definite = 0;
	if (parent != NULL) {
		basis = parent->height;
		definite = parent->style->height.unit == CSS_UNIT_PX || css_length_relative(&parent->style->height);
	}
	if (offset[CSS_TOP].unit == CSS_UNIT_PX)
		return layout_from_px(offset[CSS_TOP].value);
	if (css_length_relative(&offset[CSS_TOP]) && definite)
		return layout_length_percent(basis, &offset[CSS_TOP]);
	if (offset[CSS_BOTTOM].unit == CSS_UNIT_PX)
		return -layout_from_px(offset[CSS_BOTTOM].value);
	if (css_length_relative(&offset[CSS_BOTTOM]) && definite)
		return -layout_length_percent(basis, &offset[CSS_BOTTOM]);

	/* Reports no relative shift along the block axis. */
	return 0;
}

/* Finds the baseline coordinate of the first in-flow line or replaced block inside a list item, for placing its outside marker. */
static int
list_marker_baseline(
	const struct layout_box *box,
	int vertical,
	int depth,
	layout_unit *baseline)
{
	const struct layout_box *child;
	const struct layout_line *line;
	layout_unit content_left;
	layout_unit content_top;
	layout_unit shift;
	int found;

	/* Guards against deep trees. */
	if (depth >= 64)
		return 0;

	/* Searches in-flow children in document order. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;

		/* Skips leading list-item pseudo-elements so the host item aligns to its own content. */
		if (child->pseudo != CSS_PSEUDO_ELEMENT_NONE && child->style->display == CSS_DISPLAY_LIST_ITEM)
			continue;

		/* Tracks any relative shift on this child so the marker remains at its unshifted flow baseline. */
		shift = list_marker_relative_shift(child, vertical);

		/* Uses the first line's baseline when the child has laid out lines. */
		if (child->line_count != 0) {
			line = &child->lines[0];
			if (vertical == 2) {
				content_left = child->x + child->border[CSS_LEFT] + child->padding[CSS_LEFT];
				*baseline = content_left + line->y + line->baseline - shift;
			} else if (vertical != 0) {
				content_left = child->x + child->border[CSS_LEFT] + child->padding[CSS_LEFT];
				*baseline = content_left + line->y + line->height - line->baseline - shift;
			} else {
				content_top = child->y + child->border[CSS_TOP] + child->padding[CSS_TOP];
				*baseline = content_top + line->y + line->baseline - shift;
			}

			/* Reports the baseline found on this child's first line. */
			return 1;
		}

		/* Uses a replaced block's or control's baseline when no line precedes it. */
		if (child->replaced || child->control != DOM_CONTROL_NONE) {
			if (vertical != 0) {
				content_left = child->x + child->border[CSS_LEFT] + child->padding[CSS_LEFT];
				*baseline = content_left + child->width / 2 - shift;
			} else {
				content_top = child->y + child->border[CSS_TOP] + child->padding[CSS_TOP];
				if (child->has_baseline)
					*baseline = content_top + child->control_baseline - shift;
				else
					*baseline = content_top + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM] - shift;
			}

			/* Reports 1 for a control with a text baseline, 2 for a replaced box using its bottom edge. */
			if (child->has_baseline)
				return 1;
			return 2;
		}

		/* Recurses into block descendants. */
		found = list_marker_baseline(child, vertical, depth + 1, baseline);
		if (found != 0) {
			*baseline -= shift;
			return found;
		}
	}

	/* Reports that no descendant line or replaced block was found. */
	return 0;
}

/*
 * Tells how far the edge an outside marker stands past, which is that of the
 * list item's border box, is from the content edge of the block that carries
 * the marker: along x, or along y for vertical lines.
 */
static layout_unit
list_marker_edge(
	const struct layout_box *box,
	int vertical)
{
	const struct layout_box *owner;
	layout_unit from;
	layout_unit to;

	/* The list item the marker is of. */
	owner = box;
	while (owner->style->display != CSS_DISPLAY_LIST_ITEM && owner->parent != NULL)
		owner = owner->parent;
	if (owner->style->display != CSS_DISPLAY_LIST_ITEM)
		owner = box;

	/* The top edges of vertical lines, or the bottom ones where they run up. */
	if (vertical != 0) {
		from = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
		to = owner->y;
		if (vertical == 2) {
			from += box->height;
			to += owner->border[CSS_TOP] + owner->padding[CSS_TOP] + owner->height + owner->padding[CSS_BOTTOM] + owner->border[CSS_BOTTOM];
		}
		return to - from;
	}

	/* The left edges, or the right ones of a right-to-left item. */
	from = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	to = owner->x;
	if (owner->physical_style == NULL &&
	    owner->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    owner->style->direction == CSS_DIRECTION_RTL) {
		from += box->width;
		to += owner->border[CSS_LEFT] + owner->padding[CSS_LEFT] + owner->width + owner->padding[CSS_RIGHT] + owner->border[CSS_RIGHT];
	}

	/* The way from one to the other. */
	return to - from;
}

/* Paints an outside marker stored on a list item that has no lines of its own, aligned to its first descendant baseline. */
static void
list_block_marker(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *owner;
	const struct css_style *marker_style;
	struct layout_fragment fragment;
	struct layout_marker_symbol symbol;
	struct text_font font;
	struct text_glyph glyph;
	struct text_metrics metrics;
	layout_unit content_left;
	layout_unit content_top;
	layout_unit baseline;
	layout_unit strut_ascent;
	layout_unit strut_descent;
	layout_unit strut_above;
	layout_unit marker_x;
	layout_unit marker_y;
	layout_unit width;
	layout_unit gap;
	size_t index;
	int vertical;
	int symbolic;
	int drawn;
	int found;
	int error;

	/* Resolves the owning list item and its ::marker style when present. */
	owner = box;
	while (owner != NULL && owner->style->display != CSS_DISPLAY_LIST_ITEM)
		owner = owner->parent;
	if (owner == NULL)
		owner = box;
	marker_style = owner->marker_style != NULL ? owner->marker_style : owner->style;

	/* Selects the marker's font and measures its glyph advances. */
	list_style_font(walk, marker_style, &font);
	width = box->marker_picture_width;
	for (index = 0; index < box->marker_length && box->marker_picture_width == 0; index++) {
		error = text_glyph(walk->text, &font, box->marker[index], 0, &glyph);
		if (error != 0) {
			walk->error = error;
			return;
		}
		width += layout_glyph_advance(walk->text, box, &font, box->marker[index], &glyph);
	}

	/* Measures the space separating the outside marker from the content edge. */
	error = text_glyph(walk->text, &font, 0x20U, 0, &glyph);
	if (error != 0) {
		walk->error = error;
		return;
	}
	gap = 0;
	if (!box->marker_tight)
		gap = layout_glyph_advance(walk->text, box, &font, 0x20U, &glyph);

	/* A bullet or a triangle has a shape and a room of its own. */
	symbolic = layout_marker_symbol(walk->source != NULL ? walk->source : walk->tree, box, &font, &symbol);
	if (symbolic) {
		width = symbol.width;
		gap = symbol.gap;
	}

	/* Reads the font metrics for the marker fragment and empty-item fallback. */
	error = text_font_metrics(walk->text, &font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/* Builds the marker fragment from the list item's marker buffer and style. */
	memset(&fragment, 0, sizeof(fragment));
	fragment.box = (struct layout_box *)box;
	fragment.text = box->marker;
	fragment.length = box->marker_length;
	fragment.font = font;
	fragment.color = marker_style->text_fill_set ? marker_style->text_fill_color : marker_style->paint_color;
	fragment.width = width;
	fragment.ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT;
	fragment.descent = (layout_unit)metrics.descent * LAYOUT_UNIT;

	/* Computes the box's content origin and finds the first descendant baseline. */
	content_left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	content_top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	vertical = box->vertical_inline;
	layout_strut(walk->source != NULL ? walk->source : walk->tree, owner->style, &strut_ascent, &strut_descent, &strut_above);
	found = list_marker_baseline(box, vertical, 0, &baseline);
	if (found == 0) {
		if (vertical != 0)
			baseline = content_left + box->width / 2;
		else
			baseline = content_top + strut_above;
	} else if (found == 2 && vertical == 0 && baseline < content_top + strut_above) {
		/* Keeps a short replaced child (such as a 10px block image) from pulling the marker above the item's strut baseline. */
		baseline = content_top + strut_above;
	}

	/* Places the marker outside the start edge in the active writing mode. */
	if (vertical == 2) {
		marker_x = baseline;
		marker_y = content_top + box->height + width + gap;
	} else if (vertical != 0) {
		marker_x = baseline;
		marker_y = content_top - (width + gap);
	} else if (owner->physical_style == NULL &&
		   owner->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		   owner->style->direction == CSS_DIRECTION_RTL) {
		marker_x = content_left + box->width + gap;
		marker_y = baseline;
	} else {
		marker_x = content_left - (width + gap);
		marker_y = baseline;
	}

	/* From the content edge to the edge of the list item. */
	if (vertical != 0)
		marker_y += list_marker_edge(box, vertical);
	else
		marker_x += list_marker_edge(box, vertical);

	/* Its picture, its shape, or its characters. */
	if (box->marker_picture_width != 0) {
		list_marker_picture(walk, box, marker_x, marker_y, vertical);
		return;
	}
	drawn = list_marker_symbol(walk, box, &fragment, marker_x, marker_y, vertical);
	if (!drawn)
		list_fragment(walk, &fragment, marker_x, marker_y, vertical);
}

/*
 * Adds the shape of a list marker that is a bullet or a triangle where its characters would start: (x, y) on the
 * baseline, in the direction the line runs (vertical as in list_fragment); 0 for a marker drawn by its characters.
 */
static int
list_marker_symbol(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_fragment *fragment,
	layout_unit x,
	layout_unit y,
	int vertical)
{
	struct layout_marker_symbol symbol;
	struct list_shape shape;
	layout_unit widths[4];
	uint32_t colors[4];
	int side;
	int symbolic;

	/* Its shape. */
	symbolic = layout_marker_symbol(walk->source != NULL ? walk->source : walk->tree, box, &fragment->font, &symbol);
	if (!symbolic)
		return 0;

	/* Its square: over the baseline of a horizontal line, or in the middle of a vertical one. */
	if (vertical == 0) {
		y = list_pen_sub(y, symbol.top);
	} else {
		x = list_pen_add(x, (fragment->ascent - fragment->descent - symbol.width) / 2);
		if (vertical == 2)
			y = list_pen_sub(y, symbol.width);
	}

	/* A triangle, which points to the next line when open and along the line when closed. */
	if (symbol.kind == CSS_LIST_DISCLOSURE_CLOSED || symbol.kind == CSS_LIST_DISCLOSURE_OPEN) {
		side = CSS_BOTTOM;
		if (vertical != 0)
			side = CSS_LEFT;
		if (vertical != 0 && box->physical_style != NULL && box->physical_style->writing_mode == CSS_WRITING_VERTICAL_LR)
			side = CSS_RIGHT;
		if (symbol.kind == CSS_LIST_DISCLOSURE_CLOSED) {
			side = CSS_RIGHT;
			if (box->style->direction == CSS_DIRECTION_RTL)
				side = CSS_LEFT;
			if (vertical != 0)
				side = vertical == 2 ? CSS_TOP : CSS_BOTTOM;
		}
		list_triangle(walk, x, y, symbol.width, side, fragment->color);
		return 1;
	}

	/* A square bullet is on whole pixels, as are the others' squares. */
	if (symbol.kind == CSS_LIST_SQUARE) {
		list_rect(walk, x, y, symbol.width, symbol.width, fragment->color);
		return 1;
	}

	/* A disc, or a circle whose line is a pixel wide and half of it outside. */
	memset(&shape, 0, sizeof(shape));
	shape.x = x;
	shape.y = y;
	shape.width = symbol.width;
	if (symbol.kind == CSS_LIST_CIRCLE) {
		shape.x -= LAYOUT_UNIT / 2;
		shape.y -= LAYOUT_UNIT / 2;
		shape.width += LAYOUT_UNIT;
	}
	shape.height = shape.width;
	for (side = 0; side < 4; side++) {
		shape.radius[side][0] = shape.width / 2;
		shape.radius[side][1] = shape.width / 2;
		widths[side] = LAYOUT_UNIT;
		colors[side] = fragment->color;
	}
	if (symbol.kind == CSS_LIST_CIRCLE)
		list_round_ring(walk, &shape, widths, colors);
	else
		list_round_fill(walk, &shape, fragment->color);

	/* Succeeded: the marker is drawn. */
	return 1;
}

/*
 * Fills a triangle with equal sides in a square of a size at (x, y), pointing to a side: from the square's other edge
 * along the line, in its middle across it.  Each run of pixels of a row that are as much covered is a rectangle.
 */
static void
list_triangle(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	layout_unit size,
	int side,
	uint32_t color)
{
	float whole;
	float cover;
	float next;
	uint32_t alpha;
	int row;
	int rows;
	int column;
	int columns;
	int start;
	int first;

	/* The rows of pixels it is on, and the columns from its left. */
	whole = layout_to_px(size);
	first = (int)floorf(layout_to_px(y));
	rows = (int)ceilf(layout_to_px(y) + whole) - first;
	columns = (int)ceilf(whole);

	/* The runs of each row's pixels. */
	for (row = 0; row < rows; row++) {
		start = 0;
		cover = list_triangle_cover(whole, side, 0, (float)(first + row) - layout_to_px(y));
		for (column = 1; column <= columns; column++) {
			next = 0.0f;
			if (column < columns)
				next = list_triangle_cover(whole, side, column, (float)(first + row) - layout_to_px(y));
			if (next == cover && column < columns)
				continue;

			/* A pixel its edges cut is as faint as it is little covered. */
			alpha = (uint32_t)((float)(color >> 24) * cover + 0.5f);
			list_rect(walk, x + start * LAYOUT_UNIT, (first + row) * LAYOUT_UNIT, (column - start) * LAYOUT_UNIT, LAYOUT_UNIT,
			    (alpha << 24) | (color & 0x00ffffffU));
			start = column;
			cover = next;
		}
	}
}

/*
 * Tells how much of a pixel (from 0 to 1) the triangle of list_triangle covers, in the square of a size in pixels: the
 * pixel at a column whose top is so far below the square's, by four lines through it.
 */
static float
list_triangle_cover(
	float whole,
	int side,
	int column,
	float top)
{
	float depth;
	float along;
	float left;
	float right;
	float cover;
	int line;

	/* The depth from the edge to the point is less than the edge. */
	depth = whole * 0.866f;
	cover = 0.0f;
	for (line = 0; line < 4; line++) {
		along = top + ((float)line + 0.5f) / 4.0f;
		if (along < 0.0f || along > whole)
			continue;

		/* Where the line enters the triangle and leaves it. */
		if (side == CSS_TOP || side == CSS_BOTTOM) {
			along = (along - (whole - depth) / 2.0f) / depth;
			if (along < 0.0f || along > 1.0f)
				continue;
			if (side == CSS_TOP)
				along = 1.0f - along;
			left = whole * along / 2.0f;
			right = whole - left;
		} else {
			right = depth * (1.0f - fabsf(along / whole * 2.0f - 1.0f));
			left = 0.0f;
			if (side == CSS_LEFT) {
				left = whole - right;
				right = whole;
			}
		}

		/* The part of the pixel between them. */
		if (left < (float)column)
			left = (float)column;
		if (right > (float)(column + 1))
			right = (float)(column + 1);
		if (right > left)
			cover += (right - left) / 4.0f;
	}

	/* Reports the part covered. */
	return cover;
}

/* Adds the text of a block's lines from one to another (past the last), and the inline blocks on them. */
static void
list_lines(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *layer,
	int depth,
	size_t from,
	size_t to)
{
	const struct layout_box *first_line;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit left;
	layout_unit top;
	struct list_clipset set;
	layout_unit line_top;
	layout_unit line_bottom;
	size_t index;
	size_t item;
	int whole;
	int unseen;
	int far;

	/* The content box's origin, which the lines are placed from. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	memset(&set, 0, sizeof(set));

	/* Each fragment of each line, on the line's baseline moved by its vertical alignment. */
	first_line = walk->first_line;
	for (index = from; index < to; index++) {
		line = &box->lines[index];

		/* A horizontal line that ends with an ellipsis is painted whole with the block, the positioned inline boxes on it too. */
		whole = line->ellipsis != 0 && !box->vertical_inline;
		if (whole && list_block_turn(walk, box) != NULL)
			continue;

		/* The block, on its first line when it has a ::first-line style (its shadows go to the text there). */
		walk->first_line = index == 0 && box->first_line_style != NULL ? box : NULL;

		/* The inline boxes' backgrounds and borders go under the line's text. */
		for (item = 0; item < line->decoration_count; item++) {
			if (list_vt_inline_left_out(walk, line->decorations[item].box, box))
				continue;
			if (!whole && !list_line_holds(walk, line->decorations[item].box, box))
				continue;
			list_inline_clip_to(walk, &set, box, list_inline_paints(line->decorations[item].box, 0) ? line->decorations[item].box : NULL);
			if (box->vertical_inline)
				list_inline_decoration_vertical(walk, &line->decorations[item], line, left, top, box->height, box->vertical_inline, 0,
				    list_inline_breaks(box, index, item));
			else
				list_inline_decoration(walk, box, index, item, left + line->left, top + line->y + line->baseline, 0);
		}

		/* A horizontal line that ends with an ellipsis paints its text its own way. */
		if (whole) {
			list_inline_clip_to(walk, &set, box, NULL);
			list_line_ellipsis(walk, box, layer, depth, line, left, top);
			continue;
		}

		/* The text of a line that the scroller around it does not show is left out. */
		unseen = 0;
		if (walk->shown_set && !box->vertical_inline && !box->fragmented) {
			line_top = list_pen_add(top, line->y);
			line_bottom = list_pen_add(line_top, line->height);
			if (line_top > walk->shown[3] || line_bottom < walk->shown[1])
				unseen = 1;
		}

		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (list_vt_inline_left_out(walk, fragment->box, box))
				continue;
			if (!list_line_holds(walk, fragment->box, box))
				continue;
			if (unseen && fragment->box->kind == LAYOUT_TEXT) {
				far = layout_box_paints_far(fragment->box);
				if (!far)
					continue;
			}
			list_inline_clip_to(walk, &set, box, fragment->box->kind == LAYOUT_INLINE ? fragment->box : fragment->box->parent);
			list_line_fragment(walk, box, layer, depth, line, fragment, left, top);
		}
	}
	list_inline_clip_to(walk, &set, box, NULL);
	walk->first_line = first_line;

	/* The inline boxes' outlines go over all the lines' text: one closed outline around each line's span of a box. */
	for (index = from; index < to; index++) {
		line = &box->lines[index];
		whole = line->ellipsis != 0 && !box->vertical_inline;
		if (whole && list_block_turn(walk, box) != NULL)
			continue;
		for (item = 0; item < line->decoration_count; item++) {
			if (list_vt_inline_left_out(walk, line->decorations[item].box, box))
				continue;
			if (!whole && !list_line_holds(walk, line->decorations[item].box, box))
				continue;
			list_inline_clip_to(walk, &set, box, list_inline_paints(line->decorations[item].box, 1) ? line->decorations[item].box : NULL);
			if (box->vertical_inline)
				list_inline_decoration_vertical(walk, &line->decorations[item], line, left, top, box->height, box->vertical_inline, 1, 0);
			else
				list_inline_decoration(walk, box, index, item, left + line->left, top + line->y + line->baseline, 1);
		}
	}
	list_inline_clip_to(walk, &set, box, NULL);
	free(set.entries);
}

/*
 * Paints an inline box's background and borders over the span it covers on one line (the item-th decoration of the
 * block's line_index-th line), or (outline set) its outline around that span.  The background image is placed as if
 * the box's spans on all the block's lines stood side by side in one unbroken box, then sliced (box-decoration-break:
 * slice): a span is a piece of that box, not a box of its own.
 */
static void
list_inline_decoration(
	struct list_walk *walk,
	const struct layout_box *block,
	size_t line_index,
	size_t item,
	layout_unit left,
	layout_unit baseline,
	int outline)
{
	const struct layout_decoration *decoration;
	const struct layout_decoration *other;
	const struct layout_line *line;
	struct layout_box placed;
	struct css_style square;
	struct list_area area;
	struct list_area painting;
	layout_unit before;
	layout_unit after;
	layout_unit swap;
	layout_unit x0;
	layout_unit x1;
	layout_unit top;
	layout_unit side;
	size_t first;
	size_t index;
	size_t at;
	float opacity;
	int visible;
	int breaks;
	int open;

	/* A hidden box paints nothing of its own. */
	decoration = &block->lines[line_index].decorations[item];
	visible = decoration->box->style->visibility != LIST_VISIBILITY_HIDDEN;
	if (!visible)
		return;
	if (outline && layout_from_px(decoration->box->style->outline_width) <= 0)
		return;

	/* Its opacity and the inline boxes' around it fade it; none paints nothing. */
	opacity = list_inline_own_opacity(walk, decoration->box) * list_inline_opacity(walk, decoration->box);
	if (opacity <= LIST_OPACITY_NONE)
		return;

	/* The border box over the span: the margins are outside it, the sides the line lacks have no edge. */
	placed = *decoration->box;
	x0 = left + decoration->x;
	x1 = x0 + decoration->width;
	if (decoration->has_left)
		x0 += placed.margin[CSS_LEFT];
	if (decoration->has_right)
		x1 -= placed.margin[CSS_RIGHT];
	if (x1 <= x0)
		return;
	if (!decoration->has_left) {
		placed.border[CSS_LEFT] = 0;
		placed.padding[CSS_LEFT] = 0;
	}
	if (!decoration->has_right) {
		placed.border[CSS_RIGHT] = 0;
		placed.padding[CSS_RIGHT] = 0;
	}
	top = baseline + decoration->shift - decoration->ascent - placed.padding[CSS_TOP] - placed.border[CSS_TOP];
	placed.x = x0;
	placed.y = top;
	side = x1 - x0 - placed.border[CSS_LEFT] - placed.padding[CSS_LEFT] - placed.padding[CSS_RIGHT] - placed.border[CSS_RIGHT];
	placed.width = side < 0 ? 0 : side;
	placed.height = decoration->ascent + decoration->descent;
	placed.margin[CSS_LEFT] = 0;
	placed.margin[CSS_RIGHT] = 0;

	/* The outline alone around the span, faded as the rest is. */
	if (outline) {
		first = walk->list->items.count;
		list_outline(walk, &placed);
		if (opacity < 1.0f)
			list_fade(walk, first, opacity);
		return;
	}

	/* The sides a line's break leaves open have square corners (the box continues before it on the right in a right-to-left box). */
	breaks = list_inline_breaks(block, line_index, item);
	if (placed.style->direction == CSS_DIRECTION_RTL)
		breaks = ((breaks & 1) << 1) | ((breaks & 2) >> 1);
	open = 0;
	if (!decoration->has_left && (breaks & 1) != 0)
		open |= 1 << CSS_LEFT;
	if (!decoration->has_right && (breaks & 2) != 0)
		open |= 1 << CSS_RIGHT;
	list_inline_open(&placed, &square, open);

	/* Its shadows, background, inset shadows and borders (a background cut to text is the box's, this line's). */
	first = walk->list->items.count;
	list_fill_begin(walk, decoration->box);
	if (!layout_box_has_background(&placed)) {
		list_inline_paint(walk, &placed, open, NULL, NULL);
	} else {
		/* The box's spans on the other lines (a box with both its edges here has none): in its inline direction, the first line's comes first. */
		before = 0;
		after = 0;
		for (index = 0; index < block->line_count && !(decoration->has_left && decoration->has_right); index++) {
			if (index == line_index)
				continue;
			line = &block->lines[index];
			for (at = 0; at < line->decoration_count; at++) {
				other = &line->decorations[at];
				if (other->box != decoration->box)
					continue;
				if (index < line_index)
					before += list_inline_span(other);
				else
					after += list_inline_span(other);
			}
		}
		if (placed.style->direction == CSS_DIRECTION_RTL) {
			swap = before;
			before = after;
			after = swap;
		}

		/* This span's border box paints it; the padding box of the unbroken box places it. */
		painting.x = x0;
		painting.y = placed.y;
		painting.width = x1 - x0;
		painting.height = placed.border[CSS_TOP] + placed.padding[CSS_TOP] + placed.height + placed.padding[CSS_BOTTOM] + placed.border[CSS_BOTTOM];
		area.x = x0 - before + decoration->box->border[CSS_LEFT];
		area.y = placed.y + placed.border[CSS_TOP];
		area.width = before + (x1 - x0) + after - decoration->box->border[CSS_LEFT] - decoration->box->border[CSS_RIGHT];
		area.height = placed.padding[CSS_TOP] + placed.height + placed.padding[CSS_BOTTOM];
		list_inline_paint(walk, &placed, open, &area, &painting);
	}
	walk->fill_owner = NULL;
	if (opacity < 1.0f)
		list_fade(walk, first, opacity);
}

/*
 * Finds whether an inline box's span on a block's line (its item-th decoration) goes on from the line before (1)
 * and on to the line after (2): the box's other spans are on the lines next to it.  Only a side without its edge
 * can be left open, so a span with both its edges is reported as going on to neither line without a look.
 */
static int
list_inline_breaks(
	const struct layout_box *block,
	size_t line_index,
	size_t item)
{
	const struct layout_decoration *decoration;
	const struct layout_box *box;
	const struct layout_line *line;
	size_t at;
	int breaks;

	decoration = &block->lines[line_index].decorations[item];
	if (decoration->has_left && decoration->has_right)
		return 0;
	box = decoration->box;
	breaks = 0;

	/* The line before has a span of the box if it goes on from there. */
	if (line_index > 0) {
		line = &block->lines[line_index - 1];
		for (at = 0; at < line->decoration_count; at++) {
			if (line->decorations[at].box == box)
				breaks |= 1;
		}
	}

	/* The line after has one if it goes on to there. */
	if (line_index + 1 < block->line_count) {
		line = &block->lines[line_index + 1];
		for (at = 0; at < line->decoration_count; at++) {
			if (line->decorations[at].box == box)
				breaks |= 2;
		}
	}

	/* Reports the lines the box goes on to as bits. */
	return breaks;
}

/*
 * Squares the corners of an inline box's span on the sides a line's break leaves open (open: a bit for each side):
 * a span with round corners there is given a copy of its style (square) without their radii.
 */
static void
list_inline_open(
	struct layout_box *placed,
	struct css_style *square,
	int open)
{
	layout_unit radius[4][2];
	int rounded;
	int side;
	int corner;
	int axis;

	/* A span closed on all sides, or with square corners, keeps its style. */
	if (open == 0)
		return;
	rounded = layout_border_radii(placed, radius);
	if (!rounded)
		return;

	/* The copy loses the radii of the corners at each open side. */
	*square = *placed->style;
	for (side = 0; side < 4; side++) {
		if ((open & (1 << side)) == 0)
			continue;

		/* A side's two corners: the one of its own number (the top's the top left, the right's the top right, ...) and the next clockwise. */
		for (corner = side; corner <= side + 1; corner++) {
			for (axis = 0; axis < 2; axis++) {
				square->radius[corner % 4][axis].value = 0;
				square->radius[corner % 4][axis].offset = 0;
			}
		}
	}
	placed->style = square;
}

/*
 * Paints an inline box's span (placed as its border box there, open as for list_shadows): its shadows, its background
 * color, its background image (placed in area and painted over painting, or as a box of its own without them), its
 * inset shadows, then its borders.
 */
static void
list_inline_paint(
	struct list_walk *walk,
	const struct layout_box *placed,
	int open,
	const struct list_area *area,
	const struct list_area *painting)
{
	struct list_shape shape;
	int rounded;
	int imaged;

	/* The shadows go under the box, then its backdrop filter over what is drawn so far (as a block's, over its span), then its background color. */
	list_shadows(walk, placed, open);
	if (placed->style->backdrop_filter_count != 0 && !list_backdrop_before(walk, placed))
		list_backdrop(walk, placed);
	list_background_color(walk, placed);

	/* The background image over the color, placed in the area it was given. */
	if (area != NULL)
		list_background_image(walk, placed, area, painting, placed, placed);
	else
		list_box_background(walk, placed);

	/* The inset shadows go over the background, under the borders. */
	list_inset_shadows(walk, placed, open);

	/* The borders go over all of them, rounded as they are, or the border image in their place. */
	imaged = list_border_image(walk, placed);
	if (imaged)
		return;
	rounded = list_border_shape(placed, &shape);
	if (rounded)
		list_round_borders(walk, placed, &shape);
	else
		list_borders(walk, placed);
}

/* The width of the border box over an inline box's span on one line (its margins are outside it). */
static layout_unit
list_inline_span(
	const struct layout_decoration *decoration)
{
	layout_unit width;

	width = decoration->width;
	if (decoration->has_left)
		width -= decoration->box->margin[CSS_LEFT];
	if (decoration->has_right)
		width -= decoration->box->margin[CSS_RIGHT];
	return width < 0 ? 0 : width;
}

/*
 * Paints an inline box's background and borders (or, outline set, its outline) over the span it covers on one vertical line
 * (mode 1: the glyphs turn clockwise and the line runs down from the content box's top; mode 2: sideways-lr).
 * The box's sides are physical: the inline axis runs along the top and bottom sides, the block axis across the left and right.
 */
static void
list_inline_decoration_vertical(
	struct list_walk *walk,
	const struct layout_decoration *decoration,
	const struct layout_line *line,
	layout_unit left,
	layout_unit top,
	layout_unit height,
	int mode,
	int outline,
	int breaks)
{
	struct layout_box placed;
	struct css_style square;
	layout_unit baseline;
	layout_unit y0;
	layout_unit y1;
	layout_unit side;
	int start_side;
	int end_side;
	size_t first;
	float opacity;
	int open;

	/* A hidden box paints nothing of its own. */
	if (decoration->box->style->visibility == LIST_VISIBILITY_HIDDEN)
		return;
	if (outline && layout_from_px(decoration->box->style->outline_width) <= 0)
		return;

	/* Its opacity and the inline boxes' around it fade it; none paints nothing. */
	opacity = list_inline_own_opacity(walk, decoration->box) * list_inline_opacity(walk, decoration->box);
	if (opacity <= LIST_OPACITY_NONE)
		return;

	/* The span along the line, from the content box's top (or up from its bottom), and the physical sides of its start and end. */
	placed = *decoration->box;
	if (mode == 2) {
		y1 = top + height - line->left - decoration->x;
		y0 = y1 - decoration->width;
		start_side = CSS_BOTTOM;
		end_side = CSS_TOP;
		baseline = left + line->y + line->baseline + decoration->shift;
	} else {
		y0 = top + line->left + decoration->x;
		y1 = y0 + decoration->width;
		start_side = CSS_TOP;
		end_side = CSS_BOTTOM;
		baseline = left + line->y + line->height - line->baseline - decoration->shift;
	}

	/* The border box over the span: the margins are outside it, the ends the line lacks have no edge. */
	if (mode == 2) {
		if (decoration->has_left)
			y1 -= placed.margin[start_side];
		if (decoration->has_right)
			y0 += placed.margin[end_side];
	} else {
		if (decoration->has_left)
			y0 += placed.margin[start_side];
		if (decoration->has_right)
			y1 -= placed.margin[end_side];
	}
	if (y1 <= y0)
		return;
	if (!decoration->has_left) {
		placed.border[start_side] = 0;
		placed.padding[start_side] = 0;
	}
	if (!decoration->has_right) {
		placed.border[end_side] = 0;
		placed.padding[end_side] = 0;
	}

	/* The block extent: the ascent on the side the glyph tops face, the descent on the other. */
	placed.x = baseline - (mode == 2 ? decoration->ascent : decoration->descent) - placed.padding[CSS_LEFT] - placed.border[CSS_LEFT];
	placed.y = y0;
	placed.width = decoration->ascent + decoration->descent;
	side = y1 - y0 - placed.border[CSS_TOP] - placed.padding[CSS_TOP] - placed.padding[CSS_BOTTOM] - placed.border[CSS_BOTTOM];
	placed.height = side < 0 ? 0 : side;
	placed.margin[CSS_TOP] = 0;
	placed.margin[CSS_BOTTOM] = 0;
	placed.margin[CSS_LEFT] = 0;
	placed.margin[CSS_RIGHT] = 0;

	/* The outline alone around the span, faded as the rest is. */
	if (outline) {
		first = walk->list->items.count;
		list_outline(walk, &placed);
		if (opacity < 1.0f)
			list_fade(walk, first, opacity);
		return;
	}

	/* The ends a line's break leaves open have square corners. */
	open = 0;
	if (!decoration->has_left && (breaks & 1) != 0)
		open |= 1 << start_side;
	if (!decoration->has_right && (breaks & 2) != 0)
		open |= 1 << end_side;
	list_inline_open(&placed, &square, open);

	/* Its shadows, background, inset shadows and borders. */
	first = walk->list->items.count;
	list_fill_begin(walk, decoration->box);
	list_inline_paint(walk, &placed, open, NULL, NULL);
	walk->fill_owner = NULL;
	if (opacity < 1.0f)
		list_fade(walk, first, opacity);
}

/*
 * Adds a text item.  A font that draws from a composite face is split: each
 * run of glyphs the same face draws becomes an item of its own whose font is
 * that face, so that a drawing thread (which holds the faces' bytes only)
 * draws each glyph from the face the page chose.  Reports 0 or an error.
 */
static int
list_push_text(
	struct list_walk *walk,
	const struct paint_item *item)
{
	struct paint_item run;
	struct text_glyph glyph;
	size_t start;
	size_t index;
	int run_face;
	int run_bold;
	int run_slant;
	int run_palette;
	int error;

	/* A font without a composite is one item, as it is. */
	if (item->font.composite == 0 || item->glyph_count == 0) {
		run = *item;
		run.font.composite = 0;
		list_text_ink(walk, &run, run.font.face);
		run.reach = list_larger_size(walk, &run.font, run.font.face);
		error = wb_vector_push(&walk->list->items, &run);
		return error;
	}

	/* Each run of glyphs that one face draws, bold or not and leaning or not. */
	start = 0;
	run_face = -1;
	run_bold = 0;
	run_slant = 0;
	run_palette = 0;
	for (index = 0; index <= item->glyph_count; index++) {
		/* The face this glyph is drawn from (past the last glyph, none: it ends the run). */
		glyph.face = -1;
		glyph.bold = 0;
		glyph.slant = 0;
		glyph.palette = 0;
		if (index < item->glyph_count) {
			error = text_glyph(walk->text, &item->font, item->glyphs[index].code_point, 0, &glyph);
			if (error != 0)
				return error;
		}
		if (index > start && (glyph.face != run_face || glyph.bold != run_bold || glyph.slant != run_slant || glyph.palette != run_palette)) {
			/* The run before it is complete. */
			run = *item;
			run.font.face = run_face;
			run.font.bold = run_bold;
			run.font.slant = run_slant;
			run.font.palette = run_palette;
			run.font.composite = 0;
			list_text_ink(walk, &run, run_face);
			run.reach = list_larger_size(walk, &run.font, run_face);
			run.glyphs = item->glyphs + start;
			run.glyph_count = index - start;
			error = wb_vector_push(&walk->list->items, &run);
			if (error != 0)
				return error;
			start = index;
		}
		run_face = glyph.face;
		run_bold = glyph.bold;
		run_slant = glyph.slant;
		run_palette = glyph.palette;
	}
	return 0;
}

/* Gives an item's font the text's colour when a layer of the face it draws from takes it (others keep none, and one picture). */
static void
list_text_ink(
	struct list_walk *walk,
	struct paint_item *item,
	int face)
{
	int inks;

	/* The colour, opaque: the painting applies its alpha to the whole picture. */
	inks = text_face_inks(walk->text, face);
	if (inks)
		item->font.ink = 0xff000000U | (item->color & 0xffffffU);
}

/* The size a face draws a font's glyphs at when its size-adjust makes that larger than the font's size (0: it does not). */
static float
list_larger_size(
	struct list_walk *walk,
	const struct text_font *font,
	int face)
{
	float size;

	/* Only a larger one is told. */
	size = text_face_size(walk->text, face, font);
	if (size > font->size)
		return size;
	return 0.0f;
}

/*
 * Tells whether a character of a fragment of a clockwise vertical line stands
 * upright: by text-orientation, and when mixed by its Vertical_Orientation
 * (a rotated one that its face has a vertical form of stands as that form).
 * https://drafts.csswg.org/css-writing-modes-4/#text-orientation
 * https://www.unicode.org/reports/tr50/
 */
static int
list_upright(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	uint32_t code_point)
{
	const struct css_style *style;
	struct text_glyph plain;
	struct text_glyph form;
	int orientation;

	/* sideways-rl and sideways turn every glyph. */
	style = fragment->box->style;
	if (code_point >= TEXT_UPRIGHT_LIMIT || style->writing_sideways != 0 ||
	    style->text_orientation == CSS_TEXT_ORIENTATION_SIDEWAYS)
		return 0;

	/* upright stands every character that is as wide as it needs, and mixed those by their orientation. */
	/* upright stands every character (the layout advances each by an em), and mixed those by their orientation. */
	if (style->text_orientation == CSS_TEXT_ORIENTATION_UPRIGHT)
		return 1;
	orientation = text_orientation(code_point);
	switch (orientation) {
	case TEXT_ORIENTATION_U:
	case TEXT_ORIENTATION_TU:
		return 1;
	case TEXT_ORIENTATION_TR:
		break;
	default:
		return 0;
	}
	if (text_glyph(walk->text, &fragment->font, code_point, 0, &plain) != 0 ||
	    text_glyph(walk->text, &fragment->font, TEXT_GLYPH_UPRIGHT + code_point, 0, &form) != 0)
		return 0;
	return form.index != plain.index;
}

/*
 * Gives what text_glyph takes for a glyph of a run down a vertical line:
 * the upright form of a character or a picture that stands unturned there,
 * else the glyph as the walk gave it (turned with the line).
 */
static uint32_t
list_vertical_glyph(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct text_shaped *shaped)
{
	const struct css_style *style;
	uint32_t code_point;
	int upright;

	/* An emoji's picture stands unless every glyph turns. */
	style = fragment->box->style;
	code_point = shaped->code_point;
	if (TEXT_GLYPH_IS_EMOJI(code_point)) {
		if (style->writing_sideways != 0 || style->text_orientation == CSS_TEXT_ORIENTATION_SIDEWAYS)
			return code_point;

		/* Succeeded: the standing picture. */
		return code_point + (TEXT_GLYPH_EMOJI_UPRIGHT - TEXT_GLYPH_EMOJI);
	}

	/* A character asked for in its text form, or a raised tone mark, stands as it would by its code point. */
	if (TEXT_GLYPH_IS_PLAIN(code_point) || TRUETYPE_IS_RAISED(code_point)) {
		upright = list_upright(walk, fragment, shaped->character);
		if (upright)
			return TEXT_GLYPH_UPRIGHT + shaped->character;
		return code_point;
	}

	/* A ligature turns with the line; a character stands when its orientation says so. */
	if (code_point >= TEXT_GLYPH_NUMBERED)
		return code_point;
	upright = list_upright(walk, fragment, code_point);
	if (upright)
		return TEXT_GLYPH_UPRIGHT + code_point;

	/* Succeeded: turned with the line. */
	return code_point;
}

/*
 * Turns the glyphs of a piece at a right-to-left level (their starts and ends run from the left, up to width) so that
 * they show from the right; a mark with no advance stays with the character before it (an Arabic or Thaana vowel
 * mark, whose ink is right of its origin, at that character's left edge; others at its right), and a bracket turned
 * shows its mirror image.  A piece holds characters of one class where the lines are put in the bidirectional order,
 * so the runs of left-to-right letters and digits are pieces of their own and are not turned.
 */
static void
list_glyphs_turn(
	struct paint_glyph *glyphs,
	const layout_unit *ends,
	size_t count,
	layout_unit width)
{
	layout_unit start;
	layout_unit base_start;
	layout_unit base_end;
	uint32_t mark;
	uint32_t original;
	uint32_t character;
	uint32_t mirrored;
	size_t index;
	int rightward;

	base_start = 0;
	base_end = 0;
	for (index = 0; index < count; index++) {
		start = glyphs[index].x;
		if (index > 0 && ends[index] == start) {
			/* The marks of Arabic and of Thaana stand right of their origins. */
			mark = text_glyph_unsmall(glyphs[index].code_point);
			rightward = 0;
			if ((mark >= 0x0610U && mark <= 0x061aU) || (mark >= 0x064bU && mark <= 0x065fU))
				rightward = 1;
			else if (mark == 0x0670U || (mark >= 0x06d6U && mark <= 0x06edU))
				rightward = 1;
			else if (mark >= 0x07a6U && mark <= 0x07b0U)
				rightward = 1;
			glyphs[index].x = list_pen_sub(width, base_start);
			if (rightward)
				glyphs[index].x = list_pen_sub(width, base_end);
			continue;
		}
		base_start = start;
		base_end = ends[index];
		glyphs[index].x = list_pen_sub(width, ends[index]);
		original = glyphs[index].code_point;
		character = text_glyph_unsmall(original);
		mirrored = text_mirrored(character);
		if (TEXT_GLYPH_IS_SMALL(original))
			mirrored += TEXT_GLYPH_SMALL;
		glyphs[index].code_point = mirrored;
	}
}

/* Adds a fragment's glyphs as a text item, and its underline. */
static void
list_fragment(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit x,
	layout_unit baseline,
	int vertical)
{
	struct paint_item item;
	struct paint_glyph *glyphs;
	struct text_glyph glyph;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	uint32_t code_point;
	layout_unit *ends;
	layout_unit pen;
	layout_unit advance;
	layout_unit letter;
	layout_unit after;
	layout_unit word;
	uint8_t *starts;
	size_t count;
	size_t at;
	size_t room;
	size_t base;
	float opacity;
	uint32_t decoration;
	struct paint_item marks;
	const struct paint_item *emphasis;
	struct list_reach reach;
	size_t highlighted;
	int measured;
	int marked;
	int joined;
	int lined;
	int shadowed;
	int more;
	int hidden;
	int colored;
	int combined;
	int error;

	/* A fragment of a hidden box paints nothing. */
	if (fragment->box->style->visibility == LIST_VISIBILITY_HIDDEN)
		return;

	/* A positioned replaced box is painted in its own turn, not in its line's. */
	if (fragment->box->kind == LAYOUT_REPLACED && fragment->box != walk->replaced_turn && layout_is_layered(fragment->box))
		return;

	/* An inline replaced box's margin box stands on the baseline (in a vertical line, its block-start side to the right). */
	if (fragment->box->kind == LAYOUT_REPLACED && vertical == 2) {
		/* Where the line runs up from the bottom, with the ascent to the left of the baseline. */
		list_replaced(walk, fragment->box, x - fragment->ascent, baseline - fragment->width);
		return;
	}
	if (fragment->box->kind == LAYOUT_REPLACED && vertical) {
		list_replaced_vertical(walk, fragment, x, baseline);
		return;
	}
	if (fragment->box->kind == LAYOUT_REPLACED) {
		list_replaced(walk, fragment->box, x, baseline - fragment->ascent);
		return;
	}

	/* The glyphs the walk can give, and the hyphen; a piece at a right-to-left level keeps their ends too. */
	glyphs = NULL;
	ends = NULL;
	starts = NULL;
	if (fragment->length != 0) {
		room = text_shape_room(fragment->text, fragment->length);
		glyphs = wb_arena_alloc(&walk->list->arena, (room + fragment->hyphen) * sizeof(struct paint_glyph));
		if (((fragment->level & 1) != 0) && !vertical)
			ends = wb_arena_alloc(&walk->list->arena, room * sizeof(layout_unit));
		if (glyphs == NULL || (((fragment->level & 1) != 0) && !vertical && ends == NULL)) {
			walk->error = ENOMEM;
			return;
		}

		/* Emphasis marks are set by cluster: where each glyph starts one is noted for them. */
		if (layout_emphasis_style(walk->first_line, fragment->box)->text_emphasis_mark != CSS_EMPHASIS_NONE) {
			starts = wb_arena_alloc(&walk->list->arena, (room + fragment->hyphen) * sizeof(uint8_t));
			if (starts == NULL) {
				walk->error = ENOMEM;
				return;
			}
		}
	}

	/*
	 * Sets each character's glyph at the pen, which moves by the advances
	 * the layout measured and the letter-spacing between clusters.  A
	 * fragment with a character whose web face is still loading in its
	 * block period takes its place without showing (its underline still
	 * runs); the fragments whose characters have their faces show.
	 */
	letter = layout_letter_spacing(fragment->box->style);
	word = layout_word_spacing(fragment->box->style);
	combined = layout_combines(fragment->box);
	if (combined) {
		/* Characters combined upright take no spacing between them. */
		letter = 0;
		word = 0;
	}
	after = 0;
	count = 0;
	pen = 0;
	hidden = 0;
	colored = 0;
	base = layout_fragment_shape(&shape, walk->text, fragment);
	for (more = text_shape_next(&shape, &shaped);
	     more > 0;
	     more = text_shape_next(&shape, &shaped)) {
		if (shaped.starts) {
			/* The letter-spacing follows the cluster before, as the character it starts with has it. */
			if (shaped.offset != base)
				pen = layout_pen_advance(pen, after);
			after = layout_letter_after(letter, shaped.code_point);
		}

		/* A ligature's glyph is drawn at its first character; the others it covers draw nothing. */
		code_point = shaped.code_point;

		/* A preserved tab is as wide as several spaces and draws nothing. */
		if (code_point == 0x09U) {
			error = text_glyph(walk->text, &fragment->font, 0x20U, 0, &glyph);
			if (error != 0) {
				walk->error = error;
				return;
			}

			/* Moves the pen past the tab. */
			pen = layout_pen_advance(pen, list_pen_clamp((int64_t)layout_glyph_advance(walk->text, fragment->box, &fragment->font, 0x20U, &glyph) * (int64_t)LIST_TAB_SPACES));
			continue;
		}

		/* Measures the glyph. */
		error = text_shaped_glyph(&shape, &shaped, &glyph);
		if (error != 0) {
			walk->error = error;
			return;
		}

		/*
		 * Places it and moves the pen on by the advance the layout measured.  The painting centres an upright glyph's
		 * em box on its own advance: a glyph whose pen advances further is set in the middle of that room.
		 */
		advance = layout_glyph_advance(walk->text, fragment->box, &fragment->font, code_point, &glyph);
		glyphs[count].code_point = code_point;
		if (vertical == 1)
			glyphs[count].code_point = list_vertical_glyph(walk, fragment, &shaped);
		glyphs[count].x = pen + (advance - (layout_unit)glyph.advance_units) / 2 + (layout_unit)glyph.place_units;
		if (starts != NULL)
			starts[count] = (uint8_t)shaped.starts;
		count++;
		pen = layout_pen_advance(pen, advance);
		if (ends != NULL)
			ends[count - 1U] = pen;
		if (layout_word_separator(code_point))
			pen = layout_pen_advance(pen, word);
		if (glyph.colored)
			colored = 1;
		if (!hidden && glyph.waiting != 0)
			hidden = text_glyph_hidden(walk->text, &glyph);
	}

	/* A piece at a right-to-left level of a reordered line shows its characters from the right. */
	if (ends != NULL)
		list_glyphs_turn(glyphs, ends, count, pen);

	/* The hyphen of a soft hyphen the line wraps after ends the piece, at its left at a right-to-left level. */
	if (fragment->hyphen) {
		error = text_glyph(walk->text, &fragment->font, '-', 0, &glyph);
		if (error != 0) {
			walk->error = error;
			return;
		}

		/* The characters of a right-to-left piece move right to make room for it. */
		glyphs[count].code_point = '-';
		glyphs[count].x = list_pen_sub(fragment->width, (layout_unit)glyph.advance_units);
		if (ends != NULL) {
			for (at = 0; at < count; at++)
				glyphs[at].x = layout_pen_advance(glyphs[at].x, (layout_unit)glyph.advance_units);
			glyphs[count].x = 0;
		}
		if (starts != NULL)
			starts[count] = 1;
		count++;
	}

	/* The text item, faded by the inline boxes around it (the block's own opacity fades it with the block). */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_TEXT;
	item.vertical = vertical;
	item.middle = (fragment->ascent - fragment->descent) / 2;
	item.x = x;
	item.y = baseline;
	item.width = fragment->width;
	item.font = fragment->font;
	item.glyphs = glyphs;
	item.glyph_count = count;
	opacity = list_inline_opacity(walk, fragment->box);

	/* A stretched operator's text takes its place without showing: its box draws the glyph. */
	if (fragment->box->parent != NULL && fragment->box->parent->math_glyph != NULL)
		hidden = 1;

	/* The backgrounds cut to text that reach it go under its shadow. */
	if (walk->fills != NULL && !hidden)
		(void)list_text_fills(walk, fragment->box, &item, opacity);

	/* The text itself draws its colour glyphs in their colours; the fills under it took their shape. */
	item.colored = (uint8_t)colored;

	/* The glyphs take the fill color when it is set, the color otherwise. */
	item.color = fragment->color;
	if (fragment->box->style->text_fill_set)
		item.color = fragment->box->style->text_fill_color;
	if (opacity < 1.0f)
		item.color = (item.color & 0x00ffffffU) | ((uint32_t)((float)(item.color >> 24) * opacity + 0.5f) << 24);

	/* The shadows of the text and of its lines go under both; a blank text without a line casts none. */
	joined = 0;
	lined = fragment->underline != 0;
	shadowed = list_shadow_style(walk, fragment)->text_shadow_count > 0 && !hidden;
	if (shadowed && !lined)
		shadowed = !list_glyphs_blank(glyphs, count);
	if (shadowed) {
		joined = list_text_shadows(walk, fragment, &item, baseline, vertical, opacity, lined);
		if (walk->error != 0)
			return;
	} else if (walk->blur_box == fragment->box && walk->blur_tail == walk->list->items.count &&
	    walk->blur_pins == walk->pin_runs.count) {
		/* A fragment without a shadow (a blank one) keeps the layers open for the next. */
		joined = 1;
	}

	/* The emphasis marks of the glyphs, their shadows under the text with the text's. */
	marked = 0;
	if (!hidden)
		marked = list_emphasis(walk, fragment, &item, starts, opacity, &marks);
	if (walk->error != 0)
		return;
	if (marked && list_shadow_style(walk, fragment)->text_shadow_count > 0) {
		if (joined)
			walk->blur_tail = walk->list->items.count;
		joined = list_text_shadows(walk, fragment, &marks, baseline, vertical, opacity, 0);
		if (walk->error != 0)
			return;
	}

	/* The grounds of the custom highlights over the text go over its shadow and under its glyphs (while its font is waited for too). */
	highlighted = list_highlight_spans(walk, fragment, &reach.spans);
	if (highlighted != 0) {
		reach.count = highlighted;
		measured = list_highlight_measure(walk, fragment, &reach);
		if (measured != 0)
			return;
		list_highlight_grounds(walk, fragment, x, baseline, vertical, opacity, &reach, &item, hidden);
	}

	/* The glyphs, their emphasis marks and their stroke; the text's lines take the color drawn over it. */
	emphasis = NULL;
	if (marked)
		emphasis = &marks;
	if (highlighted != 0)
		decoration = list_highlight_draw(walk, fragment, &item, emphasis, x, baseline, vertical, hidden, opacity, &reach);
	else
		decoration = list_glyphs_draw(walk, fragment, &item, emphasis, hidden, opacity);
	if (walk->error != 0)
		return;

	/* What an input method composes in it, on its grounds (the grounds alone while its font is waited for). */
	list_fragment_marks(walk, fragment, &item, opacity, hidden, vertical);

	/* The lines of its text decoration, and those of its highlights. */
	if (highlighted != 0)
		list_highlight_lines(walk, fragment, &item, x, baseline, decoration, opacity, vertical, &reach);
	else if (fragment->underline != 0)
		list_text_decoration(walk, fragment, glyphs, count, x, baseline, decoration, opacity, vertical, item.middle, NULL);

	/* Where the box's next fragment on the line may join the layers of the shadows. */
	if (joined)
		walk->blur_tail = walk->list->items.count;
}

/*
 * Draws a fragment's glyphs, its emphasis marks (NULL for none) and the
 * stroke over them.  Gives the color the text's lines take: an outline's over
 * an outlined text, else the glyphs'.
 */
static uint32_t
list_glyphs_draw(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *item,
	const struct paint_item *marks,
	int hidden,
	float opacity)
{
	struct paint_item stroke;
	uint32_t decoration;
	float width;
	int error;

	/* Glyphs without alpha are not drawn. */
	if ((item->color >> 24) != 0U && !hidden) {
		error = list_push_text(walk, item);
		if (error != 0) {
			walk->error = error;
			return item->color;
		}
	}
	if (marks != NULL && (marks->color >> 24) != 0U) {
		error = list_push_text(walk, marks);
		if (error != 0) {
			walk->error = error;
			return item->color;
		}
	}

	/* The stroke over them: the glyphs drawn as their outlines, in the stroke color when it is set and the color otherwise. */
	width = fragment->box->style->text_stroke_width;
	decoration = item->color;
	if (width > 0.0f) {
		/* No wider than the outline a glyph is drawn with (a NaN is no width at all). */
		if (width > (float)(TEXT_STROKE_MAX / 256U))
			width = (float)(TEXT_STROKE_MAX / 256U);
		stroke = *item;
		stroke.font.stroke = (unsigned)(width * 256.0f + 0.5f);
		stroke.color = fragment->color;
		if (fragment->box->style->text_stroke_set)
			stroke.color = fragment->box->style->text_stroke_color;
		if (opacity < 1.0f)
			stroke.color = (stroke.color & 0x00ffffffU) | ((uint32_t)((float)(stroke.color >> 24) * opacity + 0.5f) << 24);
		if ((stroke.color >> 24) != 0U && stroke.font.stroke != 0U) {
			/* An outlined text's lines take the outline's color. */
			decoration = stroke.color;
			if (!hidden) {
				error = list_push_text(walk, &stroke);
				if (error != 0) {
					walk->error = error;
					return decoration;
				}
			}
		}
	}

	/* Succeeded: the lines' color. */
	return decoration;
}

/*
 * Draws a fragment's glyphs again where its text node's marks lie on it: each
 * mark's ground over the part of the fragment it covers, then the glyphs in
 * the mark's ink, cut to that part, both faded as the fragment is; a hidden
 * fragment gets the grounds alone.  vertical says how the fragment's line runs
 * (list_fragment).
 */
static void
list_fragment_marks(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *item,
	float opacity,
	int hidden,
	int vertical)
{
	const struct layout_tree *tree;
	const struct layout_mark *mark;
	struct list_area area;
	layout_unit right;
	uint32_t ground;
	size_t index;
	int within;
	int holds;

	/* The tree the walk paints keeps the marks. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	for (index = 0; index < tree->mark_count && walk->error == 0; index++) {
		/* A mark of another node is not drawn here. */
		mark = &tree->marks[index];
		if (mark->node != fragment->box->node)
			continue;

		/* A vertical line's marks lie down its band, and none of them is a caret. */
		if (vertical) {
			within = list_mark_vertical(mark, item, vertical, &area);
			if (within)
				list_mark_draw(walk, mark, item, &area, opacity, hidden);
			continue;
		}

		/* Nor one of a line the fragment's baseline is not in. */
		if (item->y < mark->rect.y || item->y > mark->rect.y + mark->rect.height)
			continue;

		/* A kana input's caret is drawn whole by the fragment of its character, and may reach over the next one's text that shows. */
		holds = mark->caret && mark->middle >= item->x && mark->middle <= item->x + item->width;
		if (mark->caret && !holds && (item->color >> 24) == 0U)
			continue;

		/* Its part across the fragment starts no earlier than the fragment, unless it is a caret's that the text before has drawn none of. */
		area.x = mark->rect.x;
		if (area.x < item->x && (!holds || walk->list->caret_blocked))
			area.x = item->x;

		/* And ends no later. */
		right = mark->rect.x + mark->rect.width;
		if (right > item->x + item->width && !holds)
			right = item->x + item->width;

		/* A mark of this line may lie wholly beside the fragment, and a block caret must show at least a pixel. */
		if (right <= area.x)
			continue;

		/* A block caret needs a pixel at least. */
		if (mark->caret && right - area.x < LAYOUT_UNIT)
			continue;

		/* The part is as tall as the mark. */
		area.y = mark->rect.y;
		area.width = right - area.x;
		area.height = mark->rect.height;

		/* A block caret whose ground does not show keeps the usual line instead. */
		ground = list_faded_color(mark->ground, opacity);
		if (mark->caret && (ground >> 24) == 0U)
			continue;

		/* The part, marked; a kana input's caret drawn so needs no line. */
		list_mark_draw(walk, mark, item, &area, opacity, hidden);
		if (mark->caret)
			walk->list->caret_blocked = 1;
	}
}

/*
 * Finds the part of a vertical line's text item that a mark covers: the mark's
 * width, and of its height what the item runs along, down from its place, or
 * up from it (vertical is 2).  Returns 0 when the mark is of another line, or
 * lies beside the item.
 */
static int
list_mark_vertical(
	const struct layout_mark *mark,
	const struct paint_item *item,
	int vertical,
	struct list_area *area)
{
	layout_unit top;
	layout_unit bottom;

	/* The line's baseline runs through its marks. */
	if (item->x < mark->rect.x || item->x > mark->rect.x + mark->rect.width)
		return 0;

	/* Where the item runs. */
	top = item->y;
	if (vertical == 2)
		top = item->y - item->width;
	bottom = top + item->width;

	/* No more of it than the mark covers. */
	if (mark->rect.y > top)
		top = mark->rect.y;
	if (mark->rect.y + mark->rect.height < bottom)
		bottom = mark->rect.y + mark->rect.height;
	if (bottom <= top)
		return 0;

	/* Succeeded: the part they share. */
	area->x = mark->rect.x;
	area->y = top;
	area->width = mark->rect.width;
	area->height = bottom - top;
	return 1;
}

/* Draws a mark's ground over a part of a text item, and the glyphs in the mark's ink cut to that part unless they are hidden. */
static void
list_mark_draw(
	struct list_walk *walk,
	const struct layout_mark *mark,
	const struct paint_item *item,
	const struct list_area *area,
	float opacity,
	int hidden)
{
	struct paint_item marked;
	uint32_t ground;
	int clear;
	int error;

	/* The ground, which a caret over text that does not show lets what is under it be seen through. */
	ground = list_faded_color(mark->ground, opacity);
	clear = mark->caret && (item->color >> 24) == 0U;
	if (clear)
		ground = list_caret_clear(ground);
	list_rect(walk, area->x, area->y, area->width, area->height, ground);

	/* A fragment whose glyphs do not show (yet) has the ground alone. */
	if (hidden || clear)
		return;

	/* The glyphs over it. */
	list_clip_rect(walk, area);
	marked = *item;
	marked.image = NULL;
	marked.color = list_faded_color(mark->ink, opacity);
	error = list_push_text(walk, &marked);
	if (error != 0)
		walk->error = error;

	/* The cut ends. */
	list_unclip(walk);
}

/* Halves the alpha of a block caret's color where the text does not show, so that what the page shows in its place is read through it. */
static uint32_t
list_caret_clear(
	uint32_t color)
{
	/* The color with half its alpha. */
	return (color & 0x00ffffffU) | ((color >> 25) << 24);
}

/* Fades a color's alpha by an opacity. */
static uint32_t
list_faded_color(
	uint32_t color,
	float opacity)
{
	uint32_t alpha;

	/* A whole opacity keeps the color. */
	if (opacity >= 1.0f)
		return color;

	/* The alpha, rounded. */
	alpha = (uint32_t)((float)(color >> 24) * opacity + 0.5f);
	return (color & 0x00ffffffU) | (alpha << 24);
}

/*
 * Finds the parts of a fragment's text the custom highlights cover: the
 * first of its spans that overlap the fragment, and how many do (0 without
 * any).
 */
static size_t
list_highlight_spans(
	const struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct layout_highlight_span **spans)
{
	const struct layout_tree *tree;
	const struct layout_highlights *highlights;
	const struct layout_highlight_text *text;
	const struct layout_highlight_span *all;
	const struct dom_node *node;
	size_t low;
	size_t high;
	size_t middle;
	size_t count;
	size_t end;

	/* Only a text node's glyphs are highlighted (a list marker and an ellipsis are of no text). */
	*spans = NULL;
	tree = walk->source != NULL ? walk->source : walk->tree;
	highlights = tree->highlights;
	node = fragment->box->node;
	if (highlights == NULL || node == NULL || node->type != DOM_TEXT)
		return 0;

	/* The node's parts, found among the texts by its address. */
	low = 0;
	high = highlights->texts.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		text = wb_vector_at(&highlights->texts, middle);
		if ((uintptr_t)text->node < (uintptr_t)node)
			low = middle + 1U;
		else
			high = middle;
	}
	if (low >= highlights->texts.count)
		return 0;
	text = wb_vector_at(&highlights->texts, low);
	if (text->node != node)
		return 0;

	/* The first of its spans that ends past the fragment's start (the spans are in order and apart). */
	all = (const struct layout_highlight_span *)highlights->spans.items + text->first;
	low = 0;
	high = text->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (all[middle].to <= fragment->source)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Those that start before the fragment's end. */
	end = fragment->source + fragment->source_length;
	for (count = 0; low + count < text->count && all[low + count].from < end; count++)
		continue;
	*spans = all + low;
	return count;
}

/*
 * Measures where the edges of each span's part in a fragment fall along its
 * line.  0, or ENOMEM (also set as the walk's error).
 */
static int
list_highlight_measure(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	struct list_reach *reach)
{
	const struct layout_tree *tree;
	layout_unit from;
	layout_unit to;
	size_t index;
	size_t start;
	size_t end;

	reach->offsets = wb_arena_alloc(&walk->list->arena, 2U * reach->count * sizeof(*reach->offsets));
	reach->distances = wb_arena_alloc(&walk->list->arena, 2U * reach->count * sizeof(*reach->distances));
	if (reach->offsets == NULL || reach->distances == NULL) {
		walk->error = ENOMEM;
		return ENOMEM;
	}

	/* Each span's part, cut to the fragment; at a right-to-left level its start is at its right. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	for (index = 0; index < reach->count; index++) {
		start = reach->spans[index].from;
		if (start < fragment->source)
			start = fragment->source;
		end = reach->spans[index].to;
		if (end > fragment->source + fragment->source_length)
			end = fragment->source + fragment->source_length;
		layout_fragment_part(tree, fragment, start, end, &from, &to);
		reach->offsets[2U * index] = start;
		reach->offsets[2U * index + 1U] = end;
		reach->distances[2U * index] = from;
		reach->distances[2U * index + 1U] = to;
		if ((fragment->level & 1) != 0) {
			reach->distances[2U * index] = to;
			reach->distances[2U * index + 1U] = from;
		}
	}

	/* Succeeded: the edges are measured. */
	return 0;
}

/* Gives where a place in a fragment's text falls along its line: an end of the fragment, or a measured edge of a span. */
static layout_unit
list_highlight_edge(
	const struct layout_fragment *fragment,
	const struct list_reach *reach,
	size_t offset)
{
	size_t low;
	size_t high;
	size_t middle;
	int turned;

	/* The fragment's own ends, the start at the right at a right-to-left level. */
	turned = fragment->level & 1;
	if (offset <= fragment->source) {
		if (turned)
			return fragment->width;
		return 0;
	}
	if (offset >= fragment->source + fragment->source_length) {
		if (turned)
			return 0;
		return fragment->width;
	}

	/* A span's edge, found among them (the spans are in order and apart). */
	low = 0;
	high = 2U * reach->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (reach->offsets[middle] < offset)
			low = middle + 1U;
		else
			high = middle;
	}
	return reach->distances[low];
}

/*
 * Gives the part of the line the units [start, end) of a fragment's text take,
 * from its left (its start in a vertical line); each end is one of the
 * fragment's or an edge of a span.
 */
static void
list_highlight_along(
	const struct layout_fragment *fragment,
	const struct list_reach *reach,
	size_t start,
	size_t end,
	layout_unit *from,
	layout_unit *to)
{
	/* A collapsed run of white space is all one. */
	if (fragment->unit == SIZE_MAX) {
		*from = 0;
		*to = fragment->width;
		return;
	}
	*from = list_highlight_edge(fragment, reach, start);
	*to = list_highlight_edge(fragment, reach, end);

	/* At a right-to-left level the part runs from the right. */
	if ((fragment->level & 1) != 0) {
		*from = list_highlight_edge(fragment, reach, end);
		*to = list_highlight_edge(fragment, reach, start);
	}
}

/* Gives the area of a fragment's content box over the units [start, end) of its text node's data. */
static void
list_highlight_area(
	const struct layout_fragment *fragment,
	const struct list_reach *reach,
	layout_unit x,
	layout_unit baseline,
	int vertical,
	size_t start,
	size_t end,
	struct list_area *area)
{
	layout_unit from;
	layout_unit to;

	/* How far along the line the part is. */
	list_highlight_along(fragment, reach, start, end, &from, &to);

	/* A horizontal line: the baseline is under the ascent. */
	if (vertical == 0) {
		area->x = x + from;
		area->y = baseline - fragment->ascent;
		area->width = to - from;
		area->height = fragment->ascent + fragment->descent;
		return;
	}

	/* A vertical line that runs down, and one that runs up from the bottom. */
	if (vertical == 1) {
		area->x = x - fragment->descent;
		area->y = baseline + from;
	} else {
		area->x = x - fragment->ascent;
		area->y = baseline - to;
	}
	area->width = fragment->ascent + fragment->descent;
	area->height = to - from;
}

/*
 * Paints the grounds and the shadows of the custom highlights over a
 * fragment, one highlight after another in their painting order; the
 * neighbouring parts of one highlight make one rectangle.  A hidden fragment
 * gets the grounds alone.
 */
static void
list_highlight_grounds(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit x,
	layout_unit baseline,
	int vertical,
	float opacity,
	const struct list_reach *reach,
	const struct paint_item *item,
	int hidden)
{
	const struct layout_highlights *highlights;
	const struct layout_highlight_span *spans;
	const struct layout_highlight_style *style;
	const struct layout_highlight_style *run_style;
	struct list_area area;
	uint32_t painted;
	uint32_t rank;
	size_t index;
	size_t run_start;
	size_t run_end;
	size_t count;
	int found;
	int after;

	highlights = list_highlights(walk);
	spans = reach->spans;
	count = reach->count;

	/* Each rank over the fragment, the lowest first. */
	painted = 0;
	after = 0;
	while (walk->error == 0) {
		/* The next rank above the one painted last. */
		found = list_highlight_rank(highlights, spans, count, after, painted, &rank);
		if (!found)
			return;
		painted = rank;
		after = 1;

		/* Its parts, the neighbouring ones of one style made one. */
		run_style = NULL;
		run_start = 0;
		run_end = 0;
		for (index = 0; index < count; index++) {
			style = list_highlight_of(highlights, &spans[index], rank);
			if (style != NULL && (style->declared & CSS_HIGHLIGHT_BACKGROUND) == 0U)
				style = NULL;

			/* A part that goes on from the run makes it longer. */
			if (style != NULL && run_style == style && spans[index].from == run_end) {
				run_end = spans[index].to;
				continue;
			}

			/* The run before is painted, and a new one begins. */
			if (run_style != NULL) {
				list_highlight_area(fragment, reach, x, baseline, vertical, run_start, run_end, &area);
				list_rect(walk, area.x, area.y, area.width, area.height, list_faded_color(run_style->background, opacity));
			}
			run_style = style;
			run_start = spans[index].from;
			run_end = spans[index].to;
		}
		if (run_style != NULL) {
			list_highlight_area(fragment, reach, x, baseline, vertical, run_start, run_end, &area);
			list_rect(walk, area.x, area.y, area.width, area.height, list_faded_color(run_style->background, opacity));
		}

		/* Its shadows go over its grounds, under the glyphs. */
		for (index = 0; index < count && !hidden && walk->error == 0; index++) {
			style = list_highlight_of(highlights, &spans[index], rank);
			if (style != NULL && (style->declared & CSS_HIGHLIGHT_SHADOW) != 0U)
				list_highlight_shadows(walk, fragment, reach, item, &spans[index], style, opacity);
		}
	}
}

/*
 * Puts a highlight's text shadows under the glyphs of one span of a fragment,
 * the last of the list drawn first: a sharp one as the glyphs moved and in its
 * color, a blurred one in a group of its own that blurs it.  The glyphs are
 * those of the span, not cut to it: a shadow reaches past its glyph.
 */
static void
list_highlight_shadows(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct list_reach *reach,
	const struct paint_item *item,
	const struct layout_highlight_span *span,
	const struct layout_highlight_style *style,
	float opacity)
{
	const struct css_shadow *given;
	struct paint_item shadow;
	struct paint_glyph *glyphs;
	layout_unit from;
	layout_unit to;
	size_t start;
	size_t count;
	size_t at;
	uint32_t color;
	int index;
	int error;

	/* The span's glyphs: those whose places fall in its part of the line. */
	list_highlight_along(fragment, reach, span->from, span->to, &from, &to);
	glyphs = wb_arena_alloc(&walk->list->arena, item->glyph_count * sizeof(*glyphs) + 1U);
	if (glyphs == NULL) {
		walk->error = ENOMEM;
		return;
	}
	count = 0;
	for (at = 0; at < item->glyph_count; at++) {
		if (item->glyphs[at].x >= from - 1 && item->glyphs[at].x < to - 1)
			glyphs[count++] = item->glyphs[at];
	}
	if (count == 0)
		return;

	/* The shadows that show, each moved, in its color (currentcolor the highlight's) and faded. */
	for (index = style->shadow_count - 1; index >= 0 && walk->error == 0; index--) {
		given = &style->shadows[index];
		color = given->color;
		if (color == CSS_CURRENT_COLOR)
			color = style->color;
		shadow = *item;
		shadow.colored = 0;
		shadow.glyphs = glyphs;
		shadow.glyph_count = count;
		shadow.x += layout_from_px(given->x);
		shadow.y += layout_from_px(given->y);
		shadow.color = list_faded_color(color, opacity);
		if ((shadow.color >> 24) == 0U)
			continue;

		/* A sharp one is the glyphs; a blurred one stands in a group that blurs it. */
		start = walk->list->items.count;
		if (given->blur > 0.0f)
			list_blur_begin(walk, &shadow, given->blur);
		if (walk->error != 0)
			return;
		error = list_push_text(walk, &shadow);
		if (error != 0) {
			walk->error = error;
			return;
		}
		if (given->blur > 0.0f)
			list_group_end(walk, start, NULL, NULL, 0, 1.0f);
	}
}

/* Gives the custom highlights of the tree the walk paints. */
static const struct layout_highlights *
list_highlights(
	const struct list_walk *walk)
{
	const struct layout_tree *tree;

	tree = walk->source != NULL ? walk->source : walk->tree;
	return tree->highlights;
}

/* Finds the lowest rank over some of the spans above painted (any rank before the first is painted, after 0). */
static int
list_highlight_rank(
	const struct layout_highlights *highlights,
	const struct layout_highlight_span *spans,
	size_t count,
	int after,
	uint32_t painted,
	uint32_t *rank)
{
	const struct layout_highlight_layer *layers;
	size_t index;
	size_t layer;
	int found;

	/* A span's layers are in ascending ranks: its first one above is its lowest. */
	layers = highlights->layers.items;
	found = 0;
	*rank = 0;
	for (index = 0; index < count; index++) {
		for (layer = spans[index].first; layer < spans[index].first + spans[index].count; layer++) {
			if (after && layers[layer].rank <= painted)
				continue;
			if (!found || layers[layer].rank < *rank)
				*rank = layers[layer].rank;
			found = 1;
			break;
		}
	}

	/* Succeeded: tells whether there is one. */
	return found;
}

/* Gives the style the highlight of a rank has over a span, or NULL when it does not cover it. */
static const struct layout_highlight_style *
list_highlight_of(
	const struct layout_highlights *highlights,
	const struct layout_highlight_span *span,
	uint32_t rank)
{
	const struct layout_highlight_layer *layers;
	size_t layer;

	layers = highlights->layers.items;
	for (layer = span->first; layer < span->first + span->count; layer++) {
		if (layers[layer].rank == rank)
			return (const struct layout_highlight_style *)highlights->styles.items + layers[layer].style;
	}

	/* The highlight of the rank is not over the span. */
	return NULL;
}

/* Finds the color of a span's text: that of its highest highlight that declares one.  0 when none does. */
static int
list_highlight_ink(
	const struct layout_highlights *highlights,
	const struct layout_highlight_span *span,
	uint32_t *ink)
{
	const struct layout_highlight_layer *layers;
	const struct layout_highlight_style *style;
	size_t layer;

	/* From the highest layer down. */
	layers = highlights->layers.items;
	for (layer = span->first + span->count; layer > span->first; layer--) {
		style = (const struct layout_highlight_style *)highlights->styles.items + layers[layer - 1U].style;
		if ((style->declared & (CSS_HIGHLIGHT_COLOR | CSS_HIGHLIGHT_COLOR_CURRENT)) == CSS_HIGHLIGHT_COLOR) {
			*ink = style->color;
			return 1;
		}
	}

	/* No highlight over the span declares a color of its own. */
	return 0;
}

/*
 * Gives the part of a fragment's text from at on that is drawn one way: up to
 * the next span, or the span over it.  Its glyphs are recolored by a highlight
 * that declares a color, and over an element whose text is filled or stroked
 * of its own by any highlight; its lines (lines) only by a declared color.
 * *index is the first span that may reach past at.
 */
static void
list_highlight_part(
	const struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct layout_highlight_span *spans,
	size_t count,
	int lines,
	size_t at,
	size_t *index,
	struct list_piece *part)
{
	const struct css_style *style;
	uint32_t ink;
	size_t end;
	int declared;
	int recolored;

	end = fragment->source + fragment->source_length;
	while (*index < count && spans[*index].to <= at)
		(*index)++;
	part->start = at;
	part->recolored = 0;
	part->ink = 0;

	/* A stretch no span covers, up to the next one, is drawn as the element's. */
	if (*index >= count || spans[*index].from > at) {
		part->end = end;
		if (*index < count && spans[*index].from < end)
			part->end = spans[*index].from;
		return;
	}

	/* The span's, in the color a highlight declares, else the text's own. */
	part->end = spans[*index].to;
	if (part->end > end)
		part->end = end;
	ink = fragment->color;
	declared = list_highlight_ink(list_highlights(walk), &spans[*index], &ink);
	recolored = declared;
	style = fragment->box->style;
	if (!lines && (style->text_fill_set || style->text_stroke_width > 0.0f))
		recolored = 1;
	if (recolored) {
		part->recolored = 1;
		part->ink = ink;
	}
}

/* Gives the piece of a fragment's text from at on, the neighbouring parts drawn alike made one.  0 past the fragment's end. */
static int
list_highlight_piece(
	const struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct layout_highlight_span *spans,
	size_t count,
	int lines,
	size_t at,
	size_t *index,
	struct list_piece *piece)
{
	struct list_piece next;
	size_t end;

	end = fragment->source + fragment->source_length;
	if (at >= end)
		return 0;
	list_highlight_part(walk, fragment, spans, count, lines, at, index, piece);

	/* Goes on while the part after is drawn alike. */
	while (piece->end < end) {
		list_highlight_part(walk, fragment, spans, count, lines, piece->end, index, &next);
		if (next.recolored != piece->recolored || next.ink != piece->ink)
			break;
		piece->end = next.end;
	}

	/* Succeeded: the piece is given. */
	return 1;
}

/*
 * Gives the area a fragment is cut to for the units [start, end) of its text:
 * that part of the line, wider across it for the ink of the glyphs and the
 * lines, and past the fragment's ends where it reaches them (the inner edges
 * are the part's own, each pixel going to one side).  0 when the part is empty.
 */
static int
list_highlight_cut(
	const struct layout_fragment *fragment,
	const struct list_reach *reach,
	layout_unit x,
	layout_unit baseline,
	int vertical,
	size_t start,
	size_t end,
	struct list_area *area)
{
	layout_unit size;
	layout_unit top;

	list_highlight_area(fragment, reach, x, baseline, vertical, start, end, area);
	size = layout_from_px(fragment->font.size);

	/* A horizontal line. */
	if (vertical == 0) {
		if (area->width <= 0 && fragment->width > 0)
			return 0;
		area->y -= 2 * size;
		area->height += 4 * size;
		if (area->x <= x) {
			area->x -= size;
			area->width += size;
		}
		if (area->x + area->width >= x + fragment->width)
			area->width += size;
		return 1;
	}

	/* A vertical one, whose line starts at the baseline's place going down, or ends there going up. */
	if (area->height <= 0 && fragment->width > 0)
		return 0;
	area->x -= 2 * size;
	area->width += 4 * size;
	top = baseline;
	if (vertical == 2)
		top = baseline - fragment->width;
	if (area->y <= top) {
		area->y -= size;
		area->height += size;
	}
	if (area->y + area->height >= top + fragment->width)
		area->height += size;
	return 1;
}

/*
 * Narrows a text item to the glyphs that may reach into an area, from the
 * glyph *first on: those of a horizontal left-to-right fragment are in the
 * order of their places, and the pieces come in order.  Another fragment's are
 * all kept.
 */
static void
list_highlight_narrow(
	const struct layout_fragment *fragment,
	int vertical,
	layout_unit x,
	const struct list_area *area,
	size_t *first,
	struct paint_item *item)
{
	layout_unit reach;
	layout_unit from;
	layout_unit to;
	size_t last;

	if (vertical != 0 || (fragment->level & 1) != 0)
		return;
	reach = 2 * layout_from_px(fragment->font.size);
	from = area->x - x - reach;
	to = area->x + area->width - x + reach;
	while (*first < item->glyph_count && item->glyphs[*first].x < from)
		(*first)++;
	for (last = *first; last < item->glyph_count && item->glyphs[last].x <= to; last++)
		continue;
	item->glyphs += *first;
	item->glyph_count = last - *first;
}

/*
 * Draws the glyphs, the emphasis marks and the stroke of a fragment with
 * custom highlights: each piece cut to its part and drawn once, as the
 * element's or in the highlights' color without a stroke.  A hidden fragment
 * draws none of them.  Gives the color the element's own lines take.
 */
static uint32_t
list_highlight_draw(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *item,
	const struct paint_item *marks,
	layout_unit x,
	layout_unit baseline,
	int vertical,
	int hidden,
	float opacity,
	const struct list_reach *reach)
{
	struct list_piece piece;
	struct list_area area;
	struct paint_item part;
	struct paint_item marked;
	uint32_t decoration;
	size_t index;
	size_t first;
	size_t at;
	size_t end;
	int found;
	int error;

	/* The color the element's own lines take: a hidden drawing gives it and draws nothing. */
	decoration = list_glyphs_draw(walk, fragment, item, NULL, 1, opacity);

	end = fragment->source + fragment->source_length;
	index = 0;
	first = 0;
	for (at = fragment->source; walk->error == 0; at = piece.end) {
		found = list_highlight_piece(walk, fragment, reach->spans, reach->count, 0, at, &index, &piece);
		if (!found)
			break;

		/* The whole fragment drawn as the element's is drawn uncut. */
		if (!piece.recolored && piece.start == fragment->source && piece.end >= end) {
			(void)list_glyphs_draw(walk, fragment, item, marks, hidden, opacity);
			break;
		}

		/* The piece's part of the line, and the glyphs that may reach into it. */
		found = list_highlight_cut(fragment, reach, x, baseline, vertical, piece.start, piece.end, &area);
		if (!found)
			continue;
		part = *item;
		list_highlight_narrow(fragment, vertical, x, &area, &first, &part);

		/* As the element's, or in the highlights' color. */
		list_clip_rect(walk, &area);
		if (!piece.recolored) {
			(void)list_glyphs_draw(walk, fragment, &part, marks, hidden, opacity);
		} else if (!hidden) {
			part.color = list_faded_color(piece.ink, opacity);
			if ((part.color >> 24) != 0U) {
				error = list_push_text(walk, &part);
				if (error != 0)
					walk->error = error;
			}
			if (marks != NULL && (part.color >> 24) != 0U && walk->error == 0) {
				marked = *marks;
				marked.color = part.color;
				error = list_push_text(walk, &marked);
				if (error != 0)
					walk->error = error;
			}
		}
		list_unclip(walk);
	}

	/* Succeeded: the lines' color. */
	return decoration;
}

/*
 * Draws the lines over a highlighted fragment: the element's own, in the color
 * a highlight declares where one does, then those of the highlights, the
 * lowest first.  color is the one the element's own lines take elsewhere.
 */
static void
list_highlight_lines(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *item,
	layout_unit x,
	layout_unit baseline,
	uint32_t color,
	float opacity,
	int vertical,
	const struct list_reach *reach)
{
	static const int lines[3] = { CSS_DECORATION_UNDERLINE, CSS_DECORATION_OVERLINE, CSS_DECORATION_LINE_THROUGH };
	const struct layout_highlights *highlights;
	const struct layout_highlight_style *style;
	struct list_line_look look;
	struct list_piece piece;
	struct list_area area;
	struct paint_item part;
	const uint32_t *forced;
	uint32_t faded;
	uint32_t painted;
	uint32_t rank;
	uint32_t ink;
	size_t index;
	size_t first;
	size_t at;
	size_t end;
	size_t count;
	const struct layout_highlight_span *spans;
	int kind;
	int after;
	int found;

	highlights = list_highlights(walk);
	spans = reach->spans;
	count = reach->count;
	end = fragment->source + fragment->source_length;

	/* The element's own lines, cut where the highlights give their color. */
	index = 0;
	first = 0;
	for (at = fragment->source; fragment->underline != 0 && walk->error == 0; at = piece.end) {
		found = list_highlight_piece(walk, fragment, spans, count, 1, at, &index, &piece);
		if (!found)
			break;
		if (!piece.recolored && piece.start == fragment->source && piece.end >= end) {
			list_text_decoration(walk, fragment, item->glyphs, item->glyph_count, x, baseline, color, opacity, vertical, item->middle, NULL);
			break;
		}
		found = list_highlight_cut(fragment, reach, x, baseline, vertical, piece.start, piece.end, &area);
		if (!found)
			continue;
		part = *item;
		list_highlight_narrow(fragment, vertical, x, &area, &first, &part);
		faded = list_faded_color(piece.ink, opacity);
		forced = NULL;
		if (piece.recolored)
			forced = &faded;
		list_clip_rect(walk, &area);
		list_text_decoration(walk, fragment, part.glyphs, part.glyph_count, x, baseline, color, opacity, vertical, item->middle, forced);
		list_unclip(walk);
	}

	/* The highlights' lines, rank by rank, each cut to its spans. */
	painted = 0;
	after = 0;
	while (walk->error == 0) {
		found = list_highlight_rank(highlights, spans, count, after, painted, &rank);
		if (!found)
			return;
		painted = rank;
		after = 1;
		first = 0;
		for (index = 0; index < count && walk->error == 0; index++) {
			style = list_highlight_of(highlights, &spans[index], rank);
			if (style == NULL || (style->declared & CSS_HIGHLIGHT_DECORATION) == 0U || style->lines == 0)
				continue;
			found = list_highlight_cut(fragment, reach, x, baseline, vertical, spans[index].from, spans[index].to, &area);
			if (!found)
				continue;
			part = *item;
			list_highlight_narrow(fragment, vertical, x, &area, &first, &part);

			/* The line's look; without a color of its own it takes the text's where it is. */
			look.style = style->line_style;
			look.color = style->line_color;
			if (style->line_current) {
				ink = fragment->color;
				(void)list_highlight_ink(highlights, &spans[index], &ink);
				look.color = ink;
			}
			look.color = list_faded_color(look.color, opacity);
			look.thickness_kind = style->line_thickness_kind;
			look.thickness = style->line_thickness;
			look.offset = style->line_offset;
			list_clip_rect(walk, &area);
			for (kind = 0; kind < 3; kind++) {
				if ((style->lines & lines[kind]) != 0)
					list_deco_draw(walk, fragment, part.glyphs, part.glyph_count, x, baseline, vertical, item->middle, lines[kind], &look);
			}
			list_unclip(walk);
		}
	}
}

/*
 * Makes the item of a text item's emphasis marks: one mark beside each
 * character that is marked, its middle beside the middle of the
 * character's advance, past the ascent or the descent of the fragment's
 * font.  Tells whether there is one; sets the walk's error when out of
 * memory or when a glyph cannot be measured.
 */
static int
list_emphasis(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *text,
	const uint8_t *starts,
	float opacity,
	struct paint_item *marks)
{
	const struct css_style *style;
	struct paint_glyph *glyphs;
	struct text_metrics metrics;
	struct text_font font;
	struct text_glyph mark;
	struct text_glyph glyph;
	layout_unit distance;
	layout_unit half;
	uint32_t code_point;
	uint32_t original;
	uint32_t color;
	size_t count;
	size_t index;
	int ascender;
	int error;

	/* Most text has no marks. */
	style = layout_emphasis_style(walk->first_line, fragment->box);
	if (style->text_emphasis_mark == CSS_EMPHASIS_NONE || starts == NULL || text->glyph_count == 0 || text->font.size == 0.0f)
		return 0;
	code_point = layout_emphasis_code_point(style, text->vertical != 0);
	if (code_point == 0U)
		return 0;

	/* The marks' font, its mark and its height. */
	layout_emphasis_font(&text->font, &font);
	error = text_font_metrics(walk->text, &font, &metrics);
	if (error == 0)
		error = text_glyph(walk->text, &font, code_point, 0, &mark);
	if (error != 0) {
		walk->error = error;
		return 0;
	}

	/* At most one mark a glyph. */
	glyphs = wb_arena_alloc(&walk->list->arena, text->glyph_count * sizeof(struct paint_glyph));
	if (glyphs == NULL) {
		walk->error = ENOMEM;
		return 0;
	}

	/* A mark beside the first glyph of each cluster that is marked, a ligature's glyph taking one. */
	count = 0;
	for (index = 0; index < text->glyph_count; index++) {
		original = text->glyphs[index].code_point;
		if (TEXT_GLYPH_IS_UPRIGHT(original))
			original -= TEXT_GLYPH_UPRIGHT;
		if (TEXT_GLYPH_IS_PLAIN(original))
			original -= TEXT_GLYPH_PLAIN;
		original = text_glyph_unsmall(original);
		if (original < TEXT_GLYPH_NUMBERED) {
			if (!starts[index] || !layout_emphasis_marked(original))
				continue;
		}

		/* The middles of the two advances meet. */
		error = text_glyph(walk->text, &text->font, text->glyphs[index].code_point, 0, &glyph);
		if (error != 0) {
			walk->error = error;
			return 0;
		}
		glyphs[count].code_point = code_point;
		if (text->vertical == 1 && code_point < TEXT_UPRIGHT_LIMIT)
			glyphs[count].code_point = TEXT_GLYPH_UPRIGHT + code_point;
		glyphs[count].x = text->glyphs[index].x + ((layout_unit)glyph.advance_units - (layout_unit)mark.advance_units) / 2;
		count++;
	}
	if (count == 0)
		return 0;

	/*
	 * The side of the font the marks stand on: the ascender's is the top of
	 * a horizontal line, the right of a clockwise vertical one and the left
	 * of a counterclockwise one.
	 */
	if (text->vertical == 0)
		ascender = !style->text_emphasis_under;
	else if (text->vertical == 1)
		ascender = !style->text_emphasis_left;
	else
		ascender = style->text_emphasis_left;

	/* How far the marks' baseline is from the text's on that side. */
	if (ascender)
		distance = fragment->ascent + (layout_unit)metrics.descent * LAYOUT_UNIT;
	else
		distance = fragment->descent + (layout_unit)metrics.ascent * LAYOUT_UNIT;

	/* The item: the text's place, moved across the line to the marks' baseline. */
	*marks = *text;
	marks->colored = (uint8_t)mark.colored;
	marks->font = font;
	marks->glyphs = glyphs;
	marks->glyph_count = count;
	if (text->vertical == 0) {
		marks->y += ascender ? -distance : distance;
	} else if (text->vertical == 2) {
		marks->x += ascender ? -distance : distance;
	} else {
		/* Upright marks stand about their middle, half their em past the text. */
		half = layout_from_px(font.size / 2.0f);
		marks->middle = ascender ? fragment->ascent + half : -(fragment->descent + half);
	}

	/* The marks take the text's color or their own, faded as the text is. */
	color = style->text_emphasis_color;
	if (style->text_emphasis_current_color)
		color = fragment->color;
	if (opacity < 1.0f)
		color = (color & 0x00ffffffU) | ((uint32_t)((float)(color >> 24) * opacity + 0.5f) << 24);
	marks->color = color;

	/* Succeeded: there are marks to draw. */
	return 1;
}

/* Tells whether a run of glyphs draws no ink: none, or only spaces. */
static int
list_glyphs_blank(
	const struct paint_glyph *glyphs,
	size_t count)
{
	uint32_t character;
	size_t index;

	for (index = 0; index < count; index++) {
		character = text_glyph_unsmall(glyphs[index].code_point);
		if (character != 0x20U && character != 0xa0U && character != 0x3000U)
			return 0;
	}
	return 1;
}

/*
 * Puts a fragment's text shadows under its glyphs, the last of the list drawn
 * first: a sharp one as the glyphs moved and in its color, a blurred one in a
 * group of its own that blurs it (one color to a group).  The shadows up to
 * the last blurred one join the layers of the same shadows of the box's
 * fragments before it on the line when they can (list_blur_join); the sharp
 * ones after it go on at the end of the list.  A transparent shadow is left
 * out.  With lined set, each shadow is of the fragment's underline, overline
 * and line-through too.  Tells whether the shadows are in layers the box's next fragment on
 * the line may join: there are blurred ones.
 */
static int
list_text_shadows(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *item,
	layout_unit baseline,
	int vertical,
	float opacity,
	int lined)
{
	const struct css_style *style;
	const struct css_shadow *from;
	struct paint_item shadows[CSS_SHADOWS];
	float blurs[CSS_SHADOWS];
	size_t start;
	uint32_t color;
	int index;
	int count;
	int layers;
	int joined;

	/* The shadows that show, in the order they are drawn (currentcolor the text's color), faded by the inline boxes around the text. */
	style = list_shadow_style(walk, fragment);
	count = 0;
	layers = 0;
	for (index = style->text_shadow_count - 1; index >= 0; index--) {
		from = &style->text_shadows[index];
		color = from->color == CSS_CURRENT_COLOR ? fragment->color : from->color;
		shadows[count] = *item;
		shadows[count].colored = 0;
		shadows[count].x += layout_from_px(from->x);
		shadows[count].y += layout_from_px(from->y);
		shadows[count].color = color;
		if (opacity < 1.0f)
			shadows[count].color = (color & 0x00ffffffU) | ((uint32_t)((float)(color >> 24) * opacity + 0.5f) << 24);
		if ((shadows[count].color >> 24) == 0U)
			continue;
		blurs[count] = from->blur;
		count++;
		if (from->blur > 0.0f)
			layers = count;
	}

	/* The shadows up to the last blurred one join the layers before them on the line when they can. */
	joined = 0;
	if (layers > 0)
		joined = list_blur_join(walk, fragment, baseline, vertical, shadows, blurs, layers, lined);
	if (walk->error != 0)
		return 0;

	/* The others: each shadow not joined, a blurred one in a group of its own and a sharp one as it is. */
	for (index = joined ? layers : 0; index < count; index++) {
		start = walk->list->items.count;
		if (blurs[index] > 0.0f) {
			list_blur_begin(walk, &shadows[index], blurs[index]);
			if (walk->error != 0)
				return 0;
		}
		list_shadow_draw(walk, fragment, &shadows[index], vertical, lined);
		if (walk->error != 0)
			return 0;
		if (blurs[index] > 0.0f) {
			list_group_end(walk, start, NULL, NULL, 0, 1.0f);
			if (walk->error != 0)
				return 0;
		}
		if (index < layers) {
			/* A layer: the next fragment's items go in front of a group's end, past a sharp one's items. */
			walk->blur_start[index] = start;
			walk->blur_end[index] = walk->list->items.count;
			if (blurs[index] > 0.0f)
				walk->blur_end[index]--;
		}
	}
	if (joined)
		return 1;

	/* New layers the box's next fragment on the line may join, or none. */
	walk->blur_box = NULL;
	if (layers == 0)
		return 0;
	walk->blur_box = fragment->box;
	walk->blur_line = baseline;
	walk->blur_vertical = vertical;
	walk->blur_layers = layers;
	walk->blur_pins = walk->pin_runs.count;
	return 1;
}

/*
 * The style whose text shadows a fragment is drawn with: on the first line of a block with a ::first-line style, the
 * ::first-line's when the fragment's box has the block's shadows (it inherits them, as it inherits the color the
 * layout gives it from there), its box's otherwise.
 */
static const struct css_style *
list_shadow_style(
	const struct list_walk *walk,
	const struct layout_fragment *fragment)
{
	const struct css_style *own;
	const struct css_style *block;

	own = fragment->box->style;
	if (walk->first_line == NULL)
		return own;
	block = walk->first_line->style;
	if (own->text_shadow_count != block->text_shadow_count ||
	    memcmp(own->text_shadows, block->text_shadows, sizeof(own->text_shadows)) != 0)
		return own;
	return walk->first_line->first_line_style;
}

/*
 * Puts a fragment's shadows up to the last blurred one (count of them, in the
 * order they are drawn, blurs their blur radii) into the layers of the same
 * shadows of its box's fragments before it on the line, a blurred one in front
 * of its group's end and a sharp one past the layer's items, when nothing but
 * those fragments came after the layers (and not too much of it), and fits the
 * groups again (the shadows with the fragment's lines when lined is set).  Tells whether it did.
 */
static int
list_blur_join(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit baseline,
	int vertical,
	const struct paint_item *shadows,
	const float *blurs,
	int count,
	int lined)
{
	struct paint_item moved;
	struct paint_item *base;
	size_t first;
	size_t added;
	int group;
	int later;

	if (walk->blur_box != fragment->box || walk->blur_line != baseline || walk->blur_vertical != vertical ||
	    walk->blur_layers != count || walk->blur_tail != walk->list->items.count ||
	    walk->blur_pins != walk->pin_runs.count || walk->list->items.count - walk->blur_end[0] > LIST_BLUR_JOIN_MAX)
		return 0;

	for (group = 0; group < count; group++) {
		/* The shadow's items are added at the end, then moved one by one to where its layer takes them. */
		first = walk->list->items.count;
		list_shadow_draw(walk, fragment, &shadows[group], vertical, lined);
		if (walk->error != 0)
			return 0;
		base = wb_vector_at(&walk->list->items, 0);
		for (added = 0; first + added < walk->list->items.count; added++) {
			moved = base[first + added];
			memmove(&base[walk->blur_end[group] + added + 1U], &base[walk->blur_end[group] + added],
			    (first - walk->blur_end[group]) * sizeof(*base));
			base[walk->blur_end[group] + added] = moved;
		}
		walk->blur_end[group] += added;

		/* The layers after it moved with what they hold. */
		for (later = group + 1; later < count; later++) {
			walk->blur_start[later] += added;
			walk->blur_end[later] += added;
		}
		if (blurs[group] > 0.0f)
			list_group_fit(walk, walk->blur_start[group], walk->blur_end[group]);
	}
	return 1;
}

/*
 * Draws one shadow of a fragment: the glyphs of shadow, moved and colored as the shadow is, unless they are all blank,
 * and with lined set the fragment's decoration at the same move, every line in the shadow's color.
 */
static void
list_shadow_draw(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_item *shadow,
	int vertical,
	int lined)
{
	int blank;
	int error;

	/* The glyphs. */
	blank = list_glyphs_blank(shadow->glyphs, shadow->glyph_count);
	if (!blank) {
		error = list_push_text(walk, shadow);
		if (error != 0) {
			walk->error = error;
			return;
		}
	}

	/* The lines, along the moved baseline; the shadow's color has the opacity in it. */
	if (lined) {
		list_text_decoration(walk, fragment, shadow->glyphs, shadow->glyph_count, shadow->x, shadow->y, shadow->color, 1.0f,
		    vertical, shadow->middle, &shadow->color);
	}
}

/*
 * The geometry of one fragment's text decoration, in pixels as floats where
 * the pattern needs them and in layout units where it is snapped: the
 * thickness (thickness), the height of a solid or double line (line), the side
 * of a dot or a dash (dot), the gap between the lines of a double one (gap),
 * and the wavelength and the amplitude of a wavy one.
 */
struct list_deco {
	int style;
	uint32_t color;
	float thickness;
	layout_unit line;
	layout_unit dot;
	layout_unit gap;
	float wavelength;
	float amplitude;
	/* The turn of a vertical line's decoration (1 clockwise, 2 counterclockwise; 0 none): see list_deco_rect. */
	int turn;
};

/*
 * Finds the box whose text-decoration gives one of a fragment's lines its
 * style, colour and thickness: the nearest of the fragment's box and its
 * ancestors that sets the line (an anonymous box, or an inline box that sets
 * none, passes it on), and the fragment's own box when none is found.
 */
static const struct layout_box *
list_deco_box(
	const struct layout_fragment *fragment,
	int line)
{
	const struct layout_box *box;

	for (box = fragment->box; box != NULL; box = box->parent) {
		if ((box->style->text_decoration_line & line) != 0)
			return box;
	}
	return fragment->box;
}

/*
 * Fills a rectangle of a decoration.  A vertical line's decoration is laid
 * out as a horizontal one along its inline axis and turned: clockwise (turn
 * 1), x is the page's y and y the page's x negated; counterclockwise (turn
 * 2), x is the page's y negated and y the page's x.
 */
static void
list_deco_rect(
	struct list_walk *walk,
	const struct list_deco *deco,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	uint32_t color)
{
	if (deco->turn == 1)
		list_rect(walk, -(y + height), x, height, width, color);
	else if (deco->turn == 2)
		list_rect(walk, y, -(x + width), height, width, color);
	else
		list_rect(walk, x, y, width, height, color);
}

/*
 * Fills a rectangle whose top and bottom edges may fall inside a pixel row:
 * the rows it covers fully in its color, and each partly covered row at the
 * top and the bottom in the color with its alpha scaled by the part covered,
 * so that a slanted line built of such columns keeps its edges smooth.
 */
static void
list_deco_column(
	struct list_walk *walk,
	const struct list_deco *deco,
	layout_unit x,
	layout_unit width,
	float top,
	float bottom,
	uint32_t color)
{
	float row;

	/* The row the top cuts, faded by the part of it covered. */
	row = floorf(top);
	if (row < top) {
		list_deco_fade(walk, deco, x, width, row, (row + 1.0f < bottom ? row + 1.0f : bottom) - top, color);
		row += 1.0f;
	}

	/* The rows covered whole. */
	if (floorf(bottom) > row) {
		list_deco_rect(walk, deco, x, layout_from_px(row), width, layout_from_px(floorf(bottom)) - layout_from_px(row), color);
		row = floorf(bottom);
	}

	/* The row the bottom cuts. */
	if (row < bottom && row >= top)
		list_deco_fade(walk, deco, x, width, row, bottom - row, color);
}

/* Fills one pixel row of a column in a color whose alpha is scaled by the part of the row covered. */
static void
list_deco_fade(
	struct list_walk *walk,
	const struct list_deco *deco,
	layout_unit x,
	layout_unit width,
	float row,
	float cover,
	uint32_t color)
{
	uint32_t alpha;

	alpha = (uint32_t)((float)(color >> 24) * cover + 0.5f);
	list_deco_rect(walk, deco, x, layout_from_px(row), width, LAYOUT_UNIT, (color & 0x00ffffffU) | (alpha << 24));
}

/*
 * Draws one line of a fragment's decoration from left to right along edge,
 * the side of it nearest the text: its top for an underline (away 1), its
 * bottom for an overline (away -1) and its middle for a line-through (away 0).
 * Dots, dashes and waves are placed by the page's x, so that a decoration
 * cut into the fragments of its words runs on unbroken across them.
 */
static void
list_deco_line(
	struct list_walk *walk,
	const struct list_deco *deco,
	layout_unit left,
	layout_unit right,
	layout_unit edge,
	int away)
{
	struct list_shape dot;
	layout_unit height;
	layout_unit top;
	int64_t dash;
	int64_t gap;
	int64_t start;
	int64_t stop;
	float center;
	float step;
	float column;
	float next;
	float begin;
	float end;
	int64_t first;
	int64_t last;
	int64_t pixel;
	int64_t stride;
	float at[3];
	float wave;
	float slope;
	float spread;
	float low;
	float high;
	int rounded;
	int corner;
	int index;

	/* The band the line takes (a dot's side for dots and dashes, the line's thickness for the others). */
	height = deco->style == CSS_DECORATION_DOTTED || deco->style == CSS_DECORATION_DASHED ? deco->dot : deco->line;
	top = away > 0 ? edge : away < 0 ? edge - height : edge - height / 2;

	switch (deco->style) {
	case CSS_DECORATION_DOUBLE:
		/* Two lines, the second away from the text (below a line-through). */
		list_deco_rect(walk, deco, left, top, right - left, height, deco->color);
		list_deco_rect(walk, deco, left, away < 0 ? top - deco->gap : top + deco->gap, right - left, height, deco->color);
		break;
	case CSS_DECORATION_DOTTED:
	case CSS_DECORATION_DASHED:
		/* Dots as long as the band, or dashes three times (twice from 3px) with a gap of two (one), from the page's left. */
		rounded = 0;
		if (deco->style == CSS_DECORATION_DOTTED) {
			dash = deco->dot;
			gap = deco->dot;
			rounded = deco->dot > 3 * LAYOUT_UNIT;
		} else if (deco->dot >= 3 * LAYOUT_UNIT) {
			dash = 2 * (int64_t)deco->dot;
			gap = deco->dot;
		} else {
			dash = 3 * (int64_t)deco->dot;
			gap = 2 * (int64_t)deco->dot;
		}
		start = (int64_t)left - (((int64_t)left % (dash + gap)) + dash + gap) % (dash + gap);
		for (; start < (int64_t)right && walk->error == 0; start += dash + gap) {
			if (rounded) {
				/* A round dot belongs to the fragment its middle is in. */
				if (start + dash / 2 < (int64_t)left || start + dash / 2 >= (int64_t)right)
					continue;
				dot.x = (layout_unit)start;
				dot.y = top;
				dot.width = (layout_unit)dash;
				dot.height = height;
				for (corner = 0; corner < 4; corner++) {
					dot.radius[corner][0] = height / 2;
					dot.radius[corner][1] = height / 2;
				}
				if (deco->turn == 1) {
					dot.x = -(top + height);
					dot.y = (layout_unit)start;
					dot.width = height;
					dot.height = (layout_unit)dash;
				} else if (deco->turn == 2) {
					dot.x = top;
					dot.y = -(layout_unit)(start + dash);
					dot.width = height;
					dot.height = (layout_unit)dash;
				}
				list_round_fill(walk, &dot, deco->color);
				continue;
			}

			/* A square dot or a dash, cut to the fragment. */
			stop = start + dash < (int64_t)right ? start + dash : (int64_t)right;
			list_deco_rect(walk, deco, (layout_unit)(start > (int64_t)left ? start : (int64_t)left), top,
			    (layout_unit)(stop - (start > (int64_t)left ? start : (int64_t)left)), height, deco->color);
		}
		break;
	case CSS_DECORATION_WAVY:
		/*
		 * A sine wave as wide as the thickness, kept to the edge on the side away from the text: a
		 * column of each pixel, as tall as the wave reaches in it, its partly covered rows faded.
		 */
		if ((deco->color >> 24) == 0)
			break;
		center = layout_to_px(edge) + (float)away * (deco->amplitude + deco->thickness / 2.0f);
		step = 2.0f * LIST_PI / deco->wavelength;
		begin = layout_to_px(left);
		end = layout_to_px(right);
		first = (int64_t)floorf(begin);
		last = (int64_t)ceilf(end);
		/* A line wider than a few thousand pixels is built of columns of four pixels, to keep the item count bounded. */
		stride = last - first > 4096 ? (last - first + 4095) / 4096 * 4 : 1;
		for (pixel = first; pixel < last && walk->error == 0; pixel += stride) {
			/* The wave at the column's two sides and its middle, and its slope there. */
			column = (float)pixel > begin ? (float)pixel : begin;
			next = (float)(pixel + stride) < end ? (float)(pixel + stride) : end;
			if (!(next > column))
				continue;
			at[0] = column;
			at[1] = next;
			at[2] = (column + next) / 2.0f;
			slope = deco->amplitude * step * cosf(step * at[2]);
			spread = deco->thickness / 2.0f * sqrtf(1.0f + slope * slope);
			low = center + deco->amplitude * sinf(step * at[0]);
			high = low;
			for (index = 1; index < 3; index++) {
				wave = center + deco->amplitude * sinf(step * at[index]);
				if (wave < low)
					low = wave;
				if (wave > high)
					high = wave;
			}
			list_deco_column(walk, deco, layout_from_px(column), layout_from_px(next) - layout_from_px(column),
			    low - spread, high + spread, deco->color);
		}
		break;
	default:
		list_deco_rect(walk, deco, left, top, right - left, height, deco->color);
		break;
	}
}

/*
 * Tells whether a line that skips ink as auto does runs through a
 * character's glyph all the same: the ideographs, kana, hangul and the
 * other CJK letters and symbols, whose ink is dense and reaches low, and
 * the solidus, the reverse solidus and the low line, which an underline
 * is meant to join.
 */
static int
list_ink_kept(
	uint32_t c)
{
	/* A small capital is judged by its character. */
	c = text_glyph_unsmall(c);
	if (c == 0x2fU || c == 0x5cU || c == 0x5fU)
		return 1;

	/* Hangul jamo, the CJK radicals to the ideographs and their symbols, kana, bopomofo and hangul (not the hangul tone marks). */
	if (c >= 0x1100U && c <= 0x11ffU)
		return 1;
	if (c >= 0x2e80U && c <= 0x302dU)
		return 1;
	if (c >= 0x3031U && c <= 0x9fffU)
		return 1;
	if ((c >= 0xa960U && c <= 0xa97fU) || (c >= 0xac00U && c <= 0xd7ffU))
		return 1;

	/* The compatibility ideographs, the CJK compatibility and small forms, and the halfwidth and fullwidth forms. */
	if (c >= 0xf900U && c <= 0xfaffU)
		return 1;
	if ((c >= 0xfe30U && c <= 0xfe6fU) || (c >= 0xff00U && c <= 0xffefU))
		return 1;

	/* Tangut, the kana supplements and nushu, and the ideographs of the supplementary planes. */
	if ((c >= 0x16fe0U && c <= 0x18affU) || (c >= 0x1b000U && c <= 0x1b2ffU))
		return 1;
	if (c >= 0x20000U && c <= 0x3ffffU)
		return 1;
	return 0;
}

/*
 * Finds where a glyph's ink crosses a band of rows, top to bottom in
 * pixels down from the baseline's pixel row: its leftmost pixel column with
 * ink and the column past its rightmost, as the renderers place its bitmap
 * for a pen at pen (across: a horizontal line's, placed as text_glyph_at
 * places it; else on a whole pixel).  1 when it crosses, 0 when it does not, else an error
 * (an error number below 0).  Only a glyph whose box reaches the band has
 * its bitmap drawn.
 */
static int
list_glyph_ink(
	struct text_system *text,
	const struct text_font *font,
	uint32_t code_point,
	int64_t pen,
	int across,
	float top,
	float bottom,
	int *left,
	int *right)
{
	struct text_glyph glyph;
	struct text_font run;
	const uint8_t *pixels;
	int pixel;
	int first;
	int last;
	int row;
	int column;
	int error;

	/* The glyph's rows the band covers; a glyph without ink, or whose box misses the band, crosses nothing. */
	pixel = (int)floorf(layout_to_px((layout_unit)pen) + 0.5f);
	if (across)
		error = text_glyph_at(text, font, code_point, pen, 0, &glyph, &pixel);
	else
		error = text_glyph(text, font, code_point, 0, &glyph);
	if (error != 0)
		return -error;
	if (glyph.width <= 0 || glyph.height <= 0)
		return 0;

	/* A colour glyph is not cut around: a line passes under it, as in Chromium. */
	if (glyph.colored)
		return 0;
	first = (int)floorf(top) + glyph.top;
	last = (int)floorf(bottom) + glyph.top;
	if (first < 0)
		first = 0;
	if (last > glyph.height - 1)
		last = glyph.height - 1;
	if (first > last)
		return 0;

	/* Its bitmap, from the member face that draws it when the font is a composite (the one its text item is drawn with). */
	run = *font;
	if (run.composite != 0) {
		run.face = glyph.face;
		run.bold = glyph.bold;
		run.slant = glyph.slant;
		run.palette = glyph.palette;
		run.composite = 0;
	}
	if (across)
		error = text_glyph_at(text, &run, code_point, pen, 1, &glyph, &pixel);
	else
		error = text_glyph(text, &run, code_point, 1, &glyph);
	if (error != 0)
		return -error;
	if (glyph.bitmap == NULL)
		return 0;

	/* The leftmost and rightmost of its pixels in those rows with enough coverage. */
	*left = glyph.width;
	*right = -1;
	for (row = first; row <= last; row++) {
		pixels = glyph.bitmap + (size_t)row * (size_t)glyph.width;
		for (column = 0; column < *left; column++) {
			if (pixels[column] >= LIST_SKIP_INK_COVERAGE) {
				*left = column;
				break;
			}
		}
		for (column = glyph.width - 1; column > *right; column--) {
			if (pixels[column] >= LIST_SKIP_INK_COVERAGE) {
				*right = column;
				break;
			}
		}
	}
	if (*right < *left)
		return 0;
	*left += pixel + glyph.left;
	*right += pixel + glyph.left + 1;
	return 1;
}

/*
 * Draws an underline or an overline of a fragment as list_deco_line does,
 * cut where the ink of its glyphs crosses the band the line takes: a gap
 * from each glyph's leftmost to its rightmost ink in the band, widened on
 * each side by the line's thickness (at most LIST_SKIP_INK_MARGIN) and set
 * on whole pixels.  A crossing thinner than half a pixel at the band's
 * top or bottom is not cut, and the glyphs list_ink_kept names keep the
 * line unless the style skips all ink.
 */
static void
list_deco_skipping(
	struct list_walk *walk,
	const struct list_deco *deco,
	const struct layout_fragment *fragment,
	const struct paint_glyph *glyphs,
	size_t count,
	layout_unit x,
	layout_unit baseline,
	layout_unit edge,
	int away)
{
	layout_unit height;
	layout_unit start;
	layout_unit right;
	layout_unit cut_left;
	layout_unit cut_right;
	layout_unit gap_left;
	layout_unit gap_right;
	float base;
	float top;
	float bottom;
	float margin;
	int64_t pen;
	size_t index;
	int all;
	int ink_left;
	int ink_right;
	int crossed;
	int pending;

	/* The band the line takes, as list_deco_line draws it, in pixels down from the baseline's pixel row. */
	if (deco->style == CSS_DECORATION_WAVY) {
		top = layout_to_px(edge) + (float)away * (deco->amplitude + deco->thickness / 2.0f) - deco->amplitude - deco->thickness / 2.0f;
		bottom = top + 2.0f * deco->amplitude + deco->thickness;
	} else {
		height = deco->style == CSS_DECORATION_DOTTED || deco->style == CSS_DECORATION_DASHED ? deco->dot : deco->line;
		top = layout_to_px(away > 0 ? edge : edge - height);
		bottom = top + layout_to_px(height);
		if (deco->style == CSS_DECORATION_DOUBLE && away > 0)
			bottom += layout_to_px(deco->gap);
		else if (deco->style == CSS_DECORATION_DOUBLE)
			top -= layout_to_px(deco->gap);
	}
	/* A clockwise line's glyph rows run from the baseline's pixel column the other way. */
	base = floorf(layout_to_px(baseline) + 0.5f);
	if (deco->turn == 1)
		base = -floorf(layout_to_px(-baseline) + 0.5f);
	top = top - base + 0.5f;
	bottom = bottom - base - 0.5f;
	if (bottom < top) {
		top = (top + bottom) / 2.0f;
		bottom = top;
	}
	margin = deco->thickness < LIST_SKIP_INK_MARGIN ? deco->thickness : LIST_SKIP_INK_MARGIN;
	all = fragment->box->style->text_decoration_skip_ink == CSS_DECORATION_SKIP_ALL;

	/* The line from the fragment's start to each gap, the gaps of glyphs that overlap joined into one. */
	start = x;
	right = x + fragment->width;
	gap_left = 0;
	gap_right = 0;
	pending = 0;
	for (index = 0; index < count && walk->error == 0; index++) {
		/* An upright glyph of a vertical line keeps it (its ink is not in the line's axes). */
		if (TEXT_GLYPH_STANDS(glyphs[index].code_point))
			continue;
		if (!all && list_ink_kept(glyphs[index].code_point))
			continue;
		pen = (int64_t)x + (int64_t)glyphs[index].x;
		crossed = list_glyph_ink(walk->text, &fragment->font, glyphs[index].code_point, pen, deco->turn == 0, top, bottom, &ink_left, &ink_right);
		if (crossed < 0) {
			walk->error = -crossed;
			return;
		}
		if (crossed == 0)
			continue;
		cut_left = layout_from_px(floorf((float)ink_left - margin + 0.5f));
		cut_right = layout_from_px(floorf((float)ink_right + margin + 0.5f));
		if (pending && cut_left <= gap_right) {
			gap_left = cut_left < gap_left ? cut_left : gap_left;
			gap_right = cut_right > gap_right ? cut_right : gap_right;
			continue;
		}
		if (pending && gap_left > start)
			list_deco_line(walk, deco, start, gap_left < right ? gap_left : right, edge, away);
		if (pending && gap_right > start)
			start = gap_right;
		gap_left = cut_left;
		gap_right = cut_right;
		pending = 1;
	}
	if (pending && gap_left > start)
		list_deco_line(walk, deco, start, gap_left < right ? gap_left : right, edge, away);
	if (pending && gap_right > start)
		start = gap_right;
	if (start < right && walk->error == 0)
		list_deco_line(walk, deco, start, right, edge, away);
}

/*
 * Paints a fragment's text decoration (in *forced, when not NULL, instead of
 * the lines' colors): each line it carries, in the style,
 * the colour and the thickness of the box that set the line.  The thickness
 * is the length given (a percentage is of the font size), else a tenth of the
 * font size, at least a pixel.  An underline keeps a gap of half of it (at
 * least a pixel) below the baseline, or the box's text-underline-offset (a
 * percentage is of the font size) when that is not auto; an overline stands
 * on the font's ascent,
 * and a line-through is a third of the ascent up from the baseline.  An
 * underline and an overline are cut where the fragment's glyphs cross them
 * (list_deco_skipping) unless text-decoration-skip-ink is none.
 */
static void
list_text_decoration(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_glyph *glyphs,
	size_t count,
	layout_unit x,
	layout_unit baseline,
	uint32_t color,
	float opacity,
	int vertical,
	layout_unit middle,
	const uint32_t *forced)
{
	static const int lines[3] = { CSS_DECORATION_UNDERLINE, CSS_DECORATION_OVERLINE, CSS_DECORATION_LINE_THROUGH };
	const struct layout_box *box;
	const struct css_style *style;
	struct list_line_look look;
	int index;

	for (index = 0; index < 3 && walk->error == 0; index++) {
		if ((fragment->underline & lines[index]) == 0)
			continue;

		/* The style that set the line, and its colour (the text's own when that is the fragment's currentcolor). */
		box = list_deco_box(fragment, lines[index]);
		style = box->style;
		look.style = style->text_decoration_style;
		look.color = color;
		if (!style->text_decoration_current_color || box != fragment->box) {
			look.color = style->text_decoration_current_color ? style->paint_color : style->text_decoration_color;
			if (opacity < 1.0f)
				look.color = (look.color & 0x00ffffffU) | ((uint32_t)((float)(look.color >> 24) * opacity + 0.5f) << 24);
		}

		/* A color a highlight forces over the line's (faded already). */
		if (forced != NULL)
			look.color = *forced;

		/* Its thickness and an underline's offset, and the line drawn so. */
		look.thickness_kind = style->text_decoration_thickness_kind;
		look.thickness = style->text_decoration_thickness;
		look.offset = style->text_underline_offset;
		list_deco_draw(walk, fragment, glyphs, count, x, baseline, vertical, middle, lines[index], &look);
	}
}

/*
 * Draws one line of a fragment's decoration, the kind line (CSS_DECORATION_*)
 * as look has it, along the fragment: an underline below the baseline, an
 * overline on the font's ascent, and a line-through a third of the ascent up.
 * An underline and an overline are cut where the glyphs cross them
 * (list_deco_skipping) unless text-decoration-skip-ink is none.
 */
static void
list_deco_draw(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	const struct paint_glyph *glyphs,
	size_t count,
	layout_unit x,
	layout_unit baseline,
	int vertical,
	layout_unit middle,
	int line,
	const struct list_line_look *look)
{
	const struct css_length *length;
	struct list_deco deco;
	layout_unit edge;
	layout_unit start;
	layout_unit base;
	layout_unit half;
	layout_unit below;
	float thickness;
	float offset;
	int upright;
	int away;

	/*
	 * The inline start and the baseline in the decoration's own axes (list_deco_rect): a
	 * vertical line's turn with the glyphs; one whose glyphs may stand upright is
	 * decorated about the em box centred on its middle, as its upright glyphs stand.
	 */
	start = x;
	base = baseline;
	if (vertical == 1) {
		start = baseline;
		base = -x;
	} else if (vertical == 2) {
		start = -baseline;
		base = x;
	}
	upright = vertical == 1 && fragment->box->style->writing_sideways == 0 &&
	    fragment->box->style->text_orientation != CSS_TEXT_ORIENTATION_SIDEWAYS;
	half = layout_from_px(fragment->font.size) / 2;
	memset(&deco, 0, sizeof(deco));
	deco.style = look->style;
	deco.color = look->color;

	/* The thickness, and from it the line, the dot, the gap of a double line and the wave. */
	thickness = fragment->font.size / 10.0f;
	if (look->thickness_kind == 2) {
		length = &look->thickness;
		thickness = length->value + length->offset;
		if (css_length_relative(length))
			thickness = css_length_at(length, fragment->font.size);
	}
	/* At least a pixel (a NaN too), and no more than a size the layout units can hold. */
	if (!(thickness >= 1.0f))
		thickness = 1.0f;
	if (thickness > 4096.0f)
		thickness = 4096.0f;
	deco.thickness = thickness;
	deco.line = (layout_unit)floorf(thickness) * LAYOUT_UNIT;
	deco.dot = (layout_unit)floorf(thickness + 0.5f) * LAYOUT_UNIT;
	deco.gap = (layout_unit)floorf(thickness + 1.5f) * LAYOUT_UNIT;
	deco.wavelength = 4.0f * thickness + 3.0f;
	deco.amplitude = thickness < 1.5f ? 1.5f : thickness;
	deco.turn = vertical;

	/* How far below the baseline an underline's top is: the offset given, rounded to a pixel, else half the thickness. */
	below = (layout_unit)ceilf(thickness / 2.0f) * LAYOUT_UNIT;
	if (look->offset.unit != CSS_UNIT_AUTO) {
		length = &look->offset;
		offset = length->value + length->offset;
		if (length->unit == CSS_UNIT_PERCENT)
			offset = length->value * fragment->font.size / 100.0f + length->offset;
		/* A NaN is none, and no more than a size the layout units can hold either way. */
		if (isnan(offset))
			offset = 0.0f;
		if (offset > 4096.0f)
			offset = 4096.0f;
		if (offset < -4096.0f)
			offset = -4096.0f;
		below = (layout_unit)roundf(offset) * LAYOUT_UNIT;
	}

	/* Where the line keeps to the text. */
	if (upright && line == CSS_DECORATION_UNDERLINE) {
		edge = base - middle + half + below;
		away = 1;
	} else if (upright && line == CSS_DECORATION_OVERLINE) {
		edge = base - middle - half;
		away = -1;
	} else if (upright) {
		edge = base - middle;
		away = 0;
	} else if (line == CSS_DECORATION_UNDERLINE) {
		edge = base + below;
		away = 1;
	} else if (line == CSS_DECORATION_OVERLINE) {
		edge = base - fragment->ascent;
		away = -1;
	} else {
		edge = base - (layout_unit)ceilf(layout_to_px(fragment->ascent) / 3.0f + thickness / 2.0f) * LAYOUT_UNIT +
		    deco.line / 2;
		away = 0;
	}

	/* An underline and an overline skip the ink of the glyphs they cross, unless the style keeps them whole. */
	if (away != 0 && fragment->box->style->text_decoration_skip_ink != CSS_DECORATION_SKIP_NONE)
		list_deco_skipping(walk, &deco, fragment, glyphs, count, start, base, edge, away);
	else
		list_deco_line(walk, &deco, start, start + fragment->width, edge, away);
}

/*
 * Paints an inline replaced box of a vertical line (its box already in
 * physical coordinates): its margin box with its block-start side at the
 * baseline's ascent to the right, its inline start at top.
 */
static void
list_replaced_vertical(
	struct list_walk *walk,
	const struct layout_fragment *fragment,
	layout_unit baseline_x,
	layout_unit top)
{
	const struct layout_box *box;
	layout_unit outer;

	/* The margin box's right edge at the ascent beyond the baseline. */
	box = fragment->box;
	outer = box->margin[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width +
	    box->padding[CSS_RIGHT] + box->border[CSS_RIGHT] + box->margin[CSS_RIGHT];
	list_replaced(walk, box, baseline_x + fragment->ascent - outer, top);
}

/*
 * Paints an inline replaced box whose margin box starts at a point: its
 * shadows, background, borders, image and outline, inside its clip-path.
 */
static void
list_replaced(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct layout_box placed;
	struct list_shape shape;
	layout_unit width;
	layout_unit height;
	size_t first;
	size_t group_at;
	float opacity;
	int held;
	int rounded;
	int clipped;
	int grouped;

	/* Its opacity and the inline boxes' around it fade all it paints (in its own turn, the loop over the layers fades it by theirs); none paints nothing. */
	opacity = box->style->opacity;
	held = list_group_holds(walk, box);
	if (held)
		opacity = 1.0f;
	if (box != walk->replaced_turn)
		opacity *= list_inline_opacity(walk, box);
	if (opacity <= LIST_OPACITY_NONE)
		return;

	/* Its filter, or its transform that turns it, works on its painting apart: a group, unless the loop over the layers opened it. */
	group_at = walk->list->items.count;
	grouped = list_effect_grouped(walk, box);
	if (walk->loop_groups && box == walk->replaced_turn)
		grouped = 0;

	/* The group starts, with what is behind it first. */
	if (grouped) {
		list_group_backdrop(walk, box, 0);
		group_at = walk->list->items.count;
		list_group_begin(walk, box);
	}
	first = walk->list->items.count;

	/* The box as if its border box were placed there. */
	placed = *box;
	placed.x = x + box->margin[CSS_LEFT];
	placed.y = y + box->margin[CSS_TOP];

	/* The group the loop over the layers opened for it measures from there when it ends. */
	if (walk->loop_groups && box == walk->replaced_turn && walk->group_depth > 0 && walk->groups[walk->group_depth - 1] == box) {
		walk->group_x[walk->group_depth - 1] = placed.x;
		walk->group_y[walk->group_depth - 1] = placed.y;
		walk->group_placed[walk->group_depth - 1] = 1;
	}

	/* Its clip-path cuts all it paints, measured from where its border box was placed. */
	clipped = list_clip_path(walk, &placed);

	/* A form control draws itself from its state, its outline over it. */
	if (box->control != DOM_CONTROL_NONE) {
		list_control(walk, &placed);
		list_outline(walk, &placed);
		if (clipped)
			list_unclip(walk);
		list_scale(walk, first, box);
		if (grouped)
			list_group_end(walk, group_at, box, &placed, 0, opacity);
		else if (opacity < 1.0f)
			list_fade(walk, first, opacity);
		return;
	}

	/* The shadows under the box, then the background under the border box, rounded as its corners are. */
	list_shadows(walk, &placed, 0);
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	rounded = list_border_shape(&placed, &shape);
	if ((box->style->background_color >> 24) != 0) {
		if (rounded)
			list_round_fill(walk, &shape, box->style->background_color);
		else
			list_rect(walk, placed.x, placed.y, width, height, box->style->background_color);
	}

	/* The background image over the color, then the inset shadows over it. */
	list_box_background(walk, &placed);
	list_inset_shadows(walk, &placed, 0);

	/* The borders over the background, rounded as its corners are. */
	if (rounded)
		list_round_borders(walk, &placed, &shape);
	else
		list_borders(walk, &placed);

	/* The replaced image in the content box. */
	list_image(walk, box, placed.x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], placed.y + box->border[CSS_TOP] + box->padding[CSS_TOP]);
	list_pdf(walk, box, placed.x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], placed.y + box->border[CSS_TOP] + box->padding[CSS_TOP]);

	/* The document an <iframe> shows. */
	list_frame(walk, box, placed.x + box->border[CSS_LEFT] + box->padding[CSS_LEFT], placed.y + box->border[CSS_TOP] + box->padding[CSS_TOP]);

	/* The outline over all of it, then its transform's scale and its opacity over what was painted. */
	list_outline(walk, &placed);
	if (clipped)
		list_unclip(walk);
	list_scale(walk, first, box);
	if (grouped)
		list_group_end(walk, group_at, box, &placed, 0, opacity);
	else if (opacity < 1.0f)
		list_fade(walk, first, opacity);
}

/*
 * Paints the document an <iframe> shows into its content box (x and y
 * are its top left): the frame's own list, moved there, inside a clip of
 * the content box cut by its rounded corners, over the canvas color the
 * frame's document gave.  An inline or inline-block <iframe> comes here
 * from list_replaced, any other display (block, float, positioned, a flex
 * or grid item) from list_box_own.
 * The items copied in carry the pins of the frame's own boxes, which mean
 * nothing here: the walk gives them the pin of the box that holds the frame.
 */
static void
list_frame(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	const struct dom_element *element;
	struct paint_frame *frame;
	struct paint_frame_slot slot;
	struct paint_item item;
	struct list_area area;
	uint64_t number;
	size_t index;
	int skips;
	int error;

	if (walk->error != 0 || walk->source == NULL || walk->source->frame_paint == NULL || box->node == NULL ||
	    box->node->type != DOM_ELEMENT || box->width <= 0 || box->height <= 0)
		return;

	/* The document of a box whose content is skipped is not shown. */
	skips = layout_box_skips(box);
	if (skips)
		return;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML)
		return;
	if (element->tag != DOM_TAG_IFRAME) {
		if (box->image != NULL || !layout_element_loaded_object(element))
			return;
	}

	/* A frame that commits apart is one item, found by its number when the list is drawn. */
	if (walk->source->frame_remote != NULL) {
		number = walk->source->frame_remote(walk->source->image_context, element, box->width, box->height, box->style->zoom_eff);
		if (number != 0) {
			area.x = x;
			area.y = y;
			area.width = box->width;
			area.height = box->height;
			if (!list_clip_content(walk, box, x, y))
				list_clip_rect(walk, &area);
			memset(&item, 0, sizeof(item));
			item.kind = PAINT_FRAME;
			item.x = x;
			item.y = y;
			item.width = box->width;
			item.height = box->height;
			item.frame = number;
			item.color = list_canvas_scheme(box->style);

			/* The frame's videos may be shown by layers where the frame itself could hold one. */
			item.layer_ok = list_video_context_ok(walk);
			error = wb_vector_push(&walk->list->items, &item);
			if (error != 0)
				walk->error = error;
			list_unclip(walk);
			list_frame_none(walk, box, number);
			return;
		}
	}
	frame = NULL;
	error = walk->source->frame_paint(walk->source->image_context, element, box->width, box->height, box->style->zoom_eff, &frame);
	if (error != 0) {
		walk->error = error;
		return;
	}
	if (frame == NULL) {
		list_frame_none(walk, box, 0);
		return;
	}
	error = wb_vector_push(&walk->list->frames, &frame);
	if (error != 0) {
		paint_frame_release(frame);
		walk->error = error;
		return;
	}

	/* Clipped to the content box and its curves, the canvas first, the items after it. */
	area.x = x;
	area.y = y;
	area.width = box->width;
	area.height = box->height;
	if (!list_clip_content(walk, box, x, y))
		list_clip_rect(walk, &area);
	memset(&slot, 0, sizeof(slot));
	slot.element = element;
	slot.frame = frame;
	slot.x = x;
	slot.y = y;
	slot.width = box->width;
	slot.height = box->height;
	slot.zoom = box->style->zoom_eff;
	slot.base = list_canvas_scheme(box->style);
	slot.layers_ok = list_video_context_ok(walk);
	slot.first = walk->list->items.count;
	slot.count = (size_t)list_frame_canvas(frame, box->width, box->height, slot.base) + frame->list.items.count;
	for (index = 0; index < slot.count && walk->error == 0; index++) {
		list_frame_item(frame, &slot, index, &item);
		error = wb_vector_push(&walk->list->items, &item);
		if (error != 0)
			walk->error = error;
	}

	/* Where it went, for a scene to take another painting of the frame in its place. */
	if (walk->error == 0) {
		error = wb_vector_push(&walk->list->slots, &slot);
		if (error != 0)
			walk->error = error;
	}
	list_unclip(walk);
}

/*
 * Notes an iframe (its box) that painted no document of the page's into the list, or one committed apart (remote: its
 * number): a slot without a frame, with the size and zoom the frame was asked at, which it is asked at again
 * (page_paint_reframe): a frame committed apart takes them for its viewport.
 */
static void
list_frame_none(
	struct list_walk *walk,
	const struct layout_box *box,
	uint64_t remote)
{
	struct paint_frame_slot slot;
	int error;

	if (walk->error != 0)
		return;
	memset(&slot, 0, sizeof(slot));
	slot.element = (const struct dom_element *)box->node;
	slot.width = box->width;
	slot.height = box->height;
	slot.zoom = box->style->zoom_eff;
	slot.first = walk->list->items.count;
	slot.remote = remote;
	error = wb_vector_push(&walk->list->slots, &slot);
	if (error != 0)
		walk->error = error;
}

/*
 * Tells whether a frame's canvas is painted under its items in a content box of a size, the iframe used in the scheme
 * of a canvas color (base).
 */
static int
list_frame_canvas(
	const struct paint_frame *frame,
	layout_unit width,
	layout_unit height,
	uint32_t base)
{
	return (paint_frame_canvas(&frame->list, base) >> 24) != 0U && width > 0 && height > 0;
}

/*
 * Gives the item at an index of those a frame's list puts into a list where a slot says: its canvas first
 * (list_frame_canvas), then its items moved to the slot's content box (a slot without layers_ok: a layer shows none of
 * its videos).  It keeps the pin the frame's list gave it.
 */
static void
list_frame_item(
	const struct paint_frame *frame,
	const struct paint_frame_slot *slot,
	size_t index,
	struct paint_item *item)
{
	const struct paint_item *source;

	/* The canvas, as list_rect makes a rectangle. */
	if (list_frame_canvas(frame, slot->width, slot->height, slot->base)) {
		if (index == 0) {
			memset(item, 0, sizeof(*item));
			item->kind = PAINT_RECT;
			item->x = slot->x;
			item->y = slot->y;
			item->width = slot->width;
			item->height = slot->height;
			item->color = paint_frame_canvas(&frame->list, slot->base);
			return;
		}
		index--;
	}

	/* An item of the frame, moved from its document's scroll to the content box. */
	source = wb_vector_at(&frame->list.items, index);
	*item = *source;
	item->x += slot->x - frame->scroll_x;
	item->y += slot->y - frame->scroll_y;
	if (item->kind == PAINT_GROUP && item->transformed) {
		item->map_x += slot->x - frame->scroll_x;
		item->map_y += slot->y - frame->scroll_y;
	}
	item->turned_by = NULL;
	if (!slot->layers_ok)
		item->layer_ok = 0;
}

/* Whether an item is text too large for the rasterizer (a mask's text cannot be in a group, and is left as it is). */
static int
list_text_large(
	const struct paint_item *item)
{
	/* Only text, outside a mask. */
	return item->kind == PAINT_TEXT && item->masking == 0 && item->font.size > LIST_TEXT_PIXELS_MAX;
}

/*
 * Puts each text of a finished list that is too large for the rasterizer in a
 * group of its own that enlarges it (list_large_text_push), and moves the
 * frames' places in the list, and the places it may be cut at (cuts, NULL:
 * none), with the items put in.  Returns 0 or ENOMEM.
 */
static int
list_large_text(
	struct list_walk *walk,
	struct paint_cuts *cuts)
{
	struct paint_list *list;
	struct wb_vector old;
	struct paint_frame_slot *slot;
	const struct paint_item *have;
	size_t index;
	size_t at;
	size_t number;
	size_t made;
	int large;
	int error;

	/* From the back, each large text moves the frames after it by the two items put in, and grows the frame that holds it. */
	list = walk->list;
	made = 0;
	for (index = list->items.count; index > 0; index--) {
		at = index - 1U;
		have = wb_vector_at(&list->items, at);
		large = list_text_large(have);
		if (!large)
			continue;
		made++;
		if (cuts != NULL)
			list_cuts_grow(cuts, at, 2U);
		for (number = 0; number < list->slots.count; number++) {
			slot = wb_vector_at(&list->slots, number);
			if (slot->first > at) {
				slot->first += 2U;
			} else if (at < slot->first + slot->count) {
				slot->count += 2U;
				slot->plain = 0;
			}
		}
	}

	/* Most pages have none. */
	if (made == 0)
		return 0;

	/* The items are put into a new list, each large text in its group. */
	old = list->items;
	wb_vector_init(&list->items, sizeof(struct paint_item));
	error = wb_vector_reserve(&list->items, old.count + 2U * made);
	for (index = 0; error == 0 && index < old.count; index++) {
		have = wb_vector_at(&old, index);
		large = list_text_large(have);
		if (large)
			error = list_large_text_push(walk, have);
		else
			error = wb_vector_push(&list->items, have);
	}

	/* The old items go either way; after a failure the caller releases the new ones. */
	wb_vector_release(&old);
	if (error != 0)
		return error;

	/* Succeeded: every large text is drawn enlarged. */
	return 0;
}

/*
 * Pushes a text too large for the rasterizer as a group that enlarges, about
 * the text's place, the same text at the largest size the rasterizer draws.
 * Returns 0 or ENOMEM.
 */
static int
list_large_text_push(
	struct list_walk *walk,
	const struct paint_item *text)
{
	struct paint_item group;
	struct paint_item smaller;
	struct paint_item end;
	struct paint_glyph *glyphs;
	size_t start;
	size_t index;
	float times;
	float stroke;
	int error;

	/* The group, about the text's place; it is fitted to what it holds below. */
	times = text->font.size / LIST_TEXT_PIXELS_MAX;
	memset(&group, 0, sizeof(group));
	group.kind = PAINT_GROUP;
	group.pin = text->pin;
	group.x = text->x;
	group.y = text->y;
	group.transformed = 1;
	group.map[0] = times;
	group.map[3] = times;
	group.map_x = text->x;
	group.map_y = text->y;
	group.magnify = 1.0f;

	/* The text at the largest size, its lengths smaller alike. */
	smaller = *text;
	smaller.font.size = LIST_TEXT_PIXELS_MAX;
	smaller.font.pixels = (unsigned)LIST_TEXT_PIXELS_MAX;
	smaller.reach /= times;
	smaller.width = (layout_unit)((float)smaller.width / times);
	smaller.middle = (layout_unit)((float)smaller.middle / times);
	smaller.fill_x = (layout_unit)((float)smaller.fill_x / times);
	smaller.fill_y = (layout_unit)((float)smaller.fill_y / times);
	smaller.fill_width = (layout_unit)((float)smaller.fill_width / times);
	smaller.fill_height = (layout_unit)((float)smaller.fill_height / times);
	if (smaller.font.stroke != 0U) {
		stroke = (float)smaller.font.stroke / times + 0.5f;
		if (stroke < 1.0f)
			stroke = 1.0f;
		smaller.font.stroke = (unsigned)stroke;
	}
	glyphs = wb_arena_alloc(&walk->list->arena, text->glyph_count * sizeof(*glyphs));
	if (glyphs == NULL)
		return ENOMEM;
	for (index = 0; index < text->glyph_count; index++) {
		glyphs[index].code_point = text->glyphs[index].code_point;
		glyphs[index].x = (layout_unit)((float)text->glyphs[index].x / times);
	}
	smaller.glyphs = glyphs;

	/* The group, its text, and, once it is fitted to the text, its end. */
	start = walk->list->items.count;
	error = wb_vector_push(&walk->list->items, &group);
	if (error != 0)
		return error;
	error = wb_vector_push(&walk->list->items, &smaller);
	if (error != 0)
		return error;
	list_group_fit(walk, start, walk->list->items.count);
	memset(&end, 0, sizeof(end));
	end.kind = PAINT_GROUP_END;
	end.pin = text->pin;
	error = wb_vector_push(&walk->list->items, &end);
	if (error != 0)
		return error;

	/* Succeeded: the text is in its group. */
	return 0;
}

/*
 * Tells each frame painted into a finished list whether its items are still the ones list_frame put in, all of one
 * pin (that of the first): a fade, a scale or a backdrop met after them changed them, and another painting of the
 * frame cannot take their place then.  One without items has no pin to give another.
 */
static void
list_frame_slots_check(
	struct paint_list *list)
{
	struct paint_frame_slot *slot;
	const struct paint_item *have;
	struct paint_item want;
	size_t index;
	size_t at;
	size_t end;
	size_t cursor;
	size_t depth;

	end = 0;
	cursor = 0;
	depth = 0;
	for (index = 0; index < list->slots.count; index++) {
		slot = wb_vector_at(&list->slots, index);
		slot->plain = 0;
		for (; cursor < slot->first && cursor < list->items.count; cursor++) {
			have = wb_vector_at(&list->items, cursor);
			if (have->kind == PAINT_GROUP)
				depth++;
			else if (have->kind == PAINT_GROUP_END && depth != 0)
				depth--;
		}
		slot->grouped = depth != 0 || cursor != slot->first;
		if (slot->frame == NULL || slot->count == 0 || slot->first < end || slot->first > list->items.count || slot->count > list->items.count - slot->first)
			continue;
		end = slot->first + slot->count;
		have = wb_vector_at(&list->items, slot->first);
		slot->pin = have->pin;
		for (at = 0; at < slot->count; at++) {
			list_frame_item(slot->frame, slot, at, &want);
			want.pin = slot->pin;
			if (memcmp(&want, wb_vector_at(&list->items, slot->first + at), sizeof(want)) != 0)
				break;
		}
		slot->plain = at == slot->count;
	}
}

/*
 * Gives the color a frame's canvas is painted in where its iframe shows it, the iframe used in the scheme of a canvas
 * color (base): the color the document gave the canvas (alpha 0: nothing is painted and the page shows through), over
 * the canvas of the document's own scheme when the two schemes differ, so that its text is read on the ground it is for.
 */
uint32_t
paint_frame_canvas(
	const struct paint_list *list,
	uint32_t base)
{
	uint32_t alpha;
	uint32_t part;
	uint32_t color;
	unsigned shift;

	/* One scheme for both, or a frame that lets the page through in any: the document's color alone. */
	if (list->canvas_base == 0U || list->canvas_base == base)
		return list->canvas_own;

	/* The document's color over its scheme's canvas, a channel at a time. */
	alpha = list->canvas_own >> 24;
	color = 0xff000000U;
	for (shift = 0U; shift < 24U; shift += 8U) {
		part = ((list->canvas_own >> shift) & 0xffU) * alpha + ((list->canvas_base >> shift) & 0xffU) * (255U - alpha);
		color |= ((part + 127U) / 255U) << shift;
	}
	return color;
}

/* Tells how many items a frame's list puts into a list where a slot says (paint_frame_items). */
size_t
paint_frame_count(
	const struct paint_frame_slot *slot,
	const struct paint_frame *frame)
{
	return (size_t)list_frame_canvas(frame, slot->width, slot->height, slot->base) + frame->list.items.count;
}

/*
 * Appends the items a frame's list puts into a list where a slot says (paint_scene_reframe): its canvas and its
 * items, moved to the slot's content box, with the slot's pin.  0 or ENOMEM.
 */
int
paint_frame_items(
	struct wb_vector *items,
	const struct paint_frame_slot *slot,
	const struct paint_frame *frame)
{
	struct paint_item item;
	size_t count;
	size_t index;
	int error;

	count = paint_frame_count(slot, frame);
	for (index = 0; index < count; index++) {
		list_frame_item(frame, slot, index, &item);
		item.pin = slot->pin;
		error = wb_vector_push(items, &item);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Paints a form control whose border box is placed: its
 * frame, then its text, and it records where it drew its text and where
 * the caret goes in the control's state for the page.
 *
 * A control that keeps the theme's look (css_style.native_look: the page
 * gives it no background and no border) has the theme's frame and ground,
 * list_native_frame.  One the page styled is drawn from its style like any
 * box.
 */
static void
list_control(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct layout_box snapped;
	struct list_shape shape;
	struct list_area painting;
	struct list_area area;
	struct paint_item clip;
	layout_unit width;
	layout_unit height;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	int native;
	int rounded;
	int clipped;
	int has_radii;
	int error;

	/* The border box. */
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (box->control == DOM_CONTROL_TEXTAREA && width >= LAYOUT_UNIT && height >= LAYOUT_UNIT) {
		/* Native textarea painting snaps both border-box edges while layout keeps subpixel sizes. */
		left = (layout_unit)floorf(layout_to_px(box->x) + 0.5f) * LAYOUT_UNIT;
		right = (layout_unit)floorf(layout_to_px(box->x + width) + 0.5f) * LAYOUT_UNIT;
		top = (layout_unit)floorf(layout_to_px(box->y) + 0.5f) * LAYOUT_UNIT;
		bottom = (layout_unit)floorf(layout_to_px(box->y + height) + 0.5f) * LAYOUT_UNIT;
		snapped = *box;
		snapped.x = left;
		snapped.y = top;
		snapped.width += right - left - width;
		snapped.height += bottom - top - height;
		if (snapped.width < 0)
			snapped.width = 0;
		if (snapped.height < 0)
			snapped.height = 0;
		box = &snapped;
		width = right - left;
		height = bottom - top;
	}

	/* Outer box shadows go under the control box. */
	list_shadows(walk, box, 0);

	/* A checkbox or a radio button is drawn as the platform draws one. */
	if (box->control == DOM_CONTROL_CHECKBOX || box->control == DOM_CONTROL_RADIO) {
		list_check(walk, box, width, height);
		list_inset_shadows(walk, box, 0);
		return;
	}

	/* So is a slider, in place of its own background and borders. */
	if (box->control == DOM_CONTROL_RANGE && box->style->appearance != CSS_APPEARANCE_NONE) {
		list_range_clipped(walk, box, width, height);
		list_inset_shadows(walk, box, 0);
		return;
	}

	/* The theme's frame and ground, or the style's: the background color under the border box, rounded as its corners are. */
	rounded = list_border_shape(box, &shape);
	native = box->style->native_look;
	if (native) {
		list_native_frame(walk, box);
	} else if ((box->style->background_color >> 24) != 0) {
		if (rounded) {
			list_round_fill(walk, &shape, box->style->background_color);
		} else {
			list_rect(walk, box->x, box->y, width, height, box->style->background_color);
		}
	}

	/* The background image, placed in the padding box and painted over the border box. */
	painting.x = box->x;
	painting.y = box->y;
	painting.width = width;
	painting.height = height;
	area.x = box->x + box->border[CSS_LEFT];
	area.y = box->y + box->border[CSS_TOP];
	area.width = box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	area.height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	list_background_image(walk, box, &area, &painting, NULL, box);

	/* Inset box shadows go over the background and under the borders and text. */
	list_inset_shadows(walk, box, 0);

	/* The style's borders go over them, unless the theme drew its frame. */
	if (!native && rounded)
		list_round_borders(walk, box, &shape);
	else if (!native)
		list_borders(walk, box);

	/* A slider without the theme still has its thumb, but only the track its rules give it. */
	if (box->control == DOM_CONTROL_RANGE) {
		list_range_clipped(walk, box, width, height);
		return;
	}

	/* Clips control text to the rounded padding box so glyphs never bleed outside rounded corners. */
	clipped = 0;
	if (rounded && walk->error == 0 && area.width > 0 && area.height > 0) {
		memset(&clip, 0, sizeof(clip));
		has_radii = layout_padding_radii(box, clip.radius);
		if (has_radii != 0) {
			clip.kind = PAINT_CLIP;
			clip.x = area.x;
			clip.y = area.y;
			clip.width = area.width;
			clip.height = area.height;
			clip.rounded = 1;
			error = wb_vector_push(&walk->list->items, &clip);
			if (error != 0)
				walk->error = error;
			else
				clipped = 1;
		}
	}

	/* The text in the content box. */
	list_control_text(walk, box);
	if (clipped)
		list_unclip(walk);

	/* The grip of a textarea that can be resized, over its corner. */
	list_grip(walk, box);
}

/*
 * Draws the resize grip of a box, if it has one: two slanted lines of dots of
 * one CSS pixel in the corner of the padding box, as Chromium does.
 */
static void
list_grip(
	struct list_walk *walk,
	const struct layout_box *box)
{
	/* The dots, each a column and a row counted from 1 at the corner: the long line, then the short one. */
	static const unsigned char dots[10][2] = {
		{ 3, 9 }, { 4, 8 }, { 5, 7 }, { 6, 6 }, { 7, 5 }, { 8, 4 }, { 9, 3 },
		{ 3, 5 }, { 4, 4 }, { 5, 3 }
	};
	layout_unit x;
	layout_unit y;
	layout_unit size;
	layout_unit dot;
	layout_unit left;
	layout_unit top;
	int index;
	int axes;
	int rtl;

	/* A box without a grip draws nothing. */
	axes = layout_grip(box, &x, &y, &size);
	if (axes == 0)
		return;

	/* A dot is one CSS pixel at the box's zoom; the columns count from the right edge, or from the left when the grip is there. */
	dot = layout_from_px(box->style->zoom_eff);
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	for (index = 0; index < 10; index++) {
		if (rtl)
			left = box->x + x + (dots[index][0] - 1) * dot;
		else
			left = box->x + x + size - dots[index][0] * dot;
		top = box->y + y + size - dots[index][1] * dot;
		list_rect(walk, left, top, dot, dot, LIST_GRIP_COLOR);
	}
}

/*
 * Draws a checkbox or a radio button in the middle of its border box, as
 * large as the shorter side: a checkbox as a white square with a gray frame
 * and its corners a little round, filled with blue and marked with a white
 * tick when checked, or with a white bar when indeterminate (which overrides
 * checked); a radio button as a white circle with a gray frame, the frame
 * blue and a blue dot inside when checked; muted gray when disabled.
 */
static void
list_check(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit width,
	layout_unit height)
{
	const struct list_control_colors *colors;
	const struct list_state_colors *moved;
	const struct dom_element *element;
	double step;
	uint32_t accent;
	uint32_t fill;
	uint32_t frame;
	uint32_t field;
	layout_unit pixel;
	layout_unit side;
	layout_unit radius;
	layout_unit bar_width;
	layout_unit bar_height;
	layout_unit x;
	layout_unit y;
	int checked;
	int indeterminate;
	int filled;
	int disabled;
	int dark;

	/* Reads the control's checked, indeterminate and disabled states, and the pointer's. */
	element = NULL;
	moved = NULL;
	checked = 0;
	indeterminate = 0;
	disabled = 0;
	if (box->node != NULL && box->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)box->node;
		checked = dom_control_checked(element);
		if (box->control == DOM_CONTROL_CHECKBOX && element->control != NULL)
			indeterminate = element->control->indeterminate;
		disabled = dom_element_disabled(element);
		moved = list_state_find(box);
	}
	filled = checked || indeterminate;

	/* Picks the palette for the color scheme, disabled state, and accent-color. */
	colors = box->style->scheme_dark ? &list_control_dark : &list_control_light;
	if (disabled) {
		fill = colors->disabled_checked;
		frame = colors->disabled_frame;
		field = colors->disabled_field;
	} else {
		fill = colors->checked;
		frame = colors->frame;
		field = colors->field;
		if (moved != NULL) {
			fill = moved->checked;
			frame = moved->frame;
		}
		if (filled && box->style->accent_set) {
			dark = list_accent_scheme(box, list_control_light.mark, list_control_dark.mark, &accent);
			colors = &list_control_light;
			if (dark)
				colors = &list_control_dark;

			/* The accent lighter while it is pressed and darker while the pointer is on it, or the other way in the dark scheme's colors. */
			fill = accent;
			if (moved != NULL) {
				step = -LIST_ACCENT_STEP;
				if ((element->user_state & DOM_USER_ACTIVE) != 0U)
					step = LIST_ACCENT_STEP;
				if (dark)
					step = -step;
				fill = list_accent_moved(accent, step);
			}
		}
	}

	/* The square, however the box was stretched. */
	side = width < height ? width : height;
	x = box->x + (width - side) / 2;
	y = box->y + (height - side) / 2;

	/* A radio button: its frame's circle, the inside's, and the dot of a checked one. */
	pixel = list_control_pixel(box);
	if (box->control == DOM_CONTROL_RADIO) {
		list_check_round(walk, x, y, side, side, side / 2, checked ? fill : frame);
		list_check_round(walk, x + pixel, y + pixel, side - 2 * pixel, side - 2 * pixel, side / 2 - pixel, field);
		if (checked)
			list_check_round(walk, x + side / 5, y + side / 5, side - 2 * (side / 5), side - 2 * (side / 5), side / 2 - side / 5, fill);
		return;
	}

	/* A checkbox's frame and inside: gray around field, or filled when checked or indeterminate. */
	radius = 2 * pixel;
	if (filled) {
		list_check_round(walk, x, y, side, side, radius, fill);
	} else {
		list_check_round(walk, x, y, side, side, radius, frame);
		list_check_round(walk, x + pixel, y + pixel, side - 2 * pixel, side - 2 * pixel, radius - pixel, field);
	}

	/* Indeterminate draws a horizontal bar (overriding checked); checked draws a tick. */
	if (indeterminate) {
		bar_width = (side * 3) / 5;
		bar_height = side / 6;
		if (bar_height < 2 * pixel && side >= 6 * pixel)
			bar_height = 2 * pixel;
		if (bar_height < pixel)
			bar_height = pixel;
		list_check_round(walk, x + (side - bar_width) / 2, y + (side - bar_height) / 2, bar_width, bar_height, bar_height / 4, colors->mark);
	} else if (checked) {
		list_strokes(walk, list_tick, 2, x, y, side, colors->mark);
	}
}

/* Fills a rectangle of a checkbox, a radio button or a scroll bar's thumb, its four corners round by one radius. */
static void
list_check_round(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	layout_unit radius,
	uint32_t color)
{
	struct list_shape shape;
	int corner;

	/* The shape, which nothing is drawn of when it is empty. */
	shape.x = x;
	shape.y = y;
	shape.width = width;
	shape.height = height;
	for (corner = 0; corner < 4; corner++) {
		shape.radius[corner][0] = radius;
		shape.radius[corner][1] = radius;
	}
	list_round_fill(walk, &shape, color);
}

/*
 * Draws straight strokes in a square, each given by its four corners in
 * order around it (in shares of the side): a row of pixels at a time between
 * the edges that cross the row's middle, whose ends cover the pixels they
 * cross in part, which smooths the slopes.
 */
static void
list_strokes(
	struct list_walk *walk,
	const float strokes[][4][2],
	int count,
	layout_unit x,
	layout_unit y,
	layout_unit side,
	uint32_t color)
{
	const float *from;
	const float *to;
	float middle;
	float cross;
	float left;
	float right;
	float cover;
	layout_unit row;
	uint32_t alpha;
	int column;
	int last;
	int run;
	int stroke;
	int corner;

	/* Each stroke's part of each row. */
	for (row = 0; row < side; row += LAYOUT_UNIT) {
		middle = (float)(row + LAYOUT_UNIT / 2) / (float)side;
		for (stroke = 0; stroke < count; stroke++) {
			left = 1.0f;
			right = 0.0f;
			for (corner = 0; corner < 4; corner++) {
				from = strokes[stroke][corner];
				to = strokes[stroke][(corner + 1) % 4];
				if ((from[1] <= middle) == (to[1] <= middle))
					continue;
				cross = from[0] + (to[0] - from[0]) * (middle - from[1]) / (to[1] - from[1]);
				left = fminf(left, cross);
				right = fmaxf(right, cross);
			}

			/* A stroke the row misses draws nothing; of the others, a pixel an end is in is as faint as it is little covered. */
			if (left >= right)
				continue;
			left = layout_to_px(x) + left * layout_to_px(side);
			right = layout_to_px(x) + right * layout_to_px(side);
			last = (int)ceilf(right);
			for (column = (int)floorf(left); column < last; column += run) {
				/* The pixels wholly between the ends are one rectangle. */
				run = 1;
				if ((float)column >= left && (float)(column + 1) <= right)
					run = (int)floorf(right) - column;
				cover = 1.0f;
				if (run == 1)
					cover = fminf(right, (float)(column + 1)) - fmaxf(left, (float)column);
				alpha = (uint32_t)((float)(color >> 24) * cover + 0.5f);
				list_rect(walk, column * LAYOUT_UNIT, y + row, run * LAYOUT_UNIT, LAYOUT_UNIT, (alpha << 24) | (color & 0x00ffffffU));
			}
		}
	}
}

/*
 * Draws the frame and the ground the theme gives a button, a field, a select
 * or a color input that the page gives no background and no border: a line of
 * one pixel with its corners a little round, whatever the widths of its
 * borders are.
 */
static void
list_native_frame(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct dom_element *element;
	struct list_shape shape;
	const struct list_control_colors *colors;
	const struct list_state_colors *moved;
	uint32_t sides[4];
	layout_unit widths[4];
	uint32_t frame;
	uint32_t ground;
	layout_unit pixel;
	int corner;
	int disabled;
	int button;
	int input_type;

	/* A button's frame is the theme's gray while it is enabled (its border's own color is the text's), and its ground the theme's while it is not. */
	colors = box->style->scheme_dark ? &list_control_dark : &list_control_light;
	element = (const struct dom_element *)box->node;
	disabled = dom_element_disabled(element);
	frame = box->style->border_color[CSS_TOP];
	ground = box->style->background_color;
	button = 0;
	if (box->style->border_style[CSS_TOP] == CSS_BORDER_OUTSET)
		button = 1;

	/* A color input is a button too; the type attribute of another element says nothing. */
	if (element->tag == DOM_TAG_INPUT) {
		input_type = dom_input_type(element);
		if (input_type == DOM_INPUT_COLOR)
			button = 1;
	}

	/* The theme's colors take the place of the style's for a button, and for a select, whose own ground is a button's. */
	if (button && !disabled)
		frame = colors->button_frame;
	if (button && disabled)
		ground = colors->button_disabled;
	if (element->tag == DOM_TAG_SELECT)
		ground = colors->field;

	/* A disabled field of the dark scheme lets nothing under it show. */
	if (!button && disabled && box->style->scheme_dark) {
		frame = colors->disabled_frame;
		ground = colors->field;
	}

	/* The pointer on the control or a press moves them. */
	moved = list_state_find(box);
	if (moved != NULL && button) {
		frame = moved->button_frame;
		ground = moved->button;
	} else if (moved != NULL) {
		frame = moved->frame;
	}

	/* The ground, then the frame over its edge (a disabled button of the dark scheme shows none). */
	pixel = list_control_pixel(box);
	(void)list_border_shape(box, &shape);
	for (corner = 0; corner < 4; corner++) {
		shape.radius[corner][0] = LIST_CONTROL_RADIUS * pixel;
		shape.radius[corner][1] = LIST_CONTROL_RADIUS * pixel;
		sides[corner] = frame;
		widths[corner] = pixel;
	}
	list_round_fill(walk, &shape, ground);
	if (!button || !disabled || !box->style->scheme_dark)
		list_round_ring(walk, &shape, widths, sides);
}

/* The width of a line the theme draws: a pixel, or as many whole ones as the page's zoom makes of it. */
static layout_unit
list_control_pixel(
	const struct layout_box *box)
{
	float zoom;

	zoom = floorf(box->style->zoom_eff);
	if (zoom < 1.0f)
		zoom = 1.0f;

	/* Succeeded: the width in layout units. */
	return (layout_unit)zoom * LAYOUT_UNIT;
}

/* Draws a color input's swatch, the color it holds in a thin frame, inside its content box. */
static void
list_color_swatch(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content)
{
	struct wb_units value;
	uint32_t color;
	uint32_t frame;
	layout_unit pixel;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	size_t index;
	uint16_t unit;
	int error;

	/* Its value, which is # and six digits always. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		walk->error = error;
		return;
	}
	color = 0U;
	for (index = 1; index < value.length && index < 7U; index++) {
		unit = value.data[index];
		color = color * 16U + (uint32_t)(unit <= '9' ? unit - '0' : (unit | 0x20) - 'a' + 10);
	}
	wb_units_release(&value);

	/* The frame, then the color inside it. */
	pixel = list_control_pixel(box);
	frame = box->style->scheme_dark ? 0xff858585U : 0xff777777U;
	x = content->x + 2 * pixel;
	y = content->y + 4 * pixel;
	width = content->width - 4 * pixel;
	height = content->height - 8 * pixel;
	list_rect(walk, x, y, width, height, frame);
	list_rect(walk, x + pixel, y + pixel, width - 2 * pixel, height - 2 * pixel, 0xff000000U | (color & 0xffffffU));
}

/*
 * Reports what a box's accent-color fills its control with (over its scheme's canvas, so that the fill is opaque), and
 * tells whether the control is drawn in the dark scheme's colors: in its own scheme's when the fill stands out from what
 * lies next to it there (light and dark: a checkbox's mark, a slider's track), or else in the other's.
 */
static int
list_accent_scheme(
	const struct layout_box *box,
	uint32_t light,
	uint32_t dark,
	uint32_t *accent)
{
	uint32_t color;
	uint32_t canvas;
	uint32_t alpha;
	uint32_t part;
	uint32_t under;
	uint32_t made;
	uint32_t against;
	double contrast;
	int shift;

	/* The color, over the canvas. */
	color = box->style->accent_color != CSS_CURRENT_COLOR ? box->style->accent_color : box->style->color;
	canvas = box->style->scheme_dark ? LIST_CANVAS_DEFAULT_DARK : LIST_CANVAS_DEFAULT;
	alpha = color >> 24;
	made = 0xff000000U;
	for (shift = 0; shift <= 16; shift += 8) {
		part = (color >> shift) & 0xffU;
		under = (canvas >> shift) & 0xffU;
		made |= ((part * alpha + under * (255U - alpha) + 127U) / 255U) << shift;
	}
	*accent = made;

	/* How much it stands out from what lies next to it in the box's scheme. */
	against = box->style->scheme_dark ? dark : light;
	contrast = list_contrast(made, against);

	/* The other scheme for a fill that hardly shows in its own. */
	if (contrast < LIST_ACCENT_CONTRAST)
		return !box->style->scheme_dark;

	/* Reports the box's own scheme. */
	return box->style->scheme_dark;
}

/* The contrast ratio of two opaque colors (1 to 21). */
static double
list_contrast(
	uint32_t first,
	uint32_t second)
{
	double one;
	double other;

	/* Each luminance, raised so that black has a ratio. */
	one = list_luminance(first);
	one += 0.05;
	other = list_luminance(second);
	other += 0.05;

	/* The lighter one over the darker one. */
	if (one > other)
		return one / other;

	/* Reports the ratio with the second color the lighter. */
	return other / one;
}

/* The relative luminance of an sRGB color (0 to 1). */
static double
list_luminance(
	uint32_t color)
{
	/* The share of blue, green and red in the luminance. */
	static const double weights[3] = { 0.0722, 0.7152, 0.2126 };
	double part;
	double sum;
	int index;

	/* Blue, green and red, each made linear. */
	sum = 0.0;
	for (index = 0; index < 3; index++) {
		part = (double)((color >> (index * 8)) & 0xffU) / 255.0;
		if (part <= 0.04045) {
			part /= 12.92;
		} else {
			part = pow((part + 0.055) / 1.055, 2.4);
		}
		sum += part * weights[index];
	}

	/* Reports their weighed sum. */
	return sum;
}

/*
 * Finds the colors of a control the pointer is on or presses, in its box's
 * scheme.  Returns NULL for one that is at rest or cannot be used, and for a
 * list box, whose frame stays as it is.
 */
static const struct list_state_colors *
list_state_find(
	const struct layout_box *box)
{
	struct dom_element *element;
	int disabled;
	int rows;
	int dark;
	int pressed;

	/* At rest. */
	element = (struct dom_element *)box->node;
	if ((element->user_state & (DOM_USER_ACTIVE | DOM_USER_HOVER)) == 0U)
		return NULL;

	/* Neither a disabled control nor a list box answers the pointer. */
	disabled = dom_element_disabled(element);
	if (disabled)
		return NULL;
	if (element->tag == DOM_TAG_SELECT) {
		rows = dom_select_list_rows(element);
		if (rows != 0)
			return NULL;
	}

	/* A press wins over the pointer being there. */
	dark = 0;
	if (box->style->scheme_dark)
		dark = 1;
	pressed = 0;
	if ((element->user_state & DOM_USER_ACTIVE) != 0U)
		pressed = 1;

	/* Succeeded: the colors of the state. */
	return &list_state_palette[dark][pressed];
}

/* An accent with its HSL lightness moved by a step: the fill of a control the pointer is on, or that the main button is held on. */
static uint32_t
list_accent_moved(
	uint32_t accent,
	double step)
{
	double parts[3];
	double most;
	double least;
	double light;
	double moved;
	double spread;
	double wide;
	double part;
	uint32_t made;
	int index;

	/* The channels, and the largest and the smallest of them. */
	most = 0.0;
	least = 1.0;
	for (index = 0; index < 3; index++) {
		parts[index] = (double)((accent >> (index * 8)) & 0xffU) / 255.0;
		if (parts[index] > most)
			most = parts[index];
		if (parts[index] < least)
			least = parts[index];
	}

	/* The lightness between them, moved a step darker or lighter and kept in range. */
	light = (most + least) / 2.0;
	moved = light + step;
	if (moved < 0.0)
		moved = 0.0;
	if (moved > 1.0)
		moved = 1.0;

	/* The same hue and saturation there: each channel's distance from the lightness grows as the room on both sides of it does. */
	spread = 1.0 - fabs(2.0 * light - 1.0);
	wide = 1.0 - fabs(2.0 * moved - 1.0);
	made = 0xff000000U;
	for (index = 0; index < 3; index++) {
		part = moved;
		if (spread > 0.0)
			part += (parts[index] - light) * wide / spread;
		made |= (uint32_t)(part * 255.0 + 0.5) << (index * 8);
	}

	/* Reports the moved fill, opaque. */
	return made;
}

/* Draws a slider, cut to its padding box when its overflow does not show. */
static void
list_range_clipped(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit width,
	layout_unit height)
{
	int clips;

	/* Cuts to the padding box, for one that clips. */
	clips = layout_clips(box);
	if (clips)
		list_clip(walk, box);

	list_range(walk, box, width, height);

	/* Ends the cut. */
	if (clips)
		list_unclip(walk);
}

/*
 * Draws a slider: the theme's track in Chromium's look (list_range_theme), the track its rules give it, and over them
 * the thumb, the theme's disc or a box of its rules' style, where the value puts it (layout_range_place).  What the
 * track's style does to all it holds (its opacity, its transform, a clip) is done to the thumb too.
 */
static void
list_range(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit width,
	layout_unit height)
{
	const struct list_range_colors *colors;
	struct list_range_colors accented;
	struct dom_element *element;
	struct layout_range range;
	struct layout_range themed;
	struct list_part track;
	struct list_part thumb;
	struct list_shape disc;
	layout_unit left;
	layout_unit top;
	layout_unit side;
	uint32_t accent;
	double ratio;
	double step;
	int disabled;
	int dark;
	int drawn;
	int thumb_drawn;
	int clips;
	int state;
	int corner;
	int error;

	/* The control's state: how far its value is, and where that puts its thumb. */
	if (walk->error != 0 || box->node == NULL || box->node->type != DOM_ELEMENT)
		return;
	element = (struct dom_element *)box->node;
	error = dom_input_range_ratio(element, &ratio);
	if (error != 0) {
		walk->error = error;
		return;
	}
	layout_range_place(box, ratio, &range);

	/*
	 * The theme's track stays with the slider whatever the rules do to theirs: its fill runs from the slider's own start to
	 * the thumb's place on the rules' track.
	 */
	themed = range;
	themed.reversed = layout_range_reversed(box->style);
	if (range.vertical) {
		themed.thumb.y -= range.track.y + range.moved_y;
	} else {
		themed.thumb.x -= range.track.x + range.moved_x;
	}

	/* Its parts are placed from the corner of the slider's content box. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	themed.thumb.x += left;
	themed.thumb.y += top;
	range.track.x += left;
	range.track.y += top;
	range.thumb.x += left;
	range.thumb.y += top;

	/* A disabled one is drawn faded; one the main button is held on, lighter; one the pointer is on, darker. */
	disabled = dom_element_disabled(element);
	colors = box->style->scheme_dark ? &list_range_dark : &list_range_light;
	state = LIST_RANGE_REST;
	if (disabled)
		state = LIST_RANGE_DISABLED;
	else if (walk->source != NULL && walk->source->range_pressed == element)
		state = LIST_RANGE_PRESSED;
	else if ((element->user_state & DOM_USER_HOVER) != 0U)
		state = LIST_RANGE_HOVERED;

	/* accent-color fills the value and the thumb of one that is not disabled, in the scheme whose track shows next to it. */
	if (!disabled && box->style->accent_set) {
		dark = list_accent_scheme(box, list_range_light.track[LIST_RANGE_REST], list_range_dark.track[LIST_RANGE_REST], &accent);
		accented = dark ? list_range_dark : list_range_light;
		accented.value[LIST_RANGE_REST] = accent;
		step = LIST_ACCENT_STEP;
		if (dark)
			step = -LIST_ACCENT_STEP;
		accented.value[LIST_RANGE_PRESSED] = list_accent_moved(accent, step);
		accented.value[LIST_RANGE_HOVERED] = list_accent_moved(accent, -step);
		colors = &accented;
	}

	/* The theme's disc stays half a pixel inside its square, which may be larger than the slider. */
	side = range.thumb.width > LAYOUT_UNIT ? range.thumb.width - LAYOUT_UNIT : 0;
	disc.x = range.thumb.x + LAYOUT_UNIT / 2;
	disc.y = range.thumb.y + LAYOUT_UNIT / 2;
	disc.width = side;
	disc.height = side;
	for (corner = 0; corner < 4; corner++) {
		disc.radius[corner][0] = side / 2;
		disc.radius[corner][1] = side / 2;
	}

	/* The theme's track. */
	if (box->style->appearance != CSS_APPEARANCE_NONE)
		list_range_theme(walk, box, width, height, &themed, colors, state);

	/* The track of the page's rules, around the thumb. */
	drawn = 1;
	clips = 0;
	if (range.track.style != NULL) {
		drawn = list_part_begin(walk, &range.track, &track);
		if (drawn) {
			list_box_own(walk, &range.track, &range.track, 0, LIST_BOX_DECORATION);
			clips = layout_clips(&range.track);
			if (clips)
				list_clip(walk, &range.track);
		}
	}

	/* A thumb that shows, with rules for it, starts its own painting. */
	thumb_drawn = 0;
	if (drawn && range.has_thumb && range.thumb.style != NULL)
		thumb_drawn = list_part_begin(walk, &range.thumb, &thumb);

	/* The thumb: the theme's disc (over the shadows of its rules), or a box of its rules. */
	if (drawn && range.has_thumb && range.thumb.style == NULL) {
		list_round_fill(walk, &disc, colors->value[state]);
	} else if (thumb_drawn) {
		if (!range.native_thumb) {
			list_box_own(walk, &range.thumb, &range.thumb, 0, LIST_BOX_DECORATION);
		} else if (range.thumb.style->visibility != LIST_VISIBILITY_HIDDEN) {
			list_shadows(walk, &range.thumb, 0);
			list_round_fill(walk, &disc, colors->value[state]);
		}

		/* A shown thumb's outline goes over it. */
		if (range.thumb.style->visibility != LIST_VISIBILITY_HIDDEN)
			list_outline(walk, &range.thumb);
		list_part_end(walk, &range.thumb, &thumb);
	}

	/* The ticks of its datalist, beside the track. */
	if (drawn)
		list_range_ticks(walk, box, element, &range, left, top);

	/* The track's clip ends around the thumb. */
	if (clips)
		list_unclip(walk);

	/* A shown track's outline goes over both, outside its own clip. */
	if (drawn && range.track.style != NULL && range.track.style->visibility != LIST_VISIBILITY_HIDDEN)
		list_outline(walk, &range.track);

	/* So does the rest of the track's painting. */
	if (drawn && range.track.style != NULL)
		list_part_end(walk, &range.track, &track);
}

/*
 * Draws a slider's ticks: a short grey line a pixel wide beside the track, at
 * each place its thumb's middle stands for a value of the datalist (lines on
 * the same pixel are one).
 */
static void
list_range_ticks(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct dom_element *element,
	const struct layout_range *range,
	layout_unit left,
	layout_unit top)
{
	double ratios[LIST_RANGE_TICKS];
	layout_unit side;
	layout_unit at;
	layout_unit last;
	layout_unit pixel;
	layout_unit length;
	layout_unit across;
	size_t count;
	size_t index;
	double ratio;
	float zoom;
	int error;

	error = dom_range_ticks(element, ratios, LIST_RANGE_TICKS, &count);
	if (error != 0) {
		walk->error = error;
		return;
	}
	if (count == 0U || !range->has_thumb || range->travel <= 0)
		return;

	/* The thumb's side along the slider, whose middle a value stands at. */
	zoom = box->style->zoom_eff;
	if (range->vertical)
		side = range->thumb.border[CSS_TOP] + range->thumb.padding[CSS_TOP] + range->thumb.height +
		    range->thumb.padding[CSS_BOTTOM] + range->thumb.border[CSS_BOTTOM];
	else
		side = range->thumb.border[CSS_LEFT] + range->thumb.padding[CSS_LEFT] + range->thumb.width +
		    range->thumb.padding[CSS_RIGHT] + range->thumb.border[CSS_RIGHT];

	/* The lines stand in the room after the track, a pixel in from it. */
	if (range->vertical)
		across = left + box->width;
	else
		across = top + box->height;
	across -= layout_from_px((float)(LAYOUT_RANGE_TICK_ROOM - 1) * zoom);
	pixel = layout_from_px(zoom);
	length = layout_from_px(4.0f * zoom);
	last = -1;
	for (index = 0; index < count; index++) {
		ratio = range->reversed ? 1.0 - ratios[index] : ratios[index];
		at = range->from + side / 2 + (layout_unit)((double)range->travel * ratio) - pixel / 2;
		if (at == last)
			continue;
		last = at;
		if (range->vertical)
			list_rect(walk, across, top + at, length, pixel, LIST_RANGE_TICK);
		else
			list_rect(walk, left + at, across, pixel, length, LIST_RANGE_TICK);
	}
}

/*
 * Draws a progress bar as Chromium's look: along the middle of its border box, half as thick as that, a bar with round
 * ends and a thin frame, filled as far as the value (an indeterminate one's by a block a fifth of the bar).
 */
static void
list_progress(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct list_range_colors *colors;
	const struct dom_element *element;
	struct list_shape track;
	struct list_area filled;
	layout_unit frame[4];
	uint32_t frame_colors[4];
	layout_unit width;
	layout_unit height;
	layout_unit along;
	layout_unit part;
	layout_unit line;
	layout_unit narrow;
	uint32_t value;
	double position;
	float zoom;
	int vertical;
	int reversed;
	int dark;
	int corner;

	/* Takes its border box, at whole pixels. */
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	track.x = (layout_unit)floorf(layout_to_px(box->x) + 0.5f) * LAYOUT_UNIT;
	track.y = (layout_unit)floorf(layout_to_px(box->y) + 0.5f) * LAYOUT_UNIT;
	track.width = (layout_unit)floorf(layout_to_px(box->x + width) + 0.5f) * LAYOUT_UNIT - track.x;
	track.height = (layout_unit)floorf(layout_to_px(box->y + height) + 0.5f) * LAYOUT_UNIT - track.y;
	if (walk->error != 0 || track.width <= 0 || track.height <= 0)
		return;

	/* Finds which way its length runs, and how long it is. */
	vertical = 0;
	along = track.width;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		vertical = 1;
		along = track.height;
	}

	/* Takes the share of it that is filled; an indeterminate one shows a block. */
	element = (const struct dom_element *)box->node;
	position = dom_progress_position(element);
	if (position < 0.0)
		position = 1.0 / LIST_PROGRESS_BLOCKS;

	/* Places the filled part, in whole pixels, from the end the text starts at. */
	part = (layout_unit)(layout_to_px(along) * position) * LAYOUT_UNIT;
	reversed = layout_range_reversed(box->style);
	filled.x = track.x;
	filled.y = track.y;
	filled.width = track.width;
	filled.height = track.height;
	if (vertical) {
		filled.height = part;
		if (reversed)
			filled.y = track.y + along - part;
	} else {
		filled.width = part;
		if (reversed)
			filled.x = track.x + along - part;
	}

	/* The bar is the middle half of the box. */
	if (vertical) {
		track.x += track.width / 4;
		track.width /= 2;
	} else {
		track.y += track.height / 4;
		track.height /= 2;
	}

	/* Rounds its ends by half its thickness. */
	narrow = track.height;
	if (track.width < track.height)
		narrow = track.width;
	for (corner = 0; corner < 4; corner++) {
		track.radius[corner][0] = narrow / 2;
		track.radius[corner][1] = track.radius[corner][0];
	}

	/* The colors of a slider's track; accent-color fills the value, in the scheme whose track shows next to it. */
	colors = box->style->scheme_dark ? &list_range_dark : &list_range_light;
	value = colors->value[LIST_RANGE_REST];
	if (box->style->accent_set) {
		dark = list_accent_scheme(box, list_range_light.track[LIST_RANGE_REST], list_range_dark.track[LIST_RANGE_REST], &value);
		colors = dark ? &list_range_dark : &list_range_light;
	}

	/* Draws the bar. */
	list_round_fill(walk, &track, colors->track[LIST_RANGE_REST]);

	/* Draws the part of it that is filled. */
	if (part > 0) {
		list_clip_rect(walk, &filled);
		list_round_fill(walk, &track, value);
		list_unclip(walk);
	}

	/* Takes the frame's width: a CSS pixel at its zoom, and no thinner than a pixel. */
	zoom = box->style->zoom_eff;
	line = LAYOUT_UNIT;
	if (zoom >= 1.0f)
		line = (layout_unit)(int)zoom * LAYOUT_UNIT;

	/* Draws the frame over both. */
	for (corner = 0; corner < 4; corner++) {
		frame[corner] = line;
		frame_colors[corner] = colors->frame[LIST_RANGE_REST];
	}
	list_round_ring(walk, &track, frame, frame_colors);
}

/*
 * Draws the theme's track of a slider as Chromium's look: along the middle of its border box, no thicker than that, a
 * bar with round ends and a thin frame, filled up to the thumb.
 */
static void
list_range_theme(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit width,
	layout_unit height,
	const struct layout_range *range,
	const struct list_range_colors *colors,
	int state)
{
	struct list_shape track;
	struct list_shape part;
	layout_unit frame[4];
	uint32_t frame_colors[4];
	layout_unit thick;
	layout_unit line;
	layout_unit inside;
	layout_unit back;
	layout_unit across;
	layout_unit end;
	float zoom;
	int corner;
	int at_start;

	/* The track's ends are a pixel inside the border box; its frame is a pixel at its zoom, cut to whole pixels. */
	zoom = box->style->zoom_eff;
	thick = layout_from_px((float)LIST_RANGE_TRACK * zoom);

	/* The value ends half the track's thickness inside the thumb, which shows where the thumb does not hide it (a translucent slider). */
	inside = thick / 2;

	/* The track is no thicker than the slider. */
	across = range->vertical ? width : height;
	if (thick > across)
		thick = across;

	/* The frame's line. */
	line = zoom >= 1.0f ? (layout_unit)(int)zoom * LAYOUT_UNIT : LAYOUT_UNIT;

	/* The track, along the middle of the border box. */
	track.x = box->x + LAYOUT_UNIT;
	track.y = box->y + LAYOUT_UNIT;
	track.width = width - 2 * LAYOUT_UNIT;
	track.height = height - 2 * LAYOUT_UNIT;
	if (range->vertical) {
		track.x = box->x + (width - thick) / 2;
		track.width = thick;
	} else {
		track.y = box->y + (height - thick) / 2;
		track.height = thick;
	}

	/* One with no room draws nothing. */
	if (width <= 0 || height <= 0 || track.width <= 0 || track.height <= 0)
		return;

	/* Its fill, and the part of the value over it, which ends inside the thumb. */
	for (corner = 0; corner < 4; corner++) {
		track.radius[corner][0] = (track.width < track.height ? track.width : track.height) / 2;
		track.radius[corner][1] = track.radius[corner][0];
	}
	list_round_fill(walk, &track, colors->track[state]);
	part = track;

	/* A value that grows from the right or the bottom ends inside the thumb's far edge; with no thumb, past it. */
	back = inside;
	if (!range->has_thumb)
		back = -inside;

	/* From the end the value grows from to the thumb. */
	if (range->vertical) {
		if (range->reversed) {
			end = range->thumb.y + range->thumb.height - back;
			part.height = track.y + track.height - end;
			part.y = end;
		} else {
			part.height = range->thumb.y + inside - track.y;
		}
	} else {
		if (range->reversed) {
			end = range->thumb.x + range->thumb.width - back;
			part.width = track.x + track.width - end;
			part.x = end;
		} else {
			part.width = range->thumb.x + inside - track.x;
		}
	}

	/* Its end under the thumb is square. */
	for (corner = 0; corner < 4; corner++) {
		/* Whether the corner is at the left (or the top) end. */
		at_start = 0;
		if (corner == CSS_TOP_LEFT) {
			at_start = 1;
		} else if (range->vertical && corner == CSS_TOP_RIGHT) {
			at_start = 1;
		} else if (!range->vertical && corner == CSS_BOTTOM_LEFT) {
			at_start = 1;
		}

		/* The corners at the end the value grows from stay round. */
		if (at_start != range->reversed)
			continue;
		part.radius[corner][0] = 0;
		part.radius[corner][1] = 0;
	}
	list_round_fill(walk, &part, colors->value[state]);

	/* The frame over both. */
	for (corner = 0; corner < 4; corner++) {
		frame[corner] = line;
		frame_colors[corner] = colors->frame[state];
	}
	list_round_ring(walk, &track, frame, frame_colors);
}

/*
 * Starts the painting of a slider's track or thumb, a box that is not in the tree (layout_range_place has moved it by
 * its transform): what its filter, transform, blend or clip-path does begins.  Reports 0, and starts nothing, for one
 * that shows nothing.
 */
static int
list_part_begin(
	struct list_walk *walk,
	struct layout_box *part,
	struct list_part *begun)
{
	struct paint_item *item;

	/* One of no opacity paints nothing, nor does what is in it. */
	if (walk->error != 0 || part->style->opacity <= LIST_OPACITY_NONE)
		return 0;

	/* Its group, which no later change of its transform alone is given to: the box is this painting's copy. */
	begun->grouped = list_effect_grouped(walk, part);
	begun->group_at = walk->list->items.count;
	if (begun->grouped) {
		list_group_begin(walk, part);
		if (walk->error == 0 && walk->list->items.count > begun->group_at) {
			item = wb_vector_at(&walk->list->items, begun->group_at);
			item->turned_by = NULL;
		}
	}

	/* What it paints goes inside its clip-path. */
	begun->first = walk->list->items.count;
	begun->clipped = list_clip_path(walk, part);

	/* Succeeded: the part is being painted. */
	return 1;
}

/* Ends the painting of a slider's track or thumb: its clip-path, its scale, its opacity and its group. */
static void
list_part_end(
	struct list_walk *walk,
	const struct layout_box *part,
	const struct list_part *begun)
{
	/* The clip-path ends first. */
	if (begun->clipped)
		list_unclip(walk);

	/* The part's scale applies to what it painted. */
	list_scale(walk, begun->first, part);

	/* So does its opacity, to its group's picture when it has one. */
	if (begun->grouped)
		list_group_end(walk, begun->group_at, part, part, 0, part->style->opacity);
	else if (part->style->opacity < 1.0f)
		list_fade(walk, begun->first, part->style->opacity);
}

/*
 * Draws a control's text in its content box and records where it went: a
 * field's value (bullets for a password, the placeholder in gray when it
 * is empty) placed by its direction and text-align, scrolled to keep the
 * caret in view and clipped to the content box, a button's label centered,
 * a textarea's lines from the top.  A placeholder and a button's label are
 * drawn in the order the bidirectional algorithm shows them.
 */
static void
list_control_text(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct dom_element *element;
	struct dom_control *control;
	const struct vm_string *alt;
	struct list_area content;
	struct list_area clip;
	struct text_font font;
	struct text_font shown_font;
	const struct css_style *shown_style;
	struct layout_shown shown;
	struct layout_units_line ordered;
	struct wb_units value;
	layout_unit line;
	layout_unit ascent;
	layout_unit width;
	layout_unit icon;
	layout_unit total;
	layout_unit text_left;
	layout_unit icon_x;
	layout_unit icon_y;
	layout_unit caret;
	layout_unit chosen;
	layout_unit indent;
	layout_unit left;
	layout_unit top;
	layout_unit lead;
	layout_unit caret_lead;
	layout_unit room;
	layout_unit least;
	layout_unit bound;
	layout_unit most;
	layout_unit caret_x;
	float zoom;
	uint32_t color;
	int editable;
	int input_type;
	int image_button;
	layout_unit cell_left;
	layout_unit cell_right;
	layout_unit reach;
	const struct layout_highlight_style *selection;
	size_t selected_start;
	size_t selected_end;
	size_t length;
	int composing;
	int grounded;
	int blocked;
	int hinted;
	int drawn;
	int empty;
	int align;
	int rtl;
	int error;

	/* Only an element's control has text. */
	if (walk->error != 0 || box->node == NULL || box->node->type != DOM_ELEMENT)
		return;
	element = (struct dom_element *)box->node;

	/* The content box. */
	content.x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	content.y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	content.width = box->width;
	content.height = box->height;
	indent = layout_from_px(box->style->text_indent.value);
	if (css_length_relative(&box->style->text_indent))
		indent = layout_length_percent(content.width, &box->style->text_indent);

	/* The font and the line the text is set in. */
	list_style_font(walk, box->style, &font);
	font.letter = (int)layout_letter_spacing(box->style);
	error = layout_control_text_line(walk->source != NULL ? walk->source : walk->tree, box, &line, &ascent);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/* A date or time input draws its fields and its picker's indicator. */
	if (box->control == DOM_CONTROL_TEXT) {
		input_type = list_datetime(walk, box, element, &content, &font, list_control_color(box->style));
		if (input_type != 0)
			return;
	}

	/* A file input draws its button and what is chosen. */
	if (box->control == DOM_CONTROL_TEXT) {
		drawn = list_file(walk, box, element, &content, &font, list_control_color(box->style));
		if (drawn != 0)
			return;
	}

	/* A textarea's lines go their own way. */
	if (box->control == DOM_CONTROL_TEXTAREA) {
		list_textarea(walk, box, element, &content, &font, line, ascent);
		return;
	}

	/* A color input shows its color, and no text. */
	if (box->control == DOM_CONTROL_TEXT) {
		input_type = dom_input_type(element);
		if (input_type == DOM_INPUT_COLOR) {
			list_color_swatch(walk, box, element, &content);
			return;
		}
	}

	/* So does a select's chosen option and its arrow. */
	if (box->control == DOM_CONTROL_SELECT) {
		list_select(walk, box, element, &content, &font, line, ascent);
		return;
	}

	/* A field keeps its state for the caret; a button only shows its label. */
	editable = 0;
	if (box->control == DOM_CONTROL_TEXT || box->control == DOM_CONTROL_PASSWORD)
		editable = 1;
	control = NULL;
	if (editable) {
		control = dom_control_of(element);
		if (control == NULL) {
			walk->error = ENOMEM;
			return;
		}
	}

	/* The text shown, and its color. */
	layout_shown_init(&shown);
	color = list_control_color(box->style);
	error = list_control_shown(box, element, control, &shown, &color, &hinted);

	/* A placeholder is set in its own style's font and alignment, on the field's line. */
	shown_style = box->style;
	shown_font = font;
	if (error == 0 && hinted) {
		shown_style = list_placeholder_style(box);
		list_style_font(walk, shown_style, &shown_font);
		shown_font.letter = (int)layout_letter_spacing(shown_style);
	}

	if (error == 0)
		error = layout_units_width(walk->text, &shown_font, shown.text.data, shown.text.length, &width);
	if (error != 0) {
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}

	/* Aligns and bounds scroll for a negative text advance (large negative letter-spacing) as zero width. */
	if (width < 0)
		width = 0;

	/* The line is centered in the content box's height. */
	top = content.y + (content.height - line) / 2;

	/* A button's label is placed by text-align (centered by the user agent's sheet), its runs in the order they show. */
	if (!editable) {
		/* A broken image button with an explicit empty alt draws neither icon nor label. */
		image_button = 0;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT) {
			input_type = dom_input_type(element);
			if (input_type == DOM_INPUT_IMAGE)
				image_button = 1;
		}
		if (image_button != 0) {
			alt = dom_attribute_ascii(element, "alt");
			if (alt != NULL && alt->length == 0) {
				layout_shown_release(&shown);
				return;
			}
		}

		/* Orders the label runs for the control's writing direction. */
		rtl = layout_control_rtl(element, box->style, shown.text.data, shown.text.length, 0);
		error = layout_units_line_begin(&ordered, walk->text, &font, shown.text.data, shown.text.length, 0, shown.text.length, rtl);
		if (error != 0) {
			layout_shown_release(&shown);
			walk->error = error;
			return;
		}

		/* Reserves 16px for the broken-image icon beside an image button's label. */
		zoom = 1.0f;
		if (box->style->zoom_eff > 0.0f)
			zoom = box->style->zoom_eff;
		icon = 0;
		if (image_button != 0)
			icon = layout_from_px(16.0f * zoom);
		total = width + icon;

		/* The label is a last line, placed as a field's line is; a centered one running from the left stays centered. */
		align = css_text_align_line(box->style, 1);
		if (align == CSS_TEXT_ALIGN_CENTER && !rtl)
			left = content.x + indent + (content.width - indent - total) / 2;
		else
			left = content.x + layout_control_lead(box->style, rtl, content.width, indent, total, 0, 1);

		/* Paints the broken-image icon on the inline-start side and shifts the label past it. */
		text_left = left;
		if (image_button != 0) {
			icon_x = left;
			if (rtl)
				icon_x = left + width;
			icon_y = content.y + (content.height - icon) / 2;
			if (content.width >= icon && content.height >= icon)
				list_broken_icon(walk, icon_x, icon_y, zoom);
			if (!rtl)
				text_left = left + icon;
		}
		list_units_line(walk, &ordered, color, text_left, top + ascent);
		layout_units_line_end(&ordered);
		layout_shown_release(&shown);
		return;
	}

	/* The direction follows the value (which holds what is composed): an empty field (which may show its placeholder) has none of its own. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	composing = 0;
	if (error == 0)
		composing = list_composing(box, control, value.length);
	if (error != 0) {
		wb_units_release(&value);
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}
	rtl = layout_control_rtl(element, box->style, value.data, value.length, 0);
	empty = value.length == 0;
	length = value.length;
	wb_units_release(&value);

	/* What of it is selected and painted by a ::selection rule. */
	selected_start = 0;
	selected_end = 0;
	selection = list_control_highlight(walk, element);
	if (selection != NULL)
		list_control_selected(control, length, &shown, &selected_start, &selected_end);

	/* A field with suggestions keeps room at its right for their indicator. */
	list_suggest_indicator(walk, box, element, &content);

	/* The line shown, its runs in the order they show from the left. */
	error = layout_units_line_begin(&ordered, walk->text, &shown_font, shown.text.data, shown.text.length, 0, shown.text.length, rtl);
	if (error != 0) {
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}

	/* The caret's place on the line (at the start while the placeholder shows). */
	error = list_caret_offset(&ordered, element, control, &shown, &caret);

	/* While a part is converted the page is told its start, which stays as its end moves from candidate to candidate. */
	chosen = caret;
	if (error == 0 && composing)
		error = layout_units_line_x(&ordered, layout_shown_unit(&shown, list_compose_place(control, composing)), &chosen);
	if (error != 0) {
		layout_units_line_end(&ordered);
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}

	/* The line's place in the box.  An empty field's caret stands where a line of no width would, not by its placeholder. */
	lead = layout_control_lead(shown_style, rtl, content.width, indent, width, 0, 1);
	caret_lead = lead;
	if (empty)
		caret_lead = layout_control_lead(box->style, rtl, content.width, indent, 0, 0, 1);

	/* A kana input's caret covers the next character, or a character's width at the line's end and in an empty field. */
	blocked = list_caret_blocks(walk, box, element);
	cell_left = 0;
	cell_right = 0;
	if (blocked && empty) {
		cell_left = caret_lead - lead;
		if (rtl)
			cell_left -= layout_from_px(font.size);

		/* One character wide; narrower than a pixel keeps the line. */
		cell_right = cell_left + layout_from_px(font.size);
		blocked = 0;
		if (cell_right - cell_left >= LAYOUT_UNIT)
			blocked = 1;
	} else if (blocked) {
		list_caret_cell(walk, &ordered, &font, layout_shown_unit(&shown, control->caret), caret, &cell_left, &cell_right);

		/* A cell narrower than a pixel keeps the line too. */
		blocked = 0;
		if (cell_right - cell_left >= LAYOUT_UNIT)
			blocked = 1;
	}

	/* A line that starts at the left of its box keeps a pixel past it for the caret; an aligned or right-to-left one ends at the box. */
	room = 0;
	if (!rtl && lead == indent)
		room = LAYOUT_UNIT;

	/* A left-to-right line keeps the whole of a block in sight. */
	if (blocked && !rtl) {
		reach = lead + cell_right - (caret_lead + caret);
		if (reach > room)
			room = reach;
	}

	/* A negative indent is never scrolled into view: a line that runs from the right takes its scroll's range without it. */
	bound = lead;
	if (rtl && indent < 0)
		bound = layout_control_lead(box->style, rtl, content.width, 0, width, 0, 1);

	/* The scroll keeps the caret inside the content box, and no more of the box empty than it must. */
	if (caret_lead + caret - control->scroll_x > content.width - room)
		control->scroll_x = caret_lead + caret - content.width + room;
	if (caret_lead + caret < control->scroll_x)
		control->scroll_x = caret_lead + caret;

	/* A converted part wider than the box shows its start rather than its end. */
	if (caret_lead + chosen < control->scroll_x)
		control->scroll_x = caret_lead + chosen;

	/* No further than the line reaches. */
	least = 0;
	if (rtl && bound < 0)
		least = bound;
	most = bound + width + room - content.width;
	if (most < 0)
		most = 0;
	if (control->scroll_x < least)
		control->scroll_x = least;
	if (control->scroll_x > most)
		control->scroll_x = most;

	/*
	 * The text, scrolled and clipped horizontally to the content box and vertically to the padding box, with what an input
	 * method composes on its grounds, or underlined when the text's color does not show, so that no ground shows it either;
	 * text composed bare has neither.
	 */
	grounded = composing && !control->compose_bare && (color >> 24) != 0U;
	left = content.x + lead - control->scroll_x;
	clip = content;
	clip.y -= box->padding[CSS_TOP];
	clip.height += box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
	list_clip_rect(walk, &clip);
	list_control_line(walk, &ordered, selection, selected_start, selected_end, left, top + ascent, 0, color);
	if (grounded)
		list_compose_ground(walk, &ordered, control, &shown, left, top + ascent, 0, color);
	else if (composing && !control->compose_bare)
		list_preedit_underline(walk, &ordered, control, &shown, left, top + ascent, color);

	/* A block over the line. */
	if (blocked)
		list_caret_block(walk, box, &ordered, &font, left, top + ascent, cell_left, cell_right, &clip);

	/* The clip ends. */
	list_unclip(walk);
	layout_units_line_end(&ordered);
	layout_shown_release(&shown);

	/* The caret is kept a pixel inside the box's right edge, so that it shows at the right. */
	caret_x = content.x + caret_lead + chosen - control->scroll_x;
	if (caret_x > content.x + content.width - LAYOUT_UNIT)
		caret_x = content.x + content.width - LAYOUT_UNIT;

	/*
	 * What the page needs of this drawing: drawn says the rest is current,
	 * and the caret stands at its offset, as tall as the font's glyphs.
	 */
	list_control_record(walk, box, control, &content, &font, content.x + lead, caret_x, top, ascent);
	if (grounded)
		list_compose_caret(control, color);
}

/*
 * Takes the room of the indicator of a field's suggestions from the right of
 * its content box, and draws the arrow there while the field is focused or
 * under the pointer.  Nothing for a field with no value to suggest, or whose
 * rules take the indicator away.
 */
static void
list_suggest_indicator(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct dom_element *element,
	struct list_area *content)
{
	const struct css_style *style;
	layout_unit room;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit pixel;
	uint32_t color;
	uint32_t alpha;
	int suggests;
	int row;
	float zoom;

	/* The rules of the indicator may take it away. */
	style = NULL;
	if (box->picker_icon != NULL)
		style = box->picker_icon->style;
	if (style != NULL && style->display == CSS_DISPLAY_NONE)
		return;
	suggests = dom_input_suggests(element);
	if (!suggests)
		return;
	zoom = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;
	room = layout_from_px((float)LIST_SUGGEST_ROOM * zoom);
	if (content->width <= room)
		return;
	content->width -= room;

	/* The arrow shows on the field the person is at, unless it cannot be used. */
	if ((element->user_state & (DOM_USER_FOCUS | DOM_USER_HOVER)) == 0U || dom_element_disabled(element) ||
	    dom_attribute_ascii(element, "readonly") != NULL)
		return;
	color = list_control_color(box->style);
	if (style != NULL && style->color != box->style->color)
		color = style->color;
	if (style != NULL && style->opacity < 1.0f) {
		alpha = (uint32_t)((float)(color >> 24) * style->opacity + 0.5f);
		color = (color & 0x00ffffffU) | (alpha << 24);
	}
	if ((color >> 24) == 0U)
		return;
	pixel = layout_from_px(zoom);
	x = content->x + content->width + (room - layout_from_px(8.0f * zoom)) / 2;
	y = content->y + (content->height - 5 * pixel) / 2;
	for (row = 0; row < 5; row++) {
		width = layout_from_px((float)(10 - 2 * row) * zoom);
		list_rect(walk, x + row * pixel - pixel, y + row * pixel, width, pixel, color);
	}
}

/*
 * Writes the text a control shows, as its text-transform makes it (a button's
 * label, a field's value or placeholder), and the color it is drawn in.
 * hinted says that it is the placeholder.
 */
static int
list_control_shown(
	const struct layout_box *box,
	struct dom_element *element,
	const struct dom_control *control,
	struct layout_shown *shown,
	uint32_t *color,
	int *hinted)
{
	struct wb_units value;
	int error;

	/* A field shows its value or its placeholder. */
	*hinted = 0;
	if (control != NULL) {
		error = layout_control_field_text(box, element, shown, hinted);
		if (error == 0 && *hinted)
			*color = list_placeholder_color(box);
		return error;
	}

	/* A button shows its label. */
	wb_units_init(&value);
	error = dom_control_label(element, &value);
	if (error == 0)
		error = layout_shown_transform(box->style->text_transform, value.data, value.length, shown);
	wb_units_release(&value);

	/* Reports whether the text is written. */
	return error;
}

/*
 * Finds the style a field's placeholder is drawn in: its ::placeholder's when
 * rules name one, the field's own otherwise.
 */
static const struct css_style *
list_placeholder_style(
	const struct layout_box *box)
{
	if (box->placeholder != NULL)
		return box->placeholder->style;
	return box->style;
}

/*
 * Finds the color of a field's placeholder: when no rule names it, the
 * field's fill color if it has one and gray otherwise; else the color its
 * ::placeholder fills text with, faded by its opacity, transparent when hidden.
 */
static uint32_t
list_placeholder_color(
	const struct layout_box *box)
{
	const struct css_style *style;
	uint32_t color;
	uint32_t alpha;

	/* With no rules it takes the field's fill color, which it inherits, or the user agent's gray. */
	if (box->placeholder == NULL) {
		if (box->style->text_fill_set)
			return box->style->text_fill_color;
		return LIST_PLACEHOLDER_COLOR;
	}

	/* A hidden one paints nothing. */
	style = box->placeholder->style;
	if (style->visibility == LIST_VISIBILITY_HIDDEN)
		return 0U;

	/* The color as the page's text takes it: the fill color when one is set. */
	color = style->paint_color;
	if (style->text_fill_set)
		color = style->text_fill_color;

	/* Its opacity scales the alpha. */
	if (style->opacity < 1.0f) {
		alpha = (uint32_t)((float)(color >> 24) * style->opacity + 0.5f);
		color = (color & 0x00ffffffU) | (alpha << 24);
	}
	return color;
}

/* Finds the color a control's own text is filled with: its fill color when one is set, else its color (its caret and its arrow keep the color). */
static uint32_t
list_control_color(
	const struct css_style *style)
{
	/* A fill color takes the color's place. */
	if (style->text_fill_set)
		return style->text_fill_color;

	/* Succeeded: the text is of the control's color. */
	return style->color;
}

/*
 * Draws the fields of a date or time input, the ground of the one being edited
 * and the picker's indicator.  Returns 0 when the box is not such an input with
 * its fields (it is then drawn as a text field), and 1 when it is drawn.  Only
 * reads the input's state, which the layout made.
 */
static int
list_datetime(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content,
	const struct text_font *font,
	uint32_t color)
{
	const struct dom_datetime *datetime;
	const struct layout_datetime_part *part;
	struct layout_datetime edit;
	struct layout_units_line ordered;
	struct list_area clip;
	layout_unit pixel;
	layout_unit baseline;
	float zoom;
	int focused;
	int clipped;
	int index;
	int error;

	/* Where the layout put everything. */
	error = layout_control_datetime(walk->source != NULL ? walk->source : walk->tree, walk->text, box, &edit);
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		walk->error = error;
		return 1;
	}
	datetime = element->control->datetime;

	/* The fields are cut where the indicator's room starts. */
	clipped = 0;
	if (edit.count > 0 && edit.parts[edit.count - 1].x + edit.parts[edit.count - 1].width > edit.clip_width) {
		memset(&clip, 0, sizeof(clip));
		clip.x = content->x;
		clip.y = content->y + edit.top;
		clip.width = edit.clip_width;
		clip.height = edit.line;
		list_clip_rect(walk, &clip);
		clipped = 1;
	}

	/* Each field and separator; the one being edited, while the input has the focus, stands on a ground. */
	focused = 0;
	if ((element->user_state & DOM_USER_FOCUS) != 0U)
		focused = 1;
	baseline = content->y + edit.top + edit.ascent;
	for (index = 0; index < edit.count && walk->error == 0; index++) {
		part = &edit.parts[index];
		if (focused && part->field >= 0 && part->field == datetime->current)
			list_rect(walk, content->x + part->x, content->y + edit.top, part->width, edit.line, LIST_FIELD_HIGHLIGHT);
		error = layout_units_line_begin(&ordered, walk->text, font, part->units, part->length, 0, part->length, 0);
		if (error != 0) {
			walk->error = error;
			break;
		}
		list_units_line(walk, &ordered, color, content->x + part->x + part->pad, baseline);
		layout_units_line_end(&ordered);
	}
	if (clipped)
		list_unclip(walk);

	/* The indicator of the picker, on a ground while the keys are on it. */
	if (edit.icon_drawn) {
		if (focused && datetime->current == datetime->count)
			list_rect(walk, content->x + edit.icon_x - edit.icon_pad, content->y + edit.icon_y - edit.icon_pad,
			    edit.icon_size + 2 * edit.icon_pad, edit.icon_size + 2 * edit.icon_pad, LIST_FIELD_HIGHLIGHT);
		zoom = 1.0f;
		if (box->style->zoom_eff > 0.0f)
			zoom = box->style->zoom_eff;
		pixel = layout_from_px(zoom);
		if (pixel < 1)
			pixel = 1;
		if (edit.icon_clock)
			list_clock_icon(walk, content->x + edit.icon_x, content->y + edit.icon_y, edit.icon_size, pixel, edit.icon_color);
		else
			list_calendar_icon(walk, content->x + edit.icon_x, content->y + edit.icon_y, edit.icon_size, pixel, edit.icon_color);
	}

	/* Succeeded: the input is drawn. */
	return 1;
}

/*
 * Draws a file input: its button with its label, and beside it the chosen
 * file's name or the words for none, all cut to the content box.  Returns 0
 * when the box is not a file input (it is then drawn as a text field), and 1
 * when it is drawn.
 */
static int
list_file(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content,
	const struct text_font *font,
	uint32_t color)
{
	const struct list_file_colors *colors;
	struct layout_file file;
	layout_unit left;
	layout_unit baseline;
	layout_unit pixel;
	int disabled;
	int dark;
	int pixels;
	int rtl;
	int error;

	/* Where the layout puts everything. */
	error = layout_control_file(walk->source != NULL ? walk->source : walk->tree, walk->text, box, &file);
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		walk->error = error;
		return 1;
	}

	/* The button's colors, by the scheme and whether the input can be used. */
	disabled = dom_element_disabled(element);
	if (disabled != 0)
		disabled = 1;
	dark = 0;
	if (box->style->scheme_dark)
		dark = 1;
	colors = &list_file_palette[disabled][dark];

	/* The frame is a whole number of pixels, one at least, at the box's zoom. */
	pixels = (int)box->style->zoom_eff;
	if (pixels < 1)
		pixels = 1;
	pixel = (layout_unit)pixels * LAYOUT_UNIT;

	/* Nothing shows past the content box. */
	list_clip_rect(walk, content);

	/* The button's ground, then its frame: the top and bottom whole, the sides between them. */
	left = content->x + file.button_x;
	list_rect(walk, left, content->y, file.button_width, file.button_height, colors->ground);
	list_rect(walk, left, content->y, file.button_width, pixel, colors->frame);
	list_rect(walk, left, content->y + file.button_height - pixel, file.button_width, pixel, colors->frame);
	list_rect(walk, left, content->y + pixel, pixel, file.button_height - 2 * pixel, colors->frame);
	list_rect(walk, left + file.button_width - pixel, content->y + pixel, pixel, file.button_height - 2 * pixel, colors->frame);

	/* The label on the button and the name beside it, on one baseline. */
	rtl = 0;
	if (box->style->direction == CSS_DIRECTION_RTL)
		rtl = 1;
	baseline = content->y + file.baseline;
	list_file_text(walk, font, &file.label, rtl, colors->label, content->x + file.label_x, baseline);
	list_file_text(walk, font, &file.shown, rtl, color, content->x + file.shown_x, baseline);
	list_unclip(walk);
	layout_file_release(&file);

	/* Succeeded: the input is drawn. */
	return 1;
}

/* Draws one text of a file input at a place, its runs in the order they show for the input's direction. */
static void
list_file_text(
	struct list_walk *walk,
	const struct text_font *font,
	const struct wb_units *units,
	int rtl,
	uint32_t color,
	layout_unit x,
	layout_unit baseline)
{
	struct layout_units_line ordered;
	int error;

	/* Nothing to add after an error. */
	if (walk->error != 0)
		return;

	/* The runs of the line, then their glyphs. */
	error = layout_units_line_begin(&ordered, walk->text, font, units->data, units->length, 0, units->length, rtl);
	if (error != 0) {
		walk->error = error;
		return;
	}
	list_units_line(walk, &ordered, color, x, baseline);
	layout_units_line_end(&ordered);
}

/* Draws a calendar in a square: a frame two twenty-fourths thick with a band at its top, and two rings above it. */
static void
list_calendar_icon(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	layout_unit side,
	layout_unit pixel,
	uint32_t color)
{
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	layout_unit band;
	layout_unit line;
	layout_unit ring;

	/* The sides of the frame, on whole pixels so that they are sharp, and no thinner than one. */
	left = (side + 6 * pixel) / (12 * pixel) * pixel;
	top = (side + 4 * pixel) / (8 * pixel) * pixel;
	line = (side + 6 * pixel) / (12 * pixel) * pixel;
	if (line < pixel)
		line = pixel;
	width = side - 2 * left;
	height = (5 * side + 3 * pixel) / (6 * pixel) * pixel;
	height -= line;
	band = (5 * side + 12 * pixel) / (24 * pixel) * pixel;

	/* The band, and the three sides below it. */
	list_rect(walk, x + left, y + top, width, band, color);
	list_rect(walk, x + left, y + top + band, line, height - band, color);
	list_rect(walk, x + left + width - line, y + top + band, line, height - band, color);
	list_rect(walk, x + left + line, y + top + height - line, width - 2 * line, line, color);

	/* The rings stand on the band, an eighth of the square from its sides. */
	ring = side / 8;
	list_rect(walk, x + left + ring, y + top - line, line, line, color);
	list_rect(walk, x + left + width - ring - line, y + top - line, line, line, color);
}

/* Draws a clock in a square: a frame with cut corners and its two hands. */
static void
list_clock_icon(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	layout_unit side,
	layout_unit pixel,
	uint32_t color)
{
	layout_unit cut;
	layout_unit step;
	layout_unit length;

	/* The four straight sides. */
	cut = side / 4;
	length = side - 2 * cut;
	list_rect(walk, x + cut, y, length, pixel, color);
	list_rect(walk, x + cut, y + side - pixel, length, pixel, color);
	list_rect(walk, x, y + cut, pixel, length, color);
	list_rect(walk, x + side - pixel, y + cut, pixel, length, color);

	/* The corners, stepped from one side to the next. */
	for (step = pixel; step < cut; step += pixel) {
		list_rect(walk, x + cut - step, y + step, pixel, pixel, color);
		list_rect(walk, x + side - cut + step - pixel, y + step, pixel, pixel, color);
		list_rect(walk, x + cut - step, y + side - step - pixel, pixel, pixel, color);
		list_rect(walk, x + side - cut + step - pixel, y + side - step - pixel, pixel, pixel, color);
	}

	/* The hands: one up and one to the right from the middle. */
	list_rect(walk, x + (side - pixel) / 2, y + side / 4, pixel, side / 4 + pixel, color);
	list_rect(walk, x + (side - pixel) / 2, y + (side - pixel) / 2, side / 4, pixel, color);
}

/*
 * Measures where a field's caret is from its line's left, by the order its
 * runs show in; 0 while the field is empty.
 */
static int
list_caret_offset(
	const struct layout_units_line *line,
	struct dom_element *element,
	struct dom_control *control,
	const struct layout_shown *shown,
	layout_unit *offset)
{
	struct wb_units value;
	size_t length;
	int error;

	/* The value, and a caret that fell past its end moves back to it. */
	*offset = 0;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	length = value.length;
	wb_units_release(&value);
	if (error != 0)
		return error;
	dom_control_clamp(control, length);

	/* While the field is empty (the placeholder may show), the caret is at the start. */
	if (length == 0)
		return 0;

	/* The caret is after what the value before it became. */
	error = layout_units_line_x(line, layout_shown_unit(shown, control->caret), offset);
	if (error != 0)
		return error;

	/* Succeeded: the caret is measured. */
	return 0;
}

/*
 * Draws a textarea's value (or its placeholder while it is empty)
 * line by line from its content box's top, moved up and to the left by how
 * far it is scrolled, clipped to the content box, and records its caret; its
 * lines wrap at the content box's width when its white-space lets them.
 */
static void
list_textarea(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content,
	const struct text_font *font,
	layout_unit line,
	layout_unit ascent)
{
	struct dom_control *control;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_lines lines;
	struct layout_text_line row;
	struct layout_units_line ordered;
	struct text_font shown_font;
	const struct css_style *shown_style;
	const struct layout_tree *tree;
	layout_unit row_line;
	layout_unit row_ascent;
	layout_unit caret_x;
	layout_unit caret_top;
	layout_unit shift_x;
	layout_unit shift_y;
	layout_unit y;
	layout_unit lead;
	layout_unit left;
	layout_unit place;
	layout_unit edge;
	layout_unit pitch;
	layout_unit cell_left;
	layout_unit cell_right;
	layout_unit slack;
	const struct layout_highlight_style *selection;
	struct text_metrics metrics;
	size_t selected_start;
	size_t selected_end;
	size_t length;
	size_t caret;
	size_t directed;
	size_t paragraph;
	uint32_t color;
	int composing;
	int grounded;
	int blocked;
	int hinted;
	int found;
	int rtl;
	int on;
	int placed;
	int within;
	int error;

	/* The state that the caret is kept in, and the value. */
	control = dom_control_of(element);
	if (control == NULL) {
		walk->error = ENOMEM;
		return;
	}

	/* The value. */
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error != 0) {
		wb_units_release(&value);
		walk->error = error;
		return;
	}

	/* A caret past the value's end comes back to it. */
	dom_control_clamp(control, value.length);

	/* The value holds what an input method composes, and the caret stands at its cursor, or at the start of the part it converts. */
	composing = list_composing(box, control, value.length);
	caret = list_compose_place(control, composing);

	/* An empty textarea shows its placeholder, the caret staying at the start. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	color = list_control_color(box->style);
	shown_style = box->style;
	shown_font = *font;
	row_line = line;
	row_ascent = ascent;
	hinted = value.length == 0;
	if (hinted) {
		color = list_placeholder_color(box);
		shown_style = list_placeholder_style(box);
		list_style_font(walk, shown_style, &shown_font);
		shown_font.letter = (int)layout_letter_spacing(shown_style);

		/* Its lines are as tall as its own style's. */
		if (box->placeholder != NULL) {
			error = layout_control_text_line(tree, box->placeholder, &row_line, &row_ascent);
			if (error != 0) {
				wb_units_release(&value);
				walk->error = error;
				return;
			}
		}
		error = layout_control_textarea_placeholder(element, &value);
		if (error != 0) {
			wb_units_release(&value);
			walk->error = error;
			return;
		}
	}

	/* The text as its text-transform makes it, and the caret's place in it. */
	layout_shown_init(&shown);
	length = value.length;
	error = layout_shown_transform(shown_style->text_transform, value.data, value.length, &shown);
	wb_units_release(&value);
	if (error != 0) {
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}
	caret = layout_shown_unit(&shown, caret);

	/* What of the value is selected and painted by a ::selection rule. */
	selected_start = 0;
	selected_end = 0;
	selection = list_control_highlight(walk, element);
	if (selection != NULL && !hinted)
		list_control_selected(control, length, &shown, &selected_start, &selected_end);

	/* How far it is scrolled: the element keeps its document's CSS pixels, the layout the document's zoom times them. */
	shift_x = layout_place_from_px((float)(element->scroll_x * box->style->zoom_base));
	shift_y = layout_place_from_px((float)(element->scroll_y * box->style->zoom_base));

	/* What an input method composes shows on its grounds, unless the text's color does not show or it is composed bare. */
	grounded = composing && !control->compose_bare && (color >> 24) != 0U;

	/* A kana input's caret covers the next character on its line. */
	blocked = list_caret_blocks(walk, box, element);
	cell_left = 0;
	cell_right = 0;

	/* How far past its line any glyph reaches, as the parts of a line are cut. */
	error = text_font_metrics(walk->text, &shown_font, &metrics);
	if (error != 0) {
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}
	slack = 2 * (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;

	/* Each line, and the caret on the line it is in. */
	control->scroll_x = shift_x;
	caret_x = content->x - shift_x;
	caret_top = content->y - shift_y;
	list_clip_rect(walk, content);
	y = content->y - shift_y;
	placed = 0;
	layout_text_lines_begin(&lines, tree, shown_style, content->width, shown.text.data, shown.text.length);
	while (walk->error == 0) {
		error = layout_text_lines_next(&lines, &row, &found);
		if (error != 0) {
			walk->error = error;
			break;
		}
		if (!found)
			break;

		/* The caret is on one line, the first it falls within (at a wrap, the line after, or the line before when it shows at that one's end). */
		on = 0;
		if (!placed && caret >= row.start && (caret < row.end || (caret == row.end && (!row.soft || control->line_end))))
			on = 1;

		/* A line the box does not show is only walked past, and the walk ends below the box once the caret is found. */
		within = y + row_line + slack > content->y && y - slack < content->y + content->height;
		if (!within && !on) {
			if (placed && y > content->y)
				break;
			y = layout_pen_advance(y, row_line);
			continue;
		}

		/* The row's direction, by its paragraph (a placeholder gives none), and its line. */
		directed = shown.text.length;
		paragraph = row.start;
		if (hinted) {
			directed = 0;
			paragraph = 0;
		}
		rtl = layout_control_rtl(element, box->style, shown.text.data, directed, paragraph);
		error = layout_units_line_begin(&ordered, walk->text, &shown_font, shown.text.data, shown.text.length, row.start, row.end, rtl);
		if (error != 0) {
			walk->error = error;
			break;
		}
		lead = layout_control_row_lead(shown_style, &ordered, content->width, row.soft, lines.wrap);
		left = content->x - shift_x + lead;

		/* Where the caret stands on its line. */
		if (on) {
			placed = 1;
			error = layout_units_line_x(&ordered, caret, &place);
			if (error != 0)
				walk->error = error;
			caret_x = left + place;
			caret_top = y;

			/* An empty field's caret stands where a line of no width would, not by its placeholder. */
			if (hinted) {
				lead = layout_control_lead(box->style, rtl, content->width, 0, 0, 0, 1);
				caret_x = content->x - shift_x + lead;
			}

			/* A block is a character's width there, and at a line's end; else it covers the next character of the line. */
			if (blocked && hinted) {
				cell_left = caret_x - left;
				if (rtl)
					cell_left -= layout_from_px(font->size);

				/* One character wide. */
				cell_right = cell_left + layout_from_px(font->size);
			} else if (blocked) {
				list_caret_cell(walk, &ordered, font, caret, place, &cell_left, &cell_right);
			}

			/* At the right of a placed line, the caret is kept a pixel inside the box, so that it shows. */
			edge = content->x + content->width - LAYOUT_UNIT;
			if ((rtl || lead > 0) && (lines.wrap || ordered.width <= content->width) && caret_x > edge)
				caret_x = edge;
		}

		/* A row after the first stands under another, whose glyphs its grounds are not to hide. */
		pitch = 0;
		if (row.start > 0)
			pitch = row_line;

		/* The line's text, with what of it is selected, or of the composed text is on it, on its grounds or underlined. */
		list_control_line(walk, &ordered, selection, selected_start, selected_end, left, y + row_ascent, pitch, color);
		if (grounded)
			list_compose_ground(walk, &ordered, control, &shown, left, y + row_ascent, pitch, color);
		else if (composing && !control->compose_bare)
			list_preedit_underline(walk, &ordered, control, &shown, left, y + row_ascent, color);

		/* A block over the line, while the caret shows. */
		if (on &&
		    blocked &&
		    cell_right - cell_left >= LAYOUT_UNIT)
			list_caret_block(walk, box, &ordered, font, left, y + row_ascent, cell_left, cell_right, content);

		/* The line is done with. */
		layout_units_line_end(&ordered);

		/* The next line below it. */
		y = layout_pen_advance(y, row_line);
	}

	/* The clip ends with the lines, and the text is no longer needed. */
	list_unclip(walk);
	layout_shown_release(&shown);

	/* What the page needs for the caret. */
	list_control_record(walk, box, control, content, font, content->x, caret_x, caret_top, ascent);
	if (grounded)
		list_compose_caret(control, color);
}

/*
 * Draws a select: its chosen option's label by its text-align, between the
 * room the theme keeps at the content box's start and the arrow's at its
 * end, on a line centered in its height, and (when drawn by the theme) a
 * small arrow pointing down at its end side (the left, right to left),
 * whatever the padding.
 */
static void
list_select(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content,
	const struct text_font *font,
	layout_unit line,
	layout_unit ascent)
{
	struct dom_element *option;
	struct wb_units label;
	struct layout_shown shown;
	struct layout_units_line ordered;
	struct list_area inner;
	layout_unit room;
	layout_unit top;
	layout_unit start;
	layout_unit end;
	layout_unit indent;
	layout_unit lead;
	layout_unit side;
	layout_unit arrow_x;
	layout_unit arrow_y;
	int rtl;
	int error;

	/* A select of more than one row is a list box. */
	if (dom_select_list_rows(element) > 0) {
		list_list_box(walk, box, element, content, font);
		return;
	}

	/* The chosen option's label, if there is an option. */
	wb_units_init(&label);
	option = dom_select_chosen(element);
	error = 0;
	if (option != NULL)
		error = dom_option_text(option, &label);
	layout_shown_init(&shown);
	if (error == 0)
		error = layout_shown_transform(box->style->text_transform, label.data, label.length, &shown);
	wb_units_release(&label);
	if (error != 0) {
		layout_shown_release(&shown);
		walk->error = error;
		return;
	}

	/*
	 * The label on the line (at the top when the select is too short for
	 * it), after the room the theme keeps before it, clipped across to the
	 * room between that and the arrow's.
	 */
	room = content->height - box->natural_height;
	if (room < 0)
		room = 0;
	top = content->y + room / 2 + (box->natural_height - line) / 2;
	layout_control_select_inset(box->style, &start, &end);
	inner = *content;
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	inner.x = content->x + (rtl ? end : start);
	inner.y = content->y - box->padding[CSS_TOP];
	inner.width = content->width - start - end;
	inner.height = content->height + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
	if (inner.width < 0)
		inner.width = 0;
	list_clip_rect(walk, &inner);
	error = layout_units_line_begin(&ordered, walk->text, font, shown.text.data, shown.text.length, 0, shown.text.length, rtl);
	if (error != 0) {
		walk->error = error;
	} else {
		indent = layout_from_px(box->style->text_indent.value);
		if (css_length_relative(&box->style->text_indent))
			indent = layout_length_percent(content->width, &box->style->text_indent);
		lead = layout_control_lead(box->style, rtl, inner.width, indent, ordered.width, 0, 1);
		list_units_line(walk, &ordered, list_control_color(box->style), inner.x + lead, top + ascent);
		layout_units_line_end(&ordered);
	}
	list_unclip(walk);
	layout_shown_release(&shown);

	/* A select drawn without the theme has no arrow. */
	if (box->style->appearance == CSS_APPEARANCE_NONE)
		return;

	/* The arrow: two strokes that point down, by the padding box's side and in the middle of its height. */
	side = layout_from_px((float)LIST_ARROW_WIDTH * box->style->zoom_eff);
	arrow_x = content->x - box->padding[CSS_LEFT] + layout_from_px((float)LIST_ARROW_GAP * box->style->zoom_eff);
	if (!rtl)
		arrow_x = content->x + content->width + box->padding[CSS_RIGHT] - layout_from_px((float)LIST_ARROW_GAP * box->style->zoom_eff) - side;
	arrow_y = content->y - box->padding[CSS_TOP] + (box->padding[CSS_TOP] + content->height + box->padding[CSS_BOTTOM] - side) / 2;
	list_strokes(walk, list_select_mark, 2, arrow_x, arrow_y, side, box->style->color);
}

/*
 * Tells how far from the left of a list box's row (wide) its label starts: at the side its style gives it, inside its paddings, or
 * at its start when it is wider than they leave (an optgroup's has the room before a row at both ends).
 */
static layout_unit
list_row_lead(
	const struct layout_list_row *entry,
	layout_unit wide,
	layout_unit label)
{
	layout_unit room;
	layout_unit end;

	/* What the label may take; the room at its end is its padding, and the rest of what stands before it. */
	end = entry->padding[CSS_RIGHT] + entry->text_x - entry->padding[CSS_LEFT];
	room = wide - entry->text_x - end;

	/* One that does not fit shows its start. */
	if (entry->indent + label > room) {
		if (entry->rtl)
			return entry->text_x + room - entry->indent - label;
		return entry->text_x + entry->indent;
	}

	/* At the right, the indent before it when it runs from there. */
	if (entry->align == CSS_TEXT_ALIGN_RIGHT) {
		if (entry->rtl)
			return entry->text_x + room - entry->indent - label;
		return entry->text_x + room - label;
	}

	/* In the middle of what the indent leaves. */
	if (entry->align == CSS_TEXT_ALIGN_CENTER) {
		if (entry->rtl)
			return entry->text_x + (room - entry->indent - label) / 2;
		return entry->text_x + entry->indent + (room - entry->indent - label) / 2;
	}

	/* At the left. */
	if (entry->rtl)
		return entry->text_x;
	return entry->text_x + entry->indent;
}

/*
 * Draws a list box: a row for each option and optgroup in the place the layout gave it (its margins, paddings
 * and height from its own style), its label at the side its text-align gives, a chosen option's row shaded, clipped to the
 * content box less the room of its scroll bar, which is drawn at the right
 * (at the left of a right-to-left box).
 */
static void
list_list_box(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_element *element,
	const struct list_area *content,
	const struct text_font *font)
{
	const struct list_control_colors *rows;
	struct dom_node *row;
	struct dom_element *option;
	struct wb_units label;
	struct layout_shown shown;
	struct layout_units_line ordered;
	struct list_area inner;
	struct text_font used;
	struct text_metrics metrics;
	const struct layout_list_row *entry;
	struct layout_list_bar bar;
	layout_unit top;
	layout_unit start;
	layout_unit width;
	uint32_t color;
	size_t cursor;
	int disabled;
	int nested;
	int error;

	/* The rows' colors are those of the box's color scheme. */
	rows = box->style->scheme_dark ? &list_control_dark : &list_control_light;

	/* The rows are drawn clipped horizontally to the content box less the scroll bar and vertically to the padding box. */
	layout_list_bar(box, layout_place_from_px((float)(element->scroll_y * box->style->zoom_eff)), &bar);
	inner = *content;
	inner.y = content->y - box->padding[CSS_TOP];
	inner.x = content->x + bar.rows_x;
	inner.width = content->width - bar.width;
	inner.height = content->height + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
	if (inner.width < 0)
		inner.width = 0;
	list_clip_rect(walk, &inner);
	start = content->y - layout_place_from_px((float)(element->scroll_y * box->style->zoom_eff));
	wb_units_init(&label);
	layout_shown_init(&shown);
	disabled = dom_element_disabled(element);
	cursor = 0;
	error = 0;
	for (row = dom_select_row_next(&element->node, NULL, &nested); row != NULL && error == 0;
	    row = dom_select_row_next(&element->node, row, &nested)) {
		entry = layout_list_row_match(box->list_rows, row, &cursor);
		if (entry == NULL)
			continue;
		top = start + entry->y;
		if (top >= inner.y + inner.height)
			break;
		if (top + entry->height <= inner.y)
			continue;
		width = inner.width - entry->x - entry->inset;
		if (width < 0)
			width = 0;
		color = list_control_color(box->style);
		if (entry->group) {
			error = dom_optgroup_label((struct dom_element *)row, &label);
		} else {
			option = (struct dom_element *)row;
			error = dom_option_text(option, &label);
			if (option->option_selected && walk->source != NULL && walk->source->focused == element) {
				list_rect(walk, inner.x + entry->x, top, width, entry->height, rows->row_active);
				color = rows->row_active_text;
			} else if (option->option_selected) {
				list_rect(walk, inner.x + entry->x, top, width, entry->height, rows->row_chosen);
				color = rows->row_chosen_text;
			}
			if (disabled || dom_element_disabled(option))
				color = rows->row_disabled_text;
		}
		layout_list_row_font(walk->text, box->style, font, entry, &used);
		if (error == 0)
			error = text_font_metrics(walk->text, &used, &metrics);
		if (error == 0)
			error = layout_shown_transform(box->style->text_transform, label.data, label.length, &shown);
		if (error == 0)
			error = layout_units_line_begin(&ordered, walk->text, &used, shown.text.data, shown.text.length, 0, shown.text.length, entry->rtl);
		if (error == 0) {
			list_units_line(walk, &ordered, color, inner.x + entry->x + list_row_lead(entry, width, ordered.width),
			    top + entry->text_y + layout_leading_above(entry->line - (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT) +
			    (layout_unit)metrics.ascent * LAYOUT_UNIT);
			layout_units_line_end(&ordered);
		}
	}
	layout_shown_release(&shown);
	wb_units_release(&label);
	list_unclip(walk);
	if (error != 0)
		walk->error = error;

	/* The scroll bar beside the rows. */
	list_list_bar(walk, box, content, &bar);
}

/*
 * Draws a list box's scroll bar: its track, a triangle pointing up and one
 * pointing down (a row of pixels at a time, a pixel narrower on each side
 * toward its point) and the thumb, round at its ends.
 */
static void
list_list_bar(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_area *content,
	const struct layout_list_bar *bar)
{
	layout_unit x;
	layout_unit y;
	layout_unit pixel;
	layout_unit wide;
	layout_unit up;
	layout_unit down;
	uint32_t track;
	uint32_t mark;
	int base;
	int rows;
	int row;
	int thumb;

	/* A box without a bar draws none. */
	if (bar->width <= 0)
		return;
	track = LIST_BAR_TRACK;
	mark = LIST_BAR_MARK;
	if (box->style->scheme_dark) {
		track = LIST_BAR_TRACK_DARK;
		mark = LIST_BAR_MARK_DARK;
	}
	x = content->x + bar->x;
	y = content->y + bar->top;
	list_rect(walk, x, y, bar->width, bar->height, track);

	/* The arrows, each in the middle of its room, the lower one as far from the bottom as the upper one from the top. */
	base = LIST_BAR_ARROW;
	rows = LIST_BAR_ARROW_ROWS;
	thumb = LIST_BAR_THUMB;
	if (box->style->scrollbar_width == CSS_SCROLLBAR_THIN) {
		base = LIST_BAR_THIN_ARROW;
		rows = LIST_BAR_THIN_ARROW_ROWS;
		thumb = LIST_BAR_THIN_THUMB;
	}
	pixel = layout_from_px(box->style->zoom_eff);
	up = y + (bar->button - (layout_unit)rows * pixel) / 2;
	down = y + bar->height - (bar->button - (layout_unit)rows * pixel) / 2 - (layout_unit)rows * pixel;
	for (row = 0; row < rows; row++) {
		wide = (layout_unit)(base - 2 * (rows - 1 - row)) * pixel;
		list_rect(walk, x + (bar->width - wide) / 2, up + (layout_unit)row * pixel, wide, pixel, mark);
		wide = (layout_unit)(base - 2 * row) * pixel;
		list_rect(walk, x + (bar->width - wide) / 2, down + (layout_unit)row * pixel, wide, pixel, mark);
	}

	/* The thumb, in the middle of the bar's width. */
	wide = (layout_unit)thumb * pixel;
	if (bar->thumb > 0)
		list_check_round(walk, x + (bar->width - wide) / 2, y + bar->thumb_at, wide, bar->thumb, wide / 2, mark);
}

/*
 * Records in a control's state where it was drawn and where its caret
 * goes: the content box, and a caret as tall as the font's glyphs on the
 * line whose top is given, in the text's color.
 */
static void
list_control_record(
	struct list_walk *walk,
	const struct layout_box *box,
	struct dom_control *control,
	const struct list_area *content,
	const struct text_font *font,
	layout_unit text_x,
	layout_unit caret_x,
	layout_unit line_top,
	layout_unit ascent)
{
	struct text_metrics metrics;
	int error;

	/* The glyphs' extent, which the caret spans. */
	error = text_font_metrics(walk->text, font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/*
	 * drawn tells the page that the geometry below is the display list's;
	 * it stays set as long as the control keeps a box.
	 */
	control->drawn = 1;
	control->content_x = text_x;
	control->content_y = content->y;
	control->content_width = content->width;
	control->content_height = content->height;
	control->caret_x = caret_x;
	control->caret_top = line_top + ascent - (layout_unit)metrics.ascent * LAYOUT_UNIT;
	control->caret_height = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;
	control->caret_color = css_caret_color(box->style);
	control->caret_off = 0;
}

/* Tells whether a field or a textarea, its value length units long, shows text an input method is composing (a password field never does). */
static int
list_composing(
	const struct layout_box *box,
	const struct dom_control *control,
	size_t length)
{
	size_t start;
	size_t end;
	int composed;

	/* A button keeps no state. */
	if (control == NULL)
		return 0;

	/* Nothing composed, or not within the value. */
	composed = dom_control_composed(control, length, &start, &end);
	if (!composed)
		return 0;

	/* A password field shows bullets only. */
	if (box->control == DOM_CONTROL_PASSWORD)
		return 0;

	/* The composed text shows. */
	return 1;
}

/*
 * Underlines a control's composed text, which stands in its value, a pixel below the baseline in the text's color,
 * run by run of what of it is on a line, drawn from text_x.
 */
static void
list_preedit_underline(
	struct list_walk *walk,
	const struct layout_units_line *line,
	const struct dom_control *control,
	const struct layout_shown *shown,
	layout_unit text_x,
	layout_unit baseline,
	uint32_t color)
{
	layout_unit left;
	layout_unit right;
	size_t start;
	size_t end;
	size_t cursor;
	size_t begin;
	size_t index;
	int error;

	/* Where the composed text starts and ends, its chosen part (an input method's clause) and its cursor. */
	start = layout_shown_unit(shown, control->compose_start);
	end = layout_shown_unit(shown, control->compose_start + control->compose_length);
	cursor = layout_shown_unit(shown, control->compose_start + control->compose_cursor);
	begin = layout_shown_unit(shown, control->compose_start + control->compose_begin);

	/* What each run shows of them: a composed text may span runs of both directions. */
	for (index = 0; index < line->count && walk->error == 0; index++) {
		/* The line under what the run shows of it. */
		error = layout_units_run_span(line, index, start, end, &left, &right);
		if (error != 0) {
			walk->error = error;
			return;
		}
		if (right > left)
			list_rect(walk, text_x + left, baseline + LAYOUT_UNIT, right - left, LAYOUT_UNIT, color);

		/* The chosen part is under a line three times as thick. */
		if (control->compose_begin >= control->compose_cursor)
			continue;
		error = layout_units_run_span(line, index, begin, cursor, &left, &right);
		if (error != 0) {
			walk->error = error;
			return;
		}
		if (right > left)
			list_rect(walk, text_x + left, baseline + LAYOUT_UNIT, right - left, 3 * LAYOUT_UNIT, color);
	}
}

/*
 * Draws what of a control's composed text is on a line over the grounds that
 * suit its color: the whole of it, then the chosen part (an input method's
 * clause) over that part.
 */
static void
list_compose_ground(
	struct list_walk *walk,
	const struct layout_units_line *line,
	const struct dom_control *control,
	const struct layout_shown *shown,
	layout_unit text_x,
	layout_unit baseline,
	layout_unit pitch,
	uint32_t color)
{
	const struct ka_compose_colors *colors;
	struct text_metrics metrics;
	struct list_area band;
	layout_unit descent;
	layout_unit above;
	size_t start;
	size_t end;
	size_t begin;
	size_t cursor;
	int light;
	int error;

	/* The grounds are as tall as the font's glyphs, as the caret is. */
	error = text_font_metrics(walk->text, line->font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/* The band they fill, above and below the baseline. */
	descent = (layout_unit)metrics.descent * LAYOUT_UNIT;
	band.y = baseline - (layout_unit)metrics.ascent * LAYOUT_UNIT;
	band.height = baseline + descent - band.y;

	/* Under a line above (a pitch up), it starts no higher than that line's glyphs reach, which it would hide. */
	above = baseline - pitch + descent;
	if (pitch > 0 && above > band.y) {
		band.height = baseline + descent - above;
		band.y = above;
	}

	/* The set that suits the color. */
	light = ka_compose_light(color);
	colors = ka_compose_colors_of(light);

	/* The whole composed text. */
	start = layout_shown_unit(shown, control->compose_start);
	end = layout_shown_unit(shown, control->compose_start + control->compose_length);
	list_compose_part(walk, line, start, end, text_x, baseline, &band, colors->ground, colors->ink);

	/* The chosen part over it. */
	if (control->compose_begin >= control->compose_cursor)
		return;

	/* The chosen part's units. */
	begin = layout_shown_unit(shown, control->compose_start + control->compose_begin);
	cursor = layout_shown_unit(shown, control->compose_start + control->compose_cursor);
	list_compose_part(walk, line, begin, cursor, text_x, baseline, &band, colors->focus_ground, colors->focus_ink);
}

/*
 * Draws a ground under what each run of a line shows of the units from start
 * to end, and the line's text again in an ink, cut to it.
 */
static void
list_compose_part(
	struct list_walk *walk,
	const struct layout_units_line *line,
	size_t start,
	size_t end,
	layout_unit text_x,
	layout_unit baseline,
	const struct list_area *band,
	uint32_t ground,
	uint32_t ink)
{
	struct list_area area;
	layout_unit left;
	layout_unit right;
	size_t index;
	int error;

	/* Run by run: the units may span runs of both directions. */
	area = *band;
	for (index = 0;
	     index < line->count &&
	     walk->error == 0 &&
	     area.height > 0;
	     index++) {
		error = layout_units_run_span(line, index, start, end, &left, &right);
		if (error != 0) {
			walk->error = error;
			return;
		}

		/* The run shows none of them. */
		if (right <= left)
			continue;

		/* The ground, and the glyphs over it. */
		area.x = text_x + left;
		area.width = right - left;
		list_rect(walk, area.x, area.y, area.width, area.height, ground);
		list_clip_rect(walk, &area);
		list_units_line(walk, line, ink, text_x, baseline);
		list_unclip(walk);
	}
}

/* Gives the ::selection style the focused field's selection is painted in, or NULL when it has none of its own. */
static const struct layout_highlight_style *
list_control_highlight(
	const struct list_walk *walk,
	const struct dom_element *element)
{
	const struct layout_tree *tree;

	/* The style the tree keeps for the field. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	if (tree->selection_control != element)
		return NULL;

	/* Succeeded: the style. */
	return &tree->selection_style;
}

/* Gives what of a control's shown text is selected: from start to end of its units (equal when nothing is). */
static void
list_control_selected(
	const struct dom_control *control,
	size_t length,
	const struct layout_shown *shown,
	size_t *start,
	size_t *end)
{
	int backward;

	/* The ends in the value, then in the text shown. */
	dom_control_selection(control, length, start, end, &backward);
	*start = layout_shown_unit(shown, *start);
	*end = layout_shown_unit(shown, *end);
}

/*
 * Draws a control's line.  What a ::selection rule paints of it (from start
 * to end of the text; selection NULL for none) stands on the rule's ground in
 * its color, and the rest is drawn cut around it: run by run in the order
 * they show, so that a selection over both directions is cut at each run.
 */
static void
list_control_line(
	struct list_walk *walk,
	const struct layout_units_line *line,
	const struct layout_highlight_style *selection,
	size_t start,
	size_t end,
	layout_unit text_x,
	layout_unit baseline,
	layout_unit pitch,
	uint32_t color)
{
	struct text_metrics metrics;
	struct list_area band;
	struct list_area part;
	layout_unit left;
	layout_unit right;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit drawn;
	layout_unit far;
	uint32_t ink;
	size_t index;
	int error;

	/* A line with no selection of a rule is drawn whole. */
	if (selection == NULL || end <= start) {
		list_units_line(walk, line, color, text_x, baseline);
		return;
	}

	/* The ground is as tall as the font's glyphs, and under a line above it starts no higher than that line's glyphs reach. */
	error = text_font_metrics(walk->text, line->font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}
	ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT;
	descent = (layout_unit)metrics.descent * LAYOUT_UNIT;
	band.y = baseline - ascent;
	band.height = ascent + descent;
	above = baseline - pitch + descent;
	if (pitch > 0 && above > band.y) {
		band.height = baseline + descent - above;
		band.y = above;
	}

	/* The text is cut by areas tall enough for any glyph of the line and as wide as the line and past it. */
	part.y = baseline - 2 * (ascent + descent);
	part.height = 4 * (ascent + descent);
	drawn = text_x - 2 * (ascent + descent);
	far = text_x + line->width + 2 * (ascent + descent);

	/* The color of the selected glyphs: the rule's when it gives one. */
	ink = color;
	if ((selection->declared & CSS_HIGHLIGHT_COLOR) != 0U)
		ink = selection->color;

	/* Each run from the left: what stands before its selected part in the field's color, then the part itself. */
	for (index = 0; index < line->count && walk->error == 0; index++) {
		error = layout_units_run_span(line, index, start, end, &left, &right);
		if (error != 0) {
			walk->error = error;
			return;
		}
		/* The run shows none of the selection. */
		if (right <= left)
			continue;

		/* Before it. */
		part.x = drawn;
		part.width = text_x + left - drawn;
		if (part.width > 0) {
			list_clip_rect(walk, &part);
			list_units_line(walk, line, color, text_x, baseline);
			list_unclip(walk);
		}

		/* The ground, and the selected glyphs over it. */
		band.x = text_x + left;
		band.width = right - left;
		if ((selection->declared & CSS_HIGHLIGHT_BACKGROUND) != 0U)
			list_rect(walk, band.x, band.y, band.width, band.height, selection->background);
		part.x = text_x + left;
		part.width = right - left;
		list_clip_rect(walk, &part);
		list_units_line(walk, line, ink, text_x, baseline);
		list_unclip(walk);
		drawn = text_x + right;
	}

	/* And what stands after the last. */
	part.x = drawn;
	part.width = far - drawn;
	if (part.width > 0) {
		list_clip_rect(walk, &part);
		list_units_line(walk, line, color, text_x, baseline);
		list_unclip(walk);
	}
}

/*
 * Gives the offset in a control's value its caret is placed at: the start of
 * the part an input method converts, under which its candidates open, else
 * the caret's own.
 */
static size_t
list_compose_place(
	const struct dom_control *control,
	int composing)
{
	/* No part is converted. */
	if (!composing || control->compose_begin >= control->compose_cursor)
		return control->caret;

	/* Reports the part's start. */
	return control->compose_start + control->compose_begin;
}

/*
 * Gives a control's caret the look composed text on grounds of a text of a
 * color has it: the ground's ink, or none while a part is chosen or the input
 * method hides its cursor.  A caret that does not show stays so.
 */
static void
list_compose_caret(
	struct dom_control *control,
	uint32_t color)
{
	const struct ka_compose_colors *colors;
	int light;

	/* None where the chosen part shows the place, or the input method shows no cursor. */
	control->caret_off = 0;
	if (control->compose_begin < control->compose_cursor || !control->compose_caret)
		control->caret_off = 1;

	/* The set the grounds are of. */
	light = ka_compose_light(color);
	colors = ka_compose_colors_of(light);

	/* The ink of the ground it stands on. */
	if ((control->caret_color >> 24) != 0U)
		control->caret_color = colors->ink;
}

/*
 * Tells whether a control's caret is a kana input's block: the tree says so,
 * its line is horizontal and the caret's color shows.
 */
static int
list_caret_blocks(
	const struct list_walk *walk,
	const struct layout_box *box,
	const struct dom_element *element)
{
	const struct layout_tree *tree;
	uint32_t color;

	/* The tree the walk paints says what takes a block. */
	tree = walk->source != NULL ? walk->source : walk->tree;
	if (tree->caret_block_control != element)
		return 0;

	/* A vertical line keeps the usual caret. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* A caret whose color does not show is drawn by nothing, a block included. */
	color = css_caret_color(box->style);
	if ((color >> 24) == 0U)
		return 0;

	/* The control takes a block caret. */
	return 1;
}

/*
 * Finds what a block caret covers on a control's line, from the line's left:
 * the first cluster from the caret's unit that shows with a width (no wider
 * than a character for a tab, and no narrower than half of one), else a
 * character's width past the caret, to the left of it on a right-to-left line.
 */
static void
list_caret_cell(
	struct list_walk *walk,
	const struct layout_units_line *line,
	const struct text_font *font,
	size_t unit,
	layout_unit caret,
	layout_unit *left,
	layout_unit *right)
{
	layout_unit from;
	layout_unit to;
	layout_unit em;
	size_t next;
	size_t index;
	int shown;
	int error;

	/* A character's width. */
	em = layout_from_px(font->size);

	/* Each cluster from the caret on, by what its runs show of it. */
	while (unit < line->end && walk->error == 0) {
		next = text_cluster_end(line->units, line->end, unit);
		shown = 0;
		for (index = 0; index < line->count; index++) {
			error = layout_units_run_span(line, index, unit, next, &from, &to);
			if (error != 0) {
				walk->error = error;
				return;
			}

			/* A run showing none of the cluster adds nothing. */
			if (to <= from)
				continue;

			/* The leftmost of what its runs show. */
			if (!shown || from < *left)
				*left = from;

			/* And the rightmost. */
			if (!shown || to > *right)
				*right = to;

			/* The cluster shows. */
			shown = 1;
		}

		/* The first that shows is what the caret covers. */
		if (shown && *right - *left >= LAYOUT_UNIT) {
			if (line->units[unit] == 0x09U && *right - *left > em) {
				if (em < LAYOUT_UNIT) {
					unit = next;
					continue;
				}

				/* A tab's block is one character, kept on the caret's side. */
				if (line->rtl || caret >= *right - LAYOUT_UNIT)
					*left = *right - em;
				else
					*right = *left + em;
			}

			/* Half a character at least, away from the caret. */
			if (*right - *left < em / 2) {
				if (line->rtl || caret >= *left + (*right - *left) / 2)
					*left = *right - em / 2;
				else
					*right = *left + em / 2;
			}

			/* The block covers the cluster. */
			return;
		}

		/* On to the next cluster. */
		unit = next;
	}

	/* The line ends at the caret. */
	*left = caret;
	if (line->rtl)
		*left = caret - em;

	/* One character wide. */
	*right = *left + em;
}

/*
 * Draws a kana input's caret on a control's line: a block of the caret's color
 * as tall as the glyphs of the control's font, and the line's text again in
 * the ink that suits it, cut to the block; text that does not show is not
 * drawn, and what lies under it is seen through the block.  A block that would
 * not show within the clip is left out, so that the line's caret is drawn.
 */
static void
list_caret_block(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_units_line *line,
	const struct text_font *font,
	layout_unit text_x,
	layout_unit baseline,
	layout_unit left,
	layout_unit right,
	const struct list_area *clip)
{
	struct text_metrics metrics;
	struct list_area area;
	layout_unit seen_left;
	layout_unit seen_right;
	uint32_t ground;
	uint32_t text_color;
	int error;

	/* The height the caret's line has. */
	error = text_font_metrics(walk->text, font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}

	/* Where the block stands. */
	area.x = text_x + left;
	area.width = right - left;
	area.y = baseline - (layout_unit)metrics.ascent * LAYOUT_UNIT;
	area.height = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;

	/* One that would show less than a pixel of its width is not drawn. */
	seen_left = area.x > clip->x ? area.x : clip->x;
	seen_right = area.x + area.width;
	if (seen_right > clip->x + clip->width)
		seen_right = clip->x + clip->width;

	/* Less than a pixel is in sight. */
	if (seen_right - seen_left < LAYOUT_UNIT)
		return;

	/* The block, and the text over it. */
	ground = css_caret_color(box->style);
	text_color = list_control_color(box->style);
	walk->list->caret_blocked = 1;
	if ((text_color >> 24) == 0U) {
		list_rect(walk, area.x, area.y, area.width, area.height, list_caret_clear(ground));
		return;
	}
	list_rect(walk, area.x, area.y, area.width, area.height, ground);
	list_clip_rect(walk, &area);
	list_units_line(walk, line, paint_contrast_ink(ground), text_x, baseline);
	list_unclip(walk);
}

/* Gives the ink a character reads in on a ground of a color (0xAARRGGBB): black or white, whichever contrasts more. */
uint32_t
paint_contrast_ink(
	uint32_t ground)
{
	double luminance;
	double lifted;

	/* The ground's relative luminance (sRGB's primaries). */
	luminance = 0.2126 * list_linear_channel((ground >> 16) & 0xffU) +
	    0.7152 * list_linear_channel((ground >> 8) & 0xffU) +
	    0.0722 * list_linear_channel(ground & 0xffU);

	/* Black contrasts more where (L + 0.05) / 0.05 is over 1.05 / (L + 0.05). */
	lifted = luminance + 0.05;
	if (lifted * lifted > 0.05 * 1.05)
		return 0xff000000U;

	/* Else white. */
	return 0xffffffffU;
}

/* Gives an sRGB channel's (0 to 255) linear light, 0 to 1. */
static double
list_linear_channel(
	uint32_t channel)
{
	double value;

	/* sRGB's transfer function. */
	value = (double)channel / 255.0;
	if (value <= 0.04045)
		return value / 12.92;

	/* The curve's power part. */
	return pow((value + 0.055) / 1.055, 2.4);
}

/* Picks the font a style draws text with (as the layout picks it). */
static void
list_style_font(
	struct list_walk *walk,
	const struct css_style *style,
	struct text_font *font)
{
	/* The tree the walk paints (a view transition's snapshot has no source) picks it, web fonts first. */
	layout_font_of(walk->source != NULL ? walk->source : walk->tree, style, font);
}

/*
 * Adds the units from start to end of a UTF-16 text (length of them) as a text item from a pen position on a
 * baseline; the units outside the range are looked at for the joining of the letters at its ends.  A turned run
 * runs from the right: its characters show in the opposite order, a bracket as its mirror image.
 */
static void
list_text_run(
	struct list_walk *walk,
	const struct text_font *font,
	uint32_t color,
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end,
	layout_unit x,
	layout_unit baseline,
	int turned)
{
	struct paint_item item;
	struct paint_glyph *glyphs;
	struct text_glyph glyph;
	struct text_shape_walk shape;
	struct text_shaped shaped;
	layout_unit *ends;
	layout_unit pen;
	layout_unit letter;
	float larger;
	float reach;
	size_t count;
	int colored;
	int inks;
	int hidden;
	int more;
	int error;

	/* Nothing to add after an error, or for no text. */
	if (walk->error != 0 || end <= start)
		return;

	/* The glyphs the walk can give. */
	glyphs = wb_arena_alloc(&walk->list->arena, text_shape_room(units + start, end - start) * sizeof(struct paint_glyph));
	if (glyphs == NULL) {
		walk->error = ENOMEM;
		return;
	}

	/* A turned run keeps where each glyph ends too. */
	ends = NULL;
	if (turned) {
		ends = wb_arena_alloc(&walk->list->arena, text_shape_room(units + start, end - start) * sizeof(layout_unit));
		if (ends == NULL) {
			walk->error = ENOMEM;
			return;
		}
	}

	/*
	 * Sets each glyph at the pen, which moves by its advance (the characters a glyph covers draw none of their own).  An
	 * opening mark that heads the line stays whole, whatever ends the line before it.
	 */
	letter = (layout_unit)font->letter;
	count = 0;
	pen = 0;
	reach = 0.0f;
	colored = 0;
	inks = 0;
	hidden = 0;
	text_shape_begin(&shape, walk->text, font, units, length, start, end, layout_shape_joins(letter, 0));
	shape.beside.head = TEXT_HEAD_WHOLE;
	for (more = text_shape_next(&shape, &shaped);
	     more > 0;
	     more = text_shape_next(&shape, &shaped)) {
		/* Inserts letter-spacing before each grapheme cluster after the first. */
		if (letter != 0 && shaped.starts && count > 0U)
			pen = layout_pen_advance(pen, letter);

		/* Measures the glyph for this code point or ligature. */
		error = text_shaped_glyph(&shape, &shaped, &glyph);
		if (error != 0) {
			walk->error = error;
			return;
		}

		/* The largest size a face of these glyphs draws beyond the font's. */
		larger = list_larger_size(walk, font, glyph.face);
		if (larger > reach)
			reach = larger;

		/* Places it and moves the pen on. */
		glyphs[count].code_point = shaped.code_point;
		glyphs[count].x = pen + (layout_unit)glyph.place_units;
		count++;
		pen = layout_pen_advance(pen, (layout_unit)glyph.advance_units);
		if (ends != NULL)
			ends[count - 1U] = pen;
		if (glyph.colored)
			colored = 1;
		if (!inks)
			inks = text_face_inks(walk->text, glyph.face);
		if (!hidden && glyph.waiting != 0)
			hidden = text_glyph_hidden(walk->text, &glyph);
	}

	/* Adds trailing letter-spacing after the last cluster for item width and turned runs. */
	if (letter != 0 && count > 0U)
		pen = layout_pen_advance(pen, letter);

	/* A run in a web font still on its way is not shown for now. */
	if (hidden)
		return;

	/* A turned run shows its characters from the right. */
	if (ends != NULL)
		list_glyphs_turn(glyphs, ends, count, pen);

	/* The text item. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_TEXT;
	item.x = x;
	item.y = baseline;
	item.width = pen;
	item.color = color;
	item.font = *font;
	item.glyphs = glyphs;
	item.glyph_count = count;
	item.reach = reach;
	item.colored = (uint8_t)colored;
	if (inks)
		item.font.ink = 0xff000000U | (color & 0xffffffU);
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Adds the runs of a control's line, which starts at x on a baseline, each where it shows. */
static void
list_units_line(
	struct list_walk *walk,
	const struct layout_units_line *line,
	uint32_t color,
	layout_unit x,
	layout_unit baseline)
{
	const struct layout_units_run *run;
	size_t index;

	/* Each run, from the left. */
	for (index = 0; index < line->count; index++) {
		run = &line->runs[index];
		list_text_run(walk, line->font, color, line->units, line->length, run->start, run->end, x + run->x, baseline, run->level & 1);
	}
}

/* Emits horizontal color runs of the 16x16 broken-image icon scaled by zoom. */
static void
list_broken_icon(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	float zoom)
{
	const char *line;
	layout_unit x0;
	layout_unit x1;
	layout_unit y0;
	layout_unit y1;
	int row;
	int col;
	int start;
	int color_index;

	/* Emits each row as maximal horizontal spans of identical palette entries. */
	for (row = 0; row < 16 && walk->error == 0; row++) {
		line = list_broken_rows[row];
		y0 = y + layout_from_px((float)row * zoom);
		y1 = y + layout_from_px((float)(row + 1) * zoom);

		/* Walks across the 16 columns of this row, grouping identical pixels into runs. */
		col = 0;
		while (col < 16) {
			start = col;
			color_index = line[start] - '0';

			/* Extends the run until the palette entry changes or the row ends. */
			col++;
			while (col < 16 && line[col] == line[start])
				col++;

			/* Emits one zoomed rectangle for each valid palette run. */
			if (color_index >= 0 && color_index < 4) {
				x0 = x + layout_from_px((float)start * zoom);
				x1 = x + layout_from_px((float)col * zoom);
				list_rect(walk, x0, y0, x1 - x0, y1 - y0, list_broken_palette[color_index]);
			}
		}
	}
}

/* Paints a broken replaced image's inner frame (when sized) and 16x16 icon (when it fits). */
static void
list_broken_image(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	layout_unit icon_size;
	layout_unit pixel;
	layout_unit margin;
	layout_unit inset;
	float zoom;

	/* Computes the icon and border dimensions under the box's effective zoom. */
	zoom = 1.0f;
	if (box->style != NULL && box->style->zoom_eff > 0.0f)
		zoom = box->style->zoom_eff;
	icon_size = layout_from_px(16.0f * zoom);
	pixel = layout_from_px(1.0f * zoom);
	if (pixel < 1)
		pixel = 1;
	margin = layout_from_px(2.0f * zoom);

	/* Anonymous icon children inside alt-text blocks paint only the 16x16 icon when it fits. */
	if (box->node == NULL) {
		if (box->width >= icon_size && box->height >= icon_size)
			list_broken_icon(walk, x, y, zoom);
		return;
	}

	/* An exact 16x16 unsized broken image paints the icon filling its box without an extra frame. */
	if (box->width == icon_size && box->height == icon_size) {
		list_broken_icon(walk, x, y, zoom);
		return;
	}

	/* Boxes 2px or smaller on either axis (such as 1x1 tracking pixels) paint nothing. */
	if (box->width <= 2 * pixel || box->height <= 2 * pixel)
		return;

	/* Draws a 1px light-gray frame along the inside edge of a sized broken-image box. */
	list_rect(walk, x, y, box->width, pixel, LIST_BROKEN_FRAME_COLOR);
	list_rect(walk, x, y + box->height - pixel, box->width, pixel, LIST_BROKEN_FRAME_COLOR);
	list_rect(walk, x, y + pixel, pixel, box->height - 2 * pixel, LIST_BROKEN_FRAME_COLOR);
	list_rect(walk, x + box->width - pixel, y + pixel, pixel, box->height - 2 * pixel, LIST_BROKEN_FRAME_COLOR);

	/* Draws the 16x16 icon inset from the top-left corner when it fits inside the frame. */
	inset = pixel + margin;
	if (box->width >= icon_size + 2 * inset && box->height >= icon_size + 2 * inset) {
		list_broken_icon(walk, x + inset, y + inset, zoom);
	} else if (box->width >= icon_size + 2 * pixel && box->height >= icon_size + 2 * pixel) {
		list_broken_icon(walk, x + pixel, y + pixel, zoom);
	}
}

/*
 * Tells whether the picture of an HTML element may be seen outside its content box: its overflow is visible, or it is
 * clip with a margin or a box of its own.  An <svg>'s drawing is cut as it is drawn.
 */
static int
list_image_overflows(
	const struct layout_box *box)
{
	const struct css_style *style;
	const struct dom_element *element;

	/* Only an HTML element's own picture. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* Both axes are visible, or both clip. */
	style = box->style;
	if (style->overflow_x != style->overflow_y)
		return 0;
	if (style->overflow_x == CSS_OVERFLOW_VISIBLE)
		return layout_clip_axes(box) == 0U;
	return style->overflow_x == CSS_OVERFLOW_CLIP && (style->clip_margin != 0.0f || style->clip_margin_box != CSS_CLIP_CONTENT_BOX);
}

/*
 * Adds a replaced box's image over its content box, whose top left is at a
 * point, cut to the content box's rounded corners when it has any.
 */
static void
list_image(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct layout_box placed;
	int clipped;
	int skips;

	/* The picture of a box whose content is skipped is not shown. */
	skips = layout_box_skips(box);
	if (skips)
		return;

	/* A broken replaced box paints its fallback frame and icon inside its content box. */
	if (box->image == NULL && box->broken != 0) {
		clipped = list_clip_content(walk, box, x, y);
		list_broken_image(walk, box, x, y);
		if (clipped)
			list_unclip(walk);
		return;
	}

	/* An element's image is cut as its overflow says when that is not to the content box. */
	if (box->image != NULL && list_image_overflows(box)) {
		placed = *box;
		placed.x = x - box->padding[CSS_LEFT] - box->border[CSS_LEFT];
		placed.y = y - box->padding[CSS_TOP] - box->border[CSS_TOP];
		clipped = box->style->overflow_x == CSS_OVERFLOW_CLIP;
		if (clipped)
			list_clip(walk, &placed);
		list_image_fit(walk, box, x, y, 1);
		if (clipped)
			list_unclip(walk);
		return;
	}

	/* The image inside the clip of the content box's curves, if it has any. */
	clipped = box->image != NULL ? list_clip_content(walk, box, x, y) : 0;
	list_image_fit(walk, box, x, y, clipped);
	if (clipped)
		list_unclip(walk);
}

/*
 * Adds what the box of a PDF's pages shows over its content box, whose top
 * left is at a point, cut to it: its viewer's to say (dom_document.pdf_paint).
 */
static void
list_pdf(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	const struct dom_document *document;
	struct list_area area;
	struct paint_box place;
	int clipped;
	int error;

	/* Only the box of the pages of a document that shows a PDF. */
	if (walk->error != 0 || walk->source == NULL)
		return;
	document = walk->source->document;
	if (document == NULL || document->pdf_paint == NULL || document->pdf_box == NULL || box->node != &document->pdf_box->node)
		return;

	/*
	 * The viewer's items, inside a clip of the content box.  The box stands on whole pixels, as the viewer
	 * draws its pages: a box centred half a pixel over would otherwise cut a column of a page in part.
	 */
	x = list_snap_pixel(x + LAYOUT_UNIT / 2, 0);
	y = list_snap_pixel(y + LAYOUT_UNIT / 2, 0);
	clipped = list_clip_content(walk, box, x, y);
	if (!clipped) {
		area.x = x;
		area.y = y;
		area.width = box->width;
		area.height = box->height;
		list_clip_rect(walk, &area);
	}
	place.x = x;
	place.y = y;
	place.width = box->width;
	place.height = box->height;
	place.zoom = box->style->zoom_eff;
	error = document->pdf_paint(document, walk->list, &place);
	if (error != 0 && walk->error == 0)
		walk->error = error;
	list_unclip(walk);
}

/*
 * Starts a clip to a replaced box's content box, whose top left is at a
 * point, cut by the curves of its corners: the padding box's radii less the
 * padding beside them.  Only for a content box with a corner still round
 * there.  Reports whether it started one.
 */
static int
list_clip_content(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct paint_item item;
	int corner;
	int round;
	int error;

	/* Nothing to cut after an error or in an empty content box. */
	if (walk->error != 0 || box->width <= 0 || box->height <= 0)
		return 0;

	/* The padding box's radii, none for a box with square corners. */
	memset(&item, 0, sizeof(item));
	if (!layout_padding_radii(box, item.radius))
		return 0;

	/* Each less the padding beside it; a corner with a radius of 0 is square. */
	round = 0;
	for (corner = 0; corner < 4; corner++) {
		item.radius[corner][0] -= corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? box->padding[CSS_LEFT] : box->padding[CSS_RIGHT];
		item.radius[corner][1] -= corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? box->padding[CSS_TOP] : box->padding[CSS_BOTTOM];
		if (item.radius[corner][0] <= 0 || item.radius[corner][1] <= 0) {
			item.radius[corner][0] = 0;
			item.radius[corner][1] = 0;
		} else {
			round = 1;
		}
	}

	/* Corners the padding made square need no clip. */
	if (!round)
		return 0;

	/* The content box with those corners. */
	item.kind = PAINT_CLIP;
	item.x = x;
	item.y = y;
	item.width = box->width;
	item.height = box->height;
	item.rounded = 1;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0) {
		walk->error = error;
		return 0;
	}

	/* The clip is started. */
	return 1;
}

/*
 * Adds a replaced box's image fitted in its content box, whose top left is
 * at a point, clipped to the content box where it reaches beyond it unless
 * a clip of the content box is already started.
 */
static void
list_image_fit(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int clipped)
{
	struct list_area area;
	layout_unit width;
	layout_unit height;
	layout_unit left;
	layout_unit top;

	/* The content box. */
	area.x = x;
	area.y = y;
	area.width = box->width;
	area.height = box->height;

	/* Finds where the image stands in it. */
	paint_image_place(box, &left, &top, &width, &height);

	/* What reaches beyond the content box is clipped. */
	if (!clipped && (width > box->width || height > box->height || left < 0 || top < 0 ||
	    left + width > box->width || top + height > box->height)) {
		list_clip_rect(walk, &area);
		list_image_shown(walk, box, &area, x + left, y + top, width, height);
		list_unclip(walk);
		return;
	}
	list_image_shown(walk, box, &area, x + left, y + top, width, height);
}

/*
 * Adds a replaced box's image stretched over a rectangle, and what is drawn
 * over its picture: a video's captions over its content box, and its controls
 * over them.
 */
static void
list_image_shown(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_area *content,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	list_image_item(walk, box, box->image, x, y, width, height);
	list_captions(walk, box, content, y, height);
	list_image_overlay(walk, box, x, y, width, height);
}

/*
 * Adds a video's captions over its content box: each cue's lines where its
 * settings put it, moved a line at a time out of the way of the cues before
 * it, and each line on a ground as wide as its words.  image_top and
 * image_height are where the picture stands, at whose bottom the controls'
 * bar is.
 */
static void
list_captions(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_area *content,
	layout_unit image_top,
	layout_unit image_height)
{
	const struct dom_element *element;
	const struct layout_caption *captions;
	const struct layout_caption *caption;
	struct list_caption_line lines[LIST_CAPTION_LINES];
	struct list_caption_place placed[LIST_CAPTIONS];
	struct list_caption_place place;
	struct text_font font;
	struct text_metrics metrics;
	layout_unit bottom;
	layout_unit limit;
	layout_unit room;
	layout_unit ground;
	layout_unit step;
	layout_unit above;
	layout_unit cue_width;
	layout_unit cue_height;
	layout_unit cue_left;
	layout_unit line_width;
	layout_unit line_x;
	layout_unit line_y;
	double position;
	double size;
	double left;
	double most;
	double top;
	float font_px;
	size_t count;
	size_t placed_count;
	size_t line_count;
	size_t index;
	size_t line;
	size_t other;
	int direction;
	int reserved;
	int hit;
	int error;

	/* Only a <video> of the document has captions. */
	if (walk->error != 0 || walk->text == NULL || walk->source == NULL || walk->source->caption_lookup == NULL)
		return;
	if (content->width <= 0 || content->height <= 0 || box->node == NULL || box->node->type != DOM_ELEMENT)
		return;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_VIDEO)
		return;
	count = walk->source->caption_lookup(walk->source->image_context, element, &captions, &reserved);
	if (count == 0)
		return;
	if (count > LIST_CAPTIONS)
		count = LIST_CAPTIONS;

	/* The room above the controls' bar. */
	bottom = content->y + content->height;
	if (reserved > 0 && box->image != NULL && box->image->height > 0) {
		limit = image_top + image_height - list_overlay_at(0, image_height, reserved, box->image->height);
		if (limit < bottom)
			bottom = limit;
	}
	room = bottom - content->y;

	/* The font, a share of the video's height; a line's ground is as tall as its box, and a line stands a pixel below the one above. */
	font_px = layout_to_px(content->height) * LIST_CAPTION_FONT;
	text_select_font(walk->text, 0, font_px, 400, &font);
	error = text_font_metrics(walk->text, &font, &metrics);
	if (error != 0) {
		walk->error = error;
		return;
	}
	ground = (layout_unit)floorf(font_px * LIST_CAPTION_BOX + 0.5f) * LAYOUT_UNIT;
	if (ground <= 0)
		return;
	step = ground + LAYOUT_UNIT;

	/* The font's letters stand in the middle of the box. */
	above = (ground - (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT) / 2 + (layout_unit)metrics.ascent * LAYOUT_UNIT;
	above = list_snap_pixel(above + LAYOUT_UNIT / 2, 0);

	/* The captions keep inside the video. */
	list_clip_rect(walk, content);
	placed_count = 0;
	for (index = 0; index < count; index++) {
		caption = &captions[index];

		/* The cue's width, narrowed so that it stays in the video, and its left edge (percent). */
		size = caption->size;
		if (caption->align == 1) {
			position = caption->position_auto ? 0.0 : caption->position;
			most = 100.0 - position;
		} else if (caption->align == 2) {
			position = caption->position_auto ? 100.0 : caption->position;
			most = position;
		} else {
			position = caption->position_auto ? 50.0 : caption->position;
			most = 2.0 * fmin(position, 100.0 - position);
		}
		size = fmin(size, most);
		left = position;
		if (caption->align == 2)
			left = position - size;
		else if (caption->align == 0)
			left = position - size / 2.0;
		cue_width = (layout_unit)((double)content->width * size / 100.0);
		cue_left = (layout_unit)((double)content->width * left / 100.0);

		/* Its lines, and where the settings put them. */
		line_count = list_caption_wrap(walk, &font, caption, cue_width, lines);
		if (line_count == 0)
			continue;
		cue_height = (layout_unit)line_count * step - LAYOUT_UNIT;
		if (cue_height > room)
			continue;
		direction = list_caption_top(caption, line_count, step, room, &top);

		/* A cue over one placed before moves on a line at a time, and is not shown when there is no room. */
		place.left = cue_left;
		place.right = cue_left + cue_width;
		place.top = (layout_unit)fmin(fmax(top, 0.0), (double)(room - cue_height));
		hit = 1;
		while (hit) {
			place.bottom = place.top + cue_height;
			hit = 0;
			for (other = 0; other < placed_count; other++) {
				if (place.left < placed[other].right && place.right > placed[other].left &&
				    place.top < placed[other].bottom && place.bottom > placed[other].top)
					hit = 1;
			}
			if (!hit)
				break;
			place.top += direction * step;
			if (place.top < 0 || place.top + cue_height > room)
				break;
		}
		if (hit)
			continue;
		placed[placed_count] = place;
		placed_count++;

		/* Each line's ground and words, on whole pixels, placed in the cue's width as it is aligned. */
		for (line = 0; line < line_count; line++) {
			line_width = (lines[line].width + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT;
			if (line_width <= 0)
				continue;
			line_x = content->x + cue_left;
			if (caption->align == 2)
				line_x += cue_width - line_width;
			else if (caption->align == 0)
				line_x += (cue_width - line_width) / 2;
			line_y = content->y + place.top + (layout_unit)line * step;
			line_x = list_snap_pixel(line_x + LAYOUT_UNIT / 2, 0);
			line_y = list_snap_pixel(line_y + LAYOUT_UNIT / 2, 0);
			list_rect(walk, line_x, line_y, line_width, ground, LIST_CAPTION_GROUND);
			list_text_run(walk, &font, LIST_CAPTION_COLOR, caption->units, caption->length, lines[line].start, lines[line].end,
			    line_x, line_y + above, 0);
		}
	}
	list_unclip(walk);
}

/*
 * Gives in *top where a cue of count lines goes, from the video's top, in
 * layout units (not yet kept inside the video), and returns which way it moves
 * out of the way of another: 1 down, -1 up.  Snapped to lines, a line number
 * counts lines from the top or, when negative, from the bottom, where the
 * cue's last line stands there (auto is -1); otherwise it is where the cue's
 * top stands, in percent of the video's height (auto is the bottom).
 */
static int
list_caption_top(
	const struct layout_caption *caption,
	size_t count,
	layout_unit step,
	layout_unit room,
	double *top)
{
	double line;

	/* A share of the height. */
	if (!caption->snap) {
		*top = (double)room - (double)count * (double)step;
		if (!caption->line_auto)
			*top = (double)room * caption->line / 100.0;
		return 1;
	}

	/* A line number. */
	line = -1.0;
	if (!caption->line_auto)
		line = floor(caption->line + 0.5);
	if (line >= 0.0) {
		*top = line * (double)step;
		return 1;
	}

	/* Succeeded: counted from the bottom. */
	*top = (double)room + line * (double)step - (double)(count - 1U) * (double)step;
	return -1;
}

/*
 * Breaks a cue's words into lines no wider than most: at its line feeds, then
 * at the places a line may break, then between characters where a word is
 * wider than the line.  Spaces at a line's ends are left out.  Returns the
 * count of lines, at most LIST_CAPTION_LINES.
 */
static size_t
list_caption_wrap(
	struct list_walk *walk,
	const struct text_font *font,
	const struct layout_caption *caption,
	layout_unit most,
	struct list_caption_line *lines)
{
	size_t length;
	size_t count;
	size_t at;
	size_t end;
	size_t start;
	size_t next;
	int space;

	/* Line feeds at the end make no lines. */
	length = caption->length;
	while (length > 0 && caption->units[length - 1U] == '\n')
		length--;

	/* Each paragraph's lines. */
	count = 0;
	at = 0;
	while (at < length && count < LIST_CAPTION_LINES) {
		for (end = at; end < length && caption->units[end] != '\n'; end++)
			continue;
		start = at;
		do {
			while (start < end) {
				space = text_is_space(caption->units[start]);
				if (!space)
					break;
				start++;
			}
			next = list_caption_fit(walk, font, caption, start, end, most);
			lines[count].start = start;
			lines[count].end = list_caption_trim(caption->units, start, next);
			lines[count].width = list_caption_width(walk, font, caption, start, lines[count].end);
			count++;
			start = next;
		} while (start < end && count < LIST_CAPTION_LINES);
		at = end + 1U;
	}

	/* Succeeded: the lines are filled. */
	return count;
}

/*
 * Tells where a line that starts at start of a paragraph ending at end stops:
 * the last place it may break that keeps it no wider than most, or else the
 * last character that fits (at least one).
 */
static size_t
list_caption_fit(
	struct list_walk *walk,
	const struct text_font *font,
	const struct layout_caption *caption,
	size_t start,
	size_t end,
	layout_unit most)
{
	size_t best;
	size_t at;
	size_t trimmed;
	layout_unit width;
	int breaks;

	/* The places the line may break, until it is too wide. */
	best = start;
	for (at = start + 1U; at <= end && at - start <= LIST_CAPTION_UNITS; at++) {
		if (at < end) {
			breaks = list_caption_breaks(caption->units, at);
			if (!breaks)
				continue;
		}
		trimmed = list_caption_trim(caption->units, start, at);
		width = list_caption_width(walk, font, caption, start, trimmed);
		if (width > most)
			break;
		best = at;
	}
	if (best > start || start >= end)
		return best;

	/* A word wider than the line breaks between its characters, a surrogate pair kept together. */
	for (at = start + 1U; at <= end && at - start <= LIST_CAPTION_UNITS; at++) {
		if (at < end && caption->units[at] >= 0xdc00U && caption->units[at] < 0xe000U)
			continue;
		width = list_caption_width(walk, font, caption, start, at);
		if (width > most && best > start)
			break;
		best = at;
		if (width > most)
			break;
	}

	/* Succeeded: the line takes at least one character. */
	return best;
}

/* Tells whether a line may break before a code unit of a text (never inside a surrogate pair). */
static int
list_caption_breaks(
	const uint16_t *units,
	size_t at)
{
	uint32_t before;
	uint32_t after;
	int space;

	/* Before or after a space. */
	space = text_is_space(units[at - 1U]) || text_is_space(units[at]);
	if (space)
		return 1;

	/* The code points on both sides. */
	before = units[at - 1U];
	after = units[at];
	if (after >= 0xdc00U && after < 0xe000U && before >= 0xd800U && before < 0xdc00U)
		return 0;
	if (before >= 0xdc00U && before < 0xe000U && at >= 2U && units[at - 2U] >= 0xd800U && units[at - 2U] < 0xdc00U)
		before = 0x10000U + (((uint32_t)units[at - 2U] - 0xd800U) << 10) + (before - 0xdc00U);
	if (after >= 0xd800U && after < 0xdc00U)
		after = 0x10000U + ((after - 0xd800U) << 10) + ((uint32_t)units[at + 1U] - 0xdc00U);

	/* Succeeded: as the line breaking rules say. */
	return text_break_between(before, after, 0);
}

/* Gives a line's end without the spaces before it. */
static size_t
list_caption_trim(
	const uint16_t *units,
	size_t start,
	size_t end)
{
	int space;

	/* Back over the spaces. */
	while (end > start) {
		space = text_is_space(units[end - 1U]);
		if (!space)
			break;
		end--;
	}

	/* Succeeded: the end. */
	return end;
}

/* Tells how wide a range of a cue's words is as list_text_run draws it. */
static layout_unit
list_caption_width(
	struct list_walk *walk,
	const struct text_font *font,
	const struct layout_caption *caption,
	size_t start,
	size_t end)
{
	struct text_shape_walk shape;
	struct text_shaped shaped;
	struct text_glyph glyph;
	layout_unit pen;
	int more;
	int error;

	/* Nothing for no words. */
	if (walk->error != 0 || end <= start)
		return 0;

	/* Each glyph's advance. */
	pen = 0;
	text_shape_begin(&shape, walk->text, font, caption->units, caption->length, start, end, layout_shape_joins(0, 0));
	for (more = text_shape_next(&shape, &shaped);
	     more > 0;
	     more = text_shape_next(&shape, &shaped)) {
		error = text_shaped_glyph(&shape, &shaped, &glyph);
		if (error != 0) {
			walk->error = error;
			return pen;
		}
		pen = layout_pen_advance(pen, (layout_unit)glyph.advance_units);
	}

	/* Succeeded: the width. */
	return pen;
}

/*
 * Adds what the page draws over a video's picture or an audio's box (its
 * controls) as items over the rectangle the media occupies: the page gives
 * them in the picture's pixels (or, for an audio without a picture, the box's
 * unzoomed CSS pixels).  They are items of the list like any other, so a
 * video's picture itself may be drawn by the GPU or shown by a layer below
 * the window.
 */
static void
list_image_overlay(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct layout_overlay_rect rects[LAYOUT_OVERLAY_RECTS];
	struct layout_overlay_text overlay_text;
	struct list_shape pill;
	struct list_shape rounded_rect;
	struct text_font font;
	struct text_metrics metrics;
	uint16_t units[32];
	const struct dom_element *element;
	const struct img_bitmap *image;
	const struct vm_string *controls;
	layout_unit left;
	layout_unit top;
	layout_unit rect_width;
	layout_unit rect_height;
	layout_unit pill_y;
	layout_unit pill_height;
	layout_unit radius;
	layout_unit text_x;
	layout_unit center_y;
	layout_unit baseline;
	uint32_t ground;
	float zoom;
	float css_width;
	float css_height;
	float font_px;
	int pic_width;
	int pic_height;
	int bar_height;
	int bar_top;
	int corner;
	int dark;
	int is_audio;
	int metrics_error;
	size_t count;
	size_t index;
	size_t text_length;

	/* Requires a healthy walk, an overlay provider, a non-empty box, and an HTML element. */
	if (walk->error != 0 || walk->source == NULL || walk->source->overlay_lookup == NULL)
		return;
	if (width <= 0 || height <= 0)
		return;
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return;

	/* Dispatches only HTML <video> and <audio> elements. */
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML)
		return;
	is_audio = 0;
	if (element->tag == DOM_TAG_AUDIO)
		is_audio = 1;
	if (!is_audio && element->tag != DOM_TAG_VIDEO)
		return;

	/* Checks whether the box uses a dark colour scheme. */
	dark = 0;
	if (box->style != NULL && box->style->scheme_dark)
		dark = 1;

	/* Resolves the coordinate grid: the picture's pixels for video, or unzoomed CSS pixels for audio. */
	image = box->image;
	if (is_audio) {
		/* An audio box paints controls only when it has no bitmap and carries the controls attribute. */
		if (image != NULL)
			return;
		controls = dom_attribute_ascii(element, "controls");
		if (controls == NULL)
			return;

		/* Divides out effective zoom (which includes device scale) to obtain CSS pixel dimensions. */
		zoom = 1.0f;
		if (box->style != NULL && box->style->zoom_eff > 0.0f)
			zoom = box->style->zoom_eff;
		css_width = layout_to_px(width) / zoom;
		css_height = layout_to_px(height) / zoom;
		if (css_width < 1.0f || css_height < 1.0f)
			return;
		if (css_width > 1000000.0f)
			css_width = 1000000.0f;
		if (css_height > 1000000.0f)
			css_height = 1000000.0f;
		pic_width = (int)(css_width + 0.5f);
		pic_height = (int)(css_height + 0.5f);
		if (pic_width <= 0 || pic_height <= 0)
			return;

		/* Places the rounded control pill at the bottom of the content box, capped at 54 CSS pixels tall. */
		bar_height = pic_height;
		if (bar_height > 54)
			bar_height = 54;
		bar_top = pic_height - bar_height;
		pill_y = list_overlay_at(y, height, bar_top, pic_height);
		pill_height = y + height - pill_y;

		/* Draws the rounded pill ground in light or dark scheme colour. */
		memset(&pill, 0, sizeof(pill));
		pill.x = x;
		pill.y = pill_y;
		pill.width = width;
		pill.height = pill_height;
		radius = pill_height / 2;
		if (width < pill_height)
			radius = width / 2;
		for (corner = 0; corner < 4; corner++) {
			pill.radius[corner][0] = radius;
			pill.radius[corner][1] = radius;
		}
		ground = dark ? 0xff3b3b3bU : 0xfff1f3f4U;
		list_round_fill(walk, &pill, ground);
	} else {
		/* A video draws controls over its existing bitmap picture. */
		if (image == NULL || image->width <= 0 || image->height <= 0)
			return;
		pic_width = image->width;
		pic_height = image->height;
	}

	/* Queries the page for the control rectangles and optional label text. */
	memset(&overlay_text, 0, sizeof(overlay_text));
	count = walk->source->overlay_lookup(walk->source->image_context, element, pic_width, pic_height, dark, rects, LAYOUT_OVERLAY_RECTS, &overlay_text);

	/* Maps each control rectangle from overlay pixels into layout coordinates. */
	for (index = 0; index < count && index < LAYOUT_OVERLAY_RECTS; index++) {
		left = list_overlay_at(x, width, rects[index].x, pic_width);
		top = list_overlay_at(y, height, rects[index].y, pic_height);
		rect_width = list_overlay_at(x, width, rects[index].x + rects[index].width, pic_width) - left;
		rect_height = list_overlay_at(y, height, rects[index].y + rects[index].height, pic_height) - top;
		if (rects[index].radius > 0) {
			/* Draws rounded overlay elements such as the audio timeline track. */
			memset(&rounded_rect, 0, sizeof(rounded_rect));
			rounded_rect.x = left;
			rounded_rect.y = top;
			rounded_rect.width = rect_width;
			rounded_rect.height = rect_height;
			radius = list_overlay_at(0, height, rects[index].radius, pic_height);
			if (radius > rect_height / 2)
				radius = rect_height / 2;
			if (radius > rect_width / 2)
				radius = rect_width / 2;
			for (corner = 0; corner < 4; corner++) {
				rounded_rect.radius[corner][0] = radius;
				rounded_rect.radius[corner][1] = radius;
			}
			list_round_fill(walk, &rounded_rect, rects[index].color);
		} else {
			list_rect(walk, left, top, rect_width, rect_height, rects[index].color);
		}
	}

	/* Draws the optional ASCII time label vertically centred in the sans UI font. */
	if (walk->error == 0 && walk->text != NULL && overlay_text.text[0] != '\0' && overlay_text.size > 0) {
		font_px = (float)overlay_text.size * layout_to_px(height) / (float)pic_height;
		text_select_font(walk->text, 0, font_px, 400, &font);
		metrics_error = text_font_metrics(walk->text, &font, &metrics);
		if (metrics_error == 0) {
			/* Converts ASCII bytes to UTF-16 units for list_text_run. */
			text_length = 0;
			while (text_length < sizeof(overlay_text.text) - 1U && overlay_text.text[text_length] != '\0') {
				units[text_length] = (unsigned char)overlay_text.text[text_length];
				text_length++;
			}
			text_x = list_overlay_at(x, width, overlay_text.x, pic_width);
			center_y = list_overlay_at(y, height, overlay_text.y, pic_height);
			baseline = center_y + (layout_unit)(metrics.ascent - metrics.descent) * LAYOUT_UNIT / 2;
			list_text_run(walk, &font, overlay_text.color, units, text_length, 0U, text_length, text_x, baseline, 0);
		}
	}
}

/* The place of a pixel's edge of a picture of a count of pixels stretched over a length from an origin. */
static layout_unit
list_overlay_at(
	layout_unit origin,
	layout_unit length,
	int pixel,
	int pixels)
{
	return origin + (layout_unit)((int64_t)length * (int64_t)pixel / (int64_t)pixels);
}

/*
 * Tells how many times the size it is shown at a vector picture of a box is drawn at, for the box's own transform to
 * scale it down to where it shows, not up: the first of a few steps that is no smaller than the transform's scale (so that
 * an animated scale draws the picture again only where it passes one).
 */
static float
list_magnify(
	const struct layout_box *box)
{
	/* The steps a picture is drawn at, the last one for any larger scale. */
	static const float steps[] = { 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
	struct layout_paint_map map;
	float scale;
	float across;
	size_t index;
	int mapped;

	/* A box the painting maps nothing for is drawn at the size it is shown at. */
	if (box == NULL)
		return 1.0f;
	mapped = layout_paint_map(box, &map);
	if (!mapped)
		return 1.0f;

	/* The larger of the lengths the transform makes of the two axes' units. */
	scale = hypotf(map.a, map.b);
	across = hypotf(map.c, map.d);
	if (across > scale)
		scale = across;

	/* The first step no smaller than that, a rounding past it allowed. */
	for (index = 0; index + 1U < sizeof(steps) / sizeof(steps[0]); index++) {
		if (scale <= steps[index] * 1.001f)
			break;
	}

	/* The step. */
	return steps[index];
}

/*
 * Adds a list marker's picture where its characters would start: (x, y) on
 * the baseline, in the direction the line runs (vertical as in
 * list_fragment).  It keeps the page's up and stands on a horizontal line's
 * baseline, or centred on a vertical line's.
 */
static void
list_marker_picture(
	struct list_walk *walk,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int vertical)
{
	const struct img_bitmap *image;
	layout_unit width;
	layout_unit height;

	/* The image, or the gradient drawn at the picture's size. */
	width = box->marker_picture_width;
	height = box->marker_picture_height;
	image = box->marker_image;
	if (box->marker_gradient != NULL)
		image = list_gradient(walk, box->marker_gradient, width, height, 0);

	/* Where it stands. */
	if (vertical == 0) {
		list_image_item(walk, box, image, x, list_pen_sub(y, height), width, height);
		return;
	}
	if (vertical == 2)
		y = list_pen_sub(y, height);
	list_image_item(walk, box, image, list_pen_sub(x, width / 2), y, width, height);
}

/* Adds an image item: an image stretched over a rectangle. */
static void
list_image_item(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct img_bitmap *image,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct paint_item item;
	float magnify;
	int error;

	/* Nothing to add after an error, without an image, or for an empty rectangle. */
	if (walk->error != 0 || image == NULL)
		return;
	if (width <= 0 || height <= 0)
		return;

	/* The stand-in of a video that a layer shows is a video item. */
	if (image->layer != 0 && image->pixels == NULL) {
		list_video_item(walk, image, x, y, width, height);
		return;
	}

	/* A vector picture is drawn at the size it is shown at, as many times larger as its box's transform scales it. */
	if (image->vector && walk->source != NULL && walk->source->image_variant != NULL) {
		magnify = list_magnify(box);
		image = walk->source->image_variant(walk->source->image_context, box, image, (int)(layout_to_px(width) * magnify + 0.5f),
		    (int)(layout_to_px(height) * magnify + 0.5f), magnify);
	}

	/* The item. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_IMAGE;
	item.color = 0xff000000U;
	item.x = x;
	item.y = y;
	item.width = width;
	item.height = height;
	item.image = image;
	item.nearest = list_image_nearest(box);
	item.live = list_image_live(box, image);

	/* A video the page draws itself (its picture is in the bitmap) says whether a layer could show it, for the page to decide to ask for one. */
	if (image->layer != 0) {
		item.layer = image->layer;
		item.layer_ok = list_video_eligible(walk, width, height);
		item.video_width = image->width;
		item.video_height = image->height;
	}
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Tells whether a box's images are scaled by their nearest texels (image-rendering: pixelated or crisp-edges); none without a box. */
static int
list_image_nearest(
	const struct layout_box *box)
{
	return box != NULL && box->style != NULL && (box->style->image_rendering == 1 || box->style->image_rendering == 2);
}

/* Tells whether an image is the picture of a canvas or a video the box shows, which the page draws again while the list stands. */
static int
list_image_live(
	const struct layout_box *box,
	const struct img_bitmap *image)
{
	const struct dom_element *element;

	if (box == NULL || box->image != image || box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && (element->tag == DOM_TAG_CANVAS || element->tag == DOM_TAG_VIDEO);
}

/* Adds a video item: the rectangle a video fills, which a layer below the window may show. */
static void
list_video_item(
	struct list_walk *walk,
	const struct img_bitmap *image,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct paint_item item;
	int error;

	/* The item: where the layer shows, which layer, and the video's size. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_VIDEO;
	item.color = 0xff000000U;
	item.x = x;
	item.y = y;
	item.width = width;
	item.height = height;
	item.layer = image->layer;
	item.layer_ok = list_video_eligible(walk, width, height);
	item.video_width = image->width;
	item.video_height = image->height;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/*
 * Tells whether a box placed at this point of the walk may hold a layer below
 * the window: not in a view transition (it paints the box by images of its
 * own), not inside a group that is open (the group is painted apart and
 * cannot be a hole).
 */
static int
list_video_context_ok(
	const struct list_walk *walk)
{
	const struct paint_item *item;
	size_t depth;
	size_t index;

	if (walk->transition != NULL || walk->vt_hide || walk->vt_capturing)
		return 0;
	depth = 0;
	for (index = 0; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);
		if (item->kind == PAINT_GROUP)
			depth++;
		else if (item->kind == PAINT_GROUP_END && depth > 0)
			depth--;
	}
	return depth == 0;
}

/*
 * Tells whether a video of a size may be shown by a layer below the window:
 * not in a view transition, not inside a filter group (the group is painted
 * apart and cannot be a hole), and not smaller than 160 by 90 pixels (what
 * the page draws over the picture, such as its controls, is drawn over the
 * hole).  A backdrop filter over
 * it is looked for when the list is whole (list_video_backdrops).
 */
static int
list_video_eligible(
	const struct list_walk *walk,
	layout_unit width,
	layout_unit height)
{
	/* Not in a transition, not inside a group that is open. */
	if (!list_video_context_ok(walk))
		return 0;

	/* Too small to be worth a layer. */
	if (layout_to_px(width) < LIST_VIDEO_WIDTH_MIN || layout_to_px(height) < LIST_VIDEO_HEIGHT_MIN)
		return 0;

	return 1;
}

/* Takes the layer away from the videos (and the frames, whose videos may be layers) a backdrop filter reaches: the filter works on pixels, and a layer's picture is not among them. */
static void
list_video_backdrops(
	struct paint_list *list)
{
	struct paint_item *video;
	const struct paint_item *backdrop;
	size_t index;
	size_t other;

	for (index = 0; index < list->items.count; index++) {
		video = wb_vector_at(&list->items, index);
		if (video->kind == PAINT_FRAME) {
			if (!video->layer_ok)
				continue;
		} else if ((video->kind != PAINT_VIDEO && video->kind != PAINT_IMAGE) || video->layer == 0 || !video->layer_ok) {
			continue;
		}
		for (other = 0; other < list->items.count; other++) {
			backdrop = wb_vector_at(&list->items, other);
			if (backdrop->kind != PAINT_BACKDROP)
				continue;
			if (backdrop->x < video->x + video->width && video->x < backdrop->x + backdrop->width &&
			    backdrop->y < video->y + video->height && video->y < backdrop->y + backdrop->height) {
				video->layer_ok = 0;
				break;
			}
		}
	}
}

/* Paints a box's background image in its padding box, over its border box. */
static void
list_box_background(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct list_area area;
	struct list_area painting;

	/* A box without an image or a gradient paints none. */
	if (!layout_box_has_background(box))
		return;

	/* The border box paints it (each layer's background-clip narrows that); the padding box places it. */
	painting.x = box->x;
	painting.y = box->y;
	painting.width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	painting.height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	area.x = box->x + box->border[CSS_LEFT];
	area.y = box->y + box->border[CSS_TOP];
	area.width = box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	area.height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	list_background_image(walk, box, &area, &painting, box, box);
}

/*
 * Starts painting the background of a box (owner): its fills recorded before (an inline box's on the line before) are
 * dropped, and the backgrounds cut to text that it paints now become its fills.
 */
static void
list_fill_begin(
	struct list_walk *walk,
	const struct layout_box *owner)
{
	struct list_text_fill **link;

	link = &walk->fills;
	while (*link != NULL) {
		if ((*link)->owner == owner)
			*link = (*link)->next;
		else
			link = &(*link)->next;
	}
	walk->fill_owner = owner;
}

/*
 * Records a fill of the box whose background is being painted (in front of the others), its painting area the
 * border box of the box painted (box: an inline box's span on this line), rounded as that is; NULL after an error.
 */
static struct list_text_fill *
list_fill_add(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct list_text_fill *fill;
	struct list_shape shape;

	fill = wb_arena_alloc(&walk->list->arena, sizeof(*fill));
	if (fill == NULL) {
		walk->error = ENOMEM;
		return NULL;
	}
	memset(fill, 0, sizeof(*fill));
	fill->owner = walk->fill_owner;
	fill->rounded = list_border_shape(box, &shape);
	fill->area_x = shape.x;
	fill->area_y = shape.y;
	fill->area_width = shape.width;
	fill->area_height = shape.height;
	memcpy(fill->radius, shape.radius, sizeof(fill->radius));
	fill->next = walk->fills;
	walk->fills = fill;
	return fill;
}

/*
 * Tells whether the text of a box shows a background its owner cuts to text: the box is the owner or inside it, and
 * no box between them (the box itself included) is out of the flow: absolutely positioned or fixed, or a float painted
 * in a turn of its own.  A box in the flow painted in its own turn (relatively positioned, or a stacking context)
 * shows it, as a float in the flow does.
 */
static int
list_fill_reaches(
	const struct layout_box *owner,
	const struct layout_box *box)
{
	const struct layout_box *up;

	for (up = box; up != NULL; up = up->parent) {
		if (up == owner)
			return 1;
		if (up->out_of_flow || (up->floating != CSS_FLOAT_NONE && layout_is_layered(up)))
			return 0;
	}
	return 0;
}

/*
 * Adds, under a text item of a box, the backgrounds cut to text that its glyphs show: the outermost box's first and a
 * box's color under its layers, each the glyphs filled with its color or its image's tiles inside its painting area.
 * opacity is the inline boxes' around the text (the box's own fade applies to what it paints).  Returns how many
 * fills reach the text.
 */
static int
list_text_fills(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct paint_item *item,
	float opacity)
{
	const struct list_text_fill *found[LIST_TEXT_FILLS_MAX];
	const struct list_text_fill *fill;
	struct paint_item glyphs;
	struct paint_item *clip;
	struct list_area area;
	size_t count;
	size_t at;
	uint32_t alpha;
	int reached;
	int error;

	/* The fills that reach the text, the last recorded first. */
	count = 0;
	for (fill = walk->fills; fill != NULL && count < LIST_TEXT_FILLS_MAX; fill = fill->next) {
		if (list_fill_reaches(fill->owner, box))
			found[count++] = fill;
	}
	reached = count;

	/* Each, the first recorded first, inside its painting area. */
	while (count > 0 && walk->error == 0) {
		fill = found[--count];
		area.x = fill->area_x;
		area.y = fill->area_y;
		area.width = fill->area_width;
		area.height = fill->area_height;
		at = walk->list->items.count;
		list_clip_rect(walk, &area);
		if (fill->rounded && walk->list->items.count > at) {
			clip = wb_vector_at(&walk->list->items, at);
			clip->rounded = 1;
			memcpy(clip->radius, fill->radius, sizeof(clip->radius));
		}
		if (fill->bounded) {
			area.x = fill->bound_x;
			area.y = fill->bound_y;
			area.width = fill->bound_width;
			area.height = fill->bound_height;
			list_clip_rect(walk, &area);
		}

		/* The glyphs, filled with the color or the tiles, faded by the inline boxes around the text. */
		glyphs = *item;
		glyphs.colored = 0;
		if (fill->image != NULL) {
			glyphs.image = fill->image;
			glyphs.color = 0xffffffffU;
			glyphs.fill_x = fill->tile_x - item->x;
			glyphs.fill_y = fill->tile_y - item->y;
			glyphs.fill_width = fill->tile_width;
			glyphs.fill_height = fill->tile_height;
		} else {
			glyphs.color = fill->color;
		}
		if (opacity < 1.0f) {
			alpha = (uint32_t)((float)(glyphs.color >> 24) * opacity + 0.5f);
			glyphs.color = (glyphs.color & 0x00ffffffU) | (alpha << 24);
		}
		if ((glyphs.color >> 24) != 0U) {
			error = list_push_text(walk, &glyphs);
			if (error != 0)
				walk->error = error;
		}
		if (fill->bounded)
			list_unclip(walk);
		list_unclip(walk);
	}
	return reached;
}

/*
 * Tells whether a box with a mask is painted by its background color alone (no background image, border, shadow,
 * content or children that paint): its mask is then its color's shape (list_mask).  Other masked boxes are painted
 * as if they had none.
 */
static int
list_mask_solid(
	const struct layout_box *box)
{
	const struct layout_box *child;
	size_t index;
	int side;

	/* A box without a mask, or one that draws itself. */
	if (box->style->mask_image == NULL && box->style->mask_gradient == NULL)
		return 0;

	/* A mask of several layers, or of an operator, a clip, an origin or a mode of its own, is not tiled into the color. */
	if (box->style->mask_more != NULL)
		return 0;

	/* A backdrop filter is masked too, which only the mask of a group does. */
	if (box->style->backdrop_filter_count != 0)
		return 0;

	/* A <mask> element's drawing covers more than the color (it is not tiled into it). */
	if ((box->mask_elements & 1U) != 0U)
		return 0;
	if (box->control != DOM_CONTROL_NONE || box->replaced || box->vt_old != NULL || box->vt_new != NULL)
		return 0;

	/* Only the color: no background image, shadow, border or marker. */
	if (layout_box_has_background(box) || box->style->shadow_count != 0 || box->marker_length != 0)
		return 0;
	for (side = 0; side < 4; side++) {
		if (box->border[side] > 0 && (box->style->border_color[side] >> 24) != 0)
			return 0;
	}

	/* No child paints: none, or text that is only white space. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->kind != LAYOUT_TEXT)
			return 0;
		for (index = 0; index < child->text_length; index++) {
			if (child->text[index] != ' ' && child->text[index] != '\t' && child->text[index] != '\n' && child->text[index] != '\r')
				return 0;
		}
	}
	return 1;
}

/* Fills in the first layer of a box's mask: sized, placed and repeated as a background layer is. */
static void
list_mask_layer(
	const struct layout_box *box,
	struct css_background_layer *layer)
{
	memset(layer, 0, sizeof(*layer));
	layer->image = box->style->mask_image;
	layer->density = box->style->mask_density;
	layer->gradient = box->style->mask_gradient;
	layer->repeat = box->style->mask_repeat;
	layer->attachment = CSS_BACKGROUND_SCROLL;
	layer->position[0] = box->style->mask_position[0];
	layer->position[1] = box->style->mask_position[1];
	layer->size_keyword = box->style->mask_size_keyword;
	layer->size[0] = box->style->mask_size[0];
	layer->size[1] = box->style->mask_size[1];
}

/*
 * Paints a box's background color through its mask: the mask's first layer is sized, placed and repeated in the
 * border box as a background layer is, and each tile covers the color by its texels' alpha.  A mask image that is
 * not there (loading, or failed) paints nothing.
 */
static void
list_mask(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct css_background_layer layer;
	struct list_area area;

	/* A transparent color paints nothing. */
	if ((box->style->background_color >> 24) == 0)
		return;
	if (box->style->mask_gradient == NULL && box->mask == NULL)
		return;

	/* The mask's layer, with the border box as its area. */
	list_mask_layer(box, &layer);
	area.x = box->x;
	area.y = box->y;
	area.width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	area.height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	list_background_layer(walk, box, &layer, box->style->mask_gradient != NULL ? NULL : box->mask, &area, &area, NULL, box->style->background_color);
}

/*
 * Paints the canvas's background image (the root's, or the body's): placed
 * in the root's padding box and painted over the whole canvas.
 */
static void
list_canvas_background(
	struct list_walk *walk,
	const struct layout_tree *tree)
{
	const struct layout_box *root;
	struct list_area area;
	struct list_area painting;

	/* A canvas without an image or a gradient paints none. */
	if (walk->canvas_box == NULL)
		return;
	if (!layout_box_has_background(walk->canvas_box))
		return;

	/* The whole canvas paints it; the root's padding box places it. */
	root = tree->root;
	painting.x = 0;
	painting.y = 0;
	painting.width = walk->list->width;
	painting.height = walk->list->height;
	area.x = root->x + root->border[CSS_LEFT];
	area.y = root->y + root->border[CSS_TOP];
	area.width = root->padding[CSS_LEFT] + root->width + root->padding[CSS_RIGHT];
	area.height = root->padding[CSS_TOP] + root->height + root->padding[CSS_BOTTOM];
	list_fill_begin(walk, walk->canvas_box);
	list_background_image(walk, walk->canvas_box, &area, &painting, NULL, root);
	walk->fill_owner = NULL;
}

/*
 * Paints a box's background images, the last layer first so that the first
 * one is on top.  clip_box is the box whose layers' background-clip narrows
 * the painting area (NULL when it does not: the canvas, or a control).  area
 * is the padding box of origin_box, which each layer's background-origin
 * widens by its borders or narrows by its padding.
 */
static void
list_background_image(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_area *area,
	const struct list_area *painting,
	const struct layout_box *clip_box,
	const struct layout_box *origin_box)
{
	struct css_background_layer layer;
	struct list_area placed;
	const struct img_bitmap *image;
	int layers;
	int index;

	/* Each layer, from the bottom one up. */
	layers = css_background_layer_count(box->style);
	for (index = layers - 1; index >= 0; index--) {
		css_background_layer(box->style, index, &layer);

		/* The layer's image: the box's own for the first layer, the found ones for the others. */
		image = box->background;
		if (index > 0) {
			image = NULL;
			if (box->background_layers != NULL)
				image = box->background_layers[index];
		}

		/* Placed in the box its background-origin names. */
		list_background_origin(origin_box, layer.origin, area, &placed);
		list_background_layer(walk, box, &layer, image, &placed, painting, clip_box, 0);
	}
}

/* Takes the box of a background-origin from a box's padding box: that one, the border box around it or the content box inside. */
static void
list_background_origin(
	const struct layout_box *box,
	int origin,
	const struct list_area *area,
	struct list_area *placed)
{
	/* The padding box is the area. */
	*placed = *area;

	/* With the borders. */
	if (origin == CSS_BACKGROUND_ORIGIN_BORDER) {
		placed->x -= box->border[CSS_LEFT];
		placed->y -= box->border[CSS_TOP];
		placed->width += box->border[CSS_LEFT] + box->border[CSS_RIGHT];
		placed->height += box->border[CSS_TOP] + box->border[CSS_BOTTOM];
	}

	/* Within the padding. */
	if (origin == CSS_BACKGROUND_ORIGIN_CONTENT) {
		placed->x += box->padding[CSS_LEFT];
		placed->y += box->padding[CSS_TOP];
		placed->width -= box->padding[CSS_LEFT] + box->padding[CSS_RIGHT];
		placed->height -= box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
	}
}

/*
 * Paints one layer of a box's background image: sized in its positioning
 * area (the padding box, or the root's for the canvas), placed there by
 * background-position, and repeated as background-repeat says over the
 * painting area (the border box, or the canvas), which clips it.
 */
static void
list_background_layer(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct css_background_layer *layer,
	const struct img_bitmap *image,
	const struct list_area *area,
	const struct list_area *painting,
	const struct layout_box *clip_box,
	uint32_t tint)
{
	struct img_bitmap gradient_size;
	struct list_text_fill *text_fill;
	struct paint_item *item;
	struct list_shape shape;
	struct list_area fixed;
	struct list_area local;
	struct list_area placed;
	struct list_area clipped;
	struct layout_scroll_extent extent;
	const struct list_area *positioning;
	double scroll_x;
	double scroll_y;
	layout_unit moved_x;
	layout_unit moved_y;
	layout_unit tile_width;
	layout_unit tile_height;
	layout_unit start_x;
	layout_unit start_y;
	layout_unit end_x;
	layout_unit end_y;
	layout_unit x;
	layout_unit y;
	size_t tiles;
	size_t at;
	int repeat_x;
	int repeat_y;
	int gradient;
	int rounded;
	int text;
	int axis;
	int large;
	int local_scroll;
	int clip;
	int moving;

	/* A zero-sized positioning area still places a canvas image. */
	if (walk->error != 0)
		return;
	if (image == NULL && layer->gradient == NULL)
		return;

	/* A local background on a scroll container moves with its contents and clips to the padding box. */
	local_scroll = 0;
	if (layer->attachment == CSS_BACKGROUND_LOCAL &&
	    box != walk->canvas_box && box->parent != NULL &&
	    ((box->style->overflow_x != CSS_OVERFLOW_VISIBLE && box->style->overflow_x != CSS_OVERFLOW_CLIP) ||
	     (box->style->overflow_y != CSS_OVERFLOW_VISIBLE && box->style->overflow_y != CSS_OVERFLOW_CLIP)))
		local_scroll = 1;
	clip = layer->clip;
	if (local_scroll && clip_box != NULL && clip == 0)
		clip = 1;

	/* The layer's background-clip narrows the painting area of a box: to the padding box, or the content box. */
	if (clip_box != NULL && (clip == 1 || clip == 2)) {
		clipped.x = painting->x + clip_box->border[CSS_LEFT];
		clipped.y = painting->y + clip_box->border[CSS_TOP];
		clipped.width = painting->width - clip_box->border[CSS_LEFT] - clip_box->border[CSS_RIGHT];
		clipped.height = painting->height - clip_box->border[CSS_TOP] - clip_box->border[CSS_BOTTOM];
		if (clip == 2) {
			clipped.x += clip_box->padding[CSS_LEFT];
			clipped.y += clip_box->padding[CSS_TOP];
			clipped.width -= clip_box->padding[CSS_LEFT] + clip_box->padding[CSS_RIGHT];
			clipped.height -= clip_box->padding[CSS_TOP] + clip_box->padding[CSS_BOTTOM];
		}
		painting = &clipped;
	}
	if (painting->width <= 0)
		return;
	if (painting->height <= 0)
		return;

	/* A fixed image is sized and positioned against the viewport at the document origin. */
	positioning = area;
	if (layer->attachment == CSS_BACKGROUND_FIXED) {
		/* In a box that moves, the image moved with the box's items would not stay where it is painted again. */
		moving = 0;
		if (walk->source != NULL)
			moving = list_pin_moving(walk->source, walk->pin_now);
		if (moving)
			walk->list->pins_apart = 1;

		/* Nor would it in the content of the rolled scroller. */
		if (walk->source != NULL && walk->source->roll_box != NULL && walk->pin_now >= layout_roll_base(walk->source))
			walk->list->roll_flags |= LAYOUT_ROLL_BACKGROUND;

		fixed.x = 0;
		fixed.y = 0;
		fixed.width = walk->viewport_width;
		fixed.height = walk->viewport_height;
		positioning = &fixed;
	} else if (local_scroll) {
		/* The scroller the drawing may move paints its own local background, which is not in its content's pin. */
		if (walk->source != NULL && box == walk->source->roll_box)
			walk->list->roll_flags |= LAYOUT_ROLL_BACKGROUND;

		/*
		 * A local image moves with the box's scrolled contents and is positioned against its scrollable overflow area.
		 * Reversed containers expand from the opposite edge, so the origin shifts by the overflow beyond the padding box.
		 */
		scroll_x = 0.0;
		scroll_y = 0.0;
		(void)layout_scroll_offset(box, &scroll_x, &scroll_y);
		moved_x = layout_place_from_px((float)scroll_x);
		moved_y = layout_place_from_px((float)scroll_y);
		layout_scroll_measure(box, moved_x, moved_y, &extent);
		local.x = box->x + box->border[CSS_LEFT] - moved_x;
		local.y = box->y + box->border[CSS_TOP] - moved_y;
		local.width = extent.width;
		local.height = extent.height;
		if (extent.flip_x)
			local.x += box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] - extent.width;
		if (extent.flip_y)
			local.y += box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] - extent.height;

		/* Placed in the box of its background-origin in that area. */
		list_background_origin(box, layer->origin, &local, &placed);
		positioning = &placed;
	}

	/* A gradient has no size of its own: it fills the positioning area, which background-size may change. */
	gradient = 0;
	if (image == NULL) {
		/* Only its size: it is no vector picture and has no natural size apart from it. */
		memset(&gradient_size, 0, sizeof(gradient_size));
		gradient_size.width = (int)(layout_to_px(positioning->width) + 0.5f);
		gradient_size.height = (int)(layout_to_px(positioning->height) + 0.5f);
		if (gradient_size.width <= 0 || gradient_size.height <= 0)
			return;
		image = &gradient_size;
		gradient = 1;
	}

	/* The size of one tile; an empty one paints nothing. */
	list_background_size(box, layer, image, gradient, positioning, &tile_width, &tile_height);
	if (tile_width <= 0 || tile_height <= 0)
		return;

	/* Whether the layer is cut to the glyphs of the box's text (or, the canvas's, of the page's), which its tiles then fill. */
	text = (clip_box != NULL || box == walk->canvas_box) && layer->clip == 3 && walk->fill_owner != NULL;

	/*
	 * The gradient is drawn at the tile's size (one pixel across the axis its color does not change along), stretched
	 * over the tile.  A large one that changes along both axes is painted from its color ramp instead, unless text is
	 * filled with it, it is a mask (the item's color replaces its own) or a cross-fade (a ramp holds one gradient's
	 * colors), which take a bitmap of the tile.
	 */
	if (gradient) {
		axis = paint_gradient_axis(layer->gradient);
		large = 0;
		if (!text &&
		    tint == 0U &&
		    axis == 0 &&
		    layer->gradient->kind != CSS_GRADIENT_CROSS_FADE)
			large = list_gradient_large(tile_width, tile_height);
		if (large)
			image = list_gradient_ramp(walk, layer->gradient, tile_width, tile_height);
		else
			image = list_gradient(walk, layer->gradient, tile_width, tile_height, axis);
		if (image == NULL)
			return;
	}

	/* The first tile's place, from the position in the room the area leaves. */
	start_x = positioning->x + list_background_offset(&layer->position[0], positioning->width - tile_width);
	start_y = positioning->y + list_background_offset(&layer->position[1], positioning->height - tile_height);

	/* A repeating axis starts at the tile before the painting area and ends past it; another has one tile. */
	repeat_x = layer->repeat == CSS_REPEAT_BOTH || layer->repeat == CSS_REPEAT_X;
	repeat_y = layer->repeat == CSS_REPEAT_BOTH || layer->repeat == CSS_REPEAT_Y;
	end_x = start_x + tile_width;
	end_y = start_y + tile_height;
	if (repeat_x) {
		start_x -= ((start_x - painting->x + tile_width - 1) / tile_width) * tile_width;
		end_x = painting->x + painting->width;
	}

	/* The vertical axis likewise. */
	if (repeat_y) {
		start_y -= ((start_y - painting->y + tile_height - 1) / tile_height) * tile_height;
		end_y = painting->y + painting->height;
	}

	/* Cut to text, the tiles fill the glyphs of the box's text inside the painting area (and the tile on an axis that does not repeat); the canvas's, those of the page. */
	if (text) {
		text_fill = list_fill_add(walk, box);
		if (text_fill == NULL)
			return;
		if (clip_box == NULL)
			text_fill->rounded = 0;
		text_fill->image = image;
		text_fill->tile_x = start_x;
		text_fill->tile_y = start_y;
		text_fill->tile_width = tile_width;
		text_fill->tile_height = tile_height;
		text_fill->area_x = painting->x;
		text_fill->area_y = painting->y;
		text_fill->area_width = painting->width;
		text_fill->area_height = painting->height;
		if (!repeat_x || !repeat_y) {
			text_fill->bounded = 1;
			text_fill->bound_x = repeat_x ? painting->x : start_x;
			text_fill->bound_y = repeat_y ? painting->y : start_y;
			text_fill->bound_width = repeat_x ? painting->width : tile_width;
			text_fill->bound_height = repeat_y ? painting->height : tile_height;
		}
		return;
	}

	/* The tiles, inside the painting area (a box's rounded as the area its background-clip leaves is), up to a number no page needs. */
	rounded = 0;
	if (box != walk->canvas_box && layer->clip != LIST_CLIP_OPEN)
		rounded = list_clip_shape(box, clip_box != NULL ? clip : 0, &shape);
	at = walk->list->items.count;
	list_clip_rect(walk, painting);
	if (rounded && walk->list->items.count > at) {
		item = wb_vector_at(&walk->list->items, at);
		item->rounded = 1;
		memcpy(item->radius, shape.radius, sizeof(item->radius));
	}
	tiles = 0;
	for (y = start_y; y < end_y && tiles < LIST_TILES_MAX; y += tile_height) {
		for (x = start_x; x < end_x && tiles < LIST_TILES_MAX; x += tile_width) {
			at = walk->list->items.count;
			list_image_item(walk, NULL, image, x, y, tile_width, tile_height);
			if (walk->list->items.count > at) {
				item = wb_vector_at(&walk->list->items, at);
				item->nearest = !gradient && list_image_nearest(box);
				if (tint != 0) {
					item->tint = 1;
					item->color = tint;
				}
			}
			tiles++;
		}
	}

	/* The painting area's clip ends. */
	list_unclip(walk);
}

/*
 * Draws a gradient into a bitmap of the size of its tile (rounded to whole
 * pixels, at least one), kept with the list; NULL when it cannot be.  Given
 * the axis its color alone changes along (PAINT_GRADIENT_ALONG_*), the
 * bitmap is one pixel across the other, for its item to stretch.  A tile of
 * more pixels than a bitmap may have is drawn in a smaller one of its shape.
 */
static const struct img_bitmap *
list_gradient(
	struct list_walk *walk,
	const struct css_gradient *gradient,
	layout_unit width,
	layout_unit height,
	int axis)
{
	struct list_gradient_kept *kept;
	struct css_gradient scaled;
	struct css_gradient *copy;
	struct img_bitmap *bitmap;
	float fit;
	int pixel_width;
	int pixel_height;
	int index;
	int error;

	/* The tile's size in pixels. */
	pixel_width = list_gradient_side(width);
	pixel_height = list_gradient_side(height);
	if (axis == PAINT_GRADIENT_ALONG_X)
		pixel_height = 1;
	if (axis == PAINT_GRADIENT_ALONG_Y)
		pixel_width = 1;

	/* One of too many pixels takes a smaller bitmap, the gradient's lengths scaled with it. */
	if ((size_t)pixel_width * (size_t)pixel_height > IMG_PIXELS_MAX) {
		fit = list_fit((float)pixel_width, (float)pixel_height, (float)INT_MAX, LIST_LARGE_GRADIENT_PIXELS);
		paint_gradient_scale(gradient, fit, &scaled);
		gradient = &scaled;
		pixel_width = list_fit_side((float)pixel_width * fit);
		pixel_height = list_fit_side((float)pixel_height * fit);
	}

	/* The same gradient drawn a while ago in the same size is the same picture (a page has many boxes of one style; equal gradients have equal bytes). */
	for (index = 0; index < LIST_GRADIENTS_KEPT; index++) {
		kept = &walk->gradients[index];
		if (kept->list == walk->list && kept->bitmap->width == pixel_width && kept->bitmap->height == pixel_height &&
		    memcmp(kept->gradient, gradient, sizeof(*gradient)) == 0)
			return kept->bitmap;
	}

	/* The bitmap record and its pixels last as long as the list. */
	bitmap = wb_arena_alloc(&walk->list->arena, sizeof(*bitmap));
	if (bitmap == NULL) {
		walk->error = ENOMEM;
		return NULL;
	}
	memset(bitmap, 0, sizeof(*bitmap));
	error = paint_gradient_render(&walk->list->arena, gradient, pixel_width, pixel_height, bitmap);
	if (error != 0) {
		if (error == ENOMEM)
			walk->error = error;
		return NULL;
	}

	/* Kept for the boxes after this one, in the place of the oldest (without memory it is only not kept). */
	copy = wb_arena_alloc(&walk->list->arena, sizeof(*copy));
	if (copy != NULL) {
		memcpy(copy, gradient, sizeof(*copy));
		kept = &walk->gradients[walk->gradient_next];
		kept->list = walk->list;
		kept->gradient = copy;
		kept->bitmap = bitmap;
		walk->gradient_next = (walk->gradient_next + 1U) % LIST_GRADIENTS_KEPT;
	}

	/* Succeeded: the gradient's bitmap. */
	return bitmap;
}

/*
 * Makes the color ramp of a gradient on a tile of the size given (rounded to whole pixels, at least one), kept with
 * the list; NULL when it cannot be.  Its image item covers the tile, and the renderers color its pixels from the ramp.
 */
static const struct img_bitmap *
list_gradient_ramp(
	struct list_walk *walk,
	const struct css_gradient *gradient,
	layout_unit width,
	layout_unit height)
{
	struct img_bitmap *bitmap;
	int pixel_width;
	int pixel_height;
	int error;

	/* The tile's size in pixels. */
	pixel_width = list_gradient_side(width);
	pixel_height = list_gradient_side(height);

	/* The bitmap record and the ramp's pixels last as long as the list. */
	bitmap = wb_arena_alloc(&walk->list->arena, sizeof(*bitmap));
	if (bitmap == NULL) {
		walk->error = ENOMEM;
		return NULL;
	}
	memset(bitmap, 0, sizeof(*bitmap));
	error = paint_gradient_ramp_render(&walk->list->arena, gradient, pixel_width, pixel_height, bitmap);
	if (error != 0) {
		if (error == ENOMEM)
			walk->error = error;
		return NULL;
	}

	/* Succeeded: the gradient's ramp. */
	return bitmap;
}

/* Tells whether a gradient's tile of a size is large enough to be painted from a color ramp. */
static int
list_gradient_large(
	layout_unit width,
	layout_unit height)
{
	int64_t pixels;

	/* Its whole pixels. */
	pixels = (int64_t)list_gradient_side(width) * (int64_t)list_gradient_side(height);
	if (pixels < LIST_RAMP_GRADIENT_PIXELS)
		return 0;

	/* Succeeded: a large one. */
	return 1;
}

/* A side of a gradient's tile in whole pixels, at least one. */
static int
list_gradient_side(
	layout_unit length)
{
	int pixels;

	/* Rounded to the nearest. */
	pixels = (int)(layout_to_px(length) + 0.5f);
	if (pixels < 1)
		pixels = 1;

	/* Succeeded: the side. */
	return pixels;
}

/*
 * Works out the size of one tile of a background image in its area:
 * contain and cover scale the image to fit inside or to cover the area,
 * lengths and percentages size a side, and an auto side follows the other
 * through the image's ratio (or is the image's own).
 */
static void
list_background_size(
	const struct layout_box *box,
	const struct css_background_layer *layer,
	const struct img_bitmap *image,
	int gradient,
	const struct list_area *area,
	layout_unit *width,
	layout_unit *height)
{
	const struct css_length *sizes;
	float natural_width;
	float natural_height;
	float scale;
	float scale_height;
	int width_auto;
	int height_auto;
	int no_ratio;

	/* A vector picture with a side of zero of its own has no tile. */
	if (!gradient &&
	    image->vector &&
	    image->has_natural &&
	    (image->natural_width == 0 || image->natural_height == 0)) {
		*width = 0;
		*height = 0;
		return;
	}

	/* The image's own size (its resolution and the zoom change what a CSS pixel of it is). */
	scale = box->style->zoom_eff > 0.0f ? box->style->zoom_eff : 1.0f;
	if (gradient)
		scale = 1.0f;
	else if (layer->density > 0.0f)
		scale /= layer->density;
	natural_width = (float)image->width * LAYOUT_UNIT * scale;
	natural_height = (float)image->height * LAYOUT_UNIT * scale;

	/* A vector picture with only a viewBox ratio has no intrinsic dimensions, only that ratio. */
	if (image->vector && image->view_ratio > 0.0f) {
		natural_width = image->view_ratio;
		natural_height = 1.0f;
	} else if (image->vector && img_natural_width(image) > 0 && img_natural_height(image) > 0) {
		/* A vector picture drawn smaller than its natural size is placed at that size (it is drawn again at the tile's). */
		natural_width = (float)img_natural_width(image) * LAYOUT_UNIT * scale;
		natural_height = (float)img_natural_height(image) * LAYOUT_UNIT * scale;
	}

	/* contain: the largest size that fits; cover: the smallest that covers. */
	if (layer->size_keyword != CSS_BACKGROUND_SIZE_LENGTHS) {
		if (image->vector && image->no_ratio) {
			*width = area->width;
			*height = area->height;
			return;
		}
		scale = (float)area->width / natural_width;
		scale_height = (float)area->height / natural_height;
		if (layer->size_keyword == CSS_BACKGROUND_SIZE_CONTAIN && scale_height < scale)
			scale = scale_height;
		if (layer->size_keyword == CSS_BACKGROUND_SIZE_COVER && scale_height > scale)
			scale = scale_height;
		*width = (layout_unit)(natural_width * scale + 0.5f);
		*height = (layout_unit)(natural_height * scale + 0.5f);
		return;
	}

	/* Each side given, or auto. */
	sizes = layer->size;
	width_auto = sizes[0].unit != CSS_UNIT_PX && !css_length_relative(&sizes[0]);
	height_auto = sizes[1].unit != CSS_UNIT_PX && !css_length_relative(&sizes[1]);
	if (width_auto && height_auto && image->vector && image->view_ratio > 0.0f) {
		scale = (float)area->width / natural_width;
		scale_height = (float)area->height / natural_height;
		if (scale_height < scale)
			scale = scale_height;
		*width = (layout_unit)(natural_width * scale + 0.5f);
		*height = (layout_unit)(natural_height * scale + 0.5f);
		return;
	}
	*width = (layout_unit)natural_width;
	*height = (layout_unit)natural_height;

	/* A vector picture with no ratio takes from the area each side it has none of its own for. */
	no_ratio = image->vector && image->no_ratio;
	if (no_ratio && (image->missing_sides & IMG_NO_WIDTH) != 0)
		*width = area->width;
	if (no_ratio && (image->missing_sides & IMG_NO_HEIGHT) != 0)
		*height = area->height;
	if (!width_auto)
		*width = list_background_length(&sizes[0], area->width);
	if (!height_auto)
		*height = list_background_length(&sizes[1], area->height);

	/* A calculation can make a side negative: it is held at zero. */
	if (*width < 0)
		*width = 0;
	if (*height < 0)
		*height = 0;

	/* An auto side follows the other through the ratio, when there is one. */
	if (width_auto && !height_auto && !no_ratio)
		*width = (layout_unit)((float)*height * natural_width / natural_height);
	if (height_auto && !width_auto && !no_ratio)
		*height = (layout_unit)((float)*width * natural_height / natural_width);
}

/* Resolves a length of the background against a length of its area (a percentage of it, or pixels). */
static layout_unit
list_background_length(
	const struct css_length *length,
	layout_unit whole)
{
	layout_unit value;

	/* A percentage of the whole, with the pixels a calculation adds to it. */
	if (length->unit == CSS_UNIT_PERCENT) {
		value = (layout_unit)((float)whole * length->value / 100.0f) + layout_from_px(length->offset);
		return value;
	}

	/* A calculation whose percentages are measured here. */
	if (css_length_relative(length))
		return layout_length_percent(whole, length);

	/* Pixels. */
	value = layout_from_px(length->value);
	return value;
}

/* Resolves one axis of background-position: a percentage of the room the tile leaves, or pixels. */
static layout_unit
list_background_offset(
	const struct css_length *position,
	layout_unit room)
{
	layout_unit offset;

	/* A percentage of the room (which is negative for a tile larger than its area). */
	if (position->unit == CSS_UNIT_PERCENT) {
		offset = (layout_unit)((float)room * position->value / 100.0f) + layout_from_px(position->offset);
		return offset;
	}

	/* A kept calculation, measured against the room. */
	if (css_length_relative(position)) {
		offset = layout_from_px(css_length_at(position, layout_to_px(room)));
		return offset;
	}

	/* Pixels from the area's edge. */
	offset = layout_from_px(position->value);
	return offset;
}

/* Starts a clip to a rectangle (the items until its end are drawn inside it). */
static void
list_clip_rect(
	struct list_walk *walk,
	const struct list_area *area)
{
	struct paint_item item;
	int error;

	/* Nothing to add after an error. */
	if (walk->error != 0)
		return;

	/* The rectangle. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_CLIP;
	item.x = area->x;
	item.y = area->y;
	item.width = area->width;
	item.height = area->height;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Adds a filled rectangle. */
static void
list_rect(
	struct list_walk *walk,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	uint32_t color)
{
	struct paint_item item;
	int error;

	/* Nothing to add after an error, for an empty rectangle, or for a transparent color. */
	if (walk->error != 0)
		return;
	if (width <= 0 || height <= 0)
		return;
	if ((color >> 24) == 0)
		return;

	/* The item. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = x;
	item.y = y;
	item.width = width;
	item.height = height;
	item.color = color;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Adds the backdrop filter of a box: its border box, with the filter functions. */
static void
list_backdrop(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *ancestor;

	/* Inside a backdrop root the backdrop is only what the root painted: none is drawn before this box here. */
	for (ancestor = layout_above(box); ancestor != NULL && ancestor->parent != NULL; ancestor = layout_above(ancestor)) {
		if (ancestor->style->backdrop_filter_count != 0 || ancestor->style->filter_count != 0 ||
		    ancestor->style->opacity < 1.0f || ancestor->style->mix_blend_mode != 0 ||
		    ancestor->style->clip_url != NULL || ancestor->style->clip_shape != NULL ||
		    ancestor->style->clip_rect != 0 ||
		    (ancestor->style->will_change_contains & CSS_WILL_CHANGE_BACKDROP) != 0 || ancestor->style->view_transition_name != NULL)
			return;
	}
	list_filter_items(walk, box, box->style->backdrop_filters, box->style->backdrop_filter_count, PAINT_BACKDROP);
}

/*
 * Gives the groups of the boxes whose transforms alone changed since a list
 * was painted (the boxes took them in the tree it was painted of, which
 * stands, and none of them moved) the maps of their transforms now, and
 * grows the groups around them to cover where they draw now, as
 * list_group_fit would have when they ended.  Each box must turn what it
 * holds now and have done so when the list was painted (it has a group of
 * its own), no box above it scales what is painted inside it (a scale goes
 * through the maps of the groups inside), and its vector pictures must be
 * drawn at the step its map now asks for.  A list with runs is looked
 * through where its runs hold groups only; the items changed are noted in
 * edits.  Reports 0, EAGAIN when a box cannot be given its map so (the
 * items may be changed then: the list is painted again), or ENOMEM.
 */
int
paint_list_remap(
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *const *boxes,
	size_t count,
	struct wb_vector *edits)
{
	struct layout_paint_map *maps;
	size_t *found;
	int error;

	/* Not while a view transition is shown (its items are scaled to its images). */
	if (count == 0 || (list->pin_flags & PAINT_PIN_TRANSITION) != 0U)
		return EAGAIN;

	/* The map of each box, and how many groups it was given to. */
	maps = calloc(count, sizeof(*maps));
	found = calloc(count, sizeof(*found));
	if (maps == NULL || found == NULL)
		error = ENOMEM;
	else
		error = list_remap_boxes(list, tree, boxes, maps, count, found, edits);
	free(maps);
	free(found);
	if (error != 0)
		return error;

	/* Succeeded: the groups have the maps. */
	return 0;
}

/* Finds the map of each box and gives it to the groups of the box (paint_list_remap, with room for the maps and for the groups found of each box). */
static int
list_remap_boxes(
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *const *boxes,
	struct layout_paint_map *maps,
	size_t count,
	size_t *found,
	struct wb_vector *edits)
{
	const struct layout_box *up;
	const struct paint_span *span;
	layout_unit x;
	layout_unit y;
	size_t run;
	size_t box;
	float scale_x;
	float scale_y;
	int error;

	/* Each box turns what it holds now, under no box that scales it. */
	for (box = 0; box < count; box++) {
		if (!layout_paint_map(boxes[box], &maps[box]) || layout_paint_map_plain(boxes[box], &maps[box]))
			return EAGAIN;
		for (up = layout_above(boxes[box]); up != NULL; up = layout_above(up)) {
			if (layout_paint_scale(up, &scale_x, &scale_y, &x, &y))
				return EAGAIN;
		}
		found[box] = 0;
	}

	/* The groups of the whole list, or those of its runs that hold any. */
	if (list->spans == NULL) {
		error = list_remap_run(list, tree, 0, list->items.count, boxes, maps, count, found, edits);
		if (error != 0)
			return error;
	}
	for (run = 0; list->spans != NULL && run < list->span_count; run++) {
		span = &list->spans[run];
		if (!span->grouped)
			continue;
		error = list_remap_run(list, tree, span->first, span->end, boxes, maps, count, found, edits);
		if (error != 0)
			return error;
	}

	/* Every box had a group of its own in the list. */
	for (box = 0; box < count; box++) {
		if (found[box] == 0)
			return EAGAIN;
	}

	/* Succeeded: the groups have the maps. */
	return 0;
}

/*
 * Gives the groups of a list from first to end, where every group that
 * begins ends, the maps of the boxes that turn them (paint_list_remap),
 * and counts in found those of each box.  Reports 0, EAGAIN or ENOMEM.
 */
static int
list_remap_run(
	struct paint_list *list,
	const struct layout_tree *tree,
	size_t first,
	size_t end,
	const struct layout_box *const *boxes,
	const struct layout_paint_map *maps,
	size_t count,
	size_t *found,
	struct wb_vector *edits)
{
	size_t open[PAINT_REMAP_DEPTH];
	unsigned char grown[PAINT_REMAP_DEPTH];
	struct paint_item *items;
	struct paint_item *item;
	struct paint_item *parent;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit right;
	layout_unit bottom;
	layout_unit moved;
	size_t depth;
	size_t inside;
	size_t index;
	size_t box;
	float magnify;
	int error;

	/* The maps of their groups, and each group that ends around one grown to cover where the one inside draws now. */
	items = list->items.items;
	depth = 0;
	for (index = first; index < end; index++) {
		item = &items[index];
		if (item->kind == PAINT_GROUP) {
			if (depth == PAINT_REMAP_DEPTH)
				return EAGAIN;
			grown[depth] = 0;
			if (item->transformed && item->turned_by != NULL) {
				for (box = 0; box < count; box++) {
					if (item->turned_by != boxes[box])
						continue;

					/* Inside a group with a filter's program, what it draws moves the program's reference box: the list is painted again. */
					for (inside = 0; inside < depth; inside++) {
						if (paint_filters_programmed(items[open[inside]].filters, items[open[inside]].filter_count))
							return EAGAIN;
					}

					/* Its vector pictures were drawn for the size of another step: the list is painted again. */
					magnify = list_magnify(boxes[box]);
					if (magnify != item->magnify)
						return EAGAIN;

					/* The box's point is where the tree has it now: taken back to the list's place by what its pin moved. */
					error = list_pin_moved(list, tree, item->pin, &moved);
					if (error != 0)
						return error;
					list_group_map(item, &maps[box]);
					item->map_y -= moved;
					error = paint_edit_add(edits, index, index + 1U, 0);
					if (error != 0)
						return error;
					found[box]++;
					grown[depth] = 1;
					break;
				}
			}
			open[depth++] = index;
			continue;
		}
		if (item->kind != PAINT_GROUP_END || depth == 0)
			continue;

		/* A group that ends: where it draws now, covered by the one around it when it changed. */
		depth--;
		if (!grown[depth] || depth == 0)
			continue;
		item = &items[open[depth]];
		x = item->x;
		y = item->y;
		width = item->width;
		height = item->height;
		if (item->transformed)
			list_group_turned_bounds(item, &x, &y, &width, &height);
		if (width <= 0 || height <= 0)
			continue;
		parent = &items[open[depth - 1]];
		right = parent->x + parent->width;
		bottom = parent->y + parent->height;
		if (x >= parent->x && y >= parent->y && x + width <= right && y + height <= bottom)
			continue;
		if (x + width > right)
			right = x + width;
		if (y + height > bottom)
			bottom = y + height;
		/* A filter program's lengths stay where they are when its group's corner moves. */
		if (x < parent->x) {
			parent->filter_x += parent->x - x;
			parent->x = x;
		}
		if (y < parent->y) {
			parent->filter_y += parent->y - y;
			parent->y = y;
		}
		parent->width = right - parent->x;
		parent->height = bottom - parent->y;
		error = paint_edit_add(edits, open[depth - 1], open[depth - 1] + 1U, 0);
		if (error != 0)
			return error;
		grown[depth - 1] = 1;
	}

	/* Succeeded: the groups have the maps. */
	return 0;
}

/* Gives a transformed group the map of its box, about the box's origin. */
static void
list_group_map(
	struct paint_item *group,
	const struct layout_paint_map *map)
{
	group->map[0] = map->a;
	group->map[1] = map->b;
	group->map[2] = map->c;
	group->map[3] = map->d;
	group->map[4] = map->e;
	group->map[5] = map->f;
	group->map[6] = map->g;
	group->map[7] = map->h;
	group->map_x = map->origin_x;
	group->map_y = map->origin_y;
}

/*
 * Puts a scale around a transformed group's map: the map then takes what is in the scaled group to where the scale puts
 * what the map drew.  Its point is scaled by the caller.
 */
static void
list_group_map_scale(
	struct paint_item *group,
	float scale_x,
	float scale_y)
{
	group->map[1] = group->map[1] * scale_y / scale_x;
	group->map[2] = group->map[2] * scale_x / scale_y;
	group->map[4] *= scale_x;
	group->map[5] *= scale_y;
	group->map[6] /= scale_x;
	group->map[7] /= scale_y;
}

/* Gives the bounds of where a group that turns what it holds draws its rectangle. */
static void
list_group_turned_bounds(
	const struct paint_item *group,
	layout_unit *x,
	layout_unit *y,
	layout_unit *width,
	layout_unit *height)
{
	float corner_x[4];
	float corner_y[4];
	float left;
	float top;
	float right;
	float bottom;
	float dx;
	float dy;
	float mapped_x;
	float mapped_y;
	float weight;
	int divides;
	int index;

	divides = paint_map_divides(group->map);
	corner_x[0] = (float)group->x;
	corner_y[0] = (float)group->y;
	corner_x[1] = (float)(group->x + group->width);
	corner_y[1] = (float)group->y;
	corner_x[2] = (float)group->x;
	corner_y[2] = (float)(group->y + group->height);
	corner_x[3] = (float)(group->x + group->width);
	corner_y[3] = (float)(group->y + group->height);
	left = 0.0f;
	top = 0.0f;
	right = 0.0f;
	bottom = 0.0f;
	for (index = 0; index < 4; index++) {
		dx = corner_x[index] - (float)group->map_x;
		dy = corner_y[index] - (float)group->map_y;
		if (divides) {
			/* A corner behind the viewer is held at the nearest depth drawn. */
			weight = 1.0f + group->map[6] * dx + group->map[7] * dy;
			if (weight < LAYOUT_MAP_NEAR)
				weight = LAYOUT_MAP_NEAR;
			mapped_x = (float)group->map_x + (group->map[0] * dx + group->map[2] * dy + group->map[4]) / weight;
			mapped_y = (float)group->map_y + (group->map[1] * dx + group->map[3] * dy + group->map[5]) / weight;
		} else {
			mapped_x = (float)group->map_x + group->map[0] * dx + group->map[2] * dy;
			mapped_y = (float)group->map_y + group->map[1] * dx + group->map[3] * dy;
		}
		if (index == 0 || mapped_x < left)
			left = mapped_x;
		if (index == 0 || mapped_x > right)
			right = mapped_x;
		if (index == 0 || mapped_y < top)
			top = mapped_y;
		if (index == 0 || mapped_y > bottom)
			bottom = mapped_y;
	}
	*x = layout_from_units(floorf(left));
	*y = layout_from_units(floorf(top));
	*width = layout_from_units(ceilf(right)) - *x;
	*height = layout_from_units(ceilf(bottom)) - *y;
}

/*
 * Grows a group's rectangle (the box's border box) to cover the items in it (from start to end, not counted), so that what is
 * painted outside the box is not cut away.  An empty rectangle covers nothing: its corner does not count, and the group is
 * just as large as the items (0 by 0 where it holds none).
 */
static void
list_group_fit(
	struct list_walk *walk,
	size_t start,
	size_t end)
{
	struct paint_item *item;
	layout_unit left;
	layout_unit top;
	layout_unit right;
	layout_unit bottom;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit size;
	layout_unit pad;
	size_t index;
	int empty;

	if (walk->error != 0 || start >= walk->list->items.count)
		return;
	item = wb_vector_at(&walk->list->items, start);
	if (item->kind != PAINT_GROUP)
		return;
	left = item->x;
	top = item->y;
	right = item->x + item->width;
	bottom = item->y + item->height;

	/* Whether nothing is covered yet. */
	empty = 0;
	if (item->width <= 0 || item->height <= 0) {
		right = left;
		bottom = top;
		empty = 1;
	}

	/* Each item inside. */
	for (index = start + 1; index < end && index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);
		if (item->kind == PAINT_CLIP || item->kind == PAINT_UNCLIP || item->kind == PAINT_GROUP_END)
			continue;
		x = item->x;
		y = item->y;
		width = item->width;
		height = item->height;

		/* A group inside that turns what it holds covers the bounds of where its rectangle is drawn. */
		if (item->kind == PAINT_GROUP && item->transformed)
			list_group_turned_bounds(item, &x, &y, &width, &height);
		if (item->kind == PAINT_TEXT) {
			size = layout_from_px(item->font.size);
			if (item->reach > item->font.size)
				size = layout_from_px(item->reach);

			/* An outline reaches half its width beyond the ink. */
			pad = layout_from_px((float)item->font.stroke / 512.0f);
			if (item->vertical) {
				x -= 2 * size + pad;
				y -= item->width + size + pad;
				width = 4 * size + 2 * pad;
				height = 2 * item->width + 2 * size + 2 * pad;
			} else {
				x -= size + pad;
				y -= 2 * size + pad;
				width = item->width + 2 * size + 2 * pad;
				height = 3 * size + 2 * pad;
			}
		}
		if (width <= 0 || height <= 0)
			continue;
		if (empty || x < left)
			left = x;
		if (empty || y < top)
			top = y;
		if (empty || x + width > right)
			right = x + width;
		if (empty || y + height > bottom)
			bottom = y + height;
		empty = 0;
	}
	item = wb_vector_at(&walk->list->items, start);
	item->x = left;
	item->y = top;
	item->width = right - left;
	item->height = bottom - top;
}

/*
 * Ends the filter group of a box (NULL: a blur group of its own) at start: it
 * is fitted to what it holds, and each url() of the box's filter is made into
 * its program.  opacity is what its picture is drawn with: a group that does
 * nothing else, whose items do not cover one another, is drawn as its items, each
 * faded by it, and takes no picture.  layered tells that the loop over the
 * layers ends it (the scales of the boxes around it are applied to its items);
 * placed is the box where its border box was painted (NULL: a box of a line has
 * none of its own).
 */
static void
list_group_end(
	struct list_walk *walk,
	size_t start,
	const struct layout_box *box,
	const struct layout_box *placed,
	int layered,
	float opacity)
{
	struct paint_item *group;
	struct paint_item item;
	int programmed;
	int draws;
	int apart;
	int url;
	int error;

	if (walk->error != 0)
		return;
	list_group_fit(walk, start, walk->list->items.count);

	/* The lengths of the box's own filter are scaled as what it draws is. */
	list_group_lengths(walk, start, box, layered);
	if (walk->error != 0)
		return;

	/* A url()'s program is made now that what its box draws is known. */
	programmed = 0;
	url = box != NULL && list_filter_url(box);
	if (url)
		programmed = list_filter_programs(walk, start, box, placed, layered);
	if (walk->error != 0)
		return;

	/* What the program names may change with no box of the list changing: the list is painted again whole. */
	if (programmed)
		walk->url_clips = 1;

	/* The opacity: the picture's, or each item's when no picture is needed. */
	if (opacity < 1.0f) {
		group = wb_vector_at(&walk->list->items, start);
		draws = paint_group_draws(group);
		apart = draws || list_fade_apart(walk, start);
		if (apart) {
			group->faded = 1;
			group->fade = opacity;
		} else {
			list_fade(walk, start + 1U, opacity);
		}
	}
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_GROUP_END;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/*
 * Gives a box's own filter group the lengths of its blurs and shadows under the scales its items are painted under
 * (layered as list_filter_scale has it).  They are made anew from the style's values: a group opened by the loop over
 * the layers was already scaled once by the boxes around it.
 */
static void
list_group_lengths(
	struct list_walk *walk,
	size_t start,
	const struct layout_box *box,
	int layered)
{
	const struct css_filter *styled;
	struct css_filter *filters;
	struct paint_item *group;
	float scale[2];
	float offset[2];
	int grouped;
	int lengths;
	int index;

	/* Only a group a box's filter made, with a length in it. */
	if (box == NULL)
		return;
	grouped = list_filter_grouped(box);
	if (!grouped)
		return;
	group = wb_vector_at(&walk->list->items, start);
	if (group->filter_count != box->style->filter_count)
		return;
	lengths = list_filter_lengths(box->style->filters, box->style->filter_count);
	if (!lengths)
		return;

	/* The scales it is painted under; without one, or with one that takes a side to nothing, the lengths stay. */
	list_filter_scale(box, layered, scale, offset);
	if (!(scale[0] > 0.0f) || !(scale[1] > 0.0f))
		return;
	if (scale[0] == 1.0f && scale[1] == 1.0f)
		return;

	/* The group's list may be another's too: the lengths are written to a copy. */
	filters = list_filters_copy(&walk->list->arena, group->filters, group->filter_count);
	if (filters == NULL) {
		walk->error = ENOMEM;
		return;
	}
	for (index = 0; index < group->filter_count; index++) {
		styled = &box->style->filters[index];
		filters[index].amount = styled->amount;
		filters[index].dx = styled->dx;
		filters[index].dy = styled->dy;
		filters[index].blur = styled->blur;
		list_filter_stretch(&filters[index], scale[0], scale[1]);
	}
	group->filters = filters;
}

/* Tells whether a box's filter has a url() and makes a group of its painting. */
static int
list_filter_url(
	const struct layout_box *box)
{
	int grouped;
	int index;

	grouped = list_filter_grouped(box);
	if (!grouped)
		return 0;
	for (index = 0; index < box->style->filter_count; index++) {
		if (box->style->filters[index].kind == CSS_FILTER_URL && box->style->filters[index].url != NULL)
			return 1;
	}
	return 0;
}

/*
 * Gives each url() of the filter of a box's group (whose PAINT_GROUP is at
 * start, the group being the rest of the list) its program, for the reference
 * box the box's border box and what the group draws make (CSS Filter Effects 1,
 * and as Chromium takes it).  The programs' lengths are in the pixels the items
 * are in, from the border box's top left.  Reports whether a filter got one.
 */
static int
list_filter_programs(
	struct list_walk *walk,
	size_t start,
	const struct layout_box *box,
	const struct layout_box *placed,
	int layered)
{
	const struct layout_tree *tree;
	const struct layout_box *owner;
	const struct css_filter *styled;
	struct svg_filter_program *program;
	struct svg_filter_program *own;
	struct css_filter *filters;
	struct paint_item *group;
	layout_unit bounds[4];
	layout_unit width;
	layout_unit height;
	float scale[2];
	float offset[2];
	float origin_x;
	float origin_y;
	float reference[4];
	float view[2];
	float unit;
	int found;
	int programmed;
	int index;
	int error;

	/* The element the url() is named from (a generated box has no node of its own) and the tree that finds it. */
	owner = box;
	while (owner != NULL && owner->node == NULL)
		owner = owner->parent;
	tree = walk->source != NULL ? walk->source : walk->tree;
	if (tree == NULL || tree->filter_lookup == NULL || owner == NULL || owner->node->type != DOM_ELEMENT)
		return 0;

	/* The scales the items are painted under; one that takes a side to nothing draws nothing. */
	list_filter_scale(box, layered, scale, offset);
	if (!(scale[0] > 0.0f) || !(scale[1] > 0.0f))
		return 0;

	/* What the group draws, and the boxes of no opacity in it, which count though they draw nothing. */
	found = list_filter_bounds(walk, start, bounds);
	list_filter_unpainted(box, scale, offset, bounds, &found, 0);

	/* The border box, painted where the scales put it; without one, what is drawn is all there is. */
	if (placed != NULL) {
		width = placed->border[CSS_LEFT] + placed->padding[CSS_LEFT] + placed->width + placed->padding[CSS_RIGHT] + placed->border[CSS_RIGHT];
		height = placed->border[CSS_TOP] + placed->padding[CSS_TOP] + placed->height + placed->padding[CSS_BOTTOM] + placed->border[CSS_BOTTOM];
		origin_x = scale[0] * (float)placed->x + offset[0];
		origin_y = scale[1] * (float)placed->y + offset[1];
		list_filter_cover(bounds, &found, (layout_unit)origin_x, (layout_unit)origin_y,
		    (layout_unit)(origin_x + scale[0] * (float)width), (layout_unit)(origin_y + scale[1] * (float)height));
	} else {
		if (!found)
			return 0;
		origin_x = (float)bounds[0];
		origin_y = (float)bounds[1];
		width = (layout_unit)((float)(bounds[2] - bounds[0]) / scale[0]);
		height = (layout_unit)((float)(bounds[3] - bounds[1]) / scale[1]);
	}
	if (!found) {
		bounds[0] = (layout_unit)origin_x;
		bounds[1] = (layout_unit)origin_y;
		bounds[2] = bounds[0];
		bounds[3] = bounds[1];
	}

	/* The reference box from the border box's top left, and its size, in layout pixels before the scales. */
	unit = (float)LAYOUT_UNIT;
	reference[0] = ((float)bounds[0] - origin_x) / scale[0] / unit;
	reference[1] = ((float)bounds[1] - origin_y) / scale[1] / unit;
	reference[2] = (float)(bounds[2] - bounds[0]) / scale[0] / unit;
	reference[3] = (float)(bounds[3] - bounds[1]) / scale[1] / unit;
	view[0] = (float)width / unit;
	view[1] = (float)height / unit;

	/* The group's filters are the list's copy, in the same order as the style's. */
	group = wb_vector_at(&walk->list->items, start);
	if (group->filter_count != box->style->filter_count)
		return 0;
	filters = list_filters_copy(&walk->list->arena, group->filters, group->filter_count);
	if (filters == NULL) {
		walk->error = ENOMEM;
		return 0;
	}

	/* Each url()'s program, moved into the list's arena. */
	programmed = 0;
	for (index = 0; index < box->style->filter_count; index++) {
		styled = &box->style->filters[index];
		if (styled->kind != CSS_FILTER_URL || styled->url == NULL)
			continue;
		error = tree->filter_lookup(tree->image_context, (const struct dom_element *)owner->node, styled->url, reference, view,
		    box->style->zoom_eff, scale[0], scale[1], &program);
		if (error != 0) {
			walk->error = error;
			return 0;
		}
		if (program == NULL)
			continue;
		own = wb_arena_alloc(&walk->list->arena, program->bytes);
		if (own == NULL) {
			free(program);
			walk->error = ENOMEM;
			return 0;
		}
		memcpy(own, program, program->bytes);
		free(program);
		list_program_grow(own, group, origin_x, origin_y);
		filters[index].program = own;
		programmed = 1;
	}
	if (!programmed)
		return 0;

	/* The group has the programs and where their lengths are from. */
	group->filters = filters;
	group->filter_x = (layout_unit)origin_x - group->x;
	group->filter_y = (layout_unit)origin_y - group->y;
	return 1;
}

/*
 * The rectangle around what the group at start draws (left, top, right,
 * bottom): the items in it cut by the clips in it, a text by its line's ascent
 * and descent over its advance, a group that turns what it holds by where its
 * rectangle is drawn.  Items of no color and masks draw nothing.  Reports
 * whether anything is drawn.
 */
static int
list_filter_bounds(
	struct list_walk *walk,
	size_t start,
	layout_unit bounds[4])
{
	layout_unit clips[PAINT_CLIP_DEPTH + 1][4];
	const struct paint_item *item;
	struct text_metrics metrics;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit right;
	layout_unit bottom;
	layout_unit reach;
	size_t index;
	int depth;
	int deeper;
	int found;

	/* Nothing cut yet. */
	clips[0][0] = INT32_MIN;
	clips[0][1] = INT32_MIN;
	clips[0][2] = INT32_MAX;
	clips[0][3] = INT32_MAX;
	depth = 0;
	deeper = 0;
	found = 0;
	bounds[0] = 0;
	bounds[1] = 0;
	bounds[2] = 0;
	bounds[3] = 0;
	for (index = start + 1U; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);

		/* A clip inside cuts what comes until its end (on the axes it closes). */
		if (item->kind == PAINT_CLIP) {
			if (depth == PAINT_CLIP_DEPTH) {
				deeper++;
				continue;
			}
			memcpy(clips[depth + 1], clips[depth], sizeof(clips[0]));
			depth++;
			if ((item->open & PAINT_CLIP_OPEN_X) == 0U) {
				if (item->x > clips[depth][0])
					clips[depth][0] = item->x;
				if (item->x + item->width < clips[depth][2])
					clips[depth][2] = item->x + item->width;
			}
			if ((item->open & PAINT_CLIP_OPEN_Y) == 0U) {
				if (item->y > clips[depth][1])
					clips[depth][1] = item->y;
				if (item->y + item->height < clips[depth][3])
					clips[depth][3] = item->y + item->height;
			}
			continue;
		}
		if (item->kind == PAINT_UNCLIP) {
			if (deeper > 0)
				deeper--;
			else if (depth > 0)
				depth--;
			continue;
		}

		/* Ends, masks and what has no color of its own to draw. */
		if (item->kind == PAINT_GROUP_END || item->kind == PAINT_BACKDROP || item->masking)
			continue;
		if ((item->kind == PAINT_RECT || item->kind == PAINT_TEXT || item->kind == PAINT_IMAGE || item->kind == PAINT_VIDEO) &&
		    (item->color >> 24) == 0U)
			continue;
		x = item->x;
		y = item->y;
		width = item->width;
		height = item->height;

		/* A group's items are measured one by one, but one that turns what it holds by where its rectangle is drawn. */
		if (item->kind == PAINT_GROUP) {
			if (!item->transformed)
				continue;
			list_group_turned_bounds(item, &x, &y, &width, &height);
			index = paint_group_end(walk->list, index, walk->list->items.count);
		}

		/* A text's line box around its advance, from its baseline. */
		if (item->kind == PAINT_TEXT) {
			if (text_font_metrics(walk->text, &item->font, &metrics) != 0)
				continue;
			if (item->vertical) {
				reach = layout_from_px((float)(metrics.ascent > metrics.descent ? metrics.ascent : metrics.descent));
				if (item->vertical == 2)
					y -= item->width;
				x -= reach;
				height = item->width;
				width = 2 * reach;
			} else {
				y -= layout_from_px((float)metrics.ascent);
				height = layout_from_px((float)(metrics.ascent + metrics.descent));
			}
		}
		if (width <= 0 || height <= 0)
			continue;

		/* Cut by the clips it is in. */
		right = x + width;
		bottom = y + height;
		if (x < clips[depth][0])
			x = clips[depth][0];
		if (y < clips[depth][1])
			y = clips[depth][1];
		if (right > clips[depth][2])
			right = clips[depth][2];
		if (bottom > clips[depth][3])
			bottom = clips[depth][3];
		if (right <= x || bottom <= y)
			continue;
		list_filter_cover(bounds, &found, x, y, right, bottom);
	}

	/* Succeeded: whether there is anything. */
	return found;
}

/* The border boxes of the boxes of no opacity under a box, which paint nothing but are part of its reference box. */
static void
list_filter_unpainted(
	const struct layout_box *box,
	const float scale[2],
	const float offset[2],
	layout_unit bounds[4],
	int *found,
	int depth)
{
	const struct layout_box *child;
	layout_unit width;
	layout_unit height;
	float left;
	float top;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->opacity > LIST_OPACITY_NONE) {
			list_filter_unpainted(child, scale, offset, bounds, found, depth + 1);
			continue;
		}

		/* A block has a place of its own; a box of a line does not. */
		if ((child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK) || child->style->visibility == LIST_VISIBILITY_HIDDEN)
			continue;
		width = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
		height = child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
		if (width <= 0 || height <= 0)
			continue;
		left = scale[0] * (float)child->x + offset[0];
		top = scale[1] * (float)child->y + offset[1];
		list_filter_cover(bounds, found, (layout_unit)left, (layout_unit)top, (layout_unit)(left + scale[0] * (float)width),
		    (layout_unit)(top + scale[1] * (float)height));
	}
}

/* Grows bounds (left, top, right, bottom; found once they hold something) to cover a rectangle. */
static void
list_filter_cover(
	layout_unit bounds[4],
	int *found,
	layout_unit left,
	layout_unit top,
	layout_unit right,
	layout_unit bottom)
{
	if (right <= left || bottom <= top)
		return;
	if (!*found || left < bounds[0])
		bounds[0] = left;
	if (!*found || top < bounds[1])
		bounds[1] = top;
	if (!*found || right > bounds[2])
		bounds[2] = right;
	if (!*found || bottom > bounds[3])
		bounds[3] = bottom;
	*found = 1;
}

/*
 * The scales (p' = scale p + offset, in layout units) the items of a box's
 * group are painted under: its own, and for a group the loop over the layers
 * made (layered), those of the boxes around it, the nearest first, as
 * list_layer_scale applies them.
 */
static void
list_filter_scale(
	const struct layout_box *box,
	int layered,
	float scale[2],
	float offset[2])
{
	const struct layout_box *up;
	layout_unit origin_x;
	layout_unit origin_y;
	float scale_x;
	float scale_y;

	scale[0] = 1.0f;
	scale[1] = 1.0f;
	offset[0] = 0.0f;
	offset[1] = 0.0f;
	for (up = box; up != NULL; up = layered ? layout_map_above(up) : NULL) {
		if (!layout_paint_scale(up, &scale_x, &scale_y, &origin_x, &origin_y))
			continue;
		scale[0] *= scale_x;
		scale[1] *= scale_y;
		offset[0] = (float)origin_x + (offset[0] - (float)origin_x) * scale_x;
		offset[1] = (float)origin_y + (offset[1] - (float)origin_y) * scale_y;
	}
}

/*
 * Sets how far a program's result may spread past its group's rectangle, on
 * each side the further of how far it reads (no further than its region is
 * wide or tall) and how far its region stands past the rectangle (origin: the
 * border box's top left, in layout units).
 */
static void
list_program_grow(
	struct svg_filter_program *program,
	const struct paint_item *group,
	float origin_x,
	float origin_y)
{
	int box[4];
	float beyond[4];
	float unit;
	float grow;
	float span;
	int side;

	svg_filter_program_region_box(program, box);
	unit = (float)LAYOUT_UNIT;
	beyond[0] = ((float)group->x - origin_x) / unit - (float)box[0];
	beyond[1] = ((float)group->y - origin_y) / unit - (float)box[1];
	beyond[2] = (float)box[2] - ((float)(group->x + group->width) - origin_x) / unit;
	beyond[3] = (float)box[3] - ((float)(group->y + group->height) - origin_y) / unit;
	for (side = 0; side < 4; side++) {
		/* Nothing outside the region is read, so a longer reach than the region is wide or tall spreads nothing. */
		span = (float)(box[2 + (side & 1)] - box[side & 1]);
		grow = program->reach[side] < span ? program->reach[side] : span;
		if (beyond[side] > grow)
			grow = beyond[side];

		/* Not a number and negative ones spread nothing; a huge one is cut. */
		if (!(grow > 0.0f))
			grow = 0.0f;
		if (grow > SVG_FILTER_GROW_MAX)
			grow = SVG_FILTER_GROW_MAX;
		program->grow[side] = grow;
	}
	svg_filter_program_seal(program);
}

/* Tells whether a filter list has a function with a length, which a scale stretches: blur() or drop-shadow(). */
static int
list_filter_lengths(
	const struct css_filter *filters,
	int count)
{
	int index;

	/* Only those two hold lengths. */
	for (index = 0; index < count; index++) {
		if (filters[index].kind == CSS_FILTER_BLUR || filters[index].kind == CSS_FILTER_DROP_SHADOW)
			return 1;
	}

	/* None does. */
	return 0;
}

/*
 * Stretches the lengths of one filter function by a scale: a drop-shadow's offsets each along its axis, and a blur
 * radius, which is one for both axes, by their geometric mean (the same whether the scales are applied at once or one
 * after another).
 */
static void
list_filter_stretch(
	struct css_filter *filter,
	float scale_x,
	float scale_y)
{
	float mean;

	/* The other functions' amounts are ratios and angles, which a scale leaves. */
	mean = sqrtf(fabsf(scale_x * scale_y));
	switch (filter->kind) {
	case CSS_FILTER_BLUR:
		filter->amount *= mean;
		break;
	case CSS_FILTER_DROP_SHADOW:
		filter->dx *= scale_x;
		filter->dy *= scale_y;
		filter->blur *= mean;
		break;
	default:
		break;
	}
}

/*
 * Scales a group's or a backdrop's filters with what they filter: the lengths of its blurs and shadows and its url()s'
 * programs, in new copies in an arena; 0 or ENOMEM.
 */
static int
list_item_filters_scale(
	struct wb_arena *arena,
	struct paint_item *item,
	float scale_x,
	float scale_y)
{
	struct svg_filter_program *scaled;
	struct svg_filter_program *own;
	struct css_filter *filters;
	int index;

	/* The item's list may be another's too: the lengths are written to a copy. */
	filters = list_filters_copy(arena, item->filters, item->filter_count);
	if (filters == NULL)
		return ENOMEM;

	/* Each function, and the program a url() has. */
	for (index = 0; index < item->filter_count; index++) {
		list_filter_stretch(&filters[index], scale_x, scale_y);
		if (filters[index].program == NULL)
			continue;
		scaled = svg_filter_program_scaled(filters[index].program, scale_x, scale_y);
		if (scaled == NULL)
			return ENOMEM;
		own = wb_arena_alloc(arena, scaled->bytes);
		if (own == NULL) {
			free(scaled);
			return ENOMEM;
		}
		memcpy(own, scaled, scaled->bytes);
		free(scaled);
		filters[index].program = own;
	}
	item->filters = filters;
	item->filter_x = (layout_unit)((float)item->filter_x * scale_x);
	item->filter_y = (layout_unit)((float)item->filter_y * scale_y);

	/* Succeeded: the filters are scaled. */
	return 0;
}

/*
 * Copies a filter list into an arena, its programs too (a list points into
 * nothing of another's arena); NULL without memory.
 */
static struct css_filter *
list_filters_copy(
	struct wb_arena *arena,
	const struct css_filter *filters,
	int count)
{
	struct svg_filter_program *program;
	struct css_filter *copied;
	int index;

	copied = wb_arena_alloc(arena, (size_t)count * sizeof(*copied));
	if (copied == NULL)
		return NULL;
	memcpy(copied, filters, (size_t)count * sizeof(*copied));
	for (index = 0; index < count; index++) {
		if (copied[index].program == NULL)
			continue;
		program = wb_arena_alloc(arena, copied[index].program->bytes);
		if (program == NULL)
			return NULL;
		memcpy(program, copied[index].program, copied[index].program->bytes);
		copied[index].program = program;
	}

	/* Succeeded: the copy. */
	return copied;
}

/*
 * Starts a group that blurs what it holds by a shadow's blur radius (twice the
 * standard deviation, as a box shadow's is), at the item it is drawn around.
 */
static void
list_blur_begin(
	struct list_walk *walk,
	const struct paint_item *inside,
	float blur)
{
	struct css_filter *filter;
	struct paint_item item;
	int error;

	/* The filter is the list's own, in its arena. */
	filter = wb_arena_alloc(&walk->list->arena, sizeof(*filter));
	if (filter == NULL) {
		walk->error = ENOMEM;
		return;
	}
	memset(filter, 0, sizeof(*filter));
	filter->kind = CSS_FILTER_BLUR;
	filter->amount = blur / 2.0f;

	/* The group is fitted to what it holds when it ends (list_group_fit). */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_GROUP;
	item.x = inside->x;
	item.y = inside->y;
	item.filters = filter;
	item.filter_count = 1;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

static void
list_filter_items(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct css_filter *filters,
	int filter_count,
	int kind)
{
	struct css_filter *copied;
	struct paint_item item;
	int index;
	int error;

	if (walk->error != 0)
		return;
	memset(&item, 0, sizeof(item));
	item.kind = kind;
	item.x = box->x;
	item.y = box->y;
	item.width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	item.height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* A box of a line has no place of its own (its line puts it): its group starts empty, and is fitted to what the line paints of it. */
	if (kind == PAINT_GROUP && (box->kind == LAYOUT_INLINE || box->kind == LAYOUT_REPLACED)) {
		item.width = 0;
		item.height = 0;
	}

	/* A group is added even for an empty box: its end is always added, and the group is fitted to what it holds (list_group_fit). */
	if ((item.width <= 0 || item.height <= 0) && kind != PAINT_GROUP)
		return;

	/* The filters are the list's own (a committed list points into no style): copied into its arena, without their references. */
	copied = NULL;
	if (filter_count > 0) {
		copied = wb_arena_alloc(&walk->list->arena, (size_t)filter_count * sizeof(*copied));
		if (copied == NULL) {
			walk->error = ENOMEM;
			return;
		}
		/* A url()'s program is given at the group's end (list_filter_programs). */
		for (index = 0; index < filter_count; index++) {
			copied[index] = filters[index];
			copied[index].url = NULL;
			copied[index].program = NULL;
		}
	}
	item.filters = copied;
	item.filter_count = filter_count;

	/* A backdrop's color is its opacity (a fade scales it): how much of the filtered pixels cover the unfiltered ones. */
	if (kind == PAINT_BACKDROP) {
		struct list_shape shape;

		item.color = 0xff000000U;

		/* It covers the border box's rounded shape. */
		memset(&shape, 0, sizeof(shape));
		if (list_border_shape(box, &shape)) {
			item.rounded = 1;
			memcpy(item.radius, shape.radius, sizeof(item.radius));
		}
	}
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Scales the alpha of the rectangles, text, images and videos added since an index by an opacity. */
static void
list_fade(
	struct list_walk *walk,
	size_t first,
	float opacity)
{
	struct paint_item *item;
	size_t index;
	int draws;

	/* Each rectangle's, text item's, image's and video's alpha (clips keep theirs). */
	for (index = first; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);

		/* A group with a picture fades the picture, not what it holds. */
		if (item->kind == PAINT_GROUP) {
			draws = paint_group_draws(item);
			paint_item_fade(item, opacity);
			if (draws)
				index = paint_group_end(walk->list, index, walk->list->items.count);
			continue;
		}

		/* A frame's videos are drawn by the page too when it is faded (its own items keep their alpha). */
		if (item->kind == PAINT_FRAME)
			item->layer_ok = 0;

		/* A picture's scene is faded as one (the drawing opens a group for it). */
		if (item->kind == PAINT_FRAME && (item->frame & PAINT_FRAME_HELD) != 0U) {
			item->fade = item->faded ? item->fade * opacity : opacity;
			item->faded = 1;
			continue;
		}
		if (item->masking)
			continue;
		paint_item_fade(item, opacity);

		/* A layer below the window shows a video opaque: a faded one is drawn by the page. */
		if ((item->kind == PAINT_IMAGE || item->kind == PAINT_VIDEO) && item->layer != 0)
			item->layer_ok = 0;
	}
}

/*
 * Tells whether an opacity over a group's items (from the group's PAINT_GROUP
 * at start to the list's end) needs them drawn apart: whether one of them
 * covers a part of another, which then shows through it when each is faded.  A
 * group of more than LIST_FADE_BOXES items is taken to.
 */
static int
list_fade_apart(
	const struct list_walk *walk,
	size_t start)
{
	struct list_fade_box areas[LIST_FADE_BOXES];
	const struct paint_item *item;
	size_t index;
	size_t other;
	size_t count;
	int draws;
	int meets;

	/* Each item of the group that draws, against those before it. */
	count = 0;
	for (index = start + 1U; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);

		/* What a frame committed apart shows is not known here. */
		if (item->kind == PAINT_FRAME)
			return 1;
		draws = list_fade_area(item, &areas[count]);

		/* A group with a picture counts as the picture's rectangle (what draws it has been passed over). */
		if (item->kind == PAINT_GROUP && draws)
			index = paint_group_end(walk->list, index, walk->list->items.count);
		if (!draws)
			continue;

		/* Against each one before it. */
		for (other = 0; other < count; other++) {
			meets = list_fade_meets(&areas[other], &areas[count]);
			if (meets)
				return 1;
		}
		count++;
		if (count == LIST_FADE_BOXES)
			return 1;
	}

	/* None covers another. */
	return 0;
}

/* Gives the rectangle an item covers for list_fade_apart; 0 when it draws nothing. */
static int
list_fade_area(
	const struct paint_item *item,
	struct list_fade_box *area)
{
	layout_unit size;
	int draws;

	/* Clips, ends and what has no size or color draw nothing. */
	memset(area, 0, sizeof(*area));
	if (item->kind == PAINT_CLIP || item->kind == PAINT_UNCLIP || item->kind == PAINT_GROUP_END || item->masking)
		return 0;
	if (item->kind == PAINT_GROUP) {
		draws = paint_group_draws(item);
		if (!draws)
			return 0;
		area->x = item->x;
		area->y = item->y;
		area->width = item->width;
		area->height = item->height;
		if (item->transformed)
			list_group_turned_bounds(item, &area->x, &area->y, &area->width, &area->height);
		return area->width > 0 && area->height > 0;
	}
	if ((item->color >> 24) == 0U)
		return 0;

	/* A run of glyphs: from the top of its tall letters to the bottom of its low ones, so that lines set close do not meet; a rule as thin as an underline does not count over it. */
	if (item->kind == PAINT_TEXT) {
		size = layout_from_px(item->font.size);
		if (item->reach > item->font.size)
			size = layout_from_px(item->reach);
		area->thin = size / 8;
		if (item->vertical) {
			area->x = item->x + item->middle - size / 2;
			area->y = item->vertical == 2 ? item->y - item->width : item->y;
			area->width = size;
			area->height = item->width;
		} else {
			area->x = item->x;
			area->y = item->y - size * 4 / 5;
			area->width = item->width;
			area->height = size;
		}
		return item->glyph_count != 0U && item->width > 0;
	}

	/* Any other: its rectangle. */
	area->x = item->x;
	area->y = item->y;
	area->width = item->width;
	area->height = item->height;
	return item->width > 0 && item->height > 0;
}

/* Tells whether two rectangles of list_fade_apart cover a common part, more than the edge of a pixel they share and more than a thin rule of a text. */
static int
list_fade_meets(
	const struct list_fade_box *one,
	const struct list_fade_box *other)
{
	layout_unit least;
	layout_unit left;
	layout_unit top;
	layout_unit right;
	layout_unit bottom;

	/* The part of both. */
	left = one->x > other->x ? one->x : other->x;
	top = one->y > other->y ? one->y : other->y;
	right = one->x + one->width < other->x + other->width ? one->x + one->width : other->x + other->width;
	bottom = one->y + one->height < other->y + other->height ? one->y + one->height : other->y + other->height;

	/* The least that counts. */
	least = LAYOUT_UNIT / 4;
	if (one->thin > least)
		least = one->thin;
	if (other->thin > least)
		least = other->thin;
	return right - left > least && bottom - top > least;
}

/*
 * Scales the items added since an index about the box's transform-origin by
 * its transform scale.  A positioned box inside is painted in its own turn
 * and is scaled there (list_layer_scale).
 */
static void
list_scale(
	struct list_walk *walk,
	size_t first,
	const struct layout_box *box)
{
	layout_unit origin_x;
	layout_unit origin_y;
	float scale_x;
	float scale_y;
	int error;

	/* Only a box with a plain scale, about its origin in the document, and not the captured box's own. */
	if (box == walk->vt_plain || !layout_paint_scale(box, &scale_x, &scale_y, &origin_x, &origin_y))
		return;
	error = paint_list_scale(walk->list, first, scale_x, scale_y, origin_x, origin_y);
	if (error != 0)
		walk->error = error;
}

/*
 * Scales a list's items from an index on about a point: positions and sizes,
 * the glyphs' advances and the font's size.  What it changes is copied into
 * the list's arena first, so that a list the items were taken from keeps its
 * own.  Reports 0 or ENOMEM.
 */
int
paint_list_scale(
	struct paint_list *list,
	size_t first,
	float scale_x,
	float scale_y,
	layout_unit origin_x,
	layout_unit origin_y)
{
	struct paint_item *item;
	struct paint_glyph *glyphs;
	const struct paint_shadow *shadow_from;
	struct paint_shadow *shadow_to;
	layout_unit shadow_x;
	layout_unit shadow_y;
	size_t index;
	size_t glyph;
	int corner;
	int programmed;
	int lengths;
	int error;

	/* Each item. */
	shadow_from = NULL;
	shadow_to = NULL;
	for (index = first; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_UNCLIP)
			continue;

		/* A blurred shadow's piece scales its shadow too (the pieces of one shadow share the scaled copy), and its place from the box's corner. */
		if (item->shadow != NULL) {
			if (item->shadow != shadow_from) {
				shadow_to = list_shadow_scaled(&list->arena, item->shadow, scale_x, scale_y);
				if (shadow_to == NULL)
					return ENOMEM;
				shadow_from = item->shadow;
			}
			shadow_x = origin_x + layout_from_units((float)(item->x + item->shadow_x - origin_x) * scale_x);
			shadow_y = origin_y + layout_from_units((float)(item->y + item->shadow_y - origin_y) * scale_y);
			item->shadow = shadow_to;
		} else {
			shadow_x = 0;
			shadow_y = 0;
		}
		item->x = origin_x + layout_from_units((float)(item->x - origin_x) * scale_x);
		item->y = origin_y + layout_from_units((float)(item->y - origin_y) * scale_y);
		if (item->shadow != NULL) {
			item->shadow_x = shadow_x - item->x;
			item->shadow_y = shadow_y - item->y;
		}

		/* A group's and a backdrop's filter lengths and programs are scaled with what they filter. */
		if ((item->kind == PAINT_GROUP || item->kind == PAINT_BACKDROP) && scale_x > 0.0f && scale_y > 0.0f) {
			programmed = paint_filters_programmed(item->filters, item->filter_count);
			lengths = list_filter_lengths(item->filters, item->filter_count);
			if (programmed || lengths) {
				error = list_item_filters_scale(&list->arena, item, scale_x, scale_y);
				if (error != 0)
					return error;
			}
		}

		/* A group's map is applied before this scale, so the scale goes through it: the same map as the scaled group draws it. */
		if (item->kind == PAINT_GROUP && item->transformed && scale_x > 0.0f && scale_y > 0.0f) {
			item->map_x = origin_x + layout_from_units((float)(item->map_x - origin_x) * scale_x);
			item->map_y = origin_y + layout_from_units((float)(item->map_y - origin_y) * scale_y);
			list_group_map_scale(item, scale_x, scale_y);
		}
		if (item->kind == PAINT_TEXT) {
			unsigned pixels;
			float stroke_scaled;
			float along;

			/* The glyphs' pen positions follow the scale of the axis they run on, the size the vertical one. */
			along = item->vertical ? scale_y : scale_x;
			item->middle = layout_from_units((float)item->middle * scale_x);
			glyphs = wb_arena_alloc(&list->arena, item->glyph_count * sizeof(*glyphs));
			if (glyphs == NULL)
				return ENOMEM;
			for (glyph = 0; glyph < item->glyph_count; glyph++) {
				glyphs[glyph].code_point = item->glyphs[glyph].code_point;
				glyphs[glyph].x = layout_from_units((float)item->glyphs[glyph].x * along);
			}
			item->glyphs = glyphs;
			pixels = (unsigned)layout_from_units((float)item->font.pixels * scale_y + 0.5f);
			item->font.pixels = pixels < 1U ? 1U : pixels;
			item->font.size *= scale_y;
			item->reach *= scale_y;
			if (item->font.stroke != 0U) {
				stroke_scaled = (float)item->font.stroke * scale_y + 0.5f;
				if (!(stroke_scaled >= 1.0f))
					stroke_scaled = 1.0f;
				if (stroke_scaled > (float)TEXT_STROKE_MAX)
					stroke_scaled = (float)TEXT_STROKE_MAX;
				item->font.stroke = (unsigned)stroke_scaled;
			}

			/* The tile its glyphs show, from the item's origin. */
			item->fill_x = layout_from_units((float)item->fill_x * scale_x);
			item->fill_y = layout_from_units((float)item->fill_y * scale_y);
			item->fill_width = layout_from_units((float)item->fill_width * scale_x);
			item->fill_height = layout_from_units((float)item->fill_height * scale_y);
			continue;
		}
		item->width = list_scale_side(item, item->width, scale_x, origin_x, &item->x);
		item->height = list_scale_side(item, item->height, scale_y, origin_y, &item->y);
		if (item->rounded) {
			for (corner = 0; corner < 4; corner++) {
				item->radius[corner][0] = layout_from_units((float)item->radius[corner][0] * scale_x);
				item->radius[corner][1] = layout_from_units((float)item->radius[corner][1] * scale_y);
			}

			/* A ring is one width all around: the two scales' mean stands for both. */
			item->ring = layout_from_units((float)item->ring * (fabsf(scale_x) + fabsf(scale_y)) * 0.5f);
		}
	}

	/* Succeeded: the items are scaled. */
	return 0;
}

/*
 * Scales an item's side: a border's piece at least a pixel thick stays so (toward the origin, inside the box it
 * edges), unless the scale takes it to nothing.
 */
static layout_unit
list_scale_side(
	const struct paint_item *item,
	layout_unit length,
	float scale,
	layout_unit origin,
	layout_unit *start)
{
	layout_unit scaled;

	/* The side as the scale makes it, which is it for all but a border's piece scaled to less than a pixel (not to nothing). */
	scaled = layout_from_units((float)length * scale);
	if (!item->edge ||
	    length < LAYOUT_UNIT ||
	    scaled >= LAYOUT_UNIT ||
	    scaled <= 0)
		return scaled;

	/* A piece past the origin keeps its far edge and grows back toward it. */
	if (*start > origin)
		*start -= LAYOUT_UNIT - scaled;

	/* The pixel it keeps. */
	return LAYOUT_UNIT;
}

/*
 * Multiplies the opacities of the inline boxes around a text box, up to the
 * block that holds its line, or up to and with the inline box whose turn
 * paints it (the loop over the layers applies those around that one).
 */
static float
list_inline_opacity(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_box *ancestor;
	const struct layout_box *top;
	float opacity;

	/* The inline boxes up to the first box that is not one, or up to top. */
	opacity = 1.0f;
	top = walk->inline_turn;
	if (box == top)
		return opacity;
	for (ancestor = box->parent; ancestor != NULL; ancestor = ancestor->parent) {
		if (ancestor->kind != LAYOUT_INLINE)
			break;
		opacity *= list_inline_own_opacity(walk, ancestor);
		if (ancestor == top)
			break;
	}

	/* The product. */
	return opacity;
}

/* The opacity an inline box applies to what it paints in its lines: a part of a cut box between its blocks is inside the cut box, whose painting is faded already, and the group of a layer applies its own. */
static float
list_inline_own_opacity(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	int held;

	/* A cut box's part between its blocks, or one whose layer's group applies it. */
	held = list_group_holds(walk, box);
	if (box->split_part == 3 || held)
		return 1.0f;

	/* Succeeded: the box's own opacity. */
	return box->style->opacity;
}

/*
 * Multiplies the opacities of a layer's ancestors up to and with a box (NULL:
 * up to the root): a layer is painted in its own turn, apart from them.  Those
 * whose groups the walk has open (NULL: none) are left out: their groups apply
 * them.
 */
static float
list_layer_opacity(
	const struct list_walk *walk,
	const struct layout_box *layer,
	const struct layout_box *top)
{
	const struct layout_box *ancestor;
	float opacity;
	int held;

	/* Each ancestor up to the top. */
	opacity = 1.0f;
	for (ancestor = layout_map_above(layer); ancestor != NULL; ancestor = layout_map_above(ancestor)) {
		/* What is in a box that is not seen is not seen either. */
		if (layout_box_unseen(ancestor))
			return 0.0f;

		/* A box whose group the walk has open applies its own. */
		held = 0;
		if (walk != NULL)
			held = list_group_holds(walk, ancestor);
		if (!held)
			opacity *= ancestor->style->opacity;
		if (ancestor == top)
			break;
	}

	/* The product. */
	return opacity;
}

/*
 * Scales what was painted for a layer since first by its ancestors'
 * transform scales, the nearest first, up to top (that one included; NULL:
 * up to the root): a layer is painted in its own turn, apart from theirs.
 */
static void
list_layer_scale(
	struct list_walk *walk,
	size_t first,
	const struct layout_box *layer,
	const struct layout_box *top)
{
	const struct layout_box *up;

	/* Each ancestor that scales, up to the top. */
	for (up = layout_map_above(layer); up != NULL; up = layout_map_above(up)) {
		list_scale(walk, first, up);
		if (up == top)
			break;
	}
}

/*
 * Finds a box's border box with its corners' radii in layout units
 * (layout_border_radii).  Reports whether any corner is round.
 */
static int
list_border_shape(
	const struct layout_box *box,
	struct list_shape *shape)
{
	/* The border box. */
	shape->x = box->x;
	shape->y = box->y;
	shape->width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	shape->height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* Its corners. */
	return layout_border_radii(box, shape->radius);
}

/*
 * Finds the area of a box that a background-clip leaves (0: the border box,
 * 1: the padding box, 2: the content box), its corners' radii the border
 * box's less the borders and paddings beside them, a corner cut to 0 on
 * either axis square (as layout_padding_radii).  Reports whether any corner
 * is round.
 */
static int
list_clip_shape(
	const struct layout_box *box,
	int clip,
	struct list_shape *shape)
{
	layout_unit inset[4];
	int round;
	int side;

	/* The border box is the shape itself. */
	round = list_border_shape(box, shape);
	if (clip != 1 && clip != 2)
		return round;

	/* Inside the borders, and the paddings too for the content box. */
	for (side = 0; side < 4; side++)
		inset[side] = box->border[side] + (clip == 2 ? box->padding[side] : 0);
	return list_inset_shape(shape, inset, shape);
}

/* Fills a rounded shape with one rounded rectangle, whose corners the renderers anti-alias. */
static void
list_round_fill(
	struct list_walk *walk,
	const struct list_shape *shape,
	uint32_t color)
{
	/* The whole of the shape. */
	list_round_item(walk, shape, color, 0);
}

/* Adds a filled rectangle of a shape with its corners, covering only a ring of a width in from its edge when the width is not 0. */
static void
list_round_item(
	struct list_walk *walk,
	const struct list_shape *shape,
	uint32_t color,
	layout_unit ring)
{
	struct paint_item item;
	int corner;

	/* Nothing to fill: an empty shape, a color without alpha, or an error already met. */
	if (walk->error != 0 || shape->width <= 0 || shape->height <= 0 || (color >> 24) == 0)
		return;
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.x = shape->x;
	item.y = shape->y;
	item.width = shape->width;
	item.height = shape->height;
	item.color = color;
	item.rounded = 1;
	item.ring = ring;
	for (corner = 0; corner < 4; corner++) {
		item.radius[corner][0] = shape->radius[corner][0];
		item.radius[corner][1] = shape->radius[corner][1];
	}
	walk->error = wb_vector_push(&walk->list->items, &item);
}

/*
 * Fills a rectangle but its whole pixels inside a rounded shape (NULL:
 * none): the rows above and below the shape, and in the rows beside it,
 * the parts left and right of it, one pixel row at a time where its
 * corners curve and all at once between them.
 */
static void
list_rect_around(
	struct list_walk *walk,
	const struct list_area *area,
	uint32_t color,
	const struct list_shape *hole)
{
	layout_unit top;
	layout_unit bottom;
	layout_unit band_top;
	layout_unit band_bottom;
	layout_unit radius;
	layout_unit row;
	layout_unit next;
	layout_unit cut_left;
	layout_unit cut_right;

	/* The rows of the rectangle in the shape's whole pixel rows. */
	top = area->y;
	bottom = area->y + area->height;
	if (hole != NULL) {
		if (list_snap_pixel(hole->y, 1) > top)
			top = list_snap_pixel(hole->y, 1);
		if (list_snap_pixel(hole->y + hole->height, 0) < bottom)
			bottom = list_snap_pixel(hole->y + hole->height, 0);
	}

	/* Without such rows, the whole rectangle. */
	if (hole == NULL || hole->width <= 0 || top >= bottom) {
		list_rect(walk, area->x, area->y, area->width, area->height, color);
		return;
	}

	/* The rows above and below the shape. */
	list_rect(walk, area->x, area->y, area->width, top - area->y, color);
	list_rect(walk, area->x, bottom, area->width, area->y + area->height - bottom, color);

	/* The shape's straight rows between the bands of its top and bottom corners. */
	radius = hole->radius[CSS_TOP_LEFT][1];
	if (hole->radius[CSS_TOP_RIGHT][1] > radius)
		radius = hole->radius[CSS_TOP_RIGHT][1];
	band_top = list_snap_pixel(hole->y + radius, 1);
	radius = hole->radius[CSS_BOTTOM_LEFT][1];
	if (hole->radius[CSS_BOTTOM_RIGHT][1] > radius)
		radius = hole->radius[CSS_BOTTOM_RIGHT][1];
	band_bottom = list_snap_pixel(hole->y + hole->height - radius, 0);

	/* The rows beside the shape, cut where its whole pixels are. */
	row = top;
	while (row < bottom && walk->error == 0) {
		if (row >= band_top && row < band_bottom) {
			next = band_bottom < bottom ? band_bottom : bottom;
			cut_left = hole->x;
			cut_right = hole->x + hole->width;
		} else {
			next = list_snap_pixel(row, 0) + LAYOUT_UNIT;
			if (row < band_top && next > band_top)
				next = band_top;
			if (next > bottom)
				next = bottom;
			list_round_span(hole, (row + next) / 2, &cut_left, &cut_right);
		}
		list_rect_beside(walk, area, row, next, list_snap_pixel(cut_left, 1), list_snap_pixel(cut_right, 0), color);
		row = next;
	}
}

/* Fills the rows of a rectangle from the top to the bottom, but across from the left to the right of a cut. */
static void
list_rect_beside(
	struct list_walk *walk,
	const struct list_area *area,
	layout_unit top,
	layout_unit bottom,
	layout_unit cut_left,
	layout_unit cut_right,
	uint32_t color)
{
	/* The cut inside the rectangle. */
	if (cut_left < area->x)
		cut_left = area->x;
	if (cut_right > area->x + area->width)
		cut_right = area->x + area->width;

	/* Without a cut, the whole rows; else the parts left and right of it. */
	if (cut_left >= cut_right) {
		list_rect(walk, area->x, top, area->width, bottom - top, color);
		return;
	}
	list_rect(walk, area->x, top, cut_left - area->x, bottom - top, color);
	list_rect(walk, cut_right, top, area->x + area->width - cut_right, bottom - top, color);
}

/* Moves a length to the whole pixel at or above it (up) or at or below it. */
static layout_unit
list_snap_pixel(
	layout_unit value,
	int up)
{
	layout_unit pixels;

	/* The whole pixels below the length, rounded toward minus infinity. */
	pixels = value / LAYOUT_UNIT;
	if (value % LAYOUT_UNIT != 0 && value < 0)
		pixels--;
	if (up && value % LAYOUT_UNIT != 0)
		pixels++;
	return pixels * LAYOUT_UNIT;
}

/* Finds where a rounded shape starts and ends across at a height (both corners' curves on each side). */
static void
list_round_span(
	const struct list_shape *shape,
	layout_unit y,
	layout_unit *left,
	layout_unit *right)
{
	const layout_unit *radius;
	layout_unit inset;
	float across;
	float down;

	/* The rectangle's sides, moved in by the corners the height is beside. */
	*left = shape->x;
	*right = shape->x + shape->width;

	/* The top left corner. */
	radius = shape->radius[CSS_TOP_LEFT];
	if (radius[1] > 0 && y < shape->y + radius[1]) {
		down = (float)(shape->y + radius[1] - y) / (float)radius[1];
		across = 1.0f - sqrtf(1.0f - down * down);
		inset = (layout_unit)((float)radius[0] * across);
		if (shape->x + inset > *left)
			*left = shape->x + inset;
	}

	/* The bottom left corner. */
	radius = shape->radius[CSS_BOTTOM_LEFT];
	if (radius[1] > 0 && y > shape->y + shape->height - radius[1]) {
		down = (float)(y - (shape->y + shape->height - radius[1])) / (float)radius[1];
		if (down > 1.0f)
			down = 1.0f;
		across = 1.0f - sqrtf(1.0f - down * down);
		inset = (layout_unit)((float)radius[0] * across);
		if (shape->x + inset > *left)
			*left = shape->x + inset;
	}

	/* The top right corner. */
	radius = shape->radius[CSS_TOP_RIGHT];
	if (radius[1] > 0 && y < shape->y + radius[1]) {
		down = (float)(shape->y + radius[1] - y) / (float)radius[1];
		across = 1.0f - sqrtf(1.0f - down * down);
		inset = (layout_unit)((float)radius[0] * across);
		if (shape->x + shape->width - inset < *right)
			*right = shape->x + shape->width - inset;
	}

	/* The bottom right corner. */
	radius = shape->radius[CSS_BOTTOM_RIGHT];
	if (radius[1] > 0 && y > shape->y + shape->height - radius[1]) {
		down = (float)(y - (shape->y + shape->height - radius[1])) / (float)radius[1];
		if (down > 1.0f)
			down = 1.0f;
		across = 1.0f - sqrtf(1.0f - down * down);
		inset = (layout_unit)((float)radius[0] * across);
		if (shape->x + shape->width - inset < *right)
			*right = shape->x + shape->width - inset;
	}
}

/*
 * Moves each side of a rounded shape in by an amount (indexed by side),
 * each radius less the amount on its two sides and a corner cut to 0 on
 * either axis square.  The shape may be moved in place.  Reports whether
 * any corner is round.
 */
static int
list_inset_shape(
	const struct list_shape *shape,
	const layout_unit inset[4],
	struct list_shape *inner)
{
	int round;
	int corner;

	/* The rectangle. */
	*inner = *shape;
	inner->x += inset[CSS_LEFT];
	inner->y += inset[CSS_TOP];
	inner->width -= inset[CSS_LEFT] + inset[CSS_RIGHT];
	inner->height -= inset[CSS_TOP] + inset[CSS_BOTTOM];

	/* Each radius less the inset on its sides. */
	round = 0;
	for (corner = 0; corner < 4; corner++) {
		inner->radius[corner][0] -= corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? inset[CSS_LEFT] : inset[CSS_RIGHT];
		inner->radius[corner][1] -= corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? inset[CSS_TOP] : inset[CSS_BOTTOM];
		if (inner->radius[corner][0] <= 0 || inner->radius[corner][1] <= 0) {
			inner->radius[corner][0] = 0;
			inner->radius[corner][1] = 0;
		} else {
			round = 1;
		}
	}
	return round;
}

/*
 * Paints a ring of a rounded shape: what the shape covers outside the one
 * inside it (the shape moved in by the widths), each pixel a curve crosses
 * by the share covered.  Sides of more than one color meet on the line from
 * the outer to the inner corner.
 */
static void
list_round_ring(
	struct list_walk *walk,
	const struct list_shape *outer,
	const layout_unit widths[4],
	const uint32_t colors[4])
{
	struct list_shape whole;
	struct list_shape inner;
	const struct paint_shadow *hole;
	layout_unit ring;
	int even;

	/* No width, or an error, draws nothing. */
	if (walk->error != 0)
		return;
	if (widths[CSS_TOP] <= 0 && widths[CSS_RIGHT] <= 0 && widths[CSS_BOTTOM] <= 0 && widths[CSS_LEFT] <= 0)
		return;

	/*
	 * A ring of one width of whole pixels and one color is one item, which
	 * the renderers cover by its curves' shares; a shape as small as the
	 * ring leaves no hole and is filled.
	 */
	even = list_ring_even(widths, colors);
	if (even) {
		ring = widths[CSS_TOP];
		if (outer->width <= 2 * ring || outer->height <= 2 * ring)
			ring = 0;
		list_round_item(walk, outer, colors[CSS_TOP], ring);
		return;
	}

	/* Any other is cut by the shape and leaves out the one inside it, both on whole pixels. */
	whole = *outer;
	list_whole_shape(&whole);
	list_inset_shape(&whole, widths, &inner);
	list_whole_shape(&inner);

	/* The hole, which the pieces share (none when the sides meet). */
	hole = NULL;
	if (inner.width > 0 && inner.height > 0) {
		hole = list_hole_shape(walk, &inner, 0);
		if (hole == NULL)
			return;
	}

	/* Each side in its color. */
	list_round_clip(walk, &whole, 0U);
	list_ring_sides(walk, &whole, &inner, widths, colors, hole);
	list_unclip(walk);
}

/*
 * Paints the sides of a ring in their colors: the shape's pixel rows, those
 * above the top corners' ends split between the left, top and right sides,
 * those below the bottom corners' likewise with the bottom, and those
 * between them between the left and right.  Rows that split alike are
 * painted together.  A side without a width paints nothing: where both sides
 * of a corner have none, the shape and the hole are the same curve there.
 */
static void
list_ring_sides(
	struct list_walk *walk,
	const struct list_shape *outer,
	const struct list_shape *inner,
	const layout_unit widths[4],
	const uint32_t colors[4],
	const struct paint_shadow *hole)
{
	uint32_t shown[4];
	layout_unit edges[4];
	layout_unit top;
	layout_unit bottom;
	layout_unit step;
	layout_unit row;
	layout_unit next;
	layout_unit left;
	layout_unit right;
	int across;
	int kept;
	int side;

	/* The color of each side that has a width. */
	for (side = 0; side < 4; side++) {
		shown[side] = 0;
		if (widths[side] > 0)
			shown[side] = colors[side];
	}

	/* How far down the top side and its corners reach, and up the bottom's. */
	top = list_ring_reach(widths[CSS_TOP], outer->radius[CSS_TOP_LEFT][1], outer->radius[CSS_TOP_RIGHT][1]);
	bottom = list_ring_reach(widths[CSS_BOTTOM], outer->radius[CSS_BOTTOM_LEFT][1], outer->radius[CSS_BOTTOM_RIGHT][1]);

	/* Where they meet, the top gives way down to its own width. */
	if (top > outer->height - bottom) {
		top = outer->height - bottom;
		if (top < widths[CSS_TOP])
			top = widths[CSS_TOP];
		if (top > outer->height)
			top = outer->height;
		bottom = outer->height - top;
	}

	/* Each row, from the shape's top; edges keeps the band of rows before it that split alike (top, right, bottom, left). */
	step = list_corner_step(top > bottom ? top : bottom);
	kept = -1;
	memset(edges, 0, sizeof(edges));
	for (row = 0; row < outer->height && walk->error == 0; row = next) {
		/* The row's end, the side it is split with, and where. */
		if (row < top) {
			across = CSS_TOP;
			next = row + step;
			if (next > top)
				next = top;
			list_ring_split(outer, inner, widths, shown, across, outer->y + (row + next) / 2, (row + next) / 2, &left, &right);
		} else if (row < outer->height - bottom) {
			/* Between the corners only the left and right sides are. */
			across = CSS_LEFT;
			next = outer->height - bottom;
			list_ring_split(outer, inner, widths, shown, across, outer->y + (row + next) / 2, 0, &left, &right);
		} else {
			across = CSS_BOTTOM;
			next = row + step;
			if (next > outer->height)
				next = outer->height;
			list_ring_split(outer, inner, widths, shown, across, outer->y + (row + next) / 2, outer->height - (row + next) / 2, &left, &right);
		}

		/* A row that splits as the band before it does goes on with it. */
		if (kept == across && edges[CSS_LEFT] == left && edges[CSS_RIGHT] == right) {
			edges[CSS_BOTTOM] = outer->y + next;
			continue;
		}

		/* Otherwise the band is painted, and another starts. */
		if (kept >= 0)
			list_ring_band(walk, outer, inner, edges, shown, kept, hole);
		kept = across;
		edges[CSS_TOP] = outer->y + row;
		edges[CSS_BOTTOM] = outer->y + next;
		edges[CSS_LEFT] = left;
		edges[CSS_RIGHT] = right;
	}

	/* The last band. */
	if (kept >= 0)
		list_ring_band(walk, outer, inner, edges, shown, kept, hole);
}

/* How far in a side of a ring and the corners at its ends reach: the most of its width and their radii, in whole pixels. */
static layout_unit
list_ring_reach(
	layout_unit width,
	layout_unit first,
	layout_unit second)
{
	layout_unit reach;

	/* The most of the three. */
	reach = width;
	if (first > reach)
		reach = first;
	if (second > reach)
		reach = second;
	return list_snap_pixel(reach, 1);
}

/*
 * Finds where a row (at the height y) of a ring goes over from the left side
 * to the one across (the top or bottom, the depth of the row in it; the left
 * for none) and from that to the right: on the lines from the outer corners
 * through the inner ones.  A line between two sides of one color, or one that
 * is in the row outside the shape or in the hole, splits nothing there, and is
 * moved to where the rows beside have it, so that they are painted together.
 */
static void
list_ring_split(
	const struct list_shape *outer,
	const struct list_shape *inner,
	const layout_unit widths[4],
	const uint32_t colors[4],
	int across,
	layout_unit y,
	layout_unit depth,
	layout_unit *left,
	layout_unit *right)
{
	layout_unit outer_left;
	layout_unit outer_right;
	layout_unit inner_left;
	layout_unit inner_right;
	layout_unit middle;
	layout_unit slack;

	/* Where the left and right sides meet without one across: as their widths divide the shape, or at the end of the corners of the only one. */
	middle = outer->width / 2;
	if (widths[CSS_LEFT] > 0 && widths[CSS_RIGHT] > 0) {
		middle = (layout_unit)((int64_t)outer->width * widths[CSS_LEFT] / ((int64_t)widths[CSS_LEFT] + widths[CSS_RIGHT]));
	} else if (widths[CSS_LEFT] > 0) {
		middle = list_ring_reach(widths[CSS_LEFT], outer->radius[CSS_TOP_LEFT][0], outer->radius[CSS_BOTTOM_LEFT][0]);
	} else if (widths[CSS_RIGHT] > 0) {
		middle = outer->width - list_ring_reach(widths[CSS_RIGHT], outer->radius[CSS_TOP_RIGHT][0], outer->radius[CSS_BOTTOM_RIGHT][0]);
	}

	/* It alone splits a row with no side across. */
	middle = list_snap_pixel(outer->x + middle, 0);
	*left = middle;
	*right = middle;
	if (across == CSS_LEFT || widths[across] <= 0)
		return;

	/* The lines at the row's depth, on whole pixels, neither past the middle. */
	if ((int64_t)widths[CSS_LEFT] * depth / widths[across] < middle - outer->x)
		*left = list_snap_pixel(outer->x + (layout_unit)((int64_t)widths[CSS_LEFT] * depth / widths[across]) + LAYOUT_UNIT / 2, 0);
	if ((int64_t)widths[CSS_RIGHT] * depth / widths[across] < outer->x + outer->width - middle)
		*right = list_snap_pixel(outer->x + outer->width - (layout_unit)((int64_t)widths[CSS_RIGHT] * depth / widths[across]) + LAYOUT_UNIT / 2, 0);

	/* Sides of one color are not split. */
	if (colors[CSS_LEFT] == colors[across])
		*left = outer->x;
	if (colors[CSS_RIGHT] == colors[across])
		*right = outer->x + outer->width;

	/* Outside the shape's curves (by more than the pixels they cross), the row is the side across's to its end. */
	slack = 2 * LAYOUT_UNIT;
	list_round_span(outer, y, &outer_left, &outer_right);
	if (*left + slack < outer_left)
		*left = outer->x;
	if (*right - slack > outer_right)
		*right = outer->x + outer->width;

	/* In the hole, the row is the left or right side's up to the middle. */
	if (inner->width <= 0 || y < inner->y || y >= inner->y + inner->height)
		return;
	list_round_span(inner, y, &inner_left, &inner_right);
	if (*left - slack > inner_left)
		*left = middle;
	if (*right + slack < inner_right)
		*right = middle;
}

/* Paints a band of rows of a ring (edges: its top and bottom, and where it goes over from the left side to the one across and to the right). */
static void
list_ring_band(
	struct list_walk *walk,
	const struct list_shape *outer,
	const struct list_shape *inner,
	const layout_unit edges[4],
	const uint32_t colors[4],
	int across,
	const struct paint_shadow *hole)
{
	struct list_area area;

	/* The left side's part. */
	area.y = edges[CSS_TOP];
	area.height = edges[CSS_BOTTOM] - edges[CSS_TOP];
	area.x = outer->x;
	area.width = edges[CSS_LEFT] - outer->x;
	list_ring_part(walk, &area, colors[CSS_LEFT], inner, hole);

	/* The top or bottom's. */
	area.x = edges[CSS_LEFT];
	area.width = edges[CSS_RIGHT] - edges[CSS_LEFT];
	list_ring_part(walk, &area, colors[across], inner, hole);

	/* The right's. */
	area.x = edges[CSS_RIGHT];
	area.width = outer->x + outer->width - edges[CSS_RIGHT];
	list_ring_part(walk, &area, colors[CSS_RIGHT], inner, hole);
}

/* Fills a part of a ring: an area but the hole (NULL: none). */
static void
list_ring_part(
	struct list_walk *walk,
	const struct list_area *area,
	uint32_t color,
	const struct list_shape *inner,
	const struct paint_shadow *hole)
{
	/* An empty area or a transparent color fills nothing. */
	if (area->width <= 0 || area->height <= 0 || (color >> 24) == 0)
		return;

	/* Around the hole, or all of it. */
	if (hole != NULL)
		list_hole_around(walk, area, color, inner, hole);
	else
		list_rect(walk, area->x, area->y, area->width, area->height, color);
}

/* Whether a ring is of one width of whole pixels and one color, and narrow enough for the renderers' one item. */
static int
list_ring_even(
	const layout_unit widths[4],
	const uint32_t colors[4])
{
	int side;

	/* A width of whole pixels, which the GPU renderer can carry. */
	if (widths[CSS_TOP] <= 0 || widths[CSS_TOP] % LAYOUT_UNIT != 0 || widths[CSS_TOP] / LAYOUT_UNIT > (layout_unit)GPU_RING_MOST)
		return 0;

	/* Every side alike. */
	for (side = 0; side < 4; side++) {
		if (widths[side] != widths[CSS_TOP] || colors[side] != colors[CSS_TOP])
			return 0;
	}

	/* Succeeded: one item draws it. */
	return 1;
}

/*
 * The center line of a rounded border (the border box moved in by half of
 * each side's width) in layout units: its rectangle and each corner's radii
 * (horizontal then vertical, a corner with either 0 square).
 */
struct list_center {
	float left;
	float top;
	float right;
	float bottom;
	float radius[4][2];
};

/* The segments along a quarter turn, and of a side's path (two half turns and the run between). */
#define LIST_ARC_STEPS 8
#define LIST_PATH_POINTS (2 * (LIST_ARC_STEPS + 1))

/*
 * One side of a rounded dotted or dashed border: a polyline from the
 * middle of the arc at one corner, along the run between the corners, to
 * the middle of the arc at the next.
 */
struct list_path {
	float x[LIST_PATH_POINTS];
	float y[LIST_PATH_POINTS];
	float at[LIST_PATH_POINTS];
	int arc[LIST_PATH_POINTS];
	int count;
};

/*
 * Finds the point of a corner's arc at an angle from 0 to a quarter turn,
 * clockwise from the side before the corner to the side after it.
 */
static void
list_center_point(
	const struct list_center *center,
	int corner,
	float angle,
	float *x,
	float *y)
{
	float across;
	float down;
	float sine;
	float cosine;

	across = center->radius[corner][0];
	down = center->radius[corner][1];
	sine = sinf(angle);
	cosine = cosf(angle);
	if (corner == CSS_TOP_LEFT) {
		*x = center->left + across - across * cosine;
		*y = center->top + down - down * sine;
	} else if (corner == CSS_TOP_RIGHT) {
		*x = center->right - across + across * sine;
		*y = center->top + down - down * cosine;
	} else if (corner == CSS_BOTTOM_RIGHT) {
		*x = center->right - across + across * cosine;
		*y = center->bottom - down + down * sine;
	} else {
		*x = center->left + across - across * sine;
		*y = center->bottom - down + down * cosine;
	}
}

/* Adds a point to a path, and the length so far. */
static void
list_path_add(
	struct list_path *path,
	float x,
	float y,
	int arc)
{
	int last;

	last = path->count;
	path->x[last] = x;
	path->y[last] = y;
	path->at[last] = 0.0f;
	if (last > 0) {
		path->at[last] = path->at[last - 1] + sqrtf((x - path->x[last - 1]) * (x - path->x[last - 1]) +
		    (y - path->y[last - 1]) * (y - path->y[last - 1]));
	}

	/* Whether the segment from the point before is on an arc. */
	path->arc[last] = arc;
	path->count = last + 1;
}

/*
 * Builds the path of a side of the center line, clockwise (the top from
 * left to right, and so on): half the arc of the corner it starts at, the
 * run, and half the arc of the corner it ends at.  The arcs are cut where
 * the angle is half a quarter turn, so each corner is shared by the two
 * sides there.
 */
static void
list_path_build(
	const struct list_center *center,
	int side,
	struct list_path *path)
{
	const float quarter = 1.57079632679f;
	float x;
	float y;
	int step;

	path->count = 0;
	for (step = 0; step <= LIST_ARC_STEPS; step++) {
		list_center_point(center, side, quarter / 2.0f + quarter / 2.0f * (float)step / (float)LIST_ARC_STEPS, &x, &y);
		list_path_add(path, x, y, step > 0);
	}
	for (step = 0; step <= LIST_ARC_STEPS; step++) {
		list_center_point(center, (side + 1) % 4, quarter / 2.0f * (float)step / (float)LIST_ARC_STEPS, &x, &y);
		list_path_add(path, x, y, step > 0);
	}
}

/* Finds the point at a distance along a path. */
static void
list_path_point(
	const struct list_path *path,
	float distance,
	float *x,
	float *y)
{
	float part;
	int index;

	/* The segment the distance is in (the last one if it is past the end). */
	for (index = 1; index < path->count - 1 && path->at[index] < distance; index++)
		;
	part = path->at[index] - path->at[index - 1];
	part = part > 0.0f ? (distance - path->at[index - 1]) / part : 0.0f;
	if (part < 0.0f)
		part = 0.0f;
	if (part > 1.0f)
		part = 1.0f;
	*x = path->x[index - 1] + (path->x[index] - path->x[index - 1]) * part;
	*y = path->y[index - 1] + (path->y[index] - path->y[index - 1]) * part;
}

/* Rounds a position to layout units. */
static layout_unit
list_round_unit(
	float value)
{
	return (layout_unit)lroundf(value);
}

/*
 * Draws one dot of a width centered at a point: a round one, or a square
 * one when the side is too thin to tell them apart.
 */
static void
list_dot(
	struct list_walk *walk,
	float x,
	float y,
	layout_unit width,
	int round,
	uint32_t color)
{
	struct list_shape dot;
	int corner;

	dot.x = list_round_unit(x - (float)width / 2.0f);
	dot.y = list_round_unit(y - (float)width / 2.0f);
	dot.width = width;
	dot.height = width;
	if (!round) {
		list_rect(walk, dot.x, dot.y, dot.width, dot.height, color);
		return;
	}
	for (corner = 0; corner < 4; corner++) {
		dot.radius[corner][0] = width / 2;
		dot.radius[corner][1] = width / 2;
	}
	list_round_fill(walk, &dot, color);
}

/* Whether a side of an edge is drawn (it has a width and a style). */
static int
list_side_drawn(
	const struct list_edges *edges,
	int side)
{
	return edges->side[side] > 0 && edges->style[side] != CSS_BORDER_NONE;
}

/*
 * Draws one dash of a side of a rounded border, from start to stop along
 * its path (the ends of the path cut it short).  A dotted dash is a dot
 * centered on the middle of it.  Otherwise a dash on the straight run is a
 * rectangle, and one on an arc is round dots along it, placed so that they
 * touch rather than overlap when the color is not opaque.
 */
static void
list_round_dash(
	struct list_walk *walk,
	const struct list_shape *outer,
	const struct list_path *path,
	int side,
	layout_unit width,
	int dotted,
	int round,
	int64_t start,
	int64_t stop,
	uint32_t color)
{
	struct list_shape rect;
	float x;
	float y;
	float end_x;
	float end_y;
	int64_t total;
	int64_t raw_start;
	int64_t raw_stop;
	int64_t position;
	int64_t last;
	int64_t step;
	int arc;
	int index;

	/* A dot (the middle of a dotted dash). */
	if (dotted) {
		list_path_point(path, (float)(start + stop) / 2.0f, &x, &y);
		list_dot(walk, x, y, width, round, color);
		return;
	}

	/* The part of the dash on the path. */
	total = (int64_t)(path->at[path->count - 1] + 0.5f);
	raw_start = start;
	raw_stop = stop;
	if (start < 0)
		start = 0;
	if (stop > total)
		stop = total;
	if (stop <= start)
		return;

	/* Whether the dash touches an arc (a segment with a length). */
	arc = 0;
	for (index = 1; index < path->count; index++) {
		if (path->arc[index] && path->at[index] > path->at[index - 1] && path->at[index] > (float)start &&
		    path->at[index - 1] < (float)stop)
			arc = 1;
	}

	/*
	 * Round dots along an arc, from one end of the whole dash to the other.
	 * A dash across the end of the path has its dots beyond the end drawn
	 * by the next side, and the one on the end drawn here (the next side's
	 * first dot is the one after it).
	 */
	if (arc) {
		position = raw_start + width / 2;
		last = raw_stop - width / 2;
		if (last < position) {
			position = (raw_start + raw_stop) / 2;
			last = position;
		}
		step = width / 2 > LAYOUT_UNIT ? width / 2 : LAYOUT_UNIT;
		if ((color >> 24) < 255 && width > step)
			step = width;
		for (;;) {
			if (position > 0 && position <= total) {
				list_path_point(path, (float)position, &x, &y);
				list_dot(walk, x, y, width, 1, color);
			}
			if (position >= last || walk->error != 0)
				break;
			position += step;
			if (position > last) {
				if ((color >> 24) < 255)
					break;
				position = last;
			}
		}
		return;
	}

	/* A rectangle on the run: along the side between the two points, across it the side's width. */
	list_path_point(path, (float)start, &x, &y);
	list_path_point(path, (float)stop, &end_x, &end_y);
	if (side == CSS_TOP || side == CSS_BOTTOM) {
		rect.x = list_round_unit(x < end_x ? x : end_x);
		rect.width = list_round_unit(x < end_x ? end_x : x) - rect.x;
		rect.y = side == CSS_TOP ? outer->y : outer->y + outer->height - width;
		rect.height = width;
	} else {
		rect.y = list_round_unit(y < end_y ? y : end_y);
		rect.height = list_round_unit(y < end_y ? end_y : y) - rect.y;
		rect.x = side == CSS_LEFT ? outer->x : outer->x + outer->width - width;
		rect.width = width;
	}
	list_rect(walk, rect.x, rect.y, rect.width, rect.height, color);
}

/*
 * Fills the square a square corner of the border box leaves between the
 * end of a side's center line and the corner of the box.
 */
static void
list_round_corner(
	struct list_walk *walk,
	const struct list_shape *outer,
	const struct list_center *center,
	int corner,
	uint32_t color)
{
	layout_unit corner_x;
	layout_unit corner_y;
	layout_unit line_x;
	layout_unit line_y;

	corner_x = corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? outer->x : outer->x + outer->width;
	corner_y = corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? outer->y : outer->y + outer->height;
	line_x = list_round_unit(corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? center->left : center->right);
	line_y = list_round_unit(corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? center->top : center->bottom);
	list_rect(walk, corner_x < line_x ? corner_x : line_x, corner_y < line_y ? corner_y : line_y,
	    corner_x < line_x ? line_x - corner_x : corner_x - line_x,
	    corner_y < line_y ? line_y - corner_y : corner_y - line_y, color);
}

/*
 * Paints the dotted and dashed borders of a rounded box, every side that
 * has a width dotted or dashed.  Each side runs along the center line of
 * the border, its straight run and half of the arc at each end of it, and
 * is divided into dashes as a straight side is, except that each end of it
 * beside a drawn side counts as half a dash (the other half is the next
 * side's), so a corner has one dash or dot, not two.
 */
static void
list_round_dashes(
	struct list_walk *walk,
	const struct list_edges *edges,
	const struct list_shape *outer)
{
	struct list_center center;
	struct list_path path;
	layout_unit width;
	int64_t length;
	int64_t extent;
	int64_t dash;
	int64_t gap;
	int64_t count;
	int64_t index;
	int64_t start;
	int64_t before;
	int64_t after;
	int dotted;
	int round;
	int side;
	int corner;

	/* The center line: the border box moved in by half of each side, each radius less half of the sides beside it. */
	center.left = (float)outer->x + (float)edges->side[CSS_LEFT] / 2.0f;
	center.top = (float)outer->y + (float)edges->side[CSS_TOP] / 2.0f;
	center.right = (float)(outer->x + outer->width) - (float)edges->side[CSS_RIGHT] / 2.0f;
	center.bottom = (float)(outer->y + outer->height) - (float)edges->side[CSS_BOTTOM] / 2.0f;
	for (corner = 0; corner < 4; corner++) {
		center.radius[corner][0] = (float)outer->radius[corner][0] -
		    (float)(corner == CSS_TOP_LEFT || corner == CSS_BOTTOM_LEFT ? edges->side[CSS_LEFT] : edges->side[CSS_RIGHT]) / 2.0f;
		center.radius[corner][1] = (float)outer->radius[corner][1] -
		    (float)(corner == CSS_TOP_LEFT || corner == CSS_TOP_RIGHT ? edges->side[CSS_TOP] : edges->side[CSS_BOTTOM]) / 2.0f;
		if (center.radius[corner][0] <= 0.0f || center.radius[corner][1] <= 0.0f) {
			center.radius[corner][0] = 0.0f;
			center.radius[corner][1] = 0.0f;
		}
	}

	/* Each side along its path. */
	for (side = 0; side < 4 && walk->error == 0; side++) {
		if (!list_side_drawn(edges, side))
			continue;
		width = edges->side[side];
		dotted = edges->style[side] == CSS_BORDER_DOTTED;
		list_dash_size(edges->style[side], width, &dash, &gap, &round);
		list_path_build(&center, side, &path);
		length = (int64_t)(path.at[path.count - 1] + 0.5f);

		/* The ends beside a drawn side are half a dash into it. */
		before = list_side_drawn(edges, (side + 3) % 4) ? dash / 2 : 0;
		after = list_side_drawn(edges, (side + 1) % 4) ? dash / 2 : 0;
		extent = length + before + after;
		count = list_dash_count(extent, dash, gap);
		if (count < 2) {
			list_round_dash(walk, outer, &path, side, width, 0, 0, 0, length, edges->color[side]);
		} else {
			/* Each dash, spread evenly from one end to the other; a dot at the start is the side before's. */
			for (index = 0; index < count && walk->error == 0; index++) {
				if (dotted && index == 0 && before > 0)
					continue;
				start = index * dash + (extent - count * dash) * index / (count - 1) - before;
				list_round_dash(walk, outer, &path, side, width, dotted, round, start, start + dash,
				    edges->color[side]);
			}
		}

		/* A square corner at the end of a dashed side has its outer square to fill. */
		corner = (side + 1) % 4;
		if (!dotted && after > 0 && (outer->radius[corner][0] == 0 || outer->radius[corner][1] == 0))
			list_round_corner(walk, outer, &center, corner, edges->color[side]);
	}
}

/*
 * Whether every corner beside a side without a width is square (a radius
 * of 0), as the corners are where a box split across lines is open.
 */
static int
list_round_open_square(
	const struct list_edges *edges,
	const struct list_shape *outer)
{
	int side;
	int corner;

	for (side = 0; side < 4; side++) {
		if (list_side_drawn(edges, side))
			continue;
		for (corner = side; corner <= side + 1; corner++) {
			if (outer->radius[corner % 4][0] != 0 && outer->radius[corner % 4][1] != 0)
				return 0;
		}
	}
	return 1;
}

/*
 * Paints the edges (a border's or an outline's) of a rounded shape.  Each
 * style is drawn as list_bands divides it, as rings of the rounded shape (a
 * double edge is two rings); sides that do not divide alike are all drawn
 * as a ring of their first band's color.  An edge whose sides with a width
 * are all dotted or dashed is drawn as dashes along its center line.
 */
static void
list_round_edges(
	struct list_walk *walk,
	const struct list_edges *edges,
	const struct list_shape *outer)
{
	struct list_shape shape;
	struct list_band bands[4][2];
	layout_unit widths[4];
	layout_unit insets[4];
	uint32_t colors[4];
	int counts[4];
	int dashed;
	int drawn;
	int uniform;
	int rings;
	int side;
	int ring;

	/* No width draws nothing. */
	if (edges->side[CSS_TOP] == 0 && edges->side[CSS_RIGHT] == 0 && edges->side[CSS_BOTTOM] == 0 && edges->side[CSS_LEFT] == 0)
		return;

	/* How each side is divided. */
	dashed = 0;
	drawn = 0;
	uniform = 1;
	rings = 0;
	for (side = 0; side < 4; side++) {
		counts[side] = 0;
		if (!list_side_drawn(edges, side))
			continue;
		drawn++;
		counts[side] = list_bands(edges, side, bands[side]);
		if (counts[side] == 0) {
			dashed++;
			uniform = 0;
		} else if (rings == 0) {
			rings = counts[side];
		} else if (rings != counts[side]) {
			uniform = 0;
		}
	}

	/* Every side with a width dotted or dashed, and square corners beside the sides without one. */
	if (dashed > 0 && dashed == drawn && list_round_open_square(edges, outer)) {
		list_round_dashes(walk, edges, outer);
		return;
	}

	/* Sides that divide alike: one ring for each band. */
	if (uniform) {
		for (ring = 0; ring < rings && walk->error == 0; ring++) {
			for (side = 0; side < 4; side++) {
				insets[side] = counts[side] > 0 ? bands[side][ring].from : 0;
				widths[side] = counts[side] > 0 ? bands[side][ring].to - bands[side][ring].from : 0;
				colors[side] = counts[side] > 0 ? bands[side][ring].color : 0;
			}
			list_inset_shape(outer, insets, &shape);
			list_round_ring(walk, &shape, widths, colors);
		}
		return;
	}

	/* Otherwise one ring over the whole border, in each side's first band's color (its own color if it has none). */
	for (side = 0; side < 4; side++) {
		widths[side] = edges->side[side];
		colors[side] = counts[side] > 0 ? bands[side][0].color : edges->color[side];
		if (edges->style[side] == CSS_BORDER_NONE || edges->style[side] == CSS_BORDER_HIDDEN)
			colors[side] = 0;
	}
	list_round_ring(walk, outer, widths, colors);
}

/* Paints the borders of a box with rounded corners (outer: its border box) as list_round_edges does. */
static void
list_round_borders(
	struct list_walk *walk,
	const struct layout_box *box,
	const struct list_shape *outer)
{
	struct list_edges edges;
	int side;

	/* The sides of the border box. */
	edges.x = outer->x;
	edges.y = outer->y;
	edges.width = outer->width;
	edges.height = outer->height;
	for (side = 0; side < 4; side++) {
		edges.side[side] = box->border[side];
		edges.style[side] = box->style->border_style[side];
		edges.color[side] = list_side_color(box, side);
	}
	list_round_edges(walk, &edges, outer);
}

/*
 * Paints a box's background color over the area its background-clip (the last layer's) leaves of the border box,
 * rounded as that is.
 */
static void
list_background_color(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct css_background_layer last_layer;
	struct list_text_fill *text_fill;
	struct list_shape fill;
	int color_clip;

	/* A transparent color paints nothing. */
	if ((box->style->background_color >> 24) == 0)
		return;
	color_clip = box->style->background_clip;
	if (box->style->background_more != NULL) {
		css_background_layer(box->style, css_background_layer_count(box->style) - 1, &last_layer);
		color_clip = last_layer.clip;
	}

	/* Cut to text, it fills the glyphs of the box's text over the border box. */
	if (color_clip == 3 && walk->fill_owner != NULL) {
		text_fill = list_fill_add(walk, box);
		if (text_fill != NULL)
			text_fill->color = box->style->background_color;
		return;
	}
	if (list_clip_shape(box, color_clip, &fill))
		list_round_fill(walk, &fill, box->style->background_color);
	else
		list_rect(walk, fill.x, fill.y, fill.width, fill.height, box->style->background_color);
}

/*
 * Paints a box's outer shadows under it, the last listed lowest (inset shadows are not drawn in this pass).  open has
 * a bit (1 << side) for each side a line's break leaves open in an inline box's span: the shadows run on through it
 * as if the box went on, and stop at its edge.
 */
static void
list_shadows(
	struct list_walk *walk,
	const struct layout_box *box,
	int open)
{
	struct list_shape border;
	int opaque;
	int index;

	/* A box without shadows paints none. */
	if (box->style->shadow_count == 0)
		return;

	/* Whether the box's background color hides all that is under its border box. */
	opaque = 0;
	if ((box->style->background_color >> 24) == 255U && box->style->background_clip == 0 && box->style->background_more == NULL)
		opaque = 1;

	/*
	 * The border box's shape, which the shadows follow, on the whole pixels
	 * its background is drawn on: at a fraction a sharp shadow would show a
	 * line along a side it does not reach past.
	 */
	list_border_shape(box, &border);
	list_whole_shape(&border);

	/* The shadows from the last to the first. */
	for (index = box->style->shadow_count - 1; index >= 0; index--) {
		if (box->style->shadows[index].inset)
			continue;
		list_shadow(walk, &border, &box->style->shadows[index], open, opaque);
	}
}

/*
 * Carries a rectangle through the sides of a border box that are open (open: a bit for each side) to beyond past
 * the box's edge there; its other sides stay.
 */
static void
list_shadow_open(
	layout_unit *x,
	layout_unit *y,
	layout_unit *width,
	layout_unit *height,
	const struct list_shape *border,
	int open,
	layout_unit beyond)
{
	int64_t right;
	int64_t bottom;

	right = (int64_t)*x + *width;
	bottom = (int64_t)*y + *height;
	if (open & (1 << CSS_LEFT))
		*x = list_shadow_unit((int64_t)border->x - beyond);
	if (open & (1 << CSS_RIGHT))
		right = (int64_t)border->x + border->width + beyond;
	if (open & (1 << CSS_TOP))
		*y = list_shadow_unit((int64_t)border->y - beyond);
	if (open & (1 << CSS_BOTTOM))
		bottom = (int64_t)border->y + border->height + beyond;
	*width = list_shadow_unit(right - *x);
	*height = list_shadow_unit(bottom - *y);
}

/* Converts a shadow's offset or spread to layout units, held within LIST_SHADOW_LENGTH_MAX pixels. */
static layout_unit
list_shadow_length(
	float px)
{
	if (px > LIST_SHADOW_LENGTH_MAX)
		px = LIST_SHADOW_LENGTH_MAX;
	if (px < -LIST_SHADOW_LENGTH_MAX)
		px = -LIST_SHADOW_LENGTH_MAX;
	return layout_from_px(px);
}

/* Brings a length in layout units that may be too large into the range of one. */
/* Clamps a 64-bit pen coordinate or advance to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
list_pen_clamp(
	int64_t value)
{
	if (value > LAYOUT_PEN_MAX)
		return LAYOUT_PEN_MAX;
	if (value < -LAYOUT_PEN_MAX)
		return -LAYOUT_PEN_MAX;
	return (layout_unit)value;
}

/* Adds two pen coordinates or advances, clamping to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
list_pen_add(
	layout_unit a,
	layout_unit b)
{
	return list_pen_clamp((int64_t)a + (int64_t)b);
}

/* Subtracts two pen coordinates or advances, clamping to [-LAYOUT_PEN_MAX, LAYOUT_PEN_MAX]. */
static layout_unit
list_pen_sub(
	layout_unit a,
	layout_unit b)
{
	return list_pen_clamp((int64_t)a - (int64_t)b);
}

static layout_unit
list_shadow_unit(
	int64_t value)
{
	if (value > INT32_MAX)
		return INT32_MAX;
	if (value < INT32_MIN)
		return INT32_MIN;
	return (layout_unit)value;
}

/*
 * Makes a copy of a blurred shadow's rounded rectangle in an arena, scaled by the two scales (the standard
 * deviation by the geometric mean of them, kept within its range).  NULL when there is no memory.
 */
static struct paint_shadow *
list_shadow_scaled(
	struct wb_arena *arena,
	const struct paint_shadow *source,
	float scale_x,
	float scale_y)
{
	struct paint_shadow *shape;
	float mean;
	int corner;

	shape = wb_arena_alloc(arena, sizeof(*shape));
	if (shape == NULL)
		return NULL;
	shape->width = (layout_unit)((float)source->width * scale_x);
	shape->height = (layout_unit)((float)source->height * scale_y);
	for (corner = 0; corner < 4; corner++) {
		shape->radius[corner][0] = (layout_unit)((float)source->radius[corner][0] * scale_x);
		shape->radius[corner][1] = (layout_unit)((float)source->radius[corner][1] * scale_y);
	}
	/* The smaller scale, so that the blur stays inside the reach the pieces were cut for on both axes. */
	mean = fminf(fabsf(scale_x), fabsf(scale_y));
	shape->deviation = (layout_unit)((float)source->deviation * mean);
	shape->inset = source->inset;
	if (shape->deviation <= 0 && source->deviation > 0)
		shape->deviation = 1;
	if (shape->deviation > PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT)
		shape->deviation = PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT;
	return shape;
}

/*
 * Paints one outer shadow: the border box's shape moved by the offset and
 * grown by the spread.  A sharp one is the shape in the color
 * (list_shadow_sharp, which takes opaque); a blurred one
 * is the rectangle around the shape, as far out as the blur reaches, in
 * pieces that leave out the border box's whole pixels, each carrying the
 * shape so that the renderer computes the Gaussian blur of it at each pixel
 * (half the color at the edge, fading to nothing outside).
 */
static void
list_shadow(
	struct list_walk *walk,
	const struct list_shape *border,
	const struct css_shadow *shadow,
	int open,
	int opaque)
{
	struct list_shape moved;
	struct list_area area;
	struct paint_shadow *shape;
	struct paint_item *item;
	layout_unit blur;
	layout_unit deviation;
	int64_t reach;
	size_t first;
	size_t index;
	int corner;
	int axis;

	/* A transparent shadow paints nothing. */
	if ((shadow->color >> 24) == 0)
		return;

	/* The shape moved and spread. */
	list_grow_shape(border, list_shadow_length(shadow->spread), &moved);
	moved.x += list_shadow_length(shadow->x);
	moved.y += list_shadow_length(shadow->y);

	/*
	 * An outer shadow is not drawn inside its border box: the shapes leave
	 * out the box's whole pixels (the box's own painting is over them).
	 * A sharp shadow is the shape in the color (to the edge of an open side).
	 */
	blur = layout_from_px(shadow->blur);
	if (blur < LAYOUT_UNIT / 2) {
		list_shadow_open(&moved.x, &moved.y, &moved.width, &moved.height, border, open, 0);
		list_shadow_sharp(walk, &moved, border, shadow->color, opaque);
		return;
	}

	/* A blurred one's shape goes on past an open side as far as the blur reaches, so that it does not fade there. */
	deviation = blur / 2;
	if (deviation > PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT)
		deviation = PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT;
	list_shadow_open(&moved.x, &moved.y, &moved.width, &moved.height, border, open, deviation * PAINT_SHADOW_REACH);

	/* A blurred shadow of an empty shape, or after an error, paints nothing. */
	if (walk->error != 0 || moved.width <= 0 || moved.height <= 0)
		return;

	/* The shape, which the pieces share. */
	shape = wb_arena_alloc(&walk->list->arena, sizeof(*shape));
	if (shape == NULL) {
		walk->error = ENOMEM;
		return;
	}
	shape->width = moved.width;
	shape->height = moved.height;
	for (corner = 0; corner < 4; corner++) {
		for (axis = 0; axis < 2; axis++)
			shape->radius[corner][axis] = moved.radius[corner][axis];
	}
	shape->deviation = blur / 2;
	if (shape->deviation <= 0)
		shape->deviation = 1;
	shape->inset = 0;
	if (shape->deviation > PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT)
		shape->deviation = PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT;

	/* The rectangle the shape reaches, to the edge of an open side, in pieces around the border box (a size that does not fit stops at the most). */
	reach = (int64_t)shape->deviation * PAINT_SHADOW_REACH;
	area.x = list_shadow_unit((int64_t)moved.x - reach);
	area.y = list_shadow_unit((int64_t)moved.y - reach);
	area.width = list_shadow_unit((int64_t)moved.width + 2 * reach);
	area.height = list_shadow_unit((int64_t)moved.height + 2 * reach);
	list_shadow_open(&area.x, &area.y, &area.width, &area.height, border, open, 0);
	if (area.width <= 0 || area.height <= 0)
		return;
	first = walk->list->items.count;
	list_rect_around(walk, &area, shadow->color, border);

	/* Each piece knows where the shape is from its own place. */
	for (index = first; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);
		item->shadow = shape;
		item->shadow_x = moved.x - item->x;
		item->shadow_y = moved.y - item->y;
	}
}

/*
 * Paints a sharp shadow: what its shape (moved: the border box's, moved and
 * spread) covers outside the border box, each pixel a curve crosses by the
 * share covered.  Under a background that hides the border box (opaque) the
 * part left out is a pixel smaller on each side, so that what is under the
 * box does not show between the two curves.
 */
static void
list_shadow_sharp(
	struct list_walk *walk,
	const struct list_shape *moved,
	const struct list_shape *border,
	uint32_t color,
	int opaque)
{
	struct list_shape hole;
	struct list_area area;
	struct paint_shadow *shape;
	int moved_round;
	int border_round;

	/* An empty shape, or one after an error, paints nothing. */
	if (walk->error != 0 || moved->width <= 0 || moved->height <= 0)
		return;

	/* Square corners are on whole pixels, and need no share. */
	area.x = moved->x;
	area.y = moved->y;
	area.width = moved->width;
	area.height = moved->height;
	moved_round = list_shape_round(moved);
	border_round = list_shape_round(border);
	if (!moved_round && !border_round) {
		list_rect_around(walk, &area, color, border);
		return;
	}

	/* The part of the border box left out. */
	hole = *border;
	if (opaque)
		list_grow_shape(border, -LAYOUT_UNIT, &hole);

	/* A box too small to leave any out has the whole shape under it. */
	if (hole.width <= 0 || hole.height <= 0) {
		list_round_fill(walk, moved, color);
		return;
	}

	/* The hole, which the pieces share. */
	shape = list_hole_shape(walk, &hole, 0);
	if (shape == NULL)
		return;

	/* The whole pixels the shape is in around the hole, cut by the shape, its edges at a fraction too. */
	area.x = list_snap_pixel(moved->x, 0);
	area.y = list_snap_pixel(moved->y, 0);
	area.width = list_snap_pixel(moved->x + moved->width, 1) - area.x;
	area.height = list_snap_pixel(moved->y + moved->height, 1) - area.y;
	if (moved_round)
		list_round_clip(walk, moved, PAINT_CLIP_EXACT);
	list_hole_around(walk, &area, color, &hole, shape);
	if (moved_round)
		list_unclip(walk);
}

/* Whether any corner of a shape is round. */
static int
list_shape_round(
	const struct list_shape *shape)
{
	int corner;

	/* A corner is round when it has a radius on both axes. */
	for (corner = 0; corner < 4; corner++) {
		if (shape->radius[corner][0] > 0 && shape->radius[corner][1] > 0)
			return 1;
	}

	/* Every corner is square. */
	return 0;
}

/* Adds the start of a clip to a rounded shape (list_unclip ends it), on whole pixels but with PAINT_CLIP_EXACT in open. */
static void
list_round_clip(
	struct list_walk *walk,
	const struct list_shape *shape,
	unsigned open)
{
	struct paint_item item;

	/* Nothing to add after an error. */
	if (walk->error != 0)
		return;

	/* The shape's rectangle and corners. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_CLIP;
	item.x = shape->x;
	item.y = shape->y;
	item.width = shape->width;
	item.height = shape->height;
	item.rounded = 1;
	item.open = open;
	memcpy(item.radius, shape->radius, sizeof(item.radius));
	walk->error = wb_vector_push(&walk->list->items, &item);
}

/*
 * Makes the hole that pieces of a color share (list_hole_around) in the
 * list's arena: a rounded rectangle whose edge is blurred by a deviation
 * (0: sharp, covered by area).  NULL after an error.
 */
static struct paint_shadow *
list_hole_shape(
	struct list_walk *walk,
	const struct list_shape *hole,
	layout_unit deviation)
{
	struct paint_shadow *shape;

	/* Nothing after an error. */
	if (walk->error != 0)
		return NULL;

	/* Allocates the shape. */
	shape = wb_arena_alloc(&walk->list->arena, sizeof(*shape));
	if (shape == NULL) {
		walk->error = ENOMEM;
		return NULL;
	}

	/* What the pieces cover is what it leaves. */
	shape->width = hole->width;
	shape->height = hole->height;
	memcpy(shape->radius, hole->radius, sizeof(shape->radius));
	shape->deviation = deviation;
	shape->inset = 1;

	/* Succeeded: the hole. */
	return shape;
}

/*
 * Fills an area but a hole (shape: list_hole_shape's of it).  The area is
 * in pieces that leave out the whole pixels of the hole as far in as its
 * blur reaches, which the color does not reach, each carrying the hole so
 * that the renderer computes the share it leaves of each pixel.
 */
static void
list_hole_around(
	struct list_walk *walk,
	const struct list_area *area,
	uint32_t color,
	const struct list_shape *hole,
	const struct paint_shadow *shape)
{
	struct list_shape inner;
	struct paint_item *item;
	layout_unit cut_x;
	layout_unit cut_y;
	size_t first;
	size_t index;
	int corner;

	/*
	 * The hole shrunk by the blur's reach, cut square (each axis in by 3/10
	 * of its largest radius puts the corners inside the curves), so that the
	 * pieces are a few rectangles.
	 */
	list_grow_shape(hole, -(shape->deviation * PAINT_SHADOW_REACH), &inner);
	cut_x = 0;
	cut_y = 0;
	for (corner = 0; corner < 4; corner++) {
		/* The hole's own radii: moving a curve in along both axes keeps it inside any ellipse's offset. */
		if (hole->radius[corner][0] > cut_x)
			cut_x = hole->radius[corner][0];
		if (hole->radius[corner][1] > cut_y)
			cut_y = hole->radius[corner][1];
		inner.radius[corner][0] = 0;
		inner.radius[corner][1] = 0;
	}
	cut_x = list_shadow_unit(((int64_t)cut_x * 3 + 9) / 10);
	cut_y = list_shadow_unit(((int64_t)cut_y * 3 + 9) / 10);
	inner.x += cut_x;
	inner.y += cut_y;
	inner.width -= 2 * cut_x;
	inner.height -= 2 * cut_y;

	/* The pieces. */
	first = walk->list->items.count;
	list_rect_around(walk, area, color, &inner);

	/* Each piece knows where the hole is from its own place. */
	for (index = first; index < walk->list->items.count; index++) {
		item = wb_vector_at(&walk->list->items, index);
		item->shadow = shape;
		item->shadow_x = hole->x - item->x;
		item->shadow_y = hole->y - item->y;
	}
}

/* A position on the nearest whole pixel, as the renderers place a rectangle. */
static layout_unit
list_whole_pixel(int64_t position)
{
	int64_t shifted;
	int64_t pixels;

	shifted = position + LAYOUT_UNIT / 2;
	pixels = shifted >= 0 ? shifted / LAYOUT_UNIT : -((-shifted + LAYOUT_UNIT - 1) / LAYOUT_UNIT);
	return list_shadow_unit(pixels * LAYOUT_UNIT);
}

/* Puts each side of a shape on its nearest whole pixel (the radii stay). */
static void
list_whole_shape(
	struct list_shape *shape)
{
	layout_unit right;
	layout_unit bottom;

	right = list_whole_pixel((int64_t)shape->x + shape->width);
	bottom = list_whole_pixel((int64_t)shape->y + shape->height);
	shape->x = list_whole_pixel(shape->x);
	shape->y = list_whole_pixel(shape->y);
	shape->width = list_shadow_unit((int64_t)right - shape->x);
	shape->height = list_shadow_unit((int64_t)bottom - shape->y);
}

/*
 * Paints a box's inset shadows over its background, the last listed lowest:
 * inside its padding box, cut by the padding box's rounded corners when it
 * has any (open as for list_shadows).
 */
static void
list_inset_shadows(
	struct list_walk *walk,
	const struct layout_box *box,
	int open)
{
	struct list_shape padding;
	int rounded;
	int index;
	int any;

	/* A box without a visible inset shadow, or an empty padding box, paints none. */
	any = 0;
	for (index = 0; index < box->style->shadow_count; index++) {
		if (box->style->shadows[index].inset && (box->style->shadows[index].color >> 24) != 0)
			any = 1;
	}
	rounded = list_clip_shape(box, 1, &padding);

	/* On the whole pixels the renderers round the background and borders to, so that a line keeps its width at a fraction. */
	list_whole_shape(&padding);
	if (!any || walk->error != 0 || padding.width <= 0 || padding.height <= 0)
		return;

	/* A rounded padding box cuts them by its corners. */
	if (rounded)
		list_round_clip(walk, &padding, 0U);

	/* The shadows from the last to the first. */
	for (index = box->style->shadow_count - 1; index >= 0; index--) {
		if (box->style->shadows[index].inset)
			list_inset_shadow(walk, &padding, &box->style->shadows[index], open);
	}
	if (rounded)
		list_unclip(walk);
}

/*
 * Paints one inset shadow: the padding box moved by the offset and shrunk
 * by the spread is a hole, and the shadow is what is left of the padding
 * box, blurred (list_hole_around).  Without a hole the padding box is in the
 * color.
 */
static void
list_inset_shadow(
	struct list_walk *walk,
	const struct list_shape *padding,
	const struct css_shadow *shadow,
	int open)
{
	struct list_shape hole;
	struct list_shape edge;
	struct list_area area;
	struct paint_shadow *shape;
	layout_unit blur;
	layout_unit deviation;
	layout_unit offset_x;
	layout_unit offset_y;
	layout_unit away_left;
	layout_unit away_right;
	layout_unit away_top;
	layout_unit away_bottom;

	/* A transparent shadow, or one after an error, paints nothing. */
	if ((shadow->color >> 24) == 0 || walk->error != 0)
		return;

	/* The hole: the padding box shrunk by the spread and moved. */
	offset_x = list_shadow_length(shadow->x);
	offset_y = list_shadow_length(shadow->y);
	list_grow_shape(padding, -list_shadow_length(shadow->spread), &hole);
	hole.x += offset_x;
	hole.y += offset_y;

	/* An open side moves the hole's edge out by the blur and the offset away from it, so that only the spread shows there. */
	edge = hole;
	blur = list_shadow_length(shadow->blur);
	away_left = offset_x > 0 ? offset_x : 0;
	away_right = offset_x < 0 ? -offset_x : 0;
	away_top = offset_y > 0 ? offset_y : 0;
	away_bottom = offset_y < 0 ? -offset_y : 0;
	list_shadow_open(&hole.x, &hole.y, &hole.width, &hole.height, &edge, open & (1 << CSS_LEFT), blur + away_left);
	list_shadow_open(&hole.x, &hole.y, &hole.width, &hole.height, &edge, open & (1 << CSS_RIGHT), blur + away_right);
	list_shadow_open(&hole.x, &hole.y, &hole.width, &hole.height, &edge, open & (1 << CSS_TOP), blur + away_top);
	list_shadow_open(&hole.x, &hole.y, &hole.width, &hole.height, &edge, open & (1 << CSS_BOTTOM), blur + away_bottom);
	if (hole.width <= 0 || hole.height <= 0) {
		list_rect(walk, padding->x, padding->y, padding->width, padding->height, shadow->color);
		return;
	}

	/* The hole, which the pieces share, with half the blur as its deviation (none for a sharp one). */
	deviation = 0;
	if (blur >= LAYOUT_UNIT / 2)
		deviation = blur / 2;
	if (deviation > PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT)
		deviation = PAINT_SHADOW_DEVIATION_MAX * LAYOUT_UNIT;
	shape = list_hole_shape(walk, &hole, deviation);
	if (shape == NULL)
		return;

	/* The padding box around it. */
	area.x = padding->x;
	area.y = padding->y;
	area.width = padding->width;
	area.height = padding->height;
	list_hole_around(walk, &area, shadow->color, &hole, shape);
}

/*
 * Finds a blurred shadow piece's rounded rectangle in pixels, scrolled:
 * normalized, as the renderers integrate the Gaussian over it.
 */
void
paint_shadow_shape(
	const struct paint_item *item,
	layout_unit scroll_y,
	struct vec_rrect *shape)
{
	const struct paint_shadow *shadow;
	int corner;

	/* The rectangle from the piece's own place. */
	shadow = item->shadow;
	shape->rect.left = layout_to_px(item->x + item->shadow_x);
	shape->rect.top = layout_to_px(item->y - scroll_y + item->shadow_y);
	shape->rect.right = shape->rect.left + layout_to_px(shadow->width);
	shape->rect.bottom = shape->rect.top + layout_to_px(shadow->height);

	/* Its corners. */
	for (corner = 0; corner < 4; corner++) {
		shape->radii[corner][0] = layout_to_px(shadow->radius[corner][0]);
		shape->radii[corner][1] = layout_to_px(shadow->radius[corner][1]);
	}
	vec_rrect_normalize(shape);
}

/* Grows a shape by an amount on every side (shrinks it when the amount is negative), its radii with it. */
static void
list_grow_shape(
	const struct list_shape *shape,
	layout_unit amount,
	struct list_shape *grown)
{
	float ratio;
	int corner;
	int axis;

	/*
	 * The rectangle, and each round corner's radii, by the amount (a square
	 * corner stays square); a radius under a growing amount grows by the
	 * amount times 1 + (r / amount - 1)^3, so that a small curve stays one
	 * (css-backgrounds section 6.1.1, as vec_rrect_spread).
	 */
	*grown = *shape;
	grown->x = list_shadow_unit((int64_t)shape->x - amount);
	grown->y = list_shadow_unit((int64_t)shape->y - amount);
	grown->width = list_shadow_unit((int64_t)shape->width + 2 * (int64_t)amount);
	grown->height = list_shadow_unit((int64_t)shape->height + 2 * (int64_t)amount);
	for (corner = 0; corner < 4; corner++) {
		for (axis = 0; axis < 2; axis++) {
			if (shape->radius[corner][axis] == 0)
				continue;
			if (amount > 0 && shape->radius[corner][axis] < amount) {
				ratio = (float)shape->radius[corner][axis] / (float)amount - 1.0f;
				grown->radius[corner][axis] = shape->radius[corner][axis] + (layout_unit)((float)amount * (1.0f + ratio * ratio * ratio));
			} else {
				grown->radius[corner][axis] = list_shadow_unit((int64_t)shape->radius[corner][axis] + amount);
			}
			if (grown->radius[corner][axis] < 0)
				grown->radius[corner][axis] = 0;
		}
	}
}

/*
 * Grows a rounded shape by an amount (less than 0 shrinks it), each round
 * corner's radii by the amount alone, however small they are; a square
 * corner stays square, and one brought to 0 on either axis is square.
 */
static void
list_outset_shape(
	const struct list_shape *shape,
	layout_unit amount,
	struct list_shape *grown)
{
	int corner;
	int axis;

	/* The rectangle. */
	*grown = *shape;
	grown->x = list_shadow_unit((int64_t)shape->x - amount);
	grown->y = list_shadow_unit((int64_t)shape->y - amount);
	grown->width = list_shadow_unit((int64_t)shape->width + 2 * (int64_t)amount);
	grown->height = list_shadow_unit((int64_t)shape->height + 2 * (int64_t)amount);

	/* Each round corner's radii. */
	for (corner = 0; corner < 4; corner++) {
		if (shape->radius[corner][0] <= 0 || shape->radius[corner][1] <= 0)
			continue;
		for (axis = 0; axis < 2; axis++)
			grown->radius[corner][axis] = list_shadow_unit((int64_t)shape->radius[corner][axis] + amount);
		if (grown->radius[corner][0] <= 0 || grown->radius[corner][1] <= 0) {
			grown->radius[corner][0] = 0;
			grown->radius[corner][1] = 0;
		}
	}
}

/*
 * Paints a box's outline: four rectangles of its width around the border box, moved out by its offset.  Around a
 * border box with round corners it follows them, its outer edge the border box grown by the offset and the width,
 * each radius by the same amount without the spread formula of a shadow (so its inner edge's radii are the border
 * box's grown by the offset).
 */
static void
list_outline(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct list_edges edges;
	struct list_shape border;
	struct list_shape outer;
	layout_unit width;
	layout_unit height;
	layout_unit thickness;
	layout_unit x;
	layout_unit y;
	uint32_t color;
	int side;

	/* A box without an outline paints none. */
	thickness = layout_from_px(box->style->outline_width);
	if (thickness <= 0)
		return;

	/* The rectangle the outline goes around. */
	x = box->x - layout_from_px(box->style->outline_offset);
	y = box->y - layout_from_px(box->style->outline_offset);
	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT] +
	    2 * layout_from_px(box->style->outline_offset);
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM] +
	    2 * layout_from_px(box->style->outline_offset);
	color = box->style->outline_color;

	/* The four sides around it in the outline's style. */
	edges.x = x - thickness;
	edges.y = y - thickness;
	edges.width = width + 2 * thickness;
	edges.height = height + 2 * thickness;
	for (side = 0; side < 4; side++) {
		edges.side[side] = thickness;
		edges.style[side] = box->style->outline_style;
		edges.color[side] = color;
	}

	/* Round corners: rings (or dashes) of the grown shape. */
	if (list_border_shape(box, &border)) {
		list_outset_shape(&border, layout_from_px(box->style->outline_offset) + thickness, &outer);
		edges.x = outer.x;
		edges.y = outer.y;
		edges.width = outer.width;
		edges.height = outer.height;
		list_round_edges(walk, &edges, &outer);
		return;
	}
	list_edges(walk, &edges);
}

/* Writes a color as #AARRGGBB. */
static void
list_color(
	struct wb_buffer *out,
	uint32_t color)
{
	/* Eight hexadecimal digits, alpha first. */
	wb_buffer_printf(out, "#%08x", (unsigned)color);
}

/* Makes the start of a clip to what a box that clips leaves of its content (layout_clip_area), on the axes the box clips. */
static void
list_clip_item(
	const struct layout_box *box,
	struct paint_item *item)
{
	struct layout_clip_area area;
	unsigned axes;

	/* A box that clips no axis has an open clip. */
	memset(item, 0, sizeof(*item));
	item->kind = PAINT_CLIP;
	axes = layout_clip_area(box, &area);
	if ((axes & LAYOUT_CLIP_X) == 0U)
		item->open |= PAINT_CLIP_OPEN_X;
	if ((axes & LAYOUT_CLIP_Y) == 0U)
		item->open |= PAINT_CLIP_OPEN_Y;
	if (axes == 0U)
		return;

	/* The rectangle, and the rounded corners, which cut where both axes are clipped. */
	item->x = area.x;
	item->y = area.y;
	item->width = area.width;
	item->height = area.height;
	item->rounded = area.rounded;
	memcpy(item->radius, area.radius, sizeof(item->radius));
}

/* Adds the start of a clip to a box's padding box. */
static void
list_clip(
	struct list_walk *walk,
	const struct layout_box *box)
{
	struct paint_item item;
	int error;

	/* Nothing to add after an error. */
	if (walk->error != 0)
		return;

	/* The clip. */
	list_clip_item(box, &item);
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

/* Adds the end of the last clip. */
static void
list_unclip(
	struct list_walk *walk)
{
	struct paint_item item;
	int error;

	/* Nothing to add after an error. */
	if (walk->error != 0)
		return;

	/* The item. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_UNCLIP;
	error = wb_vector_push(&walk->list->items, &item);
	if (error != 0)
		walk->error = error;
}

_Static_assert(LAYOUT_CLIP_DEPTH == PAINT_CLIP_DEPTH, "a layer keeps the clips the renderers keep");

/*
 * Adds the clips of the clipping boxes around a layer that it does not
 * escape (an absolute box escapes those inside its containing block, a
 * fixed one up to the box that contains it, or all of them in the viewport, and a box
 * inside one escapes what it escapes),
 * the outermost first, each scaled as the content of its box is (up to top,
 * as list_layer_scale), then those of the clip-paths around it, which none
 * escapes, and reports how many were added.  Those around the box of an open group were added before
 * that group (list_layer_groups) and are left out, but for the clips something in the group escapes:
 * turn is the turn a group of the layer opens at, which those are not added around (NULL: no group opens).
 */
static int
list_layer_clips(
	struct list_walk *walk,
	const struct layout_box *layer,
	const struct layout_box *top,
	const struct layout_stack_entry *turn)
{
	const struct layout_box *around[LAYOUT_CLIP_DEPTH];
	const struct layout_box *cut;
	const struct layout_box *up;
	size_t at;
	int count;
	int escaped;
	int clips;
	int cuts;

	/* The clipping ancestors it does not escape, nearest first, up to the one that cuts the innermost open group whole (it and those outside it are in force). */
	count = layout_layer_clips(layer, around, LAYOUT_CLIP_DEPTH);
	cut = walk->group_depth != 0 ? walk->group_cut[walk->group_depth - 1] : NULL;
	for (clips = 0; clips < count; clips++) {
		for (up = cut; up != NULL && up != around[clips]; up = layout_above(up))
			;
		if (up != NULL)
			break;
	}
	count = clips;

	/* Around a group that opens, those that cut all it will hold; the others are added in it, to each layer they cut. */
	escaped = 0;
	if (turn != NULL) {
		escaped = list_group_escaped(walk, layer, turn, around, count);
		walk->group_cut[walk->group_depth] = escaped < count ? around[escaped] : cut;
	}

	/* The clips, the outermost first, each moved as the box of the clip is. */
	for (clips = count; clips > escaped; clips--) {
		list_pin_box(walk, around[clips - 1]);
		at = walk->list->items.count;
		list_clip(walk, around[clips - 1]);
		list_clip_scale(walk, at, around[clips - 1], top);
	}

	/* The clip-paths. */
	cuts = list_layer_cuts(walk, layer, top);

	/* Reports how many there are. */
	return count - escaped + cuts;
}

/*
 * Adds the clips of the clip-paths and the clip: rect() of the boxes around a
 * layer up to top (NULL: up to the root), each scaled as the content of its
 * box is, and reports how many were added: they cut all that is inside the
 * box, wherever its containing block is.  Those of the boxes around that of
 * an open group were added before that group.  The lines of a block add those
 * of their inline boxes to what they paint: they are left out for a layer of a
 * line, and added in the group of an inline box.
 * https://drafts.fxtf.org/css-masking-1/#the-clip-path
 */
static int
list_layer_cuts(
	struct list_walk *walk,
	const struct layout_box *layer,
	const struct layout_box *top)
{
	const struct layout_box *grouped;
	const struct layout_box *up;
	size_t at;
	int count;
	int lines;
	int past;

	/* Each box up to that of the open group or the top, and past an inline box's group the inline boxes around it. */
	grouped = list_group_open(walk);
	count = 0;
	past = 0;
	lines = layer->kind == LAYOUT_INLINE || layer->kind == LAYOUT_REPLACED;
	for (up = layer; up != NULL && up != top;) {
		if (up == grouped)
			past = 1;
		up = layout_above(up);
		if (up == NULL)
			break;
		if (up->kind != LAYOUT_INLINE)
			lines = 0;
		if (past && up->kind != LAYOUT_INLINE)
			break;
		if (lines || (up->style->clip_url == NULL && up->style->clip_shape == NULL && !up->style->clip_rect))
			continue;
		list_pin_box(walk, up);
		at = walk->list->items.count;
		count += list_clip_path(walk, up);
		list_clip_scale(walk, at, up, top);
	}
	return count;
}

/*
 * Scales the clip added at an index to a box's padding box by the transform
 * scales of the box and its ancestors up to top (that one included; NULL: up
 * to the root), as the box's content is painted; a box above top is not.
 */
static void
list_clip_scale(
	struct list_walk *walk,
	size_t at,
	const struct layout_box *box,
	const struct layout_box *top)
{
	const struct layout_box *up;

	/* A box outside top keeps its clip as it is. */
	for (up = box; top != NULL && up != NULL && up != top; up = layout_above(up))
		;
	if (up == NULL || walk->error != 0)
		return;

	/* The box's own scale, then its ancestors'. */
	list_scale(walk, at, box);
	if (box != top)
		list_layer_scale(walk, at, box, top);
}

/*
 * Starts a run of items that have one pin: the items added from now on,
 * until the next run, are painted for the boxes that pin holds.  Only a
 * walk that gives pins does (the runs are told to the items when it ends).
 */
static void
list_pin_set(
	struct list_walk *walk,
	uint32_t pin)
{
	struct list_pin_run run;
	int error;

	/* A walk that gives no pins, or the pin the run has already. */
	if (!walk->pinning || walk->source == NULL || pin == walk->pin_now)
		return;

	/* The run starts at the next item. */
	run.first = walk->list->items.count;
	run.pin = pin;
	error = wb_vector_push(&walk->pin_runs, &run);
	if (error != 0) {
		walk->error = error;
		return;
	}
	walk->pin_now = pin;
}

/* Starts the run of the pin that moves a box (list_pin_set), for a walk that has the tree the box is in. */
static void
list_pin_box(
	struct list_walk *walk,
	const struct layout_box *box)
{
	uint32_t pin;

	/* The tree is read only for a walk that gives pins. */
	if (!walk->pinning || walk->source == NULL)
		return;
	pin = layout_pin_of(walk->source, box);
	list_pin_set(walk, pin);
}

/*
 * Ends a walk's pins: each item gets the pin of the run it is in (the items
 * before the first run, the pin before), and the runs are let go.  A walk that gives no
 * pins leaves its items without any (those a frame's list carried in, which
 * name the frame's own boxes, are cleared).
 */
static void
list_pin_finish(
	struct list_walk *walk,
	uint32_t before)
{
	struct list_pin_run *run;
	struct paint_item *item;
	size_t end;
	size_t index;
	size_t item_index;
	size_t at;

	/* Without pins every item has none. */
	if (!walk->pinning) {
		paint_pin_items(walk->list, 0, 0);
		wb_vector_release(&walk->pin_runs);
		return;
	}

	/* The items before the first run have the pin the walk started with. */
	end = walk->list->items.count;
	at = end;
	if (walk->pin_runs.count != 0) {
		run = wb_vector_at(&walk->pin_runs, 0);
		at = run->first;
	}
	for (index = 0; index < at && index < end; index++) {
		item = wb_vector_at(&walk->list->items, index);
		item->pin = before;
	}

	/* Each run, up to the start of the next. */
	for (index = 0; index < walk->pin_runs.count; index++) {
		run = wb_vector_at(&walk->pin_runs, index);
		at = end;
		if (index + 1U < walk->pin_runs.count)
			at = ((const struct list_pin_run *)wb_vector_at(&walk->pin_runs, index + 1U))->first;
		if (at > end)
			at = end;
		for (item_index = run->first; item_index < at; item_index++) {
			item = wb_vector_at(&walk->list->items, item_index);
			item->pin = run->pin;
		}
	}
	wb_vector_release(&walk->pin_runs);
}

/* Tells whether a pin of a laid out page moves its box (none, and one that holds nothing, do not); a roll's pin as what moves its scroller. */
static int
list_pin_moving(
	const struct layout_tree *tree,
	uint32_t pin)
{
	/* A pin of the rolled scroller moves with the page as the scroller does. */
	pin = layout_pin_outer(tree, pin);

	/* Only a pin of the tree's table. */
	if (pin == 0 || pin >= tree->pin_count)
		return 0;
	return tree->pins[pin].kind != LAYOUT_PIN_NONE;
}

/*
 * Tells whether moving the items of a list by their pins would not draw what
 * painting the page again draws: a box that moves is inside one painted
 * scaled, a group holds items of another pin than its own (or is held in one
 * of another), or a backdrop filter is over a layer (it reads what is under
 * it where that was painted).
 */
static int
list_pins_apart(
	const struct paint_list *list,
	const struct layout_tree *tree)
{
	const struct paint_item *item;
	uint32_t open[PAINT_REMAP_DEPTH];
	uint32_t pin;
	uint32_t held;
	size_t depth;
	size_t index;
	int backdrop;
	int scaled;
	int moving;
	int layers;

	/* Only a list that may be kept over scrolls is looked through, and without a pin nothing moves. */
	if (!tree->check_pins || tree->pin_count <= 1U)
		return 0;
	scaled = layout_sticky_scaled(tree);
	if (scaled)
		return 1;

	/* Each item against the pin of the group it is in. */
	depth = 0;
	backdrop = 0;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP_END) {
			if (depth != 0)
				depth--;
			continue;
		}
		if (item->kind == PAINT_CLIP || item->kind == PAINT_UNCLIP)
			continue;
		if (item->kind == PAINT_BACKDROP)
			backdrop = 1;

		/* A pin that does not move its box is none; a roll's pin is its scroller's, for a scroll of the page. */
		pin = 0;
		held = layout_pin_outer(tree, item->pin);
		moving = list_pin_moving(tree, held);
		if (moving)
			pin = held;
		if (depth != 0 && open[depth - 1U] != pin)
			return 1;
		if (item->kind != PAINT_GROUP)
			continue;
		if (depth == PAINT_REMAP_DEPTH)
			return 1;
		open[depth] = pin;
		depth++;
	}

	/* A backdrop filter over a video's layer or a frame. */
	if (backdrop) {
		layers = list_holds_layers(list);
		if (layers)
			return 1;
	}

	/* Succeeded: the pins move the items as painting again would. */
	return 0;
}

/*
 * Tells why moving the content of the rolled scroller in a list would not
 * draw what painting the page again draws: the scroller is held in a group
 * that does not move with its content (LAYOUT_ROLL_GROUP), or a group of the
 * content holds items of another pin, or a backdrop filter is over a layer
 * (LAYOUT_ROLL_NESTED); 0 when it would, and without a rolled scroller.
 */
static unsigned
list_roll_apart(
	const struct paint_list *list,
	const struct layout_tree *tree)
{
	const struct paint_item *item;
	uint32_t open[PAINT_REMAP_DEPTH];
	uint32_t base;
	uint32_t pin;
	uint32_t group;
	size_t depth;
	size_t index;
	unsigned flags;
	int backdrop;
	int layers;
	int rolled;
	int held;

	if (tree->roll_box == NULL)
		return 0U;

	/* Each item against the pin of the group it is in. */
	base = layout_roll_base(tree);
	flags = 0U;
	depth = 0;
	backdrop = 0;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_GROUP_END) {
			if (depth != 0)
				depth--;
			continue;
		}
		if (item->kind == PAINT_CLIP || item->kind == PAINT_UNCLIP)
			continue;
		if (item->kind == PAINT_BACKDROP)
			backdrop = 1;

		/* A group that stays holds content that moves, or one that moves holds items that move otherwise. */
		pin = item->pin;
		if (depth != 0) {
			group = open[depth - 1U];
			rolled = pin >= base && pin - base < tree->roll_count;
			held = group >= base && group - base < tree->roll_count;
			if (!held && rolled)
				flags |= LAYOUT_ROLL_GROUP;
			if (held && pin != group)
				flags |= LAYOUT_ROLL_NESTED;
		}
		if (item->kind != PAINT_GROUP)
			continue;
		if (depth == PAINT_REMAP_DEPTH)
			return flags | LAYOUT_ROLL_NESTED;
		open[depth] = pin;
		depth++;
	}

	/* A backdrop filter over a video's layer or a frame. */
	if (backdrop) {
		layers = list_holds_layers(list);
		if (layers)
			flags |= LAYOUT_ROLL_NESTED;
	}

	return flags;
}

/*
 * Gives what a pin moved its box down since the list was painted, to take an
 * item painted of the tree now back to where the list's items are: nothing for
 * a pin that does not move its box.  Reports 0, or EAGAIN when the list cannot
 * take it: its pins may not move it, or the move is a fraction of a pixel.
 * A roll's pin is to be the list's, and is taken back as its scroller is.
 */
static int
list_pin_moved(
	const struct paint_list *list,
	const struct layout_tree *tree,
	uint32_t pin,
	layout_unit *moved)
{
	const struct layout_pin *now;
	const struct layout_pin *had;
	uint32_t base;
	int moving;
	int differs;

	/* A pin that does not move its box leaves its items where they are. */
	*moved = 0;

	/* A roll's pin is the list's in every field (both are copies of zeroed tables), or the drawing would move the items by stale numbers. */
	base = layout_roll_base(tree);
	if (tree->roll_box != NULL && pin >= base && pin - base < tree->roll_count) {
		if (pin >= list->pin_count)
			return EAGAIN;
		now = &tree->roll_pins[pin - base];
		had = &list->pins[pin];
		differs = memcmp(had, now, sizeof(*now));
		if (differs != 0)
			return EAGAIN;
		pin = now->outer;
	}

	/* A pin that does not move its box has nothing to take back. */
	moving = list_pin_moving(tree, pin);
	if (!moving)
		return 0;
	if (pin >= list->pin_count)
		return EAGAIN;

	/* The move since the list was painted: nothing to take back when the box stands where the list has it. */
	*moved = tree->pins[pin].baked - list->pins[pin].baked;
	if (*moved == 0)
		return 0;
	if (list->pin_flags != 0U || list->pins_apart)
		return EAGAIN;
	if (*moved % LAYOUT_UNIT != 0)
		return EAGAIN;

	/* Succeeded: what the items are taken back by. */
	return 0;
}

/*
 * View transitions: a box named by the transition is painted by the images of its name only, and an image is
 * the items of what was painted of the named box (the old state, kept when it was captured) or of its live
 * state, moved and scaled from the border box it was painted in to the image's box.
 */

/*
 * Tells whether a box is a named one of the transition (the root is not: it is the page), or a captured element that
 * has its name no longer.
 */
static int
list_vt_named(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	size_t index;

	if (walk->transition == NULL || box->parent == NULL)
		return 0;
	if (layout_transition_named(box))
		return layout_transition_find(walk->transition, layout_transition_name_of(walk->transition, box)) != NULL;
	if (!box->node_element || box->pseudo != CSS_PSEUDO_ELEMENT_NONE)
		return 0;
	for (index = 0; index < walk->transition->count; index++) {
		if (walk->transition->names[index].has_new && walk->transition->names[index].new_node == box->node)
			return 1;
	}
	return 0;
}

/* Tells whether a box is not painted into what is captured: the transition's own boxes, or a named box but the one captured. */
static int
list_vt_left_out(
	const struct list_walk *walk,
	const struct layout_box *box)
{
	if (box->vt_tree)
		return walk->vt_capturing;
	if (box == walk->vt_capture)
		return 0;
	return list_vt_named(walk, box);
}

/*
 * Tells whether the paint of a node of a block's lines is left out of what is painted: it is inside a named
 * inline box that is not the one captured, or the capture is an inline box and the node is not inside it.
 */
static int
list_vt_inline_left_out(
	const struct list_walk *walk,
	const struct layout_box *node,
	const struct layout_box *block)
{
	const struct layout_box *up;

	if (!walk->vt_hide)
		return 0;
	for (up = node; up != NULL && up != block; up = up->parent) {
		if (up == walk->vt_capture)
			return 0;
		if (up->kind == LAYOUT_INLINE && list_vt_named(walk, up))
			return 1;
	}
	return walk->vt_capture != NULL && walk->vt_capture->kind == LAYOUT_INLINE;
}

/* Tells whether a box or an ancestor of it up to stop is left out. */
static int
list_vt_blocked(
	const struct list_walk *walk,
	const struct layout_box *box,
	const struct layout_box *stop)
{
	for (; box != NULL && box != stop; box = layout_above(box)) {
		if (list_vt_left_out(walk, box))
			return 1;
	}
	return 0;
}

/*
 * Opens the group of an inline box's turn (a filter's and the like) in the
 * walk that paints what is captured: it opens no groups for the layers, and
 * the lines of an inline box make none for the box whose turn they paint.
 */
static void
list_vt_group_open(
	struct list_walk *walk,
	const struct layout_stack_entry *turn)
{
	const struct layout_box *box;
	int grouped;

	/* Only an inline box's turn that paints, of a box with a group of its own. */
	box = turn->box;
	if (box->kind != LAYOUT_INLINE || turn->part == LAYOUT_STACK_BACKGROUND)
		return;
	grouped = list_effect_grouped(walk, box);
	if (!grouped || walk->error != 0)
		return;

	/* The group, held so that the lines leave the box's opacity to it. */
	walk->group_items[walk->group_depth] = walk->list->items.count;
	list_group_begin(walk, box);
	walk->groups[walk->group_depth++] = box;
}

/* Ends the group list_vt_group_open opened, if it opened one. */
static void
list_vt_group_close(
	struct list_walk *walk)
{
	const struct layout_box *box;

	if (walk->group_depth == 0)
		return;
	walk->group_depth--;
	box = walk->groups[walk->group_depth];
	list_group_end(walk, walk->group_items[walk->group_depth], box, NULL, 1, box->style->opacity);
}

/*
 * Paints the page's live content (capture NULL: all of it but the named boxes, over its canvas) or one named box
 * with what is inside it, into the walk's list in the document's coordinates.
 */
static int
list_vt_paint(
	struct list_walk *walk,
	const struct layout_box *capture)
{
	struct list_walk sub;
	struct wb_vector order;
	const struct layout_stack_entry *turn;
	const struct layout_box *layer;
	const struct layout_box *up;
	uint32_t color;
	size_t flow_index;
	size_t index;
	size_t first;
	float fade;
	int clips;
	int error;

	sub = *walk;

	/* The copy shares the walk's runs; it gives no pins (its items are in the viewport's coordinates while a transition is shown). */
	sub.pinning = 0;
	sub.vt_hide = 1;
	sub.vt_capturing = 1;
	sub.vt_capture = capture;
	sub.vt_plain = capture;
	sub.loop_groups = 0;
	sub.group_depth = 0;
	/* It paints the backgrounds it shows itself, and leaves the walk's fills as they are. */
	sub.fills = NULL;
	sub.fill_owner = NULL;
	wb_vector_init(&order, sizeof(struct layout_stack_entry));
	error = layout_stacking_order(walk->tree, &order, &flow_index);
	if (error != 0) {
		wb_vector_release(&order);
		return error;
	}
	if (capture == NULL) {
		sub.canvas_box = list_canvas(walk->tree, &color);

		/* What is around a frame shows through a document with no background, as when no transition is shown. */
		if (sub.canvas_box != NULL || !walk->transition->framed)
			list_rect(&sub, walk->tree->scroll_x, walk->tree->scroll_y, walk->tree->viewport_width, walk->tree->viewport_height, color);
		list_canvas_background(&sub, walk->tree);
		for (index = 0; index < order.count; index++) {
			if (index == flow_index)
				list_box(&sub, walk->tree->root, NULL, 0);
			turn = wb_vector_at(&order, index);
			layer = turn->box;
			if (list_vt_blocked(&sub, layer, NULL))
				continue;
			fade = list_layer_opacity(&sub, layer, NULL);
			if (fade <= LIST_OPACITY_NONE)
				continue;
			clips = list_layer_clips(&sub, layer, NULL, NULL);
			list_vt_group_open(&sub, turn);
			first = sub.list->items.count;
			list_layer_turn(&sub, turn);
			list_layer_scale(&sub, first, layer, NULL);
			if (fade < 1.0f)
				list_fade(&sub, first, fade);
			list_vt_group_close(&sub);
			while (clips > 0) {
				list_unclip(&sub);
				clips--;
			}
		}
		if (flow_index == order.count)
			list_box(&sub, walk->tree->root, NULL, 0);
	} else if (capture->kind == LAYOUT_INLINE) {
		/* A named inline box: the lines of its block, with only what is inside it. */
		const struct layout_box *block;

		sub.canvas_box = NULL;
		for (block = capture->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
			;
		if (block != NULL)
			list_lines(&sub, block, block, 0, 0, block->line_count);
	} else {
		sub.canvas_box = NULL;

		/* The captured box first: whole, or its background and borders when its content goes over its negative layers in its later turn. */
		for (index = 0; index < order.count; index++) {
			turn = wb_vector_at(&order, index);
			if (turn->box == capture)
				break;
		}
		if (index < order.count && turn->part == LAYOUT_STACK_BACKGROUND)
			list_box_part(&sub, capture, capture, 0, LIST_BOX_DECORATION);
		else
			list_box(&sub, capture, capture, 0);
		for (index = 0; index < order.count; index++) {
			turn = wb_vector_at(&order, index);
			layer = turn->box;
			if (layer == capture) {
				if (turn->part == LAYOUT_STACK_CONTENT)
					list_box_part(&sub, capture, capture, 0, LIST_BOX_INLINE);
				continue;
			}
			for (up = layout_above(layer); up != NULL && up != capture; up = layout_above(up))
				;
			if (up == NULL || list_vt_blocked(&sub, layer, capture))
				continue;
			fade = list_layer_opacity(&sub, layer, capture);
			if (fade <= LIST_OPACITY_NONE)
				continue;
			clips = list_layer_clips(&sub, layer, capture, NULL);
			list_vt_group_open(&sub, turn);
			first = sub.list->items.count;
			if (layer->kind == LAYOUT_INLINE || layer->kind == LAYOUT_REPLACED)
				list_layer_turn(&sub, turn);
			else
				list_box(&sub, layer, layer, 0);
			list_layer_scale(&sub, first, layer, capture);
			if (fade < 1.0f)
				list_fade(&sub, first, fade);
			list_vt_group_close(&sub);
			while (clips > 0) {
				list_unclip(&sub);
				clips--;
			}
		}
	}
	wb_vector_release(&order);
	if (sub.error != 0)
		return sub.error;
	return 0;
}

/* Scales a distance from a source size to a destination size. */
static layout_unit
list_vt_scale(
	layout_unit value,
	layout_unit to,
	layout_unit from)
{
	if (from <= 0 || to == from)
		return value;
	return (layout_unit)((int64_t)value * to / from);
}

/* Moves the items from an index on, painted in a source rectangle, into a destination one.  0, or ENOMEM. */
static int
list_vt_remap(
	struct paint_list *list,
	size_t first,
	const struct layout_rect *from,
	layout_unit dx,
	layout_unit dy,
	layout_unit dw,
	layout_unit dh)
{
	struct paint_item *item;
	const struct paint_shadow *shadow_from;
	struct paint_shadow *shadow_to;
	layout_unit shadow_x;
	layout_unit shadow_y;
	size_t index;
	float scale_x;
	float scale_y;
	int programmed;
	int lengths;
	int error;

	/* The scale on each axis (a map goes through it as list_scale has it). */
	scale_x = from->width > 0 ? (float)dw / (float)from->width : 1.0f;
	scale_y = from->height > 0 ? (float)dh / (float)from->height : 1.0f;
	shadow_from = NULL;
	shadow_to = NULL;
	for (index = first; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);

		/* A blurred shadow's piece scales its shadow too (the pieces of one shadow share the scaled copy). */
		shadow_x = 0;
		shadow_y = 0;
		if (item->shadow != NULL) {
			if (item->shadow != shadow_from) {
				shadow_to = list_shadow_scaled(&list->arena, item->shadow, scale_x, scale_y);
				if (shadow_to == NULL)
					return ENOMEM;
				shadow_from = item->shadow;
			}
			shadow_x = dx + list_vt_scale(item->x + item->shadow_x - from->x, dw, from->width);
			shadow_y = dy + list_vt_scale(item->y + item->shadow_y - from->y, dh, from->height);
			item->shadow = shadow_to;
		}
		item->x = dx + list_vt_scale(item->x - from->x, dw, from->width);
		item->y = dy + list_vt_scale(item->y - from->y, dh, from->height);
		if (item->shadow != NULL) {
			item->shadow_x = shadow_x - item->x;
			item->shadow_y = shadow_y - item->y;
		}

		/* A group's and a backdrop's filter lengths and programs are scaled with what they filter. */
		if ((item->kind == PAINT_GROUP || item->kind == PAINT_BACKDROP) && scale_x > 0.0f && scale_y > 0.0f) {
			programmed = paint_filters_programmed(item->filters, item->filter_count);
			lengths = list_filter_lengths(item->filters, item->filter_count);
			if (programmed || lengths) {
				error = list_item_filters_scale(&list->arena, item, scale_x, scale_y);
				if (error != 0)
					return error;
			}
		}
		if (item->kind == PAINT_GROUP && item->transformed) {
			item->map_x = dx + list_vt_scale(item->map_x - from->x, dw, from->width);
			item->map_y = dy + list_vt_scale(item->map_y - from->y, dh, from->height);
			if (scale_x > 0.0f && scale_y > 0.0f)
				list_group_map_scale(item, scale_x, scale_y);
		}
		if (item->kind != PAINT_TEXT) {
			item->width = list_vt_scale(item->width, dw, from->width);
			item->height = list_vt_scale(item->height, dh, from->height);
		}
	}
	return 0;
}

/*
 * Finds where a picture of a size goes in a replaced box's content box under object-fit and object-position:
 * the rectangle it is stretched to, from the content box's top left.
 */
static void
list_vt_fit(
	const struct layout_box *box,
	const struct layout_rect *picture,
	layout_unit *left,
	layout_unit *top,
	layout_unit *width,
	layout_unit *height)
{
	const struct css_length *position;
	float scale;
	float scale_height;
	int fit;

	fit = box->style->object_fit;
	*left = 0;
	*top = 0;
	*width = box->width;
	*height = box->height;
	if (fit == CSS_OBJECT_FIT_FILL || box->width <= 0 || box->height <= 0 || picture->width <= 0 || picture->height <= 0)
		return;
	scale = (float)box->width / (float)picture->width;
	scale_height = (float)box->height / (float)picture->height;
	if (fit == CSS_OBJECT_FIT_COVER) {
		if (scale_height > scale)
			scale = scale_height;
	} else if (fit == CSS_OBJECT_FIT_CONTAIN || fit == CSS_OBJECT_FIT_SCALE_DOWN) {
		if (scale_height < scale)
			scale = scale_height;
		if (fit == CSS_OBJECT_FIT_SCALE_DOWN && scale > 1.0f)
			scale = 1.0f;
	} else {
		scale = 1.0f;
	}
	*width = (layout_unit)((float)picture->width * scale);
	*height = (layout_unit)((float)picture->height * scale);
	position = box->style->object_position;
	*left = list_background_offset(&position[0], box->width - *width);
	*top = list_background_offset(&position[1], box->height - *height);
}

/* Paints the old or new image of a name into the box of its pseudo-element. */
static void
list_vt_image(
	struct list_walk *walk,
	const struct layout_box *box)
{
	const struct layout_transition_name *entry;
	const struct layout_box *live;
	const struct paint_picture *picture;
	struct paint_item item;
	struct layout_rect from;
	struct list_area area;
	layout_unit dx;
	layout_unit dy;
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	size_t first;
	int whole;
	int error;

	if (walk->error != 0 || walk->tree == NULL)
		return;
	entry = box->vt_old != NULL ? box->vt_old : box->vt_new;
	dx = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	dy = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* What is painted: the old picture, the page's live content, or a live box. */
	picture = NULL;
	live = NULL;
	if (box->vt_old != NULL) {
		picture = entry->old_image;
		if (picture == NULL)
			return;
		from.x = picture->x;
		from.y = picture->y;
		from.width = picture->width;
		from.height = picture->height;
	} else if (entry->new_is_root) {
		from.x = walk->tree->scroll_x;
		from.y = walk->tree->scroll_y;
		from.width = walk->tree->viewport_width;
		from.height = walk->tree->viewport_height;
	} else {
		live = layout_transition_live_box(walk->transition, walk->tree->root, entry);
		if (live == NULL)
			return;
		if (!layout_transition_box_rect(live, &from))
			return;
	}
	list_vt_fit(box, &from, &left, &top, &width, &height);

	/* The page's own picture is the viewport's, whatever lies past it. */
	whole = picture != NULL ? entry->is_root : entry->new_is_root;
	if (whole) {
		area.x = dx + left;
		area.y = dy + top;
		area.width = width;
		area.height = height;
		list_clip_rect(walk, &area);
	}

	first = walk->list->items.count;
	if (picture != NULL) {
		/* The picture's scene, kept with the list, drawn over what it covers, which goes where the box goes. */
		paint_scene_retain(picture->scene);
		error = list_picture_keep(walk->list, picture->scene);
		if (error == 0) {
			memset(&item, 0, sizeof(item));
			item.kind = PAINT_FRAME;
			item.x = picture->ink.x;
			item.y = picture->ink.y;
			item.width = picture->ink.width;
			item.height = picture->ink.height;
			item.fill_x = picture->ink.x;
			item.fill_y = picture->ink.y;
			item.fill_width = picture->ink.width;
			item.fill_height = picture->ink.height;
			item.frame = PAINT_FRAME_HELD | (uint64_t)(uintptr_t)picture->scene;
			error = wb_vector_push(&walk->list->items, &item);
		}
		if (error != 0)
			walk->error = error;
	} else {
		error = list_vt_paint(walk, live);
		if (error != 0) {
			walk->error = error;
			return;
		}
	}
	error = list_vt_remap(walk->list, first, &from, dx + left, dy + top, width, height);
	if (error != 0)
		walk->error = error;
	if (whole)
		list_unclip(walk);
}

/* Lets a list's hold on a scene go (paint_keep_add). */
static void
list_picture_let_go(
	void *owner)
{
	paint_scene_release(owner);
}

/*
 * Has a list keep a scene a frame item of it draws (PAINT_FRAME_HELD): the hold given is the list's from then on, or
 * let go when there is no memory for it.  0 or ENOMEM.
 */
static int
list_picture_keep(
	struct paint_list *list,
	struct paint_scene *scene)
{
	int error;

	/* Kept with the list, or let go. */
	error = paint_keep_add(list, scene, list_picture_let_go);
	if (error != 0)
		paint_scene_release(scene);
	return error;
}

/*
 * Makes what a list painted for a picture points at last without the page: each canvas's frame is taken, a record
 * without pixels (a video's stand-in, a picture still waited for) is copied into the list and waits no longer, as is a
 * moving picture's record, which moves no longer, nothing is live, no item names a box of the tree, and a frame of
 * another agent is drawn by its latest scene (lookup; NULL or none yet: its item goes).  An item whose canvas gives no
 * frame goes too.  0 or ENOMEM.
 */
static int
list_picture_settle(
	struct paint_list *list,
	paint_frame_lookup lookup,
	void *context)
{
	struct paint_item *items;
	struct paint_item item;
	struct img_bitmap *record;
	struct paint_scene *scene;
	layout_unit scroll_x;
	layout_unit scroll_y;
	size_t index;
	size_t kept;
	int changing;
	int error;

	items = list->items.items;
	kept = 0;
	for (index = 0; index < list->items.count; index++) {
		item = items[index];
		item.live = 0;
		item.turned_by = NULL;

		/* A canvas's record takes a frame of itself, which the picture's scene then holds. */
		if (item.image != NULL) {
			error = canvas_present(item.image);
			if (error == ENOMEM)
				return error;
			if (error != 0)
				continue;
		}

		/* A record with no pixels, or of a moving picture, is the page's to change: the picture keeps it as it is now. */
		changing = 0;
		if (item.image != NULL && item.image->hold == NULL && item.image->pixels == NULL)
			changing = 1;
		if (item.image != NULL && item.image->moving != 0)
			changing = 1;
		if (changing) {
			record = wb_arena_alloc(&list->arena, sizeof(*record));
			if (record == NULL)
				return ENOMEM;
			*record = *item.image;
			record->record = NULL;
			record->waiting = 0;
			record->moving = 0;
			item.image = record;
		}

		/* A frame of another agent is drawn as it shows now: its latest scene, at its scroll. */
		if (item.kind == PAINT_FRAME && (item.frame & PAINT_FRAME_HELD) == 0U) {
			scroll_x = 0;
			scroll_y = 0;
			scene = NULL;
			if (lookup != NULL)
				scene = lookup(context, item.frame, &scroll_x, &scroll_y);
			if (scene == NULL)
				continue;
			error = list_picture_keep(list, scene);
			if (error != 0)
				return error;
			item.frame = PAINT_FRAME_HELD | (uint64_t)(uintptr_t)scene;
			item.fill_x = scroll_x;
			item.fill_y = scroll_y;
			item.fill_width = item.width;
			item.fill_height = item.height;
		}
		items[kept] = item;
		kept++;
	}
	list->items.count = kept;
	return 0;
}

/*
 * Takes out of a picture of the page's own (the root's) the items from first on that draw only past the viewport, which
 * the picture is not shown beyond; what is in a group stays, as its filter or map may bring it in.
 */
static void
list_picture_view(
	struct paint_list *list,
	size_t first,
	const struct layout_tree *tree)
{
	struct paint_item *items;
	const struct paint_item *item;
	int64_t left;
	int64_t right;
	int64_t top;
	int64_t bottom;
	int64_t reach;
	size_t index;
	size_t kept;
	size_t depth;
	int rect;
	int outside;

	items = list->items.items;
	kept = first;
	depth = 0;
	for (index = first; index < list->items.count; index++) {
		item = &items[index];
		if (item->kind == PAINT_GROUP)
			depth++;
		else if (item->kind == PAINT_GROUP_END && depth != 0)
			depth--;

		/* Only what draws in its own rectangle outside every group may be taken out; a line's glyphs reach about its baseline. */
		outside = 0;
		rect = item->kind == PAINT_RECT || item->kind == PAINT_IMAGE || item->kind == PAINT_VIDEO || item->kind == PAINT_FRAME;
		if (depth == 0 && (rect || (item->kind == PAINT_TEXT && !item->vertical))) {
			left = item->x;
			right = (int64_t)item->x + item->width;
			top = item->y;
			bottom = (int64_t)item->y + item->height;
			if (item->kind == PAINT_TEXT) {
				reach = (int64_t)paint_item_glyph_pixels(item) * 2 * LAYOUT_UNIT;
				left -= reach;
				right += reach;
				top = (int64_t)item->y - reach;
				bottom = (int64_t)item->y + reach;
			}
			outside = right <= tree->scroll_x || left >= (int64_t)tree->scroll_x + tree->viewport_width ||
			    bottom <= tree->scroll_y || top >= (int64_t)tree->scroll_y + tree->viewport_height;
		}
		if (outside)
			continue;
		items[kept] = *item;
		kept++;
	}
	list->items.count = kept;
}

/* Orders two image records by their address (qsort). */
static int
list_picture_order(
	const void *first,
	const void *second)
{
	uintptr_t one;
	uintptr_t other;

	one = (uintptr_t)*(const struct img_bitmap *const *)first;
	other = (uintptr_t)*(const struct img_bitmap *const *)second;
	if (one < other)
		return -1;
	return one > other;
}

/*
 * Gives the memory a picture's list holds of its own: the items, their glyphs, blurred shadows, filters and filter
 * programs, and the pixels painted into the list (an image held elsewhere is not counted).  0 or ENOMEM.
 */
static int
list_picture_bytes(
	const struct paint_list *list,
	size_t *bytes)
{
	const struct paint_item *item;
	const struct paint_shadow *shadow_from;
	const struct img_bitmap *record;
	const struct img_bitmap *const *records;
	struct wb_vector painted;
	size_t total;
	size_t index;
	int filter;
	int error;

	wb_vector_init(&painted, sizeof(const struct img_bitmap *));
	shadow_from = NULL;
	total = list->items.count * sizeof(*item);
	error = 0;
	for (index = 0; index < list->items.count && error == 0; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_TEXT)
			total += item->glyph_count * sizeof(struct paint_glyph);
		if (item->shadow != NULL && item->shadow != shadow_from) {
			total += sizeof(*item->shadow);
			shadow_from = item->shadow;
		}
		for (filter = 0; item->filters != NULL && filter < item->filter_count; filter++) {
			total += sizeof(*item->filters);
			if (item->filters[filter].program != NULL)
				total += item->filters[filter].program->bytes;
		}
		record = item->image;
		if (record != NULL && record->hold == NULL && record->pixels != NULL)
			error = wb_vector_push(&painted, &record);
	}

	/* Each picture painted into the list once (the tiles of a background share one). */
	if (error == 0 && painted.count != 0U)
		qsort(painted.items, painted.count, painted.item_size, list_picture_order);
	records = painted.items;
	for (index = 0; index < painted.count && error == 0; index++) {
		if (index == 0U || records[index] != records[index - 1U])
			total += (size_t)records[index]->width * (size_t)records[index]->height * sizeof(uint32_t);
	}
	wb_vector_release(&painted);
	*bytes = total;
	return error;
}

/*
 * Captures what is painted of a box (NULL: the page's live content without its named boxes) as it is laid out
 * now: a picture whose scene holds its items, and the border box they were painted for.
 */
int
paint_transition_capture(
	const struct layout_tree *tree,
	const struct layout_transition *transition,
	const struct layout_box *box,
	paint_frame_lookup lookup,
	void *context,
	size_t room,
	struct paint_picture **out)
{
	struct paint_list list;
	struct list_walk walk;
	struct paint_picture *picture;
	struct paint_item group;
	struct paint_item *items;
	struct layout_rect rect;
	size_t bytes;
	int error;

	*out = NULL;
	paint_list_init(&list);
	memset(&walk, 0, sizeof(walk));
	walk.list = &list;
	walk.text = tree->text;
	walk.viewport_width = tree->viewport_width;
	walk.viewport_height = tree->viewport_height;
	walk.source = tree;
	walk.tree = tree;
	walk.transition = transition;

	/* What is painted, after a group which is then fitted to it and taken off: the rectangle it covers. */
	memset(&group, 0, sizeof(group));
	group.kind = PAINT_GROUP;
	error = wb_vector_push(&list.items, &group);
	if (error == 0)
		error = list_vt_paint(&walk, box);
	if (error == 0)
		error = walk.error;
	if (error == 0)
		error = list_picture_settle(&list, lookup, context);
	if (error == 0 && box == NULL)
		list_picture_view(&list, 1U, tree);
	if (error == 0) {
		list_group_fit(&walk, 0U, list.items.count);
		error = walk.error;
	}
	if (error != 0) {
		paint_release(&list);
		return error;
	}
	items = list.items.items;
	group = items[0];
	list.items.count--;
	memmove(items, items + 1, list.items.count * sizeof(*items));

	/* The places of the frames of its documents are only for a list painted again, which a picture never is. */
	list.slots.count = 0;

	/* What it holds is bounded. */
	error = list_picture_bytes(&list, &bytes);
	if (error == 0 && bytes > room)
		error = E2BIG;
	picture = NULL;
	if (error == 0) {
		picture = calloc(1, sizeof(*picture));
		if (picture == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		paint_release(&list);
		return error;
	}

	/* The list, with what it keeps, becomes the picture's scene. */
	error = paint_scene_make(&list, tree->text, &picture->scene);
	paint_release(&list);
	if (error != 0) {
		free(picture);
		return error;
	}

	/* The box it is of, and what it covers. */
	if (box == NULL) {
		picture->x = tree->scroll_x;
		picture->y = tree->scroll_y;
		picture->width = tree->viewport_width;
		picture->height = tree->viewport_height;
	} else {
		memset(&rect, 0, sizeof(rect));
		layout_transition_box_rect(box, &rect);
		picture->x = rect.x;
		picture->y = rect.y;
		picture->width = rect.width;
		picture->height = rect.height;
	}
	picture->ink.x = group.x;
	picture->ink.y = group.y;
	picture->ink.width = group.width;
	picture->ink.height = group.height;
	picture->bytes = bytes;
	*out = picture;
	return 0;
}

/* Lets go of a picture (NULL is none). */
void
paint_picture_release(
	struct paint_picture *picture)
{
	if (picture == NULL)
		return;
	paint_scene_release(picture->scene);
	free(picture);
}

/* Makes the room for the places of a list's turns in its arena (NULL without memory: the list is not cut). */
static struct paint_cuts *
list_cuts_new(
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *canvas_box,
	size_t count)
{
	struct paint_cuts *cuts;

	/* The table and a place for each turn. */
	cuts = wb_arena_zalloc(&list->arena, sizeof(*cuts));
	if (cuts == NULL)
		return NULL;
	cuts->turns = wb_arena_zalloc(&list->arena, count * sizeof(*cuts->turns));
	if (cuts->turns == NULL && count != 0)
		return NULL;

	/* What it is made of. */
	cuts->serial = tree->stack_serial;
	cuts->count = count;
	cuts->canvas_box = canvas_box;

	/* Succeeded: the places are filled as the walk goes. */
	return cuts;
}

/* Notes the place the walk is at: the next item and the pin there, or no place inside a group. */
static void
list_cut_note(
	const struct list_walk *walk,
	struct paint_cut *cut)
{
	/* A group open around the place cannot be cut through. */
	cut->first = PAINT_CUT_NONE;
	if (walk->group_depth == 0)
		cut->first = walk->list->items.count;

	/* The pin of the items painted from there. */
	cut->pin = walk->pin_now;
}

/* Moves the places a list may be cut at past an item (at) by the items added around it. */
static void
list_cuts_grow(
	struct paint_cuts *cuts,
	size_t at,
	size_t added)
{
	size_t index;

	/* Each turn's place, and those around the flow. */
	for (index = 0; index < cuts->count; index++)
		list_cut_grow(&cuts->turns[index], at, added);
	list_cut_grow(&cuts->flow, at, added);
	list_cut_grow(&cuts->end, at, added);
}

/* Moves one place by the items added around an item before it. */
static void
list_cut_grow(
	struct paint_cut *cut,
	size_t at,
	size_t added)
{
	/* No place, or one before the item. */
	if (cut->first == PAINT_CUT_NONE || cut->first <= at)
		return;
	cut->first += added;
}

/* Tells whether a list has a video's layer or a frame that may show one. */
static int
list_holds_layers(
	const struct paint_list *list)
{
	const struct paint_item *item;
	size_t index;

	/* Each item. */
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_FRAME || item->kind == PAINT_VIDEO)
			return 1;
		if (item->image != NULL && item->image->layer != 0)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Finds the runs of turns of the stacking contexts around some boxes, those
 * inside another left out, in the order of the painting.  Reports EAGAIN
 * when the list cannot be painted again in runs so.
 */
static int
list_region_runs(
	const struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_box *const *boxes,
	size_t count,
	const struct layout_stack_entry **order,
	struct wb_vector *runs)
{
	const struct paint_cuts *cuts;
	const struct layout_box *canvas;
	struct list_region_run *run;
	struct list_region_run *kept;
	struct list_region_run made;
	uint32_t color;
	size_t order_count;
	size_t flow_index;
	size_t index;
	size_t taken;
	size_t total;
	uint32_t own;
	int lends;
	int error;

	/* Only a list with places to cut at. */
	cuts = list->cuts;
	if (cuts == NULL)
		return EAGAIN;

	/* The painting order the tree keeps now (made again first when it was forgotten), which is to be the list's. */
	error = layout_stacking_kept(tree, order, &order_count, &flow_index);
	if (error != 0)
		return error;
	if (tree->stack_serial != cuts->serial || order_count != cuts->count)
		return EAGAIN;

	/* A clip or a mask a box takes from another element may change with that element, which no run here holds. */
	if (list->url_clips)
		return EAGAIN;

	/* The canvas as it was: its box, its color, the box's own color and the root's scheme. */
	canvas = list_canvas(tree, &color);
	own = 0U;
	if (canvas != NULL)
		own = canvas->style->background_color;
	if (canvas != cuts->canvas_box || color != list->canvas_color || own != list->canvas_own || list_canvas_default(tree) != list->canvas_base)
		return EAGAIN;

	/* The run of each box. */
	for (index = 0; index < count; index++) {
		if (boxes[index] == canvas)
			return EAGAIN;

		/* Borders that collapse are painted by the cells beside a box, which the box's run may leave out. */
		lends = list_region_lends_border(boxes[index]);
		if (lends)
			return EAGAIN;
		error = list_region_run_of(cuts, *order, flow_index, boxes[index], &made);
		if (error != 0)
			return error;
		error = wb_vector_push(runs, &made);
		if (error != 0)
			return error;
	}

	/* The runs in the painting order; contexts are inside one another or apart, so one inside the run before it is left out. */
	if (runs->count > 1U)
		qsort(runs->items, runs->count, sizeof(struct list_region_run), list_region_run_compare);
	taken = 0;
	total = 0;
	for (index = 0; index < runs->count; index++) {
		run = wb_vector_at(runs, index);
		if (taken != 0) {
			kept = wb_vector_at(runs, taken - 1U);
			if (run->first < kept->end)
				continue;
		}
		kept = wb_vector_at(runs, taken);
		*kept = *run;
		total += kept->stop.first - kept->start.first;
		taken++;
	}
	runs->count = taken;

	/* Painting most of the list again is no cheaper than painting it whole. */
	if (total > cuts->built / 2U)
		return EAGAIN;

	/* Succeeded: the runs to paint. */
	return 0;
}

/* Tells whether a box's borders may be painted by other boxes: a part of a table whose borders collapse. */
static int
list_region_lends_border(
	const struct layout_box *box)
{
	int display;

	/* The table itself and its cells keep the borders as resolved. */
	if (box->collapsed != NULL)
		return 1;

	/*
	 * A row or a row group of such a table offers its borders to the cells (each has the table's border-collapse).  A column's borders
	 * take no part in them as the table is laid out now: it is taken for one all the same, which costs a whole paint and no more.
	 */
	if (!box->style->border_collapse)
		return 0;
	display = box->style->display;
	return display == CSS_DISPLAY_TABLE_ROW || display == CSS_DISPLAY_TABLE_ROW_GROUP || display == CSS_DISPLAY_TABLE_COLUMN;
}

/*
 * Reports the block that paints an inline box's pieces on a line it cuts with an ellipsis (painted whole, past the
 * box's turn): the block whose lines hold the box, when it asks for an ellipsis (an anonymous block when its parent
 * does); NULL otherwise.
 */
static const struct layout_box *
list_region_cut_line(
	const struct layout_box *context)
{
	const struct layout_box *block;
	const struct layout_box *owner;

	/* Only an inline box's turn is left out of such a line. */
	if (context->kind != LAYOUT_INLINE)
		return NULL;

	/* The block whose lines hold it, and the block whose text-overflow it takes. */
	for (block = context->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL)
		return NULL;

	/* A line clamp's last line is cut whatever its block's text-overflow says. */
	if (block->clamp_line != 0)
		return block;

	/* Otherwise the block whose text-overflow it takes says. */
	owner = block;
	if (block->kind == LAYOUT_ANONYMOUS_BLOCK && block->parent != NULL &&
	    block->style->text_overflow != CSS_TEXT_OVERFLOW_ELLIPSIS)
		owner = block->parent;
	if (owner->style->text_overflow != CSS_TEXT_OVERFLOW_ELLIPSIS)
		return NULL;

	/* Its lines may be cut. */
	return block;
}

/*
 * Finds the run of turns of the nearest box around a box (the box itself
 * included) that is painted in a turn of its own, with all that is inside
 * it, and whose places the list may be cut at.  Reports EAGAIN when there is
 * none, the rest being painted with the page's flow.
 */
static int
list_region_run_of(
	const struct paint_cuts *cuts,
	const struct layout_stack_entry *order,
	size_t flow_index,
	const struct layout_box *box,
	struct list_region_run *run)
{
	const struct layout_box *context;
	const struct layout_box *from;
	const struct layout_box *block;
	size_t first;
	size_t end;
	int preserves;
	int holds;
	int inside;
	int outside;
	int scattered;

	/* A 3D rendering context's planes are listed in order of depth, so its turns do not follow one another: the whole is painted. */
	for (context = box; context != NULL; context = layout_above(context)) {
		preserves = css_style_preserves_3d(context->style);
		if (preserves)
			return EAGAIN;
	}

	/* Each box with a turn from the box outwards. */
	from = box;
	for (;;) {
		for (context = from; context != NULL; context = layout_above(context)) {
			holds = list_region_holds_turn(context);
			if (holds)
				break;
		}
		if (context == NULL)
			return EAGAIN;

		/* The next one outwards when this one's turns do not do. */
		from = layout_above(context);

		/* An inline box's pieces on a line cut with an ellipsis are painted by the block: the block's turn is taken. */
		block = list_region_cut_line(context);
		if (block != NULL) {
			from = block;
			continue;
		}

		/* Text in it that shows a background of a box outside is painted with that box. */
		outside = list_region_fill_outside(context);
		if (outside)
			continue;

		/* Its first turn (a context inside an effect has none, and is painted by what is around it), and the turns of what is in it that follow. */
		for (first = 0; first < cuts->count; first++) {
			if (order[first].box == context)
				break;
		}
		if (first == cuts->count)
			continue;
		for (end = first + 1U; end < cuts->count; end++) {
			inside = list_region_inside(order[end].box, context);
			if (!inside)
				break;
		}

		/* One that is no stacking context may have some of what is in it painted elsewhere, by its z-index. */
		scattered = list_region_scattered(order, cuts->count, first, end, context);
		if (scattered)
			continue;

		/* The normal flow painted among them is not part of the run. */
		if (first < flow_index && flow_index < end)
			return EAGAIN;

		/* Its places: where its first turn starts, and where the next turn, the flow or the turns above the flow end. */
		run->first = first;
		run->end = end;
		run->start = cuts->turns[first];
		if (end == flow_index)
			run->stop = cuts->flow;
		else if (end == cuts->count)
			run->stop = cuts->end;
		else
			run->stop = cuts->turns[end];
		if (run->start.first != PAINT_CUT_NONE && run->stop.first != PAINT_CUT_NONE)
			return 0;

		/* A group around it cannot be cut through: the next one outwards is taken. */
	}
}

/*
 * Tells whether a box is painted in a turn of its own that a run may start
 * with: a stacking context, or a block painted in its own turn without being
 * one (a positioned one with z-index: auto).
 */
static int
list_region_holds_turn(
	const struct layout_box *box)
{
	int context;

	/* A stacking context. */
	context = list_box_context(box);
	if (context)
		return 1;

	/* A block layered otherwise (an inline box's turn has only the pieces its lines give it). */
	return box->parent != NULL && box->kind == LAYOUT_BLOCK && layout_is_layered(box);
}

/* Tells whether a turn outside a run (first to end) paints something that is inside the run's box. */
static int
list_region_scattered(
	const struct layout_stack_entry *order,
	size_t count,
	size_t first,
	size_t end,
	const struct layout_box *box)
{
	size_t index;
	int inside;

	/* The turns before the run, then those after it. */
	for (index = 0; index < count; index++) {
		if (index == first)
			index = end;
		if (index >= count)
			break;
		inside = list_region_inside(order[index].box, box);
		if (inside)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Tells whether the text in the flow of a box may show a background that a
 * box around it cuts to text (list_fill_reaches).
 */
static int
list_region_fill_outside(
	const struct layout_box *box)
{
	const struct layout_box *up;
	struct css_background_layer layer;
	int count;
	int index;

	/* Each box around it, until one out of the flow, which the backgrounds outside do not reach into. */
	for (up = box; up->parent != NULL; up = up->parent) {
		if (up->out_of_flow || (up->floating != CSS_FLOAT_NONE && layout_is_layered(up)))
			return 0;
		if (up->parent->style->background_clip == 3)
			return 1;
		if (up->parent->style->background_more == NULL)
			continue;
		count = css_background_layer_count(up->parent->style);
		for (index = 0; index < count; index++) {
			css_background_layer(up->parent->style, index, &layer);
			if (layer.clip == 3)
				return 1;
		}
	}

	/* None. */
	return 0;
}

/* Tells whether a box is a context's box or inside it. */
static int
list_region_inside(
	const struct layout_box *box,
	const struct layout_box *context)
{
	const struct layout_box *up;

	/* The box's chain of the boxes around it (a box in the top layer is apart from its ancestors). */
	for (up = box; up != NULL; up = layout_above(up)) {
		if (up == context)
			return 1;
	}

	/* Not in it. */
	return 0;
}

/* Orders two runs by their first turns, the longer first of two that start together. */
static int
list_region_run_compare(
	const void *first,
	const void *second)
{
	const struct list_region_run *one;
	const struct list_region_run *other;

	one = first;
	other = second;
	if (one->first < other->first)
		return -1;
	if (one->first > other->first)
		return 1;
	if (one->end > other->end)
		return -1;
	if (one->end < other->end)
		return 1;
	return 0;
}

/*
 * Paints one run of turns again into a region of its own, as the walk of
 * the whole list would at its place.  Reports 0 with *out, EAGAIN when the
 * run cannot stand in for the list's items, or ENOMEM.
 */
static int
list_region_paint(
	const struct paint_list *list,
	const struct layout_tree *tree,
	const struct layout_stack_entry *order,
	const struct list_region_run *run,
	struct paint_region **out)
{
	struct paint_region *region;
	struct paint_list painted;
	struct list_walk walk;
	const struct layout_stack_entry *turn;
	const struct paint_item *item;
	size_t index;
	int apart;
	int error;

	/* The region. */
	*out = NULL;
	region = calloc(1, sizeof(*region));
	if (region == NULL)
		return ENOMEM;
	region->refs = 1U;
	wb_vector_init(&region->items, sizeof(struct paint_item));
	wb_vector_init(&region->holds, sizeof(struct img_hold *));
	region->at = run->start.first;
	region->first_turn = run->first;
	region->turn_count = run->end - run->first;

	/* A list of its own, its arena of small blocks, as large as the page. */
	paint_list_init(&painted);
	wb_arena_init(&painted.arena, LIST_REGION_BLOCK);
	painted.width = list->width;
	painted.height = list->height;
	painted.pin_flags = list->pin_flags;
	region->turns = wb_arena_alloc(&painted.arena, region->turn_count * sizeof(*region->turns));
	if (region->turns == NULL) {
		paint_release(&painted);
		list_region_free(region);
		return ENOMEM;
	}

	/* A walk as the loop over the layers has it there. */
	memset(&walk, 0, sizeof(walk));
	wb_vector_init(&walk.pin_runs, sizeof(struct list_pin_run));
	walk.list = &painted;
	walk.text = tree->text;
	walk.source = tree;
	walk.canvas_box = list->cuts->canvas_box;
	walk.viewport_width = tree->viewport_width;
	walk.viewport_height = tree->viewport_height;
	walk.pinning = 1;
	walk.loop_groups = 1;
	walk.pin_now = run->start.pin;
	walk.turns_end = order + run->end;

	/* The boxes that blend, and the contexts they blend within, as the whole list's walk finds them. */
	if (list->cuts->blends != 0)
		list_isolators_collect(&walk, tree->root);

	/* The turns, their places noted as the list's are. */
	for (index = run->first; index < run->end; index++) {
		turn = &order[index];
		list_groups_close(&walk, turn->box);
		region->turns[index - run->first] = PAINT_CUT_NONE;
		if (walk.group_depth == 0)
			region->turns[index - run->first] = painted.items.count;
		list_turn_paint(&walk, turn);
	}
	list_groups_close(&walk, NULL);
	list_pin_finish(&walk, run->start.pin);
	painted.url_clips = walk.url_clips;
	apart = list_pins_apart(&painted, tree);
	if (apart)
		painted.pins_apart = 1;
	painted.roll_flags |= list_roll_apart(&painted, tree);
	error = walk.error;

	/* The boxes that stay with the viewport stand where the list has them, not where a scroll since moved them to. */
	if (error == 0)
		error = list_region_unmove(list, &painted, tree);

	/* It may stand in for the list's items, filled up to as many, its pictures' records its own. */
	if (error == 0)
		error = list_region_check(list, &painted, run);
	if (error == 0)
		error = list_region_fill(&painted, run);
	if (error == 0)
		error = list_region_images(region, &painted);
	if (error != 0) {
		paint_release(&painted);
		list_region_free(region);
		return error;
	}

	/* Whether it reads what is around it. */
	for (index = 0; index < painted.items.count; index++) {
		item = wb_vector_at(&painted.items, index);
		if (item->kind == PAINT_BACKDROP || (item->kind == PAINT_GROUP && item->blend != 0))
			region->backdrops = 1;
	}

	/* The items and the arena are the region's; the rest of the list goes. */
	region->arena = painted.arena;
	region->items = painted.items;
	wb_arena_init(&painted.arena, 0);
	wb_vector_init(&painted.items, sizeof(struct paint_item));
	paint_release(&painted);

	/* Counted as list memory. */
	region->stats_bytes = wb_arena_bytes(&region->arena) + region->items.capacity * region->items.item_size;
	wb_stats_memory_add(WB_MEMORY_LIST, (int64_t)region->stats_bytes);

	/* Succeeded: the run painted again. */
	*out = region;
	return 0;
}

/*
 * Moves the items of a run painted again back to where the list has them: an
 * item of a pin that moves stands further by what the tree moved the box since
 * the list was painted, and the drawing moves it on by its pin from the
 * list's place.  Reports 0, or EAGAIN when a pin cannot be taken back so.
 */
static int
list_region_unmove(
	const struct paint_list *list,
	struct paint_list *painted,
	const struct layout_tree *tree)
{
	struct paint_item *item;
	layout_unit moved;
	size_t index;
	int error;

	/* Each item by what its pin moved; the end of a clip or a group has no place. */
	for (index = 0; index < painted->items.count; index++) {
		item = wb_vector_at(&painted->items, index);
		error = list_pin_moved(list, tree, item->pin, &moved);
		if (error != 0)
			return error;
		if (item->kind == PAINT_UNCLIP || item->kind == PAINT_GROUP_END)
			continue;
		item->y -= moved;
		if (item->transformed)
			item->map_y -= moved;
	}

	/* Succeeded: the run stands as the list's items do. */
	return 0;
}

/*
 * Tells whether the items of a run painted again may stand in for the
 * list's: no frame, video, layer's or live, waiting or moving picture, none where
 * the list has a frame's place, pins that move them only as the list's may,
 * and no backdrop in a list that may show a layer (which the whole list
 * decides).  Reports 0 or EAGAIN.
 */
static int
list_region_check(
	const struct paint_list *list,
	const struct paint_list *painted,
	const struct list_region_run *run)
{
	const struct paint_frame_slot *slot;
	const struct paint_item *item;
	size_t index;
	int large;

	/* What the region paints (a clip taken from another element is only painted whole, so that the list knows of it, and so is text a list draws enlarged). */
	if (painted->url_clips || painted->slots.count != 0)
		return EAGAIN;

	/* Its pins may move it only as the list's may. */
	if (painted->pins_apart && !list->pins_apart)
		return EAGAIN;
	if ((painted->roll_flags & ~list->roll_flags) != 0U)
		return EAGAIN;
	for (index = 0; index < painted->items.count; index++) {
		item = wb_vector_at(&painted->items, index);
		if (item->kind == PAINT_FRAME || item->kind == PAINT_VIDEO || item->live)
			return EAGAIN;
		large = list_text_large(item);
		if (large)
			return EAGAIN;
		if (item->image != NULL && (item->image->layer != 0 || item->image->waiting || item->image->moving != 0))
			return EAGAIN;
		if (item->kind == PAINT_BACKDROP && list->cuts->layers)
			return EAGAIN;
	}

	/* The frames of the list in the run's place. */
	for (index = 0; index < list->slots.count; index++) {
		slot = wb_vector_at(&list->slots, index);
		if (slot->first >= run->stop.first)
			continue;
		if (slot->first + slot->count > run->start.first || slot->first >= run->start.first)
			return EAGAIN;
	}

	/* It may. */
	return 0;
}

/*
 * Fills a run painted again up to as many items as it has in the list, with
 * items that draw nothing under the pin of its last.  Reports 0, EAGAIN
 * when it has more items than the list (the next whole painting has as
 * many), or ENOMEM.
 */
static int
list_region_fill(
	struct paint_list *painted,
	const struct list_region_run *run)
{
	const struct paint_item *last;
	struct paint_item item;
	size_t count;
	int error;

	count = run->stop.first - run->start.first;
	if (painted->items.count > count)
		return EAGAIN;

	/* An item of no size draws nothing. */
	memset(&item, 0, sizeof(item));
	item.kind = PAINT_RECT;
	item.pin = run->start.pin;
	if (painted->items.count != 0) {
		last = wb_vector_at(&painted->items, painted->items.count - 1U);
		item.pin = last->pin;
	}
	while (painted->items.count < count) {
		error = wb_vector_push(&painted->items, &item);
		if (error != 0)
			return error;
	}

	/* Succeeded: as many items as the list has there. */
	return 0;
}

/*
 * Makes a region's picture items point at copies of the records of the
 * pictures the page keeps (in the painted list's arena, which becomes the
 * region's), whose pixels the region holds; a picture of the arena (a
 * gradient's) lives as long as the region.  The items of one record share a
 * copy when they follow one another, as the tiles of a background do.
 */
static int
list_region_images(
	struct paint_region *region,
	struct paint_list *painted)
{
	const struct img_bitmap *source;
	struct img_bitmap *copy;
	struct paint_item *item;
	struct img_hold *hold;
	size_t index;
	int error;

	source = NULL;
	copy = NULL;
	for (index = 0; index < painted->items.count; index++) {
		item = wb_vector_at(&painted->items, index);
		if (item->image == NULL)
			continue;

		/* A canvas's record takes a frame of itself, which the region holds. */
		error = canvas_present(item->image);
		if (error != 0)
			return error;

		/* A picture of an arena stays as it is. */
		if (item->image->hold == NULL && item->image->pixels != NULL)
			continue;

		/* The record copied for the item before. */
		if (item->image == source) {
			item->image = copy;
			continue;
		}
		copy = wb_arena_alloc(&painted->arena, sizeof(*copy));
		if (copy == NULL)
			return ENOMEM;
		source = item->image;
		hold = img_hold_retain(source);
		if (hold != NULL) {
			error = wb_vector_push(&region->holds, &hold);
			if (error != 0) {
				img_hold_release(hold);
				return error;
			}
		}
		*copy = *source;
		copy->hold = NULL;
		copy->record = NULL;
		item->image = copy;
	}

	/* Succeeded: every picture is the region's. */
	return 0;
}

/* Frees a region no one holds: its pixels' holds, its items, its arena, and the bytes counted for them. */
static void
list_region_free(
	struct paint_region *region)
{
	struct img_hold **hold;
	size_t index;

	/* The pixels of its pictures. */
	for (index = 0; index < region->holds.count; index++) {
		hold = wb_vector_at(&region->holds, index);
		img_hold_release(*hold);
	}
	wb_vector_release(&region->holds);

	/* The items and what they point at. */
	wb_stats_memory_add(WB_MEMORY_LIST, -(int64_t)region->stats_bytes);
	wb_vector_release(&region->items);
	wb_arena_release(&region->arena);
	free(region);
}

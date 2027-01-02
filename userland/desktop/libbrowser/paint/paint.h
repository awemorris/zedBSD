/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Painting: the display list made from a laid
 * out page, and the CPU reference renderer that draws it into memory.
 *
 * The display list is the one definition of what a page looks like: the
 * GPU renderer of the window and the CPU renderer of the headless mode and
 * the tests both draw it, with the same coverage rules, so that the two
 * can be compared pixel by pixel.  Positions are the layout's units (1/64
 * of a pixel) in document coordinates; the renderers subtract the scroll.
 *
 * The first pass paints normal flow: the canvas color, each block's
 * background and borders (every style drawn solid), the text of the lines
 * with its underline, and the images of <img> elements.  Rounded corners,
 * background images, opacity and shadows come later.
 */

#ifndef KEILAND_BROWSER_PAINT_H
#define KEILAND_BROWSER_PAINT_H

#include "layout/layout.h"
#include "paint/blend.h"

struct layout_pin;
struct vec_rrect;

/*
 * The kinds of display item.
 */
enum paint_kind {
	PAINT_RECT,
	PAINT_TEXT,
	PAINT_CLIP,
	PAINT_UNCLIP,
	PAINT_IMAGE,
	/* The filters of backdrop-filter applied to what is drawn so far inside the rectangle. */
	PAINT_BACKDROP,
	/* The items up to the matching PAINT_GROUP_END are painted apart from the page (over nothing) and the filters applied to the result. */
	PAINT_GROUP,
	PAINT_GROUP_END,
	/*
	 * The document of a frame that commits apart from the list (in an agent
	 * of its own): its number (frame) and its content box (x, y, width,
	 * height), inside a clip of it.  What it shows is found by its number
	 * when the list is drawn (paint_frames_resolve); a renderer given the
	 * item itself draws nothing for it.
	 */
	PAINT_FRAME,
	/*
	 * A video that a layer below the window may show: its rectangle (after
	 * the element's fit), the layer's number, the size of the video and
	 * whether the page lets a layer show it (layer_ok).  A renderer paints
	 * a hole (transparent, by the item's opacity) where a layer shows, and
	 * black where it does not.  It does not look at layer_ok: the page asks
	 * for a layer and gives it up by that, and until the layer ended its
	 * picture is the newest there is.
	 */
	PAINT_VIDEO
};

/*
 * Why a list's items may not be moved by the drawing with another scroll
 * than the one the list was committed at (paint_list.pin_flags): the tree's
 * LAYOUT_PIN_* (0x1 to 0x4) and this one.
 */
#define PAINT_PIN_TRANSITION	0x200U	/* a view transition is shown (its items are in the viewport's coordinates) */

/* The deepest nesting of clips the renderers keep (deeper clips are ignored). */
#define PAINT_CLIP_DEPTH	64

/* The most clips with rounded corners a drawing cuts by at once (paint_clip.round). */
#define PAINT_CLIP_ROUNDS	4

/* The axes a clip item leaves open (paint_item.open). */
#define PAINT_CLIP_OPEN_X	0x1U
#define PAINT_CLIP_OPEN_Y	0x2U

/* Another bit of paint_item.open: the clip is a shape of its own (a clip-path), whose edges are not put on whole pixels. */
#define PAINT_CLIP_EXACT	0x4U

/* How many standard deviations past its shape a blurred box shadow is drawn (the Gaussian holds 0.13% beyond). */
#define PAINT_SHADOW_REACH	3

/* The most a shadow's standard deviation is, in pixels (a larger blur is drawn as this one). */
#define PAINT_SHADOW_DEVIATION_MAX	128

/*
 * A blurred box shadow's rounded rectangle (in the list's arena, shared by
 * its pieces): its size, its corners (horizontal and vertical radius of
 * each, clockwise from the top left), the Gaussian's standard deviation
 * (half the CSS blur radius, > 0; 0 for an inset one without blur, which
 * covers by area as a rounded rectangle does) and whether it is inset (the
 * pieces cover what the blurred rectangle leaves of each pixel: the shadow
 * inside the padding box around the hole the rectangle makes, or a shadow
 * without blur outside the border box).
 */
struct paint_shadow {
	layout_unit width;
	layout_unit height;
	layout_unit radius[4][2];
	layout_unit deviation;
	int inset;
};

/*
 * One glyph of a text item: the code point it draws (the text system
 * finds its face and bitmap) and its pen position from the item's origin.
 */
struct paint_glyph {
	uint32_t code_point;
	layout_unit x;
};

/* How far before a pixel's centre, in texels, a picture shown by its nearest texels is read, so that a centre on the edge of two texels reads the first of them in both renderers. */
#define PAINT_NEAREST_TIE	(1.0f / 1024.0f)

/*
 * One display item.
 *
 * A field added here is added to the comparison of items too (compare.c).
 *
 * A rectangle is filled with a color, its edges covering the pixels they
 * cross in proportion.  A text item draws its glyphs from x along baseline
 * y; a vertical item uses x as its physical baseline and advances down from
 * y.  An image item stretches its image
 * over its rectangle: each pixel takes the image's pixel under its centre
 * (no filtering), and its edges cover the pixels they cross in proportion
 * as a rectangle's do.  The image belongs to the page, which keeps it for
 * as long as the list lives.
 */
struct paint_item {
	int kind;
	/*
	 * Glyphs on a physical vertical inline axis: turned clockwise (1; its
	 * upright glyphs, TEXT_GLYPH_UPRIGHT, stand unturned at middle), or
	 * turned counterclockwise and running up from y (2).
	 */
	int vertical;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	/*
	 * An image's or a video's alpha is the opacity it is drawn with (its
	 * color is unused).  A frame item's is the canvas color of the scheme
	 * its iframe is used in (paint_frame_canvas).
	 */
	uint32_t color;
	/* The index of the pin of the box the item was painted for in the list's pins (0: none). */
	uint32_t pin;
	struct text_font font;
	const struct paint_glyph *glyphs;
	size_t glyph_count;
	/* A text item's size-adjusted size when a face makes its glyphs larger than the font's (0: none does): they reach that much further. */
	float reach;
	const struct img_bitmap *image;
	/* The texels of an image item's image stretched over its rectangle, no others sampled (texel_width 0: the whole image). */
	int texel_x;
	int texel_y;
	int texel_width;
	int texel_height;
	/* An image that is a mask: its texels' alpha covers the item's color (their colors are unused). */
	uint8_t tint;
	/* An image item scaled by the texel nearest each pixel's centre (image-rendering: pixelated or crisp-edges), not mixed from the four around it. */
	uint8_t nearest;
	/*
	 * A text item that draws its colour glyphs (an emoji font's) in their own
	 * colours (0: as a shadow or a fill, their shape in the item's colour).
	 */
	uint8_t colored;
	/*
	 * An item of the mask of the group it is in (the run right after the group's PAINT_GROUP).  1: its alpha covers what
	 * the group draws.  2: a picture at the end of the run that is painted over the group's colors, the group's alpha
	 * staying as it is.
	 */
	uint8_t masking;
	/*
	 * Not 0 for the mark that begins one layer of a mask of several (or of one whose operator, clip, origin or mode is
	 * not the initial one): 1 and the operator (enum css_mask_composite) that joins the layer onto the ones before it in
	 * the run.  A mark is a masking rectangle of no color, which draws nothing; the items after it, up to the next mark,
	 * are the layer's.
	 */
	uint8_t mask_layer;
	/* A mark's: the layer covers by the luminance of what it draws (0: by its alpha). */
	uint8_t mask_luminance;
	/* A group that is masked by the run of masking items right after it (none: it shows nothing). */
	uint8_t masked;
	/* A rectangle that is a piece of a border or an outline: a scale that does not take it to nothing leaves it no thinner than a pixel. */
	uint8_t edge;
	/* An image item showing the picture of a canvas or a video, which the page draws again while the list stands (paint_scene_renew takes its pixels as they are then). */
	uint8_t live;
	/* A clockwise vertical item's (1) distance from its baseline x to the middle of its em box, where its upright glyphs stand. */
	layout_unit middle;
	/* A backdrop item's filter functions (the box's style, kept by the page). */
	const struct css_filter *filters;
	int filter_count;
	/*
	 * A group with a filter's program (PAINT_GROUP): its box's border box's top left from the item's (x, y), from
	 * which the program's lengths are measured.
	 */
	layout_unit filter_x;
	layout_unit filter_y;
	/*
	 * A group whose picture is drawn with an opacity, after its filters and before its mask (PAINT_GROUP, faded 1; the
	 * items in it are not faded by it), and that opacity, 0 to 1.
	 */
	uint8_t faded;
	float fade;
	/* A backdrop's, a clip's or a rectangle's rounded corners (a rounded rectangle does not cover outside its curves; horizontal and vertical radius of each, clockwise from the top left), when it has any. */
	int rounded;
	layout_unit radius[4][2];
	/* A rounded rectangle's ring: it covers only this far in from its edge (a border of one width and color); 0: the whole. */
	layout_unit ring;
	/*
	 * A frame item's frame number (PAINT_FRAME), or with PAINT_FRAME_HELD the address of a scene the list holds.  The
	 * scene's rectangle (fill_x, fill_y, fill_width, fill_height) is then drawn over the item's, scaled to it, and
	 * faded by fade when faded is set.
	 */
	uint64_t frame;
	/* A video item's layer number, whether a layer may show it, and the video's size in pixels (PAINT_VIDEO). */
	uint32_t layer;
	int layer_ok;
	int video_width;
	int video_height;
	/* A clip's axes it leaves open (PAINT_CLIP_OPEN_*): its edges on them do not cut (PAINT_CLIP). */
	unsigned open;
	/* A group's blend with what is under it (PAINT_GROUP): 0 normal, 1 plus-lighter, 2 and up css_blend_names; and whether it is drawn apart over nothing (isolate), so that blends inside see only what it holds. */
	uint8_t blend;
	uint8_t isolate;
	/*
	 * A group of a transformed box (PAINT_GROUP): what is in it is mapped about the point (map_x, map_y) by map, which is
	 * a, b, c, d, e, f, g, h: w = 1 + g x + h y, x' = (a x + c y + e) / w, y' = (b x + d y + f) / w.  e to h are 0 but
	 * under a perspective (e and f in layout units, g and h for each layout unit).
	 */
	int transformed;
	float map[8];
	layout_unit map_x;
	layout_unit map_y;
	/* The box of the list's own tree whose transform a transformed group's map is (NULL: none, such as a group copied from a frame's list). */
	const struct layout_box *turned_by;
	/* The step turned_by's vector pictures were drawn larger by when the list was painted (list_magnify): a map of another step needs the list painted again. */
	float magnify;
	/* A rectangle that shows a piece of a blurred box shadow (NULL: a plain one): the shadow, whose rounded rectangle's top left is (x + shadow_x, y + shadow_y), so that moving the item moves it. */
	const struct paint_shadow *shadow;
	layout_unit shadow_x;
	layout_unit shadow_y;
	/*
	 * A text item whose glyphs show an image (image set) in place of its color: one tile of the image, its top left
	 * (fill_x, fill_y) from the item's (x, y) and its size, repeated on both axes (a clip around the item bounds an
	 * axis that does not repeat).  The color's alpha fades it.  A frame item that holds a scene (PAINT_FRAME_HELD):
	 * the rectangle of the scene drawn over the item's, which a scale of the list leaves as it is.
	 */
	layout_unit fill_x;
	layout_unit fill_y;
	layout_unit fill_width;
	layout_unit fill_height;
};

/* Whether a filter list has a filter's program (a display list's or a snapshot's, for a url() of a <filter>). */
static inline int
paint_filters_programmed(
	const struct css_filter *filters,
	int count)
{
	int index;

	/* Any of them. */
	for (index = 0; index < count; index++) {
		if (filters[index].program != NULL)
			return 1;
	}
	return 0;
}

/* Whether an image item names a rectangle of its image's texels, inside the image, to stretch over it (or else the whole image). */
static inline int
paint_item_texels(
	const struct paint_item *item)
{
	return item->texel_width > 0 && item->texel_height > 0 && item->texel_x >= 0 && item->texel_y >= 0 &&
	    item->texel_x <= item->image->width - item->texel_width && item->texel_y <= item->image->height - item->texel_height;
}

/* The whole pixel size a text item's glyphs are within twice of, from the baseline: the font's, or the larger one a size-adjusted face draws them at. */
static inline int
paint_item_glyph_pixels(
	const struct paint_item *item)
{
	int pixels;

	/* The larger of the two, rounded up. */
	pixels = (int)item->font.pixels;
	if (item->reach > (float)pixels)
		pixels = (int)item->reach + 1;
	return pixels;
}

/*
 * A run of the items of a scene's list that leaves the clips and the
 * groups as it found them, all of one pin: items first to end (not
 * included), and the rows of the document its items can draw in (top to
 * bottom, layout units at the scroll the list was painted at).  A run
 * whose items may draw anywhere (reach 0) is never passed over; nor is a
 * loose one, whatever its items draw: its clips, its groups or its pins do
 * not let it.  grouped tells that it holds a group (each one whole).
 */
struct paint_span {
	size_t first;
	size_t end;
	int64_t top;
	int64_t bottom;
	int reach;
	int loose;
	int grouped;
};

/*
 * Items of a scene, from first to end (not included), that are not those
 * at the same indices of the scene it was made of.  slot tells that they
 * are those of a plain slot (struct paint_frame_slot), which every scene
 * made again (paint_scene_reframe) writes itself.
 */
struct paint_edit {
	size_t first;
	size_t end;
	int slot;
};

/* How many of these a scene made of a list keeps: with one, a drawing that ends a moment late now and then would have the next room made anew. */
#define PAINT_SCENE_SPARES	2

/*
 * The items of a scene no one draws or keeps any longer, for the next
 * scene made of the same list to write its own over: count of them in a
 * room for capacity, those of the scene of the number state (0: of none,
 * they are not to be read).
 */
struct paint_sheet {
	struct paint_item *items;
	size_t count;
	size_t capacity;
	uint64_t state;
};

/*
 * Where the document of an <iframe> was painted into a list (list_frame): the
 * iframe element and the size and zoom its frame was asked at, the frame
 * (held by the list's frames), the content box's top left the items were
 * moved to, whether a layer may show its videos there, and its items: count
 * of them from first, its canvas first when it gave one.  plain tells that
 * the items are the frame's as list_frame put them in, all of the pin pin
 * (nothing done to them after: no fade, scale or filter): a scene made of
 * the list may then take another frame's items in their place
 * (paint_scene_reframe).  An iframe that showed no document of the page's,
 * or one committed apart, has a slot without a frame or items.
 */
struct paint_frame_slot {
	const struct dom_element *element;
	struct paint_frame *frame;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	float zoom;
	/* The canvas color of the scheme the iframe is used in. */
	uint32_t base;
	int layers_ok;
	size_t first;
	size_t count;
	uint32_t pin;
	int plain;
	/* A frame that painted nothing there (frame NULL, no items): the number of the frame committed apart it showed, or 0. */
	uint64_t remote;
	/* Whether a group of the list holds the slot (what it draws may then show beyond its content box). */
	int grouped;
	/* The step of the scene that painted the slot's frame anew (paint_scene_step; 0: the scene of the list did). */
	unsigned changed;
};

/* The place of a turn inside a group, where a list cannot be cut (struct paint_cut.first). */
#define PAINT_CUT_NONE	SIZE_MAX

/* The most runs painted again a scene holds, and so the most boxes painted again at once (past it, the page is painted whole, which holds none). */
#define PAINT_REGIONS_MAX	256U

/* A place a list may be cut at: the index of the first item painted from there (PAINT_CUT_NONE: inside a group), and the pin there. */
struct paint_cut {
	size_t first;
	uint32_t pin;
};

/*
 * Where a list may be cut between the turns of its tree's painting order,
 * so that the turns of one box can be painted again alone
 * (paint_regions_make).  In the list's arena; read and written only by the
 * thread that paints the page.
 */
struct paint_cuts {
	/* The painting order it was made of (layout_tree.stack_serial), and its turns. */
	uint64_t serial;
	size_t count;
	/* Each turn's place, the place before the normal flow, and the place after the last turn above the flow. */
	struct paint_cut *turns;
	struct paint_cut flow;
	struct paint_cut end;
	/* The items paint_build made (the focus ring, the caret and the scroller's place are added after). */
	size_t built;
	/* The box that gave the canvas its background (NULL: none). */
	const struct layout_box *canvas_box;
	/* How many boxes of the tree blend with what is under them. */
	int blends;
	/* Whether the list has a video's layer or a frame that may show one. */
	int layers;
	/* Whether the list has items after those built (paint_scene_make sets it: the scene's items may be gone when it is asked). */
	int tail;
};

/*
 * A run of a list painted again alone, the turns of one box
 * (paint_regions_make).  Kept by the scenes whose items point into it
 * (refs, changed atomically: a scene is let go on the drawing thread too).
 */
struct paint_region {
	unsigned refs;
	/* The glyphs, the gradients and the copies of the image records its items point at. */
	struct wb_arena arena;
	/* As many items as the run has in the list. */
	struct wb_vector items;
	/* The pixels its pictures show (struct img_hold *). */
	struct wb_vector holds;
	/* The run's first item, in the indices of the page's list. */
	size_t at;
	/* The turns it paints, and where each starts in its items (PAINT_CUT_NONE: inside a group). */
	size_t first_turn;
	size_t turn_count;
	size_t *turns;
	/* Whether it has backdrops or blending groups (which read what is drawn around them). */
	int backdrops;
	/* The bytes of its arena and items counted as the process's list memory. */
	size_t stats_bytes;
};

/*
 * Something the items of a list point into that the list holds (such as a
 * tile of a PDF's pages): let go with the list, on the thread that frees it.
 */
struct paint_keep {
	void *owner;
	void (*release)(void *owner);
};

/*
 * The content box of a replaced element for what draws its content itself
 * (dom_document.pdf_paint): where it is in the list and how large, and the
 * zoom of its styles.
 */
struct paint_box {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	float zoom;
};

/*
 * A display list: the items in painting order, the arena their glyphs
 * live in, the color under everything and the size of the document.
 *
 * A group's filter list and the programs in it are never changed once an
 * item points to them: they live in the list's arena, or in the arena of a
 * frame's list, which the list keeps (frames) as long as its items.  Scaling
 * or copying a group makes its own copy in the arena of the list it goes
 * into, and a view transition's picture is a scene of its own, which each list
 * that draws it keeps, so nothing of a list released is pointed to by another
 * list or a drawing.
 */
struct paint_list {
	struct wb_arena arena;
	struct wb_vector items;
	uint32_t canvas_color;
	layout_unit width;
	layout_unit height;
	/* The color the document gave the canvas itself (the root's or the body's background-color; alpha 0: none), which a frame shows over the page. */
	uint32_t canvas_own;
	/* The canvas color of the scheme the document's root is used in: a frame shows it where its iframe is used in the other scheme (0: a frame that never does). */
	uint32_t canvas_base;
	/* Whether a box painted is clipped by the shape of an element elsewhere (clip-path: url()) or masked by a <mask> element (mask: url()), which a change to that element moves. */
	int url_clips;
	/* Whether the items draw the caret of a kana input as a block over a character, so that no line is drawn for it. */
	int caret_blocked;
	/* The documents of <iframe> elements painted into the items: each its list, which the items point into (struct paint_frame *). */
	struct wb_vector frames;
	/* Where each of them was painted into the items, in the items' order (struct paint_frame_slot). */
	struct wb_vector slots;
	/* The bytes of the arena and the item vector counted as the process's list memory when the list was built (paint_release gives them back). */
	size_t stats_bytes;
	/* Why the drawing may not scroll the list's items by a scroll other than the committed one (PAINT_PIN_*; 0: it may). */
	unsigned pin_flags;
	/* Moving the items by their pins would not draw what painting the page again draws. */
	int pins_apart;
	/* How far the boxes that stay with the viewport move for another scroll, by the items' pin (in the arena; pins[0] is none; a drawing's resolved list has none: the scene's list is the one to read). */
	const struct layout_pin *pins;
	uint32_t pin_count;
	/* The pin of the content of the scroller the drawing may move (a LAYOUT_PIN_ROLL of pins; 0: none), and why it may not (LAYOUT_ROLL_*; 0: it may). */
	uint32_t roll;
	unsigned roll_flags;
	/* The places of the rolled scroller's scroll its content is in the list for. */
	layout_unit roll_low;
	layout_unit roll_high;
	/* The runs its items fall in, in order (in the arena, made with its scene or, for a drawing's resolved list, with the drawing; NULL: none, every item is walked). */
	const struct paint_span *spans;
	size_t span_count;
	/*
	 * The list a scene was made of, which the scenes renewed from it share (0: none, such as a drawing's resolved
	 * list): lists of one lineage have the same items but for the pictures of their live ones, which are those of
	 * live (in order, the scene's, struct paint_scene_live).
	 */
	uint64_t lineage;
	const struct paint_scene_live *live;
	size_t live_count;
	/* Where runs of it may be painted again alone (in the arena; NULL: it is painted again whole). */
	struct paint_cuts *cuts;
	/* What the items point into that the list holds (struct paint_keep), let go with it. */
	struct wb_vector keeps;
	/* What the frame's url() programs may cost, which a renderer sets on its own copy of the list (NULL: every one runs). */
	struct paint_budget *budget;
};

/* The ink a character reads in on a ground of a color (0xAARRGGBB): black or white, whichever contrasts more. */
uint32_t paint_contrast_ink(uint32_t ground);

/* Gives a list something to let go with it; 0 or ENOMEM (the caller then still holds it). */
static inline int
paint_keep_add(
	struct paint_list *list,
	void *owner,
	void (*release)(void *owner))
{
	struct paint_keep keep;
	int error;

	/* The entry, at the end. */
	keep.owner = owner;
	keep.release = release;
	error = wb_vector_push(&list->keeps, &keep);
	return error;
}

/* One frame's document painted into a list: kept as long as the list is. */
struct paint_frame {
	/* The scroll the document was laid out at when it was painted (its items are placed by it). */
	layout_unit scroll_x;
	layout_unit scroll_y;
	struct paint_list list;
	/* The lists and the page's cache that hold it; it is freed when the last lets go (changed atomically: a scene lets go on the drawing thread). */
	unsigned refs;
	/* Whether a box painted has a touch-action other than auto or is a slider's (told once, as the frame is made: its boxes do not change). */
	int touch_actions;
};

/* Lets go of a reference to a frame (the last frees it). */
void paint_frame_release(struct paint_frame *frame);

/*
 * A display list taken from the page that built it (paint_scene_make), to
 * be drawn on another thread: its items point only into its arena, into the
 * documents of its frames (which it holds), and at copies of the image
 * records over pixels it holds; faces holds the font files of the text
 * system it was built with (face by face, NULL for a face not open), from
 * which a drawing thread opens faces of its own.  It is not changed once
 * made, but for its items and the pixels of its live images, which go
 * when no one draws or keeps it any longer while scenes made of it still
 * share the rest (the room of its items may then be the next scene's).  refs counts its
 * holders (users, and the renewed scenes that share it) and users those
 * that draw or keep it (paint_scene_retain); both are changed atomically
 * (it is let go on the drawing thread too).
 */
struct paint_scene {
	unsigned refs;
	unsigned users;
	struct paint_list list;
	struct wb_vector holds;
	/*
	 * The holds on the pixels of the records only its live items show (struct img_hold *): they go when no one draws
	 * or keeps it any longer, as its items do, for the scenes renewed from it hold pictures of their own.
	 */
	struct wb_vector live_holds;
	struct text_bytes *faces[TEXT_FACES];
	/* The measures each face's @font-face rule overrides, which the drawing thread opens it with. */
	struct text_adjust adjust[TEXT_FACES];
	/* The scene a renewed one shares its arena, frames and pins with (held; NULL: none, the scene is made of a list). */
	struct paint_scene *base;
	/*
	 * The live image items, the canvases and videos the page draws again and the pictures still waiting for their
	 * pixels (struct paint_scene_live: the items whose picture may still change, none when nothing can), and whether
	 * the scene may be renewed (no video layer's hole).
	 */
	struct wb_vector live;
	int renewable;
	/* Whether a picture of the scene may be drawn again in part where only its live images changed (no video, no layer's hole), and whether it has backdrops (which read what is drawn around them). */
	int partial;
	int backdrops;
	/* Whether its list has frame items (PAINT_FRAME) for a drawing to resolve. */
	int framed;
	/*
	 * Whether it was made of another with its frames painted anew, the maps of some groups given again, runs of its
	 * list painted again, or more than one of these (paint_scene_reframe): its items are not those of its base (the
	 * scene made of the list), and the scenes renewed from it share it in place of that one.
	 */
	int reframed;
	/* How many scenes made of others so lead from its base to it (0: made of a list). */
	unsigned step;
	/*
	 * The last of those steps whose scene differs from the scene it was made of outside its frames, in the pictures of its
	 * live items (made of a renewed one, or taking pictures that changed since) or in the maps of its groups: a drawing of
	 * a step before it is not drawn again in part.
	 */
	unsigned pictured;
	/*
	 * The records of the pictures that stopped waiting while the scene's list stood (struct paint_scene_picture *,
	 * held, each with its pixels): the items of a renewed scene, and of the scenes renewed from it, point at them.
	 */
	struct wb_vector pictures;
	/*
	 * The number of the scene's items among those of the scenes that lead back to one scene made of a list (which
	 * is 1), or 0 while they are not made.
	 */
	uint64_t state;
	/* The room the items of a scene made of another are in, which goes to spare with them (NULL: made of a list, or no items). */
	struct paint_sheet *sheet;
	/*
	 * In a scene made of a list: the items of the last of the scenes that lead back to it that no one draws or keeps
	 * any longer, the latest first, for the next ones to be made (changed atomically: a scene is let go on the drawing
	 * thread too; NULL: none), and what the last of those scenes changed (read and written only by the thread that
	 * makes them).
	 */
	struct paint_sheet *spares[PAINT_SCENE_SPARES];
	struct paint_scene_history *history;
	/*
	 * The runs painted again that its items point into (struct paint_region *, held): those of the scene it was made
	 * of that its own items still use, and those painted for it, which start at repainted.
	 */
	struct wb_vector regions;
	size_t repainted;
};

/*
 * A live image item of a scene: its index, the record of the page it was copied from, whether it is a picture that
 * waits for its pixels (the page puts them into the same record when they come; the scene renewed then takes them
 * into a record of its pictures and leaves the item out of its live ones), and whether a change of its picture may
 * show beyond its rectangle.
 */
struct paint_scene_live {
	size_t index;
	const struct img_bitmap *source;
	int pending;
	/* Inside a group, whose filters or map may show a change of its picture beyond its rectangle, or not an image item (whose rectangle need not bound what its picture fills). */
	int spread;
};

/*
 * Finds the latest scene of a frame committed apart (PAINT_FRAME), held for
 * the caller, and how far its document is scrolled; NULL when it has none
 * yet.  Called on the drawing thread.
 */
typedef struct paint_scene *(*paint_frame_lookup)(void *context, uint64_t frame, layout_unit *scroll_x, layout_unit *scroll_y);

/* A frame item whose frame is a scene the list holds (a view transition's picture): the rest of the number is its address. */
#define PAINT_FRAME_HELD	(UINT64_C(1) << 63)

/*
 * Takes a picture of what is painted of a box (NULL: the page's live content without its named boxes), with the latest
 * scenes of the frames of other agents it shows (lookup, NULL: none), which may hold at most room bytes.  Reports 0,
 * E2BIG (more than room), ENOMEM or the painting's error.
 */
int paint_transition_capture(const struct layout_tree *tree, const struct layout_transition *transition, const struct layout_box *box, paint_frame_lookup lookup, void *context, size_t room, struct paint_picture **out);
void paint_picture_release(struct paint_picture *picture);

/*
 * What one drawing of a scene draws (paint_frames_resolve): when the
 * scene has frame items (resolved), a list of its items with each frame
 * item replaced by its frame's scene, moved to the item's box, which
 * points into the scenes it holds (held, struct paint_scene *) and whose
 * glyphs take their faces from faces (the scene's, with the frames' web
 * faces put in the web faces the scene leaves free).  The drawing's holds
 * are kept until the work recorded from it is done.
 */
struct paint_drawing {
	int resolved;
	struct paint_list list;
	struct wb_vector held;
	struct text_bytes *faces[TEXT_FACES];
	struct text_adjust adjust[TEXT_FACES];
};

/*
 * The hole a renderer made for a layer in one drawing, in the target's
 * pixels (x, y, width, height), and the part of the video it shows as the
 * share of the video's rectangle (src_x and src_y from its top left, and
 * src_width and src_height, each from 0 to 1).
 */
struct paint_video_layer {
	uint32_t id;
	int x;
	int y;
	int width;
	int height;
	double src_x;
	double src_y;
	double src_width;
	double src_height;
};

/* The colour matrix of a video's planes (struct paint_video_planes.colour). */
#define PAINT_VIDEO_601		0
#define PAINT_VIDEO_709		1
#define PAINT_VIDEO_2020	2

/*
 * The planes of a video's picture in the CPU's memory, for a renderer that
 * draws them itself: luma is height rows of width bytes, chroma
 * (height + 1) / 2 rows of (width + 1) / 2 pairs (Cb, then Cr), both pitch
 * bytes apart.  colour is PAINT_VIDEO_*.  serial tells one picture from
 * another (no bitmap has it either); the pointers live until the drawing
 * ends.  The planes are stored as the stream has them and shown turned by
 * turn quarter turns clockwise (0 to 3).
 */
struct paint_video_planes {
	const uint8_t *luma;
	const uint8_t *chroma;
	size_t pitch;
	uint32_t width;
	uint32_t height;
	int colour;
	int full_range;
	uint64_t serial;
	unsigned turn;
};

/*
 * What a renderer is told about the layers of a drawing and what it tells
 * back.  ready lists the numbers of the layers that have a picture and may
 * be shown (a video item of a layer not in it is painted black); each
 * hole painted is added to layers, up to capacity of them (an item that
 * does not fit is painted black), and count is how many were.  A drawing
 * given no state paints every video black.
 *
 * picture (when set) gives the picture a layer shows that the CPU holds,
 * scaled to a size in pixels (one without pixels for a video no picture has
 * come for, which draws nothing; NULL for none: only the GPU holds the
 * layer's picture, or it could not be scaled).  A video item whose layer has no hole in the
 * drawing is painted as an image of it; the bitmap it returns lives until
 * the drawing ends (and is read by the drawing's thread only).
 *
 * planes (when set) gives the planes of the same picture instead, with
 * picture_context as its context: 1 when this picture is to be drawn from
 * its planes, 0 for a renderer to ask picture.  A layer keeps the same
 * picture, and so the same serial, for one drawing.
 */
struct paint_video_state {
	const uint32_t *ready;
	size_t ready_count;
	struct paint_video_layer *layers;
	size_t capacity;
	size_t count;
	const struct img_bitmap *(*picture)(void *context, uint32_t layer, int width, int height);
	void *picture_context;
	int (*planes)(void *context, uint32_t layer, struct paint_video_planes *planes);
};

/*
 * A bitmap the CPU renderer draws into: width by height pixels, each
 * 0xAARRGGBB, rows top to bottom.  The alpha is opaque except in the holes
 * of the video layers (PAINT_VIDEO), where it is 0 (between 0 and 255
 * where the rounded corners of a clip cross a hole's pixel) with the colors
 * premultiplied by it.
 */
struct paint_bitmap {
	uint32_t *pixels;
	int width;
	int height;
	/* Set by paint_software_at: the frame budget's answers it was drawn with (which url() programs were left out, 0 for none). */
	uint64_t answers;
};

/*
 * A clip's rounded corners while a list is drawn: its rectangle in the
 * target's pixels (the document scrolled) and each corner's radii,
 * horizontal then vertical (CSS_TOP_LEFT and on).
 */
struct paint_clip_round {
	float left;
	float top;
	float right;
	float bottom;
	float radius[4][2];
};

/*
 * One clip while a list is drawn: its rectangle in the target's pixels
 * (the document scrolled), and the same rounded to whole pixels, which
 * glyphs (drawn on whole pixels) are clipped by, and the rounded corners
 * of the clips it is inside (the outermost first; those past
 * PAINT_CLIP_ROUNDS do not cut).
 */
struct paint_clip {
	float left;
	float top;
	float right;
	float bottom;
	int pixel_left;
	int pixel_top;
	int pixel_right;
	int pixel_bottom;
	int round_count;
	struct paint_clip_round round[PAINT_CLIP_ROUNDS];
};

/*
 * The clips a renderer is inside while it draws a list: a stack whose top
 * is the intersection of every clip started and not ended (the first entry
 * is the whole target).  Clips nested deeper than the stack holds are
 * counted but do not narrow it.
 */
struct paint_clips {
	struct paint_clip stack[PAINT_CLIP_DEPTH + 1];
	int depth;
	int ignored;
};

/*
 * A picture of what was painted of an element (or of the page without its named elements) for a view transition,
 * which outlives the page it was taken of: a scene of its own (held), the border box it is of and the rectangle
 * its items cover (ink, which may reach past the box: shadows, blurs), in the coordinates it was painted in, and
 * the memory it holds.  A list draws it by a frame item whose frame is the scene (PAINT_FRAME_HELD).
 */
struct paint_picture {
	struct paint_scene *scene;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	struct layout_rect ink;
	size_t bytes;
};

/*
 * The scroll a list is drawn at: every item moved up by scroll_y and, with
 * pins, an item that has one moved back by how far its pin moves its box at
 * pin_scroll beyond what the list was painted with.  pins NULL: every item
 * at scroll_y.  With roll_set, the items of the scroller the list's roll
 * names move also as that scroller scrolls to roll_y.
 */
struct paint_scroll {
	layout_unit scroll_y;
	layout_unit pin_scroll;
	const struct layout_pin *pins;
	uint32_t pin_count;
	/* Where the scroller the list's roll names is drawn scrolled to (roll_set 0: where it was painted). */
	layout_unit roll_y;
	int roll_set;
};

/* The most boxes a box's drawing over a list is opened in (paint_around_begin): its clipping boxes, its own, and the boxes that transform it. */
#define PAINT_AROUND_DEPTH	(PAINT_CLIP_DEPTH + 1 + 16)

/*
 * What is opened around a box's drawing over a list (paint_around_begin):
 * for each box, the outermost first, where its items start, its group's item
 * (one that turns or filters what is in it) and whether it clips or scales;
 * and where the first box's items start and the opacity of all the boxes, which
 * fades what is drawn inside.
 */
struct paint_around_box {
	const struct layout_box *box;
	size_t start;
	size_t group;
	unsigned char grouped;
	unsigned char clipped;
	unsigned char scaled;
};

struct paint_around {
	struct paint_around_box boxes[PAINT_AROUND_DEPTH];
	int count;
	size_t first;
	float fade;
};

/* The one axis a linear gradient's color changes along (paint_gradient_axis; its bitmap may be one pixel across the other), 0 for both. */
#define PAINT_GRADIENT_ALONG_X	1
#define PAINT_GRADIENT_ALONG_Y	2

/* One row an open select picker shows: its text (UTF-16, as shown), the room before it, and how it is drawn. */
struct paint_picker_row {
	const uint16_t *text;
	size_t length;
	layout_unit indent;
	int bold;		/* an optgroup's label */
	int disabled;
	int active;		/* the highlighted row */
	const uint16_t *aside;	/* a suggestion's label, at the right in grey (NULL: none) */
	size_t aside_length;
	layout_unit aside_width;
	layout_unit text_width;	/* the text's, which the aside keeps clear of */
	int has_swatch;		/* a colour's row has a swatch of it before the text */
	uint32_t swatch;
};

/*
 * The open picker of a select, as the page placed it: its border box, a row's
 * height, the frame's and the scroll thumb's width (0: every row shows), the
 * rows that show, and where they are among all: the first of them (first),
 * how much of it is above the list (offset), how many whole rows fit (shown)
 * and all of them (total).  With an offset the rows include a part of one more.
 */
struct paint_picker {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit row;
	layout_unit border;
	layout_unit thumb;
	float zoom;
	struct text_font plain;
	struct text_font bold;
	int rtl;
	const struct paint_picker_row *rows;
	long count;
	long first;
	long total;
	layout_unit offset;
	long shown;
};

/* How one cell of a calendar is drawn. */
#define PAINT_CALENDAR_ACTIVE	1U	/* the chosen or highlighted one */
#define PAINT_CALENDAR_HOVER	2U	/* under the pointer, or held down */
#define PAINT_CALENDAR_DISABLED	4U
#define PAINT_CALENDAR_DIM	8U	/* a day of another month, a title */
#define PAINT_CALENDAR_TODAY	16U	/* a thin frame */
#define PAINT_CALENDAR_FOCUS	32U	/* the keys are on it */

/* The most UTF-16 units a cell shows. */
#define PAINT_CALENDAR_UNITS	24

/* One cell of the calendar of a date input: its place from the calendar's corner, its text from the cell's left, and how it is drawn. */
struct paint_calendar_cell {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit text_x;
	uint16_t text[PAINT_CALENDAR_UNITS];
	size_t length;
	unsigned flags;
};

/*
 * The bubble of an invalid control's message, as the page placed it: its card,
 * a line's height, the room around the text, the icon and the gap after it,
 * the arrow and where it points from, whether the card is above the control,
 * and the lines of the message.
 */
struct paint_bubble {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit row;
	layout_unit pad;
	layout_unit icon;
	layout_unit gap;
	layout_unit arrow;
	layout_unit arrow_x;
	int above;
	float zoom;
	struct text_font font;
	const uint16_t *units;
	size_t length;
	const struct layout_text_line *lines;
	long count;
};

/* The display list (list.c) and its scenes (scene.c). */
layout_unit paint_item_scroll(const struct paint_scroll *scroll, const struct paint_item *item);
void paint_pin_items(struct paint_list *list, size_t first, uint32_t pin);
/*
 * The area a <mask> element's drawing covers for a box: its rectangle and the box's border box (an inline box's spans as
 * one piece), in layout units where the box is.
 */
struct paint_mask_area {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit box_x;
	layout_unit box_y;
	layout_unit box_width;
	layout_unit box_height;
};
/* Finds that area: the border box grown to where its shadows and outline reach; 0 for an inline box whose spans are not found. */
int paint_mask_area(const struct layout_box *box, struct paint_mask_area *area);
/* Finds where a replaced box's image stands in its content box (from its top left) under object-fit and object-position. */
void paint_image_place(const struct layout_box *box, layout_unit *left, layout_unit *top, layout_unit *width, layout_unit *height);
int paint_build(struct paint_list *list, const struct layout_tree *tree);
void paint_release(struct paint_list *list);
void paint_list_init(struct paint_list *list);
/* Makes the list of an empty page: no items, and the canvas color of a page that gives none (dark: the dark scheme's). */
void paint_list_empty_page(struct paint_list *list, int dark);
/*
 * Paints again the runs of the stacking contexts around some boxes of the list's tree, each into a region pushed to
 * regions (struct paint_region *, initialized by the caller).  Reports 0, EAGAIN (the page is painted whole) or ENOMEM;
 * regions is left empty when it fails.
 */
int paint_regions_make(const struct paint_list *list, const struct layout_tree *tree, const struct layout_box *const *boxes, size_t count, struct wb_vector *regions);
/* Takes the places of the turns inside regions that a scene now shows. */
void paint_regions_settle(const struct paint_list *list, const struct wb_vector *regions);
/* Lets go of a region (NULL is nothing); the last holder frees it. */
void paint_region_release(struct paint_region *region);
int paint_scene_make(struct paint_list *list, const struct text_system *text, struct paint_scene **out);
int paint_scene_renew(const struct paint_scene *old, const struct text_system *text, struct paint_scene **out);
int paint_scene_reframe(const struct paint_scene *old, const struct text_system *text, struct paint_frame *const *frames,
    const struct layout_box *const *boxes, size_t box_count, const struct wb_vector *regions, const struct layout_tree *tree, struct paint_scene **out);
/*
 * How long the caller may wait before paint_scene_spare_sweep lets the rooms kept for the next scenes go (ms), or -1 for
 * none, and the sweep, both on the thread that makes the scenes (NULL is no scene).
 */
int paint_scene_spare_timeout(const struct paint_scene *scene);
void paint_scene_spare_sweep(const struct paint_scene *scene);
/*
 * The list a scene and those it was made of were first made of: its cuts and slots are those of the page's list.  Its
 * items may be gone (items.count 0) when no one draws that scene any longer: ask only for the cuts and the slots.
 */
const struct paint_list *paint_scene_root(const struct paint_scene *scene);
/* Gives groups the maps of the boxes that turn them, at the list's places (tree is the one the boxes are in); the items it changes are noted in edits (struct paint_edit), and the list's runs, when it has them, are to be those of its kinds of items. */
int paint_list_remap(struct paint_list *list, const struct layout_tree *tree, const struct layout_box *const *boxes, size_t count, struct wb_vector *edits);
/* Notes items of a scene being made that are changed (struct paint_edit).  0 or ENOMEM. */
int paint_edit_add(struct wb_vector *edits, size_t first, size_t end, int slot);
/* Gives the color a frame's canvas is painted in, its iframe used in the scheme of a canvas color (alpha 0: nothing is painted). */
uint32_t paint_frame_canvas(const struct paint_list *list, uint32_t base);
size_t paint_frame_count(const struct paint_frame_slot *slot, const struct paint_frame *frame);
int paint_frame_items(struct wb_vector *items, const struct paint_frame_slot *slot, const struct paint_frame *frame);
/* Whether the runs of a list's items hold its items: from the first to the last without a gap, and each item of a run that may be passed over within its rows. */
int paint_spans_hold(const struct paint_list *list);
/*
 * Names the first thing a scene made again differs in from the page painted whole, the item's index in *at (SIZE_MAX:
 * not an item), or NULL when they draw the same at scroll_y (items are compared where their pins put them).  *grown
 * counts the groups let through with a larger rectangle than the whole painting gives (a map given again grows a group
 * around it and never shrinks it).
 */
const char *paint_scene_differs(const struct paint_scene *scene, const struct paint_list *whole, layout_unit scroll_y, size_t *at, size_t *grown);

/* The comparison of lists (compare.c). */
/* Names the first field two items differ in, or NULL when they draw the same.  same_tree: both were painted of one layout tree (the boxes they name are compared too). */
const char *paint_items_differ(const struct paint_item *first, const struct paint_item *second, int same_tree);
/* Names the first thing two lists differ in apart from their items, or NULL. */
const char *paint_heads_differ(const struct paint_list *first, const struct paint_list *second);
/* Whether an item draws nothing and opens nothing (a rectangle or a picture of no size): a region is filled up with them. */
int paint_item_empty(const struct paint_item *item);
int paint_scene_damage(const struct paint_scene *drawn, const struct paint_scene *scene, const struct paint_scroll *scroll, int width, int height, struct paint_clip *damage);
/* left_roll, right_roll: where each list's rolled scroller is drawn scrolled to. */
int paint_scene_alike(const struct paint_scene *left, const struct paint_scene *right, layout_unit scroll_y, layout_unit pin_scroll,
    layout_unit left_roll, layout_unit right_roll, unsigned width, unsigned height);
void paint_scene_retain(struct paint_scene *scene);
void paint_scene_release(struct paint_scene *scene);
void paint_drawing_init(struct paint_drawing *drawing);
int paint_frames_resolve(const struct paint_scene *scene, paint_frame_lookup lookup, void *context, struct paint_drawing *drawing);
/* Resolves the pictures a list holds into a drawing (its faces text's and the pictures'); a list holding none is left as it is (not resolved). */
int paint_list_open_held(const struct paint_list *list, const struct text_system *text, struct paint_drawing *drawing);
const struct paint_list *paint_drawing_list(const struct paint_scene *scene, const struct paint_drawing *drawing);
void paint_drawing_release(struct paint_drawing *drawing);
/* Scales a list's items from an index on about a point, as a box's scale does (what it changes copied into the list's arena). */
int paint_list_scale(struct paint_list *list, size_t first, float scale_x, float scale_y, layout_unit origin_x, layout_unit origin_y);
int paint_add_ring(struct paint_list *list, layout_unit x, layout_unit y, layout_unit width, layout_unit height, layout_unit thickness, uint32_t color);
int paint_add_rect(struct paint_list *list, layout_unit x, layout_unit y, layout_unit width, layout_unit height, uint32_t color);
int paint_add_round_rect(struct paint_list *list, layout_unit x, layout_unit y, layout_unit width, layout_unit height, layout_unit radius, uint32_t color);
int paint_add_box_clip(struct paint_list *list, const struct layout_tree *tree, const struct layout_box *box);
int paint_add_unclip(struct paint_list *list, uint32_t pin);
int paint_add_select_picker(struct paint_list *list, struct text_system *text, const struct paint_picker *picker);
int paint_add_calendar_picker(struct paint_list *list, struct text_system *text, const struct paint_picker *picker,
    const struct paint_calendar_cell *cells, size_t count);
int paint_add_validation_bubble(struct paint_list *list, struct text_system *text, const struct paint_bubble *bubble);
int paint_around_begin(struct paint_list *list, const struct layout_tree *tree, const struct layout_box *box, int own, struct paint_around *around);
int paint_around_end(struct paint_list *list, struct paint_around *around, uint32_t pin);
int paint_gradient_render(struct wb_arena *arena, const struct css_gradient *gradient, int width, int height, struct img_bitmap *bitmap);
int paint_gradient_ramp_render(struct wb_arena *arena, const struct css_gradient *gradient, int width, int height, struct img_bitmap *bitmap);
int paint_gradient_axis(const struct css_gradient *gradient);
void paint_gradient_scale(const struct css_gradient *gradient, float factor, struct css_gradient *scaled);
int paint_dump(const struct paint_list *list, struct wb_buffer *out);
void paint_clips_init(struct paint_clips *clips, int width, int height);
void paint_shadow_shape(const struct paint_item *item, layout_unit scroll_y, struct vec_rrect *shape);
/* The whole pixels of a rounded rectangle's ring as a shape of a width and height (on whole pixels) draws it (0: it covers the whole). */
float paint_ring_pixels(const struct paint_item *item, float width, float height);
void paint_clips_push(struct paint_clips *clips, const struct paint_item *item, layout_unit scroll_y);
void paint_clips_pop(struct paint_clips *clips);
const struct paint_clip *paint_clips_top(const struct paint_clips *clips);
void paint_clip_round_span(const struct paint_clip_round *round, float y, float *left, float *right);
float paint_clip_cover(const struct paint_clip *clip, int x, int y);
const struct paint_item *paint_frame_at(const struct paint_list *list, const struct paint_scroll *scroll, float x, float y);

/*
 * A filtered group drawn apart by the CPU renderer, in the target's pixels, straight alpha; the caller frees pixels.
 */
struct paint_group_picture {
	uint32_t *pixels;
	int x;
	int y;
	int width;
	int height;
};

/*
 * The url() programs of one frame on the CPU: which run is decided from the
 * list and the window's size alone, so that a scroll changes none.  For each
 * band of scroll positions the budget holds what the programs run cost there.
 * The first answer for a group stands, so every drawing of the frame (each
 * pass, a page drawn again under a backdrop) is alike.
 */
struct paint_budget {
	/* One record a group with a program, in list order (software.c), and the table that finds them by their filters. */
	struct wb_vector groups;
	uint32_t *table;
	size_t table_size;
	/* What the programs admitted cost at each band, the bands' height, where the first starts and the window's height (layout units). */
	uint64_t *loads;
	size_t bands;
	int64_t band;
	int64_t first;
	int64_t window;
	/* The groups left out, a hash of where they are (0: none), and set when the budget could not be made (it then runs none). */
	size_t refused;
	uint64_t answers;
	int failed;
	/* The items of the page before which every group is decided (a page drawn again on the CPU under a backdrop decides them). */
	size_t counted;
};

/* Tells whether the GPU draws a group's filters itself, so that they cost the CPU nothing. */
typedef int (*paint_budget_gpu)(void *context, const struct paint_item *group);

/* The frame's budget (software.c). */
int paint_budget_open(struct paint_budget *budget, const struct paint_list *list, int width, int height, paint_budget_gpu gpu_draws, void *context);
void paint_budget_decide(const struct paint_list *list, size_t from, size_t to);
int paint_budget_refused(const struct paint_budget *budget, const struct paint_item *group);
void paint_budget_release(struct paint_budget *budget);

/* The CPU reference renderer (software.c). */
int paint_bitmap_create(struct paint_bitmap *bitmap, int width, int height);
void paint_bitmap_release(struct paint_bitmap *bitmap);
int paint_glyph_failed(const struct paint_item *item, uint32_t code_point, int error);
int paint_software(const struct paint_list *list, struct text_system *text, layout_unit scroll_y, struct paint_bitmap *bitmap, struct paint_video_state *video);
int paint_software_at(const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, struct paint_video_state *video);
int paint_software_part(const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, struct paint_video_state *video, const struct paint_clip *part);
void paint_software_over(struct paint_bitmap *bitmap, const struct paint_item *rect);
int paint_video_hole(const struct paint_item *item, layout_unit scroll_y, const struct paint_clip *clip, struct paint_video_state *video, int *first_x, int *first_y, int *last_x, int *last_y);
int paint_video_hole_meets(const struct paint_item *item, layout_unit scroll_y, const struct paint_video_state *video);
int paint_group_shows_layer(const struct paint_list *list, size_t start, size_t end, const struct paint_video_state *video);
const struct img_bitmap *paint_video_picture(const struct paint_item *item, layout_unit scroll_y, struct paint_video_state *video);
int paint_group_draws(const struct paint_item *group);
int paint_group_only_fades(const struct paint_item *group);
/* Tells whether a group (start to end, its PAINT_GROUP_END) only masks and fades what it holds and holds a backdrop filter, which then works on the page under the group. */
int paint_group_masks_backdrop(const struct paint_list *list, size_t start, size_t end);
void paint_item_fade(struct paint_item *item, float opacity);
size_t paint_group_end(const struct paint_list *list, size_t start, size_t last);
int paint_software_group(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, int target_width, int target_height, const struct paint_clip *clip, const struct paint_video_state *video, struct paint_group_picture *out);
int paint_software_blended(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, int target_width, int target_height, const struct paint_clip *clip, const struct paint_video_state *video, struct paint_group_picture *out);
int paint_software_backdrop(const struct paint_list *list, struct text_system *text, size_t at, const struct paint_scroll *scroll, int target_width, int target_height, const struct paint_clip *clip, const struct paint_video_state *video, struct paint_group_picture *out);
/* Draws the page up to and with a group (start to end) inside its rectangle cut to the clip into an opaque picture, as paint_software_backdrop does a backdrop item. */
int paint_software_page(const struct paint_list *list, struct text_system *text, size_t start, size_t end, const struct paint_scroll *scroll, int target_width, int target_height, const struct paint_clip *clip, const struct paint_video_state *video, struct paint_group_picture *out);
int paint_write_ppm(const struct paint_bitmap *bitmap, const char *path);
uint32_t paint_canvas_pixel(uint32_t color);

#endif

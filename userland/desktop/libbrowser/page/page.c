/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Loading a page: bytes to text, text to a DOM (running the scripts as the
 * parser reaches them), the DOM's <style> elements to the style engine;
 * and the text dumps the tests read.
 *
 * A picture, a sound or a video opened by itself is shown by a document the
 * page makes around it: markup of the page's own with an <img> or a <video>
 * of the response's URL, which takes the bytes of that response once in place
 * of fetching them again.
 */

#include "page/find.h"
#include "page/page.h"
#include "base/encoding.h"
#include "base/os-file.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "base/watch.h"
#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "canvas/canvas.h"
#include "html/encoding.h"
#include "net/net.h"
#include "paint/mapping.h"
#include "pdf/pdf-client.h"
#include "pdf/pdf-view.h"
#include "vm/jit/jit.h"
#include "xml/dom.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the paint generations under a lock.  Clang notes that such an
 * operation is slower than a lock-free one, which that target accepts.  The
 * generations stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* The most bytes of live cells a page's heap may hold. */
#define PAGE_HEAP_LIMIT		((size_t)1024U * 1024U * 1024U)

/* The most bytes of compiled code a worker's heap may hold where the code memory is small (arm64). */
#define PAGE_WORKER_JIT_CODE	((size_t)4U * 1024U * 1024U)

/* The physical memory above which a page's heap takes the larger young pool. */
#define PAGE_YOUNG_LARGE_MEMORY	((uint64_t)2U * 1024U * 1024U * 1024U)

/* How many times more a layout is made at most for the query containers' sizes (nested containers settle one level a time). */
#define PAGE_CONTAINER_PASSES	8

/* The same for containers nested deeper than that, as long as each layout more settles the outermost ones that moved in the one before. */
#define PAGE_CONTAINER_DEEP_PASSES	64

/* The deepest element nesting the style dump descends (the parser caps nesting too). */
#define PAGE_DUMP_DEPTH		512

/* The content of a scroller the person moved is painted further the way it goes for this long after the last move, by what it shows, within these bounds (pixels). */
#define PAGE_ROLL_ROOM_NS	1000000000ULL
#define PAGE_ROLL_ROOM_LEAST	512.0
#define PAGE_ROLL_ROOM_MOST	2048.0

/* The longest the animations' clock stays at a frame's time (milliseconds, two frames): past it, the frames stopped. */
#define PAGE_ANIMATION_FRAME	32.0

/* How deep the trees of shadow roots inside one another are followed when a subtree leaves the document. */
#define PAGE_SHADOW_DEPTH_MAX	64U

/* The longest side a canvas may record its drawing at, which a drawing side can take as one target. */
#define PAGE_CANVAS_RECORD_EDGE	4096U

/*
 * The markup of the document made around a picture or a media, before the title's text, after it, and around the
 * element: it stands in the middle of the window, made no larger than it, on a dark ground (a frame's picture is at the
 * frame's corner in its own size, on what is behind the frame; a frame's media stands in the middle of the frame on a
 * black ground).  Its style is inline, and being the browser's own markup it is not asked of the page's style-src (as
 * a text document's <pre style> is not).
 */
static const char page_media_head[] = "<head><meta name=\"viewport\" content=\"width=device-width\"><title>";
static const char page_media_body[] = "</title></head><body style=\"margin:0;height:100vh;background:#0e0e0e;color:#ccc;"
    "display:grid;place-content:center;justify-items:center\">";
static const char page_media_frame_body[] = "</title></head><body style=\"margin:0px;height:100%\">";
static const char page_media_frame_media_body[] = "</title></head><body style=\"background:#000\">";
static const char page_media_image_open[] = "<img src=\"";
static const char page_media_image_close[] = "\" style=\"max-width:100vw;max-height:100vh\">";
static const char page_media_frame_image_close[] = "\" style=\"display:block\">";
static const char page_media_video_open[] = "<video controls autoplay src=\"";
static const char page_media_video_close[] = "\" style=\"max-width:100vw;max-height:100vh\"></video>"
    "<p hidden>This file cannot be played: ";
static const char page_media_frame_video_close[] = "\" style=\"position:absolute;inset:0;margin:auto;max-width:100%;max-height:100%\"></video>";

/* The side the canvases of a page may record at where BROWSER_CANVAS asks for it, with or without a GPU (page_set_canvas_record). */
static const unsigned page_canvas_record_edge = PAGE_CANVAS_RECORD_EDGE;

/* The number of the last display list any page painted (page->paint_generation), changed atomically: pages of several views paint on their own threads. */
static uint64_t page_paint_next;

/* Whether a PDF's reader can be started here (page_pdf_available), found once. */
static struct wb_once page_pdf_once = WB_ONCE_INIT;
static int page_pdf_found;

/*
 * A work lent to the style thread with its arguments and what it gives
 * back: the page laid out at a size (page_layout_work), a tree laid out
 * (page_lend_layout), a list painted (page_lend_paint) or the sticky boxes
 * moved for a scroll (page_sticky_sync).
 */
/* The most bytes the values the engine keeps may take in an engine kept across changes, and the most styles it may keep, before it is made again. */
#define PAGE_STYLE_ARENA_MAX	(32ULL * 1024ULL * 1024ULL)
#define PAGE_STYLE_KEPT_MAX	100000ULL

/* The engines kept between two layouts for what the styles changed from. */
#define PAGE_STYLE_RETIRED_MAX	3

/* The slack of the tree of a frame's document (layout_build_reusing's): smaller than the page's own, as every frame the page keeps has its tree. */
#define PAGE_FRAME_REUSE_SLACK	((size_t)4 << 20)

struct page_layout_args {
	struct page *page;
	int width;
	int height;
	/* Where a verification of the tree the layout stood for tells that a whole one took its place (NULL: nobody asks). */
	int *replaced;
};

/* A size answered from the tree that stands, to be compared with a layout made whole. */
struct page_size_args {
	struct page_layout_args layout;
	const struct dom_node *node;
	layout_unit width;
	layout_unit height;
	unsigned axes;
};

/* The style computed again of a moving pseudo-element, and its box in the tree that stands. */
struct page_pseudo_style {
	struct css_style *style;
	const struct layout_box *box;
};

/*
 * What the boxes of the elements painted differently are given in the tree
 * that stands (page_paint_patch_work): the page, and what a walk of the tree
 * found: the boxes of marked elements (marked: how many the walk can stop
 * after, when it has given them all their values), how many of them take a
 * new transform, and how many boxes moved.
 */
struct page_paint_patch {
	struct page *page;
	size_t marked;
	size_t found;
	size_t moving;
	size_t moved;
	size_t shown;
	/* The boxes that took new values (changed, changed_count), each turned or painted again, and whether a change was made that no box of them tells (other). */
	struct page_paint_moved changed[PAGE_MOVED_MAX];
	size_t changed_count;
	int other;
	/* The styles of the moving pseudo-elements (struct page_pseudo_style), in the order the look met their boxes, which is the order the patch takes them in: pseudo_next is the one it takes next (freed by page_paint_patch_work). */
	struct wb_vector pseudos;
	size_t pseudo_next;
};

struct page_tree_args {
	struct page *page;
	struct layout_tree *tree;
	struct css_engine *engine;
	struct dom_document *document;
	int width;
	int height;
	layout_unit scroll_x;
	layout_unit scroll_y;
	const struct layout_transition *transition;
	/* The box whose content alone an unskipped tree is made of (NULL: the whole document), and whether the whole one was made. */
	const struct layout_box *holder;
	int whole;
	/* The tree a frame's one may take boxes from (NULL: none), whether its boxes record what a later one takes, and whether it took any. */
	struct layout_tree *previous;
	int cached;
	int took;
	/* How far the engine's serial moved while a frame's tree was made (page_tree_work). */
	uint64_t serial_moved;
};

/* A frame's document whose styles are to be made current with its engine (page_child_restyle_work). */
struct page_child_restyle_args {
	struct page *page;
	struct css_engine *engine;
	struct dom_document *document;
	int restyled;
};

/*
 * The verification of a frame's layout (page_child_verify): the tree compared, and the engine made apart to lay the
 * frame's document out again with, at the same size and scroll.
 */
struct page_child_verify_args {
	struct page *page;
	struct layout_tree *tree;
	struct css_engine *engine;
	struct dom_document *document;
	int width;
	int height;
	layout_unit scroll_x;
	layout_unit scroll_y;
};

/* What a tree asks while it is painted, set aside while a verification paints it without its frames. */
struct page_tree_lookups {
	layout_image_variant image_variant;
	layout_image_pending image_pending;
	layout_frame_paint frame_paint;
	layout_frame_remote frame_remote;
	layout_clip_lookup clip_lookup;
	layout_clip_cover clip_cover;
	layout_clip_outline clip_outline;
	layout_filter_lookup filter_lookup;
	layout_overlay_lookup overlay_lookup;
	layout_caption_lookup caption_lookup;
};

struct page_paint_args {
	struct page *page;
	struct paint_list *list;
	struct layout_tree *tree;
	struct css_engine *engine;
	struct bind_window *window;
};

struct page_sticky_args {
	struct page *page;
	layout_unit scroll_y;
};

/* What page_paint_reframe lends (defined with it). */
struct page_reframe_args;

static void page_choose_young(struct vm_heap *heap);
static int page_make_heap(struct vm_heap **heap, const void *stack_base, size_t limit, int small);
static void page_small_code(struct vm_heap *heap);
static void page_heap_pressure(void *context);
static void page_trace_slot(struct vm_heap *heap, struct vm_cell **slot);
static void page_trace_boxes(struct vm_heap *heap, const struct layout_box **pending, const struct layout_box *box, unsigned depth);
static void page_trace(struct vm_heap *heap, void *context);
static void page_record_url(struct page *page);
static void page_leave_heap(struct page *page);
static void page_pdf_wake(void *context);
static int page_pdf_seen(void *context, const struct dom_element *frame);
static void page_pdf_timed(uint64_t began);
static void page_pdf_look(void *argument);
static void page_pdf_point(struct page *page, const struct dom_document *document, const struct page_pointer *pointer, double *x, double *y);
static void page_pdf_copy_take(struct page *page);
static int page_local_pdf(const char *name, int url, const unsigned char *bytes, size_t length);
static int page_gather_styles(struct vm_cover cover, struct page *page, const char *why);
static int page_update_styles_covered(struct vm_cover cover, struct page *page);
static int page_boxes_animated(const struct layout_box *box, int depth);
static const char *page_styles_again(struct page *page, unsigned *asks);
static int page_sheets_anew(void);
static int page_layout_run(struct page *page, int width, int height);
static void page_viewport_publish(struct page *page, int width, int height);
static void page_viewport_engine(struct page *page);
static void page_environment_changed(struct page *page);
static int page_blank_response(const char *location, struct net_response *response);
static int page_layout_work(void *argument);
static int page_restyle_work(void *argument);
static int page_restyle_standing_work(void *argument);
static int page_verify_size_work(void *argument);
static int page_style_timed(const struct page *page, const struct dom_element *element, const struct css_style *style);
static void page_style_new(struct page *page, struct dom_element *element);
static int page_child_restyle_work(void *argument);
static void page_update_color_scheme(struct page *page);
static void page_touch_actions_scan(struct page *page);
static int page_touch_media(const struct layout_box *box);
static int page_layout_verify(struct page *page, const struct page_layout_args *args, struct layout_tree *ours, int paint, int *replaced);
static int page_unskip_work(void *argument);
static int page_layout_whole(struct page *page, const struct page_layout_args *args, struct layout_tree *given, int serial, struct layout_tree *whole, struct css_engine **made);
static int page_layout_parallel_verify(struct page *page, const struct page_layout_args *args);
static int page_gate_boxless(void *context, const struct dom_node *node);
static int page_layout_gate(struct page *page, int width, int height, uint64_t *frames, size_t *iframes);
static int page_reframe_work(void *argument);
static int page_reframe_regions(struct page *page, const struct paint_scene *old, const struct layout_box *const *boxes, size_t count, struct wb_vector *regions);
static int page_paint_marks_over(struct page *page, const struct layout_box *const *boxes, size_t count);
static int page_paint_node_inside(const struct page *page, const struct dom_node *node, const struct layout_box *const *boxes, size_t count);
static void page_paint_states(struct page *page);
static void page_roll_choose(struct page *page);
static void page_roll_room(struct page *page);
static unsigned page_roll_flags(struct page *page, const struct layout_box *box);
/* Unbounded clip edges used when opening the first clip inside a transformed group. */
#define PAGE_PAINT_CLIP_MIN	((int64_t)-1000000000000LL)
#define PAGE_PAINT_CLIP_MAX	((int64_t)1000000000000LL)

/*
 * One active clipping rectangle tracked while scanning a display list for
 * visible content.  At transform_depth 0 the bounds are in viewport-relative
 * layout units; inside a transformed group they are in that group's local
 * document coordinates.
 */
struct page_paint_clip_box {
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	unsigned transform_depth;
};

/*
 * Composed 2D affine transform mapping a transformed group's local document
 * layout coordinates to viewport-relative layout coordinates
 * (x' = a * x + c * y + tx, y' = b * x + d * y + ty), together with the outer
 * viewport clip depth active when the outermost transformed group was entered.
 * unknown is set inside a group seen in perspective, which the affine transform
 * does not describe: everything there is taken to be seen.
 */
struct page_paint_transform {
	double a;
	double b;
	double c;
	double d;
	double tx;
	double ty;
	unsigned outer_clip;
	int unknown;
};

/*
 * Item slice and embedded child-slot metadata for one document scan inside a
 * display list (either the top-level document or a single embedded child frame
 * slot whose items already carry renewed pixels).
 */
struct page_paint_scan_range {
	size_t first;
	size_t end;
	const struct paint_frame_slot *slots;
	size_t slot_count;
	size_t slot_offset;
	int use_spans;
	int use_pins;
};

static int page_paint_list_scan(const struct paint_list *list, const struct page_paint_scan_range *range, layout_unit scroll_x, layout_unit scroll_y, layout_unit viewport_width, layout_unit viewport_height, int *has_candidate);
static int page_paint_filter_invisible(const struct paint_item *group);
static int page_paint_mask_empty(const struct paint_list *list, size_t start, size_t item_count);
static int64_t page_paint_clamp_coord(int64_t value);
static int64_t page_paint_clamp_pad(double value);
static int64_t page_paint_clamp_bound(double value, int upper);
static void page_paint_filter_expand(const struct paint_item *group, int64_t *left, int64_t *top, int64_t *right, int64_t *bottom);
static void page_paint_transform_bounds(const struct page_paint_transform *tx, int64_t left, int64_t top, int64_t right, int64_t bottom, int64_t *out_left, int64_t *out_top, int64_t *out_right, int64_t *out_bottom);
static int page_paint_item_bounds(const struct paint_item *item, int64_t *left, int64_t *top, int64_t *right, int64_t *bottom);
static int page_paint_regions_have_candidate(const struct wb_vector *regions);
static int page_paint_frame_touched(const struct page *page, const struct dom_element *element);
static int page_paint_child_changed(struct page *page, const struct bind_window *window);
static int page_paint_glyph_space(uint32_t code_point);
static int page_paint_item_visible(const struct paint_item *item, const struct paint_scroll *scroll, layout_unit scroll_x, const struct page_paint_clip_box *clip_stack, unsigned clip_depth, const struct page_paint_transform *tx_stack, unsigned transformed_depth);
static int page_gate_verify_work(void *argument);
static struct layout_tree *page_layout_previous(struct page *page);
static void page_layout_count(struct page *page);

/* The boxes the walks for animations and transitions go into (layout_box.within); the others have nothing for them. */
#define PAGE_WALK_MOTIONS	(LAYOUT_WITHIN_MOTION | LAYOUT_WITHIN_CONTENTS | LAYOUT_WITHIN_UNKNOWN)

/* The document the animations of a pass are of (the page's own, or a frame's), with what the pass reads and marks of it. */
struct page_motion_scope {
	struct page *page;
	struct bind_window *window;
	struct dom_document *document;
	struct css_engine *css;
	const struct layout_tree *layout;
	struct css_motions *motions;
	int *none;
	int *syncing;
	uint32_t *cancels;
	/* Set when the bits of the boxes must be combined again before the next walk (page.motions_walk_whole). */
	int *whole;
	/* The engine of the document's styles, which the restyle hook of a frame has too (css may be NULL there). */
	struct css_engine *styles;
};

static int page_mask_owners(const struct layout_tree *tree, struct wb_vector *owners);
static int page_offset_owners(const struct layout_box *root, struct wb_vector *owners);
static int page_owner_push(const struct layout_box *box, struct wb_vector *owners);
static int page_mask_owner(const struct wb_vector *owners, const struct dom_node *node);
static int page_mask_owner_order(const void *first, const void *second);
static int page_family_drawn(const void *family);
static unsigned page_change_scope(void *context, struct dom_element *element, int kind, const struct vm_string *attribute, struct dom_node *child, const struct vm_string *old_value);
static void page_change_removed(void *context, struct dom_node *node);
static struct bind_motions *page_child_motions_make(struct page *page, struct bind_window *window);
static void page_child_motion_scope(struct bind_motions *state, struct css_engine *engine, const struct layout_tree *layout, int *none, struct page_motion_scope *scope);
static void page_child_restyling(void *context, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked);
static int page_motion_none_shown(void *context, const struct dom_element *element);
static int page_element_boxed(struct css_engine *css, const struct dom_element *element);
static void page_transitions_drop_tree(struct dom_node *root, unsigned depth, uint32_t unloaded);
static int page_control_validity(void *context, struct dom_element *element);
static const char *page_styles_refusal(const struct page *page);
static void page_styles_settle(struct page *page);
static void page_styles_retired_release(struct page *page);
static int page_engine_fresh(struct page *page, struct css_engine **made);
static void page_style_changed(void *context, struct dom_element *element);
static void page_style_painted(void *context, struct dom_element *element);
static int page_paint_patch_work(void *argument);
static int page_paint_changed_take(struct page *page, const struct page_paint_patch *patch);
static void page_paint_patch_note(struct page_paint_patch *walk, const struct layout_box *box, int turned);
static int page_paint_patch_one(struct page *page, struct layout_tree *tree, struct layout_box *box, const struct css_style *from, struct page_paint_patch *walk);
static int page_paint_patch_walk(struct page *page, struct layout_tree *tree, int patch, struct page_paint_patch *walk);
static int page_paint_patch_pseudos(struct page *page, struct layout_tree *tree, struct layout_box *box, const struct css_style *from, int patch, struct page_paint_patch *walk);
static int page_paint_pseudo_look(struct page *page, struct layout_tree *tree, struct layout_box *child, const struct css_style *from, int moving, struct page_paint_patch *walk);
static int page_paint_pseudo_wrapped(const struct layout_box *box, int pseudo, int depth);
static int page_paint_pseudo_patch(struct layout_tree *tree, struct layout_box *child, struct page_paint_patch *walk);
static int page_paint_pseudo_moving(const struct page *page, const struct dom_node *node);
static size_t page_paint_marked(struct page *page, size_t *contents);
/* The count of a walk of the marked elements that is not known, so does not let the walk pass any. */
#define PAGE_PAINT_ALL	(~0U)
/* The marked count of a walk that does not stop early. */
#define PAGE_PAINT_NONE	((size_t)-1)
static int page_paint_anchored(const struct layout_tree *tree);
static int page_paint_patch_box(struct page *page, struct layout_tree *tree, struct layout_box *box, const struct css_style *from);
static int page_paint_patch_texts(struct layout_tree *tree, struct layout_box *box, const struct layout_box *element_box, const struct css_style *from, int depth);
static struct layout_box *page_lines_of(const struct layout_box *box);
static int page_paint_color_patchable(const struct layout_box *box, const struct layout_box *element_box, int depth);
static void page_paint_patch_own_lines(struct layout_box *box);
static void page_paint_patch_box_lines(struct layout_box *box);
static const struct css_style *page_paint_contents_text(struct page *page, const struct layout_box *box);
static const struct css_style *page_paint_contents_kept(struct page *page, const struct dom_node *node);
static int page_paint_boxless(struct page *page, const struct dom_node *node);
static int page_paint_childless(struct page *page, const struct dom_node *node);
static int page_paint_first_letter_above(const struct layout_box *box);
static void page_paint_patch_fragments(const struct layout_box *box, uint32_t color);
static int page_svg_picture_box(const struct layout_box *box);
static int page_img_patchable(struct page *page, struct layout_tree *tree, const struct layout_box *box);
static int page_img_length(const struct css_length *length);
static int page_img_bounded(const struct css_style *style);
static void page_style_restyling(void *context, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked);
static void page_restyle_flow(const struct page_motion_scope *scope, const struct dom_element *element, const struct css_style *before, const struct css_style *after);
static void page_restyle_note(const struct page_motion_scope *scope, struct dom_element *element, const struct css_style *before, const struct css_style *after, int ticked);
static int page_svg_paint_def_kind(const struct dom_element *element);
static void page_svg_paint_def_changed(struct dom_element *element);
static int page_tree_work(void *argument);
static void page_lend_told(struct page *page, vm_lend_work work, int64_t from_us, int64_t boxes, int64_t styles, int64_t build_us);
static int64_t page_styles_computed(void);
static void page_frame_why_text(unsigned why, char *out, size_t size);
static void page_watch_changes(struct dom_document *document);
static int page_child_verify_work(void *argument);
static int page_child_verify_paint(struct page *page, struct layout_tree *tree, struct layout_tree *whole);
static void page_tree_lookups_plain(struct layout_tree *tree, struct page_tree_lookups *kept);
static void page_tree_lookups_restore(struct layout_tree *tree, const struct page_tree_lookups *kept);
static unsigned page_bits_count(unsigned bits);
static int page_list_work(void *argument);
static int page_paint_work(void *argument);
static int page_paint_make(struct page *page);
static layout_unit page_paint_whole_enter(struct page *page);
static void page_paint_whole_leave(struct page *page, layout_unit scroll);
static int page_reframe_make(struct page_reframe_args *args);
static void page_paint_note(struct page *page);
static int page_paint_verify_work(void *argument);
static int page_paint_pins_held(const struct page *page);
static int page_paint_follows(const struct page *page);
static int page_sticky_work(void *argument);
static void page_motion_scope_of(struct page *page, struct page_motion_scope *scope);
static void page_animations_sync(const struct page_motion_scope *scope);
static void page_animations_pump(const struct page_motion_scope *scope);
static void page_animations_tell(struct page *page);
static int page_animations_told(const struct page *page);
static double page_motion_clock(void *context);
static void page_turn_measure_begin(struct page *page, int alone, int64_t spent);
static void page_turn_measure_check(struct page *page);
static void page_turn_measure_ends(struct page *page, int64_t spent);
static void page_transition_cache_release(struct page *page);
static int page_load_xml(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice, int *finish);
static int page_svg_fallback(struct page *page, const uint16_t *units, size_t length, struct dom_document **parsed);
static int page_xhtml_eligible(const struct dom_node *node, const struct dom_document *document);
static int page_script_has_source(const struct dom_element *script);
static int page_load_document(struct page *page, const unsigned char *bytes, size_t length, const char *mime, size_t mime_length);
static void page_file_choose(const char *mime, const unsigned char *bytes, size_t length, struct page_document_choice *choice);
static int page_load_chosen(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice);
static int page_set_base(struct page *page, const char *location);
static int page_give_text_arrival(struct page *page, const struct page_document_choice *choice);
static int page_parse_html(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice, int *waits);
static int page_parse_media(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice);
static int page_media_url(const struct page *page, struct wb_buffer *url);
static int page_media_name(const char *url, struct wb_buffer *name);
static int page_markup_escape(struct wb_buffer *markup, const unsigned char *text, size_t length);
static int page_given_keep(struct page *page, const char *location, const unsigned char *bytes, size_t length);
static int page_parse_start(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice, int *pieces);
static int page_parse_text(struct page *page, const struct page_document_choice *choice);
static int page_encoding_pieces(int encoding);
static int page_parse_feed(struct page *page, const unsigned char *bytes, size_t end);
static int page_parse_end(struct page *page, const unsigned char *bytes, size_t length);

static int page_load_html_typed(struct page *page, const unsigned char *bytes, size_t length, const struct page_document_choice *choice);
static int page_finish_html(struct page *page, int started);
static int page_link_visited(void *context, struct dom_element *element);
static int page_tree_settle(struct page_tree_args *args, struct wb_vector *sizes);
static int page_containers_note(struct wb_vector *sizes, const struct layout_tree *tree);
static int page_containers_same(const struct wb_vector *first, const struct wb_vector *second);
static size_t page_containers_depth(const struct wb_vector *before, const struct wb_vector *after);
static int page_containers_walk(struct wb_vector *sizes, const struct layout_box *box, int depth);
static int page_containers_order(const void *left, const void *right);
static struct css_container_size *page_containers_find(struct page *page, const struct dom_element *element);
static void page_containers_drop(struct page *page, const struct dom_node *node);
static int page_container_size(void *context, const struct dom_element *container, float *width, float *height);
static float page_zero_width(void *context, const struct dom_document *document, const struct css_zero_font *font);
static int page_container_size_in(void *context, const struct dom_element *container, float *width, float *height);
static int page_containers_moved(const struct css_engine *engine, const struct layout_tree *tree);
static int page_text_of(const struct dom_node *node, struct wb_units *units);
static const struct dom_node *page_find_title(const struct dom_node *node, int depth);
static int page_dump_node(const struct dom_node *node, int depth, struct wb_buffer *out);
static int page_dump_style_node(struct page *page, struct dom_element *element, const struct css_style *parent, int depth, struct wb_buffer *out);
static int page_dump_style_line(const struct dom_element *element, const struct css_style *style, int depth, struct wb_buffer *out);
static int page_indent(struct wb_buffer *out, int depth);
static int page_append_string(struct wb_buffer *out, const struct vm_string *string);
static int page_append_length(struct wb_buffer *out, const struct css_length *length);
static int page_attribute_styled(void *context, const struct dom_element *element, const struct vm_string *name);

/*
 * Sizes a page's young pool by the machine: the larger one when it has more
 * than 2 GiB of physical memory or does not tell, the small one otherwise.
 * The heap makes young cells only when the environment asks (VM_GC_YOUNG).
 */
static void
page_choose_young(
	struct vm_heap *heap)
{
	uint64_t memory;
	int error;

	/* The machine's memory. */
	error = wb_os_physical_memory(&memory);
	if (error != 0 || memory > PAGE_YOUNG_LARGE_MEMORY) {
		vm_heap_set_young(heap, VM_YOUNG_EDEN_LARGE, VM_YOUNG_SURVIVOR_LARGE);
		return;
	}
	vm_heap_set_young(heap, VM_YOUNG_EDEN_SMALL, VM_YOUNG_SURVIVOR_SMALL);
}

/*
 * Makes the heap several pages of one agent live in (page_create_in), whose
 * C stack ends at stack_base; it has the limit of one page's.
 */
int
page_heap_create(
	struct page_heap **shared,
	const void *stack_base)
{
	/* A page's limit, and the young space the machine's memory chooses. */
	return page_heap_create_limited(shared, stack_base, PAGE_HEAP_LIMIT, 0);
}

/*
 * Makes a heap as page_heap_create does with a limit of its own; small asks
 * for the small young space, and little code memory where code memory is
 * scarce, for a heap that is one of many (a worker's).
 */
int
page_heap_create_limited(
	struct page_heap **shared,
	const void *stack_base,
	size_t limit,
	int small)
{
	struct page_heap *made;
	int error;

	/* The heap, with no page yet. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	wb_vector_init(&made->pages, sizeof(struct page *));
	error = page_make_heap(&made->heap, stack_base, limit, small);
	if (error != 0) {
		free(made);
		return error;
	}

	/* What the pages keep only to save work goes when it is full. */
	vm_heap_set_pressure(made->heap, page_heap_pressure, made);
	made->canvas_reclaim.heap = made->heap;

	/* Succeeded: pages may be made in it. */
	*shared = made;
	return 0;
}

/* Destroys a heap of several pages (NULL: none), which hold it no more: each was destroyed before. */
void
page_heap_destroy(
	struct page_heap *shared)
{
	/* No heap. */
	if (shared == NULL)
		return;
	assert(shared->pages.count == 0);

	/* Every cell the pages left goes with it. */
	vm_heap_set_pressure(shared->heap, NULL, NULL);
	vm_heap_destroy(shared->heap);
	wb_vector_release(&shared->pages);
	free(shared);
}

/* Has each page of a full heap let go of what it keeps only to save work. */
static void
page_heap_pressure(
	void *context)
{
	struct page_heap *shared;
	size_t index;

	shared = context;
	for (index = 0; index < shared->pages.count; index++)
		page_frames_make_room(*(struct page **)wb_vector_at(&shared->pages, index));
}

/*
 * Makes a heap with a limit, whose C stack ends at stack_base; small asks for
 * the small young space and code memory, else the young space the machine's
 * memory chooses.
 */
static int
page_make_heap(
	struct vm_heap **heap,
	const void *stack_base,
	size_t limit,
	int small)
{
	int error;

	/* The heap and its limit. */
#if VM_HEAP_NEW
	if (small) {
		error = vm_heap_create_small(heap, limit);
	} else {
		error = vm_heap_create(heap, limit);
	}
#else
	error = vm_heap_create(heap, limit);
#endif
	if (error != 0)
		return error;

	/* The young space. */
	if (small) {
		vm_heap_set_young(*heap, VM_YOUNG_EDEN_SMALL, VM_YOUNG_SURVIVOR_SMALL);
		vm_heap_set_least(*heap, VM_HEAP_LEAST_SMALL);
		page_small_code(*heap);
	} else {
		page_choose_young(*heap);
	}
	vm_heap_set_stack_base(*heap, stack_base);

	/* Succeeded: the heap is empty. */
	return 0;
}

/*
 * Gives a new heap, before any code is made in it, little code memory where
 * the code memory of the whole process is scarce (arm64, whose code region
 * is shared by the heaps).  On the other machines the heap keeps the
 * process's configuration.
 */
static void
page_small_code(
	struct vm_heap *heap)
{
#if defined(__aarch64__)
	struct vm_jit_config config;

	/* The process's configuration, with a smaller region. */
	config = *vm_jit_config_process();
	if (config.code_max > PAGE_WORKER_JIT_CODE)
		config.code_max = PAGE_WORKER_JIT_CODE;
	vm_jit_heap_set_config(heap, &config);

	/* The region's addresses now, near the engine's code (a failure leaves the heap without compiled code). */
	(void)vm_jit_prepare(heap);
#else
	UNUSED_PARAMETER(heap);
#endif
}

/*
 * Makes an empty page: a heap whose C stack ends at stack_base, and an
 * empty document.
 */
int
page_create(
	struct page **page,
	const void *stack_base)
{
	/* A heap of its own. */
	return page_create_in(page, stack_base, NULL);
}

/*
 * Makes an empty page in the heap shared with the other pages of its agent
 * (NULL: in one of its own, whose C stack ends at stack_base).  The page
 * ends alone (page_destroy) and leaves the shared heap: what the scripts of
 * the other pages still hold of its documents stays, retired as a removed
 * frame's document is.
 */
int
page_create_in(
	struct page **page,
	const void *stack_base,
	struct page_heap *shared)
{
	struct page *created;
	enum page_canvas_mode canvas;
	int error;

	/* How the layout may use threads is read (and with it whether the trees trace their boxes) before any tree is built. */
	(void)page_parallel_mode();

	/* Allocates the page. */
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->device_scale = 1.0;
	created->shared = shared;

	/* Its heap: the shared one, or one of its own. */
	error = 0;
	if (shared != NULL)
		created->heap = shared->heap;
	else
		error = page_make_heap(&created->heap, stack_base, PAGE_HEAP_LIMIT, 0);
	if (error != 0) {
		free(created);
		return error;
	}

	created->canvas_reclaim.heap = created->heap;

	/* It has no images, scripts or frames yet. */
	page_images_init(created);
	page_media_init(created);
	page_sheets_init(created);
	page_render_block_init(created);
	page_fonts_init(created);
	page_scripts_init(created);
	page_modules_init(created);
	page_frames_init(created);
	wb_vector_init(&created->visited_urls, sizeof(char *));
	wb_vector_init(&created->containers, sizeof(struct css_container_size));
	wb_vector_init(&created->painted_pins, sizeof(struct layout_pin));
	wb_vector_init(&created->base_marks, sizeof(struct page_base_mark));
	wb_units_init(&created->editing.composed);

	/* Keeps the cells the page's own fields refer to alive (none yet). */
	error = vm_heap_add_tracer(created->heap, page_trace, created);
	if (error != 0) {
		if (shared == NULL)
			vm_heap_destroy(created->heap);
		free(created);
		return error;
	}

	/* Makes the document. */
	created->document = dom_document_create(created->heap);
	if (created->document == NULL) {
		page_destroy(created);
		return ENOMEM;
	}

	/* The page judges which elements with content-visibility auto are near the viewport: until it has, their content is skipped. */
	created->document->auto_judged = 1;

	/* The document asks the page whether a style sheet names a data-* attribute it changes. */
	created->document->attribute_styled = page_attribute_styled;
	created->document->attribute_styled_context = created;

	/* The mouse is the first pointer. */
	created->pointers[0].used = 1;
	created->pointers[0].id = 1;
	created->pointers[0].type = BIND_POINTER_MOUSE;
	created->pointers[0].primary = 1;
	created->next_pointer_id = 2;

	/* Watches the document's insertions for the autofocus candidates. */
	page_autofocus_init(created);

	/* A page starts in a view that has its program's focus (the view says otherwise). */
	created->picker_press = -1;
	created->window_focused = 1;

	/* The tally of its frames, and the list of its canvases that have a spare picture. */
	error = bind_frame_tally_create(&created->frame_tally);
	if (error == 0)
		error = canvas_spares_create(&created->canvas_spares);
	if (error != 0) {
		page_destroy(created);
		return error;
	}

	/* The canvases record their drawing where the process asks for it; a view sets the side its GPU takes. */
	created->canvas_spares->fills = page_canvas_fills();
	canvas = page_canvas_mode();
	if (canvas == PAGE_CANVAS_RECORD)
		page_set_canvas_record(created, &page_canvas_record_edge);

	/* The realm whose global object is the document's window. */
	error = page_start_scripts(created);
	if (error != 0) {
		page_destroy(created);
		return error;
	}

	/* The page is one of the shared heap's from now on. */
	if (shared != NULL) {
		error = wb_vector_push(&shared->pages, &created);
		if (error != 0) {
			page_destroy(created);
			return error;
		}
	}

	/* An empty page has an origin of its own until a document is loaded. */
	created->origin = *bind_window_origin(created->window);

	/* Succeeded: the page is empty. */
	*page = created;
	return 0;
}

/* Visits a cell field of a page, when it refers to a cell. */
static void
page_trace_slot(
	struct vm_heap *heap,
	struct vm_cell **slot)
{
	if (*slot != NULL)
		vm_heap_visit(heap, slot);
}

/*
 * Marks the nodes of a box, the boxes after it and all below them; by value, so none of them moves.  pending holds the boxes
 * to go on with, depth of them from the callers.  A box's parent is not followed: one taken by a newer tree names a box there.
 */
static void
page_trace_boxes(
	struct vm_heap *heap,
	const struct layout_box **pending,
	const struct layout_box *box,
	unsigned depth)
{
	const struct layout_box *child;
	const struct layout_box *next;
	unsigned base;

	/* Each box's node, then the boxes in it, then the ones after it. */
	base = depth;
	while (box != NULL) {
		if (box->node != NULL)
			vm_heap_mark(heap, &box->node->cell);
		if (box->contents_of != NULL)
			vm_heap_mark(heap, &box->contents_of->node.cell);
		child = box->first_child;
		next = box->next;
		if (child != NULL && next != NULL) {
			if (depth < PAGE_TRACE_DEPTH) {
				pending[depth++] = next;
			} else {
				/* Deeper than any layout is known to be: the stack takes the rest, and no box is left out. */
				page_trace_boxes(heap, pending, child, depth);
				child = NULL;
			}
		}
		box = child != NULL ? child : next;
		if (box == NULL && depth > base)
			box = pending[--depth];
	}
}

/* Visits the cells the page's own fields refer to: the document, the focus, the pointers' elements, the autofocus candidates, the frames' documents laid out, the elements whose sheet's event waits and the layout's nodes. */
static void
page_trace(
	struct vm_heap *heap,
	void *context)
{
	struct page_pointer_state *pointer;
	struct page_link_event *events;
	struct page_snap_record *record;
	struct page *page;
	size_t index;
	size_t chain;
	int axis;

	/* The document, its realm in a shared heap, and the focus. */
	page = context;
	page_trace_slot(heap, (struct vm_cell **)&page->document);
	page_trace_slot(heap, &page->realm_cell);
	page_trace_slot(heap, (struct vm_cell **)&page->focused);
	page_trace_slot(heap, (struct vm_cell **)&page->anchor.node);
	page_trace_slot(heap, (struct vm_cell **)&page->focus_dropped);
	page_trace_slot(heap, (struct vm_cell **)&page->tab_from);
	page_trace_slot(heap, (struct vm_cell **)&page->tab_from_prev);
	page_trace_slot(heap, (struct vm_cell **)&page->focus_coming);
	page_trace_slot(heap, (struct vm_cell **)&page->focus_document);
	page_trace_slot(heap, (struct vm_cell **)&page->editing.host);
	page_trace_slot(heap, (struct vm_cell **)&page->selecting.node);
	page_trace_slot(heap, (struct vm_cell **)&page->text_drag.element);
	page_trace_slot(heap, (struct vm_cell **)&page->drag.source);
	page_trace_slot(heap, (struct vm_cell **)&page->drag.node);
	page_trace_slot(heap, &page->drag.store);
	page_trace_slot(heap, (struct vm_cell **)&page->drag.target);

	/* What the input scrolls and presses. */
	page_trace_slot(heap, (struct vm_cell **)&page->scroll_latch);
	page_trace_slot(heap, (struct vm_cell **)&page->wheel_latch);
	page_trace_slot(heap, (struct vm_cell **)&page->snap.scroller);
	for (record = page->snap_records; record != NULL; record = record->next) {
		page_trace_slot(heap, (struct vm_cell **)&record->scroller);
		for (axis = 0; axis < 2; axis++) {
			for (index = 0; index < record->counts[axis]; index++)
				page_trace_slot(heap, (struct vm_cell **)&record->targets[axis][index].node);
		}
	}
	for (index = 0; index < PAGE_SCROLL_MOTIONS; index++)
		page_trace_slot(heap, (struct vm_cell **)&page->scroll_motions[index].scroller);
	page_trace_slot(heap, (struct vm_cell **)&page->scroll_shown);
	page_trace_slot(heap, (struct vm_cell **)&page->roll_node);
	page_trace_slot(heap, (struct vm_cell **)&page->bubble.owner);
	page_trace_slot(heap, (struct vm_cell **)&page->scroll_from);
	page_trace_slot(heap, (struct vm_cell **)&page->list_pressed);
	page_trace_slot(heap, (struct vm_cell **)&page->bar_pressed);
	page_trace_slot(heap, (struct vm_cell **)&page->grip_pressed);
	page_trace_slot(heap, (struct vm_cell **)&page->list_anchor);
	page_trace_slot(heap, (struct vm_cell **)&page->list_end);
	page_trace_slot(heap, (struct vm_cell **)&page->range_pressed);
	page_trace_slot(heap, (struct vm_cell **)&page->media_pressed);
	page_trace_slot(heap, (struct vm_cell **)&page->picker.owner);
	page_trace_slot(heap, (struct vm_cell **)&page->picker.highlight);
	page_trace_slot(heap, (struct vm_cell **)&page->picker.pending);
	page_trace_slot(heap, (struct vm_cell **)&page->suggest_for);

	/* The elements the mouse's :hover and a press's :active were given to, and the ones the states of the focus were. */
	for (chain = 0; chain < PAGE_POINTER_CHAIN_MAX; chain++) {
		page_trace_slot(heap, (struct vm_cell **)&page->hover.items[chain]);
		page_trace_slot(heap, (struct vm_cell **)&page->active.items[chain]);
		page_trace_slot(heap, (struct vm_cell **)&page->focus_within.items[chain]);
	}

	/* Each pointer's elements. */
	for (index = 0; index < PAGE_POINTERS_MAX; index++) {
		pointer = &page->pointers[index];
		page_trace_slot(heap, (struct vm_cell **)&pointer->over);
		page_trace_slot(heap, (struct vm_cell **)&pointer->capture);
		page_trace_slot(heap, (struct vm_cell **)&pointer->pending);
		page_trace_slot(heap, (struct vm_cell **)&pointer->pressed);
		page_trace_slot(heap, (struct vm_cell **)&pointer->down);
		page_trace_slot(heap, (struct vm_cell **)&pointer->down_root);
		page_trace_slot(heap, (struct vm_cell **)&pointer->click);
		page_trace_slot(heap, (struct vm_cell **)&pointer->link);
		page_trace_slot(heap, (struct vm_cell **)&pointer->slider);
		for (chain = 0; chain < PAGE_POINTER_CHAIN_MAX; chain++)
			page_trace_slot(heap, (struct vm_cell **)&pointer->over_chain[chain]);
	}

	/* The autofocus candidates, and the documents of the kept layouts of frames. */
	for (index = 0; index < PAGE_AUTOFOCUS_MAX; index++)
		page_trace_slot(heap, (struct vm_cell **)&page->autofocus[index]);
	for (index = 0; index < page->child_trees.count; index++)
		page_trace_slot(heap, (struct vm_cell **)&(*(struct page_child_tree **)wb_vector_at(&page->child_trees, index))->document);

	/* The link and style elements whose load or error event waits: a script may have taken them out of the document since. */
	events = page->link_events.items;
	for (index = 0; index < page->link_events.count; index++)
		page_trace_slot(heap, (struct vm_cell **)&events[index].element);

	/*
	 * The nodes of the page's layout, and of the one before it while a new one is made: the input and the caret look for
	 * places in the tree that stands also after a script took nodes out of the document, until the next layout.  While
	 * the document has the shape the layout was made of, it holds them all itself.  (A previous tree some boxes were taken
	 * from has not all of its own any more: it is not read again, and goes even when the new layout fails.)
	 */
	if (page->laid_out && page->laid_out_shape != page->document->shape_generation)
		page_trace_boxes(heap, page->trace_pending, page->layout.root, 0U);
	if (page->previous_laid_out)
		page_trace_boxes(heap, page->trace_pending, page->previous_layout.root, 0U);

	/* The documents and nodes of the search in the page. */
	page_find_trace(heap, page);
}

/*
 * Finds the page a document is shown by, for a native of one page's window
 * that was given a node of another page of its agent: the page of the
 * document's window, or page when the document has none that lives.
 */
struct page *
page_of_document(
	struct page *page,
	const struct dom_document *document)
{
	const struct bind_window *window;

	/* A page whose heap is its own is the only one there; a node of no document is asked of the caller's. */
	if (page->shared == NULL || document == NULL)
		return page;

	/* The document's window, which a retired one's host left. */
	window = document->view;
	if (window == NULL || window->detached || window->host.context == NULL)
		return page;
	return window->host.context;
}

/*
 * Destroys a page, its styles and its heap (one it shares stays, with what
 * other pages' scripts still hold of this one's documents).
 */
void
page_destroy(
	struct page *page)
{
	char **url;
	size_t index;

	/* A NULL page is nothing to destroy. */
	if (page == NULL)
		return;

	/* A document that stays in a shared heap keeps its URL as its own record. */
	if (page->shared != NULL)
		page_record_url(page);

	/* A change of the cookies would wake a page that is going: its watch ends first. */
	page_cookie_unwatch(page);

	/* Nor do its audio contexts, its WebGL contexts and its WebGPU runs, which end. */
	bind_web_audio_leave(page);
	bind_webgl_leave(page);
	bind_webgpu_leave(page);

	/* Modules that compile for its scripts would wake a page that is going: they are let go. */
	bind_wasm_leave(page);

	/* The input a request for files waits for is no root either, and the program hears that the request is over. */
	page_files_abandon(page);

	/* A drag's files being read would tell a page that is gone. */
	page_drag_forget(page);

	/* The search in the page and its copy of the text go with it. */
	page_find_release(page);

	/* The document a paste was for is no root of a heap that lasts, nor are what rests on a snap position. */
	page_clipboard_drop(page);
	page_snap_forget(page);

	/* An open select picker's table and text, and a validation bubble's. */
	page_picker_release(page);
	page_bubble_release(page);

	/* A parse that was not ended goes first (its parser reads the document the heap frees). */
	page_load_abort(page);
	page_given_release(page);

	/* Frees the display list, the layout, the fonts and the style engine, then every cell with the heap. */
	if (page->painted)
		paint_release(&page->paint);
	if (page->laid_out)
		layout_release(&page->layout);
	if (page->previous_laid_out)
		layout_release(&page->previous_layout);
	wb_vector_release(&page->containers);
	wb_vector_release(&page->painted_pins);
	page_child_tree_release(page);
	page_unskipped_release(page);
	if (page->transition_on)
		layout_transition_release(&page->transition);
	if (page->text_open)
		text_system_close(&page->text);
	page_download_release(page);
	page_media_release(page);
	page_images_release(page);
	pdf_view_release_all(&page->pdfs);
	page_base_release(page);
	wb_vector_release(&page->base_marks);
	wb_units_release(&page->editing.composed);
	page_icon_cancel(page);
	page_transition_cache_release(page);
	page_cache_report(page);
	page_autofocus_release(page);
	if (page->document != NULL) {
		page->document->change_scope = NULL;
		page->document->change_removed = NULL;
		page->document->control_validity = NULL;
	}
	css_engine_destroy(page->css);
	page_styles_retired_release(page);
	css_engine_destroy(page->query_css);
	css_motions_destroy(page->motions);
	page_timeline_table_release(&page->timelines);
	page_box_index_release(page);
	page_sheets_release(page);
	page_render_block_release(page);
	page_fonts_release(page);
	page_frames_release(page);

	/* The tab's observed URLs are owned separately from VM cells. */
	for (index = 0; index < page->visited_urls.count; index++) {
		url = wb_vector_at(&page->visited_urls, index);
		free(*url);
	}
	wb_vector_release(&page->visited_urls);
	page_modules_cancel(page);
	page_scripts_release(page);
	page_modules_release(page);

	/* Its windows, and its heap when it is the page's own. */
	if (page->shared != NULL) {
		page_leave_heap(page);
	} else {
		bind_window_destroy(page->window);
		vm_realm_destroy(page->realm);
		vm_heap_destroy(page->heap);
	}

	/* The surfaces of canvases that stay hold the list on. */
	canvas_spares_close(page->canvas_spares);
	bind_frame_tally_release(page->frame_tally);
	free(page->base);
	free(page->base_url);
	free(page->base_url_location);
	free(page->text_directive);
	free(page);
}

/* Writes the page's URL into its document's own record, which a window without a page reads (nothing when memory runs out). */
static void
page_record_url(
	struct page *page)
{
	struct wb_buffer text;
	struct vm_string *url;
	int error;

	/* A page that got no window has no location, and a document that has a URL of its own keeps it. */
	if (page->window == NULL || page->window->host.location == NULL || page->document->resource_url != NULL)
		return;

	/* The location as the window's scripts read it. */
	wb_buffer_init(&text);
	error = page->window->host.location(page, BIND_LOCATION_HREF, &text);
	if (error == 0) {
		url = vm_string_from_utf8(page->heap, wb_buffer_string(&text), text.length);
		if (url != NULL) {
			page->document->resource_url = url;
			dom_node_barrier(&page->document->node, url);
		}
	}
	wb_buffer_release(&text);
}

/*
 * Takes a page out of the heap it shares: its windows are left as retired
 * ones, its document stops calling the page, and nothing of the page's is
 * kept alive for it any more.
 */
static void
page_leave_heap(
	struct page *page)
{
	struct page **slot;
	struct page *last;
	size_t index;

	/* The windows of its documents (a page that failed to be made may have none). */
	if (page->window != NULL)
		bind_windows_retire(page->window, &page->windows);

	/* What its document called of the page. */
	if (page->document != NULL) {
		page->document->attribute_styled = NULL;
		page->document->attribute_styled_context = NULL;
		page->document->change_scope = NULL;
		page->document->change_scope_context = NULL;
		page->document->change_removed = NULL;
		dom_keep_removed(page->document, 0);
	}

	/* The cells its fields refer to. */
	vm_heap_remove_tracer(page->heap, page_trace, page);

	/* Its place among the heap's pages, which the last takes (none when it failed to be made). */
	for (index = 0; index < page->shared->pages.count; index++) {
		slot = wb_vector_at(&page->shared->pages, index);
		if (*slot != page)
			continue;
		last = *(struct page **)wb_vector_at(&page->shared->pages, page->shared->pages.count - 1U);
		*slot = last;
		wb_vector_pop(&page->shared->pages);
		break;
	}
}

/*
 * Loads an HTML document from its bytes and gathers its style sheets.
 *
 * The bytes are read in the encoding they declare themselves (a byte order
 * mark or a meta), or are guessed to be in.
 */
int
page_load_html(
	struct page *page,
	const unsigned char *bytes,
	size_t length)
{
	struct page_document_choice choice;
	int error;

	/* A document with no response of its own is HTML. */
	page_document_choose(NULL, 0, 0, bytes, length, &choice);

	/* The parse, the styles. */
	error = page_load_html_typed(page, bytes, length, &choice);
	if (error != 0)
		return error;

	/* Succeeded: the page holds the document and its styles. */
	return 0;
}

/*
 * Loads the viewer of a PDF into the page, as page_load_html loads a
 * document: the viewer is attached to the page's window and document, and
 * the page is then finished as any parsed one.  No response header's policy
 * applies to the viewer.
 */
int
page_load_pdf(
	struct page *page,
	struct wb_buffer *body,
	const char *location)
{
	int error;

	/* The URL the document is at, which its sandbox then takes no origin from. */
	error = page_note_location(page, location);
	if (error != 0)
		return error;

	/* The viewer's styles are the browser's own, so no policy is asked about them. */
	page->document->style_admitted = NULL;
	page->document->style_elem_governed = 0;
	error = pdf_view_attach(page->window, page->document, body, page->base, &page->pdfs, page, page_pdf_wake, page);
	page->origin = *bind_window_origin(page->window);
	if (error != 0)
		return error;

	/* The document is parsed: its events and its styles. */
	error = bind_window_update_ready_state(page->window, "interactive");
	if (error != 0)
		return error;
	error = page_finish_html(page, 0);
	if (error != 0)
		return error;

	/* Succeeded: the page holds the viewer. */
	return 0;
}

/*
 * Makes a frame's window the viewer of a PDF, as page_load_pdf makes the
 * page's own.
 */
int
page_frame_pdf(
	struct page *page,
	struct bind_window *window,
	struct wb_buffer *body,
	const char *location)
{
	int error;

	/* The viewer's styles are the browser's own, so no policy is asked about them. */
	window->document->style_admitted = NULL;
	window->document->style_elem_governed = 0;
	error = pdf_view_attach(window, window->document, body, location, &page->pdfs, page, page_pdf_wake, page);
	if (error != 0)
		return error;

	/* Succeeded: the frame holds the viewer. */
	return 0;
}

/*
 * Does what a control of a PDF viewer does.
 */
void
page_pdf_activate(
	struct dom_element *element)
{
	/* The viewer of the element's document. */
	pdf_view_activate(element->node.document->pdf, element);
}

/*
 * Gives the focused document's PDF viewer a key.
 */
int
page_pdf_key(
	struct page *page,
	const char *key,
	unsigned modifiers)
{
	struct dom_document *document;
	int taken;

	/* The keys of a frame's viewer are taken only while the frame has the focus. */
	document = page_focused_document(page);
	if (document == NULL || document->pdf == NULL)
		return 0;
	taken = pdf_view_key(document->pdf, key, modifiers);

	/* Reports whether the viewer took it. */
	return taken;
}

/*
 * Gives a finger to the PDF viewers of the page.
 */
int
page_pdf_finger(
	struct page *page,
	const struct dom_node *node,
	int what,
	uint32_t contact,
	const struct page_pointer *pointer)
{
	struct dom_document *document;
	double x;
	double y;
	int on_pages;
	int others;

	/* A finger that goes down is the viewer's of the document it goes down in; a later one is the viewer's that has it. */
	if (page->pdfs == NULL)
		return 0;
	if (what == PAGE_TOUCH_DOWN)
		document = node != NULL ? node->document : NULL;
	else
		document = pdf_view_finger_document(page->pdfs, contact);
	if (document == NULL || document->pdf == NULL)
		return 0;

	/* Its place in the viewer's viewport. */
	page_pdf_point(page, document, pointer, &x, &y);
	on_pages = node != NULL && document->pdf_box != NULL && node == &document->pdf_box->node;
	others = pdf_view_finger(document->pdf, what, contact, x, y, on_pages);
	return others;
}

/*
 * Gives a turn of the wheel under Control to the PDF viewer of a node's
 * document.
 */
int
page_pdf_wheel(
	struct page *page,
	const struct dom_node *node,
	const struct page_pointer *pointer)
{
	struct dom_document *document;
	double x;
	double y;

	/* The viewer of the document under the pointer. */
	document = node != NULL ? node->document : NULL;
	if (document == NULL || document->pdf == NULL)
		return 0;
	page_pdf_point(page, document, pointer, &x, &y);
	pdf_view_wheel(document->pdf, x, y, pointer->delta_y);

	/* Succeeded: the viewer took the turn. */
	return 1;
}

/*
 * Carries out a click or a tap on the box of a PDF viewer's pages: *taken says
 * a link was there.  A URL the page itself is to follow is left in href with
 * *follow 1; a frame's viewer points its frame at it.  Returns 0 or ENOMEM.
 */
int
page_pdf_click(
	struct page *page,
	const struct dom_node *node,
	const struct page_pointer *pointer,
	struct wb_buffer *href,
	int *follow,
	int *taken)
{
	struct dom_document *document;
	struct wb_buffer url;
	double x;
	double y;
	int across;
	int along;
	int started;
	int error;

	/* Only the box of the pages of a viewer's document. */
	*taken = 0;
	document = node->document;
	if (document == NULL || document->pdf == NULL || document->pdf_box == NULL || node != &document->pdf_box->node)
		return 0;

	/* A mouse that moved away from where it was pressed did not click. */
	if (pointer->contact == 0U) {
		across = abs(pointer->x - page->pointers[0].down_x);
		along = abs(pointer->y - page->pointers[0].down_y);
		if (across > PAGE_DRAG_SLOP || along > PAGE_DRAG_SLOP)
			return 0;
	}

	/* The viewer carries out a link into the document and hands back the URL of another. */
	wb_buffer_init(&url);
	page_pdf_point(page, document, pointer, &x, &y);
	*taken = pdf_view_click(document->pdf, x, y, &url);

	/* The page follows its own; a frame's viewer points the frame at it, with no referrer. */
	error = 0;
	if (url.length != 0 && document == page->document) {
		error = wb_buffer_append_string(href, wb_buffer_string(&url));
		if (error == 0)
			*follow = 1;
	} else if (url.length != 0) {
		error = bind_frame_navigate(document->view, bind_window_origin(document->view), NULL, 0, wb_buffer_string(&url), url.length, NULL, NULL, &started);
	}
	wb_buffer_release(&url);
	if (error != 0)
		return error;

	/* Succeeded: the click was looked at. */
	return 0;
}

/*
 * Begins a selection in a PDF's text for a press on a viewer's pages.
 */
int
page_pdf_select_press(
	struct page *page,
	const struct dom_node *node,
	const struct page_pointer *pointer,
	int *taken)
{
	struct dom_document *document;
	double x;
	double y;
	int clicks;
	int extend;

	/* Only the box of the pages of a viewer's document. */
	*taken = 0;
	document = node->document;
	if (document == NULL || document->pdf == NULL || document->pdf_box == NULL || node != &document->pdf_box->node)
		return 0;
	*taken = 1;

	/* The mouse's shift extends and its second and third presses take a word and a line; a finger presses once. */
	clicks = 1;
	extend = 0;
	if (pointer->contact == 0U) {
		clicks = pointer->clicks;
		if ((pointer->modifiers & BIND_MOD_SHIFT) != 0U)
			extend = 1;
	}

	/* A press that asks for a menu keeps what is selected. */
	if (pointer->button == BROWSER_BUTTON_SECONDARY && clicks < 2)
		return 0;

	/* The place in the viewer's viewport. */
	page_pdf_point(page, document, pointer, &x, &y);
	pdf_view_select_press(document->pdf, x, y, clicks, extend);

	/* Succeeded: the viewer has the press. */
	return 0;
}

/*
 * Extends the selection of the PDF pressed to a place of the document.
 */
void
page_pdf_select_to(
	struct page *page,
	int x,
	int y)
{
	struct page_pointer pointer;
	struct dom_node *node;
	double at_x;
	double at_y;

	/* The viewer of the pages pressed, which the page may have lost since. */
	node = page->selecting.node;
	if (node == NULL || node->document == NULL || node->document->pdf == NULL)
		return;

	/* The place as a pointer in the view would be there. */
	memset(&pointer, 0, sizeof(pointer));
	pointer.x = x;
	pointer.y = y;
	pointer.client_x = x - page->selecting.shift_x;
	pointer.client_y = y - (int)page->scroll_y;
	page_pdf_point(page, node->document, &pointer, &at_x, &at_y);
	pdf_view_select_drag(node->document->pdf, at_x, at_y);
}

/*
 * Carries out a copy or a select all for a PDF viewer's pages.
 */
int
page_pdf_command(
	struct page *page,
	struct dom_document *document,
	int command,
	int *taken)
{
	/* Only a viewer's document. */
	*taken = 0;
	if (document->pdf == NULL)
		return 0;
	*taken = 1;

	/* A copy waits for the pages not read yet; with all read, it goes now. */
	if (command == BIND_CLIPBOARD_COPY) {
		pdf_view_copy(document->pdf);
		page_pdf_copy_take(page);
	} else if (command == BIND_CLIPBOARD_SELECT_ALL) {
		pdf_view_select_all(document->pdf);
	}

	/* Succeeded: the command is carried out; a viewer has nothing to cut. */
	return 0;
}

/*
 * Reports how long until a PDF viewer's zoom has rested.
 */
int
page_pdf_timeout(
	const struct page *page)
{
	int timeout;

	/* The soonest of the viewers'. */
	timeout = pdf_view_timeout(page->pdfs);
	return timeout;
}

/* Places a pointer in the viewport of a document the page shows (its own, or an iframe's), in device pixels. */
static void
page_pdf_point(
	struct page *page,
	const struct dom_document *document,
	const struct page_pointer *pointer,
	double *x,
	double *y)
{
	struct bind_mouse mouse;

	/* The page's own viewport, unless the document is an iframe's. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)pointer->client_x;
	mouse.client_y = (double)pointer->client_y;
	if (document->pdf_box != NULL)
		page_input_frame_point(page, &document->pdf_box->node, pointer->x, pointer->y, &mouse);
	*x = mouse.client_x;
	*y = mouse.client_y;
}

/* Puts the text of a copy of a PDF whose pages are all read on the clipboard; a program that takes none is left alone. */
static void
page_pdf_copy_take(
	struct page *page)
{
	struct wb_buffer text;
	int taken;

	/* What a viewer has ready, if anything. */
	wb_buffer_init(&text);
	taken = pdf_view_copy_take(page->pdfs, &text);
	if (taken)
		(void)page_clipboard_put_text(page, wb_buffer_string(&text), text.length);
	wb_buffer_release(&text);
}

/*
 * Reports whether a PDF is shown in the viewer here.
 */
int
page_pdf_available(
	void)
{
	/* What the system has is looked at once. */
	wb_once_run(&page_pdf_once, page_pdf_look, NULL);

	/* Reports what was found. */
	return page_pdf_found;
}

/*
 * Takes what the readers of the page's PDF documents answered.
 */
void
page_pdf_process(
	struct page *page)
{
	uint64_t began;
	int changed;

	/* A page with no viewer has nothing to take. */
	if (page->pdfs == NULL)
		return;

	/* Each viewer of the page; then one tile a frame: the next waits for the list or its scene to show the last one. */
	began = wb_os_thread_ns();
	pdf_view_process(page->pdfs);
	page_pdf_copy_take(page);
	if (!page->painted || page->painted_images_pixels == page->images_pixels_generation) {
		changed = pdf_view_apply(page->pdfs);
		if (changed)
			page->images_pixels_generation++;
	}
	page_pdf_timed(began);
}

/*
 * Brings the page's PDF viewers up to where the screen is.
 */
void
page_pdf_frame(
	struct page *page)
{
	struct dom_element *field;
	uint64_t began;
	int repaint;
	int resized;
	int waiting;

	/* A page with no viewer has nothing to bring up. */
	if (page->pdfs == NULL)
		return;
	began = wb_os_thread_ns();

	/* The tiles asked for the screen; a list that no longer serves it is painted again. */
	repaint = pdf_view_step(page->pdfs, page_pdf_seen, page, page_focused_element(page));
	if (repaint)
		page->pdf_generation++;

	/* A frame whose box took another size has its pages arranged anew: the next round reads the new width. */
	resized = pdf_view_resized(page->pdfs);
	if (resized)
		page_wake(page);

	/* A password wanted: its field has the focus, so that it is typed at once. */
	field = pdf_view_focus_take(page->pdfs);
	if (field != NULL) {
		(void)page_focus_control(page, field);
		page_wake(page);
	}

	/* A tile still waiting for its frame asks for the next one, once the last shows. */
	waiting = pdf_view_waiting(page->pdfs);
	if (waiting && (!page->painted || page->painted_images_pixels == page->images_pixels_generation))
		page_wake(page);
	page_pdf_timed(began);
}

/*
 * Ends the helpers of a page put away for going back.
 */
void
page_pdf_suspend(
	struct page *page)
{
	/* Each viewer keeps its bytes and its place. */
	pdf_view_suspend(page->pdfs);
}

/*
 * Lets the documents of a page shown again be read.
 */
void
page_pdf_resume(
	struct page *page)
{
	/* Each viewer may start a helper again. */
	pdf_view_resume(page->pdfs);
}

/*
 * Reports whether a PDF of the page lost its bytes.
 */
int
page_pdf_lost(
	const struct page *page)
{
	int lost;

	/* Any viewer of the page or of its frames. */
	lost = pdf_view_lost(page->pdfs);

	/* Reports it. */
	return lost;
}

/* Notes how long a run of the PDF viewers' work on the page's thread took. */
static void
page_pdf_timed(
	uint64_t began)
{
	/* The longest so far. */
	wb_stats_max(WB_STAT_PDF_WORK_MAX_US, (int64_t)((wb_os_thread_ns() - began) / 1000U));
}

/* Tells a PDF viewer whether the frame its document is in shows. */
static int
page_pdf_seen(
	void *context,
	const struct dom_element *frame)
{
	double edges[4];
	int any;

	/* What the top viewport shows of it. */
	page_frame_seen(context, frame, edges, &any);
	return any;
}

/* Finds out whether a PDF's reader can be started here (wb_once_run's call). */
static void
page_pdf_look(
	void *argument)
{
	UNUSED_PARAMETER(argument);

	/* The system and the helper's program. */
	page_pdf_found = wb_pdf_client_available();
}

/*
 * Tells whether a local file is a PDF for the viewer: its name (a file: URL's before its query and fragment, when url
 * is set) ends with .pdf in any case, and its first bytes are a PDF's.  Its type alone is read from its name.
 */
static int
page_local_pdf(
	const char *name,
	int url,
	const unsigned char *bytes,
	size_t length)
{
	static const char suffix[] = ".pdf";
	size_t end;
	size_t index;
	char character;
	int differs;

	/* Its first bytes. */
	if (length < 5)
		return 0;
	differs = memcmp(bytes, "%PDF-", 5);
	if (differs != 0)
		return 0;

	/* Where its name ends. */
	if (url)
		end = strcspn(name, "?#");
	else
		end = strlen(name);
	if (end < sizeof(suffix) - 1)
		return 0;

	/* Its extension. */
	for (index = 0; index < sizeof(suffix) - 1; index++) {
		character = name[end - (sizeof(suffix) - 1) + index];
		if (character >= 'A' && character <= 'Z')
			character = (char)(character - 'A' + 'a');
		if (character != suffix[index])
			return 0;
	}

	/* Succeeded: both say it is a PDF. */
	return 1;
}

/* A reader's answer waits: the page's embedder is rung (called from the reader's thread). */
static void
page_pdf_wake(
	void *context)
{
	/* The page's own way to be woken. */
	page_wake(context);
}

/* Loads an HTML document, or a text shown as one, as its response was decided to be, and gathers its style sheets. */
static int
page_load_html_typed(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice)
{
	int error;

	/* The parse, then what follows it once the sheets came. */
	error = page_parse_html(page, bytes, length, choice, NULL);
	if (error != 0)
		return error;
	error = page_finish_html(page, 0);
	if (error != 0)
		return error;

	/* Succeeded: the page holds the document and its styles. */
	return 0;
}

/*
 * Parses an HTML document's bytes into the page's document, running the
 * scripts the parser reaches.  When waits is given and the parser waits for a
 * script, the parse is left under way with the bytes kept (*waits), for
 * page_load_end once the script ran; else it is waited for here.
 */
static int
page_parse_html(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice,
	int *waits)
{
	int pieces;
	int blocked;
	int error;

	/* A picture, a sound or a video opened by itself is shown by a document the page makes around it. */
	if (choice->kind == PAGE_DOCUMENT_IMAGE || choice->kind == PAGE_DOCUMENT_MEDIA) {
		error = page_parse_media(page, bytes, length, choice);
		if (error != 0)
			page_load_abort(page);
		return error;
	}

	/* The parse in one piece: it starts and takes all the bytes. */
	error = page_parse_start(page, bytes, length, choice, &pieces);
	if (error == 0)
		error = page_parse_feed(page, bytes, length);

	/* A parser that waits for a script goes on later, when the caller can: it keeps the bytes. */
	blocked = 0;
	if (error == 0 && waits != NULL)
		blocked = page_parse_blocked(page);
	if (blocked) {
		error = wb_buffer_append(&page->parse_source, bytes, length);
		if (error == 0) {
			*waits = 1;
			return 0;
		}
	}

	/* Then it ends. */
	if (error == 0)
		error = page_parse_end(page, bytes, length);
	if (error != 0)
		page_load_abort(page);
	return error;
}

/*
 * Makes the document of a picture, a sound or a video opened by itself and parses it, the bytes of the response kept for
 * its element (page->given) so that nothing is fetched again (a local file of a media is read by the element itself).  A
 * picture whose header gives no size is not shown, and a media with no byte to play has no element: a line of text says so.
 */
static int
page_parse_media(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice)
{
	static const char declared[] = "text/html; charset=utf-8";
	struct page_document_choice markup_choice;
	struct wb_buffer url;
	struct wb_buffer location;
	struct wb_buffer markup;
	int width;
	int height;
	int probe;
	int shown;
	int media;
	int local;
	int player;
	int keep;
	int framed;
	int pieces;
	int error;

	/* What the element is, and whether the page's location is a local file's path. */
	media = 0;
	if (choice->kind == PAGE_DOCUMENT_MEDIA)
		media = 1;
	page->media_document = media;
	local = wb_os_path_is_absolute(page->base);

	/* A size in the header says a picture can be shown, and names it in the title. */
	width = 0;
	height = 0;
	shown = 0;
	if (!media) {
		probe = img_probe(bytes, length, &width, &height);
		if (probe == 0 && width > 0 && height > 0)
			shown = 1;
	}

	/* A picture or a media is laid out otherwise in a frame, whose page has the documents around it above. */
	framed = 0;
	if (page->embedder_origins.length != 0)
		framed = 1;

	/* A media gets an element unless a top-level response had no byte of it: the element would ask for it again. */
	player = media;
	if (!framed && !local && length == 0U)
		player = 0;

	/* The bytes are kept for a picture that can be shown, and for a non-empty media that is not read from its file. */
	keep = shown;
	if (player && !local && length != 0U)
		keep = 1;

	/* The markup around the URL the document is at. */
	wb_buffer_init(&url);
	wb_buffer_init(&location);
	wb_buffer_init(&markup);
	error = page_media_url(page, &url);
	if (error == 0)
		error = page_media_markup(wb_buffer_string(&url), choice, framed, player, shown, width, height, &markup);

	/* The location the element will ask for, resolved as it resolves its source, and the bytes it is to have, before the parser reaches it. */
	if (error == 0)
		error = page_resolve_href(page, wb_buffer_string(&url), &location);
	page_given_release(page);
	if (error == 0 && keep)
		error = page_given_keep(page, wb_buffer_string(&location), bytes, length);
	wb_buffer_release(&url);
	wb_buffer_release(&location);

	/* Reads the markup, as HTML in UTF-8, whose inline styles the page's policy is not asked about. */
	if (error == 0) {
		page_document_choose(declared, sizeof(declared) - 1U, 0, markup.data, markup.length, &markup_choice);
		markup_choice.own_markup = 1;
		error = page_parse_start(page, markup.data, markup.length, &markup_choice, &pieces);
	}
	if (error == 0)
		error = page_parse_end(page, markup.data, markup.length);
	wb_buffer_release(&markup);

	/*
	 * A picture's bytes the parser did not take are not kept: they stand for a fetch only while the page's own markup is
	 * read.  A media's element takes its own when it selects its source, after the parse.
	 */
	if (!media || error != 0)
		page_given_release(page);
	if (error != 0)
		return error;

	/* The type of the response is the document's contentType, and the markup, which has no DOCTYPE, is not quirks. */
	page->document->resource_mime = vm_string_from_utf8(page->heap, choice->type, strlen(choice->type));
	if (page->document->resource_mime == NULL)
		return ENOMEM;
	dom_node_barrier(&page->document->node, page->document->resource_mime);
	page->document->quirks = DOM_NO_QUIRKS;

	/* Succeeded: the document holds the element. */
	return 0;
}

/* Writes the URL a document made around a picture names: the page's location, or a file's path as its file: URL. */
static int
page_media_url(
	const struct page *page,
	struct wb_buffer *url)
{
	int absolute;
	int error;

	/* A local file's location is its path. */
	absolute = wb_os_path_is_absolute(page->base);
	if (absolute)
		error = net_url_from_file_path(page->base, url);
	else
		error = wb_buffer_append_string(url, page->base);
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/* Writes the name a picture's title gives it: the last segment of its URL's path, percent-decoded, or else its host. */
static int
page_media_name(
	const char *url,
	struct wb_buffer *name)
{
	struct net_url parsed;
	const char *segment;
	const char *slash;
	int error;

	/* What does not parse as a URL names nothing. */
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* A path that is not one of segments (a data: URL's) names nothing either. */
	error = 0;
	if (!parsed.opaque_path && parsed.path != NULL) {
		segment = parsed.path;
		slash = strrchr(parsed.path, '/');
		if (slash != NULL)
			segment = slash + 1;
		error = net_percent_decode(segment, strlen(segment), name);
	}

	/* A path that ends in a slash, or none, leaves the host. */
	if (error == 0 && name->length == 0 && parsed.host != NULL)
		error = wb_buffer_append_string(name, parsed.host);
	net_url_release(&parsed);
	if (error != 0)
		return error;

	/* Succeeded: the name is written, or none. */
	return 0;
}

/*
 * Writes the markup of the document made around a picture or a media; framed tells a frame's picture or media.  The
 * URL, the name and the type are the only text from outside that goes into it, and each is escaped.
 */
int
page_media_markup(
	const char *url,
	const struct page_document_choice *choice,
	int framed,
	int player,
	int shown,
	int width,
	int height,
	struct wb_buffer *markup)
{
	struct wb_buffer name;
	char size[64];
	const char *body;
	const char *close;
	const char *video_close;
	const char *space;
	int frame_player;
	int error;

	/* How the element stands in the window, or in the frame. */
	frame_player = 0;
	if (framed && player)
		frame_player = 1;
	body = page_media_body;
	close = page_media_image_close;
	video_close = page_media_video_close;
	if (frame_player) {
		body = page_media_frame_media_body;
		video_close = page_media_frame_video_close;
	} else if (framed) {
		body = page_media_frame_body;
		close = page_media_frame_image_close;
	}

	/* The name the title and the message give. */
	wb_buffer_init(&name);
	error = page_media_name(url, &name);

	/* The head: the title, empty for a frame's media, with the picture's size when it is shown. */
	if (error == 0)
		error = wb_buffer_append_string(markup, page_media_head);
	if (error == 0 && !frame_player)
		error = page_markup_escape(markup, name.data, name.length);
	if (error == 0 && shown) {
		space = "";
		if (name.length != 0)
			space = " ";
		snprintf(size, sizeof(size), "%s(%d\xc3\x97%d)", space, width, height);
		error = wb_buffer_append_string(markup, size);
	}
	if (error == 0)
		error = wb_buffer_append_string(markup, body);

	/* The element, or without one the start of the line that says so. */
	if (error == 0 && player) {
		error = wb_buffer_append_string(markup, page_media_video_open);
		if (error == 0)
			error = page_markup_escape(markup, (const unsigned char *)url, strlen(url));
		if (error == 0)
			error = wb_buffer_append_string(markup, video_close);
	} else if (error == 0 && shown) {
		error = wb_buffer_append_string(markup, page_media_image_open);
		if (error == 0)
			error = page_markup_escape(markup, (const unsigned char *)url, strlen(url));
		if (error == 0)
			error = wb_buffer_append_string(markup, close);
	} else if (error == 0 && choice->kind == PAGE_DOCUMENT_MEDIA) {
		error = wb_buffer_append_string(markup, "<p>This file cannot be played: ");
	} else if (error == 0) {
		error = wb_buffer_append_string(markup, "<p>This picture cannot be shown: ");
	}

	/* The end of a message's line: a top-level media's is hidden until it fails; a shown picture or framed media has none. */
	if (error == 0 && !shown && !frame_player) {
		error = page_markup_escape(markup, name.data, name.length);
		if (error == 0)
			error = wb_buffer_append_string(markup, " (");
		if (error == 0)
			error = page_markup_escape(markup, (const unsigned char *)choice->type, strlen(choice->type));
		if (error == 0)
			error = wb_buffer_append_string(markup, ")</p>");
	}
	wb_buffer_release(&name);
	if (error != 0)
		return error;

	/* Succeeded: the markup is written. */
	return 0;
}

/* Appends text to markup with what would end a text or a quoted attribute value written as character references. */
static int
page_markup_escape(
	struct wb_buffer *markup,
	const unsigned char *text,
	size_t length)
{
	size_t index;
	int error;

	/* Byte by byte: the bytes of a UTF-8 sequence are none of those written otherwise. */
	for (index = 0; index < length; index++) {
		switch (text[index]) {
		case '&':
			error = wb_buffer_append_string(markup, "&amp;");
			break;
		case '<':
			error = wb_buffer_append_string(markup, "&lt;");
			break;
		case '>':
			error = wb_buffer_append_string(markup, "&gt;");
			break;
		case '"':
			error = wb_buffer_append_string(markup, "&quot;");
			break;
		default:
			error = wb_buffer_append_byte(markup, text[index]);
			break;
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/* Keeps a copy of the bytes a document made around a picture or a media was given, for the element that asks for their location. */
static int
page_given_keep(
	struct page *page,
	const char *location,
	const unsigned char *bytes,
	size_t length)
{
	/* Where they are of. */
	page->given_location = strdup(location);
	if (page->given_location == NULL)
		return ENOMEM;

	/* The bytes, in storage of just their size (a media keeps it while it plays), with the NUL a buffer has after them. */
	page->given.data = malloc(length + 1U);
	if (page->given.data == NULL) {
		page_given_release(page);
		return ENOMEM;
	}
	memcpy(page->given.data, bytes, length);
	page->given.data[length] = '\0';
	page->given.length = length;
	page->given.capacity = length + 1U;

	/* Succeeded: the element can take them. */
	return 0;
}

/*
 * Starts the parse of an HTML document: decides the encoding it is read in
 * (from all its bytes), and makes the parser that takes the text as
 * page_parse_feed gives it.  *pieces says whether the text may be given in
 * pieces cut before a "<": that reads the same as the whole only in the
 * encodings that decode a prefix of the bytes the way they decode them all
 * (UTF-8, the single-byte ones, and the two-byte ones whose second byte is
 * never a "<", where a first byte before one is an error either way), not in
 * GBK and gb18030 (a broken four-byte sequence reads differently), ISO-2022-JP
 * (it keeps its state) nor UTF-16.
 */
static int
page_parse_start(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice,
	int *pieces)
{
	struct html_parser *parser;
	size_t skip;
	int encoding;
	int charset;
	int marked;
	int json;
	int error;

	/* The document's bytes are in hand, which a document read at once reports as its first bytes. */
	page->fetched_us = wb_stats_now_us();

	/* The encoding the document is in: a text reads no meta element, and a JSON one that declares none is UTF-8. */
	if (choice->kind == PAGE_DOCUMENT_TEXT) {
		encoding = html_encoding_determine_text(bytes, length, choice->declared, choice->declared_length);
		charset = wb_encoding_from_content_type(choice->declared, choice->declared_length);
		json = page_json_type(choice->type);
		if (json && charset == WB_ENCODING_NONE)
			encoding = WB_ENCODING_UTF_8;
	} else {
		encoding = html_encoding_determine(bytes, length, choice->declared, choice->declared_length, WB_ENCODING_NONE);
	}

	/* A byte order mark wins (the decoder drops it). */
	marked = wb_encoding_bom(bytes, length, &skip);
	if (marked != WB_ENCODING_NONE)
		encoding = marked;
	if (!wb_encoding_decodes(encoding))
		encoding = WB_ENCODING_UTF_8;
	page->parse_encoding = encoding;
	page->parse_fed = 0;

	/* The scripts the parser runs see the encoding as document.characterSet. */
	page->document->character_set = encoding;
	*pieces = page_encoding_pieces(encoding);

	/* Parses the text into the document, with scripting unless its sandbox forbids scripts: each script runs when the parser reaches its end. */
	error = html_parser_create(&parser, page->document, (page->window->sandbox & BIND_SANDBOX_SCRIPTS) == 0);
	if (error != 0)
		return error;

	/* The page runs the scripts the parser reaches. */
	html_parser_set_script_hook(parser, page_run_script_element, page);
	html_parser_set_image_hook(parser, page_image_parsed, page);
	html_parser_set_meta_hook(parser, bind_csp_meta_parsed, page->window);
	html_parser_set_style_hook(parser, page_style_parsed, page);
	html_parser_set_close_hook(parser, page_render_block_closed, page);
	page->parser = parser;

	/* What a frame the parser meets shows at once (a file, a data: URL) comes in a task after this parse, as what the network brings does. */
	page->frames_held = !page->frames_presented;

	/* The markup the browser made around a picture or a media keeps its own style. */
	if (choice->own_markup)
		html_parser_set_own_markup(parser);

	/* No tag is read in a response that is not markup. */
	error = page_parse_text(page, choice);
	if (error != 0)
		return error;

	/* Succeeded: the parser waits for the text. */
	return 0;
}

/* Makes the document about to be parsed a plain text one when its response was decided to be a text. */
static int
page_parse_text(
	struct page *page,
	const struct page_document_choice *choice)
{
	int error;

	/* Markup is parsed as such. */
	if (choice->kind != PAGE_DOCUMENT_TEXT)
		return 0;

	/* The type decided is the document's contentType. */
	page->document->resource_mime = vm_string_from_utf8(page->heap, choice->type, strlen(choice->type));
	if (page->document->resource_mime == NULL)
		return ENOMEM;
	dom_node_barrier(&page->document->node, page->document->resource_mime);

	/* Its text goes into one element. */
	error = html_parser_begin_text(page->parser);
	if (error != 0)
		return error;

	/* Succeeded: the parser takes the text as it comes. */
	return 0;
}

/* Tells whether a type, lowercase and with no parameter, is one of JSON. */
int
page_json_type(
	const char *type)
{
	size_t length;
	int differs;

	/* The two names of JSON itself. */
	differs = strcmp(type, "application/json");
	if (differs == 0)
		return 1;
	differs = strcmp(type, "text/json");
	if (differs == 0)
		return 1;

	/* A type with the JSON suffix. */
	length = strlen(type);
	if (length < 5)
		return 0;
	differs = strcmp(type + length - 5, "+json");
	if (differs == 0)
		return 1;

	/* Succeeded: it is not JSON. */
	return 0;
}

/*
 * Tells whether a document in an encoding may be given to the parser in
 * pieces cut before a "<" (page_parse_start says which).
 */
static int
page_encoding_pieces(
	int encoding)
{
	/* UTF-8, x-user-defined and the two-byte ones whose second byte is never a "<". */
	if (encoding == WB_ENCODING_UTF_8 || encoding == WB_ENCODING_X_USER_DEFINED || encoding == WB_ENCODING_BIG5 ||
	    encoding == WB_ENCODING_EUC_JP || encoding == WB_ENCODING_SHIFT_JIS || encoding == WB_ENCODING_EUC_KR)
		return 1;

	/* The single-byte ones. */
	return encoding >= WB_ENCODING_SINGLE_BYTE_FIRST && encoding < WB_ENCODING_SINGLE_BYTE_FIRST + WB_ENCODING_SINGLE_BYTE_COUNT;
}

/* Aborts the parse of the page's document under way (no event: the window's readiness is the caller's): 1 when there was one. */
int
page_parse_abort(
	struct page *page)
{
	/* Only a parse that is still going on is aborted. */
	if (page->parser == NULL || !html_parser_active(page->parser))
		return 0;
	html_parser_abort(page->parser);
	page->parse_aborted = 1;

	/* The deferred scripts never run, nor do the parser-inserted async ones still on their way. */
	page_deferred_release(&page->modules);
	page_scripts_abort(page);
	return 1;
}

/*
 * Runs a microtask checkpoint of the page as a piece of the host's work, unless it runs inside one or under a script:
 * the cells nothing has are freed while its scripts run, so that the caller keeps none over it but in a root or a pin.
 */
int
page_task_checkpoint(
	struct page *page)
{
	struct vm_cover cover;
	int error;

	/* The jobs, and what the host goes on with after them. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_checkpoint_covered(cover, page->window);
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* Succeeded: the microtasks ran. */
	return 0;
}

/* Tells the scripts that the page's document is interactive, as a piece of the host's work as page_task_checkpoint is one. */
int
page_tell_interactive(
	struct page *page)
{
	struct vm_cover cover;
	int error;

	/* The state, and readystatechange when it is a new one. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_window_update_ready_state_covered(cover, page->window, "interactive");
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* Succeeded: the document is interactive. */
	return 0;
}

/* Gives the parser the text of the bytes up to end that it was not given yet (bytes is the whole document). */
static int
page_parse_feed(
	struct page *page,
	const unsigned char *bytes,
	size_t end)
{
	struct wb_units units;
	int running;
	int used;
	int error;

	/* Nothing new (an empty document is still given, once, as an empty text). */
	if (end == page->parse_fed && end != 0)
		return 0;

	/* An aborted parse throws the rest of the input away. */
	if (page->parse_aborted) {
		page->parse_fed = end;
		return 0;
	}

	/* The new bytes in the encoding the document is in. */
	wb_units_init(&units);
	error = wb_encoding_decode(page->parse_encoding, bytes + page->parse_fed, end - page->parse_fed, &units, &used);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* The parser reads them, running the scripts it reaches. */
	page->parse_fed = end;
	running = page->parse_running;
	page->parse_running = 1;
	error = html_parser_feed(page->parser, units.data, units.length);
	page->parse_running = running;
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* The parser has read what came: the observers hear of what it put in. */
	error = page_task_checkpoint(page);
	if (error != 0)
		return error;

	/* Succeeded: the new bytes are in the document. */
	return 0;
}

/* Gives the parser the rest of the document and finishes the parse, which ends. */
static int
page_parse_end(
	struct page *page,
	const unsigned char *bytes,
	size_t length)
{
	struct html_parser *parser;
	int running;
	int error;

	/* The rest, then the end of the input, each once the scripts the parser waits for ran. */
	error = page_parse_feed(page, bytes, length);
	if (error == 0)
		error = page_scripts_wait_parser(page);
	if (error == 0) {
		running = page->parse_running;
		page->parse_running = 1;
		error = html_parser_finish(page->parser);
		page->parse_running = running;
	}
	if (error == 0)
		error = page_scripts_wait_parser(page);
	if (error != 0)
		return error;

	/* The parser is done with. */
	parser = page->parser;
	page->parser = NULL;
	html_parser_destroy(parser);

	/* Nothing more of the document comes, so no rel=expect link waits on. */
	page_render_block_parsed(page);

	/* The time the parse ended, for the view's marks. */
	page->parse_end_us = wb_stats_now_us();

	/* An aborted parse leaves the document complete as the abort made it. */
	if (page->parse_aborted)
		return 0;

	/* The observers hear of the last of what the parser put in before the document is told to be read. */
	error = page_task_checkpoint(page);
	if (error != 0)
		return error;

	/* The parse is over: the document is interactive before its deferred and async scripts run. */
	error = page_tell_interactive(page);
	if (error != 0)
		return error;

	/* Succeeded: the document is parsed. */
	return 0;
}

/*
 * Starts loading an HTML document as page_load_begin does, but gives its
 * text to the parser as the caller asks (page_load_feed), so that the
 * parse can go as far as the resources it has by now and wait for the
 * others.  The location, the bytes (copied) and the Content-Type are as
 * page_load_begin takes them; an XML document is not loaded this way
 * (EINVAL).  *pieces says whether the bytes may be fed in pieces cut before
 * a "<"; when not, the whole of them is fed at once.  The parse ends with
 * page_load_end; a page destroyed before is aborted.
 */
int
page_load_start(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const char *location,
	const char *mime,
	size_t mime_length,
	int *pieces)
{
	struct page_document_choice choice;
	int error;

	/* An XML document, and the document made around a picture or a media, are loaded whole. */
	*pieces = 0;
	page_document_choose(mime, mime_length, page->window->nosniff, bytes, length, &choice);
	if (choice.kind == PAGE_DOCUMENT_XML || choice.kind == PAGE_DOCUMENT_IMAGE || choice.kind == PAGE_DOCUMENT_MEDIA)
		return EINVAL;

	/* The location, and its directive for the window. */
	error = page_note_location(page, location);
	if (error != 0)
		return error;
	error = page_give_text_arrival(page, &choice);
	if (error != 0)
		return error;

	/* The parser, and the bytes it will be given from. */
	error = page_parse_start(page, bytes, length, &choice, pieces);
	if (error != 0)
		return error;
	error = wb_buffer_append(&page->parse_source, bytes, length);
	if (error != 0) {
		page_load_abort(page);
		return error;
	}

	/* Succeeded: no byte was fed yet. */
	return 0;
}

/*
 * Adds more of the document's bytes to a parse begun with page_load_start,
 * as they come; page_load_feed then feeds them.  Returns 0, EINVAL when no
 * parse is under way, or ENOMEM.
 */
int
page_load_append(
	struct page *page,
	const unsigned char *bytes,
	size_t length)
{
	int error;

	/* Only a parse under way keeps its bytes. */
	if (page->parser == NULL)
		return EINVAL;
	error = wb_buffer_append(&page->parse_source, bytes, length);
	if (error != 0)
		return error;

	/* Succeeded: they wait to be fed. */
	return 0;
}

/*
 * Tells whether a document whose first length bytes are bytes can be read as
 * the rest of it comes: its encoding is decided by a byte order mark (which
 * the first three bytes hold) or the Content-Type's charset, not by the text
 * past what came, and it is one that reads the same in pieces.
 */
int
page_load_pieces(
	const unsigned char *bytes,
	size_t length,
	const char *mime,
	size_t mime_length)
{
	size_t skip;
	int encoding;

	/* The mark wins, as when the parse starts; else the header's charset. */
	encoding = wb_encoding_bom(bytes, length, &skip);
	if (encoding == WB_ENCODING_NONE)
		encoding = wb_encoding_from_content_type(mime, mime_length);
	if (encoding == WB_ENCODING_NONE)
		return 0;
	if (!wb_encoding_decodes(encoding))
		encoding = WB_ENCODING_UTF_8;

	/* The encodings that read in pieces. */
	return page_encoding_pieces(encoding);
}

/*
 * Gives the parser the bytes of the document up to end (a byte before a
 * "<" when the bytes are fed in pieces), and starts loading the sheets it
 * links so far.  The scripts the parser reaches run.
 */
int
page_load_feed(
	struct page *page,
	size_t end)
{
	int error;

	/* No parse under way, or a place past the document. */
	if (page->parser == NULL)
		return EINVAL;
	if (end > page->parse_source.length)
		end = page->parse_source.length;
	error = page_parse_feed(page, page->parse_source.data, end);
	if (error != 0)
		return error;
	return page_task_update_styles(page);
}

/* Gives the parser the rest of the document, ends the parse, and starts loading the sheets it links. */
int
page_load_end(
	struct page *page)
{
	int error;
	int fetch_error;

	/* No parse under way. */
	if (page->parser == NULL)
		return EINVAL;
	error = page_parse_end(page, page->parse_source.data, page->parse_source.length);
	if (error != 0)
		return error;
	wb_buffer_release(&page->parse_source);
	/* The modules the parser queued are fetched while the document waits for them and its sheets. */
	fetch_error = 0;
	if (!page->parse_aborted)
		fetch_error = page_modules_fetch(page);
	else
		page_modules_fetch_end(page);
	error = page_task_update_styles(page);

	/* The sheets the document links were taken: the parses begun ahead that none used go. */
	page_sheet_jobs_end(page);
	return error != 0 ? error : fetch_error;
}

/* Gives up the parse under way, if any (the document stays as far as it came). */
void
page_load_abort(
	struct page *page)
{
	/* The parser, and the bytes it was to be given. */
	if (page->parser != NULL) {
		html_parser_destroy(page->parser);
		page->parser = NULL;
		page_render_block_parsed(page);
	}
	wb_buffer_release(&page->parse_source);
}

/* Lets go of the bytes kept for the element of a document made around them, if any. */
void
page_given_release(
	struct page *page)
{
	/* The bytes and where they are of. */
	wb_buffer_release(&page->given);
	free(page->given_location);
	page->given_location = NULL;
}

/*
 * Does what follows page_load_begin for an HTML document, once
 * page_sheets_blocking says no sheet that blocks its scripts is on its way (or the caller waited
 * long enough: one that comes later is styled in when it comes).
 */
int
page_load_finish(
	struct page *page)
{
	return page_finish_html(page, 1);
}

/*
 * Does what follows the parse of an HTML document: waits for the sheets it
 * links (unless started says the caller waited for them), which block its deferred scripts,
 * runs them and its modules, fires DOMContentLoaded and the window's load,
 * and gathers its style sheets.
 */
static int
page_finish_html(
	struct page *page,
	int started)
{
	int error;

	/* The document is parsed: DOMContentLoaded, then the window's load.  The sheets it links block its deferred scripts. */
	if (started)
		error = page_task_update_styles(page);
	else
		error = page_wait_sheets(page);
	page_sheet_jobs_end(page);

	/* An aborted parse has no end: no deferred script, no event, no load of what the document refers to. */
	if (error == 0 && page->parse_aborted)
		return page_gather_styles(VM_COVER_NONE, page, "load");
	if (error == 0 && !page->end_dropped)
		error = page_deferred_run(page, page->window, NULL);
	if (error == 0 && !page->end_dropped)
		error = page_scripts_run_ready(page);
	if (error == 0 && !page->end_dropped)
		error = page_modules_run(page, NULL);

	/* A script that opened the document stopped this end: the end of that parse fires the events. */
	if (error == 0 && !page->end_dropped)
		error = page_fire_load(page);
	if (error != 0)
		return error;

	/* The style sheets of the document as the scripts left it. */
	error = page_gather_styles(VM_COVER_NONE, page, "load");
	if (error != 0)
		return error;

	/* Succeeded: the page holds the document and its styles. */
	return 0;
}

/*
 * Fixes the origin of the document the page is about to load, from the location it was given: it stays what it is
 * when the document's URL changes later.  A document its headers sandbox without allow-same-origin has an opaque one already.
 * A document not in a secure context loses the members only one has, before its first script runs.
 */
static int
page_origin_note(
	struct page *page)
{
	struct bind_origin origin;
	struct net_url url;
	int trustworthy;
	int error;

	/* The location; a page without one, or one that does not parse, has an origin of its own. */
	memset(&url, 0, sizeof(url));
	trustworthy = 1;
	error = page_url(page, &url);
	if (error == 0) {
		trustworthy = page_url_trustworthy(&url);
		error = bind_origin_of_url(&url, &origin);
		net_url_release(&url);
	} else if (error == EINVAL) {
		bind_origin_opaque(&origin);
		error = 0;
	}
	if (error != 0)
		return error;

	/* A sandbox does not change whether the document is in a secure context. */
	if (!trustworthy && page->window != NULL) {
		error = bind_window_set_insecure(page->window);
		if (error != 0)
			return error;
	}

	/* The sandbox the document's headers set gave it an origin of its own. */
	if (page_origin_sandboxed(page))
		return 0;

	/* The page and its window keep the origin. */
	page->origin = origin;
	if (page->window != NULL)
		bind_window_set_origin(page->window, &origin);

	/* A view's top-level document being loaded lifts its site's first refusal of WebGL (before its first script). */
	if (page->view_top && page->window != NULL)
		bind_webgl_page_loaded(page->window);
	return 0;
}

/* Takes the location a document is fetched from as the page's, and fixes the origin from it. */
int
page_note_location(
	struct page *page,
	const char *location)
{
	int error;

	error = page_set_base(page, location);
	if (error != 0)
		return error;
	return page_origin_note(page);
}

/*
 * Loads an HTML document from its bytes, as fetched from a location (the
 * page's location for its links, scripts and images).
 */
int
page_load_bytes(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const char *location,
	const char *mime,
	size_t mime_length)
{
	int error;

	/* The location. */
	error = page_note_location(page, location);
	if (error != 0)
		return error;

	/* The document. */
	error = page_load_document(page, bytes, length, mime, mime_length);
	if (error != 0)
		return error;

	/* Succeeded: the page is loaded. */
	return 0;
}

/*
 * Loads the empty document a worker's global stands on, at the URL of its
 * script with the origin its owner gave it (which a location alone would
 * not give: a data: script has an opaque one), in an insecure context when
 * the owner was in one.
 */
int
page_load_worker(
	struct page *page,
	const char *url,
	const struct bind_origin *origin,
	int insecure)
{
	int error;

	/* The location. */
	free(page->base);
	page->base = strdup(url);
	if (page->base == NULL)
		return ENOMEM;

	/* The origin and the secure context, before any script of the page. */
	page->origin = *origin;
	bind_window_set_origin(page->window, origin);
	if (insecure) {
		error = bind_window_set_insecure(page->window);
		if (error != 0)
			return error;
	}

	/* An empty document: a worker has none its script could see. */
	error = page_load_document(page, (const unsigned char *)"", 0, "text/html", 9);
	if (error != 0)
		return error;

	/* A worker is given no WebGPU yet (bind/webgpu.c). */
	error = bind_webgpu_hide(page->window);
	if (error != 0)
		return error;

	/* Succeeded: the worker's global is ready for its script. */
	return 0;
}

/*
 * Starts loading a document from its bytes as page_load_bytes does, up to
 * where the document would wait for its style sheets (an XML document's
 * scripts have run by then): *finish says that page_load_finish is left to
 * do (when page_sheets_blocking says none is on its way), or that the page
 * is loaded (a source shown as text that the XML parser could not read,
 * or a document whose window went).
 */
int
page_load_begin(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const char *location,
	const char *mime,
	size_t mime_length,
	int *finish)
{
	struct page_document_choice choice;
	int waits;
	int error;

	/* The location. */
	*finish = 0;
	error = page_note_location(page, location);
	if (error != 0)
		return error;

	/* An XML document is read and its scripts run at once; the rest of its end is the caller's to finish. */
	page_document_choose(mime, mime_length, page->window->nosniff, bytes, length, &choice);
	error = page_give_text_arrival(page, &choice);
	if (error != 0)
		return error;
	if (choice.kind == PAGE_DOCUMENT_XML) {
		error = page_load_xml(page, bytes, length, &choice, finish);
		if (error != 0)
			return error;

		/* Succeeded: the document is loaded, or left to be finished. */
		return 0;
	}

	/* An HTML document is parsed, and the sheets it links so far start loading; the rest waits for them. */
	waits = 0;
	error = page_parse_html(page, bytes, length, &choice, &waits);
	if (error == 0)
		error = page_update_styles(page);
	if (error != 0)
		return error;

	/* Succeeded: the rest is the caller's to finish (a parser that waits goes on first). */
	*finish = 1;
	if (waits)
		*finish = PAGE_LOAD_PARSING;
	return 0;
}

/*
 * Loads the document of a local file.  The extension of its name says what it is, as a Content-Type would; a file with
 * no extension, or one that is not known, is read by its first bytes: it is markup only if it starts as HTML, and one
 * that starts as XML too is a text.  A picture, a sound or a video gets a document the page makes around it.
 */
int
page_load_file(
	struct page *page,
	const char *path)
{
	struct wb_buffer buffer;
	struct wb_buffer full;
	struct net_timing timing;
	struct page_document_choice choice;
	const char *mime;
	char *location;
	int error;

	/* The page's scripts and images find their files from the page's, by its absolute path. */
	free(page->base);
	wb_buffer_init(&full);
	error = wb_os_full_path(path, &full);
	if (error == 0) {
		page->base = strdup(wb_buffer_string(&full));
	} else {
		/* A path the system cannot resolve stays as it was given. */
		page->base = strdup(path);
	}

	/* The resolved path is not needed any more. */
	wb_buffer_release(&full);
	if (page->base == NULL)
		return ENOMEM;
	error = page_origin_note(page);
	if (error != 0)
		return error;

	/* Reads the file, but for a sound's or a video's (told by its name alone), which its element reads as it plays. */
	memset(&timing, 0, sizeof(timing));
	timing.begun_us = wb_stats_now_us();
	timing.protocol = 1;
	wb_buffer_init(&buffer);
	mime = page_file_mime(path);
	page_file_choose(mime, NULL, 0, &choice);
	error = 0;
	if (choice.kind != PAGE_DOCUMENT_MEDIA)
		error = wb_file_read(path, &buffer);
	if (error != 0) {
		wb_buffer_release(&buffer);
		return error;
	}

	/* The read of the document, for its navigation entry. */
	timing.finished_us = wb_stats_now_us();

	/* What the file is as a document. */
	page_file_choose(mime, buffer.data, buffer.length, &choice);
	if (choice.pdf)
		choice.pdf = page_local_pdf(path, 0, buffer.data, buffer.length);
	page_navigation_timing(page->window, page->base, 200, choice.type, strlen(choice.type), buffer.length, &timing, page->navigation_type);

	/* Loads its bytes: a PDF's viewer takes them (and sets the page's location anew, from a copy of it). */
	if (choice.pdf) {
		location = strdup(page->base);
		error = ENOMEM;
		if (location != NULL)
			error = page_load_pdf(page, &buffer, location);
		free(location);
	} else {
		error = page_load_chosen(page, buffer.data, buffer.length, &choice);
	}
	wb_buffer_release(&buffer);
	if (error != 0)
		return error;

	/* Succeeded: the page is loaded. */
	return 0;
}

/*
 * Loads an HTML document from a location: a file's path (relative to the
 * working directory, or absolute), or a URL (file:, data:, http: or
 * about:blank).  The page's location becomes the file's path, or the URL
 * after its redirects.
 */
int
page_load_location(
	struct page *page,
	const char *location)
{
	struct net_url url;
	struct net_response response;
	struct net_timing timing;
	struct wb_buffer where;
	struct wb_buffer body;
	struct page_document_choice choice;
	int local;
	int blank;
	int differs;
	int file;
	int nosniff;
	int attachment;
	int error;

	/* An absolute path of the system's is a file's (a drive's path, C:\x, would parse as a URL). */
	local = wb_os_path_is_absolute(location);
	if (local) {
		error = page_load_file(page, location);
		return error;
	}

	/* What is not a URL is a file's path. */
	error = net_url_parse(location, strlen(location), NULL, &url);
	if (error == EINVAL) {
		error = page_load_file(page, location);
		return error;
	}

	/* A URL that cannot be parsed for another reason (memory). */
	if (error != 0)
		return error;

	/* about:blank, whatever its query and fragment, is a document of its own; no other about: URL is one. */
	blank = 0;
	differs = strcmp(url.scheme, "about");
	if (differs == 0 && url.host == NULL)
		blank = page_path_blank(url.path);
	net_url_release(&url);

	/* The document's bytes and its final URL, and when the fetch began and ended (the only steps a fetch at once tells). */
	memset(&timing, 0, sizeof(timing));
	timing.begun_us = wb_stats_now_us();
	timing.protocol = 1;
	wb_buffer_init(&where);
	if (blank)
		error = page_blank_response(location, &response);
	else
		error = page_fetch_response_now(page, location, NET_FETCH_DOCUMENT, &response);
	timing.finished_us = wb_stats_now_us();

	/* The page's location: a file's path, or the final URL. */
	if (error == 0)
		error = page_resolve_document(wb_buffer_string(&response.url), wb_buffer_string(&response.url), &where);
	free(page->base);
	page->base = NULL;
	if (error == 0)
		error = page_set_base(page, wb_buffer_string(&where));
	if (error == 0)
		error = page_origin_note(page);

	/* Why the fetch failed over TLS, for the load callback. */
	snprintf(page->failure_reason, sizeof(page->failure_reason), "%s", response.reason);

	/* The document (and whether it may be kept for Back and Forward), in the sandbox its headers set. */
	page->no_store = response.no_store;
	if (error == 0)
		page_sandbox_add(page, page_policy_sandbox((const char *)response.headers.data, response.headers.length));

	/*
	 * What the document is, decided before the response's policies, which are not a PDF viewer's.  A file: URL with
	 * a query or a fragment comes this way: its file is read by the rules of a path's.
	 */
	memset(&choice, 0, sizeof(choice));
	file = 0;
	if (error == 0) {
		differs = strncmp(wb_buffer_string(&response.url), "file:", 5);
		if (differs == 0)
			file = 1;
	}
	if (error == 0 && file) {
		page_file_choose(wb_buffer_string(&response.content_type), response.body.data, response.body.length, &choice);
		if (choice.pdf)
			choice.pdf = page_local_pdf(wb_buffer_string(&response.url), 1, response.body.data, response.body.length);
	} else if (error == 0) {
		nosniff = page_policy_nosniff((const char *)response.headers.data, response.headers.length);
		page_document_choose(wb_buffer_string(&response.content_type), response.content_type.length, nosniff, response.body.data,
		    response.body.length, &choice);
		attachment = page_policy_attachment((const char *)response.headers.data, response.headers.length);
		if (attachment)
			choice.pdf = 0;
	}
	if (error == 0 && !choice.pdf)
		error = page_policy_install(page->window, response.status, (const char *)response.headers.data, response.headers.length, page->base);
	if (error == 0) {
		page_navigation_timing(page->window, page->base, response.status, wb_buffer_string(&response.content_type), response.content_type.length,
		    response.body.length, &timing, page->navigation_type);
	}
	if (error == 0 && choice.pdf) {
		/* The viewer takes the body over without a copy. */
		body = response.body;
		wb_buffer_init(&response.body);
		error = page_load_pdf(page, &body, wb_buffer_string(&where));
		wb_buffer_release(&body);
	} else if (error == 0 && file) {
		error = page_load_chosen(page, response.body.data, response.body.length, &choice);
	} else if (error == 0) {
		error = page_load_document(page, response.body.data, response.body.length,
		    wb_buffer_string(&response.content_type), response.content_type.length);
	}
	net_response_release(&response);
	wb_buffer_release(&where);
	if (error != 0)
		return error;

	/* Succeeded: the page is loaded. */
	return 0;
}

/*
 * Runs the classic scripts, inline and external, of an XML document of a
 * window, and gives the window the pragmas of its meta elements, in the
 * document's order as a parser would: a policy governs the scripts after it.
 * The hook runs one script as the window's HTML parser would.
 *
 * Every script is marked as the parser's before the first one runs: only its
 * turn prepares it.  A module, which an XML document never runs, is marked
 * already started.  Goes by a stable snapshot, so that self-removal, later
 * removal and collection cannot corrupt the traversal.
 */
int
page_xml_scripts_run(
	struct bind_window *window,
	struct dom_document *document,
	html_script_hook hook,
	void *context)
{
	struct wb_vector scripts;
	struct dom_node *walk;
	struct dom_node **entry;
	struct dom_node **later_entry;
	struct dom_element *element;
	struct vm_cell **roots;
	struct vm_heap *heap;
	unsigned char *ready;
	size_t index;
	size_t later;
	size_t registered;
	size_t total;
	int eligible;
	int meta;
	int style;
	int link;
	int later_style;
	int module;
	int classic;
	int source;
	int connected;
	int inert;
	int governed;
	int style_governed;
	int error;

	/* The XML parser asked no policy: the style attributes of the tree are asked first, scripts or none. */
	error = bind_csp_styles_made(&document->node);
	if (error != 0)
		return error;

	/* Snapshot collection uses only native allocation while the active Document owns its tree. */
	wb_vector_init(&scripts, sizeof(struct dom_node *));
	walk = document->node.first_child;
	error = 0;
	while (walk != NULL) {
		eligible = page_xhtml_eligible(walk, document);
		if (eligible) {
			error = wb_vector_push(&scripts, &walk);
			if (error != 0)
				break;
		}

		/* No callbacks run until every original candidate can be rooted. */
		walk = bind_following(walk, &document->node);
	}

	/* Native snapshot failure never starts even the first script. */
	if (error != 0) {
		wb_vector_release(&scripts);
		return error;
	}

	/* Script-free documents retain the old load path without any new root allocation. */
	if (scripts.count == 0U) {
		wb_vector_release(&scripts);
		return 0;
	}

	/* calloc rejects any slot-table multiplication overflow before publication. */
	total = scripts.count;
	roots = calloc(total, sizeof(*roots));
	ready = calloc(total, sizeof(*ready));
	if (roots == NULL || ready == NULL) {
		free(roots);
		free(ready);
		wb_vector_release(&scripts);
		return ENOMEM;
	}

	/* A removed original candidate remains alive until the last earlier callback has finished. */
	heap = window->realm->heap;
	for (index = 0; index < scripts.count; index++) {
		entry = wb_vector_at(&scripts, index);
		roots[index] = &(*entry)->cell;
	}

	/* Each successful registration becomes an obligation for the shared cleanup path. */
	registered = 0;
	for (index = 0; index < total; index++) {
		error = vm_heap_add_root(heap, &roots[index]);
		if (error != 0)
			break;
		registered++;
	}

	/* Marks every script as the parser's and every meta as awaiting its turn before any script runs. */
	for (index = 0; error == 0 && index < scripts.count; index++) {
		/* A meta awaits its turn unless an earlier script already applied its pragma. */
		entry = wb_vector_at(&scripts, index);
		meta = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_META);
		if (meta) {
			(*entry)->flags |= DOM_NODE_META_PENDING;
			continue;
		}

		/* A style element awaits its turn in document order so prior meta policies apply to it. */
		style = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_STYLE) ||
		    (dom_element_is(*entry, DOM_NS_SVG, DOM_TAG_STYLE) &&
		    vm_string_equal_ascii(((struct dom_element *)*entry)->local_name, "style"));
		if (style) {
			(*entry)->flags |= DOM_NODE_PARSER_CREATED;
			if (document->style_elem_governed)
				(*entry)->flags |= DOM_NODE_STYLE_PENDING;
			continue;
		}

		/* A link element captures its request judgment in document order when policy-governed. */
		link = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_LINK);
		if (link)
			continue;
		(*entry)->flags |= DOM_NODE_PARSER_CREATED;

		/* A module is marked started: an XML document never runs one. */
		element = (struct dom_element *)*entry;
		module = page_script_module(element);
		if (module)
			(*entry)->flags |= DOM_NODE_SCRIPT_STARTED;

		/* Notes a classic one that has a file or text to run as the document is read. */
		classic = page_script_classic(element);
		source = page_script_has_source(element);
		ready[index] = (unsigned char)(classic && source);
	}

	/* All registered storage remains fixed throughout arbitrary inline DOM mutation and GC. */
	if (error == 0) {
		document->xml_scripts_running = 1;
		for (index = 0; index < scripts.count; index++) {
			/* A script that retired this owner cannot trigger further old-document execution. */
			if (window->detached)
				break;

			/* Prior callbacks may remove, adopt or dynamically prepare a saved candidate. */
			entry = wb_vector_at(&scripts, index);
			meta = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_META);
			style = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_STYLE) ||
			    (dom_element_is(*entry, DOM_NS_SVG, DOM_TAG_STYLE) &&
			    vm_string_equal_ascii(((struct dom_element *)*entry)->local_name, "style"));
			link = dom_element_is(*entry, DOM_NS_HTML, DOM_TAG_LINK);
			eligible = page_xhtml_eligible(*entry, document);
			if (!eligible) {
				/*
				 * One that its turn finds in no tree may be prepared when it is put back, as the HTML parser's.
				 * One in another document or in a template's contents stays the parser's, and so does every one
				 * under a policy.
				 */
				if (meta) {
					(*entry)->flags &= ~(uint32_t)DOM_NODE_META_PENDING;
					continue;
				}
				if (style) {
					connected = dom_is_connected(*entry);
					if (!connected)
						(*entry)->flags &= ~(uint32_t)DOM_NODE_STYLE_PENDING;
					continue;
				}
				if (link)
					continue;
				if (window->csp_count != 0U)
					continue;
				if (((*entry)->flags & DOM_NODE_SCRIPT_STARTED) != 0U)
					continue;
				connected = dom_is_connected(*entry);
				if (connected)
					continue;
				inert = bind_template_inert(*entry);
				if (!inert)
					(*entry)->flags &= ~(uint32_t)DOM_NODE_PARSER_CREATED;
				continue;
			}

			/* A meta gives its pragma once, if an earlier script has not already applied it. */
			if (meta) {
				if (((*entry)->flags & DOM_NODE_META_PENDING) == 0U)
					continue;
				(*entry)->flags &= ~(uint32_t)DOM_NODE_META_PENDING;
				governed = 0;
				if (document->style_admitted != NULL)
					governed = 1;
				style_governed = document->style_elem_governed;
				error = bind_csp_meta(window, (struct dom_element *)*entry);
				if (error != 0)
					break;

				/* The first policy a meta brings governs the elements after it, whose styles the parser did not ask about. */
				if (!governed && document->style_admitted != NULL) {
					error = bind_csp_styles_made(*entry);
					if (error != 0)
						break;
				}

				/* Later unjudged XML style elements wait for their document-order turn under the new style-elem policy. */
				if (!style_governed && document->style_elem_governed) {
					for (later = index + 1U; later < scripts.count; later++) {
						later_entry = wb_vector_at(&scripts, later);
						later_style = dom_element_is(*later_entry, DOM_NS_HTML, DOM_TAG_STYLE) ||
						    (dom_element_is(*later_entry, DOM_NS_SVG, DOM_TAG_STYLE) &&
						    vm_string_equal_ascii(((struct dom_element *)*later_entry)->local_name, "style"));
						if (later_style)
							(*later_entry)->flags |= DOM_NODE_STYLE_PENDING;
					}
				}
				continue;
			}

			/* A style element updates its style block in document order, under the policies in force at its place. */
			if (style) {
				if (window->host.context != NULL) {
					error = page_sheets_style_changed(page_of_document(window->host.context, document), (struct dom_element *)*entry);
					if (error != 0)
						break;
				}
				continue;
			}

			/* A link element captures its one-time request judgment in document order when policy-governed. */
			if (link) {
				if (document->style_elem_governed && window->host.context != NULL) {
					error = page_sheets_link_judge(page_of_document(window->host.context, document), (struct dom_element *)*entry);
					if (error != 0)
						break;
				}
				continue;
			}

			/* An XML document runs no module. */
			element = (struct dom_element *)*entry;
			module = page_script_module(element);
			if (module) {
				(*entry)->flags |= DOM_NODE_SCRIPT_STARTED;
				continue;
			}

			/* The script runs as one the HTML parser reached (which a policy asks): its file or text, a deferred or async one later. */
			error = hook(VM_COVER_NONE, context, element, 1U, 1U);
			if (error != 0)
				break;

			/* Under a policy, one that had something to run as the document was read remains the parser's. */
			if (window->csp_count != 0U && ready[index] != 0U && ((*entry)->flags & DOM_NODE_SCRIPT_STARTED) == 0U)
				(*entry)->flags |= DOM_NODE_PARSER_CREATED;
		}
		document->xml_scripts_running = 0;
	}

	/* Clears any pending meta flag left if execution stopped early. */
	for (index = 0; index < scripts.count; index++) {
		entry = wb_vector_at(&scripts, index);
		if (((*entry)->flags & DOM_NODE_META_PENDING) != 0U)
			(*entry)->flags &= ~(uint32_t)DOM_NODE_META_PENDING;
	}

	/* Drop every successfully registered slot before releasing its native table. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}

	/* Temporary ownership ends after execution or any root/evaluation failure. */
	free(roots);
	free(ready);
	wb_vector_release(&scripts);
	if (error != 0)
		return error;

	/* Succeeded: only still-connected supported original inline candidates were prepared once. */
	return 0;
}

/* Makes the response of about:blank, an empty HTML document that nothing is fetched for (the caller releases it, after a failure too). */
static int
page_blank_response(
	const char *location,
	struct net_response *response)
{
	int error;

	/* Its URL, its type, and no body. */
	net_response_init(response);
	response->status = 200;
	error = wb_buffer_append_string(&response->url, location);
	if (error == 0)
		error = wb_buffer_append_string(&response->content_type, "text/html; charset=utf-8");
	if (error != 0)
		return error;

	/* Succeeded: the response is an empty document's. */
	return 0;
}

/*
 * Puts the page's document in the sandbox its response's headers set (the
 * sandbox directive of its Content-Security-Policy), before its first
 * script runs: one without allow-same-origin gives it an opaque origin.
 */
void
page_sandbox_add(
	struct page *page,
	unsigned flags)
{
	bind_window_sandbox_add(page->window, flags);
	if ((flags & BIND_SANDBOX_ORIGIN) != 0)
		page->origin = *bind_window_origin(page->window);
}

/*
 * Tells whether the document's headers sandbox it without allow-same-origin (its origin is an opaque one its requests
 * name "null", rather than none).
 */
int
page_origin_sandboxed(
	const struct page *page)
{
	return page->window != NULL && (page->window->sandbox & BIND_SANDBOX_ORIGIN) != 0;
}

/*
 * Tells whether a document at a URL is in a secure context: about:blank and
 * about:srcdoc are (they take their parent's), https, a file, and http to the
 * machine itself are.
 */
int
page_url_trustworthy(
	const struct net_url *url)
{
	if (strcmp(url->scheme, "about") == 0)
		return url->path != NULL && (strcmp(url->path, "blank") == 0 || strcmp(url->path, "srcdoc") == 0);
	return webauthn_secure_context(url->scheme, url->host != NULL ? url->host : "");
}

/*
 * Tells the page's scripts the size of the viewport the page is shown in
 * (before the page is laid out at it).
 */
void
page_set_viewport(
	struct page *page,
	int width,
	int height)
{
	page_viewport_publish(page, width, height);
}

/*
 * Tells the page and its scripts the viewport, in device pixels: the size a script's question lays the page out at,
 * and the window object's, which is the size in CSS pixels (the exact one is not rounded).
 */
static void
page_viewport_publish(
	struct page *page,
	int width,
	int height)
{
	double scale;

	scale = page->device_scale > 0.0 ? page->device_scale : 1.0;

	/* The images that chose their picture by the viewport's size or the scale choose again when either changes (a box made before keeps the old one). */
	if (page->images_responsive && (page->images_view_width != (double)width / scale || page->images_view_height != (double)height / scale ||
	    page->images_view_scale != scale)) {
		page->images_whole_generation++;
		dom_note_change(&page->document->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}
	page->images_view_width = (double)width / scale;
	page->images_view_height = (double)height / scale;
	page->images_view_scale = scale;

	/* Another size makes the layout stale (another scale is noted as a change of the document). */
	if (width != page->viewport_width || height != page->viewport_height)
		page_environment_changed(page);
	page->viewport_width = width;
	page->viewport_height = height;
	bind_window_set_viewport_exact(page->window, (int)lround((double)width / scale), (int)lround((double)height / scale),
	    (double)width / scale, (double)height / scale);
	page_viewport_engine(page);
}

/*
 * Tells the page's style engine the viewport as the layout does: a style may be asked for before the page is laid out at
 * that size (one that needs no layout), and its vw, vh and media queries measure the same viewport.
 */
static void
page_viewport_engine(
	struct page *page)
{
	float zoom;

	/* Not before there is an engine and the view gave a size. */
	if (page->css == NULL || page->viewport_width <= 0 || page->viewport_height <= 0)
		return;
	zoom = css_engine_base_zoom(page->css);
	css_engine_set_viewport(page->css, (float)page->viewport_width / zoom, (float)page->viewport_height / zoom);
}

/*
 * Counts a change of what the view shows the page in: the page is laid out again before its boxes answer a script or
 * are drawn, and the change is a style change event of its own for the transitions.
 */
static void
page_environment_changed(
	struct page *page)
{
	page->environment_generation++;
	css_motions_generation_advance(page->motions);
}

/*
 * Tells the page the device pixels in a CSS pixel: the engines made already are under it, the window object's
 * devicePixelRatio and viewport follow it.
 */
void
page_set_device_scale(
	struct page *page,
	double scale)
{
	double old;

	if (!(scale > 0.0))
		scale = 1.0;
	if (scale == page->device_scale)
		return;
	old = page->device_scale > 0.0 ? page->device_scale : 1.0;
	page->device_scale = scale;
	if (page->css != NULL)
		css_engine_set_base_zoom(page->css, (float)scale);
	if (page->query_css != NULL)
		css_engine_set_base_zoom(page->query_css, (float)scale);
	bind_window_set_device_scale(page->window, scale);
	page_viewport_publish(page, page->viewport_width, page->viewport_height);

	/* The scroll counts device pixels: it keeps the place it shows.  Every box is measured again, and none of the old layout is reused. */
	page->scroll_x *= scale / old;
	page->scroll_y *= scale / old;
	page->scroll_held *= scale / old;
	page->fragment_y *= scale / old;
	page->restore_x *= scale / old;
	page->restore_y *= scale / old;
	page->reuse_valid = 0;
	if (page->document != NULL)
		dom_note_change(&page->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
}

/*
 * Tells the page whether its view's window is fullscreen (for the page or
 * by itself): its display-mode media queries, its frames' and its scripts'
 * matchMedia see it, and the styles computed in the other mode are
 * forgotten.
 */
void
page_set_window_fullscreen(
	struct page *page,
	int fullscreen)
{
	int mode;

	/* As 0 or 1, the window objects' too; another mode makes the layout stale. */
	mode = 0;
	if (fullscreen)
		mode = 1;
	if (mode != page->window_fullscreen)
		page_environment_changed(page);
	page->window_fullscreen = mode;
	bind_window_set_window_fullscreen_tree(page->window, page->window_fullscreen);

	/* The engines made already test the new mode. */
	if (page->css != NULL)
		css_engine_set_window_fullscreen(page->css, page->window_fullscreen);
	if (page->query_css != NULL)
		css_engine_set_window_fullscreen(page->query_css, page->window_fullscreen);
}

/*
 * Tells the page its view's color scheme (dark nonzero for the dark one):
 * its media queries and its scripts' matchMedia see it, and the styles
 * computed in the other scheme are forgotten.
 */
void
page_set_color_scheme(
	struct page *page,
	int dark)
{
	int scheme;

	/* The scheme as 0 or 1, the window object's too; another scheme makes the layout stale. */
	scheme = 0;
	if (dark)
		scheme = 1;
	if (scheme != page->dark)
		page_environment_changed(page);
	page->dark = scheme;
	bind_window_set_color_scheme(page->window, page->dark);

	/* The engines made already test the new scheme. */
	if (page->css != NULL)
		css_engine_set_color_scheme(page->css, page->dark);
	if (page->query_css != NULL)
		css_engine_set_color_scheme(page->query_css, page->dark);
}

/*
 * Tells the page the screen's size in CSS pixels (0 and 0 when it is not
 * known): its media queries (device-width) and its scripts' screen see it.
 */
void
page_set_screen(
	struct page *page,
	int width,
	int height)
{
	/* Not known as a pair. */
	if (width <= 0 || height <= 0) {
		width = 0;
		height = 0;
	}

	/* Another size makes the layout stale. */
	if (width != page->screen_width || height != page->screen_height)
		page_environment_changed(page);
	page->screen_width = width;
	page->screen_height = height;
	bind_window_set_screen_tree(page->window, width, height);

	/* The engines made already test the new screen. */
	if (page->css != NULL)
		css_engine_set_screen(page->css, (float)width, (float)height);
	if (page->query_css != NULL)
		css_engine_set_screen(page->query_css, (float)width, (float)height);
}

/*
 * Tells the page the fonts its view draws with, which a script's question
 * about the geometry lays the page out with (the paths must outlive the
 * page).
 */
void
page_set_fonts(
	struct page *page,
	const struct text_font_paths *paths)
{
	/* The view's paths. */
	page->font_paths = paths;
}

/*
 * Gives the page the companions of its sans font (the view's, which
 * outlive the page; NULL for the defaults of the data directory).
 */
void
page_set_font_companions(
	struct page *page,
	const struct text_font_companions *companions)
{
	/* The view's companions. */
	page->font_companions = companions;
}

/*
 * Makes the page's animation frames wait for the presents of a drawing
 * thread (page_frame_presented) instead of coming by the clock.
 */
void
page_set_frames_presented(
	struct page *page,
	int presented)
{
	/* The presents decide from now on. */
	page->frames_presented = presented;
}

/* Lets the page keep the bodies of the images far from the viewport undecoded (the window's view, which scrolls, asks for it). */
void
page_set_images_defer(
	struct page *page,
	int defer)
{
	page->images_defer = defer;
}

/* Lets the page's timers end a round early when the embedder's function says so (an input waits). */
void
page_set_yield(
	struct page *page,
	int (*yield)(void *context),
	void *context)
{
	/* The function and its context. */
	page->yield = yield;
	page->yield_context = context;
}

/* Tells whether the round of the page's timers (the context) should end now (bind_host.yield); never during a settle. */
int
page_yield(
	void *context)
{
	struct page *page;

	/* Only when the embedder asked and no settle is going on. */
	page = context;
	if (page->yield == NULL || page->settling != 0)
		return 0;

	/* The embedder's word. */
	return page->yield(page->yield_context);
}

/* Counts a present of the drawing thread: the animation frames asked for before it are due. */
void
page_frame_presented(
	struct page *page)
{
	/* One chance more. */
	page->frames++;
}

/*
 * Reports how many presents the page (the context) had, when its
 * animation frames wait for them (bind_host.frame_count): 1 with the
 * count, or 0 when they come by the clock.
 */
int
page_frame_count(
	void *context,
	uint64_t *count)
{
	struct page *page;

	/* Frames by the clock have no count. */
	page = context;
	*count = page->frames;
	if (!page->frames_presented)
		return 0;

	/* Succeeded: the frames are the presents. */
	return 1;
}

/*
 * Tells the page how far its view is scrolled, in device pixels (the
 * layout's; the scripts' scrollX, scrollY and client rectangles are these
 * divided by the page's device_scale).
 */
void
page_set_scroll(
	struct page *page,
	double x,
	double y,
	int user)
{
	struct page_scroll_motion *motion;
	int moved;
	int noted;

	/* The two distances. */
	moved = x != page->scroll_x || y != page->scroll_y;
	page->scroll_x = x;
	page->scroll_y = y;
	if (moved) {
		/*
		 * A person takes the page from a scroll that moves by itself, which stops where the person put it; the view's
		 * own keeping of the scroll within its range is a step of that scroll, whose last one brings the scrollend.
		 */
		noted = user;
		motion = page_scroll_motion_find(page, &page->document->node);
		if (motion != NULL) {
			if (user != 0) {
				motion->scroller = NULL;
			} else {
				noted = 3;
			}
		}
		(void)bind_note_scroll(&page->document->node, noted);

		/* An open select picker and a validation bubble are placed again. */
		if (page->picker.owner != NULL || page->bubble.owner != NULL)
			page->focus_generation++;
	}

	/* A person who scrolls before a reload put the old place back keeps the place they chose. */
	if (moved && user)
		page->restore_pending = 0;
}

/*
 * Sends the page's console (its scripts' console.log and the like) to a
 * function of the caller's.
 */
void
page_set_console(
	struct page *page,
	page_console console,
	void *context)
{
	/* The function and what it gets back. */
	page->console = console;
	page->console_context = context;
}

/* Gives the page's window its name. */
int
page_set_window_name(
	struct page *page,
	const char *name)
{
	return bind_window_set_target_name(page->window, name, strlen(name));
}

/* Says whether the program opens new windows for the page's requests. */
void
page_set_window_opener(
	struct page *page,
	int opens)
{
	page->window_opener = opens;
}

/* Says whether the program can make its window fullscreen for the page's requests. */
void
page_set_program_fullscreen(
	struct page *page,
	int able)
{
	page->program_fullscreen = able;
}

/* Gives the page the program's authenticators (the calls and what they get back); NULL calls: none. */
void
page_set_authenticator(
	struct page *page,
	const struct bind_authenticator_calls *calls,
	void *context)
{
	page->authenticator = calls;
	page->authenticator_context = context;
}

/*
 * Sends the time each of the page's classic scripts took to a function of
 * the caller's.
 */
void
page_set_script_time(
	struct page *page,
	page_script_time script_time,
	void *context)
{
	/* The function and what it gets back. */
	page->script_time = script_time;
	page->script_time_context = context;
}

/*
 * Describes why the page's last load of a location failed beyond its error
 * number (the TLS verification's reason, for an https page); empty when
 * there is nothing more to say.
 */
const char *
page_failure_reason(
	const struct page *page)
{
	/* The reason the fetch kept. */
	return page->failure_reason;
}

/*
 * Starts the fetches of the style sheets (and, once they have come, the web
 * fonts) and the images the document names, ahead of the layout that would.
 */
int
page_load_resources(
	struct page *page)
{
	int error;

	/* The sheets the document links, and the images it shows. */
	error = page_gather_styles(VM_COVER_NONE, page, "load");
	if (error != 0)
		return error;
	error = page_load_images(page);
	if (error != 0)
		return error;

	/* Succeeded: every resource the document names is fetched or on its way. */
	return 0;
}

/*
 * Tells whether a frame, a style sheet, a web font or an image of the
 * document is still on its way, or an <img> has not heard its load or
 * error yet (the window's load waits for them).
 */
int
page_load_waiting(
	const struct page *page)
{
	/* The frames, of the page's agent and of others. */
	if (page->frame_loads.count != 0 || page->remote_loads != 0)
		return 1;

	/* The sheets, the fonts and the images. */
	if (page_sheets_pending(page))
		return 1;
	if (page_fonts_pending(page))
		return 1;
	if (page_images_pending(page))
		return 1;

	/* An image that came or failed, whose element's event has not fired yet. */
	if (page_images_ready(page))
		return 1;

	/* The document's external scripts and the modules scripts added, and any script that came and is being prepared: it would have run already where it came. */
	if (page_scripts_pending(page, page->document))
		return 1;
	if (page_scripts_preparing(page))
		return 1;

	/* None. */
	return 0;
}

/*
 * Opens the fonts the page's text is drawn with.
 */
int
page_open_fonts(
	struct page *page,
	const struct text_font_paths *paths)
{
	const char *language;
	int error;

	/* Opens them once, with the view's companions of the sans font (or the defaults). */
	if (page->text_open)
		return 0;
	if (page->font_companions != NULL) {
		error = text_system_open_with(&page->text, paths, page->font_companions);
	} else {
		error = text_system_open(&page->text, paths);
	}
	if (error != 0)
		return error;
	page->text.family_same = page_fonts_family_same;
	page->text.family_drawn = page_family_drawn;
	page->text.face_wanted = page_fonts_wanted;
	page->text.owner = page;

	/* Text that declares no language takes the forms of the kanji of the user's language. */
	language = net_language();
	page->text.japanese = strncmp(language, "ja", 2U) == 0 && (language[2] == '\0' || language[2] == '-');

	/* Succeeded: the fonts are open. */
	page->text_open = 1;
	return 0;
}

/*
 * Lays the page out for a viewport of width by height pixels (the fonts
 * must be open).  The styles, the fetches the document names and the
 * events are the page's thread's; the box tree is built on the style
 * thread (page_layout_work, lent).  No script of the page runs in it: the
 * events it meets wait for page_set_time.
 */
int
page_layout(
	struct page *page,
	int width,
	int height)
{
	int64_t started;
	int error;
	int seen;
	int moved;

	/* None inside another (a script the prelude runs asked a geometry question): the tree that stands answers. */
	if (page->laying_out)
		return 0;

	/* The boxes of objects and embeds that show SVG documents are sized by what the documents tell now. */
	page_frame_shapes_sync(page);

	/* The layout, whose time counts for the step of the animations that turn when it is made for that alone. */
	page_turn_measure_check(page);
	started = wb_stats_now_us();
	page->laying_out = 1;
	page->images_epoch++;

	/* The element the person sees is found in the layout that stands, before the new one takes its boxes. */
	page_auto_anchor(page, &page->anchor);
	error = page_layout_run(page, width, height);
	page->turn_cost_us += wb_stats_now_us() - started;

	/* The scrolls the new layout held at an end are the elements' now, and the page's moves with what it moved above the anchor. */
	if (error == 0 && !page->layout_gated && page->laid_out) {
		page_scroll_settle(page, &page->layout);
		page_auto_hold(page, &page->anchor);
		page->document->scroll_anchor_off = 0;
	}
	page->anchor.node = NULL;

	/*
	 * A scroller that rests on a snap position stays with it through a new
	 * layout; one that moved for it is laid out once more (and not moved again).
	 */
	seen = css_snap_seen();
	if (seen && error == 0 && !page->layout_gated && page->laid_out) {
		moved = page_snap_settle(page, page->document, &page->layout, (double)page->viewport_width, (double)page->viewport_height, 1.0);
		if (moved) {
			error = page_layout_run(page, width, height);
			if (error == 0 && !page->layout_gated && page->laid_out)
				page_scroll_settle(page, &page->layout);
		}
	}

	/* A marquee that got a box or another room moves with the next rendering update, even when nothing else asks for one. */
	if (error == 0 && page->document != NULL && page->document->marquee_seen && page->window != NULL)
		(void)bind_rendering_request(page->window);

	/* The inline svg pictures no box or item points at any more go (a layout the gate let stand made none). */
	if (error == 0 && !page->layout_gated)
		page_images_sweep(page);
	page->laying_out = 0;
	return error;
}

/* Lays the page out (page_layout, which runs it once at a time). */
static int
page_layout_run(
	struct page *page,
	int width,
	int height)
{
	struct page_layout_args args;
	int64_t started;
	int64_t mark;
	uint64_t frames;
	size_t iframes;
	int replaced;
	int error;
	uint32_t old_laid_out_images;
	uint32_t old_laid_out_auto;
	uint32_t old_laid_out_fonts;
	uint32_t old_laid_out_fonts_whole;
	uint32_t old_gathered;
	uint32_t old_generation;
	uint32_t old_environment;
	uint64_t old_frames;
	size_t old_iframes;
	size_t marked_fonts;
	uint32_t old_transition;
	uint32_t old_visits;
	const struct layout_auto *listed;
	struct page_paint_patch patch;
	int patched;
	int gated;
	int stuck;
	int told;
	int frames_moved;
	uint32_t shape;

	/* A failed rebuild must leave what the prior complete layout was made with intact: its images, judged elements, styles and web fonts. */
	old_laid_out_images = page->laid_out_images;
	old_laid_out_auto = page->laid_out_auto;
	old_gathered = page->laid_out_gathered;
	old_laid_out_fonts = page->laid_out_fonts;
	old_laid_out_fonts_whole = page->laid_out_fonts_whole;

	/* No layout is the last one again until the gate says so; any control-only fast-path state is superseded. */
	page->layout_gated = 0;
	page->motions_control_clean = 0;
	if (page->motions != NULL) {
		/* The layout's own step of the revision is no change to tell the prelude of (page_animations_told). */
		told = page->motions_told_revision == css_motions_revision(page->motions);
		css_motions_layout_begin(page->motions);
		if (told)
			page->motions_told_revision = css_motions_revision(page->motions);
		page->motions_generation = page_generation(page);
	}

	/*
	 * The layout: the old one is kept while the new one is made, for the
	 * boxes the new one takes from it (the sizes of its query containers are
	 * in page->containers).
	 */
	if (page->laid_out) {
		page->previous_layout = page->layout;
		page->previous_laid_out = 1;
		memset(&page->layout, 0, sizeof(page->layout));
		page->laid_out = 0;
	}

	/*
	 * The tree made for what is asked of skipped content goes up into the boxes of the layout, which every way this one
	 * ends may change (a gate that replaces or patches them, a new tree, or a failure that frees them): it goes now.
	 */
	page_unskipped_release(page);

	/*
	 * The transitions and animations that run are brought to the page's time first, as a frame's tick does (the styles of their
	 * elements are computed again): a layout made before the tick shows them as they are now, not as they were at the last one.
	 */
	if (page->motions != NULL && page->motion_time != page->motions_now && css_motions_running(page->motions)) {
		page->motions_now = page->motion_time;
		(void)css_motions_mark(page->motions, NULL, NULL);
	}

	/* The style sheets again when the document or its sheets changed since they were gathered. */
	started = wb_stats_now_us();
	error = page_update_styles(page);
	mark = wb_stats_now_us();
	wb_stats_add(WB_STAT_STYLE_US, mark - started);
	if (error != 0)
		goto cleanup;

	/* The window's size for the scripts, and the size their questions lay the page out at. */
	page_viewport_publish(page, width, height);

	/* The web fonts again when the size changed what the media of their rules answer (their boxes are marked below). */
	error = page_fonts_media_update(page);
	if (error != 0)
		goto cleanup;

	/* The images the document names, fetched and decoded when they are new. */
	error = page_load_images(page);
	if (error != 0)
		goto cleanup;

	/* The media the document names, started when they are new. */
	error = page_load_media(page);
	if (error != 0)
		goto cleanup;

	/* The inline svg elements that name an element by id, drawn again (laid out when the picture's size changes), and the boxes of masks laid out again, when such an element may have changed. */
	marked_fonts = 0;
	if (page->document != NULL) {
		page_svg_references_mark(page, page->document, &page->svg_reference_seen, page->previous_laid_out ? &page->previous_layout : NULL);
		marked_fonts = page_fonts_mark_changed(page, page->previous_laid_out ? &page->previous_layout : NULL);
	}

	/* The styles of every element a tree is made of, made current before it (with the query containers' sizes of the last layout). */
	page->restyled = 0;
	if (page_cache_mode() != PAGE_CACHE_OFF) {
		started = wb_stats_now_us();
		error = page_lend(page, page_restyle_work, page);
		wb_stats_add(WB_STAT_STYLE_RESTYLE_US, wb_stats_now_us() - started);
		if (error != 0)
			goto cleanup;
	}

	/* Marks referencing SVGs and masked boxes when restyling changed a paint definition's style. */
	if (page->document != NULL)
		page_svg_references_mark(page, page->document, &page->svg_reference_seen, page->previous_laid_out ? &page->previous_layout : NULL);

	/*
	 * Nothing the boxes are made of changed since the last layout: the
	 * tree it made is the one this layout would make, so it stays (with
	 * the display list made of it).
	 */
	args.page = page;
	args.width = width;
	args.height = height;
	args.replaced = NULL;
	gated = page_layout_gate(page, width, height, &frames, &iframes);

	/*
	 * The elements whose styles came out different only in what is painted of their boxes: their boxes in the tree that stands
	 * take the new values (on the style thread, which owns the tree).  When one of them cannot, the page is laid out (the boxes
	 * of those elements, the ones given new values with them, are not taken from the tree: their marks say so).
	 */
	patched = 0;
	memset(&patch, 0, sizeof(patch));
	if (gated && (page->document->node.change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U) {
		patch.page = page;
		error = page_lend(page, page_paint_patch_work, &patch);
		if (error == 0)
			patched = 1;
		else
			gated = 0;
	}
	if (gated) {
		/* Every sheet and font is in: document.fonts.ready is resolved at the page's next turn (it may run a script). */
		page_fonts_check(page);

		/* What the page was laid out with, kept for a verify that fails. */
		old_generation = page->laid_out_generation;
		old_environment = page->laid_out_environment;
		old_frames = page->laid_out_frames;
		old_iframes = page->laid_out_iframes;
		old_transition = page->laid_out_transition;
		old_visits = page->laid_out_visits;

		/* The last layout is this one again. */
		page->layout = page->previous_layout;
		page->laid_out = 1;
		page->previous_laid_out = 0;
		memset(&page->previous_layout, 0, sizeof(page->previous_layout));

		/* What the layout was made with is what it was before. */
		page->laid_out_images = page->images_generation;
		page->laid_out_auto = page->auto_generation;
		page->laid_out_gathered = page->gathered;
		page->laid_out_generation = page_generation(page);
		page->laid_out_environment = page->environment_generation;
		page->laid_out_frames = frames;
		page->laid_out_iframes = iframes;
		page->laid_out_transition = page->transition_generation;
		page->laid_out_transition_frame = page->transition_frame;
		page->laid_out_visits = page->visits_generation;

		/*
		 * The boxes that stay with the viewport go where a layout at this scroll would put them (the sync keeps or drops
		 * the display list, which has them where they were), and what an observer watches moved, as it does with a new layout.
		 */
		stuck = page_sticky_sync(page, layout_place_from_px((float)page->scroll_y));
		if (stuck)
			page_observers_note(page, NULL, PAGE_OBSERVERS_LAYOUT);

		/*
		 * The display list was made of the boxes as they were painted before some took new values, or of the documents
		 * of the frames as they were: a list taken into a scene keeps the scene but for its frames, and for the boxes
		 * the patch noted (the maps of those that turned, the runs around the others).
		 */
		frames_moved = frames != old_frames;
		if (page->painted && page->paint_taken && (patched || frames_moved) && (!patched || page_paint_changed_take(page, &patch) == 0)) {
			if (frames_moved)
				page->paint_frames_stale = 1;
		} else if ((patched || frames_moved) && page->painted) {
			page_paint_drop(page);
		}

		/*
		 * With the cache being verified, the tree is compared with one made
		 * whole (and the display lists made of them).  The page stands laid
		 * out with the tree meanwhile, so the display lists, which ask the
		 * boxes of their iframes, never start a layout of this page.
		 */
		replaced = 0;
		if (page_cache_mode() == PAGE_CACHE_VERIFY) {
			args.replaced = &replaced;
			page->gate_verifying = 1;
			error = page_lend(page, page_gate_verify_work, &args);
			page->gate_verifying = 0;
			if (error != 0) {
				/* As before: the layout did not advance (the next question lays the page out again), and the tree the gate let stand stays. */
				page->laid_out_images = old_laid_out_images;
				page->laid_out_auto = old_laid_out_auto;
				page->laid_out_gathered = old_gathered;
				page->laid_out_generation = old_generation;
				page->laid_out_environment = old_environment;
				page->laid_out_frames = old_frames;
				page->laid_out_iframes = old_iframes;
				page->laid_out_transition = old_transition;
				page->laid_out_visits = old_visits;
				if (page->painted)
					page_paint_drop(page);
				page->fonts_marking = 0;
				return error;
			}
		}

		/* The display list was made of the tree that went, when a whole one took its place; so was the index of its boxes. */
		if (replaced) {
			if (page->painted)
				page_paint_drop(page);
			page->layout_serial++;
			page->motions_none = 0;
			page->motions_told = 0;
		}

		/*
		 * The animation and transition events, for a transition that runs, and for the boxes that took new values: the
		 * transitions of what is only painted are told by the values of the boxes (a transition the page does not move
		 * ends as it starts).  So for one the motions cancelled where it showed the new value already, which changed no box.  The
		 * marks of what was painted differently go with the layout ones.
		 */
		page_frames_fonts_unpainted(page, page->document, &page->layout);
		page_styles_settle(page);
		if ((patched && !page->motions_none) || css_motions_running(page->motions) ||
		    css_motions_cancels(page->motions) != page->motions_cancels) {
			page_animations_tell(page);
		}

		/*
		 * A box that a new transform moved moves what an observer watches; a document of a frame that changed moves what
		 * the observers of the frames watch, as a new layout would (a failure for memory only loses this evaluation).
		 */
		if (patch.moved != 0U)
			page_observers_note(page, NULL, PAGE_OBSERVERS_LAYOUT);
		else if (frames_moved)
			page_observers_note(page, NULL, PAGE_OBSERVERS_CHANGED);
		dom_changes_clear_layout(page->document);
		page->timed_changes = 0;
		page_fonts_changed_consume(page, marked_fonts);
		page->layout_gated = 1;
		page->cache.gated++;
		wb_stats_add(WB_STAT_LAYOUT_GATED_COUNT, 1);
		return 0;
	}

	/* The old display list goes: the new layout is not the one it was made of. */
	if (page->painted)
		page_paint_drop(page);

	/* The glyphs the page cached go when they hold too much (none of them is held between layouts: the display list that could is gone). */
	if (page->text_open)
		(void)text_system_trim(&page->text, TEXT_GLYPH_CACHE_BYTES);

	/* The box tree, built on the style thread with the fonts that arrived, the images there are now and the styles gathered last. */
	page->motions_none = 0;
	shape = page->document->shape_generation;

	/* The web fonts that left the choice make room (here, as frames' layouts no longer needed may go). */
	page_fonts_collect(page);
	started = wb_stats_now_us();
	error = page_lend(page, page_layout_work, &args);
	wb_stats_add(WB_STAT_LAYOUT_US, wb_stats_now_us() - started);
	wb_stats_add(WB_STAT_LAYOUT_COUNT, 1);
	if (error != 0)
		goto cleanup;

	/* Every sheet and font is in: document.fonts.ready is resolved at the page's next turn (it may run a script). */
	page_fonts_check(page);

	/* The old layout is no longer needed. */
	if (page->previous_laid_out) {
		layout_release(&page->previous_layout);
		page->previous_laid_out = 0;
	}

	/* The painted frames of iframes the new layout no longer shows go, before the frames' generations are taken. */
	page_frames_prune(page);
	page_child_tree_settle(page);

	/* Only a complete layout advances observable generation and geometry caches. */
	page->laid_out_shape = shape;
	page->laid_out_scale = page->device_scale;
	page->laid_out_generation = page_generation(page);
	page->laid_out_environment = page->environment_generation;
	page->laid_out_frames = page_frames_generation_count(page, &page->laid_out_iframes);
	page_frames_fonts_unpainted(page, page->document, &page->layout);
	page_styles_settle(page);

	/* A new layout from here on: the indexes made of the old one's boxes are not to be read by what follows. */
	page->layout_serial++;
	if (page->box_index != NULL && page->box_index_tree == page->layout.serial)
		page->box_index_serial = page->layout_serial;
	page->motions_told = 0;
	page_animations_tell(page);
	page->laid_out_transition = page->transition_generation;
	page->laid_out_transition_frame = page->transition_frame;
	page->laid_out_visits = page->visits_generation;

	/* The elements with content-visibility auto it has: a scroll and a layout ask for an update that judges them. */
	page->auto_count = 0;
	for (listed = page->layout.auto_first; listed != NULL; listed = listed->next) {
		if (listed->box->style->content_visibility == 1)
			page->auto_count++;
	}
	page_publish_waiting(page);

	/* A new layout moves what an observer watches, in this window and in the frames below it (a failure for memory only loses this evaluation). */
	page_observers_note(page, NULL, PAGE_OBSERVERS_LAYOUT);

	/* The changes recorded so far are in this layout (a style pass has taken the style ones already). */
	dom_changes_clear_layout(page->document);
	page->timed_changes = 0;

	/* What it was made with (the images the work saw, not the ones its lend decided after it), for the next one to take content from it. */
	page->reuse_engine = page->css;
	page->reuse_gathered = page->gathered;
	page->reuse_images_whole = page->laid_out_images_whole;
	page->reuse_fonts = page->laid_out_fonts;
	page->reuse_fonts_whole = page->laid_out_fonts_whole;
	page->reuse_visits = page->visits_generation;
	page->reuse_transition = page->transition_generation;
	page->reuse_transition_frame = page->transition_frame;
	page->reuse_valid = 1;
	page_fonts_changed_consume(page, marked_fonts);

	/* Succeeded: the page is laid out. */
	return 0;

cleanup:
	/* The display list was made of a tree that may go (and goes with a failed layout, as it always did). */
	if (page->painted)
		page_paint_drop(page);

	/* A layout that took boxes of the last one leaves neither of them whole: both go. */
	if (page->laid_out && page->layout.reuse_boxes != 0) {
		layout_release(&page->layout);
		page->laid_out = 0;
		if (page->previous_laid_out) {
			layout_release(&page->previous_layout);
			page->previous_laid_out = 0;
		}
	}

	/* Discard a partly built layout and restore the last complete one, if any. */
	if (page->laid_out) {
		layout_release(&page->layout);
		page->laid_out = 0;
	}

	/* The last complete layout remains available after a failed rebuild. */
	if (page->previous_laid_out) {
		page->layout = page->previous_layout;
		page->laid_out = 1;
		page->previous_laid_out = 0;
		memset(&page->previous_layout, 0, sizeof(page->previous_layout));
	}

	/* The sizes noted may be of a tree that went, so none is known until the next layout. */
	wb_vector_release(&page->containers);

	/* So may the boxes of the page's index of boxes (a pass made again frees the tree it was made of), which is made again when next asked for. */
	page_box_index_release(page);

	/* Failed layout attempts consume no new image generation, gathering of styles, web font or judgement of content-visibility auto. */
	page->laid_out_images = old_laid_out_images;
	page->laid_out_auto = old_laid_out_auto;
	page->laid_out_gathered = old_gathered;
	page->laid_out_fonts = old_laid_out_fonts;
	page->laid_out_fonts_whole = old_laid_out_fonts_whole;
	page->fonts_marking = 0;
	return error;
}

/*
 * Runs a work that runs no script with the page's heap and document lent
 * to the style thread of its view (on this thread for a view of the
 * caller's), then, if it is the outermost lend, fetches the images and fonts
 * the work and the lends inside it met.  Reports the work's outcome.
 */
int
page_lend(
	struct page *page,
	vm_lend_work work,
	void *argument)
{
	int64_t started;
	int64_t boxes;
	int64_t styles;
	int64_t build_us;
	int borrower;
	int error;

	/* The work, on the style thread while this one waits (on this one, without a lender). */
	started = wb_stats_now_us();
	boxes = wb_stats_get(WB_STAT_LAYOUT_BOXES_MADE_COUNT);
	styles = page_styles_computed();
	build_us = wb_stats_get(WB_STAT_LAYOUT_BUILD_US);
	page->lending++;
	error = vm_heap_lend(page->heap, work, argument);
	page->lending--;
	if (wb_watch_on())
		page_lend_told(page, work, started, boxes, styles, build_us);

	/* The page's thread starts the fetches the works met once the outermost lend is back (a lend inside a lend, on the style thread or on this one without a lender, leaves them to the outer one). */
	borrower = vm_thread_is_borrower();
	if (!borrower && page->lending == 0) {
		(void)page_images_fetch_deferred(page);
		page_fonts_fetch_wanted(page);
		page_sheets_fetch_deferred(page);
		page_frame_scrolls_note(page);
	}
	if (error != 0)
		return error;

	/* Succeeded: the work ran. */
	return 0;
}

/*
 * Tells of a work the style thread ran (base/watch.h): a layout of the page
 * (kind=page), of a frame's document (frame) or with the skipped content
 * made (skipped), or another work of a millisecond or more; how many works
 * it was inside of (in), and when a script runs (js=1) the native function
 * it called and where it stands, without its script's query.  A frame's
 * layout also tells why the one kept of its document was not read (why=),
 * how many styles were computed and the time the boxes took to build.
 */
static void
page_lend_told(
	struct page *page,
	vm_lend_work work,
	int64_t from_us,
	int64_t boxes,
	int64_t styles,
	int64_t build_us)
{
	const struct vm_script_source *source;
	struct vm_function *function;
	struct wb_buffer said[2];
	const char *kind;
	const char *path;
	char why[64];
	char frame[128];
	int64_t took;
	uint32_t line;
	uint32_t column;

	/* What the work was; a short one that is no layout has no line. */
	took = wb_stats_now_us() - from_us;
	kind = "other";
	if (work == page_child_restyle_work)
		kind = "restyle";
	else if (work == page_layout_work)
		kind = "page";
	else if (work == page_tree_work)
		kind = "frame";
	else if (work == page_unskip_work)
		kind = "skipped";
	else if (took < 1000)
		return;

	/* The page's function that runs, its script, and the native function innermost in its realm. */
	wb_buffer_init(&said[0]);
	wb_buffer_init(&said[1]);
	function = vm_incumbent_frame_position(page->heap, &line, &column);
	if (function != NULL) {
		source = vm_script_source_of(function->source);
		if (source != NULL && source->url != NULL)
			(void)vm_string_to_utf8(source->url, &said[0]);
		if (function->realm != NULL && function->realm->natives != NULL)
			(void)vm_string_to_utf8(vm_function_debug_name(page->heap, function->realm->natives->function), &said[1]);
	}

	/* The line, with the host and the path of the script's address (nothing of one that has no host). */
	path = strstr(wb_buffer_string(&said[0]), "://");
	if (path == NULL)
		path = "://";
	boxes = wb_stats_get(WB_STAT_LAYOUT_BOXES_MADE_COUNT) - boxes;

	/* What a frame's layout tells more (before native=, which takes the rest of the line). */
	frame[0] = '\0';
	if (work == page_tree_work) {
		page_frame_why_text(page->frame_why, why, sizeof(why));
		(void)snprintf(frame, sizeof(frame), " why=%s styles=%lld build=%lld", why, (long long)(page_styles_computed() - styles),
		    (long long)(wb_stats_get(WB_STAT_LAYOUT_BUILD_US) - build_us));
	}
	wb_watch_line("work at=%lld took=%lld kind=%s in=%u boxes=%lld js=%d%s by=%.*s:%u:%u native=%s", (long long)from_us, (long long)took, kind,
	    page->lending, (long long)boxes, function != NULL, frame, (int)strcspn(path + 3, "?#"), path + 3, (unsigned)line, (unsigned)column,
	    wb_buffer_string(&said[1]));
	wb_buffer_release(&said[0]);
	wb_buffer_release(&said[1]);
}

/* Tells how many styles the process's engines have computed, shared ones and others (what a work computed is the difference). */
static int64_t
page_styles_computed(
	void)
{
	return wb_stats_get(WB_STAT_STYLE_SHARE_HIT_COUNT) + wb_stats_get(WB_STAT_STYLE_SHARE_MISS_COUNT);
}

/* Writes the reasons of page->frame_why joined with '+' ("-" for none given). */
static void
page_frame_why_text(
	unsigned why,
	char *out,
	size_t size)
{
	static const char *const names[] = { "none", "doc", "engine", "size", "scroll", "images", "fonts" };
	size_t length;
	size_t index;
	int written;

	/* Each reason set, in the order of the bits. */
	(void)snprintf(out, size, "-");
	length = 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		if ((why & (1U << index)) == 0U)
			continue;
		written = snprintf(out + length, size - length, "%s%s", length == 0 ? "" : "+", names[index]);
		if (written < 0 || (size_t)written >= size - length)
			return;
		length += (size_t)written;
	}
}

/*
 * Tells the line of BROWSER_WATCH of what changed in a frame's document since
 * its last layout (dom_changes_watch_take): the changes of each kind, the ones
 * that marked nothing, and the names of the attributes and style properties.
 */
static void
page_watch_changes(
	struct dom_document *document)
{
	struct dom_change_watch watch;
	struct wb_buffer names;
	uint32_t index;
	int error;

	/* What changed, from nothing again. */
	dom_changes_watch_take(document, &watch);

	/* The names, joined. */
	wb_buffer_init(&names);
	error = 0;
	for (index = 0; index < watch.name_count && error == 0; index++) {
		if (index != 0)
			error = wb_buffer_append_byte(&names, ',');
		if (error == 0)
			error = wb_buffer_append_string(&names, watch.names[index]);
	}
	wb_watch_line("changed at=%lld children=%u text=%u attr=%u state=%u scroll=%u other=%u unseen=%u names=%s", (long long)wb_stats_now_us(),
	    (unsigned)watch.children, (unsigned)watch.text, (unsigned)watch.attributes, (unsigned)watch.states, (unsigned)watch.scrolls,
	    (unsigned)watch.others, (unsigned)watch.unmarked, watch.name_count == 0 || error != 0 ? "-" : wb_buffer_string(&names));
	wb_buffer_release(&names);
}

/*
 * Notes why the layout of a frame's document about to be made is made
 * (page->frame_why, for the lines of BROWSER_WATCH): the differences of the
 * kept layout of its document that is nearest to the one asked, geometry's
 * or a painted frame's, or that none is kept.
 */
void
page_frame_why(
	struct page *page,
	const struct dom_document *document,
	uint64_t serial,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y)
{
	const struct page_child_tree *kept;
	const struct frame_laid *laid;
	unsigned best;
	unsigned bits;
	size_t index;

	/* Only while the lines are asked for. */
	if (!wb_watch_on())
		return;

	/* The layouts the page's table keeps of the document. */
	best = PAGE_FRAME_WHY_NONE;
	for (index = 0; index < page->child_trees.count; index++) {
		kept = *(const struct page_child_tree **)wb_vector_at(&page->child_trees, index);
		if (!kept->on || kept->document != document)
			continue;
		laid = &kept->laid;
		bits = 0U;
		if (laid->generation != document->generation)
			bits |= PAGE_FRAME_WHY_DOC;
		if (laid->serial != serial || laid->visits != page->visits_generation)
			bits |= PAGE_FRAME_WHY_ENGINE;
		if (laid->width != width || laid->height != height)
			bits |= PAGE_FRAME_WHY_SIZE;
		if (laid->scroll_x != scroll_x || laid->scroll_y != scroll_y)
			bits |= PAGE_FRAME_WHY_SCROLL;
		if (laid->images != document->images_generation || laid->images_whole != page->images_whole_generation)
			bits |= PAGE_FRAME_WHY_IMAGES;
		if (laid->fonts != page->fonts_generation || laid->fonts_hidden != page->fonts_hidden_generation)
			bits |= PAGE_FRAME_WHY_FONTS;
		best = page_frame_why_better(bits, best);
	}

	/* A kept one that differs in nothing is one this layout is not given: it counts as none. */
	if (best == 0U)
		best = PAGE_FRAME_WHY_NONE;
	page->frame_why = best;
}

/* Gives the one of two sets of differences with fewer of them ("none kept" loses to any). */
unsigned
page_frame_why_better(
	unsigned bits,
	unsigned best)
{
	unsigned count;
	unsigned fewest;

	/* Any kept layout is nearer than none. */
	if (best == PAGE_FRAME_WHY_NONE)
		return bits;

	/* Otherwise the fewer differences. */
	count = page_bits_count(bits);
	fewest = page_bits_count(best);
	if (count < fewest)
		return bits;
	return best;
}

/*
 * Compares a frame's layout just made with one of the same document made
 * whole apart, by an engine that kept nothing, at the same size and scroll
 * (BROWSER_LAYOUT_CACHE=verify): their dumps, and the display lists made of
 * them.  Also tells of styles the frame's engine keeps for elements no longer
 * in the document.  Differences are told on standard error and counted; the
 * tree stays the caller's and is not replaced.
 */
void
page_child_verify(
	struct page *page,
	struct dom_document *document,
	struct css_engine *engine,
	struct layout_tree *tree,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y)
{
	struct page_child_verify_args args;
	struct bind_style_context *holder;
	struct css_engine *fresh;
	struct wb_vector sizes;
	struct vm_cell *root;
	uint64_t detached;
	int error;

	/* Only a document a window shows. */
	if (document->view == NULL)
		return;

	/* The document stays alive while the cascade is made again and laid out. */
	root = &document->node.cell;
	error = vm_heap_add_root(page->heap, &root);
	if (error != 0) {
		fprintf(stderr, "frame-cache: not verified error=%d\n", error);
		return;
	}

	/* The engine that kept nothing, told what the frame's own is (the zoom of its painting too). */
	error = bind_window_child_styles_fresh(document->view, &fresh, &holder);
	if (error != 0 || fresh == NULL) {
		if (error != 0)
			fprintf(stderr, "frame-cache: not verified error=%d\n", error);
		vm_heap_remove_root(page->heap, &root);
		return;
	}
	css_engine_set_base_zoom(fresh, css_engine_base_zoom(engine));

	/* The query containers have the sizes of the tree compared with, so one that does not converge does not differ for it. */
	wb_vector_init(&sizes, sizeof(struct css_container_size));
	error = page_containers_note(&sizes, tree);
	if (error == 0)
		error = css_engine_set_container_sizes(fresh, sizes.items, sizes.count);
	wb_vector_release(&sizes);

	/* The whole layout and the comparison, on the style thread. */
	if (error == 0) {
		args.page = page;
		args.tree = tree;
		args.engine = fresh;
		args.document = document;
		args.width = width;
		args.height = height;
		args.scroll_x = scroll_x;
		args.scroll_y = scroll_y;
		error = page_lend(page, page_child_verify_work, &args);
	}

	/* The pictures go back to the engine that stays, and the other goes. */
	page_images_engine_moved(page, fresh, engine);
	bind_window_child_styles_discard(holder);
	vm_heap_remove_root(page->heap, &root);
	if (error != 0)
		fprintf(stderr, "frame-cache: not verified error=%d\n", error);

	/* A style kept for an element that left the document would be given to another at its address. */
	detached = css_engine_detached_styles(engine);
	if (detached != 0U) {
		page->cache.frame_mismatches++;
		fprintf(stderr, "frame-cache: detached styles=%llu\n", (unsigned long long)detached);
	}
}

/*
 * Lays a document out into a tree of the caller's with an engine at a
 * size and a scroll (a transition given is the one the tree is built
 * with), on the style thread.  A frame's tree may take boxes from previous
 * (NULL: none), which is then emptied of them: *took says whether it took
 * any, even when it failed.  With cached the boxes record what a later tree
 * takes them by.  *serial is moved by as much as the engine's serial moved.
 * Reports 0 or layout_build's error (the tree is the caller's to release
 * either way).
 */
int
page_lend_layout(
	struct page *page,
	struct layout_tree *tree,
	struct css_engine *engine,
	struct dom_document *document,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	struct layout_tree *previous,
	int cached,
	uint64_t *serial,
	int *took)
{
	struct page_tree_args args;
	int frame;
	int error;

	/* A frame's document has its own web fonts (the page is laid out again to open the new ones). */
	frame = document != page->document;
	if (frame) {
		error = page_fonts_add_frame(page, document, engine);
		if (error != 0)
			return error;

		/* The layout is counted, and what changed since the last one is told (BROWSER_WATCH). */
		page->cache.frames++;
		if (wb_watch_on())
			page_watch_changes(document);
	}

	/* The tree's arguments, lent. */
	args.page = page;
	args.tree = tree;
	args.engine = engine;
	args.document = document;
	args.width = width;
	args.height = height;
	args.scroll_x = scroll_x;
	args.scroll_y = scroll_y;
	args.transition = transition;
	args.previous = previous;
	args.cached = cached;
	args.took = 0;
	args.serial_moved = 0U;
	error = page_lend(page, page_tree_work, &args);
	page->frame_why = 0U;
	if (took != NULL)
		*took = args.took;
	if (error != 0)
		return error;

	/* The engine's serial moved by the containers' sizes settling: what the caller keeps the tree by moves with it. */
	if (serial != NULL)
		*serial += args.serial_moved;

	/* A frame's document laid out: its document.fonts.ready may be resolved at the page's next turn. */
	if (document != page->document && !document->fonts_settled) {
		document->fonts_laid_out = 1;
		page->frame_fonts_due = 1;
	}

	/* The frames it gives no box to paint are not laid out by painting. */
	page_frames_fonts_unpainted(page, document, tree);

	/*
	 * A frame's layout is compared with a whole one made apart (not a view
	 * transition's tree, nor a document of another heap; the comparison
	 * makes its own layout without coming back here).
	 */
	if (frame && transition == NULL && document->heap == page->heap && page_cache_mode() == PAGE_CACHE_VERIFY)
		page_child_verify(page, document, engine, tree, width, height, scroll_x, scroll_y);

	/* Succeeded: the tree is laid out. */
	return 0;
}

/*
 * Lays the document out into a tree of the caller's with the content of the boxes whose content-visibility is hidden made
 * too, at the page's viewport and scroll, with an engine that kept nothing (made apart: page->css stays what it was, and
 * nothing the page's engine calls back on is told of the styles the hidden content gets).  The tree's styles point into
 * that engine, given in *engine, which the caller destroys after the tree.  The tree answers what a script
 * asks of a node in skipped content; it is not painted.  With a holder (a box of the page's layout whose content is
 * skipped), the tree has only holder's content when it can be laid out apart (layout_build_unskipped_within): its root
 * goes up into the page's layout, which must stay as it is while the tree is kept; *whole tells whether the whole
 * document was laid out instead.  Reports 0 or the error (nothing is left then, *engine NULL).
 */
int
page_lend_layout_unskipped(
	struct page *page,
	struct layout_tree *tree,
	const struct layout_box *holder,
	int *whole,
	struct css_engine **engine)
{
	struct page_tree_args args;
	struct css_engine *fresh;
	int error;

	/* The engine that kept nothing, which stands for the page's while the tree is made (in the work, so what the lend does after it is done with the page's own). */
	*engine = NULL;
	fresh = NULL;
	error = page_engine_fresh(page, &fresh);
	if (error != 0) {
		css_engine_destroy(fresh);
		return error;
	}
	memset(tree, 0, sizeof(*tree));
	args.page = page;
	args.tree = tree;
	args.engine = fresh;
	args.document = page->document;
	args.width = page->viewport_width;
	args.height = page->viewport_height;
	args.scroll_x = layout_place_from_px((float)page->scroll_x);
	args.scroll_y = layout_place_from_px((float)page->scroll_y);
	args.transition = page->transition_on ? &page->transition : NULL;
	args.holder = holder;
	args.whole = 1;
	error = page_lend(page, page_unskip_work, &args);
	page_images_engine_moved(page, fresh, page->css);
	*whole = args.whole;

	/* A failure leaves nothing: the tree goes, then the engine it was made with. */
	if (error != 0) {
		layout_release(tree);
		css_engine_destroy(fresh);
		return error;
	}

	/* Succeeded: the engine stays with the tree. */
	*engine = fresh;
	return 0;
}

/*
 * Paints a laid out tree into a list of the caller's, on the style thread;
 * reports 0 or paint_build's error.  With an engine, the custom highlights of
 * the window's document are painted over it, styled by that engine.
 */
int
page_lend_paint(
	struct page *page,
	struct paint_list *list,
	struct layout_tree *tree,
	struct css_engine *engine,
	struct bind_window *window)
{
	struct page_paint_args args;
	int error;

	/* The list's arguments, lent. */
	args.page = page;
	args.list = list;
	args.tree = tree;
	args.engine = engine;
	args.window = window;
	page->painting++;
	error = page_lend(page, page_list_work, &args);
	page->painting--;
	if (error != 0)
		return error;

	/* Succeeded: the list is painted. */
	return 0;
}

/*
 * Builds the page's box tree at a size, on the style thread (a work lent
 * by page_layout): the web fonts that arrived join the text system, the
 * tree is built and built again while the query containers' sizes move,
 * and the loaded frames' windows get their iframes' sizes.  page->laid_out
 * says whether a tree was built (page_layout's cleanup releases it on a
 * failure).
 */
static int
page_layout_work(
	void *argument)
{
	struct page_layout_args *args;
	struct layout_tree *previous;
	struct layout_tree *again;
	struct wb_vector before;
	struct page *page;
	size_t retired;
	size_t deepest;
	size_t depth;
	int limit;
	int aimable;
	int aimed;
	int missed;
	int settled;
	int forgot;
	int pass;
	int error;

	/* The web fonts that arrived join the text system. */
	args = argument;
	page = args->page;
	error = page_fonts_install(page);
	if (error != 0)
		return error;

	/* A ch whose font changed makes every style stale: the boxes of the last layout are not taken then. */
	forgot = page_zero_refresh(page, page->css, page->document);
	if (forgot)
		page->restyled = 0;

	/* Builds and lays out the box tree, the images found by their elements (the ones there are now), with the styles gathered last. */
	previous = page_layout_previous(page);
	page->laid_out_images = page->images_generation;
	page->laid_out_images_whole = page->images_whole_generation;
	page->laid_out_auto = page->auto_generation;
	page->laid_out_gathered = page->gathered;
	css_engine_set_container_lookup(page->css, page_container_size, page);
	css_engine_container_lookups_clear(page->css);
	page->cache.layouts++;
	error = layout_build_reusing(&page->layout, previous, page_cache_mode() != PAGE_CACHE_OFF, page->css, &page->text, page->document, page_image_of, page_image_by_url, page, args->width, args->height, layout_place_from_px((float)page->scroll_x), layout_place_from_px((float)page->scroll_y), page->transition_on ? &page->transition : NULL, LAYOUT_REUSE_SLACK);
	page->laid_out = 1;
	page->layout.image_variant = page_image_variant;
	page->layout.image_pending = page_image_url_pending;
	page->layout.frame_paint = page_frame_paint;
	page->layout.frame_remote = page_frame_remote;
	page->layout.clip_lookup = page_svg_clip_shape;
	page->layout.clip_cover = page_svg_clip_cover;
	page->layout.clip_outline = page_svg_clip_outline;
	page->layout.filter_lookup = page_svg_filter_lookup;
	page->layout.overlay_lookup = page_media_overlay;
	page->layout.caption_lookup = page_media_captions;
	page->layout.line_index = &page->line_index;
	page_layout_count(page);
	if (error != 0)
		return error;

	/* The sizes of this layout's query containers, for the styles that ask for them. */
	error = page_containers_note(&page->containers, &page->layout);
	if (error != 0)
		return error;

	/*
	 * A query container the old layout did not have (the first layout), or
	 * one this layout gave another size than the styles used: the page is
	 * laid out again with the sizes it has now, until they stand
	 * (PAGE_CONTAINER_PASSES times more at most).  When
	 * the styles were made current first and there is a tree to take boxes
	 * from, only the styles made with another size are computed again, and
	 * the boxes of the others are taken from this layout; otherwise, or when
	 * a style that met a container is not kept for its element (a
	 * pseudo-element's), every style is forgotten and the page is laid out whole.
	 */
	aimable = 0;
	if (page->restyled && previous != NULL)
		aimable = 1;
	settled = 0;
	limit = PAGE_CONTAINER_PASSES;
	deepest = 0;
	for (pass = 0; pass < limit; pass++) {
		aimed = 0;
		if (aimable && !css_engine_container_unkept(page->css))
			aimed = 1;

		/* What the styles that are not kept were made with is read before the retiring below forgets it. */
		missed = 0;
		if (!aimed) {
			missed = css_engine_container_missed(page->css);
			if (!missed)
				missed = page_containers_moved(page->css, &page->layout);
		}

		/*
		 * The kept styles made with another size than this layout gives.  With none of them, a tree whose containers are
		 * sized as the one before would come out the same again (a container with no box stays unknown).
		 */
		retired = css_engine_containers_retire(page->css, page_container_size, page);
		if (retired != 0)
			missed = 1;
		else if (settled)
			missed = 0;
		if (!missed)
			break;
		wb_stats_add(WB_STAT_LAYOUT_CONTAINER_PASS_COUNT, 1);

		/* This layout is the one the sizes come from now. */
		if (page->previous_laid_out)
			layout_release(&page->previous_layout);
		page->previous_layout = page->layout;
		page->previous_laid_out = 1;
		memset(&page->layout, 0, sizeof(page->layout));

		/* The retired styles are computed again; without that walk (or when not aimed) all of them are forgotten. */
		again = NULL;
		if (aimed) {
			error = layout_restyle(page->css, page->document);
			if (error == 0)
				again = &page->previous_layout;
		}

		/*
		 * Forgetting every style computes them again from what they changed from, so the transitions the layout
		 * started go first.  The kept styles of an aimed pass keep theirs: a style computed again retargets its own.
		 */
		if (again == NULL) {
			if (page->motions != NULL)
				css_motions_layout_retry(page->motions);
			css_engine_forget_styles(page->css);
		}
		page->cache.layouts++;
		error = layout_build_reusing(&page->layout, again, page_cache_mode() != PAGE_CACHE_OFF, page->css, &page->text, page->document, page_image_of, page_image_by_url, page, args->width, args->height, layout_place_from_px((float)page->scroll_x), layout_place_from_px((float)page->scroll_y), page->transition_on ? &page->transition : NULL, LAYOUT_REUSE_SLACK);
		page->layout.image_variant = page_image_variant;
		page->layout.image_pending = page_image_url_pending;
		page->layout.frame_paint = page_frame_paint;
		page->layout.frame_remote = page_frame_remote;
		page->layout.clip_lookup = page_svg_clip_shape;
		page->layout.clip_cover = page_svg_clip_cover;
		page->layout.clip_outline = page_svg_clip_outline;
		page->layout.filter_lookup = page_svg_filter_lookup;
		page->layout.overlay_lookup = page_media_overlay;
		page->layout.caption_lookup = page_media_captions;
		page->layout.line_index = &page->line_index;
		page_layout_count(page);
		if (error != 0)
			return error;

		/* The sizes of the new tree's query containers, and whether they are the ones its styles were made with. */
		before = page->containers;
		wb_vector_init(&page->containers, sizeof(struct css_container_size));
		error = page_containers_note(&page->containers, &page->layout);
		settled = 0;
		if (error == 0)
			settled = page_containers_same(&before, &page->containers);

		/* The last layout goes on to another when the containers it moved are all deeper than those the one before moved. */
		if (error == 0 && !settled && pass + 1 == limit && limit < PAGE_CONTAINER_DEEP_PASSES) {
			depth = page_containers_depth(&before, &page->containers);
			if (depth > deepest)
				limit++;
			deepest = depth;
		}
		wb_vector_release(&before);
		if (error != 0)
			return error;
	}

	/* With the cache being verified, the tree is compared with one made whole, and the whole one is used. */
	if (page_cache_mode() == PAGE_CACHE_VERIFY) {
		error = page_layout_verify(page, args, &page->layout, 1, NULL);
		if (error != 0)
			return error;
	}

	/*
	 * The page's index of boxes is of the tree before this one, whose boxes may have moved here or gone: it is brought up
	 * to this tree, or released to be made of it, as what asks for a box from here on is to find this one's.
	 */
	page_box_index_update(page);

	/* With the parallel layout being verified, the document is laid out whole twice (as the mode says, and on one thread) and the two are compared. */
	if (page_parallel_mode() >= PAGE_PARALLEL_VERIFY) {
		error = page_layout_parallel_verify(page, args);
		if (error != 0)
			return error;
	}

	/* Whether a box of the tree has a touch-action. */
	page_touch_actions_scan(page);

	/* The loaded frames' windows have their iframes' sizes. */
	page_frames_size(page);

	/* Succeeded: the tree is built. */
	return 0;
}

/*
 * Gives the page's style engines the color schemes its document's color-scheme meta asks for (bind_document_color_scheme;
 * the document is read again only when a meta changed since).
 */
static void
page_update_color_scheme(
	struct page *page)
{
	struct dom_document *document;

	document = page->document;
	if (document == NULL)
		return;
	if (!page->scheme_valid || page->scheme_seen != document->meta_generation) {
		page->scheme_valid = 1;
		page->scheme_seen = document->meta_generation;
		page->scheme_bits = bind_document_color_scheme(document);
	}
	if (page->css != NULL)
		css_engine_set_page_color_scheme(page->css, page->scheme_bits);
	if (page->query_css != NULL)
		css_engine_set_page_color_scheme(page->query_css, page->scheme_bits);
}

/*
 * Makes the styles of the page's document current, on the style thread (a work
 * lent by page_layout): each element's style the layout makes boxes of is
 * computed again when it was invalidated, and the page is told of the ones that
 * came out different (page_style_changed), before any box is made.  Only a
 * walk that reached every element counts (page->restyled); an engine that keeps
 * no styles, or a computation that failed, leaves the layout as it was without
 * this (the layout meets the error again, if there is one).
 */
static int
page_restyle_work(
	void *argument)
{
	struct page *page;

	page = argument;
	css_engine_set_container_lookup(page->css, page_container_size, page);
	page_update_color_scheme(page);

	/* The web fonts that arrived are opened first, so that a ch is measured with them (a failure is tried again in the layout). */
	(void)page_fonts_open(page);
	(void)page_zero_refresh(page, page->css, page->document);
	if (layout_restyle(page->css, page->document) == 0) {
		page->restyled = 1;
		page->cache.restyles++;
	}
	return 0;
}

/*
 * Makes the styles current as a layout would, with the page's layout left
 * standing, for a question the tree that stands may answer: the elements that
 * come out different are marked for the next layout.  Returns whether they are
 * current and everything else the standing layout was made with (the engine and
 * its sheets, the images, the fonts, the visited links, the view transition,
 * the judged content, the viewport) is what the next one would be made with.
 */
int
page_restyle_standing(
	struct page *page)
{
	const struct layout_tree *tree;
	uint32_t lookups;
	int moving;
	int missed;
	int error;

	/* What the layout was made with. */
	tree = &page->layout;
	if (page_cache_mode() == PAGE_CACHE_OFF || !page->laid_out || !page->reuse_valid)
		return 0;
	if (page->images_generation != page->laid_out_images || page->images_whole_generation != page->reuse_images_whole)
		return 0;
	if (page->fonts_generation != page->reuse_fonts || page->fonts_whole_generation != page->reuse_fonts_whole)
		return 0;
	if (page->visits_generation != page->reuse_visits || page->transition_generation != page->reuse_transition ||
	    page->transition_frame != page->reuse_transition_frame || page->auto_generation != page->laid_out_auto)
		return 0;
	if (tree->viewport_width != (layout_unit)page->viewport_width * LAYOUT_UNIT || tree->viewport_height != (layout_unit)page->viewport_height * LAYOUT_UNIT)
		return 0;

	/* Animations that are to be brought to the page's time first. */
	if (page->motions != NULL && page->motion_time != page->motions_now) {
		moving = css_motions_running(page->motions);
		if (moving)
			return 0;
	}

	/* A query container, whose size only a layout tells. */
	if (page->css == NULL)
		return 0;
	lookups = css_engine_container_lookups(page->css);
	if (lookups != 0U)
		return 0;

	/* The styles. */
	error = page_update_styles(page);
	if (error != 0 || page->css != page->reuse_engine || page->gathered != page->reuse_gathered)
		return 0;
	page->restyled = 0;
	error = page_lend(page, page_restyle_standing_work, page);
	if (error != 0 || !page->restyled)
		return 0;

	/* Succeeded: whether the styles met no query container. */
	lookups = css_engine_container_lookups(page->css);
	missed = css_engine_container_missed(page->css);
	return lookups == 0U && !missed;
}

/* Makes the styles current with the sizes of the page's layout for the query containers (a work lent by page_restyle_standing). */
static int
page_restyle_standing_work(
	void *argument)
{
	struct page *page;
	int error;

	page = argument;
	css_engine_set_container_lookup(page->css, page_container_size_in, &page->layout);
	page_update_color_scheme(page);
	error = layout_restyle(page->css, page->document);
	if (error == 0) {
		page->restyled = 1;
		page->cache.restyles++;
	}
	css_engine_set_container_lookup(page->css, page_container_size, page);
	return 0;
}

/*
 * Compares a size answered from the tree that stands with the one of the
 * document laid out whole, with an engine that kept nothing; a difference is
 * told on standard error and counted.  The page keeps its tree and its marks.
 */
int
page_verify_size(
	struct page *page,
	const struct dom_node *node,
	layout_unit width,
	layout_unit height,
	unsigned axes)
{
	struct page_size_args args;
	int error;

	args.layout.page = page;
	args.layout.width = page->viewport_width;
	args.layout.height = page->viewport_height;
	args.layout.replaced = NULL;
	args.node = node;
	args.width = width;
	args.height = height;
	args.axes = axes;
	error = page_lend(page, page_verify_size_work, &args);

	/* Succeeded or not: what the comparison says. */
	return error;
}

/* Lays the document out whole and compares the size of a node's box (a work lent by page_verify_size). */
static int
page_verify_size_work(
	void *argument)
{
	const struct page_size_args *args;
	const struct layout_box *box;
	struct layout_tree whole;
	struct css_engine *fresh;
	struct page *page;
	layout_unit width;
	layout_unit height;
	int error;

	args = argument;
	page = args->layout.page;
	error = page_layout_whole(page, &args->layout, &page->layout, 1, &whole, &fresh);
	if (error != 0)
		return error;
	box = layout_box_of(&whole, args->node);
	width = -1;
	height = -1;
	if (box != NULL) {
		width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	}
	if (((args->axes & LAYOUT_STEADY_WIDTH) != 0U && width != args->width) || ((args->axes & LAYOUT_STEADY_HEIGHT) != 0U && height != args->height)) {
		page->cache.mismatches++;
		fprintf(stderr, "layout-cache: size mismatch axes=%u kept=%ld,%ld whole=%ld,%ld\n", args->axes, (long)args->width, (long)args->height,
		    (long)width, (long)height);
	}
	page_images_engine_moved(page, fresh, page->css);
	layout_release(&whole);
	css_engine_destroy(fresh);
	return 0;
}

/*
 * Brings the styles of a frame's document current with its engine, on the style thread (a work lent by
 * page_lend_child_restyle), on one thread as its trees are made.
 */
static int
page_child_restyle_work(
	void *argument)
{
	struct page_child_restyle_args *args;

	args = argument;
	layout_serial_enter();
	(void)page_zero_refresh(args->page, args->engine, args->document);
	args->restyled = layout_restyle(args->engine, args->document) == 0;
	layout_serial_leave();
	return 0;
}

/*
 * Makes the styles of a frame's document current before its tree is made: the elements whose styles come out different
 * are marked for a new layout.  Returns 1 when every element was reached, 0 when the walk failed.
 */
int
page_lend_child_restyle(
	struct page *page,
	struct css_engine *engine,
	struct dom_document *document)
{
	struct page_child_restyle_args args;
	int64_t started;
	int error;

	args.page = page;
	args.engine = engine;
	args.document = document;
	args.restyled = 0;
	started = wb_stats_now_us();
	error = page_lend(page, page_child_restyle_work, &args);
	wb_stats_add(WB_STAT_STYLE_RESTYLE_US, wb_stats_now_us() - started);
	if (error != 0)
		return 0;

	/* Succeeded or not: what the walk says. */
	return args.restyled;
}

/*
 * Tells whether the boxes of the page's layout, or of the iframes it shows, have a touch-action other than auto or are
 * sliders' (page->touch_actions_used), which the shell that moves the page for the finger asks to know whether it must
 * wait for the page's answer.
 */
static void
page_touch_actions_scan(
	struct page *page)
{
	int used;

	/* The page's own boxes, then the iframes' as they were laid out last. */
	used = page_touch_actions_find(&page->layout);
	if (!used)
		used = page_frames_touch_actions(page);
	page->touch_actions_used = used;
}

/*
 * Tells whether a box of a layout has a touch-action other than auto, or is a slider's or that of a media element with
 * controls (which keep the fingers that go along them).  The walk goes down to the depth the layout builds to and keeps
 * the siblings it has yet to visit on a stack of that size.
 */
int
page_touch_actions_find(
	const struct layout_tree *tree)
{
	const struct layout_box *pending[LAYOUT_DEPTH_MAX + 1];
	const struct layout_box *box;
	unsigned depth;
	int media;

	/* Each box, children first, then the next of its parent's. */
	depth = 0;
	box = tree->root;
	while (box != NULL) {
		if (box->style != NULL && box->style->touch_action != 0U)
			return 1;
		if (box->control == DOM_CONTROL_RANGE)
			return 1;
		media = page_touch_media(box);
		if (media)
			return 1;
		if (box->first_child != NULL && depth < LAYOUT_DEPTH_MAX) {
			pending[depth++] = box->next;
			box = box->first_child;
			continue;
		}
		box = box->next;
		while (box == NULL && depth > 0)
			box = pending[--depth];
	}

	/* None has. */
	return 0;
}

/* Tells whether a box is that of a media element with controls, whose track a finger drags. */
static int
page_touch_media(
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct vm_string *controls;
	int audio;
	int video;

	/* A <video> or an <audio>. */
	if (box->node == NULL)
		return 0;
	video = dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_VIDEO);
	audio = dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_AUDIO);
	if (!video && !audio)
		return 0;

	/* With the controls attribute. */
	element = (const struct dom_element *)box->node;
	controls = dom_attribute_ascii(element, "controls");
	if (controls == NULL)
		return 0;

	/* Succeeded: its controls show. */
	return 1;
}

/*
 * Tells whether the layout being made would make the tree the last one is:
 * the last complete layout (moved aside as previous) was made with the same
 * engine, sheets, fonts, images, links, view transition and viewport, and
 * for the same scroll, or with no box but those the sticky pass places
 * again for another (the caller has them placed); the styles of every
 * element are current (page_restyle_work) and none came out different, and
 * no change of the document since reaches what
 * a box is made of (its layout bits are all clear, but those in elements
 * without boxes, a head's; a style that came out different set one).  Then nothing a box is made of can be different: they
 * are the style, the element's attributes the layout reads, its state, its
 * children and text, the resources and the sizes, and each of them leaves a
 * mark (a pseudo-element's rules are told by the element's style).  The
 * documents of the frames are not among them (an iframe's box has none of
 * its document's boxes: the frame is laid out and painted into the display
 * list), so only the number of the iframe elements must be the one the last
 * layout was made with.  The frames' generation and that number are given
 * back for the page to keep, when the answer is yes.
 */
static int
page_layout_gate(
	struct page *page,
	int width,
	int height,
	uint64_t *frames,
	size_t *iframes)
{
	const struct layout_tree *previous;
	const struct dom_document *document;
	int scrolled;
	int outside;

	/* Only with the cache on and the styles made current for this layout. */
	if (page_cache_mode() == PAGE_CACHE_OFF || !page->restyled)
		return 0;

	/* The last complete layout, made as this one would be. */
	if (!page->previous_laid_out || !page->reuse_valid)
		return 0;
	if (page->css != page->reuse_engine || page->gathered != page->reuse_gathered)
		return 0;
	if (page->images_whole_generation != page->reuse_images_whole || page->fonts_generation != page->reuse_fonts)
		return 0;
	if (page->visits_generation != page->reuse_visits || page->transition_generation != page->reuse_transition)
		return 0;
	if (page->transition_frame != page->reuse_transition_frame)
		return 0;

	/* The viewport and the scroll it was made for. */
	previous = &page->previous_layout;
	if (previous->viewport_width != (layout_unit)width * LAYOUT_UNIT || previous->viewport_height != (layout_unit)height * LAYOUT_UNIT)
		return 0;
	scrolled = previous->scroll_x != layout_place_from_px((float)page->scroll_x) || previous->scroll_y != layout_place_from_px((float)page->scroll_y);
	if (scrolled && (previous->scroll_apart || page->transition_on))
		return 0;

	/* No change of the document that reaches a box (a style that came out different set its bit), and no style that asked for a container's size that was not known. */
	document = page->document;
	outside = dom_changes_boxless(document, page_gate_boxless, page);
	if (!outside)
		return 0;
	if (css_engine_container_missed(page->css))
		return 0;

	/* The iframe elements are the ones the layout was made with (their documents may have changed: the caller paints them again). */
	*frames = page_frames_generation_count(page, iframes);
	if (*iframes != page->laid_out_iframes)
		return 0;
	return 1;
}

/* Tells whether an element makes no box now: its style, which is current, is of display: none (a dom_changes_boxless of page_layout_gate). */
static int
page_gate_boxless(
	void *context,
	const struct dom_node *node)
{
	const struct css_style *style;
	struct page *page;

	page = context;
	if (node->type != DOM_ELEMENT)
		return 0;
	style = css_engine_kept_style(page->css, (const struct dom_element *)node);
	return style != NULL && style->display == CSS_DISPLAY_NONE;
}

/* Verifies the tree a layout stood for, with the display list made of it (a work lent by page_layout; the page is laid out with that tree when it runs). */
static int
page_gate_verify_work(
	void *argument)
{
	struct page_layout_args *args;
	struct page *page;

	args = argument;
	page = args->page;
	return page_layout_verify(page, args, &page->layout, 1, args->replaced);
}

/*
 * Gives the tree a layout may take the boxes of its blocks from: the last
 * complete one, when it was laid out for the style engine, sheets, fonts,
 * images, links and view transition the page has now, and the cache is on, and
 * no change since asks for everything; otherwise NULL (the page is laid out whole).
 */
static struct layout_tree *
page_layout_previous(
	struct page *page)
{
	if (page_cache_mode() == PAGE_CACHE_OFF || !page->reuse_valid || !page->previous_laid_out)
		return NULL;

	/* Boxes are taken only when the styles were made current first (the marks of what changed are then all there). */
	if (!page->restyled)
		return NULL;

	/* A layout that asks for everything takes no box (layout_reuse_take refuses them all): no index of the previous tree is made. */
	if (page->document->change_full_layout != 0U)
		return NULL;
	if (page->css != page->reuse_engine || page->gathered != page->reuse_gathered)
		return NULL;
	if (page->images_whole_generation != page->reuse_images_whole || page->fonts_whole_generation != page->reuse_fonts_whole)
		return NULL;
	if (page->visits_generation != page->reuse_visits || page->transition_generation != page->reuse_transition)
		return NULL;

	/*
	 * A page with a style of a query container's that is not kept for its element (a pseudo-element's, computed as
	 * the boxes are made) is laid out whole: nothing tells which of the boxes it would give other sizes.
	 */
	if (css_engine_container_unkept(page->css))
		return NULL;
	return &page->previous_layout;
}

/*
 * Marks every inline svg element whose picture a reference by id may draw
 * otherwise (page_images_svg_named) for its picture to be looked at again,
 * when what such a reference draws may have changed since the last marking
 * (*seen, the document's svg_reference_generation then).  The mark is a paint one (dom_changes_mark_paint):
 * the box in the tree that stands draws its picture again (images.c) when the
 * layout may stand, and the page is laid out only when the picture comes out
 * of another size (page_paint_patch_box); a layout made for another reason
 * takes neither its box nor the boxes around it from the previous tree.  An
 * svg the paint mark cannot tell of (in a shadow tree, or with a
 * foreignObject) is marked for a new layout instead.
 *
 * An element whose box the tree lists for its mask, or whose box has an offset-path url(), is marked for a new layout
 * too: the element the url() names may have come, gone or changed.  The tree is the document's last one, whose boxes may
 * stand or be taken (NULL: none).
 */
void
page_svg_references_mark(
	struct page *page,
	struct dom_document *document,
	uint32_t *seen,
	const struct layout_tree *tree)
{
	struct dom_node *walk;
	struct wb_vector masked;
	struct wb_vector named;
	int owns;
	int names;
	int error;

	/* Nothing a reference draws changed since the last marking. */
	if (document->svg_reference_generation == *seen)
		return;

	/* The elements of the boxes that find an element by id (masks, offset paths); without them the marking is left for the next time. */
	wb_vector_init(&masked, sizeof(const struct dom_node *));
	error = page_mask_owners(tree, &masked);
	if (error != 0) {
		wb_vector_release(&masked);
		return;
	}

	/* The inline svgs whose pictures a reference by id may draw otherwise. */
	wb_vector_init(&named, sizeof(const struct dom_node *));
	error = page_images_svg_named(page, document, &named);
	if (error != 0) {
		wb_vector_release(&masked);
		wb_vector_release(&named);
		return;
	}
	if (named.count != 0)
		qsort(named.items, named.count, named.item_size, page_mask_owner_order);
	*seen = document->svg_reference_generation;

	/* With neither there is nothing to mark. */
	if (masked.count == 0 && named.count == 0) {
		wb_vector_release(&masked);
		wb_vector_release(&named);
		return;
	}

	/* Each element of the document, those in shadow trees too. */
	for (walk = document->node.first_child; walk != NULL; walk = dom_shadow_following(walk, &document->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;

		/* Such an inline svg looks at its picture again. */
		names = page_mask_owner(&named, walk);
		if (names)
			dom_changes_mark_paint(walk);

		/* The box finds what it names anew. */
		owns = page_mask_owner(&masked, walk);
		if (owns)
			dom_changes_mark_layout(walk);
	}
	wb_vector_release(&masked);
	wb_vector_release(&named);
}

/*
 * Collects the elements of the boxes of a tree that find an element by id:
 * those it lists for their masks and those with an offset-path url(),
 * sorted by address (a pseudo-element's box has its element's).  The
 * addresses are only compared with those of nodes of the document.
 */
static int
page_mask_owners(
	const struct layout_tree *tree,
	struct wb_vector *owners)
{
	const struct layout_mask_box *listed;
	int error;

	/* No tree, no boxes. */
	if (tree == NULL)
		return 0;

	/* Each listed box's element. */
	for (listed = tree->mask_first; listed != NULL; listed = listed->next) {
		error = page_owner_push(listed->box, owners);
		if (error != 0)
			return error;
	}

	/* And each element of a box with an offset-path url(). */
	error = page_offset_owners(tree->root, owners);
	if (error != 0)
		return error;

	/* Sorted for the search (an empty list has no array). */
	if (owners->count != 0)
		qsort(owners->items, owners->count, owners->item_size, page_mask_owner_order);

	/* Succeeded: the elements, sorted. */
	return 0;
}

/* Adds the elements of the boxes under a box (and its own) whose offset-path is a url() to the owners. */
static int
page_offset_owners(
	const struct layout_box *root,
	struct wb_vector *owners)
{
	const struct layout_box *box;
	const struct css_offset_path *path;
	int error;

	for (box = root; box != NULL; ) {
		path = box->style->offset_path;
		if (path != NULL && path->kind == CSS_OFFSET_URL) {
			error = page_owner_push(box, owners);
			if (error != 0)
				return error;
		}

		/* The next box in tree order within the root. */
		if (box->first_child != NULL) {
			box = box->first_child;
			continue;
		}
		while (box != root && box->next == NULL)
			box = box->parent;
		box = box == root ? NULL : box->next;
	}

	/* Succeeded: the elements are added. */
	return 0;
}

/* Adds a box's element, or the nearest one's for a box that has none, to the owners. */
static int
page_owner_push(
	const struct layout_box *box,
	struct wb_vector *owners)
{
	const struct dom_node *node;

	while (box != NULL && !box->node_element)
		box = box->parent;
	if (box == NULL)
		return 0;

	/* Its address is collected. */
	node = box->node;
	return wb_vector_push(owners, &node);
}

/* Tells whether a node is one of the elements page_mask_owners collected. */
static int
page_mask_owner(
	const struct wb_vector *owners,
	const struct dom_node *node)
{
	const void *found;

	/* None is in an empty list, which has no array. */
	if (owners->count == 0)
		return 0;

	/* Searches the sorted addresses. */
	found = bsearch(&node, owners->items, owners->count, owners->item_size, page_mask_owner_order);

	/* Succeeded: whether it was found. */
	return found != NULL;
}

/* Orders two elements of page_mask_owners by their addresses. */
static int
page_mask_owner_order(
	const void *first,
	const void *second)
{
	uintptr_t one;
	uintptr_t other;

	one = (uintptr_t)*(const struct dom_node *const *)first;
	other = (uintptr_t)*(const struct dom_node *const *)second;

	/* The lower address first. */
	if (one < other)
		return -1;
	if (one > other)
		return 1;
	return 0;
}

/* Adds what the layout just built took from the previous tree to the page's counts. */
static void
page_layout_count(
	struct page *page)
{
	page->cache.roots += page->layout.reuse_roots;
	page->cache.grafts += page->layout.reuse_grafts;
	page->cache.graft_boxes += page->layout.reuse_boxes;
}

/*
 * Makes an engine for the page as the sheets and the document are now,
 * with nothing kept: what page_gather_styles gives page->css, made apart
 * (page->css stays what it was).
 */
static int
page_engine_fresh(
	struct page *page,
	struct css_engine **made)
{
	struct css_engine *saved;
	struct bind_style_trees trees;
	int error;

	/* The sheets are added to page->css, so it stands in the new engine for the time they are. */
	saved = page->css;
	page->css = NULL;
	error = css_engine_create(&page->css, page->heap);
	if (error == 0) {
		if (page->visited_urls.count != 0)
			css_engine_set_visited_lookup(page->css, page_link_visited, page);
		css_engine_set_control_check(page->css, bind_control_check, NULL);
		css_engine_set_view_transition(page->css, page->vt_active, page->vt_types, page->vt_type_count);
		css_engine_set_color_scheme(page->css, page->dark);
		css_engine_set_window_fullscreen(page->css, page->window_fullscreen);
		page_update_color_scheme(page);
		css_engine_set_screen(page->css, (float)page->screen_width, (float)page->screen_height);
		css_engine_set_base_zoom(page->css, (float)page->device_scale);
		css_engine_set_container_lookup(page->css, page_container_size, page);
		css_engine_set_zero_lookup(page->css, page_zero_width, page);
		css_engine_set_element_url_resolver(page->css, page_style_url, page);
		css_engine_set_base_url_resolver(page->css, page_style_base_url, page);
		css_engine_set_motions(page->css, page->motions);

		/* Its shadow trees are noted apart: the page's table says what page->css has, which a verification must not set right. */
		memset(&trees, 0, sizeof(trees));
		page->fonts_apart = 1;
		error = page_sheets_add(page, &trees);
		page->fonts_apart = 0;
		bind_style_trees_release(&trees);
	}
	*made = page->css;
	page->css = saved;
	return error;
}

/*
 * Compares two dumps and tells, on standard error, the first line that
 * differs (the tag, what was compared and the verb, then the two lines under
 * the names the caller gives them, colons included), counting it in the
 * counter given; reports whether they differ.
 */
static int
page_verify_compare(
	const char *tag,
	const char *what,
	const char *verb,
	struct wb_buffer *ours,
	const char *ours_name,
	struct wb_buffer *theirs,
	const char *theirs_name,
	uint64_t *counter)
{
	const char *a;
	const char *b;
	const char *a_end;
	const char *b_end;
	unsigned line;
	int differs;

	/* The first line that differs. */
	a = ours->data == NULL ? "" : wb_buffer_string(ours);
	b = theirs->data == NULL ? "" : wb_buffer_string(theirs);
	differs = 0;
	for (line = 1; ; line++) {
		a_end = strchr(a, '\n');
		b_end = strchr(b, '\n');
		if (a_end == NULL)
			a_end = a + strlen(a);
		if (b_end == NULL)
			b_end = b + strlen(b);
		if (a_end - a != b_end - b || memcmp(a, b, (size_t)(a_end - a)) != 0) {
			differs = 1;
			break;
		}
		if (*a_end == '\0')
			break;
		a = a_end + 1;
		b = b_end + 1;
	}
	if (differs) {
		(*counter)++;
		fprintf(stderr, "%s: %s %s line=%u\n  %s %.*s\n  %s %.*s\n", tag, what, verb, line, ours_name, (int)(a_end - a), a, theirs_name,
		    (int)(b_end - b), b);
	}
	return differs;
}

/*
 * Lays the document out whole, with an engine that kept nothing (made apart: page->css stays what it was), into a
 * tree of its own, as the page's was.  The query containers' sizes are first those of the tree given (the layout it
 * is compared with), then the whole tree's own: it is laid out
 * again while a size was not known or moved.  With serial the whole tree is made on one thread whatever the page's
 * mode is.  The engine is the caller's to destroy (or to give the page) with the tree.  A failure leaves nothing.
 */
static int
page_layout_whole(
	struct page *page,
	const struct page_layout_args *args,
	struct layout_tree *given,
	int serial,
	struct layout_tree *whole,
	struct css_engine **made)
{
	struct layout_tree next;
	struct css_engine *fresh;
	struct css_engine *live;
	int pass;
	int error;

	/* The engine that kept nothing, and the whole tree built with it as the page's was. */
	*made = NULL;
	fresh = NULL;
	error = page_engine_fresh(page, &fresh);
	if (error != 0) {
		css_engine_destroy(fresh);
		return error;
	}
	live = page->css;
	page->css = fresh;
	memset(whole, 0, sizeof(*whole));
	if (serial)
		layout_serial_enter();
	css_engine_set_container_lookup(fresh, page_container_size_in, given);
	error = layout_build(whole, page->css, &page->text, page->document, page_image_of, page_image_by_url, page, args->width, args->height,
	    layout_place_from_px((float)page->scroll_x), layout_place_from_px((float)page->scroll_y), page->transition_on ? &page->transition : NULL);
	for (pass = 0; error == 0 && pass < PAGE_CONTAINER_DEEP_PASSES; pass++) {
		if (!css_engine_container_missed(fresh) && !page_containers_moved(fresh, whole))
			break;
		css_engine_set_container_lookup(fresh, page_container_size_in, whole);
		css_engine_forget_styles(fresh);
		memset(&next, 0, sizeof(next));
		error = layout_build(&next, page->css, &page->text, page->document, page_image_of, page_image_by_url, page, args->width, args->height,
		    layout_place_from_px((float)page->scroll_x), layout_place_from_px((float)page->scroll_y), page->transition_on ? &page->transition : NULL);
		layout_release(whole);
		*whole = next;
	}
	if (serial)
		layout_serial_leave();
	css_engine_set_container_lookup(fresh, page_container_size, page);
	page->css = live;
	if (error != 0) {
		layout_release(whole);
		css_engine_destroy(fresh);
		return error;
	}
	whole->image_variant = page_image_variant;
	whole->image_pending = page_image_url_pending;
	whole->frame_paint = page_frame_paint;
	whole->frame_remote = page_frame_remote;
	whole->clip_lookup = page_svg_clip_shape;
	whole->clip_cover = page_svg_clip_cover;
	whole->clip_outline = page_svg_clip_outline;
	whole->filter_lookup = page_svg_filter_lookup;
	whole->overlay_lookup = page_media_overlay;
	whole->caption_lookup = page_media_captions;

	/* Succeeded: the tree and its engine are the caller's. */
	*made = fresh;
	return 0;
}

/*
 * Lays the document out whole twice, each time with an engine that kept nothing and no previous tree: once as the
 * page's mode says, and once on one thread, and compares the two, deeply (what the layout made, and what it kept
 * and did to get there), and the display lists made of them.  A difference is told on standard error (the first
 * line that differs, and the two lines) and counted.  The page keeps its own tree.  Comparing two trees made apart
 * from nothing leaves out what the cache's reuse does, which the cache's own verify looks at.
 */
static int
page_layout_parallel_verify(
	struct page *page,
	const struct page_layout_args *args)
{
	struct layout_tree first;
	struct layout_tree second;
	struct paint_list first_list;
	struct paint_list second_list;
	struct css_engine *first_engine;
	struct css_engine *second_engine;
	struct wb_buffer first_dump;
	struct wb_buffer second_dump;
	int differs;
	int error;

	/* The two trees. */
	error = page_layout_whole(page, args, &page->layout, 0, &first, &first_engine);
	if (error != 0)
		return error;
	error = page_layout_whole(page, args, &page->layout, 1, &second, &second_engine);
	if (error != 0) {
		page_images_engine_moved(page, first_engine, page->css);
		layout_release(&first);
		css_engine_destroy(first_engine);
		return error;
	}

	/* The two deep dumps. */
	wb_buffer_init(&first_dump);
	wb_buffer_init(&second_dump);
	error = layout_dump_deep(&first, &first_dump);
	if (error == 0)
		error = layout_dump_deep(&second, &second_dump);
	differs = 0;
	if (error == 0)
		differs = page_verify_compare("layout-parallel", "layout", "differs", &first_dump, "mode:  ", &second_dump, "serial:", &page->cache.parallel_differ);
	wb_buffer_release(&first_dump);
	wb_buffer_release(&second_dump);

	/* The display lists made of them. */
	if (error == 0 && !differs) {
		memset(&first_list, 0, sizeof(first_list));
		memset(&second_list, 0, sizeof(second_list));
		wb_buffer_init(&first_dump);
		wb_buffer_init(&second_dump);
		error = paint_build(&first_list, &first);
		if (error == 0)
			error = paint_build(&second_list, &second);
		if (error == 0)
			error = paint_dump(&first_list, &first_dump);
		if (error == 0)
			error = paint_dump(&second_list, &second_dump);
		if (error == 0)
			differs = page_verify_compare("layout-parallel", "paint", "differs", &first_dump, "mode:  ", &second_dump, "serial:", &page->cache.parallel_differ);
		wb_buffer_release(&first_dump);
		wb_buffer_release(&second_dump);
		paint_release(&first_list);
		paint_release(&second_list);
	}
	page->cache.parallel_verified++;

	/* The pictures go back to the engine that stays, and the trees and their engines go. */
	page_images_engine_moved(page, second_engine, page->css);
	page_images_engine_moved(page, first_engine, page->css);
	layout_release(&first);
	layout_release(&second);
	css_engine_destroy(first_engine);
	css_engine_destroy(second_engine);
	return error;
}

/*
 * Lays the document out again whole, with an engine that kept nothing, into a
 * tree of its own, and compares its dump with the one of the tree given (the
 * page's, or the one a gated layout stood for; with paint, the dumps of the
 * display lists made of them too); a difference is told on standard error
 * (the first line that differs, and the two lines), counted, and the whole
 * tree (with its engine) takes the place of the given one (*replaced says so).
 * The inline svg pictures the whole tree was made with keep the engine that
 * stays, to draw them again at another size.
 */
static int
page_layout_verify(
	struct page *page,
	const struct page_layout_args *args,
	struct layout_tree *ours,
	int paint,
	int *replaced)
{
	struct layout_tree whole;
	struct paint_list our_list;
	struct paint_list their_list;
	struct css_engine *fresh;
	struct wb_buffer our_dump;
	struct wb_buffer their_dump;
	layout_unit room[2];
	int differs;
	int error;

	/* The whole tree, built on one thread (a layout verified is compared with the same layout on one thread, whatever the page's mode). */
	error = page_layout_whole(page, args, ours, 1, &whole, &fresh);
	if (error != 0)
		return error;

	/* The two dumps. */
	wb_buffer_init(&our_dump);
	wb_buffer_init(&their_dump);
	error = layout_dump(ours, &our_dump);
	if (error == 0)
		error = layout_dump(&whole, &their_dump);
	if (error != 0) {
		wb_buffer_release(&our_dump);
		wb_buffer_release(&their_dump);
		layout_release(&whole);
		css_engine_destroy(fresh);
		return error;
	}
	differs = page_verify_compare("layout-cache", "layout", "mismatch", &our_dump, "cached:", &their_dump, "whole: ", &page->cache.mismatches);
	wb_buffer_release(&our_dump);
	wb_buffer_release(&their_dump);

	/* The display lists made of the two (a layout that stood for the last tree must paint the same). */
	if (paint && !differs) {
		memset(&our_list, 0, sizeof(our_list));
		memset(&their_list, 0, sizeof(their_list));
		wb_buffer_init(&our_dump);
		wb_buffer_init(&their_dump);

		/* The extra room of the rolled scroller is the last paint's, which the whole tree never had: both are painted without it. */
		room[0] = ours->roll_room[0];
		room[1] = ours->roll_room[1];
		ours->roll_room[0] = 0;
		ours->roll_room[1] = 0;
		error = paint_build(&our_list, ours);
		if (error == 0)
			error = paint_build(&their_list, &whole);
		ours->roll_room[0] = room[0];
		ours->roll_room[1] = room[1];
		if (error == 0)
			error = paint_dump(&our_list, &our_dump);
		if (error == 0)
			error = paint_dump(&their_list, &their_dump);
		if (error == 0)
			differs = page_verify_compare("layout-cache", "paint", "mismatch", &our_dump, "cached:", &their_dump, "whole: ", &page->cache.mismatches);
		wb_buffer_release(&our_dump);
		wb_buffer_release(&their_dump);
		paint_release(&our_list);
		paint_release(&their_list);
		if (error != 0) {
			layout_release(&whole);
			css_engine_destroy(fresh);
			return error;
		}
	}

	/* The whole tree and its engine are the page's from now on (a difference), or go (the same). */
	if (differs) {
		page_cache_fold(page);
		layout_release(ours);
		*ours = whole;
		page_images_engine_moved(page, page->css, fresh);
		css_engine_destroy(page->css);
		page->css = fresh;

		/* The table of shadow trees was the old engine's. */
		page->style_trees_stale = 1;

		/* It tells of the styles that change from now on, as the engine it takes the place of did (the layout is marked by them). */
		css_engine_set_restyling(page->css, page_style_restyling, page);
		css_engine_set_changed(page->css, page_style_changed, page);
		css_engine_set_painted(page->css, page_style_painted, page);
		css_engine_set_marks(page->css, 1);
		page->document->user_states = css_engine_user_states(page->css);
		if (replaced != NULL)
			*replaced = 1;

		/* The containers' sizes are the whole tree's now. */
		error = page_containers_note(&page->containers, ours);
		if (error != 0)
			return error;
	} else {
		page_images_engine_moved(page, fresh, page->css);
		layout_release(&whole);
		css_engine_destroy(fresh);
	}

	/* Succeeded: the tree is the whole one's equal. */
	return 0;
}

/*
 * Lays a document out into a tree with the content of the boxes with content-visibility hidden made (a work lent by
 * page_lend_layout_unskipped): only the holder's content when it is laid out apart, else the whole document.
 */
static int
page_unskip_work(
	void *argument)
{
	struct page_tree_args *args;
	struct css_engine *live;
	int made;
	int error;

	args = argument;
	live = args->page->css;
	args->page->css = args->engine;
	layout_serial_enter();
	made = 0;
	error = 0;
	if (args->holder != NULL)
		error = layout_build_unskipped_within(args->tree, args->engine, &args->page->text, args->document, page_image_of, page_image_by_url, args->page,
		    args->width, args->height, args->scroll_x, args->scroll_y, args->holder, &made);
	args->whole = !made;
	if (error == 0 && !made)
		error = layout_build_unskipped(args->tree, args->engine, &args->page->text, args->document, page_image_of, page_image_by_url, args->page, args->width,
		    args->height, args->scroll_x, args->scroll_y, args->transition);
	layout_serial_leave();
	args->page->css = live;
	return error;
}

/*
 * Lays a frame's document out whole with the engine made apart and compares it
 * with the tree given (a work lent by page_child_verify): the dumps of the two
 * trees, and, when they are the same, of the display lists made of them.
 */
static int
page_child_verify_work(
	void *argument)
{
	struct page_child_verify_args *args;
	struct page_tree_args tree_args;
	struct layout_tree whole;
	struct wb_buffer our_dump;
	struct wb_buffer their_dump;
	int differs;
	int error;

	/* The whole layout of the document, as the frame's is made. */
	args = argument;
	memset(&whole, 0, sizeof(whole));
	tree_args.page = args->page;
	tree_args.tree = &whole;
	tree_args.engine = args->engine;
	tree_args.document = args->document;
	tree_args.width = args->width;
	tree_args.height = args->height;
	tree_args.scroll_x = args->scroll_x;
	tree_args.scroll_y = args->scroll_y;
	tree_args.transition = NULL;
	tree_args.previous = NULL;
	tree_args.cached = 0;
	tree_args.took = 0;
	tree_args.serial_moved = 0U;
	error = page_tree_work(&tree_args);
	if (error != 0) {
		layout_release(&whole);
		return error;
	}

	/* The two dumps. */
	wb_buffer_init(&our_dump);
	wb_buffer_init(&their_dump);
	error = layout_dump(args->tree, &our_dump);
	if (error == 0)
		error = layout_dump(&whole, &their_dump);
	differs = 0;
	if (error == 0)
		differs = page_verify_compare("frame-cache", "layout", "mismatch", &our_dump, "cached:", &their_dump, "whole: ", &args->page->cache.frame_mismatches);
	wb_buffer_release(&our_dump);
	wb_buffer_release(&their_dump);

	/* The display lists, which show what the dumps do not (colors, transforms, stacking). */
	if (error == 0 && !differs)
		error = page_child_verify_paint(args->page, args->tree, &whole);
	if (error == 0)
		args->page->cache.frame_verified++;
	layout_release(&whole);
	if (error != 0)
		return error;

	/* Succeeded: the two were compared. */
	return 0;
}

/*
 * Compares the display lists of a frame's tree and of a whole one, painted
 * without the frames inside them (which painting would lay out again); the
 * trees' lookups are as they were afterwards.
 */
static int
page_child_verify_paint(
	struct page *page,
	struct layout_tree *tree,
	struct layout_tree *whole)
{
	struct page_tree_lookups our_lookups;
	struct page_tree_lookups their_lookups;
	struct paint_list our_list;
	struct paint_list their_list;
	struct wb_buffer our_dump;
	struct wb_buffer their_dump;
	int own;
	int error;

	/* Both trees painted alike: pictures as their own, no frames, and the clip shapes of the page's svg. */
	page_tree_lookups_plain(tree, &our_lookups);
	page_tree_lookups_plain(whole, &their_lookups);
	own = page->images_svg_list;
	page->images_svg_list = 0;

	/* The two lists and their dumps. */
	memset(&our_list, 0, sizeof(our_list));
	memset(&their_list, 0, sizeof(their_list));
	wb_buffer_init(&our_dump);
	wb_buffer_init(&their_dump);
	error = paint_build(&our_list, tree);
	if (error == 0)
		error = paint_build(&their_list, whole);
	if (error == 0)
		error = paint_dump(&our_list, &our_dump);
	if (error == 0)
		error = paint_dump(&their_list, &their_dump);
	if (error == 0)
		(void)page_verify_compare("frame-cache", "paint", "mismatch", &our_dump, "cached:", &their_dump, "whole: ", &page->cache.frame_mismatches);
	wb_buffer_release(&our_dump);
	wb_buffer_release(&their_dump);
	paint_release(&our_list);
	paint_release(&their_list);

	/* The trees as they were. */
	page->images_svg_list = own;
	page_tree_lookups_restore(tree, &our_lookups);
	page_tree_lookups_restore(whole, &their_lookups);
	if (error != 0)
		return error;

	/* Succeeded: the lists were compared. */
	return 0;
}

/* Sets aside what a tree asks while painted, leaving a painting of its own boxes alone. */
static void
page_tree_lookups_plain(
	struct layout_tree *tree,
	struct page_tree_lookups *kept)
{
	kept->image_variant = tree->image_variant;
	kept->image_pending = tree->image_pending;
	kept->frame_paint = tree->frame_paint;
	kept->frame_remote = tree->frame_remote;
	kept->clip_lookup = tree->clip_lookup;
	kept->clip_cover = tree->clip_cover;
	kept->clip_outline = tree->clip_outline;
	kept->filter_lookup = tree->filter_lookup;
	kept->overlay_lookup = tree->overlay_lookup;
	kept->caption_lookup = tree->caption_lookup;
	tree->image_variant = NULL;
	tree->image_pending = NULL;
	tree->frame_paint = NULL;
	tree->frame_remote = NULL;
	tree->clip_lookup = page_svg_clip_shape;
	tree->clip_cover = page_svg_clip_cover;
	tree->clip_outline = page_svg_clip_outline;
	tree->filter_lookup = page_svg_filter_lookup;
	tree->overlay_lookup = NULL;
	tree->caption_lookup = NULL;
}

/* Gives a tree back what page_tree_lookups_plain set aside. */
static void
page_tree_lookups_restore(
	struct layout_tree *tree,
	const struct page_tree_lookups *kept)
{
	tree->image_variant = kept->image_variant;
	tree->image_pending = kept->image_pending;
	tree->frame_paint = kept->frame_paint;
	tree->frame_remote = kept->frame_remote;
	tree->clip_lookup = kept->clip_lookup;
	tree->clip_cover = kept->clip_cover;
	tree->clip_outline = kept->clip_outline;
	tree->filter_lookup = kept->filter_lookup;
	tree->overlay_lookup = kept->overlay_lookup;
	tree->caption_lookup = kept->caption_lookup;
}

/* Counts the bits set. */
static unsigned
page_bits_count(
	unsigned bits)
{
	unsigned count;

	/* One less bit each turn. */
	for (count = 0; bits != 0U; count++)
		bits &= bits - 1U;
	return count;
}

/* Lays a document out into a tree (a work lent by page_lend_layout). */
static int
page_tree_work(
	void *argument)
{
	struct page_tree_args *args;
	struct wb_vector sizes;
	uint64_t serial;
	int forgot;
	int error;

	/* The tree, with the page's text, images and frames: on one thread, as the verify of the parallel layout leaves the trees of frames and of geometry out. */
	args = argument;
	wb_vector_init(&sizes, sizeof(struct css_container_size));
	serial = css_engine_serial(args->engine);
	layout_serial_enter();

	/* A ch whose font changed makes every style stale: none of the previous tree's boxes is taken then. */
	forgot = page_zero_refresh(args->page, args->engine, args->document);
	if (forgot)
		args->previous = NULL;
	error = layout_build_reusing(args->tree, args->previous, args->cached, args->engine, &args->page->text, args->document, page_image_of, page_image_by_url,
	    args->page, args->width, args->height, args->scroll_x, args->scroll_y, args->transition, PAGE_FRAME_REUSE_SLACK);

	/* Told before the sizes settle: a pass after this one makes its tree with none of the previous one. */
	args->took = args->previous != NULL && args->tree->reuse_boxes != 0U;
	if (error == 0)
		error = page_tree_settle(args, &sizes);
	layout_serial_leave();
	wb_vector_release(&sizes);
	if (error != 0)
		return error;

	/* Succeeded: the tree is laid out. */
	args->serial_moved = css_engine_serial(args->engine) - serial;
	return 0;
}

/*
 * Lays a frame's tree out again while its query containers' sizes are other
 * than the ones its styles were made with (PAGE_CONTAINER_PASSES times more at
 * most).  The sizes stay with the engine, for the styles asked of it later.
 */
static int
page_tree_settle(
	struct page_tree_args *args,
	struct wb_vector *sizes)
{
	struct layout_tree old;
	struct wb_vector before;
	uint32_t lookups;
	size_t retired;
	size_t deepest;
	size_t depth;
	int limit;
	int pass;
	int same;
	int unkept;
	int missed;
	int error;

	/* Until the sizes stand. */
	limit = PAGE_CONTAINER_PASSES;
	deepest = 0;
	for (pass = 0; ; pass++) {
		/* A frame none of whose styles ever asked for a query container stands as it is. */
		lookups = css_engine_container_lookups(args->engine);
		if (lookups == 0U)
			return 0;

		/* The sizes of this tree's containers, and whether they are the ones its styles were made with. */
		before = *sizes;
		wb_vector_init(sizes, sizeof(struct css_container_size));
		error = page_containers_note(sizes, args->tree);
		same = 0;
		if (error == 0 && pass != 0)
			same = page_containers_same(&before, sizes);
		if (error == 0 && !same && pass == limit && limit < PAGE_CONTAINER_DEEP_PASSES) {
			depth = page_containers_depth(&before, sizes);
			if (depth > deepest)
				limit++;
			deepest = depth;
		}
		wb_vector_release(&before);
		if (error != 0)
			return error;
		error = css_engine_set_container_sizes(args->engine, sizes->items, sizes->count);
		if (error != 0)
			return error;
		if (pass == limit)
			return 0;

		/* What the styles that are not kept were made with is read before the retiring below forgets it. */
		unkept = css_engine_container_unkept(args->engine);
		missed = 0;
		if (unkept) {
			missed = css_engine_container_missed(args->engine);
			if (!missed)
				missed = page_containers_moved(args->engine, args->tree);
		}
		retired = css_engine_containers_retire(args->engine, css_engine_container_size, args->engine);
		if (retired == 0U && (!missed || same))
			return 0;

		/* The tree is made again, with every style forgotten when one not kept met a container (the old tree goes after). */
		memset(&old, 0, sizeof(old));
		if (unkept) {
			old = *args->tree;
			css_engine_forget_styles(args->engine);
		} else {
			layout_release(args->tree);
		}
		memset(args->tree, 0, sizeof(*args->tree));
		error = layout_build_reusing(args->tree, NULL, args->cached, args->engine, &args->page->text, args->document, page_image_of, page_image_by_url,
		    args->page, args->width, args->height, args->scroll_x, args->scroll_y, args->transition, PAGE_FRAME_REUSE_SLACK);
		layout_release(&old);
		if (error != 0)
			return error;
	}
}

/* Paints a tree into a list (a work lent by page_lend_paint). */
static int
page_list_work(
	void *argument)
{
	struct page_paint_args *args;
	int error;

	/* The highlights and the selection of the tree's document, made for this painting only; without an engine there are none. */
	args = argument;
	page_highlights_make(args->page, args->engine, args->tree, args->window);

	/* The list. */
	error = paint_build(args->list, args->tree);
	page_highlights_release(args->tree);
	if (error != 0)
		return error;

	/* Succeeded: the list is painted. */
	return 0;
}

/*
 * Gives the element whose ::before or ::after a box is (NULL for any other box): the box stands in the element's box, or
 * in an anonymous box that wraps the element's inline content.
 */
static struct dom_element *
page_box_pseudo_owner(
	const struct layout_box *box)
{
	const struct layout_box *parent;

	/* A ::before's or ::after's box itself, not a part cut from one or a transition's picture. */
	if (box->pseudo != CSS_PSEUDO_ELEMENT_BEFORE && box->pseudo != CSS_PSEUDO_ELEMENT_AFTER)
		return NULL;
	if (box->split_of != NULL || box->continuation != 0 || box->vt_tree)
		return NULL;

	/* The element's box, past the anonymous ones. */
	for (parent = box->parent; parent != NULL; parent = parent->parent) {
		if (parent->node != NULL || parent->pseudo != CSS_PSEUDO_ELEMENT_NONE)
			break;
	}
	if (parent == NULL || parent->node == NULL || parent->node->type != DOM_ELEMENT)
		return NULL;
	return (struct dom_element *)parent->node;
}

/*
 * Tells the prelude of the animations of the style of an element or of a pseudo-element of it (pseudo, a name with
 * @keyframes; the prelude is told it in the op, shifted by 4): an element that went out of the document since it was last
 * named is named so that its animations start anew, and a paused one is named so (8 added to the op).
 */
static void
page_animations_name(
	const struct page_motion_scope *scope,
	struct dom_element *element,
	const struct css_style *style,
	int pseudo)
{
	struct css_animation animation;
	double duration;
	int progress;
	int count;
	int index;
	int sent;

	/* Each animation of the style, the first one named anew when the element left the document. */
	count = css_animation_count(style);
	sent = 0;
	for (index = 0; index < count; index++) {
		css_animation_at(style, index, &animation);
		if (animation.name == NULL || animation.duration < 0.0f || !css_engine_has_keyframes(scope->css, style->animation_tree, animation.name))
			continue;
		/* One on a scroll timeline has no duration of its own: its events follow the timeline's samples. */
		progress = css_motions_clock_progress(scope->motions, element, pseudo, index);
		duration = progress ? -1.0 : (double)animation.duration * 1000.0;
		bind_animation_sync(scope->window, (sent == 0 && element->animation_left ? 4 : 1) + (animation.paused ? 8 : 0) + (pseudo << 4), element,
		    animation.name, (double)animation.delay * 1000.0, duration, (double)animation.iterations,
		    css_motions_clock_serial(scope->motions, element, pseudo, index));
		sent = 1;
	}
	if (sent)
		element->animation_left = 0U;
}

/*
 * Tells the prelude of the animations of the elements inside an svg that has a box (they have none: the svg's box draws them), with the
 * styles the engine keeps, but not of one of display: none nor any below it.  A foreignObject has a box of its own, which the walk
 * names.  *found is set as the walk sets it for a box.
 */
static void
page_animations_svg(
	const struct page_motion_scope *scope,
	const struct dom_element *svg,
	int depth,
	int *found)
{
	const struct css_style *kept;
	struct dom_element *element;
	struct dom_node *node;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (node = svg->node.first_child; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_SVG || element->tag == DOM_TAG_FOREIGNOBJECT)
			continue;
		kept = css_engine_kept_style(scope->css, element);
		if (kept == NULL || kept->display == CSS_DISPLAY_NONE)
			continue;
		if (element->transition_count != 0U || css_style_animates(kept) || kept->transition_duration != NULL)
			*found = 1;
		if (css_style_animates(kept))
			page_animations_name(scope, element, kept, CSS_PSEUDO_ELEMENT_NONE);
		page_animations_svg(scope, element, depth + 1, found);
	}
}

/*
 * Tells the prelude of the animations of the elements of display: contents above a node that has a box, the outermost first: they have no
 * box of their own.  *found is set as the walk sets it for a box.
 */
static void
page_animations_contents(
	const struct page_motion_scope *scope,
	struct dom_node *up,
	int depth,
	int *found)
{
	const struct css_style *kept;
	struct dom_element *element;
	uint32_t pass;
	int animates;

	/* Only an element of display: contents, up to the first that is not. */
	if (depth > LAYOUT_DEPTH_MAX || up == NULL || up->type != DOM_ELEMENT)
		return;
	element = (struct dom_element *)up;
	kept = css_engine_kept_style(scope->css, element);
	if (kept == NULL || kept->display != CSS_DISPLAY_CONTENTS)
		return;

	/* The ones above it come first. */
	page_animations_contents(scope, up->parent, depth + 1, found);

	/* Its own animations, told once in a pass (the pass of the transitions that comes after this walk numbers it). */
	pass = scope->window->transition_pass + 1U;
	animates = css_style_animates(kept);
	if (animates && element->animation_contents_pass != pass) {
		element->animation_contents_pass = pass;
		*found = 1;
		page_animations_name(scope, element, kept, CSS_PSEUDO_ELEMENT_NONE);
	}
}

/*
 * Tells the prelude which boxes, and elements inside an svg, have a running animation (page_animations_name).  *found is set when a box
 * of an element, or an element inside an svg, has an animation or a transition, or its element transition records.
 */
static void
page_animations_walk(
	const struct page_motion_scope *scope,
	const struct layout_box *box,
	int depth,
	int *found)
{
	const struct layout_box *child;
	const struct dom_node *climbed;
	struct dom_element *element;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	climbed = NULL;
	for (child = box; child != NULL; child = child->next) {
		/* Passes by a box with nothing for the walk in it or below it. */
		if ((child->within & PAGE_WALK_MOTIONS) == 0U)
			continue;

		/* Counts the box the walk looks at. */
		wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);

		/* The elements of display: contents above the first of the boxes that follow each other under one parent. */
		if (child->node != NULL && !child->vt_tree && child->node->parent != climbed) {
			climbed = child->node->parent;
			page_animations_contents(scope, child->node->parent, 0, found);
		}
		if (child->node != NULL && child->node->type == DOM_ELEMENT && (((const struct dom_element *)child->node)->transition_count != 0U ||
		    (child->style != NULL && (css_style_animates(child->style) || child->style->transition_duration != NULL))))
			*found = 1;
		if (child->node != NULL && child->node->type == DOM_ELEMENT && !child->vt_tree && child->continuation == 0 &&
		    child->split_of == NULL) {
			element = (struct dom_element *)child->node;
			if (css_style_animates(child->style))
				page_animations_name(scope, element, child->style, CSS_PSEUDO_ELEMENT_NONE);
			if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG)
				page_animations_svg(scope, element, depth + 1, found);
		}

		/* A view transition's box is the root element's, under the number of its pseudo-element. */
		if (child->vt_tree && child->vt_pseudo != 0 && css_style_animates(child->style)) {
			*found = 1;
			if (scope->layout->root->node != NULL && scope->layout->root->node->type == DOM_ELEMENT)
				page_animations_name(scope, (struct dom_element *)scope->layout->root->node, child->style, child->vt_pseudo);
		}

		/* A ::before or ::after box has no node: its animations and transitions are its element's. */
		if (child->node == NULL) {
			element = page_box_pseudo_owner(child);
			if (element != NULL && (css_style_animates(child->style) || child->style->transition_duration != NULL)) {
				*found = 1;
				if (css_style_animates(child->style))
					page_animations_name(scope, element, child->style, child->pseudo);
			}
		}
		page_animations_walk(scope, child->first_child, depth + 1, found);
	}
}

/* The most items of a transition longhand, the longest name of one, the room for entries a plan's build starts with, and the plans kept. */
#define PAGE_TRANSITION_ITEMS	32U
#define PAGE_TRANSITION_NAME	40U
#define PAGE_TRANSITION_ENTRIES	8U
#define PAGE_TRANSITION_SLOTS	64U
#define PAGE_TRANSITION_PROBES	4U
#define PAGE_TRANSITION_ALL	114U

/*
 * One property of a transition: its name (the engine's table has it), its number (bind_computed_property's), the channel of the
 * page's motions that moves its value (css_motion_channel's, -1: none), whether it allows the discrete values (allow-discrete: a change
 * between values that cannot be moved has one too), and the delay and the duration in milliseconds.
 */
struct page_transition_entry {
	int property;
	int motion;
	int animated;
	int discrete;
	double delay;
	double duration;
	const char *name;
};

/* What the four longhands of a transition (the lists of a style) make: read once, then used by every element that has the same lists. */
struct page_transition_plan {
	const struct vm_string *properties;
	const struct vm_string *durations;
	const struct vm_string *delays;
	const struct vm_string *behaviors;
	int used;
	size_t count;
	struct page_transition_entry *entries;
	int script_mask;
	double script_span[CSS_MOTION_SCRIPTS];
	int flow;
};

/*
 * The properties the prelude moves itself (its transitions give their values to getComputedStyle), in the order of the numbers of the
 * page's motions; the colors are the ones an animation of the engine gives values too.  The grid templates are not here: the motions
 * move their tracks (the layout, and getComputedStyle that reads it, shows the value they give).
 */
static const char *const page_script_names[CSS_MOTION_SCRIPTS] = {
	"backdrop-filter", "background-color", "color", "anchor-name", "position-anchor", "position-area", "position-try-fallbacks",
	"position-try-order"
};
#define PAGE_SCRIPT_COLORS ((1 << 1) | (1 << 2))

/*
 * The plans of a page, found by the four lists of a style (the lists are atoms, which the heap never frees or gives to another
 * string, so the same pointers are the same lists), and the properties "all" stands for.  They are kept while the page's document is
 * the one they were read for.
 */
struct page_transition_cache {
	const struct dom_document *document;
	size_t all_count;
	int all_properties[PAGE_TRANSITION_ALL];
	const char *all_names[PAGE_TRANSITION_ALL];
	int script_properties[CSS_MOTION_SCRIPTS];
	struct page_transition_plan plans[PAGE_TRANSITION_SLOTS];
};

/* How many styles a pass of the transitions keeps the keys of. */
#define PAGE_TRANSITION_KEYED	8U

/*
 * The keys of a style's values and their kinds for a transition (bind_computed_key's and bind_computed_smooth's), as a pass worked
 * them out: many elements of a page have the same style, and a transition of "all" asks over a hundred keys of each.  They stand at
 * the places of a plan's entries; property is the number of the one a place holds, plus 1 (0: none yet).
 */
struct page_transition_keyed {
	struct css_style style;
	int used;
	int property[PAGE_TRANSITION_ALL];
	double key[PAGE_TRANSITION_ALL];
	uint32_t smooth[PAGE_TRANSITION_ALL];
};

/*
 * The pass of the layouts being reported, the styles it keeps the keys of (NULL until the first report, or without memory; keyed_next
 * is the one the next style takes), and whether an element of display: contents or inside an svg it reported has a transition (it has no box to tell). */
struct page_transition_pass {
	const struct page_motion_scope *scope;
	uint32_t number;
	struct page_transition_cache *cache;
	struct page_transition_bases *bases;
	struct page_transition_keyed *keyed;
	size_t keyed_next;
	int contents_found;
};

/* An element's style without its @keyframes animations (its base), made for the walk of the transitions (made: 0 not yet, 1 made, -1 it could not be). */
struct page_transition_base {
	struct dom_element *element;
	struct css_style *style;
	int made;
};

/* The bases a walk of the transitions takes, in its order (next: the place after the last one taken). */
struct page_transition_bases {
	struct page *page;
	struct css_engine *css;
	struct page_transition_base *items;
	size_t count;
	size_t capacity;
	size_t next;
};

/* The entries being made for a plan (they grow as the items need; error is ENOMEM once room could not be found, and no more are added). */
struct page_transition_build {
	const struct page_transition_cache *cache;
	size_t count;
	size_t capacity;
	struct page_transition_entry *entries;
	int error;
};

/* Frees the entries of a plan. */
static void
page_transition_plan_clear(
	struct page_transition_plan *plan)
{
	free(plan->entries);
	plan->entries = NULL;
	plan->count = 0U;
	plan->used = 0;
}

/* Frees the plans of a page. */
static void
page_transition_cache_release(
	struct page *page)
{
	size_t index;

	if (page->transition_cache == NULL)
		return;
	for (index = 0; index < PAGE_TRANSITION_SLOTS; index++)
		page_transition_plan_clear(&page->transition_cache->plans[index]);
	free(page->transition_cache);
	page->transition_cache = NULL;
}

/* Gives the plans of a page (made on the first use, and emptied when the document is another one); NULL when there is no memory. */
static struct page_transition_cache *
page_transition_cache_of(
	struct page *page)
{
	/* The ones that may be currentcolor are among them: their keys tell the keyword from the color, so a new color starts none of theirs. */
	static const char *const everything[PAGE_TRANSITION_ALL] = {
		"opacity", "transform", "color", "background-color", "visibility", "width", "height", "top", "right", "bottom", "left",
		"margin-top", "margin-right", "margin-bottom", "margin-left", "padding-top", "padding-right", "padding-bottom", "padding-left",
		"min-width", "max-width", "min-height", "max-height", "translate", "scale", "rotate", "font-size", "font-weight", "line-height",
		"letter-spacing", "word-spacing", "text-indent", "border-top-width", "border-right-width", "border-bottom-width", "border-left-width",
		"border-top-left-radius", "border-top-right-radius", "border-bottom-right-radius", "border-bottom-left-radius",
		"outline-width", "outline-offset", "z-index", "row-gap", "column-gap", "grid-template-columns", "grid-template-rows",
		"border-top-color", "border-right-color", "border-bottom-color", "border-left-color", "outline-color", "box-shadow", "text-shadow",
		"filter", "text-decoration-color", "text-emphasis-color",
		"fill", "stroke", "stroke-width", "stroke-miterlimit", "fill-opacity", "stroke-opacity", "stop-color", "stop-opacity",
		"flood-color", "flood-opacity", "lighting-color", "column-count", "flex-grow", "flex-shrink", "flex-basis", "order", "orphans",
		"widows", "shape-margin", "clip", "backdrop-filter", "column-width", "display", "float", "clear", "position", "overflow-x",
		"overflow-y", "overlay", "text-underline-offset", "text-decoration-thickness", "stroke-dashoffset", "tab-size", "font-stretch",
		"aspect-ratio", "border-spacing", "column-rule-width", "vertical-align", "caret-color", "accent-color", "-webkit-text-fill-color",
		"-webkit-text-stroke-color", "column-rule-color", "offset-path", "offset-distance", "offset-rotate", "offset-anchor",
		"offset-position", "clip-path", "shape-outside", "border-image-slice", "border-image-width", "border-image-outset", "font-size-adjust", "contain-intrinsic-width",
		"contain-intrinsic-height", "mask-image"
	};
	struct page_transition_cache *cache;
	const char *name;
	size_t index;
	int property;

	cache = page->transition_cache;
	if (cache == NULL) {
		cache = calloc(1, sizeof(*cache));
		if (cache == NULL)
			return NULL;
		for (index = 0; index < PAGE_TRANSITION_ALL; index++) {
			name = NULL;
			property = bind_computed_property(everything[index], &name);
			if (property < 0)
				continue;
			cache->all_properties[cache->all_count] = property;
			cache->all_names[cache->all_count++] = name;
		}
		for (index = 0; index < CSS_MOTION_SCRIPTS; index++)
			cache->script_properties[index] = bind_computed_property(page_script_names[index], NULL);
		cache->document = page->document;
		page->transition_cache = cache;
	}
	if (cache->document != page->document) {
		for (index = 0; index < PAGE_TRANSITION_SLOTS; index++)
			page_transition_plan_clear(&cache->plans[index]);
		cache->document = page->document;
	}
	return cache;
}

/* Splits a comma-separated list of a transition longhand into its items as ASCII, without the whitespace around them; gives how many. */
static size_t
page_transition_split(
	const struct vm_string *list,
	char items[][PAGE_TRANSITION_NAME])
{
	size_t index;
	size_t current;
	size_t used;
	uint16_t unit;

	if (list == NULL || list->length == 0U)
		return 0U;
	current = 0U;
	used = 0U;
	items[0][0] = '\0';
	for (index = 0; index < list->length; index++) {
		unit = vm_string_at(list, index);
		if (unit == ',') {
			if (current + 1U >= PAGE_TRANSITION_ITEMS)
				return current + 1U;
			current++;
			used = 0U;
			items[current][0] = '\0';
			continue;
		}
		if (unit == ' ' || unit > 0x7eU || used + 1U >= PAGE_TRANSITION_NAME)
			continue;
		items[current][used++] = (char)unit;
		items[current][used] = '\0';
	}
	return current + 1U;
}

/* Reads a time of an item in milliseconds; the fallback when it has none. */
static double
page_transition_time(
	const char *text,
	double fallback)
{
	char *end;
	double value;

	value = strtod(text, &end);
	if (end == text)
		return fallback;
	if (end[0] == 'm' && end[1] == 's')
		return value;
	return value * 1000.0;
}

/*
 * Adds an entry of a property the engine reports.  A property the build already has is not added twice: the later item sets its times
 * (one of no time takes the earlier one out).
 */
static void
page_transition_add_entry(
	struct page_transition_build *build,
	int property,
	const char *name,
	double delay,
	double duration,
	int discrete)
{
	struct page_transition_entry *entry;
	struct page_transition_entry *grown;
	size_t capacity;
	size_t index;

	if (build->error != 0)
		return;
	for (index = 0; index < build->count; index++) {
		if (build->entries[index].property == property)
			break;
	}
	if (duration < 0.0 || duration + delay <= 0.0) {
		if (index < build->count) {
			build->count--;
			memmove(&build->entries[index], &build->entries[index + 1U], (build->count - index) * sizeof(build->entries[0]));
		}
		return;
	}
	if (index < build->count) {
		entry = &build->entries[index];
	} else {
		if (build->count == build->capacity) {
			capacity = build->capacity == 0U ? PAGE_TRANSITION_ENTRIES : build->capacity * 2U;
			grown = realloc(build->entries, capacity * sizeof(*grown));
			if (grown == NULL) {
				build->error = ENOMEM;
				return;
			}
			build->entries = grown;
			build->capacity = capacity;
		}
		entry = &build->entries[build->count++];
		entry->property = property;
		entry->motion = css_motion_channel(name);
		entry->animated = css_animation_property(name);
		entry->name = name;
	}
	entry->discrete = discrete;
	entry->delay = delay;
	entry->duration = duration;
}

/* Adds the entry of a property name (a name the engine does not report has none). */
static void
page_transition_add(
	struct page_transition_build *build,
	const char *name,
	double delay,
	double duration,
	int discrete)
{
	const char *canonical;
	int property;

	canonical = NULL;
	property = bind_computed_property(name, &canonical);
	if (property < 0)
		return;
	page_transition_add_entry(build, property, canonical, delay, duration, discrete);
}

/*
 * The shorthands a transition may name and the longhands each stands for, separated by a space (a longhand the engine does not
 * report has no entry).
 */
static const char *const page_transition_shorthands[][2] = {
	{ "inset", "top right bottom left" },
	{ "margin", "margin-top margin-right margin-bottom margin-left" },
	{ "padding", "padding-top padding-right padding-bottom padding-left" },
	{ "flex", "flex-grow flex-shrink flex-basis" },
	{ "flex-flow", "flex-direction flex-wrap" },
	{ "gap", "row-gap column-gap" },
	{ "grid-gap", "row-gap column-gap" },
	{ "border-color", "border-top-color border-right-color border-bottom-color border-left-color" },
	{ "border-width", "border-top-width border-right-width border-bottom-width border-left-width" },
	{ "border-style", "border-top-style border-right-style border-bottom-style border-left-style" },
	{ "border-top", "border-top-width border-top-style border-top-color" },
	{ "border-right", "border-right-width border-right-style border-right-color" },
	{ "border-bottom", "border-bottom-width border-bottom-style border-bottom-color" },
	{ "border-left", "border-left-width border-left-style border-left-color" },
	{ "border", "border-top-width border-right-width border-bottom-width border-left-width border-top-style border-right-style "
	    "border-bottom-style border-left-style border-top-color border-right-color border-bottom-color border-left-color "
	    "border-image-source border-image-slice border-image-width border-image-outset border-image-repeat" },
	{ "border-image", "border-image-source border-image-slice border-image-width border-image-outset border-image-repeat" },
	{ "border-radius", "border-top-left-radius border-top-right-radius border-bottom-right-radius border-bottom-left-radius" },
	{ "outline", "outline-color outline-style outline-width" },
	{ "background", "background-color background-image background-repeat background-attachment background-position-x "
	    "background-position-y background-size background-origin background-clip" },
	{ "background-position", "background-position-x background-position-y" },
	{ "font", "font-style font-weight font-size line-height font-family font-stretch" },
	{ "offset", "offset-position offset-path offset-distance offset-rotate offset-anchor" },
	{ "column-rule", "column-rule-width column-rule-style column-rule-color" },
	{ "text-decoration", "text-decoration-line text-decoration-style text-decoration-color text-decoration-thickness" },
	{ "text-emphasis", "text-emphasis-style text-emphasis-color" },
	{ "text-wrap", "text-wrap-mode text-wrap-style" },
	{ "white-space", "white-space-collapse text-wrap-mode" },
	{ "-webkit-text-stroke", "-webkit-text-stroke-width -webkit-text-stroke-color" },
	{ "columns", "column-width column-count" },
	{ "overflow", "overflow-x overflow-y" },
	{ "list-style", "list-style-type list-style-position list-style-image" },
	{ "place-content", "align-content justify-content" },
	{ "place-items", "align-items justify-items" },
	{ "place-self", "align-self justify-self" },
	{ "grid-row", "grid-row-start grid-row-end" },
	{ "grid-column", "grid-column-start grid-column-end" },
	{ "grid-area", "grid-row-start grid-column-start grid-row-end grid-column-end" },
	{ "grid-template", "grid-template-columns grid-template-rows grid-template-areas" },
	{ "grid", "grid-template-columns grid-template-rows grid-template-areas grid-auto-flow grid-auto-columns grid-auto-rows" }
};

/* The longhands a shorthand of a transition stands for; NULL when the name is no shorthand. */
static const char *
page_transition_longhands(
	const char *name)
{
	size_t index;

	for (index = 0; index < sizeof(page_transition_shorthands) / sizeof(page_transition_shorthands[0]); index++) {
		if (strcmp(page_transition_shorthands[index][0], name) == 0)
			return page_transition_shorthands[index][1];
	}
	return NULL;
}

/* Whether an item of a transition's property list names a property: all, its own name, or a shorthand that stands for it. */
static int
page_transition_names(
	const char *item,
	const char *name)
{
	const char *list;
	size_t length;

	if (strcmp(item, "all") == 0 || strcmp(item, name) == 0)
		return 1;
	length = strlen(name);
	for (list = page_transition_longhands(item); list != NULL; list = strchr(list, ' ')) {
		if (*list == ' ')
			list++;
		if (strncmp(list, name, length) == 0 && (list[length] == ' ' || list[length] == '\0'))
			return 1;
	}
	return 0;
}

/* Adds the entries of a property name of a transition (all and the shorthands give the ones of the longhands they stand for). */
static void
page_transition_expand(
	struct page_transition_build *build,
	const char *name,
	double delay,
	double duration,
	int discrete)
{
	char longhand[PAGE_TRANSITION_NAME];
	const char *list;
	size_t length;
	size_t index;

	if (name[0] == '\0' || strcmp(name, "none") == 0)
		return;
	if (strcmp(name, "all") == 0) {
		for (index = 0; index < build->cache->all_count; index++)
			page_transition_add_entry(build, build->cache->all_properties[index], build->cache->all_names[index], delay, duration, discrete);
		return;
	}
	list = page_transition_longhands(name);
	if (list == NULL) {
		page_transition_add(build, name, delay, duration, discrete);
		return;
	}
	while (*list != '\0') {
		/* The table's longhands all fit the buffer. */
		length = strcspn(list, " ");
		if (length < sizeof(longhand)) {
			memcpy(longhand, list, length);
			longhand[length] = '\0';
			page_transition_add(build, longhand, delay, duration, discrete);
		}
		list += length;
		if (*list == ' ')
			list++;
	}
}

/*
 * Compares two entries of a plan by their names.  The transitions one change of an element starts go in the order of their property
 * names, by code points, and their events are sent in that order.
 */
static int
page_transition_entry_compare(
	const void *one,
	const void *other)
{
	return strcmp(((const struct page_transition_entry *)one)->name, ((const struct page_transition_entry *)other)->name);
}

/* The flow of a style that the flow-relative names of its transitions name sides by (its writing mode, direction and sideways). */
static int
page_transition_flow(
	const struct css_style *style)
{
	return (style->writing_mode * 2 + style->direction) * 3 + style->writing_sideways;
}

/* Reads the four lists of a style into a plan: the properties with a duration and a delay that make a positive time.  Gives ENOMEM when it cannot keep them. */
static int
page_transition_read(
	const struct page_transition_cache *cache,
	struct page_transition_plan *plan,
	const struct css_style *style)
{
	char properties[PAGE_TRANSITION_ITEMS][PAGE_TRANSITION_NAME];
	char durations[PAGE_TRANSITION_ITEMS][PAGE_TRANSITION_NAME];
	char delays[PAGE_TRANSITION_ITEMS][PAGE_TRANSITION_NAME];
	char behaviors[PAGE_TRANSITION_ITEMS][PAGE_TRANSITION_NAME];
	char physical[CSS_TRANSITION_PHYSICAL][CSS_TRANSITION_NAME];
	const char *names[CSS_TRANSITION_PHYSICAL];
	struct page_transition_build build;
	size_t property_count;
	size_t duration_count;
	size_t delay_count;
	size_t behavior_count;
	size_t count;
	size_t index;
	int discrete;
	int script;
	int name_count;
	int name;
	int named;
	double duration;
	double delay;

	build.cache = cache;
	build.count = 0U;
	build.capacity = 0U;
	build.entries = NULL;
	build.error = 0;
	property_count = page_transition_split(style->transition_property, properties);
	duration_count = page_transition_split(style->transition_duration, durations);
	delay_count = page_transition_split(style->transition_delay, delays);
	behavior_count = page_transition_split(style->transition_behavior, behaviors);
	count = style->transition_property == NULL ? 1U : property_count;
	plan->script_mask = 0;
	for (index = 0; index < count; index++) {
		duration = duration_count == 0U ? 0.0 : page_transition_time(durations[index % duration_count], 0.0);
		delay = delay_count == 0U ? 0.0 : page_transition_time(delays[index % delay_count], 0.0);

		/* The properties the item stands for (an alias and a flow-relative name stand for physical ones). */
		names[0] = style->transition_property == NULL ? "all" : properties[index];
		name_count = css_transition_physical(style, names[0], physical);
		for (name = 0; name < name_count; name++)
			names[name] = physical[name];
		if (name_count == 0)
			name_count = 1;

		/* The properties the prelude moves: the last item that names one decides (one of no time takes it out). */
		for (script = 0; script < CSS_MOTION_SCRIPTS; script++) {
			named = style->transition_property == NULL;
			for (name = 0; name < name_count && !named; name++)
				named = page_transition_names(names[name], page_script_names[script]);
			if (!named)
				continue;
			if (css_motion_channel(page_script_names[script]) >= 0)
				continue;
			if (duration < 0.0 || duration + delay <= 0.0) {
				plan->script_mask &= ~(1 << script);
				continue;
			}
			plan->script_mask |= 1 << script;
			plan->script_span[script] = (delay + duration) / 1000.0;
		}
		if (duration_count == 0U)
			continue;
		discrete = behavior_count != 0U && strcmp(behaviors[index % behavior_count], "allow-discrete") == 0;
		for (name = 0; name < name_count; name++)
			page_transition_expand(&build, names[name], delay, duration, discrete);
	}
	if (build.error != 0 || build.count == 0U) {
		free(build.entries);
		build.entries = NULL;
		build.count = 0U;
	}
	if (build.count > 1U)
		qsort(build.entries, build.count, sizeof(build.entries[0]), page_transition_entry_compare);
	plan->entries = build.entries;
	plan->count = build.count;
	if (build.error != 0)
		return build.error;
	plan->properties = style->transition_property;
	plan->durations = style->transition_duration;
	plan->delays = style->transition_delay;
	plan->behaviors = style->transition_behavior;
	plan->flow = page_transition_flow(style);
	plan->used = 1;
	return 0;
}

/* Mixes the four lists of a style into the slot the search of its plan starts at. */
static size_t
page_transition_slot(
	const struct css_style *style)
{
	uint64_t hash;

	hash = (uint64_t)(uintptr_t)style->transition_property;
	hash = (hash ^ (hash >> 29)) * 0x9e3779b97f4a7c15ULL + (uint64_t)(uintptr_t)style->transition_duration;
	hash = (hash ^ (hash >> 29)) * 0x9e3779b97f4a7c15ULL + (uint64_t)(uintptr_t)style->transition_delay;
	hash = (hash ^ (hash >> 29)) * 0x9e3779b97f4a7c15ULL + (uint64_t)(uintptr_t)style->transition_behavior;
	hash = (hash ^ (hash >> 32)) * 0xbf58476d1ce4e5b9ULL;
	return (size_t)((hash >> 32) % PAGE_TRANSITION_SLOTS);
}

/* Finds the plan of the lists of a style: the one kept, or a new one (it replaces the first of the slots the search tried when none is free).  Gives ENOMEM when it cannot. */
static int
page_transition_plan(
	struct page_transition_cache *cache,
	const struct css_style *style,
	const struct page_transition_plan **found)
{
	struct page_transition_plan *plan;
	struct page_transition_plan *spare;
	size_t base;
	size_t index;

	base = page_transition_slot(style);
	spare = NULL;
	for (index = 0; index < PAGE_TRANSITION_PROBES; index++) {
		plan = &cache->plans[(base + index) % PAGE_TRANSITION_SLOTS];
		if (!plan->used) {
			if (spare == NULL)
				spare = plan;
			continue;
		}
		if (plan->properties == style->transition_property && plan->durations == style->transition_duration &&
		    plan->delays == style->transition_delay && plan->behaviors == style->transition_behavior && plan->flow == page_transition_flow(style)) {
			*found = plan;
			return 0;
		}
	}
	if (spare == NULL) {
		spare = &cache->plans[base];
		page_transition_plan_clear(spare);
	}
	if (page_transition_read(cache, spare, style) != 0)
		return ENOMEM;
	*found = spare;
	return 0;
}

/*
 * Finds the record of a property of an element, or makes it (NULL when it cannot).  The records are made in the order of the entries of
 * the plan, so the one at the place of the entry (hint) is tried first.
 */
static struct dom_transition_record *
page_transition_record(
	struct dom_element *element,
	int property,
	size_t hint,
	int *added)
{
	struct dom_transition_record *grown;
	size_t index;
	size_t capacity;

	*added = 0;
	if (hint < element->transition_count && element->transitions[hint].property == property)
		return &element->transitions[hint];
	for (index = 0; index < element->transition_count; index++) {
		if (element->transitions[index].property == property)
			return &element->transitions[index];
	}
	if (element->transition_count == element->transition_capacity) {
		capacity = element->transition_capacity == 0U ? 8U : element->transition_capacity * 2U;
		grown = realloc(element->transitions, capacity * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		element->transitions = grown;
		element->transition_capacity = capacity;
	}
	*added = 1;
	element->transitions[element->transition_count].property = property;
	element->transitions[element->transition_count].pass = 0U;
	element->transitions[element->transition_count].key = 0.0;
	element->transitions[element->transition_count].born = 0U;
	element->transitions[element->transition_count].smooth = 0U;
	element->transitions[element->transition_count].zoom = 0.0f;
	element->transitions[element->transition_count].animated = 0U;
	return &element->transitions[element->transition_count++];
}

/*
 * Drops the element's own records the pass did not report (the properties that no longer have a transition).  A
 * pseudo-element's stay: one the pass did not reach is stale, which is as if there were none.
 */
static void
page_transition_forget(
	struct dom_element *element,
	uint32_t pass)
{
	size_t index;
	size_t kept;

	kept = 0U;
	for (index = 0; index < element->transition_count; index++) {
		if (element->transitions[index].pass == pass || (element->transitions[index].property >> DOM_TRANSITION_PSEUDO_SHIFT) != 0)
			element->transitions[kept++] = element->transitions[index];
	}
	element->transition_count = kept;
	if (kept == 0U) {
		free(element->transitions);
		element->transitions = NULL;
		element->transition_capacity = 0U;
	}
}

/* How a record of a transition took its key (dom_transition_record.animated). */
enum {
	PAGE_KEY_SHOWN,		/* of the style the layout gave the element */
	PAGE_KEY_BASE,		/* of its style without its @keyframes animations, which cover the value */
	PAGE_KEY_COVERED	/* of the value an @keyframes animation gave (its style without them could not be had) */
};

/*
 * Computes the style an element has without its @keyframes animations, from the style its parent keeps (neither kept nor told to
 * anyone; a running transition does not move it either): the values the animations cover.  Gives 0 when it cannot (the parent keeps
 * no style that is current, or the cascade failed).  Runs where styles are computed (a work lent).
 */
static int
page_transition_base_make(
	struct css_engine *css,
	struct dom_element *element,
	struct css_style *style)
{
	const struct css_style *parent;
	const struct dom_node *up;
	int off;
	int error;

	/* The parent's style, read before the animations are left out (no kept style is given meanwhile). */
	parent = NULL;
	up = dom_flat_parent(&element->node);
	if (up != NULL && up->type == DOM_ELEMENT) {
		parent = css_engine_kept_style(css, (const struct dom_element *)up);
		if (parent == NULL)
			return 0;
	}
	off = css_animation_is_off();
	css_animation_off(1);
	error = css_engine_compute(css, element, parent, style);
	css_animation_off(off);
	return error == 0;
}

/* Computes the bases of a pass's list that are not made yet (a work lent: one lend for all of them). */
static int
page_transition_bases_work(
	void *argument)
{
	struct page_transition_bases *bases;
	size_t index;

	bases = argument;
	for (index = 0; index < bases->count; index++) {
		if (bases->items[index].made == 0)
			bases->items[index].made = page_transition_base_make(bases->css, bases->items[index].element, bases->items[index].style) ? 1 : -1;
	}
	return 0;
}

/* Adds an element to a list of bases to make (0 when there is no room: the report makes its base then). */
static int
page_transition_bases_add(
	struct page_transition_bases *bases,
	struct dom_element *element)
{
	struct page_transition_base *grown;
	struct css_style *style;
	size_t capacity;

	if (bases->count == bases->capacity) {
		capacity = bases->capacity == 0U ? 8U : bases->capacity * 2U;
		grown = realloc(bases->items, capacity * sizeof(*grown));
		if (grown == NULL)
			return 0;
		bases->items = grown;
		bases->capacity = capacity;
	}
	style = malloc(sizeof(*style));
	if (style == NULL)
		return 0;
	bases->items[bases->count].element = element;
	bases->items[bases->count].style = style;
	bases->items[bases->count].made = 0;
	bases->count++;
	return 1;
}

/* Frees a list of bases. */
static void
page_transition_bases_clear(
	struct page_transition_bases *bases)
{
	size_t index;

	for (index = 0; index < bases->count; index++)
		free(bases->items[index].style);
	free(bases->items);
	bases->items = NULL;
	bases->count = 0U;
	bases->capacity = 0U;
	bases->next = 0U;
}

/*
 * Gives the base of an element from the pass's list, with *based 1 (made) or -1 (it could not be): the list is in the order of the walk,
 * so it is looked for from the place after the last one given.  *based is 0, and NULL given, when the list does not have it.
 */
static const struct css_style *
page_transition_bases_take(
	struct page_transition_bases *bases,
	const struct dom_element *element,
	int *based)
{
	size_t index;

	*based = 0;
	if (bases == NULL)
		return NULL;
	for (index = bases->next; index < bases->count; index++) {
		if (bases->items[index].element != element)
			continue;
		bases->next = index + 1U;
		*based = bases->items[index].made;
		return *based > 0 ? bases->items[index].style : NULL;
	}
	return NULL;
}

/* Whether the style of an element changed since the pass before (a pass's number) only as animations and transitions moved (its own or its parents'). */
static int
page_transition_ticked(
	const struct dom_element *element,
	uint32_t number)
{
	return element->transition_ticked + 1U == number && element->transition_touched + 1U != number;
}

/*
 * Whether the record of a property holds the base the element still has (for a value an animation still covers): the record of the
 * pass before took the base, and the element's style changed since then only as the animations moved (page_transition_ticked).
 */
static int
page_transition_base_held(
	const struct dom_transition_record *record,
	uint32_t number,
	int ticked)
{
	return ticked && record->animated == PAGE_KEY_BASE && record->pass + 1U == number;
}

/*
 * Whether the report of an element's transition needs its base (by its style's bits of the properties its @keyframes animations
 * declare, css_engine_animated_properties's): a property of the transition that an animation covers now (unless its record holds its
 * base, page_transition_base_held), or that one of the style declares and whose record keeps its base.
 */
static int
page_transition_base_wanted(
	const struct dom_element *element,
	const struct css_style *given,
	const struct page_transition_plan *plan,
	const unsigned char animated[CSS_STYLE_HELD_BYTES],
	const unsigned char declared[CSS_STYLE_HELD_BYTES],
	uint32_t number)
{
	const struct page_transition_entry *entry;
	const struct dom_transition_record *record;
	size_t index;
	size_t at;
	int ticked;
	int moving;
	int bit;

	ticked = page_transition_ticked(element, number);
	for (index = 0; index < plan->count; index++) {
		entry = &plan->entries[index];
		bit = css_style_animation_key(given, entry->animated);
		if (bit < 0 || (declared[bit / 8] & (1U << (bit % 8))) == 0)
			continue;
		moving = (animated[bit / 8] & (1U << (bit % 8))) != 0;
		record = NULL;
		if (index < element->transition_count && element->transitions[index].property == entry->property)
			record = &element->transitions[index];
		for (at = 0; at < element->transition_count && record == NULL; at++) {
			if (element->transitions[at].property == entry->property)
				record = &element->transitions[at];
		}
		if (moving ? record == NULL || !page_transition_base_held(record, number, ticked) : record != NULL && record->animated == PAGE_KEY_BASE)
			return 1;
	}
	return 0;
}

/*
 * Lists the elements whose boxes the walk of the transitions reports with a base wanted (page_transition_base_wanted), in the walk's
 * order, so that their bases are made in one lend before it (the walk calls the prelude between them).  The elements of display:
 * contents, and any the list has no room for, make their bases as they are reported.
 */
static void
page_transition_bases_collect(
	struct page_transition_pass *pass,
	const struct layout_box *box,
	int depth)
{
	const struct page_transition_plan *plan;
	const struct layout_box *child;
	const struct css_style *given;
	struct dom_element *element;
	unsigned char animated[CSS_STYLE_HELD_BYTES];
	unsigned char declared[CSS_STYLE_HELD_BYTES];

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (child = box; child != NULL; child = child->next) {
		/* Passes by a box with no transition in it or below it. */
		if ((child->within & PAGE_WALK_MOTIONS) == 0U)
			continue;

		if (child->node != NULL && child->node->type == DOM_ELEMENT && !child->vt_tree && child->continuation == 0 && child->split_of == NULL &&
		    child->style->transition_duration != NULL && css_style_animates(child->style)) {
			element = (struct dom_element *)child->node;
			given = child->split_style != NULL ? child->split_style : child->style;
			memset(animated, 0, sizeof(animated));
			memset(declared, 0, sizeof(declared));
			if (page_transition_plan(pass->cache, child->style, &plan) == 0 &&
			    css_engine_animated_properties(pass->scope->css, element, given, animated, declared) &&
			    page_transition_base_wanted(element, given, plan, animated, declared, pass->number) && !page_transition_bases_add(pass->bases, element))
				return;
		}
		page_transition_bases_collect(pass, child->first_child, depth + 1);
	}
}

/*
 * Finds the keys the pass keeps of a style with the same values, or begins them in the place of the oldest ones; NULL when there is no
 * memory.  Styles are the same when their bytes are: what they point to does not change within a pass.  The keys the caller uses
 * besides (in_use, NULL for none) stay.
 */
static struct page_transition_keyed *
page_transition_keyed_find(
	struct page_transition_pass *pass,
	const struct css_style *style,
	const struct page_transition_keyed *in_use)
{
	struct page_transition_keyed *keyed;
	size_t index;

	/* Made by the first report that asks. */
	if (pass->keyed == NULL)
		pass->keyed = calloc(PAGE_TRANSITION_KEYED, sizeof(*pass->keyed));
	if (pass->keyed == NULL)
		return NULL;

	/* A style seen lately. */
	for (index = 0; index < PAGE_TRANSITION_KEYED && pass->keyed[index].used; index++) {
		if (memcmp(&pass->keyed[index].style, style, sizeof(*style)) == 0)
			return &pass->keyed[index];
	}

	/* A new one, with no key yet; the place after the oldest when the caller uses that one. */
	if (&pass->keyed[pass->keyed_next] == in_use)
		pass->keyed_next = (pass->keyed_next + 1U) % PAGE_TRANSITION_KEYED;
	keyed = &pass->keyed[pass->keyed_next];
	pass->keyed_next = (pass->keyed_next + 1U) % PAGE_TRANSITION_KEYED;
	memcpy(&keyed->style, style, sizeof(*style));
	memset(keyed->property, 0, sizeof(keyed->property));
	keyed->used = 1;
	return keyed;
}

/* Gives the key and the kind of the value of a property (the plan's entry at index) in a style, from its kept keys (NULL: none); 0 when it has none. */
static int
page_transition_key(
	struct page_transition_keyed *keyed,
	const struct css_style *style,
	size_t index,
	int property,
	double *key,
	uint32_t *smooth)
{
	/* The kept one. */
	if (keyed != NULL && index < PAGE_TRANSITION_ALL && keyed->property[index] == property + 1) {
		*key = keyed->key[index];
		*smooth = keyed->smooth[index];
		return 1;
	}

	/* Worked out, and kept. */
	if (!bind_computed_key(style, property, key))
		return 0;
	*smooth = bind_computed_smooth(style, property);
	if (keyed != NULL && index < PAGE_TRANSITION_ALL) {
		keyed->property[index] = property + 1;
		keyed->key[index] = *key;
		keyed->smooth[index] = *smooth;
	}
	return 1;
}

/*
 * Reports the properties of one element's transition (with the style its box was given, or the element's own when it has no box): a
 * property that was reported by the pass before and has another value now starts its events; the others are only remembered.  Gives the
 * status of the prelude's call, or ENOMEM when a record cannot be kept.
 */
static int
page_transition_report(
	struct page_transition_pass *pass,
	struct dom_element *element,
	const struct css_style *given,
	const struct page_transition_plan *plan)
{
	const struct page_transition_entry *entry;
	struct dom_transition_record *record;
	struct page_transition_keyed *given_keys;
	struct page_transition_keyed *cascaded_keys;
	const struct css_style *cascaded;
	struct css_style unmoved;
	const struct css_style *style;
	const struct css_style *compared;
	const struct css_style *taken;
	const struct css_style *base;
	struct page_transition_bases one;
	double shorten;
	unsigned char animated[CSS_STYLE_HELD_BYTES];
	unsigned char declared[CSS_STYLE_HELD_BYTES];
	size_t index;
	double key;
	double base_key;
	double compared_key;
	double taken_key;
	uint32_t smooth;
	uint32_t style_smooth;
	uint32_t how;
	int ticked;
	int animating;
	int moving;
	int covered;
	int based;
	int shown;
	int have_base;
	int added;
	int changed;
	int started;
	int status;
	int bit;

	/* A value a running transition moves is the cascade's here: the transition's own frames are no change. */
	cascaded = NULL;
	cascaded_keys = NULL;
	given_keys = page_transition_keyed_find(pass, given, NULL);

	/*
	 * So are the frames of an @keyframes animation, which cover the value they give: the value without them (the base) is the one
	 * compared, made only for an element whose animations declare a property of its transition (once, when one needs it).
	 */
	memset(animated, 0, sizeof(animated));
	memset(declared, 0, sizeof(declared));
	animating = css_engine_animated_properties(pass->scope->css, element, given, animated, declared);
	base = NULL;
	based = 0;
	memset(&one, 0, sizeof(one));
	status = 0;

	/* The style changed since the pass before only as the animations moved: no value changed for a transition. */
	ticked = page_transition_ticked(element, pass->number);
	for (index = 0; index < plan->count; index++) {
		entry = &plan->entries[index];
		if (entry->motion >= 0 && cascaded == NULL) {
			cascaded = css_motions_cascade_style(pass->scope->motions, element, given, &unmoved) ? &unmoved : given;
			cascaded_keys = cascaded == given ? given_keys : page_transition_keyed_find(pass, cascaded, given_keys);
		}
		style = entry->motion >= 0 ? cascaded : given;
		if (!page_transition_key(entry->motion >= 0 ? cascaded_keys : given_keys, style, index, entry->property, &key, &style_smooth))
			continue;
		record = page_transition_record(element, entry->property, index, &added);
		if (record == NULL) {
			status = ENOMEM;
			break;
		}
		if (record->pass == pass->number)
			continue;

		/*
		 * Whether an animation covers the value now, and whether one of the style declares it (one that covered it at the pass before
		 * and ended by its time, or has not begun); the base of such a value, when it is had.
		 */
		bit = animating ? css_style_animation_key(given, entry->animated) : -1;
		moving = bit >= 0 && (animated[bit / 8] & (1U << (bit % 8))) != 0;
		covered = bit >= 0 && (declared[bit / 8] & (1U << (bit % 8))) != 0;

		/* The base of a value an animation still covers is the one its record holds, when nothing but the animations moved since. */
		if (moving && !added && page_transition_base_held(record, pass->number, ticked)) {
			record->pass = pass->number;
			continue;
		}
		if (based == 0 && (moving || (covered && record->animated == PAGE_KEY_BASE))) {
			base = page_transition_bases_take(pass->bases, element, &based);
			if (based == 0) {
				/* One the list did not have, made in a lend of its own. */
				one.page = pass->scope->page;
				one.css = pass->scope->css;
				based = -1;
				if (page_transition_bases_add(&one, element) && page_lend(one.page, page_transition_bases_work, &one) == 0 && one.items[0].made > 0) {
					base = one.items[0].style;
					based = 1;
				}
			}
		}
		have_base = (moving || covered) && based > 0 && bind_computed_key(base, entry->property, &base_key);

		/*
		 * The record is written before the call: the prelude's code runs in it.  A record made here marks that the element had none
		 * since the pass before (it went out of the document and came back): a transition still running from before is stopped.  So
		 * does a change between values that cannot be moved (auto and a length, two keywords, values of two kinds), which starts none
		 * unless the transition allows the discrete values.  A key taken under another zoom of the document (its device pixels for a
		 * CSS pixel changed) is only taken again: the lengths were scaled, not changed, and start no transition.
		 *
		 * A value an animation covers starts none (its frames, and a change of its base under it); the record keeps the base then,
		 * so that the value after the animation ended by its time is compared with the base before.  Until the value the layout gave
		 * is the base again, the base is what is compared and kept, and a change of it starts none: the value before was the
		 * animation's, which the motions start no transition from either.  An animation that went from the style (a change of the
		 * style) ends as a change of the base at that time does: they start none, nor does a value whose base was not had.
		 */
		compared = style;
		compared_key = key;
		taken = style;
		taken_key = key;
		how = PAGE_KEY_SHOWN;
		shown = 0;
		if (moving) {
			changed = 0;
			if (have_base) {
				taken = base;
				taken_key = base_key;
				how = PAGE_KEY_BASE;
			} else {
				how = PAGE_KEY_COVERED;
			}
		} else if (record->animated == PAGE_KEY_BASE && have_base) {
			compared = base;
			compared_key = base_key;
			changed = 0;
			if (key != base_key) {
				taken = base;
				taken_key = base_key;
				how = PAGE_KEY_BASE;
			}
		} else {
			changed = record->animated == PAGE_KEY_SHOWN;
			shown = 1;
		}
		smooth = compared == style ? style_smooth : bind_computed_smooth(compared, entry->property);
		changed = changed && !added && !ticked && record->pass + 1U == pass->number && record->key != compared_key &&
		    record->zoom == compared->zoom_base;
		if (changed && !entry->discrete && !bind_computed_smooth_between(entry->property, record->smooth, smooth))
			record->born = pass->number;

		/*
		 * A value the motions move starts its events only when they started its transition: they start it from the value shown now,
		 * which (while one runs) can hold items the value before lacks, so that the new one cannot be reached from it, or can be
		 * the new one already.  The value jumps (or stays) then, and the transition that ran is cancelled.
		 */
		if (changed && shown && entry->motion >= 0 && pass->scope->motions != NULL &&
		    !css_motions_channel_runs(pass->scope->motions, element, CSS_PSEUDO_ELEMENT_NONE, entry->motion))
			record->born = pass->number;

		/*
		 * A value with no record from the previous layout whose transition the motions run: the element's style was computed
		 * before any layout showed it (a script read it, or @starting-style began when it appeared), the motions started the
		 * transition from that style, and its events start as the change's would.
		 */
		started = (added || record->pass + 1U != pass->number) && entry->motion >= 0 && !moving &&
		    css_motions_channel_runs(pass->scope->motions, element, CSS_PSEUDO_ELEMENT_NONE, entry->motion);
		record->key = taken_key;
		record->smooth = taken == compared ? smooth : bind_computed_smooth(taken, entry->property);
		record->zoom = taken->zoom_base;
		record->pass = pass->number;
		record->animated = how;
		if (added && !started)
			record->born = pass->number;
		if ((!changed && !started) || record->born == pass->number)
			continue;

		/* One that goes back takes a part of the time, and of a delay that begins it part of the way. */
		shorten = css_motions_channel_shorten(pass->scope->motions, element, CSS_PSEUDO_ELEMENT_NONE, entry->motion);
		status = bind_transition_start(pass->scope->window, element, entry->name, entry->property,
		    entry->delay < 0.0 ? entry->delay * shorten : entry->delay, entry->duration * shorten,
		    css_motions_channel_serial(pass->scope->motions, element, CSS_PSEUDO_ELEMENT_NONE, entry->motion));
		if (status != 0)
			break;
	}
	page_transition_bases_clear(&one);
	if (status != 0)
		return status;
	page_transition_forget(element, pass->number);
	return 0;
}

/*
 * Reports the transitions of an element's ::before or ::after (its box's style gave the plan): one starts its events when
 * the motions started a run of it since the pass before, and one whose run went is cancelled or ends.  No value is
 * compared: a new run is the change.  Gives the status of the prelude's call, or ENOMEM when a record cannot be kept.
 */
static int
page_transition_pseudo_report(
	struct page_transition_pass *pass,
	struct dom_element *element,
	int pseudo,
	const struct page_transition_plan *plan)
{
	const struct page_transition_entry *entry;
	struct dom_transition_record *record;
	struct css_motions *motions;
	double shorten;
	uint32_t serial;
	uint32_t before;
	size_t index;
	int number;
	int added;
	int status;

	motions = pass->scope->motions;
	for (index = 0; index < plan->count; index++) {
		entry = &plan->entries[index];
		if (entry->motion < 0)
			continue;
		serial = css_motions_channel_serial(motions, element, pseudo, entry->motion);
		number = entry->property | (pseudo << DOM_TRANSITION_PSEUDO_SHIFT);
		record = page_transition_record(element, number, index, &added);
		if (record == NULL)
			return ENOMEM;
		if (record->pass == pass->number)
			continue;

		/* The run the pass before saw; none when it did not report the property. */
		before = added || record->pass + 1U != pass->number ? 0U : (uint32_t)record->key;

		/* The record is written before the call: the prelude's code runs in it. */
		record->pass = pass->number;
		record->key = (double)serial;
		if (serial == 0U && before != 0U)
			record->born = pass->number;
		if (serial == 0U || serial == before)
			continue;

		/* A new run: its events start, with the delay and the duration the element's would have. */
		shorten = css_motions_channel_shorten(motions, element, pseudo, entry->motion);
		status = bind_transition_start(pass->scope->window, element, entry->name, number,
		    entry->delay < 0.0 ? entry->delay * shorten : entry->delay, entry->duration * shorten, serial);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Whether a property the prelude moves (its number in page_script_names) has the same value in two styles for sure (fields or shared lists the same). */
static int
page_script_same(
	const struct css_style *before,
	const struct css_style *after,
	int index)
{
	switch (index) {
	case 0:
		return before->backdrop_filters == after->backdrop_filters && before->backdrop_filter_count == after->backdrop_filter_count;
	case 1:
		return before->background_color == after->background_color;
	case 2:
		return before->color == after->color;
	case 3:
		return before->anchor_names == after->anchor_names;
	case 4:
		return before->position_anchor == after->position_anchor && before->position_anchor_kind == after->position_anchor_kind;
	case 5:
		return before->position_area == after->position_area;
	case 6:
		return before->position_try == after->position_try;
	case 7:
		return before->position_try_order == after->position_try_order;
	default:
		return 0;
	}
}

/*
 * The style of an element changes: the properties the prelude moves that have a transition in the new style and a different value from
 * the old one are noted in the page's motions with the old value, so that the prelude starts their transitions from it at the time of
 * the change (as the style engine does its own), whenever the script reads them.  The properties the new style has no transition for
 * end the transitions that run.  Not for an element that has no box before or after (display: none), nor for a color an animation of
 * the engine may give values (its frames are no change).  Runs no script.
 */
static void
page_script_changes(
	const struct page_motion_scope *scope,
	struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after)
{
	const struct page_transition_plan *plan;
	struct page_transition_cache *cache;
	struct wb_units units;
	double from;
	double to;
	int zoomed;
	int animated;
	int property;
	int index;

	if (scope->motions == NULL)
		return;
	if (after->transition_duration == NULL && after->transition_delay == NULL && before->transition_duration == NULL && before->transition_delay == NULL)
		return;
	cache = page_transition_cache_of(scope->page);
	if (cache == NULL || page_transition_plan(cache, after, &plan) != 0)
		return;
	css_motions_script_cancel(scope->motions, element, ~plan->script_mask & ((1 << CSS_MOTION_SCRIPTS) - 1));
	if (plan->script_mask == 0 || before->display == CSS_DISPLAY_NONE || after->display == CSS_DISPLAY_NONE)
		return;

	/*
	 * A new zoom of the document (its device pixels for a CSS pixel) scales the lengths: their text, of CSS pixels to six digits,
	 * may round otherwise under it, which is no change, so only the colors are compared then.  A length the same restyle changed
	 * (a media query of the resolution) takes the new value at once.
	 */
	zoomed = before->zoom_base != after->zoom_base;
	animated = before->animation_name != NULL || before->animation_more != NULL || after->animation_name != NULL || after->animation_more != NULL;
	for (index = 0; index < CSS_MOTION_SCRIPTS; index++) {
		property = cache->script_properties[index];
		if ((plan->script_mask & (1 << index)) == 0 || property < 0 || (animated && (PAGE_SCRIPT_COLORS & (1 << index)) != 0))
			continue;
		if (zoomed && (PAGE_SCRIPT_COLORS & (1 << index)) == 0)
			continue;
		if (page_script_same(before, after, index))
			continue;
		if (!bind_computed_key(before, property, &from) || !bind_computed_key(after, property, &to) || from == to)
			continue;
		wb_units_init(&units);
		if (bind_computed_style_text(before, property, &units))
			(void)css_motions_script_change(scope->motions, element, index, units.data, units.length, plan->script_span[index]);
		wb_units_release(&units);
	}
}

/*
 * When a change of style takes a displayed element out of the flow or back into it, the page itself moved what is around it: the next
 * layout does not hold the place of what the nearest scroller around the element shows (css-scroll-anchoring, the suppression
 * triggers).  An inline element is none of them, as elsewhere on the web.
 */
static void
page_restyle_flow(
	const struct page_motion_scope *scope,
	const struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after)
{
	const struct css_style *style;
	const struct css_style *flowed;
	const struct dom_node *node;
	struct dom_document *document;
	size_t index;
	int was;
	int is;

	/* Out of the flow or into it, of an element with a box before and after. */
	was = before->position == CSS_POSITION_ABSOLUTE || before->position == CSS_POSITION_FIXED;
	is = after->position == CSS_POSITION_ABSOLUTE || after->position == CSS_POSITION_FIXED;
	flowed = was ? after : before;
	if (was == is || before->display == CSS_DISPLAY_NONE || after->display == CSS_DISPLAY_NONE || flowed->display == CSS_DISPLAY_INLINE)
		return;

	/* The nearest scroller around it, whose note of what it shows goes; one that is not scrolled has none. */
	document = element->node.document;
	for (node = dom_flat_parent(&element->node); node != NULL; node = dom_flat_parent(node)) {
		for (index = 0; index < document->scroll_anchor_count; index++) {
			if (document->scroll_anchors[index].scroller == node) {
				document->scroll_anchors[index] = document->scroll_anchors[--document->scroll_anchor_count];
				return;
			}
		}

		/* The overflow of the root and of the body is the viewport's. */
		if (node->type != DOM_ELEMENT || node->parent == &document->node || (node->parent != NULL && node->parent->parent == &document->node))
			continue;
		style = scope->css != NULL ? css_engine_kept_style(scope->css, (const struct dom_element *)node) : NULL;
		if (style != NULL && style->overflow_y != CSS_OVERFLOW_VISIBLE && style->overflow_y != CSS_OVERFLOW_CLIP)
			return;
	}

	/* The viewport of the page. */
	document->scroll_anchor_off = 1;
}

/*
 * The style of an element changes (told by the engine, with the style it kept and the one that takes its place): the properties that
 * have a transition in the new style and a different value from the old one are recorded with the old value as the last pass's, so
 * that the next pass starts their events.  Only an element the last layout showed is looked at (it had a box, or it is of display:
 * contents above one; an element that was shown before and not by it has no value to change from), or one no layout has shown yet
 * (its style was computed for a script, before any layout or since it came into the document: the value to change from is that
 * style's, as the motions take it), and a property the last layout already reported keeps that report; nothing is recorded while
 * the boxes are walked to tell the transitions (the walk writes the records of its pass then).  Runs no script.
 */
static void
page_restyle_note(
	const struct page_motion_scope *scope,
	struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after,
	int ticked)
{
	const struct page_transition_plan *plan;
	const struct page_transition_entry *entry;
	struct dom_transition_record *record;
	struct page_transition_cache *cache;
	size_t index;
	uint32_t pass;
	double from;
	double to;
	int zoomed;
	int moved;
	int added;
	int gated;
	int shown;
	int begun;

	/* A change the animations alone made (their own or inherited) starts no transition. */
	if (scope->window != NULL) {
		if (ticked)
			element->transition_ticked = scope->window->transition_pass;
		else
			element->transition_touched = scope->window->transition_pass;
	}
	if (ticked)
		return;
	page_restyle_flow(scope, element, before, after);
	page_script_changes(scope, element, before, after);
	if (after->transition_duration == NULL)
		return;
	if (scope->window == NULL || !bind_transition_enabled(scope->window))
		return;
	pass = scope->window->transition_pass;

	/* Skips recording while the layout pass itself is synchronizing transition records. */
	if (*scope->syncing)
		return;

	/* Elements not shown by the previous layout pass only record properties whose motions already began a pending run. */
	gated = 0;
	if (element->transition_box_pass != pass && element->transition_box_pass != 0U) {
		/* The walks pass by boxes with nothing for them and mark no element there: one the styles still give a box is shown. */
		shown = page_element_boxed(scope->styles, element);
		if (!shown)
			gated = 1;
	}
	if (gated) {
		begun = css_motions_begun(scope->motions, element);
		if (!begun)
			return;
	}
	if (before->display == CSS_DISPLAY_NONE || after->display == CSS_DISPLAY_NONE)
		return;

	/*
	 * A new zoom of the document (its device pixels for a CSS pixel) scales every length, which is no change: the key of a length
	 * the motions move is of device pixels then, and only the motions (which scale what they kept) tell whether its value changed
	 * too (a media query of the resolution).  The key of another length is of its text, of CSS pixels to six digits, which may
	 * round otherwise under the new zoom: only the keys that no zoom changes (a color, an opacity, a visibility) are compared
	 * then, and a length the motions do not move that the same restyle changed takes the new value at once.  A record of a change
	 * is of the new zoom, so that the next pass compares its key; a key of the old zoom that nothing changed is only taken again
	 * there.
	 */
	zoomed = before->zoom_base != after->zoom_base;
	cache = page_transition_cache_of(scope->page);
	if (cache == NULL || page_transition_plan(cache, after, &plan) != 0)
		return;
	for (index = 0; index < plan->count; index++) {
		entry = &plan->entries[index];

		/* Properties outside the motion table keep the previous layout-pass gate. */
		if (gated && entry->motion < 0)
			continue;

		/* A value a running transition moves changed when the cascade's did (the styles have the transition's frames). */
		moved = entry->motion >= 0 ? css_motions_moved(scope->motions, element, entry->motion) : -1;
		if (moved == 0 || !bind_computed_key(before, entry->property, &from))
			continue;
		if (zoomed && moved < 0 && (entry->motion >= 0 || !bind_computed_zoomless(entry->property)))
			continue;
		if (moved < 0 && (!bind_computed_key(after, entry->property, &to) || from == to))
			continue;
		record = page_transition_record(element, entry->property, index, &added);
		if (record == NULL)
			return;
		if (added && element->transition_count == 1U)
			*scope->whole = 1;
		if (!added && record->pass == pass) {
			record->zoom = after->zoom_base;
			continue;
		}
		record->key = from;
		record->smooth = bind_computed_smooth(before, entry->property);
		record->zoom = after->zoom_base;
		record->pass = pass;
	}
}

/* The page engine's restyling hook (css_engine_set_restyling). */
static void
page_style_restyling(
	void *context,
	struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after,
	int ticked)
{
	struct page_motion_scope scope;
	struct page *page;
	int timed;

	/* A change of an element that has a transition or an animation is one only a layout can tell the events of. */
	page = context;
	page->restyling_last = element;
	if (!ticked)
		page->motions_told = 0;
	if (!ticked && !page->timed_changes) {
		timed = page_style_timed(page, element, before);
		if (!timed)
			timed = page_style_timed(page, element, after);
		if (timed)
			page->timed_changes = 1;
	}

	page_motion_scope_of(context, &scope);
	page_restyle_note(&scope, element, before, after, ticked);
}

/*
 * Reports the transitions of the elements of display: contents above a node that has a box: they have none of their own (their children's
 * boxes go to their parent's), and are shown when their children are.  Each is marked as the walk marks an element it found a box for, so
 * it is reported once; the climb ends at an element the pass marked, or at one that is not of display: contents.  Stops at a status the
 * prelude's call gave.
 */
static int
page_transitions_contents(
	struct page_transition_pass *pass,
	const struct dom_node *node)
{
	const struct page_transition_plan *plan;
	const struct css_style *kept;
	struct dom_element *element;
	struct dom_node *up;
	int depth;
	int status;

	up = node->parent;
	for (depth = 0; depth <= LAYOUT_DEPTH_MAX && up != NULL && up->type == DOM_ELEMENT; depth++) {
		element = (struct dom_element *)up;
		if (element->transition_box_pass == pass->number)
			return 0;
		kept = css_engine_kept_style(pass->scope->css, element);
		if (kept == NULL || kept->display != CSS_DISPLAY_CONTENTS)
			return 0;
		element->transition_box_pass = pass->number;
		if (kept->transition_duration != NULL || element->transition_count != 0U)
			pass->contents_found = 1;
		if (kept->transition_duration != NULL) {
			status = page_transition_plan(pass->cache, kept, &plan);
			if (status == 0)
				status = page_transition_report(pass, element, kept, plan);
			if (status != 0)
				return status;
		} else if (element->transition_count != 0U) {
			page_transition_forget(element, pass->number);
		}
		up = up->parent;
	}
	return 0;
}

/*
 * Reports the transitions of the elements inside an svg that has a box (they have none: the svg's box draws them), with the styles the
 * engine keeps, as the walk reports a box's: each is marked as shown by the pass, but not one of display: none nor any below it.  A
 * foreignObject has a box of its own, which the walk reports.  Stops at a status the prelude's call gave.
 */
static int
page_transitions_svg(
	struct page_transition_pass *pass,
	const struct dom_element *svg,
	int depth)
{
	const struct page_transition_plan *plan;
	const struct css_style *kept;
	struct dom_element *element;
	struct dom_node *node;
	int status;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (node = svg->node.first_child; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (element->ns != DOM_NS_SVG || element->tag == DOM_TAG_FOREIGNOBJECT)
			continue;
		kept = css_engine_kept_style(pass->scope->css, element);
		if (kept == NULL || kept->display == CSS_DISPLAY_NONE)
			continue;
		element->transition_box_pass = pass->number;
		if (kept->transition_duration != NULL || element->transition_count != 0U)
			pass->contents_found = 1;
		if (kept->transition_duration != NULL) {
			status = page_transition_plan(pass->cache, kept, &plan);
			if (status == 0)
				status = page_transition_report(pass, element, kept, plan);
			if (status != 0)
				return status;
		} else if (element->transition_count != 0U) {
			page_transition_forget(element, pass->number);
		}
		status = page_transitions_svg(pass, element, depth + 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/*
 * Reports the boxes that have a transition (a duration and a delay that make a positive time) to the prelude, which starts the events of
 * a property whose value changed, and the elements of display: contents above them and inside an svg.  Stops at a status the prelude's
 * call gave (the page ended, or no memory).
 */
static int
page_transitions_walk(
	struct page_transition_pass *pass,
	const struct layout_box *box,
	int depth)
{
	const struct page_transition_plan *plan;
	const struct layout_box *child;
	struct dom_element *element;
	int status;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box; child != NULL; child = child->next) {
		/* Passes by a box with nothing for the walk in it or below it. */
		if ((child->within & PAGE_WALK_MOTIONS) == 0U)
			continue;

		/* Counts the box the walk looks at. */
		wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);

		if (child->node != NULL && !child->vt_tree && child->continuation == 0 && child->split_of == NULL) {
			status = page_transitions_contents(pass, child->node);
			if (status != 0)
				return status;
		}
		if (child->node != NULL && child->node->type == DOM_ELEMENT && !child->vt_tree && child->continuation == 0 && child->split_of == NULL) {
			element = (struct dom_element *)child->node;
			element->transition_box_pass = pass->number;
			if (child->style->transition_duration != NULL) {
				/* A box cut around its blocks changes as its style was given. */
				status = page_transition_plan(pass->cache, child->style, &plan);
				if (status == 0)
					status = page_transition_report(pass, element, child->split_style != NULL ? child->split_style : child->style, plan);
				if (status != 0)
					return status;
			} else if (element->transition_count != 0U) {
				/* Another box of the element may have reported in this pass. */
				page_transition_forget(element, pass->number);
			}
			if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG) {
				status = page_transitions_svg(pass, element, depth + 1);
				if (status != 0)
					return status;
			}
		}

		/* A ::before's or ::after's transitions are its element's. */
		if (child->node == NULL && child->style->transition_duration != NULL) {
			element = page_box_pseudo_owner(child);
			if (element != NULL) {
				status = page_transition_plan(pass->cache, child->style, &plan);
				if (status == 0)
					status = page_transition_pseudo_report(pass, element, child->pseudo, plan);
				if (status != 0)
					return status;
			}
		}
		status = page_transitions_walk(pass, child->first_child, depth + 1);
		if (status != 0)
			return status;
	}
	return 0;
}

/*
 * Whether an element is shown by the layout the transition pass walked (the pass is the context): it had a box in the walk, or it is of
 * display: contents (no box of its own, its children's boxes go to its parent's) or an element inside an svg (the svg's box draws it)
 * and the element above it is shown.  An element above
 * that has a shadow tree, or a parent that is not an element, gives no answer the walk can tell.  The walk passes by boxes with
 * nothing for it, so an element it did not mark that an earlier walk marked is shown when its styles still give it a box.
 */
static int
page_motion_shown(
	void *context,
	const struct dom_element *element)
{
	const struct page_transition_pass *pass;
	const struct dom_element *asked;
	const struct css_style *kept;
	const struct dom_node *up;
	int boxed;
	int depth;

	pass = context;
	asked = element;
	for (depth = 0; depth <= LAYOUT_DEPTH_MAX; depth++) {
		if (element->transition_box_pass == pass->number)
			return 1;
		kept = css_engine_kept_style(pass->scope->css, element);
		up = element->node.parent;
		if (kept == NULL || up == NULL || up->type != DOM_ELEMENT || ((const struct dom_element *)up)->shadow_root != NULL)
			break;

		/* An element inside an svg has no box (the svg's box draws it): it is shown when the svg is, but not one of display: none. */
		if (kept->display != CSS_DISPLAY_CONTENTS &&
		    (element->ns != DOM_NS_SVG || ((const struct dom_element *)up)->ns != DOM_NS_SVG || kept->display == CSS_DISPLAY_NONE))
			break;
		element = (const struct dom_element *)up;
	}

	/* An element a walk marked before, in a part the walk passed by now. */
	if (asked->transition_box_pass == 0U)
		return 0;
	kept = css_engine_kept_style(pass->scope->css, asked);
	if (kept == NULL || kept->display == CSS_DISPLAY_NONE)
		return 0;
	boxed = page_element_boxed(pass->scope->css, asked);
	return boxed;
}

/*
 * Tells whether the styles give an element a box: no element above it in the
 * flat tree is of display: none, has no boxes for its children or skips them,
 * or is a closed details whose content it is (the walk that computes the
 * styles goes down by the same rules).  The element's own display is the
 * caller's to judge.
 */
static int
page_element_boxed(
	struct css_engine *css,
	const struct dom_element *element)
{
	const struct css_style *above;
	const struct css_style *grand_style;
	const struct dom_node *node;
	const struct dom_node *child;
	struct dom_element *parent;
	struct dom_node *up;
	struct dom_node *grand;
	int childless;
	int contents;
	int closed;
	int skips;
	int summary;
	int depth;
	int error;

	/* Up the flat tree to the document. */
	if (css == NULL)
		return 1;
	node = &element->node;
	for (depth = 0; depth <= LAYOUT_DEPTH_MAX; depth++) {
		up = dom_flat_parent_assigned(node);
		if (up == NULL)
			return 0;
		if (up->type == DOM_DOCUMENT)
			return 1;
		if (up->type != DOM_ELEMENT)
			return 0;
		parent = (struct dom_element *)up;
		above = css_engine_kept_style(css, parent);
		if (above == NULL || above->display == CSS_DISPLAY_NONE)
			return 0;

		/* The parent's style and its own parent's say whether its children have boxes. */
		grand = dom_flat_parent_assigned(up);
		grand_style = NULL;
		if (grand != NULL && grand->type == DOM_ELEMENT)
			grand_style = css_engine_kept_style(css, (const struct dom_element *)grand);
		contents = above->display == CSS_DISPLAY_CONTENTS && grand_style != NULL;
		childless = layout_element_restyle_childless(parent, contents);
		if (childless)
			return 0;
		skips = layout_element_skips(parent, above, grand_style);
		if (skips)
			return 0;

		/* A closed details has boxes for its first summary alone. */
		closed = 0;
		error = layout_details_closed(css, parent, above, &closed);
		if (error == 0 && closed) {
			summary = 0;
			for (child = parent->node.first_child; child != NULL; child = child->next) {
				summary = dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY);
				if (summary)
					break;
			}
			if (child != node)
				return 0;
		}
		node = up;
	}
	return 0;
}

/* The scope of the page's own document. */
static void
page_motion_scope_of(
	struct page *page,
	struct page_motion_scope *scope)
{
	scope->page = page;
	scope->window = page->window;
	scope->document = page->document;
	scope->css = page->css;
	scope->layout = &page->layout;
	scope->motions = page->motions;
	scope->none = &page->motions_none;
	scope->syncing = &page->animations_syncing;
	scope->cancels = &page->motions_cancels;
	scope->whole = &page->motions_walk_whole;
	scope->styles = page->css;
}

/*
 * Gives the window of a frame the document belongs to (NULL: it is the page's own, or a document no window shows): its
 * transitions and animations are the window's.
 */
struct bind_window *
page_frame_window(
	const struct dom_document *document)
{
	struct bind_window *view;

	/* A retired window, or one that shows another document now, has nothing of this one. */
	if (document == NULL)
		return NULL;
	view = document->view;
	if (view == NULL || view->detached || view->context_depth == 0U || view->document != document)
		return NULL;

	/* A frame's window. */
	return view;
}

/*
 * Attaches the transitions and animations of a frame's window (made when it has none) to an engine of its cascade, or
 * without an engine brings them to the time of the clock (bind_host.child_motions).  An engine made to verify takes them but
 * records no change.
 */
void
page_child_motions(
	void *context,
	struct bind_window *window,
	struct css_engine *engine,
	int verification)
{
	struct bind_motions *state;
	struct page *page;

	/* Without an engine only a table the window has is brought up to the clock. */
	page = context;
	state = window->motions_state;
	if (engine == NULL) {
		if (state != NULL)
			page_child_motions_clock(page, state);
		return;
	}

	/* The first cascade of the document makes the table; without memory the frame has no transitions. */
	if (state == NULL)
		state = page_child_motions_make(page, window);
	if (state == NULL)
		return;

	/* The engine computes styles with them, and tells the changes they start. */
	if (!verification)
		state->engine = engine;
	css_engine_set_motions(engine, state->motions);
	if (!verification)
		css_engine_set_restyling(engine, page_child_restyling, state);
	page_child_motions_clock(page, state);
}

/* Makes the table of a frame's window, run by the page's clock (NULL without memory). */
static struct bind_motions *
page_child_motions_make(
	struct page *page,
	struct bind_window *window)
{
	struct bind_motions *state;

	/* The record the window keeps. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return NULL;
	if (css_motions_create(&state->motions) != 0) {
		free(state);
		return NULL;
	}

	/* The clock is the page's, and an element is shown as the frame's last layout showed it. */
	state->window = window;
	state->context = page;
	state->now = page->motion_time;

	/* Seeds the document generation baseline so standalone child cascades advance transition generation on changes. */
	if (window->document != NULL)
		state->doc_generation = window->document->generation - window->document->quiet_generation;

	/* Connects the frame's motions table to the page clock. */
	css_motions_set_clock(state->motions, page_motion_clock, page);
	css_motions_watch_timelines(state->motions, page_child_timelines_changed, state);
	window->motions_state = state;

	/* Succeeded: the window keeps it. */
	return state;
}

/*
 * Brings the table of a frame's window to the page's animation time.
 *
 * Moving elements and animations due to change take their values at the new time.
 */
void
page_child_motions_clock(
	struct page *page,
	struct bind_motions *state)
{
	/* The table is at this time already. */
	if (state->now == page->motion_time)
		return;
	state->now = page->motion_time;

	/* What runs or is due to change takes new values. */
	if (css_motions_running(state->motions) || css_motions_change_due(state->motions))
		(void)css_motions_mark(state->motions, NULL, NULL);
}

/* The scope of a frame's document: its window's table and the engine and layout given (either may be NULL). */
static void
page_child_motion_scope(
	struct bind_motions *state,
	struct css_engine *engine,
	const struct layout_tree *layout,
	int *none,
	struct page_motion_scope *scope)
{
	scope->page = state->context;
	scope->window = state->window;
	scope->document = state->window->document;
	scope->css = engine;
	scope->layout = layout;
	scope->motions = state->motions;
	scope->none = none;
	scope->syncing = &state->syncing;
	scope->cancels = &state->cancels;
	scope->whole = &state->walk_whole;
	scope->styles = state->engine;
}

/* The restyling hook of a frame's engine (css_engine_set_restyling): as the page's, and the next rendering update tells it. */
static void
page_child_restyling(
	void *context,
	struct dom_element *element,
	const struct css_style *before,
	const struct css_style *after,
	int ticked)
{
	struct page_motion_scope scope;
	struct bind_motions *state;
	int none;

	/* A change with a transition is told by the frame's next rendering update (no script runs here). */
	state = context;
	if (!ticked && (before->transition_duration != NULL || after->transition_duration != NULL))
		state->wake = 1;
	page_child_motion_scope(state, NULL, NULL, &none, &scope);
	page_restyle_note(&scope, element, before, after, ticked);
}

/*
 * Starts and stops the animation and transition events for the elements a frame's layout shows animated, and starts the
 * clocks of the ones made since (page_animations_sync for a frame's document).
 */
void
page_child_animations_sync(
	struct bind_motions *state,
	struct css_engine *engine,
	const struct layout_tree *layout)
{
	struct page_motion_scope scope;
	int none;

	none = 1;
	page_child_motion_scope(state, engine, layout, &none, &scope);
	page_animations_sync(&scope);
	state->active = !none;
	css_motions_start_pending(state->motions);
}

/* Ends the animations and transitions of a frame that is not shown (display: none, or below one that is), and tells their events. */
void
page_child_animations_hidden(
	struct bind_motions *state)
{
	struct bind_window *window;

	/* Nothing of it is shown: every record goes. */
	window = state->window;
	state->syncing = 1;
	state->cancels = css_motions_cancels(state->motions);
	css_motions_forget_unshown(state->motions, page_motion_none_shown, NULL);

	/* The events of the ones that went, as a layout showing none of them tells them. */
	bind_animation_sync(window, 0, NULL, NULL, 0.0, 0.0, 0.0, 0U);
	bind_animation_sync(window, 2, NULL, NULL, 0.0, 0.0, 0.0, 0U);
	if (bind_transition_enabled(window)) {
		(void)bind_transition_begin(window);
		bind_transition_end(window);
	}
	state->active = 0;
	state->syncing = 0;
}

/* The shown test of a frame that shows nothing (css_motions_forget_unshown). */
static int
page_motion_none_shown(
	void *context,
	const struct dom_element *element)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(element);
	return 0;
}

/*
 * Notes the change of a frame's elements with a running transition, as page_animation_tick does for the page's: gives how
 * many still run, and *rest the milliseconds until the next step of the ones that only turn (bind_host.child_animation_tick).
 */
int
page_child_animation_tick(
	void *context,
	struct bind_window *window,
	int *rest)
{
	struct bind_motions *state;
	struct page *page;
	int running;
	int every;

	/* The frame's time is the page's, which only moves forward. */
	*rest = 0;
	page = context;
	state = window->motions_state;
	if (state == NULL)
		return 0;
	if (page->now > page->motion_time)
		page->motion_time = page->now;
	state->now = page->motion_time;

	/* What started since the last layout begins at this frame, and what runs takes its values at it. */
	css_motions_start_pending(state->motions);
	running = css_motions_mark(state->motions, NULL, NULL);

	/* The next step of the animations that only turn. */
	if (running == 0) {
		*rest = css_motions_turn_rest(state->motions, NULL, NULL);
		every = css_motions_turn_every_frame(state->motions);
		if (*rest > 0 && every) {
			*rest = 0;
			running = 1;
		}
	}
	return running;
}

/* Brings a frame's transitions and animations to the page's time between frames (bind_host.child_animation_catch_up). */
void
page_child_animation_catch_up(
	void *context,
	struct bind_window *window)
{
	struct page *page;

	/* The page's own come to the time with them. */
	page = context;
	page_animation_catch_up(page);
	if (window->motions_state != NULL)
		page_child_motions_clock(page, window->motions_state);
}

/* Forgets the transitions of a subtree that went out of a frame's document (bind_host.child_node_removed). */
void
page_child_node_removed(
	void *context,
	struct bind_window *window,
	struct dom_node *node)
{
	UNUSED_PARAMETER(context);
	if (window->motions_state != NULL)
		css_motions_drop_tree(window->motions_state->motions, node);
	page_transitions_drop_tree(node, 0U, DOM_NODE_LINK_LOADED | DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING);
}

/* Starts and stops the animation and transition events for the elements the layout shows animated. */
static void
page_animations_sync(
	const struct page_motion_scope *scope)
{
	struct page_transition_bases bases;
	struct page_transition_pass pass;
	int walked;
	int found;

	*scope->none = 0;
	if (scope->css == NULL || scope->layout->root == NULL)
		return;

	/* A record a restyle made may be on an element whose box does not tell of it: the boxes' bits are combined again. */
	if (*scope->whole) {
		layout_within_refresh(scope->css, scope->layout);
		*scope->whole = 0;
	}
	*scope->cancels = css_motions_cancels(scope->motions);
	*scope->syncing = 1;
	bind_animation_sync(scope->window, 0, NULL, NULL, 0.0, 0.0, 0.0, 0U);
	found = 0;
	page_animations_walk(scope, scope->layout->root, 0, &found);
	bind_animation_sync(scope->window, 2, NULL, NULL, 0.0, 0.0, 0.0, 0U);

	pass.cache = bind_transition_enabled(scope->window) ? page_transition_cache_of(scope->page) : NULL;
	if (pass.cache != NULL) {
		pass.scope = scope;
		pass.number = bind_transition_begin(scope->window);
		pass.contents_found = 0;

		/* The bases the walk will want, of the elements with an animation too, made in one lend (a failed lend leaves them for the walk to make). */
		memset(&bases, 0, sizeof(bases));
		bases.page = scope->page;
		bases.css = scope->css;
		pass.bases = &bases;
		pass.keyed = NULL;
		pass.keyed_next = 0U;
		if (found)
			page_transition_bases_collect(&pass, scope->layout->root, 0);
		if (bases.count != 0U)
			(void)page_lend(scope->page, page_transition_bases_work, &bases);
		walked = page_transitions_walk(&pass, scope->layout->root, 0);
		page_transition_bases_clear(&bases);
		free(pass.keyed);
		if (walked == 0) {
			bind_transition_end(scope->window);
			if (pass.contents_found)
				found = 1;

			/* An element that is not shown (it is display: none, or below an element that is) has no transition or animation going. */
			css_motions_forget_unshown(scope->motions, page_motion_shown, &pass);
		} else {
			found = 1;
		}
	}

	/* The animations that begin start after the transitions that do: of the events of one time, a transition's come before an animation's. */
	bind_animation_sync(scope->window, 6, NULL, NULL, 0.0, 0.0, 0.0, 0U);

	/* No box (nor element of display: contents) has an animation or a transition: a tree whose boxes only take new painted values has none to tell either. */
	*scope->none = !found;

	/* The frames of what runs. */
	page_animations_pump(scope);
	*scope->syncing = 0;
}

/* Asks for the frames of what runs: a transition or an animation needs one after each, until it ends; one that only turns, a frame at each step (the frame's tick tells whether it is in sight). */
static void
page_animations_pump(
	const struct page_motion_scope *scope)
{
	if (css_motions_running(scope->motions))
		bind_animation_sync(scope->window, 3, NULL, NULL, 0.0, 0.0, 0.0, 0U);
	else if (css_motions_turn_rest(scope->motions, NULL, NULL) != 0)
		bind_animation_sync(scope->window, 5, NULL, NULL, 0.0, 0.0, 0.0, 0U);
}

/*
 * Tells the prelude the animations and transitions of the page's layout.  When it was told them of this tree and nothing since
 * could change them, which is so of most frames of an animation, only the next frame is asked for: the walks look at every box
 * several times, and the prelude keeps the time of what runs itself.
 */
static void
page_animations_tell(
	struct page *page)
{
	struct page_motion_scope scope;
	uint32_t generation;
	uint32_t revision;
	int told;

	/* Nothing to tell but that frames are needed. */
	page_motion_scope_of(page, &scope);
	told = page_animations_told(page);
	if (told) {
		page_animations_pump(&scope);
		return;
	}

	/* What the walks look at is as it is before them (a change they make is told by the next). */
	generation = page->document->shape_generation;
	revision = css_motions_revision(page->motions);
	page->motions_told = 1;
	page->motions_told_generation = generation;
	page->motions_told_revision = revision;
	page_animations_sync(&scope);
}

/*
 * Whether the prelude knows all the walks of page_animations_sync would tell of the page's layout: they walked this tree, no style
 * changed since but by the animations' own steps, nor the document, nor what the motions have going, and no transition runs.
 */
static int
page_animations_told(
	const struct page *page)
{
	if (!page->motions_told || page->window == NULL || page->window->transition_live)
		return 0;
	if (page->motions_told_generation != page->document->shape_generation)
		return 0;
	if (page->motions_told_revision != css_motions_revision(page->motions))
		return 0;
	return css_motions_cancels(page->motions) == page->motions_cancels;
}

/*
 * The time the transitions run by, in seconds: the time of the last frame's update of the animations, which stands still between
 * frames (a task reads every animated value, and lays the page out, at the time the last frame showed).
 */
static double
page_motion_clock(
	void *context)
{
	const struct page *page;

	page = context;
	return page->motion_time / 1000.0;
}

/*
 * Notes the change of the elements with a running transition, so that the frame that follows computes their styles again; gives how
 * many still run, and *rest the milliseconds until the next step of the animations that only turn when none does (0: none turns; -1:
 * all of them are out of sight, page_turn_seen, and take no step until the page scrolls or is laid out again).  When their steps
 * come at every frame, they count as running.  The update a step causes is measured, and whether anything else asked for it: the time
 * between the steps follows it (css_motions_turn_cost).
 */
int
page_animation_tick(
	void *context,
	int *rest)
{
	struct page *page;
	int64_t started;
	int64_t spent;
	int running;
	int changed;
	int alone;
	int every;
	int again;
	int due;

	page = context;
	*rest = 0;
	page->motion_time = page->now;
	running = page_view_transition_tick(page);
	if (page->motions == NULL)
		return running;
	css_motions_start_pending(page->motions);

	/* A step that is due has an update of its own when the page shows all that happened before it. */
	due = css_motions_turn_due(page->motions);
	alone = 0;
	if (due && running == 0) {
		changed = page_needs_layout(page);
		if (!changed)
			changed = page_needs_paint(page);
		if (!changed)
			alone = 1;
	}

	/* The step, with what else runs; the time of the next one moved on when it was taken. */
	started = wb_stats_now_us();
	running += css_motions_mark(page->motions, page_turn_seen, page);
	spent = wb_stats_now_us() - started;
	again = css_motions_turn_due(page->motions);
	if (due && !again) {
		/* Another animation that runs has the frame too. */
		if (running != 0)
			alone = 0;
		page_turn_measure_begin(page, alone, spent);
	}

	/* When the next step is, unless something else asks for the next frame. */
	if (running == 0) {
		*rest = css_motions_turn_rest(page->motions, page_turn_seen, page);
		every = css_motions_turn_every_frame(page->motions);
		if (*rest > 0 && every) {
			*rest = 0;
			running = 1;
		}
	}

	return running;
}

/*
 * Begins the measure of the update a step of the animations that turn causes (its marks took spent microseconds); alone tells whether
 * nothing else asked for it.
 */
static void
page_turn_measure_begin(
	struct page *page,
	int alone,
	int64_t spent)
{
	/* What the update is made for: the document and the scroll as they are now. */
	page->turn_measured = 1;
	page->turn_alone = alone;
	page->turn_generation = page_generation(page);
	page->turn_scroll_x = page->scroll_x;
	page->turn_scroll_y = page->scroll_y;
	page->turn_cost_us = spent;
}

/* Notes that a step is no longer alone in its update when the document changed or the page scrolled since it. */
static void
page_turn_measure_check(
	struct page *page)
{
	uint32_t generation;

	/* No update of a step alone is measured. */
	if (!page->turn_measured || !page->turn_alone)
		return;

	/* A script, a load or an input changed the document. */
	generation = page->document->shape_generation;
	if (generation != page->turn_generation)
		page->turn_alone = 0;

	/* The page scrolled. */
	if (page->scroll_x != page->turn_scroll_x || page->scroll_y != page->turn_scroll_y)
		page->turn_alone = 0;
}

/*
 * Ends the measure of a step's update, whose painting took spent microseconds: the motions are told what the whole took, and whether
 * it was for the step alone.
 */
static void
page_turn_measure_ends(
	struct page *page,
	int64_t spent)
{
	/* Only an update that has a step in it. */
	if (!page->turn_measured)
		return;
	page_turn_measure_check(page);

	/* The pace of the steps follows it. */
	page->turn_measured = 0;
	page->turn_cost_us += spent;
	if (page->motions != NULL)
		css_motions_turn_cost(page->motions, (double)page->turn_cost_us / 1e6, page->turn_alone);
}

/*
 * Brings the transitions and animations that run to the page's time between frames (their elements' styles are computed again): an
 * animation event a timer sends reads them as at its time, as one a frame sends reads them as at the frame's.
 */
void
page_animation_catch_up(
	void *context)
{
	struct page *page;
	int moves;

	page = context;
	if (page->now <= page->motion_time)
		return;
	page->motion_time = page->now;
	if (page->motions == NULL)
		return;

	/* One that asks for no frames changes too as its delay or its time ends, which is when its events come. */
	moves = css_motions_running(page->motions);
	if (!moves)
		moves = css_motions_change_due(page->motions);
	if (moves)
		(void)css_motions_mark(page->motions, NULL, NULL);
}

/*
 * The time of the animations' clock in milliseconds, which the document's timeline and a script's animations read: the last frame's
 * update of the animations.  When no frame has come for longer than a frame (none was asked for), the animations are brought to the
 * page's time first, so that a task reads the time it runs at and not that of a frame long gone.
 */
double
page_animation_time(
	void *context)
{
	struct page *page;

	page = context;
	if (page->now - page->motion_time > PAGE_ANIMATION_FRAME)
		page_animation_catch_up(page);
	return page->motion_time;
}

/*
 * The last change of a property the prelude moves (by its CSS name) of an element of the page's document that the page's styles saw
 * (page_script_changes): 1 with its number, the seconds its transition has run by the page's time (a task between frames reads it as
 * at its own time, as getComputedStyle reads the motions' values; 0 until its first frame) and the value before it; 0
 * when none is kept, and for a property the motions move (its styles have the transition's value); -1 when they are not kept
 * (an element of neither the page's nor a frame's document, another property).
 */
int
page_transition_change(
	void *context,
	struct dom_element *element,
	const char *name,
	uint32_t *serial,
	double *elapsed,
	const uint16_t **from,
	size_t *length)
{
	const struct dom_node *walk;
	struct dom_document *document;
	struct css_motions *motions;
	struct bind_window *window;
	struct page *page;
	int index;

	/* A frame's document has its window's table. */
	page = page_of_document(context, element->node.document);
	window = page_frame_window(element->node.document);
	motions = page->motions;
	document = page->document;
	if (window != NULL) {
		motions = window->motions_state != NULL ? window->motions_state->motions : NULL;
		document = window->document;
	}
	if (motions == NULL || document == NULL)
		return -1;
	for (walk = &element->node; dom_flat_parent(walk) != NULL; walk = dom_flat_parent(walk))
		continue;
	if (walk != &document->node)
		return -1;
	if (css_motion_channel(name) >= 0)
		return 0;
	for (index = 0; index < CSS_MOTION_SCRIPTS; index++) {
		if (strcmp(page_script_names[index], name) == 0)
			return css_motions_script_find(motions, element, index, page->now / 1000.0, serial, elapsed, from, length);
	}
	return -1;
}

/* The time an element's @keyframes animation (the index of its name) has run by the page's clock; 0 when it has no clock there. */
int
page_animation_elapsed(
	void *context,
	struct dom_element *element,
	int index,
	double *elapsed)
{
	struct bind_window *window;
	struct page *page;

	/* A frame's document has its window's table. */
	window = page_frame_window(element->node.document);
	if (window != NULL) {
		if (window->motions_state == NULL)
			return 0;
		return css_motions_animation_elapsed(window->motions_state->motions, element, index, elapsed);
	}

	page = page_of_document(context, element->node.document);
	if (page->motions == NULL)
		return 0;
	return css_motions_animation_elapsed(page->motions, element, index, elapsed);
}

/*
 * Sets an element's animation a script gave it (state 1 running at rate, 2 held at current) from the block of an @keyframes rule, or ends it
 * (state 0).  A frame's document keeps them in its window's table; an element of any other document has none; one of its
 * document out of its tree keeps it (it shows when it comes back).  0 or ENOMEM.
 */
int
page_script_animation(
	void *context,
	struct dom_element *element,
	uint32_t id,
	const uint16_t *keyframes,
	size_t length,
	const struct css_animation *timing,
	const char *easing,
	double current,
	double rate,
	int state)
{
	static const char head[] = "@keyframes a{";
	struct dom_document *document;
	struct css_motions *motions;
	struct bind_window *window;
	struct bind_window *frames;
	struct css_engine *engine;
	struct css_sheet *sheet;
	struct page *page;
	uint16_t *units;
	size_t count;
	size_t index;
	int error;

	page = page_of_document(context, element->node.document);
	motions = page->motions;
	document = page->document;
	window = page->window;

	/* A frame's document has its window's table, which its cascade makes (made now for an animation given before any style). */
	frames = page_frame_window(element->node.document);
	if (frames != NULL) {
		if (frames->motions_state == NULL && state != 0) {
			error = bind_style_context_engine(frames, &engine);
			if (error != 0)
				return error == ENOMEM ? error : 0;
		}
		motions = frames->motions_state != NULL ? frames->motions_state->motions : NULL;
		document = frames->document;
		window = frames;
	}
	if (motions == NULL || document == NULL)
		return 0;
	if (state == 0) {
		if (css_motions_scripted_remove(motions, element, id) && window != NULL)
			return bind_rendering_request(window);
		return 0;
	}
	if (element->node.document != document)
		return 0;

	/* The keyframes as a sheet of one @keyframes rule. */
	count = sizeof(head) - 1U;
	if (length > SIZE_MAX / sizeof(*units) - count - 1U)
		return ENOMEM;
	units = malloc((count + length + 1U) * sizeof(*units));
	if (units == NULL)
		return ENOMEM;
	for (index = 0; index < count; index++)
		units[index] = (uint16_t)(unsigned char)head[index];
	if (length != 0U)
		memcpy(units + count, keyframes, length * sizeof(*units));
	units[count + length] = '}';
	error = css_sheet_create_script(&sheet, page->heap, units, count + length + 1U);
	free(units);
	if (error != 0)
		return error == ENOMEM ? error : 0;

	/* Its urls against the base of the element's epoch. */
	error = page_sheets_resolve_for_element(page, element, sheet);
	if (error != 0) {
		css_sheet_destroy(sheet);
		return error == ENOMEM ? error : 0;
	}
	error = css_motions_scripted_set(motions, element, id, sheet, timing, easing, current, rate, state == 1);
	if (error != 0)
		return error;

	/* The next frame lays the page out with it (the clock leaps from timer to timer), and asks for the frames it runs in. */
	if (frames != NULL && frames->motions_state != NULL)
		frames->motions_state->wake = 1;
	else
		page->motions_none = page->motions_told = 0;
	return window != NULL ? bind_rendering_request(window) : 0;
}

/*
 * Holds an element's animation a script gave it at another time (seconds) of its progress timeline; 1 when it shows another value
 * (the element's style is computed again at the next layout).
 */
int
page_script_animation_time(
	void *context,
	struct dom_element *element,
	uint32_t id,
	double current,
	int edge)
{
	struct css_motions *motions;
	struct bind_window *frames;
	struct page *page;

	/* A frame's document keeps it in its window's table (none made: it has no animation). */
	page = page_of_document(context, element->node.document);
	motions = page->motions;
	frames = page_frame_window(element->node.document);
	if (frames != NULL)
		motions = frames->motions_state != NULL ? frames->motions_state->motions : NULL;
	if (motions == NULL)
		return 0;
	if (!css_motions_scripted_time(motions, element, id, current, edge))
		return 0;

	/* The next frame of a frame's document lays it out again. */
	if (frames != NULL && frames->motions_state != NULL)
		frames->motions_state->wake = 1;
	return 1;
}

/*
 * Moves the sticky boxes of the layout for the page's scroll; reports
 * whether any moved.  The display list is kept when the drawing can move
 * its items there by their pins, and dropped to be painted again when not
 * (page_paint_scrolled).
 */
int
page_sticky_sync(
	struct page *page,
	layout_unit scroll_y)
{
	struct page_sticky_args args;
	layout_unit scroll_x;
	int moved;

	/* Only a laid out page with sticky boxes has any. */
	if (!page->laid_out)
		return 0;
	if (page->layout.sticky_count == 0)
		return 0;

	/* The same scroll leaves them where they are (read here: the style thread writes the tree only while it is lent). */
	scroll_x = layout_place_from_px((float)page->scroll_x);
	if (page->layout.sticky_scroll == scroll_y && page->layout.sticky_scroll_x == scroll_x)
		return 0;

	/* The boxes moved on the style thread, which owns the tree. */
	args.page = page;
	args.scroll_y = scroll_y;
	moved = page_lend(page, page_sticky_work, &args);

	/* The list is kept or dropped (a scroll that moved none may still have left it behind the pins' places). */
	page_paint_scrolled(page, moved);

	/* Whether any moved. */
	return moved;
}

/* Moves the page's sticky boxes for a scroll (a work lent by page_sticky_sync); reports whether any moved. */
static int
page_sticky_work(
	void *argument)
{
	struct page_sticky_args *args;
	struct page *page;
	int moved;

	/* The boxes, for the page's scroll across and the one given down. */
	args = argument;
	page = args->page;
	moved = layout_sticky_apply(&page->layout, layout_place_from_px((float)page->scroll_x), args->scroll_y);

	/* Whether any moved. */
	return moved;
}

/*
 * Builds the display list of the laid out page.
 */
int
page_paint(
	struct page *page)
{
	int64_t started;
	int64_t spent;
	int error;

	/* A page that is not laid out has nothing to paint. */
	if (!page->laid_out)
		return EINVAL;

	/* An open select picker and a validation bubble take their place from the layout, before the style thread is lent the page. */
	page_picker_place(page);
	page_bubble_place(page);

	/* The copies of the custom highlights are made by script, so they are brought up to date before the style thread is lent the page. */
	page_highlights_refresh(page);

	/* Throws the old display list away. */
	if (page->painted)
		page_paint_drop(page);

	/* The new one, made on the style thread. */
	started = wb_stats_now_us();
	page->painting++;
	error = page_lend(page, page_paint_work, page);
	page->painting--;
	wb_stats_add(WB_STAT_PAINT_US, wb_stats_now_us() - started);
	if (error != 0)
		return error;

	/* The end of the update of a step of the animations that turn. */
	spent = wb_stats_now_us() - started;
	page_turn_measure_ends(page, spent);

	/* The shared style values no kept style holds any more go (no other copy of one is held here). */
	css_engine_sweep_values(page->css);

	/* The videos the list has, and whether a layer could show each (before the list goes into a scene). */
	page_media_note_list(page);

	/* The images the list has, in the tiers their distance from the viewport gives them. */
	page_images_note_list(page);

	/* The frames of other agents, told whether their videos may be layers where they are. */
	if (page->frame_calls != NULL && page->frame_calls->remote_layers != NULL)
		page->frame_calls->remote_layers(page->frame_calls_context, page);

	/* Records first paint timing once for this document and any painted child frames. */
	page_paint_timing_record(page, &page->paint);

	/* Succeeded: the page has its display list. */
	return 0;
}

/*
 * Tells whether a display list contains at least one contentful item belonging
 * to its own document (excluding embedded child frame slots, masks, gradients,
 * blank canvases, whitespace-only text, and items clipped or placed outside
 * the viewport).
 */
int
page_paint_list_has_content(
	const struct paint_list *list,
	layout_unit scroll_x,
	layout_unit scroll_y,
	layout_unit viewport_width,
	layout_unit viewport_height)
{
	struct page_paint_scan_range range;
	int has_candidate;
	int found;

	/* Rejects null or empty display lists before setting up the scan range. */
	if (list == NULL || list->items.count == 0U)
		return 0;

	/* Scans the whole display list for the document's own items and discards the candidate hint. */
	range.first = 0U;
	range.end = list->items.count;
	range.slots = (const struct paint_frame_slot *)list->slots.items;
	range.slot_count = list->slots.count;
	range.slot_offset = 0U;
	range.use_spans = 1;
	range.use_pins = 1;
	has_candidate = 0;
	found = page_paint_list_scan(list,
				     &range,
				     scroll_x,
				     scroll_y,
				     viewport_width,
				     viewport_height,
				     &has_candidate);

	/* Reports whether any visible contentful item was found. */
	return found;
}

/*
 * Tells whether an embedded child frame's item slice inside a parent display
 * list or renewed scene contains at least one visible contentful item of its
 * own document (excluding any nested child frame slots).
 */
int
page_paint_list_slot_has_content(
	const struct paint_list *list,
	size_t range_first,
	size_t range_end,
	layout_unit clip_x,
	layout_unit clip_y,
	layout_unit clip_width,
	layout_unit clip_height,
	const struct paint_frame_slot *sub_slots,
	size_t sub_slot_count,
	size_t sub_slot_offset)
{
	struct page_paint_scan_range range;
	int has_candidate;
	int found;

	/* Rejects empty or out-of-bounds slices immediately. */
	if (list == NULL || range_first >= range_end || range_end > list->items.count)
		return 0;

	/*
	 * Scans only the child frame's item range, using the iframe's content
	 * box in list coordinates as the viewport origin and size without the
	 * parent's pins or scene spans.
	 */
	range.first = range_first;
	range.end = range_end;
	range.slots = sub_slots;
	range.slot_count = sub_slot_count;
	range.slot_offset = sub_slot_offset;
	range.use_spans = 0;
	range.use_pins = 0;
	has_candidate = 0;
	found = page_paint_list_scan(list,
				     &range,
				     clip_x,
				     clip_y,
				     clip_width,
				     clip_height,
				     &has_candidate);

	/* Reports whether the child frame slice contains visible content. */
	return found;
}

/* Scans a display list range for visible contentful items and notes whether any candidate item exists at all. */
static int
page_paint_list_scan(
	const struct paint_list *list,
	const struct page_paint_scan_range *range,
	layout_unit scroll_x,
	layout_unit scroll_y,
	layout_unit viewport_width,
	layout_unit viewport_height,
	int *has_candidate)
{
	struct paint_scroll scroll;
	struct page_paint_clip_box clip_stack[PAINT_CLIP_DEPTH + 1];
	struct page_paint_transform tx_stack[PAINT_CLIP_DEPTH + 1];
	struct page_paint_transform next_tx;
	const struct page_paint_clip_box *outer_clip;
	const struct page_paint_clip_box *parent_clip;
	struct page_paint_clip_box *inner_clip;
	const struct page_paint_transform *parent_tx;
	const struct paint_item *items;
	const struct paint_item *item;
	const struct paint_frame_slot *slots;
	const struct paint_span *span;
	uint8_t group_transformed[PAINT_CLIP_DEPTH];
	int64_t c_left;
	int64_t c_top;
	int64_t c_right;
	int64_t c_bottom;
	int64_t g_left;
	int64_t g_top;
	int64_t g_right;
	int64_t g_bottom;
	int64_t bx0;
	int64_t by0;
	int64_t bx1;
	int64_t by1;
	double det;
	int divides;
	double la;
	double lb;
	double lc;
	double ld;
	double mx;
	double my;
	double ltx;
	double lty;
	layout_unit item_scroll;
	size_t item_end;
	size_t slot_count;
	size_t slot_offset;
	size_t sub_first;
	size_t sub_count;
	size_t index;
	size_t slot_index;
	size_t next_slot_first;
	size_t span_index;
	size_t next_span_first;
	size_t glyph;
	unsigned clip_depth;
	unsigned clip_ignored;
	unsigned group_depth;
	unsigned transformed_depth;
	int invisible;
	int mask_empty;
	int programmed;
	int blank;
	int visible;
	int drawn;

	/* Initializes the candidate hint before any early return. */
	*has_candidate = 0;

	/* Rejects empty ranges and zero-sized viewports immediately. */
	if (list == NULL || range == NULL || range->first >= range->end || range->end > list->items.count)
		return 0;
	if (viewport_width <= 0 || viewport_height <= 0)
		return 0;

	/* Prepares the renderer-matching scroll and root viewport clip rectangle. */
	memset(&scroll, 0, sizeof(scroll));
	scroll.scroll_y = scroll_y;
	scroll.pin_scroll = scroll_y;
	if (range->use_pins) {
		scroll.pins = list->pins;
		scroll.pin_count = list->pin_count;
	} else {
		scroll.pins = NULL;
		scroll.pin_count = 0U;
	}
	clip_stack[0].left = 0;
	clip_stack[0].top = 0;
	clip_stack[0].right = (int64_t)viewport_width;
	clip_stack[0].bottom = (int64_t)viewport_height;
	clip_stack[0].transform_depth = 0U;
	tx_stack[0].a = 1.0;
	tx_stack[0].b = 0.0;
	tx_stack[0].c = 0.0;
	tx_stack[0].d = 1.0;
	tx_stack[0].tx = -(double)scroll_x;
	tx_stack[0].ty = -(double)scroll_y;
	tx_stack[0].outer_clip = 0U;
	tx_stack[0].unknown = 0;

	/* Caches direct array pointers, child frame slot cursor, and optional scene span cursor. */
	items = (const struct paint_item *)list->items.items;
	item_end = range->end;
	slots = range->slots;
	slot_count = range->slot_count;
	slot_offset = range->slot_offset;
	slot_index = 0U;
	next_slot_first = SIZE_MAX;
	if (slots != NULL && slot_offset <= item_end) {
		while (slot_index < slot_count) {
			if (slots[slot_index].count == 0U ||
			    slots[slot_index].first > item_end - slot_offset) {
				slot_index++;
				continue;
			}
			sub_first = slot_offset + slots[slot_index].first;
			sub_count = slots[slot_index].count;
			if (sub_count > item_end - sub_first)
				sub_count = item_end - sub_first;
			if (sub_first + sub_count <= range->first) {
				slot_index++;
				continue;
			}
			next_slot_first = sub_first;
			break;
		}
	}
	span_index = 0U;
	next_span_first = SIZE_MAX;
	if (range->use_spans && list->spans != NULL && list->span_count > 0U)
		next_span_first = list->spans[0].first;

	/* Walks display items in painting order until the first contentful item is found. */
	clip_depth = 0U;
	clip_ignored = 0U;
	group_depth = 0U;
	transformed_depth = 0U;
	for (index = range->first; index < item_end; index++) {
		/* Skips item ranges belonging to embedded same-agent child iframes. */
		if (index >= next_slot_first) {
			while (slot_index < slot_count) {
				if (slots[slot_index].count == 0U ||
				    slots[slot_index].first > item_end - slot_offset) {
					slot_index++;
					continue;
				}
				sub_first = slot_offset + slots[slot_index].first;
				sub_count = slots[slot_index].count;
				if (sub_count > item_end - sub_first)
					sub_count = item_end - sub_first;
				if (sub_first + sub_count <= index) {
					slot_index++;
					continue;
				}
				break;
			}
			if (slot_index < slot_count) {
				sub_first = slot_offset + slots[slot_index].first;
				sub_count = slots[slot_index].count;
				if (sub_count > item_end - sub_first)
					sub_count = item_end - sub_first;
				if (index >= sub_first) {
					index = sub_first + sub_count - 1U;
					slot_index++;
					next_slot_first = SIZE_MAX;
					while (slot_index < slot_count) {
						if (slots[slot_index].count == 0U ||
						    slots[slot_index].first > item_end - slot_offset) {
							slot_index++;
							continue;
						}
						sub_first = slot_offset + slots[slot_index].first;
						if (sub_first < item_end) {
							next_slot_first = sub_first;
							break;
						}
						slot_index++;
					}
					continue;
				}
				next_slot_first = sub_first;
			} else {
				next_slot_first = SIZE_MAX;
			}
		}

		/* Skips balanced scene spans whose row bounds lie completely outside the current clip. */
		if (index >= next_span_first) {
			while (span_index < list->span_count && list->spans[span_index].end <= index)
				span_index++;
			if (span_index < list->span_count) {
				span = &list->spans[span_index];
				if (index == span->first &&
				    !span->loose &&
				    span->reach &&
				    span->top <= span->bottom &&
				    group_depth == 0U &&
				    transformed_depth == 0U) {
					outer_clip = &clip_stack[clip_depth];
					item_scroll = paint_item_scroll(&scroll, &items[span->first]);
					if (outer_clip->right <= outer_clip->left ||
					    outer_clip->bottom <= outer_clip->top ||
					    span->bottom - (int64_t)item_scroll <= outer_clip->top ||
					    span->top - (int64_t)item_scroll >= outer_clip->bottom) {
						*has_candidate = 1;
						index = span->end - 1U;
						span_index++;
						next_span_first = SIZE_MAX;
						if (span_index < list->span_count)
							next_span_first = list->spans[span_index].first;
						continue;
					}
				}
				next_span_first = span->end;
			} else {
				next_span_first = SIZE_MAX;
			}
		}

		/* Dispatches each display item kind explicitly so new kinds cannot be missed silently. */
		item = &items[index];
		switch ((enum paint_kind)item->kind) {
		case PAINT_RECT:
		case PAINT_BACKDROP:
		case PAINT_FRAME:
			break;

		case PAINT_CLIP:
			/* Ignores clips nested past PAINT_CLIP_DEPTH, matching paint_clips_push. */
			if (clip_depth >= PAINT_CLIP_DEPTH) {
				clip_ignored++;
				break;
			}

			/* Starts the new clip from the enclosing clip in the same coordinate space. */
			parent_clip = &clip_stack[clip_depth];
			clip_depth++;
			inner_clip = &clip_stack[clip_depth];
			if (parent_clip->transform_depth == transformed_depth) {
				*inner_clip = *parent_clip;
			} else {
				inner_clip->left = PAGE_PAINT_CLIP_MIN;
				inner_clip->top = PAGE_PAINT_CLIP_MIN;
				inner_clip->right = PAGE_PAINT_CLIP_MAX;
				inner_clip->bottom = PAGE_PAINT_CLIP_MAX;
				inner_clip->transform_depth = transformed_depth;
			}

			/* Intersects each bounded axis with the clip item's rectangle. */
			if (transformed_depth == 0U) {
				item_scroll = paint_item_scroll(&scroll, item);
				c_left = (int64_t)item->x - (int64_t)scroll_x;
				c_top = (int64_t)item->y - (int64_t)item_scroll;
			} else {
				c_left = (int64_t)item->x;
				c_top = (int64_t)item->y;
			}
			c_right = c_left + (int64_t)item->width;
			c_bottom = c_top + (int64_t)item->height;
			if ((item->open & PAINT_CLIP_OPEN_X) == 0U) {
				if (c_left > inner_clip->left)
					inner_clip->left = c_left;
				if (c_right < inner_clip->right)
					inner_clip->right = c_right;
			}
			if ((item->open & PAINT_CLIP_OPEN_Y) == 0U) {
				if (c_top > inner_clip->top)
					inner_clip->top = c_top;
				if (c_bottom < inner_clip->bottom)
					inner_clip->bottom = c_bottom;
			}
			break;

		case PAINT_UNCLIP:
			/* Pops an overflowed clip count first, then the active clip stack. */
			if (clip_ignored > 0U) {
				clip_ignored--;
			} else if (clip_depth > 0U) {
				clip_depth--;
			}
			break;

		case PAINT_GROUP:
			/* Skips groups whose filter chain zeroes alpha or whose mask draws nothing. */
			invisible = page_paint_filter_invisible(item);
			if (invisible) {
				*has_candidate = 1;
				index = paint_group_end(list, index, item_end);
				break;
			}
			if (item->masked != 0U) {
				mask_empty = page_paint_mask_empty(list, index, item_end);
				if (mask_empty) {
					*has_candidate = 1;
					index = paint_group_end(list, index, item_end);
					break;
				}
			}

			/* Composes transformed groups and culls degenerate or offscreen groups whole. */
			if (item->transformed) {
				/* A map seen in perspective is not an affine one: its group and what is inside it are not culled by it. */
				divides = paint_map_divides(item->map);
				det = (double)item->map[0] * (double)item->map[3] - (double)item->map[1] * (double)item->map[2];
				if (det < 0.0)
					det = -det;
				if ((!divides && det <= 1e-6) || item->width <= 0 || item->height <= 0) {
					*has_candidate = 1;
					index = paint_group_end(list, index, item_end);
					break;
				}
				la = (double)item->map[0];
				lb = (double)item->map[1];
				lc = (double)item->map[2];
				ld = (double)item->map[3];
				mx = (double)item->map_x;
				my = (double)item->map_y;
				ltx = mx - la * mx - lc * my;
				lty = my - lb * mx - ld * my;
				if (transformed_depth == 0U) {
					item_scroll = paint_item_scroll(&scroll, item);
					next_tx.a = la;
					next_tx.b = lb;
					next_tx.c = lc;
					next_tx.d = ld;
					next_tx.tx = ltx - (double)scroll_x;
					next_tx.ty = lty - (double)item_scroll;
					next_tx.outer_clip = clip_depth;
					next_tx.unknown = divides;
				} else {
					parent_tx = &tx_stack[transformed_depth];
					next_tx.a = parent_tx->a * la + parent_tx->c * lb;
					next_tx.b = parent_tx->b * la + parent_tx->d * lb;
					next_tx.c = parent_tx->a * lc + parent_tx->c * ld;
					next_tx.d = parent_tx->b * lc + parent_tx->d * ld;
					next_tx.tx = parent_tx->a * ltx + parent_tx->c * lty + parent_tx->tx;
					next_tx.ty = parent_tx->b * ltx + parent_tx->d * lty + parent_tx->ty;
					next_tx.outer_clip = parent_tx->outer_clip;
					next_tx.unknown = divides || parent_tx->unknown;
				}

				/* Culls the transformed group when its transformed bounds miss the outer clip. */
				programmed = paint_filters_programmed(item->filters, item->filter_count);
				if (!programmed && !next_tx.unknown) {
					g_left = (int64_t)item->x;
					g_top = (int64_t)item->y;
					g_right = g_left + (int64_t)item->width;
					g_bottom = g_top + (int64_t)item->height;
					if (item->filter_count > 0 && item->filters != NULL)
						page_paint_filter_expand(item, &g_left, &g_top, &g_right, &g_bottom);
					page_paint_transform_bounds(&next_tx,
								    g_left,
								    g_top,
								    g_right,
								    g_bottom,
								    &bx0,
								    &by0,
								    &bx1,
								    &by1);
					outer_clip = &clip_stack[next_tx.outer_clip];
					if (outer_clip->right <= outer_clip->left ||
					    outer_clip->bottom <= outer_clip->top ||
					    bx1 <= outer_clip->left ||
					    bx0 >= outer_clip->right ||
					    by1 <= outer_clip->top ||
					    by0 >= outer_clip->bottom) {
						*has_candidate = 1;
						index = paint_group_end(list, index, item_end);
						break;
					}
				}

				/* Pushes the transformed state only while within the balanced stack bound. */
				if (group_depth < PAINT_CLIP_DEPTH) {
					group_transformed[group_depth] = 1U;
					transformed_depth++;
					tx_stack[transformed_depth] = next_tx;
				}
			} else if (group_depth < PAINT_CLIP_DEPTH) {
				group_transformed[group_depth] = 0U;
			}
			group_depth++;
			break;

		case PAINT_GROUP_END:
			/* Pops the matching group and keeps transformed_depth balanced at any depth. */
			if (group_depth > 0U) {
				group_depth--;
				if (group_depth < PAINT_CLIP_DEPTH && group_transformed[group_depth] != 0U)
					transformed_depth--;
			}
			break;

		case PAINT_TEXT:
			/* Ignores mask-layer text and completely transparent or empty runs. */
			if (item->masking != 0U)
				break;
			*has_candidate = 1;
			if (item->glyph_count == 0U || item->glyphs == NULL || item->width <= 0)
				break;
			if ((item->color >> 24) == 0U)
				break;
			visible = page_paint_item_visible(item,
							  &scroll,
							  scroll_x,
							  clip_stack,
							  clip_depth,
							  tx_stack,
							  transformed_depth);
			if (!visible)
				break;

			/* Exits on the first non-whitespace glyph. */
			for (glyph = 0U; glyph < item->glyph_count; glyph++) {
				blank = page_paint_glyph_space(item->glyphs[glyph].code_point);
				if (!blank)
					return 1;
			}
			break;

		case PAINT_IMAGE:
			/* Excludes mask items, CSS gradients, transparent items, and blank bitmaps. */
			if (item->masking != 0U)
				break;
			if (item->image == NULL || item->image->ramp.kind != IMG_RAMP_NONE)
				break;
			*has_candidate = 1;
			if (item->width <= 0 || item->height <= 0 || (item->color >> 24) == 0U)
				break;
			if (item->image->blank != 0)
				break;
			drawn = img_bitmap_drawn(item->image);
			if (!(item->image->lineage != 0U && drawn) && item->image->layer == 0U)
				break;
			visible = page_paint_item_visible(item,
							  &scroll,
							  scroll_x,
							  clip_stack,
							  clip_depth,
							  tx_stack,
							  transformed_depth);
			if (!visible)
				break;
			return 1;

		case PAINT_VIDEO:
			/* Counts visible video layer placeholders as contentful. */
			if (item->masking != 0U)
				break;
			*has_candidate = 1;
			if (item->width <= 0 || item->height <= 0 || (item->color >> 24) == 0U)
				break;
			visible = page_paint_item_visible(item,
							  &scroll,
							  scroll_x,
							  clip_stack,
							  clip_depth,
							  tx_stack,
							  transformed_depth);
			if (!visible)
				break;
			return 1;
		}
	}

	/* No contentful item belongs to this document. */
	return 0;
}

/* Tells whether a group's filter chain leaves every pixel with zero alpha. */
static int
page_paint_filter_invisible(
	const struct paint_item *group)
{
	int zero_alpha;
	int index;

	/* Rejects groups faded completely out. */
	if (group->faded && group->fade <= 0.0f)
		return 1;

	/* Tracks opacity(0) across the filter chain unless a later SVG filter program can synthesize alpha. */
	zero_alpha = 0;
	for (index = 0; index < group->filter_count && group->filters != NULL; index++) {
		if (group->filters[index].kind == CSS_FILTER_OPACITY && group->filters[index].amount <= 0.0f)
			zero_alpha = 1;
		else if (group->filters[index].kind == CSS_FILTER_URL && group->filters[index].program != NULL)
			zero_alpha = 0;
	}

	/* Reports whether the filter chain ends with zero alpha everywhere. */
	return zero_alpha;
}

/* Tells whether a masked group has no non-empty alpha mask item immediately following PAINT_GROUP. */
static int
page_paint_mask_empty(
	const struct paint_list *list,
	size_t start,
	size_t item_count)
{
	const struct paint_item *items;
	const struct paint_item *item;
	size_t index;

	/* Scans the contiguous masking run immediately after PAINT_GROUP. */
	items = (const struct paint_item *)list->items.items;
	for (index = start + 1U; index < item_count; index++) {
		item = &items[index];
		if (item->masking == 0U)
			break;
		if (item->masking != 1U || item->mask_layer != 0U)
			continue;

		/* Any drawable mask item with non-zero coverage makes the mask non-empty. */
		switch ((enum paint_kind)item->kind) {
		case PAINT_CLIP:
		case PAINT_UNCLIP:
		case PAINT_GROUP_END:
		case PAINT_BACKDROP:
		case PAINT_FRAME:
			break;
		case PAINT_IMAGE:
			if (item->image != NULL && !item->image->blank && item->width > 0 && item->height > 0 && (item->color >> 24) != 0U)
				return 0;
			break;
		case PAINT_RECT:
		case PAINT_VIDEO:
			if (item->width > 0 && item->height > 0 && (item->color >> 24) != 0U)
				return 0;
			break;
		case PAINT_TEXT:
			if (item->glyph_count > 0U && item->width > 0 && (item->color >> 24) != 0U)
				return 0;
			break;
		case PAINT_GROUP:
			return 0;
		}
	}

	/* No drawable mask item was found, so the mask zeroes the group's alpha everywhere. */
	return 1;
}

/* Clamps an int64_t coordinate to the paint scan reach range to prevent signed overflow. */
static int64_t
page_paint_clamp_coord(
	int64_t value)
{
	/* Bounds extreme lower and upper values identically to the clip reach limits. */
	if (value < PAGE_PAINT_CLIP_MIN)
		return PAGE_PAINT_CLIP_MIN;
	if (value > PAGE_PAINT_CLIP_MAX)
		return PAGE_PAINT_CLIP_MAX;

	/* Keeps in-range coordinates unchanged. */
	return value;
}

/* Converts a non-negative double reach or size to int64_t, clamping extremes and NaN safely. */
static int64_t
page_paint_clamp_pad(
	double value)
{
	double rounded;

	/* Rejects NaN and non-positive values without undefined float-to-integer conversion. */
	if (!(value > 0.0))
		return 0;
	if (value >= (double)PAGE_PAINT_CLIP_MAX)
		return PAGE_PAINT_CLIP_MAX;

	/* Rounds outward and bounds the integer result. */
	rounded = ceil(value);
	if (!(rounded < (double)PAGE_PAINT_CLIP_MAX))
		return PAGE_PAINT_CLIP_MAX;

	/* Returns the clamped non-negative reach in layout units. */
	return (int64_t)rounded;
}

/* Converts a transformed double bound to int64_t, clamping extremes and mapping NaN outward. */
static int64_t
page_paint_clamp_bound(
	double value,
	int upper)
{
	double rounded;

	/* Maps NaN outward so extreme transform overflow never falsely culls visible content. */
	if (!(value == value))
		return upper ? PAGE_PAINT_CLIP_MAX : PAGE_PAINT_CLIP_MIN;
	if (value <= (double)PAGE_PAINT_CLIP_MIN)
		return PAGE_PAINT_CLIP_MIN;
	if (value >= (double)PAGE_PAINT_CLIP_MAX)
		return PAGE_PAINT_CLIP_MAX;

	/* Rounds outward and bounds the integer result. */
	if (upper)
		rounded = ceil(value);
	else
		rounded = floor(value);
	if (rounded <= (double)PAGE_PAINT_CLIP_MIN)
		return PAGE_PAINT_CLIP_MIN;
	if (rounded >= (double)PAGE_PAINT_CLIP_MAX)
		return PAGE_PAINT_CLIP_MAX;

	/* Returns the clamped transformed bound in layout units. */
	return (int64_t)rounded;
}

/* Expands a group's local bounds by the reach of blur and drop-shadow filters. */
static void
page_paint_filter_expand(
	const struct paint_item *group,
	int64_t *left,
	int64_t *top,
	int64_t *right,
	int64_t *bottom)
{
	const struct css_filter *filter;
	int64_t pad;
	int64_t dx;
	int64_t dy;
	int index;

	/* Accounts for each filter that can spread ink outside the source box. */
	for (index = 0; index < group->filter_count; index++) {
		filter = &group->filters[index];
		if (filter->kind == CSS_FILTER_BLUR && filter->amount > 0.0f) {
			pad = page_paint_clamp_pad((double)filter->amount * 3.0 * (double)LAYOUT_UNIT);
			*left = page_paint_clamp_coord(*left - pad);
			*top = page_paint_clamp_coord(*top - pad);
			*right = page_paint_clamp_coord(*right + pad);
			*bottom = page_paint_clamp_coord(*bottom + pad);
		} else if (filter->kind == CSS_FILTER_DROP_SHADOW) {
			pad = 0;
			if (filter->blur > 0.0f)
				pad = page_paint_clamp_pad((double)filter->blur * 3.0 * (double)LAYOUT_UNIT);
			dx = page_paint_clamp_pad(fabs((double)filter->dx) * (double)LAYOUT_UNIT) + pad;
			dy = page_paint_clamp_pad(fabs((double)filter->dy) * (double)LAYOUT_UNIT) + pad;
			*left = page_paint_clamp_coord(*left - dx);
			*top = page_paint_clamp_coord(*top - dy);
			*right = page_paint_clamp_coord(*right + dx);
			*bottom = page_paint_clamp_coord(*bottom + dy);
		}
	}
}

/* Transforms a rectangle's four corners through a composed affine transform into axis-aligned bounds. */
static void
page_paint_transform_bounds(
	const struct page_paint_transform *tx,
	int64_t left,
	int64_t top,
	int64_t right,
	int64_t bottom,
	int64_t *out_left,
	int64_t *out_top,
	int64_t *out_right,
	int64_t *out_bottom)
{
	double cx[4];
	double cy[4];
	double mx;
	double my;
	double min_x;
	double min_y;
	double max_x;
	double max_y;
	int has_x;
	int has_y;
	int nan_x;
	int nan_y;
	int corner;

	/* Evaluates all four corners and tracks their finite viewport-space extrema and NaN flags. */
	cx[0] = (double)left;
	cy[0] = (double)top;
	cx[1] = (double)right;
	cy[1] = (double)top;
	cx[2] = (double)left;
	cy[2] = (double)bottom;
	cx[3] = (double)right;
	cy[3] = (double)bottom;
	min_x = 0.0;
	min_y = 0.0;
	max_x = 0.0;
	max_y = 0.0;
	has_x = 0;
	has_y = 0;
	nan_x = 0;
	nan_y = 0;
	for (corner = 0; corner < 4; corner++) {
		mx = tx->a * cx[corner] + tx->c * cy[corner] + tx->tx;
		my = tx->b * cx[corner] + tx->d * cy[corner] + tx->ty;
		if (!(mx == mx)) {
			nan_x = 1;
		} else {
			if (!has_x || mx < min_x)
				min_x = mx;
			if (!has_x || mx > max_x)
				max_x = mx;
			has_x = 1;
		}
		if (!(my == my)) {
			nan_y = 1;
		} else {
			if (!has_y || my < min_y)
				min_y = my;
			if (!has_y || my > max_y)
				max_y = my;
			has_y = 1;
		}
	}

	/* Rounds horizontal bounds outward and clamps them to the paint scan reach range. */
	if (nan_x || !has_x) {
		*out_left = PAGE_PAINT_CLIP_MIN;
		*out_right = PAGE_PAINT_CLIP_MAX;
	} else {
		*out_left = page_paint_clamp_bound(min_x, 0);
		*out_right = page_paint_clamp_bound(max_x, 1);
	}

	/* Rounds vertical bounds outward and clamps them to the paint scan reach range. */
	if (nan_y || !has_y) {
		*out_top = PAGE_PAINT_CLIP_MIN;
		*out_bottom = PAGE_PAINT_CLIP_MAX;
	} else {
		*out_top = page_paint_clamp_bound(min_y, 0);
		*out_bottom = page_paint_clamp_bound(max_y, 1);
	}
}

/* Computes a text, image, or video display item's document-space bounding box. */
static int
page_paint_item_bounds(
	const struct paint_item *item,
	int64_t *left,
	int64_t *top,
	int64_t *right,
	int64_t *bottom)
{
	int64_t size;

	/* Computes the bounding box in document layout units. */
	if (item->kind == PAINT_TEXT) {
		size = page_paint_clamp_pad((double)item->font.size * (double)LAYOUT_UNIT);
		if (size <= 0)
			return 0;
		if (item->vertical == 0) {
			*left = (int64_t)item->x;
			*right = (int64_t)item->x + (int64_t)item->width;
			*top = (int64_t)item->y - size;
			*bottom = (int64_t)item->y + size / 2;
		} else {
			*left = (int64_t)item->x - size;
			*right = (int64_t)item->x + size;
			if (item->vertical == 2) {
				*top = (int64_t)item->y - (int64_t)item->width;
				*bottom = (int64_t)item->y;
			} else {
				*top = (int64_t)item->y;
				*bottom = (int64_t)item->y + (int64_t)item->width;
			}
		}
	} else {
		*left = (int64_t)item->x;
		*right = (int64_t)item->x + (int64_t)item->width;
		*top = (int64_t)item->y;
		*bottom = (int64_t)item->y + (int64_t)item->height;
	}

	/* Rejects empty rectangles. */
	if (*right <= *left || *bottom <= *top)
		return 0;

	/* Succeeded: non-empty document-space bounds computed. */
	return 1;
}

/*
 * Records first-paint and first-contentful-paint on the script thread for the
 * page's document and any child frame documents that painted contentful items.
 * Documents that already recorded paint exit after a single flag check.
 */
void
page_paint_timing_record(
	struct page *page,
	const struct paint_list *list)
{
	struct page_paint_scan_range range;
	struct bind_window *window;
	layout_unit scroll_x;
	layout_unit scroll_y;
	double now;
	int main_needed;
	int frames_pixels_needed;
	int frame_hidden;
	int blocking;
	int same_state;
	int has_content;
	int has_candidate;

	/* Fast path: exits immediately once the main document and child frames need nothing. */
	if (page == NULL)
		return;
	frame_hidden = 0;
	if (page->frame_seen_given && !page->frame_seen_any)
		frame_hidden = 1;
	main_needed = 0;
	if (page->window != NULL && !page->window->detached && !page->window->paint_recorded)
		main_needed = 1;
	frames_pixels_needed = 0;
	if (page->frame_paint_unrecorded &&
	    list != NULL &&
	    list->slots.count > 0U &&
	    (page->frame_paint_images != page->images_pixels_generation ||
	     page->frame_paint_canvas != page->canvas_generation ||
	     page->frame_paint_media != page->media_picture_generation)) {
		frames_pixels_needed = 1;
	}
	if (!main_needed &&
	    !frames_pixels_needed &&
	    !page->frame_paint_due &&
	    !page->frame_paint_skipped_hidden) {
		return;
	}

	/* Defers paint recording while parsing or render-blocking stylesheets are still active. */
	if (page->parser != NULL)
		return;
	blocking = page_sheets_blocking(page);
	if (blocking)
		return;

	/* Nor while the rendering is held back: the first paint comes after the wait. */
	blocking = page_render_blocked(page);
	if (blocking)
		return;

	/* Checks the page's own display list once when still unrecorded and not already verified empty. */
	if (main_needed && list != NULL) {
		if (page->window->hidden || frame_hidden) {
			/* Remembers that a display list exists so becoming visible can check it once. */
			page->paint_skipped_hidden = 1;
		} else {
			page->paint_skipped_hidden = 0;
			scroll_x = layout_place_from_px((float)page->scroll_x);
			scroll_y = layout_place_from_px((float)page->scroll_y);

			/* Skips rescanning when the display list was already verified empty for this state. */
			same_state = 0;
			if (page->paint_timing_checked &&
			    page->paint_timing_generation == page->paint_generation &&
			    page->paint_timing_canvas == page->canvas_generation &&
			    page->paint_timing_images == page->images_pixels_generation &&
			    page->paint_timing_media == page->media_picture_generation) {
				if (page->paint_timing_no_candidate) {
					same_state = 1;
				} else if (scroll_x == page->paint_timing_scroll_x &&
					   scroll_y == page->paint_timing_scroll_y &&
					   page->layout.viewport_width == page->paint_timing_width &&
					   page->layout.viewport_height == page->paint_timing_height) {
					same_state = 1;
				}
			}

			/* Scans only when the list, live pixels, scroll, or viewport changed since the last empty check. */
			if (!same_state) {
				range.first = 0U;
				range.end = list->items.count;
				range.slots = (const struct paint_frame_slot *)list->slots.items;
				range.slot_count = list->slots.count;
				range.slot_offset = 0U;
				range.use_spans = 1;
				range.use_pins = 1;
				has_candidate = 0;
				has_content = page_paint_list_scan(list,
								   &range,
								   scroll_x,
								   scroll_y,
								   page->layout.viewport_width,
								   page->layout.viewport_height,
								   &has_candidate);
				if (has_content) {
					page->paint_timing_checked = 0;
					page->paint_timing_no_candidate = 0;
					page->fcp_images_generation = page->images_generation;
					page->fcp_images_pixels_generation = page->images_pixels_generation;
					now = bind_window_current_time(page->window);
					(void)bind_performance_paint(page->window, now);
				} else {
					page->paint_timing_checked = 1;
					page->paint_timing_no_candidate = !has_candidate;
					page->paint_timing_generation = page->paint_generation;
					page->paint_timing_canvas = page->canvas_generation;
					page->paint_timing_images = page->images_pixels_generation;
					page->paint_timing_media = page->media_picture_generation;
					page->paint_timing_scroll_x = scroll_x;
					page->paint_timing_scroll_y = scroll_y;
					page->paint_timing_width = page->layout.viewport_width;
					page->paint_timing_height = page->layout.viewport_height;
				}
			}
		}
	}

	/* Rechecks unrecorded child frame slots when live image, canvas, or video pixels changed. */
	if (frames_pixels_needed)
		page_frames_check_pixels(page, list);

	/* Promotes child iframes painted while hidden once their windows become visible. */
	if (page->frame_paint_skipped_hidden && list != NULL)
		page_frames_collect_hidden_paint(page, list);

	/* Records paint timing for any child iframe windows marked during display list construction. */
	if (page->frame_paint_due) {
		page->frame_paint_due = 0;
		for (window = page->windows; window != NULL; window = window->list_next) {
			if (!window->paint_pending)
				continue;
			window->paint_pending = 0;
			if (window == page->window || window->detached || window->paint_recorded)
				continue;
			if (window->hidden || frame_hidden) {
				page->frame_paint_skipped_hidden = 1;
				continue;
			}
			now = bind_window_current_time(window);
			(void)bind_performance_paint(window, now);
		}
	}
}

/*
 * Tells whether any visible, attached window belonging to the page still needs
 * a virtual-clock paint check (either unrecorded main document, pending/hidden
 * catch-up, or an unrecorded child frame whose document or container changed).
 */
int
page_paint_timing_waiting(
	struct page *page)
{
	const struct bind_window *window;
	int changed;

	/* Checks the top-level window and pending flags first for the common case. */
	if (page == NULL)
		return 0;
	if (page->frame_seen_given && !page->frame_seen_any)
		return 0;
	if (page->window != NULL && !page->window->detached && !page->window->hidden && !page->window->paint_recorded)
		return 1;
	if (page->paint_skipped_hidden || page->frame_paint_skipped_hidden || page->frame_paint_due)
		return 1;

	/* Checks child iframe windows that have not recorded and changed since last checked. */
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (window == page->window || window->detached || window->hidden || window->paint_recorded)
			continue;
		changed = page_paint_child_changed(page, window);
		if (changed)
			return 1;
	}

	/* Every visible window has recorded paint timing or remains unchanged since last check. */
	return 0;
}

/*
 * Records the current document and container snapshot for each unrecorded
 * visible child frame so virtual-clock rounds do not repaint unchanged empty
 * or hidden iframes repeatedly.
 */
void
page_paint_timing_mark_checked(
	struct page *page)
{
	struct bind_window *window;
	layout_unit width;
	layout_unit height;
	int visible;

	/* Only runs when the page has a window list. */
	if (page == NULL)
		return;

	/* Snapshots each still-unrecorded visible child iframe window. */
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (window == page->window || window->detached || window->hidden || window->paint_recorded)
			continue;
		window->paint_checked = 1;
		window->paint_checked_document = window->document;
		window->paint_checked_generation = 0U;
		window->paint_checked_images = 0U;
		window->paint_checked_scroll_x = 0.0;
		window->paint_checked_scroll_y = 0.0;
		if (window->document != NULL) {
			window->paint_checked_generation = window->document->generation;
			window->paint_checked_images = window->document->images_generation;
			window->paint_checked_scroll_x = window->document->scroll_x;
			window->paint_checked_scroll_y = window->document->scroll_y;
		}
		window->paint_checked_sheets = 0U;
		if (window->host.sheets_generation != NULL)
			window->paint_checked_sheets = window->host.sheets_generation(window->host.context);
		window->paint_checked_page_images = page->images_whole_generation;
		window->paint_checked_images_pixels = page->images_pixels_generation;
		window->paint_checked_canvas = page->canvas_generation;
		window->paint_checked_media = page->media_generation;
		window->paint_checked_media_picture = page->media_picture_generation;
		window->paint_checked_fonts = page->fonts_generation;
		window->paint_checked_fonts_hidden = page->fonts_hidden_generation;
		if (window->frame != NULL && window->frame->node.document == page->document && page->laid_out) {
			page_frame_box_state(page, &window->frame->node, &visible, &width, &height);
			window->paint_checked_frame_visible = visible;
			window->paint_checked_frame_width = (int32_t)width;
			window->paint_checked_frame_height = (int32_t)height;
		} else {
			window->paint_checked_frame_visible = -1;
			window->paint_checked_frame_width = 0;
			window->paint_checked_frame_height = 0;
		}
	}
}

/* Tells whether any repainted region contains an item that could produce visible content. */
static int
page_paint_regions_have_candidate(
	const struct wb_vector *regions)
{
	const struct paint_region *region;
	const struct paint_item *items;
	const struct paint_item *item;
	size_t region_index;
	size_t item_index;

	/* Checks each repainted region's items for text, non-gradient images, or videos. */
	for (region_index = 0U; region_index < regions->count; region_index++) {
		region = *(const struct paint_region *const *)wb_vector_at(regions, region_index);
		items = (const struct paint_item *)region->items.items;
		for (item_index = 0U; item_index < region->items.count; item_index++) {
			item = &items[item_index];
			if (item->masking != 0U)
				continue;
			if (item->kind == PAINT_TEXT || item->kind == PAINT_VIDEO)
				return 1;
			if (item->kind == PAINT_IMAGE && item->image != NULL && item->image->ramp.kind == IMG_RAMP_NONE)
				return 1;
		}
	}

	/* None of the repainted regions introduced any contentful candidate item. */
	return 0;
}

/* Tells whether an iframe element or an ancestor style change in the parent may alter its visibility or box. */
static int
page_paint_frame_touched(
	const struct page *page,
	const struct dom_element *element)
{
	const struct dom_node *node;
	uint32_t own_mask;
	uint32_t ancestor_mask;
	int needs_sheets;

	/* Stylesheet changes on the parent can reveal a previously hidden iframe. */
	if (page->styled_sheets != page->sheets_generation)
		return 1;
	needs_sheets = dom_change_needs_sheets(page->document);
	if (needs_sheets)
		return 1;

	/* Checks the iframe node itself for direct style, layout, or paint changes. */
	own_mask = DOM_CHANGED_STYLE | DOM_CHANGED_STYLE_SUBTREE | DOM_CHANGED_STYLE_DOUBT | DOM_CHANGED_LAYOUT | DOM_CHANGED_PAINT;
	if ((element->node.change & own_mask) != 0U)
		return 1;

	/* Checks ancestors for subtree or sibling style changes that can reach the iframe. */
	ancestor_mask = DOM_CHANGED_STYLE | DOM_CHANGED_STYLE_SUBTREE | DOM_CHANGED_STYLE_SIBLINGS | DOM_CHANGED_STYLE_DOUBT;
	for (node = element->node.parent; node != NULL; node = node->parent) {
		if ((node->change & ancestor_mask) != 0U)
			return 1;
	}

	/* Neither the iframe nor its ancestor styles changed. */
	return 0;
}

/* Tells whether an unrecorded child frame window changed since its last empty paint check. */
static int
page_paint_child_changed(
	struct page *page,
	const struct bind_window *window)
{
	uint64_t sheets;
	layout_unit width;
	layout_unit height;
	int visible;
	int touched;

	/* A child frame never checked yet always needs one check. */
	if (!window->paint_checked)
		return 1;
	if (window->paint_pending)
		return 1;

	/* Detects changes to the child document, its resources, or its scroll position. */
	if (window->document != window->paint_checked_document)
		return 1;
	if (window->document != NULL) {
		if (window->document->generation != window->paint_checked_generation)
			return 1;
		if (window->document->images_generation != window->paint_checked_images)
			return 1;
		if (window->document->scroll_x != window->paint_checked_scroll_x ||
		    window->document->scroll_y != window->paint_checked_scroll_y) {
			return 1;
		}
	}
	sheets = 0U;
	if (window->host.sheets_generation != NULL)
		sheets = window->host.sheets_generation(window->host.context);
	if (sheets != window->paint_checked_sheets)
		return 1;
	if (page->images_whole_generation != window->paint_checked_page_images ||
	    page->images_pixels_generation != window->paint_checked_images_pixels ||
	    page->canvas_generation != window->paint_checked_canvas ||
	    page->media_generation != window->paint_checked_media ||
	    page->media_picture_generation != window->paint_checked_media_picture ||
	    page->fonts_generation != window->paint_checked_fonts ||
	    page->fonts_hidden_generation != window->paint_checked_fonts_hidden) {
		return 1;
	}

	/* Checks whether the parent iframe element's box or styling changed. */
	if (window->frame != NULL && window->frame->node.document == page->document) {
		if (page->laid_out) {
			page_frame_box_state(page, &window->frame->node, &visible, &width, &height);
			if (visible != window->paint_checked_frame_visible ||
			    (int32_t)width != window->paint_checked_frame_width ||
			    (int32_t)height != window->paint_checked_frame_height) {
				return 1;
			}
		}
		touched = page_paint_frame_touched(page, window->frame);
		if (touched)
			return 1;
		return 0;
	}

	/* Nested iframes conservatively recheck when any frame became stale. */
	if (page->paint_frames_stale)
		return 1;

	/* Child frame and its container are unchanged since the last check. */
	return 0;
}

/* Tells whether a paint glyph's code point is whitespace (after stripping orientation flags). */
static int
page_paint_glyph_space(
	uint32_t code_point)
{
	/* Strips vertical-orientation flags from the glyph code point. */
	if (TEXT_GLYPH_IS_UPRIGHT(code_point))
		code_point -= TEXT_GLYPH_UPRIGHT;
	if (TEXT_GLYPH_IS_PLAIN(code_point))
		code_point -= TEXT_GLYPH_PLAIN;
	code_point = text_glyph_unsmall(code_point);

	/* Matches ASCII whitespace quickly. */
	if (code_point <= 0x20U) {
		if (code_point == 0x20U)
			return 1;
		if (code_point >= 0x09U && code_point <= 0x0DU)
			return 1;
		return 0;
	}

	/* Matches Unicode space separators and BOM. */
	if (code_point == 0xA0U ||
	    code_point == 0x1680U ||
	    (code_point >= 0x2000U && code_point <= 0x200AU) ||
	    code_point == 0x2028U ||
	    code_point == 0x2029U ||
	    code_point == 0x202FU ||
	    code_point == 0x205FU ||
	    code_point == 0x3000U ||
	    code_point == 0xFEFFU) {
		return 1;
	}
	return 0;
}

/* Tells whether a text, image, or video display item intersects the active clip and viewport. */
static int
page_paint_item_visible(
	const struct paint_item *item,
	const struct paint_scroll *scroll,
	layout_unit scroll_x,
	const struct page_paint_clip_box *clip_stack,
	unsigned clip_depth,
	const struct page_paint_transform *tx_stack,
	unsigned transformed_depth)
{
	const struct page_paint_clip_box *active_clip;
	const struct page_paint_clip_box *outer_clip;
	const struct page_paint_transform *tx;
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int64_t vx0;
	int64_t vy0;
	int64_t vx1;
	int64_t vy1;
	layout_unit item_scroll;
	int has_box;

	/* Computes the item's document-space bounding box. */
	has_box = page_paint_item_bounds(item, &left, &top, &right, &bottom);
	if (!has_box)
		return 0;

	/* Untransformed items test directly against the active viewport-relative clip rectangle. */
	if (transformed_depth == 0U) {
		active_clip = &clip_stack[clip_depth];
		if (active_clip->right <= active_clip->left || active_clip->bottom <= active_clip->top)
			return 0;
		item_scroll = paint_item_scroll(scroll, item);
		left -= (int64_t)scroll_x;
		right -= (int64_t)scroll_x;
		top -= (int64_t)item_scroll;
		bottom -= (int64_t)item_scroll;
		if (right <= active_clip->left || left >= active_clip->right)
			return 0;
		if (bottom <= active_clip->top || top >= active_clip->bottom)
			return 0;
		return 1;
	}

	/* Transformed items first clip against any enclosing clip in the same local space. */
	active_clip = &clip_stack[clip_depth];
	if (active_clip->transform_depth == transformed_depth) {
		if (active_clip->left > left)
			left = active_clip->left;
		if (active_clip->top > top)
			top = active_clip->top;
		if (active_clip->right < right)
			right = active_clip->right;
		if (active_clip->bottom < bottom)
			bottom = active_clip->bottom;
		if (right <= left || bottom <= top)
			return 0;
	}

	/* Maps the remaining local bounds into viewport space and tests against the outer clip. */
	tx = &tx_stack[transformed_depth];
	outer_clip = &clip_stack[tx->outer_clip];
	if (outer_clip->right <= outer_clip->left || outer_clip->bottom <= outer_clip->top)
		return 0;

	/* Inside a group seen in perspective, where it lands is not worked out: it is taken to be seen. */
	if (tx->unknown)
		return 1;
	page_paint_transform_bounds(tx, left, top, right, bottom, &vx0, &vy0, &vx1, &vy1);
	if (vx1 <= outer_clip->left || vx0 >= outer_clip->right)
		return 0;
	if (vy1 <= outer_clip->top || vy0 >= outer_clip->bottom)
		return 0;

	/* Succeeded: the item intersects the active clip and viewport. */
	return 1;
}

/* What page_paint_verify_kept lends: the page and the scene of its kept list. */
struct page_verify_args {
	struct page *page;
	const struct paint_scene *scene;
};

/* What page_paint_reframe lends: the page, the scene its list went into, and the scene made again. */
struct page_reframe_args {
	struct page *page;
	const struct paint_scene *old;
	struct paint_scene *made;
	int no_candidate;
};

/*
 * Paints again the frames painted into the scene the page's list went into and the runs around the boxes that changed,
 * and takes the maps of the groups of the boxes that turned, the only things that changed since
 * (page_paint_reframable): *out is a new scene with their new paintings in place of the old ones, under a new number of
 * the page's list, or NULL when none was painted differently (the scene stands).  Reports 0, or an error (EAGAIN when the
 * scene cannot be made so): the page is painted again then.
 */
int
page_paint_reframe(
	struct page *page,
	const struct paint_scene *old,
	struct paint_scene **out)
{
	struct page_reframe_args args;
	uint64_t generation;
	int64_t started;
	int64_t spent;
	int error;

	/* Only a scene of the layout that stands, whose frames and noted boxes alone moved on (the videos of frames' documents are noted by a whole paint). */
	*out = NULL;
	if (!page->laid_out || !page_paint_reframable(page) || page_media_in_frames(page))
		return EAGAIN;

	/* The frames painted on the style thread, as a paint does. */
	args.page = page;
	args.old = old;
	args.made = NULL;
	args.no_candidate = 0;
	started = wb_stats_now_us();
	page->painting++;
	error = page_lend(page, page_reframe_work, &args);
	page->painting--;
	wb_stats_add(WB_STAT_PAINT_US, wb_stats_now_us() - started);
	spent = wb_stats_now_us() - started;
	if (error != 0) {
		/* The page is painted again, and what this took is of the same update. */
		page->turn_cost_us += spent;
		return error;
	}

	/* The end of the update of a step of the animations that turn. */
	page_turn_measure_ends(page, spent);

	/*
	 * The scene shows the frames, the noted boxes, the canvases and the pictures as they are now, under a new number when it is new.
	 * A scene of a list that painted no frame asked for none: the frames the page keeps for its iframes stay (page_frames_prune takes
	 * the new number for the list it looked at).
	 */
	page->paint_frames_stale = 0;
	page_paint_moved_clear(page);
	if (args.made != NULL) {
		generation = portable_atomic_add_fetch(&page_paint_next, 1U, PORTABLE_RELAXED);
		if (old->list.slots.count == 0 && page->frames_pruned == page->paint_generation)
			page->frames_pruned = generation;
		page->paint_generation = generation;
		page->painted_canvas = page->canvas_generation;
		page->painted_images_pixels = page->images_pixels_generation;
		if (args.no_candidate) {
			page->paint_timing_generation = generation;
			page->paint_timing_canvas = page->canvas_generation;
			page->paint_timing_images = page->images_pixels_generation;
			page->paint_timing_media = page->media_picture_generation;
		}
	}
	css_engine_sweep_values(page->css);
	page_paint_timing_record(page, args.made != NULL ? &args.made->list : NULL);
	*out = args.made;
	return 0;
}

/* Paints each frame of a scene again (from the page's cache when it did not change) and makes the scene with them (a work lent by page_paint_reframe). */
static int
page_reframe_work(
	void *argument)
{
	struct page_reframe_args *args;
	layout_unit scroll;
	int error;

	/* The runs are painted where a whole paint would paint them, the boxes moved back after. */
	args = argument;
	scroll = page_paint_whole_enter(args->page);
	error = page_reframe_make(args);
	page_paint_whole_leave(args->page, scroll);

	/* Succeeded or not: what making the scene gave. */
	return error;
}

/* Makes the scene of page_reframe_work, the boxes placed for it. */
static int
page_reframe_make(
	struct page_reframe_args *args)
{
	const struct paint_frame_slot *slot;
	struct paint_frame **frames;
	const struct layout_box *turned[PAGE_MOVED_MAX];
	const struct layout_box *repaint[PAGE_REPAINT_MAX];
	const struct page_paint_moved *moved;
	struct paint_region **region;
	struct page *page;
	struct wb_vector regions;
	size_t turned_count;
	size_t repaint_count;
	size_t count;
	size_t index;
	enum page_cache_mode mode;
	int changed;
	int regions_candidate;
	int error;

	wb_vector_init(&regions, sizeof(struct paint_region *));
	page = args->page;
	count = args->old->list.slots.count;
	if (count == 0 && !page_paint_moves(page))
		return EAGAIN;
	frames = NULL;
	if (count != 0) {
		frames = calloc(count, sizeof(*frames));
		if (frames == NULL)
			return ENOMEM;
	}

	/* Each frame as the page paints it now, where the list painted it (a frame that now commits apart, or shows nothing, is left to a whole paint). */
	page->images_variant_clock++;
	changed = 0;
	error = 0;
	for (index = 0; index < count; index++) {
		slot = wb_vector_at(&args->old->list.slots, index);

		/* An iframe that painted nothing of the page's paints nothing still, or shows the same frame committed apart. */
		if (slot->frame == NULL) {
			if (page_frame_remote(page, slot->element, slot->width, slot->height, slot->zoom) != slot->remote) {
				error = EAGAIN;
				break;
			}
			if (slot->remote != 0)
				continue;
		} else if (page_frame_remote(page, slot->element, slot->width, slot->height, slot->zoom) != 0) {
			error = EAGAIN;
			break;
		}
		error = page_frame_paint(page, slot->element, slot->width, slot->height, slot->zoom, &frames[index]);
		if (error != 0)
			break;
		if (frames[index] != slot->frame) {
			if (frames[index] == NULL || slot->frame == NULL) {
				error = EAGAIN;
				break;
			}
			changed = 1;
		}
	}

	/* The boxes that turned take new maps, the others are painted again with the runs around them. */
	turned_count = 0;
	repaint_count = 0;
	for (index = 0; index < page->paint_moved_count; index++) {
		moved = &page->paint_moved[index];
		if (moved->turned)
			turned[turned_count++] = moved->box;
		else
			repaint[repaint_count++] = moved->box;
	}
	if (error == 0 && repaint_count != 0)
		error = page_reframe_regions(page, args->old, repaint, repaint_count, &regions);

	/* The scene with the new paintings, maps and runs (the scene holds what it keeps). */
	if (error == 0 && (changed || page_paint_moves(page)))
		error = paint_scene_reframe(args->old, &page->text, frames, turned, turned_count, &regions, &page->layout, &args->made);
	for (index = 0; index < count; index++)
		paint_frame_release(frames[index]);
	free(frames);

	/* With the cache being verified, a scene made again is compared with the page painted whole, which takes its place when they differ. */
	mode = page_cache_mode();
	if (error == 0 && args->made != NULL && mode == PAGE_CACHE_VERIFY) {
		error = page_paint_verify_scene(page, args->made);
		if (error != 0) {
			paint_scene_release(args->made);
			args->made = NULL;
		}
	}

	/* The runs the scene shows now stand where they were painted in the list; the scene holds its own references. */
	if (error == 0 && args->made != NULL) {
		paint_regions_settle(paint_scene_root(args->old), &regions);

		/* Carries the no-candidate memo forward when none of the repainted regions introduced a candidate. */
		if (page->paint_timing_checked &&
		    page->paint_timing_no_candidate &&
		    page->paint_timing_generation == page->paint_generation) {
			regions_candidate = page_paint_regions_have_candidate(&regions);
			if (!regions_candidate)
				args->no_candidate = 1;
		}
	}
	for (index = 0; index < regions.count; index++) {
		region = wb_vector_at(&regions, index);
		paint_region_release(*region);
	}
	wb_vector_release(&regions);

	/* A change that could not be painted apart is painted whole. */
	if (error == EAGAIN && repaint_count != 0)
		wb_stats_add(WB_STAT_PAINT_REGION_REFUSED_COUNT, 1);
	if (error != 0)
		return error;

	/* Succeeded: the scene is made again, or stands. */
	return 0;
}

/*
 * Paints again, into regions, the runs of the page's list around the boxes that changed otherwise than turning, as a
 * whole paint would paint them now.  Returns 0, EAGAIN when they cannot be painted apart (the focus ring, the caret or
 * the place of a scroller stands over one of them, or paint_regions_make says so), or an error.
 */
static int
page_reframe_regions(
	struct page *page,
	const struct paint_scene *old,
	const struct layout_box *const *boxes,
	size_t count,
	struct wb_vector *regions)
{
	const struct paint_list *listed;
	int marked;
	int error;

	/* The marks drawn after the list stay where they were: they are not to be over what is painted again. */
	listed = paint_scene_root(old);
	if (listed->cuts != NULL && listed->cuts->tail) {
		marked = page_paint_marks_over(page, boxes, count);
		if (marked)
			return EAGAIN;
	}

	/* The focus and the pressed range as a whole paint takes them. */
	page_paint_states(page);

	/* The runs. */
	error = paint_regions_make(listed, &page->layout, boxes, count, regions);
	page_highlights_release(&page->layout);
	if (error != 0)
		return error;

	/* Succeeded: the runs are painted. */
	return 0;
}

/* Tells whether the focused element's box or the box of the scroller shown is one of the boxes or inside one. */
static int
page_paint_marks_over(
	struct page *page,
	const struct layout_box *const *boxes,
	size_t count)
{
	const struct dom_element *focused;
	int over;

	/* The ring and the caret of the focused element. */
	focused = page_focused_element(page);
	over = 0;
	if (focused != NULL)
		over = page_paint_node_inside(page, &focused->node, boxes, count);

	/* The thumbs of the scroller moved last (the page's own viewport's are not in the list). */
	if (!over && page->scroll_shown != NULL && page->scroll_shown != &page->document->node)
		over = page_paint_node_inside(page, page->scroll_shown, boxes, count);
	return over;
}

/* Tells whether the box of a node, or of the nearest node above it that has one, is one of the boxes or inside one. */
static int
page_paint_node_inside(
	const struct page *page,
	const struct dom_node *node,
	const struct layout_box *const *boxes,
	size_t count)
{
	const struct layout_box *box;
	size_t index;

	/* The box of the node, or of one above it. */
	box = NULL;
	for (; node != NULL; node = node->parent) {
		box = layout_box_of(&page->layout, node);
		if (box != NULL)
			break;
	}

	/* That box and the ones around it. */
	for (; box != NULL; box = box->parent) {
		for (index = 0; index < count; index++) {
			if (boxes[index] == box)
				return 1;
		}
	}

	/* None of them holds it. */
	return 0;
}

/*
 * Compares a scene made again with the page painted whole into a list of its own, without changing what the page painted
 * (a verify).  The two are compared where the drawing puts their items at the scroll the page is laid out for.  Reports 0
 * when they draw the same, EAGAIN when they differ (told on standard error and counted), or an error.
 */
int
page_paint_verify_scene(
	struct page *page,
	const struct paint_scene *scene)
{
	struct paint_list whole;
	const struct paint_item *item;
	const char *name;
	layout_unit scroll_y;
	layout_unit painted_scroll;
	layout_unit scene_baked;
	layout_unit whole_baked;
	size_t at;
	size_t grown;
	uint32_t pin;
	int was_verifying;
	int error;

	/* The list a whole paint would make, its inline svg pictures drawn later as there. */
	page_paint_states(page);
	memset(&whole, 0, sizeof(whole));
	was_verifying = page->gate_verifying;
	page->gate_verifying = 1;
	page->images_svg_list = 1;
	error = paint_build(&whole, &page->layout);
	page_highlights_release(&page->layout);
	page->images_svg_list = 0;
	page->gate_verifying = was_verifying;
	if (error != 0)
		return error;

	/* The focus ring, the caret and the scroller's place over it. */
	error = page_paint_frame_focus(page, &whole, &page->layout, page->document);
	if (error != 0) {
		paint_release(&whole);
		return error;
	}

	/* The two, item by item, where the drawing puts them at the scroll the tree is placed for. */
	page->cache.scenes++;
	scroll_y = page->layout.sticky_scroll;
	painted_scroll = page->painted_scroll_y;
	grown = 0;
	name = paint_scene_differs(scene, &whole, scroll_y, &at, &grown);
	page->cache.scene_grown += grown;

	/* The pin of the item that differs and how far each side had moved its box, for the line that tells it. */
	pin = 0;
	scene_baked = 0;
	whole_baked = 0;
	if (name != NULL && at < scene->list.items.count) {
		item = wb_vector_at(&scene->list.items, at);
		pin = item->pin;
		if (pin < scene->list.pin_count)
			scene_baked = scene->list.pins[pin].baked;
		if (pin < whole.pin_count)
			whole_baked = whole.pins[pin].baked;
	}
	paint_release(&whole);
	if (name == NULL)
		return 0;

	/* A difference, told and counted. */
	page->cache.mismatches++;
	if (at == SIZE_MAX)
		fprintf(stderr, "layout-cache: scene mismatch at=- field=%s pin=%u baked=%d/%d scroll=%d/%d\n",
		    name, pin, scene_baked, whole_baked, painted_scroll, scroll_y);
	else
		fprintf(stderr, "layout-cache: scene mismatch at=%zu field=%s pin=%u baked=%d/%d scroll=%d/%d\n",
		    at, name, pin, scene_baked, whole_baked, painted_scroll, scroll_y);
	return EAGAIN;
}

/*
 * Compares the scene of a list kept over a scroll with the page painted whole
 * (page_paint_verify_scene), on the style thread, as a paint is made.
 */
int
page_paint_verify_kept(
	struct page *page,
	const struct paint_scene *scene)
{
	struct page_verify_args args;
	int error;

	/* The copies of the custom highlights are made by script, before the style thread is lent the page. */
	page_highlights_refresh(page);

	/* The page painted apart there. */
	args.page = page;
	args.scene = scene;
	page->painting++;
	error = page_lend(page, page_paint_verify_work, &args);
	page->painting--;

	/* Whether the two draw the same. */
	return error;
}

/* Compares a kept scene with the page painted whole (a work lent by page_paint_verify_kept). */
static int
page_paint_verify_work(
	void *argument)
{
	struct page_verify_args *args;
	layout_unit scroll;
	int error;

	/* The comparison, the boxes placed as a whole paint places them. */
	args = argument;
	scroll = page_paint_whole_enter(args->page);
	error = page_paint_verify_scene(args->page, args->scene);
	page_paint_whole_leave(args->page, scroll);
	return error;
}

/*
 * Takes the place of page_paint when the display list stood (page_paint_kept):
 * the shared style values no kept style holds any more go all the same.
 */
void
page_paint_skip(
	struct page *page)
{
	/* The same sweep page_paint ends with. */
	css_engine_sweep_values(page->css);

	/* A step of the animations that turn which showed nothing new ends here. */
	page_turn_measure_ends(page, 0);
}

/*
 * Takes the renewal of the scene the page's list went into (page_paint_pixels_only): the list shows the canvases, the
 * videos and the pictures' pixels as they are now, under a new number, and the shared style values go as after a paint.
 */
void
page_paint_pixels_taken(
	struct page *page)
{
	uint64_t generation;

	/*
	 * The new number, which page_frames_prune takes for the list it had looked at (no painting asked for frames since,
	 * as the renewed scene holds the same ones): the frames the page keeps for its iframes stay.
	 */
	generation = portable_atomic_add_fetch(&page_paint_next, 1U, PORTABLE_RELAXED);
	if (page->frames_pruned == page->paint_generation)
		page->frames_pruned = generation;
	page->paint_generation = generation;
	page->painted_canvas = page->canvas_generation;
	page->painted_media_picture = page->media_picture_generation;
	page->painted_images_pixels = page->images_pixels_generation;
	css_engine_sweep_values(page->css);
}

/*
 * Takes the pixels that came to the canvases, the videos' pictures and the pictures while the scene the page's list
 * went into already shows them (paint_scene_renew found no picture changed), or while the list waits to go into a scene
 * (page_paint_pixels_follow, its items point at the records the pixels went into): the list stands, its number with it.
 */
void
page_paint_pixels_same(
	struct page *page)
{
	/* The drawings and pictures since are in the scene, or will be in the one made of the list (whose videos' pictures did not move: page_paint_pixels_follow). */
	page->painted_canvas = page->canvas_generation;
	page->painted_media_picture = page->media_picture_generation;
	page->painted_images_pixels = page->images_pixels_generation;
}

/*
 * Tells whether boxes changed since the display list was made that the scene
 * made of it is to take (page_paint_moved_note).
 */
int
page_paint_moves(
	const struct page *page)
{
	/* One of them or more. */
	return page->paint_moved_count != 0;
}

/*
 * Notes a box that changed since the display list was made: turned (its
 * transform's map alone did), or painted again.  A box noted before is
 * painted again when either change paints it again.  Returns 0, or EAGAIN
 * when there is no room for it: the notes are cleared and the list is to be
 * painted whole.
 */
int
page_paint_moved_note(
	struct page *page,
	const struct layout_box *box,
	int turned)
{
	size_t index;

	/* Noted before. */
	for (index = 0; index < page->paint_moved_count; index++) {
		if (page->paint_moved[index].box != box)
			continue;
		if (!turned)
			page->paint_moved[index].turned = 0;
		return 0;
	}

	/* No room left. */
	if (page->paint_moved_count == PAGE_MOVED_MAX) {
		page_paint_moved_clear(page);
		return EAGAIN;
	}

	/* Succeeded: the box is noted. */
	page->paint_moved[page->paint_moved_count].box = box;
	page->paint_moved[page->paint_moved_count].turned = turned;
	page->paint_moved_count++;
	return 0;
}

/*
 * Forgets the boxes noted since the display list was made.
 */
void
page_paint_moved_clear(
	struct page *page)
{
	/* None noted. */
	page->paint_moved_count = 0;
}

/*
 * Throws the display list away, with the boxes noted against it (a list a
 * scene took holds nothing here).
 */
void
page_paint_drop(
	struct page *page)
{
	/* The list and the notes about it. */
	paint_release(&page->paint);
	page->painted = 0;
	page->paint_skipped_hidden = 0;
	page->frame_paint_skipped_hidden = 0;
	page->frame_paint_unrecorded = 0;
	page->paint_timing_checked = 0;
	page->paint_timing_no_candidate = 0;
	page_paint_moved_clear(page);
}

/*
 * Asks that the display list be kept when a scroll only moves the boxes that
 * stay with the viewport, for a view whose drawing moves them by their pins.
 * To be told before the page is first painted.
 */
void
page_set_paint_follow(
	struct page *page,
	int follow)
{
	/* The next paintings note their pins. */
	page->paint_follow = follow;
}

/*
 * Takes a move of the boxes that stay with the viewport (moved says whether
 * the sticky pass moved any): the display list stands when the drawing can
 * move its items there by their pins, and is dropped to be painted again
 * when not (a list painted again places its boxes at the whole scroll, so
 * that a fraction of the scroll is left to the pins).
 */
void
page_paint_scrolled(
	struct page *page,
	int moved)
{
	int held;
	int follows;

	/* Without a list nothing is left behind. */
	if (!page->painted)
		return;

	/* No box moved, and the list stands where it was: it has its boxes where they are. */
	if (!moved) {
		if (!page->paint_follow)
			return;
		held = page_paint_pins_held(page);
		if (held)
			return;
	}

	/* The drawing moves the list's items to where the boxes are now. */
	follows = page_paint_follows(page);
	if (follows) {
		wb_stats_add(WB_STAT_PAINT_FOLLOW_COUNT, 1);
		return;
	}

	/* It cannot: the list is painted again. */
	if (page->paint_follow)
		wb_stats_add(WB_STAT_PAINT_FOLLOW_REFUSED_COUNT, 1);
	page_paint_drop(page);
}

/* Notes what the list just painted stands for, for the scrolls that only move the boxes that stay with the viewport. */
static void
page_paint_note(
	struct page *page)
{
	uint32_t index;
	int error;

	/* Why its items may not be moved, and the scroll its boxes were placed for. */
	page->painted_pin_flags = page->paint.pin_flags;
	page->painted_apart = page->paint.pins_apart;
	page->painted_scroll_x = page->layout.sticky_scroll_x;
	page->painted_scroll_y = page->layout.sticky_scroll;

	/* The pins it was painted with (a list that is never kept needs none). */
	wb_vector_clear(&page->painted_pins);
	if (!page->paint_follow)
		return;
	for (index = 0; index < page->layout.pin_count; index++) {
		error = wb_vector_push(&page->painted_pins, &page->layout.pins[index]);
		if (error != 0) {
			page->painted_apart = 1;
			return;
		}
	}
}

/* Tells whether every box that stays with the viewport is still moved as it was when the list was painted. */
static int
page_paint_pins_held(
	const struct page *page)
{
	const struct layout_pin *painted;
	uint32_t index;

	/* As many pins, each with its box where the painting had it. */
	if (page->painted_pins.count != page->layout.pin_count)
		return 0;
	painted = page->painted_pins.items;
	for (index = 0; index < page->layout.pin_count; index++) {
		if (painted[index].baked != page->layout.pins[index].baked)
			return 0;
	}

	/* Succeeded: none moved since. */
	return 1;
}

/* Tells whether the drawing, moving the list's items by their pins, draws what painting the page again would. */
static int
page_paint_follows(
	const struct page *page)
{
	int follows;

	/* A list that may be moved at all, painted with pins to move it by, and no scroll across since. */
	if (!page->paint_follow || page->painted_pin_flags != 0U || page->painted_apart)
		return 0;
	if (page->painted_scroll_x != page->layout.sticky_scroll_x)
		return 0;
	if (page->painted_pins.count != page->layout.pin_count)
		return 0;

	/* Each pin moves its box to where the tree has it now. */
	follows = layout_pins_follow(page->painted_pins.items, page->layout.pins, page->layout.pin_count, page->layout.sticky_scroll);
	return follows;
}

/*
 * Builds the display list of the laid out page (a work lent by page_paint).
 * A list that may be kept over scrolls is painted with the boxes that stay
 * with the viewport placed at the whole pixel at or above the scroll
 * (layout_whole_scroll), so that what the painting puts on whole pixels
 * stands as at a scroll of 0; the drawing moves them on by the fraction by
 * their pins.  A list whose pins turn out not to move it is painted again
 * with the boxes where they are.
 */
static int
page_paint_work(
	void *argument)
{
	struct page *page;
	layout_unit scroll;
	layout_unit at;
	int whole;
	int shown;
	int picker;
	int bubble;
	int error;

	/* Whether the boxes are placed at a whole scroll to be painted: only for a list that may be moved by its pins. */
	page = argument;
	scroll = page->layout.sticky_scroll;
	whole = 0;
	if (page->paint_follow && page->layout.sticky_count != 0 && page->layout.pin_flags == 0U && !page->painted_apart &&
	    scroll % LAYOUT_UNIT != 0) {
		/* Not while a view transition, a select's picker or a validation bubble is drawn at the page's own scroll. */
		shown = page->layout.transition != NULL && page->layout.transition->show;
		picker = page_picker_shown(page);
		bubble = page_bubble_shown(page);
		whole = !shown && !picker && !bubble;
	}

	/* The painting, the boxes moved back after it whether it was made or not. */
	if (whole) {
		at = layout_whole_scroll(scroll);
		(void)layout_sticky_apply(&page->layout, page->layout.sticky_scroll_x, at);
	}
	error = page_paint_make(page);
	if (!whole)
		return error;
	(void)layout_sticky_apply(&page->layout, page->layout.sticky_scroll_x, scroll);

	/* A list its pins may not move is painted again with the boxes where they are now. */
	if (error == 0 && page->painted_apart) {
		paint_release(&page->paint);
		page->painted = 0;
		error = page_paint_make(page);
	}
	return error;
}

/*
 * Moves the boxes that stay with the viewport to the whole scroll to paint a
 * part of a list that was painted so (one painted at the page's scroll has
 * them stay), and gives the scroll they are moved back to
 * (page_paint_whole_leave).
 */
static layout_unit
page_paint_whole_enter(
	struct page *page)
{
	layout_unit scroll;
	layout_unit at;

	/* The boxes of a list kept at another scroll. */
	scroll = page->layout.sticky_scroll;
	if (page->paint_follow && page->painted_scroll_y != scroll) {
		at = layout_whole_scroll(scroll);
		(void)layout_sticky_apply(&page->layout, page->layout.sticky_scroll_x, at);
	}

	/* The scroll the boxes stood at. */
	return scroll;
}

/* Moves the boxes back to the scroll page_paint_whole_enter found them at. */
static void
page_paint_whole_leave(
	struct page *page,
	layout_unit scroll)
{
	/* Nothing to move when they never left. */
	(void)layout_sticky_apply(&page->layout, page->layout.sticky_scroll_x, scroll);
}

/*
 * Walks the layout into a new list with its focus ring, caret and the marks
 * over them, and notes it as the page's.
 */
static int
page_paint_make(
	struct page *page)
{
	int error;

	/* Walks the layout into a new list. */
	page->images_variant_clock++;
	page->images_svg_list = 1;
	page_paint_states(page);
	page_roll_choose(page);
	error = paint_build(&page->paint, &page->layout);
	page->images_svg_list = 0;
	page_highlights_release(&page->layout);
	if (error != 0)
		return error;
	page->painted = 1;
	page_paint_note(page);
	page->paint_generation = portable_atomic_add_fetch(&page_paint_next, 1U, PORTABLE_RELAXED);
	page->paint_taken = 0;
	page->paint_frames_stale = 0;
	page_paint_moved_clear(page);
	page->painted_media = page->media_generation;
	page->painted_media_picture = page->media_picture_generation;
	page->painted_canvas = page->canvas_generation;
	page->painted_images_pixels = page->images_pixels_generation;
	page->painted_fonts_hidden = page->fonts_hidden_generation;
	page->painted_pdf = page->pdf_generation;
	page->paint_pixels_dropped = 0;

	/* The focus ring over it, when the keyboard put the focus somewhere. */
	error = page_paint_focus(page);
	if (error != 0)
		return error;

	/* The caret of a focused text control. */
	error = page_paint_caret(page);
	if (error != 0)
		return error;

	/* The selection's highlight, or an editing host's caret. */
	error = page_paint_editing(page, &page->paint, &page->layout, page->document);
	if (error != 0)
		return error;

	/* The place of the scroller the person moved last, over everything. */
	error = page_paint_scroll_shown(page, &page->paint, &page->layout, page->document);
	if (error != 0)
		return error;

	/* The picker of a select, over the page and all that is drawn on it. */
	error = page_picker_paint(page);
	if (error != 0)
		return error;

	/* The message of an invalid control, over everything. */
	error = page_bubble_paint(page);
	if (error != 0)
		return error;

	/* Succeeded: the page has its display list. */
	return 0;
}

/* Gives the tree the states of the page the painting reads: the focused element while the view has the focus, the slider pressed, what is composed and a kana input's caret. */
static void
page_paint_states(
	struct page *page)
{
	/* A list that may be kept over scrolls says whether its pins may move it. */
	page->layout.check_pins = page->paint_follow;

	/* The element the focus is on. */
	page->layout.focused = NULL;
	if (page->window_focused)
		page->layout.focused = page_focused_element(page);

	/* The slider pressed. */
	page->layout.range_pressed = page->range_pressed;

	/* What an input method composes in an editing host, and the caret of a kana input. */
	page_compose_marks(page, &page->layout, page->document);
	page_caret_block(page, &page->layout, page->document);

	/* The custom highlights over the texts, until the painting that asked releases them. */
	page_highlights_make(page, page->css, &page->layout, page->window);
}

/*
 * Makes the scroller of the page's document the person moved last the one
 * whose content the drawing may move, with its pins (layout/roll.c), or none:
 * a scroller that is gone is forgotten.  Without memory for the pins the page
 * is painted with none.
 */
static void
page_roll_choose(
	struct page *page)
{
	const struct layout_box *box;
	struct dom_node *node;
	unsigned flags;
	int connected;

	/* A scroller no longer in the page's document is forgotten. */
	node = page->roll_node;
	if (node != NULL) {
		connected = dom_is_connected(node);
		if (!connected || node->document != page->document) {
			page->roll_node = NULL;
			node = NULL;
		}
	}

	/* Without one with a box of its own, the drawing moves nothing. */
	page->layout.roll_room[0] = 0;
	page->layout.roll_room[1] = 0;
	box = NULL;
	if (node != NULL)
		box = layout_box_of(&page->layout, node);
	if (box == NULL || box->node != node) {
		(void)layout_roll_apply(&page->layout, NULL, 0U);
		return;
	}

	/* The scroller's pins, or the reason the page does not let the drawing move it. */
	flags = page_roll_flags(page, box);
	(void)layout_roll_apply(&page->layout, box, flags);
	page_roll_room(page);
}

/*
 * Gives the rolled scroller more room to be painted the way the person moves
 * it, for a while after the last move, so that the drawing has content to show
 * there.
 */
static void
page_roll_room(
	struct page *page)
{
	const struct dom_element *element;
	struct page_scroll_state state;
	uint64_t now;
	double room;
	int scrolls;

	/* Only just after a move. */
	now = wb_os_monotonic_ns();
	if (now - page->roll_moved_ns >= PAGE_ROLL_ROOM_NS)
		return;

	/* As much again as it shows, within bounds. */
	element = (const struct dom_element *)page->roll_node;
	scrolls = page_user_scroll_range(&page->layout, element, &state);
	if (scrolls == 0)
		return;
	room = state.height;
	if (room < PAGE_ROLL_ROOM_LEAST)
		room = PAGE_ROLL_ROOM_LEAST;
	if (room > PAGE_ROLL_ROOM_MOST)
		room = PAGE_ROLL_ROOM_MOST;

	/* The side it moves toward. */
	page->layout.roll_room[page->roll_way] = layout_place_from_px((float)room);
}

/*
 * Reports the scroller of the page's document the drawing may move, as it is
 * now.
 */
void
page_roll_state(
	const struct page *page,
	struct page_roll *roll)
{
	const struct dom_element *element;
	struct page_scroll_state state;
	int scrolls;

	/* Nothing to say without a scroller the person moved. */
	memset(roll, 0, sizeof(*roll));
	if (page->roll_node == NULL)
		return;
	roll->turn = page->roll_turn;

	/* The program's gesture moves it ahead unless a picker has it or a listener may cancel its wheel. */
	if (page->scroll_latch == page->roll_node && page->picker_gesture == 0U && !page->roll_waits)
		roll->gesture = page->scroll_gesture;

	/* Where it is and how far the person may move it. */
	element = (const struct dom_element *)page->roll_node;
	scrolls = page_user_scroll_range(&page->layout, element, &state);
	if (scrolls == 0)
		return;
	roll->y = layout_place_from_px((float)state.y);
	roll->low = layout_place_from_px((float)state.low_y);
	roll->high = layout_place_from_px((float)state.high_y);
}

/*
 * Tells why the drawing may not move the content of a scroller of the page's
 * document by the person's distance (LAYOUT_ROLL_TRANSITION,
 * LAYOUT_ROLL_PAGE), or 0.
 */
static unsigned
page_roll_flags(
	struct page *page,
	const struct layout_box *box)
{
	const struct dom_element *element;
	const struct page_scroll_motion *motion;
	struct page_scroll_state state;
	int scrolls;
	int shown;

	/* While a view transition is shown the page is drawn by its images. */
	if (page->layout.transition != NULL && page->layout.transition->show)
		return LAYOUT_ROLL_TRANSITION;

	/* The person must be able to move it down or up, and not across. */
	element = (const struct dom_element *)page->roll_node;
	scrolls = page_user_scroll_range(&page->layout, element, &state);
	if (scrolls == 0 || state.high_y <= state.low_y || state.high_x > state.low_x)
		return LAYOUT_ROLL_PAGE;

	/* A box whose content is not boxes of its own (a control, lines of text), or that snaps. */
	if (box->kind != LAYOUT_BLOCK || box->control != DOM_CONTROL_NONE || box->children_inline)
		return LAYOUT_ROLL_PAGE;
	if (box->style->scroll_snap_type != CSS_SNAP_NONE)
		return LAYOUT_ROLL_PAGE;

	/* A scroll that moves by itself, and a picker or a bubble placed over the page. */
	motion = page_scroll_motion_find(page, page->roll_node);
	shown = page_picker_shown(page) || page_bubble_shown(page);
	if (motion != NULL || shown)
		return LAYOUT_ROLL_PAGE;

	/* The drawing may move it. */
	return 0U;
}

/*
 * Writes the document's title (its first <title> element's text, with
 * whitespace collapsed and trimmed) as UTF-8; empty when there is none.
 */
int
page_title(
	const struct page *page,
	struct wb_buffer *out)
{
	const struct dom_node *title;
	struct wb_units text;
	struct wb_units collapsed;
	uint16_t unit;
	size_t index;
	int space;
	int error;

	/* The first <title> in the document. */
	title = page_find_title(&page->document->node, 0);
	if (title == NULL)
		return 0;

	/* Its text. */
	wb_units_init(&text);
	wb_units_init(&collapsed);
	error = page_text_of(title, &text);

	/* Each run of whitespace becomes one space, and none at either end. */
	space = 0;
	for (index = 0; error == 0 && index < text.length; index++) {
		unit = text.data[index];

		/* A whitespace character is remembered until something follows it. */
		if (unit == 0x20U ||
		    unit == 0x09U ||
		    unit == 0x0aU ||
		    unit == 0x0cU ||
		    unit == 0x0dU) {
			space = 1;
			continue;
		}

		/* The space before a character, when there is text before it. */
		if (space && collapsed.length != 0)
			error = wb_units_append_code_point(&collapsed, 0x20U);
		space = 0;

		/* The character itself. */
		if (error == 0)
			error = wb_units_append(&collapsed, &text.data[index], 1);
	}

	/* The UTF-8 of the collapsed text. */
	if (error == 0)
		error = wb_units_to_utf8(collapsed.data, collapsed.length, out);
	wb_units_release(&text);
	wb_units_release(&collapsed);
	if (error != 0)
		return error;

	/* Succeeded: the title is written. */
	return 0;
}

/*
 * Writes the document tree in html5lib's test format.
 */
int
page_dump_dom(
	const struct page *page,
	struct wb_buffer *out)
{
	int error;

	/* Dumps the document's children. */
	error = page_dump_node(&page->document->node, 0, out);
	if (error != 0)
		return error;

	/* Succeeded: the tree is in the buffer. */
	return 0;
}

/*
 * Writes every element's computed style, one line each, indented by depth.
 */
int
page_dump_style(
	struct page *page,
	struct wb_buffer *out)
{
	struct dom_node *node;
	int error;

	/* The style sheets as the document and its fetched sheets are now. */
	error = page_update_styles(page);
	if (error != 0)
		return error;

	/* Styles from each element child of the document. */
	for (node = page->document->node.first_child; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		error = page_dump_style_node(page, (struct dom_element *)node, NULL, 0, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the styles are in the buffer. */
	return 0;
}

/*
 * Tells whether a query container the styles of an engine used has another
 * size (by more than half a pixel) in a tree laid out with them, or none.
 */
static int
page_containers_moved(
	const struct css_engine *engine,
	const struct layout_tree *tree)
{
	const struct dom_element *container;
	const struct layout_box *box;
	float width;
	float height;
	float difference;
	size_t count;
	size_t index;

	/* Each container the engine used. */
	count = css_engine_container_uses(engine);
	for (index = 0; index < count; index++) {
		css_engine_container_use(engine, index, &container, &width, &height);
		box = layout_box_of(tree, &container->node);
		if (box == NULL)
			return 1;

		/* Its width or its height moved, where the styles may ask for it (a container of the inline size alone gives one of the two). */
		difference = width < 0.0f ? 0.0f : layout_to_px(box->width) - width;
		if (difference > 0.5f || difference < -0.5f)
			return 1;
		if (height < 0.0f)
			continue;
		difference = layout_to_px(box->height) - height;
		if (difference > 0.5f || difference < -0.5f)
			return 1;
	}

	/* Every container is as the styles used it. */
	return 0;
}

/*
 * Gives a frame's cascade the sizes of the query containers of a tree of its
 * document, and retires the styles it keeps that were made with others.
 * Reports 0, or ENOMEM (the cascade has none then).
 */
int
page_child_containers_note(
	struct css_engine *engine,
	const struct layout_tree *tree)
{
	struct wb_vector sizes;
	int error;

	/* The tree's sizes, kept by the engine. */
	wb_vector_init(&sizes, sizeof(struct css_container_size));
	error = page_containers_note(&sizes, tree);
	if (error == 0)
		error = css_engine_set_container_sizes(engine, sizes.items, sizes.count);
	wb_vector_release(&sizes);
	if (error != 0)
		return error;

	/* The styles made with other sizes, or none, are computed again when asked. */
	(void)css_engine_containers_retire(engine, css_engine_container_size, engine);

	/* Succeeded: the cascade measures the tree's containers. */
	return 0;
}

/* Tells whether two tables of containers' sizes, ordered by element, name the same elements at the same sizes. */
static int
page_containers_same(
	const struct wb_vector *first,
	const struct wb_vector *second)
{
	const struct css_container_size *one;
	const struct css_container_size *other;
	size_t index;

	/* As many of them. */
	if (first->count != second->count)
		return 0;

	/* Each the same element at the same size. */
	for (index = 0; index < first->count; index++) {
		one = wb_vector_at(first, index);
		other = wb_vector_at(second, index);
		if (one->element != other->element || one->width != other->width || one->height != other->height)
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

/*
 * Tells how many nodes deep the outermost container is that two tables of
 * containers' sizes, ordered by element, do not name at the same size
 * (SIZE_MAX when they are the same).
 */
static size_t
page_containers_depth(
	const struct wb_vector *before,
	const struct wb_vector *after)
{
	const struct css_container_size *one;
	const struct css_container_size *other;
	const struct dom_node *node;
	size_t first;
	size_t index;
	size_t least;
	size_t depth;

	/* Each container of the second table, with the first's entry of the same element; one gone from the first moved nothing. */
	least = SIZE_MAX;
	first = 0;
	for (index = 0; index < after->count; index++) {
		other = wb_vector_at(after, index);
		one = NULL;
		while (first < before->count) {
			one = wb_vector_at(before, first);
			if ((uintptr_t)one->element >= (uintptr_t)other->element)
				break;
			one = NULL;
			first++;
		}
		if (one != NULL && one->element == other->element && one->width == other->width && one->height == other->height)
			continue;

		/* How deep it is. */
		depth = 0;
		for (node = &other->element->node; node != NULL; node = dom_flat_parent(node))
			depth++;
		if (depth < least)
			least = depth;
	}

	/* Reports the outermost's. */
	return least;
}

/*
 * Notes the sizes of the query containers of a layout's tree in sizes (struct
 * css_container_size), ordered by the element's address.  The first box of an
 * element in tree order gives its size, as layout_box_of takes it.  Without
 * memory none is noted and ENOMEM is reported.
 */
static int
page_containers_note(
	struct wb_vector *sizes,
	const struct layout_tree *tree)
{
	struct css_container_size *noted;
	struct css_container_size *kept;
	size_t index;
	size_t count;
	int error;

	/* The sizes of the last tree go. */
	wb_vector_clear(sizes);
	if (tree->root == NULL)
		return 0;

	/* Every container's box, in tree order. */
	error = page_containers_walk(sizes, tree->root, 0);
	if (error != 0) {
		wb_vector_clear(sizes);
		return error;
	}

	/* Nothing to order. */
	if (sizes->count == 0)
		return 0;

	/* Orders them by element, then drops all but the first box of each. */
	noted = wb_vector_at(sizes, 0);
	qsort(noted, sizes->count, sizeof(*noted), page_containers_order);
	count = 1;
	for (index = 1; index < sizes->count; index++) {
		kept = &noted[count - 1U];
		if (noted[index].element == kept->element)
			continue;
		noted[count] = noted[index];
		count++;
	}
	sizes->count = count;

	/* Succeeded: the table is the tree's. */
	return 0;
}

/* Appends the query containers of a box and its descendants to sizes, down to the depth layout_box_of looks. */
static int
page_containers_walk(
	struct wb_vector *sizes,
	const struct layout_box *box,
	int depth)
{
	struct css_container_size size;
	const struct layout_box *whole;
	const struct layout_box *child;
	int error;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Passes by a box with no query container in it or below it. */
	if ((box->within & (LAYOUT_WITHIN_CONTAINER | LAYOUT_WITHIN_UNKNOWN)) == 0U)
		return 0;

	/* Counts the box the walk looks at. */
	wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);

	/* An element's box whose style makes it a container (a part of a split box stands for the split box). */
	if (box->style != NULL && box->style->container_type != CSS_CONTAINER_NORMAL && box->node != NULL && box->node->type == DOM_ELEMENT) {
		whole = box;
		if (box->split_of != NULL)
			whole = box->split_of;
		size.element = (const struct dom_element *)box->node;
		size.width = layout_to_px(whole->width);
		size.height = layout_to_px(whole->height);
		size.order = (uint32_t)sizes->count;
		error = wb_vector_push(sizes, &size);
		if (error != 0)
			return error;
	}

	/* Its children in order. */
	for (child = box->first_child; child != NULL; child = child->next) {
		error = page_containers_walk(sizes, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the subtree's containers are noted. */
	return 0;
}

/* Orders two containers' sizes by the element's address, the earlier box of one element first. */
static int
page_containers_order(
	const void *left,
	const void *right)
{
	const struct css_container_size *first;
	const struct css_container_size *second;

	/* Different elements go by address. */
	first = left;
	second = right;
	if ((uintptr_t)first->element < (uintptr_t)second->element)
		return -1;
	if ((uintptr_t)first->element > (uintptr_t)second->element)
		return 1;

	/* One element's boxes go by their place in the tree. */
	if (first->order < second->order)
		return -1;
	if (first->order > second->order)
		return 1;

	/* Succeeded: the two are one entry. */
	return 0;
}

/* Finds an element's entry in page->containers, or NULL. */
static struct css_container_size *
page_containers_find(
	struct page *page,
	const struct dom_element *element)
{
	struct css_container_size *noted;
	size_t low;
	size_t high;
	size_t middle;

	/* Halves the run of entries ordered by address. */
	low = 0;
	high = page->containers.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		noted = wb_vector_at(&page->containers, middle);
		if (noted->element == element)
			return noted;
		if ((uintptr_t)noted->element < (uintptr_t)element)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The element has no entry. */
	return NULL;
}

/*
 * Makes unknown the sizes of the query containers in a subtree that went out
 * of the document (other elements may be made at the same addresses).
 */
static void
page_containers_drop(
	struct page *page,
	const struct dom_node *node)
{
	const struct dom_node *walk;
	struct css_container_size *size;

	/* A page without containers has nothing to forget. */
	if (page->containers.count == 0)
		return;

	/* Each element of the subtree, the shadow trees below it included. */
	for (walk = node; walk != NULL; walk = dom_shadow_following(walk, node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		size = page_containers_find(page, (const struct dom_element *)walk);
		if (size != NULL)
			size->width = -1.0f;
	}
}

/*
 * Finds a query container's content box size in the page's last
 * layout, for the container-relative units of the style
 * engine; 0 when that layout did not have the container.
 */
static int
page_container_size(
	void *context,
	const struct dom_element *container,
	float *width,
	float *height)
{
	const struct css_container_size *size;
	struct page *page;

	/* The last layout's entry of the container. */
	page = context;
	size = page_containers_find(page, container);
	if (size == NULL || size->width < 0.0f)
		return 0;

	/* Its content box. */
	*width = size->width;
	*height = size->height;
	return 1;
}

/*
 * Measures a font of a document's for the ch, ex, cap and ic units (the key
 * names which; the context is the page); negative while the page's fonts are
 * not open.
 */
static float
page_zero_width(
	void *context,
	const struct dom_document *document,
	const struct css_zero_font *font)
{
	struct page *page;
	float width;

	/* No text to ask. */
	page = context;
	if (!page->text_open)
		return -1.0f;

	/* The measure of the font the text would be drawn with. */
	if (font->measure == CSS_FONT_MEASURE_ZERO)
		width = layout_zero_width(&page->text, document->font_scope, font);
	else
		width = layout_font_measure(&page->text, document->font_scope, font);

	/* Succeeded: the measure. */
	return width;
}

/*
 * Gives a style engine of a document's how a font is measured, and
 * forgets the styles it keeps when a font that arrived changed a measure
 * (context is the page; the style thread calls it).  Returns 1 when the styles
 * were forgotten, else 0.
 */
int
page_zero_refresh(
	void *context,
	struct css_engine *engine,
	struct dom_document *document)
{
	struct page *page;
	uint64_t serial;
	int forgot;

	/* The serial of the faces the text has (0 while it is closed: its serial is never 0). */
	page = context;
	serial = 0U;
	if (page->text_open)
		serial = text_select_serial(&page->text);

	/* The engine measures the widths it keeps again when they moved. */
	css_engine_set_zero_lookup(engine, page_zero_width, page);
	forgot = css_engine_zero_refresh(engine, document, serial);

	/* Succeeded: whether the styles were forgotten. */
	return forgot;
}

/* Finds a query container's content box size in a tree (the context); 0 when the tree does not have the container. */
static int
page_container_size_in(
	void *context,
	const struct dom_element *container,
	float *width,
	float *height)
{
	const struct layout_tree *tree;
	const struct layout_box *box;

	/* The tree's box of the container. */
	tree = context;
	box = layout_box_of(tree, &container->node);
	if (box == NULL)
		return 0;

	/* Its content box. */
	*width = layout_to_px(box->width);
	*height = layout_to_px(box->height);
	return 1;
}

/*
 * Tells how the cache of style and layout works for this process: the
 * value of BROWSER_LAYOUT_CACHE ("off", "on" or "verify"), read once; any
 * other value, and none, is on.
 */
enum page_cache_mode
page_cache_mode(
	void)
{
	static int mode = -1;
	const char *value;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&mode, PORTABLE_RELAXED);
	if (made >= 0)
		return (enum page_cache_mode)made;
	made = PAGE_CACHE_ON;
	value = getenv("BROWSER_LAYOUT_CACHE");
	if (value != NULL && strcmp(value, "off") == 0)
		made = PAGE_CACHE_OFF;
	else if (value != NULL && strcmp(value, "verify") == 0)
		made = PAGE_CACHE_VERIFY;
	portable_atomic_store(&mode, made, PORTABLE_RELAXED);
	return (enum page_cache_mode)made;
}

/*
 * Tells how the canvases of a page draw for this process: the value of
 * BROWSER_CANVAS ("record" or "cpu"), read once; any other value, and none,
 * leaves it to the program.
 */
enum page_canvas_mode
page_canvas_mode(
	void)
{
	static int mode = -1;
	const char *value;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&mode, PORTABLE_RELAXED);
	if (made >= 0)
		return (enum page_canvas_mode)made;
	made = PAGE_CANVAS_AUTO;
	value = getenv("BROWSER_CANVAS");
	if (value != NULL && strcmp(value, "record") == 0)
		made = PAGE_CANVAS_RECORD;
	else if (value != NULL && strcmp(value, "cpu") == 0)
		made = PAGE_CANVAS_CPU;
	portable_atomic_store(&mode, made, PORTABLE_RELAXED);
	return (enum page_canvas_mode)made;
}

/*
 * Tells whether a canvas's record keeps a gradient or a picture as what it
 * paints from, for the GPU to color, rather than the pixels it makes: always,
 * unless BROWSER_CANVAS_FILLS (read once) is "off".
 */
int
page_canvas_fills(
	void)
{
	static int fills = -1;
	const char *value;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&fills, PORTABLE_RELAXED);
	if (made >= 0)
		return made;
	made = 1;
	value = getenv("BROWSER_CANVAS_FILLS");
	if (value != NULL && strcmp(value, "off") == 0)
		made = 0;
	portable_atomic_store(&fills, made, PORTABLE_RELAXED);
	return made;
}

/*
 * Lets the canvases of a page record their drawing at sides up to *edge,
 * which is read atomically as long as the page's spares live (NULL: none
 * records).  BROWSER_CANVAS overrides the caller: "cpu" records nothing,
 * "record" records at the longest side whatever the caller's GPU takes, so
 * that pages drawn without one record too.
 */
void
page_set_canvas_record(
	struct page *page,
	const unsigned *edge)
{
	enum page_canvas_mode mode;

	/* "cpu": the canvases draw into pixels, whatever the caller gives. */
	mode = page_canvas_mode();
	if (mode == PAGE_CANVAS_CPU)
		return;

	/* "record": the longest side, without the caller's. */
	if (mode == PAGE_CANVAS_RECORD)
		edge = &page_canvas_record_edge;
	page->canvas_spares->record_edge = edge;
}

/*
 * Tells how the layout may use threads for this process: the value of
 * BROWSER_LAYOUT_PARALLEL ("off", "on", "verify", "shuffle" or "serial-copy"),
 * read once; none, and any other value, is off.  The modes that compare
 * (verify, shuffle, serial-copy) and BROWSER_LAYOUT_DEEP=1 (a deep dump) make
 * the trees trace the operations laid on their boxes (layout_trace_enable);
 * any mode but off lets the layout use threads (layout_parallel_enable).
 */
enum page_parallel_mode
page_parallel_mode(void)
{
	static int mode = -1;
	const char *value;
	const char *deep;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&mode, PORTABLE_ACQUIRE);
	if (made >= 0)
		return (enum page_parallel_mode)made;
	made = PAGE_PARALLEL_OFF;
	value = getenv("BROWSER_LAYOUT_PARALLEL");
	if (value != NULL && strcmp(value, "on") == 0)
		made = PAGE_PARALLEL_ON;
	else if (value != NULL && strcmp(value, "verify") == 0)
		made = PAGE_PARALLEL_VERIFY;
	else if (value != NULL && strcmp(value, "shuffle") == 0)
		made = PAGE_PARALLEL_SHUFFLE;
	else if (value != NULL && strcmp(value, "serial-copy") == 0)
		made = PAGE_PARALLEL_SERIAL_COPY;
	deep = getenv("BROWSER_LAYOUT_DEEP");
	layout_trace_enable(made >= PAGE_PARALLEL_VERIFY || (deep != NULL && strcmp(deep, "1") == 0));
	layout_parallel_enable(made != PAGE_PARALLEL_OFF);
	portable_atomic_store(&mode, made, PORTABLE_RELEASE);
	return (enum page_parallel_mode)made;
}

/*
 * Tells the order the tasks of a group run in under shuffle and serial-copy
 * (BROWSER_LAYOUT_PARALLEL_ORDER: "forward", "reverse", "seed=N" or N, the
 * seed of a shuffle), read once; none, and any other value, is forward.  The
 * seed is given for a seed order.
 */
enum page_parallel_order
page_parallel_order(
	uint64_t *seed)
{
	static int order = -1;
	static uint64_t kept;
	uint64_t number;
	const char *value;
	char *end;
	int made;

	/* Read once (a race writes the same values; the seed is stored before the order is, and read after it). */
	made = portable_atomic_load(&order, PORTABLE_ACQUIRE);
	if (made >= 0) {
		number = portable_atomic_load(&kept, PORTABLE_RELAXED);
	} else {
		made = PAGE_ORDER_FORWARD;
		number = 0;
		value = getenv("BROWSER_LAYOUT_PARALLEL_ORDER");
		if (value != NULL && strcmp(value, "reverse") == 0) {
			made = PAGE_ORDER_REVERSE;
		} else if (value != NULL && value[0] != '\0' && strcmp(value, "forward") != 0) {
			if (strncmp(value, "seed=", 5) == 0)
				value += 5;
			number = strtoull(value, &end, 10);
			if (end != value && *end == '\0')
				made = PAGE_ORDER_SEED;
			else
				number = 0;
		}
		portable_atomic_store(&kept, number, PORTABLE_RELAXED);
		portable_atomic_store(&order, made, PORTABLE_RELEASE);
	}
	if (seed != NULL)
		*seed = number;
	return (enum page_parallel_order)made;
}

/* Tells whether a deep dump (layout_dump_deep) is wanted of the page's layout: BROWSER_LAYOUT_DEEP=1, or a mode that compares. */
int
page_parallel_deep(void)
{
	const char *deep;

	deep = getenv("BROWSER_LAYOUT_DEEP");
	return (deep != NULL && strcmp(deep, "1") == 0) || page_parallel_mode() >= PAGE_PARALLEL_VERIFY;
}

/* Adds what the page's style engine counted to the page's counts (before the engine goes). */
void
page_cache_fold(
	struct page *page)
{
	uint64_t computed;
	uint64_t hits;
	uint64_t dropped;

	/* Without an engine there is nothing to add. */
	if (page->css == NULL)
		return;
	css_engine_counts(page->css, &computed, &hits, &dropped);
	page->cache.styles += computed;
	page->cache.style_hits += hits;
	page->cache.invalidated += dropped;
	page->cache.restyle_hits += css_engine_restyle_hits(page->css);
}

/* Tells on standard error what the cache did for the page, in one line, when BROWSER_LAYOUT_CACHE_STATS is 1. */
void
page_cache_report(
	struct page *page)
{
	static const char *const names[] = { "off", "on", "verify" };
	const char *value;

	/* Asked for only. */
	value = getenv("BROWSER_LAYOUT_CACHE_STATS");
	if (value == NULL || strcmp(value, "1") != 0)
		return;

	/* The styles of the engine that is still there too. */
	page_cache_fold(page);
	fprintf(stderr, "layout-cache: mode=%s engines=%llu styles=%llu style_hits=%llu invalidated=%llu layouts=%llu roots=%llu grafts=%llu graft_boxes=%llu intrinsic=%llu mismatches=%llu restyles=%llu restyle_hits=%llu gated=%llu parallel_verified=%llu parallel_differ=%llu scenes=%llu scene_grown=%llu frames=%llu frame_engines=%llu frame_verified=%llu frame_mismatches=%llu frame_gated=%llu frame_grafts=%llu sizes_kept=%llu sizes_laid=%llu\n",
	    names[page_cache_mode()], (unsigned long long)page->cache.engines, (unsigned long long)page->cache.styles,
	    (unsigned long long)page->cache.style_hits, (unsigned long long)page->cache.invalidated, (unsigned long long)page->cache.layouts,
	    (unsigned long long)page->cache.roots, (unsigned long long)page->cache.grafts, (unsigned long long)page->cache.graft_boxes,
	    (unsigned long long)page->cache.intrinsic, (unsigned long long)page->cache.mismatches,
	    (unsigned long long)page->cache.restyles, (unsigned long long)page->cache.restyle_hits, (unsigned long long)page->cache.gated,
	    (unsigned long long)page->cache.parallel_verified, (unsigned long long)page->cache.parallel_differ,
	    (unsigned long long)page->cache.scenes, (unsigned long long)page->cache.scene_grown,
	    (unsigned long long)page->cache.frames,
	    (unsigned long long)wb_stats_get(WB_STAT_STYLE_FRAME_ENGINES_COUNT), (unsigned long long)page->cache.frame_verified,
	    (unsigned long long)page->cache.frame_mismatches, (unsigned long long)page->cache.frame_gated, (unsigned long long)page->cache.frame_grafts,
	    (unsigned long long)page->cache.sizes_kept, (unsigned long long)page->cache.sizes_laid);
}

/*
 * Reports the document's generation without the changes no style can see
 * (data-* attributes that no style sheet names), which tells whether the
 * page's style and layout are out of date.
 */
uint32_t
page_generation(
	const struct page *page)
{
	/* The difference wraps with the two counts. */
	return page->document->generation - page->document->quiet_generation;
}

/*
 * Tells the document whether one of the page's style sheets may name an
 * attribute, or the element's own style attribute may read it with attr()
 * (a page not styled yet counts every attribute as named).
 */
static int
page_attribute_styled(
	void *context,
	const struct dom_element *element,
	const struct vm_string *name)
{
	struct page *page;
	int named;

	/* A page without its styles cannot tell. */
	page = context;
	if (page->css == NULL)
		return 1;

	/* The sheets of its engine. */
	named = css_engine_names_attribute(page->css, name);
	if (!named)
		named = css_engine_inline_reads_attributes(page->css, element);
	return named;
}

/*
 * Gathers the style sheets again when a script changed the document, or
 * a fetched sheet arrived, since they were last gathered.
 */
int
page_update_styles(
	struct page *page)
{
	return page_update_styles_covered(VM_COVER_NONE, page);
}

int
page_task_update_styles(
	struct page *page)
{
	struct vm_cover cover;
	int error;

	/* The sheets, and what their links' handlers do. */
	cover = vm_cover_task_begin(page->heap);
	error = page_update_styles_covered(cover, page);
	vm_cover_task_end(page->heap, cover);
	if (error != 0)
		return error;

	/* Succeeded: the styles are the document's. */
	return 0;
}

static int
page_update_styles_covered(
	struct vm_cover cover,
	struct page *page)
{
	const struct layout_tree *stands;
	const char *why;
	unsigned asks;
	int animates;
	int synced;
	int pending;
	int sheets_changed;
	int error;

	/* What left the page loses the states of the user's doings before anything reads them, and the focus's follow what moved. */
	page_user_sweep(page);
	page_focus_settle(page);

	/* The base URL the elements' URLs are resolved against, noted before anything reads it. */
	error = page_base_note(page);
	if (error != 0)
		return error;

	/*
	 * An engine or a table of transitions that made much of a nearly full table of kept calculations is made again: the
	 * entries only its old styles hold go with it (not while sheets are on their way: it is done once they are in).
	 * The transitions hold again only what their values have now, and the engine, whose styles hold their mixes too, is
	 * made again with them.
	 */
	if (page->css != NULL && !page_sheets_pending(page) &&
	    (css_engine_calc_crowded(page->css) || css_motions_calc_crowded(page->motions))) {
		css_motions_rehold(page->motions);
		return page_gather_styles(cover, page, "calc");
	}

	/* Styles that are up to date stay. */
	if (page->css != NULL &&
	    page->styled_generation == page_generation(page) &&
	    page->styled_visits == page->visits_generation &&
	    page->styled_sheets == page->sheets_generation)
		return 0;

	/*
	 * So do styles of the same document while more sheets are on their way:
	 * the page is styled again once they are all here.
	 */
	pending = page_sheets_pending(page);
	if (page->css != NULL && page->styled_generation == page_generation(page) &&
	    page->styled_visits == page->visits_generation && pending)
		return 0;

	/* Whether a sheet arrived, or else whether the document's own set of sheets may have changed. */
	sheets_changed = 1;
	if (page->styled_sheets == page->sheets_generation)
		sheets_changed = dom_change_needs_every_sheet(page->document);

	/*
	 * A kept engine is brought up to the sheets as they are now; when only shadow trees' sets of sheets changed, theirs
	 * alone are taken out of the engine and put in anew.
	 */
	synced = 0;
	asks = 0U;
	why = page_styles_refusal(page);
	if (why == NULL && sheets_changed) {
		why = page_styles_again(page, &asks);
		if (why == NULL)
			synced = 1;
	} else if (why == NULL && page->document->change_shadow_sheets != 0U) {
		page_sheets_sync(page, &why);
		if (why == NULL)
			synced = 1;
	}

	/* A new engine with the sheets as they are now. */
	if (why != NULL) {
		error = page_gather_styles(cover, page, why);
		return error;
	}

	/*
	 * The styles the engine kept, less what the changes since reach (the cache of style and layout).  A shadow tree that came
	 * after the engine was made: the document's sheets are kept to the document's tree from now on, as for an engine made
	 * with it (the elements put in the tree since are computed again; none was in it before).
	 */
	if (page->document->shadow_attached)
		css_engine_set_shadow_scopes(page->css);

	/* The kept styles the changes reach go, and any meta color-scheme change is applied to the engine. */
	page_update_color_scheme(page);
	css_engine_take_changes(page->css, page->document);

	/*
	 * An @keyframes that came or went starts and ends animations of styles that come out the same (a pseudo-element's
	 * among them), which only a layout finds.  One that no style has an animation for reaches nothing.
	 */
	if ((asks & CSS_SHEET_WIDE_KEYFRAMES) != 0U) {
		stands = page->laid_out ? &page->layout : &page->previous_layout;
		animates = css_engine_keeps_animated(page->css) || (!page->laid_out && !page->previous_laid_out);
		if (!animates)
			animates = page_boxes_animated(stands->root, 0);
		if (animates)
			dom_changes_mark_layout(&page->document->node);
	}
	page->styled_generation = page_generation(page);
	if (!synced)
		return 0;

	/* The states of the user's doings the new sheets name. */
	page->document->user_states = css_engine_user_states(page->css);

	/* The new style elements tell their scripts, once everything is brought up (a handler may change the document). */
	error = page_sheets_fire_links(cover, page);
	return error;
}

/* Tells whether a box of a list of siblings, or one below them, has a style that names an animation (too deep a tree says yes). */
static int
page_boxes_animated(
	const struct layout_box *box,
	int depth)
{
	int animates;

	if (box != NULL && depth > LAYOUT_DEPTH_MAX)
		return 1;
	for (; box != NULL; box = box->next) {
		animates = box->style != NULL && css_style_animates(box->style);
		if (!animates)
			animates = page_boxes_animated(box->first_child, depth + 1);
		if (animates)
			return 1;
	}

	/* None does. */
	return 0;
}

/*
 * Brings the page's engine up to the document's sheets as they are now: the
 * author's sheets are taken out and added again, and the kept styles the
 * differing sheets may reach are made old.  Returns NULL when the engine was
 * brought up, or why a new engine is to be made instead ("late" for a sheet
 * that arrived, "sheets" for the document's own set).  *asks gets what the
 * differing sheets ask (CSS_SHEET_WIDE_*, CSS_SHEET_HAS_RULES).
 */
static const char *
page_styles_again(
	struct page *page,
	unsigned *asks)
{
	const char *why;
	struct bind_style_trees now;
	struct css_ahead_memo empty;
	int64_t started;
	size_t retired;
	size_t styles;
	unsigned refused;
	int anew;
	int watching;
	int same;
	int error;

	/* Why the engine would be made again. */
	why = "sheets";
	if (page->styled_sheets != page->sheets_generation)
		why = "late";

	/* BROWSER_SHEETS=anew asks for a new engine at every change. */
	anew = page_sheets_anew();
	if (anew)
		return why;

	/* An engine not known to have just the noted trees' sheets is made again. */
	if (page->style_trees_stale)
		return why;

	/* Takes the author's sheets out; the engine is as it was when this fails. */
	started = wb_stats_now_us();
	error = css_engine_sheets_begin(page->css);
	if (error != 0)
		return why;

	/* Adds them as they are now; the engine is not known to have the noted trees' sheets until all of it is done. */
	page->style_trees_stale = 1;
	memset(&now, 0, sizeof(now));
	error = page_sheets_add(page, &now);

	/* Makes the kept styles the differing sheets may reach old (also after a failed add, which must be closed too). */
	*asks = css_engine_sheets_end(page->css, &retired, &styles);
	watching = wb_watch_on();
	if (watching)
		wb_watch_line("page sheets at=%lld why=%s asks=%x retired=%llu of=%llu", (long long)started, why, *asks, (unsigned long long)retired, (unsigned long long)styles);

	/* A rule that registers a property, orders layers or names a place to try reaches further than the engine can take in. */
	refused = *asks & (CSS_SHEET_WIDE_PROPERTY | CSS_SHEET_WIDE_LAYER | CSS_SHEET_WIDE_POSITION_TRY);

	/*
	 * The layout learns the time of the styles again when rules differ; a new engine must not take over what was learned
	 * either, as the sheets that arrived count as styled from here on.
	 */
	if (error != 0 || refused != 0U || (*asks & CSS_SHEET_HAS_RULES) != 0U) {
		memset(&empty, 0, sizeof(empty));
		*css_engine_ahead_memo(page->css) = empty;
	}

	/* A new engine is made: the noted trees stay stale until it is. */
	if (error != 0 || refused != 0U) {
		bind_style_trees_release(&now);
		return why;
	}

	/* The table it was brought up to takes the old one's place. */
	bind_style_trees_release(&page->style_trees);
	page->style_trees = now;
	page->style_trees_stale = 0;

	/*
	 * Styles gathered outside a layout ask for one (gathered), and the boxes of the last layout may still be taken over when
	 * they could be before: the styles that differ are marked one by one.
	 */
	same = 0;
	if (page->reuse_gathered == page->gathered)
		same = 1;
	page->gathered++;
	if (same)
		page->reuse_gathered = page->gathered;
	wb_stats_add(WB_STAT_STYLE_PAGE_SHEETS_KEPT_COUNT, 1);

	/* Succeeded: the engine has the sheets as they are now. */
	return NULL;
}

/* Tells whether BROWSER_SHEETS=anew asks for a new engine at every change of the sheets (read once for the process). */
static int
page_sheets_anew(
	void)
{
	static int anew = -1;
	const char *value;
	int differs;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&anew, PORTABLE_RELAXED);
	if (made >= 0)
		return made;
	made = 0;
	value = getenv("BROWSER_SHEETS");
	if (value != NULL) {
		differs = strcmp(value, "anew");
		if (differs == 0)
			made = 1;
	}
	portable_atomic_store(&anew, made, PORTABLE_RELAXED);

	/* Succeeded: what was asked. */
	return made;
}

/*
 * Tells why the engine's kept styles cannot be used after the changes since
 * they were made, the ones the changes reach dropped (NULL when they can: the
 * cache is on and the engine has not kept too much).
 */
static const char *
page_styles_refusal(
	const struct page *page)
{
	/* Only with the cache on, and an engine that was made for this document's sheets. */
	if (page_cache_mode() == PAGE_CACHE_OFF)
		return "off";

	/* No engine yet. */
	if (page->css == NULL)
		return "new";

	/* Other links are visited. */
	if (page->styled_visits != page->visits_generation)
		return "visits";

	/* An engine that kept a lot is made again (the values the engine keeps stay until it goes). */
	if (css_engine_arena_bytes(page->css) > PAGE_STYLE_ARENA_MAX || css_engine_kept_styles(page->css) > PAGE_STYLE_KEPT_MAX)
		return "size";

	/* Succeeded: they can be. */
	return NULL;
}

/* A layout was made of the engine's styles: what they changed from goes. */
static void
page_styles_settle(
	struct page *page)
{
	if (page->css != NULL)
		css_engine_settle(page->css);
	page_styles_retired_release(page);
}

/* Destroys the engines kept for what the styles changed from, the newest first. */
static void
page_styles_retired_release(
	struct page *page)
{
	struct css_engine *previous;

	while (page->retired_css != NULL) {
		previous = css_engine_previous(page->retired_css);
		css_engine_destroy(page->retired_css);
		page->retired_css = previous;
	}
}

/* Reports whether an SVG element is inside a mask, gradient, pattern, marker, filter (1) or clipPath (2) definition. */
static int
page_svg_paint_def_kind(
	const struct dom_element *element)
{
	const struct dom_node *up;
	const struct dom_element *current;
	int depth;

	/* Only elements inside an inline <svg> can belong to a referenced SVG definition. */
	if (element->ns != DOM_NS_SVG || element->tag == DOM_TAG_SVG)
		return 0;

	/* Climbs SVG ancestors until the enclosing <svg> root or a paint definition container. */
	up = &element->node;
	for (depth = 0; depth <= LAYOUT_DEPTH_MAX && up != NULL && up->type == DOM_ELEMENT; depth++) {
		current = (const struct dom_element *)up;
		if (current->ns != DOM_NS_SVG || current->tag == DOM_TAG_SVG)
			return 0;
		if (current->local_name != NULL) {
			if (vm_string_equal_ascii(current->local_name, "clipPath"))
				return 2;
			if (vm_string_equal_ascii(current->local_name, "mask") ||
			    vm_string_equal_ascii(current->local_name, "linearGradient") ||
			    vm_string_equal_ascii(current->local_name, "radialGradient") ||
			    vm_string_equal_ascii(current->local_name, "pattern") ||
			    vm_string_equal_ascii(current->local_name, "marker") ||
			    vm_string_equal_ascii(current->local_name, "filter"))
				return 1;
		}
		up = up->parent;
	}

	/* Not inside a referenced paint definition container. */
	return 0;
}

/* Notifies SVG reference consumers when a styled element inside a paint definition changed. */
static void
page_svg_paint_def_changed(
	struct dom_element *element)
{
	int kind;

	/* Checks whether the element belongs to a mask, clipPath, gradient, pattern, marker, or filter. */
	if (element->ns != DOM_NS_SVG || element->node.document == NULL)
		return;
	kind = page_svg_paint_def_kind(element);
	if (kind == 0)
		return;

	/* Advances svg_reference_generation so referencing SVGs and masked boxes refresh. */
	element->node.document->svg_reference_generation++;

	/* An animated clipPath also updates HTML clip-path geometry during layout. */
	if (kind == 2)
		dom_changes_mark_layout(&element->node.document->node);
}

/*
 * Tells whether a style has a transition or an animation, or a pseudo-element
 * of its element one that is being followed: a layout tells their events from
 * the values it finds, so one a script forced between two changes is not left
 * out.
 */
static int
page_style_timed(
	const struct page *page,
	const struct dom_element *element,
	const struct css_style *style)
{
	int moves;

	if (style->transition_duration != NULL || style->transition_delay != NULL || style->animation_name != NULL || style->animation_more != NULL)
		return 1;
	if (page->motions == NULL || style->pseudo_elements == 0)
		return 0;
	moves = css_motions_pseudo_moves(page->motions, element, CSS_PSEUDO_ELEMENT_BEFORE);
	if (!moves)
		moves = css_motions_pseudo_moves(page->motions, element, CSS_PSEUDO_ELEMENT_AFTER);

	/* Succeeded: whether a pseudo-element of it moves. */
	return moves != 0;
}

/* Notes an element that was given a style: one the engine told no style before of is a new one (page_style_restyling has looked at the others). */
static void
page_style_new(
	struct page *page,
	struct dom_element *element)
{
	const struct css_style *kept;
	int timed;

	/* One page_style_restyling was told of just before (only once: another element may come to have its address). */
	if (page->restyling_last == element) {
		page->restyling_last = NULL;
		return;
	}
	if (page->timed_changes || page->css == NULL)
		return;
	kept = css_engine_kept_style(page->css, element);
	timed = kept == NULL;
	if (!timed)
		timed = page_style_timed(page, element, kept);
	if (timed)
		page->timed_changes = 1;
}

/* Marks an element whose style came out different (or new) for a new layout of its box. */
static void
page_style_changed(
	void *context,
	struct dom_element *element)
{
	struct page *page;

	page = context;
	dom_changes_mark_layout(&element->node);
	page_svg_paint_def_changed(element);
	page_style_new(page, element);
}

/* Marks an element whose style came out different only in what is painted of its box, for the box to take the new values (page_paint_patch_work). */
static void
page_style_painted(
	void *context,
	struct dom_element *element)
{
	struct page *page;

	page = context;
	dom_changes_mark_paint(&element->node);
	page_svg_paint_def_changed(element);
	page_style_new(page, element);
}

/*
 * Gives the boxes of the elements marked as painted differently, in the tree
 * that stands (the previous layout, which the gate lets stand), the values of
 * their kept styles (a work lent by page_layout).  Every marked element must
 * have one box in the tree, which can take them (layout_box_paint_patchable):
 * the boxes are looked at first, and only then changed.  The tree's nodes are
 * all alive: the gate let the tree stand, so no node left the document since
 * it was made (a child that leaves marks its parent for a new layout, and one
 * that is not marked has no box).  An inline svg marked for what is drawn
 * inside it has its picture drawn again.  Returns 0, EAGAIN when a box
 * cannot take them (or an element has none, or more than one, or a picture
 * comes out of another size), or ENOMEM.
 */
static int
page_paint_patch_work(
	void *argument)
{
	struct page_paint_patch *walk;
	const struct page_pseudo_style *kept;
	struct page *page;
	struct layout_tree *tree;
	size_t marked;
	size_t contents;
	size_t index;
	int error;

	/* How many elements are marked. */
	walk = argument;
	page = walk->page;
	wb_vector_init(&walk->pseudos, sizeof(struct page_pseudo_style));
	tree = &page->previous_layout;
	marked = page_paint_marked(page, &contents);

	/* The walk may stop at the last marked element's box only when no text box of an element of display: contents is left to be given values. */
	walk->marked = contents != 0 ? PAGE_PAINT_NONE : marked;

	/*
	 * Each has one box, which can take its values; none takes a new transform, nor is shown or hidden, in a tree an anchor
	 * places a box in (the anchor may be in what moves, or be the one shown).
	 */
	error = page_paint_patch_walk(page, tree, 0, walk);
	if (error != 0)
		goto cleanup;
	error = EAGAIN;
	if (walk->found != marked)
		goto cleanup;
	if (walk->moving != 0U || walk->shown != 0U) {
		/* The layout alone anchors a box: a tree is looked through once, however many frames move its boxes. */
		if (!page->anchored_known || page->anchored_serial != page->layout_serial) {
			page->anchored = page_paint_anchored(tree);
			page->anchored_serial = page->layout_serial;
			page->anchored_known = 1;
		}
		if (page->anchored)
			goto cleanup;
	}

	/* The boxes take them. */
	error = page_paint_patch_walk(page, tree, 1, walk);

cleanup:
	/* The styles of the pseudo-elements the look kept. */
	for (index = 0; index < walk->pseudos.count; index++) {
		kept = wb_vector_at(&walk->pseudos, index);
		free(kept->style);
	}
	wb_vector_release(&walk->pseudos);

	/* Reports why the boxes could not take them. */
	if (error != 0)
		return error;

	/* Succeeded: the boxes paint the new values. */
	return 0;
}

/*
 * Counts a document's nodes marked as painted differently, going down the nodes that have the bit below them but an
 * element whose children have no boxes (page_paint_childless); not an element of display: contents with no shadow
 * tree about it (page_paint_contents_kept), which has no box (the walk gives its text boxes its values); those are
 * counted in contents.
 */
static size_t
page_paint_marked(
	struct page *page,
	size_t *contents)
{
	const struct dom_document *document;
	unsigned left[LAYOUT_DEPTH_MAX + 1];
	const struct dom_node *node;
	unsigned depth;
	size_t count;
	int moving;

	/* The nodes in tree order, below a node only when a child of it has the bit or the bit below it; left is how many children of the parent at each depth are yet to be seen with one (PAGE_PAINT_ALL: not known). */
	count = 0;
	*contents = 0;
	document = page->document;
	depth = 0;
	left[0] = PAGE_PAINT_ALL;
	node = &document->node;
	for (;;) {
		if ((node->change & DOM_CHANGED_PAINT) != 0U) {
			/* One of display: contents whose pseudo-element moves is counted: its boxes are not found, and the page is laid out. */
			moving = page_paint_pseudo_moving(page, node);
			if (!moving && page_paint_contents_kept(page, node) != NULL)
				(*contents)++;
			else if (!page_paint_boxless(page, node))
				count++;
		}
		if (depth <= LAYOUT_DEPTH_MAX && left[depth] != PAGE_PAINT_ALL && left[depth] != 0U &&
		    (node->change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U)
			left[depth]--;

		/* Below it, when something there is marked, but not where no box is (page_paint_childless). */
		if ((node->change & DOM_CHANGED_PAINT_BELOW) != 0U && node->changed_layout != 0U && node->first_child != NULL &&
		    !page_paint_childless(page, node)) {
			depth++;
			if (depth <= LAYOUT_DEPTH_MAX)
				left[depth] = node->changed_layout == DOM_CHANGED_UNCOUNTED ? PAGE_PAINT_ALL : node->changed_layout;
			node = node->first_child;
			continue;
		}

		/* The next node after its subtree (none when no sibling left is marked), or the end. */
		for (;;) {
			if (node == &document->node)
				return count;
			if (node->next != NULL && (depth > LAYOUT_DEPTH_MAX || left[depth] != 0U)) {
				node = node->next;
				break;
			}
			node = node->parent;
			depth--;
		}
	}
}

/* Tells whether an anchor places a box of a tree (a tree deeper than the layout builds to is taken to have one). */
static int
page_paint_anchored(
	const struct layout_tree *tree)
{
	const struct layout_box *pending[LAYOUT_DEPTH_MAX + 1];
	const struct layout_box *box;
	unsigned depth;

	/* Each box, children first, then the next of its parent's. */
	depth = 0;
	box = tree->root;
	while (box != NULL) {
		if (box->anchored || box->anchor_box != NULL)
			return 1;
		if (box->first_child != NULL) {
			if (depth >= LAYOUT_DEPTH_MAX)
				return 1;
			pending[depth++] = box->next;
			box = box->first_child;
			continue;
		}
		box = box->next;
		while (box == NULL && depth > 0)
			box = pending[--depth];
	}

	/* No box is placed by an anchor. */
	return 0;
}

/*
 * Walks the boxes of a tree for the boxes of elements marked as painted
 * differently, and counts them in the walk's found: looks at each (patch 0:
 * whether it can take its element's kept style's values; EAGAIN when not, or
 * when the element's kept style is stale), counting the ones that take a new
 * transform, or gives them the values (patch 1), counting the ones that
 * move.  A box is built under the boxes of its element's ancestors (or
 * anonymous ones), so the walk goes below a box only when its node is marked
 * or has a mark below it, or it has no node; below a shadow host's box,
 * where the boxes of the shadow tree hold those of the host's children, it
 * goes below every box.  The walk keeps the siblings it has yet to visit on
 * a stack of the depth the layout builds to; a branch deeper than that is
 * not walked whole (EAGAIN).
 */
static int
page_paint_patch_walk(
	struct page *page,
	struct layout_tree *tree,
	int patch,
	struct page_paint_patch *walk)
{
	struct layout_box *pending[LAYOUT_DEPTH_MAX + 1];
	const struct dom_node *seen[LAYOUT_DEPTH_MAX + 1];
	unsigned left[LAYOUT_DEPTH_MAX + 1];
	const struct css_style *from;
	const struct dom_node *node;
	struct layout_box *box;
	const struct layout_box *lines;
	unsigned depth;
	unsigned whole;
	int recolored;
	int below;
	int differs;
	int alike;
	int picture;
	int image;
	int error;

	/* Each box, children first, then the next of its parent's; whole is the depth from which the walk goes below every box (none yet). */
	walk->found = 0;
	walk->moving = 0;
	walk->moved = 0;
	walk->shown = 0;
	walk->changed_count = 0;
	walk->other = 0;
	walk->pseudo_next = 0;
	depth = 0;
	whole = LAYOUT_DEPTH_MAX + 2U;
	left[0] = PAGE_PAINT_ALL;
	seen[0] = NULL;
	box = tree->root;
	while (box != NULL) {
		/*
		 * A box of a child of the parent box's element, marked or with a mark below it: one fewer of them is left to see.
		 * An inline box cut around blocks with a part after them is not counted: that part, past the box, has boxes of the child too.
		 */
		node = box->node;
		if (left[depth] != PAGE_PAINT_ALL && left[depth] != 0U && node != NULL && node != seen[depth] && box->parent != NULL && box->split_tail == NULL &&
		    node->parent == box->parent->node && (node->change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U) {
			left[depth]--;
			seen[depth] = node;
		}
		if (box->node_element && box->node != NULL && (box->node->change & DOM_CHANGED_PAINT) != 0U) {
			walk->found++;
			from = css_engine_kept_style(page->css, (const struct dom_element *)box->node);
			if (from == NULL)
				return EAGAIN;
			if (!patch && !layout_box_paint_patchable(tree, box, from))
				return EAGAIN;
			if (!patch && page_svg_picture_box(box) && (!box->replaced || box->image == NULL || tree->image_lookup == NULL))
				return EAGAIN;
			if (!patch && !page_img_patchable(page, tree, box))
				return EAGAIN;
			if (!patch && box->style->paint_color != from->paint_color && !page_paint_color_patchable(box, box, 0))
				return EAGAIN;
			if (layout_box_transform_differs(box, from)) {
				if (patch)
					walk->moved++;
				else
					walk->moving++;
			}
			if (!patch && box->style->visibility != from->visibility) {
				if (box->first_child != NULL)
					return EAGAIN;
				walk->shown++;
			}
			/* The boxes of its ::before and ::after that move are looked at, or given their values, beside its own. */
			error = page_paint_patch_pseudos(page, tree, box, from, patch, walk);
			if (error != 0)
				return error;
			if (patch) {
				/* A box of an element that did not change itself (only its pseudo-elements moved) takes nothing. */
				differs = layout_box_transform_differs(box, from);
				alike = layout_box_paint_alike(box, from);
				picture = page_svg_picture_box(box);
				image = dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_IMG);
				if (differs || !alike || picture || image) {
					error = page_paint_patch_one(page, tree, box, from, walk);
					if (error != 0)
						return error;
				}

				/* The boxes the look found are all given their values. */
				if (walk->found == walk->marked)
					return 0;
			}
		}
		/* A text box of an element of display: contents marked as painted differently: the element's values. */
		from = page_paint_contents_text(page, box);
		if (from != NULL) {
			if (!patch && (box->pseudo != 0 || !layout_box_paint_patchable(tree, box, from) || page_paint_first_letter_above(box)))
				return EAGAIN;
			lines = page_lines_of(box);
			if (!patch && box->style->paint_color != from->paint_color && (lines == NULL || lines->fragmented))
				return EAGAIN;
			if (patch) {
				walk->other = 1;
				recolored = box->style->paint_color != from->paint_color;
				error = layout_box_patch_paint(tree, box, from);
				if (error != 0)
					return error;
				layout_within_unknown(box);
				if (recolored)
					page_paint_patch_fragments(box, from->paint_color);
			}
		}
		below = depth >= whole || box->node == NULL || (box->node->change & (DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U;
		if (box->first_child != NULL && below) {
			if (depth >= LAYOUT_DEPTH_MAX)
				return EAGAIN;
			if (depth < whole && box->node_element && box->node != NULL && ((const struct dom_element *)box->node)->shadow_root != NULL)
				whole = depth + 1U;
			pending[depth++] = box->next;

			/*
			 * Below the box of an element that is not marked itself (its other boxes, of its pseudo-elements, are not
			 * looked for), out of a shadow host's: the boxes of its marked children are counted, and the rest of the
			 * boxes are passed once they are all seen.
			 */
			left[depth] = PAGE_PAINT_ALL;
			seen[depth] = NULL;
			if (depth < whole && box->node_element && box->node != NULL && (box->node->change & DOM_CHANGED_PAINT) == 0U &&
			    box->node->changed_layout != DOM_CHANGED_UNCOUNTED)
				left[depth] = box->node->changed_layout;
			box = box->first_child;
			continue;
		}
		box = box->next;
		if (left[depth] == 0U)
			box = NULL;
		while (box == NULL && depth > 0) {
			box = pending[--depth];
			if (left[depth] == 0U)
				box = NULL;
		}
		if (depth < whole)
			whole = LAYOUT_DEPTH_MAX + 2U;
	}

	/* Succeeded: every box of a marked element was reached. */
	return 0;
}

/*
 * Looks at (patch 0), or gives their new values (patch 1), the boxes of the ::before and ::after of an element's box whose
 * transitions and animations move nothing but their transform and what is only painted (css_motions_pseudo_moves); from is the element's kept
 * style.  When the element's color changes, so do those of its ::before and ::after that move nothing, which inherit it (a rule
 * for one that makes no box has none).  The look computes each such pseudo-element's style again and keeps it for the patch.
 * Returns 0, EAGAIN when the page must be laid out (a pseudo-element that moves something else, or whose box cannot take its new values), or ENOMEM.
 */
static int
page_paint_patch_pseudos(
	struct page *page,
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *from,
	int patch,
	struct page_paint_patch *walk)
{
	const struct dom_element *element;
	struct layout_box *child;
	int recolored;
	int wrapped;
	int pseudo;
	int moves;
	int error;

	/* Whether they inherit another color (the box has not taken it yet, in the look and in the patch alike). */
	recolored = 0;
	if (box->style->color != from->color || box->style->paint_color != from->paint_color)
		recolored = 1;
	element = (const struct dom_element *)box->node;
	for (pseudo = CSS_PSEUDO_ELEMENT_BEFORE; pseudo <= CSS_PSEUDO_ELEMENT_AFTER; pseudo++) {
		/* A pseudo-element with nothing that runs leaves its box as it is, but for the color it inherits. */
		moves = css_motions_pseudo_moves(page->motions, element, pseudo);
		if (moves == 0 && (!recolored || (from->pseudo_elements & (1 << pseudo)) == 0))
			continue;
		if (moves < 0)
			return EAGAIN;

		/* Its box, a child of the element's (one put into an anonymous box is not looked for: the page is laid out). */
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->pseudo == pseudo)
				break;
		}
		if (child == NULL && moves == 0) {
			/* The rules make no box of it, whatever the color. */
			wrapped = page_paint_pseudo_wrapped(box, pseudo, 0);
			if (!wrapped)
				continue;
		}
		if (child == NULL)
			return EAGAIN;

		/* Looked at, or given its values. */
		if (patch)
			error = page_paint_pseudo_patch(tree, child, walk);
		else
			error = page_paint_pseudo_look(page, tree, child, from, moves, walk);
		if (error != 0)
			return error;
	}

	/* Succeeded: each moving pseudo-element's box was taken. */
	return 0;
}

/* Tells whether a pseudo-element's box is in an anonymous block of its element's box (one too deep to look in is taken to have it). */
static int
page_paint_pseudo_wrapped(
	const struct layout_box *box,
	int pseudo,
	int depth)
{
	const struct layout_box *child;
	int wrapped;

	/* The box's children, and what the anonymous blocks among them hold. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->pseudo == pseudo)
			return 1;
		if (child->kind != LAYOUT_ANONYMOUS_BLOCK || child->node != NULL)
			continue;
		if (depth >= LAYOUT_DEPTH_MAX)
			return 1;
		wrapped = page_paint_pseudo_wrapped(child, pseudo, depth + 1);
		if (wrapped)
			return 1;
	}

	/* No box of it is there. */
	return 0;
}

/*
 * Computes the style of a pseudo-element that moves (moving), or that inherits another color, again from its element's kept style
 * (from) and tells whether its box in the tree that stands can take it: it still makes a box, its computation moved nothing else,
 * its lines can take its color (page_paint_color_patchable) and nothing the layout reads is made of it, it has the same custom
 * properties, the layout reads the same of what is painted (css_style_paint_fits), and the box can take its opacity and transform
 * (layout_box_paint_patchable).  The style is kept for the patch.
 * Returns 0, EAGAIN, or ENOMEM.
 */
static int
page_paint_pseudo_look(
	struct page *page,
	struct layout_tree *tree,
	struct layout_box *child,
	const struct css_style *from,
	int moving,
	struct page_paint_patch *walk)
{
	struct page_pseudo_style kept;
	struct dom_element *element;
	struct css_style *style;
	int patchable;
	int moves;
	int differs;
	int fits;
	int error;

	/* The room to keep its style in. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	kept.style = style;
	kept.box = child;
	error = wb_vector_push(&walk->pseudos, &kept);
	if (error != 0) {
		free(style);
		return error;
	}

	/* Its style, with the values its transitions and animations show now. */
	element = (struct dom_element *)child->parent->node;
	error = css_engine_compute_pseudo(page->css, element, child->pseudo, from, style);
	if (error != 0)
		return error;

	/* A computation that started or ended something else is one a layout takes. */
	moves = css_motions_pseudo_moves(page->motions, element, child->pseudo);
	if (moves != 1 && moves != moving)
		return EAGAIN;

	/* The box is still made. */
	if (style->content_kind == CSS_CONTENT_NONE || style->display == CSS_DISPLAY_NONE)
		return EAGAIN;
	if (style->custom != child->style->custom || style->visibility != child->style->visibility)
		return EAGAIN;

	/* Another color: the lines take it, and no filter nor shape, which the box does not take, is made of it. */
	if (style->color != child->style->color || style->paint_color != child->style->paint_color) {
		patchable = page_paint_color_patchable(child, child, 0);
		if (!patchable || style->current_filters != 0U || style->current_backdrops != 0U || style->shape_outside != NULL)
			return EAGAIN;
	}

	/* The box can take the new values of what is painted, and the new opacity and transform. */
	fits = css_style_paint_fits(child->style, style);
	if (!fits)
		return EAGAIN;
	patchable = layout_box_paint_patchable(tree, child, style);
	if (!patchable)
		return EAGAIN;

	/* A box that moves may be one an anchor is in (page_paint_patch_work). */
	differs = layout_box_transform_differs(child, style);
	if (differs)
		walk->moving++;

	/* Succeeded: the box can take the style. */
	return 0;
}

/*
 * Gives a moving pseudo-element's box, and its text boxes that paint as it does, the values of the style the look computed, and
 * notes whether only its transform changed, the box standing where it was (as page_paint_patch_one does of an element's box).
 * Returns 0, EAGAIN when the look kept no style of it, or ENOMEM.
 */
static int
page_paint_pseudo_patch(
	struct layout_tree *tree,
	struct layout_box *child,
	struct page_paint_patch *walk)
{
	const struct page_pseudo_style *kept;
	const struct css_style *style;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit dx;
	layout_unit dy;
	int stack_kept;
	int recolored;
	int differs;
	int alike;
	int turned;
	int flips;
	int error;

	/* The style the look computed of the box's pseudo-element: the next one, as this walk meets the boxes in the look's order. */
	if (walk->pseudo_next == walk->pseudos.count)
		return EAGAIN;
	kept = wb_vector_at(&walk->pseudos, walk->pseudo_next);
	if (kept->box != child)
		return EAGAIN;
	walk->pseudo_next++;
	style = kept->style;

	/* One that shows what it showed takes nothing. */
	differs = layout_box_transform_differs(child, style);
	alike = layout_box_paint_alike(child, style);
	if (!differs && alike)
		return 0;

	/* One that keeps depth or hides its back may show or lose a side: painted again, not turned. */
	flips = child->style->transform_3d || style->transform_3d || child->style->backface_hidden || style->backface_hidden;

	/* The text boxes first, compared with the box's values before it takes the new ones. */
	error = page_paint_patch_texts(tree, child, child, style, 0);
	if (error != 0)
		return error;

	/* The box itself, and what of its lines has its color. */
	x = child->x;
	y = child->y;
	width = child->width;
	height = child->height;
	dx = child->transform_dx;
	dy = child->transform_dy;
	stack_kept = tree->stack_kept;
	recolored = child->style->paint_color != style->paint_color;
	error = layout_box_patch_paint(tree, child, style);
	if (error != 0)
		return error;
	layout_within_unknown(child);
	if (recolored)
		page_paint_patch_box_lines(child);

	/* Whether only its transform changed, the box standing where it was. */
	turned = 0;
	if (differs && alike && !flips)
		turned = 1;
	if (child->x != x || child->y != y || child->width != width || child->height != height)
		turned = 0;
	if (child->transform_dx != dx || child->transform_dy != dy || tree->stack_kept != stack_kept)
		turned = 0;

	/* What moves is told to the observers, and the box to the scene, turned or painted again. */
	if (differs)
		walk->moved++;
	page_paint_patch_note(walk, child, turned);
	return 0;
}

/* Tells whether a node is an element with a ::before or an ::after that has a record of the motions (one that runs, or may). */
static int
page_paint_pseudo_moving(
	const struct page *page,
	const struct dom_node *node)
{
	const struct dom_element *element;
	int before;
	int after;

	/* Only an element has pseudo-elements. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	before = css_motions_pseudo_moves(page->motions, element, CSS_PSEUDO_ELEMENT_BEFORE);
	after = css_motions_pseudo_moves(page->motions, element, CSS_PSEUDO_ELEMENT_AFTER);
	if (before == 0 && after == 0)
		return 0;

	/* One of them has a record. */
	return 1;
}

/*
 * Gives one box of a marked element its values (page_paint_patch_box), and
 * notes the box: turned when only its transform changed, the box and what is
 * inside it staying where they were (a new turn painted by its group's map),
 * else painted again.
 */
static int
page_paint_patch_one(
	struct page *page,
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *from,
	struct page_paint_patch *walk)
{
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	layout_unit dx;
	layout_unit dy;
	const struct img_bitmap *picture;
	uint64_t serial;
	int stack_kept;
	int turned;
	int error;

	/*
	 * Whether the transform alone differs, on a box whose <img> is not looked up again.  One that keeps the depth of its
	 * children or hides its back may change which sides are seen, so it is painted again.
	 */
	turned = layout_box_transform_differs(box, from) && layout_box_paint_alike(box, from) &&
	    !dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_IMG) && !box->style->transform_3d && !from->transform_3d &&
	    !box->style->backface_hidden && !from->backface_hidden;
	picture = box->image;
	serial = 0;
	if (picture != NULL)
		serial = picture->serial;
	x = box->x;
	y = box->y;
	width = box->width;
	height = box->height;
	dx = box->transform_dx;
	dy = box->transform_dy;
	stack_kept = tree->stack_kept;

	/* The values. */
	error = page_paint_patch_box(page, tree, box, from);
	if (error != 0)
		return error;
	layout_within_unknown(box);

	/* A picture drawn again (an inline svg's) is painted again, not turned. */
	if (box->image != picture || (picture != NULL && picture->serial != serial))
		turned = 0;

	/* Nothing of it moved, nor did the painting order change. */
	if (turned && (box->x != x || box->y != y || box->width != width || box->height != height || box->transform_dx != dx ||
	    box->transform_dy != dy || tree->stack_kept != stack_kept))
		turned = 0;
	page_paint_patch_note(walk, box, turned);
	return 0;
}

/* Notes a box a patch of the tree gave new values, turned or painted again (more boxes than the patch holds: other). */
static void
page_paint_patch_note(
	struct page_paint_patch *walk,
	const struct layout_box *box,
	int turned)
{
	/* No room left. */
	if (walk->changed_count == PAGE_MOVED_MAX) {
		walk->other = 1;
		return;
	}

	/* The box. */
	walk->changed[walk->changed_count].box = box;
	walk->changed[walk->changed_count].turned = turned;
	walk->changed_count++;
}

/*
 * Takes the boxes a patch of the tree that stands noted (page_layout_run):
 * the scene the page's list went into is made again of them later
 * (page_paint_reframe).  Reports 0, or EAGAIN when the list must be painted
 * again (the caller lets it go).
 */
static int
page_paint_changed_take(
	struct page *page,
	const struct page_paint_patch *patch)
{
	size_t repainted;
	size_t index;
	int error;

	/* Only changes the boxes tell. */
	if (patch->other || patch->changed_count == 0)
		return EAGAIN;

	/* Only a list a scene took (one the page still has is painted again). */
	if (!page->paint_taken)
		return EAGAIN;

	/* The boxes, with those noted before, for the scene to take later. */
	for (index = 0; index < patch->changed_count; index++) {
		error = page_paint_moved_note(page, patch->changed[index].box, patch->changed[index].turned);
		if (error != 0)
			return error;
	}

	/* No more of them painted again than a scene holds. */
	repainted = 0;
	for (index = 0; index < page->paint_moved_count; index++) {
		if (!page->paint_moved[index].turned)
			repainted++;
	}
	if (repainted > PAGE_REPAINT_MAX) {
		page_paint_moved_clear(page);
		return EAGAIN;
	}

	/* Succeeded: the boxes are noted. */
	return 0;
}

/*
 * Gives a box of an element the values of what is painted of it that the
 * element's style has, and so the text boxes of the element's text that
 * have the box's values (a text box has its element's style; one of a
 * pseudo-element's text, or of text given to a slot, has another's), and
 * an inline svg's box its picture drawn again.  Returns 0, EAGAIN for a
 * picture that comes out of another size or not at all, or ENOMEM.
 */
static int
page_paint_patch_box(
	struct page *page,
	struct layout_tree *tree,
	struct layout_box *box,
	const struct css_style *from)
{
	const struct img_bitmap *image;
	struct img_bitmap was;
	float density;
	int recolored;
	int error;

	/*
	 * The text boxes first, compared with the box's values before it takes the new ones.  A shadow host's are of the text its
	 * slots were given (the slot's style, the default one's display: contents putting them under the host's box).
	 */
	if (((const struct dom_element *)box->node)->shadow_root == NULL) {
		error = page_paint_patch_texts(tree, box, box, from, 0);
		if (error != 0)
			return error;
	}

	/* The box itself, and the marker and the ellipses of its lines and an inline box's own fragments (its edges), which have its color. */
	recolored = box->style->paint_color != from->paint_color;
	error = layout_box_patch_paint(tree, box, from);
	if (error != 0)
		return error;
	if (recolored)
		page_paint_patch_box_lines(box);

	/*
	 * An inline svg's picture, drawn again of the styles and the markup of what is inside it (the table draws it again in
	 * place).  One that comes out of another size, or not at all, is laid out.
	 */
	if (page_svg_picture_box(box)) {
		was = *box->image;
		image = tree->image_lookup(tree->image_context, page->css, (const struct dom_element *)box->node, box->style, 0, &density);
		if (image == NULL || image->width != was.width || image->height != was.height || image->no_ratio != was.no_ratio ||
		    image->has_natural != was.has_natural || image->natural_width != was.natural_width || image->natural_height != was.natural_height)
			return EAGAIN;
		box->image = image;
	}

	/* An <img>'s picture, as a layout would find it now (page_img_patchable let one that moves no box differ). */
	if (dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_IMG) && box->replaced && tree->image_lookup != NULL) {
		box->image = tree->image_lookup(tree->image_context, page->css, (const struct dom_element *)box->node, box->style, 0, &density);
		box->image_density = density;
	}

	/* Succeeded: the box and its text boxes paint the new values. */
	return 0;
}

/*
 * Tells whether an <img>'s box can show the picture a layout would find for its element now without the layout: the
 * picture and its density are the ones it has, or the box comes out of the same size in the same place with any
 * picture (none, or one of any natural size): its width and height are both lengths of their own, and it is not a
 * flex or grid item, whose automatic minimum size and stretching read the picture's natural size.
 */
static int
page_img_patchable(
	struct page *page,
	struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct img_bitmap *image;
	const struct layout_box *up;
	float density;
	float broken_flag;
	int display;

	/* Only an <img>'s box shows a picture its element finds. */
	if (!dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_IMG) || tree->image_lookup == NULL)
		return 1;

	/* A broken image box or a non-replaced alt-text box always lays out anew. */
	if (!box->replaced || box->broken != 0)
		return 0;

	/* Checks whether the decoded picture and density are unchanged. */
	image = tree->image_lookup(tree->image_context, page->css, (const struct dom_element *)box->node, box->style, 0, &density);
	if (image == NULL) {
		/* An image that became broken needs a full relayout to build its fallback box. */
		broken_flag = 0.0f;
		(void)tree->image_lookup(tree->image_context, page->css, (const struct dom_element *)box->node, box->style, LAYOUT_IMAGE_BROKEN, &broken_flag);
		if (broken_flag > 0.0f)
			return 0;
	}
	if (image == box->image && !(density < box->image_density) && !(density > box->image_density))
		return 1;

	/* Another picture: a box sized by lengths alone, not placed by a flex or grid container. */
	if (box->control != DOM_CONTROL_NONE || box->parent == NULL)
		return 0;
	display = box->parent->style->display;
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX || display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID)
		return 0;
	/* A minimum or maximum that is the content's own size reads the picture's whatever the width and the height are. */
	if (!page_img_bounded(box->style))
		return 0;
	if (box->style->width.unit == CSS_UNIT_PX && box->style->height.unit == CSS_UNIT_PX)
		return 1;

	/*
	 * Or by percentages too, of a containing block the picture does not size: the box is out of the flow, or its parent
	 * block is, with a width and a height of their own.  The boxes around measure a percentage as auto (the picture's
	 * size), and a box out of the flow is measured by none of them.
	 */
	if (!page_img_length(&box->style->width) || !page_img_length(&box->style->height))
		return 0;
	if (box->style->position == CSS_POSITION_ABSOLUTE || box->style->position == CSS_POSITION_FIXED)
		return 1;
	up = box->parent;
	return up->node_element && up->node == box->node->parent && display == CSS_DISPLAY_BLOCK &&
	    (up->style->position == CSS_POSITION_ABSOLUTE || up->style->position == CSS_POSITION_FIXED) &&
	    page_img_length(&up->style->width) && page_img_length(&up->style->height) && page_img_bounded(up->style);
}

/* Tells whether a style's minimums and maximums are lengths, a percentage, auto or none (not the size of the content, which a picture changes). */
static int
page_img_bounded(
	const struct css_style *style)
{
	const struct css_length *const lengths[4] = { &style->min_width, &style->max_width, &style->min_height, &style->max_height };
	int i;

	for (i = 0; i < 4; i++) {
		if (lengths[i]->unit != CSS_UNIT_PX && !css_length_relative(lengths[i]) && lengths[i]->unit != CSS_UNIT_AUTO &&
		    lengths[i]->unit != CSS_UNIT_NONE)
			return 0;
	}
	return 1;
}

/* Tells whether a length is one of its own or a percentage of the containing block's (not auto, nor a calculation). */
static int
page_img_length(
	const struct css_length *length)
{
	return length->unit == CSS_UNIT_PX || css_length_relative(length);
}

/* Tells whether a box is an inline svg's (its picture is drawn of what is inside the svg). */
static int
page_svg_picture_box(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG;
}

/* Gives the text boxes of an element's text, or of a pseudo-element's (which are of no node), under box (its box, or an anonymous block in it) the new values when they have its box's. */
static int
page_paint_patch_texts(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct layout_box *element_box,
	const struct css_style *from,
	int depth)
{
	struct layout_box *child;
	struct css_style *style;
	int recolored;
	int error;

	/* Each child: a text box of the element's text, or an anonymous block that holds some. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if ((child->kind == LAYOUT_ANONYMOUS_BLOCK && child->node == NULL) || child->bidi_control) {
			/* Its style has the element's color (box_anonymous_style), and so the marker and the ellipses of its lines. */
			if (child->style->paint_color != from->paint_color || child->style->color != from->color) {
				style = layout_style_own(tree, child);
				if (style == NULL)
					return ENOMEM;
				style->color = from->color;
				style->paint_color = from->paint_color;
				page_paint_patch_own_lines(child);
			}
			error = page_paint_patch_texts(tree, child, element_box, from, depth + 1);
			if (error != 0)
				return error;
			continue;
		}
		/* The letter a ::first-letter took has that one's style, not the element's. */
		if (child->kind != LAYOUT_TEXT || child->pseudo != 0 || child->first_letter)
			continue;
		if (element_box->pseudo == 0 && (child->node == NULL || child->node->parent != element_box->node))
			continue;
		if (!layout_box_paint_same(child, element_box))
			continue;
		recolored = child->style->paint_color != from->paint_color;
		error = layout_box_patch_paint(tree, child, from);
		if (error != 0)
			return error;
		if (recolored)
			page_paint_patch_fragments(child, from->paint_color);
	}

	/* Succeeded: the text boxes paint the new values. */
	return 0;
}

/*
 * Gives the block whose lines hold a text box's fragments: the nearest box above it with lines, through inline boxes
 * alone; NULL when there is none.
 */
static struct layout_box *
page_lines_of(
	const struct layout_box *box)
{
	struct layout_box *up;

	for (up = box->parent; up != NULL; up = up->parent) {
		if (up->lines != NULL)
			return up;
		if (up->kind != LAYOUT_INLINE)
			return NULL;
	}
	return NULL;
}

/*
 * Tells whether the color an element's box paints its text with can change without a new layout: the lines record it
 * in each fragment of the text (page_paint_patch_fragments gives them the new one), in the marker and the ellipses of
 * the box's own lines and of the anonymous blocks in it, whose style has it (page_paint_patch_own_lines), but not when
 * the box or such a block has a ::first-line style of its own, nor when the lines are a fragment's.  element_box is the
 * element's box, of which box is the box or an anonymous block in it.
 */
static int
page_paint_color_patchable(
	const struct layout_box *box,
	const struct layout_box *element_box,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *lines;

	/* The box's own lines. */
	if (box->first_line_style != NULL || box->fragmented)
		return 0;

	/* A marker has the color of its list item (or of its ::marker), which is not the box's when the box only carries it. */
	if (box->marker_style != NULL)
		return 0;
	if (box->marker_length != 0 && element_box->style->display != CSS_DISPLAY_LIST_ITEM)
		return 0;

	/* A list item of blocks may have its marker in the lines of one below it, which the walk of its own lines does not reach. */
	if (box->style->display == CSS_DISPLAY_LIST_ITEM && box->style->list_style != CSS_LIST_NONE &&
	    !box->children_inline && box->marker_length == 0 &&
	    (box->first_child == NULL || box->first_child->marker_length == 0 || box->first_child->kind != LAYOUT_ANONYMOUS_BLOCK))
		return 0;

	/* The lines its text is in, and the anonymous blocks in it. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->kind == LAYOUT_ANONYMOUS_BLOCK && child->node == NULL) {
			if (depth >= LAYOUT_DEPTH_MAX || !page_paint_color_patchable(child, element_box, depth + 1))
				return 0;
			continue;
		}
		if (child->kind != LAYOUT_TEXT)
			continue;
		/* A text of the element's shadow root takes the host's style, but the walk that gives texts their color does not reach it. */
		if (child->pseudo == 0 && child->node != NULL && child->node->parent != element_box->node)
			return 0;
		lines = page_lines_of(child);
		if (lines != NULL && lines->fragmented)
			return 0;
	}
	return 1;
}

/* Gives the marker of a block's first line and the ellipses of its lines the color the block paints with now (no ::first-line style of its own). */
static void
page_paint_patch_own_lines(
	struct layout_box *box)
{
	struct layout_line *line;
	size_t index;
	size_t at;

	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];
		if (line->ellipsis != 0)
			line->ellipsis_color = box->style->paint_color;
		for (at = 0; index == 0 && at < line->fragment_count; at++) {
			if (line->fragments[at].box == box)
				line->fragments[at].color = box->style->paint_color;
		}
	}
}

/* Gives what an element's or a pseudo-element's box has in lines the color the box paints with now: its own lines', and an inline box's own fragments (its edges). */
static void
page_paint_patch_box_lines(
	struct layout_box *box)
{
	page_paint_patch_own_lines(box);
	if (box->kind == LAYOUT_INLINE)
		page_paint_patch_fragments(box, box->style->paint_color);
}

/*
 * Tells whether an element marked as painted differently has no box to take the values: it or an element above it is
 * of display: none (an <img> whose picture came is marked whether it has a box or not).
 */
static int
page_paint_boxless(
	struct page *page,
	const struct dom_node *node)
{
	const struct css_style *kept;
	unsigned depth;

	for (depth = 0; node != NULL && node->type == DOM_ELEMENT && depth <= LAYOUT_DEPTH_MAX; depth++) {
		kept = css_engine_kept_style(page->css, (const struct dom_element *)node);
		if (kept != NULL && kept->display == CSS_DISPLAY_NONE)
			return 1;
		node = node->parent;
	}
	return 0;
}

/*
 * Tells whether the elements below a node have no boxes to take what is painted of them: it is an element whose box
 * has no boxes of its children's (layout_element_childless, as box_build_element tells it of the kept style).  A
 * select's options and optgroups are among them: a list box draws its rows of what the layout made of their styles
 * (their places, sizes and fonts), which a style that differs only in what is painted leaves as they are.  An element
 * without a kept style is not told (whether it has display: contents is not known).
 */
static int
page_paint_childless(
	struct page *page,
	const struct dom_node *node)
{
	const struct css_style *kept;

	if (node->type != DOM_ELEMENT)
		return 0;
	kept = css_engine_kept_style(page->css, (const struct dom_element *)node);
	return kept != NULL && layout_element_childless((const struct dom_element *)node, kept->display == CSS_DISPLAY_CONTENTS);
}

/*
 * Gives the kept style of an element when it is of display: contents (it has no box), and neither it nor an element
 * above it has a shadow tree (the boxes of its text may be the shadow tree's, with the style of a slot), and it is in
 * the document's own tree, not a shadow tree; NULL otherwise and for a node that is not an element.
 */
static const struct css_style *
page_paint_contents_kept(
	struct page *page,
	const struct dom_node *node)
{
	const struct dom_node *up;
	const struct css_style *kept;

	if (node->type != DOM_ELEMENT)
		return NULL;
	kept = css_engine_kept_style(page->css, (const struct dom_element *)node);
	if (kept == NULL || kept->display != CSS_DISPLAY_CONTENTS)
		return NULL;
	for (up = node; up->parent != NULL; up = up->parent) {
		if (up->type == DOM_ELEMENT && ((const struct dom_element *)up)->shadow_root != NULL)
			return NULL;
	}

	/* An element inside a shadow tree has no marks below its host, so the walk may not reach it. */
	if (up != &page->document->node)
		return NULL;
	return kept;
}

/*
 * Gives the kept style of the element a text box is of, when the element is of display: contents (page_paint_contents_kept)
 * and is marked as painted differently; NULL otherwise.
 */
static const struct css_style *
page_paint_contents_text(
	struct page *page,
	const struct layout_box *box)
{
	const struct dom_node *parent;

	if (box->kind != LAYOUT_TEXT || box->node == NULL || box->node->type == DOM_ELEMENT)
		return NULL;
	parent = box->node->parent;
	if (parent == NULL || (parent->change & DOM_CHANGED_PAINT) == 0U)
		return NULL;
	return page_paint_contents_kept(page, parent);
}

/* Tells whether a box is in a block that has a ::first-letter style: its first letter has a box of its own, with that style. */
static int
page_paint_first_letter_above(
	const struct layout_box *box)
{
	int depth;

	for (depth = 0; box != NULL; box = box->parent) {
		if ((box->style->pseudo_elements & (1 << CSS_PSEUDO_ELEMENT_FIRST_LETTER)) != 0)
			return 1;
		if (++depth > LAYOUT_DEPTH_MAX)
			return 1;
	}
	return 0;
}

/* Gives the fragments of a text box, in the lines that hold them, the color it paints with now. */
static void
page_paint_patch_fragments(
	const struct layout_box *box,
	uint32_t color)
{
	struct layout_box *lines;
	struct layout_line *line;
	size_t index;
	size_t at;
	uint32_t painted;

	lines = page_lines_of(box);
	if (lines == NULL)
		return;
	for (index = 0; index < lines->line_count; index++) {
		line = &lines->lines[index];
		painted = color;
		if (index == 0 && lines->first_line_style != NULL && color == lines->style->paint_color)
			painted = lines->first_line_style->paint_color;
		for (at = 0; at < line->fragment_count; at++) {
			if (line->fragments[at].box == box)
				line->fragments[at].color = painted;
		}
	}
}

/* Tells whether the system has a face of its own for a family (an atom, the text system's key of it), such as Arial. */
static int
page_family_drawn(
	const void *family)
{
	const struct vm_string *name;
	uint16_t units[32];
	size_t index;
	int face;

	/* The name's units; none the system knows is as long as the room. */
	name = family;
	if (name->length > sizeof(units) / sizeof(units[0]))
		return 0;
	for (index = 0; index < name->length; index++)
		units[index] = vm_string_at(name, index);

	/* Whether a face goes by the name. */
	face = css_family_face(units, name->length);
	if (face < 0)
		return 0;
	return 1;
}

/* Tells the document's recorder what a change of an element's attribute or state restyles, by the engine's selectors. */
static unsigned
page_change_scope(
	void *context,
	struct dom_element *element,
	int kind,
	const struct vm_string *attribute,
	struct dom_node *child,
	const struct vm_string *old_value)
{
	struct page *page;
	unsigned scope;

	/* Without an engine, what could be reached is everything below the element and its siblings, and the text of generated content. */
	page = context;
	if (page->css == NULL)
		return DOM_RESTYLE_SUBTREE | DOM_RESTYLE_SIBLINGS | DOM_RESTYLE_LAYOUT;
	scope = css_engine_change_scope(page->css, element, kind, attribute, child, old_value);

	/* An image's box is laid out again for a new source when the picture it shows changes (one decoded at once is marked by its load, images.c). */
	if (kind == DOM_CHANGE_ATTRIBUTE && page_image_source_moved(page, element, attribute, old_value))
		scope |= DOM_RESTYLE_LAYOUT;
	return scope;
}

/*
 * Forgets what the layouts reported of the transitions of a subtree that went out of the document (the trees of its shadow roots
 * too): an element put back has no value to change from, as one made new (no layout has shown it), and its animation starts anew
 * when a layout names it.  A link or style element put back processes its sheet again, and has its load or error event once more
 * (unloaded: the node flags it loses for that; 0 for a frame's, which keeps them).  An open popover, a modal dialog and a
 * fullscreen element are none any more.
 */
static void
page_transitions_drop_tree(
	struct dom_node *root,
	unsigned depth,
	uint32_t unloaded)
{
	struct dom_element *element;
	struct dom_node *node;

	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			free(element->transitions);
			element->transitions = NULL;
			element->transition_count = 0U;
			element->transition_capacity = 0U;
			element->transition_box_pass = 0U;
			element->animation_left = 1U;
			element->node.flags &= ~unloaded;
			if ((unloaded & DOM_NODE_LINK_LOADED) != 0U) {
				dom_element_reset_link_judge(element);
				dom_element_reset_style_imports(element);
			}

			if (element->shadow_root != NULL && depth < PAGE_SHADOW_DEPTH_MAX)
				page_transitions_drop_tree(element->shadow_root, depth + 1U, unloaded);
		}
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		node = node == root ? NULL : node->next;
	}
}

/*
 * Drops the styles the engine kept and the transitions the layouts reported for a subtree that went out of the document (its elements
 * may be made again at the same addresses).
 */
static void
page_change_removed(
	void *context,
	struct dom_node *node)
{
	struct page *page;

	page = context;

	/* What left with a state of the user's doings loses it (the elements around one have it too, so its root tells). */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->user_state != 0U)
		page_user_sweep(page);
	if (page->motions != NULL)
		css_motions_drop_tree(page->motions, node);
	page->timelines.serial = 0;
	page_transitions_drop_tree(node, 0U, DOM_NODE_LINK_LOADED | DOM_NODE_STYLE_REFUSED | DOM_NODE_STYLE_PENDING);
	page_containers_drop(page, node);
	if (page->css != NULL && node->type == DOM_ELEMENT)
		css_engine_invalidate(page->css, (struct dom_element *)node, CSS_RESTYLE_SUBTREE | CSS_RESTYLE_DROP);
}

/*
 * Tells how a control of the document stands to the :valid and :invalid of
 * the sheets, for a change of it to be told only when that changes.  A
 * sheet that came or changed since the engine was made has every style
 * computed again by a new one, so what this one is not asked is not missed.
 */
static int
page_control_validity(
	void *context,
	struct dom_element *element)
{
	struct page *page;

	/* Without an engine nothing is known. */
	page = context;
	if (page->css == NULL)
		return -1;
	return css_engine_control_validity(page->css, element);
}

/*
 * Records a successful same-origin child navigation observed by this page.
 * The caller verifies current ownership and origin before recording the URL.
 */
int
page_record_visited(
	struct page *page,
	const struct wb_buffer *url)
{
	struct wb_buffer location;
	char **existing;
	char *copy;
	size_t index;
	int error;

	/* An empty page has no URL against which to resolve a child location. */
	if (page->base == NULL)
		return 0;

	/* Canonicalize the final response URL in the same way as an anchor's href. */
	wb_buffer_init(&location);
	error = page_resolve_location(page->base, wb_buffer_string(url), &location);
	if (error != 0) {
		wb_buffer_release(&location);
		return error;
	}

	/* A repeated navigation leaves the paint generation unchanged. */
	for (index = 0; index < page->visited_urls.count; index++) {
		existing = wb_vector_at(&page->visited_urls, index);
		if (strcmp(*existing, wb_buffer_string(&location)) == 0) {
			wb_buffer_release(&location);
			return 0;
		}
	}

	/* Keep the new URL until the page closes and require a fresh style pass. */
	copy = strdup(wb_buffer_string(&location));
	wb_buffer_release(&location);
	if (copy == NULL)
		return ENOMEM;
	error = wb_vector_push(&page->visited_urls, &copy);
	if (error != 0) {
		free(copy);
		return error;
	}
	page->visits_generation++;
	return 0;
}

/*
 * Parses a complete XML resource (choice says which kind, and its declared type may name its encoding) before adding any of its
 * nodes to the active Document.  One that is not well-formed is shown as the document that says so, with none of its
 * nodes, as in a frame; one that the parser has no support for, or is too large for it, is shown as the text it is,
 * but an SVG is drawn with no script.
 */
static int
page_load_xml(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice,
	int *finish)
{
	struct xml_document *model;
	struct dom_document *parsed;
	struct dom_node *child;
	struct vm_cell *root;
	struct xml_error failure;
	struct wb_units units;
	struct wb_buffer text;
	struct page_document_choice source;
	enum dom_document_content content;
	int encoding;
	int unreadable;
	int error;

	/* The text, in the encoding that the response or the XML declaration names. */
	content = choice->content;
	wb_units_init(&units);
	wb_buffer_init(&text);
	encoding = html_encoding_determine_xml(bytes, length, choice->declared, choice->declared_length);
	error = wb_encoding_decode(encoding, bytes, length, &units, &page->document->character_set);
	if (error == 0)
		error = wb_units_to_utf8(units.data, units.length, &text);

	/* Strict parsing cannot publish a partial source tree. */
	model = NULL;
	memset(&failure, 0, sizeof(failure));
	if (error == 0)
		error = xml_document_parse_flags(&model, text.data, text.length, XML_PARSE_DECODED, &failure);
	wb_buffer_release(&text);
	if (error == ENOMEM) {
		wb_units_release(&units);
		return error;
	}

	/* What the parser cannot read may be well-formed. */
	unreadable = 0;
	if (error == ENOTSUP || error == EOVERFLOW)
		unreadable = 1;

	/*
	 * An SVG is then read as HTML reads it, with no script: the sandbox is set first, as it governs every handler and
	 * script that the document holds or gets later.
	 */
	parsed = NULL;
	if (unreadable && content == DOM_CONTENT_SVG) {
		page_sandbox_add(page, BIND_SANDBOX_SCRIPTS);
		error = page_svg_fallback(page, units.data, units.length, &parsed);
		if (error != 0) {
			wb_units_release(&units);
			return error;
		}
		if (parsed != NULL)
			unreadable = 0;
	}
	wb_units_release(&units);

	/* The source of what cannot be drawn is shown, in the encoding and type it declares. */
	if (unreadable) {
		source = *choice;
		source.kind = PAGE_DOCUMENT_TEXT;
		source.content = DOM_CONTENT_HTML;
		error = page_load_html_typed(page, bytes, length, &source);
		if (error != 0)
			return error;

		/* Succeeded: the source is what the page shows. */
		return 0;
	}

	/* The existing XML projection retains all namespaces and self-closing tags (an SVG read as HTML has its document). */
	if (parsed == NULL && error == 0) {
		error = xml_document_project(page->heap, model, content, &parsed);
		xml_document_destroy(model);
	} else if (parsed == NULL) {
		/* What is wrong with it, in place of what it holds. */
		content = DOM_CONTENT_XML;
		error = xml_document_error(page->heap, &failure, "urn:zedbsd:xml-parser-error", content, &parsed);
	}

	/* Without a tree there is nothing to show. */
	if (error != 0)
		return error;

	/* The projected owner must survive adoption allocations until its last child moves. */
	root = &parsed->node.cell;
	error = vm_heap_add_root(page->heap, &root);
	if (error != 0)
		return error;

	/* Preserve the original Window and Document identity already installed on this Page. */
	page->document->content = content;
	while (parsed->node.first_child != NULL) {
		child = parsed->node.first_child;
		error = dom_adopt(page->document, child);
		if (error != 0)
			break;
		dom_append_child(&page->document->node, child);
	}

	/* The active Document now owns every adopted child or retains the precise adoption failure. */
	vm_heap_remove_root(page->heap, &root);
	if (error != 0)
		return error;

	/* Validated connected classic scripts run as an HTML parser would run them, before document completion events. */
	error = page_xml_scripts_run(page->window, page->document, page_run_script_element, page);
	if (error != 0)
		return error;

	/* Only the still-active owning Window can publish completion after script callbacks. */
	if (page->window->detached)
		return 0;

	/* The document is parsed: the deferred and async scripts, the load events and the style sheets follow, as after an HTML parse. */
	error = page_tell_interactive(page);
	if (error != 0)
		return error;

	/* A caller that finishes later does not wait here for the sheets: the styles are computed so far, as after an HTML parse. */
	if (finish != NULL) {
		error = page_update_styles(page);
		if (error != 0)
			return error;

		/* Succeeded: the rest is the caller's to finish. */
		*finish = 1;
		return 0;
	}

	/* A caller that does not finish later has it all done now. */
	error = page_finish_html(page, 0);
	if (error != 0)
		return error;

	/* Succeeded: the validated XML graph and the script lifecycle are installed. */
	return 0;
}

/*
 * Reads the text of an SVG that the XML parser cannot read as HTML reads it, and makes a new document that holds its
 * svg element alone; *parsed is NULL when there is none.  The caller's sandbox keeps anything in it from running.
 */
static int
page_svg_fallback(
	struct page *page,
	const uint16_t *units,
	size_t length,
	struct dom_document **parsed)
{
	struct dom_document *document;
	struct dom_element *svg;
	struct vm_cell *scratch;
	struct vm_cell *made;
	int error;

	/* Nothing is made until the element is found and moved. */
	*parsed = NULL;

	/* The whole text, into a scratch document which the heap's roots keep until its svg element is moved. */
	error = page_svg_parse_units(page, units, length, &scratch);
	if (error != 0)
		return error;

	/* A text without one is not an SVG to draw. */
	svg = page_svg_first((struct dom_document *)scratch);
	if (svg == NULL) {
		vm_heap_remove_root(page->heap, &scratch);
		return 0;
	}

	/* The new document, rooted before the element is moved into it. */
	document = dom_document_create(page->heap);
	if (document == NULL) {
		vm_heap_remove_root(page->heap, &scratch);
		return ENOMEM;
	}
	made = &document->node.cell;
	error = vm_heap_add_root(page->heap, &made);
	if (error != 0) {
		vm_heap_remove_root(page->heap, &scratch);
		return error;
	}

	/* The element alone goes into it. */
	error = dom_adopt(document, &svg->node);
	if (error == 0)
		dom_append_child(&document->node, &svg->node);
	vm_heap_remove_root(page->heap, &made);
	vm_heap_remove_root(page->heap, &scratch);
	if (error != 0)
		return error;

	/* Succeeded: the new document holds the svg element. */
	*parsed = document;
	return 0;
}

/* Tells whether a script element has something to run: a file it names, or text. */
static int
page_script_has_source(
	const struct dom_element *script)
{
	const struct dom_node *child;
	const struct dom_character_data *data;
	const struct vm_string *source;

	/* A file it names is something to run. */
	source = dom_script_source(script);
	if (source != NULL)
		return 1;

	/* So is any text child that is not empty. */
	for (child = script->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		if (data->data.length != 0)
			return 1;
	}

	/* Nothing to run. */
	return 0;
}

/* Recognize the exact names of XHTML script and meta and of SVG script, rejecting inert, detached and already prepared nodes. */
static int
page_xhtml_eligible(
	const struct dom_node *node,
	const struct dom_document *document)
{
	const struct dom_node *ancestor;
	const struct dom_element *element;
	int same;
	int html;
	int connected;

	/* Only an unprepared element belonging to this current Document is a candidate. */
	if (node->type != DOM_ELEMENT || node->document != document)
		return 0;

	/* Dynamic insertion may already have prepared a snapshotted original node. */
	if ((node->flags & DOM_NODE_SCRIPT_STARTED) != 0U)
		return 0;

	/* XML preserves local-name case and actual namespace identity. */
	element = (const struct dom_element *)node;
	html = element->ns == DOM_NS_HTML;
	if (!html && element->ns != DOM_NS_SVG)
		return 0;

	/* Uppercase script-looking tags are not script elements, and only HTML meta or link elements join document order. */
	same = vm_string_equal_ascii(element->local_name, "script");
	if (!same && html) {
		same = vm_string_equal_ascii(element->local_name, "meta") ||
		    vm_string_equal_ascii(element->local_name, "link");
	}
	if (!same)
		same = vm_string_equal_ascii(element->local_name, "style");
	if (!same)
		return 0;

	/* A saved node must still reach the active Document without crossing an inert template. */
	connected = 0;
	for (ancestor = node->parent; ancestor != NULL; ancestor = ancestor->parent) {
		/* Reaching this root establishes the still-active ownership path. */
		if (ancestor == &document->node) {
			connected = 1;
			break;
		}

		/* Non-element ancestors carry no HTML-template inertness of their own. */
		if (ancestor->type != DOM_ELEMENT)
			continue;

		/* XML's exact lowercase HTML template name keeps its descendants inert. */
		element = (const struct dom_element *)ancestor;
		if (element->ns != DOM_NS_HTML)
			continue;

		/* Foreign or differently cased template-looking tags do not create this HTML boundary. */
		same = vm_string_equal_ascii(element->local_name, "template");
		if (same)
			return 0;
	}

	/* A removed or adopted snapshot has no connected execution path in this Document. */
	if (!connected)
		return 0;

	/* Succeeded: this exact unprepared HTML script or meta remains connected outside inert templates. */
	return 1;
}

/* Loads the top-level document of a response, as its type and first bytes decide. */
static int
page_load_document(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const char *mime,
	size_t mime_length)
{
	struct page_document_choice choice;
	int error;

	/* Picks the parser and loads the document with it. */
	page_document_choose(mime, mime_length, page->window->nosniff, bytes, length, &choice);
	error = page_load_chosen(page, bytes, length, &choice);
	if (error != 0)
		return error;

	/* Succeeded: the document is loaded. */
	return 0;
}

/* Decides what a local file is as a document, from the type its extension declares (or none, which its bytes tell). */
static void
page_file_choose(
	const char *mime,
	const unsigned char *bytes,
	size_t length,
	struct page_document_choice *choice)
{
	int differs;

	/* The type the extensions do not name says nothing. */
	differs = strcmp(mime, "application/octet-stream");
	if (differs == 0)
		mime = "unknown/unknown";
	page_document_choose(mime, strlen(mime), 0, bytes, length, choice);

	/* Such a name does not make a file XML, whose scripts would run: it is a text then. */
	if (differs == 0 && choice->kind == PAGE_DOCUMENT_XML)
		page_document_choose("text/plain", strlen("text/plain"), 0, bytes, length, choice);
}

/* Loads the top-level document as the choice says, with the XML parser or with the HTML one. */
static int
page_load_chosen(
	struct page *page,
	const unsigned char *bytes,
	size_t length,
	const struct page_document_choice *choice)
{
	int error;

	/* The window learns the directive before a script of the document runs. */
	error = page_give_text_arrival(page, choice);
	if (error != 0)
		return error;

	/* An XML document is loaded whole; HTML and a text go through the HTML parser. */
	if (choice->kind == PAGE_DOCUMENT_XML)
		error = page_load_xml(page, bytes, length, choice, NULL);
	else
		error = page_load_html_typed(page, bytes, length, choice);
	if (error != 0)
		return error;

	/* Succeeded: the document is loaded. */
	return 0;
}

/*
 * Takes a location as the page's URL, without its fragment directive, which is
 * kept for the window the document is given to.  A file's path is left as it
 * is: its '#' is a character of the name.
 */
static int
page_set_base(
	struct page *page,
	const char *location)
{
	char *base;
	char *directive;
	int path;
	int error;

	/* A copy of the location (which may be the URL held now), and the directive of the last one let go. */
	base = strdup(location);
	free(page->base);
	page->base = base;
	free(page->text_directive);
	page->text_directive = NULL;
	if (base == NULL)
		return ENOMEM;

	/* A path has no directive. */
	path = wb_os_path_is_absolute(base);
	if (path)
		return 0;

	/* The directive comes off the URL. */
	error = net_url_take_directive(page->base, &directive);
	if (error != 0)
		return error;
	page->text_directive = directive;

	/* Succeeded: the page is at the location. */
	return 0;
}

/*
 * Gives the window the fragment directive the document came with (none, most
 * often), and how the load that makes it was started; before any script of it
 * runs.
 */
static int
page_give_text_arrival(
	struct page *page,
	const struct page_document_choice *choice)
{
	struct bind_text_arrival arrival;
	int html;
	int plain;
	int error;

	/* How the load was started (view.c noted it). */
	memset(&arrival, 0, sizeof(arrival));
	arrival.directive = page->text_directive;
	if (page->text_arrival.has_initiator)
		arrival.initiator = page->text_arrival.initiator;
	arrival.user = page->text_arrival.user;
	arrival.program = page->text_arrival.program;
	arrival.history = page->text_arrival.history;
	arrival.alone = page->text_arrival.alone;

	/* Only text can be looked through: HTML and plain text. */
	html = strcmp(choice->type, "text/html");
	plain = strcmp(choice->type, "text/plain");
	arrival.scrollable_type = html == 0 || plain == 0;

	/* The window keeps it. */
	error = bind_window_set_text_arrival(page->window, &arrival);
	if (error != 0)
		return error;

	/* Succeeded: the window holds the directive. */
	return 0;
}

static int
page_gather_styles(
	struct vm_cover cover,
	struct page *page,
	const char *why)
{
	struct css_ahead_memo memo;
	const struct css_engine *retired;
	uint64_t arena;
	uint64_t kept;
	int64_t started;
	int count;
	int carried;
	int error;

	/* What the engine that goes had grown to, for the line that tells why it goes. */
	started = wb_stats_now_us();
	arena = 0;
	kept = 0;
	if (page->css != NULL && wb_watch_on()) {
		arena = css_engine_arena_bytes(page->css);
		kept = css_engine_kept_styles(page->css);
	}

	/*
	 * What the layout learned of the time of this document's styles goes on to the new engine while its CSS may be the
	 * last engine's: no fetched sheet arrived since that engine was made (the count of the sheets that came), and no change
	 * since may have changed the set of sheets (a sheet that went, a style or link element put in, taken out or edited).
	 * Otherwise the new engine learns it again.
	 */
	carried = 0;
	if (page->css != NULL && page->styled_sheets == page->sheets_generation && !dom_change_needs_sheets(page->document)) {
		memo = *css_engine_ahead_memo(page->css);
		carried = 1;
	}

	/* A new engine with the user agent's sheet. */
	page_cache_fold(page);
	count = 0;
	for (retired = page->retired_css; retired != NULL; retired = css_engine_previous(retired))
		count++;
	if (page->css != NULL && count < PAGE_STYLE_RETIRED_MAX) {
		/*
		 * The styles of the last layout, and those a script read since of what no layout has shown yet, stay for what the
		 * new ones change from (the engine goes on naming the one it took the place of).
		 */
		css_engine_set_restyling(page->css, NULL, NULL);
		css_engine_set_marks(page->css, 0);
		page->retired_css = page->css;
	} else {
		css_engine_destroy(page->css);
	}
	page->css = NULL;
	error = css_engine_create(&page->css, page->heap);
	if (error != 0)
		return error;
	if (carried)
		*css_engine_ahead_memo(page->css) = memo;
	page->cache.engines++;
	if (page->visited_urls.count != 0)
		css_engine_set_visited_lookup(page->css, page_link_visited, page);
	css_engine_set_control_check(page->css, bind_control_check, NULL);
	css_engine_set_view_transition(page->css, page->vt_active, page->vt_types, page->vt_type_count);
	css_engine_set_color_scheme(page->css, page->dark);
	css_engine_set_window_fullscreen(page->css, page->window_fullscreen);
	page_update_color_scheme(page);
	css_engine_set_screen(page->css, (float)page->screen_width, (float)page->screen_height);
	css_engine_set_base_zoom(page->css, (float)page->device_scale);
	css_engine_set_zero_lookup(page->css, page_zero_width, page);
	page_viewport_engine(page);
	css_engine_set_restyling(page->css, page_style_restyling, page);
	css_engine_set_marks(page->css, 1);
	css_engine_set_previous(page->css, page->retired_css);
	css_engine_set_element_url_resolver(page->css, page_style_url, page);
	css_engine_set_base_url_resolver(page->css, page_style_base_url, page);

	/* The transitions that run go on through the new engine (without the table the styles are the cascade's alone). */
	if (page->motions == NULL) {
		if (css_motions_create(&page->motions) == 0) {
			css_motions_set_clock(page->motions, page_motion_clock, page);
			css_motions_watch_timelines(page->motions, page_timelines_changed, page);

			/* A view transition's tree is laid out at every frame by page_view_transition_tick. */
			css_motions_transition_framed(page->motions);
		}
	}
	css_engine_set_motions(page->css, page->motions);

	/* The document's sheets, parsed once and lent to the engine, their shadow trees noted anew. */
	bind_style_trees_release(&page->style_trees);
	page->style_trees_stale = 1;
	error = page_sheets_add(page, &page->style_trees);
	if (error != 0)
		return error;

	/* The table says what the engine has. */
	page->style_trees_stale = 0;

	/* Counts the engine, and tells why it was made. */
	wb_stats_add(WB_STAT_STYLE_PAGE_ENGINES_COUNT, 1);
	if (wb_watch_on())
		wb_watch_line("page engine at=%lld took=%lld why=%s arena=%llu kept=%llu", (long long)started, (long long)(wb_stats_now_us() - started), why,
		    (unsigned long long)arena, (unsigned long long)kept);

	/* Succeeded: the sheets match the document of this generation (a layout made before them is stale). */
	page->gathered++;
	page->styled_generation = page_generation(page);
	page->styled_visits = page->visits_generation;

	/* The changes recorded so far are in this engine's styles (it computed them whole); a subtree that leaves is dropped from them, and with the cache on the later changes tell what else to drop. */
	(void)dom_changes_take_style(page->document, NULL, NULL);
	page->document->change_removed = page_change_removed;
	page->document->control_validity = page_control_validity;
	page->document->control_validity_context = page;
	page->document->change_scope_context = page;

	/* The states of the user's doings the sheets name, which a change of one is told for. */
	page->document->user_states = css_engine_user_states(page->css);
	if (page_cache_mode() != PAGE_CACHE_OFF) {
		page->document->change_scope = page_change_scope;
		css_engine_set_changed(page->css, page_style_changed, page);
		css_engine_set_painted(page->css, page_style_painted, page);
	}

	/* The links whose sheets have arrived tell their scripts (a handler may change the document); a layout or a script leaves them to page_set_time. */
	return page_sheets_fire_links(cover, page);
}

/* A visited paint lookup cannot consult any history outside this page. */
static int
page_link_visited(
	void *context,
	struct dom_element *element)
{
	struct page *page;
	struct dom_attribute *attribute;
	struct vm_string *name;
	struct wb_buffer href;
	struct wb_buffer location;
	const char *base;
	char **existing;
	size_t index;
	int visited;
	int error;

	/* Read only the HTML link's href; an absent or invalid URL is unvisited. */
	page = context;
	name = vm_atom_from_ascii(page->heap, "href");
	if (name == NULL)
		return 0;
	attribute = dom_element_find_attribute(element, DOM_NS_NONE, name);
	if (attribute == NULL)
		return 0;
	if (page->base == NULL)
		return 0;

	/* Resolve link and navigation through the same URL normalization. */
	wb_buffer_init(&href);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(attribute->value, &href);
	base = page->base;
	if (error == 0 && element->node.document == page->document)
		error = page_document_base(page, &base);
	if (error == 0 && base == NULL)
		error = EINVAL;
	if (error == 0)
		error = page_resolve_location(base, wb_buffer_string(&href), &location);

	/* Search only the successful child navigations this page observed. */
	visited = 0;
	if (error == 0) {
		for (index = 0; index < page->visited_urls.count; index++) {
			existing = wb_vector_at(&page->visited_urls, index);
			if (strcmp(*existing, wb_buffer_string(&location)) == 0) {
				visited = 1;
				break;
			}
		}
	}
	wb_buffer_release(&href);
	wb_buffer_release(&location);
	return visited;
}

/* Appends the text of a node's text children. */
static int
page_text_of(
	const struct dom_node *node,
	struct wb_units *units)
{
	const struct dom_node *child;
	const struct dom_character_data *text;
	int error;

	/* Joins the text children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (child->type != DOM_TEXT)
			continue;
		text = (const struct dom_character_data *)child;
		error = wb_units_append(units, text->data.data, text->data.length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is appended. */
	return 0;
}

/* Dumps a node's children at a depth. */
static int
page_dump_node(
	const struct dom_node *node,
	int depth,
	struct wb_buffer *out)
{
	const struct dom_node *child;
	const struct dom_element *element;
	const struct dom_character_data *text;
	size_t index;
	int error;

	/* One line per child, elements followed by their attributes and children. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = page_indent(out, depth);
		if (error != 0)
			return error;
		switch (child->type) {
		case DOM_ELEMENT:
			element = (const struct dom_element *)child;
			error = wb_buffer_append_string(out, "<");
			if (error != 0)
				return error;
			if (element->ns == DOM_NS_SVG) {
				error = wb_buffer_append_string(out, "svg ");
				if (error != 0)
					return error;
			}

			/* Foreign MathML elements keep their namespace marker. */
			if (element->ns == DOM_NS_MATHML) {
				error = wb_buffer_append_string(out, "math ");
				if (error != 0)
					return error;
			}

			/* The local name and closing delimiter finish the element line. */
			error = page_append_string(out, element->local_name);
			if (error != 0)
				return error;
			error = wb_buffer_append_string(out, ">\n");
			if (error != 0)
				return error;
			for (index = 0; index < element->attribute_count; index++) {
				error = page_indent(out, depth + 1);
				if (error != 0)
					return error;
				error = page_append_string(out, element->attributes[index].name);
				if (error != 0)
					return error;
				error = wb_buffer_append_string(out, "=\"");
				if (error != 0)
					return error;
				error = page_append_string(out, element->attributes[index].value);
				if (error != 0)
					return error;
				error = wb_buffer_append_string(out, "\"\n");
				if (error != 0)
					return error;
			}

			/* Then its children. */
			error = page_dump_node(child, depth + 1, out);
			if (error != 0)
				return error;
			break;
		case DOM_TEXT:
			text = (const struct dom_character_data *)child;
			error = wb_buffer_append_string(out, "\"");
			if (error != 0)
				return error;
			error = wb_units_to_utf8(text->data.data, text->data.length, out);
			if (error != 0)
				return error;
			error = wb_buffer_append_string(out, "\"\n");
			if (error != 0)
				return error;
			break;
		case DOM_COMMENT:
			text = (const struct dom_character_data *)child;
			error = wb_buffer_append_string(out, "<!-- ");
			if (error != 0)
				return error;
			error = wb_units_to_utf8(text->data.data, text->data.length, out);
			if (error != 0)
				return error;
			error = wb_buffer_append_string(out, " -->\n");
			if (error != 0)
				return error;
			break;
		case DOM_DOCUMENT_TYPE:
			error = wb_buffer_append_string(out, "<!DOCTYPE ");
			if (error != 0)
				return error;
			error = page_append_string(out, ((const struct dom_doctype *)child)->name);
			if (error != 0)
				return error;
			error = wb_buffer_append_string(out, ">\n");
			if (error != 0)
				return error;
			break;
		default:
			error = wb_buffer_append_string(out, "?\n");
			if (error != 0)
				return error;
			break;
		}
	}

	/* Succeeded: the children are dumped. */
	return 0;
}

/* Computes and dumps an element's style, then its element children's. */
static int
page_dump_style_node(
	struct page *page,
	struct dom_element *element,
	const struct css_style *parent,
	int depth,
	struct wb_buffer *out)
{
	struct css_style *style;
	struct dom_node *child;
	int error;

	/* Computes the style (on the heap: the recursion would otherwise use much stack). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = css_engine_compute(page->css, element, parent, style);
	if (error != 0) {
		free(style);
		return error;
	}

	/* Emits one complete style line before recursively visiting children. */
	error = page_dump_style_line(element, style, depth, out);
	if (error != 0) {
		free(style);
		return error;
	}

	/* The element children, below the depth limit. */
	error = 0;
	if (depth < PAGE_DUMP_DEPTH) {
		for (child = element->node.first_child; child != NULL && error == 0; child = child->next) {
			if (child->type == DOM_ELEMENT)
				error = page_dump_style_node(page, (struct dom_element *)child, style, depth + 1, out);
		}
	}

	/* The style is no longer needed. */
	free(style);
	if (error != 0)
		return error;

	/* Succeeded: the subtree's styles are dumped. */
	return 0;
}

/* Appends one computed-style line, checking every buffer expansion. */
static int
page_dump_style_line(
	const struct dom_element *element,
	const struct css_style *style,
	int depth,
	struct wb_buffer *out)
{
	static const char *const displays[] = {
		"inline", "block", "inline-block", "list-item", "none", "table", "table-row", "table-cell", "flex", "contents", "grid",
		"table-row-group", "table-caption", "inline-table", "table-column", "inline-grid", "inline-flex"
	};
	const char *display;
	int side;
	int error;

	/* A display added to enum css_display needs its name here. */
	_Static_assert(sizeof(displays) / sizeof(displays[0]) == CSS_DISPLAYS, "each display has its name");

	/* Appends the element name. */
	error = page_indent(out, depth);
	if (error != 0)
		return error;
	error = page_append_string(out, element->local_name);
	if (error != 0)
		return error;

	/* The display's name; a number that is no display's is told as such. */
	display = "?";
	if (style->display >= 0 && style->display < CSS_DISPLAYS)
		display = displays[style->display];

	/* The name and the main computed properties. */
	error = wb_buffer_printf(out, " display=%s font-size=%.2f weight=%g italic=%d color=#%08x background=#%08x",
	    display, (double)style->font_size, (double)style->font_weight, style->font_italic,
	    (unsigned)style->color, (unsigned)style->background_color);
	if (error != 0)
		return error;

	/* Appends all four margins in established order. */
	error = wb_buffer_append_string(out, " margin=");
	if (error != 0)
		return error;
	for (side = 0; side < 4; side++) {
		if (side > 0) {
			error = wb_buffer_append_string(out, ",");
			if (error != 0)
				return error;
		}

		/* The current margin follows its separator. */
		error = page_append_length(out, &style->margin[side]);
		if (error != 0)
			return error;
	}

	/* Appends all four paddings in established order. */
	error = wb_buffer_append_string(out, " padding=");
	if (error != 0)
		return error;
	for (side = 0; side < 4; side++) {
		if (side > 0) {
			error = wb_buffer_append_string(out, ",");
			if (error != 0)
				return error;
		}

		/* The current padding follows its separator. */
		error = page_append_length(out, &style->padding[side]);
		if (error != 0)
			return error;
	}

	/* Appends the border widths and final computed width. */
	error = wb_buffer_printf(out, " border=%.1f,%.1f,%.1f,%.1f width=", (double)style->border_width[0], (double)style->border_width[1],
	    (double)style->border_width[2], (double)style->border_width[3]);
	if (error != 0)
		return error;
	error = page_append_length(out, &style->width);
	if (error != 0)
		return error;
	error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* Succeeded: the line is complete and its caller may visit children. */
	return 0;
}

/* Appends two spaces per level. */
static int
page_indent(
	struct wb_buffer *out,
	int depth)
{
	int level;
	int error;

	/* The html5lib format's prefix and the indentation. */
	error = wb_buffer_append_string(out, "| ");
	if (error != 0)
		return error;
	for (level = 0; level < depth; level++) {
		error = wb_buffer_append_string(out, "  ");
		if (error != 0)
			return error;
	}

	/* Succeeded: the next field starts at the requested tree depth. */
	return 0;
}

/* Appends a VM string as UTF-8. */
static int
page_append_string(
	struct wb_buffer *out,
	const struct vm_string *string)
{
	int error;

	/* Converts the string. */
	error = vm_string_to_utf8(string, out);
	if (error != 0)
		return error;

	/* Succeeded: all string bytes are in the dump. */
	return 0;
}

/* Appends a computed length as text. */
static int
page_append_length(
	struct wb_buffer *out,
	const struct css_length *length)
{
	int error;

	/* The unit decides the form. */
	switch (length->unit) {
	case CSS_UNIT_PX:
		error = wb_buffer_printf(out, "%.2f", (double)length->value);
		break;
	case CSS_UNIT_PERCENT:
		error = wb_buffer_printf(out, "%.2f%%", (double)length->value);
		if (error != 0)
			return error;
		if (length->offset != 0) {
			error = wb_buffer_printf(out, "%+.2f", (double)length->offset);
			if (error != 0)
				return error;
		}

		break;
	case CSS_UNIT_CALC:
		error = wb_buffer_printf(out, "calc#%u(at0=%.2fpx)", (unsigned int)length->value, (double)length->offset);
		break;
	case CSS_UNIT_CALC_MIX:
		error = wb_buffer_printf(out, "calcmix#%u(share=%.3f)", (unsigned int)length->value, (double)length->offset);
		break;
	case CSS_UNIT_AUTO:
		error = wb_buffer_append_string(out, "auto");
		break;
	default:
		error = wb_buffer_append_string(out, "?");
		break;
	}

	/* A failed append cannot be reported as a complete length. */
	if (error != 0)
		return error;

	/* Succeeded: the complete length representation was appended. */
	return 0;
}

/* Finds the first HTML <title> element under a node, in document order. */
static const struct dom_node *
page_find_title(
	const struct dom_node *node,
	int depth)
{
	const struct dom_node *child;
	const struct dom_node *found;
	int is_title;

	/* The search stops at the depth the dumps stop at. */
	if (depth > PAGE_DUMP_DEPTH)
		return NULL;

	/* The node itself. */
	is_title = dom_element_is(node, DOM_NS_HTML, DOM_TAG_TITLE);
	if (is_title)
		return node;

	/* Otherwise its children, in order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		found = page_find_title(child, depth + 1);
		if (found != NULL)
			return found;
	}

	/* No title under the node. */
	return NULL;
}

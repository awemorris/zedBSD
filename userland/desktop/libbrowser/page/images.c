/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page's images: the <img> sources and <object> data fetched and decoded before
 * the page is laid out, and the background images when the layout asks
 * for them, kept by their location and CORS mode for the life of the page (a source
 * that could not be fetched or decoded is remembered as failed, and not
 * fetched again).  With the embedder's loader, an http or https image is
 * fetched without blocking: its entry waits (no image yet) until the
 * loader's callback decodes it and counts it in the page's
 * images_generation, which lays the page out again.  Other locations (a
 * file, a data: URL), and every location without a loader, are read at
 * once.  An <img> whose source a script set, or that the layout first
 * found, is watched until its image is decoded or failed, when its load
 * or error event is fired.  A picture of several frames (image/anim.h)
 * shows its first and keeps the body of its file and what reads the
 * frames of it.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "net/net.h"
#include "image/anim.h"
#include "base/os-file.h"
#include "base/stats.h"
#include "base/watch.h"
#include "base/os-system.h"
#include "base/thread.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * A raster picture's bytes handed to the decode threads, and what they became.
 * Only next, previous, stage and dropped are read or written under images_jobs_lock;
 * the rest belong to whoever has the job (the thread that unpacks it, then the page's thread).
 * A decode thread touches the job's page only under the lock and only while the job is not
 * dropped: the page does not move, and its thread drops each of its jobs before it frees it.
 */
struct images_job {
	struct images_job *next;
	struct images_job *previous;
	struct page *page;
	unsigned char *bytes;
	size_t length;
	struct img_bitmap bitmap;
	/* Whether the page's thread is woken when the job is done (page_wake); fixed when the job is queued. */
	int wakes;
	int error;
	int stage;
	int dropped;
	/* Whether the picture was not on the screen when the job was queued (it waits behind the jobs of those that were), and the bytes of pixels it counts for the page's near ones. */
	int near;
	size_t near_bytes;
	/* What reads the frames of a moving picture the first decode found (it reads the job's bytes; NULL: a still one). */
	struct img_anim *anim;
	/*
	 * For a job that makes a frame (NULL for a first decode): the motion, which is the job's own only when the job is
	 * dropped while its thread has it, the frame asked for (for a first decode, the frame shown to begin with), and where
	 * its picture differs from the one composed before.
	 */
	struct images_motion *motion;
	int frame;
	int changed[4];
};

/* Where a job is: waiting for a thread, being decoded, or done. */
enum images_stage {
	IMAGES_JOB_QUEUED,
	IMAGES_JOB_RUNNING,
	IMAGES_JOB_DONE
};

/* How many frames at most are skipped to catch up, and how close to its time (ms) a frame is shown with the others. */
#define IMAGES_FRAMES_SKIPPED	4
#define IMAGES_FRAME_SLACK_MS	8.0

/*
 * The frames of a moving picture: the body of its file (the motion's own) and what reads the frames of it, the frame
 * shown, and the one made ahead.  While job is queued or running, anim is the decode thread's and the page's thread
 * reads none of it; what it needs of the frames is kept here.
 */
struct images_motion {
	unsigned char *bytes;
	size_t length;
	struct img_anim *anim;
	struct images_job *job;
	int shown;
	/* How long (ms) the frame shown lasts, and the one made ahead; and whether that one is the last of the last play. */
	int shown_delay;
	int ready_delay;
	int last;
	/* The frame made ahead (ready.pixels NULL: none), which one it is and where it differs from the one shown. */
	struct img_bitmap ready;
	int ready_frame;
	int ready_changed[4];
	/* The first frame, for the scripts that read the picture while another frame is shown (pixels NULL: not made). */
	struct img_bitmap still;
	/* How many whole plays ended, when (the page's clock, ms; 0: not begun) the frame shown ends, and whether it moves no more. */
	int played;
	double due;
	int ended;
};

/* The decode threads' queue (first to last, and how many jobs it holds), their wake, the wake of the page threads that wait for a job, and how many threads run, may run and (images_idle, below) wait. */
static struct wb_static_mutex images_jobs_lock = WB_STATIC_MUTEX_INIT;
static struct wb_cond images_jobs_wake;
static struct wb_cond images_jobs_done;
static struct images_job *images_jobs_first;
static struct images_job *images_jobs_last;
static size_t images_jobs_queued;
static unsigned images_workers;
static unsigned images_limit;
static int images_limit_known;

/* The pixels a picture has at least for its body to be kept, and the pixels of such pictures a page keeps at least (images_trim). */
#define IMAGES_TRIM_LEAST	((size_t)128 * 1024U)
#define IMAGES_TRIM_BUDGET	((size_t)64 * 1024U * 1024U)

/* The largest count of decode threads a test may ask for. */
#define IMAGES_WORKERS_MOST	64U

/* How long a decode thread waits for a job before it ends, while another one runs besides it. */
#define IMAGES_IDLE_MS		5000U

/* What a slot of the decode threads holds: no thread, a thread that runs, or one that ended and is not joined yet. */
enum images_thread_state {
	IMAGES_THREAD_FREE = 0,
	IMAGES_THREAD_RUNS,
	IMAGES_THREAD_ENDED
};

/*
 * One decode thread's slot: the thread's handle until it is joined, and its state (an enum images_thread_state).  A thread
 * is given its slot when it starts, and marks it ended as the last thing it does under the queue's lock.
 */
struct images_thread {
	struct wb_thread thread;
	int state;
};

/*
 * The slots of the decode threads, and how many hold a thread that ended and waits to be joined.  Read and written under
 * images_jobs_lock.  An ended thread's slot (and its stack) is given back by a running thread or by the page's thread that
 * next queues a job.
 */
static struct images_thread images_threads[IMAGES_WORKERS_MOST];
static unsigned images_threads_ended;

/* The least time between two looks at where the pictures being fetched stand, while the page does not scroll (images_rank). */
#define IMAGES_PLACES_INTERVAL_US	100000

/* How far from the viewport a picture is: on it, a screen ahead of it (and a quarter of a screen behind), or further. */
enum images_tier {
	IMAGES_TIER_UNKNOWN = 0,
	IMAGES_TIER_VISIBLE,
	IMAGES_TIER_NEAR,
	IMAGES_TIER_FAR
};

/* What a look at the boxes of a picture's <img> elements found (images_places): no such look or element, elements without a box, or where the boxes are. */
enum images_boxed {
	IMAGES_BOXED_UNKNOWN = 0,
	IMAGES_BOXED_NONE,
	IMAGES_BOXED_AT
};

static unsigned images_idle;

/* The deepest element nesting the walk descends (the parser caps nesting too). */
#define IMAGES_DEPTH		512

/*
 * The location an <img> that names no image is watched under.  It is no
 * image of the table's: images_fetch takes only resolved URLs, so the table
 * never holds an entry for it, and the watch ends with an error event.
 */
#define IMAGES_NO_LOCATION	""

/*
 * The CORS mode an <img> asks for its picture with: none (no crossorigin
 * attribute: no-cors, with cookies, and the picture is tainted when it is
 * of another origin), anonymous (cookies go only while the request stays in
 * the page's origin) and use-credentials (cookies go, and the response must
 * allow them).
 */
#define IMAGES_MODE_NONE		PAGE_CORS_NONE
#define IMAGES_MODE_ANONYMOUS		PAGE_CORS_ANONYMOUS
#define IMAGES_MODE_CREDENTIALS		PAGE_CORS_CREDENTIALS

/*
 * One image of the page: the location its source resolved to (the key),
 * the decoded bitmap, whether it failed, and while it is being fetched its
 * request and the page it is for.  The table holds pointers to these, so
 * that a bitmap the layout and the display list point at does not move
 * when the table grows.
 */
/*
 * An inline svg's drawing that waits until its items come near the viewport (its bitmap has the size and no pixels):
 * whether it waits, the box the display list asked for it with, and where the list's items that show it stand (the
 * number of the list, the extent, and whether one is fixed or transformed).
 */
struct images_wait {
	int pending;
	const struct layout_box *box;
	uint32_t noted;
	layout_unit top;
	layout_unit bottom;
	int pinned;
};

struct page_image_variant {
	int width;
	int height;
	/* How many times the size its box shows it at an inline svg's is drawn at. */
	float magnify;
	/* An inline svg's: whether its markup or style changed since it was drawn (drawn again where it is next asked for). */
	int stale;
	/* The page's images_variant_clock when it was last asked for. */
	uint32_t used;
	struct img_bitmap bitmap;
	struct images_wait wait;
	/*
	 * A cover's drawing (page_svg_cover): the foreignObject it is of (only compared, never read; NULL: a drawing of the
	 * picture), and the map and the svg's size it was drawn with.
	 */
	const struct dom_element *cover;
	struct vec_matrix cover_map;
	int cover_svg_width;
	int cover_svg_height;
	/*
	 * A <mask> record's drawing (page_svg_mask): the area it was drawn over (left, top, width and height from the border
	 * box, in layout pixels), the border box's width and height, and the zoom.
	 */
	float mask_place[4];
	float mask_box[2];
	float mask_zoom;
};

struct page_image {
	char *location;
	int mode;
	/*
	 * The number of the window whose img-src the picture was asked under, which keeps it apart from other windows'
	 * (bind_csp_governs; 0: no policy judges it, and every window under none shares it).
	 */
	uint64_t governed;
	/* The hash of the location and mode the index finds the image by. */
	uint32_t location_hash;
	struct img_bitmap bitmap;
	int failed;
	/*
	 * The URL the picture ended at after redirects (NULL: not known, of another origin to every document), each
	 * document that shows it deciding by its own origin whether it is its own.  A picture asked for with a CORS mode is
	 * the requester's (the origin that asked, which the table tells it by), and its response's leave to that origin
	 * to read it (Access-Control-Allow-Origin) without and with credentials.
	 */
	char *final_url;
	/* The redirects of its fetch that changed origin (net_response's origin_changes). */
	int origin_changes;
	/* Set when a CORS redirect tainted the request origin to opaque ("null"). */
	int origin_tainted;
	struct bind_origin requester;
	int cors_anonymous;
	int cors_credentials;
	/* Whether the decoded picture is an SVG document rather than a raster image. */
	int svg_document;
	/* Whether the response's Content-Disposition marks it as an attachment. */
	int attachment;
	/* Framing headers (Content-Security-Policy and X-Frame-Options) of the response, or NULL when none came. */
	char *frame_headers;
	size_t frame_headers_length;
	/* Nonzero when copying the response's framing headers ran out of memory. */
	int frame_headers_oom;
	/* What its resource entry names as the initiator, and whether the page's own document asked for it (a frame's picture is its frame's). */
	const char *initiator;
	int timing_own;
	struct page *page;
	struct net_request *request;
	/* The body of the response that came, kept for the page's thread to decode with the others that came by then (NULL: none waits). */
	unsigned char *arrived;
	size_t arrived_length;
	/* The job that decodes the body of the response on the decode threads (NULL: none does). */
	struct images_job *job;
	/* The frames of a moving picture (NULL: the picture does not move). */
	struct images_motion *motion;
	/*
	 * Whether the size of the picture is known from its header while its job decodes the pixels: the bitmap then has
	 * its size and no pixels; and whether the pixels of such a picture could not be decoded (it keeps its size).
	 */
	int sized;
	int undecodable;
	/* Whether the pixels that came are of another size than the header gave, which the bitmap took in place. */
	int resized;
	/* A vector picture's markup, kept to draw it again at the size it is shown at, and those drawings. */
	unsigned char *markup;
	size_t markup_length;
	struct page_image_variant **variants;
	size_t variant_count;
	/* An inline svg's: the digests of the markup and of the page's style its bitmap was drawn from, the document's svg_reference_generation then (a frame's with the page's added), and the engine that styles it (drawn again at the size it is laid out at). */
	uint64_t markup_digest;
	uint64_t style_digest;
	uint32_t reference_generation;
	/*
	 * An inline svg's: its svg element (only compared, never read), what its picture names by id (PAGE_SVG_NAMES_*, as
	 * the style digest last found), the document's svg_ids_generation it was last looked at under, and the page's
	 * svg_pictures_generation its bitmap was drawn at.
	 */
	const struct dom_element *svg;
	int names;
	uint32_t ids_generation;
	uint32_t pictures_generation;
	/* The document and its svg_markup_generation the markup digest was last found right at (the digest is not worked out again while they stay). */
	const struct dom_document *markup_document;
	uint32_t markup_generation;
	/*
	 * The engine, its css_engine_svg_epoch and the document's svg_markup_generation the style digest was last worked
	 * out at, from styles the engine keeps alone (the digest is not worked out again while they stay); NULL: none.
	 */
	const struct css_engine *style_css;
	uint64_t style_epoch;
	const struct dom_document *style_document;
	uint32_t style_generation;
	/* The text system's text_select_serial the style digest was worked out under. */
	uint64_t style_fonts;
	int inline_svg;
	/*
	 * Set for the record of a <mask> element that a box's mask names (only compared, never read): the record has no size or
	 * pixels, and each of its drawings is of the size one box covers with it.  It is an inline svg's record (inline_svg)
	 * in all else, reference_generation and style_epoch being those its drawings were made at.
	 */
	const struct dom_element *mask;
	/* How the coverage of a <mask> record is read (enum css_mask_mode): each mode of an element has a record of its own. */
	int mask_mode;

	/* An inline svg's: set when it has a <text>, drawn with the fonts (as the style digest last found). */
	int has_text;
	/* An inline svg's: set while none of its children is drawn, its picture then being laid out by its size and never given pixels. */
	int blank;
	/* The engine that styled it last; a frame's may be gone since, so images_svg_paint asks the frame's window instead. */
	struct css_engine *svg_css;
	/* An inline svg's: the page's layout it was last looked up in (images_epoch), and whether a sweep found a box or an item that points at it. */
	uint32_t epoch;
	int marked;
	/*
	 * Whether a box may show it for something else than an <img> watched for it (a style's URL, an <object>'s data), and
	 * where it is in telling the layout it came (images_note_settled): 0 told (or never on its way with the loader), 1 on
	 * its way with the loader, 2 come and among the ones being told now, 3 one of those told of: a watched element was
	 * marked for it, or an inline svg draws it (one left at 2 had neither, and every box is made again for it).
	 */
	int unwatched_use;
	int arriving;
	/* The display list it was last found in (page's images_note; 0: never), and where it stood there (its items' extent, and whether any is fixed). */
	uint32_t noted;
	layout_unit note_top;
	layout_unit note_bottom;
	int note_pinned;
	/* Whether a list made while it waited for its pixels has it in a mask, whose other layers the list left out. */
	int mask_waits;
	/*
	 * How far behind the other images its fetch waits (net_send's background, images_rank), where its <img> elements stood when
	 * last looked at while it was fetched (images_places: the extent of their boxes, in the document's device pixels), and
	 * what their fetchpriority says (images_fetch_priority).
	 */
	int background;
	enum images_boxed boxed;
	layout_unit box_top;
	layout_unit box_bottom;
	int asked_priority;
	/* The body of a response whose decoding waits until the picture is near the viewport (its size is known from the header; NULL: none is held). */
	unsigned char *held;
	size_t held_length;
	/* The body the picture's pixels were decoded from, kept so that they can be let go and decoded again (NULL: a small or a vector picture's, or one held). */
	unsigned char *encoded;
	size_t encoded_length;
	/* Whether its pixels were let go for the budget (images_trim) and have not come again. */
	int trimmed;
	/*
	 * How a moving picture whose pixels were let go goes on when they come again: the frame it shows then (the one it ended
	 * at, or the first one), how many whole plays are over, and whether it moves no more.
	 */
	int again_frame;
	int again_played;
	int again_ended;
	/* Set once a frame's document shows it, or a cross-fade is made of it: the page's display list does not tell where that is, so its pixels are kept. */
	int framed;
	/* An inline svg's own picture's drawing, when it waits. */
	struct images_wait base_wait;
	/*
	 * Whether a <use> of the page names an element of this SVG document, and the document parsed from its bytes (kept by
	 * the heap's root at svg_root; NULL: not come, not SVG, or not of the page's origin).
	 */
	int svg_resource;
	struct vm_cell *svg_root;
	/* Whether the URL the document ended at is of the page's origin: 0 not looked at yet, 1 it is (a use draws its elements), -1 it is not. */
	int svg_origin;
	/*
	 * Set once an <image> of an inline svg names it.  No item of the display list stands for such an image, so it is
	 * never taken for far from the viewport; and the svg is drawn again when the pixels come.
	 */
	int svg_drawn;
};

/* What an href of a <use> names before its fragment (page->svg_resources). */
struct page_svg_resource {
	char *href;
	unsigned long url_epoch;
	struct page_image *image;
};

/*
 * What a sweep of the inline svg pictures found pointing at them: each one's
 * bitmap and drawings by address (open addressing, a power of two slots at
 * most half used), and the boxes still to be walked.  failed is set when
 * memory ran out, and nothing is freed then.
 */
struct images_mark_slot {
	const struct img_bitmap *bitmap;
	struct page_image *image;
	struct images_wait *wait;
	/* Set to 1 when something points at the bitmap (page_bitmaps_shown), NULL when nobody asks. */
	int *shown;
};

struct page_image_marks {
	struct images_mark_slot *slots;
	size_t capacity;
	struct wb_vector boxes;
	int failed;
};

/* How many inline svg pictures more than twice the ones the last sweep kept the table holds before it is swept again. */
#define IMAGES_SWEEP_SLACK	64U

/* One candidate of a srcset: its URL, and its density (negative: it has a width instead). */
struct images_candidate {
	char *url;
	float density;
	int width;
};

/* The most composed pictures a page keeps, and the largest side of one. */
#define IMAGES_CROSS_FADES 64
#define IMAGES_CROSS_FADE_SIDE 4096

/* The picture composed for one -webkit-cross-fade() value, from the pictures of these lineages. */
struct images_cross_fade {
	const struct vm_string *url;
	uint64_t from;
	uint64_t to;
	struct img_bitmap bitmap;
};

/* An <img> (a root of the page's heap while it is watched) and the location whose event it waits for. */
struct page_image_watch {
	struct dom_element *element;
	char *location;
	int mode;
	struct bind_origin requester;
	uint64_t governed;
	uint64_t object_epoch;
};

/*
 * A location and CORS mode a work lent to the style thread met new, for the page's thread to fetch, the window of the
 * document that asked (NULL: the page's), and the window that judges it with its number in the table (asker NULL: the page's).
 */
struct images_deferred {
	char *location;
	int mode;
	int policy;
	struct bind_window *window;
	struct bind_window *asker;
	uint64_t governed;
	const char *initiator;
};

static int images_walk(struct page *page, const struct dom_node *node, int depth, int known);
static struct dom_node *images_pending_next(struct dom_node *walk, struct dom_node *root);
static int images_frame(struct page *page, const struct bind_window *window, int depth);
static int images_collect(struct page *page, const struct dom_node *node, int depth);
static int images_element(struct page *page, const struct dom_element *element, int depth, int known);
static int images_list_current(const struct page *page);
static int images_watch_holds(struct page *page, const struct dom_element *element, const struct page_image *image);
static int images_env_same(const struct css_media_env *a, const struct css_media_env *b);
static int images_base_moved(const struct page *page);
static int images_source_text(struct page *page, const struct dom_element *element, const char *href, struct wb_buffer *location, int *found);
static int images_source_value(struct page *page, const struct dom_element *element, const struct vm_string *value, struct wb_buffer *location, int *found);
static const struct vm_string *images_attribute(const struct dom_element *element, const char *name, const struct vm_string *override_name, const struct vm_string *override_value);
static int images_select(struct page *page, const struct dom_element *element, const struct vm_string *override_name, const struct vm_string *override_value, struct wb_buffer *location, float *density, int *found, int *responsive);
static int images_picture(struct page *page, const struct dom_element *element, const struct vm_string *override_name, const struct vm_string *override_value, const struct img_bitmap **bitmap, float *density);
static void images_shown_before(struct page *page, const struct dom_element *element, const struct img_bitmap **bitmap, float *density);
static int images_element_broken(struct page *page, const struct dom_element *element, const struct vm_string *override_name, const struct vm_string *override_value, int *broken);
static int images_url_failed(struct page *page, const struct dom_document *document, const struct vm_string *url);
static int images_srcset_parse(const char *text, struct wb_vector *candidates);
static int images_candidate_add(struct wb_vector *candidates, const char *url, size_t url_length, float density, int width);
static void images_candidates_release(struct wb_vector *candidates);
static int images_descriptor(const char *text, size_t length, float *density, int *width, int *height, int *bad);
static void images_media_env(const struct page *page, const struct dom_document *document, struct css_media_env *env);
static int images_text_units(const struct vm_string *value, struct wb_units *units);
static int images_mode(const struct dom_element *element);
static int images_object_refused(const struct dom_element *element, const char *url, int redirected, int document, int *refused);
static int images_object_frame_refused(struct page *page, const struct dom_element *element, const struct page_image *image, const char *location, int *refused);
static void images_frame_headers_record(struct page_image *image, const char *headers, size_t headers_length);
static int images_policy_url(const char *url, struct wb_buffer *from_path, const char **named);
static struct bind_window *images_governed_window(const struct page *page, uint64_t governed);
static int images_judge_reached(const struct page_image *image, struct bind_window *asker, const char *reached, int error);
static struct page_image *images_find(const struct page *page, const char *location, int mode, const struct bind_origin *requester, uint64_t governed);
static int images_others(const struct page_image *image, const struct bind_origin *requester, uint64_t governed);
static uint64_t images_document_governed(const struct page *page, const struct dom_document *document);
static uint64_t images_element_governed(const struct page *page, const struct dom_element *element);
static uint64_t images_kept_governed(const struct page *page, const struct dom_element *element, const char *location);
static uint32_t images_index_hash(const char *location, int mode);
static void images_index_add(struct page *page, struct page_image *image);
static void images_index_make(struct page *page);
static struct images_mark_slot *images_mark_slot(const struct page_image_marks *marks, const struct img_bitmap *bitmap);
static void images_mark(struct page_image_marks *marks, const struct img_bitmap *bitmap);
static void images_mark_holders(struct page *page, struct page_image_marks *marks);
static const struct bind_origin *images_element_origin(const struct page *page, const struct dom_element *element);
static struct bind_window *images_element_window(const struct page *page, const struct dom_element *element);
static const struct bind_origin *images_document_origin(const struct page *page, const struct dom_document *document);
static struct bind_window *images_document_window(const struct page *page, const struct dom_document *document);
static const struct bind_origin *images_style_requester(const struct page *page, const struct dom_document *document, const char *location, struct bind_window **window);
static int images_load(struct page *page, const struct dom_element *element);
static int images_is_object(const struct dom_element *element);
static int images_is_input(const struct dom_element *element);
static int images_lazy_waits(const struct page *page, const struct dom_element *element, int update);
static int images_has_source(const struct dom_element *element);
static const struct img_bitmap *images_svg(struct page *page, struct css_engine *css, const struct dom_element *element, const struct css_style *style);
static const char *images_initiator(const struct dom_element *element);
static const struct img_bitmap *images_poster(struct page *page, const struct dom_element *element);
static int images_fetch(struct page *page, const char *location, int mode, const struct bind_origin *requester, int policy, struct bind_window *window,
    struct bind_window *asker, uint64_t governed, const char *initiator, struct page_image **loaded);
static void images_origin_record(struct page_image *image, const char *final_url, int origin_changes, int origin_tainted, const char *headers, size_t headers_length);
static int images_origin_text(const char *url, int *web, struct wb_buffer *origin);
static void images_svg_paint(struct page *page, const struct dom_element *element, struct text_system *text, struct css_engine *css, const struct css_style *style, struct page_svg_paint *paint);
static int images_svg_shown(const struct layout_tree *tree, const struct dom_element *element, const struct layout_box **box_out, layout_unit *left, layout_unit *top, struct page_svg_paint *paint);
static int images_svg_point(const struct layout_tree *tree, const struct dom_node *node, layout_unit x, layout_unit y, struct page_svg_paint *paint, int size[2], float point[2]);
static const char *images_header_value(const char *headers, size_t length, const char *name, size_t *value_length);
static int images_clean(const struct page_image *image, const struct bind_origin *origin);
static void images_cors_check(struct page *page, struct page_image *image);
static struct page_image *images_of_element(struct page *page, const struct dom_element *element);
static int images_defer(struct page *page, const char *location, int mode, int policy, struct bind_window *window, struct bind_window *asker, uint64_t governed, const char *initiator);
static void images_arrived(void *context, struct net_request *request);
static int images_on_way(const struct page_image *image);
static int images_probe_size(struct page_image *image, const unsigned char *bytes, size_t length);
static void images_decode_arrived(struct page *page, int marking);
static void images_note_settled(struct page *page, int marking);
static int images_decode(struct page *page, struct page_image *image, const unsigned char *bytes, size_t length);
static int images_decode_first(const unsigned char *bytes, size_t length, int frame, struct img_bitmap *bitmap, struct img_anim **anim);
static int images_job_queue(struct page_image *image, const unsigned char *copy, unsigned char *own, size_t length, int near, size_t near_bytes);
static int images_worker_ready(void);
static void images_job_link(struct images_job *job);
static unsigned images_limit_get(void);
static int images_tier_of(const struct page *page, const struct page_image *image);
static int images_item_tier(const struct page *page, layout_unit top, layout_unit bottom, int pinned);
static int images_svg_wait_draw(struct page *page, struct page_image *image, struct page_image_variant *variant);
static int images_visible_busy(const struct page *page);
static void images_classify(struct page *page);
static void images_rank(struct page *page, int every);
static int images_places(struct page *page);
static int images_fetch_priority(const struct dom_element *element);
static int images_hold(struct page_image *image, const unsigned char *bytes, size_t length, int *near, size_t *near_bytes);
static const struct img_bitmap *images_cross_fade(struct page *page, const struct dom_document *document, const struct vm_string *url);
static int images_cross_fade_parts(struct page *page, const struct vm_string *url, const struct vm_string **from, const struct vm_string **to, float *share);
static int images_cross_fade_compose(const struct img_bitmap *from, const struct img_bitmap *to, float share, struct img_bitmap *out);
static void images_sample(const struct img_bitmap *image, float u, float v, float *premultiplied);
static void images_release(struct page *page, struct page_image *image, int near);
static void images_release_all(struct page *page);
static int images_unqueue(struct page *page, struct page_image *image);
static void images_job_count_end(struct page *page, const struct images_job *job);
static void images_worker(void *argument);
static struct images_thread *images_threads_free(void);
static void images_threads_join(void);
static void images_job_free(struct images_job *job);
static void images_drop_job(struct page_image *image);
static void images_motion_give(struct page_image *image, unsigned char *bytes, size_t length, struct img_anim *anim);
static void images_motion_end(struct page_image *image);
static void images_motion_free(struct images_motion *motion);
static int images_unseen(const struct page *page);
static int images_may_move(const struct page *page);
static int images_motion_tier(const struct page *page, const struct page_image *image);
static size_t images_frames_limit(void);
static int images_job_stage(const struct images_job *job);
static int images_frame_next(const struct images_motion *motion, int frames, int plays, int from);
static void images_motion_take(struct page *page, struct page_image *image);
static void images_motion_queue(struct page *page, struct page_image *image);
static void images_motion_show(struct page *page, struct page_image *image);
static void images_motion_rest(struct page_image *image);
static const struct img_bitmap *images_script_picture(struct page_image *image);
static size_t images_motion_bytes(const struct page_image *image);
static size_t images_kept_bytes(const struct page_image *image);
static void images_motion_park(struct page_image *image);
static int images_take_decoded(struct page *page, int wait);
static int images_take_job(struct page *page, struct page_image *image);
static void images_pixels_moved(struct page *page, struct page_image *image);
static void images_wait_pixels(struct page *page, struct page_image *image);
static void images_keep_body(struct page_image *image, struct images_job *job);
static int images_trim_compare(const void *left, const void *right);
static void images_note_framed(struct page *page, const struct dom_document *document, struct page_image *image);
static void images_keep_pixels(struct page *page, struct page_image *image);
static size_t images_pixel_bytes(const struct page_image *image);
static size_t images_pixel_total(const struct page *page);
static size_t images_pixel_budget(const struct page *page);
static int images_near_room(const struct page *page, size_t pixels);
static void images_trim(struct page *page);
static void images_queue_remove(struct images_job *job);
static void images_free(struct page_image *image);
static struct page_image *images_of_bitmap(struct page *page, const struct img_bitmap *bitmap);
static int images_svg_base_draw(struct page *page, struct page_image *image, const struct layout_box *box);
static const struct img_bitmap *images_svg_cover(struct page *page, const struct layout_box *box, const struct img_bitmap *base, int width, int height);
static int images_names_element(const struct dom_document *document, const struct vm_string *url);
static const struct img_bitmap *images_svg_mask(struct page *page, struct css_engine *css, const struct dom_element *element, const struct css_style *style, int mask_layer);
static void images_svg_mask_refresh(struct page *page, struct page_image *image, const struct dom_element *element, const struct dom_element *owner, const struct css_style *style);
static const struct img_bitmap *images_svg_mask_draw(struct page *page, struct page_image *image, const struct layout_box *box, int width, int height);
static const struct dom_element *images_svg_mask_names(const struct page_image *image, struct dom_document *document, const struct css_style *style);
static int images_watch(struct page *page, struct dom_element *element, const char *location, int mode, const struct bind_origin *requester, uint64_t governed);
static int images_fetch_as(struct page *page, const char *location, int mode, const struct bind_origin *requester, int policy, struct bind_window *window,
    struct bind_window *asker, uint64_t governed, int resource, const char *initiator, struct page_image **loaded);
static int images_given_wanted(const struct page *page, const char *location, int mode, const struct bind_window *window, const struct bind_window *asker);
static void images_given(struct page *page, struct page_image *image);
static int images_svg_resource(struct page *page, const struct dom_element *use);
static void images_svg_document(struct page *page, struct page_image *image, const unsigned char *bytes, size_t length);
static void images_svg_usable(struct page *page, struct page_image *image);
static void images_unwatch(struct page *page, struct page_image_watch *watch);
static void images_box_changed(struct page *page, struct dom_element *element);
static int images_svg_location(struct page *page, const struct dom_element *element, struct wb_buffer *location, int *found);
static int images_svg_picture(struct page *page, const struct dom_element *element);
static void images_svg_pixels(struct page *page, struct page_image *image);

/*
 * Starts a page's table of images empty.
 */
void
page_images_init(
	struct page *page)
{
	/* No image yet, no element waiting for one and none for the page's thread to fetch. */
	wb_vector_init(&page->images, sizeof(struct page_image *));
	page->images_index = NULL;
	page->images_bitmaps = NULL;
	page->images_index_capacity = 0;
	page->images_svg_count = 0;
	page->images_svg_kept = 0;
	page->images_arrived = 0;
	page->images_decoding = 0;
	page->images_running = 0;
	page->images_moving = 0;
	page->images_frames_running = 0;
	page->images_motion_turn = 0;
	page->images_note = 0;
	page->images_tier_scroll = 0.0;
	page->images_scroll_down = 1;
	page->images_tiers_dirty = 0;
	page->images_held = 0;
	page->images_near_running = 0;
	page->images_near_bytes = 0;
	page->images_fetching = 0;
	page->images_places_us = 0;
	page->images_places_scroll = 0.0;
	page->images_epoch = 0;
	wb_vector_init(&page->image_watches, sizeof(struct page_image_watch *));
	wb_vector_init(&page->cross_fades, sizeof(struct images_cross_fade *));
	wb_vector_init(&page->images_deferred, sizeof(struct images_deferred));
	wb_vector_init(&page->images_list, sizeof(struct dom_element *));
	wb_vector_init(&page->svg_resources, sizeof(struct page_svg_resource *));
	wb_vector_init(&page->frame_base_marks, sizeof(struct page_frame_base_mark));
	page->images_list_valid = 0;
	page->images_responsive = 0;
}

/*
 * Fetches, on the page's thread, the images a work lent to the style thread
 * met new (it starts no fetch itself), as the layout would have when it met
 * them; a failure is the image's, as it is for the layout.  The ones decided
 * at once count in images_generation, which lays the page out again.
 * Reports 0.
 */
int
page_images_fetch_deferred(
	struct page *page)
{
	struct page_image *image;
	struct wb_vector taken;
	struct images_deferred *deferred;
	const struct bind_origin *requester;
	size_t index;
	int settled;
	int error;

	/* The locations are taken out of the page before any is fetched (a fetch may lead to a layout that defers and fetches again; what it defers waits for the next round). */
	settled = 0;
	while (page->images_deferred.count != 0) {
		taken = page->images_deferred;
		wb_vector_init(&page->images_deferred, sizeof(struct images_deferred));
		for (index = 0; index < taken.count; index++) {
			deferred = wb_vector_at(&taken, index);

			/* A frame's object URL (the one kind the style thread keeps a window for) is asked for by its document's origin. */
			requester = &page->origin;
			if (deferred->window != NULL)
				requester = bind_window_origin(deferred->window);
			error = images_fetch(page, deferred->location, deferred->mode, requester, deferred->policy, deferred->window, deferred->asker, deferred->governed,
			    deferred->initiator, &image);
			/* A style's URL (the style thread meets no other), which no watched <img> tells the layout of. */
			if (error == 0)
				image->unwatched_use = 1;
			/* One decided at once (an object URL's Blob, or a request that could not start) gets no loader's callback. */
			if (error == 0 && image->request == NULL)
				settled = 1;
			free(deferred->location);
		}
		wb_vector_release(&taken);
	}

	/* The page is laid out again with the images decided now (once for them all), as images_arrived does for each that comes later. */
	if (settled) {
		page->images_generation++;
		page->images_whole_generation++;
		dom_note_change(&page->document->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}
	return 0;
}

/*
 * Gives the picture an <image> of an svg draws, fetched by page_load_images;
 * NULL while it has no pixels (on its way, failed or named by nothing).
 */
const struct img_bitmap *
page_svg_image(
	struct page *page,
	const struct dom_element *element)
{
	struct wb_buffer location;
	struct page_image *image;
	int found;
	int error;

	/* What the table has for the location its href names. */
	wb_buffer_init(&location);
	error = images_svg_location(page, element, &location, &found);
	image = NULL;
	if (error == 0 && found)
		image = images_find(page, wb_buffer_string(&location), page_cors_mode(element), images_element_origin(page, element),
		    images_kept_governed(page, element, wb_buffer_string(&location)));
	wb_buffer_release(&location);
	if (image == NULL ||
	    image->failed ||
	    image->bitmap.pixels == NULL)
		return NULL;

	/* Succeeded: the picture's bitmap. */
	return &image->bitmap;
}

/*
 * Fetches and decodes the source of every <img> of the document that is
 * not in the page's table yet.
 */
int
page_load_images(
	struct page *page)
{
	const struct dom_element *element;
	struct css_media_env env;
	uint32_t loaders;
	size_t index;
	int known;
	int error;

	/* The images that came are decoded first: this layout shows them (the marks they leave are made before its boxes). */
	images_decode_arrived(page, 1);

	/*
	 * A base URL the sources resolve against that moved since they were last resolved: every box that shows an image is made
	 * again, as an <img>'s source or a style's URL may name another image now (a box taken from the last layout shows the old one).
	 */
	if (images_base_moved(page)) {
		page->images_whole_generation++;
		dom_note_change(&page->document->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}

	/* The elements that load an image, found in the tree again when one that loads a resource may have gone in or out or the base moved. */
	page->images_lazy_pending = 0;
	known = images_list_current(page);
	if (!known) {
		page->images_list_valid = 0;
		wb_vector_clear(&page->images_list);
		error = images_collect(page, &page->document->node, 0);
		if (error != 0)
			return error;
	}
	loaders = page->document->loader_generation;

	/*
	 * Once an <img> chose its picture by the media (a srcset with widths, a <picture>'s media), the watched ones choose again
	 * when what the media queries are tested against changed (a change of the scale alone remakes the document).
	 */
	images_media_env(page, page->document, &env);
	if (known && page->images_responsive && !images_env_same(&page->images_list_env, &env))
		known = 0;

	/* Each of them (an element the last layout loaded, while it is watched, has asked for its source anew at each change). */
	for (index = 0; index < page->images_list.count; index++) {
		element = *(const struct dom_element **)wb_vector_at(&page->images_list, index);
		error = images_element(page, element, 0, known);
		if (error != 0) {
			page->images_list_valid = 0;
			return error;
		}
	}

	/* The images that wait to come near the viewport. */
	page_publish_waiting(page);

	/* The base the elements were loaded against, kept for the next layout. */
	page->images_list_valid = 0;
	page->images_list_base_generation = page->document->base_generation;
	page->images_list_env = env;

	/* The list holds for the next layout too, unless loading changed which elements load a resource. */
	if (loaders != page->document->loader_generation)
		return 0;
	page->images_list_loaders = loaders;
	page->images_list_valid = 1;

	/* Succeeded: every image the document names is in the table. */
	return 0;
}

/*
 * Starts the images of a frame's document (and of the frames below it) as
 * its parsing ends, so that its load waits for them.
 */
int
page_images_frame_start(
	struct page *page,
	struct dom_document *document)
{
	return images_walk(page, &document->node, 0, 0);
}

/* Tells whether an <img> of a frame's document still waits for its load or error event. */
int
page_images_frame_pending(
	const struct page *page,
	const struct dom_document *document)
{
	struct page_image_watch *watch;
	size_t index;

	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		if (watch->element->node.document == document)
			return 1;
	}
	return 0;
}

/*
 * Finds the decoded image an <img> element shows, for the layout (its
 * context is the page); NULL for an element with no source, or one that
 * failed or was not loaded.
 */
const struct img_bitmap *
page_image_of(
	void *context,
	struct css_engine *css,
	const struct dom_element *element,
	const struct css_style *style,
	int mask_layer,
	float *density)
{
	struct page *page;
	const struct vm_string *url;
	const struct img_bitmap *bitmap;
	int mask_named;
	int broken;
	int failed;
	int error;

	/* Answers broken-state queries before any mask-layer index is touched. */
	page = context;
	if (mask_layer == LAYOUT_IMAGE_BROKEN) {
		*density = 0.0f;

		/* An element replaced by content: url() is broken when that URL failed. */
		url = layout_content_url(element, style);
		if (url != NULL) {
			failed = images_url_failed(page, element->node.document, url);
			if (failed != 0)
				*density = 1.0f;

			/* Broken-state queries never return a bitmap. */
			return NULL;
		}

		/* Only HTML <img> elements report broken-image state through their own source. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG) {
			broken = 0;
			error = images_element_broken(page, element, NULL, NULL, &broken);
			if (error == 0 && broken != 0)
				*density = 1.0f;
		}

		/* Broken-state queries never return a bitmap. */
		return NULL;
	}

	/* A <video>'s picture is its poster until it plays, then its media's. */
	*density = 1.0f;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO) {
		bitmap = images_poster(page, element);
		if (bitmap == NULL)
			bitmap = page_media_bitmap(page, element);
		return bitmap;
	}

	/* A <canvas> shows the picture its 2D context drew, when it has drawn one. */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_CANVAS)
		return bind_canvas_bitmap(element);

	/* An inline <svg> is drawn once into a bitmap the table keeps (ws074-p228). */
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_SVG)
		return images_svg(page, css, element, style);

	/* A <mask> element that a box's mask names is drawn at the sizes the box is painted at. */
	mask_named = 0;
	if (element->ns == DOM_NS_SVG)
		mask_named = vm_string_equal_ascii(element->local_name, "mask");
	if (mask_named)
		return images_svg_mask(page, css, element, style, mask_layer);

	/* An element whose style's content is a picture shows that one at its selected density. */
	url = layout_content_url(element, style);
	if (url != NULL) {
		if (style->content != NULL && style->content->count > 0U && style->content->items[0].density > 0.0f)
			*density = style->content->items[0].density;
		return page_image_by_url(page, element->node.document, url);
	}

	/* An HTML <iframe> shows its child browsing context, not an image of its src. */
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IFRAME)
		return NULL;

	/*
	 * A script may have a frame's document laid out before the page's next layout, which loads the images of both: an
	 * <object>'s or an image button's is loaded here, as a style's picture is (one that cannot be is not found below).
	 */
	if (element->node.document != page->document && (images_is_object(element) || images_is_input(element)))
		(void)images_load(page, element);

	/* The image of the element's selected source or data, when it was decoded (not while it is fetched). */
	if (images_picture(page, element, NULL, NULL, &bitmap, density) != 0)
		return NULL;
	return bitmap;
}

/*
 * Finds the picture of the poster a <video> shows now, fetching it the first time; NULL when the video shows its media,
 * or while the poster cannot be drawn.
 */
static const struct img_bitmap *
images_poster(
	struct page *page,
	const struct dom_element *element)
{
	struct page_image *image;
	const struct vm_string *value;
	struct bind_window *window;
	struct wb_buffer location;
	uint64_t governed;
	int on_way;
	int found;
	int error;

	/* The attribute, while the poster is what is shown. */
	value = page_media_poster(page, element);
	if (value == NULL)
		return NULL;

	/* Its location; one that names nothing shows nothing. */
	wb_buffer_init(&location);
	error = images_source_value(page, element, value, &location, &found);
	if (error != 0 || !found) {
		wb_buffer_release(&location);
		return NULL;
	}

	/* The location's image, fetched when it is new. */
	window = images_element_window(page, element);
	governed = images_document_governed(page, element->node.document);
	error = images_fetch(page, wb_buffer_string(&location), IMAGES_MODE_NONE, images_element_origin(page, element), 0, window, window, governed,
	    images_initiator(element), &image);
	wb_buffer_release(&location);
	if (error != 0)
		return NULL;

	/* No watch tells the layout when it comes. */
	image->unwatched_use = 1;
	images_note_framed(page, element->node.document, image);

	/* One that failed, or is still on its way, has nothing to draw yet. */
	on_way = images_on_way(image);
	if (image->failed || on_way)
		return NULL;

	/* Succeeded: the poster's picture. */
	return &image->bitmap;
}

/*
 * Tells whether a change of an <img>'s src attribute changes the picture its
 * box shows (page_image_of), for the document's recorder, which is told it
 * after the element has the new value; old_value is the value it had
 * (dom_attribute_absent for none, NULL when it is not known).  The pictures
 * are those the table has now: a new value whose image is not in it yet
 * shows nothing here, and page_image_host marks the box when it decodes
 * that image at once (its arrival lays the page out when it is fetched), so
 * a value set again, or one written out in full, changes no box.
 */
int
page_image_source_moved(
	struct page *page,
	const struct dom_element *element,
	const struct vm_string *attribute,
	const struct vm_string *old_value)
{
	const struct img_bitmap *before;
	const struct img_bitmap *after;
	const struct dom_attribute *present;
	float before_density;
	float after_density;
	int before_broken;
	int after_broken;
	int had_attribute;
	int has_attribute;
	int error;

	/* Only the source of an HTML image: its src, srcset and sizes. */
	if (attribute == NULL || element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG ||
	    (!vm_string_equal_ascii(attribute, "src") && !vm_string_equal_ascii(attribute, "srcset") && !vm_string_equal_ascii(attribute, "sizes")))
		return 0;

	/* A value not known may have shown anything; none showed nothing. */
	if (old_value == NULL)
		return 1;
	error = images_picture(page, element, attribute, old_value, &before, &before_density);
	if (error != 0)
		return 1;

	/* The picture of the values it has now (none when it was removed); one that cannot be told is taken as another. */
	error = images_picture(page, element, NULL, NULL, &after, &after_density);
	if (error != 0)
		return 1;

	/* A decoded bitmap change or density change always moves the box. */
	if (before != after)
		return 1;
	if (before != NULL && before_density != after_density)
		return 1;
	if (before != NULL)
		return 0;

	/* Without a decoded bitmap, broken-state transitions also change the box. */
	before_broken = 0;
	error = images_element_broken(page, element, attribute, old_value, &before_broken);
	if (error != 0)
		return 1;
	after_broken = 0;
	error = images_element_broken(page, element, NULL, NULL, &after_broken);
	if (error != 0)
		return 1;
	if (before_broken != after_broken)
		return 1;

	/* Adding or removing src or srcset distinguishes an empty source from no source at all. */
	had_attribute = 0;
	if (old_value != dom_attribute_absent)
		had_attribute = 1;
	present = dom_element_find_attribute(element, DOM_NS_NONE, attribute);
	has_attribute = 0;
	if (present != NULL)
		has_attribute = 1;
	if (had_attribute != has_attribute)
		return 1;

	/* Neither the picture nor the broken state changed. */
	return 0;
}

/*
 * Finds the decoded image a style's URL names (resolved against the
 * page's location), fetching and decoding it the first time, for the
 * layout (its context is the page); NULL when it cannot be had.
 */
const struct img_bitmap *
page_image_by_url(
	void *context,
	const struct dom_document *document,
	const struct vm_string *url)
{
	struct page *page;
	struct page_image *image;
	const struct bind_origin *requester;
	struct bind_window *window;
	struct wb_buffer text;
	struct wb_buffer location;
	int element_named;
	int error;

	/* A page without a location resolves nothing. */
	page = context;
	if (page->base == NULL)
		return NULL;

	/* -webkit-cross-fade()'s picture is composed from its two. */
	if (url->length > 0 && vm_string_at(url, 0) == 0)
		return images_cross_fade(page, document, url);

	/* A URL that names an element of the document itself names no image (the page is not asked for as one). */
	element_named = images_names_element(document, url);
	if (element_named)
		return NULL;

	/* The URL's text. */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(url, &text);

	/* A URL that names nothing names no image. */
	if (error == 0 && page_url_blank(wb_buffer_string(&text))) {
		wb_buffer_release(&text);
		wb_buffer_release(&location);
		return NULL;
	}

	/* Its location against the page's. */
	if (error == 0)
		error = page_resolve_href(page, wb_buffer_string(&text), &location);
	wb_buffer_release(&text);
	if (error != 0) {
		wb_buffer_release(&location);
		return NULL;
	}

	/* The image of that location, loaded now when it is new.  The document's policies judge it. */
	requester = images_style_requester(page, document, wb_buffer_string(&location), &window);
	error = images_fetch(page, wb_buffer_string(&location), IMAGES_MODE_NONE, requester, 0, window, images_document_window(page, document),
	    images_document_governed(page, document), "css", &image);
	wb_buffer_release(&location);
	if (error != 0)
		return NULL;

	/* No watch tells the layout when it comes, and a frame's list does not tell where it is. */
	image->unwatched_use = 1;
	images_note_framed(page, document, image);

	/* One that failed, or is still on its way, has nothing to draw yet. */
	if (image->failed || images_on_way(image))
		return NULL;

	/* Succeeded: the image's bitmap. */
	return &image->bitmap;
}

/*
 * Tells whether the image a style's URL names (as page_image_by_url finds it) is still being fetched, so that
 * a layout made now has none of it and one made later will.
 */
int
page_image_url_pending(
	void *context,
	const struct dom_document *document,
	const struct vm_string *url)
{
	struct page *page;
	struct page_image *image;
	const struct bind_origin *requester;
	struct bind_window *window;
	struct wb_buffer text;
	struct wb_buffer location;
	int error;
	int pending;

	/* A page without a location resolves nothing. */
	page = context;
	if (page->base == NULL)
		return 0;

	/* The URL's location against the page's. */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(url, &text);
	if (error == 0 && page_url_blank(wb_buffer_string(&text)))
		error = EINVAL;
	if (error == 0)
		error = page_resolve_href(page, wb_buffer_string(&text), &location);
	wb_buffer_release(&text);
	if (error != 0) {
		wb_buffer_release(&location);
		return 0;
	}

	/* The image of that location, when the table has it, and whether its request is still on its way. */
	requester = images_style_requester(page, document, wb_buffer_string(&location), &window);
	image = images_find(page, wb_buffer_string(&location), IMAGES_MODE_NONE, requester, images_document_governed(page, document));
	wb_buffer_release(&location);
	pending = image != NULL && images_on_way(image);

	/* Succeeded: whether it is on its way. */
	return pending;
}

/*
 * Frees the page's images.
 */
void
page_images_release(
	struct page *page)
{
	struct page_svg_resource *resource;
	struct page_image *image;
	struct images_deferred *deferred;
	struct images_cross_fade *fade;
	size_t index;

	/* The locations nobody fetched. */
	for (index = 0; index < page->images_deferred.count; index++) {
		deferred = wb_vector_at(&page->images_deferred, index);
		free(deferred->location);
	}

	/* The table that held them. */
	wb_vector_release(&page->images_deferred);

	/* The elements still waiting, given back to the heap. */
	while (page->image_watches.count != 0)
		images_unwatch(page, *(struct page_image_watch **)wb_vector_at(&page->image_watches, 0));
	wb_vector_release(&page->image_watches);

	/* The composed pictures. */
	for (index = 0; index < page->cross_fades.count; index++) {
		fade = *(struct images_cross_fade **)wb_vector_at(&page->cross_fades, index);
		img_bitmap_release(&fade->bitmap);
		free(fade);
	}
	wb_vector_release(&page->cross_fades);

	/* Each image's location and pixels, then the table. */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		net_request_cancel(image->request);
		images_free(image);
	}

	/* What the uses named. */
	for (index = 0; index < page->svg_resources.count; index++) {
		resource = *(struct page_svg_resource **)wb_vector_at(&page->svg_resources, index);
		free(resource->href);
		free(resource);
	}
	wb_vector_release(&page->svg_resources);

	/* The base URLs noted for child frame documents. */
	for (index = 0; index < page->frame_base_marks.count; index++) {
		struct page_frame_base_mark *mark;

		mark = wb_vector_at(&page->frame_base_marks, index);
		free(mark->base);
	}
	wb_vector_release(&page->frame_base_marks);

	/* The list of the elements that show them. */
	wb_vector_release(&page->images_list);
	page->images_list_valid = 0;

	/* The table itself, and its index. */
	wb_vector_release(&page->images);
	free(page->images_index);
	free(page->images_bitmaps);
	page->images_index = NULL;
	page->images_bitmaps = NULL;
	page->images_index_capacity = 0;
}

/* Loads the images of a node's element descendants (and its own, when it is an <img> or <object>); known is as for images_element. */
static int
images_walk(
	struct page *page,
	const struct dom_node *node,
	int depth,
	int known)
{
	const struct dom_node *child;
	int error;

	/* Stops at the depth the parser stops at. */
	if (depth > IMAGES_DEPTH)
		return 0;

	/* The node's own image, when it is an element, then its shadow tree (open or closed). */
	if (node->type == DOM_ELEMENT) {
		const struct dom_element *element;

		element = (const struct dom_element *)node;
		error = images_element(page, element, depth, known);
		if (error != 0)
			return error;
		if (element->shadow_root != NULL) {
			error = images_walk(page, element->shadow_root, depth + 1, known);
			if (error != 0)
				return error;
		}
	}

	/* The children, in document order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = images_walk(page, child, depth + 1, known);
		if (error != 0)
			return error;
	}

	/* Succeeded: the subtree's images are loaded. */
	return 0;
}

/*
 * Adds the <img>, <object>, <iframe> and <input> elements of a node's subtree to the page's list, in tree order (an
 * <input> of any type, for a change of its type leaves the list as it is).
 */
static int
images_collect(
	struct page *page,
	const struct dom_node *node,
	int depth)
{
	const struct dom_element *element;
	const struct dom_node *child;
	int error;

	/* Stops at the depth the parser stops at. */
	if (depth > IMAGES_DEPTH)
		return 0;

	/* The node, when it is one of those elements of HTML or SVG, then its shadow tree (open or closed). */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if ((element->ns == DOM_NS_HTML &&
		    (element->tag == DOM_TAG_IMG || element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED || element->tag == DOM_TAG_IFRAME ||
		    element->tag == DOM_TAG_INPUT)) ||
		    (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE) ||
		    (element->ns == DOM_NS_SVG && vm_string_equal_ascii(element->local_name, "use"))) {
			error = wb_vector_push(&page->images_list, &element);
			if (error != 0)
				return error;
		}
		if (element->shadow_root != NULL) {
			error = images_collect(page, element->shadow_root, depth + 1);
			if (error != 0)
				return error;
		}
	}

	/* The children, in document order. */
	for (child = node->first_child; child != NULL; child = child->next) {
		error = images_collect(page, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the subtree's elements are listed. */
	return 0;
}

/*
 * Loads the image of an element (an <img>'s source, an <object>'s data, and
 * the images of a same-agent <iframe>'s document); known tells that the last
 * layout loaded it and nothing since changed what it resolves to, but for a
 * change of its own source or CORS mode, which a watched <img> asked for at
 * once.
 */
static int
images_element(
	struct page *page,
	const struct dom_element *element,
	int depth,
	int known)
{
	const struct bind_window *window;
	int embeds;
	int waits;
	int error;

	/*
	 * An HTML <img>, or an image button, loads its source (not again while it is watched since the last layout loaded
	 * it).  One whose change the queued microtask takes up is left to it, so that what the script sets after counts.
	 * One with nothing to choose from, not watched and with no change to take up, has nothing to load and no event to
	 * fire (a source set later queues its change).
	 */
	if (((element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG) || images_is_input(element)) && !bind_image_update_waits(element) &&
	    (element->image_watched || element->image_update_queued || images_has_source(element))) {
		/* One with loading=lazy waits until it comes near the viewport. */
		waits = images_lazy_waits(page, element, 0);
		if (waits)
			page->images_lazy_pending++;
		else if (!known || !element->image_watched) {
			error = images_load(page, element);
			if (error != 0)
				return error;
		}

		/*
		 * An image the scripts have not seen yet gets its event.  One that waits, with no change to take up, has nothing
		 * to report yet: the count of the waiting ones asks for the rendering update that looks at it, and a layout that
		 * moves a box asks for another.
		 */
		if (!element->image_watched && (!waits || element->image_update_queued)) {
			error = page_image_host(page, (struct dom_element *)element, 0, NULL);
			if (error != 0)
				return error;
		}
	}

	/* An object or embed tries its resource as an image independently of an image before it. */
	if (images_is_object(element)) {
		error = images_load(page, element);
		if (error != 0)
			return error;
	}

	/* An SVG image loads the picture its href names, and watches for its load or error event. */
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE) {
		if (!bind_image_update_waits(element) && (!element->image_watched || element->image_update_queued)) {
			error = page_image_host(page, (struct dom_element *)element, 0, NULL);
			if (error != 0)
				return error;
		}
		error = images_svg_picture(page, element);
		if (error != 0)
			return error;
	}

	/* An SVG use loads the SVG document its href names by URL. */
	if (element->ns == DOM_NS_SVG && vm_string_equal_ascii(element->local_name, "use")) {
		error = images_svg_resource(page, element);
		if (error != 0)
			return error;
	}

	/* The document of an iframe, object or embed of this agent shows its images too (one of another agent loads its own). */
	embeds = page_frame_embeds(element);
	if (embeds && element->child_context != NULL) {
		window = ((const struct vm_realm *)element->child_context)->host;
		if (window != NULL && !window->detached && window->document != NULL) {
			error = images_frame(page, window, depth + 1);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the element's images are loaded. */
	return 0;
}

/*
 * Loads the images of a frame's document: its watched <img> elements are not loaded again while its tree, its base URL and
 * its window's media stay as the last pass left them (a change of an image's own source is taken up when it is made).
 */
static int
images_frame(
	struct page *page,
	const struct bind_window *window,
	int depth)
{
	struct dom_document *document;
	struct css_media_env env;
	struct css_media_env last;
	unsigned long epoch;
	uint32_t shape;
	int known;
	int same;
	int error;

	/* What the document's sources resolve against now, and whether the last pass loaded them against the same. */
	document = window->document;
	memset(&env, 0, sizeof(env));
	bind_window_media_env(window, &env);
	shape = document->shape_generation;
	epoch = document->url_epoch;
	memset(&last, 0, sizeof(last));
	last.width = document->images_frame_width;
	last.height = document->images_frame_height;
	last.dark = document->images_frame_dark;
	last.resolution = document->images_frame_resolution;
	last.device_width = document->images_frame_device_width;
	last.device_height = document->images_frame_device_height;
	last.scripting = document->images_frame_scripting;
	last.em = CSS_MEDIA_EM_PIXELS;
	last.rem = CSS_MEDIA_EM_PIXELS;
	known = document->images_frame_valid && document->images_frame_shape == shape && document->images_frame_epoch == epoch &&
	    images_env_same(&last, &env);

	/*
	 * A window whose media changed may select another picture of a source set: the layout and the painting kept of the
	 * document are not current then, and one that came already tells of no element, so every box that shows one is laid
	 * out again.
	 */
	same = images_env_same(&last, &env);
	if (document->images_frame_valid && !same) {
		document->images_generation++;
		dom_note_change(&document->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}

	/* Its elements, in tree order. */
	document->images_frame_valid = 0;
	error = images_walk(page, &document->node, depth, known);
	if (error != 0)
		return error;

	/* What they were loaded against, kept for the next pass unless loading changed the tree. */
	if (document->shape_generation != shape || document->url_epoch != epoch)
		return 0;
	document->images_frame_shape = shape;
	document->images_frame_epoch = epoch;
	document->images_frame_width = env.width;
	document->images_frame_height = env.height;
	document->images_frame_resolution = env.resolution;
	document->images_frame_device_width = env.device_width;
	document->images_frame_device_height = env.device_height;
	document->images_frame_dark = env.dark;
	document->images_frame_scripting = env.scripting;
	document->images_frame_valid = 1;

	/* Succeeded: the document's images are loaded. */
	return 0;
}

/* Tells whether the page's list of image elements, and what they were loaded against, still holds for the document. */
static int
images_list_current(
	const struct page *page)
{
	/* No element that loads a resource went in or out, and the base the sources resolve against stayed. */
	return page->images_list_valid &&
	    page->images_list_loaders == page->document->loader_generation &&
	    page->images_list_base_generation == page->document->base_generation;
}

/* Tells whether two media environments test every media query alike. */
static int
images_env_same(
	const struct css_media_env *a,
	const struct css_media_env *b)
{
	return a->width == b->width && a->height == b->height && a->dark == b->dark && a->fullscreen == b->fullscreen && a->resolution == b->resolution &&
	    a->device_width == b->device_width && a->device_height == b->device_height && a->scripting == b->scripting &&
	    a->em == b->em && a->rem == b->rem;
}

/* Tells whether the base URL the sources resolve against moved since the elements were last loaded against it. */
static int
images_base_moved(
	const struct page *page)
{
	return page->images_list_base_generation != page->document->base_generation;
}

/* Tells the origin of an element's document: its window's, or the page's for a document without one. */
static const struct bind_origin *
images_element_origin(
	const struct page *page,
	const struct dom_element *element)
{
	const struct bind_origin *origin;

	/* The one of the element's document. */
	origin = images_document_origin(page, element->node.document);
	return origin;
}

/* Tells the window an element's document makes its requests from: a frame's, or NULL for the page's own document (or one without a live window). */
static struct bind_window *
images_element_window(
	const struct page *page,
	const struct dom_element *element)
{
	struct bind_window *window;

	/* The one of the element's document. */
	window = images_document_window(page, element->node.document);
	return window;
}

/* Tells the origin of a document: its window's, or the page's for the page's own document or one without a window. */
static const struct bind_origin *
images_document_origin(
	const struct page *page,
	const struct dom_document *document)
{
	const struct bind_window *window;

	window = document->view;
	if (window == NULL || document == page->document)
		return &page->origin;
	return bind_window_origin(window);
}

/*
 * Tells what the table keeps the pictures a document asks for apart by: its window's number when a policy of it judges
 * images (the page's window for the page's own document), else 0 (a document with no live window is judged by none).
 */
static uint64_t
images_document_governed(
	const struct page *page,
	const struct dom_document *document)
{
	const struct bind_window *window;

	/* The window whose policies judge what the document asks for. */
	window = document->view;
	if (document == page->document)
		window = page->window;
	else if (window != NULL && window->detached)
		window = NULL;
	return bind_csp_governs(window, BIND_CSP_IMG);
}

/* Bit marking a governed key that belongs to an HTML <object> rather than an img-src picture. */
#define IMAGES_GOVERNED_OBJECT ((uint64_t)1ULL << 63)

/* Tells whether an element is an HTML <object> or <embed> whose resource follows object-src rules. */
static int
images_is_object(
	const struct dom_element *element)
{
	if (element->ns != DOM_NS_HTML)
		return 0;
	if (element->tag == DOM_TAG_OBJECT || element->tag == DOM_TAG_EMBED)
		return 1;

	return 0;
}

/* Tells whether an element is an HTML <input> of type image, whose src is judged by img-src. */
static int
images_is_input(
	const struct dom_element *element)
{
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT && dom_input_type(element) == DOM_INPUT_IMAGE;
}

/* The same for an element's picture; an HTML <object>'s is judged by object-src and frame-src, not by img-src. */
static uint64_t
images_element_governed(
	const struct page *page,
	const struct dom_element *element)
{
	struct bind_window *window;

	/* An <object>'s data or <embed>'s src under a window policy is kept separate from <img> entries. */
	if (images_is_object(element)) {
		window = element->node.document->view;
		if (element->node.document == page->document)
			window = page->window;
		if (window != NULL && !window->detached && window->csp_count != 0)
			return IMAGES_GOVERNED_OBJECT | window->number;
		return 0;
	}

	/* Any other element's is its document's. */
	return images_document_governed(page, element->node.document);
}

/*
 * Tells what the table keeps the picture an element shows under: what governs its document (images_element_governed),
 * or 0 for an <img> whose picture was taken before a policy came to its document, for a policy takes back nothing that
 * was loaded.  A picture under a 0 this gives in place of the document's is in the table already, so that nothing is
 * fetched unjudged.
 */
static uint64_t
images_kept_governed(
	const struct page *page,
	const struct dom_element *element,
	const char *location)
{
	const struct page_image *image;
	uint64_t governed;
	uint32_t hash;

	/* No policy governs the document, or the element took nothing before one did. */
	governed = images_element_governed(page, element);
	if (governed == 0 || !element->image_watched || element->image_ungoverned == 0)
		return governed;

	/* Another location than the one it took is judged. */
	hash = images_index_hash(location, images_mode(element));
	if (hash != element->image_ungoverned)
		return governed;

	/* The picture taken before. */
	image = images_find(page, location, images_mode(element), images_element_origin(page, element), 0);
	if (image != NULL)
		return 0;
	return governed;
}

/* Tells the window a document makes its requests from: a frame's, or NULL for the page's own document (or one without a live window). */
static struct bind_window *
images_document_window(
	const struct page *page,
	const struct dom_document *document)
{
	struct bind_window *window;

	window = document->view;
	if (window == NULL || window->detached || document == page->document)
		return NULL;
	return window;
}

/*
 * Tells who asks for the image a style's URL names, resolved to location: an object URL is read by the origin of the
 * document whose style names it, through its window (*window, NULL for the page's own); any other is asked for by the
 * page.
 */
static const struct bind_origin *
images_style_requester(
	const struct page *page,
	const struct dom_document *document,
	const char *location,
	struct bind_window **window)
{
	int blob;

	/* Any URL but an object URL. */
	*window = NULL;
	blob = strncmp(location, "blob:", 5U) == 0;
	if (!blob)
		return &page->origin;

	/* An object URL's Blob is the document's. */
	*window = images_document_window(page, document);
	return images_document_origin(page, document);
}

/*
 * Writes the location a value of an element's source names, resolved against
 * its document's base URL (the page's, or a frame document's own); *found is
 * 0 for a value that names nothing (or a document with no location to
 * resolve it against).
 */
static int
images_source_value(
	struct page *page,
	const struct dom_element *element,
	const struct vm_string *value,
	struct wb_buffer *location,
	int *found)
{
	struct wb_buffer href;
	int error;

	/* Nothing without a page's location. */
	*found = 0;
	if (page->base == NULL)
		return 0;

	/* The value's text. */
	wb_buffer_init(&href);
	error = vm_string_to_utf8(value, &href);
	if (error != 0) {
		wb_buffer_release(&href);
		return error;
	}
	error = images_source_text(page, element, wb_buffer_string(&href), location, found);
	wb_buffer_release(&href);
	return error;
}

/* Records a child frame document's current base URL at its current url_epoch. */
static int
images_frame_base_note(
	struct page *page,
	struct dom_document *document)
{
	struct page_frame_base_mark mark;
	struct page_frame_base_mark *existing;
	struct net_url url;
	struct wb_buffer base;
	size_t index;
	int error;

	if (page == NULL || document == NULL || document == page->document)
		return 0;
	if (document->font_scope == 0U) {
		page->font_scopes++;
		document->font_scope = page->font_scopes;
	}
	existing = NULL;
	for (index = page->frame_base_marks.count; index != 0; index--) {
		existing = wb_vector_at(&page->frame_base_marks, index - 1U);
		if (existing->scope == document->font_scope)
			break;
		existing = NULL;
	}
	if (existing != NULL && existing->epoch == document->url_epoch)
		return 0;
	wb_buffer_init(&base);
	error = bind_reflection_base(document, &url);
	if (error == 0) {
		error = net_url_serialize(&url, 0, &base);
		net_url_release(&url);
	} else if (error != ENOMEM) {
		wb_buffer_release(&base);
		return 0;
	}
	if (error != 0) {
		wb_buffer_release(&base);
		return error;
	}
	if (existing != NULL && strcmp(existing->base, wb_buffer_string(&base)) == 0) {
		wb_buffer_release(&base);
		return 0;
	}
	mark.scope = document->font_scope;
	mark.epoch = document->url_epoch;
	mark.base = strdup(wb_buffer_string(&base));
	wb_buffer_release(&base);
	if (mark.base == NULL)
		return ENOMEM;
	error = wb_vector_push(&page->frame_base_marks, &mark);
	if (error != 0) {
		free(mark.base);
		return error;
	}
	if (page->frame_base_marks.count > 64U) {
		existing = wb_vector_at(&page->frame_base_marks, 0);
		free(existing->base);
		for (index = 1U; index < page->frame_base_marks.count; index++) {
			existing = wb_vector_at(&page->frame_base_marks, index);
			*(struct page_frame_base_mark *)wb_vector_at(&page->frame_base_marks, index - 1U) = *existing;
		}
		wb_vector_pop(&page->frame_base_marks);
	}
	return 0;
}

/* Finds the base URL of the epoch an iframe element's URL attribute was set in, or NULL. */
static const char *
images_frame_base_of(
	struct page *page,
	const struct dom_element *element)
{
	const struct page_frame_base_mark *mark;
	const struct page_frame_base_mark *first;
	uint32_t scope;
	size_t index;

	if (page == NULL || element == NULL || element->node.document == NULL || element->node.document == page->document)
		return NULL;
	scope = element->node.document->font_scope;
	if (scope == 0U)
		return NULL;
	first = NULL;
	for (index = page->frame_base_marks.count; index != 0; index--) {
		mark = wb_vector_at(&page->frame_base_marks, index - 1U);
		if (mark->scope != scope)
			continue;
		first = mark;
		if (mark->epoch <= element->url_epoch)
			return mark->base;
	}
	return first != NULL ? first->base : NULL;
}

/*
 * Writes the location a text of an element's source names, against the base
 * of the element's document; *found is 0 for a text that names nothing.
 */
static int
images_source_text(
	struct page *page,
	const struct dom_element *element,
	const char *href,
	struct wb_buffer *location,
	int *found)
{
	struct dom_document *document;
	struct wb_buffer base;
	struct net_url url;
	const char *base_of;
	int error;

	/* Nothing without a page's location. */
	*found = 0;
	if (page->base == NULL)
		return 0;

	/* A source that names nothing is not the page's own location. */
	if (page_url_blank(href))
		return 0;

	/* The location it names, against its document's base; a source that is not a URL has none. */
	document = element->node.document;
	if (document == page->document) {
		/* Against the base URL of the epoch the source was set in (the base of now when that is not known). */
		error = page_base_note(page);
		if (error != 0)
			return error;
		base_of = page_base_of(page, element);
		if (base_of != NULL)
			error = page_resolve_location(base_of, href, location);
		else
			error = page_resolve_href(page, href, location);
	} else {
		error = images_frame_base_note(page, document);
		if (error != 0)
			return error;
		base_of = images_frame_base_of(page, element);
		if (base_of != NULL) {
			error = page_resolve_location(base_of, href, location);
		} else {
			wb_buffer_init(&base);
			error = bind_reflection_base(document, &url);
			if (error == 0) {
				error = net_url_serialize(&url, 0, &base);
				net_url_release(&url);
			} else if (error != ENOMEM) {
				error = EINVAL;
			}
			if (error == 0)
				error = page_resolve_location(wb_buffer_string(&base), href, location);
			wb_buffer_release(&base);
		}
	}
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* The document's policies may ask for it over a secure connection. */
	error = bind_csp_upgrade(document->view, location);
	if (error != 0)
		return error;

	/* Succeeded: the location is written. */
	*found = 1;
	return 0;
}

/*
 * Reads an attribute of an element by its name without making any cell (the
 * style thread reads it): override_name, when it is that attribute, gives the
 * value it is read to have (dom_attribute_absent: none).  NULL when absent.
 */
static const struct vm_string *
images_attribute(
	const struct dom_element *element,
	const char *name,
	const struct vm_string *override_name,
	const struct vm_string *override_value)
{
	if (override_name != NULL && vm_string_equal_ascii(override_name, name))
		return override_value == dom_attribute_absent ? NULL : override_value;
	return dom_attribute_ascii(element, name);
}

/* Writes the units of an attribute's text. */
static int
images_text_units(
	const struct vm_string *value,
	struct wb_units *units)
{
	struct wb_buffer text;
	int error;

	wb_units_init(units);
	wb_buffer_init(&text);
	error = vm_string_to_utf8(value, &text);
	if (error == 0)
		error = wb_utf8_to_units(text.data, text.length, units);
	wb_buffer_release(&text);
	if (error != 0)
		wb_units_release(units);
	return error;
}

/* Fills what the media queries of a document (the page's, or a frame's) are tested against. */
static void
images_media_env(
	const struct page *page,
	const struct dom_document *document,
	struct css_media_env *env)
{
	const struct bind_window *window;

	window = document->view;
	if (window == NULL)
		window = page->window;
	memset(env, 0, sizeof(*env));
	env->resolution = 1.0f;
	env->em = CSS_MEDIA_EM_PIXELS;
	env->rem = CSS_MEDIA_EM_PIXELS;
	if (window != NULL) {
		bind_window_media_env(window, env);
		return;
	}
	env->width = (float)page->viewport_width;
	env->height = (float)page->viewport_height;
	env->viewport_width = env->width;
	env->viewport_height = env->height;
}

/* Adds an image candidate (a URL of url_length bytes, and its density or width descriptor) to a list. */
static int
images_candidate_add(
	struct wb_vector *candidates,
	const char *url,
	size_t url_length,
	float density,
	int width)
{
	struct images_candidate candidate;
	int error;

	candidate.url = malloc(url_length + 1U);
	if (candidate.url == NULL)
		return ENOMEM;
	memcpy(candidate.url, url, url_length);
	candidate.url[url_length] = '\0';
	candidate.density = density;
	candidate.width = width;
	error = wb_vector_push(candidates, &candidate);
	if (error != 0)
		free(candidate.url);
	return error;
}

/* Frees the URLs of a list of candidates, and the list. */
static void
images_candidates_release(
	struct wb_vector *candidates)
{
	struct images_candidate *candidate;
	size_t index;

	for (index = 0; index < candidates->count; index++) {
		candidate = wb_vector_at(candidates, index);
		free(candidate->url);
	}
	wb_vector_release(candidates);
}

/*
 * Reads one descriptor of a srcset candidate (a number and w, x or h): a width, a density or a height.  *bad is set for
 * a descriptor that is wrong, or that repeats, or that clashes with the ones before it.
 */
static int
images_descriptor(
	const char *text,
	size_t length,
	float *density,
	int *width,
	int *height,
	int *bad)
{
	char buffer[48];
	size_t index;
	size_t digits;
	char unit;
	int seen_dot;
	int seen_exponent;
	int value;

	if (length < 2U || length >= sizeof(buffer)) {
		*bad = 1;
		return 0;
	}
	unit = text[length - 1U];
	length--;
	if (unit == 'w' || unit == 'h') {
		/* A positive integer. */
		value = 0;
		for (index = 0; index < length; index++) {
			if (text[index] < '0' || text[index] > '9') {
				*bad = 1;
				return 0;
			}
			if (value < 100000000)
				value = value * 10 + (text[index] - '0');
		}
		if (value <= 0) {
			*bad = 1;
			return 0;
		}
		if (unit == 'w') {
			if (*width != 0 || *density >= 0)
				*bad = 1;
			else
				*width = value;
		} else {
			if (*height != 0 || *density >= 0)
				*bad = 1;
			else
				*height = value;
		}
		return 0;
	}
	if (unit != 'x') {
		*bad = 1;
		return 0;
	}

	/* A floating-point number that is not negative. */
	index = 0;
	digits = 0;
	seen_dot = 0;
	seen_exponent = 0;
	if (text[0] == '-' || text[0] == '+') {
		*bad = 1;
		return 0;
	}
	for (; index < length; index++) {
		if (text[index] >= '0' && text[index] <= '9') {
			digits++;
		} else if (text[index] == '.' && !seen_dot && !seen_exponent) {
			seen_dot = 1;
		} else if ((text[index] == 'e' || text[index] == 'E') && !seen_exponent && digits != 0 && index + 1U < length) {
			seen_exponent = 1;
			if (text[index + 1U] == '-' || text[index + 1U] == '+')
				index++;
			if (index + 1U >= length) {
				*bad = 1;
				return 0;
			}
		} else {
			*bad = 1;
			return 0;
		}
	}
	if (digits == 0) {
		*bad = 1;
		return 0;
	}
	if (*density >= 0 || *width != 0 || *height != 0) {
		*bad = 1;
		return 0;
	}
	memcpy(buffer, text, length);
	buffer[length] = '\0';
	*density = (float)strtod(buffer, NULL);
	return 0;
}

/*
 * Reads a srcset attribute's text into candidates (struct images_candidate: a URL, and its density, or its width
 * when the density is negative); one with descriptors that are wrong is dropped.  0, or ENOMEM.
 */
static int
images_srcset_parse(
	const char *text,
	struct wb_vector *candidates)
{
	const char *url;
	const char *descriptor;
	size_t url_length;
	size_t length;
	int parens;
	int error;
	int bad;
	int width;
	int height;
	float density;
	int stop;

	for (;;) {
		/* The space and commas before a candidate. */
		while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' || *text == '\f' || *text == ',')
			text++;
		if (*text == '\0')
			return 0;

		/* Its URL, up to the next space. */
		url = text;
		while (*text != '\0' && *text != ' ' && *text != '\t' && *text != '\n' && *text != '\r' && *text != '\f')
			text++;
		url_length = (size_t)(text - url);
		bad = 0;
		width = 0;
		height = 0;
		density = -1.0f;
		if (url_length != 0 && url[url_length - 1U] == ',') {
			/* A URL that ends with commas has no descriptors. */
			while (url_length != 0 && url[url_length - 1U] == ',')
				url_length--;
		} else {
			/* Its descriptors, up to the next comma outside parentheses. */
			parens = 0;
			stop = 0;
			while (!stop) {
				while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' || *text == '\f')
					text++;
				descriptor = text;
				while (*text != '\0' && !(parens == 0 && (*text == ',' || *text == ' ' || *text == '\t' || *text == '\n' ||
				    *text == '\r' || *text == '\f'))) {
					if (*text == '(')
						parens++;
					else if (*text == ')' && parens > 0)
						parens--;
					text++;
				}
				length = (size_t)(text - descriptor);
				if (length != 0) {
					error = images_descriptor(descriptor, length, &density, &width, &height, &bad);
					if (error != 0)
						return error;
				}
				if (*text == ',') {
					text++;
					stop = 1;
				} else if (*text == '\0') {
					stop = 1;
				}
			}
		}

		/* A height alone, or a wrong descriptor, drops the candidate. */
		if (height != 0 && width == 0)
			bad = 1;
		if (bad || url_length == 0)
			continue;
		if (width != 0)
			density = -1.0f;
		else if (density < 0)
			density = 1.0f;
		error = images_candidate_add(candidates, url, url_length, density, width);
		if (error != 0)
			return error;
	}
}

/*
 * Writes the location of the picture an element shows: the source of an <object>'s data, an element's src, and an
 * <img>'s selected source (its srcset and sizes, or those of the first <source> of its <picture> that applies, the
 * candidate of the density that fits the window).  *density is the picture's pixels per CSS pixel, *found 0 when
 * none is selected, and *responsive (may be NULL) set to 1 when the choice depends on the window's size.
 * override_name and override_value read one attribute as if it had that value (dom_attribute_absent: none).
 */
static int
images_select(
	struct page *page,
	const struct dom_element *element,
	const struct vm_string *override_name,
	const struct vm_string *override_value,
	struct wb_buffer *location,
	float *density,
	int *found,
	int *responsive)
{
	const struct vm_string *srcset;
	const struct vm_string *sizes;
	const struct vm_string *src;
	const struct vm_string *value;
	const struct dom_node *child;
	const struct dom_element *source;
	struct css_media_env env;
	struct wb_vector candidates;
	struct images_candidate *candidate;
	struct images_candidate chosen;
	struct wb_buffer text;
	struct wb_units units;
	float width;
	float wanted;
	float best;
	float low_density;
	size_t index;
	size_t at;
	size_t low;
	int in_picture;
	int own;
	int error;
	int matches;

	*found = 0;
	*density = 1.0f;
	if (responsive != NULL)
		*responsive = 0;

	/* The plain source: an <object>'s data, or any other element's src. */
	in_picture = element->node.parent != NULL && dom_element_is(element->node.parent, DOM_NS_HTML, DOM_TAG_PICTURE);
	srcset = NULL;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG)
		srcset = images_attribute(element, "srcset", override_name, override_value);
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG || (srcset == NULL && !in_picture)) {
		value = images_attribute(element, element->tag == DOM_TAG_OBJECT ? "data" : "src", override_name, override_value);
		if (value == NULL)
			return 0;
		return images_source_value(page, element, value, location, found);
	}

	/* The environment the selection reads, and the source set: a <source> of the <picture> that applies, or the <img>'s own. */
	images_media_env(page, element->node.document, &env);
	sizes = images_attribute(element, "sizes", override_name, override_value);
	own = 1;
	if (in_picture) {
		for (child = element->node.parent->first_child; child != NULL && child != &element->node; child = child->next) {
			if (!dom_element_is(child, DOM_NS_HTML, DOM_TAG_SOURCE))
				continue;
			source = (const struct dom_element *)child;
			value = dom_attribute_ascii(source, "srcset");
			if (value == NULL)
				continue;
			value = dom_attribute_ascii(source, "media");
			if (value != NULL) {
				/* Whether it applies depends on the window's size. */
				if (responsive != NULL)
					*responsive = 1;
				error = images_text_units(value, &units);
				if (error != 0)
					return error;
				matches = 1;
				if (units.length != 0)
					error = css_media_text_matches(units.data, units.length, &env, &matches);
				wb_units_release(&units);
				if (error != 0)
					return error;
				if (!matches)
					continue;
			}
			value = dom_attribute_ascii(source, "type");
			if (value != NULL) {
				wb_buffer_init(&text);
				error = vm_string_to_utf8(value, &text);
				matches = error == 0 && img_type_supported(wb_buffer_string(&text));
				wb_buffer_release(&text);
				if (error != 0)
					return error;
				if (!matches)
					continue;
			}

			/* The first that applies is the source set, if it holds a candidate. */
			wb_vector_init(&candidates, sizeof(struct images_candidate));
			wb_buffer_init(&text);
			error = vm_string_to_utf8(dom_attribute_ascii(source, "srcset"), &text);
			if (error == 0)
				error = images_srcset_parse(wb_buffer_string(&text), &candidates);
			wb_buffer_release(&text);
			if (error != 0) {
				images_candidates_release(&candidates);
				return error;
			}
			if (candidates.count == 0) {
				images_candidates_release(&candidates);
				continue;
			}
			sizes = dom_attribute_ascii(source, "sizes");
			own = 0;
			break;
		}
	}
	if (own) {
		wb_vector_init(&candidates, sizeof(struct images_candidate));
		if (srcset != NULL) {
			wb_buffer_init(&text);
			error = vm_string_to_utf8(srcset, &text);
			if (error == 0)
				error = images_srcset_parse(wb_buffer_string(&text), &candidates);
			wb_buffer_release(&text);
			if (error != 0) {
				images_candidates_release(&candidates);
				return error;
			}
		}

		/* The <img>'s src is the 1x candidate when no other is 1x or has a width. */
		src = images_attribute(element, "src", override_name, override_value);
		if (src != NULL && src->length != 0) {
			matches = 1;
			for (index = 0; index < candidates.count; index++) {
				candidate = wb_vector_at(&candidates, index);
				if (candidate->width != 0 || candidate->density == 1.0f)
					matches = 0;
			}
			if (matches) {
				wb_buffer_init(&text);
				error = vm_string_to_utf8(src, &text);
				if (error == 0)
					error = images_candidate_add(&candidates, wb_buffer_string(&text), text.length, 1.0f, 0);
				wb_buffer_release(&text);
				if (error != 0) {
					images_candidates_release(&candidates);
					return error;
				}
			}
		}
	}

	/* The width a source size of the <img> gives (the window's, without sizes). */
	width = env.width;
	for (index = 0; index < candidates.count; index++) {
		candidate = wb_vector_at(&candidates, index);
		if (candidate->width != 0)
			break;
	}
	if (index < candidates.count && responsive != NULL)
		*responsive = 1;
	if (index < candidates.count && sizes != NULL) {
		error = images_text_units(sizes, &units);
		if (error == 0) {
			error = css_sizes_text_width(units.data, units.length, &env, &width);
			wb_units_release(&units);
		}
		if (error != 0) {
			images_candidates_release(&candidates);
			return error;
		}
	}

	/* The densities of the candidates that have a width. */
	for (index = 0; index < candidates.count; index++) {
		candidate = wb_vector_at(&candidates, index);
		if (candidate->width != 0)
			candidate->density = width > 0 ? (float)candidate->width / width : 1.0f;
	}

	/* The first of the smallest density that is at least the window's, else the first of the largest. */
	wanted = env.resolution > 0 ? env.resolution : 1.0f;
	at = candidates.count;
	low = candidates.count;
	best = 0;
	low_density = 0;
	for (index = 0; index < candidates.count; index++) {
		candidate = wb_vector_at(&candidates, index);
		if (candidate->density >= wanted) {
			if (at == candidates.count || candidate->density < best) {
				at = index;
				best = candidate->density;
			}
		} else if (low == candidates.count || candidate->density > low_density) {
			low = index;
			low_density = candidate->density;
		}
	}
	if (at == candidates.count)
		at = low;
	if (at == candidates.count) {
		images_candidates_release(&candidates);
		return 0;
	}
	chosen = *(struct images_candidate *)wb_vector_at(&candidates, at);

	/* The chosen URL's location. */
	error = images_source_text(page, element, chosen.url, location, found);
	if (error == 0 && *found)
		*density = chosen.density > 0 ? chosen.density : 1.0f;
	images_candidates_release(&candidates);
	return error;
}

/*
 * Finds the decoded picture an element shows and its density: *bitmap is NULL for none, a failed one, or one still
 * on its way (an image button's is then a picture of no size, for only a missing or failed one leaves it its label; an
 * <img> goes on with the picture it showed before its source changed).
 * override_name and override_value are as for images_select.  Fails only for ENOMEM.
 */
static int
images_picture(
	struct page *page,
	const struct dom_element *element,
	const struct vm_string *override_name,
	const struct vm_string *override_value,
	const struct img_bitmap **bitmap,
	float *density)
{
	struct page_image *image;
	struct wb_buffer location;
	int found;
	int keeps;
	int refused;
	int moved;
	int error;

	*bitmap = NULL;
	*density = 1.0f;
	wb_buffer_init(&location);
	error = images_select(page, element, override_name, override_value, &location, density, &found, NULL);
	keeps = override_name == NULL && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG);
	if (error != 0 || !found) {
		if (keeps)
			((struct dom_element *)element)->image_shown = NULL;
		wb_buffer_release(&location);
		return error;
	}
	image = images_find(page, wb_buffer_string(&location), images_mode(element), images_element_origin(page, element), images_kept_governed(page, element, wb_buffer_string(&location)));
	if (image != NULL)
		images_note_framed(page, element->node.document, image);
	if (image == NULL || image->failed || images_on_way(image)) {
		if (image != NULL && !image->failed && images_is_input(element))
			*bitmap = &image->bitmap;

		/* The picture shown before stays while the new one is on its way, and goes when that one fails. */
		if (keeps && image != NULL && image->failed)
			((struct dom_element *)element)->image_shown = NULL;
		if (keeps)
			images_shown_before(page, element, bitmap, density);
		wb_buffer_release(&location);
		return 0;
	}

	/*
	 * An <object>'s data the policies refuse is not shown, even when an <img> of the same URL fetched it; after a
	 * redirect, neither is the URL reached.
	 */
	error = images_object_refused(element, wb_buffer_string(&location), 0, 0, &refused);
	if (error == 0 && !refused) {
		/* A URL reached that was not kept is taken as another, which is then not shown under a policy. */
		moved = 1;
		if (image->final_url != NULL)
			moved = strcmp(image->final_url, wb_buffer_string(&location));
		if (moved != 0)
			error = images_object_refused(element, image->final_url, 1, 0, &refused);
	}

	/* An SVG document shown in an <object> is also governed by framing and attachment policies. */
	if (error == 0 && !refused && image->svg_document)
		error = images_object_frame_refused(page, element, image, wb_buffer_string(&location), &refused);
	wb_buffer_release(&location);
	if (error != 0)
		return error;
	if (!refused)
		*bitmap = &image->bitmap;

	/* What an <img> goes on showing when its source changes. */
	if (keeps) {
		((struct dom_element *)element)->image_shown = *bitmap;
		((struct dom_element *)element)->image_shown_density = *density;
	}
	return 0;
}

/* Gives the picture an <img> showed last and its density, when the page still has it; else neither is changed. */
static void
images_shown_before(
	struct page *page,
	const struct dom_element *element,
	const struct img_bitmap **bitmap,
	float *density)
{
	const struct page_image *image;

	/* None, or one the page has given up (the address is only looked for). */
	if (element->image_shown == NULL)
		return;
	image = images_of_bitmap(page, element->image_shown);
	if (image == NULL || image->failed || images_on_way(image))
		return;

	/* Succeeded: the picture. */
	*bitmap = &image->bitmap;
	*density = element->image_shown_density;
}

/* Tells whether an HTML <img> has no selectable source or a failed entry in the image table. */
static int
images_element_broken(
	struct page *page,
	const struct dom_element *element,
	const struct vm_string *override_name,
	const struct vm_string *override_value,
	int *broken)
{
	struct page_image *image;
	struct wb_buffer location;
	const struct bind_origin *requester;
	uint64_t governed;
	float density;
	int found;
	int waits;
	int on_way;
	int error;

	/* Starts as not broken until missing source or failure is confirmed. */
	*broken = 0;
	wb_buffer_init(&location);
	found = 0;
	density = 1.0f;

	/* Resolves the selected source candidate for the element. */
	error = images_select(page, element, override_name, override_value, &location, &density, &found, NULL);
	if (error != 0) {
		wb_buffer_release(&location);
		return error;
	}

	/* No selectable source (missing, empty, or no matching candidate) is broken. */
	if (!found) {
		wb_buffer_release(&location);
		*broken = 1;
		return 0;
	}

	/* An unreleased lazy image has not started loading and is not yet broken. */
	if (override_name == NULL) {
		waits = images_lazy_waits(page, element, 0);
		if (waits != 0) {
			wb_buffer_release(&location);
			return 0;
		}
	}

	/* Looks up the selected source in the page image table. */
	requester = images_element_origin(page, element);
	governed = images_kept_governed(page, element, wb_buffer_string(&location));
	image = images_find(page, wb_buffer_string(&location), images_mode(element), requester, governed);
	wb_buffer_release(&location);

	/* An unrequested entry is not broken yet. */
	if (image == NULL)
		return 0;

	/* Only a settled failed entry reports broken. */
	on_way = images_on_way(image);
	if (image->failed && !on_way)
		*broken = 1;

	/* Succeeded: broken state is written. */
	return 0;
}

/* Tells whether a CSS content: url() image has failed to load or cannot resolve to an image. */
static int
images_url_failed(
	struct page *page,
	const struct dom_document *document,
	const struct vm_string *url)
{
	struct page_image *image;
	const struct bind_origin *requester;
	struct bind_window *window;
	struct wb_buffer text;
	struct wb_buffer location;
	uint64_t governed;
	int element_named;
	int blank;
	int on_way;
	int error;

	/* A page without a base URL has not attempted resolution. */
	if (page->base == NULL)
		return 0;

	/* A fragment targeting an element in the document cannot load as an image. */
	element_named = images_names_element(document, url);
	if (element_named != 0)
		return 1;

	/* Converts the URL string to UTF-8 and resolves it against the page base. */
	wb_buffer_init(&text);
	wb_buffer_init(&location);
	error = vm_string_to_utf8(url, &text);
	if (error == ENOMEM) {
		wb_buffer_release(&text);
		wb_buffer_release(&location);
		return 0;
	}
	if (error != 0) {
		wb_buffer_release(&text);
		wb_buffer_release(&location);
		return 1;
	}
	blank = page_url_blank(wb_buffer_string(&text));
	if (blank != 0) {
		wb_buffer_release(&text);
		wb_buffer_release(&location);
		return 1;
	}
	error = page_resolve_href(page, wb_buffer_string(&text), &location);
	wb_buffer_release(&text);
	if (error == ENOMEM) {
		wb_buffer_release(&location);
		return 0;
	}
	if (error != 0) {
		wb_buffer_release(&location);
		return 1;
	}

	/* Looks up the resolved location in the page image table. */
	requester = images_style_requester(page, document, wb_buffer_string(&location), &window);
	governed = images_document_governed(page, document);
	image = images_find(page, wb_buffer_string(&location), IMAGES_MODE_NONE, requester, governed);
	wb_buffer_release(&location);
	if (image == NULL)
		return 0;

	/* Reports broken only after a fetch or decode failure has settled. */
	on_way = images_on_way(image);
	if (image->failed && !on_way)
		return 1;

	/* Pending or loaded URLs are not broken. */
	return 0;
}

/*
 * Tells the CORS mode an element asks its picture with: only an <img> with a
 * crossorigin attribute has one (a value other than use-credentials, in any
 * case, and none at all, is anonymous).
 */
static int
images_mode(
	const struct dom_element *element)
{
	/* An <object> or <embed> has no crossorigin attribute. */
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG) &&
	    !dom_element_is(&element->node, DOM_NS_SVG, DOM_TAG_IMAGE))
		return IMAGES_MODE_NONE;
	return page_cors_mode(element);
}

/*
 * Asks whether the embedding document's policies refuse a URL of an HTML <object>'s data.  document selects frame-src
 * (for an SVG document), otherwise object-src.  redirected says the URL is where a redirect ended, and url may be NULL
 * for one that could not be kept.  Only the policies the data was judged by are asked (page_object_note_policies), for
 * a policy added later takes nothing back.  Nothing is told: the object's document path says it once.  *refused is 0
 * for another element's picture, which these policies do not judge.  Returns 0, or ENOMEM.
 */
static int
images_object_refused(
	const struct dom_element *element,
	const char *url,
	int redirected,
	int document,
	int *refused)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct vm_string *data;
	struct wb_buffer from_path;
	size_t policies;
	int noted;
	int allowed;
	int error;

	/* Only an HTML <object> or <embed> of a window under a policy is judged. */
	*refused = 0;
	if (!images_is_object(element))
		return 0;
	window = element->node.document->view;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The policies the data was judged by; all of them for data that never was. */
	policies = 0;
	noted = 0;
	data = dom_attribute_ascii(element, element->tag == DOM_TAG_OBJECT ? "data" : "src");
	if (data != NULL && element->object_data != NULL)
		noted = vm_string_equal(data, element->object_data);
	if (noted) {
		/* Data judged when the window had no policy is refused by none. */
		if (element->object_policies == 0)
			return 0;
		policies = element->object_policies;
	}

	/* A URL that could not be kept cannot be judged: it is not shown. */
	if (url == NULL) {
		*refused = 1;
		return 0;
	}

	/* The request; a local file's path is named by its file: URL, as for a script. */
	wb_buffer_init(&from_path);
	memset(&request, 0, sizeof(request));
	if (document)
		request.kind = BIND_CSP_FRAME;
	else
		request.kind = BIND_CSP_OBJECT;
	request.redirected = redirected;
	request.quiet = 1;
	request.policies = policies;
	error = images_policy_url(url, &from_path, &request.url);

	/* Asks. */
	allowed = 1;
	if (error == 0)
		error = bind_csp_check(window, &request, &allowed, NULL);
	wb_buffer_release(&from_path);
	if (error != 0)
		return error;
	if (!allowed)
		*refused = 1;

	/* Succeeded: refused says what the policies decided. */
	return 0;
}

/*
 * Checks whether framing or attachment policies forbid an HTML <object> from showing an SVG document image:
 * Content-Disposition attachment, parent frame-src, and response frame-ancestors or X-Frame-Options.
 */
static int
images_object_frame_refused(
	struct page *page,
	const struct dom_element *element,
	const struct page_image *image,
	const char *location,
	int *refused)
{
	struct wb_buffer ancestors;
	struct wb_buffer message;
	const char *final_url;
	int moved;
	int verdict;
	int error;

	/* Only an HTML <object> or <embed> is subject to framing policies on SVG documents. */
	*refused = 0;
	if (!images_is_object(element))
		return 0;

	/* A response sent as an attachment is not shown in an <object>. */
	if (image->attachment != 0) {
		*refused = 1;
		return 0;
	}

	/* The embedding document's frame-src governs the requested URL and any redirect target. */
	error = images_object_refused(element, location, 0, 1, refused);
	if (error != 0 || *refused)
		return error;
	moved = 1;
	if (image->final_url != NULL)
		moved = strcmp(image->final_url, location);
	if (moved != 0) {
		error = images_object_refused(element, image->final_url, 1, 1, refused);
		if (error != 0 || *refused)
			return error;
	}

	/* Refuses when response framing headers could not be retained. */
	if (image->frame_headers_oom != 0) {
		*refused = 1;
		return 0;
	}

	/* Skips framing header checks when the response carried neither X-Frame-Options nor CSP. */
	if (image->frame_headers_length == 0)
		return 0;

	/* Collects the embedding ancestor origins to evaluate frame-ancestors and X-Frame-Options. */
	wb_buffer_init(&ancestors);
	wb_buffer_init(&message);
	error = page_window_ancestor_origins(page, element->node.document->view, &ancestors);
	if (error == ENOENT)
		error = 0;

	/* Evaluates the response's framing headers against the embedding ancestors. */
	verdict = PAGE_FRAME_ALLOWED;
	final_url = image->final_url != NULL ? image->final_url : location;
	if (error == 0) {
		error = page_frame_policy_check(image->frame_headers,
						image->frame_headers_length,
						final_url,
						strlen(final_url),
						(const char *)ancestors.data,
						ancestors.length,
						&verdict,
						&message);
	}
	wb_buffer_release(&ancestors);
	wb_buffer_release(&message);
	if (error != 0)
		return error;
	if (verdict != PAGE_FRAME_ALLOWED)
		*refused = 1;

	/* Succeeded: refused reports whether framing policies blocked the SVG document. */
	return 0;
}

/* Names a URL as the policies see it: a local file's path is its file: URL, as for a script.  Returns 0, or an error number. */
static int
images_policy_url(
	const char *url,
	struct wb_buffer *from_path,
	const char **named)
{
	int error;

	/* Anything but a path is named as it is. */
	*named = url;
	if (!wb_os_path_is_absolute(url))
		return 0;

	/* A path is named by its file: URL. */
	error = net_url_from_file_path(url, from_path);
	if (error == 0)
		*named = wb_buffer_string(from_path);
	return error;
}

/*
 * Asks the img-src policy of a window whether it refuses a picture: see page.h.  A redirected one is asked of the URL
 * reached, and the violation shows the location asked for.  A quiet asking takes a policy that only reports for one that
 * refuses, so that the violation is told by asking again.
 */
int
page_image_policy(
	struct page *page,
	struct bind_window *asker,
	const char *location,
	const char *reached,
	int quiet,
	int *refused)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_buffer asked_path;
	struct wb_buffer reached_path;
	int allowed;
	int violated;
	int error;

	/* A window under no policy refuses nothing. */
	*refused = 0;
	window = asker;
	if (window == NULL)
		window = page->window;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The request: the location, or the URL it was redirected to. */
	wb_buffer_init(&asked_path);
	wb_buffer_init(&reached_path);
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_IMG;
	request.quiet = quiet;
	violated = 0;
	if (quiet)
		request.violated = &violated;
	error = images_policy_url(location, &asked_path, &request.url);
	if (error == 0 && reached != NULL) {
		request.asked = request.url;
		request.redirected = 1;
		error = images_policy_url(reached, &reached_path, &request.url);
	}

	/* Asks; what cannot be asked is refused. */
	allowed = 0;
	if (error == 0)
		error = bind_csp_check(window, &request, &allowed, NULL);
	wb_buffer_release(&asked_path);
	wb_buffer_release(&reached_path);
	if (error != 0 || !allowed || violated)
		*refused = 1;

	/* Succeeded or failed as the asking does. */
	return error;
}

/* Finds the live window of the page that has the number a governed picture is kept by; NULL when it is gone. */
static struct bind_window *
images_governed_window(
	const struct page *page,
	uint64_t governed)
{
	struct bind_window *window;

	/* The page's list has every window of its documents and frames. */
	for (window = page->windows; window != NULL; window = window->list_next) {
		if (!window->detached && window->number == governed)
			break;
	}
	return window;
}

/*
 * Judges where the redirects of a governed picture went (reached: the URL it ended at, or the one they were stopped
 * at), telling the window that asked (asker; NULL: it is gone, nothing is told) of a violation.  error is how the
 * fetch ended so far.  Returns EPERM when the URL is refused, the error of an asking that failed, else error.
 */
static int
images_judge_reached(
	const struct page_image *image,
	struct bind_window *asker,
	const char *reached,
	int error)
{
	size_t asked_length;
	size_t reached_length;
	int refused;
	int failed;

	/* Only a fetch that reached a URL, or was stopped before one, went anywhere. */
	if (asker == NULL || reached == NULL || reached[0] == '\0' || (error != 0 && error != EPERM))
		return error;

	/* The location asked for, its fragment aside, was judged before it was fetched. */
	asked_length = strcspn(image->location, "#");
	reached_length = strcspn(reached, "#");
	if (asked_length == reached_length && memcmp(image->location, reached, asked_length) == 0)
		return error;

	/* Asks of the URL reached. */
	failed = page_image_policy(image->page, asker, image->location, reached, 0, &refused);
	if (failed != 0)
		return failed;
	if (refused)
		return EPERM;
	return error;
}

/*
 * Tells the CORS mode an element's crossorigin attribute asks for: none
 * without the attribute, use-credentials for that value in any case, and
 * anonymous for any other value.
 */
int
page_cors_mode(
	const struct dom_element *element)
{
	static const char credentials[] = "use-credentials";
	const struct vm_string *value;
	size_t index;

	/* No attribute: no CORS. */
	value = dom_attribute_ascii(element, "crossorigin");
	if (value == NULL)
		return IMAGES_MODE_NONE;

	/* The value without regard to case. */
	if (value->length != sizeof(credentials) - 1U)
		return IMAGES_MODE_ANONYMOUS;
	for (index = 0; index < value->length; index++) {
		unsigned int unit;

		/* Only ASCII letters fold; anything above is no match. */
		unit = vm_string_at(value, index);
		if (unit > 0x7fU)
			return IMAGES_MODE_ANONYMOUS;
		if (unit >= 'A' && unit <= 'Z')
			unit += 'a' - 'A';
		if (unit != (unsigned char)credentials[index])
			return IMAGES_MODE_ANONYMOUS;
	}
	return IMAGES_MODE_CREDENTIALS;
}

/*
 * Finds an image of the table by its location and CORS mode, and for a CORS
 * mode or an object URL by the origin that asks for it (the response answers
 * that origin, and another origin may not read an object URL).  Only one asked
 * under the same window's img-src (governed) answers.
 */
static struct page_image *
images_find(
	const struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *requester,
	uint64_t governed)
{
	struct page_image *image;
	size_t index;
	size_t mask;
	uint32_t hash;
	int differs;
	int others;

	/* By the index, when there is one: the first of the location's entries in the table is the first its slots meet. */
	if (page->images_index != NULL) {
		hash = images_index_hash(location, mode);
		mask = page->images_index_capacity - 1U;
		for (index = hash & mask; page->images_index[index] != NULL; index = (index + 1U) & mask) {
			image = page->images_index[index];
			if (image->location_hash != hash || image->mode != mode || strcmp(image->location, location) != 0)
				continue;
			others = images_others(image, requester, governed);
			if (others)
				continue;
			return image;
		}
		return NULL;
	}

	/* Each image of the table. */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		differs = strcmp(image->location, location);
		if (differs != 0 || image->mode != mode)
			continue;
		others = images_others(image, requester, governed);
		if (others)
			continue;
		return image;
	}

	/* The location is not in the table. */
	return NULL;
}

/*
 * Tells whether an entry of the table, found by its location and mode, is another's than the one asking: one asked
 * under another window's img-src (governed), an object URL's Blob is read only by its origin (opaque origins differ
 * though all are written "null"), and a CORS mode's response answers one origin.  A web picture without a CORS mode
 * that no policy judged is every origin's.
 */
static int
images_others(
	const struct page_image *image,
	const struct bind_origin *requester,
	uint64_t governed)
{
	int blob;
	int same;

	/* What one window's policies judged is that window's. */
	if (image->governed != governed)
		return 1;

	/* An object URL's entry is its requester origin's, in every mode. */
	blob = strncmp(image->location, "blob:", 5U) == 0;
	if (blob) {
		if (requester == NULL)
			return 1;
		same = bind_origin_same(&image->requester, requester);
		return !same;
	}

	/* A CORS mode's entry is the asking origin's. */
	if (image->mode != IMAGES_MODE_NONE && (requester == NULL || strcmp(image->requester.text, requester->text) != 0))
		return 1;

	/* Any other is every origin's. */
	return 0;
}

/* Hashes a location (a long one by its length and its ends) and a CORS mode for the index. */
static uint32_t
images_index_hash(
	const char *location,
	int mode)
{
	size_t length;
	uint32_t hash;

	length = strlen(location);
	if (length <= 256U)
		hash = wb_hash_bytes(location, length);
	else
		hash = wb_hash_bytes(location, 128U) ^ (wb_hash_bytes(location + length - 128U, 128U) * 31U) ^ (uint32_t)length;
	return hash ^ ((uint32_t)mode * 0x9e3779b9U);
}

/* Hashes the address of an image's bitmap for the index. */
static size_t
images_bitmap_hash(
	const struct img_bitmap *bitmap)
{
	return (size_t)(((uint64_t)(uintptr_t)bitmap * 0x9e3779b97f4a7c15ULL) >> 20);
}

/*
 * Puts an image just pushed into the table into the index, which is made
 * again twice as large (from every image of the table) when it would be
 * more than half full.  Without memory there is no index, and the table is
 * searched in turn until the next image tries again.
 */
static void
images_index_add(
	struct page *page,
	struct page_image *image)
{
	size_t mask;
	size_t at;

	/* Made again, large enough, when it would be more than half full: every image of the table goes in, this one too. */
	image->location_hash = images_index_hash(image->location, image->mode);
	if (page->images_index == NULL || page->images.count * 2U > page->images_index_capacity) {
		images_index_make(page);
		return;
	}

	/* In the first free slot from its hash's, and by its bitmap's address. */
	mask = page->images_index_capacity - 1U;
	for (at = image->location_hash & mask; page->images_index[at] != NULL; at = (at + 1U) & mask)
		continue;
	page->images_index[at] = image;
	for (at = images_bitmap_hash(&image->bitmap) & mask; page->images_bitmaps[at] != NULL; at = (at + 1U) & mask)
		continue;
	page->images_bitmaps[at] = image;
}

/* Makes the index again from every image of the table, in the order of the table (none without memory). */
static void
images_index_make(
	struct page *page)
{
	struct page_image *entry;
	size_t capacity;
	size_t index;
	size_t at;

	capacity = 64U;
	while (capacity < page->images.count * 2U)
		capacity *= 2U;
	free(page->images_index);
	free(page->images_bitmaps);
	page->images_index = calloc(capacity, sizeof(*page->images_index));
	page->images_bitmaps = calloc(capacity, sizeof(*page->images_bitmaps));
	page->images_index_capacity = capacity;
	if (page->images_index == NULL || page->images_bitmaps == NULL) {
		free(page->images_index);
		free(page->images_bitmaps);
		page->images_index = NULL;
		page->images_bitmaps = NULL;
		page->images_index_capacity = 0;
		return;
	}

	/* Each in the first free slot from its hash's, and by its bitmap's address. */
	for (index = 0; index < page->images.count; index++) {
		entry = *(struct page_image **)wb_vector_at(&page->images, index);
		for (at = entry->location_hash & (capacity - 1U); page->images_index[at] != NULL; at = (at + 1U) & (capacity - 1U))
			continue;
		page->images_index[at] = entry;
		for (at = images_bitmap_hash(&entry->bitmap) & (capacity - 1U); page->images_bitmaps[at] != NULL; at = (at + 1U) & (capacity - 1U))
			continue;
		page->images_bitmaps[at] = entry;
	}
}

/* Gives the initiator a resource entry names for the picture an element asks for. */
static const char *
images_initiator(
	const struct dom_element *element)
{
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT)
		return "input";
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_OBJECT)
		return "object";
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_EMBED)
		return "embed";
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO)
		return "video";
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_IMG)
		return "img";
	return "image";
}

/* Tells whether the watch of an element is for an image of the table. */
static int
images_watch_holds(
	struct page *page,
	const struct dom_element *element,
	const struct page_image *image)
{
	const struct page_image_watch *watch;
	const struct page_image *watched;
	size_t index;

	/* An element has one watch. */
	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		if (watch->element != element)
			continue;
		watched = images_find(page, watch->location, watch->mode, &watch->requester, watch->governed);
		return watched == image;
	}

	/* None. */
	return 0;
}

/*
 * Loads an element's image location into the table, unless it is there already: its
 * bytes fetched and decoded, or the failure remembered.
 */
static int
images_load(
	struct page *page,
	const struct dom_element *element)
{
	struct wb_buffer location;
	struct page_image *known;
	uint64_t governed;
	float density;
	int responsive;
	int found;
	int refused;
	int on_way;
	int holds;
	int error;

	/* The source's location (the picture the element selects); an element without one loads nothing. */
	wb_buffer_init(&location);
	error = images_select(page, element, NULL, NULL, &location, &density, &found, &responsive);
	if (error != 0 || !found) {
		wb_buffer_release(&location);
		return error;
	}
	if (responsive)
		page->images_responsive = 1;

	/*
	 * An <object> notes the policies its data is judged by; one whose data they refuse fetches no picture of it (its
	 * document path tells the violation).
	 */
	page_object_note_policies((struct dom_element *)element);
	error = images_object_refused(element, wb_buffer_string(&location), 0, 0, &refused);
	if (error != 0 || refused) {
		wb_buffer_release(&location);
		return error;
	}

	/* In async mode, the object or embed document load path performs the single HTTP fetch and hands image bodies back. */
	if (images_is_object(element) && page->loader != NULL &&
	    net_loader_takes(wb_buffer_string(&location))) {
		wb_buffer_release(&location);
		return 0;
	}

	/* The location's image, fetched when it is new. */
	governed = images_kept_governed(page, element, wb_buffer_string(&location));
	error = images_fetch(page, wb_buffer_string(&location), images_mode(element), images_element_origin(page, element), bind_element_referrer_policy(element),
	    images_element_window(page, element), images_element_window(page, element), governed, images_initiator(element), &known);

	/* A source chosen again under no policy is what the element took last. */
	if (error == 0 && governed == 0 && element->image_watched)
		((struct dom_element *)element)->image_ungoverned = images_index_hash(wb_buffer_string(&location), images_mode(element));
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/*
	 * An <object>'s picture has no watch to tell the layout of it.  Nor has one an <img> selects anew while it is watched
	 * for another (a source set chosen again): the watch tells of the one it had.
	 */
	if ((element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG) && !images_is_input(element)) {
		known->unwatched_use = 1;
	} else if (element->image_watched) {
		on_way = images_on_way(known);
		holds = 1;
		if (on_way)
			holds = images_watch_holds(page, element, known);
		if (!holds)
			known->unwatched_use = 1;
	}

	/* Succeeded: the image is in the table. */
	return 0;
}

/*
 * Finds a location's image in the table, or fetches and decodes it into
 * a new entry (a failure to fetch or decode is remembered in the entry);
 * policy is the referrer policy its element names (a NET_REFERRER_*; 0:
 * the document's), and window that of the document that asks (NULL: the
 * page's), its referrer, which only the first fetch of a location uses.
 * asker is the window whose img-src judges the picture (NULL: the page's)
 * and governed its number in the table (0: no policy judges it).
 */
static int
images_fetch(
	struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *requester,
	int policy,
	struct bind_window *window,
	struct bind_window *asker,
	uint64_t governed,
	const char *initiator,
	struct page_image **loaded)
{
	return images_fetch_as(page, location, mode, requester, policy, window, asker, governed, 0, initiator, loaded);
}

/*
 * Tells whether a picture asked for is the one the page's document was made around, to be read from the bytes of the
 * page's own response: only while they are kept, only at their location, only for the page's own document, in no CORS
 * mode, and on the page's thread.  Nothing is fetched for it, so the img-src of the page, which governs what is fetched,
 * is not asked of it.
 */
static int
images_given_wanted(
	const struct page *page,
	const char *location,
	int mode,
	const struct bind_window *window,
	const struct bind_window *asker)
{
	int borrower;
	int differs;

	/* Only bytes kept for a location are taken, and a sound's or a video's are its media element's. */
	if (page->given.length == 0 || page->given_location == NULL || page->media_document)
		return 0;

	/* A CORS mode asks what the response says, which these bytes do not tell. */
	if (mode != IMAGES_MODE_NONE)
		return 0;

	/* The document that asks, and the one whose policies would judge, are the page's own, not a frame's. */
	if (window != NULL && window != page->window)
		return 0;
	if (asker != NULL && asker != page->window)
		return 0;

	/* A work lent to the style thread takes nothing of the page's. */
	borrower = vm_thread_is_borrower();
	if (borrower || page->lending != 0)
		return 0;

	/* Another location is fetched, and judged. */
	differs = strcmp(location, page->given_location);
	if (differs != 0)
		return 0;

	/* Succeeded: these are its bytes. */
	return 1;
}

/* Reads the kept bytes of the page's response into the picture's entry, and lets them go: they are read once. */
static void
images_given(
	struct page *page,
	struct page_image *image)
{
	int error;

	/* It is of its own location, with no response header to tell more. */
	images_origin_record(image, image->location, 0, 0, NULL, 0);

	/* Its size, from its header, read before a decode thread may take the bytes and free them. */
	(void)images_probe_size(image, page->given.data, page->given.length);

	/* The decode threads take the bytes themselves, as of one that arrives; when they cannot, it is decoded here. */
	error = images_job_queue(image, NULL, page->given.data, page->given.length, 0, 0);
	if (error == 0) {
		wb_buffer_init(&page->given);
		page->images_decoding++;
		image->arriving = 1;
	} else {
		/* Decoded here into a record with no size yet. */
		memset(&image->bitmap, 0, sizeof(image->bitmap));
		image->sized = 0;
		error = images_decode(page, image, page->given.data, page->given.length);
		if (error != 0)
			image->failed = 1;
	}

	/* The next that asks is fetched. */
	page_given_release(page);
}

/* Does images_fetch's work; resource tells that a <use> names an element of the document (svg_resource). */
static int
images_fetch_as(
	struct page *page,
	const char *location,
	int mode,
	const struct bind_origin *requester,
	int policy,
	struct bind_window *window,
	struct bind_window *asker,
	uint64_t governed,
	int resource,
	const char *initiator,
	struct page_image **loaded)
{
	struct page_image *image;
	struct page_image *known;
	struct wb_buffer bytes;
	struct wb_buffer final;
	struct net_response response;
	struct net_send send;
	const struct net_send *with;
	struct wb_buffer rules;
	char header[BIND_ORIGIN_TEXT_MAX + 16];
	int64_t begun;
	int borrower;
	int inside;
	int remote;
	int refused;
	int blob;
	int given;
	int same;
	struct bind_window *viewer;
	int object_governed;
	int error;

	/* A location loaded before, well or not, is not fetched again. */
	known = images_find(page, location, mode, requester, governed);
	if (known != NULL) {
		*loaded = known;
		return 0;
	}

	/* The picture the page's document was made around comes from the bytes of the page's response: nothing is fetched. */
	given = images_given_wanted(page, location, mode, window, asker);

	/* How the location is read, and on which thread this runs. */
	remote = net_loader_takes(location);
	borrower = vm_thread_is_borrower();
	blob = strncmp(location, "blob:", 5U) == 0;

	/* A work lent runs on the style thread, or on this one when the view has no such thread. */
	inside = 0;
	if (borrower || page->lending != 0)
		inside = 1;

	/*
	 * A picture the window's img-src judges is judged once, as it enters the table: a refused one enters as failed and
	 * nothing is asked for it.  A work lent cannot tell a violation (the event's values are cells, and a collection would
	 * not see those the work holds), so it asks quietly and leaves a refused or reported one to be judged again after it.
	 */
	refused = 0;
	object_governed = (governed & IMAGES_GOVERNED_OBJECT) != 0U;
	if (governed != 0 && !object_governed && !given) {
		error = page_image_policy(page, asker, location, NULL, inside, &refused);
		if (error != 0)
			return error;
	}

	/* The style thread starts no fetch: an http or https image it meets new waits for its lender's thread (not yet, for the layout). */
	if ((inside && refused) || (page->loader != NULL && remote && borrower) || (blob && borrower)) {
		error = images_defer(page, location, mode, policy, window, asker, governed, initiator);
		if (error != 0)
			return error;
		return EAGAIN;
	}

	/* The table's entry for the location, allocated alone so that its bitmap stays where it is while the table grows. */
	image = calloc(1, sizeof(*image));
	if (image == NULL)
		return ENOMEM;

	/* Its location. */
	image->location = strdup(location);
	if (image->location == NULL) {
		free(image);
		return ENOMEM;
	}

	/* An http or https image with a loader is fetched without blocking; it waits in the table meanwhile. */
	image->page = page;
	image->mode = mode;
	image->governed = governed;
	image->svg_resource = resource;
	image->requester = *requester;
	image->initiator = initiator;
	image->timing_own = window == NULL || window == page->window;
	/*
	 * An image asked for with a crossorigin attribute tells its server which origin asks, so that it may say whether the image may be read;
	 * an anonymous one sends cookies only while the request stays in the requester's origin.
	 */
	with = NULL;
	memset(&send, 0, sizeof(send));
	if (mode != IMAGES_MODE_NONE && remote)
		send.mode = NET_MODE_CORS;
	if (mode == IMAGES_MODE_ANONYMOUS && remote)
		send.credentials = bind_origin_owns_url(requester, location) ? NET_CREDENTIALS_SAME_ORIGIN : NET_CREDENTIALS_OMIT;
	header[0] = '\0';
	if (mode != IMAGES_MODE_NONE && remote && page->base != NULL) {
		if (requester->kind == BIND_ORIGIN_TUPLE || (requester == &page->origin ? page_origin_sandboxed(page) : requester->kind == BIND_ORIGIN_OPAQUE)) {
			snprintf(header, sizeof(header), "Origin: %s\r\n", requester->text);
			send.headers = header;
		}
	}
	/* A governed picture's redirects are asked of the policies before they are followed. */
	wb_buffer_init(&rules);
	if (governed != 0 && remote && !refused) {
		if (object_governed) {
			error = bind_csp_hop_rules(asker != NULL ? asker : page->window, BIND_CSP_OBJECT, &rules);
			if (error == 0)
				error = bind_csp_hop_rules(asker != NULL ? asker : page->window, BIND_CSP_FRAME, &rules);
		} else {
			error = bind_csp_hop_rules(asker != NULL ? asker : page->window, BIND_CSP_IMG, &rules);
		}
		if (error != 0) {
			wb_buffer_release(&rules);
			images_free(image);
			return error;
		}

		/* Policies that only report give no rules.  A send keeps the fetch's kind (an image), which it would not by itself. */
		if (rules.length != 0) {
			send.hop_check = bind_csp_hop_refused;
			send.hop_rules = wb_buffer_string(&rules);
			send.keep_kind = 1;
		}
	}

	/* A fetch with something of its own to send takes the send. */
	if (send.headers != NULL || send.credentials != NET_CREDENTIALS_INCLUDE || send.hop_rules != NULL || send.mode != 0)
		with = &send;
	if (refused) {
		image->failed = 1;
	} else if (given) {
		images_given(page, image);
	} else if (blob) {
		/*
		 * An object URL's Blob comes from the script side, here on the page's thread (an unknown or revoked URL fails): the
		 * window asking reads its own table and its frames' of its origin, then those of the other windows of the page's
		 * tree of its origin (its parent's and its siblings'; a frame of another origin than the page's is in the tree
		 * when it is not a view of its own).  A requester of the page's origin reads the page's.
		 */
		wb_buffer_init(&bytes);
		error = ENOENT;
		if (window != NULL)
			error = bind_object_url_bytes(window, image->location, &bytes);
		if (error == ENOENT && window != page->window && page->window != NULL) {
			viewer = NULL;
			same = window != NULL && bind_origin_same(requester, bind_window_origin(window));
			if (same) {
				viewer = window;
			} else {
				same = bind_origin_same(requester, bind_window_origin(page->window));
				if (same)
					viewer = page->window;
			}
			if (viewer != NULL)
				error = bind_object_url_bytes_within(viewer, page->window, image->location, &bytes);

			/* A viewer is set only when its origin is the requester's (above), so what another agent of that origin shared is the requester's to read. */
			if (viewer != NULL && error == ENOENT)
				error = bind_object_url_bytes(viewer, image->location, &bytes);
		}
		if (error == 0)
			error = images_decode(page, image, bytes.data, bytes.length);
		if (error == 0)
			images_origin_record(image, image->location, 0, 0, NULL, 0);
		wb_buffer_release(&bytes);
		if (error != 0)
			image->failed = 1;
	} else if (page->loader != NULL && remote) {
		wb_buffer_init(&bytes);
		error = page_referrer_send(page, window, &bytes, &send);
		if (policy != 0)
			send.referrer_policy = policy;

		/* A picture fetched before the page has a display list waits behind the others until its place is known (images_rank). */
		send.background = page->images_defer && page->settling == 0 && page->images_note == 0U;
		if (error == 0)
			error = net_loader_client_send(page_client(page), image->location, NET_FETCH_IMAGE, &send, images_arrived, image, &image->request);
		wb_buffer_release(&bytes);
		if (error != 0)
			image->failed = 1;
		else {
			image->arriving = 1;
			image->background = send.background;
			page->images_fetching++;

			/* The next look at the tiers finds where it is. */
			page->images_places_us = 0;
			page->images_tiers_dirty = 1;
		}
	} else if (remote) {
		/* An http or https image of a page without a loader is read at once; its response says whether the page's origin may read it. */
		net_response_init(&response);
		begun = wb_stats_now_us();
		net_http_set_kind(NET_FETCH_IMAGE);
		error = net_http_fetch_send(page_cookies(page), image->location, with, &response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		if (error == 0 && image->timing_own)
			page_resource_timing_sync(page, image->initiator, image->location, wb_buffer_string(&response.url), response.origin_changes, response.status,
			    (const char *)response.headers.data, response.headers.length, (const char *)response.content_type.data,
			    response.content_type.length, response.body.length, begun, 0);

		/* A governed picture is judged by where its redirects went, or were stopped. */
		if (governed != 0 && !object_governed && response.url.length != 0)
			error = images_judge_reached(image, asker != NULL ? asker : page->window, wb_buffer_string(&response.url), error);
		if (error == 0 && (response.status < 200 || response.status > 299))
			error = EINVAL;
		if (error == 0)
			error = images_decode(page, image, response.body.data, response.body.length);
		if (error == 0)
			images_origin_record(image, response.url.length != 0 ? wb_buffer_string(&response.url) : image->location, response.origin_changes,
			    response.origin_tainted, (const char *)response.headers.data, response.headers.length);
		net_response_release(&response);
		if (error != 0)
			image->failed = 1;
		else
			images_cors_check(page, image);
	} else {
		/* The bytes, then the decoding; either failing marks the image failed. */
		wb_buffer_init(&bytes);
		wb_buffer_init(&final);
		begun = wb_stats_now_us();
		error = page_fetch(page_cookies(page), page_window_fetch_base(page, window != NULL ? window : asker), image->location, &bytes, &final);
		if (error == 0 && image->timing_own && !blob && strncmp(image->location, "data:", 5U) != 0)
			page_resource_timing_sync(page, image->initiator, image->location, wb_buffer_string(&final), 0, 200, NULL, 0, NULL, 0, bytes.length, begun, 0);
		if (error == 0)
			error = images_decode(page, image, bytes.data, bytes.length);
		if (error == 0)
			images_origin_record(image, final.length != 0 ? wb_buffer_string(&final) : image->location, 0, 0, NULL, 0);
		wb_buffer_release(&bytes);
		wb_buffer_release(&final);
		if (error != 0)
			image->failed = 1;
	}

	/* The request has its own copy of the rules. */
	wb_buffer_release(&rules);

	/* The entry goes into the table. */
	error = wb_vector_push(&page->images, &image);
	if (error != 0) {
		if (image->request != NULL)
			page->images_fetching--;
		net_request_cancel(image->request);
		images_free(image);
		return error;
	}
	images_index_add(page, image);

	/* Succeeded: the image is in the table. */
	*loaded = image;
	return 0;
}

/* Keeps a location for the page's thread to fetch once the outermost work lent is done (once). */
static int
images_defer(
	struct page *page,
	const char *location,
	int mode,
	int policy,
	struct bind_window *window,
	struct bind_window *asker,
	uint64_t governed,
	const char *initiator)
{
	struct images_deferred *kept;
	struct images_deferred entry;
	char *copy;
	size_t index;
	int order;
	int blob;
	int error;

	/* A location kept already is kept once (an object URL's once for each window that asks, whose origins may differ; a judged one once for each window that judges). */
	blob = strncmp(location, "blob:", 5U) == 0;
	for (index = 0; index < page->images_deferred.count; index++) {
		kept = wb_vector_at(&page->images_deferred, index);
		order = strcmp(kept->location, location);
		if (order == 0 && kept->mode == mode && kept->governed == governed && (!blob || kept->window == window))
			return 0;
	}

	/* The copy, in the list. */
	copy = strdup(location);
	if (copy == NULL)
		return ENOMEM;
	entry.location = copy;
	entry.mode = mode;
	entry.policy = policy;
	entry.window = window;
	entry.asker = asker;
	entry.governed = governed;
	entry.initiator = initiator;
	error = wb_vector_push(&page->images_deferred, &entry);
	if (error != 0) {
		free(copy);
		return error;
	}

	/* Succeeded: the page's thread fetches it. */
	return 0;
}

/* Parses the bytes of an image a <use> names into its document (once; bytes that are not SVG give none). */
static void
images_svg_document(
	struct page *page,
	struct page_image *image,
	const unsigned char *bytes,
	size_t length)
{
	if (image->svg_root != NULL)
		return;
	(void)page_svg_parse(page, bytes, length, &image->svg_root);
}

/*
 * Lets the uses draw the elements of an image's parsed document once the URL
 * it ended at (after redirects) is known to be of the page's origin, and
 * tells the page's inline svg pictures that name elements by id that they
 * may draw otherwise now (svg_reference_generation).
 */
static void
images_svg_usable(
	struct page *page,
	struct page_image *image)
{
	if (image == NULL || image->svg_root == NULL || image->svg_origin != 0 || image->final_url == NULL)
		return;
	image->svg_origin = bind_origin_owns_response(&page->origin, image->final_url, image->origin_changes) ? 1 : -1;
	if (image->svg_origin == 1) {
		page->document->svg_reference_generation++;
		page->svg_pictures_generation++;
	}
}

/*
 * Loads the SVG document an SVG <use> of the page's document names by URL
 * (an href of url#id, the url of the use's origin, resolved against the
 * document's base), and remembers what the href's text before the fragment
 * names for the pictures (page_svg_resource).  An href of #id, or one
 * without an id, loads nothing; nor does a use of a frame's document.
 */
static int
images_svg_resource(
	struct page *page,
	const struct dom_element *use)
{
	struct page_svg_resource *resource;
	struct page_svg_resource *known;
	struct page_image *image;
	struct wb_buffer buffer;
	struct wb_buffer location;
	const char *text;
	const char *mark;
	char *href;
	size_t length;
	size_t index;
	int found;
	int error;

	if (use->node.document != page->document || page->document == NULL)
		return 0;

	/* The href's text before the fragment; an id of the use's own tree is none of this. */
	wb_buffer_init(&buffer);
	text = page_svg_href(use, &buffer);
	mark = text != NULL ? strchr(text, '#') : NULL;
	if (mark == NULL || mark == text || mark[1] == '\0') {
		wb_buffer_release(&buffer);
		return 0;
	}
	length = (size_t)(mark - text);

	/* Known already, against the base of now. */
	known = NULL;
	for (index = 0; index < page->svg_resources.count; index++) {
		resource = *(struct page_svg_resource **)wb_vector_at(&page->svg_resources, index);
		if (strlen(resource->href) == length && memcmp(resource->href, text, length) == 0) {
			known = resource;
			break;
		}
	}
	if (known != NULL && known->url_epoch == page->document->url_epoch) {
		wb_buffer_release(&buffer);
		images_svg_usable(page, known->image);
		return 0;
	}
	href = malloc(length + 1U);
	if (href == NULL) {
		wb_buffer_release(&buffer);
		return ENOMEM;
	}
	memcpy(href, text, length);
	href[length] = '\0';
	wb_buffer_release(&buffer);

	/* Its location; one of another origin is not fetched (a use names no element of it). */
	wb_buffer_init(&location);
	error = images_source_text(page, use, href, &location, &found);
	image = NULL;
	if (error == 0 && found && bind_origin_owns_url(&page->origin, wb_buffer_string(&location))) {
		error = images_fetch_as(page, wb_buffer_string(&location), IMAGES_MODE_NONE, &page->origin, 0, NULL, NULL,
		    images_document_governed(page, page->document), 1, "other", &image);
		if (error == 0 && !image->svg_resource) {
			/* A picture known before: its markup, when it was an SVG document, is the document's. */
			image->svg_resource = 1;
			if (image->markup != NULL)
				images_svg_document(page, image, image->markup, image->markup_length);
		}
		if (error == 0) {
			image->unwatched_use = 1;
			images_svg_usable(page, image);
		}
	}
	wb_buffer_release(&location);
	if (error != 0) {
		free(href);
		return error;
	}

	/* Remembered under the href's text. */
	if (known != NULL) {
		free(href);
		known->url_epoch = page->document->url_epoch;
		known->image = image;
		return 0;
	}
	resource = malloc(sizeof(*resource));
	if (resource == NULL) {
		free(href);
		return ENOMEM;
	}
	resource->href = href;
	resource->url_epoch = page->document->url_epoch;
	resource->image = image;
	error = wb_vector_push(&page->svg_resources, &resource);
	if (error != 0) {
		free(href);
		free(resource);
		return error;
	}
	return 0;
}

/* Writes the location an svg <image>'s href (or xlink:href) names; found is 0 when it names none. */
static int
images_svg_location(
	struct page *page,
	const struct dom_element *element,
	struct wb_buffer *location,
	int *found)
{
	struct wb_buffer buffer;
	const struct vm_string *value;
	const char *text;
	int error;

	/* An href of no namespace wins over xlink:href. */
	*found = 0;
	value = dom_attribute_ascii(element, "href");
	if (value != NULL) {
		error = images_source_value(page, element, value, location, found);
		return error;
	}
	wb_buffer_init(&buffer);
	text = page_svg_href(element, &buffer);
	error = 0;
	if (text != NULL)
		error = images_source_text(page, element, text, location, found);
	wb_buffer_release(&buffer);
	return error;
}

/* Fetches the picture an <image> of an svg names, into the page's table. */
static int
images_svg_picture(
	struct page *page,
	const struct dom_element *element)
{
	struct wb_buffer location;
	struct page_image *image;
	int found;
	int error;

	/* The location; an element that names none loads nothing. */
	wb_buffer_init(&location);
	error = images_svg_location(page, element, &location, &found);
	if (error != 0 || !found) {
		wb_buffer_release(&location);
		return error;
	}

	/* The location's image, fetched when it is new. */
	error = images_fetch(page, wb_buffer_string(&location), page_cors_mode(element), images_element_origin(page, element), bind_element_referrer_policy(element),
	    images_element_window(page, element), images_element_window(page, element), images_kept_governed(page, element, wb_buffer_string(&location)),
	    images_initiator(element), &image);
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/*
	 * No watch tells the layout of it.  Its pixels change no box of an svg of the page's document, which is drawn again
	 * when they come (images_note_settled); for a frame's document every box is made again.
	 */
	if (element->node.document != page->document)
		image->unwatched_use = 1;

	/* One held as far from the viewport before an svg named it is decoded now. */
	if (!image->svg_drawn) {
		image->svg_drawn = 1;
		if (image->held != NULL)
			images_release(page, image, 0);
	}

	/* Succeeded: the image is in the table. */
	return 0;
}

/*
 * Takes note that pixels went into a bitmap the layout already had the size
 * of: an inline svg that draws it was drawn without them, and is told as the
 * images that come are (images_note_settled, when the page's thread next
 * looks at the images).
 */
static void
images_svg_pixels(
	struct page *page,
	struct page_image *image)
{
	/* Other pictures are shown by the display list, which follows the pixels by itself. */
	if (!image->svg_drawn)
		return;
	image->arriving = 1;
	page->images_late = 1;
}

/*
 * Finds the SVG document an href of a <use> names before its fragment (the
 * length bytes of href), when the page has it parsed: NULL for a use of
 * another document than the page's, one not loaded, not come yet or that
 * failed.  It reads what the last layout's load pass left (images_svg_resource).
 */
const struct dom_document *
page_svg_resource(
	struct page *page,
	const struct dom_element *use,
	const char *href,
	size_t length)
{
	const struct page_svg_resource *resource;
	size_t index;

	if (page == NULL || use->node.document != page->document)
		return NULL;
	for (index = 0; index < page->svg_resources.count; index++) {
		resource = *(const struct page_svg_resource **)wb_vector_at(&page->svg_resources, index);
		if (strlen(resource->href) != length || memcmp(resource->href, href, length) != 0)
			continue;
		if (resource->image == NULL || resource->image->svg_root == NULL || resource->image->svg_origin != 1)
			return NULL;
		return (const struct dom_document *)resource->image->svg_root;
	}
	return NULL;
}

/* Decodes an image's bytes: a raster format, or an SVG document drawn at its own size. */
static int
images_decode(
	struct page *page,
	struct page_image *image,
	const unsigned char *bytes,
	size_t length)
{
	struct img_anim *anim;
	unsigned char *copy;
	int opened;
	int error;

	/* The document a use names, parsed whether or not it draws as a picture. */
	if (image->svg_resource)
		images_svg_document(page, image, bytes, length);

	/* The picture (a moving one's first frame, with what reads the others), or else an SVG document. */
	anim = NULL;
	error = images_decode_first(bytes, length, image->again_frame, &image->bitmap, &anim);
	if (error == ENOTSUP) {
		error = page_svg_decode(page, bytes, length, &image->bitmap, 0, 0);
		if (error == 0) {
			/* Marks the image as an SVG document and retains its markup for scaled redraws. */
			image->svg_document = 1;
			image->markup = malloc(length);
			if (image->markup != NULL) {
				memcpy(image->markup, bytes, length);
				image->markup_length = length;
			}
		}
	}

	/* A still picture, or none. */
	if (anim == NULL)
		return error;

	/*
	 * The motion keeps bytes of its own (these are the caller's), so the frames are opened again on a copy.  Without
	 * the copy the picture shows its first frame and stays still.
	 */
	img_anim_close(anim);
	copy = malloc(length);
	if (copy == NULL)
		return 0;
	memcpy(copy, bytes, length);
	opened = img_anim_open(copy, length, &anim);
	if (opened != 0) {
		free(copy);
		return 0;
	}
	images_motion_give(image, copy, length, anim);

	/* Succeeded: the picture moves. */
	return 0;
}

/*
 * Decodes the picture a body shows first: a frame of a moving one (the first, or the one it goes on from), laid on its
 * canvas, with *anim reading bytes for the other frames (the caller closes it); any other picture as img_decode gives it,
 * with *anim NULL.
 * Reports what img_decode does.
 */
static int
images_decode_first(
	const unsigned char *bytes,
	size_t length,
	int frame,
	struct img_bitmap *bitmap,
	struct img_anim **anim)
{
	int changed[4];
	int error;

	/* A moving picture shows the frame asked for. */
	error = img_anim_open(bytes, length, anim);
	if (error == 0) {
		error = img_anim_compose(*anim, frame, bitmap, changed);
		if (error == 0)
			return 0;
		img_anim_close(*anim);
		*anim = NULL;
	}

	/* A still picture, or one whose frame cannot be laid, is decoded whole. */
	error = img_decode(bytes, length, bitmap);
	return error;
}

/* Releases an image of the table with its pixels, markup and drawings. */
static void
images_free(
	struct page_image *image)
{
	size_t index;

	for (index = 0; index < image->variant_count; index++) {
		img_bitmap_release(&image->variants[index]->bitmap);
		free(image->variants[index]);
	}
	free(image->variants);
	images_drop_job(image);
	images_motion_end(image);
	if (image->held != NULL) {
		free(image->held);
		image->page->images_held--;
		page_publish_waiting(image->page);
	}
	if (image->svg_root != NULL)
		vm_heap_remove_root(image->page->heap, &image->svg_root);
	free(image->arrived);
	free(image->encoded);
	free(image->frame_headers);
	free(image->markup);
	free(image->final_url);
	free(image->location);
	img_bitmap_release(&image->bitmap);
	free(image);
}

/* How many drawings of a vector picture are kept (page_svg_render bounds the pixels of each). */
#define IMAGES_VARIANTS		8U
/* How many covers of its foreignObjects an inline svg's picture keeps (each draws the whole svg twice). */
#define IMAGES_COVERS		64U

/* The shortest side, in pixels, of a drawing that also serves the sizes a pixel off its own. */
#define IMAGES_SLACK_SIDE	16

/*
 * Gives the inline svg pictures styled by one engine another one (the first
 * goes): the one they are drawn again with at another size, and hit-tested with.
 */
void
page_images_engine_moved(
	struct page *page,
	const struct css_engine *from,
	struct css_engine *to)
{
	struct page_image *image;
	size_t index;

	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->svg_css == from)
			image->svg_css = to;
	}
}

/* Finds the table's image whose bitmap this is (NULL: none). */
static struct page_image *
images_of_bitmap(
	struct page *page,
	const struct img_bitmap *bitmap)
{
	struct page_image *image;
	size_t index;
	size_t mask;

	if (page->images_bitmaps != NULL) {
		mask = page->images_index_capacity - 1U;
		for (index = images_bitmap_hash(bitmap) & mask; page->images_bitmaps[index] != NULL; index = (index + 1U) & mask) {
			if (&page->images_bitmaps[index]->bitmap == bitmap)
				return page->images_bitmaps[index];
		}
		return NULL;
	}
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (&image->bitmap == bitmap)
			return image;
	}
	return NULL;
}

/*
 * Draws an inline svg's own bitmap (its size only, until a box asks for its
 * pixels) in place, when the box shows that bitmap as the svg's picture.
 * Returns 0 (also when it has its pixels), or an errno value.
 */
static int
images_svg_base_draw(
	struct page *page,
	struct page_image *image,
	const struct layout_box *box)
{
	struct img_bitmap drawn;
	struct page_svg_paint paint;
	const struct dom_element *element;
	int error;

	if (!image->inline_svg || image->bitmap.pixels != NULL || image->blank)
		return 0;
	if (box == NULL || box->image != &image->bitmap || box->node == NULL || box->node->type != DOM_ELEMENT)
		return EINVAL;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_SVG || element->tag != DOM_TAG_SVG)
		return EINVAL;
	memset(&drawn, 0, sizeof(drawn));
	images_svg_paint(page, element, &page->text, image->svg_css, box->style, &paint);
	error = page_svg_render(element, &drawn, 0, 0, &paint);
	if (error != 0)
		return error;

	/* The bitmap stays where it is (the layout and the lists point at it). */
	img_bitmap_release(&image->bitmap);
	image->bitmap = drawn;
	return 0;
}

/* Finds the svg element of a box that shows an inline svg's own picture (NULL: the box shows no such picture). */
static const struct dom_element *
images_svg_element(
	const struct page_image *image,
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box == NULL || box->image != &image->bitmap || box->node == NULL || box->node->type != DOM_ELEMENT)
		return NULL;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_SVG || element->tag != DOM_TAG_SVG)
		return NULL;
	return element;
}

/* Tells whether an inline svg's drawing the page's display list asks for may wait until its items come near the viewport. */
static int
images_svg_defers(
	const struct page *page)
{
	return page->images_defer && page->images_svg_list && page->settling == 0;
}

/* Makes a bitmap wait for its drawing: the size and description page_svg_render gives it at a size, no pixels. */
static int
images_svg_wait_start(
	struct page *page,
	struct page_image *image,
	const struct layout_box *box,
	struct img_bitmap *bitmap,
	struct images_wait *wait,
	int width,
	int height,
	float magnify)
{
	struct img_bitmap sized;
	struct page_svg_paint paint;
	int error;

	images_svg_paint(page, (const struct dom_element *)box->node, &page->text, image->svg_css, box->style, &paint);
	paint.magnify = magnify;
	error = page_svg_measure_at((const struct dom_element *)box->node, width, height, &paint, &sized);
	if (error != 0)
		return error;
	sized.waiting = 1;
	img_bitmap_release(bitmap);
	*bitmap = sized;
	wait->pending = 1;
	wait->box = box;
	wait->noted = 0;
	page->images_svg_waiting = 1;
	return 0;
}

/* The base's drawing for a box: now, or (when it may) when its items come near the viewport. */
static void
images_svg_base_ask(
	struct page *page,
	struct page_image *image,
	const struct layout_box *box)
{
	if (!image->inline_svg || image->bitmap.pixels != NULL || image->blank)
		return;
	if (images_svg_defers(page) && images_svg_element(image, box) != NULL) {
		image->bitmap.waiting = 1;
		if (!image->base_wait.pending) {
			image->base_wait.pending = 1;
			image->base_wait.noted = 0;
			page->images_svg_waiting = 1;
		}
		image->base_wait.box = box;
		return;
	}
	images_svg_base_draw(page, image, box);
}

/* A vector picture's drawing asked for longest ago, and not since the page's display list before the last began (NULL: none). */
static struct page_image_variant *
images_variant_spare(
	const struct page *page,
	const struct page_image *image)
{
	struct page_image_variant *spare;
	size_t index;

	spare = NULL;
	for (index = 0; index < image->variant_count; index++) {
		if ((uint32_t)(page->images_variant_clock - image->variants[index]->used) < 2U)
			continue;
		if (spare == NULL || (uint32_t)(page->images_variant_clock - image->variants[index]->used) > (uint32_t)(page->images_variant_clock - spare->used))
			spare = image->variants[index];
	}
	return spare;
}

/*
 * Draws a vector picture's drawing again at another size in its own record
 * (lists may point at it).  width and height are the size it is shown at,
 * key_width and key_height the size it is found by from now on.
 *
 * Returns 0, or an errno value (the drawing is left as it was).
 */
static int
images_variant_redraw(
	struct page *page,
	struct page_image *image,
	struct page_image_variant *variant,
	const struct layout_box *box,
	const struct dom_element *element,
	int width,
	int height,
	int key_width,
	int key_height,
	float magnify)
{
	struct img_bitmap drawn;
	struct page_svg_paint paint;
	int error;

	memset(&drawn, 0, sizeof(drawn));
	if (element != NULL && images_svg_defers(page))
		error = images_svg_wait_start(page, image, box, &variant->bitmap, &variant->wait, width, height, magnify);
	else {
		if (element != NULL) {
			images_svg_paint(page, element, &page->text, image->svg_css, box->style, &paint);
			paint.magnify = magnify;
			error = page_svg_render(element, &drawn, width, height, &paint);
		} else
			error = page_svg_decode(page, image->markup, image->markup_length, &drawn, width, height);
		if (error == 0) {
			img_bitmap_release(&variant->bitmap);
			variant->bitmap = drawn;
			variant->wait.pending = 0;
		}
	}
	if (error != 0)
		return error;
	variant->width = key_width;
	variant->height = key_height;
	variant->magnify = magnify;
	variant->stale = 0;
	variant->used = page->images_variant_clock;
	variant->cover = NULL;
	return 0;
}

/*
 * Draws, or finds, the cover of a covered foreignObject's box (page_svg_cover) at a pixel size, of the svg whose
 * picture base is: a drawing among the picture's, which a change of the svg makes stale.  NULL when it cannot be
 * drawn (the box is then painted unmasked).
 */
static const struct img_bitmap *
images_svg_cover(
	struct page *page,
	const struct layout_box *box,
	const struct img_bitmap *base,
	int width,
	int height)
{
	struct page_image *image;
	struct page_image_variant **grown;
	struct page_image_variant *variant;
	struct page_image_variant *place;
	struct img_bitmap drawn;
	struct page_svg_paint paint;
	const struct dom_element *svg;
	const struct dom_element *foreign;
	const struct vec_matrix *map;
	struct vec_matrix grown_map;
	float reach[4];
	float box_width;
	float box_height;
	size_t covers;
	size_t index;
	int svg_width;
	int svg_height;
	int same;
	int error;

	/* The svg whose picture the foreignObject is in. */
	image = images_of_bitmap(page, base);
	if (image == NULL || !image->inline_svg)
		return NULL;
	svg = images_svg_element(image, box->parent);
	if (svg == NULL || box->node == NULL || box->node->type != DOM_ELEMENT)
		return NULL;
	(void)page_svg_shown_size(&width, &height);
	if (width < 1 || height < 1)
		return NULL;
	foreign = (const struct dom_element *)box->node;
	map = &box->svg_fo->cover_map;
	svg_width = (int)(layout_to_px(box->parent->width) + 0.5f);
	svg_height = (int)(layout_to_px(box->parent->height) + 0.5f);

	/* One drawn before, of the same place and size: again when the svg changed since. */
	/* The cover spans the box and what its filters reach out of it: the map and the size take the room around. */
	layout_svg_cover_reach(box, reach);
	grown_map = *map;
	grown_map.e += reach[CSS_LEFT];
	grown_map.f += reach[CSS_TOP];
	map = &grown_map;
	box_width = layout_to_px(box->width) + reach[CSS_LEFT] + reach[CSS_RIGHT];
	box_height = layout_to_px(box->height) + reach[CSS_TOP] + reach[CSS_BOTTOM];

	covers = 0;
	place = NULL;
	for (index = 0; index < image->variant_count; index++) {
		variant = image->variants[index];
		if (variant->cover == NULL)
			continue;
		covers++;
		if (variant->cover != foreign)
			continue;
		same = variant->width == width && variant->height == height && variant->cover_svg_width == svg_width &&
		    variant->cover_svg_height == svg_height && memcmp(&variant->cover_map, map, sizeof(*map)) == 0;
		if (same && !variant->stale) {
			variant->used = page->images_variant_clock;
			return &variant->bitmap;
		}
		if (variant->stale)
			place = variant;
	}

	/*
	 * Its place before it is drawn: this box's stale record, else one no list asks for, else a new one while the
	 * covers are few.  Without one nothing is drawn.
	 */
	if (place == NULL)
		place = images_variant_spare(page, image);
	if (place == NULL && covers >= IMAGES_COVERS)
		return NULL;

	/* Drawn now (not put off: a list that shows it is being made). */
	images_svg_paint(page, svg, &page->text, image->svg_css, box->parent->style, &paint);
	paint.magnify = 1.0f;
	memset(&drawn, 0, sizeof(drawn));
	error = page_svg_cover(svg, foreign, &drawn, svg_width, svg_height, map, box_width, box_height, width, height, &paint);
	if (error != 0)
		return NULL;

	/* A new record when there is none to draw into. */
	if (place == NULL) {
		place = calloc(1, sizeof(*place));
		grown = place != NULL ? realloc(image->variants, (image->variant_count + 1U) * sizeof(*grown)) : NULL;
		if (grown == NULL) {
			free(place);
			img_bitmap_release(&drawn);
			return NULL;
		}
		image->variants = grown;
		image->variants[image->variant_count++] = place;
	}

	/* The drawing and what it was made of. */
	img_bitmap_release(&place->bitmap);
	place->bitmap = drawn;
	place->width = width;
	place->height = height;
	place->magnify = 1.0f;
	place->stale = 0;
	place->used = page->images_variant_clock;
	place->wait.pending = 0;
	place->cover = foreign;
	place->cover_map = *map;
	place->cover_svg_width = svg_width;
	place->cover_svg_height = svg_height;
	return &place->bitmap;
}

/*
 * Finds a vector picture of the table drawn at a pixel size (layout_image_variant;
 * its context is the page): the picture itself when it is not one of the
 * table's with kept markup or the size is unusable.  An inline svg's own
 * picture, which is laid out by its size alone, gets its pixels here when it
 * is the one returned.
 */
const struct img_bitmap *
page_image_variant(
	void *context,
	const struct layout_box *box,
	const struct img_bitmap *base,
	int width,
	int height,
	float magnify)
{
	struct page *page;
	struct page_image *image;
	struct page_image_variant **grown;
	struct page_image_variant *made;
	struct img_bitmap drawn;
	struct page_svg_paint paint;
	const struct dom_element *element;
	size_t index;
	size_t drawings;
	int key_width;
	int key_height;
	int shrunk;
	int slack;
	int error;

	page = context;

	/* A <mask> element's record, which has no pixels: the drawing of it for the box that shows it. */
	if (box != NULL && base->vector && base->pixels == NULL) {
		image = images_of_bitmap(page, base);
		if (image != NULL && image->mask != NULL)
			return images_svg_mask_draw(page, image, box, width, height);
	}

	/* The mask of a covered foreignObject's box, which the display list asks for of its svg's picture. */
	if (box != NULL && box->svg_fo != NULL && box->svg_fo->cover && box->parent != NULL && base == box->parent->image)
		return images_svg_cover(page, box, base, width, height);
	image = NULL;
	if (width < 1 ||
	    height < 1 ||
	    (width == base->width &&
	     height == base->height &&
	     magnify == 1.0f)) {
		if (base->pixels == NULL && base->vector)
			image = images_of_bitmap(page, base);
		if (image != NULL)
			images_svg_base_ask(page, image, box);
		return base;
	}

	/* The table's image whose bitmap this is. */
	image = images_of_bitmap(page, base);
	if (image == NULL || (image->markup == NULL && !image->inline_svg))
		return base;

	/* An inline svg is the picture of its own box only, drawn in a viewport of the box's size; one that draws nothing has no pixels at any size. */
	element = NULL;
	if (image->inline_svg) {
		if (image->blank)
			return base;
		if (box == NULL || box->image != base || box->node == NULL || box->node->type != DOM_ELEMENT)
			return base;
		element = (const struct dom_element *)box->node;
		if (element->ns != DOM_NS_SVG || element->tag != DOM_TAG_SVG)
			return base;
	}

	/*
	 * A drawing is found by the size it is shown at.  An image shown larger
	 * than a drawing's bitmap is found by the bitmap's size instead, the
	 * largest of its ratio, so that one drawing serves every larger size it
	 * is shown at (a window being resized).  Without a ratio, what it draws
	 * depends on the size shown itself, which its box's transform does not change.
	 */
	if (element == NULL &&
	    base->no_ratio &&
	    magnify != 1.0f) {
		width = (int)((float)width / magnify + 0.5f);
		height = (int)((float)height / magnify + 0.5f);
		if (width < 1 || height < 1)
			return base;
	}
	key_width = width;
	key_height = height;
	shrunk = 0;
	if (element == NULL && !base->no_ratio)
		shrunk = page_svg_shown_size(&key_width, &key_height);

	/* The whole pixels shown move a ratio a little, but a pixel of a short side is another ratio. */
	slack = 0;
	if (shrunk && key_width >= IMAGES_SLACK_SIDE && key_height >= IMAGES_SLACK_SIDE)
		slack = 1;

	/* One drawn before, again first when the svg changed since. */
	drawings = 0;
	for (index = 0; index < image->variant_count; index++) {
		/* A cover is no drawing of the picture. */
		if (image->variants[index]->cover != NULL)
			continue;
		drawings++;
		if (abs(image->variants[index]->width - key_width) > slack || abs(image->variants[index]->height - key_height) > slack)
			continue;

		/* An inline svg's drawing at another magnification has other user units. */
		if (element != NULL && image->variants[index]->magnify != magnify)
			continue;

		image->variants[index]->used = page->images_variant_clock;
		if (image->variants[index]->wait.pending) {
			image->variants[index]->wait.box = box;
			image->variants[index]->stale = 0;
			if (!images_svg_defers(page))
				(void)images_svg_wait_draw(page, image, image->variants[index]);
			return &image->variants[index]->bitmap;
		}
		if (image->variants[index]->stale && images_svg_defers(page) &&
		    images_svg_wait_start(page, image, box, &image->variants[index]->bitmap, &image->variants[index]->wait, width, height, magnify) == 0) {
			image->variants[index]->stale = 0;
			return &image->variants[index]->bitmap;
		}
		if (image->variants[index]->stale) {
			memset(&drawn, 0, sizeof(drawn));
			images_svg_paint(page, element, &page->text, image->svg_css, box->style, &paint);
			paint.magnify = magnify;
			if (page_svg_render(element, &drawn, width, height, &paint) == 0) {
				img_bitmap_release(&image->variants[index]->bitmap);
				image->variants[index]->bitmap = drawn;
				image->variants[index]->stale = 0;
			}
		}
		return &image->variants[index]->bitmap;
	}
	if (drawings >= IMAGES_VARIANTS) {
		made = images_variant_spare(page, image);
		if (made != NULL && images_variant_redraw(page, image, made, box, element, width, height, key_width, key_height, magnify) == 0)
			return &made->bitmap;
		if (image->inline_svg)
			images_svg_base_ask(page, image, box);
		return base;
	}

	/* A new drawing; the bitmap keeps its natural size's description. */
	memset(&drawn, 0, sizeof(drawn));
	if (element != NULL && images_svg_defers(page)) {
		made = calloc(1, sizeof(*made));
		grown = made != NULL ? realloc(image->variants, (image->variant_count + 1U) * sizeof(*grown)) : NULL;
		if (grown == NULL || images_svg_wait_start(page, image, box, &made->bitmap, &made->wait, width, height, magnify) != 0) {
			if (grown != NULL)
				image->variants = grown;
			free(made);
			images_svg_base_ask(page, image, box);
			return base;
		}
		made->width = width;
		made->height = height;
		made->magnify = magnify;
		made->used = page->images_variant_clock;
		image->variants = grown;
		image->variants[image->variant_count++] = made;
		return &made->bitmap;
	}
	if (element != NULL) {
		images_svg_paint(page, element, &page->text, image->svg_css, box->style, &paint);
		paint.magnify = magnify;
		error = page_svg_render(element, &drawn, width, height, &paint);
	} else
		error = page_svg_decode(page, image->markup, image->markup_length, &drawn, width, height);
	if (error != 0 || (made = calloc(1, sizeof(*made))) == NULL) {
		if (error == 0)
			img_bitmap_release(&drawn);
		if (image->inline_svg)
			images_svg_base_ask(page, image, box);
		return base;
	}
	grown = realloc(image->variants, (image->variant_count + 1U) * sizeof(*grown));
	if (grown == NULL) {
		free(made);
		img_bitmap_release(&drawn);
		if (image->inline_svg)
			images_svg_base_ask(page, image, box);
		return base;
	}

	/* Each drawing stays where it is (display lists point at it) while the table of them grows. */
	made->width = key_width;
	made->height = key_height;
	made->magnify = magnify;
	made->stale = 0;
	made->used = page->images_variant_clock;
	made->bitmap = drawn;
	image->variants = grown;
	image->variants[image->variant_count++] = made;
	return &made->bitmap;
}

/*
 * The loader's callback for an image: its body decoded when it came (a
 * failure, or a status other than 2xx, marks the image failed), and the
 * page told to lay itself out again.
 */
static void
images_arrived(
	void *context,
	struct net_request *request)
{
	const struct net_response *response;
	struct page_image *image;
	struct bind_window *asker;
	const char *reached;
	size_t near_bytes;
	int near;
	int error;

	/* The image, which waits no longer. */
	image = context;
	image->request = NULL;
	image->background = 0;
	image->page->images_fetching--;

	/* A request of the viewport that ends (whatever came) lets the held near ones be looked at again. */
	if (image->page->images_held != 0)
		image->page->images_tiers_dirty = 1;

	/* A response with the image's bytes. */
	error = net_request_error(request);
	response = net_request_response(request);
	if (image->timing_own)
		page_resource_timing_request(image->page, image->initiator, image->location, 0, request, 0);

	/* A governed picture whose redirects went elsewhere is judged by where they went, or were stopped. */
	if (image->governed != 0 && (image->governed & IMAGES_GOVERNED_OBJECT) == 0U) {
		reached = error == EPERM ? net_request_stopped(request) : NULL;
		if (reached == NULL && response->url.length != 0)
			reached = wb_buffer_string(&response->url);
		asker = images_governed_window(image->page, image->governed);
		error = images_judge_reached(image, asker, reached, error);
	}
	if (error == 0 && (response->status < 200 || response->status > 299))
		error = EINVAL;

	/*
	 * The bytes are kept for the page's thread to decode before its next layout or events, with the others that come
	 * by then: decoded here, the callbacks would take the loader's time of the round, and the images it did not reach
	 * would wait for the layout after the next one.  A body that cannot be kept is decoded now.
	 */
	if (error == 0 && response->body.length != 0) {
		/* A picture its response does not let the requester read fails now, as its fetch did, and is not decoded. */
		images_origin_record(image, response->url.length != 0 ? wb_buffer_string(&response->url) : image->location, response->origin_changes,
		    response->origin_tainted, (const char *)response->headers.data, response->headers.length);
		images_cors_check(image->page, image);
		if (image->failed) {
			images_note_settled(image->page, 0);
			return;
		}

		/*
		 * A raster picture is decoded by the decode threads.  Its size comes from its header at once: the page is
		 * laid out with the size (and its load event fires) while the pixels are still being decoded, and shows them
		 * when they come.  A picture whose header gives no size is waited for, as one that is decoded.
		 */
		if (img_sniff(response->body.data, response->body.length) != IMG_UNKNOWN) {
			/* One far from the viewport (or near it while those on it wait) keeps its body undecoded, with the size its header tells. */
			near = 0;
			near_bytes = 0U;
			if (images_hold(image, response->body.data, response->body.length, &near, &near_bytes)) {
				images_note_settled(image->page, 0);
				return;
			}
			if (images_job_queue(image, response->body.data, NULL, response->body.length, near, near_bytes) == 0) {
				image->page->images_decoding++;
				if (images_probe_size(image, response->body.data, response->body.length))
					images_note_settled(image->page, 0);
				return;
			}
		}
		image->arrived = malloc(response->body.length);
		if (image->arrived != NULL) {
			memcpy(image->arrived, response->body.data, response->body.length);
			image->arrived_length = response->body.length;
			image->page->images_arrived++;
			return;
		}
	}

	/* Decoded now. */
	if (error == 0)
		error = images_decode(image->page, image, response->body.data, response->body.length);
	if (error == 0)
		images_origin_record(image, response->url.length != 0 ? wb_buffer_string(&response->url) : image->location, response->origin_changes,
		    response->origin_tainted, (const char *)response->headers.data, response->headers.length);
	if (error != 0)
		image->failed = 1;
	else
		images_cors_check(image->page, image);

	/* The page is laid out again with it. */
	images_note_settled(image->page, 0);
}

/* Tells whether an image is still on its way: fetched, or come and not decoded yet (here or on the decode threads) and with no size yet. */
static int
images_on_way(
	const struct page_image *image)
{
	return image->request != NULL || image->arrived != NULL || (image->job != NULL && !image->sized);
}

/*
 * Gives a picture whose job is queued the size its header tells, as a bitmap without pixels, so that the layout
 * can use it before the pixels come.  Reports whether it did (a header that gives no size, or one the decoder does
 * not read the same way, leaves the picture on its way until it is decoded).
 */
static int
images_probe_size(
	struct page_image *image,
	const unsigned char *bytes,
	size_t length)
{
	int width;
	int height;

	width = 0;
	height = 0;
	if (img_probe(bytes, length, &width, &height) != 0 || width <= 0 || height <= 0)
		return 0;

	/* The size, and no pixels yet. */
	memset(&image->bitmap, 0, sizeof(image->bitmap));
	image->bitmap.width = width;
	image->bitmap.height = height;
	image->bitmap.waiting = 1;
	image->sized = 1;
	return 1;
}

/*
 * Decodes the images whose bodies came (a failure marks the image failed), all
 * at once, and lays the page out again with them (once for them all); marking
 * is set for a layout that is to make its boxes after it (images_note_settled).
 */
static void
images_decode_arrived(
	struct page *page,
	int marking)
{
	struct page_image *image;
	size_t index;
	int changed;
	int error;

	/* A page that settles has every picture decoded for its layout: the bodies held go to the decode threads. */
	if (page->settling != 0 && page->images_held != 0)
		images_release_all(page);

	/* None came since the last time (a request that ended, or a near picture's room, may still free the held ones). */
	if (page->images_arrived == 0 && page->images_decoding == 0) {
		if (page->images_late != 0) {
			page->images_late = 0;
			images_note_settled(page, marking);
		}
		if (page->images_held != 0 && page->images_tiers_dirty)
			images_classify(page);
		return;
	}

	/*
	 * The pictures the decode threads are done with.  The page's thread waits for the rest only while it settles (a
	 * page made for a picture, whose layout is to have every image); otherwise their pixels are taken when they come.
	 */
	changed = images_take_decoded(page, page->settling != 0);
	if (page->images_late != 0) {
		page->images_late = 0;
		changed = 1;
	}

	/* Each one that came (its response let the requester read it), its bytes let go once decoded. */
	if (page->images_arrived != 0) {
		page->images_arrived = 0;
		changed = 1;
		for (index = 0; index < page->images.count; index++) {
			image = *(struct page_image **)wb_vector_at(&page->images, index);
			if (image->arrived == NULL)
				continue;
			error = images_decode(page, image, image->arrived, image->arrived_length);
			free(image->arrived);
			image->arrived = NULL;
			image->arrived_length = 0;
			if (error != 0)
				image->failed = 1;
		}
	}

	/* The page is laid out again with them (once for them all). */
	if (changed)
		images_note_settled(page, marking);

	/* What was decoded may be past the budget. */
	images_trim(page);

	/* The near pictures that were decoded make room for the next ones. */
	if (page->images_held != 0 && page->images_tiers_dirty)
		images_classify(page);
}

/*
 * Lays the page out again with the images that came (or failed) since the last time: the boxes of the <img>
 * elements watched for them are made again, when those are all that may show them (the rest of the boxes may
 * be taken from the last layout); otherwise every box is (images_whole_generation), as for any other image
 * the layout may show without a watch.  An element of a frame's document has its own document's layout made
 * again (the document's images_generation), and the frame painted again; the page's boxes and the other
 * frames' stay.  marking is set when a layout that runs makes its boxes after this: one that made them
 * already clears the marks when it ends, and every box is made again then.
 */
static void
images_note_settled(
	struct page *page,
	int marking)
{
	struct page_image_watch *watch;
	struct page_image *image;
	struct dom_document *document;
	size_t index;
	size_t count;
	int whole;

	/* The ones that came, and whether a box may show one without an <img> watched for it. */
	page->images_generation++;
	count = 0;
	whole = page->laying_out && !marking;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->arriving || images_on_way(image))
			continue;
		image->arriving = 2;
		count++;
		if (image->unwatched_use)
			whole = 1;

		/* An inline svg that draws it was drawn without it: the count has it drawn again (page_svg_references_mark). */
		if (image->svg_drawn) {
			page->document->svg_reference_generation++;
			page->svg_pictures_generation++;
			image->arriving = 3;
		}
	}

	/* The boxes of the elements watched for them; one that came for no watched element may be shown by any box. */
	if (!whole && count != 0) {
		for (index = 0; index < page->image_watches.count; index++) {
			watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
			image = images_find(page, watch->location, watch->mode, &watch->requester, watch->governed);
			if (image == NULL || image->arriving < 2)
				continue;

			/*
			 * A bitmap that changed its size may also be shown by an element whose watch is gone, so every box is made
			 * again then.  An element of a frame's document is not one whose box this page's layout is made of: its
			 * document alone is laid out again.
			 */
			document = watch->element->node.document;
			if (image->resized) {
				whole = 1;
				continue;
			}
			if (document != page->document) {
				image->arriving = 3;
				document->images_generation++;
				dom_note_change(&watch->element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
				continue;
			}
			image->arriving = 3;

			/* An SVG <image> redraws only its picture pixels through svg_reference_generation above. */
			if (dom_element_is(&watch->element->node, DOM_NS_SVG, DOM_TAG_IMAGE))
				continue;

			/*
			 * An <img> that decoded a picture is given it where its box stands when that moves no box
			 * (page_img_patchable); a failed image or any other element is laid out anew.
			 */
			if (dom_element_is(&watch->element->node, DOM_NS_HTML, DOM_TAG_IMG) && !image->failed)
				dom_changes_mark_paint(&watch->element->node);
			else
				dom_note_change(&watch->element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
		}
	}
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->arriving == 2)
			whole = 1;
		if (image->arriving >= 2) {
			image->arriving = 0;
			image->resized = 0;
		}
	}

	/* An image no watch told of (or none known to have come): every box that shows one is made again. */
	if (whole || count == 0) {
		page->images_whole_generation++;
		dom_note_change(&page->document->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}
}

/*
 * Finds the paint the page's style gives an inline svg (its element): black fill, no stroke when it has no style.
 * css is the engine of the page's own document; a frame's is made again and goes apart from the pictures, so the one
 * its window has now styles an svg of its document.
 */
static void
images_svg_paint(
	struct page *page,
	const struct dom_element *element,
	struct text_system *text,
	struct css_engine *css,
	const struct css_style *style,
	struct page_svg_paint *paint)
{
	memset(paint, 0, sizeof(*paint));
	paint->page = page;
	paint->color = 0xff000000U;
	paint->fill = 0xff000000U;
	paint->fill_kind = CSS_PAINT_COLOR;
	paint->stroke_kind = CSS_PAINT_NONE;
	paint->text = text;

	/* Its text draws with its document's web fonts, and its picture follows the number their picks hold under. */
	paint->font_scope = element->node.document->font_scope;
	paint->font_serial = text_select_serial(text);
	if (style != NULL) {
		/* The size in CSS pixels: the svg's user units, which its drawing scales by the zoom. */
		paint->font_size = style->font_size / (style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f);
		paint->font_weight = style->font_weight;
		paint->monospace = style->generic_family == CSS_FAMILY_MONOSPACE;
		paint->color = style->color;
		paint->fill = style->fill_color;
		paint->stroke = style->stroke_color;
		paint->fill_kind = style->fill_kind;
		paint->stroke_kind = style->stroke_kind;
		paint->style = style;

		/* One that left its document (a frame held for a view transition shows it still) has no engine, which would keep the styles it is asked for past the elements. */
		if (dom_is_connected(&element->node))
			paint->css = element->node.document == page->document ? css : bind_style_context_current(element->node.document->view);
	}
}

/*
 * Adds the svg element of each inline svg record of a document whose picture a
 * change of what ids name may draw otherwise (page_svg_references_mark): one
 * that names an id besides its own elements, or one that names its own, once
 * which element an id names may have changed.  The elements are only compared
 * with the document's nodes, never read.  Returns 0 or ENOMEM.
 */
int
page_images_svg_named(
	const struct page *page,
	const struct dom_document *document,
	struct wb_vector *elements)
{
	const struct page_image *image;
	const struct dom_node *node;
	size_t index;
	int error;

	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image *const *)wb_vector_at(&page->images, index);
		if (!image->inline_svg || image->mask != NULL || image->names == 0 || image->markup_document != document)
			continue;

		/* One that names its own elements alone, with no id come, gone or changed since it was looked at. */
		if (image->names == PAGE_SVG_NAMES_INSIDE && image->ids_generation == document->svg_ids_generation)
			continue;
		node = (const struct dom_node *)image->svg;
		error = wb_vector_push(elements, &node);
		if (error != 0)
			return error;
	}

	/* Succeeded: the elements are added. */
	return 0;
}

/*
 * Has the inline svgs with a <text> drawn again, as their text now shows: the
 * pixels of their pictures go (their sizes stay) and their drawings at other
 * sizes are stale, so that the next painting of the page draws them where it
 * asks for them.  Called when a web font's block period ended with text drawn
 * as nothing; the style and the markup are unchanged, so no layout draws them.
 */
void
page_images_fonts_shown(
	struct page *page)
{
	struct page_image *image;
	struct img_bitmap kept;
	size_t index;
	size_t variant;

	/* Goes over the page's pictures (a frame's svgs are among them). */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->inline_svg || !image->has_text)
			continue;

		/* Its own picture, at the same size with no pixels and a new serial (a frame that holds the old pixels keeps them). */
		if (image->bitmap.pixels != NULL) {
			kept = image->bitmap;
			kept.pixels = NULL;
			kept.hold = NULL;
			img_bitmap_release(&image->bitmap);
			image->bitmap = kept;
			img_bitmap_renew(&image->bitmap);
		}

		/* Its drawings at the sizes it was shown at. */
		for (variant = 0; variant < image->variant_count; variant++)
			image->variants[variant]->stale = 1;
	}
}

/*
 * Finds the box an inline svg's picture is shown in, its content's origin and
 * the paint and engine the picture is drawn with.  Tells whether the svg is
 * shown as a picture.
 */
static int
images_svg_shown(
	const struct layout_tree *tree,
	const struct dom_element *element,
	const struct layout_box **box_out,
	layout_unit *left,
	layout_unit *top,
	struct page_svg_paint *paint)
{
	const struct layout_box *box;
	struct page *page;
	struct page_image *image;
	struct css_engine *css;
	size_t index;

	/* Only a replaced box with a picture and a content box. */
	box = layout_box_of(tree, &element->node);
	if (box == NULL || !box->replaced || box->image == NULL || box->width <= 0 || box->height <= 0)
		return 0;
	if (!page_box_content_origin(tree, box, &element->node, left, top))
		return 0;

	/* The engine the picture was drawn with, else none. */
	page = tree->image_context;
	css = NULL;
	for (index = 0; page != NULL && index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (&image->bitmap == box->image && image->inline_svg) {
			css = image->svg_css;
			break;
		}
	}
	images_svg_paint(page, element, tree->text, css, box->style, paint);
	*box_out = box;

	/* Succeeded: the svg is shown. */
	return 1;
}

/*
 * Finds where an SVG element with no box of its own is: the rectangle, in the
 * layout of tree, that its nearest svg with a box puts it in, with that box and
 * the element's place in the picture.  Tells whether it has a place.
 */
int
page_svg_element_place(
	const struct layout_tree *tree,
	const struct dom_element *element,
	struct layout_rect *rect,
	const struct layout_box **svg_box,
	struct page_svg_place *place)
{
	const struct dom_node *up;
	const struct dom_element *holder;
	const struct layout_box *box;
	struct page_svg_paint paint;
	layout_unit left;
	layout_unit top;
	int shown;
	int placed;

	/* The nearest svg around the element that a box shows (an svg inside another has none). */
	holder = NULL;
	for (up = element->node.parent; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		holder = (const struct dom_element *)up;
		if (holder->ns != DOM_NS_SVG)
			return 0;
		if (holder->tag == DOM_TAG_SVG && layout_box_of(tree, up) != NULL)
			break;
		holder = NULL;
	}
	if (holder == NULL)
		return 0;

	/* Where the picture puts the element. */
	shown = images_svg_shown(tree, holder, &box, &left, &top, &paint);
	if (!shown)
		return 0;
	placed = page_svg_place(holder, &paint, (int)(layout_to_px(box->width) + 0.5f), (int)(layout_to_px(box->height) + 0.5f), element, place);
	if (!placed)
		return 0;

	/* The picture's pixels, from the content box's origin. */
	rect->x = left + layout_from_px(place->rect[0]);
	rect->y = top + layout_from_px(place->rect[1]);
	rect->width = layout_from_px(place->rect[2]);
	rect->height = layout_from_px(place->rect[3]);
	*svg_box = box;

	/* Succeeded: the element is in the svg's box. */
	return 1;
}

/*
 * Finds the svg of tree that draws an SVG element (the nearest svg at or around
 * it that a box shows) and works out the element's matrices and bounding box in
 * its picture (page_svg_geometry), with that svg's box and the origin of the
 * picture's pixels in the layout.  Tells whether it did.
 */
int
page_svg_element_geometry(
	const struct layout_tree *tree,
	const struct dom_element *element,
	const struct layout_box **svg_box,
	layout_unit *left,
	layout_unit *top,
	struct page_svg_place *place,
	struct bind_svg_chars *chars)
{
	const struct dom_node *up;
	const struct dom_element *holder;
	const struct layout_box *box;
	struct page_svg_paint paint;
	int shown;
	int known;

	/* The element itself when it is an svg a box shows, else the nearest svg around it that one shows. */
	holder = NULL;
	for (up = &element->node; up != NULL && up->type == DOM_ELEMENT; up = up->parent) {
		holder = (const struct dom_element *)up;
		if (holder->ns != DOM_NS_SVG)
			return 0;
		if (holder->tag == DOM_TAG_SVG && layout_box_of(tree, up) != NULL)
			break;
		holder = NULL;
	}
	if (holder == NULL)
		return 0;

	/* The element in the picture of the size the box shows. */
	shown = images_svg_shown(tree, holder, &box, left, top, &paint);
	if (!shown)
		return 0;
	known = page_svg_geometry(holder, &paint, (int)(layout_to_px(box->width) + 0.5f), (int)(layout_to_px(box->height) + 0.5f), element, place, chars);
	if (!known)
		return 0;
	*svg_box = box;

	/* Succeeded: the element is in the svg's picture. */
	return 1;
}

/*
 * Finds the point of an inline svg's picture under a point of a layout, when
 * the node hit there is an svg drawn as a picture: the point in the pixels of
 * the picture drawn at a width and height (the svg's content box size) with a
 * paint.  Returns 0 for any other node, and for a point on the svg's padding
 * or border.
 */
static int
images_svg_point(
	const struct layout_tree *tree,
	const struct dom_node *node,
	layout_unit x,
	layout_unit y,
	struct page_svg_paint *paint,
	int size[2],
	float point[2])
{
	const struct layout_box *box;
	const struct dom_element *element;
	layout_unit left;
	layout_unit top;
	int shown;
	int found;

	/* Only an svg element drawn as a replaced box's picture. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_SVG || element->tag != DOM_TAG_SVG)
		return 0;
	shown = images_svg_shown(tree, element, &box, &left, &top, paint);
	if (!shown)
		return 0;

	/* The point where the box is laid out, the scales it is painted in undone; none is under a box scaled to nothing. */
	found = layout_point_into(box, &x, &y);
	if (!found)
		return 0;

	/* Outside the content box the point is on no part of the picture. */
	if (x < left || y < top || x >= left + box->width || y >= top + box->height)
		return 0;
	point[0] = layout_to_px(x - left);
	point[1] = layout_to_px(y - top);
	size[0] = (int)(layout_to_px(box->width) + 0.5f);
	size[1] = (int)(layout_to_px(box->height) + 0.5f);

	/* Succeeded: the point is on the picture. */
	return 1;
}

/* Finds the foreignObject a node is in (not the node itself) and the outermost svg that draws it (*svg); NULL for a node that is in none (*svg stays). */
static struct dom_element *
images_foreign_around(
	struct dom_node *node,
	struct dom_node **svg)
{
	struct dom_element *element;
	struct dom_element *foreign;
	struct dom_node *shown;
	int named;

	/* The nearest foreignObject, then the last svg above it that is not in HTML. */
	foreign = NULL;
	shown = NULL;
	if (node != NULL)
		node = dom_flat_parent(node);
	for (; node != NULL; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;
		if (foreign == NULL) {
			if (element->ns != DOM_NS_SVG)
				continue;
			named = vm_string_equal_ascii(element->local_name, "foreignObject");
			if (named)
				foreign = element;
			continue;
		}
		if (element->ns != DOM_NS_SVG)
			break;
		if (element->tag == DOM_TAG_SVG)
			shown = node;
	}

	/* One that no svg shows is none. */
	if (shown == NULL)
		return NULL;
	*svg = shown;
	return foreign;
}

/*
 * Finds what a point of a layout hits inside an inline svg, when the node
 * hit there is one drawn as a picture: the SVG element drawn topmost at the
 * point (the picture is drawn at the svg's content box size), or the svg
 * itself where no shape is.  A node of the HTML in a foreignObject is hit
 * only where its svg shows it: not where a clip path around it cuts it off,
 * nor under a shape drawn after it, where the shape or the svg is hit.  Any
 * other node is returned as it is.
 */
struct dom_node *
page_hit_svg(
	const struct layout_tree *tree,
	struct dom_node *node,
	layout_unit x,
	layout_unit y)
{
	const struct dom_element *hit;
	struct dom_element *foreign;
	struct dom_node *around;
	struct dom_node *found;
	struct page_svg_paint paint;
	float point[2];
	int size[2];
	int inside;

	/* Each foreignObject the node is in, from the innermost: the outermost svg that shows something else there is the one that tells. */
	found = node;
	around = node;
	for (;;) {
		foreign = images_foreign_around(around, &around);
		if (foreign == NULL)
			break;
		inside = images_svg_point(tree, around, x, y, &paint, size, point);
		if (!inside)
			continue;

		/* It shows there: the ones further out are looked at. */
		hit = page_svg_hit((const struct dom_element *)around, foreign, &paint, size[0], size[1], point[0], point[1]);
		if (hit == foreign)
			continue;

		/* A shape of the svg, or the svg itself, is there instead. */
		found = around;
		if (hit != NULL)
			found = (struct dom_node *)&hit->node;
	}
	if (found != node)
		return found;

	/* The point in the picture; a node that is none, and a point on the svg's padding or border, keep the node. */
	inside = images_svg_point(tree, node, x, y, &paint, size, point);
	if (!inside)
		return node;

	/* The element drawn there, in a viewport of the box's size. */
	hit = page_svg_hit((const struct dom_element *)node, NULL, &paint, size[0], size[1], point[0], point[1]);
	if (hit == NULL)
		return node;
	return (struct dom_node *)&hit->node;
}

/*
 * Finds the boundary point of a document nearest a point of its layout, as
 * layout_position_at does, and inside an inline svg with texts the one in the
 * text nearest the point.  A root (an editing host) keeps an svg in it whole.
 */
int
page_tree_position_at(
	const struct layout_tree *tree,
	const struct dom_node *root,
	layout_unit x,
	layout_unit y,
	struct dom_node **node,
	size_t *offset)
{
	struct page_svg_paint paint;
	struct dom_node *hit;
	float point[2];
	int size[2];
	int found;

	/* In the texts of the svg the point is on. */
	if (root == NULL && tree->root != NULL) {
		hit = layout_hit_node(tree, x, y);
		found = images_svg_point(tree, hit, x, y, &paint, size, point);
		if (found)
			found = page_svg_text_near((const struct dom_element *)hit, &paint, size[0], size[1], point[0], point[1], node, offset);
		if (found)
			return 1;
	}

	/* Else among the layout's lines. */
	found = layout_position_at(tree, root, x, y, node, offset);
	return found;
}

/*
 * Finds the bitmap of an inline <svg> element, drawing it the first time (the
 * table keeps it under the element's address and the paint its style gives
 * it, so a change of color or of the paint is drawn again as another entry; a
 * change of the svg's markup, or of the style the page gives the elements
 * inside it (and the HTML inside a <foreignObject>), is drawn again into the
 * same entry, whose bitmap the layout points at).  NULL for one that could not be drawn.
 */
static const struct img_bitmap *
images_svg(
	struct page *page,
	struct css_engine *css,
	const struct dom_element *element,
	const struct css_style *style)
{
	struct page_image *image;
	const struct dom_document *document;
	struct page_svg_paint paint;
	struct img_bitmap drawn;
	char location[160];
	uint64_t digest;
	uint64_t digest_markup;
	uint64_t epoch;
	size_t index;
	uint32_t generation;
	int kept = 0;
	int has_text = 0;
	int names = 0;
	int styled;
	int referring;
	int pictures;
	int current;
	int error;

	/* The paint the page's style gives the svg. */
	images_svg_paint(page, element, &page->text, css, style, &paint);

	/* The layout under way is styled with the engine it was given, which may be one made apart from the frame's window. */
	if (style != NULL)
		paint.css = css;

	/* The key starts with a space, which no resolved URL does, so a URL lookup never finds an inline svg. */
	snprintf(location, sizeof(location), " svg:%p:%08x:%08x:%08x:%d:%d:%g:%d:%d:%g", (const void *)element, (unsigned)paint.color,
	    (unsigned)paint.fill, (unsigned)paint.stroke, paint.fill_kind, paint.stroke_kind, (double)paint.font_size, paint.font_weight,
	    paint.monospace, style != NULL ? (double)style->zoom_eff : 1.0);
	image = images_find(page, location, IMAGES_MODE_NONE, NULL, 0);
	document = element->node.document;

	/*
	 * Drawn before: the key has the paint; what the page's style gives the elements inside (0 when nothing) is compared
	 * as the markup is.  The one found last stands while no style the engine keeps for an SVG element and no svg's
	 * markup changed since (the epoch is read before the digest, so a change while it is worked out is worked out again).
	 */
	epoch = css != NULL ? css_engine_svg_epoch(css) : 0;
	if (image != NULL && css != NULL && image->style_css == css && image->style_epoch == epoch && image->style_document == document &&
	    image->style_generation == document->svg_markup_generation && image->style_fonts == paint.font_serial && !css_animation_is_off()) {
		digest = image->style_digest;
		names = image->names;
	} else {
		digest = page_svg_style_digest(element, &paint, &kept, &has_text, &names);
		if (image != NULL) {
			image->has_text = has_text;
			image->names = names;
			image->style_css = kept ? css : NULL;
			image->style_epoch = epoch;
			image->style_document = document;
			image->style_generation = document->svg_markup_generation;
			image->style_fonts = paint.font_serial;
		}
	}
	if (image != NULL && image->markup_document == document && image->markup_generation == document->svg_markup_generation)
		digest_markup = image->markup_digest;
	else
		digest_markup = page_svg_markup_digest(element);
	generation = document->svg_reference_generation;
	if (image != NULL)
		image->ids_generation = document->svg_ids_generation;

	/* A picture that came for an svg of a frame's document is counted in the page's (images_note_settled); both only grow. */
	if (document != page->document)
		generation += page->document->svg_reference_generation;
	if (image != NULL) {
		image->svg_css = css;
		image->epoch = page->images_epoch;
	}
	if (image != NULL && image->markup_digest == digest_markup) {
		image->markup_document = document;
		image->markup_generation = document->svg_markup_generation;
	}
	/*
	 * With an engine the digests tell whether the picture changed, with what it names by id folded in, but for pictures
	 * that came.  Without one nothing is folded: a picture that names anything is drawn again as the count moves.
	 */
	styled = paint.css != NULL && paint.style != NULL;
	if (!styled) {
		referring = page_svg_has_references(element);
		names = referring ? PAGE_SVG_NAMES_OUTSIDE | PAGE_SVG_NAMES_PICTURE : 0;
		if (image != NULL)
			image->names = names;
		if (image != NULL && !referring && image->markup_digest == digest_markup)
			image->reference_generation = generation;
	}
	current = 0;
	if (image != NULL && image->markup_digest == digest_markup && image->style_digest == digest) {
		pictures = (image->names & PAGE_SVG_NAMES_PICTURE) != 0 && image->pictures_generation != page->svg_pictures_generation;
		if (styled)
			current = !pictures;
		else
			current = image->reference_generation == generation;
	}
	if (current) {
		if (image->failed)
			return NULL;
		return &image->bitmap;
	}

	/* Its markup or style changed since: drawn again in place (a frame that holds the old pixels keeps them). */
	if (image != NULL) {
		image->markup_digest = digest_markup;
		image->markup_document = document;
		image->markup_generation = document->svg_markup_generation;
		image->style_digest = digest;
		image->reference_generation = generation;
		image->pictures_generation = page->svg_pictures_generation;
		error = page_svg_measure(element, &paint, &drawn);
		if (error != 0) {
			image->failed = 1;
			return NULL;
		}
		img_bitmap_release(&image->bitmap);
		image->bitmap = drawn;

		/* The picture at the same address shows otherwise: it takes a new serial, which a map-only repaint looks at. */
		img_bitmap_renew(&image->bitmap);
		image->failed = 0;
		image->blank = page_svg_draws_nothing(element);
		image->base_wait.pending = 0;

		/* The drawings at the sizes it was laid out at are each drawn again where one is asked for. */
		for (index = 0; index < image->variant_count; index++)
			image->variants[index]->stale = 1;
		return &image->bitmap;
	}

	/* A new entry, with its size only. */
	image = calloc(1, sizeof(*image));
	if (image == NULL)
		return NULL;
	image->location = strdup(location);
	if (image->location == NULL) {
		free(image);
		return NULL;
	}
	image->page = page;
	image->markup_digest = digest_markup;
	image->markup_document = document;
	image->markup_generation = document->svg_markup_generation;
	image->style_digest = digest;
	image->style_css = kept ? css : NULL;
	image->style_epoch = epoch;
	image->style_document = document;
	image->style_generation = document->svg_markup_generation;
	image->style_fonts = paint.font_serial;
	image->reference_generation = generation;
	image->pictures_generation = page->svg_pictures_generation;
	image->inline_svg = 1;
	image->svg = element;
	image->ids_generation = document->svg_ids_generation;
	image->names = names;
	image->has_text = has_text;
	image->svg_css = css;
	image->epoch = page->images_epoch;
	error = page_svg_measure(element, &paint, &image->bitmap);
	if (error != 0)
		image->failed = 1;
	image->blank = page_svg_draws_nothing(element);

	/* The entry goes into the table. */
	error = wb_vector_push(&page->images, &image);
	if (error != 0) {
		images_free(image);
		return NULL;
	}
	images_index_add(page, image);
	page->images_svg_count++;
	if (image->failed)
		return NULL;
	return &image->bitmap;
}

/*
 * Tells whether a URL names an element of a document itself (a fragment of the document's own URL), which names no
 * image.  A data: URL's '#' is of its content.
 */
static int
images_names_element(
	const struct dom_document *document,
	const struct vm_string *url)
{
	struct wb_buffer text;
	const char *start;
	const char *fragment;
	int fragmented;
	int local;
	int error;

	/* Only a URL with a fragment names an element; the others are not turned into text. */
	fragmented = layout_url_names_fragment(url);
	if (!fragmented)
		return 0;

	/* Turns the URL into text. */
	wb_buffer_init(&text);
	error = vm_string_to_utf8(url, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return 0;
	}
	start = wb_buffer_string(&text);

	/* Compares what is before the fragment with the document's own URL. */
	local = 0;
	fragment = strchr(start, '#');
	if (fragment != NULL && document != NULL)
		local = page_reference_local((struct dom_document *)document, start, (size_t)(fragment - start));
	wb_buffer_release(&text);

	/* Succeeded: whether the URL names an element of the document. */
	return local;
}

/*
 * Finds the record of the <mask> element a layer of a box's mask names, making it the first time for the element and the
 * layer's mode: a vector picture of no size, whose drawings are made at the sizes the box covers (page_image_variant).
 * NULL for a url() that names another document's element, or without memory.
 */
static const struct img_bitmap *
images_svg_mask(
	struct page *page,
	struct css_engine *css,
	const struct dom_element *element,
	const struct css_style *style,
	int mask_layer)
{
	struct css_mask_layer layer;
	struct page_image *image;
	char location[40];
	int local;
	int error;

	/* The layer of the style that names the element. */
	if (style == NULL)
		return NULL;
	css_mask_layer(style, mask_layer, &layer);

	/* Another document's element of the same id is not this one. */
	local = 0;
	if (layer.base.image != NULL)
		local = images_names_element(element->node.document, layer.base.image);
	if (!local)
		return NULL;

	/* The key starts with a space, which no resolved URL does, so a URL lookup never finds the record. */
	snprintf(location, sizeof(location), " mask:%p:%d", (const void *)element, layer.mode);
	image = images_find(page, location, IMAGES_MODE_NONE, NULL, 0);

	/* A new entry, of no size. */
	if (image == NULL) {
		image = calloc(1, sizeof(*image));
		if (image == NULL)
			return NULL;
		image->location = strdup(location);
		if (image->location == NULL) {
			free(image);
			return NULL;
		}
		image->page = page;
		image->inline_svg = 1;
		image->mask = element;
		image->mask_mode = layer.mode;
		image->bitmap.vector = 1;
		error = wb_vector_push(&page->images, &image);
		if (error != 0) {
			images_free(image);
			return NULL;
		}
		images_index_add(page, image);
		page->images_svg_count++;
	}

	/* The engine its drawings are styled by, and the layout it was looked up in (a sweep keeps it). */
	image->svg_css = css;
	image->epoch = page->images_epoch;

	/* Succeeded: the record's bitmap. */
	return &image->bitmap;
}

/*
 * Makes the drawings of a <mask> record stale when what they draw changed since.  An element an id names going in or out
 * or changing (the reference generation), or the engine's style of an SVG element (its svg epoch), has the mask looked
 * at again; its digest (styled for the box of owner and style), or a picture that came, tells whether it changed.
 */
static void
images_svg_mask_refresh(
	struct page *page,
	struct page_image *image,
	const struct dom_element *element,
	const struct dom_element *owner,
	const struct css_style *style)
{
	const struct dom_document *document;
	struct page_svg_paint paint;
	uint64_t epoch;
	uint64_t serial;
	uint64_t digest;
	uint32_t generation;
	size_t index;
	int fonts;
	int has_text;
	int names;
	int pictures;

	/* A frame's document is counted with the page's (both only grow), as an svg's picture is. */
	document = element->node.document;
	generation = document->svg_reference_generation;
	if (document != page->document)
		generation += page->document->svg_reference_generation;
	epoch = 0;
	if (image->svg_css != NULL)
		epoch = css_engine_svg_epoch(image->svg_css);

	/* A <text> of the element's draws with the fonts there are now (a web font that came gives another number). */
	serial = text_select_serial(&page->text);
	fonts = 0;
	if (image->has_text && serial != image->style_fonts)
		fonts = 1;

	/* Nothing changed: the drawings stand. */
	if (generation == image->reference_generation && epoch == image->style_epoch && !fonts)
		return;

	/* Looked at: what the mask draws and names now. */
	image->reference_generation = generation;
	image->style_epoch = epoch;
	image->style_fonts = serial;
	images_svg_paint(page, element, &page->text, image->svg_css, style, &paint);
	digest = page_svg_definition_digest(element, owner, &paint, &has_text, &names);
	pictures = (names & PAGE_SVG_NAMES_PICTURE) != 0 && image->pictures_generation != page->svg_pictures_generation;
	image->pictures_generation = page->svg_pictures_generation;

	/* The same drawing: they stand (without an engine nothing tells, and they are made again). */
	if (digest != 0 && digest == image->style_digest && !pictures)
		return;
	image->style_digest = digest;

	/* Each drawing is made again where one is asked for. */
	for (index = 0; index < image->variant_count; index++)
		image->variants[index]->stale = 1;
}

/*
 * Draws, or finds, the drawing of a <mask> record at a pixel size for a box (page_svg_mask).  NULL when it cannot be
 * drawn (the box then shows nothing).
 */
static const struct img_bitmap *
images_svg_mask_draw(
	struct page *page,
	struct page_image *image,
	const struct layout_box *box,
	int width,
	int height)
{
	struct page_image_variant **grown;
	struct page_image_variant *variant;
	struct page_image_variant *place;
	struct page_svg_mask_place covered;
	struct paint_mask_area area;
	struct page_svg_paint paint;
	struct img_bitmap drawn;
	const struct layout_box *owner;
	const struct dom_element *element;
	const struct dom_element *named;
	float place_in_box[4];
	float box_size[2];
	float zoom;
	size_t index;
	size_t current;
	int found;
	int apart_place;
	int apart_box;
	int has_text;
	int error;

	/* The box's element, or the nearest one's for a box that has none (a pseudo-element's). */
	owner = box;
	while (owner != NULL && !owner->node_element)
		owner = owner->parent;
	if (owner == NULL)
		return NULL;
	named = (const struct dom_element *)owner->node;

	/* The <mask> element the style names now, which is the record's unless the document changed. */
	element = images_svg_mask_names(image, named->node.document, box->style);
	if (element == NULL)
		return NULL;

	/* A drawing of no pixels, or one shown at none, is not made. */
	if (width < 1 || height < 1)
		return NULL;
	(void)page_svg_shown_size(&width, &height);
	if (width < 1 || height < 1)
		return NULL;

	/* The area the drawing covers, from the border box. */
	found = paint_mask_area(box, &area);
	if (!found)
		return NULL;
	place_in_box[0] = layout_to_px(area.x - area.box_x);
	place_in_box[1] = layout_to_px(area.y - area.box_y);
	place_in_box[2] = layout_to_px(area.width);
	place_in_box[3] = layout_to_px(area.height);
	box_size[0] = layout_to_px(area.box_width);
	box_size[1] = layout_to_px(area.box_height);

	/* The zoom the content's lengths are scaled by (1 when the style has none). */
	zoom = box->style->zoom_eff;
	if (zoom <= 0.0f)
		zoom = 1.0f;

	/* One drawn before, of the same place and size: again when what it draws changed since. */
	images_svg_mask_refresh(page, image, element, named, owner->style);
	place = NULL;
	for (index = 0; index < image->variant_count; index++) {
		variant = image->variants[index];
		if (variant->width != width || variant->height != height)
			continue;
		apart_place = memcmp(variant->mask_place, place_in_box, sizeof(place_in_box));
		apart_box = memcmp(variant->mask_box, box_size, sizeof(box_size));
		if (apart_place != 0 || apart_box != 0 || variant->mask_zoom != zoom)
			continue;
		if (!variant->stale) {
			variant->used = page->images_variant_clock;
			return &variant->bitmap;
		}
		place = variant;
	}

	/*
	 * Its place before it is drawn: the stale record of this size, else one no list asks for, else a new one while the
	 * drawings this list asks for are few (those of the list before, which may still be shown, are kept and not counted).
	 * Without one nothing is drawn.
	 */
	if (place == NULL)
		place = images_variant_spare(page, image);
	if (place == NULL) {
		current = 0;
		for (index = 0; index < image->variant_count; index++) {
			if (image->variants[index]->used == page->images_variant_clock)
				current++;
		}
		if (current >= IMAGES_COVERS || image->variant_count >= 2U * IMAGES_COVERS)
			return NULL;
	}

	/* Drawn now (not put off: a list that shows it is being made). */
	images_svg_paint(page, element, &page->text, image->svg_css, owner->style, &paint);
	covered.x = place_in_box[0];
	covered.y = place_in_box[1];
	covered.width = place_in_box[2];
	covered.height = place_in_box[3];
	covered.box_width = box_size[0];
	covered.box_height = box_size[1];
	covered.zoom = zoom;
	covered.owner = named;
	covered.mode = image->mask_mode;
	memset(&drawn, 0, sizeof(drawn));
	error = page_svg_mask(element, &drawn, &covered, width, height, &paint, &has_text);
	if (error != 0)
		return NULL;

	/* A <text> it drew with the fonts of now is drawn again when they change. */
	image->has_text = has_text;
	image->style_fonts = paint.font_serial;

	/* A new record when there is none to draw into. */
	if (place == NULL) {
		place = calloc(1, sizeof(*place));
		grown = NULL;
		if (place != NULL)
			grown = realloc(image->variants, (image->variant_count + 1U) * sizeof(*grown));
		if (grown == NULL) {
			free(place);
			img_bitmap_release(&drawn);
			return NULL;
		}
		image->variants = grown;
		image->variants[image->variant_count++] = place;
	}

	/* The drawing and what it was made of. */
	img_bitmap_release(&place->bitmap);
	place->bitmap = drawn;
	place->width = width;
	place->height = height;
	place->magnify = 1.0f;
	place->stale = 0;
	place->used = page->images_variant_clock;
	place->wait.pending = 0;
	memcpy(place->mask_place, place_in_box, sizeof(place_in_box));
	memcpy(place->mask_box, box_size, sizeof(box_size));
	place->mask_zoom = zoom;

	/* Succeeded: the drawing. */
	return &place->bitmap;
}

/*
 * Finds the <mask> element of a <mask> record among those the layers of a style name in the mode of the record; NULL when
 * none of them names it now.
 */
static const struct dom_element *
images_svg_mask_names(
	const struct page_image *image,
	struct dom_document *document,
	const struct css_style *style)
{
	struct css_mask_layer layer;
	const struct dom_element *element;
	int layers;
	int index;

	/* Each layer with a URL, in the record's mode. */
	layers = css_mask_layer_count(style);
	for (index = 0; index < layers; index++) {
		css_mask_layer(style, index, &layer);
		if (layer.base.image == NULL || layer.mode != image->mask_mode)
			continue;

		/* The element it names is the record's (only compared). */
		element = layout_mask_element(document, layer.base.image);
		if (element == image->mask)
			return element;
	}

	/* No layer names the element. */
	return NULL;
}

/* Finds a bitmap's slot among the marks: its own, or the empty one where it would be. */
static struct images_mark_slot *
images_mark_slot(
	const struct page_image_marks *marks,
	const struct img_bitmap *bitmap)
{
	size_t mask;
	size_t at;

	mask = marks->capacity - 1U;
	at = (size_t)(((uint64_t)(uintptr_t)bitmap * 0x9e3779b97f4a7c15ULL) >> 20) & mask;
	while (marks->slots[at].bitmap != NULL && marks->slots[at].bitmap != bitmap)
		at = (at + 1U) & mask;
	return &marks->slots[at];
}

/* Marks the inline svg picture a bitmap is of (or one of its drawings); any other bitmap is no picture of a sweep's. */
static void
images_mark(
	struct page_image_marks *marks,
	const struct img_bitmap *bitmap)
{
	struct images_mark_slot *slot;

	if (bitmap == NULL)
		return;
	slot = images_mark_slot(marks, bitmap);
	if (slot->image != NULL)
		slot->image->marked = 1;
	if (slot->shown != NULL)
		*slot->shown = 1;
}

/* Marks the pictures the page's trees, its display list and its iframes' documents point at. */
static void
images_mark_holders(
	struct page *page,
	struct page_image_marks *marks)
{
	if (page->laid_out)
		page_image_marks_tree(marks, &page->layout);
	if (page->previous_laid_out)
		page_image_marks_tree(marks, &page->previous_layout);
	/* A layout that was not gated has released the paint already; this guards other callers. */
	if (page->painted && !page->paint_taken)
		page_image_marks_list(marks, &page->paint);
	page_frames_mark_images(page, marks);
	page_child_tree_mark_images(page, marks);
}

/* Marks the pictures the boxes of a tree show, every box from its root down. */
void
page_image_marks_tree(
	struct page_image_marks *marks,
	const struct layout_tree *tree)
{
	const struct layout_box *box;
	const struct layout_box *child;
	int layers;
	int index;

	if (marks->failed || tree->root == NULL)
		return;
	wb_vector_clear(&marks->boxes);
	box = tree->root;
	if (wb_vector_push(&marks->boxes, &box) != 0) {
		marks->failed = 1;
		return;
	}
	while (marks->boxes.count != 0) {
		box = *(const struct layout_box **)wb_vector_at(&marks->boxes, marks->boxes.count - 1U);
		wb_vector_pop(&marks->boxes);
		images_mark(marks, box->image);
		images_mark(marks, box->mask);
		if (box->mask_layers != NULL) {
			layers = css_mask_layer_count(box->style);
			for (index = 1; index < layers; index++)
				images_mark(marks, box->mask_layers[index]);
		}
		for (child = box->first_child; child != NULL; child = child->next) {
			if (wb_vector_push(&marks->boxes, &child) != 0) {
				marks->failed = 1;
				return;
			}
		}
	}
}

/* Marks the pictures the items of a display list draw. */
void
page_image_marks_list(
	struct page_image_marks *marks,
	const struct paint_list *list)
{
	const struct paint_item *item;
	size_t index;

	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		images_mark(marks, item->image);
	}
}

/*
 * Frees the inline svg pictures nothing points at any more (their elements
 * left the document, or their paint changed), once there are twice as many
 * as the last sweep kept and more.  A picture stays while a box of a tree
 * the page keeps (its layout, the one before while a layout runs, the
 * trees of the documents its iframes were painted in, and the ones geometry
 * made of those documents, which a painting may take) shows it or one of
 * its drawings, while an item of the display list not taken yet or of an
 * iframe's painted document draws it, and when it was looked up in the
 * layout under way.  A scene holds its own records and pixels, so one being
 * drawn needs none of them; the page's thread renewing a scene reads the
 * records of its live items again (paint_scene_renew), which a tree of the
 * page points at (the renewal comes only while the layout the list was made
 * of stands).  Not while a work is lent, a list is built, a layout is
 * verified or an iframe's tree is held on a stack (frame_cache_busy): their
 * boxes and items are not all the page's yet (a later layout's sweep frees
 * what this one leaves).
 */
void
page_images_sweep(
	struct page *page)
{
	struct page_image_marks marks;
	struct images_mark_slot *slot;
	struct page_image *image;
	size_t count;
	size_t index;
	size_t variant;
	size_t kept;
	size_t svg;

	if (page->lending != 0 || page->painting != 0 || page->frame_cache_busy != 0 || page->gate_verifying || page->animations_syncing)
		return;
	if (page->images_svg_count <= page->images_svg_kept * 2U + IMAGES_SWEEP_SLACK)
		return;

	/* Each inline svg picture's bitmap and drawings, by address. */
	count = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->inline_svg)
			count += 1U + image->variant_count;
	}
	marks.capacity = 16U;
	while (marks.capacity < count * 2U)
		marks.capacity *= 2U;
	marks.slots = calloc(marks.capacity, sizeof(*marks.slots));
	if (marks.slots == NULL)
		return;
	wb_vector_init(&marks.boxes, sizeof(const struct layout_box *));
	marks.failed = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->inline_svg)
			continue;
		image->marked = 0;
		slot = images_mark_slot(&marks, &image->bitmap);
		slot->bitmap = &image->bitmap;
		slot->image = image;
		for (variant = 0; variant < image->variant_count; variant++) {
			slot = images_mark_slot(&marks, &image->variants[variant]->bitmap);
			slot->bitmap = &image->variants[variant]->bitmap;
			slot->image = image;
		}
	}

	/* What points at them. */
	images_mark_holders(page, &marks);
	wb_vector_release(&marks.boxes);
	free(marks.slots);
	if (marks.failed)
		return;

	/* The ones nothing points at go; the others keep their order (the index finds a location's first entry first). */
	kept = 0;
	svg = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->inline_svg && !image->marked && image->epoch != page->images_epoch) {
			images_free(image);
			continue;
		}
		if (image->inline_svg)
			svg++;
		*(struct page_image **)wb_vector_at(&page->images, kept) = image;
		kept++;
	}
	page->images.count = kept;
	page->images_svg_count = svg;
	page->images_svg_kept = svg;
	images_index_make(page);
}

/*
 * Tells which bitmaps of a list the page still draws (a box of a tree it keeps,
 * of the content a script reached in skipped parts, or an item of a display
 * list points at them): shown[i] is set to 1 for bitmaps[i] when one does,
 * and the caller gives shown cleared.  Returns 0, or ENOMEM when it cannot
 * tell.
 */
int
page_bitmaps_shown(
	struct page *page,
	const struct img_bitmap *const *bitmaps,
	int *shown,
	size_t count)
{
	struct page_image_marks marks;
	struct images_mark_slot *slot;
	size_t index;

	/* A table of the bitmaps asked for, at most half used. */
	marks.capacity = 16U;
	while (marks.capacity < count * 2U)
		marks.capacity *= 2U;
	marks.slots = calloc(marks.capacity, sizeof(*marks.slots));
	if (marks.slots == NULL)
		return ENOMEM;
	wb_vector_init(&marks.boxes, sizeof(const struct layout_box *));
	marks.failed = 0;
	for (index = 0; index < count; index++) {
		slot = images_mark_slot(&marks, bitmaps[index]);
		slot->bitmap = bitmaps[index];
		slot->shown = &shown[index];
	}

	/* What can draw one; the layout of skipped content has boxes with pictures too. */
	images_mark_holders(page, &marks);
	if (page->unskipped_on)
		page_image_marks_tree(&marks, &page->unskipped_tree);
	wb_vector_release(&marks.boxes);
	free(marks.slots);
	if (marks.failed)
		return ENOMEM;

	/* Succeeded: the drawn ones are told. */
	return 0;
}

/*
 * Takes a canvas's change (bind_host.canvas_changed; its context is the
 * page): a picture that came, went or changed size lays the canvas's box
 * out again (its image is another), one only drawn on paints it again.
 * A canvas of a document the page does not show, or one not in its
 * document (which has no box until it is put in, and that lays it out),
 * changes nothing; nor does a new picture lay out one of the page's own
 * document that had no box in the last layout (not displayed): a layout
 * that gives it one makes the box anew, which takes the picture it has
 * then.
 */
void
page_canvas_changed(
	void *context,
	struct dom_element *element,
	int resized)
{
	struct page *page;

	/* Only a document the page shows: its own, or that of one of its iframes. */
	page = page_of_document(context, element->node.document);
	if (!page_document_shown(page, element->node.document))
		return;

	/* Only a canvas in its document's tree. */
	if (!dom_is_connected(&element->node))
		return;

	/* A drawn-on picture is painted again. */
	if (!resized) {
		page->canvas_generation++;
		return;
	}

	/* A bitmap that came or changed size: the canvas's box is laid out again. */
	page->canvas_generation++;
	images_box_changed(page, element);
}

/*
 * Lays an element's box out again for another picture: that box alone when
 * it is of the page's own document (none, when the element had no box in the
 * last layout: a layout that gives it one makes the box anew, with the
 * picture it has then), its document's layout when it is of a frame's.
 */
static void
images_box_changed(
	struct page *page,
	struct dom_element *element)
{
	/* One of the page's own document: its box alone, when it had one. */
	if (element->node.document == page->document) {
		if (page->laid_out && !page->laying_out && !page->gate_verifying && page->painting == 0 && !page_node_has_box(page, &element->node))
			return;
		page->images_generation++;
		dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
		return;
	}

	/* One of a frame's document, whose boxes this page's layout is not made of: its document alone is laid out again. */
	page->images_generation++;
	element->node.document->images_generation++;
	dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
}

/*
 * Reports an <img>'s or an image button's state for the scripts
 * (bind_host.image; its context is the page), starting the load of its
 * source.  The first time (or with restart, after a script set its source)
 * the element is watched until its image is decoded or failed, for its load
 * or error event.  state may be NULL.
 */
int
page_image_host(
	void *context,
	struct dom_element *element,
	int restart,
	struct bind_image *state)
{
	struct page *page;
	struct page_image_watch *watch;
	const struct img_bitmap *before;
	struct page_image *image;
	struct wb_buffer location;
	struct wb_buffer href;
	size_t index;
	float density;
	uint64_t governed;
	int svg_image;
	int mode;
	int named;
	int responsive;
	int known;
	int found;
	int connected;
	int on_way;
	int shows;
	int error;

	/* Nothing is known of an element of a document the page does not show (its own, or that of one of its frames). */
	page = page_of_document(context, element->node.document);
	svg_image = 0;
	if (element->ns == DOM_NS_SVG && element->tag == DOM_TAG_IMAGE)
		svg_image = 1;
	if (state != NULL)
		memset(state, 0, sizeof(*state));
	if (!page_document_shown(page, element->node.document))
		return 0;

	/* A change of its source or loading mode that waits for the microtask checkpoint is taken up now. */
	if (element->image_update_queued) {
		element->image_update_queued = 0;
		restart = 1;
	}

	/* An image with loading=lazy that is far from the viewport is not fetched, nor watched, until it comes near. */
	if (!svg_image && images_lazy_waits(page, element, restart)) {
		/*
		 * One that loaded (or began to) before it waited, as an eager one or one made lazy after, waits from now as one
		 * not seen yet: what it waited for before is dropped, without its event.
		 */
		if (element->image_watched) {
			for (index = 0; index < page->image_watches.count; index++) {
				watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
				if (watch->element == element) {
					images_unwatch(page, watch);
					break;
				}
			}
			element->image_watched = 0;
		}
		if (state != NULL)
			state->state = BIND_IMAGE_LOADING;

		/* A rendering update looks at it, even when nothing else asks for one. */
		if (page->window != NULL && !page->window->rendering_active)
			(void)bind_rendering_request(page->window);
		return 0;
	}

	/* The source's location; an image without one has nothing to load. */
	wb_buffer_init(&location);
	density = 1.0f;
	responsive = 0;
	if (svg_image)
		error = images_svg_location(page, element, &location, &found);
	else
		error = images_select(page, element, NULL, NULL, &location, &density, &found, &responsive);
	if (error == 0 && responsive)
		page->images_responsive = 1;
	if (error == 0 && !found) {
		/* An image whose source attribute names nothing fails at once, and its error event fires. */
		named = 0;
		if (svg_image) {
			wb_buffer_init(&href);
			if (dom_attribute_ascii(element, "href") != NULL || page_svg_href(element, &href) != NULL)
				named = 1;
			wb_buffer_release(&href);
		} else if (dom_attribute_ascii(element, "src") != NULL || dom_attribute_ascii(element, "srcset") != NULL ||
		    (element->node.parent != NULL && dom_element_is(element->node.parent, DOM_NS_HTML, DOM_TAG_PICTURE))) {
			named = 1;
		}
		if (named && page->base != NULL) {
			if (restart || !element->image_watched)
				error = images_watch(page, element, IMAGES_NO_LOCATION, IMAGES_MODE_NONE, images_element_origin(page, element), images_element_governed(page, element));
			if (error == 0 && state != NULL)
				state->state = BIND_IMAGE_BROKEN;
		}

		/* A source update that leaves no candidate rebuilds the element's box. */
		if (error == 0 && !svg_image && restart && dom_is_connected(&element->node))
			images_box_changed(page, element);
		wb_buffer_release(&location);
		return error;
	}
	if (error != 0) {
		wb_buffer_release(&location);
		return error;
	}

	/* Its image, fetched when it is new (and judged by the policies of now when its source is taken up again). */
	mode = svg_image ? page_cors_mode(element) : images_mode(element);
	governed = images_element_governed(page, element);
	if (!restart)
		governed = images_kept_governed(page, element, wb_buffer_string(&location));
	known = images_find(page, wb_buffer_string(&location), mode, images_element_origin(page, element), governed) != NULL;
	error = images_fetch(page, wb_buffer_string(&location), mode, images_element_origin(page, element), bind_element_referrer_policy(element),
	    images_element_window(page, element), images_element_window(page, element), governed, images_initiator(element), &image);
	if (error == 0 && svg_image) {
		/* A frame's inline svg repaints via unwatched_use; the page's own repaints via svg_drawn. */
		if (element->node.document != page->document)
			image->unwatched_use = 1;
		if (!image->svg_drawn) {
			image->svg_drawn = 1;
			if (image->held != NULL)
				images_release(page, image, 0);
		}
	}
	if (error == 0 && (restart || !element->image_watched)) {
		error = images_watch(page, element, wb_buffer_string(&location), mode, images_element_origin(page, element), governed);
		/* A frame's element watched for a picture that is there already: the layout kept of its document may be without it. */
		if (error == 0 && element->node.document != page->document && !images_on_way(image) && dom_is_connected(&element->node)) {
			element->node.document->images_generation++;
			dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
		}
	}
	wb_buffer_release(&location);
	if (error != 0)
		return error;

	/*
	 * A new source whose state settled (loaded or failed), or started loading over an existing
	 * picture or broken box, lays its box out again.  In a frame's document, the document's own
	 * layout is marked so the frame rebuilds.
	 */
	connected = dom_is_connected(&element->node);
	if (!svg_image && restart && connected != 0) {
		on_way = images_on_way(image);
		if (image->failed) {
			/* Settled failures rebuild the box to show the broken placeholder or alt text. */
			images_box_changed(page, element);
		} else if (on_way != 0) {
			/* Pending reloads keep the picture shown before; a broken box is dropped while fetching. */
			shows = 0;
			before = NULL;
			images_shown_before(page, element, &before, &density);
			if (element->node.document == page->document)
				shows = page_node_shows(page, &element->node, before, before != NULL ? density : 1.0f);
			if (shows == 0)
				images_box_changed(page, element);
		} else {
			/* Already-decoded sources rebuild the box unless it already displays the same bitmap and density. */
			shows = 0;
			if (known != 0 && element->node.document == page->document)
				shows = page_node_shows(page, &element->node, &image->bitmap, density);
			if (shows == 0)
				images_box_changed(page, element);
		}
	}

	/* Succeeded: the state of the image. */
	if (state != NULL) {
		if (images_on_way(image)) {
			state->state = BIND_IMAGE_LOADING;
		} else if (image->failed) {
			state->state = BIND_IMAGE_BROKEN;
		} else {
			state->state = BIND_IMAGE_LOADED;
			/*
			 * The size in CSS pixels (the small addition keeps a density that is a rounded ratio from dropping a pixel).
			 * A vector image with only a viewBox ratio has no intrinsic dimensions, so default object sizing (300x150) applies.
			 */
			if (image->bitmap.vector && image->bitmap.view_ratio > 0.0f) {
				float ratio = image->bitmap.view_ratio;

				if (300.0f / ratio <= 150.0f) {
					state->width = 300;
					state->height = (int)floorf(300.0f / ratio + 0.5f);
				} else {
					state->width = (int)floorf(150.0f * ratio + 0.5f);
					state->height = 150;
				}
			} else {
				state->width = (int)floorf((float)img_natural_width(&image->bitmap) / density + 0.001f);
				state->height = (int)floorf((float)img_natural_height(&image->bitmap) / density + 0.001f);
			}
		}
	}
	return 0;
}

/*
 * Writes the URL an <img> chose from its srcset, sizes and picture (currentSrc;
 * bind_host.image_current, its context is the page); nothing for an element
 * with no source or of a document the page does not show.
 */
int
page_image_current(
	void *context,
	struct dom_element *element,
	struct wb_buffer *location)
{
	struct page *page;
	struct wb_buffer chosen;
	float density;
	int found;
	int error;

	page = page_of_document(context, element->node.document);
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG || !page_document_shown(page, element->node.document))
		return 0;
	wb_buffer_init(&chosen);
	error = images_select(page, element, NULL, NULL, &chosen, &density, &found, NULL);
	if (error == 0 && found)
		error = wb_buffer_append_string(location, wb_buffer_string(&chosen));
	wb_buffer_release(&chosen);
	return error;
}

/*
 * Notes the policies an <object>'s data is judged by: the ones its window has now, for the data its attribute names now.
 *
 * The first of its document's load and its picture's fetch to judge that data notes them, and they stay until the data
 * changes or the element leaves its document: a policy added later does not take back what was fetched before it.
 * Another element is left alone.
 */
void
page_object_note_policies(
	struct dom_element *element)
{
	struct bind_window *window;
	struct vm_string *data;
	int noted;

	/* Only an HTML <object>'s data or <embed>'s src that a window's policies can judge. */
	if (!images_is_object(element))
		return;
	window = element->node.document->view;
	data = dom_attribute_ascii(element, element->tag == DOM_TAG_OBJECT ? "data" : "src");
	if (window == NULL || data == NULL)
		return;

	/* Data already judged keeps the policies it was judged by. */
	noted = 0;
	if (element->object_data != NULL)
		noted = vm_string_equal(data, element->object_data);
	if (noted)
		return;
	element->object_data = data;
	dom_node_barrier(&element->node, data);
	element->object_policies = window->csp_count;
}

/* Advances in shadow-including tree order inside root, skipping subtrees without pending images. */
static struct dom_node *
images_pending_next(
	struct dom_node *walk,
	struct dom_node *root)
{
	struct dom_shadow_root *shadow;
	struct dom_node *child;

	/* A host's shadow root comes next when it holds a pending image, then the first marked child. */
	if (walk->type == DOM_ELEMENT && ((struct dom_element *)walk)->shadow_root != NULL) {
		child = ((struct dom_element *)walk)->shadow_root;
		if ((child->flags & DOM_NODE_IMAGE_PENDING) != 0U)
			return child;
	}
	for (child = walk->first_child; child != NULL; child = child->next) {
		if ((child->flags & DOM_NODE_IMAGE_PENDING) != 0U)
			return child;
	}

	/* Otherwise the next marked sibling of walk or of its nearest ancestor below root. */
	while (walk != NULL && walk != root) {
		for (child = walk->next; child != NULL; child = child->next) {
			if ((child->flags & DOM_NODE_IMAGE_PENDING) != 0U)
				return child;
		}
		if (walk->parent != NULL) {
			walk = walk->parent;
			continue;
		}
		shadow = dom_shadow_of(walk);
		if (shadow == NULL)
			return NULL;
		walk = &shadow->host->node;
		for (child = walk->first_child; child != NULL; child = child->next) {
			if ((child->flags & DOM_NODE_IMAGE_PENDING) != 0U)
				return child;
		}
	}
	return NULL;
}

/*
 * Adopts an already-fetched HTTP response body for an HTML <object> or <embed>
 * as a page image so the resource is not fetched a second time.  Raster bodies
 * are offloaded to the decode workers (or held with probed size when far from
 * the viewport).  Sets *shown to 1 when ready now, or *waiting to 1 when the
 * element is registered on page->image_watches for an in-flight load or decode.
 */
int
page_images_object_adopt(
	struct page *page,
	struct dom_element *element,
	const char *location,
	const struct net_response *response,
	int *shown,
	int *waiting)
{
	struct page_image *image;
	const struct bind_origin *requester;
	uint64_t governed;
	size_t start;
	size_t end;
	size_t near_bytes;
	int mode;
	int nosniff;
	int raster;
	int svg;
	int near;
	int error;

	*shown = 0;
	*waiting = 0;
	if (page == NULL || element == NULL || location == NULL || response == NULL || response->body.length == 0)
		return 0;
	nosniff = page_policy_nosniff((const char *)response->headers.data, response->headers.length);
	if (nosniff) {
		if (page_mime_essence(wb_buffer_string(&response->content_type), response->content_type.length, &start, &end) != 0 ||
		    end - start < 6U || strncasecmp(wb_buffer_string(&response->content_type) + start, "image/", 6U) != 0)
			return 0;
	}
	raster = img_sniff(response->body.data, response->body.length) != IMG_UNKNOWN;
	svg = !raster && response->content_type.length >= 13U &&
	    strncasecmp(wb_buffer_string(&response->content_type), "image/svg+xml", 13U) == 0;
	if (!raster && !svg)
		return 0;
	mode = images_mode(element);
	requester = images_element_origin(page, element);
	governed = images_kept_governed(page, element, location);
	image = images_find(page, location, mode, requester, governed);
	if (image == NULL) {
		image = calloc(1, sizeof(*image));
		if (image == NULL)
			return ENOMEM;
		image->location = strdup(location);
		if (image->location == NULL) {
			free(image);
			return ENOMEM;
		}
		image->page = page;
		image->mode = mode;
		image->governed = governed;
		image->requester = *requester;
		image->initiator = element->tag == DOM_TAG_EMBED ? "embed" : "object";
		image->arriving = 1;
		error = wb_vector_push(&page->images, &image);
		if (error != 0) {
			images_free(image);
			return error;
		}
		image->location_hash = images_index_hash(image->location, image->mode);
		images_index_add(page, image);
		images_origin_record(image, response->url.length != 0 ? wb_buffer_string(&response->url) : location,
		    response->origin_changes, response->origin_tainted, (const char *)response->headers.data, response->headers.length);
		if (raster) {
			near = 0;
			near_bytes = 0U;
			if (images_hold(image, response->body.data, response->body.length, &near, &near_bytes)) {
				images_note_settled(page, 0);
			} else if (images_job_queue(image, response->body.data, NULL, response->body.length, near, near_bytes) == 0) {
				page->images_decoding++;
				if (images_probe_size(image, response->body.data, response->body.length))
					images_note_settled(page, 0);
			} else {
				error = images_decode(page, image, response->body.data, response->body.length);
				if (error != 0)
					image->failed = 1;
				images_note_settled(page, 0);
				if (error == ENOMEM)
					return ENOMEM;
			}
		} else {
			error = images_decode(page, image, response->body.data, response->body.length);
			if (error != 0)
				image->failed = 1;
			images_note_settled(page, 0);
			if (error == ENOMEM)
				return ENOMEM;
		}
	}
	image->unwatched_use = 1;
	if (!image->failed && !images_on_way(image)) {
		page_images_object_unwatch(page, element);
		*shown = 1;
		page->images_generation++;
		dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	} else if (!image->failed && images_on_way(image)) {
		error = images_watch(page, element, location, mode, requester, governed);
		if (error != 0)
			return error;
		*waiting = 1;
		page->images_generation++;
		dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);
	}
	return 0;
}

/* Drops any pending image watch for an <object> or <embed> element. */
void
page_images_object_unwatch(
	struct page *page,
	struct dom_element *element)
{
	struct page_image_watch *watch;
	size_t index;

	if (page == NULL || element == NULL || !element->image_watched)
		return;
	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		if (watch->element == element) {
			images_unwatch(page, watch);
			break;
		}
	}
	element->image_watched = 0;
}

/*
 * Starts the load of each <img> in a subtree a script put into a document
 * the page shows, in shadow-including tree order, so that its load or error
 * event follows even when the image is taken out again before a layout.
 */
int
page_images_inserted(
	struct page *page,
	struct dom_node *node)
{
	struct dom_node *walk;
	struct dom_node *next;
	struct dom_node *restore;
	struct dom_shadow_root *shadow;
	int error;

	/* Skips subtrees that contain no pending images. */
	if ((node->flags & DOM_NODE_IMAGE_PENDING) == 0U)
		return 0;

	/*
	 * Each pending image not watched before, or with a change that waits (one in a document with no window was not taken up);
	 * one whose change the queued microtask takes up is left to it, so that what the script sets after counts.  The walk
	 * runs no script, so the subtree stays as it is.
	 */
	for (walk = node; walk != NULL; walk = next) {
		if ((dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG) || dom_element_is(walk, DOM_NS_SVG, DOM_TAG_IMAGE)) &&
		    !bind_image_update_waits((struct dom_element *)walk) &&
		    (!((struct dom_element *)walk)->image_watched || ((struct dom_element *)walk)->image_update_queued)) {
			error = page_image_host(page, (struct dom_element *)walk, 0, NULL);
			if (error != 0) {
				/* Restores pending marks from walk up to node so later walks still reach this image. */
				restore = walk;
				while (restore != NULL) {
					restore->flags |= DOM_NODE_IMAGE_PENDING;
					if (restore == node)
						break;
					if (restore->parent != NULL) {
						restore = restore->parent;
					} else {
						shadow = dom_shadow_of(restore);
						restore = shadow != NULL ? &shadow->host->node : NULL;
					}
				}
				return error;
			}
		}
		next = images_pending_next(walk, node);
		walk->flags &= ~DOM_NODE_IMAGE_PENDING;
	}

	/* Succeeded: the subtree's images are loaded or on their way. */
	return 0;
}

/*
 * Starts the load of an <img> the parser inserted into a document the page
 * shows (the parser's image hook; its context is the page), so that its load
 * or error event follows even when a script takes it out before a layout.
 */
int
page_image_parsed(
	void *context,
	struct dom_element *element)
{
	int error;

	/* Only running out of memory stops the parse; an image that cannot load fails on its own. */
	if (element->image_watched)
		return 0;
	error = page_image_host(context, element, 0, NULL);
	if (error == ENOMEM)
		return error;
	return 0;
}

/*
 * Fires the load or error event of each watched <img> whose image is
 * decoded or failed by now, in the order they were watched.
 */
int
page_images_checkpoint(
	struct page *page)
{
	struct page_image_watch *watch;
	struct page_image *image;
	struct dom_element *element;
	struct bind_window *window;
	struct vm_cell *root;
	struct vm_cover cover;
	vm_value kept_realm;
	const char *type;
	uint64_t object_epoch;
	size_t index;
	size_t mark;
	int canceled;
	int framed;
	int error;

	/* The images that came are decoded first, so that their events fire now; then the answers the PDF readers gave. */
	images_decode_arrived(page, 0);
	page_pdf_process(page);

	/* Each watched element whose image is done, taken off the list before its listeners run. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	index = 0;
	framed = 0;
	while (index < page->image_watches.count) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		image = images_find(page, watch->location, watch->mode, &watch->requester, watch->governed);
		if (image != NULL && images_on_way(image)) {
			index++;
			continue;
		}
		type = "load";
		if (image == NULL || image->failed)
			type = "error";

		/* The element stays alive while its listeners run. */
		element = watch->element;
		object_epoch = watch->object_epoch;
		root = &element->node.cell;
		error = vm_heap_add_root(page->heap, &root);
		if (error != 0)
			return vm_pin_return(page->heap, mark, error);
		images_unwatch(page, watch);
		error = 0;
		window = element->node.document->view;
		if (element->node.document != page->document)
			framed = 1;
		if (window != NULL && !window->detached &&
		    (!images_is_object(element) || (dom_is_connected(&element->node) && object_epoch == element->child_epoch))) {
			kept_realm = VM_VALUE_UNDEFINED;
			if (window->realm->managed)
				vm_keep(&kept_realm, window->realm);
			cover = vm_cover_task_begin(page->heap);
			error = bind_fire_event_covered(cover, window, &element->node, type, 0U, &canceled);
			vm_cover_task_end(page->heap, cover);
			kept_realm = VM_VALUE_UNDEFINED;
		}
		vm_heap_remove_root(page->heap, &root);
		if (error == ENOMEM)
			return vm_pin_return(page->heap, mark, error);
	}
	vm_pin_leave(page->heap, mark);

	/* A frame's document that waited for its images completes now (its load, then its element's). */
	if (framed) {
		error = page_frames_checkpoint(page);
		if (error != 0)
			return error;
	}

	/* A window load that waited for images fires when the last has come. */
	error = page_fire_load_resume(page);
	if (error != 0)
		return error;

	/* Succeeded: only images still on their way are watched. */
	return 0;
}

/* Tells whether any image of the document is still on its way. */
int
page_images_pending(
	const struct page *page)
{
	struct page_image **slot;
	size_t index;

	/* Any entry of the table whose request has not ended. */
	for (index = 0; index < page->images.count; index++) {
		slot = wb_vector_at((struct wb_vector *)&page->images, index);
		if (images_on_way(*slot))
			return 1;
	}
	return 0;
}

/*
 * Tells whether a picture of the document is still with the decode threads: its size may be known (and its load
 * event fired), but its pixels are not taken in yet.
 */
int
page_images_decoding(
	const struct page *page)
{
	/* Each picture with a job counts until its bitmap is taken in or its job is dropped. */
	return page->images_decoding != 0;
}

/*
 * Counts the <img> elements in the viewport by what became of their
 * pictures, for the lines of the times of the page's loading (page/watch.c).
 * Reports 1 with the counts, or 0 when they cannot be told: the page's list
 * of them is not the document's, or there is no memory or no layout.  The
 * page is laid out as it stands (the caller sees to it).
 */
int
page_images_look(
	struct page *page,
	struct page_watch *seen)
{
	struct bind_intersection *items;
	struct bind_margins margins;
	const struct page_image *image;
	const struct dom_element *element;
	double root[4];
	size_t index;
	int current;
	int given;
	int error;

	/* No list, or one of the document as it was. */
	current = images_list_current(page);
	if (!current)
		return 0;

	/* A document without any has none to wait for. */
	if (page->images_list.count == 0)
		return 1;

	/* Where each of them stands. */
	items = calloc(page->images_list.count, sizeof(*items));
	if (items == NULL)
		return 0;

	for (index = 0; index < page->images_list.count; index++)
		items[index].target = *(struct dom_node **)wb_vector_at(&page->images_list, index);
	memset(&margins, 0, sizeof(margins));
	given = 0;
	error = page_intersections(page, page->document, NULL, &margins, &margins, root, &given, items, page->images_list.count);
	if (error != 0) {
		free(items);
		return 0;
	}

	/* Each <img> that shows some of itself, by its picture. */
	for (index = 0; index < page->images_list.count; index++) {
		element = (const struct dom_element *)items[index].target;
		if (!items[index].found || items[index].rect[2] <= 0.0 || items[index].rect[3] <= 0.0)
			continue;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG)
			continue;
		seen->images++;
		if (!images_has_source(element)) {
			seen->blank++;
			continue;
		}
		image = images_of_element(page, element);
		if (image == NULL)
			seen->missing++;
		else if (image->failed || image->undecodable)
			seen->failed++;
		else if (images_on_way(image) || image->bitmap.pixels == NULL)
			seen->missing++;
	}

	/* Succeeded: the counts. */
	free(items);
	return 1;
}

/* Tells whether a watched <img> waits for an image still on its way. */
int
page_images_waiting(
	const struct page *page)
{
	struct page_image_watch *watch;
	struct page_image *image;
	size_t index;

	/* Any watched element whose image is fetched. */
	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		image = images_find(page, watch->location, watch->mode, &watch->requester, watch->governed);
		if (image != NULL && images_on_way(image))
			return 1;
	}
	return 0;
}

/*
 * Tells whether the checkpoint has a watched <img>'s event to fire now: its image failed, or came and has its size
 * (from its header, or decoded here at the checkpoint), or the decode threads are done with a picture of the page
 * (whose own event may then fire).  One whose job is still decoding and has no size is not ready: the decode thread
 * wakes the page's thread when it is done.
 */
int
page_images_ready(
	const struct page *page)
{
	struct page_image_watch *watch;
	struct page_image *image;
	size_t index;
	size_t done;
	int decoding;

	/* Any watched element whose image failed or came with its size; whether one waits for the decode threads. */
	decoding = 0;
	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		image = images_find(page, watch->location, watch->mode, &watch->requester, watch->governed);
		if (image == NULL)
			return 1;
		if (image->request != NULL)
			continue;
		if (image->job == NULL || image->sized)
			return 1;
		decoding = 1;
	}
	if (!decoding)
		return 0;

	/* A job of the page that is done and not taken in yet. */
	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return 1;
	done = page->images_done;
	wb_static_mutex_unlock(&images_jobs_lock);
	return done != 0;
}

/* Watches an <img> for the image of a location, in place of what it waited for before. */
static int
images_watch(
	struct page *page,
	struct dom_element *element,
	const char *location,
	int mode,
	const struct bind_origin *requester,
	uint64_t governed)
{
	struct page_image_watch *watch;
	char *copy;
	size_t index;
	int error;

	/* The location the event is for. */
	copy = strdup(location);
	if (copy == NULL)
		return ENOMEM;
	element->image_watched = 1;

	/* What it takes under no policy stays its own when one comes later. */
	element->image_ungoverned = 0;
	if (governed == 0)
		element->image_ungoverned = images_index_hash(location, mode);

	/* An element watched already waits for the new location instead. */
	for (index = 0; index < page->image_watches.count; index++) {
		watch = *(struct page_image_watch **)wb_vector_at(&page->image_watches, index);
		if (watch->element == element) {
			free(watch->location);
			watch->location = copy;
			watch->mode = mode;
			watch->requester = *requester;
			watch->governed = governed;
			watch->object_epoch = element->child_epoch;
			return 0;
		}
	}

	/* A new watch, which keeps the element alive. */
	watch = calloc(1, sizeof(*watch));
	if (watch == NULL) {
		free(copy);
		return ENOMEM;
	}
	watch->element = element;
	watch->location = copy;
	watch->mode = mode;
	watch->requester = *requester;
	watch->governed = governed;
	watch->object_epoch = element->child_epoch;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&watch->element);
	if (error == 0) {
		error = wb_vector_push(&page->image_watches, &watch);
		if (error != 0)
			vm_heap_remove_root(page->heap, (struct vm_cell **)&watch->element);
	}
	if (error != 0) {
		free(watch->location);
		free(watch);
		return error;
	}

	/* Succeeded: the element waits for its event. */
	return 0;
}

/* Ends a watch: off the list, its element given back to the heap. */
static void
images_unwatch(
	struct page *page,
	struct page_image_watch *watch)
{
	size_t index;

	/* Found by pointer, the later ones moved down in order. */
	for (index = 0; index < page->image_watches.count; index++) {
		if (*(struct page_image_watch **)wb_vector_at(&page->image_watches, index) == watch)
			break;
	}
	for (; index + 1 < page->image_watches.count; index++)
		*(struct page_image_watch **)wb_vector_at(&page->image_watches, index) =
			*(struct page_image_watch **)wb_vector_at(&page->image_watches, index + 1);
	if (index < page->image_watches.count)
		page->image_watches.count--;

	/* The element's root, the location and the watch. */
	vm_heap_remove_root(page->heap, (struct vm_cell **)&watch->element);
	free(watch->location);
	free(watch);
}

/*
 * Writes an origin's text ("scheme://host:port", as the URL interface
 * gives it) for a URL; *web says whether the URL is an http or https one.
 * A URL that has no origin to speak of (data:, file:) writes its scheme.
 */
static int
images_origin_text(
	const char *url,
	int *web,
	struct wb_buffer *origin)
{
	struct net_url parsed;
	int error;

	/* The URL, parsed. */
	*web = 0;

	/* A local file's path (how a local page and its files are named) is of the file: scheme. */
	if (wb_os_path_is_absolute(url))
		return wb_buffer_append_string(origin, "file");
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error != 0)
		return error;

	/* A web URL has an origin; any other, only its scheme. */
	*web = net_http_is_web(parsed.scheme);
	if (*web)
		error = net_url_component(&parsed, NET_URL_ORIGIN, origin);
	else
		error = wb_buffer_append_string(origin, parsed.scheme);
	net_url_release(&parsed);
	return error;
}

/*
 * Finds a header's value in the lines of a response's headers ("Name:
 * value", each ending in a line feed), the name matched without regard
 * to case and the value stripped of white space around it; NULL when the
 * response has no such header.
 */
static const char *
images_header_value(
	const char *headers,
	size_t length,
	const char *name,
	size_t *value_length)
{
	const char *line;
	const char *end;
	const char *value;
	size_t name_length;
	size_t index;
	size_t span;
	int same;

	/* Each line. */
	name_length = strlen(name);
	line = headers;
	while (line != NULL && (size_t)(line - headers) < length) {
		end = memchr(line, '\n', length - (size_t)(line - headers));
		span = end != NULL ? (size_t)(end - line) : length - (size_t)(line - headers);
		if (span > name_length && line[name_length] == ':') {
			same = 1;
			for (index = 0; index < name_length; index++) {
				if (tolower((unsigned char)line[index]) != tolower((unsigned char)name[index]))
					same = 0;
			}
			if (same) {
				value = line + name_length + 1U;
				span -= name_length + 1U;
				while (span > 0 && (*value == ' ' || *value == '\t')) {
					value++;
					span--;
				}
				while (span > 0 && (value[span - 1U] == ' ' || value[span - 1U] == '\t' || value[span - 1U] == '\r'))
					span--;
				*value_length = span;
				return value;
			}
		}
		line = end != NULL ? end + 1 : NULL;
	}
	return NULL;
}

/*
 * Notes where a picture came from (the URL it ended at after redirects;
 * each document that shows it decides by its own origin whether it is its
 * own) and, for one asked for with a CORS mode, what its response said of
 * letting the requester's origin read it: what a canvas needs to know whether
 * drawing the picture keeps the canvas's pixels readable.  A picture whose
 * URL cannot be kept is of another origin to every document.
 */
static void
images_origin_record(
	struct page_image *image,
	const char *final_url,
	int origin_changes,
	int origin_tainted,
	const char *headers,
	size_t headers_length)
{
	struct wb_buffer target;
	int target_web;

	/* Nothing is known until it is told. */
	free(image->final_url);
	image->final_url = strdup(final_url);
	image->origin_changes = origin_changes;
	image->origin_tainted = origin_tainted;
	image->cors_anonymous = 0;
	image->cors_credentials = 0;
	image->attachment = 0;
	images_frame_headers_record(image, headers, headers_length);
	if (headers != NULL && headers_length != 0)
		image->attachment = page_policy_attachment(headers, headers_length);

	/* Another origin's picture says in its response whether the requester's origin may read it. */
	if (image->mode == IMAGES_MODE_NONE || headers == NULL)
		return;
	wb_buffer_init(&target);
	target_web = 0;
	if (images_origin_text(final_url, &target_web, &target) == 0 && target_web) {
		image->cors_anonymous = page_cors_allows_origin(origin_tainted ? "null" : image->requester.text, headers, headers_length, 0);
		image->cors_credentials = page_cors_allows_origin(origin_tainted ? "null" : image->requester.text, headers, headers_length, 1);
	}
	wb_buffer_release(&target);
}

/* Retains the response headers when they carry Content-Security-Policy or X-Frame-Options. */
static void
images_frame_headers_record(
	struct page_image *image,
	const char *headers,
	size_t headers_length)
{
	const char *csp;
	const char *xfo;
	size_t value_length;

	/* Releases any headers stored for an earlier response. */
	free(image->frame_headers);
	image->frame_headers = NULL;
	image->frame_headers_length = 0;
	image->frame_headers_oom = 0;
	if (headers == NULL || headers_length == 0)
		return;

	/* Skips copying when the response carries neither framing header. */
	csp = images_header_value(headers, headers_length, "Content-Security-Policy", &value_length);
	xfo = images_header_value(headers, headers_length, "X-Frame-Options", &value_length);
	if (csp == NULL && xfo == NULL)
		return;

	/* Copies the response headers for later frame-policy evaluation on <object> SVG documents. */
	image->frame_headers = malloc(headers_length);
	if (image->frame_headers == NULL) {
		image->frame_headers_oom = 1;
		return;
	}
	memcpy(image->frame_headers, headers, headers_length);
	image->frame_headers_length = headers_length;
}

/*
 * Writes the serialization of the page's origin ("scheme://host:port" for a
 * web page, "null" for any other), as an Origin header carries it.
 */
int
page_origin_text(
	const struct page *page,
	struct wb_buffer *origin)
{
	/* A web page's origin; any other page's, and one its headers sandbox, is opaque ("null"). */
	return wb_buffer_append_string(origin, page->origin.text);
}

/*
 * Tells whether the headers of another origin's response ("Name: value"
 * lines, each ending in a line feed) let the page's origin read it: its
 * Access-Control-Allow-Origin is "*" or the page's origin, or, for a request
 * made with credentials, exactly the page's origin with
 * Access-Control-Allow-Credentials "true".
 */
int
page_cors_allows(
	const struct page *page,
	const char *headers,
	size_t length,
	int credentials)
{
	struct wb_buffer owner;
	int allowed;

	/* The page's origin, serialized. */
	wb_buffer_init(&owner);
	allowed = page_origin_text(page, &owner) == 0 &&
	    page_cors_allows_origin(wb_buffer_string(&owner), headers, length, credentials);
	wb_buffer_release(&owner);
	return allowed;
}

/*
 * The same for a request made from an origin (serialized: "null" for an
 * opaque one) other than the page's.
 */
int
page_cors_allows_origin(
	const char *origin,
	const char *headers,
	size_t length,
	int credentials)
{
	return net_cors_allows_origin(origin, headers, length, credentials);
}

/*
 * Tells whether a web URL is of an origin (serialized; "null", an opaque
 * one, owns none).
 */
int
page_origin_owns(
	const char *origin,
	const char *url)
{
	struct wb_buffer target;
	int web;
	int own;

	wb_buffer_init(&target);
	web = 0;
	own = images_origin_text(url, &web, &target) == 0 && web && strcmp(wb_buffer_string(&target), origin) == 0;
	wb_buffer_release(&target);
	return own;
}

/*
 * Tells whether a location is of the page's own origin: a data: or blob:
 * URL, a web URL of the page's web origin, or a local file when the page
 * is one (no web URL or file is the own of a page its headers sandbox to an
 * opaque origin).  What a canvas needs to know of a video it draws.
 */
int
page_url_own_origin(
	const struct page *page,
	const char *url)
{
	return bind_origin_owns_url(&page->origin, url);
}

/*
 * Tells whether a picture an element shows may be drawn on a canvas
 * without making the canvas unreadable: it is of the page's origin, or
 * the element asked for it with the crossorigin attribute and the server
 * allowed it.
 */
static int
images_clean(
	const struct page_image *image,
	const struct bind_origin *origin)
{
	/* The document's own picture. */
	if (image->final_url != NULL && bind_origin_owns_response(origin, image->final_url, image->origin_changes))
		return 1;

	/* Another's, read by the mode it was fetched with: credentials need a server that allows them. */
	if (image->mode == IMAGES_MODE_NONE)
		return 0;
	if (image->mode == IMAGES_MODE_CREDENTIALS)
		return image->cors_credentials;

	/* An anonymous fetch sent no cookies to another origin, so the server's leave is enough. */
	return image->cors_anonymous;
}

/*
 * Fails a picture asked for with a crossorigin attribute whose response
 * does not let the page's origin read it, as the load of any CORS request
 * fails, and says so in the console.
 */
static void
images_cors_check(
	struct page *page,
	struct page_image *image)
{
	struct wb_buffer message;
	struct wb_buffer origin;

	/* Only a request made with a CORS mode can fail on it. */
	if (image->mode == IMAGES_MODE_NONE || images_clean(image, &image->requester))
		return;
	image->failed = 1;

	/* The console's line. */
	if (page->window == NULL)
		return;
	wb_buffer_init(&origin);
	wb_buffer_init(&message);
	if (wb_buffer_append_string(&origin, image->requester.text) == 0 && wb_buffer_printf(&message, "Access to the image at %s from origin %s was blocked: the response does not allow it (Access-Control-Allow-Origin)",
	    image->location, wb_buffer_string(&origin)) == 0)
		bind_console(page->window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);
	wb_buffer_release(&origin);
}

/*
 * Tells whether an <img> waits to come near the viewport before it loads: loading=lazy (in any case), in the page's
 * own document (a frame's loads at once) with its window running scripts, not told to load yet, and not loading
 * already but for an update (a new source, or a change around it): one that loaded before without waiting waits
 * then too, while one that came near once loads at once.  An image with nothing to select from does not wait.
 */
static int
images_lazy_waits(
	const struct page *page,
	const struct dom_element *element,
	int update)
{
	static const char lazy[] = "lazy";
	const struct vm_string *value;
	const struct dom_node *root;
	size_t index;
	unsigned int unit;

	/* Only an <img> of the page's own document, until its first load or at an update. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG || element->image_lazy_released || (element->image_watched && !update))
		return 0;
	if (element->node.document != page->document || page->window == NULL || page->window->detached ||
	    (page->window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	/* loading=lazy without regard to case. */
	value = dom_attribute_ascii(element, "loading");
	if (value == NULL || value->length != sizeof(lazy) - 1U)
		return 0;
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit += 'a' - 'A';
		if (unit != (unsigned char)lazy[index])
			return 0;
	}

	/*
	 * One in a shadow tree is not found by the load pass (nor by the check), so it loads at once.  One in no document
	 * waits: it is looked at when it goes into one.
	 */
	for (root = &element->node; root->parent != NULL; root = root->parent)
		;
	if (root != &element->node.document->node && dom_shadow_host(root) != NULL)
		return 0;

	/* Something to load. */
	return images_has_source(element);
}

/* Tells whether an <img> has a source to choose from: a src or srcset attribute, or a <picture> it is in. */
static int
images_has_source(
	const struct dom_element *element)
{
	return dom_attribute_ascii(element, "src") != NULL || dom_attribute_ascii(element, "srcset") != NULL ||
	    (element->node.parent != NULL && dom_element_is(element->node.parent, DOM_NS_HTML, DOM_TAG_PICTURE));
}

/*
 * Starts the load of the waiting <img> elements that are within 1250 CSS pixels of the viewport (as the last layout
 * has them), once a layout is there to tell.
 */
void
page_images_lazy_check(
	struct page *page)
{
	struct bind_intersection *items;
	struct bind_intersection *item;
	struct dom_element *element;
	struct bind_margins margins;
	double root_rect[4];
	double zoom;
	size_t count;
	size_t index;
	int given;
	int seen;

	/* Nothing waits, or nothing is laid out to tell by. */
	if (page->images_lazy_pending == 0 || !page->laid_out || !images_list_current(page))
		return;

	/* The waiting images of the list. */
	items = calloc(page->images_list.count, sizeof(*items));
	if (items == NULL)
		return;
	count = 0;
	for (index = 0; index < page->images_list.count; index++) {
		element = *(struct dom_element **)wb_vector_at(&page->images_list, index);
		if (images_lazy_waits(page, element, 0))
			items[count++].target = &element->node;
	}

	/* How they meet the viewport grown by the margin on every side. */
	memset(&margins, 0, sizeof(margins));
	for (index = 0; index < 4U; index++)
		margins.value[index] = 1250.0;
	zoom = page->device_scale > 0.0 ? page->device_scale : 1.0;
	given = 0;
	if (count != 0 && page_intersections(page, page->document, NULL, &margins, &margins, root_rect, &given, items, count) != 0)
		count = 0;

	/* Each one near enough loads (the document is shown again when it arrives), those on the viewport asked for first. */
	for (index = 0; index < count * 2U; index++) {
		item = &items[index % count];
		if (!item->found || !item->intersects)
			continue;
		seen = item->target_rect[1] + item->target_rect[3] > 0.0 && item->target_rect[1] * zoom < (double)page->viewport_height;
		if (seen != (index < count))
			continue;
		element = (struct dom_element *)item->target;
		element->image_lazy_released = 1;
		if (page->images_lazy_pending != 0)
			page->images_lazy_pending--;
		if (page_image_host(page, element, 1, NULL) != 0)
			break;
	}
	free(items);

	/* What still waits. */
	page_publish_waiting(page);
}

/* Finds the table's image an <img>, or an <image> of an svg, shows, or NULL. */
static struct page_image *
images_of_element(
	struct page *page,
	const struct dom_element *element)
{
	struct wb_buffer location;
	struct page_image *image;
	float density;
	int mode;
	int found;
	int error;

	/* The source's location, and what the table has for it. */
	wb_buffer_init(&location);
	if (element->ns == DOM_NS_SVG) {
		mode = page_cors_mode(element);
		error = images_svg_location(page, element, &location, &found);
	} else {
		mode = images_mode(element);
		error = images_select(page, element, NULL, NULL, &location, &density, &found, NULL);
	}
	if (error != 0 || !found) {
		wb_buffer_release(&location);
		return NULL;
	}
	image = images_find(page, wb_buffer_string(&location), mode, images_element_origin(page, element), images_kept_governed(page, element, wb_buffer_string(&location)));
	wb_buffer_release(&location);
	return image;
}

/*
 * Gives a canvas the picture of an <img>, or of an <image> of an svg, to draw
 * (bind_host.element_bitmap; its context is the page), starting the load of its source when it has
 * not started.  NULL when the image is not loaded yet or has no source;
 * *flags says when it failed to load (BIND_PICTURE_BROKEN) and when it is
 * of another origin (BIND_PICTURE_TAINTED).  A moving picture gives its first frame, whichever the page shows.
 */
const struct img_bitmap *
page_element_bitmap(
	void *context,
	struct dom_element *element,
	unsigned *flags)
{
	struct page *page;
	struct page_image *image;
	const struct img_bitmap *picture;
	struct bind_image state;
	int error;

	/* A <video> gives the frame its element holds. */
	page = page_of_document(context, element->node.document);
	*flags = 0;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_VIDEO)
		return page_media_picture(page, element, flags);

	/* Only an <img> or an <image> of a document the page shows has a picture here. */
	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IMG) && !dom_element_is(&element->node, DOM_NS_SVG, DOM_TAG_IMAGE))
		return NULL;
	error = page_image_host(page, element, 0, &state);
	if (error != 0)
		return NULL;

	/* Not there yet, or never to be. */
	if (state.state == BIND_IMAGE_BROKEN) {
		*flags |= BIND_PICTURE_BROKEN;
		return NULL;
	}
	if (state.state != BIND_IMAGE_LOADED)
		return NULL;

	/* The decoded picture, and where it came from. */
	image = images_of_element(page, element);
	if (image == NULL || image->failed || images_on_way(image))
		return NULL;

	/* A picture whose size is known and whose pixels are still being decoded is waited for: the script reads them. */
	images_wait_pixels(page, image);
	if (image->failed || image->undecodable)
		return NULL;
	if (!images_clean(image, images_element_origin(page, element)))
		*flags |= BIND_PICTURE_TAINTED;

	/* The picture a script reads of it. */
	picture = images_script_picture(image);
	return picture;
}

/*
 * Draws an <img>'s vector picture at exactly a size in pixels into a new
 * bitmap that the caller releases (bind_host.element_vector_draw; its
 * context is the page).  Returns 0, ENOTSUP when the element has no vector
 * picture to draw, or an errno value.
 */
int
page_element_vector_draw(
	void *context,
	struct dom_element *element,
	int width,
	int height,
	struct img_bitmap *drawn)
{
	struct page *page;
	struct page_image *image;
	int error;

	/* The picture the element shows, as page_element_bitmap finds it. */
	page = page_of_document(context, element->node.document);
	image = images_of_element(page, element);
	if (image == NULL)
		return ENOTSUP;

	/* Only a picture kept as its vector markup is drawn again. */
	if (image->failed || !image->bitmap.vector)
		return ENOTSUP;
	if (image->markup == NULL)
		return ENOTSUP;

	/* Draws the markup at the size. */
	error = page_svg_decode_exact(page, image->markup, image->markup_length, drawn, width, height);
	if (error != 0)
		return error;

	/* Succeeded: the drawing is the caller's. */
	return 0;
}

/* The most numbers of an area's coords the hit test reads (a polygon's points two by two). */
#define IMAGES_MAP_COORDS	512

/* The shapes of an image map's area. */
enum images_shape {
	IMAGES_SHAPE_RECT,
	IMAGES_SHAPE_CIRCLE,
	IMAGES_SHAPE_POLY,
	IMAGES_SHAPE_DEFAULT
};

/* Tells whether a string is an ASCII word in any case (the word is in lower case). */
static int
images_equal_folded(
	const struct vm_string *string,
	const char *ascii)
{
	uint16_t unit;
	size_t length;
	size_t index;

	length = strlen(ascii);
	if (string->length != length)
		return 0;
	for (index = 0; index < length; index++) {
		unit = vm_string_at(string, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (unsigned char)ascii[index])
			return 0;
	}
	return 1;
}

/* Tells whether a string's characters from start are those of another string as a whole. */
static int
images_equal_from(
	const struct vm_string *string,
	size_t start,
	const struct vm_string *other)
{
	size_t index;

	if (other == NULL || string->length - start != other->length)
		return 0;
	for (index = 0; index < other->length; index++) {
		if (vm_string_at(string, start + index) != vm_string_at(other, index))
			return 0;
	}
	return 1;
}

/*
 * Finds the map an img's usemap names (a hash-name reference: what follows the first "#"), the first map element in
 * tree order of the img's tree whose id or name is that name exactly.  NULL for none.
 */
static const struct dom_element *
images_map_of(
	const struct dom_element *image)
{
	const struct vm_string *usemap;
	const struct dom_element *element;
	const struct dom_node *root;
	const struct dom_node *walk;
	size_t start;

	usemap = dom_attribute_ascii(image, "usemap");
	if (usemap == NULL)
		return NULL;
	for (start = 0; start < usemap->length && vm_string_at(usemap, start) != '#'; start++)
		;
	if (start == usemap->length)
		return NULL;
	start++;
	if (start == usemap->length)
		return NULL;
	for (root = &image->node; root->parent != NULL; root = root->parent)
		;
	for (walk = bind_following(root, root); walk != NULL; walk = bind_following(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_MAP)
			continue;
		if (images_equal_from(usemap, start, dom_attribute_ascii(element, "id")) ||
		    images_equal_from(usemap, start, dom_attribute_ascii(element, "name")))
			return element;
	}
	return NULL;
}

/*
 * Finds the img an area is drawn with: the first img in tree order of the area's tree whose usemap names the map the
 * area is in (its nearest map ancestor), as Chromium does.  NULL for none (the area is then not drawn).
 */
const struct dom_element *
page_area_image(
	const struct dom_element *area)
{
	const struct dom_element *element;
	const struct dom_element *map;
	const struct dom_node *root;
	const struct dom_node *walk;

	/* The nearest map ancestor. */
	map = NULL;
	for (walk = area->node.parent; walk != NULL && map == NULL; walk = walk->parent) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)walk;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_MAP)
			map = element;
	}
	if (map == NULL)
		return NULL;

	/* The first img of the tree that uses that map. */
	for (root = &map->node; root->parent != NULL; root = root->parent)
		;
	for (walk = bind_following(root, root); walk != NULL; walk = bind_following(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG)
			continue;
		if (images_map_of(element) == map)
			return element;
	}
	return NULL;
}

/*
 * Reads an area's coords as a list of numbers: tokens between ASCII whitespace, commas and semicolons, each the number
 * its start makes (an optional sign, digits, a fraction), or 0 when it starts with none.  Returns how many were read.
 */
static size_t
images_map_coords(
	const struct vm_string *coords,
	double *numbers,
	size_t room)
{
	size_t count;
	size_t index;
	uint16_t unit;
	double value;
	double scale;
	int negative;
	int digits;

	count = 0;
	index = 0;
	while (coords != NULL && index < coords->length && count < room) {
		unit = vm_string_at(coords, index);
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r' || unit == ',' || unit == ';') {
			index++;
			continue;
		}
		negative = 0;
		if (unit == '-' || unit == '+') {
			negative = unit == '-';
			index++;
		}
		value = 0.0;
		digits = 0;
		while (index < coords->length && (unit = vm_string_at(coords, index)) >= '0' && unit <= '9') {
			value = value * 10.0 + (double)(unit - '0');
			digits = 1;
			index++;
		}
		if (index < coords->length && vm_string_at(coords, index) == '.') {
			index++;
			scale = 0.1;
			while (index < coords->length && (unit = vm_string_at(coords, index)) >= '0' && unit <= '9') {
				value += scale * (double)(unit - '0');
				scale /= 10.0;
				digits = 1;
				index++;
			}
		}
		numbers[count++] = digits && negative ? -value : (digits ? value : 0.0);
		while (index < coords->length) {
			unit = vm_string_at(coords, index);
			if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r' || unit == ',' || unit == ';')
				break;
			index++;
		}
	}
	return count;
}

/* Tells whether a point (CSS pixels from the img's border box) is in an area's shape; *shape gets the shape. */
static int
images_area_holds(
	const struct dom_element *area,
	double x,
	double y,
	enum images_shape *shape)
{
	const struct vm_string *value;
	double numbers[IMAGES_MAP_COORDS];
	double left;
	double right;
	double top;
	double bottom;
	double dx;
	double dy;
	size_t count;
	size_t index;
	size_t last;
	int inside;

	*shape = IMAGES_SHAPE_RECT;
	value = dom_attribute_ascii(area, "shape");
	if (value != NULL) {
		if (images_equal_folded(value, "default"))
			*shape = IMAGES_SHAPE_DEFAULT;
		else if (images_equal_folded(value, "circle") || images_equal_folded(value, "circ"))
			*shape = IMAGES_SHAPE_CIRCLE;
		else if (images_equal_folded(value, "poly") || images_equal_folded(value, "polygon"))
			*shape = IMAGES_SHAPE_POLY;
	}
	if (*shape == IMAGES_SHAPE_DEFAULT)
		return 1;
	count = images_map_coords(dom_attribute_ascii(area, "coords"), numbers, IMAGES_MAP_COORDS);
	switch (*shape) {
	case IMAGES_SHAPE_CIRCLE:
		if (count < 3 || numbers[2] <= 0.0)
			return 0;
		dx = x - numbers[0];
		dy = y - numbers[1];
		return dx * dx + dy * dy <= numbers[2] * numbers[2];
	case IMAGES_SHAPE_POLY:
		count &= ~(size_t)1;
		if (count < 6)
			return 0;
		inside = 0;
		last = count - 2;
		for (index = 0; index < count; last = index, index += 2) {
			/* A point on an edge is in the polygon. */
			dx = numbers[index] - numbers[last];
			dy = numbers[index + 1] - numbers[last + 1];
			if (dx * (y - numbers[last + 1]) == dy * (x - numbers[last]) &&
			    x >= (numbers[last] < numbers[index] ? numbers[last] : numbers[index]) &&
			    x <= (numbers[last] < numbers[index] ? numbers[index] : numbers[last]) &&
			    y >= (numbers[last + 1] < numbers[index + 1] ? numbers[last + 1] : numbers[index + 1]) &&
			    y <= (numbers[last + 1] < numbers[index + 1] ? numbers[index + 1] : numbers[last + 1]))
				return 1;
			if ((numbers[index + 1] > y) != (numbers[last + 1] > y) &&
			    x < (numbers[last] - numbers[index]) * (y - numbers[index + 1]) / (numbers[last + 1] - numbers[index + 1]) + numbers[index])
				inside = !inside;
		}
		return inside;
	default:
		if (count < 4)
			return 0;
		left = numbers[0] < numbers[2] ? numbers[0] : numbers[2];
		right = numbers[0] < numbers[2] ? numbers[2] : numbers[0];
		top = numbers[1] < numbers[3] ? numbers[1] : numbers[3];
		bottom = numbers[1] < numbers[3] ? numbers[3] : numbers[1];
		return x >= left && x <= right && y >= top && y <= bottom;
	}
}

/*
 * Finds what a point of a layout hits on an img with an image map: the first area of the map in tree order whose
 * shape holds the point (in CSS pixels from the top left of the img's border box), or else the map's first default
 * area when no shaped area holds it.  The img itself where it has no map; any other node is returned as it is.
 */
struct dom_node *
page_hit_image_map(
	const struct layout_tree *tree,
	struct dom_node *node,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *box;
	const struct dom_element *element;
	const struct dom_element *map;
	const struct dom_element *area;
	const struct dom_element *fallback;
	const struct dom_node *walk;
	enum images_shape shape;
	layout_unit left;
	layout_unit top;
	double map_x;
	double map_y;
	int inside;

	if (node == NULL || node->type != DOM_ELEMENT)
		return node;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG)
		return node;
	map = images_map_of(element);
	if (map == NULL)
		return node;
	box = layout_box_of(tree, node);
	if (box == NULL || !box->replaced || box->width <= 0 || box->height <= 0)
		return node;
	if (!page_box_content_origin(tree, box, node, &left, &top))
		return node;
	if (!layout_point_into(box, &x, &y))
		return node;

	/* The coordinates count from the border box, which starts before the padding and the border. */
	left -= box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top -= box->border[CSS_TOP] + box->padding[CSS_TOP];
	map_x = (double)layout_to_px(x - left);
	map_y = (double)layout_to_px(y - top);

	fallback = NULL;
	for (walk = bind_following(&map->node, &map->node); walk != NULL; walk = bind_following(walk, &map->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		area = (const struct dom_element *)walk;
		if (area->ns != DOM_NS_HTML || area->tag != DOM_TAG_AREA)
			continue;
		inside = images_area_holds(area, map_x, map_y, &shape);
		if (shape == IMAGES_SHAPE_DEFAULT) {
			if (fallback == NULL)
				fallback = area;
			continue;
		}
		if (inside)
			return (struct dom_node *)&area->node;
	}
	if (fallback != NULL)
		return (struct dom_node *)&fallback->node;
	return node;
}

/*
 * Reads how many decode threads there may be (once, under the queue's lock): the processors the process may use, one left to the
 * page's thread (BROWSER_DECODE_WORKERS, from 1 to IMAGES_WORKERS_MOST, sets it for a test).  The lock is held.
 */
static void
images_limit_make(void)
{
	const char *setting;
	unsigned long value;
	unsigned processors;

	if (images_limit_known)
		return;

	/* The threads' number, fixed by the processors the process may use: one is left to the page's thread, and one thread there is even on a single processor (the page's thread does not decode). */
	processors = 0U;
	if (wb_os_processor_usable(&processors) != 0)
		processors = 0U;
	images_limit = processors >= 2U ? processors - 1U : 1U;
	setting = getenv("BROWSER_DECODE_WORKERS");
	if (setting != NULL) {
		value = strtoul(setting, NULL, 10);
		if (value >= 1UL && value <= (unsigned long)IMAGES_WORKERS_MOST)
			images_limit = (unsigned)value;
	}
	images_limit_known = 1;
}

/* Gives the number of decode threads there may be (a failure to lock gives 1). */
static unsigned
images_limit_get(void)
{
	unsigned limit;

	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return 1U;
	images_limit_make();
	limit = images_limit;
	wb_static_mutex_unlock(&images_jobs_lock);
	return limit;
}

/*
 * Hands a raster picture's bytes to the decode threads, queued: a thread is started when the waiting ones are fewer
 * than the jobs no thread took, this one counted, and fewer than the limit run (the threads that ended are joined
 * first).  With own, those bytes (allocated by
 * malloc) are the job's, otherwise it has a copy of the ones given.  A job of a picture on the screen goes before the
 * jobs of the near ones (near; near_bytes is the pixels it will have), which wait in the order they were queued.
 * Returns 0, ENOMEM, ENOTSUP when the process uses no decode thread, or what starting the first thread reported (the
 * caller then decodes the picture itself; nothing was copied but on ENOMEM, and the bytes given as own stay its).
 */
static int
images_job_queue(
	struct page_image *image,
	const unsigned char *copy,
	unsigned char *own,
	size_t length,
	int near,
	size_t near_bytes)
{
	struct images_job *job;
	int error;

	/* The queue's lock (none before the program gave its threads). */
	error = wb_static_mutex_lock(&images_jobs_lock);
	if (error != 0)
		return error;

	/* The queue's wakes, and a thread more when it is called for, before the bytes are copied: a failure leaves nothing copied. */
	error = images_worker_ready();
	wb_static_mutex_unlock(&images_jobs_lock);
	if (error != 0)
		return error;

	/* The job, with the bytes (its own copy of them unless they are given). */
	job = calloc(1, sizeof(*job));
	if (job == NULL)
		return ENOMEM;
	if (own != NULL)
		job->bytes = own;
	else {
		job->bytes = malloc(length);
		if (job->bytes == NULL) {
			free(job);
			return ENOMEM;
		}
		memcpy(job->bytes, copy, length);
	}
	job->length = length;
	job->frame = image->again_frame;
	job->stage = IMAGES_JOB_QUEUED;
	job->page = image->page;
	job->near = near;
	job->near_bytes = near ? near_bytes : 0U;

	/* The page's thread is woken when it is done, unless the page settles (it waits for the job then). */
	job->wakes = image->page->settling == 0;

	/* Queued (the lock was made above), and counted for the page under the same lock. */
	(void)wb_static_mutex_lock(&images_jobs_lock);

	images_job_link(job);
	job->page->images_running++;

	wb_static_mutex_unlock(&images_jobs_lock);

	/* Succeeded: the picture decodes. */
	image->job = job;
	if (near) {
		image->page->images_near_running++;
		image->page->images_near_bytes += job->near_bytes;
	}
	return 0;
}

/*
 * Makes the queue ready for one more job: how many threads may run, the wakes, and a thread more when every waiting
 * one has a queued job to take (a thread woken counts as waiting until it runs).  The queue's lock is held.  Returns
 * 0, what making a wake reported, or what starting the first thread reported.
 */
static int
images_worker_ready(void)
{
	struct images_thread *slot;
	int error;

	/* The number of threads and the wakes, made the first time. */
	images_limit_make();
	error = 0;
	if (images_jobs_wake.handle == NULL)
		error = wb_cond_init(&images_jobs_wake);
	if (error == 0 && images_jobs_done.handle == NULL)
		error = wb_cond_init(&images_jobs_done);
	if (error != 0)
		return error;

	/* Enough threads wait, or as many run as may. */
	if (images_idle > images_jobs_queued || images_workers >= images_limit)
		return 0;

	/* The ended ones give their slots and stacks back first; without a free slot there are threads enough. */
	images_threads_join();
	slot = images_threads_free();
	if (slot == NULL)
		return 0;

	/* The thread, in its slot (which it reads only under the lock held here); a failure matters only while none runs. */
	error = wb_thread_start("browser-decode", 0, images_worker, slot, &slot->thread);
	if (error != 0) {
		if (images_workers != 0U)
			return 0;
		return error;
	}
	slot->state = IMAGES_THREAD_RUNS;
	images_workers++;

	/* Succeeded: a thread takes the job. */
	return 0;
}

/*
 * Puts a job in the decode threads' queue, last, or before the first of the near ones when it is not near, and wakes
 * a waiting thread.  The queue's lock is held.
 */
static void
images_job_link(
	struct images_job *job)
{
	struct images_job *walk;
	struct images_job *after;

	/* The job it follows: the last one, or the last of those that are not near. */
	after = images_jobs_last;
	if (!job->near) {
		after = NULL;
		for (walk = images_jobs_first; walk != NULL && !walk->near; walk = walk->next)
			after = walk;
	}

	/* The job before and after it. */
	job->previous = after;
	if (after != NULL)
		job->next = after->next;
	else
		job->next = images_jobs_first;

	/* Their links to it. */
	if (job->next != NULL)
		job->next->previous = job;
	else
		images_jobs_last = job;
	if (after != NULL)
		after->next = job;
	else
		images_jobs_first = job;

	/* Counted, and a thread woken for it. */
	images_jobs_queued++;
	wb_cond_signal(&images_jobs_wake);
}

/* Takes a job out of the decode threads' queue (under its lock). */
static void
images_queue_remove(
	struct images_job *job)
{
	if (job->previous != NULL)
		job->previous->next = job->next;
	else
		images_jobs_first = job->next;
	if (job->next != NULL)
		job->next->previous = job->previous;
	else
		images_jobs_last = job->previous;
	job->next = NULL;
	job->previous = NULL;
	images_jobs_queued--;
}

/*
 * A decode thread: takes the queue's jobs in order and decodes each, or
 * makes the frame of a moving picture it asks for; a job whose picture was
 * dropped meanwhile is freed, any other is done and its page's thread woken
 * if it waits.  It ends after IMAGES_IDLE_MS without a
 * job, unless it is the only one left, which runs for the rest of the
 * process.  Its argument is its slot.
 */
static void
images_worker(
	void *argument)
{
	struct images_thread *slot;
	struct images_job *job;
	int64_t began_us;
	int watched;
	int error;

	/* The slot the thread was started in, marked when it ends. */
	slot = argument;

	/* The thread started under the queue's lock, which it took once. */
	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return;
	for (;;) {
		/* The next job, waiting when there is none. */
		while (images_jobs_first == NULL) {
			/* The threads that ended meanwhile are joined before this one waits. */
			images_threads_join();

			/* The wait: with a limit while another thread runs, without one for the only thread (which then never wakes by itself). */
			error = 0;
			images_idle++;
			if (images_workers > 1U)
				error = wb_cond_wait_for(&images_jobs_wake, &images_jobs_lock.mutex, IMAGES_IDLE_MS);
			else
				wb_cond_wait(&images_jobs_wake, &images_jobs_lock.mutex);
			images_idle--;

			/*
			 * The time passed with no job: this thread ends (a job queued meanwhile is taken instead).  The one that
			 * leaves a single thread wakes it, to join every ended one; the others wake none, as a thread woken for
			 * nothing starts its wait over.  Nothing of the queue is touched after the unlock.
			 */
			if (error == ETIMEDOUT &&
			    images_jobs_first == NULL &&
			    images_workers > 1U) {
				images_workers--;
				slot->state = IMAGES_THREAD_ENDED;
				images_threads_ended++;

				/* One thread is left: it has the ended ones to join. */
				if (images_workers == 1U)
					wb_cond_signal(&images_jobs_wake);
				wb_static_mutex_unlock(&images_jobs_lock);
				return;
			}
		}
		job = images_jobs_first;
		images_queue_remove(job);
		job->stage = IMAGES_JOB_RUNNING;

		wb_static_mutex_unlock(&images_jobs_lock);

		/* The picture, or the frame of a moving one, made outside the lock. */
		watched = wb_watch_on();
		began_us = 0;
		if (watched)
			began_us = wb_stats_now_us();

		/* A job of a motion composes its frame; any other is the first decode of a body. */
		if (job->motion != NULL)
			error = img_anim_compose(job->motion->anim, job->frame, &job->bitmap, job->changed);
		else
			error = images_decode_first(job->bytes, job->length, job->frame, &job->bitmap, &job->anim);
		if (watched) {
			wb_watch_line("decode from=%lld to=%lld bytes=%lu width=%d height=%d error=%d",
				      (long long)began_us, (long long)wb_stats_now_us(), (unsigned long)job->length, job->bitmap.width, job->bitmap.height, error);
		}

		(void)wb_static_mutex_lock(&images_jobs_lock);

		/* Dropped: freed here (outside the lock). */
		if (job->dropped) {
			wb_static_mutex_unlock(&images_jobs_lock);
			images_job_free(job);
			(void)wb_static_mutex_lock(&images_jobs_lock);
			continue;
		}

		/* Done: the page's thread hears it, if it waits for the job, and is woken (under the lock, so that its page cannot go meanwhile). */
		job->error = error;
		job->stage = IMAGES_JOB_DONE;

		/* The page's counts are of first decodes alone, which it may wait for; a frame is not waited for. */
		if (job->motion == NULL) {
			job->page->images_running--;
			job->page->images_done++;
		}
		wb_cond_broadcast(&images_jobs_done);
		if (job->wakes)
			page_wake(job->page);
	}
}

/* Gives a slot of the decode threads that holds no thread, or NULL when each holds one.  The queue's lock is held. */
static struct images_thread *
images_threads_free(void)
{
	unsigned index;

	/* The first slot without a thread. */
	for (index = 0; index < IMAGES_WORKERS_MOST; index++) {
		if (images_threads[index].state == IMAGES_THREAD_FREE)
			return &images_threads[index];
	}

	/* Every slot holds a thread. */
	return NULL;
}

/*
 * Joins the decode threads that ended, which gives their stacks back and frees their slots.  The queue's lock is held: an
 * ended thread takes it no more once it marked its slot, so the wait for it cannot block on the lock.
 */
static void
images_threads_join(void)
{
	unsigned index;

	/* Nothing ended since the last time. */
	if (images_threads_ended == 0U)
		return;

	/* Each ended thread, waited for; its slot is free again. */
	for (index = 0; index < IMAGES_WORKERS_MOST; index++) {
		if (images_threads[index].state != IMAGES_THREAD_ENDED)
			continue;
		wb_thread_join(&images_threads[index].thread);
		images_threads[index].state = IMAGES_THREAD_FREE;
	}
	images_threads_ended = 0U;
}

/* Frees a job: the reader of its frames, its bytes, its bitmap and a motion left to it. */
static void
images_job_free(
	struct images_job *job)
{
	/* The reader of the frames reads the bytes: closed before they go. */
	img_anim_close(job->anim);
	free(job->bytes);
	img_bitmap_release(&job->bitmap);

	/* A frame's job dropped while its thread had it was left the motion. */
	if (job->motion != NULL)
		images_motion_free(job->motion);
	free(job);
}

/*
 * Lets go of a picture's job on the decode threads: a queued or done job is
 * freed, one being decoded is left to its thread.
 */
static void
images_drop_job(
	struct page_image *image)
{
	struct images_job *job;
	int owned;

	/* Nothing on the threads. */
	job = image->job;
	if (job == NULL)
		return;
	image->job = NULL;
	image->page->images_decoding--;
	images_job_count_end(image->page, job);

	/* Out of the queue, or left to the thread that has it. */
	owned = 1;
	(void)wb_static_mutex_lock(&images_jobs_lock);

	if (job->stage == IMAGES_JOB_QUEUED) {
		images_queue_remove(job);
		job->page->images_running--;
	} else if (job->stage == IMAGES_JOB_RUNNING) {
		/* Its thread no longer counts it for the page, which may be gone when it ends. */
		job->dropped = 1;
		job->page->images_running--;
		owned = 0;
	} else {
		job->page->images_done--;
	}

	wb_static_mutex_unlock(&images_jobs_lock);
	if (owned)
		images_job_free(job);
}

/*
 * Makes a picture a moving one: the frame it shows first is in its bitmap, and the motion takes bytes (allocated by
 * malloc) and anim, which reads them.  Without memory both are freed and the picture stays a still one.
 */
static void
images_motion_give(
	struct page_image *image,
	unsigned char *bytes,
	size_t length,
	struct img_anim *anim)
{
	struct images_motion *motion;

	/* One the picture had goes first. */
	images_motion_end(image);

	/* The record, or a still picture. */
	motion = calloc(1, sizeof(*motion));
	if (motion == NULL) {
		img_anim_close(anim);
		free(bytes);
		return;
	}

	/* The picture has it. */
	motion->bytes = bytes;
	motion->length = length;
	motion->anim = anim;
	image->motion = motion;

	/* It goes on from where its pixels were let go (the first frame for one that just came). */
	motion->shown = image->again_frame;
	motion->shown_delay = img_anim_delay(anim, motion->shown);
	motion->played = image->again_played;
	motion->ended = image->again_ended;
	if (motion->ended)
		img_anim_rest(anim);

	/* That is told once. */
	image->again_frame = 0;
	image->again_played = 0;
	image->again_ended = 0;

	/* Its bitmap shows one picture after another. */
	image->bitmap.moving = 1;
	image->page->images_moving++;

	/* A scene takes a moving picture as an item of its own: the display list made before does not, and is painted again. */
	image->page->paint_pixels_dropped = 1;
}

/*
 * Lets go of a picture's motion (none is nothing): the job that makes a frame of it is freed when it is queued or
 * done, and one a thread has is left the motion to free with it.
 */
static void
images_motion_end(
	struct page_image *image)
{
	struct images_motion *motion;
	struct images_job *job;
	int owned;

	/* A still picture. */
	motion = image->motion;
	if (motion == NULL)
		return;
	image->motion = NULL;
	image->page->images_moving--;

	/* Its frame's job, out of the queue, or left to the thread that has it. */
	job = motion->job;
	if (job != NULL) {
		image->page->images_frames_running--;
		owned = 1;
		(void)wb_static_mutex_lock(&images_jobs_lock);

		if (job->stage == IMAGES_JOB_QUEUED) {
			images_queue_remove(job);
		} else if (job->stage == IMAGES_JOB_RUNNING) {
			job->dropped = 1;
			owned = 0;
		}

		wb_static_mutex_unlock(&images_jobs_lock);

		/* The thread frees the motion with its job. */
		if (!owned)
			return;

		/* The job goes without the motion, which is freed below. */
		job->motion = NULL;
		images_job_free(job);
	}

	/* The motion itself. */
	images_motion_free(motion);
}

/* Frees a motion: the reader of its frames, the frame made ahead, the first one kept and the body.  It touches no page (a decode thread calls it). */
static void
images_motion_free(
	struct images_motion *motion)
{
	/* The reader first: it reads the bytes. */
	img_anim_close(motion->anim);
	img_bitmap_release(&motion->ready);
	img_bitmap_release(&motion->still);
	free(motion->bytes);
	free(motion);
}

/* Tells whether nothing of a page is seen: its view is hidden, or it is a frame of which the viewport shows nothing. */
static int
images_unseen(
	const struct page *page)
{
	/* Its view is hidden. */
	if (page->background)
		return 1;

	/* A frame out of the viewport. */
	if (page->frame_seen_given && !page->frame_seen_any)
		return 1;

	/* Some of it may be seen. */
	return 0;
}

/*
 * Tells whether the moving pictures of a page may go on: a page seen, whose frames a drawing thread presents, that is
 * neither settling nor being made or painted, and whose list shows the picture given last (a drawing that does not
 * come, as in a window not drawn, would otherwise go round for nothing).
 */
static int
images_may_move(
	const struct page *page)
{
	int unseen;

	/* Without a moving picture nothing moves. */
	if (page->images_moving == 0)
		return 0;

	/* Without presents to wait for, as with no drawing thread, the first frame stays. */
	if (!page->frames_presented)
		return 0;

	/* A page that settles stands still. */
	if (page->settling != 0)
		return 0;

	/* A page that is not seen stops. */
	unseen = images_unseen(page);
	if (unseen)
		return 0;

	/* A page another thread reads keeps its pictures. */
	if (page->lending != 0)
		return 0;

	/* So does one that a painting reads. */
	if (page->painting != 0)
		return 0;

	/* So does one whose layout is being checked. */
	if (page->gate_verifying)
		return 0;

	/* A page without a list has drawn nothing yet. */
	if (!page->painted)
		return 0;

	/* The picture given last has to be in the drawing before the next. */
	if (page->painted_images_pixels != page->images_pixels_generation)
		return 0;

	/* The pictures may go on. */
	return 1;
}

/*
 * Tells the tier of a moving picture: one an svg draws has no item of its own and is taken as far; one a frame shows,
 * and every picture of a page that puts none off, is on the viewport; otherwise where its items were found in the last
 * display list (not in it: far).
 */
static int
images_motion_tier(
	const struct page *page,
	const struct page_image *image)
{
	int tier;

	/* A picture an svg draws has no item of its own. */
	if (image->svg_drawn)
		return IMAGES_TIER_FAR;

	/* One a frame shows, or is used where no item tells, counts as on the viewport. */
	if (image->framed)
		return IMAGES_TIER_VISIBLE;

	/* So does every picture of a page that puts none off, which notes no place. */
	if (!page->images_defer)
		return IMAGES_TIER_VISIBLE;

	/* One no list had yet. */
	if (image->noted == 0U)
		return IMAGES_TIER_FAR;

	/* One the last list did not have. */
	if (image->noted != page->images_note)
		return IMAGES_TIER_FAR;

	/* Where its items stand. */
	tier = images_item_tier(page, image->note_top, image->note_bottom, image->note_pinned);
	return tier;
}

/* Gives how many frames of a page may be with the decode threads at once: half the threads, at least one. */
static size_t
images_frames_limit(void)
{
	unsigned limit;

	/* Half of them, so that the first decodes keep threads. */
	limit = images_limit_get() / 2U;
	if (limit == 0U)
		limit = 1U;

	/* The count. */
	return limit;
}

/* Reads where a job is, under the decode threads' lock (a job that cannot be read counts as queued). */
static int
images_job_stage(
	const struct images_job *job)
{
	int stage;

	/* The stage, as the decode thread left it. */
	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return IMAGES_JOB_QUEUED;
	stage = job->stage;
	wb_static_mutex_unlock(&images_jobs_lock);

	/* The stage. */
	return stage;
}

/* Gives the frame that follows another of a moving picture, or -1 when the last play is over. */
static int
images_frame_next(
	const struct images_motion *motion,
	int frames,
	int plays,
	int from)
{
	/* The next one of the same play. */
	if (from + 1 < frames)
		return from + 1;

	/* The last play (a count of 0 never ends). */
	if (plays != 0 && motion->played + 1 >= plays)
		return -1;

	/* The first one again. */
	return 0;
}

/*
 * Takes in the frame a decode thread made for a picture, once its job is done: the picture is kept ahead, with what is
 * needed of the frames to show it.  A frame that could not be made ends the motion at the picture shown.
 */
static void
images_motion_take(
	struct page *page,
	struct page_image *image)
{
	struct images_motion *motion;
	struct images_job *job;
	int frames;
	int plays;
	int played;
	int stage;

	/* A job that is done. */
	motion = image->motion;
	job = motion->job;
	if (job == NULL)
		return;
	stage = images_job_stage(job);
	if (stage != IMAGES_JOB_DONE)
		return;

	/* The job leaves the motion, which the page keeps. */
	motion->job = NULL;
	job->motion = NULL;
	page->images_frames_running--;

	/* A frame that could not be made. */
	if (job->error != 0) {
		motion->ended = 1;
		images_job_free(job);
		return;
	}

	/* The picture, and the part of it that differs. */
	motion->ready = job->bitmap;
	memset(&job->bitmap, 0, sizeof(job->bitmap));
	memcpy(motion->ready_changed, job->changed, sizeof(motion->ready_changed));
	motion->ready_frame = job->frame;
	images_job_free(job);

	/* What showing it needs of the frames, read now that no job has the reader: its time, and whether it ends the last play. */
	motion->ready_delay = img_anim_delay(motion->anim, motion->ready_frame);
	frames = img_anim_frames(motion->anim);
	plays = img_anim_plays(motion->anim);
	played = motion->played;
	if (motion->ready_frame <= motion->shown)
		played++;
	motion->last = 0;
	if (plays != 0 && motion->ready_frame == frames - 1 && played + 1 >= plays)
		motion->last = 1;
}

/*
 * Asks a decode thread for the frame after the one shown, skipping (up to IMAGES_FRAMES_SKIPPED, never past the last)
 * the frames whose time is already over.  The motion ends when there is no frame left or none can be asked for.
 */
static void
images_motion_queue(
	struct page *page,
	struct page_image *image)
{
	struct images_motion *motion;
	struct images_job *job;
	double end;
	int frames;
	int plays;
	int next;
	int delay;
	int skipped;
	int error;

	/* The frame that follows, or none. */
	motion = image->motion;
	frames = img_anim_frames(motion->anim);
	plays = img_anim_plays(motion->anim);
	next = images_frame_next(motion, frames, plays, motion->shown);
	if (next < 0) {
		motion->ended = 1;
		img_anim_rest(motion->anim);
		return;
	}

	/* The frames that are over already are left out; their time counts as passed. */
	end = motion->due;
	for (skipped = 0; skipped < IMAGES_FRAMES_SKIPPED && next != frames - 1; skipped++) {
		/* A frame that is not over yet is the one to make. */
		delay = img_anim_delay(motion->anim, next);
		if (end + (double)delay > page->now)
			break;

		/* Its time is counted, and the one after it looked at. */
		end += (double)delay;
		next++;
	}

	/* The job, which goes last in the queue: the first decodes come before the frames. */
	job = calloc(1, sizeof(*job));
	if (job == NULL) {
		motion->ended = 1;
		return;
	}
	job->motion = motion;
	job->frame = next;
	job->page = page;
	job->near = 1;
	job->near_bytes = 0U;
	job->wakes = 1;
	job->stage = IMAGES_JOB_QUEUED;

	/* Queued, with a thread to take it. */
	error = wb_static_mutex_lock(&images_jobs_lock);
	if (error == 0) {
		error = images_worker_ready();
		if (error == 0)
			images_job_link(job);
		wb_static_mutex_unlock(&images_jobs_lock);
	}
	if (error != 0) {
		free(job);
		motion->ended = 1;
		return;
	}

	/* The motion's job, counted for the page; the time it was made to start at stands. */
	motion->job = job;
	motion->due = end;
	page->images_frames_running++;
}

/*
 * Shows the frame made ahead: the record of the picture takes its pixels (a scene reads them again), and the time of
 * the next one is set.  A frame of another size is not shown and ends the motion.
 */
static void
images_motion_show(
	struct page *page,
	struct page_image *image)
{
	struct images_motion *motion;
	struct img_bitmap next;

	/* A frame that does not fit the picture. */
	motion = image->motion;
	if (motion->ready.width != image->bitmap.width || motion->ready.height != image->bitmap.height) {
		img_bitmap_release(&motion->ready);
		img_anim_rest(motion->anim);
		motion->ended = 1;
		return;
	}

	/* The new picture keeps the lineage of the old one and says where it differs from it. */
	next = motion->ready;
	next.lineage = image->bitmap.lineage;
	next.changed_since = image->bitmap.serial;
	memcpy(next.changed, motion->ready_changed, sizeof(next.changed));
	next.moving = 1;

	/* In the record of the picture, in place of the old one. */
	img_bitmap_release(&image->bitmap);
	image->bitmap = next;
	memset(&motion->ready, 0, sizeof(motion->ready));

	/* A frame at or before the one shown begins another play. */
	if (motion->ready_frame <= motion->shown)
		motion->played++;
	motion->shown = motion->ready_frame;
	motion->shown_delay = motion->ready_delay;

	/* The end of its time; a picture that fell behind goes on from now rather than making up for it. */
	motion->due += (double)motion->shown_delay;
	if (motion->due <= page->now)
		motion->due = page->now + (double)motion->shown_delay;

	/* The last frame of the last play stays. */
	if (motion->last) {
		motion->ended = 1;
		img_anim_rest(motion->anim);
	}

	/* The lists and scenes take the pixels, and the change is counted. */
	images_pixels_moved(page, image);
	wb_stats_add(WB_STAT_IMAGE_FRAMES_COUNT, 1);
}

/*
 * Lets go of what a moving picture works with (the canvas of its frames and the frame made ahead) and stops its clock.
 * The canvas is the decode thread's while a job is queued or running, and is kept then.
 */
static void
images_motion_rest(
	struct page_image *image)
{
	struct images_motion *motion;

	/* The working memory, when no job has the reader. */
	motion = image->motion;
	if (motion->job == NULL) {
		img_anim_rest(motion->anim);
		img_bitmap_release(&motion->ready);
	}

	/* The clock begins again when the picture is seen again. */
	motion->due = 0.0;
}

/* The bytes of pixels a moving picture works with besides the picture shown: the frame ahead, the first one kept for the scripts, and the canvas the frames are laid on. */
static size_t
images_motion_bytes(
	const struct page_image *image)
{
	const struct images_motion *motion;
	size_t pixels;
	size_t bytes;

	/* The frames kept as pictures. */
	motion = image->motion;
	pixels = images_pixel_bytes(image);
	bytes = 0U;
	if (motion->ready.pixels != NULL)
		bytes += pixels;
	if (motion->still.pixels != NULL)
		bytes += pixels;

	/* A job's thread has the reader, and works with its canvas and the one picture it makes. */
	if (motion->job != NULL) {
		bytes += 2U * pixels;
		return bytes;
	}

	/* The canvas and its copy, as the reader holds them. */
	bytes += img_anim_held(motion->anim);
	return bytes;
}

/* The bytes of pixels a picture would give back if it were let go: 0 for one that keeps them (a small or a vector one, or one with no pixels). */
static size_t
images_kept_bytes(
	const struct page_image *image)
{
	size_t pixels;
	size_t working;

	/* Without pixels there is nothing to give back. */
	if (image->bitmap.pixels == NULL)
		return 0U;

	/* A moving picture large enough gives back what it shows and what it works with. */
	pixels = images_pixel_bytes(image);
	if (image->motion != NULL) {
		if (pixels < IMAGES_TRIM_LEAST)
			return 0U;
		working = images_motion_bytes(image);
		return pixels + working;
	}

	/* A still one gives back its pixels when its body is kept. */
	if (image->encoded != NULL)
		return pixels;
	return 0U;
}

/* Makes a moving picture one whose body is kept as a still one's, and notes how it goes on when its pixels come again.  Its motion has no job. */
static void
images_motion_park(
	struct page_image *image)
{
	struct images_motion *motion;

	/* Where it goes on: one whose plays are over stays at the frame it ended at, any other begins at the first frame. */
	motion = image->motion;
	image->again_ended = motion->ended;
	image->again_played = motion->played;
	image->again_frame = 0;
	if (motion->ended)
		image->again_frame = motion->shown;

	/* The body is the picture's now (taken before the motion goes, which would free it). */
	free(image->encoded);
	image->encoded = motion->bytes;
	image->encoded_length = motion->length;
	motion->bytes = NULL;

	/* The motion goes, and the picture stands still until its pixels come. */
	images_motion_end(image);
	image->bitmap.moving = 0;
}

/*
 * Gives the picture a script reads of an image: the first frame of a moving one (made when another is shown, and kept),
 * or the image's own.  Without memory it is the frame shown.  The image keeps what is given.
 */
static const struct img_bitmap *
images_script_picture(
	struct page_image *image)
{
	struct images_motion *motion;
	struct img_anim *anim;
	int error;

	/* A still picture, or a moving one that shows its first frame. */
	motion = image->motion;
	if (motion == NULL || motion->shown == 0)
		return &image->bitmap;

	/* The first frame made before. */
	if (motion->still.pixels != NULL)
		return &motion->still;

	/* Made from the body with a reader of its own, as a decode thread may have the motion's. */
	anim = NULL;
	error = images_decode_first(motion->bytes, motion->length, 0, &motion->still, &anim);
	if (error != 0)
		return &image->bitmap;
	img_anim_close(anim);

	/* Succeeded: the first frame. */
	return &motion->still;
}

/*
 * Takes in the pictures of a page the decode threads are done with, each done
 * job's bitmap becoming its picture's (or the picture failing); with wait,
 * the page's jobs not done yet are waited for first (this thread decodes
 * none).  A picture whose size was taken from its header, and that comes out
 * the same size, gets its pixels in the bitmap it has, with no layout (the
 * display list is made again).  Only the page's thread calls it.  Returns
 * whether any picture changed what its layout needs.
 */
static int
images_take_decoded(
	struct page *page,
	int wait)
{
	struct page_image *image;
	size_t index;
	int taken;
	int stage;

	/* Nothing is with the threads. */
	if (page->images_decoding == 0)
		return 0;

	/* The page's jobs not done yet, waited for when asked. */
	if (wait) {
		(void)wb_static_mutex_lock(&images_jobs_lock);
		while (page->images_running != 0)
			wb_cond_wait(&images_jobs_done, &images_jobs_lock.mutex);
		wb_static_mutex_unlock(&images_jobs_lock);
	}

	/* Each done job's bitmap, moved to its picture. */
	taken = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->job == NULL)
			continue;
		(void)wb_static_mutex_lock(&images_jobs_lock);
		stage = image->job->stage;
		if (stage == IMAGES_JOB_DONE)
			page->images_done--;
		wb_static_mutex_unlock(&images_jobs_lock);
		if (stage != IMAGES_JOB_DONE)
			continue;
		if (images_take_job(page, image))
			taken = 1;
	}
	return taken;
}

/*
 * Takes in the bitmap of a picture's job that is done (the caller took it off
 * the page's count of those).  Returns 1 when the layout has to be made again
 * for it, 0 when the pixels went into the bitmap the layout already has the
 * size of, or when a picture whose size was known has no pixels to come.
 */
static int
images_take_job(
	struct page *page,
	struct page_image *image)
{
	struct images_job *job;
	int sized;
	int same;

	/* The job leaves the picture. */
	job = image->job;
	image->job = NULL;
	page->images_decoding--;
	images_job_count_end(page, job);
	sized = image->sized;
	image->sized = 0;

	/*
	 * A failure.  A picture whose size its header gave keeps it, and its load (fired or to fire) stands: it shows
	 * no pixels, and nothing of the layout changes.  One with no size yet fails.
	 */
	if (job->error != 0) {
		images_job_free(job);
		if (sized) {
			/* No pixels will come: a scene renewed of the list stops waiting for them. */
			image->undecodable = 1;
			image->bitmap.waiting = 0;
			images_pixels_moved(page, image);
			return 0;
		}
		image->failed = 1;
		memset(&image->bitmap, 0, sizeof(image->bitmap));
		return 1;
	}

	/* The pixels, at the bitmap's own address (the display list points at it), when the size is what the layout used. */
	same = sized && job->bitmap.width == image->bitmap.width && job->bitmap.height == image->bitmap.height;
	image->bitmap = job->bitmap;
	memset(&job->bitmap, 0, sizeof(job->bitmap));

	/* A moving picture takes the job's bytes and the reader of them, and its pixels are not let go to be decoded again. */
	if (job->anim != NULL) {
		image->trimmed = 0;
		images_motion_give(image, job->bytes, job->length, job->anim);
		job->bytes = NULL;
		job->anim = NULL;
	} else {
		images_keep_body(image, job);
	}
	images_job_free(job);
	if (same) {
		images_pixels_moved(page, image);
		images_svg_pixels(page, image);
		return 0;
	}

	/* Another size than its header's: the boxes of the elements watched for it are made again, as when it came. */
	if (sized) {
		image->arriving = 1;
		image->resized = 1;
	}
	return 1;
}

/*
 * Waits for the pixels of a picture whose job is not done (it goes to the
 * front of the queue), and takes them in; for the scripts, which read them.
 */
static void
images_wait_pixels(
	struct page *page,
	struct page_image *image)
{
	struct images_job *job;

	/* A body held goes to the threads, first in their queue: a script reads the pixels. */
	if (image->held != NULL)
		images_release(page, image, 0);

	/* The job, first in the queue when no thread has it, and waited for. */
	job = image->job;
	if (job == NULL)
		return;
	(void)wb_static_mutex_lock(&images_jobs_lock);
	if (job->stage == IMAGES_JOB_QUEUED && images_jobs_first != job) {
		images_queue_remove(job);
		job->next = images_jobs_first;
		if (images_jobs_first != NULL)
			images_jobs_first->previous = job;
		else
			images_jobs_last = job;
		images_jobs_first = job;
		images_jobs_queued++;
		wb_cond_signal(&images_jobs_wake);
	}
	while (job->stage != IMAGES_JOB_DONE)
		wb_cond_wait(&images_jobs_done, &images_jobs_lock.mutex);
	page->images_done--;
	wb_static_mutex_unlock(&images_jobs_lock);

	/* Its bitmap is the picture's; a layout that has to follow is noted. */
	if (images_take_job(page, image))
		images_note_settled(page, 0);
}

/* Ends a job's count in the page's near ones (the job is taken in, dropped or taken back); the tiers are made again, as a near picture's room is free (or what the viewport waited for is done). */
static void
images_job_count_end(
	struct page *page,
	const struct images_job *job)
{
	if (!job->near) {
		/* A job of the others that ends may be the last the viewport waited for: the held near ones are looked at again. */
		if (page->images_held != 0)
			page->images_tiers_dirty = 1;
		return;
	}
	if (page->images_near_running != 0)
		page->images_near_running--;
	page->images_near_bytes = page->images_near_bytes >= job->near_bytes ? page->images_near_bytes - job->near_bytes : 0U;
	page->images_tiers_dirty = 1;
}

/*
 * Tells how far from the viewport a picture stands, the extent of its items in the display list (and whether one is
 * fixed): on the viewport; near it (the screen after it in the direction of the last scroll, and a quarter of one
 * behind it); or far.  Sideways it is not looked at.
 */
static int
images_item_tier(
	const struct page *page,
	layout_unit top,
	layout_unit bottom,
	int pinned)
{
	layout_unit view_top;
	layout_unit height;
	layout_unit from;
	layout_unit to;

	view_top = layout_place_from_px((float)page->scroll_y);
	height = layout_from_px((float)page->viewport_height);
	if (pinned || (bottom > view_top && top < view_top + height))
		return IMAGES_TIER_VISIBLE;
	if (page->images_scroll_down) {
		from = view_top - height / 4;
		to = view_top + 2 * height;
	} else {
		from = view_top - height;
		to = view_top + height + height / 4;
	}
	if (bottom >= from && top < to)
		return IMAGES_TIER_NEAR;
	return IMAGES_TIER_FAR;
}

/* Tells the tier of an image of the table: where its items were found in the last display list that had it (not found since: far), or its boxes before any had it (not looked at: not known). */
static int
images_tier_of(
	const struct page *page,
	const struct page_image *image)
{
	/* A picture an svg draws, or a frame's document shows, has no item of its own to tell where it is. */
	if (image->svg_drawn || image->framed)
		return IMAGES_TIER_UNKNOWN;

	/* One no list had yet: where its boxes stand (far when its elements have none), if they were looked at and no style shows it too. */
	if (image->noted == 0U) {
		if (image->unwatched_use)
			return IMAGES_TIER_UNKNOWN;
		if (image->boxed == IMAGES_BOXED_AT)
			return images_item_tier(page, image->box_top, image->box_bottom, 0);
		return image->boxed == IMAGES_BOXED_NONE ? IMAGES_TIER_FAR : IMAGES_TIER_UNKNOWN;
	}
	if (image->noted != page->images_note)
		return IMAGES_TIER_FAR;
	return images_item_tier(page, image->note_top, image->note_bottom, image->note_pinned);
}

/*
 * Tells whether a picture on the viewport still waits for the decoding: its body waits to be decoded, or its job is not
 * done.  (One being fetched keeps no decode thread, and a server may never answer; one not known to be anywhere is decoded
 * as it comes, and is not waited for.)
 */
static int
images_visible_busy(
	const struct page *page)
{
	const struct page_image *image;
	size_t index;
	int busy;

	busy = 0;
	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return 1;
	for (index = 0; index < page->images.count && !busy; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (images_tier_of(page, image) != IMAGES_TIER_VISIBLE)
			continue;
		if (image->arrived != NULL || (image->job != NULL && image->job->stage != IMAGES_JOB_DONE))
			busy = 1;
	}
	wb_static_mutex_unlock(&images_jobs_lock);
	return busy;
}

/*
 * Tells the window how much waits to come near the viewport: images to load or to be decoded, and elements with
 * content-visibility auto to be judged (a scroll then asks for a rendering update).
 */
void
page_publish_waiting(
	struct page *page)
{
	if (page->window != NULL)
		bind_window_set_lazy_pending(page->window, page->images_lazy_pending + page->images_fetching + page->images_held + (page->images_svg_waiting ? 1U : 0U) + page->auto_count);
}

/*
 * Decides for a body that came whether it is kept undecoded: its picture is far from the viewport, or near it while the ones on it wait or the near ones
 * have their share.  The size is read from its header and the picture has it (as one whose job decodes).  Reports whether it is held; if not, near and
 * near_bytes say whether the job it is to have counts as a near one, and the pixels it counts.
 */
static int
images_hold(
	struct page_image *image,
	const unsigned char *bytes,
	size_t length,
	int *near,
	size_t *near_bytes)
{
	struct page *page;
	unsigned char *copy;
	size_t pixels;
	int width;
	int height;
	int tier;

	/* A page that settles has every picture decoded for its layout, and so has one that is not the window's. */
	page = image->page;
	if (page->settling != 0 || !page->images_defer)
		return 0;
	tier = images_tier_of(page, image);
	if (tier != IMAGES_TIER_FAR && tier != IMAGES_TIER_NEAR)
		return 0;
	width = 0;
	height = 0;
	if (img_probe(bytes, length, &width, &height) != 0 || width <= 0 || height <= 0)
		return 0;
	pixels = (size_t)width * (size_t)height * 4U;

	/* A near one is decoded when the ones on the viewport are done and the near ones' share is not used. */
	if (tier == IMAGES_TIER_NEAR && !images_visible_busy(page) && page->images_near_running < images_limit_get() && images_near_room(page, pixels)) {
		*near = 1;
		*near_bytes = pixels;
		return 0;
	}

	/* Held: the body, and the size. */
	copy = malloc(length);
	if (copy == NULL)
		return 0;
	memcpy(copy, bytes, length);
	if (!images_probe_size(image, copy, length)) {
		free(copy);
		return 0;
	}
	image->held = copy;
	image->held_length = length;
	page->images_held++;
	page_publish_waiting(page);
	return 1;
}

/* Gives a held body to the decode threads (a near one's job counts in the near ones); when none takes it, it is decoded here. */
static void
images_release(
	struct page *page,
	struct page_image *image,
	int near)
{
	struct img_bitmap decoded;
	struct img_anim *anim;
	unsigned char *bytes;
	size_t length;
	size_t pixels;
	int same;
	int error;

	pixels = (size_t)image->bitmap.width * (size_t)image->bitmap.height * 4U;
	if (images_job_queue(image, NULL, image->held, image->held_length, near, pixels) == 0) {
		image->held = NULL;
		image->held_length = 0;
		page->images_held--;
		page->images_decoding++;
		return;
	}

	/* Decoded here, as a job that failed to be queued is. */
	bytes = image->held;
	length = image->held_length;
	image->held = NULL;
	image->held_length = 0;
	page->images_held--;
	image->sized = 0;
	memset(&decoded, 0, sizeof(decoded));
	anim = NULL;
	error = images_decode_first(bytes, length, image->again_frame, &decoded, &anim);
	if (error != 0) {
		/* No pixels will come: a scene renewed of the list stops waiting for them. */
		free(bytes);
		image->undecodable = 1;
		image->bitmap.waiting = 0;
		images_pixels_moved(page, image);
		return;
	}
	same = decoded.width == image->bitmap.width && decoded.height == image->bitmap.height;
	image->bitmap = decoded;

	/* A moving picture takes the body and the reader of its frames. */
	if (anim != NULL) {
		image->trimmed = 0;
		images_motion_give(image, bytes, length, anim);
	} else {
		free(bytes);
	}
	if (same) {
		images_pixels_moved(page, image);
		images_svg_pixels(page, image);
		return;
	}

	/* The layout follows when the page's thread next looks at the images (this may be a painting, which makes no layout). */
	image->arriving = 1;
	image->resized = 1;
	page->images_late = 1;
}

/* Gives every held body to the decode threads. */
static void
images_release_all(
	struct page *page)
{
	struct page_image *image;
	size_t index;

	for (index = 0; index < page->images.count && page->images_held != 0; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->held != NULL)
			images_release(page, image, 0);
	}
	page_publish_waiting(page);
}

/* Takes a picture's job back from the queue when no thread has it, its body held again (a picture whose size is known only). Reports whether it did. */
static int
images_unqueue(
	struct page *page,
	struct page_image *image)
{
	struct images_job *job;

	job = image->job;
	if (job == NULL || !image->sized)
		return 0;
	if (wb_static_mutex_lock(&images_jobs_lock) != 0)
		return 0;
	if (job->stage != IMAGES_JOB_QUEUED) {
		wb_static_mutex_unlock(&images_jobs_lock);
		return 0;
	}
	images_queue_remove(job);
	page->images_running--;
	wb_static_mutex_unlock(&images_jobs_lock);

	image->held = job->bytes;
	image->held_length = job->length;
	job->bytes = NULL;
	image->job = NULL;
	page->images_decoding--;
	page->images_held++;
	images_job_count_end(page, job);
	images_job_free(job);
	return 1;
}

/* Keeps the body of a job whose pixels a picture took, when the picture is a raster one large enough to be worth letting go. */
static void
images_keep_body(
	struct page_image *image,
	struct images_job *job)
{
	size_t bytes;

	/* Its pixels are there again. */
	image->trimmed = 0;
	bytes = images_pixel_bytes(image);
	if (image->bitmap.pixels == NULL || image->bitmap.vector || bytes < IMAGES_TRIM_LEAST)
		return;

	/* The body is the picture's now. */
	free(image->encoded);
	image->encoded = job->bytes;
	image->encoded_length = job->length;
	job->bytes = NULL;
}

/* The bytes of a picture's pixels. */
static size_t
images_pixel_bytes(
	const struct page_image *image)
{
	return (size_t)image->bitmap.width * (size_t)image->bitmap.height * 4U;
}

/* The bytes of the pixels of the page's pictures that could be let go and decoded again. */
static size_t
images_pixel_total(
	const struct page *page)
{
	const struct page_image *image;
	size_t index;
	size_t total;

	total = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		total += images_kept_bytes(image);
	}
	return total;
}

/* The bytes of such pixels past which the pictures far from the viewport let theirs go: the larger of IMAGES_TRIM_BUDGET and eight viewports. */
static size_t
images_pixel_budget(
	const struct page *page)
{
	size_t budget;

	budget = (size_t)page->viewport_width * (size_t)page->viewport_height * 4U * 8U;
	return budget < IMAGES_TRIM_BUDGET ? IMAGES_TRIM_BUDGET : budget;
}

/*
 * Tells whether a picture near the viewport may be decoded ahead: the page is seen, and its pixels with the ones there are
 * and the near ones being decoded stay within twice the budget (images_trim keeps the near ones within the same).
 */
static int
images_near_room(
	const struct page *page,
	size_t pixels)
{
	if (page->background)
		return 0;
	return images_pixel_total(page) + page->images_near_bytes + pixels <= images_pixel_budget(page) * 2U;
}

/* Notes that a frame's document shows a picture, and asks for one let go before that to be decoded again. */
static void
images_note_framed(
	struct page *page,
	const struct dom_document *document,
	struct page_image *image)
{
	/* The page's own document's are found in its display list. */
	if (document == page->document)
		return;

	/* Its pixels stay. */
	images_keep_pixels(page, image);
}

/* Notes a picture that is shown where no item of the page's display list tells, and asks for one let go before that to be decoded again. */
static void
images_keep_pixels(
	struct page *page,
	struct page_image *image)
{
	/* Its pixels are not let go from now on. */
	image->framed = 1;

	/* The next look at the tiers gives its body to the decode threads. */
	if (image->trimmed && image->held != NULL)
		page->images_tiers_dirty = 1;
}

/* A picture whose pixels may go, whether it is near the viewport, and how far from it it is (the furthest goes first). */
struct images_gone {
	struct page_image *image;
	int near;
	long long distance;
};

/* Orders the pictures whose pixels may go: those far from the viewport or in no list before the near ones, and the furthest first. */
static int
images_trim_compare(
	const void *left,
	const void *right)
{
	const struct images_gone *a;
	const struct images_gone *b;

	a = left;
	b = right;
	if (a->near != b->near)
		return a->near - b->near;
	if (a->distance == b->distance)
		return 0;
	return a->distance > b->distance ? -1 : 1;
}

/*
 * How far a picture is from the viewport, for the order its pixels go in: one in no list, or not in the last, is further
 * than any other (the longer ago a list showed it the further), and one the page scrolls away from counts twice its
 * distance, as it is the later to be seen again.
 */
static long long
images_trim_distance(
	const struct page *page,
	const struct page_image *image)
{
	layout_unit view_top;
	layout_unit view_bottom;
	long long distance;
	int behind;

	/* In no list, or not in the last. */
	if (image->noted == 0U || image->noted != page->images_note)
		return LLONG_MAX - (long long)image->noted;

	/* The gap between it and the viewport, and whether the page scrolls away from it. */
	view_top = layout_place_from_px((float)page->scroll_y);
	view_bottom = view_top + layout_from_px((float)page->viewport_height);
	if (image->note_top >= view_bottom) {
		distance = (long long)image->note_top - view_bottom;
		behind = !page->images_scroll_down;
	} else {
		distance = (long long)view_top - image->note_bottom;
		behind = page->images_scroll_down;
	}
	return behind ? distance * 2 : distance;
}

/*
 * Lets go of pixels when the page's pictures have more than the budget (images_pixel_budget): of those far from the viewport
 * or in no list, the furthest first, until half the budget is used; then, while they still have more than twice the budget,
 * of those near the viewport, never of those on it.  Such a picture keeps its size and its body, held as one that came far
 * from the viewport is (images_hold), and is decoded again when it comes near or a script reads it.  A moving picture goes
 * the same way, with what it works with.
 */
static void
images_trim(
	struct page *page)
{
	struct images_gone *found;
	struct page_image *image;
	size_t budget;
	size_t total;
	size_t count;
	size_t gone;
	size_t index;
	size_t kept;
	int tier;

	/* A page that settles, or whose pictures another thread or a painting reads, keeps them. */
	if (page->settling != 0 || !page->images_defer || page->lending != 0 || page->painting != 0 || page->gate_verifying)
		return;

	/* The pixels that could be decoded again, against the budget. */
	budget = images_pixel_budget(page);
	total = images_pixel_total(page);
	if (total <= budget)
		return;

	/* Those that may go: not one a style names that no list had yet, nor one an svg draws or a frame shows, whose place no item tells. */
	found = malloc(page->images.count * sizeof(*found));
	if (found == NULL)
		return;
	count = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		kept = images_kept_bytes(image);
		if (kept == 0U || image->job != NULL || image->svg_drawn || image->framed || image->arriving)
			continue;

		/* A moving one whose frame is on a decode thread is counted, and let go another time. */
		if (image->motion != NULL && image->motion->job != NULL)
			continue;
		if (image->unwatched_use && image->noted == 0U)
			continue;
		tier = images_tier_of(page, image);
		if (tier == IMAGES_TIER_VISIBLE)
			continue;
		found[count].image = image;
		found[count].near = tier == IMAGES_TIER_NEAR;
		found[count++].distance = images_trim_distance(page, image);
	}
	qsort(found, count, sizeof(*found), images_trim_compare);

	/* Each one's pixels go, and its body is held. */
	gone = 0;
	for (index = 0; index < count; index++) {
		if (total <= (found[index].near ? budget * 2U : budget / 2U))
			continue;
		image = found[index].image;
		gone++;

		/* What it gives back is read before its motion goes. */
		total -= images_kept_bytes(image);
		if (image->motion != NULL)
			images_motion_park(image);
		img_bitmap_drop_pixels(&image->bitmap);
		image->bitmap.waiting = 1;
		image->sized = 1;
		image->trimmed = 1;
		image->held = image->encoded;
		image->held_length = image->encoded_length;
		image->encoded = NULL;
		image->encoded_length = 0;
		page->images_held++;
	}
	free(found);

	/* The scene of the last list holds the pixels it was made with: the list is painted again, which makes another. */
	if (gone != 0) {
		page->paint_pixels_dropped = 1;
		page_publish_waiting(page);
	}
}

/* What a held near picture is sorted by when the next ones are chosen: how far it is ahead of the viewport in the direction of the scroll (those behind it last). */
struct images_ahead {
	struct page_image *image;
	long long key;
};

static int
images_ahead_compare(
	const void *left,
	const void *right)
{
	long long a;
	long long b;

	a = ((const struct images_ahead *)left)->key;
	b = ((const struct images_ahead *)right)->key;
	return a < b ? -1 : (a > b ? 1 : 0);
}

/*
 * Finds where the <img> elements of the pictures being fetched stand, by their boxes in the page's layout (a picture on its
 * way has no item in a display list): the extent of a picture's boxes, or that its elements have none.  A picture no <img> of
 * the page's document shows stays as it was.  What the elements' fetchpriority says is kept too.  The layout has to be
 * current.  Reports 0, or ENOMEM.
 */
static int
images_places(
	struct page *page)
{
	struct bind_intersection *items;
	struct page_image **owners;
	struct page_image *image;
	struct dom_element *element;
	struct bind_margins margins;
	double root_rect[4];
	double zoom;
	double place;
	layout_unit top;
	layout_unit bottom;
	size_t count;
	size_t index;
	int given;
	int error;

	/* No <img>, no place. */
	if (page->images_list.count == 0)
		return 0;

	/* The <img> elements that show a picture being fetched. */
	items = calloc(page->images_list.count, sizeof(*items));
	owners = calloc(page->images_list.count, sizeof(*owners));
	if (items == NULL || owners == NULL) {
		free(items);
		free(owners);
		return ENOMEM;
	}
	count = 0;
	for (index = 0; index < page->images_list.count; index++) {
		element = *(struct dom_element **)wb_vector_at(&page->images_list, index);
		if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_IMG)
			continue;
		image = images_of_element(page, element);
		if (image == NULL || image->request == NULL)
			continue;
		image->boxed = IMAGES_BOXED_NONE;
		image->asked_priority = images_fetch_priority(element);
		items[count].target = &element->node;
		owners[count++] = image;
	}

	/* Where their boxes stand, in the document's CSS pixels from the viewport's top. */
	memset(&margins, 0, sizeof(margins));
	given = 0;
	error = 0;
	if (count != 0)
		error = page_intersections(page, page->document, NULL, &margins, &margins, root_rect, &given, items, count);
	zoom = page->device_scale > 0.0 ? page->device_scale : 1.0;
	for (index = 0; index < count && error == 0; index++) {
		if (!items[index].found)
			continue;
		image = owners[index];
		place = page->scroll_y + items[index].target_rect[1] * zoom;
		top = layout_place_from_px((float)place);
		bottom = layout_place_from_px((float)(place + items[index].target_rect[3] * zoom));

		/* The first box of the picture, or one more of it. */
		if (image->boxed == IMAGES_BOXED_NONE || top < image->box_top)
			image->box_top = top;
		if (image->boxed == IMAGES_BOXED_NONE || bottom > image->box_bottom)
			image->box_bottom = bottom;
		image->boxed = IMAGES_BOXED_AT;
	}
	free(items);
	free(owners);
	return error;
}

/* Reads an <img>'s fetchpriority: 1 for high, -1 for low, 0 for auto or none. */
static int
images_fetch_priority(
	const struct dom_element *element)
{
	const struct vm_string *value;

	value = dom_attribute_ascii(element, "fetchpriority");
	if (value == NULL)
		return 0;
	if (images_equal_folded(value, "high"))
		return 1;
	if (images_equal_folded(value, "low"))
		return -1;
	return 0;
}

/*
 * Has each picture being fetched wait for its place in the order of its tier: the ones on the viewport (or whose place is
 * not known) with the others, the near ones behind them and the far ones last; an <img>'s fetchpriority of high keeps it
 * first, low at least behind the ones on the viewport.  A picture's place is that of its items in the last display list, or
 * that of its boxes while no list has it.  With every, all wait with the others.  While the layout is out of date, or is
 * being made or painted, the places stay as they were last found; they are not looked at again until the page scrolled by an
 * eighth of the viewport or IMAGES_PLACES_INTERVAL_US passed, unless a fetch was sent since.
 */
static void
images_rank(
	struct page *page,
	int every)
{
	struct page_image *image;
	size_t index;
	int64_t now;
	int due;
	int tier;
	int behind;

	/* Nothing is on its way, or nothing tells where it is. */
	if (page->images_fetching == 0)
		return;
	if (!page->laid_out)
		every = 1;

	/* The places, when it is time to look at them. */
	if (!every) {
		now = wb_stats_now_us();
		due = page->images_places_us == 0 || now - page->images_places_us >= IMAGES_PLACES_INTERVAL_US ||
		    fabs(page->scroll_y - page->images_places_scroll) * 8.0 >= (double)page->viewport_height;
		if (page->laying_out || page->painting != 0)
			due = 0;
		if (due && images_list_current(page) && !page_needs_layout_boxes(page)) {
			page->images_places_us = now;
			page->images_places_scroll = page->scroll_y;
			if (images_places(page) != 0)
				every = 1;
		}
	}

	/* Each one's place among the ones that wait, told when it is another. */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->request == NULL)
			continue;
		tier = every ? IMAGES_TIER_VISIBLE : images_tier_of(page, image);
		behind = 0;
		if (tier == IMAGES_TIER_NEAR)
			behind = 1;
		else if (tier == IMAGES_TIER_FAR)
			behind = 2;
		if (image->asked_priority > 0)
			behind = 0;
		if (image->asked_priority < 0 && behind == 0 && !every)
			behind = 1;
		if (behind == image->background)
			continue;
		net_request_background(image->request, behind);
		image->background = behind;
	}
}

/*
 * Puts every picture in its tier for the viewport as it is now: a held body whose picture is on the viewport goes to the
 * threads at once; a queued job of a far picture (or of a near one while those on the viewport wait) is taken back; and
 * when none on the viewport waits, the near pictures are decoded, the ones ahead of the viewport first, a thread's worth at a time
 * and the near ones' pixels within their share.
 */
static void
images_classify(
	struct page *page)
{
	struct images_ahead *ahead;
	struct page_image *image;
	layout_unit view_top;
	layout_unit height;
	size_t index;
	size_t count;
	size_t pixels;
	unsigned limit;
	double moved;
	int tier;
	int busy;

	/* A page that settles (or that is not the window's) has every picture decoded for its layout. */
	if (page->settling != 0 || !page->images_defer) {
		images_rank(page, 1);
		images_release_all(page);
		return;
	}

	/* The direction of the scroll since the last time. */
	moved = page->scroll_y - page->images_tier_scroll;
	if (moved >= 1.0 || moved <= -1.0)
		page->images_scroll_down = moved > 0.0;
	limit = images_limit_get();

	/* The fetches wait in the order of the tiers. */
	images_rank(page, 0);

	/* The pictures on the viewport are decoded at once, those of the near ones that wait in the queue before them. */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);

		/* One a frame shows that was let go comes back, wherever the page's list last had it. */
		if (image->framed && image->trimmed && image->held != NULL)
			images_release(page, image, 0);
		tier = images_tier_of(page, image);
		if (tier != IMAGES_TIER_VISIBLE && tier != IMAGES_TIER_UNKNOWN)
			continue;

		/* One let go that no list shows is not decoded again for nothing. */
		if (tier == IMAGES_TIER_UNKNOWN && image->trimmed)
			continue;
		if (image->job != NULL && image->job->near)
			(void)images_unqueue(page, image);
		if (image->held != NULL)
			images_release(page, image, 0);
	}

	/* What waits on the viewport holds back the near ones. */
	busy = images_visible_busy(page);
	count = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		tier = images_tier_of(page, image);
		if (image->job != NULL && (tier == IMAGES_TIER_FAR || (tier == IMAGES_TIER_NEAR && busy)))
			(void)images_unqueue(page, image);
		if (image->held != NULL && tier == IMAGES_TIER_NEAR)
			count++;
	}

	/* The near ones, in order of the distance ahead of the viewport, while the threads and the share have room. */
	if (!busy && count != 0) {
		ahead = malloc(count * sizeof(*ahead));
		if (ahead != NULL) {
			view_top = layout_place_from_px((float)page->scroll_y);
			height = layout_from_px((float)page->viewport_height);
			count = 0;
			for (index = 0; index < page->images.count; index++) {
				image = *(struct page_image **)wb_vector_at(&page->images, index);
				if (image->held == NULL || images_tier_of(page, image) != IMAGES_TIER_NEAR)
					continue;
				ahead[count].image = image;
				if (page->images_scroll_down)
					ahead[count].key = image->note_top >= view_top + height ? (long long)(image->note_top - (view_top + height)) : (long long)3 * height + (view_top - image->note_bottom);
				else
					ahead[count].key = image->note_bottom <= view_top ? (long long)(view_top - image->note_bottom) : (long long)3 * height + (image->note_top - (view_top + height));
				count++;
			}
			qsort(ahead, count, sizeof(*ahead), images_ahead_compare);
			for (index = 0; index < count; index++) {
				image = ahead[index].image;
				pixels = (size_t)image->bitmap.width * (size_t)image->bitmap.height * 4U;
				if (page->images_near_running >= limit)
					break;

				/* One there is no room for waits until it is on the viewport. */
				if (!images_near_room(page, pixels))
					continue;
				images_release(page, image, 1);
			}
			free(ahead);
		}
	}

	/* What scrolled away gives its pixels back past the budget. */
	images_trim(page);
	page->images_tier_scroll = page->scroll_y;
	page->images_tiers_dirty = 0;
	page_publish_waiting(page);
}

/* Draws a waiting drawing of an inline svg (the base's when variant is NULL) in its bitmap: 1 when it took pixels. */
static int
images_svg_wait_draw(
	struct page *page,
	struct page_image *image,
	struct page_image_variant *variant)
{
	struct img_bitmap *bitmap;
	struct images_wait *wait;
	const struct layout_box *box;
	const struct dom_element *element;
	struct img_bitmap drawn;
	struct page_svg_paint paint;
	int error;

	bitmap = variant != NULL ? &variant->bitmap : &image->bitmap;
	wait = variant != NULL ? &variant->wait : &image->base_wait;
	box = wait->box;
	wait->pending = 0;
	if (bitmap->pixels != NULL)
		return 0;
	element = images_svg_element(image, box);
	memset(&drawn, 0, sizeof(drawn));
	error = EINVAL;
	if (element != NULL) {
		images_svg_paint(page, element, &page->text, image->svg_css, box->style, &paint);
		paint.magnify = variant != NULL ? variant->magnify : 1.0f;
		error = page_svg_render(element, &drawn, variant != NULL ? variant->width : 0, variant != NULL ? variant->height : 0, &paint);
	}
	if (error != 0) {
		/* Nothing to show: the scene stops waiting. */
		bitmap->waiting = 0;
		return 1;
	}
	img_bitmap_release(bitmap);
	*bitmap = drawn;
	return 1;
}

/* Tells whether a waiting drawing is to be drawn now: its items in the page's last display list are on or near the viewport. */
static int
images_svg_wait_due(
	const struct page *page,
	const struct images_wait *wait)
{
	int tier;

	if (!wait->pending || wait->noted != page->images_svg_note)
		return 0;
	tier = images_item_tier(page, wait->top, wait->bottom, wait->pinned);
	return tier == IMAGES_TIER_VISIBLE || tier == IMAGES_TIER_NEAR;
}

/* Draws the waiting drawings whose items are on or near the viewport; tells how many took pixels, and leaves page->images_svg_waiting set while others wait. */
static size_t
images_svg_draw_due(
	struct page *page)
{
	struct page_image *image;
	size_t index;
	size_t variant;
	size_t drawn;
	int waiting;

	drawn = 0;
	waiting = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->inline_svg)
			continue;
		if (images_svg_wait_due(page, &image->base_wait))
			drawn += (size_t)images_svg_wait_draw(page, image, NULL);
		else if (image->base_wait.pending)
			waiting = 1;
		for (variant = 0; variant < image->variant_count; variant++) {
			if (images_svg_wait_due(page, &image->variants[variant]->wait))
				drawn += (size_t)images_svg_wait_draw(page, image, image->variants[variant]);
			else if (image->variants[variant]->wait.pending)
				waiting = 1;
		}
	}
	page->images_svg_waiting = waiting;
	page->images_svg_scroll = page->scroll_y;
	page_publish_waiting(page);

	/* The fonts these drawings met first are fetched now: the making of the display list, which fetches what it met, is over. */
	if (drawn != 0)
		page_fonts_fetch_wanted(page);
	return drawn;
}

/*
 * Notes where the waiting inline svg drawings the page's new display list shows stand, and draws the ones on or near
 * the viewport before the list goes into a scene (the scene made of it copies them as they are).
 */
static void
images_svg_note_list(
	struct page *page)
{
	struct page_image_marks marks;
	struct images_mark_slot *slot;
	const struct paint_item *item;
	struct page_image *image;
	struct images_wait *wait;
	size_t count;
	size_t index;
	size_t variant;
	size_t depth;
	size_t mapped;

	if (!page->images_svg_waiting)
		return;

	/* The table of the waiting drawings by bitmap. */
	count = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->inline_svg)
			continue;
		count += image->base_wait.pending ? 1U : 0U;
		for (variant = 0; variant < image->variant_count; variant++)
			count += image->variants[variant]->wait.pending ? 1U : 0U;
	}
	if (count == 0) {
		page->images_svg_waiting = 0;
		return;
	}
	memset(&marks, 0, sizeof(marks));
	marks.capacity = 16U;
	while (marks.capacity < count * 2U)
		marks.capacity *= 2U;
	marks.slots = calloc(marks.capacity, sizeof(*marks.slots));
	if (marks.slots == NULL) {
		/* No room to tell where they stand: all are drawn now, as before. */
		for (index = 0; index < page->images.count; index++) {
			image = *(struct page_image **)wb_vector_at(&page->images, index);
			if (!image->inline_svg)
				continue;
			if (image->base_wait.pending)
				(void)images_svg_wait_draw(page, image, NULL);
			for (variant = 0; variant < image->variant_count; variant++)
				if (image->variants[variant]->wait.pending)
					(void)images_svg_wait_draw(page, image, image->variants[variant]);
		}
		page->images_svg_waiting = 0;
		return;
	}
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (!image->inline_svg)
			continue;
		if (image->base_wait.pending) {
			slot = images_mark_slot(&marks, &image->bitmap);
			slot->bitmap = &image->bitmap;
			slot->wait = &image->base_wait;
		}
		for (variant = 0; variant < image->variant_count; variant++) {
			if (!image->variants[variant]->wait.pending)
				continue;
			slot = images_mark_slot(&marks, &image->variants[variant]->bitmap);
			slot->bitmap = &image->variants[variant]->bitmap;
			slot->wait = &image->variants[variant]->wait;
		}
	}

	/* The extent of each one's items (those in a transformed group taken as on the viewport), under the list's number. */
	depth = 0;
	mapped = 0;
	page->images_svg_note++;
	if (page->images_svg_note == 0U)
		page->images_svg_note++;
	for (index = 0; index < page->paint.items.count; index++) {
		item = wb_vector_at(&page->paint.items, index);
		if (item->kind == PAINT_GROUP) {
			depth++;
			if (mapped == 0 && item->transformed)
				mapped = depth;
			continue;
		}
		if (item->kind == PAINT_GROUP_END) {
			if (mapped == depth)
				mapped = 0;
			if (depth != 0)
				depth--;
			continue;
		}
		if (item->image == NULL)
			continue;
		wait = images_mark_slot(&marks, item->image)->wait;
		if (wait == NULL)
			continue;
		if (wait->noted != page->images_svg_note) {
			wait->noted = page->images_svg_note;
			wait->top = item->y;
			wait->bottom = item->y + item->height;
			wait->pinned = item->pin != 0U || mapped != 0;
			continue;
		}
		if (item->y < wait->top)
			wait->top = item->y;
		if (item->y + item->height > wait->bottom)
			wait->bottom = item->y + item->height;
		if (item->pin != 0U || mapped != 0)
			wait->pinned = 1;
	}
	free(marks.slots);
	(void)images_svg_draw_due(page);
}

/*
 * Counts the pixels that came to a picture (or that will not come) for the lists that show it.  A list that left out the
 * other layers of a mask while the picture waited is painted again whole.  So is the page for a style's picture that no
 * list of its own was seen to have: the list of a frame, whose items are not looked at, may have it in a mask.
 */
static void
images_pixels_moved(
	struct page *page,
	struct page_image *image)
{
	/* The lists and scenes made before take the pixels. */
	page->images_pixels_generation++;

	/* One with a mask that waited for them lacks the mask's other layers. */
	if (image->mask_waits || (image->unwatched_use && image->noted == 0U))
		page->paint_pixels_dropped = 1;
	image->mask_waits = 0;
}

/*
 * Notes where the pictures the display list shows stand (its items that name an image, by the bitmap they point at: the extent of the items, and whether
 * one is fixed), and puts the pictures in their tiers.  The items of frames are not looked at (their pictures are not known).
 */
void
page_images_note_list(
	struct page *page)
{
	struct page_image_marks marks;
	struct images_mark_slot *slot;
	const struct paint_item *item;
	struct page_image *image;
	size_t raster;
	size_t index;
	size_t depth;
	size_t mapped;

	if (!page->painted || page->images.count == 0 || !page->images_defer)
		return;
	images_svg_note_list(page);

	/* The table of the raster pictures by bitmap (open addressing, at most half used). */
	raster = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->markup == NULL && !image->inline_svg)
			raster++;
	}
	if (raster == 0)
		return;
	memset(&marks, 0, sizeof(marks));
	marks.capacity = 16U;
	while (marks.capacity < raster * 2U)
		marks.capacity *= 2U;
	marks.slots = calloc(marks.capacity, sizeof(*marks.slots));
	if (marks.slots == NULL)
		return;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->markup != NULL || image->inline_svg)
			continue;
		slot = images_mark_slot(&marks, &image->bitmap);
		slot->bitmap = &image->bitmap;
		slot->image = image;
	}

	/* The extent of each one's items (those in a transformed group are where the transform puts them: taken as on the viewport). */
	depth = 0;
	mapped = 0;
	page->images_note++;
	if (page->images_note == 0U)
		page->images_note++;
	for (index = 0; index < page->paint.items.count; index++) {
		item = wb_vector_at(&page->paint.items, index);
		if (item->kind == PAINT_GROUP) {
			depth++;
			if (mapped == 0 && item->transformed)
				mapped = depth;
			continue;
		}
		if (item->kind == PAINT_GROUP_END) {
			if (mapped == depth)
				mapped = 0;
			if (depth != 0)
				depth--;
			continue;
		}
		if (item->image == NULL)
			continue;
		slot = images_mark_slot(&marks, item->image);
		image = slot->image;
		if (image == NULL)
			continue;
		if (item->masking != 0 && item->image->waiting)
			image->mask_waits = 1;
		if (image->noted != page->images_note) {
			image->noted = page->images_note;
			image->note_top = item->y;
			image->note_bottom = item->y + item->height;
			image->note_pinned = item->pin != 0U || mapped != 0;
			continue;
		}
		if (item->y < image->note_top)
			image->note_top = item->y;
		if (item->y + item->height > image->note_bottom)
			image->note_bottom = item->y + item->height;
		if (item->pin != 0U || mapped != 0)
			image->note_pinned = 1;
	}
	free(marks.slots);

	page->images_tiers_dirty = 1;
	images_classify(page);
}

/* Puts the pictures in their tiers again when the page scrolled by an eighth of the viewport since, or a near one's room was freed. */
void
page_images_tiers_check(
	struct page *page)
{
	double moved;

	/* The inline svg drawings that came near the viewport, while the list they were noted in stands (its boxes do). */
	if (page->images_svg_waiting && page->painted) {
		moved = page->scroll_y - page->images_svg_scroll;
		if (moved < 0.0)
			moved = -moved;
		if (moved * 8.0 >= (double)page->viewport_height && images_svg_draw_due(page) != 0)
			page->images_pixels_generation++;
	}

	if (page->images_held == 0 && page->images_near_running == 0 && page->images_fetching == 0)
		return;
	moved = page->scroll_y - page->images_tier_scroll;
	if (moved < 0.0)
		moved = -moved;
	if (page->images_tiers_dirty || moved * 8.0 >= (double)page->viewport_height)
		images_classify(page);
}

/*
 * Tells when page_images_move is needed next (the page's clock, ms): the earliest time a moving picture on the viewport
 * has something to do.  A frame still being made is not timed, as its thread wakes the page; one made and not taken is
 * due at once.  Returns 1 with *due, or 0 when there is none.  Nothing changes.
 */
int
page_images_next_frame(
	const struct page *page,
	double *due)
{
	const struct page_image *image;
	const struct images_motion *motion;
	double at;
	size_t limit;
	size_t index;
	int may;
	int tier;
	int stage;
	int found;

	/* A page whose pictures cannot move has no time for them. */
	may = images_may_move(page);
	if (!may)
		return 0;

	/* The earliest time among the moving pictures on the viewport. */
	limit = images_frames_limit();
	found = 0;
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		motion = image->motion;
		if (motion == NULL || motion->ended)
			continue;

		/* Only the pictures on the viewport are timed. */
		tier = images_motion_tier(page, image);
		if (tier != IMAGES_TIER_VISIBLE)
			continue;

		/* A clock not begun starts at once; a frame made is due at its time. */
		if (motion->due == 0.0) {
			at = page->now;
		} else if (motion->ready.pixels != NULL) {
			at = motion->due;
		} else if (motion->job != NULL) {
			stage = images_job_stage(motion->job);
			if (stage != IMAGES_JOB_DONE)
				continue;
			at = page->now;
		} else if (page->images_frames_running < limit) {
			at = page->now;
		} else {
			continue;
		}

		/* The earliest of them. */
		if (!found || at < *due)
			*due = at;
		found = 1;
	}

	/* Whether there is one. */
	return found;
}

/*
 * Goes on with the moving pictures: takes the frames the decode threads made, shows those whose time came (in one
 * painting), and asks for the next ones, fairly when there are more than the threads take.  Only the page's thread
 * calls it.
 */
void
page_images_move(
	struct page *page)
{
	struct page_image *image;
	struct images_motion *motion;
	size_t count;
	size_t offset;
	size_t index;
	size_t turn;
	size_t limit;
	int may;
	int tier;
	int turned;
	int unseen;

	/* A page of which nothing is seen lets go of what they work with, the frames made meanwhile too. */
	unseen = images_unseen(page);
	if (unseen) {
		page_images_still(page);
		return;
	}

	/* A page whose pictures cannot move. */
	may = images_may_move(page);
	if (!may)
		return;

	/* Each picture once, from where the last round left off. */
	limit = images_frames_limit();
	count = page->images.count;
	turn = page->images_motion_turn;
	turned = 0;
	for (offset = 0; offset < count; offset++) {
		index = (turn + offset) % count;
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		motion = image->motion;
		if (motion == NULL || motion->ended)
			continue;

		/* A frame the threads made is kept ahead. */
		images_motion_take(page, image);

		/* Far from the viewport it lets go of its working memory, near it only stands. */
		tier = images_motion_tier(page, image);
		if (tier == IMAGES_TIER_FAR) {
			images_motion_rest(image);
			continue;
		}
		if (tier == IMAGES_TIER_NEAR) {
			motion->due = 0.0;
			continue;
		}

		/* The clock starts at the picture shown; the frame ahead is shown when its time comes. */
		if (motion->due == 0.0)
			motion->due = page->now + (double)motion->shown_delay;
		if (motion->ready.pixels != NULL && motion->due <= page->now + IMAGES_FRAME_SLACK_MS)
			images_motion_show(page, image);

		/* Nothing to ask for when the motion ended or a frame is ahead or being made. */
		if (motion->ended || motion->ready.pixels != NULL || motion->job != NULL)
			continue;

		/* The next frame; the first picture the limit leaves out is first next time. */
		if (page->images_frames_running < limit) {
			images_motion_queue(page, image);
		} else if (!turned) {
			page->images_motion_turn = index;
			turned = 1;
		}
	}
}

/* Stops the moving pictures of a page that is not seen: their working memory goes and their clocks start anew. */
void
page_images_still(
	struct page *page)
{
	struct page_image *image;
	size_t index;

	/* Without a moving picture there is nothing to stop. */
	if (page->images_moving == 0)
		return;

	/* Each moving picture. */
	for (index = 0; index < page->images.count; index++) {
		image = *(struct page_image **)wb_vector_at(&page->images, index);
		if (image->motion == NULL)
			continue;

		/* A frame made by now goes too; one still being made is let go when its thread wakes the page. */
		images_motion_take(page, image);
		images_motion_rest(image);

		/* So does the first frame kept for the scripts (a picture that is only far keeps it, as a canvas may draw it each frame). */
		img_bitmap_release(&image->motion->still);
	}
}

/*
 * Finds the picture of a -webkit-cross-fade() value: its two pictures, once
 * both have come, mixed by the share of the second, and kept for the page.
 * Its size is between theirs.  NULL until then, or when it cannot be made.
 */
static const struct img_bitmap *
images_cross_fade(
	struct page *page,
	const struct dom_document *document,
	const struct vm_string *url)
{
	const struct vm_string *from_url;
	const struct vm_string *to_url;
	const struct img_bitmap *from;
	const struct img_bitmap *to;
	struct images_cross_fade *fade;
	struct page_image *part;
	uint64_t from_key;
	uint64_t to_key;
	float share;
	size_t index;
	int error;

	/* The two pictures, loaded as any a style names. */
	error = images_cross_fade_parts(page, url, &from_url, &to_url, &share);
	if (error != 0)
		return NULL;
	from = page_image_by_url(page, document, from_url);
	to = page_image_by_url(page, document, to_url);
	if (from == NULL || to == NULL)
		return NULL;

	/* Their pixels are kept: no item of a list names them (a part that is composed itself is no picture of the table). */
	part = images_of_bitmap(page, from);
	if (part != NULL)
		images_keep_pixels(page, part);
	part = images_of_bitmap(page, to);
	if (part != NULL)
		images_keep_pixels(page, part);
	if (from->waiting || to->waiting || from->pixels == NULL || to->pixels == NULL)
		return NULL;

	/* One composed before of the same pictures. */
	from_key = from->lineage != 0 ? from->lineage : from->serial;
	to_key = to->lineage != 0 ? to->lineage : to->serial;
	for (index = 0; index < page->cross_fades.count; index++) {
		fade = *(struct images_cross_fade **)wb_vector_at(&page->cross_fades, index);
		if (fade->url == url && fade->from == from_key && fade->to == to_key)
			return &fade->bitmap;
	}

	/* A new one, while the page keeps few enough. */
	if (page->cross_fades.count >= IMAGES_CROSS_FADES)
		return NULL;
	fade = calloc(1, sizeof(*fade));
	if (fade == NULL)
		return NULL;
	fade->url = url;
	fade->from = from_key;
	fade->to = to_key;
	error = images_cross_fade_compose(from, to, share, &fade->bitmap);
	if (error == 0)
		error = wb_vector_push(&page->cross_fades, &fade);
	if (error != 0) {
		img_bitmap_release(&fade->bitmap);
		free(fade);
		return NULL;
	}
	return &fade->bitmap;
}

/* Reads the share and the two URLs out of a -webkit-cross-fade() value's text (values.c writes it). */
static int
images_cross_fade_parts(
	struct page *page,
	const struct vm_string *url,
	const struct vm_string **from,
	const struct vm_string **to,
	float *share)
{
	struct wb_units text;
	char fraction[32];
	size_t marks[3];
	size_t found;
	size_t at;
	int error;

	/* Where the NULs are. */
	wb_units_init(&text);
	error = vm_string_append_units(url, &text);
	found = 0;
	for (at = 0; error == 0 && at < text.length && found < 3U; at++) {
		if (text.data[at] != 0)
			continue;
		marks[found] = at;
		found++;
	}
	if (error == 0 && (found != 3U || marks[1] - marks[0] > sizeof(fraction)))
		error = EINVAL;

	/* The fraction, and the URLs as atoms. */
	if (error == 0) {
		for (at = marks[0] + 1U; at < marks[1]; at++)
			fraction[at - marks[0] - 1U] = (char)text.data[at];
		fraction[marks[1] - marks[0] - 1U] = '\0';
		*share = (float)strtod(fraction, NULL);
		*from = vm_atom_from_units(page->heap, text.data + marks[1] + 1U, marks[2] - marks[1] - 1U);
		*to = vm_atom_from_units(page->heap, text.data + marks[2] + 1U, text.length - marks[2] - 1U);
		if (*from == NULL || *to == NULL)
			error = ENOMEM;
	}
	wb_units_release(&text);
	return error;
}

/*
 * Makes the picture of two mixed: at a size between theirs, each stretched to
 * it, the second's share of each pixel, mixed with the alpha weighting the
 * colors.
 */
static int
images_cross_fade_compose(
	const struct img_bitmap *from,
	const struct img_bitmap *to,
	float share,
	struct img_bitmap *out)
{
	float a[4];
	float b[4];
	float mixed[4];
	uint32_t pixel;
	int width;
	int height;
	int channel;
	int x;
	int y;
	int error;

	/* The size between theirs, within the bounds. */
	width = (int)((float)from->width * (1.0f - share) + (float)to->width * share + 0.5f);
	height = (int)((float)from->height * (1.0f - share) + (float)to->height * share + 0.5f);
	if (width <= 0 || height <= 0 || width > IMAGES_CROSS_FADE_SIDE || height > IMAGES_CROSS_FADE_SIDE)
		return EINVAL;
	error = img_bitmap_create(out, width, height);
	if (error != 0)
		return error;

	/* Each pixel, from the two at the same place of their own sizes. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			images_sample(from, ((float)x + 0.5f) * (float)from->width / (float)width - 0.5f,
			    ((float)y + 0.5f) * (float)from->height / (float)height - 0.5f, a);
			images_sample(to, ((float)x + 0.5f) * (float)to->width / (float)width - 0.5f,
			    ((float)y + 0.5f) * (float)to->height / (float)height - 0.5f, b);
			for (channel = 0; channel < 4; channel++)
				mixed[channel] = a[channel] * (1.0f - share) + b[channel] * share;

			/* Back to straight alpha. */
			pixel = (uint32_t)(mixed[0] + 0.5f) << 24;
			for (channel = 1; channel < 4 && mixed[0] > 0.0f; channel++)
				pixel |= (uint32_t)(mixed[channel] * 255.0f / mixed[0] + 0.5f) << (8 * (3 - channel));
			out->pixels[(size_t)y * (size_t)width + (size_t)x] = pixel;
		}
	}

	/* Succeeded: the composed picture. */
	return 0;
}

/* Reads a picture at (u, v) between its pixels: alpha, and red, green and blue premultiplied by it, each 0 to 255. */
static void
images_sample(
	const struct img_bitmap *image,
	float u,
	float v,
	float *premultiplied)
{
	uint32_t pixel;
	float weight;
	float alpha;
	float fx;
	float fy;
	int x0;
	int y0;
	int x;
	int y;
	int corner;
	int channel;

	/* The four pixels around the place, held within the picture. */
	if (u < 0.0f)
		u = 0.0f;
	if (v < 0.0f)
		v = 0.0f;
	x0 = (int)u;
	y0 = (int)v;
	fx = u - (float)x0;
	fy = v - (float)y0;
	for (channel = 0; channel < 4; channel++)
		premultiplied[channel] = 0.0f;
	for (corner = 0; corner < 4; corner++) {
		x = x0 + (corner & 1);
		y = y0 + (corner >> 1);
		if (x >= image->width)
			x = image->width - 1;
		if (y >= image->height)
			y = image->height - 1;
		weight = ((corner & 1) != 0 ? fx : 1.0f - fx) * ((corner >> 1) != 0 ? fy : 1.0f - fy);
		pixel = image->pixels[(size_t)y * (size_t)image->width + (size_t)x];
		alpha = (float)(pixel >> 24);
		premultiplied[0] += alpha * weight;
		for (channel = 1; channel < 4; channel++)
			premultiplied[channel] += (float)((pixel >> (8 * (3 - channel))) & 0xffU) * alpha / 255.0f * weight;
	}
}

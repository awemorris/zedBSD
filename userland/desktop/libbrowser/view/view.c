/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view owns the page shown, its session history, an in-flight load,
 * the scroll, the page's clock and the network through <browser/browser.h>.
 * A file or data: page is read at once; an
 * http or https page after the first is fetched without blocking, and the
 * page shown stays until it has arrived (BROWSER_FETCH_DEFAULT; the other
 * ways of fetching read every page at once, or fetch the first one too).
 * The page's timers run on the monotonic clock from the time the page was
 * made, and a page its scripts or its arriving images changed is laid out
 * and painted again the next time its boxes are needed.  The headless
 * modes settle the view on a virtual clock instead, and draw or dump it.
 * On the caller's GPU the view keeps the renderer (paint/gpu.h) and a
 * framebuffer for each of the caller's image views it drew into.
 *
 * An http or https page that arrived that names scripts (<script src>) or
 * style sheets on the web has them fetched through the loader at once, and
 * is parsed as far as the first of them that has not come (the scripts that
 * came before it run meanwhile, as the parser reaches them), on as they
 * come, so that the parser finds them instead of reading each at once and
 * blocking the caller's window while the network works.  The page is shown
 * once its parse ended, and its sheets came.
 *
 * The caller's input goes to the page as DOM events
 * (page/input.c); the view does the default actions the page's scripts
 * leave uncanceled: scrolling, following a link clicked or activated with
 * Enter, moving the focus with Tab, and the history's, reloading's and
 * stopping's keys and buttons.
 *
 * The caller may also place the scroll itself (a touch
 * screen's scroller, which glides after a flick), learn how far the page
 * scrolls, and have the content drawn shifted past an end of the document
 * (the overscroll of a rubber band), the gap showing the page's canvas.
 */

#include "base/os-file.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "bind/internal.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "canvas/canvas-log.h"
#include "gpu/share.h"
#include "net/net.h"
#include "page/find.h"
#include "page/find-text.h"
#include "page/page.h"
#include "paint/canvas-gpu.h"
#include "paint/gpu.h"
#include "storage/download.h"
#include "storage/instance.h"
#include "storage/queue.h"
#include "view/authenticate.h"
#include "view/clipboard.h"
#include "view/drain.h"
#include "view/front.h"
#include "view/opener.h"
#include "view/remote.h"
#include "view/frames.h"
#include "view/stats.h"
#include "view/video.h"
#include "view/worker.h"
#include "userland/desktop/artwork/compose.h"
#include "userland/desktop/libmedia/media.h"
#include "base/os-error.h"
#include "userland/desktop/portable.h"

#include <browser/browser.h>

#include <errno.h>
#include <math.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The most pages the history remembers (the oldest is forgotten first). */
#define VIEW_HISTORY_MAX	64U

/* The largest body of a form's POST held to be posted again (a larger one is not held). */
#define VIEW_POST_MAX		(16U * 1024U * 1024U)

/* How much of the view a page scroll keeps in view, in pixels. */
#define VIEW_PAGE_OVERLAP	40

/* How far the page may be from where the program placed it (pixels) and still be there, but for the rounding to layout units. */
#define VIEW_PLACE_SLACK	0.25

/* The longest a timer is waited for at once, in milliseconds. */
#define VIEW_WAIT_MAX		60000.0

/* The most UTF-16 units of words browser_view_find takes. */
#define VIEW_FIND_UNITS_MAX	1024U

/* The most places find_next moves in one round. */
#define VIEW_FIND_STEPS_MAX	1000

/*
 * How long one browser_view_process spends on the requests that ended (the
 * scripts that arrived run in their callbacks), in nanoseconds: the rest
 * wait for the next call, so the program draws and takes its input between.
 */
#define VIEW_DISPATCH_NS	50000000U

/* How long the end of a round spends finalizing the dead cells the last collection left (vm_heap_idle_sweep), in microseconds. */
#define VIEW_IDLE_SWEEP_US	1000U

/* How far away the page's next work must be for a collection that is due soon to run at the end of a round, in milliseconds. */
#define VIEW_IDLE_COLLECT_MS	30

/* The same when an input or a frame owed waits for the script thread, in nanoseconds. */
#define VIEW_DISPATCH_BUSY_NS	16000000U

/* The most pages kept for Back and Forward (a page left stays as it was, and comes back at once). */
#define VIEW_KEPT_MAX		3U

/* How long the handlers of a page put away for the history may run in a view of its own threads, in milliseconds. */
#define VIEW_UNLOAD_MS		1000U
/* The session history's navigation types pageswap tells of (the prelude's order). */
#define VIEW_SWAP_PUSH		0
#define VIEW_SWAP_REPLACE	1
#define VIEW_SWAP_RELOAD	2
#define VIEW_SWAP_TRAVERSE	3

/* How long a parsed document waits for its style sheets before it is shown without the ones still on their way, in milliseconds. */
#define VIEW_SHEETS_WAIT_MS	30000U

/* The most layout/checkpoint passes used to drain work released by initial font settlement. */
#define VIEW_SETTLE_ROUNDS 32U

/* How long work under way (a fetch, a frame's load) keeps a settle of a view of its own threads past its budget, in milliseconds. */
#define VIEW_SETTLE_NETWORK_MS	30000.0

/* The largest budget, in milliseconds, that a headless settle accepts. */
#define VIEW_SETTLE_BUDGET_MAX	3600000.0

/* How many of the caller's image views the view keeps a framebuffer for (a swapchain's images, and a few more). */
#define VIEW_FRAMEBUFFERS_MAX	8U

/* How far a press of an arrow key scrolls, in pixels. */
#define VIEW_LINE_SCROLL	40

/*
 * The distance of one notch of a wheel, in the page's pixels (the shell scales
 * a notch to it), which asks one zoom step with Control held; and the most
 * steps one turn asks.
 */
#define VIEW_ZOOM_NOTCH		100.0
#define VIEW_ZOOM_TURN_MOST	8

/* How far the pointer may move between a press and its release for a click, in pixels. */
#define VIEW_CLICK_SLOP		4.0f

/* How soon (nanoseconds) and how near (pixels) a press must follow the one before for a click in a row, and how many count. */
#define VIEW_CLICKS_NS		500000000U
#define VIEW_CLICKS_SLOP	2.0f
#define VIEW_CLICKS_MAX		3

/* How much room is kept around an element the focus scrolls into view, in pixels. */
#define VIEW_FOCUS_MARGIN	16

/* How far past an end the caller may shift the content, as a share of the view's height. */
#define VIEW_OVERSCROLL_MAX	1.0f

/* Where a scroll to an end of the document goes. */
#define VIEW_SCROLL_TOP		0
#define VIEW_SCROLL_BOTTOM	1

/*
 * How long a frame of another agent has to say whether something in it moves for the program's scroll gesture before the
 * page's scroll is the gesture's, in nanoseconds (shorter than the program waits for the view: a frame whose thread is busy
 * must not let the program take the question for the page's own).
 */
#define VIEW_SCROLL_FRAME_NS	100000000U

/* The longest code of a key (KeyboardEvent.code) whose keydown is kept for its release, with its NUL. */
#define VIEW_KEY_CODE_MAX	32U

/*
 * How the document being fetched is read: no head yet, a head whose document may be read as it comes, being parsed as it
 * comes, read whole at its end, a response whose first bytes tell whether it is saved, or one the downloads take.
 */
#define VIEW_ARRIVAL_AWAITED	0
#define VIEW_ARRIVAL_HEAD	1
#define VIEW_ARRIVAL_PARSING	2
#define VIEW_ARRIVAL_WHOLE	3
#define VIEW_ARRIVAL_SNIFF	4
#define VIEW_ARRIVAL_SAVE	5

/* How many bytes of a document tell whether it starts with a byte order mark. */
#define VIEW_ARRIVAL_DECIDE	3U

/* What a history step was when it was left (history_marks): its document had been touched, or the program's Back and Forward pass over it. */
#define VIEW_MARK_TOUCHED	1U
#define VIEW_MARK_SKIP		2U

/* How a page is reached: a new step of the history, a step already in it, or a new page in place of the step shown (location.replace). */
enum view_step {
	VIEW_STEP_NEW,
	VIEW_STEP_KEEP,
	VIEW_STEP_REPLACE
};

/* The keys with a default action, by what the action is. */
enum view_key {
	VIEW_KEY_OTHER,
	VIEW_KEY_BACK,
	VIEW_KEY_FORWARD,
	VIEW_KEY_REFRESH,
	VIEW_KEY_STOP,
	VIEW_KEY_R,
	VIEW_KEY_TAB,
	VIEW_KEY_ENTER,
	VIEW_KEY_LEFT,
	VIEW_KEY_RIGHT,
	VIEW_KEY_UP,
	VIEW_KEY_DOWN,
	VIEW_KEY_PAGE_UP,
	VIEW_KEY_PAGE_DOWN,
	VIEW_KEY_SPACE,
	VIEW_KEY_HOME,
	VIEW_KEY_END
};

/* A DOM key name with a default action, and which action. */
struct view_key_name {
	const char *name;
	int key;
};

/*
 * A framebuffer the view made over one of the caller's image views, at the
 * size it was made for, in the renderer's pass.  It lives until the caller
 * has the view forget its targets, or the renderer is made again.
 */
struct view_framebuffer {
	VkImageView image_view;
	uint32_t width;
	uint32_t height;
	VkFramebuffer framebuffer;
};

/*
 * An offscreen image of the engine's own: the renderer's device and image,
 * made by browser_offscreen_create and ended by browser_offscreen_destroy.
 */
struct browser_offscreen {
	struct paint_offscreen offscreen;
};

/*
 * One parser-blocking script fetched before its document is parsed
 *: the view it is for, its location, its request (NULL once it
 * ended), how it ended (0, or an errno value) and the bytes it brought.
 */
/*
 * A page kept for Back and Forward: the page as it was left, the step of
 * the history it is, its scroll, its clock's start and when it was left
 * (its clock goes on from there when it comes back).
 */
struct view_kept {
	struct page *page;
	size_t index;
	layout_unit scroll_y;
	/* The device pixels in a CSS pixel the page was left at. */
	double device_scale;
	uint64_t page_epoch;
	uint64_t left_at;
};

/*
 * What a step of the history left holds for a document loaded for it again,
 * when no page is kept for it: the entries its document held (NULL: none
 * worth handing over) and where it was scrolled, in CSS pixels, as the view's
 * scale may change meanwhile.  url is the location that document was at, which
 * a redirect may have made another than the step's.  It lasts until the step's
 * page is shown or the step goes.  A document not shown yet that reloads itself
 * hands its own on the same way, and reloaded says whether it had taken those
 * of the document shown.
 */
struct view_left {
	char *url;
	struct bind_history_copy *copy;
	double scroll_x;
	double scroll_y;
	int reloaded;
	int valid;
};

/*
 * What a form's POST sent: its body and Content-Type, the origin it was posted
 * from (NULL: the program's own), the Referer and its policy.  A step holds it
 * while its page is what that POST brought (posted nonzero), so that a reload
 * by the page's script posts it again as it was posted first; post is NULL when
 * the body was not held, and such a page is never asked for again.
 */
struct view_post {
	struct bind_post *post;
	char *initiator;
	char *referrer;
	int policy;
	int posted;
};

/*
 * The entries of a document replaced at one of its steps that were before or
 * after the one replaced, which become a step of their own before or after the
 * new document's: what a step left holds, its location, Referer and window
 * name, whether it is a POST's, and the number of the entries (0: none).
 */
struct view_part {
	struct view_left left;
	char *location;
	char *referrer;
	char *name;
	int posted;
	uint32_t entries;
};

/*
 * A document not shown yet whose script started another load: it is kept
 * while that load runs, for a response that brings no document, and nothing of
 * it runs meanwhile.  url is its final URL, path the location its load was
 * asked for, step and index how it joins the history, parsing whether its
 * parse was not at its end, post what its own load posted, and the last two
 * what view_navigate noted of that load.
 */
struct view_aside {
	struct page *page;
	char *url;
	char *path;
	struct view_post post;
	size_t index;
	int step;
	int parsing;
	int leaving_scripted;
	int leaving_program;
};

struct view_prefetch_script {
	struct browser_view *view;
	char *location;
	char *final_url;
	struct net_request *request;
	/* Its place in the lists of the scan that named it (view->scan). */
	size_t entry;
	/* Where its tag starts in the document, whether only the end of the parse needs it (a deferred script), and whether it ended. */
	size_t offset;
	int late;
	int arrived;
	/* A preload (late is PAGE_SCAN_PRELOAD) the page keeps a place for while it is on its way (NULL once it ended or the page let it go). */
	struct page_prefetched *pending;
	/* What it is fetched for (a NET_FETCH_*). */
	int kind;
	/* The CORS mode it is fetched in (a PAGE_CORS_*), and the origin a CORS one is asked from (NULL for none). */
	int cors;
	char *cors_origin;
	/* The next of the view's preloads kept for a page after its load let the list of the load go (view->preloads). */
	struct view_prefetch_script *next;
	int error;
	int status;
	/* The redirects of the fetch that changed origin. */
	int origin_changes;
	/* Set when a CORS redirect tainted the request origin to opaque ("null"). */
	int origin_tainted;
	struct wb_buffer mime;
	struct wb_buffer headers;
	struct wb_buffer bytes;
	/* When the steps of the fetch happened, for the page's resource timeline. */
	struct net_timing timing;
};

/*
 * A view: the page shown and its location, the history of locations
 * (index is the one shown), how far the page is scrolled (layout units),
 * how far the caller shifts the content past an end (overscroll_y, layout
 * units, positive down; the drawing's alone, zero on a new page),
 * the view's size and whether the page was laid out at another size
 * or color scheme (resized), the color scheme (dark nonzero for the dark
 * one, which every page of the view is told), the fonts and the sans font's companions, the stack frame
 * the pages' heaps scan up to, the clock's time when the page shown (page_epoch) and the page being made
 * (open_epoch) began, how pages are fetched, the loader (NULL when every
 * page is read at once), the page being fetched (its location and how it
 * joins the history; NULL when none), the title shown, and the callbacks.
 * instance is the instance the view belongs to (the program's, or the
 * process's default), which counts it among its views; session_areas
 * holds the sessionStorage areas of the view's pages and their frames
 * (struct storage_area pointers of page/storage.c), which last as long as
 * the view, as a top-level browsing context's do; storage_told says the
 * view has told its console that the storage could not save.
 *
 * On the GPU: the caller's device (has_device says the caller lent one),
 * the renderer on it (opened at the first drawing, for the target's format
 * and final layout; gpu_open says it is), the framebuffers made for the
 * caller's image views (oldest first), and the Vulkan call that failed
 * last.  In a view of its own threads these are the drawing thread's, as
 * are the drawing's own text system (render_text, opened at the first
 * drawing on the view's fonts, its web faces on the committed frame's
 * font files) and the committed frame it drew last (drawn, kept until the
 * next drawing, since the recorded work may still read what it uploaded);
 * render_lock is held across a drawing, so that the drawing calls of
 * several threads take turns.  scene is the script thread's: the scene
 * made last from the page's display list, and the number of that list.
 *
 * The input: where the pointer is (pointer_inside says it is over the
 * view), the button pressed last and where (press_button is -1 when none
 * or after a release; the next release nearby is a click), the buttons
 * held down (buttons_down: the DOM's bit for each), and whether the
 * caller's program has the
 * focus (a new page starts with it).  page_serial counts the pages shown,
 * which with the document's compose_session and the changes of a frame's
 * field (view_remotes_text_changes) makes the text input's session
 * (browser_view_text_session).  The page's answers to the fingers
 * that went down (touch_answers, a ring that touch_answer_next counts the
 * places of) are kept for browser_view_touch_action.
 */
/* How many fingers' frames the view remembers (the newest replace the oldest). */
#define VIEW_TOUCH_FRAMES	16U

/* The frame of another agent a finger went down into (0: the page), by the finger's number. */
struct view_touch_frame {
	uint32_t contact;
	uint64_t frame;
};

/* A request for an authenticator the program has not answered: its number and the window that asked. */
struct view_authentication {
	struct view_authentication *next;
	uint64_t id;
	struct bind_window *window;
};

/*
 * What a drawing's glyph cache is forgotten past (view_trim_glyphs): the
 * bytes the glyphs of one drawing took, measured after the cache was last
 * forgotten (0: not measured for the page shown); whether it was forgotten
 * before the drawing done last, so that it holds that drawing's glyphs alone
 * (fresh); and the page the measure is of (the view's page_serial).
 */
struct view_glyph_budget {
	size_t frame_bytes;
	int fresh;
	uint32_t page_serial;
};

struct browser_view {
	struct page *page;
	char *path;
	char *history[VIEW_HISTORY_MAX];
	/* The URL each step's page was reached from (NULL: none), to send the same Referer again on Back, Forward and reload. */
	char *history_referrer[VIEW_HISTORY_MAX];
	/* The window name each step was left with (NULL: none), which its document loaded again has. */
	char *history_name[VIEW_HISTORY_MAX];
	/* What brought each step's page when a POST did, which is never asked for again without its body being sent anew. */
	struct view_post history_post[VIEW_HISTORY_MAX];
	/*
	 * The question asked of the program of a reload that would send a POST again
	 * (0: none) and the number of the last one, the step it was asked of and what
	 * that step sends.
	 */
	uint64_t resubmit_id;
	uint64_t resubmit_serial;
	size_t resubmit_index;
	const struct bind_post *resubmit_post;
	/* How many entries of the session history each step's document has (its pushState entries and frames' steps). */
	uint32_t history_entries[VIEW_HISTORY_MAX];
	/* What each step left holds (valid 0: never left, or shown again since); a record moves and goes with its step. */
	struct view_left history_left[VIEW_HISTORY_MAX];
	/* Each step's VIEW_MARK_*, set as it is left (0: not left, or left untouched and not to be passed over). */
	uint8_t history_marks[VIEW_HISTORY_MAX];
	size_t history_count;
	size_t history_index;
	/* The view begins with about:blank for a page that reaches it, whose place the next document takes (until one did). */
	int blank_begin;
	/* How many times the view came to a new entry of its history (browser_view_visit). */
	uint64_t visits;
	layout_unit scroll_y;
	/* How far the scroll moved with the content it shows, all its life (CSS pixels, browser_view_scroll_held). */
	double scroll_held;
	layout_unit overscroll_y;
	unsigned width;
	unsigned height;
	/* The device pixels in a CSS pixel (1 at first). */
	double device_scale;
	int resized;
	int dark;
	/* Whether the program's window is fullscreen (browser_view_set_fullscreen), for the pages' display-mode. */
	int window_fullscreen;
	/* The program's user cannot see the view (browser_view_set_visible): its pages are hidden and no frame is committed. */
	int hidden;
	/* The screen's size in CSS pixels the program told (0 and 0: not known). */
	unsigned screen_width;
	unsigned screen_height;
	struct text_font_paths fonts;
	struct text_font_companions companions;
	const void *stack_base;
	uint64_t page_epoch;
	uint64_t open_epoch;
	enum browser_fetch fetch;
	struct net_loader *loader;
	/* The requests kept alive that the view's pages left (freed once the loader is gone). */
	struct script_left left;
	struct net_request *pending;
	char *pending_path;
	/* The location of a load stopped while no page was shown yet, which a reload asks for again (NULL: none). */
	char *stopped_path;
	/* When (wb_stats_now_us) the load in flight was asked for: the new page's time 0. */
	int64_t pending_began_us;
	/* What the loader noted of the arrived document's fetch, for its navigation entry. */
	struct net_timing arrived_timing;
	/* The URL of the document the load in flight was started from (NULL: none); its page reads it for document.referrer. */
	char *pending_referrer;
	/*
	 * The form-action rules of the navigation being started (borrowed for that call alone; NULL: none), and those
	 * of the load in flight, which its redirects and its arrival are asked of.
	 */
	const char *navigation_rules;
	char *pending_rules;
	/* The referrer policy that load's request is made with (a NET_REFERRER_*), for document.referrer too. */
	int pending_referrer_policy;
	/* What the load in flight posts, which the step its page joins takes (nothing held for a GET). */
	struct view_post pending_post;
	/*
	 * What a document not shown yet that reloads itself hands on, held while the reload is started, and by the load
	 * it becomes until that load's page takes it (valid 0: none).
	 */
	struct view_left navigation_left;
	struct view_left pending_left;
	/* Whether the navigation being started is one a script asked for without a user's activation (its request carries no Sec-Fetch-User). */
	int navigation_scripted;
	/* Whether such a navigation may still use a text directive (bind_navigation_text_token). */
	int navigation_token;
	/* Whether it is the program's own (a location typed, a bookmark), and how the load in flight was started, for its directive. */
	int navigation_program;
	struct page_text_arrival pending_text_arrival;
	/*
	 * The page_serial of the page shown while the navigation being started is one its script or a link of it asked for
	 * (0: it is not), and that of the load in flight: a window.stop() of that page gives the load up.
	 */
	uint64_t navigation_starter;
	uint64_t pending_starter;
	/* navigation_scripted of the navigation started last, which marks the step it leaves once its page arrives. */
	int leaving_scripted;
	/* navigation_program of the navigation started last: a push or a replace of the program's own makes no view transition. */
	int leaving_program;
	/* Whether it is one that asks the server again rather than taking the kept response (a reload, or a refresh of the location itself). */
	int navigation_revalidate;
	/* Whether the navigation being started loads the page shown again (the new page takes its scroll), and the load in flight's. */
	int navigation_reload;
	/*
	 * The entry, numbered among its document's own, that a step gone to is loaded for (the new page takes it as its
	 * current one; -1: the one the step was left at), and the load in flight's.
	 */
	int navigation_entry;
	int pending_entry;
	int pending_step;
	int pending_reload;
	/* Whether the load in flight is a reload for its document's navigation entry (also one a document not shown yet asked of itself). */
	int pending_revalidate;
	/* The history destination is published only when this pending page commits. */
	size_t pending_index;
	/*
	 * The document that arrived and is parsed as far as the scripts and
	 * sheets it names allow (NULL when none): its page, its final URL, whether
	 * its text may be fed in pieces, and the page whose feed is running now
	 * (NULL when none; the page waiting for its sheets too while its timers
	 * run; parsing_dead is that page once a stop or a new load let go of it
	 * there: it is destroyed when they return, and a page let go of that is
	 * not being fed goes at once).  prefetches are the scripts and sheets
	 * fetched ahead (struct view_prefetch_script *), prefetch_waiting how
	 * many of them have not ended.  pending_path and
	 * the history's step stay the page's until it is shown.
	 */
	struct page *parsing;
	char *parsing_url;
	int parsing_pieces;
	/*
	 * How the document being fetched is read as it comes (a VIEW_ARRIVAL_*):
	 * its bytes until its page is made (arriving), with the Content-Type and
	 * URL of its head; the scan of what came, whose resources are fetched as
	 * it names them (scanning while it holds anything, scan_taken its entries
	 * taken so far); whether the parsing page has the whole document
	 * (source_complete); and else the last "<" the scan has read, where the
	 * feed may be cut (arrival_cut), looked for up to arrival_cut_to.
	 */
	int arrival;
	struct wb_buffer arriving;
	struct wb_buffer arriving_mime;
	char *arriving_url;
	struct page_scan scan;
	int scanning;
	size_t scan_taken;
	int source_complete;
	size_t arrival_cut;
	size_t arrival_cut_to;
	struct page *parsing_feeding;
	struct page *parsing_dead;
	struct wb_vector prefetches;
	/*
	 * The preloads of pages whose load is over or gone, still on their way
	 * to a script that page adds: the page's end or the preload's own end
	 * lets each go (a new load does not, as the page it was for may stay).
	 */
	struct view_prefetch_script *preloads;
	size_t prefetch_waiting;
	struct wb_buffer title;
	/* The document's generation when the title was taken last; a change of it may have changed the title. */
	uint32_t title_generation;
	struct browser_callbacks callbacks;
	struct browser_gpu device;
	int has_device;
	struct paint_gpu gpu;
	int gpu_open;
	/*
	 * Whether the frame recorded last was submitted (browser_view_submitted: 1 or 0, PAINT_GPU_UNREPORTED when the
	 * caller did not say), and how far a test turns the page's turned groups (browser_view_turn_groups).
	 */
	int gpu_submitted;
	float turn_degrees;
	VkFormat gpu_format;
	VkImageLayout gpu_layout;
	struct view_framebuffer framebuffers[VIEW_FRAMEBUFFERS_MAX];
	size_t framebuffer_count;
	struct browser_gpu_failure failure;
	struct wb_mutex render_lock;
	struct text_system render_text;
	int render_text_open;
	/*
	 * When the glyphs of the drawing text system (the drawing thread's, or a drawing of the caller's thread of a list
	 * holding pictures), and of the page's (the other drawings of the caller's thread), are forgotten.
	 */
	struct view_glyph_budget render_budget;
	struct view_glyph_budget page_budget;
	/* The generation of the text system whose glyphs the GPU's atlas holds now (0: none yet). */
	uint64_t gpu_text_generation;
	struct view_commit *drawn;
	/* What the drawing of drawn resolved of its frames of other agents (kept with it). */
	struct paint_drawing drawn_frames;
	int drawn_frames_set;
	/*
	 * The filtered boxes the last drawing on the GPU left out for lack of room (paint_gpu_filters_left), and what it
	 * drew: the frame, the scroll, the rolled scroller's scroll and the target's size.
	 */
	size_t filters_left;
	uint64_t filters_frame;
	layout_unit filters_scroll;
	layout_unit filters_roll;
	VkExtent2D filters_extent;
	/* When the last move of a drawn scroller whose wait was counted was queued (the drawing thread's). */
	int64_t roll_drawn_us;
	/* The picture the CPU drew last of a scene that may be drawn again in part, the scene (held) and the scroll it was drawn at. */
	struct paint_bitmap cpu_kept;
	struct paint_scene *cpu_kept_scene;
	layout_unit cpu_kept_scroll_y;
	layout_unit cpu_kept_pin_scroll;
	layout_unit cpu_kept_roll_y;
	int cpu_kept_roll_set;
	/* The frame of another agent the mouse's press went into, which has the mouse while a button is held (0: the page has it). */
	uint64_t press_frame;
	/* When the program handed over the input that runs now, which waited for the view's own thread (0: it did not wait). */
	int64_t input_us;
	/* The movements the move of the pointer that runs now merged (NULL: none), owned by the mailbox entry that runs. */
	const struct bind_move *moves;
	size_t move_count;
	/* Who the keys go to (view_focus_settle): the frame of another agent (0: the page), the origin of the page's document that has them, and when that last changed. */
	uint64_t owner_frame;
	struct bind_origin owner_origin;
	int64_t owner_since_us;
	/*
	 * The last keydown a document heard, so that its release reaches the same
	 * one (view_key_release): the key's code (empty: none), the frame of
	 * another agent it went to (0: the page) with the documents of another
	 * agent its iframe was given then (view_remotes_moves), and for the page
	 * the origin of the document and the pages shown before it.
	 */
	char down_code[VIEW_KEY_CODE_MAX];
	uint64_t down_frame;
	uint32_t down_moves;
	struct bind_origin down_origin;
	uint32_t down_serial;
	/* The frame of another agent the mouse's last input went to (0: the page), which is told when the mouse leaves it. */
	uint64_t hover_frame;
	struct paint_scene *scene;
	uint64_t scene_generation;
	float pointer_x;
	float pointer_y;
	int pointer_inside;
	/* Whether that place is a tap's, whose finger is gone: what comes under it is not told of a pointer. */
	int pointer_tapped;
	int press_button;
	unsigned buttons_down;
	/* The mouse's buttons whose press was given up for a drag (view_press_give_up): their releases are nobody's. */
	unsigned buttons_given_up;
	/*
	 * The view's own drag (browser_view_drag_*): the page it was taken from
	 * (NULL: no drag, or another page is shown since) and the forms dragged.
	 */
	struct page *drag_page;
	struct bind_clipboard_data drag_forms;
	struct view_touch_answer touch_answers[VIEW_TOUCH_ANSWERS];
	unsigned touch_answer_next;
	/* Where each finger that went down went (a ring that touch_frame_next counts the places of), which its later input and its tap follow. */
	struct view_touch_frame touch_frames[VIEW_TOUCH_FRAMES];
	unsigned touch_frame_next;
	struct view_scroll_answer scroll_answers[VIEW_SCROLL_ANSWERS];
	unsigned scroll_answer_next;
	/*
	 * The program's scroll gesture whose beginning a frame of another agent is asked about: the frame (0: none is), the
	 * gesture, when the answer is waited for no longer (wb_os_monotonic_ns) and its beginning; and whether an answer was
	 * kept that the program was not given yet.
	 */
	uint64_t scroll_frame;
	uint32_t scroll_frame_gesture;
	uint64_t scroll_frame_until;
	int scroll_frame_answered;
	float scroll_begin_x;
	float scroll_begin_y;
	float scroll_begin_dx;
	float scroll_begin_dy;
	/* The program's scroll gesture that began last is a touch pad's. */
	int scroll_begin_pad;
	float press_x;
	float press_y;
	/* The view's place of the last press of the secondary button, which the program is told for its menu. */
	float menu_x;
	float menu_y;
	/* The mouse's last press (its button, modifiers, place and time), the count of the clicks in a row it made, and the count the press or release under way tells the page. */
	int clicks_button;
	uint32_t clicks_modifiers;
	float clicks_x;
	float clicks_y;
	uint64_t clicks_ns;
	int clicks_last;
	int clicks;
	int has_focus;
	/* What the keys type into the view's text input (browser_view_text_mode), which each page shown is told. */
	unsigned text_mode;
	uint32_t page_serial;
	struct browser_instance *instance;
	struct wb_vector session_areas;
	int storage_told;
	/* Ended requests whose callbacks the last browser_view_process left for the next one. */
	int dispatch_left;
	/*
	 * A document that arrived and was parsed, which waits for its style
	 * sheets before its scripts after the parse run and it is shown (NULL
	 * for none): its final URL, how it joins the history, and since when
	 * it waits.  pending_path stays the load's until it is shown.
	 */
	struct page *finishing;
	/* The document not shown yet that the load in flight was started from (page NULL: none). */
	struct view_aside aside;
	/* Set while the navigation being started is one the document being made asked for, which is then kept aside. */
	int navigation_aside;
	/* The page published to the window registry and not yet shown (NULL: none); only compared by address. */
	struct page *opener_page;
	/* The published page whose first scripts run inside the call that loads it (NULL: none). */
	struct page *opener_running;
	char *finishing_url;
	/* Whether the document that arrived last came with no-store, the sandboxing flags its headers set, and the pages kept for Back and Forward, the oldest first. */
	int arrived_no_store;
	/* Whether a POST brought it (after its redirects). */
	int arrived_posted;
	/* The status code of the document's response (0: none). */
	int arrived_status;
	unsigned arrived_sandbox;
	/* What the window registry is to be told of the document that is arriving (until its response is read, one that a redirect with a policy led to). */
	struct page_opener arrived_opener;
	/*
	 * A view opened for a page's request: the sandboxing flags its documents are born in, and the name its window has
	 * until its first document is shown (NULL once shown, or for none); the documents after it take it from the page shown.
	 */
	unsigned open_sandbox;
	char *open_name;
	/* BROWSER_POPUP_OPENER=0: the pages of the view reach no other window. */
	int opener_off;
	/*
	 * The Blob of the object URL the view was opened at for a page's request, kept to load it again (NULL for
	 * none); opening is set while browser_view_open loads the location the program gave it.
	 */
	struct wb_instance_blob *opened_blob;
	int opening;
	/* Set by view_load_blob when the Blob went to the downloads, so that view_open_page says the load became one. */
	int blob_downloaded;
	/* The header lines of the document that arrived last (one "Name: value" and LF each), which its Content-Security-Policies are read from when its page is made (NULL for none). */
	char *arrived_headers;
	size_t arrived_headers_length;
	struct view_kept kept[VIEW_KEPT_MAX];
	size_t kept_count;
	/* The page shown heard that the view closes (view_close_page): it does not hear it twice. */
	int page_closed;
	int finishing_step;
	size_t finishing_index;
	uint64_t finishing_since;
	/* The front of a view of its own threads (NULL for a view of the caller's), set once before the program has the view. */
	struct view_front *front;
	/*
	 * The requests for an authenticator the program has not answered (on the thread that runs the page; the frames of
	 * other agents keep their own), and the last number, which any thread of the view takes from.
	 */
	struct view_authentication *authentications;
	unsigned next_authentication;
	/* The last number given to a request for files (on the thread that runs the page). */
	uint64_t file_requests;
	/* The clipboard: the paste or the cut under way and the input held meanwhile (on the thread that runs the page). */
	struct view_clipboard clipboard;
	/* The distance the wheel has turned with Control held that is not a zoom step yet (on the thread that runs the page). */
	double zoom_rest;
	/*
	 * What the search in the page looks for (browser_view_find), and the
	 * page it last searched, compared only: a page shown anew is told of
	 * again (on the thread that runs the page).
	 */
	struct page_find_ask find;
	const struct page *find_page;
	/*
	 * The view's diagnostic counters (browser_view_stats): changed
	 * atomically by the view's threads, except the scripts' table, which
	 * stats_lock guards.
	 */
	struct view_stats stats;
	struct wb_mutex stats_lock;
	/* The board of the video layers (NULL for a view of the caller's thread), made with the front and ended with the view. */
	struct view_video *video;
	/*
	 * The longest side at which the canvases of the view's pages record their drawing for the GPU to draw
	 * (paint_gpu_canvas_edge; 0 without a GPU that draws them), changed atomically: the pages' threads read it.
	 */
	unsigned canvas_edge;
};

/*
 * The DOM key names with a default action.  The table is constant for the
 * life of the program and ends with a NULL name.
 */
static const struct view_key_name view_key_names[] = {
	{ "BrowserBack", VIEW_KEY_BACK },
	{ "BrowserForward", VIEW_KEY_FORWARD },
	{ "BrowserRefresh", VIEW_KEY_REFRESH },
	{ "F5", VIEW_KEY_REFRESH },
	{ "BrowserStop", VIEW_KEY_STOP },
	{ "Escape", VIEW_KEY_STOP },
	{ "r", VIEW_KEY_R },
	{ "R", VIEW_KEY_R },
	{ "Tab", VIEW_KEY_TAB },
	{ "Enter", VIEW_KEY_ENTER },
	{ "ArrowLeft", VIEW_KEY_LEFT },
	{ "ArrowRight", VIEW_KEY_RIGHT },
	{ "ArrowUp", VIEW_KEY_UP },
	{ "ArrowDown", VIEW_KEY_DOWN },
	{ "PageUp", VIEW_KEY_PAGE_UP },
	{ "PageDown", VIEW_KEY_PAGE_DOWN },
	{ " ", VIEW_KEY_SPACE },
	{ "Home", VIEW_KEY_HOME },
	{ "End", VIEW_KEY_END },
	{ NULL, VIEW_KEY_OTHER }
};

/* What the console is told of a page a form's POST brought, which is not sent again. */
static const char view_resend[] = "The page is the answer to a form that was sent; it is not sent again.";

/* What the console says of a download the sandbox of the page refuses. */
static const char view_download_refused[] = "a download was refused: the frame is sandboxed without 'allow-downloads'";

/*
 * The names of a navigation's marks in browser_view_stats, in the order of
 * enum view_mark.  The strings are static: the program holds the pointers.
 */
static const char *const view_mark_names[] = {
	"mark.first_byte.us",
	"mark.parse_end.us",
	"mark.dcl.us",
	"mark.load.us",
	"mark.commit_first.us",
	"mark.commit_text.us",
	"mark.commit_contentful.us",
	"mark.present_first.us"
};

_Static_assert(sizeof(view_mark_names) / sizeof(view_mark_names[0]) == VIEW_MARKS, "every mark has a name");

static int view_dimensions(unsigned width, unsigned height);
static void view_stats_put(struct browser_stats *stats, const char *name, int64_t value);
static int view_pixels(const uint32_t *pixels, unsigned width, unsigned height, size_t stride);
static int view_target(const struct browser_target *target);
static uint64_t view_clock(void);
static double view_since(uint64_t epoch);
static int view_navigate(struct browser_view *view, const char *path, int step, size_t history_index, const char *referrer, int policy, const char *initiator, const struct bind_post *post);
static void view_warn_insecure_post(struct browser_view *view, const char *initiator, const char *path);
static int view_keeps_page(struct browser_view *view, const struct net_response *response, const char *url, const char **reason, int *download);
static void view_download(struct browser_view *view, const struct net_response *response, const char *url, struct wb_buffer *body);
static int view_follow(struct browser_view *view, const char *target, int from_page, const char *referrer, int policy, const char *initiator, const struct bind_post *post);
static void view_script_navigation(struct browser_view *view);
static void view_history_go(struct browser_view *view, int entries);
static int view_history_find(const struct browser_view *view, int entries, size_t *index, uint32_t *entry);
static void view_history_reach(const struct browser_view *view, struct view_reach *reach);
static int32_t view_history_back(const struct browser_view *view, const struct view_reach *reach, int touched);
static int32_t view_history_forward(const struct browser_view *view, const struct view_reach *reach, int touched);
static int view_history_touched(const struct browser_view *view);
static void view_history_mark(struct browser_view *view, int fresh);
static int view_step_go(struct browser_view *view, size_t index, uint32_t entry);
static int view_resend_post(struct browser_view *view, const char *url, int step, size_t history_index);
static void view_resubmit_ask(struct browser_view *view, size_t index);
static void view_resubmit_drop(struct browser_view *view);
static void view_resubmit_forget(struct browser_view *view, size_t index);
static void view_history_give(const struct browser_view *view, struct page *page, int step, size_t history_index);
static void view_history_truncate(struct browser_view *view);
static void view_history_release(struct browser_view *view, size_t index);
static void view_history_move(struct browser_view *view, size_t to, size_t from, size_t count);
static void view_history_forget_oldest(struct browser_view *view);
static size_t view_history_insert(struct browser_view *view, size_t index);
static int view_history_splits(const struct browser_view *view, const struct page *page, int step, size_t history_index);
static void view_part_take(struct browser_view *view, struct page *page, int side, struct view_part *part);
static void view_part_put(struct browser_view *view, size_t index, struct view_part *part, uint8_t mark);
static int view_history_take(struct browser_view *view);
static void view_script_navigation_of(struct browser_view *view, struct page *page, const char *from, int step, size_t history_index);
static void view_parse_navigation(struct browser_view *view);
static void view_end_loader(struct browser_view *view);
static void view_script_open(struct browser_view *view);
static void view_blank_step(const struct browser_view *view, int *step, size_t *history_index);
static void view_script_fullscreen(struct browser_view *view);
static void view_fullscreen_left(struct browser_view *view);
static int view_start_request(struct browser_view *view, const char *path, int step, size_t history_index, const char *referrer, int policy, const char *initiator, const char *method, const char *content_type, const unsigned char *body, size_t body_length);
static int view_open_options(struct browser_view *view, const struct browser_view_options *options);
static void view_open_release(struct browser_view *view);
static void view_finish_check(struct browser_view *view);
static void view_keep(struct browser_view *view, struct page *page, size_t index);
static int view_bridged(struct browser_view *view);
static struct view_workers *view_page_workers(struct browser_view *view);
static void view_kept_remove(struct browser_view *view, size_t slot, int destroy);
static int view_restore(struct browser_view *view, size_t index);
static int view_make_page(struct browser_view *view, int64_t began_us, struct page **page);
static int view_paint_follow_asked(void);
static int view_open_page(struct browser_view *view, const char *path, int step, size_t history_index, const char *initiator, struct page **page);
static void view_note_text_arrival(const struct browser_view *view, int step, const char *initiator, struct page_text_arrival *arrival);
static int view_url_plain(const char *url, char **plain);
static void view_tell_load(struct browser_view *view, int status, const char *url, int error, const char *reason);
static const char *view_navigation_type(int step, int revalidate);
static int view_load_blob(struct browser_view *view, struct page *page, const char *location, int step);
static int view_blob_opened(const struct browser_view *view, const char *path, int step);
static int view_blob_origin_is(const char *url, const char *origin);
static int view_hold_blob(struct browser_view *view, const struct bind_open_request *asked, struct wb_buffer *referrer, uint64_t *serial);
static void view_restore_give(struct browser_view *view, struct page *page, int reload, const char *url, int step, size_t history_index, int whole, int entry);
static void view_left_give(struct browser_view *view, struct page *page, const char *url, int step, size_t history_index, int whole, int entry);
static void view_left_hold(struct browser_view *view, struct page *page, size_t index);
static void view_left_release(struct browser_view *view, size_t index);
static void view_left_fill(struct browser_view *view, struct page *page, struct view_left *left);
static void view_left_drop(struct view_left *left);
static void view_post_hold(struct browser_view *view, const char *initiator, const char *referrer, int policy, const char *content_type, const unsigned char *body, size_t length);
static void view_post_release(struct view_post *held);
static int view_same_location(const char *first, const char *second);
static int view_show_page(struct browser_view *view, struct page *page, const char *path, int step, size_t history_index);
static void view_page_adopt(struct browser_view *view, struct page *page);
static void view_page_visible(struct browser_view *view, struct page *page);
static int view_start_load(struct browser_view *view, const char *path, int step, size_t history_index, const char *referrer, int policy, const char *initiator);
static void view_document_arrived(void *context, struct net_request *request);
static void view_document_progress(void *context, struct net_request *request);
static void view_document_none(struct browser_view *view, int error, const char *reason);
static void view_document_downloaded(struct browser_view *view);
static void view_aside_take(struct browser_view *view, struct view_aside *aside);
static void view_aside_return(struct browser_view *view);
static void view_aside_drop(struct browser_view *view);
static char *view_document_drop(struct browser_view *view);
static void view_form_stopped(struct browser_view *view, const char *rules, const char *stopped);
static void view_arrival_head(struct browser_view *view, struct net_request *request, const struct net_progress *progress);
static int view_arrival_saved(const struct browser_view *view, const struct net_progress *progress, int attachment);
static int view_downloads_sandboxed(const struct browser_view *view);
static int view_arrival_keep(struct browser_view *view, const struct net_progress *progress);
static void view_arrival_sniff(struct browser_view *view);
static void view_arrival_download(struct browser_view *view, struct net_request *request);
static void view_arrival_start(struct browser_view *view);
static void view_arrival_grow(struct browser_view *view, const unsigned char *bytes, size_t length);
static void view_arrival_finish(struct browser_view *view, const unsigned char *bytes, size_t length, const char *url, const char *mime, size_t mime_length);
static void view_arrival_cut_short(struct browser_view *view);
static void view_arrival_scan(struct browser_view *view, int final);
static void view_arrival_mark_cut(struct browser_view *view);
static void view_arrival_reset(struct browser_view *view);
static void view_navigation_timing(struct browser_view *view, struct page *page, const char *url, const char *mime, size_t mime_length, size_t length);
static void view_stop_load(struct browser_view *view, int report);
static void view_drop_refresh(struct browser_view *view);
static int view_prefetch_start(struct browser_view *view, const unsigned char *bytes, size_t length, const char *url, const char *mime, size_t mime_length);
static size_t view_prefetch_pass(int late, int kind);
static int view_prefetch_send(struct browser_view *view, const char *url);
static void view_prefetch_promote(struct browser_view *view, struct view_prefetch_script *script, int late, size_t offset);
static int view_prefetch_page(struct browser_view *view, const unsigned char *bytes, size_t length, const char *url, const char *mime, size_t mime_length);
static void view_prefetch_join(struct browser_view *view, struct page *page, size_t from);
static void view_prefetch_arrived(void *context, struct net_request *request);
static void view_prefetch_hand(struct page *page, struct view_prefetch_script *script);
static void view_prefetch_record(struct page *page, const struct view_prefetch_script *script);
static void view_prefetch_clear(struct browser_view *view);
static int view_prefetch_unkeep(struct browser_view *view, struct view_prefetch_script *script);
static void view_prefetch_free(struct wb_vector *scripts);
static void view_prefetch_free_one(struct view_prefetch_script *script);
static void view_preloads_free(struct browser_view *view, int all);
static int view_prefetch_waiting(const struct browser_view *view);
static size_t view_parse_cut(const struct browser_view *view, int *complete);
static size_t view_parse_piece(const struct browser_view *view, size_t cut);
static int view_parse_due(const struct browser_view *view);
static void view_parse_advance(struct browser_view *view);
static void view_parse_discard(struct browser_view *view);
static void view_parse_timers(struct browser_view *view);
static int view_parse_timeout(const struct browser_view *view);
static int view_scripts_preparing(const struct browser_view *view);
static void view_shown_timers(struct browser_view *view);
static int view_shown_timeout(const struct browser_view *view);
static void view_opener_origin(const char *location, struct page_opener *opener);
static void view_opener_note(struct browser_view *view, const char *headers, size_t length, const char *url, int redirects, int hops, int origin_changes);
static int view_opener_url(const char *location, struct wb_buffer *out);
static int view_opener_publish(struct browser_view *view, struct page *page, const char *location);
static void view_name_give(struct browser_view *view, struct page *page, int step, size_t history_index, const char *location, int parted);
static int view_name_same_site(struct browser_view *view, struct page *page, const char *location);
static char *view_page_name(const struct page *page);
static void view_name_keep(struct browser_view *view, const struct page *page, size_t index);
static void view_opener_shown(struct browser_view *view);
static void view_opener_place(struct browser_view *view);
static struct page_transition_carried *view_page_swap(struct browser_view *view, struct page *next, int type);
static void view_commit_document(struct browser_view *view, const unsigned char *bytes, size_t length, const char *url, const char *mime, size_t mime_length, struct wb_buffer *pdf);
static int view_update(struct browser_view *view);
static int view_update_page(struct browser_view *view);
static int view_update_content(struct browser_view *view);
static int view_verify_followed(struct browser_view *view);
static int view_renew_scene(struct browser_view *view);
static int view_settle_network(struct browser_view *view, uint64_t deadline);
static void view_over_settle(struct browser_view *view);
static int view_over_timeout(const struct browser_view *view);
static void view_take_scroll(struct browser_view *view);
static void view_clamp_scroll(struct browser_view *view, int user);
static layout_unit view_scroll_limit(layout_unit document_height, unsigned height);
static int view_user_scrolls(struct browser_view *view);
static void view_user_scroll(struct browser_view *view, layout_unit distance);
static layout_unit view_scroll_clamped(layout_unit scroll, layout_unit document_height, unsigned height);
static layout_unit view_overscroll_shift(double dy, unsigned height);
static void view_update_title(struct browser_view *view);
static int view_update_location(struct browser_view *view);
static void view_scroll(struct browser_view *view, layout_unit distance);
static void view_redraw(struct browser_view *view);
static void view_failed(struct browser_view *view, const char *url, int error, const char *reason);
static void view_console(void *context, int level, const char *text, size_t length);
static void view_share_page(struct browser_view *view, struct page *page);
static int view_authenticator_available(void *context);
static int view_authenticator_start(void *context, struct bind_window *window, struct browser_authenticator_request *request);
static void view_authenticator_cancel(void *context, struct bind_window *window, uint64_t id);
static int view_menu_link(struct browser_view *view, const struct page_pointer *pointer, struct wb_buffer *link);
static void view_menu_tell(struct browser_view *view, unsigned edits, const char *link);
static void view_zoom_tell(struct browser_view *view, int step);
static void view_library_tell(struct browser_view *view, int what);
static int view_find_of_key(const char *key, uint32_t modifiers);
static void view_find_ask(struct browser_view *view, int step);
static void view_zoom_wheel(struct browser_view *view, float delta_y);
static int view_zoom_of_key(const char *key, uint32_t modifiers);
static int view_library_of_key(const char *key, uint32_t modifiers);
static int view_file_ask(void *context, struct browser_file_request *request, uint64_t *id);
static void view_file_cancel(void *context, uint64_t id);
static int view_drag_keep(struct browser_view *view, struct page *page, const struct bind_clipboard_data *data);
static int view_drag_start(void *context, struct page *page, const struct bind_clipboard_data *data, unsigned allowed);
static int view_image_copy(const struct img_bitmap *bitmap, const struct wb_buffer *source, struct browser_image *image);
static int view_drag_picture(struct page *page, struct browser_image *picture);
static void view_drag_forget(struct browser_view *view);
static int view_offer_valid(const struct browser_drop *drop);
static void view_drag_round(struct browser_view *view);
static int view_find_words(const char *text, struct wb_units *units);
static void view_find_round(struct browser_view *view);
static int view_offer_types(struct browser_view *view, const struct browser_drop *drop);
static int view_offer_forms(struct browser_view *view, const struct browser_drop *drop);
static const struct browser_clipboard_item *view_offer_find(const struct browser_drop *drop, const char *type);
static int view_offer_form(struct browser_view *view, const char *type, const void *data, size_t length);
static int view_offer_urls(struct browser_view *view, const struct browser_clipboard_item *list);
static int view_drag_at(struct browser_view *view, float x, float y, uint32_t modifiers, struct page_pointer *pointer);
static int view_clipboard_write(void *context, struct page *page, int writer, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
static void view_clipboard_gone(void *context, uint64_t id);
static int view_clipboard_read_asked(void *context, struct page *page, struct bind_window *window, int all, uint64_t *id);
static int view_clipboard_state_asked(void *context, struct page *page);

/* The page's calls to the program's clipboard. */
static const struct page_clipboard_host view_clipboard_host = {
	view_clipboard_write,
	view_clipboard_gone,
	view_clipboard_read_asked,
	view_clipboard_state_asked
};

/* The page's calls to the program's authenticators. */
static const struct bind_authenticator_calls view_authenticator_calls = {
	view_authenticator_available,
	view_authenticator_start,
	view_authenticator_cancel
};

/* The page's calls to the program's file chooser. */
static const struct page_file_calls view_file_calls = {
	view_file_ask,
	view_file_cancel
};
static void view_script_time(void *context, const char *name, int known_inline, int64_t microseconds);
static void view_storage_failed(struct browser_view *view, int error);
static int view_gpu_ready(struct browser_view *view, const struct browser_target *target);
static void view_gpu_target(struct browser_view *view, const struct browser_target *target);
static void view_framebuffers_release(struct browser_view *view);
static int view_render_gpu(struct browser_view *view, const struct browser_target *target, VkCommandBuffer commands, uint64_t *serial);
static int view_render_cpu(struct browser_view *view, uint32_t *pixels, unsigned width, unsigned height, size_t stride);
static int view_render_text(struct browser_view *view, struct text_bytes *const *faces, const struct text_adjust *adjust, uint32_t page_serial, int *changed);
static int view_render_place(const struct view_commit *commit, const struct view_draw *draw, struct paint_scroll *scroll);
static int view_render_mark(const struct view_commit *commit, const struct paint_scroll *scroll, struct paint_item *mark);
static void view_render_counted(struct browser_view *view, const struct view_commit *commit, const struct paint_scroll *scroll, int placed);
static int64_t view_render_place_us(struct browser_view *view, const struct view_commit *commit, const struct view_draw *draw, int placed);
static void view_gpu_glyphs(struct browser_view *view, const struct text_system *text);
static int view_turn_list(const struct paint_list *list, float degrees, struct paint_list *copy, const struct paint_list **used);
static void view_gpu_frame_done(struct browser_view *view);
static void view_gpu_filters_again(struct browser_view *view, uint64_t frame, layout_unit scroll_y, layout_unit roll_y, VkExtent2D extent);
static void view_trim_page_text(struct browser_view *view);
static int view_trim_glyphs(struct view_glyph_budget *budget, struct text_system *system, uint32_t page_serial);
static void view_render_frames(struct browser_view *view, const struct paint_scene *scene, struct paint_drawing *drawing);
static int view_open_held(struct browser_view *view, struct paint_drawing *drawing, const struct paint_list **list, struct text_system **text);
static uint64_t view_route_at(struct browser_view *view, uint64_t frame, float x, float y, struct page_pointer *pointer);
static const struct paint_item *view_route_frame_item(const struct paint_list *list, uint64_t frame);
static int view_route_page_hits(struct browser_view *view, float x, float y, uint64_t frame);
static int view_route_pointer(struct browser_view *view, float x, float y, const char *type, int button, uint32_t modifiers, float delta_x, float delta_y, int held, uint32_t contact);
static int view_scroll_start(struct browser_view *view, uint32_t gesture, float x, float y, float dx, float dy);
static int view_scroll_pad_begin(struct browser_view *view, uint32_t gesture, int framed);
static int view_scroll_pad_nowhere(struct browser_view *view);
static int view_scroll_pad_move(struct browser_view *view, uint32_t gesture, double dx, double dy);
static int view_scroll_choose(struct browser_view *view, uint32_t gesture, float x, float y, float dx, float dy, int framed);
static int view_scroll_finish(struct browser_view *view, uint32_t gesture, int released, float vx, float vy);
static void view_scroll_answer_keep(struct browser_view *view, uint32_t gesture, const struct browser_scroll_target *target);
static int view_scroll_frame_begin(struct browser_view *view, uint32_t gesture, float x, float y, float dx, float dy);
static void view_scroll_frame_forget(struct browser_view *view);
static struct view_remotes *view_scroll_remotes(const struct browser_view *view);
static void view_route_leave(struct browser_view *view, float x, float y);
static void view_route_over(struct browser_view *view, float x, float y, uint32_t modifiers);
static void view_route_cancel(struct browser_view *view);
static void view_gpu_close(struct browser_view *view);
static void view_gpu_tell(const struct browser_gpu *gpu);
static int view_framebuffer(struct browser_view *view, const struct browser_target *target, VkFramebuffer *framebuffer);
static int view_gpu_failed(struct browser_view *view, const char *operation, VkResult result);
static unsigned view_button_bit(int button);
static void view_press_give_up(struct browser_view *view);
static void view_pointer_at(const struct browser_view *view, float x, float y, int button, uint32_t modifiers, struct page_pointer *pointer);
static unsigned view_bind_modifiers(uint32_t modifiers);
static void view_changed(struct browser_view *view);
static int view_click(struct browser_view *view, float x, float y, uint32_t modifiers, uint32_t contact);
static int view_selecting_release(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers);
static void view_follow_link(struct browser_view *view, const char *href, const char *referrer, int referrer_policy, const char *initiator, const struct bind_post *post);
static int view_refuses_top_data(struct browser_view *view, const char *href);
static int view_link_runs_script(const char *href);
static int view_refuses_scheme(struct browser_view *view, const char *from, const char *href, int shown);
static void view_before_unload(struct browser_view *view);
static int view_key_default(struct browser_view *view, const char *key, const char *text, int repeat, uint32_t modifiers);
static int view_key_action(const char *key, int repeat, uint32_t modifiers);
static void view_key_down_note(struct browser_view *view, uint64_t frame, const char *code);
static int view_key_down_is(const struct browser_view *view, const char *code);
static int view_key_release(struct browser_view *view, const char *key, const char *code, const char *text, int repeat, uint32_t modifiers);
static void view_focus_chosen(struct browser_view *view, int into_frame);
static int view_input_meant(const struct browser_view *view);
static int view_text_send(struct browser_view *view, uint64_t frame, int what, const char *text, int begin, int cursor, uint32_t before, uint32_t after);
static int view_text_finish(struct browser_view *view);
static void view_frame_text_target(struct browser_view *view, float caret[4]);
static void view_text_cut(const char *value, size_t length, size_t caret, char *text, size_t size, size_t *cursor);
static int view_key_named(const char *key);
static int view_move_focus(struct browser_view *view, int backward);
static int view_activate(struct browser_view *view, int space);
static int view_scroll_into_view(struct browser_view *view);
static void view_scroll_pages(struct browser_view *view, int pages);
static void view_scroll_to(struct browser_view *view, int place);
static layout_unit view_drawn_scroll(const struct browser_view *view);
static void view_process_round(struct browser_view *view);
static void *view_net_unit_begin(void *context);
static void view_net_unit_end(void *context, void *unit);
static int view_page_yield(void *context);
static int view_tasks_due(const struct browser_view *view);
static void view_stats_poll(struct browser_view *view);
static int view_draw_software(const struct paint_list *list, struct text_system *text, layout_unit scroll_y, struct paint_bitmap *bitmap, struct paint_video_state *video);
static int view_draw_software_at(const struct paint_list *list, struct text_system *text, const struct paint_scroll *scroll, struct paint_bitmap *bitmap, struct paint_video_state *video);
static int view_draw_kept(struct browser_view *view, struct paint_scene *scene, const struct paint_scroll *scroll, int width, int height, struct paint_video_state *video);
static void view_kept_forget(struct browser_view *view);
static void view_stats_gauges(struct browser_view *view);
static uint32_t view_document_generation(const struct browser_view *view);
static int view_pointer_button_run(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers, uint32_t contact);
static void view_count_clicks(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers, uint32_t contact);
static int view_button_effect(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers, uint32_t contact);
static int view_touch_run(struct browser_view *view, int kind, uint32_t contact, float x, float y, uint32_t modifiers);
static void view_touch_record(struct browser_view *view, uint32_t contact, unsigned actions);
static void view_touch_frame_record(struct browser_view *view, uint32_t contact, uint64_t frame);
static int view_touch_frame_of(const struct browser_view *view, uint32_t contact, uint64_t *frame);

/*
 * Makes a view of an instance with its loader and no page.
 */
int
browser_view_create(
	const struct browser_view_options *options,
	struct browser_view **view)
{
	struct browser_instance *instance;
	struct browser_view *made;
	const char *opener_setting;
	int differs;
	int error;

	/* Refuses a missing output slot before trying to publish into it. */
	if (view == NULL)
		return EINVAL;

	/* A refused creation leaves the caller without a partially owned view. */
	*view = NULL;
	if (options == NULL)
		return EINVAL;

	/* A program built for another version lays its options out otherwise. */
	if (options->version != BROWSER_API_VERSION)
		return ENOTSUP;

	/* The view runs on the caller's thread or on its own. */
	if (options->threading != BROWSER_THREADING_CALLER && options->threading != BROWSER_THREADING_OWN)
		return EINVAL;
	if (options->threading == BROWSER_THREADING_OWN) {
		error = view_front_create(options, view);
		if (error != 0)
			return error;

		/* Succeeded: the view runs on its own threads. */
		return 0;
	}

	/* Rejects dimensions that cannot be represented by the layout engine. */
	error = view_dimensions(options->width, options->height);
	if (error != 0)
		return error;

	/* Rejects unknown fetching policies rather than silently treating them as defaults. */
	if (options->fetch < BROWSER_FETCH_DEFAULT || options->fetch > BROWSER_FETCH_BACKGROUND)
		return EINVAL;

	/* The instance: the program's, or the process's default one. */
	instance = options->instance;
	if (instance == NULL) {
		error = wb_instance_default(&instance);
		if (error != 0)
			return error;
	}

	/* The view, empty, with the drawing's lock. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->instance = instance;

	/* The environment can keep the pages of the view from reaching those of other views; it is read once, here. */
	opener_setting = getenv("BROWSER_POPUP_OPENER");
	if (opener_setting != NULL) {
		differs = strcmp(opener_setting, "0");
		if (differs == 0)
			made->opener_off = 1;
	}

	made->gpu_submitted = PAINT_GPU_UNREPORTED;
	made->navigation_entry = -1;
	made->pending_entry = -1;
	wb_vector_init(&made->session_areas, sizeof(void *));

	error = wb_mutex_init(&made->render_lock);
	if (error != 0) {
		free(made);
		return error;
	}
	error = wb_mutex_init(&made->stats_lock);
	if (error != 0) {
		wb_mutex_destroy(&made->render_lock);
		free(made);
		return error;
	}
	view_stats_init(&made->stats);
	view_clipboard_init(&made->clipboard);

	/* The fonts the program names, and the system's for the ones it leaves out. */
	made->fonts.sans = text_default_path(TEXT_FACE_SANS);
	made->fonts.mono = text_default_path(TEXT_FACE_MONO);
	made->fonts.fallback = text_default_path(TEXT_FACE_FALLBACK);
	made->companions.bold = text_default_path(TEXT_PATH_BOLD);
	made->companions.fallback_mono = text_default_path(TEXT_PATH_FALLBACK_MONO);
	if (options->fonts != NULL) {
		if (options->fonts->sans != NULL)
			made->fonts.sans = options->fonts->sans;
		if (options->fonts->mono != NULL)
			made->fonts.mono = options->fonts->mono;
		if (options->fonts->fallback != NULL)
			made->fonts.fallback = options->fonts->fallback;
		if (options->fonts->bold != NULL)
			made->companions.bold = options->fonts->bold;
		if (options->fonts->fallback_mono != NULL)
			made->companions.fallback_mono = options->fonts->fallback_mono;
	}

	/* The rest of the options. */
	made->stack_base = options->stack_base;
	made->width = options->width;
	made->height = options->height;
	made->device_scale = 1.0;
	made->fetch = options->fetch;
	made->press_button = -1;
	made->has_focus = 1;
	wb_buffer_init(&made->title);
	wb_vector_init(&made->prefetches, sizeof(struct view_prefetch_script *));
	made->preloads = NULL;
	if (options->callbacks != NULL)
		made->callbacks = *options->callbacks;

	/* The caller's GPU, when it lends one now. */
	if (options->gpu != NULL) {
		made->device = *options->gpu;
		made->has_device = 1;
		view_gpu_tell(options->gpu);
	}

	/* A view opened for a page's request takes its window's name, its sandbox and its sessionStorage from it. */
	error = view_open_options(made, options);
	if (error != 0) {
		wb_vector_release(&made->session_areas);
		wb_mutex_destroy(&made->stats_lock);
		wb_mutex_destroy(&made->render_lock);
		free(made);
		return error;
	}

	/* A view that reads every page at once needs no loader; the instance counts it among its views. */
	if (made->fetch == BROWSER_FETCH_AT_ONCE) {
		instance->view_count++;
		*view = made;

		/* A view of the caller's thread has no place in the window registry, so the number is given back. */
		browser_open_drop(instance, options->window_number);
		return 0;
	}

	/* The loader of the http and https pages and images, with the instance's cookies, which wakes the program when it has news. */
	error = page_net_create(instance->cookies, instance->cache, options->wake, options->wake_context, &made->loader);
	if (error != 0) {
		view_open_release(made);
		wb_mutex_destroy(&made->stats_lock);
		wb_mutex_destroy(&made->render_lock);
		free(made);
		return error;
	}

	/* Succeeded: the view has no page yet, and its instance cannot be destroyed while it lives. */
	instance->view_count++;
	*view = made;

	/* A view of the caller's thread has no place in the window registry, so the number is given back. */
	browser_open_drop(instance, options->window_number);
	return 0;
}

/* Gives back the number of a request for a new window no view was made with (opener_drop ignores one not reserved any more). */
void
browser_open_drop(
	struct browser_instance *instance,
	uint64_t window_number)
{
	int error;

	/* No number: nothing to give back, and no instance is made for it. */
	if (window_number == 0U)
		return;

	/* The instance of the view that asked, or the process's default one. */
	if (instance == NULL) {
		error = wb_instance_default(&instance);
		if (error != 0)
			return;
	}

	/* The reserved row goes; one a view took stays. */
	opener_drop(instance->openers, window_number);
}

/*
 * Tells the page shown that the view closes (page_close), with a second
 * for its listeners, after which they are stopped; on the thread that runs
 * the view's scripts (the program's for a view of its thread, the script
 * thread for a view of its own threads, which calls it before
 * browser_view_destroy).  Only once.
 */
void
view_close_page(
	struct browser_view *view)
{
	struct vm_agent *agent;
	struct bind_open_request asked;
	struct page *page;

	/* Once, and only for a page with a window. */
	if (view->page_closed)
		return;
	view->page_closed = 1;
	page = view->page;
	if (page == NULL || page->window == NULL)
		return;

	/* The listeners' time, in the agent the page's tasks run in (a failure of theirs does not keep the view). */
	agent = vm_heap_agent(page->heap);
	vm_agent_set_deadline(agent, VIEW_UNLOAD_MS);
	(void)page_close(page);
	vm_agent_clear_deadline(agent);

	/* A new window its listeners asked for is not opened. */
	if (bind_take_open(page->window, &asked))
		bind_open_request_release(&asked);
}

/*
 * Asks the page shown, with its frames, whether it may be left as the
 * view goes to another document (page_before_unload): a second for its
 * listeners, after which they are stopped; a cancel is not asked about.
 * A navigation the listeners ask for is dropped.  On the thread that
 * runs the view's scripts.
 */
static void
view_before_unload(
	struct browser_view *view)
{
	struct vm_agent *agent;
	struct vm_agent *began;
	struct bind_open_request asked;
	struct page *page;
	struct bind_post *post;
	char *dropped;
	char *rules;
	int replace;
	int policy;
	int stopped;

	/* Only a page with a window whose script still runs. */
	page = view->page;
	if (page == NULL || page->window == NULL)
		return;
	stopped = bind_window_was_terminated(page->window);
	if (stopped)
		return;

	/* The listeners' time, in the agent the page's tasks run in (set inside a task, as an event's dispatch begins one that clears a deadline set before). */
	agent = vm_heap_agent(page->heap);
	began = vm_agent_unit_begin(agent, 0);
	vm_agent_set_deadline(agent, VIEW_UNLOAD_MS);
	(void)page_before_unload(page);
	vm_agent_clear_deadline(agent);
	vm_agent_unit_end(began);

	/* A navigation or a new window asked for while the page was being left is not taken, nor what it posts. */
	dropped = bind_take_navigation(page->window, &replace, &policy, &post, &rules);
	free(rules);
	free(post);
	free(dropped);
	if (bind_take_open(page->window, &asked))
		bind_open_request_release(&asked);

	/* Nor is a push or a history.go() then: the step away under way wins. */
	(void)bind_take_history_pushed(page->window);
	(void)bind_take_history_go(page->window);

	/* A push then dropped no step, so the document learns the entries around it again. */
	view_history_give(view, page, VIEW_STEP_KEEP, view->history_index);
}

/* Ends a view: its objects on the caller's GPU, a load under way, the page, the history and the loader, in that order. */
void
browser_view_destroy(
	struct browser_view *view)
{
	size_t index;
	int windowed;

	/* No view. */
	if (view == NULL)
		return;

	/* A view of its own threads is ended by its front, which has its thread end it. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_destroy(view);
		return;
	}

	/* A question under way is not taken back: the program is tearing the view down. */
	view->resubmit_id = 0;
	view->resubmit_post = NULL;

	/* The page shown hears that the view closes, while all it may use is still there. */
	view_close_page(view);

	/* The workers are all asked to end first, so that they end side by side while the pages go. */
	if (view->front != NULL && view_front_frames(view->front) != NULL)
		view_workers_end(view_remotes_workers(view_frames_remotes(view_front_frames(view->front))));

	/* The renderer and the framebuffers on the caller's device, and the drawing's frame, text and lock. */
	view_gpu_close(view);
	view_commit_release(view->drawn);
	if (view->drawn_frames_set)
		paint_drawing_release(&view->drawn_frames);
	view_kept_forget(view);
	if (view->render_text_open)
		text_system_close(&view->render_text);
	wb_mutex_destroy(&view->render_lock);

	/* The scene made last. */
	paint_scene_release(view->scene);

	/*
	 * The program is tearing the view down: it is not told of the requests the pages end now.  A view of its own
	 * threads keeps the callback, which its frames' threads read; its front drops what is told now.
	 */
	if (view->front == NULL)
		view->callbacks.authenticate = NULL;
	view->callbacks.clipboard = NULL;
	view_clipboard_release(&view->clipboard, view->page);

	/* A load under way, the pages kept for Back and Forward, then the page and its path (its image requests go with it). */
	view_stop_load(view, 0);
	while (view->kept_count != 0)
		view_kept_remove(view, view->kept_count - 1U, 1);
	page_destroy(view->page);

	/* Their threads are over before the videos, the frames and the loader they use go. */
	if (view->front != NULL && view_front_frames(view->front) != NULL)
		view_workers_join(view_remotes_workers(view_frames_remotes(view_front_frames(view->front))));
	while (view->authentications != NULL) {
		struct view_authentication *left;

		left = view->authentications;
		view->authentications = left->next;
		free(left);
	}
	free(view->path);

	/* The pages' media are gone, so no picture is posted any more: the board's pictures go back to the engines. */
	view_video_destroy(view->video);

	/* The history's paths. */
	for (index = 0; index < view->history_count; index++)
		view_history_release(view, index);
	view_post_release(&view->pending_post);
	free(view->pending_referrer);
	free(view->pending_rules);
	free(view->stopped_path);

	/* The words the search in the page looked for. */
	wb_units_release(&view->find.words);

	/* The iframes' threads ended with the pages; their clients, then the loader, once no page uses it, then the view. */
	if (view->front != NULL)
		view_frames_close(view_front_frames(view->front));
	view_prefetch_free(&view->prefetches);
	view_preloads_free(view, 1);
	view_end_loader(view);
	wb_buffer_release(&view->title);

	/*
	 * The statistics lock goes last: the threads of other agents' frames take
	 * it to record their script time until the pages, the kept pages and the
	 * frames above have joined them.
	 */
	wb_mutex_destroy(&view->stats_lock);

	/* The name a first document did not take, and the sessionStorage areas, once no page of the view uses them. */
	view_open_release(view);
	wb_instance_blob_free(view->opened_blob);

	/* The instance has one view less: at none it may be destroyed. */
	view->instance->view_count--;
	free(view);
}

/*
 * Ends a closing view's loader, once no page and no other client of it is
 * left.  Requests kept alive still on their way go with it to the
 * instance, which ends it once they have (view/drain.c); the default
 * instance, which is never destroyed, cannot wait for them, and they end
 * with the view.
 */
static void
view_end_loader(
	struct browser_view *view)
{
	int error;

	/* The frames' own requests are the loader's now. */
	view_take_left(view, &view->left);

	/* The loader with the requests to the instance's drain, to the downloads that go on it, or ended here. */
	if (view->loader != NULL) {
		error = ENOENT;
		if (view->left.first != NULL && !view->instance->is_default)
			error = view_drain_take(view->instance->drain, view->loader, &view->left);
		if (error != 0 && !wb_downloads_keep_loader(view->instance->downloads, view->loader))
			page_net_destroy(view->loader);
		view->loader = NULL;
	}

	/* What is left has no loader any more. */
	page_script_left_release(&view->left);
}

/*
 * Loads a location as a new step of the history: a path (relative ones
 * from the working directory) or a URL.  The first page is read at once
 * whatever it is; later http and https pages are fetched without blocking.
 */
int
browser_view_load(
	struct browser_view *view,
	const char *location)
{
	struct wb_buffer directory;
	struct wb_buffer base;
	struct wb_buffer path;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the load. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_load(view, location, 0);
		return error;
	}

	/* The working directory, which a relative path starts from. */
	wb_buffer_init(&directory);
	error = wb_os_current_directory(&directory);
	if (error != 0) {
		wb_buffer_release(&directory);
		return error;
	}

	/* Its file: URL, with a slash to make it a base (a root has one already). */
	wb_buffer_init(&base);
	error = net_url_from_file_path(wb_buffer_string(&directory), &base);
	wb_buffer_release(&directory);
	if (error == 0 && base.data[base.length - 1U] != '/')
		error = wb_buffer_append_byte(&base, '/');
	if (error != 0) {
		wb_buffer_release(&base);
		return error;
	}

	/* The location resolved against it, as a link would be. */
	wb_buffer_init(&path);
	error = page_resolve_document(wb_buffer_string(&base), location, &path);
	wb_buffer_release(&base);
	if (error == 0) {
		view_drop_refresh(view);
		view_before_unload(view);
		view->navigation_program = 1;
		error = view_navigate(view, wb_buffer_string(&path), VIEW_STEP_NEW, view->history_index, NULL, 0, NULL, NULL);
		view->navigation_program = 0;
	}
	wb_buffer_release(&path);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown, or loading. */
	return 0;
}

/* Opens a link's or a typed location's target, resolved against the page shown, as a new step. */
int
browser_view_follow(
	struct browser_view *view,
	const char *target)
{
	int windowed;

	/* A view of its own threads: the program's thread only queues the link's load. */
	windowed = view_front_window(view);
	if (windowed)
		return view_front_load(view, target, 1);
	return view_follow(view, target, 0, NULL, 0, NULL, NULL);
}

/*
 * Follows a link to target as a new step of the history; one the page
 * opened (from_page) is requested with the page's document as its
 * referrer, under policy (a NET_REFERRER_*; 0: the document's), and as
 * started by initiator (the origin of the window whose script asked, for
 * the SameSite cookies; NULL: the page's document).
 */
static int
view_follow(
	struct browser_view *view,
	const char *target,
	int from_page,
	const char *referrer_given,
	int policy,
	const char *initiator,
	const struct bind_post *post)
{
	struct wb_buffer path;
	struct wb_buffer referrer;
	int error;

	/* The target's location, against the URL the page's scripts gave it last. */
	(void)view_update_location(view);
	wb_buffer_init(&path);
	wb_buffer_init(&referrer);
	error = page_resolve_document(view->path, target, &path);
	if (error == 0 && from_page && referrer_given != NULL) {
		error = wb_buffer_append_string(&referrer, referrer_given);
	} else if (error == 0 && from_page && view->page != NULL) {
		error = bind_window_referrer_url(view->page->window, &referrer);
		if (policy == 0)
			policy = bind_window_referrer_policy(view->page->window);
	}
	if (error != 0) {
		wb_buffer_release(&path);
		wb_buffer_release(&referrer);
		return error;
	}

	/* Its page, as a new step of the history. */
	view_before_unload(view);
	view->navigation_program = !from_page;
	error = view_navigate(view, wb_buffer_string(&path), VIEW_STEP_NEW, view->history_index, referrer.length != 0 ? wb_buffer_string(&referrer) : NULL, policy,
	    from_page && view->page != NULL ? (initiator != NULL ? initiator : page_cookie_initiator(view->page)) : NULL, post);
	view->navigation_program = 0;
	wb_buffer_release(&path);
	wb_buffer_release(&referrer);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown, or loading. */
	return 0;
}

/*
 * Tells whether the history has an entry that far from the one shown (0 is the page shown, or the first load when it was
 * stopped before it showed a page, which can be reloaded).
 */
int
browser_view_can_go(
	const struct browser_view *view,
	int steps)
{
	const struct view_snapshot *shown;
	struct view_reach reach;
	size_t history_count;
	int stopped;
	int windowed;

	/* The history: the state a view of its own threads published (its own fields are its script thread's), or the view's. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		reach = shown->reach;
		history_count = shown->history_count;
		stopped = shown->stopped;
	} else {
		view_history_reach(view, &reach);
		history_count = view->history_count;
		stopped = view->stopped_path != NULL;
	}

	/* One press of Back or Forward goes where the history's marks lead, if anywhere. */
	if (steps == -1)
		return reach.back != 0;
	if (steps == 1)
		return reach.forward != 0;

	/* Widens before negation so INT_MIN remains a defined history query. */
	if (steps < 0) {
		if ((uint64_t)-(int64_t)steps > reach.before)
			return 0;

		/* Succeeded: the requested older entry exists. */
		return 1;
	}

	/* A forward step must stay within the committed history. */
	if (steps > 0) {
		if ((uint32_t)steps > reach.after)
			return 0;

		/* Succeeded: the requested newer entry exists. */
		return 1;
	}

	/* A reload requires a committed page, or a first load that was stopped. */
	if (history_count == 0 && !stopped)
		return 0;

	/* Succeeded: the page, or the load, can be asked for again. */
	return 1;
}

/*
 * Shows the entry of the history some entries back (negative) or forward
 * (positive), or the same page again (0, a reload); a step outside the history
 * does nothing.  An entry of the document shown is gone to by that document,
 * which loads nothing; another is gone to by showing its step.
 */
int
browser_view_go(
	struct browser_view *view,
	int steps)
{
	struct view_reach reach;
	size_t index;
	uint32_t entry;
	int outside;
	int possible;
	int within;
	int found;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the step. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_go(view, steps);
		return error;
	}

	/*
	 * The history as the page's scripts left it (a push drops the steps after it); a reload goes to the URL they gave
	 * the page last, even in the same turn.
	 */
	(void)view_update_location(view);

	/* No entry before the first or after the last. */
	possible = browser_view_can_go(view, steps);
	if (!possible)
		return 0;

	/* A reload with no page shown yet asks for the load that was stopped again. */
	if (steps == 0 && view->history_count == 0) {
		error = browser_view_load(view, view->stopped_path);
		if (error != 0)
			return error;

		/* Succeeded: the location is loading. */
		return 0;
	}

	/* A reload loads the step shown again. */
	if (steps == 0) {
		error = view_step_go(view, view->history_index, 0);
		if (error != 0)
			return error;

		/* Succeeded: the page is shown again, or loading. */
		return 0;
	}

	/* One press of Back or Forward moves as far as the marks say; any other count is taken as it is. */
	view_history_reach(view, &reach);
	if (steps == -1)
		steps = reach.back;
	else if (steps == 1)
		steps = reach.forward;

	/* An entry of the document shown is its own traversal (held: it stays in the document). */
	within = view_reach_within(&reach, steps);
	if (within) {
		error = bind_joint_go_own(view->page->window, steps, 1);
		if (error != 0)
			return error;

		/* Succeeded: the document goes to the entry. */
		return 0;
	}

	/* The rest of the way is counted from the document's first or last entry. */
	if (steps < 0)
		outside = steps + (int)reach.own_before;
	else
		outside = steps - (int)reach.own_after;
	found = view_history_find(view, outside, &index, &entry);
	if (!found)
		return 0;

	/* The step that holds the entry. */
	error = view_step_go(view, index, entry);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown, or loading. */
	return 0;
}

/*
 * Answers the resubmit callback's question (browser.h).  In a view of its own
 * threads the answer is queued for the view's thread.
 */
int
browser_view_resubmit_answer(
	struct browser_view *view,
	uint64_t id,
	int again)
{
	const struct bind_post *post;
	char *url;
	int windowed;
	int status;

	/* A view of its own threads: the program's thread only queues the answer. */
	windowed = view_front_window(view);
	if (windowed) {
		status = view_front_resubmit_answer(view, id, again);
		return status;
	}

	/* The answer to no question under way does nothing. */
	if (id == 0 || id != view->resubmit_id)
		return 0;

	/* The question is over whatever the answer. */
	post = view->resubmit_post;
	view->resubmit_id = 0;
	view->resubmit_post = NULL;
	if (!again)
		return 0;

	/* Only the step the question was asked of, while it still holds what it sent then. */
	(void)view_update_location(view);
	if (view->history_index != view->resubmit_index || view->history_post[view->history_index].post != post)
		return 0;

	/* The page shown hears beforeunload, whose script may change the page's URL or the history. */
	view_page_time_sync(view);
	view_drop_refresh(view);
	view_before_unload(view);
	(void)view_update_location(view);
	if (view->history_index != view->resubmit_index || view->history_post[view->history_index].post != post)
		return 0;

	/* A copy of the location: the new page lets go of this one. */
	url = strdup(view->path);
	if (url == NULL)
		return ENOMEM;

	/* The POST goes again as a reload of the step, asking the server and keeping the scroll. */
	view->navigation_revalidate = 1;
	view->navigation_reload = 1;
	status = view_resend_post(view, url, VIEW_STEP_KEEP, view->history_index);
	view->navigation_revalidate = 0;
	view->navigation_reload = 0;
	free(url);

	/* The other failures of a load are told of as any load's are. */
	if (status == ENOMEM)
		return ENOMEM;

	/* Succeeded: the page is loading, or loaded. */
	return 0;
}

/*
 * Tells the console of a POST that is not sent again because the program could
 * not ask, when its question of the number id is still under way.
 */
void
view_resubmit_refuse(
	struct browser_view *view,
	uint64_t id)
{
	/* A question already over. */
	if (id == 0 || view->resubmit_id != id)
		return;

	/* The question is over, and nothing is sent. */
	view->resubmit_id = 0;
	view->resubmit_post = NULL;
	view_console(view, 1, view_resend, sizeof(view_resend) - 1U);
}

/* Loads url posting again what the step at history_index holds, as it was posted first. */
static int
view_resend_post(
	struct browser_view *view,
	const char *url,
	int step,
	size_t history_index)
{
	const struct view_post *held;
	int error;

	/* The body, the Referer and its policy, and the origin that posted it first. */
	held = &view->history_post[history_index];
	error = view_navigate(view, url, step, history_index, held->referrer, held->policy, held->initiator, held->post);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown, or loading. */
	return 0;
}

/*
 * Asks the program whether the reload of the shown step at index, whose page a
 * POST brought, is to send that POST again (browser_view_resubmit_answer).  A
 * question under way is not asked twice.  A POST whose body was not held, and
 * a program with nobody to ask, are told of on the console.
 */
static void
view_resubmit_ask(
	struct browser_view *view,
	size_t index)
{
	uint64_t id;
	int error;

	/* The question asked of an earlier reload is under way. */
	if (view->resubmit_id != 0)
		return;

	/* Nothing to send, or nobody to ask. */
	if (view->history_post[index].post == NULL || view->callbacks.resubmit == NULL) {
		view_console(view, 1, view_resend, sizeof(view_resend) - 1U);
		return;
	}

	/* The question is held before it is asked: the program may answer from inside the callback. */
	view->resubmit_serial++;
	id = view->resubmit_serial;
	view->resubmit_id = id;
	view->resubmit_index = index;
	view->resubmit_post = view->history_post[index].post;
	error = view->callbacks.resubmit(view->callbacks.context, view, id);

	/* A program that could not ask will answer nothing. */
	if (error != 0)
		view_resubmit_refuse(view, id);
}

/*
 * Takes the resubmit question back, when the page or the step it was asked of
 * is gone: the program is told so with the number 0.
 */
static void
view_resubmit_drop(
	struct browser_view *view)
{
	/* No question under way. */
	if (view->resubmit_id == 0)
		return;

	/* Cleared first: an answer given from inside the callback finds no question. */
	view->resubmit_id = 0;
	view->resubmit_post = NULL;
	if (view->callbacks.resubmit != NULL)
		(void)view->callbacks.resubmit(view->callbacks.context, view, 0);
}

/* Takes the resubmit question back when the step at index, which is letting go of its POST, is the one it was asked of. */
static void
view_resubmit_forget(
	struct browser_view *view,
	size_t index)
{
	/* A step that holds another POST, or none. */
	if (view->resubmit_id == 0 || view->history_post[index].post != view->resubmit_post)
		return;

	view_resubmit_drop(view);
}

/*
 * Tells whether a step of the history stays among the shown document's own entries.
 */
int
view_reach_within(
	const struct view_reach *reach,
	int steps)
{
	/* Back among the entries before the current one (widened so that INT_MIN is defined). */
	if (steps < 0 && (uint64_t)-(int64_t)steps <= reach->own_before)
		return 1;

	/* Forward among those after it. */
	if (steps > 0 && (uint32_t)steps <= reach->own_after)
		return 1;

	/* The step leaves the document, or there is none. */
	return 0;
}

/* Reports how far the load under way has come, in thousandths, or -1 when nothing loads. */
int
browser_view_load_progress(
	const struct browser_view *view)
{
	size_t total;
	size_t done;
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->progress;
	}

	/* A parsed document that waits for its style sheets is nearly there. */
	if (view->finishing != NULL)
		return 900;

	/* A document that arrived and is parsed as the scripts and sheets it names come: halfway, and on as they come. */
	if (view->parsing != NULL) {
		/* While it still comes, more resources may be named: the count would move back. */
		if (view->pending != NULL)
			return 500;
		total = view->prefetches.count;
		if (total == 0)
			return 500;
		done = total - (size_t)view->prefetch_waiting;
		return 500 + (int)(350U * done / total);
	}

	/* The document itself on its way. */
	if (view->pending != NULL)
		return 150;

	/* Nothing loads. */
	return -1;
}

/*
 * Reports the number of the entry of the history the view came to.
 */
uint64_t
browser_view_visit(
	const struct browser_view *view)
{
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->visits;
	}

	return view->visits;
}

/* Stops the page being fetched, if any (the load callback hears BROWSER_LOAD_STOPPED). */
void
browser_view_stop(
	struct browser_view *view)
{
	int windowed;

	/* A view of its own threads: the program's thread only queues the stop. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_stop(view);
		return;
	}

	/* The load, reported. */
	view_stop_load(view, 1);
}

/*
 * Gives the view a new size: the page is laid out at it again.
 */
int
browser_view_resize(
	struct browser_view *view,
	unsigned width,
	unsigned height)
{
	return browser_view_resize_scaled(view, width, height, 0.0);
}

/*
 * Gives the view a new size and the device pixels in a CSS pixel (0: the one it has): the page is laid out
 * at it again.
 */
int
browser_view_resize_scaled(
	struct browser_view *view,
	unsigned width,
	unsigned height,
	double scale)
{
	int windowed;
	int error;

	/* A refused resize leaves both the view and its page at the previous size. */
	error = view_dimensions(width, height);
	if (error != 0)
		return error;
	if (scale != 0.0 && !(scale >= 0.25 && scale <= 8.0))
		return EINVAL;

	/* A view of its own threads: the program's thread only queues the size (and the scale, resolved on the view's thread). */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_resize(view, width, height, scale);
		return error;
	}

	/* The size, and the page's scripts see it. */
	if (scale == 0.0)
		scale = view->device_scale;
	view->width = width;
	view->height = height;

	/* A change of scale keeps the place the view shows: its scroll, and the shift past an end, count device pixels. */
	if (scale != view->device_scale && view->device_scale > 0.0) {
		view->scroll_y = (layout_unit)((double)view->scroll_y * scale / view->device_scale);
		view->overscroll_y = (layout_unit)((double)view->overscroll_y * scale / view->device_scale);
		view->resized = 1;
	}
	view->device_scale = scale;
	if (view->page == NULL)
		return 0;
	page_set_device_scale(view->page, scale);
	page_set_viewport(view->page, (int)width, (int)height);

	/* The page is laid out at the new size when it is drawn next. */
	view->resized = 1;
	view_redraw(view);

	/* Succeeded: the page will fit the new size. */
	return 0;
}

/*
 * Gives the view the color scheme prefers-color-scheme tests: the page is
 * styled and laid out in it again when it changed.
 */
void
browser_view_set_color_scheme(
	struct browser_view *view,
	enum browser_color_scheme scheme)
{
	int dark;
	int windowed;

	/* A view of its own threads: the program's thread only queues the scheme. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_color_scheme(view, (int)scheme);
		return;
	}

	/* The scheme as 0 or 1; the same one changes nothing. */
	dark = 0;
	if (scheme == BROWSER_COLOR_SCHEME_DARK)
		dark = 1;
	if (dark == view->dark)
		return;

	/* The view's pages from now on, and the one shown at once. */
	view->dark = dark;
	if (view->page == NULL)
		return;
	page_set_color_scheme(view->page, dark);

	/* The page is laid out again when it is drawn next. */
	view->resized = 1;
	view_redraw(view);
}

/*
 * Tells the view whether its page can be seen.  Hidden, the page goes on
 * loading and running its scripts and sound, and the callbacks for the
 * title, the URL and the load still come, but no new frame is committed (a
 * program that settles or draws the view still gets one); shown again, the
 * view asks for a frame at once.  The same value again does nothing.
 */
void
browser_view_set_visible(
	struct browser_view *view,
	int visible)
{
	struct view_frames *frames;
	int windowed;
	int hidden;

	/* A view of its own threads: the program's thread only queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_visible(view, visible);
		return;
	}

	/* Nothing changes. */
	hidden = !visible;
	if (view->hidden == hidden)
		return;
	view->hidden = hidden;

	/* The frames on threads of their own (and those made from now on). */
	frames = NULL;
	if (view->front != NULL)
		frames = view_front_frames(view->front);
	if (frames != NULL)
		view_remotes_set_visible(view_frames_remotes(frames), !hidden);

	/* The page shown, and the ones that wait to be shown. */
	view_page_visible(view, view->page);
	view_page_visible(view, view->finishing);
	view_page_visible(view, view->parsing);

	/* A view that is seen again is drawn at once. */
	if (!view->hidden)
		view_redraw(view);
}

/* Tells whether the view's user cannot see it (browser_view_set_visible). */
int
view_hidden(
	const struct browser_view *view)
{
	return view->hidden;
}

/*
 * Tells the view the state of the program's window that the fullscreen
 * callback asked about (enum browser_fullscreen), when it is answered and
 * whenever it changes; the page's script takes it at its next rendering
 * update.
 */
void
browser_view_set_fullscreen(
	struct browser_view *view,
	enum browser_fullscreen state)
{
	int windowed;

	/* A view of its own threads: the program's thread only queues the state. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_fullscreen(view, (int)state);
		return;
	}

	/* The window's display mode: a refusal changes nothing, and the pages shown from now on are told it too. */
	if (state != BROWSER_FULLSCREEN_REFUSED)
		view->window_fullscreen = state != BROWSER_FULLSCREEN_NONE;

	/* The page shown hears it; with none, nothing asked. */
	if (view->page == NULL)
		return;
	bind_window_set_fullscreen(view->page->window, (int)state);
	if (view->page->window_fullscreen == view->window_fullscreen)
		return;
	page_set_window_fullscreen(view->page, view->window_fullscreen);

	/* The page is laid out again when it is drawn next (its display-mode queries). */
	view->resized = 1;
	view_redraw(view);
}

/*
 * Gives the view the size of the screen it is on, in CSS pixels (the
 * pages' screen and device-width media queries see it); 0 and 0 is not
 * known.
 */
void
browser_view_set_screen(
	struct browser_view *view,
	unsigned width,
	unsigned height)
{
	int windowed;

	/* A view of its own threads: the program's thread only queues the size. */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_screen(view, width, height);
		return;
	}

	/* A size past what a pair of whole numbers holds is not known. */
	if (width == 0U || height == 0U || width > (unsigned)INT_MAX || height > (unsigned)INT_MAX) {
		width = 0U;
		height = 0U;
	}

	/* Nothing changes when the size is the one known. */
	if (view->screen_width == width && view->screen_height == height)
		return;

	/* The view's pages from now on, and the one shown at once. */
	view->screen_width = width;
	view->screen_height = height;
	if (view->front != NULL && view_front_frames(view->front) != NULL)
		view_remotes_set_screen(view_frames_remotes(view_front_frames(view->front)), (int)width, (int)height);
	if (view->page == NULL)
		return;
	page_set_screen(view->page, (int)width, (int)height);

	/* The page is styled again when it is drawn next. */
	view->resized = 1;
	view_redraw(view);
}

/* The page shown's location (NULL before the first page). */
const char *
browser_view_url(
	const struct browser_view *view)
{
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->url;
	}

	/* The location kept for it. */
	return view->path;
}

/* The page shown's title, or its location when it has none. */
const char *
browser_view_title(
	const struct browser_view *view)
{
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->title;
	}

	/* A page without a title shows its location. */
	if (view->title.length == 0)
		return view->path;

	/* The title. */
	return wb_buffer_string(&view->title);
}

/* The height of the page shown's document in pixels (the page is laid out first when it changed). */
double
browser_view_document_height(
	struct browser_view *view)
{
	int error;
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->document_height * view_front_scale_ratio(view);
	}

	/* No page is no height. */
	if (view->page == NULL)
		return 0.0;

	/* A page that cannot be laid out has no height either. */
	error = view_update(view);
	if (error != 0)
		return 0.0;

	/* The layout's. */
	return (double)layout_to_px(view->page->layout.document_height);
}

/*
 * Reports a wait in milliseconds as a whole number of them, rounded up so a
 * timer is not reached a little early and waited for again in a busy loop
 * (a margin of a millionth of a millisecond absorbs the floating point's
 * error).
 */
static int
view_wait_ceil(
	double wait)
{
	int ms;

	/* Nothing left to wait for. */
	if (wait <= 1e-6)
		return 0;

	/* Up to the next millisecond. */
	ms = (int)wait;
	if ((double)ms < wait - 1e-6)
		ms++;
	return ms;
}

/*
 * Reports how long the caller may wait before calling browser_view_process
 * for the page's own clock: its timers and a playing media's pictures (-1:
 * until the view's wake).  The network keeps its own time.
 */
int
browser_view_timeout(
	const struct browser_view *view)
{
	double due;
	double page_now;
	double wait;
	int wait_ms;
	int timeout;
	int media;
	int found;
	int windowed;
	int asked;

	/* A view of its own threads keeps its clock on its own thread. */
	windowed = view_front_window(view);
	if (windowed) {
		return -1;
	}

	/* Callbacks left by the last call, a document that can be parsed further, and a parsed document whose sheets came, are due at once. */
	if (view->dispatch_left || view_parse_due(view) || (view->finishing != NULL && !page_sheets_blocking(view->finishing)))
		return 0;

	/* The next timer of the document being parsed; with no page shown, nothing else is timed. */
	timeout = view_parse_timeout(view);
	if (view->page == NULL)
		return timeout;

	/* An image's event to fire, or a navigation a script asked for, is due at once. */
	if (page_images_ready(view->page) || bind_navigation_pending(view->page->window))
		return 0;

	/* So is the answer to a request for files, and a drop whose files are read. */
	if (page_files_ready(view->page) || page_drag_ready(view->page))
		return 0;

	/* So is a script that was prepared on a parse thread. */
	if (page_scripts_prepared_ready(view->page))
		return 0;

	/* So is a full screen a script asked the program for. */
	asked = bind_window_fullscreen_pending(view->page->window);
	if (asked)
		return 0;

	/* A playing video's next picture. */
	media = page_media_timeout(view->page);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* A paste the program has not answered. */
	media = view_clipboard_timeout(&view->clipboard);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* A canvas's spare that may go. */
	media = page_canvas_timeout(view->page);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* A PDF viewer's zoom that has to rest before its tiles are asked. */
	media = page_pdf_timeout(view->page);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* The search in the page, which goes on while the view is seen; a page shown anew has its first round at once. */
	if (!view->hidden) {
		media = page_find_timeout(view->page, &view->find);
		if (view->find.on && view->page != view->find_page)
			media = 0;
		if (media >= 0 && (timeout < 0 || media < timeout))
			timeout = media;
	}

	/* A view transition carried to the page not revealed in time. */
	media = page_transition_timeout(view->page);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* The rooms kept for the next scenes, once nothing moves. */
	media = paint_scene_spare_timeout(view->scene);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* What a scroll or a layout brought under the pointer, once it rests. */
	media = view_over_timeout(view);
	if (media >= 0 && (timeout < 0 || media < timeout))
		timeout = media;

	/* The page's next timer, in the page's own time. */
	found = page_next_timer(view->page, &due);
	if (!found)
		return timeout;
	page_now = view_since(view->page_epoch);
	wait = due - page_now;
	if (wait < 0.0)
		wait = 0.0;
	if (wait > VIEW_WAIT_MAX)
		wait = VIEW_WAIT_MAX;

	/* The sooner of the two. */
	wait_ms = view_wait_ceil(wait);
	if (timeout < 0 || wait_ms < timeout)
		timeout = wait_ms;
	return timeout;
}

/*
 * Does the work due after the view's wake or its timeout: the network
 * (pages and images that arrived), the page's timers, the media's
 * engines, and the redraw and the new title when its scripts or its
 * images changed it.
 */
void
browser_view_process(
	struct browser_view *view)
{
	int windowed;
	int timeout;

	/* A view of its own threads: the program's side only (the state and the callbacks). */
	windowed = view_front_window(view);
	if (windowed) {
		view_front_process(view);
		return;
	}

	/* The round of work, then the navigation's marks the page reached in it. */
	view_process_round(view);
	view_over_settle(view);
	if (view->page != NULL)
		vm_pin_round_end(view->page->heap);
	view_clipboard_expire(&view->clipboard, view, view->page, &view->callbacks);
	view_stats_poll(view);

	/*
	 * The round is over.  A view that is the program's own (the script
	 * thread of a view with its own threads collects before its wait) runs
	 * a collection due soon now when nothing is due before a while, then
	 * the dead cells the last collection left unfinalized, for a moment.
	 */
	if (view->page != NULL && view_front_of(view) == NULL) {
		timeout = browser_view_timeout(view);
		if (timeout < 0 || timeout >= VIEW_IDLE_COLLECT_MS)
			(void)view_idle_collect(view, timeout);
	}
	if (view->page != NULL)
		(void)vm_heap_idle_sweep(view->page->heap, VIEW_IDLE_SWEEP_US);
}

/*
 * Tells the page what a scroll brought under a pointer that did not move,
 * once the scroll has rested for a moment: the element there gets :hover
 * and the crossing's events, as if the pointer had come to it.  A button
 * held, a drag, an open picker, and a frame of another agent under the
 * pointer keep what they have.
 */
static void
view_over_settle(
	struct browser_view *view)
{
	struct page_pointer pointer;
	int canceled;
	int error;
	int due;

	/* No page, nothing came under the pointer. */
	if (view->page == NULL)
		return;

	/* The round is noted; what it brought under the pointer is told once its time came. */
	page_over_note(view->page, (double)view->scroll_y, !view->pointer_tapped);
	due = page_over_take(view->page);
	if (!due)
		return;

	/* The pointer left the page, a button is held, or a frame, a drag or an open picker has it. */
	if (!view->pointer_inside || view->buttons_down != 0U || view->hover_frame != 0)
		return;
	if (view->drag_page == view->page || page_picker_shown(view->page))
		return;

	/* The element at the place as the page is laid out now. */
	view_page_time_sync(view);
	error = view_update(view);
	if (error != 0)
		return;
	view_pointer_at(view, view->pointer_x, view->pointer_y, 0, 0U, &pointer);
	error = page_pointer_mouse(view->page, PAGE_POINTER_OVER, &pointer, &canceled);
	if (error == 0)
		view_changed(view);
}

/* Reports how long until view_over_settle has something to tell, in milliseconds (-1: nothing waits to be told of). */
static int
view_over_timeout(
	const struct browser_view *view)
{
	uint64_t due;
	uint64_t now;
	int layouts;

	/* No page, or nothing that waits for the pointer. */
	if (view->page == NULL)
		return -1;
	layouts = view->pointer_inside && !view->pointer_tapped;
	due = page_over_next(view->page, layouts);
	if (due == UINT64_MAX)
		return -1;

	/* Up to the next millisecond. */
	now = wb_os_monotonic_ns();
	if (now >= due)
		return 0;
	return (int)((due - now + 999999U) / 1000000U);
}

/* Collects the page's heap while the view waits at most wait_ms (negative: no bound), when its collection is due soon; whether it did. */
int
view_idle_collect(
	struct browser_view *view,
	int wait_ms)
{
	int64_t wait_us;
	int collected;

	/* No page, no heap. */
	if (view->page == NULL)
		return 0;

	/* The C code that pinned slots has returned: what ran since the round is over too. */
	vm_pin_round_end(view->page->heap);

	/* The wait, in the heap's units. */
	wait_us = -1;
	if (wait_ms >= 0)
		wait_us = (int64_t)wait_ms * 1000;
	collected = vm_heap_idle_collect(view->page->heap, wait_us);
	return collected;
}

/* Finalizes the dead cells the last collection of the page's heap left, for about budget_us microseconds; how many blocks wait still. */
size_t
view_idle_sweep(
	struct browser_view *view,
	uint64_t budget_us)
{
	size_t left;

	/* No page, no heap. */
	if (view->page == NULL)
		return 0;
	left = vm_heap_idle_sweep(view->page->heap, budget_us);
	return left;
}

/* Does the round of a view that runs on this thread (browser_view_process). */
static void
view_process_round(
	struct browser_view *view)
{
	void *phase;
	uint64_t budget;
	int64_t started;
	struct page *shown;
	int changed;
	int error;

	/* The storage's failure to save, told on the view's console once. */
	error = wb_storage_queue_take_error(view->instance->queue);
	if (error != 0 && !view->storage_told) {
		view_storage_failed(view, error);
		view->storage_told = 1;
	}

	/* The page's clock first: the loader's callbacks read it. */
	view_page_time_sync(view);

	/* A view transition carried to the page not revealed in time: the page shows as it is. */
	if (view->page != NULL && page_transition_expire(view->page))
		view_redraw(view);

	/* The loader's news: the callbacks of the requests that ended, for a while (the rest at the next call). */
	view->dispatch_left = 0;
	if (view->loader != NULL) {
		budget = VIEW_DISPATCH_NS;
		if (view_front_yield_wanted(view))
			budget = VIEW_DISPATCH_BUSY_NS;
		view->dispatch_left = net_loader_dispatch_until_units(view->loader, wb_os_monotonic_ns() + budget, view_net_unit_begin,
		    view_net_unit_end, view);
	}

	/* A parsed document whose sheets came is shown (a phase of the round, which the units of its scripts break). */
	phase = view_front_unit_begin(view, 1);
	view_finish_check(view);
	view_front_unit_end(phase);

	/* The timers due of the document being parsed or waiting for its sheets, and a navigation its scripts asked for. */
	phase = view_front_unit_begin(view, 1);
	view_parse_timers(view);
	view_parse_navigation(view);
	view_front_unit_end(phase);
	if (view->page == NULL)
		return;

	/*
	 * The images that came fire their elements' events (each a unit of its own), before the timers: the rendering
	 * update they run lays the page out, and what the listeners change then joins that layout instead of asking
	 * for another one before the images are shown (the order the headless rounds keep too).
	 */
	phase = view_front_unit_begin(view, 1);
	error = page_images_checkpoint(view->page);
	view_front_unit_end(phase);

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
	if (view->page == NULL)
		return;

	/* The rooms kept for the next scenes go when none was made for a while. */
	paint_scene_spare_sweep(view->scene);

	/* The timers due by now, in the page's own time (each callback a unit of its own). */
	phase = view_front_unit_begin(view, 1);
	error = page_set_time(view->page, view_since(view->page_epoch));
	view_front_unit_end(phase);

	/* A rendering update among them may have taken long: the tasks they and it made due have a turn of their own. */
	started = wb_stats_now_us();
	while (error == 0 && view_tasks_due(view) && view_front_turn_left(view, wb_stats_now_us() - started)) {
		phase = view_front_unit_begin(view, 1);
		error = page_set_time(view->page, view_since(view->page_epoch));
		view_front_unit_end(phase);
	}

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* A drop whose files are read: the page hears of it. */
	view_drag_round(view);
	if (view->page == NULL)
		return;

	/* A request for files the program answered: its input hears of it. */
	phase = view_front_unit_begin(view, 1);
	error = page_files_process(view->page);
	view_front_unit_end(phase);

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
	if (view->page == NULL)
		return;

	/* The media's engines: their states and the pictures due. */
	phase = view_front_unit_begin(view, 1);
	page_media_process(view->page);
	bind_web_audio_process(view->page);
	bind_webgl_process(view->page->heap);
	bind_wasm_process(view->page);
	bind_webgpu_process(view->page->heap);
	view_front_unit_end(phase);

	/* A navigation the scripts asked for (a location, a form's submit, a link they clicked) goes like a followed link, from the URL they gave the page; a new window or a full screen they asked for goes to the program. */
	phase = view_front_unit_begin(view, 1);
	(void)view_update_location(view);
	view_script_open(view);
	if (view->page == NULL) {
		view_front_unit_end(phase);
		return;
	}
	view_script_fullscreen(view);
	shown = view->page;
	view_script_navigation(view);
	/* What the scripts asked for is under way: a Blob kept for it is let go (one read for a new page is already). */
	if (view->page == shown && shown != NULL)
		bind_object_url_kept_release(shown->window);
	view_front_unit_end(phase);
	if (view->page == NULL)
		return;

	/*
	 * A title changed without a redraw following: an iframe's thread may change the document before an entry of this
	 * round lays it out (a pointer's move looks for what is under it), and a title draws nothing, so the page then
	 * seems to need nothing below.  A callback of the title may stop or load the view's page.
	 */
	if (view->page->document->generation != view->title_generation)
		view_update_title(view);
	if (view->page == NULL)
		return;

	/* The search in the page goes on over the page as the scripts left it. */
	view_find_round(view);
	if (view->page == NULL)
		return;

	/* A page the scripts, the images and the media left as it was, and where it was, needs nothing more. */
	changed = page_needs_layout(view->page);
	if (!changed)
		changed = page_needs_paint(view->page);
	if (!changed)
		changed = view->page->scroll_requested;
	if (!changed)
		changed = view->page->scroll_mark_ended;
	view->page->scroll_mark_ended = 0;
	if (!changed)
		return;

	/* The redraw, which lays the page out again, and the title the scripts may have set. */
	phase = view_front_unit_begin(view, 1);
	view_redraw(view);
	view_update_title(view);
	view_front_unit_end(phase);
}

/* Tells whether a timer of the page is due already and nothing it asked for waits for the round to go on. */
static int
view_tasks_due(
	const struct browser_view *view)
{
	double due;
	int found;

	/* A navigation the scripts asked for leaves the page. */
	if (bind_navigation_pending(view->page->window))
		return 0;

	/* The next timer (an animation frame that waits for its present is none). */
	found = page_next_timer(view->page, &due);
	return found && due <= view_since(view->page_epoch);
}

/* Starts a unit of the script thread's work for a callback of the loader (the view is the context); NULL in a view of the caller's own thread. */
static void *
view_net_unit_begin(
	void *context)
{
	void *unit;

	/* The view's agent's unit. */
	unit = view_front_unit_begin(context, 0);

	/* Succeeded: the unit, or none. */
	return unit;
}

/* Ends the unit of a callback of the loader. */
static void
view_net_unit_end(
	void *context,
	void *unit)
{
	/* The view's agent's unit. */
	(void)context;
	view_front_unit_end(unit);
}

/* Tells the page's timers (a view of its own threads) whether to end their round early: an input or a frame owed waits. */
static int
view_page_yield(
	void *context)
{
	/* The view's script thread knows. */
	return view_front_yield_wanted(context);
}

/* Moves the clock of the page shown to the view's clock now, for what runs before the timers (no timer runs). */
void
view_page_time_sync(
	struct browser_view *view)
{
	/* No page, no clock. */
	if (view->page == NULL)
		return;

	/* The view's clock less the page's start. */
	page_advance_time(view->page, view_since(view->page_epoch));
}

/* Reports the clock of a page of the view, in milliseconds since it began (its timers' time), for the iframes' threads. */
double
view_page_time(
	const struct browser_view *view,
	const struct page *page)
{
	/* A page not shown yet (parsed, or waiting for its sheets) counts from when it was made. */
	if (page != view->page)
		return view_since(view->open_epoch);

	/* The view's clock less the page's start. */
	return view_since(view->page_epoch);
}

/* How far the page is scrolled, in pixels. */
double
browser_view_scroll_y(
	const struct browser_view *view)
{
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->scroll_y * view_front_scale_ratio(view);
	}

	/* The scroll in pixels. */
	return (double)layout_to_px(view->scroll_y);
}

/*
 * Reports the scroll the drawing thread drew the page at last, in pixels
 * (less the shift past an end).
 */
double
browser_view_drawn_scroll_y(
	const struct browser_view *view)
{
	/* A view of its own threads: the scroll of the last drawing. */
	if (view->front != NULL)
		return (double)layout_to_px(view_front_drawn_scroll(view));

	/* A view of the caller's thread draws at the scroll it has now. */
	if (view->page == NULL)
		return 0.0;
	return (double)layout_to_px(view_drawn_scroll(view));
}

/* Tells whether a scroll the program placed has not yet reached the scroll browser_view_scroll_y reports. */
int
browser_view_scroll_pending(
	const struct browser_view *view)
{
	/* Only a view of its own threads runs the program's scroll later. */
	if (!view_front_window(view))
		return 0;
	return view_front_scroll_pending(view);
}

/*
 * Reports how far the page's scroll has moved, since the view was made,
 * only to keep the content it shows in its place, in CSS pixels.
 */
double
browser_view_scroll_held(
	const struct browser_view *view)
{
	const struct view_snapshot *shown;
	int windowed;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->scroll_held;
	}

	/* The sum so far. */
	return view->scroll_held;
}

/*
 * Places the scroll at a point of the document, in pixels, kept inside the
 * document (the page does not scroll sideways yet: x is not used).  The
 * page gets no wheel event; a change is drawn again.  Reports ENOENT when
 * no page is shown, or the layout's error.
 */
int
browser_view_scroll_to(
	struct browser_view *view,
	double x,
	double y)
{
	layout_unit before;
	double held;
	int error;
	int windowed;

	UNUSED_PARAMETER(x);

	/* A view of its own threads: the program's thread only queues the scroll. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_scroll_to(view, x, y);
		return error;
	}

	/* No page, no scroll. */
	if (view->page == NULL)
		return ENOENT;

	/* The page's clock first: a scroll event it gets reads it. */
	view_page_time_sync(view);

	/* The document as it is laid out now, which the scroll stays inside; the point moves with the content the layout moved the scroll for. */
	held = view->scroll_held;
	error = view_update(view);
	if (error != 0)
		return error;
	y += (view->scroll_held - held) * view->device_scale;

	/* Not a page whose overflow keeps the person from scrolling it. */
	if (!view_user_scrolls(view))
		return 0;

	/* The new place, within the document. */
	before = view->scroll_y;
	view->scroll_y = layout_place_from_px((float)y);
	view_clamp_scroll(view, 1);

	/* A change is drawn again. */
	if (view->scroll_y != before)
		view_redraw(view);

	/* Succeeded: the scroll is placed. */
	return 0;
}

/*
 * Runs a scroll the program placed (the script thread's side of a view of
 * its own threads): the program placed it from base, the page's scroll as
 * it knew it, so the page's scroll moves by the difference from where it is
 * now (a script's scroll since is kept, the placement adds to it).
 */
int
view_place_scroll(
	struct browser_view *view,
	double y,
	double base)
{
	double now;
	int error;

	/* No page, no scroll. */
	if (view->page == NULL)
		return ENOENT;

	/* Where the page is now, a script's scroll taken in. */
	error = view_update(view);
	if (error != 0)
		return error;
	now = (double)layout_to_px(view->scroll_y);

	/* A page still where the program knew it, but for the rounding to layout units (which would add up over a glide's many placements), goes to the place itself. */
	if (fabs(now - base) < VIEW_PLACE_SLACK)
		return browser_view_scroll_to(view, 0.0, y);

	/* Moved by the difference. */
	return browser_view_scroll_to(view, 0.0, now + (y - base));
}

/*
 * Reports how far the page scrolls at most, in pixels: the document as it
 * is laid out now less the view (0 when it fits; sideways always 0, the
 * page does not scroll sideways yet).  Reports ENOENT when no page is
 * shown, or the layout's error.
 */
int
browser_view_scroll_range(
	struct browser_view *view,
	double *largest_x,
	double *largest_y)
{
	layout_unit limit;
	int error;
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		*largest_x = shown->largest_x * view_front_scale_ratio(view);
		*largest_y = shown->largest_y * view_front_scale_ratio(view);
		return shown->range_error;
	}

	/* Nothing scrolls without a page. */
	*largest_x = 0.0;
	*largest_y = 0.0;
	if (view->page == NULL)
		return ENOENT;

	/* The document as it is laid out now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The document's height less the view's. */
	limit = view_scroll_limit(view->page->layout.document_height, view->height);
	if (!view_user_scrolls(view))
		limit = 0;
	*largest_y = (double)layout_to_px(limit);

	/* Succeeded: the range is reported. */
	return 0;
}

/*
 * Draws the content shifted by a distance in pixels (positive down and
 * right) without moving the scroll: a rubber band past an end of the
 * document, the gap showing the page's canvas.  The shift is at most the
 * view's height either way (the page does not scroll sideways yet: dx is
 * not used), is the drawing's alone (the pointer and the page's events
 * are placed without it), and goes with the page (a new page starts
 * without it).  A change is drawn again.
 */
int
browser_view_set_overscroll(
	struct browser_view *view,
	double dx,
	double dy)
{
	layout_unit shift;
	int windowed;
	int error;

	UNUSED_PARAMETER(dx);

	/* A view of its own threads: the program's thread only queues the shift. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_overscroll(view, dx, dy);
		return error;
	}

	/* At most the view's height either way. */
	shift = view_overscroll_shift(dy, view->height);

	/* The same shift needs nothing. */
	if (shift == view->overscroll_y)
		return 0;

	/* The new shift, drawn. */
	view->overscroll_y = shift;
	if (view->page != NULL)
		view_redraw(view);

	/* Succeeded: the content is drawn shifted. */
	return 0;
}

/* The pointer moves over the view: its place is kept for the wheel and the buttons, and the page gets mousemove there. */
int
browser_view_pointer_move(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	int canceled;
	int routed;
	int windowed;
	int error;
	int taken;
	int gripped;

	/* A view of its own threads: the program's thread only queues the move. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_pointer_move(view, x, y, modifiers);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* While the page's drag is under way the program tells where it is (browser_view_drag_over): a move left from before reaches nothing. */
	if (view->page != NULL && view->drag_page == view->page && !view->page->drag.waiting)
		return 0;

	/* The place, and the pointer is over the view. */
	view->pointer_x = x;
	view->pointer_y = y;
	view->pointer_inside = 1;
	view->pointer_tapped = 0;

	/* An open select picker takes the move, over frames too. */
	if (view->page != NULL && page_picker_shown(view->page)) {
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, x, y, 0, modifiers, &pointer);
		error = page_picker_move(view->page, &pointer, &taken);
		if (taken)
			view_changed(view);
		if (error != 0 || taken)
			return error;
	}

	/* Over a frame of another agent, the frame's move. */
	routed = view_route_pointer(view, x, y, "mousemove", 0, modifiers, 0.0f, 0.0f, view->buttons_down != 0U, 0U);
	if (routed)
		return 0;

	/* No page, nothing to tell. */
	if (view->page == NULL)
		return 0;

	/* The page gets mousemove at the place (the boxes are the page's as it is now). */
	error = view_update(view);
	if (error != 0)
		return error;
	view_pointer_at(view, x, y, 0, modifiers, &pointer);
	pointer.moves = view->moves;
	pointer.move_count = view->move_count;
	error = page_pointer_mouse(view->page, PAGE_POINTER_MOVE, &pointer, &canceled);
	if (error == 0 && !canceled)
		error = page_list_box_drag(view->page, &pointer);

	/* A held resize grip takes the move: no selection or drag begins, even when mousemove was canceled. */
	gripped = 0;
	if (error == 0)
		error = page_grip_drag(view->page, &pointer, &gripped);
	if (error == 0 && !canceled)
		page_list_bar_drag(view->page, &pointer);
	if (error == 0 && !canceled)
		error = page_range_drag(view->page, &pointer);

	/* A press on a draggable element is dragged, else a selection's drag goes on; a canceled mousemove stops neither. */
	taken = 0;
	if (error == 0 && !gripped)
		error = page_drag_press(view->page, &pointer, &taken);
	if (error == 0 && !taken && !gripped)
		error = page_selecting_drag(view->page, &pointer);

	/* A press the page gave up for a drag is no more the page's, whether or not the program took the drag. */
	if (view->page->pointers[0].given_up) {
		view->page->pointers[0].given_up = 0;
		view_press_give_up(view);
	}
	if (error != 0)
		return error;

	/* The page as the listeners and a list box's or a slider's drag left it is drawn again. */
	view_changed(view);

	/* Succeeded: the place is kept and the page told. */
	return 0;
}

/*
 * A pointer button is pressed or let go at a place in the view: the page
 * gets mousedown or mouseup there.  Unless they are canceled, a press of
 * the main button moves the focus to what it lands on; a release of the
 * button pressed near its press is a click (the main button's click
 * follows the link under it), or a step through the history (the back and
 * forward buttons).
 */
int
browser_view_pointer_button(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers)
{
	struct view_held input;
	int held;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the button. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_pointer_button(view, x, y, button, pressed, modifiers);
		return error;
	}

	/* A paste or a cut that waits for the program holds what comes after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_BUTTON;
	input.first = button;
	input.second = pressed;
	input.modifiers = modifiers;
	input.x = x;
	input.y = y;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The button, as a view of this thread carries it out. */
	error = view_button_effect(view, x, y, button, pressed, modifiers, 0U);
	return error;
}

/*
 * A finger's tap: the page gets the mouse events of a button pressed and let go at the place (a click when nothing
 * moved it), after the pointer events of the finger itself, which browser_view_touch has told.
 */
int
browser_view_touch_tap(
	struct browser_view *view,
	uint32_t contact,
	float x,
	float y,
	int button,
	uint32_t modifiers)
{
	struct view_held input;
	int held;
	int error;
	int windowed;
	int slid;

	/* A finger has a number. */
	if (contact == 0U)
		return EINVAL;

	/* A view of its own threads: the program's thread only queues the tap. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_touch_tap(view, contact, x, y, button, modifiers);
		return error;
	}

	/* The tap of a finger that had a slider was the slider's alone (a long press still asks for the menu). */
	if (view->page != NULL && button == BROWSER_BUTTON_PRIMARY) {
		slid = page_pointer_slid(view->page, contact);
		if (slid)
			return 0;
	}

	/* A paste or a cut that waits for the program holds what comes after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_TAP;
	input.contact = contact;
	input.first = button;
	input.modifiers = modifiers;
	input.x = x;
	input.y = y;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The press, then the release at the same place. */
	error = view_button_effect(view, x, y, button, 1, modifiers, contact);
	if (error != 0)
		return error;
	error = view_button_effect(view, x, y, button, 0, modifiers, contact);
	if (error != 0)
		return error;

	/* Succeeded: the tap is carried out. */
	return 0;
}

/* Carries out a pointer button of the mouse, or of a tap (contact is the finger's number, 0 for the mouse), on the view's own thread. */
static int
view_button_effect(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers,
	uint32_t contact)
{
	uint32_t generation;
	int64_t navigations;
	int64_t now;
	int error;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/*
	 * Under a drag of the page's, a release is not the page's.  A press says
	 * the drag is over though the program did not end it (no press reaches
	 * the window during the program's drag): it ends first.
	 */
	if (view->page != NULL && view->drag_page == view->page && !view->page->drag.waiting) {
		if (!pressed)
			return 0;
		error = page_drag_end(view->page, BROWSER_DRAG_NONE);
		view_drag_forget(view);
		if (error != 0)
			return error;
	}

	/* What a release can change (the document, or the page shown) is read before the button is carried out. */
	generation = view_document_generation(view);
	navigations = portable_atomic_load(&view->stats.nav_count, PORTABLE_ACQUIRE);

	/* The button, as a view of this thread carries it out. */
	error = view_pointer_button_run(view, x, y, button, pressed, modifiers, contact);

	/* A release that changed the document or began a navigation was a click with an effect. */
	if (!pressed) {
		if (generation != view_document_generation(view) ||
		    navigations != portable_atomic_load(&view->stats.nav_count, PORTABLE_ACQUIRE)) {
			now = wb_stats_now_us();
			portable_atomic_fetch_add(&view->stats.input_effect_count, 1, PORTABLE_RELAXED);
			portable_atomic_store(&view->stats.input_effect_last_us, now, PORTABLE_RELAXED);
		}
	}

	/* Reports what the button's carrying out reported. */
	return error;
}

/* Carries out a pointer button on the view's own thread (browser_view_pointer_button; contact is the finger's number of a tap, 0 for the mouse). */
static int
view_pointer_button_run(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers,
	uint32_t contact)
{
	struct page_pointer pointer;
	struct vm_heap *heap;
	struct dom_element *focused;
	float distance_x;
	float distance_y;
	const char *type;
	unsigned before;
	unsigned bit;
	int clicked;
	int gripped;
	int canceled;
	int error;
	int routed;
	int held;
	int menu;
	int taken;
	unsigned edits;
	struct wb_buffer link;

	/* The count of the clicks in a row, which the page or the frame of another agent is told. */
	view_count_clicks(view, x, y, button, pressed, modifiers, contact);

	/* The place of a press that may ask for a menu, kept before the press is routed to a frame. */
	if (pressed && button == BROWSER_BUTTON_SECONDARY) {
		view->menu_x = x;
		view->menu_y = y;
	}

	/* The buttons held, as the events of this press or release see them. */
	bit = view_button_bit(button);
	before = view->buttons_down;
	if (pressed)
		view->buttons_down |= bit;
	else
		view->buttons_down &= ~bit;

	/* The release of a press given up for a drag reaches no page and clicks nothing; a new press of the button is its own. */
	if (contact == 0U && pressed)
		view->buttons_given_up &= ~bit;
	if (contact == 0U && !pressed && (view->buttons_given_up & bit) != 0U) {
		view->buttons_given_up &= ~bit;
		if (view->buttons_down == 0U)
			view->press_frame = 0;
		return 0;
	}

	/*
	 * Over a frame of another agent, the frame's press or release (a press there sends it the keys too); while a
	 * button is held, the input goes where the first press went, the page or a frame, wherever the pointer is.
	 */
	held = before != 0U;
	if (pressed)
		held = (before & ~bit) != 0U;

	/* An open select picker (or a press or finger it took) comes before the frames it is drawn over. */
	if (view->page != NULL && page_picker_busy(view->page)) {
		error = view_update(view);
		if (error != 0)
			return error;
		view->pointer_x = x;
		view->pointer_y = y;
		view->pointer_inside = 1;
		view_pointer_at(view, x, y, button, modifiers, &pointer);
		pointer.contact = contact;
		error = page_picker_button(view->page, &pointer, pressed, &taken);
		if (taken) {
			view->press_button = -1;
			view_changed(view);
		}
		if (error != 0 || taken)
			return error;
	}

	if (pressed && !held)
		view->press_frame = 0;
	type = "mouseup";
	if (pressed)
		type = "mousedown";
	routed = view_route_pointer(view, x, y, type, button, modifiers, 0.0f, 0.0f, held, contact);
	if (view->buttons_down == 0U)
		view->press_frame = 0;
	if (routed) {
		view->press_button = -1;
		return 0;
	}

	/* The place, which the pointer is at now. */
	view->pointer_x = x;
	view->pointer_y = y;
	view->pointer_inside = 1;
	view->pointer_tapped = contact != 0U;

	/*
	 * A release is a click of its own button when a press of any button went down nearly there with no release
	 * since (the last press is the one measured from): with two buttons held, the first let go clicks, the other not.
	 */
	clicked = 0;
	if (!pressed && view->press_button != -1) {
		distance_x = fabsf(x - view->press_x);
		distance_y = fabsf(y - view->press_y);
		if (distance_x <= VIEW_CLICK_SLOP && distance_y <= VIEW_CLICK_SLOP)
			clicked = 1;
	}

	/* A new press of the main button ends a selection's drag, even when its mousedown is canceled. */
	if (pressed && button == BROWSER_BUTTON_PRIMARY && view->page != NULL)
		page_selecting_forget(view->page);

	/* A press remembers its button and place; any release ends the press. */
	view->press_button = -1;
	if (pressed) {
		view->press_button = button;
		view->press_x = x;
		view->press_y = y;
	}

	/* The page gets mousedown or mouseup (there is nothing to press without a page). */
	canceled = 0;
	if (view->page != NULL) {
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, x, y, button, modifiers, &pointer);
		pointer.contact = contact;

		/* The element that has the focus now is compared after the listeners ran, which may take it out of the document. */
		heap = view->page->heap;
		focused = page_focused_element(view->page);
		error = vm_heap_add_root(heap, (struct vm_cell **)&focused);
		if (error != 0)
			return error;

		if (contact != 0U) {
			/* A tap's press or release: the mouse events only (the finger's pointer events were told). */
			error = page_pointer_compat(view->page, pressed ? PAGE_POINTER_PRESS : PAGE_POINTER_RELEASE, contact, &pointer, &canceled);
		} else if (pressed) {
			error = page_pointer_mouse(view->page, PAGE_POINTER_PRESS, &pointer, &canceled);
		} else {
			error = page_pointer_mouse(view->page, PAGE_POINTER_RELEASE, &pointer, &canceled);
		}

		/* A listener of the press that moved the focus moved the keys, whatever a frame says of a press before. */
		if (pressed && view->front != NULL && page_focused_element(view->page) != focused)
			view_remotes_page_pressed(view_frames_remotes(view_front_frames(view->front)));
		vm_heap_remove_root(heap, (struct vm_cell **)&focused);
		if (error != 0)
			return error;
	}

	/* A press of the mouse on a resize grip is the grip's (unless mousedown was canceled): it moves no focus. */
	gripped = 0;
	if (pressed &&
	    !canceled &&
	    button == BROWSER_BUTTON_PRIMARY &&
	    contact == 0U &&
	    view->page != NULL) {
		error = page_grip_press(view->page, &pointer, &gripped);
		if (error != 0)
			return error;
	}

	/* The press of the main button moves the focus, unless mousedown was canceled (in the boxes the listeners left: no autofocus or fixup comes first). */
	if (pressed &&
	    !canceled &&
	    !gripped &&
	    button == BROWSER_BUTTON_PRIMARY &&
	    view->page != NULL) {
		error = view_update_page(view);
		if (error != 0)
			return error;

		/* A slider takes the value under the press before the focus moves, so its input comes before focus. */
		error = page_range_press(view->page, &pointer);
		if (error != 0)
			return error;

		/* The boxes as the slider's input listeners left them. */
		error = view_update_page(view);
		if (error != 0)
			return error;
		if (contact == 0U)
			error = page_focus_pressed(view->page, &pointer);
		else
			error = page_focus_at(view->page, &pointer);

		/* The keys go where the press left the focus, whatever a frame says of a press before. */
		if (view->front != NULL)
			view_remotes_page_pressed(view_frames_remotes(view_front_frames(view->front)));
		view_focus_chosen(view, 0);
		if (error == 0)
			error = page_list_box_press(view->page, &pointer);
		if (error == 0)
			page_list_bar_press(view->page, &pointer);
		if (error == 0)
			error = page_picker_press_default(view->page, &pointer);
		if (error != 0)
			return error;
	}

	/* The press of the secondary button, for a menu, or of the middle one places the focus and the selection, unless mousedown was canceled. */
	if (pressed &&
	    !canceled &&
	    (button == BROWSER_BUTTON_SECONDARY || button == BROWSER_BUTTON_MIDDLE) &&
	    view->page != NULL) {
		error = view_update_page(view);
		if (error != 0)
			return error;
		error = page_menu_press(view->page, &pointer);

		/* The keys go where the press left the focus, whatever a frame says of a press before. */
		if (view->front != NULL)
			view_remotes_page_pressed(view_frames_remotes(view_front_frames(view->front)));
		view_focus_chosen(view, 0);
		if (error != 0)
			return error;
	}

	/* The main button's release after a press that changed a list box's selection fires input and change, unless mouseup was canceled. */
	if (!pressed && button == BROWSER_BUTTON_PRIMARY && view->page != NULL) {
		error = page_list_box_release(view->page, canceled);
		if (error != 0)
			return error;
	}

	/* The release of a slider's press fires change when the value moved (even when mouseup was canceled). */
	if (!pressed && button == BROWSER_BUTTON_PRIMARY && view->page != NULL) {
		page_list_bar_release(view->page);
		page_grip_release(view->page);
		error = page_range_release(view->page);
		if (error != 0)
			return error;
	}

	/*
	 * The press of the secondary button is followed by contextmenu, even when mousedown was canceled (as on the
	 * desktops that show their menu on the press); a contextmenu the page did not cancel lets the program show its menu.
	 */
	if (pressed && button == BROWSER_BUTTON_SECONDARY && view->page != NULL) {
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, x, y, button, modifiers, &pointer);
		pointer.contact = contact;

		/* The link the press landed on, taken before the listeners, which may move or take it away. */
		wb_buffer_init(&link);
		error = view_menu_link(view, &pointer, &link);
		if (error == 0)
			error = page_mouse_menu(view->page, &pointer, &menu);
		if (error != 0) {
			wb_buffer_release(&link);
			return error;
		}

		/* The program hears what can be done now, after the listeners, unless the page canceled the menu. */
		if (!menu && view->page != NULL && view->callbacks.context_menu != NULL) {
			error = page_menu_edits(view->page, &edits);
			if (error != 0) {
				wb_buffer_release(&link);
				return error;
			}
			view_menu_tell(view, edits, link.length > 0U ? wb_buffer_string(&link) : NULL);
		}
		wb_buffer_release(&link);
	}

	/* The page as the listeners and the focus left it is drawn again. */
	view_changed(view);

	/* The main button's click comes however far from the press the release was, unless the press could have begun a drag and drop. */
	if (!pressed && contact == 0U && view->page != NULL) {
		if (view->page->pointers[0].click_far)
			clicked = 1;
	}

	/* A release that is not a click only ends a selection's drag (a canceled mouseup is still followed by its click). */
	if (!clicked) {
		error = view_selecting_release(view, x, y, button, pressed, modifiers);
		return error;
	}

	/* The main button's click, then the end of the selection's drag. */
	if (button == BROWSER_BUTTON_PRIMARY) {
		error = view_click(view, x, y, modifiers, contact);
		if (error != 0)
			return error;
		error = view_selecting_release(view, x, y, button, pressed, modifiers);
		if (error != 0)
			return error;
		return 0;
	}

	/* Any other button's click is auxclick. */
	if (view->page != NULL) {
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, x, y, button, modifiers, &pointer);
		pointer.contact = contact;
		error = page_mouse_click(view->page, &pointer, &menu);
		if (error != 0)
			return error;

		/* The middle button's click the page did not cancel opens the link under it in a window behind the page. */
		if (!menu && button == BROWSER_BUTTON_MIDDLE && view->page != NULL) {
			error = page_link_click_apart(view->page);
			if (error != 0)
				return error;
		}
		view_changed(view);
	}

	/* The back and forward buttons step through the history unless mouseup was canceled (a failure goes to the load callback). */
	if (!canceled && button == BROWSER_BUTTON_BACK)
		(void)browser_view_go(view, -1);
	if (!canceled && button == BROWSER_BUTTON_FORWARD)
		(void)browser_view_go(view, 1);

	/* Succeeded: the button is carried out. */
	return 0;
}

/*
 * Counts the clicks in a row of a press or a release (view->clicks): a press of the mouse's button soon after its
 * press before, near it and with the same modifiers, is the next of them (at most VIEW_CLICKS_MAX); its release keeps
 * the press's count, and the release of another button is a click of its own.  A tap is one click.
 */
static void
view_count_clicks(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers,
	uint32_t contact)
{
	uint64_t now;
	int again;

	/* A tap is a click of its own, and the mouse's clicks start again after it. */
	if (contact != 0U) {
		view->clicks = 1;
		view->clicks_last = 0;
		return;
	}

	/* A release tells the count of its press. */
	if (!pressed) {
		view->clicks = 1;
		if (view->clicks_last != 0 && button == view->clicks_button)
			view->clicks = view->clicks_last;
		return;
	}

	/* A press soon after the one before, near it, of the same button and modifiers, is the next click in a row. */
	now = wb_os_monotonic_ns();
	again = view->clicks_last != 0 &&
		button == view->clicks_button &&
		modifiers == view->clicks_modifiers &&
		now - view->clicks_ns <= VIEW_CLICKS_NS &&
		fabsf(x - view->clicks_x) <= VIEW_CLICKS_SLOP &&
		fabsf(y - view->clicks_y) <= VIEW_CLICKS_SLOP;
	view->clicks = 1;
	if (again) {
		view->clicks = view->clicks_last + 1;
		if (view->clicks > VIEW_CLICKS_MAX)
			view->clicks = VIEW_CLICKS_MAX;
	}

	/* The press is the one the next is measured from. */
	view->clicks_button = button;
	view->clicks_modifiers = modifiers;
	view->clicks_x = x;
	view->clicks_y = y;
	view->clicks_ns = now;
	view->clicks_last = view->clicks;
}

/* The pointer leaves the view: a press under way is no longer a click. */
int
browser_view_pointer_leave(
	struct browser_view *view)
{
	struct page_pointer pointer;
	int canceled;
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues the leave. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_pointer_leave(view);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* Nothing is pressed or pointed at any more. */
	view->pointer_inside = 0;
	view->press_button = -1;
	view->buttons_down = 0U;
	view->press_frame = 0;

	/* The frame of another agent the pointer was over is left. */
	view_route_leave(view, view->pointer_x, view->pointer_y);

	/* The page's pointer leaves the element it was over. */
	if (view->page != NULL) {
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, view->pointer_x, view->pointer_y, 0, 0U, &pointer);
		error = page_pointer_mouse(view->page, PAGE_POINTER_LEAVE, &pointer, &canceled);
		if (error != 0)
			return error;

		/* No release of a slider that was held will come, nor of a selection's drag. */
		page_list_bar_release(view->page);
		page_grip_release(view->page);
		error = page_range_release(view->page);
		if (error != 0)
			return error;
		page_selecting_forget(view->page);
		view_changed(view);
	}

	/* Succeeded: the pointer is gone. */
	return 0;
}

/*
 * Gives up the press under way of the mouse, or of Space, without a click:
 * the page hears no mouseup and no keyup, a capture and a drag in the page
 * (a slider, a list box, a selection) end, and no button is held.
 */
int
browser_view_cancel_press(
	struct browser_view *view)
{
	struct view_held input;
	struct page_pointer pointer;
	int canceled;
	int held;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the cancel. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_cancel_press(view);
		return error;
	}

	/* A paste or a cut that waits for the program holds what comes after it: the press it holds is cancelled after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_CANCEL;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* A press that went into a frame of another agent is the frame's to give up. */
	view_route_cancel(view);

	/* No button is held, and no release is a click. */
	view->press_button = -1;
	view->buttons_down = 0U;
	view->press_frame = 0;

	/* The page lets go of the press: its capture, its drags and Space's arming. */
	if (view->page != NULL) {
		view->page->space_armed = 0;
		view_pointer_at(view, view->pointer_x, view->pointer_y, 0, 0U, &pointer);
		error = page_pointer_mouse(view->page, PAGE_POINTER_CANCEL, &pointer, &canceled);
		if (error != 0)
			return error;

		/* A drag in a list box ends. */
		error = page_list_box_release(view->page, 1);
		if (error != 0)
			return error;

		/* And one on a slider. */
		page_list_bar_release(view->page);
		page_grip_release(view->page);
		error = page_range_release(view->page);
		if (error != 0)
			return error;

		/* And a selection being made. */
		page_selecting_forget(view->page);
		view_changed(view);
	}

	/* Succeeded: nothing is pressed. */
	return 0;
}

/* A finger goes down, moves, is lifted or is taken away: the page gets the pointer events of it. */
int
browser_view_touch(
	struct browser_view *view,
	int kind,
	uint32_t contact,
	float x,
	float y,
	uint32_t modifiers)
{
	int error;
	int windowed;

	/* A kind there is, and a finger has a number. */
	if (kind < BROWSER_TOUCH_DOWN || kind > BROWSER_TOUCH_CANCEL || contact == 0U)
		return EINVAL;

	/* A view of its own threads: the program's thread only queues the finger. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_touch(view, kind, contact, x, y, modifiers);
		return error;
	}

	/* The finger, as a view of this thread carries it out. */
	error = view_touch_run(view, kind, contact, x, y, modifiers);
	return error;
}

/* Carries out a finger on the view's own thread (browser_view_touch). */
static int
view_touch_run(
	struct browser_view *view,
	int kind,
	uint32_t contact,
	float x,
	float y,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	struct page_pointer routed;
	struct page_scroll_state state;
	struct view_frames *frames;
	uint64_t frame;
	unsigned actions;
	int error;
	int taken;
	int picks;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* A page that cannot be asked leaves the finger to the program. */
	actions = BROWSER_TOUCH_AUTO;
	if (view->page == NULL) {
		if (kind == BROWSER_TOUCH_DOWN)
			view_touch_record(view, contact, actions);
		return 0;
	}

	/* The boxes the finger is over are the page's as it is now. */
	error = view_update(view);
	if (error != 0) {
		if (kind == BROWSER_TOUCH_DOWN)
			view_touch_record(view, contact, actions);
		return error;
	}

	/* The page's pointer events; the answer to a finger that went down is kept (the page's bits are the program's). */
	view_pointer_at(view, x, y, 0, modifiers, &pointer);

	/* An open select picker takes the finger, over frames too (a finger down is offered even with none open, so an old one is forgotten). */
	if (kind == BROWSER_TOUCH_DOWN || page_picker_busy(view->page)) {
		error = page_picker_touch(view->page, kind, contact, &pointer, &taken);
		if (taken) {
			/*
			 * No pan or zoom for that finger, so the program does not wait for one; on a list that scrolls, the
			 * pan up and down that moves it.
			 */
			if (kind == BROWSER_TOUCH_DOWN) {
				actions = 0U;
				picks = page_picker_scroll_range(view->page, &pointer, &state);
				if (picks)
					actions = BROWSER_TOUCH_PAN_UP | BROWSER_TOUCH_PAN_DOWN;
				view_touch_frame_record(view, contact, 0);
				view_touch_record(view, contact, actions);
			}
			view_changed(view);
		}
		if (error != 0 || taken)
			return error;
	}

	/* A finger that went down into a frame of another agent keeps its input there, wherever it is (a finger down elsewhere is the page's). */
	frame = 0;
	if (kind == BROWSER_TOUCH_DOWN) {
		frame = view_route_at(view, 0, x, y, &routed);
	} else if (view_touch_frame_of(view, contact, &frame) && frame != 0) {
		frame = view_route_at(view, frame, x, y, &routed);
	}
	if (frame != 0) {
		routed.modifiers = view_bind_modifiers(modifiers);
		frames = view_front_frames(view->front);
		error = view_remotes_touch(view_frames_remotes(frames), frame, kind, contact, &routed);
		if (error == 0) {
			/* The frame's own touch-action is not read: the answer is the page's at the place of its iframe. */
			if (kind == BROWSER_TOUCH_DOWN) {
				view_touch_frame_record(view, contact, frame);
				view_touch_record(view, contact, page_touch_action(view->page, pointer.x, pointer.y));
			}
			return 0;
		}
	}
	if (kind == BROWSER_TOUCH_DOWN)
		view_touch_frame_record(view, contact, 0);

	/* The page's own pointer events. */
	error = page_pointer_touch(view->page, kind, contact, &pointer, &actions);
	if (kind == BROWSER_TOUCH_DOWN)
		view_touch_record(view, contact, actions);
	if (error != 0)
		return error;

	/* The page as the listeners left it is drawn again. */
	view_changed(view);

	/* Succeeded: the finger is told. */
	return 0;
}

/* Keeps the page's answer for a finger that went down (the oldest of the ring goes). */
static void
view_touch_record(
	struct browser_view *view,
	uint32_t contact,
	unsigned actions)
{
	struct view_touch_answer *answer;

	/* The next place of the ring. */
	answer = &view->touch_answers[view->touch_answer_next % VIEW_TOUCH_ANSWERS];
	answer->contact = contact;
	answer->actions = actions;
	view->touch_answer_next++;
}

/* Keeps the frame of another agent a finger that went down went into (0: the page; the oldest of the ring goes). */
static void
view_touch_frame_record(
	struct browser_view *view,
	uint32_t contact,
	uint64_t frame)
{
	struct view_touch_frame *place;

	/* The next place of the ring. */
	place = &view->touch_frames[view->touch_frame_next % VIEW_TOUCH_FRAMES];
	place->contact = contact;
	place->frame = frame;
	view->touch_frame_next++;
}

/* Finds the frame of another agent (0: the page) a finger that went down went into: 1, or 0 when the ring has not the finger. */
static int
view_touch_frame_of(
	const struct browser_view *view,
	uint32_t contact,
	uint64_t *frame)
{
	unsigned index;

	/* The newest place for the number. */
	for (index = 1; index <= VIEW_TOUCH_FRAMES && index <= view->touch_frame_next; index++) {
		if (view->touch_frames[(view->touch_frame_next - index) % VIEW_TOUCH_FRAMES].contact == contact) {
			*frame = view->touch_frames[(view->touch_frame_next - index) % VIEW_TOUCH_FRAMES].frame;
			return 1;
		}
	}

	/* Not known. */
	return 0;
}

/* Reports what the page answered for a finger that went down (1), or that it has not (0). */
int
browser_view_touch_action(
	const struct browser_view *view,
	uint32_t contact,
	unsigned *actions)
{
	const struct view_touch_answer *answers;
	const struct view_snapshot *shown;
	unsigned next;
	unsigned index;
	int windowed;

	/* A finger has a number; a view of its own threads has the state it published. */
	if (contact == 0U)
		return 0;
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		answers = shown->touch_answers;
		next = shown->touch_answer_next;
	} else {
		answers = view->touch_answers;
		next = view->touch_answer_next;
	}

	/* The newest answer for the number. */
	for (index = 1; index <= VIEW_TOUCH_ANSWERS && index <= next; index++) {
		if (answers[(next - index) % VIEW_TOUCH_ANSWERS].contact == contact) {
			*actions = answers[(next - index) % VIEW_TOUCH_ANSWERS].actions;
			return 1;
		}
	}

	/* Not answered (yet). */
	return 0;
}

/* Reports whether the page shown has an element with a touch-action other than auto. */
int
browser_view_touch_actions_used(
	const struct browser_view *view)
{
	const struct view_snapshot *shown;
	int windowed;

	/* A view of its own threads has the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->touch_actions_used;
	}

	/* The page as it is laid out now. */
	if (view->page == NULL)
		return 0;
	return view->page->touch_actions_used;
}

/*
 * The program's scroll gesture begins at a place of the view toward a distance: the innermost scroller under it that
 * can move that way is the gesture's (the page's own when none can), and the answer is kept for the program.  Over a
 * frame of another agent the frame is asked first, and the answer is kept once it has said.
 */
int
browser_view_scroll_begin(
	struct browser_view *view,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues it. */
	if (gesture == 0U)
		return EINVAL;
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_scroll_gesture(view, FRONT_GESTURE_BEGIN, gesture, x, y, dx, dy);
		return error;
	}

	/* Fingers on the screen, or a wheel's question: the page hears of no wheel. */
	view->scroll_begin_pad = 0;
	error = view_scroll_start(view, gesture, x, y, dx, dy);
	return error;
}

/* The same for a touch pad's fingers, whose moves the page hears of as turns of the wheel. */
int
browser_view_scroll_begin_pad(
	struct browser_view *view,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues it. */
	if (gesture == 0U)
		return EINVAL;
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_scroll_gesture(view, FRONT_GESTURE_BEGIN_PAD, gesture, x, y, dx, dy);
		return error;
	}

	/* The page is told of it where its scroller is chosen. */
	view->scroll_begin_pad = 1;
	error = view_scroll_start(view, gesture, x, y, dx, dy);
	return error;
}

/* Begins the program's scroll gesture (view->scroll_begin_pad says whose): its place is kept, and its scroller is chosen or a frame is asked. */
static int
view_scroll_start(
	struct browser_view *view,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy)
{
	int asked;
	int error;

	/* Where it begins. */
	view->scroll_begin_x = x;
	view->scroll_begin_y = y;
	view->scroll_begin_dx = dx;
	view->scroll_begin_dy = dy;

	/* The page's clock first; a gesture a frame still has is over. */
	view_page_time_sync(view);
	view_scroll_frame_forget(view);
	if (view->front != NULL)
		view_remotes_scroll_drop(view_scroll_remotes(view), 0, 0U);
	if (view->page != NULL)
		view->page->picker_gesture = 0U;

	/* The frame of another agent there, or the page (which holds it while a select picker is open). */
	asked = 0;
	if (view->page == NULL || !page_picker_shown(view->page))
		asked = view_scroll_frame_begin(view, gesture, x, y, dx, dy);
	if (asked)
		return 0;
	error = view_scroll_choose(view, gesture, x, y, dx, dy, 0);
	return error;
}

/*
 * Chooses the scroller of the program's scroll gesture in the view's own page, and keeps the answer: the innermost one
 * under the place that can move toward the distance, or the page's own.  framed says that a frame of another agent there
 * had the choice first, so that the page's own scroll may be the page's to stop.
 */
static int
view_scroll_choose(
	struct browser_view *view,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy,
	int framed)
{
	struct browser_scroll_target answer;
	struct page_scroll_state state;
	struct page_pointer pointer;
	struct dom_node *node;
	struct dom_node *scroller;
	struct dom_node *target;
	int offset_x;
	int offset_y;
	int blank;
	int held;
	int picks;
	int snaps;
	int stopped;
	int turns;
	int waits;
	int error;

	/* A touch pad's page hears of the first move before its scroller is looked for. */
	stopped = 0;
	if (view->scroll_begin_pad)
		stopped = view_scroll_pad_begin(view, gesture, framed);
	turns = stopped;

	/* The scroller under the place, on the page as it is now (none: the page's own). */
	scroller = NULL;
	target = NULL;
	held = 0;
	picks = 0;
	snaps = 0;
	memset(&state, 0, sizeof(state));
	error = 0;
	if (view->page != NULL) {
		error = view_update(view);
		if (stopped) {
			/* The page's listeners have the gesture, and nothing scrolls by itself. */
			held = 1;
		} else if (error == 0 && page_picker_shown(view->page)) {
			/*
			 * A list that scrolls, under the place, is the gesture's.  Otherwise the program gives the gesture's
			 * distances to browser_view_wheel, which the picker takes.
			 */
			view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, 0, &pointer);
			picks = page_picker_scroll_range(view->page, &pointer, &state);
			held = !picks;
		} else if (error == 0) {
			view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, 0, &pointer);
			error = page_input_target_at(view->page, pointer.x, pointer.y, 0, &target, &blank);
			if (error == 0) {
				/* The scroller around the element (the area of an image map is looked for by its point: its map may be outside the img's ancestors). */
				node = target;
				if (target != NULL && dom_element_is(target, DOM_NS_HTML, DOM_TAG_AREA))
					node = page_hit_node(view->page, pointer.x, pointer.y, &offset_x, &offset_y);
				if (node != NULL)
					scroller = page_scroll_find(view->page, node, (double)dx, (double)dy, &state);

				/*
				 * One that keeps the scroll to itself (overscroll-behavior) is the gesture's too: it stays at its end, a
				 * move back moves it, and nothing around it moves.
				 */
				if (scroller == NULL && state.kept)
					scroller = state.keeper;

				/* The page's own scroll may still be the page's to stop: a wheel over a frame of another agent, or one a listener may cancel. */
				if (scroller == NULL) {
					if (framed) {
						held = 1;
					} else if (!blank && target != NULL) {
						held = target->document != view->page->document || bind_wheel_held(page_input_window(view->page, target), target);
					}
				}
			}
		}

		/* A touch pad's moves where nothing scrolls are turns of the wheel too. */
		if (view->scroll_begin_pad && scroller == NULL && !picks && !turns)
			turns = view_scroll_pad_nowhere(view);

		/* What the gesture moves. */
		view->page->scroll_latch = scroller;

		/* A listener that may cancel a pad's wheel there keeps the drawing from moving the scroller ahead of the page. */
		waits = 0;
		if (view->scroll_begin_pad && scroller != NULL && target != NULL)
			waits = bind_wheel_held(page_input_window(view->page, target), target);
		view->page->roll_waits = waits;
		view->page->scroll_gesture = gesture;
		view->page->picker_gesture = picks ? gesture : 0U;
		if (view->scroll_begin_pad)
			view->page->pad_turns = turns;

		/* A finger stops a scroll under way; a scroller that snaps takes the gesture as a run, which may not go past its stops. */
		if (scroller != NULL && scroller->type == DOM_ELEMENT) {
			page_scroll_motion_stop(view->page, scroller);
			snaps = page_snap_range(view->page, scroller, &state);
		} else if (scroller == NULL && !held && !picks && !turns) {
			/* The gesture takes the page's own scroll, which may move by itself. */
			page_scroll_motion_stop(view->page, &view->page->document->node);
		}
	}

	/* The answer. */
	memset(&answer, 0, sizeof(answer));
	answer.kind = BROWSER_SCROLL_TARGET_PAGE;
	if (scroller == NULL && held)
		answer.kind = BROWSER_SCROLL_TARGET_HELD;
	if (scroller != NULL || picks) {
		answer.kind = BROWSER_SCROLL_TARGET_INNER;
		answer.x = state.x;
		answer.y = state.y;
		answer.low_x = state.low_x;
		answer.high_x = state.high_x;
		answer.low_y = state.low_y;
		answer.high_y = state.high_y;
		answer.width = state.width;
		answer.height = state.height;
		answer.snaps = snaps;
	}

	/* Turns of the wheel go any way. */
	if (turns) {
		answer.kind = BROWSER_SCROLL_TARGET_INNER;
		answer.low_x = -VIEW_REMOTE_SCROLL_RANGE;
		answer.high_x = VIEW_REMOTE_SCROLL_RANGE;
		answer.low_y = -VIEW_REMOTE_SCROLL_RANGE;
		answer.high_y = VIEW_REMOTE_SCROLL_RANGE;
		answer.width = (double)view->width;
		answer.height = (double)view->height;
	}
	view_scroll_answer_keep(view, gesture, &answer);
	return error;
}

/* Tells the page of the first move of a touch pad's gesture (framed: a frame there was told instead): 1 when a listener stopped it. */
static int
view_scroll_pad_begin(
	struct browser_view *view,
	uint32_t gesture,
	int framed)
{
	struct page_pointer pointer;
	int shown;
	int error;

	/* The page as it is now. */
	if (view->page == NULL)
		return 0;
	error = view_update(view);
	if (error != 0)
		return 0;

	/* While a select picker is open the page hears no wheel. */
	shown = page_picker_shown(view->page);
	view_pointer_at(view, view->scroll_begin_x, view->scroll_begin_y, BROWSER_BUTTON_PRIMARY, 0, &pointer);
	pointer.button = 0;
	if (!shown) {
		pointer.delta_x = (double)view->scroll_begin_dx;
		pointer.delta_y = (double)view->scroll_begin_dy;
	}

	/* The wheel event. */
	error = page_pad_begin(view->page, gesture, &pointer, !framed && !shown);
	view_changed(view);
	if (error != 0 || view->page == NULL)
		return 0;
	if (view->page->pad_turns)
		return 1;

	/* Nothing stopped it. */
	return 0;
}

/* Tells whether the page itself cannot scroll, or an open select picker takes the wheel. */
static int
view_scroll_pad_nowhere(
	struct browser_view *view)
{
	double largest_x;
	double largest_y;
	int shown;
	int error;

	/* The picker. */
	shown = page_picker_shown(view->page);
	if (shown)
		return 1;

	/* The page's range. */
	error = browser_view_scroll_range(view, &largest_x, &largest_y);
	if (error != 0 || largest_y <= 0.0)
		return 1;

	/* It scrolls. */
	return 0;
}

/* Gives the page a move of a touch pad's gesture as the wheel's: one that only tells it, or a turn where the gesture's moves are turns. */
static int
view_scroll_pad_move(
	struct browser_view *view,
	uint32_t gesture,
	double dx,
	double dy)
{
	struct page_pointer turn;
	int left;
	int error;

	/* What the page has not heard of. */
	if (view->page->pad_gesture != gesture)
		return 0;
	left = page_pad_move(view->page, dx, dy, &turn);
	if (!left)
		return 0;

	/* A turn of the wheel, which the page or the scroller under it takes. */
	if (view->page->pad_turns) {
		error = browser_view_wheel(view, view->scroll_begin_x, view->scroll_begin_y, (float)turn.delta_x, (float)turn.delta_y, 0U);
		return error;
	}

	/* The page only hears of the scroller's move. */
	error = browser_view_wheel_notify(view, view->scroll_begin_x, view->scroll_begin_y, (float)turn.delta_x, (float)turn.delta_y, 0U);
	return error;
}

/* Keeps the view's answer for the program's scroll gesture (the oldest of the ring goes). */
static void
view_scroll_answer_keep(
	struct browser_view *view,
	uint32_t gesture,
	const struct browser_scroll_target *target)
{
	struct view_scroll_answer *answer;

	answer = &view->scroll_answers[view->scroll_answer_next % VIEW_SCROLL_ANSWERS];
	answer->gesture = gesture;
	answer->target = *target;
	view->scroll_answer_next++;
}

/* Asks the frame of another agent at a place whether something in it moves for the program's scroll gesture: 1 when it was asked, 0 without one that can be. */
static int
view_scroll_frame_begin(
	struct browser_view *view,
	uint32_t gesture,
	float x,
	float y,
	float dx,
	float dy)
{
	struct page_pointer pointer;
	uint64_t frame;
	int error;

	/* The frame there, which gets the place in its viewport. */
	frame = view_route_at(view, 0, x, y, &pointer);
	if (frame == 0)
		return 0;
	pointer.delta_x = (double)dx;
	pointer.delta_y = (double)dy;
	pointer.pad = view->scroll_begin_pad;
	error = view_remotes_scroll_ask(view_scroll_remotes(view), frame, gesture, &pointer);
	if (error == ENOENT)
		return 0;

	/* What the page's scroller would be chosen by, should the frame have none; one too busy to be asked is answered for at once. */
	view->scroll_frame = frame;
	view->scroll_frame_gesture = gesture;
	view->scroll_frame_until = wb_os_monotonic_ns();
	if (error == 0)
		view->scroll_frame_until += VIEW_SCROLL_FRAME_NS;
	return 1;
}

/* Stops waiting for the answer of the frame of another agent asked about the program's scroll gesture, if one is: it lets go of what it chose. */
static void
view_scroll_frame_forget(
	struct browser_view *view)
{
	if (view->scroll_frame == 0)
		return;
	view_remotes_scroll_drop(view_scroll_remotes(view), view->scroll_frame, view->scroll_frame_gesture);
	view->scroll_frame = 0;
}

/* The frames of other agents of a view of its own threads (any thread). */
static struct view_remotes *
view_scroll_remotes(
	const struct browser_view *view)
{
	return view_frames_remotes(view_front_frames(view->front));
}

/*
 * Takes a frame's answer for the program's scroll gesture: a scroller in it is the gesture's, which the program is told
 * nothing of but that it is there (the frame keeps it in its range); with none, the page chooses among those around the frame.
 */
void
view_scroll_answered(
	struct browser_view *view,
	uint32_t gesture,
	int moves)
{
	struct browser_scroll_target answer;
	uint64_t frame;

	/* An answer for a gesture that is over, or answered for since, is late. */
	if (view->scroll_frame == 0 || view->scroll_frame_gesture != gesture)
		return;
	frame = view->scroll_frame;
	view->scroll_frame = 0;
	view->scroll_frame_answered = 1;
	if (!moves) {
		(void)view_scroll_choose(view, gesture, view->scroll_begin_x, view->scroll_begin_y, view->scroll_begin_dx, view->scroll_begin_dy, 1);
		return;
	}

	/* A scroller that goes any way, from where it is; the page has none for the gesture. */
	if (view->page != NULL) {
		view->page->scroll_latch = NULL;
		view->page->scroll_gesture = 0U;
		view->page->picker_gesture = 0U;
	}
	memset(&answer, 0, sizeof(answer));
	answer.kind = BROWSER_SCROLL_TARGET_INNER;
	answer.low_x = -VIEW_REMOTE_SCROLL_RANGE;
	answer.high_x = VIEW_REMOTE_SCROLL_RANGE;
	answer.low_y = -VIEW_REMOTE_SCROLL_RANGE;
	answer.high_y = VIEW_REMOTE_SCROLL_RANGE;
	answer.width = (double)view->width;
	answer.height = (double)view->height;

	/* The gesture is the frame's before the program hears of it: what the program does with it since goes to the frame alone. */
	view_remotes_scroll_hold(view_scroll_remotes(view), frame, gesture, &answer);
	view_scroll_answer_keep(view, gesture, &answer);
}

/*
 * Answers for a frame that did not say in time whether something in it moves for the program's scroll gesture: the gesture
 * is the page's.  Reports whether an answer was kept since the last time (the program is to be given it).
 */
int
view_scroll_settle(
	struct browser_view *view)
{
	uint32_t gesture;
	int answered;

	/* Too late: the frame lets go of what it chose meanwhile. */
	if (view->scroll_frame != 0 && wb_os_monotonic_ns() >= view->scroll_frame_until) {
		gesture = view->scroll_frame_gesture;
		view_scroll_frame_forget(view);
		(void)view_scroll_choose(view, gesture, view->scroll_begin_x, view->scroll_begin_y, view->scroll_begin_dx, view->scroll_begin_dy, 1);
		view->scroll_frame_answered = 1;
	}

	/* Whether there is one to give. */
	answered = view->scroll_frame_answered;
	view->scroll_frame_answered = 0;
	return answered;
}

/* Bounds the script thread's wait (milliseconds; negative: no bound) by when a frame's answer for the program's scroll gesture is waited for no longer. */
void
view_scroll_deadline(
	const struct browser_view *view,
	int *timeout)
{
	uint64_t now;
	int wait;

	if (view->scroll_frame == 0)
		return;
	now = wb_os_monotonic_ns();
	wait = 0;
	if (view->scroll_frame_until > now)
		wait = (int)((view->scroll_frame_until - now) / 1000000U) + 1;
	if (*timeout < 0 || wait < *timeout)
		*timeout = wait;
}

/* Reports the view's answer for the program's scroll gesture (1), or that it has none yet (0). */
int
browser_view_scroll_target(
	const struct browser_view *view,
	uint32_t gesture,
	struct browser_scroll_target *target)
{
	const struct view_scroll_answer *answers;
	const struct view_snapshot *shown;
	unsigned next;
	unsigned index;

	if (gesture == 0U)
		return 0;

	/* A frame of another agent has the gesture: how far it goes as the frame found it so far. */
	if (view->front != NULL && view_remotes_scroll_target(view_scroll_remotes(view), gesture, target))
		return 1;
	if (view_front_window(view)) {
		shown = view_front_snapshot(view);
		answers = shown->scroll_answers;
		next = shown->scroll_answer_next;
	} else {
		answers = view->scroll_answers;
		next = view->scroll_answer_next;
	}
	for (index = 1; index <= VIEW_SCROLL_ANSWERS && index <= next; index++) {
		if (answers[(next - index) % VIEW_SCROLL_ANSWERS].gesture == gesture) {
			*target = answers[(next - index) % VIEW_SCROLL_ANSWERS].target;
			return 1;
		}
	}
	return 0;
}

/* Moves the inner scroller of the program's scroll gesture by a distance, inside its range (nothing else moves). */
int
browser_view_scroll_by(
	struct browser_view *view,
	uint32_t gesture,
	float dx,
	float dy)
{
	int moved;
	int error;

	if (gesture == 0U)
		return EINVAL;

	/* A frame of another agent has the gesture: its alone. */
	if (view->front != NULL && view_remotes_scroll_step(view_scroll_remotes(view), gesture, 0, (double)dx, (double)dy))
		return 0;
	if (view_front_window(view))
		return view_front_scroll_gesture(view, 1, gesture, 0.0f, 0.0f, dx, dy);
	if (view->page == NULL || view->page->scroll_gesture != gesture)
		return 0;

	/* An open list that holds the gesture moves, and nothing else. */
	if (view->page->picker_gesture == gesture) {
		view_page_time_sync(view);
		error = view_update(view);
		if (error != 0)
			return error;
		moved = page_picker_scroll_by(view->page, (double)dy);
		if (moved)
			view_changed(view);
		return 0;
	}

	/* A page hears of a touch pad's moves, which its listeners may answer with another page or another gesture's end. */
	error = view_scroll_pad_move(view, gesture, (double)dx, (double)dy);
	if (error != 0)
		return error;
	if (view->page == NULL || view->page->scroll_gesture != gesture || view->page->scroll_latch == NULL)
		return 0;

	/* The scroller moves. */
	view_page_time_sync(view);
	error = view_update(view);
	if (error != 0)
		return error;
	moved = page_scroll_move(view->page, view->page->scroll_latch, (double)dx, (double)dy, NULL);
	if (moved)
		view_changed(view);
	return 0;
}

/* Ends the program's scroll gesture: its scroller is let go. */
int
browser_view_scroll_end(
	struct browser_view *view,
	uint32_t gesture)
{
	int error;

	error = view_scroll_finish(view, gesture, 0, 0.0f, 0.0f);
	return error;
}

/* Ends the program's scroll gesture as the fingers lift at a velocity: a scroller that snaps goes on to where it comes to rest. */
int
browser_view_scroll_release(
	struct browser_view *view,
	uint32_t gesture,
	float vx,
	float vy)
{
	int error;

	error = view_scroll_finish(view, gesture, 1, vx, vy);
	return error;
}

/* Ends the program's scroll gesture (released: with the velocity of the fingers' lift). */
static int
view_scroll_finish(
	struct browser_view *view,
	uint32_t gesture,
	int released,
	float vx,
	float vy)
{
	struct dom_node *scroller;
	int moved;
	int step;

	if (gesture == 0U)
		return EINVAL;

	/* A frame of another agent has the gesture, or is asked whether it does. */
	if (view->front != NULL && view_remotes_scroll_step(view_scroll_remotes(view), gesture, 1, 0.0, 0.0))
		return 0;
	if (view_front_window(view)) {
		step = released ? 3 : 2;
		return view_front_scroll_gesture(view, step, gesture, 0.0f, 0.0f, vx, vy);
	}
	if (view->scroll_frame != 0 && view->scroll_frame_gesture == gesture) {
		view_scroll_frame_forget(view);
		return 0;
	}
	if (view->page != NULL && view->page->scroll_gesture == gesture) {
		scroller = view->page->scroll_latch;
		view->page->scroll_latch = NULL;
		view->page->scroll_gesture = 0U;
		view->page->picker_gesture = 0U;

		/* A scroller that snaps comes to rest now that the gesture is over. */
		if (scroller != NULL) {
			view_page_time_sync(view);
			if (released)
				moved = page_snap_release(view->page, scroller, (double)vx, (double)vy);
			else
				moved = page_snap_rest(view->page, scroller);
			if (moved)
				view_changed(view);
		}
	}
	return 0;
}

/*
 * The wheel turns over a place in the view: the page gets a wheel event
 * there, and unless it is canceled the page scrolls by the vertical
 * distance.
 */
int
browser_view_wheel(
	struct browser_view *view,
	float x,
	float y,
	float delta_x,
	float delta_y,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	layout_unit before;
	int canceled;
	int error;
	int routed;
	int scrolled;
	int windowed;
	int taken;
	int zooms;
	int zoomed;

	/* A view of its own threads: the program's thread only queues the turn. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_wheel(view, x, y, delta_x, delta_y, modifiers, 0);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* An open select picker takes the wheel, over frames too. */
	if (view->page != NULL && page_picker_shown(view->page)) {
		view->pointer_x = x;
		view->pointer_y = y;
		view->pointer_inside = 1;
		error = view_update(view);
		if (error != 0)
			return error;
		view_pointer_at(view, x, y, 0, modifiers, &pointer);
		pointer.delta_x = (double)delta_x;
		pointer.delta_y = (double)delta_y;
		error = page_picker_wheel(view->page, &pointer, &taken);
		if (taken)
			view_changed(view);
		if (error != 0 || taken)
			return error;
	}

	/* Over a frame of another agent, the frame's wheel. */
	routed = view_route_pointer(view, x, y, "wheel", 0, modifiers, delta_x, delta_y, 0, 0U);
	if (routed)
		return 0;

	/* The place, which the pointer is at now. */
	view->pointer_x = x;
	view->pointer_y = y;
	view->pointer_inside = 1;

	/* No page, nothing to scroll. */
	if (view->page == NULL)
		return 0;

	/* The boxes the wheel is over are the page's as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The page's wheel event. */
	view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, modifiers, &pointer);
	pointer.button = 0;
	pointer.delta_x = (double)delta_x;
	pointer.delta_y = (double)delta_y;
	zooms = 0;
	if (view->callbacks.zoom != NULL)
		zooms = 1;
	error = page_wheel_turn(view->page, &pointer, zooms, &canceled, &scrolled, &zoomed);
	if (error != 0)
		return error;
	view_changed(view);

	/* Control with the wheel asks for the page smaller (turned down) or larger (up); nothing scrolls then. */
	if (zoomed) {
		view_zoom_wheel(view, delta_y);
		return 0;
	}

	/* A turn that is no zoom's ends the one a zoom was being gathered from. */
	view->zoom_rest = 0.0;

	/* A canceled wheel does not scroll; the innermost scroller under the point (an element or a frame's document) that can move took it, and is drawn again. */
	if (canceled || scrolled)
		return 0;

	/* The scroll, by the vertical distance (the page does not scroll sideways yet); the turns after one that moved it are the page's too. */
	before = view->scroll_y;
	view_user_scroll(view, layout_from_px(delta_y));
	if (view->page != NULL && view->scroll_y != before)
		view->page->wheel_latch = &view->page->document->node;

	/* Succeeded: the wheel is carried out. */
	return 0;
}

/*
 * The wheel turned over a place in the view and the program has scrolled the
 * page itself: the page only hears of it (a wheel event that cannot be
 * canceled), and nothing scrolls.
 */
int
browser_view_wheel_notify(
	struct browser_view *view,
	float x,
	float y,
	float delta_x,
	float delta_y,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	int canceled;
	int error;
	int routed;
	int windowed;

	/* A view of its own threads: the program's thread only queues the turn. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_wheel(view, x, y, delta_x, delta_y, modifiers, 1);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* While a select picker is open the page hears no wheel. */
	if (view->page != NULL && page_picker_shown(view->page))
		return 0;

	/* Over a frame of another agent, the frame's wheel. */
	routed = view_route_pointer(view, x, y, "wheeltold", 0, modifiers, delta_x, delta_y, 0, 0U);
	if (routed)
		return 0;

	/* The place, which the pointer is at now. */
	view->pointer_x = x;
	view->pointer_y = y;
	view->pointer_inside = 1;

	/* No page, nobody to tell. */
	if (view->page == NULL)
		return 0;

	/* The boxes the wheel is over are the page's as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The page's wheel event, which cannot cancel anything. */
	view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, modifiers, &pointer);
	pointer.button = 0;
	pointer.delta_x = (double)delta_x;
	pointer.delta_y = (double)delta_y;
	error = page_wheel_event(view->page, &pointer, 0, &canceled);
	if (error != 0)
		return error;
	view_changed(view);

	/* Succeeded: the page has heard of it. */
	return 0;
}

/*
 * A key is pressed (repeat when held) or let go: the page gets keydown or
 * keyup at its focused element, and keypress for a key that types text
 * or for Enter; unless keydown is canceled, the view does the key's
 * default action.
 */
int
browser_view_key(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	int pressed,
	int repeat,
	uint32_t modifiers)
{
	struct view_held input;
	int held;
	struct bind_key event;
	struct bind_key typed;
	uint64_t frame;
	uint64_t before;
	struct bind_origin origin;
	const char *type;
	int action;
	int canceled;
	int handled;
	int typing;
	int entering;
	int armed;
	int meant;
	int down;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the key. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_key(view, key, code, text, pressed, repeat, modifiers);
		return error;
	}

	/* A paste or a cut that waits for the program holds what comes after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_KEY;
	input.first = pressed;
	input.second = repeat;
	input.modifiers = modifiers;
	input.text = (char *)key;
	input.code = (char *)code;
	input.typed = (char *)text;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/*
	 * A key that waited from before the document that has the focus got it was
	 * meant for another: it is nobody's now, but for a release, which goes to
	 * the document that heard the key go down.
	 */
	frame = view_focus_settle(view);
	meant = view_input_meant(view);
	if (!meant) {
		if (!pressed) {
			error = view_key_release(view, key, code, text, repeat, modifiers);
			return error;
		}

		/* A new keydown nobody hears ends the one kept for this key; a repeat of the key held does not. */
		down = view_key_down_is(view, code);
		if (down && !repeat)
			view->down_code[0] = '\0';
		return 0;
	}

	/* A release the document hears now ends the keydown kept for this key. */
	down = view_key_down_is(view, code);
	if (down && !pressed)
		view->down_code[0] = '\0';

	/* Escape closes the bubble of an invalid control, and the page hears nothing of that press. */
	if (view->page != NULL && page_bubble_shown(view->page)) {
		page_bubble_key(view->page, key != NULL ? key : "", pressed, &handled);
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* Suggestions a script changed since the last painting are open or closed as they are now. */
	if (view->page != NULL)
		(void)page_suggest_sync(view->page);

	/* An open select picker takes every key (it is drawn over the frames too), and the page hears nothing of them. */
	if (view->page != NULL && page_picker_shown(view->page)) {
		error = page_picker_key(view->page, key != NULL ? key : "", text, view_bind_modifiers(modifiers), pressed, &handled);
		view_changed(view);
		if (error != 0 || handled)
			return error;
	}

	/* The frame of another agent that has the focus takes the keys, and the page hears nothing of them. */
	if (frame != 0) {
		type = "keyup";
		if (pressed)
			type = "keydown";
		action = view_key_action(key != NULL ? key : "", repeat, modifiers);
		error = view_remotes_key(view_frames_remotes(view_front_frames(view->front)), frame, type, key, code, text, repeat,
		    view_bind_modifiers(modifiers), action);
		if (error == 0 && pressed)
			view_key_down_note(view, frame, code);
		if (error != ENOENT)
			return 0;
	}

	/* The key as the page sees it (a missing name is empty). */
	memset(&event, 0, sizeof(event));
	event.key = "";
	if (key != NULL)
		event.key = key;
	event.code = "";
	if (code != NULL)
		event.code = code;
	event.repeat = repeat;
	event.modifiers = view_bind_modifiers(modifiers);

	/* keydown or keyup, at the focused element (there is no page to tell before the first). */
	canceled = 0;
	if (view->page != NULL) {
		/* The document that hears a key go down is noted before its listeners move the focus. */
		if (pressed) {
			view_key_down_note(view, 0, code);
			error = page_key_event(view->page, "keydown", &event, &canceled);
		} else {
			error = page_key_event(view->page, "keyup", &event, &canceled);
		}
		if (error != 0)
			return error;
		view_changed(view);
	}

	/* A release of Space presses what its press armed, unless keyup was canceled or the focus left it; another release has no default action. */
	if (!pressed) {
		armed = 0;
		if (view->page != NULL && strcmp(event.key, " ") == 0)
			armed = page_space_release(view->page);
		if (armed && !canceled && (modifiers & (BROWSER_MOD_ALT | BROWSER_MOD_META)) == 0U) {
			error = view_activate(view, 1);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A canceled keydown has no default action. */
	if (canceled)
		return 0;

	/* Space arms the focused element it presses (a canceled keypress does not disarm it). */
	if (view->page != NULL && strcmp(event.key, " ") == 0 && (modifiers & (BROWSER_MOD_ALT | BROWSER_MOD_META)) == 0U)
		(void)page_space_press(view->page);

	/* A key that types text without Control, Alt or Meta gets keypress too, with the text as its key; so does Enter, under its own name. */
	typing = text != NULL && text[0] != '\0';
	entering = strcmp(event.key, "Enter") == 0;
	if (view->page != NULL &&
	    (typing || entering) &&
	    (modifiers & (BROWSER_MOD_CTRL | BROWSER_MOD_ALT | BROWSER_MOD_META)) == 0U) {
		typed = event;
		if (typing && !entering)
			typed.key = text;
		error = page_key_event(view->page, "keypress", &typed, &canceled);
		if (error != 0)
			return error;
		view_changed(view);

		/* A canceled keypress types nothing, and has no default action either. */
		if (canceled)
			return 0;
	}

	/* The clipboard's keys: copy, cut, paste and select all. */
	if (view->page != NULL) {
		error = view_clipboard_key(&view->clipboard, view, view->page, &view->callbacks, event.key, event.code, repeat, modifiers, &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* A focused text control takes the text and its editing keys. */
	if (view->page != NULL) {
		error = page_edit_key(view->page, event.key, event.code, text, event.modifiers, &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* The key's default action (what the listeners did with the focus is told first: it is not the person's choice). */
	(void)view_focus_settle(view);
	before = view->owner_frame;
	origin = view->owner_origin;
	error = view_key_default(view, event.key, text, repeat, modifiers);
	if (error != 0)
		return error;

	/* Tab that took the focus into a frame, or out of one, took the keys typed since there. */
	if (strcmp(event.key, "Tab") == 0) {
		frame = view_focus_settle(view);
		if (frame != before || (frame == 0 && !bind_origin_same(&origin, &view->owner_origin)))
			view_focus_chosen(view, 1);
	}

	/* Succeeded: the key is carried out. */
	return 0;
}

/* Keeps the keydown a document is about to hear: the frame of another agent (0: the page's document that has the focus). */
static void
view_key_down_note(
	struct browser_view *view,
	uint64_t frame,
	const char *code)
{
	size_t length;

	/* A key without a code, or with one too long to keep, has no release to follow. */
	view->down_code[0] = '\0';
	if (code == NULL)
		return;
	length = strlen(code);
	if (length >= sizeof(view->down_code))
		return;
	memcpy(view->down_code, code, length + 1U);

	/* Who hears it (the page's origin is what view_focus_settle noted). */
	view->down_frame = frame;
	view->down_moves = 0;
	if (frame != 0)
		view->down_moves = view_remotes_moves(view_frames_remotes(view_front_frames(view->front)), frame);
	view->down_origin = view->owner_origin;
	view->down_serial = view->page_serial;
}

/* Tells whether a key's code is the one of the keydown kept. */
static int
view_key_down_is(
	const struct browser_view *view,
	const char *code)
{
	int order;

	/* No keydown is kept, or the key has no code. */
	if (view->down_code[0] == '\0')
		return 0;
	if (code == NULL)
		return 0;
	order = strcmp(view->down_code, code);
	return order == 0;
}

/*
 * A release that was made before the document that has the focus got it goes
 * to the document that heard the key go down, so that it does not take the key
 * for held: the frame of another agent while its iframe was not given another
 * agent's document, or the page while its focused document is of the same
 * origin and the page was not replaced.  It has no default action.
 */
static int
view_key_release(
	struct browser_view *view,
	const char *key,
	const char *code,
	const char *text,
	int repeat,
	uint32_t modifiers)
{
	const struct bind_origin *origin;
	struct dom_document *document;
	struct bind_key event;
	uint32_t moves;
	int canceled;
	int same;
	int down;
	int error;

	/* Only the release of the keydown kept, once. */
	down = view_key_down_is(view, code);
	if (!down)
		return 0;
	view->down_code[0] = '\0';

	/* The frame of another agent that heard it (one gone, or whose iframe shows another agent's document, hears nothing). */
	if (view->down_frame != 0) {
		moves = view_remotes_moves(view_frames_remotes(view_front_frames(view->front)), view->down_frame);
		if (moves != view->down_moves)
			return 0;
		(void)view_remotes_key(view_frames_remotes(view_front_frames(view->front)), view->down_frame, "keyup", key, code, text, repeat,
		    view_bind_modifiers(modifiers), view_history_of_key(key != NULL ? key : "", modifiers));
		return 0;
	}

	/* The page, unless it was replaced or another origin's document has the focus now. */
	if (view->page == NULL)
		return 0;
	if (view->down_serial != view->page_serial)
		return 0;
	document = page_focused_document(view->page);
	origin = page_document_origin(view->page, document);
	same = bind_origin_same(&view->down_origin, origin);
	if (!same)
		return 0;
	memset(&event, 0, sizeof(event));
	event.key = "";
	if (key != NULL)
		event.key = key;
	event.code = code;
	event.repeat = repeat;
	event.modifiers = view_bind_modifiers(modifiers);
	error = page_key_event(view->page, "keyup", &event, &canceled);
	if (error != 0)
		return error;
	view_changed(view);

	/* Succeeded: the page heard of the release. */
	return 0;
}

/*
 * The caller's program gains or loses the focus: the page's focused
 * element hears of it, and its ring shows only while the view has it.
 */
int
browser_view_focus(
	struct browser_view *view,
	int focused)
{
	struct page_pointer pointer;
	int canceled;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the focus. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_focus(view, focused);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* The view's own record, which a new page starts from. */
	view->has_focus = focused;

	/* Losing the focus gives up any press under way so no button or pressed document stays held. */
	if (!focused && (view->buttons_down != 0U || view->press_button != -1 || view->press_frame != 0)) {
		view_route_cancel(view);
		view->press_button = -1;
		view->buttons_down = 0U;
		view->press_frame = 0;
		if (view->page != NULL) {
			view_pointer_at(view, view->pointer_x, view->pointer_y, 0, 0U, &pointer);
			error = page_pointer_mouse(view->page, PAGE_POINTER_CANCEL, &pointer, &canceled);
			if (error != 0)
				return error;
			error = page_list_box_release(view->page, 1);
			if (error != 0)
				return error;
			page_list_bar_release(view->page);
			page_grip_release(view->page);
			error = page_range_release(view->page);
			if (error != 0)
				return error;
			page_selecting_forget(view->page);
		}
	}

	if (view->page == NULL)
		return 0;

	/* The page's, and the frame's of another agent that has the page's focus. */
	error = page_window_focus(view->page, focused);
	if (error != 0)
		return error;
	(void)view_focus_settle(view);
	view_changed(view);

	/* Succeeded: the focus is told. */
	return 0;
}

/*
 * The keys type something else into the view's text input: the caret of what
 * takes text shows it (a block over the next character in kana input).  No
 * page script hears of it.
 */
int
browser_view_text_mode(
	struct browser_view *view,
	unsigned mode)
{
	int windowed;
	int error;

	/* A value not known types the characters themselves. */
	if (mode > BROWSER_TEXT_MODE_COMPOSE)
		mode = BROWSER_TEXT_MODE_DIRECT;

	/* A view of its own threads: the program's thread only queues the mode. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_text_mode(view, mode);
		return error;
	}

	/* The view's own record, which a new page starts from. */
	view->text_mode = mode;
	if (view->page == NULL)
		return 0;

	/* The page's, and the frame's of another agent that has the page's focus. */
	page_text_mode(view->page, mode);
	(void)view_focus_settle(view);
	view_changed(view);

	/* Succeeded: the mode is told. */
	return 0;
}

/* Tells the view when the program handed over the input that is about to run on the view's own thread (0: it did not wait). */
void
view_set_input_time(
	struct browser_view *view,
	int64_t input_us)
{
	view->input_us = input_us;
}

/*
 * Tells the view the movements the move of the pointer that is about to run on
 * the view's own thread merged (NULL, 0: none).
 */
void
view_set_moves(
	struct browser_view *view,
	const struct bind_move *moves,
	size_t move_count)
{
	view->moves = moves;
	view->move_count = move_count;
}

/* Tells the frames of other agents which of them has the focus of the page, and reports the one a key goes to (0: the page). */
uint64_t
view_focus_settle(
	struct browser_view *view)
{
	const struct bind_origin *origin;
	struct dom_document *document;
	uint64_t frame;
	int64_t moved_us;

	/* Only a view of its own threads has frames of other agents. */
	frame = 0;
	if (view->front != NULL) {
		frame = view_remotes_focus(view_frames_remotes(view_front_frames(view->front)), view->page, view->has_focus, view->text_mode);
		moved_us = view_remotes_moved(view_frames_remotes(view_front_frames(view->front)));
		if (moved_us != 0)
			view->owner_since_us = moved_us;
	}

	/* Another frame has the keys. */
	if (frame != 0 || view->page == NULL) {
		if (frame != view->owner_frame)
			view->owner_since_us = wb_stats_now_us();
		view->owner_frame = frame;
		return frame;
	}

	/* The page has them: another owner when it comes from a frame, or the document that has the focus is another origin's. */
	document = page_focused_document(view->page);
	origin = page_document_origin(view->page, document);
	if (view->owner_frame != 0 || !bind_origin_same(&view->owner_origin, origin)) {
		view->owner_frame = 0;
		view->owner_origin = *origin;
		view->owner_since_us = wb_stats_now_us();
	}
	return 0;
}

/*
 * The input that runs, a press or Tab, moved the focus as the person meant:
 * what was typed since it was made is for the document it left the keys to.
 * Without into_frame only the page's own document counts: a frame that has the
 * focus after a press of the page has it by a listener's doing.
 */
static void
view_focus_chosen(
	struct browser_view *view,
	int into_frame)
{
	uint64_t frame;

	/* Where it went; an input that did not wait needs no more. */
	frame = view_focus_settle(view);
	if (view->input_us == 0)
		return;
	if ((frame == 0 && view->page != NULL && (into_frame || view->page->focus_landed)) || (frame != 0 && into_frame))
		view->owner_since_us = view->input_us;
}

/* Tells whether the text input that runs was made while the document that has the keys now (view_focus_settle) had them. */
static int
view_input_meant(
	const struct browser_view *view)
{
	/* An input that did not wait is. */
	if (view->input_us == 0)
		return 1;
	return view->input_us >= view->owner_since_us;
}

/*
 * Sends an input method's text to the frame of another agent that has the keys,
 * with the session of its field as the program was told it.  A frame whose
 * field the program was not told yet (a press it has not answered, a frame just
 * moved to) takes none; what was composed where the program was told ends there.
 * An empty composition ends it too rather than cancels it: the press has ended
 * it already where it moved the focus, and the composition that follows is old.
 */
static int
view_text_send(
	struct browser_view *view,
	uint64_t frame,
	int what,
	const char *text,
	int begin,
	int cursor,
	uint32_t before,
	uint32_t after)
{
	const struct view_text_state *shown;
	struct view_remotes *remotes;
	uint64_t shown_frame;
	int error;

	/* The field the program was told of. */
	remotes = view_frames_remotes(view_front_frames(view->front));
	shown = view_remotes_shown(remotes, &shown_frame);
	if (frame == shown_frame && shown->target != 0) {
		/* A text that could not be queued is lost, and is not the page's. */
		(void)view_remotes_send_text(remotes, frame, what, text, begin, cursor, before, after, shown->session);
		return 0;
	}

	/* The one who has the composing ends it. */
	error = view_text_finish(view);
	return error;
}

/*
 * Ends what an input method composes where the program was last told it
 * composes: in the frame's field, or in the page's focused control.  Nothing
 * happens when nothing is composed.
 */
static int
view_text_finish(
	struct browser_view *view)
{
	struct view_remotes *remotes;
	uint64_t shown_frame;
	int error;

	/* A frame's field. */
	remotes = view_frames_remotes(view_front_frames(view->front));
	(void)view_remotes_shown(remotes, &shown_frame);
	if (shown_frame != 0) {
		(void)view_remotes_send_text(remotes, shown_frame, VIEW_TEXT_FINISH, NULL, 0, 0, 0U, 0U, 0U);
		return 0;
	}

	/* The page's. */
	error = page_compose_commit(view->page, page_focused_element(view->page));
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: nothing is composed. */
	return 0;
}

/*
 * Gives the caret of the field of the frame that has the page's focus, in the
 * view's pixels as the last drawing placed the iframe (zero when it has no
 * place).
 */
static void
view_frame_text_target(
	struct browser_view *view,
	float caret[4])
{
	const struct view_text_state *shown;
	struct view_remotes *remotes;
	struct dom_element *element;
	struct layout_rect rect;
	uint64_t frame;
	int placed;

	/* The frame's caret, in its viewport. */
	remotes = view_frames_remotes(view_front_frames(view->front));
	shown = view_remotes_shown(remotes, &frame);
	if (!shown->placed)
		return;

	/* Where the page draws it, below the scroll the page is drawn at. */
	element = page_focused_element(view->page);
	rect = shown->caret;
	placed = page_frame_rect(view->page, element, &rect);
	if (!placed)
		return;
	caret[0] = layout_to_px(rect.x);
	caret[1] = layout_to_px(rect.y - view_drawn_scroll(view));
	caret[2] = 1.0f;
	caret[3] = layout_to_px(rect.height);
}

/*
 * Copies the part of a value around the caret that fits a size (which is not
 * 0): from up to half the room before the caret, at a character's start, and
 * the caret's byte offset in that part.
 */
static void
view_text_cut(
	const char *value,
	size_t length,
	size_t caret,
	char *text,
	size_t size,
	size_t *cursor)
{
	const unsigned char *bytes;
	size_t start;
	size_t kept;

	/* The part that fits. */
	bytes = (const unsigned char *)value;
	start = 0;
	kept = length;
	if (kept > size - 1U) {
		if (caret > (size - 1U) / 2U)
			start = caret - (size - 1U) / 2U;
		if (start + size - 1U > kept)
			start = kept - (size - 1U);
		while (start < caret && (bytes[start] & 0xc0U) == 0x80U)
			start++;
		kept = start + size - 1U;
		if (kept > length)
			kept = length;
		while (kept > caret && kept < length && (bytes[kept] & 0xc0U) == 0x80U)
			kept--;
		kept -= start;
	}

	/* Given to the caller. */
	if (kept != 0U)
		memcpy(text, value + start, kept);
	text[kept] = '\0';
	*cursor = caret - start;
}

/*
 * Moves the focus to the first control that takes text and whose
 * autocomplete attribute holds a token ("one-time-code"), with its ring,
 * and scrolls it into view.  Returns 0 when one has the focus, ENOENT
 * when the page has none, or an errno value when the page's scripts or
 * its layout failed.
 */
int
browser_view_focus_field(
	struct browser_view *view,
	const char *autocomplete)
{
	int focused;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread queues it, and the field callback answers. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_focus_field(view, autocomplete);
		return error;
	}

	/* No page has no field. */
	if (view->page == NULL)
		return ENOENT;

	/* The page laid out as it is now (only drawn controls are taken). */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The control, focused. */
	focused = page_focus_field(view->page, autocomplete);
	if (focused < 0)
		return -focused;
	if (focused == 0)
		return ENOENT;
	(void)view_focus_settle(view);
	view_changed(view);

	/* In view. */
	error = view_scroll_into_view(view);
	if (error != 0)
		return error;

	/* Succeeded: the control has the focus. */
	return 0;
}

/*
 * Looks for words in the page shown, its shadow trees and the frames of its
 * own agent: the search goes on in browser_view_process, and find_told tells
 * what it finds.  Reports 0, EINVAL without text, E2BIG for too long words,
 * or ENOMEM.
 */
int
browser_view_find(
	struct browser_view *view,
	const char *text,
	unsigned flags)
{
	struct wb_units words;
	int windowed;
	int error;

	/* The words as units, checked before anything changes. */
	error = view_find_words(text, &words);
	if (error != 0)
		return error;

	/* A view of its own threads: the program's thread queues them. */
	windowed = view_front_window(view);
	if (windowed) {
		wb_units_release(&words);
		error = view_front_find(view, text, flags);
		return error;
	}

	/* The new words take the place of the old ones. */
	wb_units_release(&view->find.words);
	view->find.words = words;
	view->find.flags = 0;
	if ((flags & BROWSER_FIND_MATCH_CASE) != 0U)
		view->find.flags = FIND_TEXT_AS_TYPED;
	view->find.on = 1;
	view->find.serial++;
	view->find.steps = 0;
	view->find.reveal = 1;
	view->find_page = view->page;

	/* Succeeded: the search goes on at the next round. */
	return 0;
}

/*
 * Ends the search of browser_view_find, when there is one.  Reports 0 or an
 * errno value.
 */
int
browser_view_find_end(
	struct browser_view *view)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_find_end(view);
		return error;
	}

	/* The pages let their copies go at the next round. */
	view->find.on = 0;
	view->find.serial++;

	/* Succeeded: nothing more is looked for. */
	return 0;
}

/*
 * Marks the next place the search found, or the one before (backward
 * nonzero), at the next round.  Reports 0 or an errno value.
 */
int
browser_view_find_next(
	struct browser_view *view,
	int backward)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_find_next(view, backward);
		return error;
	}

	/* Without a search nothing happens; many steps asked before a round are held to a number. */
	if (!view->find.on)
		return 0;
	if (backward && view->find.steps > -VIEW_FIND_STEPS_MAX)
		view->find.steps--;
	else if (!backward && view->find.steps < VIEW_FIND_STEPS_MAX)
		view->find.steps++;

	/* Succeeded: the mark moves at the next round. */
	return 0;
}

/*
 * Ends the search, making the place marked the document's selection when
 * there is one.  Reports 0 or an errno value.
 */
int
browser_view_find_select(
	struct browser_view *view)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_find_select(view);
		return error;
	}

	/* Without a search nothing happens. */
	if (!view->find.on)
		return 0;
	error = 0;
	if (view->page != NULL)
		error = page_find_select(view->page);

	/* The search ends, and the selection is shown. */
	view->find.on = 0;
	view->find.serial++;
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: the place is selected. */
	return 0;
}

/*
 * Gives what an input method reads around the caret: the focused
 * control's value (cut around the caret to the room), the caret's byte
 * offset, its purpose and its hints.  Returns 1 with them, 0 when the
 * focus takes no text or there was no memory.
 */
int
browser_view_text_context(
	struct browser_view *view,
	char *text,
	size_t size,
	size_t *cursor,
	int *purpose,
	unsigned *hints)
{
	const struct view_text_state *shown;
	struct view_remotes *remotes;
	uint64_t frame;
	int found;
	int focused;
	int answered;
	int windowed;
	int taken;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		taken = view_front_text_context(view, text, size, cursor, purpose, hints);
		return taken;
	}

	/* Nothing yet. */
	*cursor = 0;
	*purpose = BROWSER_TEXT_PURPOSE_NORMAL;
	*hints = 0U;
	if (size != 0U)
		text[0] = '\0';
	if (view->page == NULL || size == 0U)
		return 0;

	/* A frame of another agent has the page's focus: its field's value, once it ran the text sent to it. */
	if (view->front != NULL) {
		remotes = view_frames_remotes(view_front_frames(view->front));
		focused = view_remotes_shown_focused(remotes, view->page);
		if (focused) {
			shown = view_remotes_shown(remotes, &frame);
			answered = view_remotes_shown_answered(remotes);
			if (!shown->has_context || !answered)
				return 0;
			view_text_cut(shown->text, strlen(shown->text), shown->cursor, text, size, cursor);
			*purpose = shown->purpose;
			*hints = shown->hints;
			return 1;
		}
	}

	/* The page's control. */
	found = view_text_context_of(view->page, text, size, cursor, purpose, hints);
	return found;
}

/*
 * Gives the value around the caret of a page's focused control, cut around
 * the caret to size (which is not 0): 1 with it, the caret's byte offset in
 * it, its purpose and hints, 0 (nothing written) when the focus takes no
 * text or there was no memory.
 */
int
view_text_context_of(
	struct page *page,
	char *text,
	size_t size,
	size_t *cursor,
	int *purpose,
	unsigned *hints)
{
	struct wb_buffer value;
	size_t caret;
	int page_purpose;
	unsigned page_hints;
	int found;

	/* The page's control. */
	wb_buffer_init(&value);
	found = page_compose_context(page, &value, &caret, &page_purpose, &page_hints);
	if (found != 1) {
		wb_buffer_release(&value);
		return 0;
	}

	/* The part around the caret that fits, given to the caller. */
	view_text_cut((const char *)value.data, value.length, caret, text, size, cursor);
	*purpose = page_purpose;
	*hints = page_hints;
	wb_buffer_release(&value);

	/* Succeeded: the focus takes text. */
	return 1;
}

/*
 * Reports the text input's session: a number that changes when the focus
 * moves to another element, when another page is shown, and when the page
 * itself ended what an input method was composing (a click, a script's
 * value).  The program then starts its input method's text input again,
 * so that the input method drops what it was composing.
 */
uint64_t
browser_view_text_session(
	const struct browser_view *view)
{
	uint64_t session;
	uint32_t count;
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		return shown->text_session;
	}

	/* The pages shown, in the upper half. */
	session = (uint64_t)view->page_serial << 32;

	/* The changes within the page shown and of a frame's field, in the lower half. */
	if (view->page != NULL) {
		count = page_compose_session(view->page);
		if (view->front != NULL)
			count += view_remotes_text_changes(view_frames_remotes(view_front_frames(view->front)));
		session |= count;
	}

	/* Reports the session. */
	return session;
}

/*
 * Tells whether the focused element takes an input method's text: 1 for a
 * text field or a textarea that takes typing and for an editing host,
 * BROWSER_TEXT_TARGET_SECRET for a password field (it takes committed text
 * and no composing), else 0.
 * caret gets the caret's rectangle in the view's pixels as the last
 * drawing placed it (x, y, width, height; zero before the control is
 * drawn).
 */
int
browser_view_text_target(
	struct browser_view *view,
	float caret[4])
{
	const struct view_text_state *taken;
	struct view_text_state state;
	struct view_remotes *remotes;
	uint64_t frame;
	int focused;
	int windowed;
	const struct view_snapshot *shown;

	/* A view of its own threads: the state it published. */
	windowed = view_front_window(view);
	if (windowed) {
		shown = view_front_snapshot(view);
		memcpy(caret, shown->caret, sizeof(shown->caret));
		return shown->has_target;
	}

	/* No caret until one is found. */
	caret[0] = 0.0f;
	caret[1] = 0.0f;
	caret[2] = 0.0f;
	caret[3] = 0.0f;
	if (view->page == NULL)
		return 0;

	/* A frame of another agent has the page's focus: its field's. */
	if (view->front != NULL) {
		remotes = view_frames_remotes(view_front_frames(view->front));
		focused = view_remotes_shown_focused(remotes, view->page);
		if (focused) {
			view_frame_text_target(view, caret);
			taken = view_remotes_shown(remotes, &frame);
			return taken->target;
		}
	}

	/* The page's focus, its caret below the scroll the page is drawn at. */
	view_text_target_of(view->page, 0, view_drawn_scroll(view), &state);
	if (state.placed) {
		caret[0] = layout_to_px(state.caret.x);
		caret[1] = layout_to_px(state.caret.y);
		caret[2] = 1.0f;
		caret[3] = layout_to_px(state.caret.height);
	}

	/* Reports whether the focus takes text. */
	return state.target;
}

/*
 * Finds whether a page's focused element takes an input method's text
 * (state's target) and where its caret stands (placed and caret, with no
 * width), in the page's viewport for the scroll given.
 */
void
view_text_target_of(
	struct page *page,
	layout_unit scroll_x,
	layout_unit scroll_y,
	struct view_text_state *state)
{
	struct layout_tree *tree;
	struct layout_rect rect;
	struct dom_element *element;
	struct dom_element *composes;
	struct dom_control *control;
	layout_unit frame_top;
	layout_unit left;
	int editing;
	int placed;

	/* No target and no caret until they are found. */
	state->target = 0;
	state->placed = 0;
	memset(&state->caret, 0, sizeof(state->caret));

	/* The control that takes an input method's text, if the focus is in one; else an editing host, whose caret is at its start. */
	element = page_text_element(page);
	if (element == NULL) {
		editing = page_editing_caret(page, &rect, &placed);
		if (!editing)
			return;
		if (placed) {
			state->placed = 1;
			state->caret.x = rect.x - scroll_x;
			state->caret.y = rect.y - scroll_y;
			state->caret.height = rect.height;
		}
		state->target = 1;
		return;
	}

	/* Its caret where the display list drew it (an iframe's document is placed on the page apart), below the scroll the page is drawn at. */
	control = element->control;
	if (control != NULL && control->drawn && page_frame_tree(page, element->node.document, &tree, &left, &frame_top)) {
		state->placed = 1;
		state->caret.x = left + control->caret_x - scroll_x;
		state->caret.y = frame_top + control->caret_top - scroll_y;
		state->caret.height = control->caret_height;
	}

	/* A field nothing is composed in is a secret one. */
	composes = page_compose_element(page);
	if (composes != element) {
		state->target = BROWSER_TEXT_TARGET_SECRET;
		return;
	}

	/* The focus takes an input method's text. */
	state->target = 1;
}

/*
 * Shows the text an input method is composing at the focused control's
 * caret, marked on a ground that suits the field's colors, in its value; an
 * editing host takes it into its document (editing.c).  A frame of another
 * agent that has the keys composes it in its own field.  An empty text ends it.  begin and end are
 * its cursor's byte offsets, -1 when hidden (the caret is drawn at end, or
 * at the text's end when hidden).  An end of KA_COMPOSE_BARE puts the cursor
 * at begin and shows the text with no ground and no underline.
 */
int
browser_view_compose(
	struct browser_view *view,
	const char *preedit,
	int begin,
	int end)
{
	uint64_t frame;
	int meant;
	struct view_held input;
	int held;
	int cursor;
	int error;
	int windowed;
	struct ka_compose_range range;
	size_t length;

	/* A view of its own threads: the program's thread only queues the composition. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_compose(view, preedit, begin, end);
		return error;
	}

	/* A paste or a cut that waits for the program holds what comes after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_COMPOSE;
	input.text = (char *)preedit;
	input.first = begin;
	input.second = end;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* No page has nothing to compose in. */
	if (view->page == NULL)
		return 0;
	frame = view_focus_settle(view);

	/* What was composed before the focus got where it is was meant for the one that had it. */
	meant = view_input_meant(view);
	if (!meant)
		return 0;

	/* A missing text ends the composing. */
	if (preedit == NULL)
		preedit = "";

	/* An end given alone is the cursor's place; neither given is a hidden cursor. */
	if (begin < 0)
		begin = end;

	/* So is a begin given alone; the end that marks text composed bare is no offset. */
	if (end < 0 && end != KA_COMPOSE_BARE)
		end = begin;

	/*
	 * The offsets fitted to the text as every place that draws composed
	 * text fits them: a chosen part from begin to cursor, a cursor's place
	 * (both), or a hidden cursor (both -1).
	 */
	length = strlen(preedit);
	ka_compose_range_of(preedit, length, begin, end, &range);
	begin = -1;
	cursor = -1;
	if (range.focused || range.caret) {
		begin = (int)range.begin;
		cursor = (int)range.end;
	}

	/* Text composed bare keeps its mark for the page to see (page_compose). */
	if (range.bare && range.caret)
		cursor = KA_COMPOSE_BARE;

	/* A frame of another agent that has the keys composes it: it is not the page's. */
	if (frame != 0) {
		error = view_text_send(view, frame, VIEW_TEXT_COMPOSE, preedit, begin, cursor, 0U, 0U);
		return error;
	}

	/* The control shows it, drawn again. */
	error = page_compose(view->page, preedit, begin, cursor);
	if (error != 0)
		return error;
	view_changed(view);

	/* Succeeded: the composed text shows. */
	return 0;
}

/*
 * Commits an input method's text to the focused control: what it was
 * composing goes, delete_before and delete_after bytes of UTF-8 are deleted
 * before and after the caret, and the text goes in at the caret, which
 * fires input.  Reports 0, or why the page's scripts failed.
 */
int
browser_view_commit_text(
	struct browser_view *view,
	const char *text,
	uint32_t delete_before,
	uint32_t delete_after)
{
	uint64_t frame;
	int meant;
	struct view_held input;
	int held;
	int error;
	int windowed;

	/* A view of its own threads: the program's thread only queues the text. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_commit_text(view, 0, 0, text, delete_before, delete_after);
		return error;
	}

	/* A paste or a cut that waits for the program holds what comes after it. */
	memset(&input, 0, sizeof(input));
	input.kind = VIEW_HELD_COMMIT;
	input.text = (char *)text;
	input.before = delete_before;
	input.after = delete_after;
	error = view_clipboard_hold(&view->clipboard, view, view->page, &input, &held);
	if (error != 0 || held)
		return error;

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* No page has nothing to commit to. */
	if (view->page == NULL)
		return 0;
	frame = view_focus_settle(view);

	/* What was composed before the focus got where it is was meant for the one that had it. */
	meant = view_input_meant(view);
	if (!meant)
		return 0;

	/* A missing text commits only the deletion. */
	if (text == NULL)
		text = "";

	/* A frame of another agent that has the keys takes it: it is not the page's. */
	if (frame != 0) {
		error = view_text_send(view, frame, VIEW_TEXT_COMMIT, text, 0, 0, delete_before, delete_after);
		return error;
	}

	/* The control takes it, drawn again with what its input listeners did. */
	error = page_commit_text(view->page, text, delete_before, delete_after);
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: the text is committed. */
	return 0;
}

/*
 * Brings the page to rest for a headless caller: the page being fetched
 * arrives (and the requests its scripts start are waited for, at most
 * VIEW_SETTLE_NETWORK_MS past budget, then ETIMEDOUT), the page's timers
 * run on a virtual clock up to budget milliseconds past the time its
 * scripts had read when it was first settled (page_settle_limit), and with
 * BROWSER_SETTLE_LAYOUT the page is laid out, the images its layout asked
 * for arrive, and it is laid out again with them.  A budget that is not a
 * number counts as 0 and a huge one as VIEW_SETTLE_BUDGET_MAX.
 * In a view of its own threads the script thread runs the page on its own
 * clock instead until it is at rest (view_settle_state) and commits it.
 * Returns ENOENT when no page is shown (its load failed, which the load
 * callback heard of), or why the scripts or the layout failed.
 */
int
browser_view_settle(
	struct browser_view *view,
	double budget,
	unsigned flags)
{
	uint64_t deadline;
	double due;
	unsigned rounds;
	int found;
	int settled;
	int error;
	int windowed;

	/* A budget that is not a number or is out of range cannot be cast or added to a clock. */
	if (!(budget == budget))
		budget = 0;
	if (budget > VIEW_SETTLE_BUDGET_MAX)
		budget = VIEW_SETTLE_BUDGET_MAX;

	/* A view of its own threads is settled by its script thread. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_settle(view, budget, flags);
		return error;
	}

	/* The network is waited for up to the bound past budget that a view of its own threads keeps. */
	deadline = view_clock() + (uint64_t)VIEW_SETTLE_NETWORK_MS;
	if (budget > 0)
		deadline += (uint64_t)budget;

	/* Drains each task batch before laying out and releasing its font-ready reactions. */
	settled = 0;
	for (rounds = 0; rounds < VIEW_SETTLE_ROUNDS; rounds++) {
		/* The C code of the pass before that pinned slots has returned. */
		if (view->page != NULL)
			vm_pin_round_end(view->page->heap);

		/* The current page may change while queued native responses are delivered. */
		error = view_settle_network(view, deadline);
		if (error != 0)
			return error;
		if (view->page == NULL)
			return ENOENT;

		/* Every pass uses the original absolute virtual deadline, never another budget. */
		error = page_settle(view->page, budget);
		if (error != 0)
			return error;

		/* A task that removed the page leaves nothing to lay out or report as settled. */
		if (view->page == NULL)
			return ENOENT;

		/* A full screen a task asked for goes to the program. */
		view_script_fullscreen(view);

		/* Ordinary script-only callers retain the existing path without forced layout. */
		if ((flags & BROWSER_SETTLE_LAYOUT) == 0U && view->page->document->font_set == NULL) {
			settled = 1;
			break;
		}

		/* The first layout requests the images and fonts its boxes need. */
		error = view_update(view);
		if (error != 0)
			return error;

		/* Newly arrived resources are reflected before the initial font promise is observed. */
		error = view_settle_network(view, deadline);
		if (error != 0)
			return error;
		error = view_update(view);
		if (error != 0)
			return error;

		/* Resource delivery can also replace or remove the page. */
		if (view->page == NULL)
			return ENOENT;

		/* A script that came meanwhile and is being prepared runs in the next pass. */
		if (page_scripts_preparing(view->page))
			continue;

		/*
		 * A page without a FontFaceSet has no font-ready reactions to release.  A picture the layout asked for that
		 * is still being decoded is waited for by the next pass, whose settle takes its pixels in.
		 */
		if (view->page->document->font_set == NULL) {
			if (page_images_decoding(view->page))
				continue;
			settled = 1;
			break;
		}

		/* Runs the ready promise's jobs without resolving that promise before layout. */
		error = bind_checkpoint(view->page->window);
		if (error != 0)
			return error;

		/* A reaction may have navigated away from the page just laid out. */
		if (view->page == NULL)
			return ENOENT;

		/* Only work still inside the caller's original bound, or a picture still being decoded, starts another layout pass. */
		found = page_next_timer(view->page, &due);
		if ((!found || due > page_settle_limit(view->page, budget)) && !page_images_decoding(view->page)) {
			settled = 1;
			break;
		}
	}

	/* Eligible work surviving the pass bound is explicitly incomplete. */
	if (!settled)
		return ETIMEDOUT;

	/* Succeeded: no released font-ready work remains within the original deadline. */
	return 0;
}

/*
 * Draws the page shown with the CPU renderer into the caller's pixels:
 * width by height pixels of 0xAARRGGBB, rows stride bytes apart, the page
 * scrolled as the view is.  In a view of its own threads the page as it
 * is now is committed and drawn as the drawing thread draws it.
 */
int
browser_view_draw_pixels(
	struct browser_view *view,
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	size_t stride)
{
	struct paint_bitmap bitmap;
	struct paint_drawing drawing;
	const struct paint_list *list;
	struct text_system *text;
	unsigned char *row_start;
	unsigned row;
	int error;
	int windowed;

	/* Refuses an output whose rows overlap or wrap the address space. */
	error = view_pixels(pixels, width, height, stride);
	if (error != 0)
		return error;

	/* A view of its own threads: the page committed as it is now, drawn as the drawing thread draws it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_frame(view);
		if (error == 0)
			error = browser_view_render_pixels(view, pixels, width, height, stride);
		return error;
	}

	/* No page has nothing to draw. */
	if (view->page == NULL)
		return ENOENT;

	/* The page as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The glyphs the page cached go when they hold too much (the drawing below holds none yet). */
	view_trim_page_text(view);

	/* The frame this call draws is the navigation's frame, when it is the first or shows the first content. */
	view_stats_note_list(&view->stats, &view->page->paint, view_drawn_scroll(view), view->height);

	/* The list, with the pictures it holds in their places. */
	error = view_open_held(view, &drawing, &list, &text);
	if (error != 0)
		return error;

	/* Rows packed one after another are drawn in place. */
	if (stride == (size_t)width * sizeof(uint32_t)) {
		bitmap.pixels = pixels;
		bitmap.width = (int)width;
		bitmap.height = (int)height;
		error = view_draw_software(list, text, view_drawn_scroll(view), &bitmap, NULL);
		paint_drawing_release(&drawing);
		if (error != 0)
			return error;

		/* Succeeded: the pixels hold the page. */
		return 0;
	}

	/* Rows further apart are drawn into a packed bitmap first. */
	error = paint_bitmap_create(&bitmap, (int)width, (int)height);
	if (error != 0) {
		paint_drawing_release(&drawing);
		return error;
	}
	error = view_draw_software(list, text, view_drawn_scroll(view), &bitmap, NULL);
	paint_drawing_release(&drawing);
	if (error != 0) {
		paint_bitmap_release(&bitmap);
		return error;
	}

	/* Then copied into the caller's rows. */
	for (row = 0; row < height; row++) {
		row_start = (unsigned char *)pixels + (size_t)row * stride;
		memcpy(row_start, bitmap.pixels + (size_t)row * width, (size_t)width * sizeof(uint32_t));
	}

	/* The packed bitmap is no longer needed. */
	paint_bitmap_release(&bitmap);

	/* Succeeded: the pixels hold the page. */
	return 0;
}

/*
 * Writes one of the page shown's text dumps (its DOM, its computed style,
 * its layout or its display list) into memory the caller frees with
 * browser_free; a view of its own threads makes it on its script thread.
 */
int
browser_view_dump(
	struct browser_view *view,
	enum browser_dump kind,
	char **text,
	size_t *length)
{
	struct wb_buffer out;
	int error;
	int windowed;

	/* A view of its own threads is dumped by its script thread. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_dump(view, kind, text, length);
		return error;
	}

	/* No page has nothing to dump. */
	*text = NULL;
	*length = 0;
	if (view->page == NULL)
		return ENOENT;

	/* The layout and the display list are the page's as it is now. */
	if (kind == BROWSER_DUMP_LAYOUT || kind == BROWSER_DUMP_PAINT) {
		error = view_update(view);
		if (error != 0)
			return error;
	}

	/* A display list a committed frame took (a view of its own threads) is painted again. */
	if (kind == BROWSER_DUMP_PAINT && view->page->painted && view->page->paint_taken) {
		error = page_paint(view->page);
		if (error != 0)
			return error;
	}

	/* The dump, as the kind asks. */
	wb_buffer_init(&out);
	if (kind == BROWSER_DUMP_DOM) {
		error = page_dump_dom(view->page, &out);
	} else if (kind == BROWSER_DUMP_STYLE) {
		error = page_dump_style(view->page, &out);
	} else if (kind == BROWSER_DUMP_LAYOUT) {
		/* A deep dump (what the layout kept and did, as well as what it made) when it is asked for. */
		if (page_parallel_deep())
			error = layout_dump_deep(&view->page->layout, &out);
		else
			error = layout_dump(&view->page->layout, &out);
	} else {
		error = paint_dump(&view->page->paint, &out);
	}

	/* A dump that could not be written. */
	if (error != 0) {
		wb_buffer_release(&out);
		return error;
	}

	/* An empty dump still gives the caller a string. */
	if (out.data == NULL) {
		error = wb_buffer_append_string(&out, "");
		if (error != 0)
			return error;
	}

	/* Succeeded: the caller owns the text. */
	*text = (char *)out.data;
	*length = out.length;
	return 0;
}

/*
 * Gives the view the caller's GPU to draw with from now on, or none (NULL):
 * what the view made on the old device is released first, so the caller
 * may destroy that device afterwards.
 */
void
browser_view_set_gpu(
	struct browser_view *view,
	const struct browser_gpu *gpu)
{
	enum page_canvas_mode mode;
	unsigned edge;
	int forced;

	/* What a script draws with is found on the device a view was given; none leaves what was found. */
	if (gpu != NULL)
		view_gpu_tell(gpu);

	/* The drawing's calls take turns (in a view of its own threads, the drawing thread's). */
	wb_mutex_lock(&view->render_lock);

	/* The renderer and the framebuffers on the old device. */
	view_gpu_close(view);

	/* The new one, made on it at the next drawing; none when there is none. */
	view->has_device = 0;
	if (gpu != NULL) {
		view->device = *gpu;
		view->has_device = 1;
	}

	/* The canvases of the pages record while the device draws them; without one they draw into pixels again. */
	edge = 0U;
	if (gpu != NULL) {
		mode = page_canvas_mode();
		forced = mode == PAGE_CANVAS_RECORD;
		edge = paint_gpu_canvas_edge(gpu->physical, forced);
	}
	portable_atomic_store(&view->canvas_edge, edge, PORTABLE_RELAXED);

	wb_mutex_unlock(&view->render_lock);
}

/*
 * Says that the program is about to give a view of the process a device
 * (nonzero), or that none comes after all (0), so that a script that asks for
 * a GPU context before the window is open waits a moment for it.
 */
void
browser_expect_gpu(
	int expected)
{
	gpu_share_expect(expected);
}

/*
 * Makes the renderer ready for targets of a format left in a layout, before
 * the first frame is drawn: the pipelines and the atlas are made now, and a
 * GPU that cannot draw is known before a window is shown.
 */
int
browser_view_prepare_gpu(
	struct browser_view *view,
	VkFormat format,
	VkImageLayout new_layout)
{
	struct browser_target target;
	int error;

	/* A target has a format. */
	if (format == VK_FORMAT_UNDEFINED)
		return EINVAL;

	/* The two things the renderer is made for; the rest of a target is not read. */
	memset(&target, 0, sizeof(target));
	target.format = format;
	target.new_layout = new_layout;

	/* The drawing's calls take turns (in a view of its own threads, the drawing thread's). */
	wb_mutex_lock(&view->render_lock);
	error = view_gpu_ready(view, &target);
	wb_mutex_unlock(&view->render_lock);
	return error;
}

/*
 * Forgets the framebuffers the view made for the caller's image views; the
 * caller calls it before it destroys those views, once the drawing into
 * them has finished.
 */
void
browser_view_release_targets(
	struct browser_view *view)
{
	/* The drawing's calls take turns (in a view of its own threads, the drawing thread's). */
	wb_mutex_lock(&view->render_lock);

	view_framebuffers_release(view);

	wb_mutex_unlock(&view->render_lock);
}

/* Lays the page out now when it changed, so that a frame the caller begins next cannot fail on the layout. */
int
browser_view_prepare(
	struct browser_view *view)
{
	int error;
	int windowed;

	/* A view of its own threads lays itself out on its own thread. */
	windowed = view_front_window(view);
	if (windowed) {
		return ENOTSUP;
	}

	/* No page has nothing to lay out. */
	if (view->page == NULL)
		return ENOENT;

	/* The page as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* Succeeded: the page can be drawn. */
	return 0;
}

/*
 * Draws the page shown into the caller's image on the caller's GPU and
 * waits for it: submitted after wait and signalling signal
 * (VK_NULL_HANDLE for none).
 */
int
browser_view_draw(
	struct browser_view *view,
	const struct browser_target *target,
	VkSemaphore wait,
	VkSemaphore signal)
{
	const struct paint_list *used;
	const struct paint_list *list;
	struct paint_drawing drawing;
	struct text_system *text;
	struct paint_list turned;
	VkFramebuffer framebuffer;
	VkExtent2D extent;
	VkResult result;
	int error;
	int windowed;

	/* A view of its own threads draws through browser_view_render_pixels. */
	windowed = view_front_window(view);
	if (windowed) {
		return ENOTSUP;
	}

	/* Refuses an absent or empty target before issuing any Vulkan command. */
	error = view_target(target);
	if (error != 0)
		return error;

	/* No page has nothing to draw. */
	if (view->page == NULL)
		return ENOENT;

	/* The page as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The glyphs the page cached go when they hold too much (the drawing below holds none yet). */
	view_trim_page_text(view);

	/* The renderer for the target's format and layout, and the framebuffer over the target. */
	error = view_gpu_ready(view, target);
	if (error != 0)
		return error;
	error = view_framebuffer(view, target, &framebuffer);
	if (error != 0)
		return error;

	/* The drawing, submitted and waited for. */
	extent.width = target->width;
	extent.height = target->height - target->offset_y;
	error = view_open_held(view, &drawing, &list, &text);
	if (error != 0)
		return error;
	view_gpu_glyphs(view, text);
	error = view_turn_list(list, view->turn_degrees, &turned, &used);
	if (error != 0) {
		paint_drawing_release(&drawing);
		return error;
	}
	view->gpu.turned = view->turn_degrees != 0;
	result = paint_gpu_draw(&view->gpu, used, text, view_drawn_scroll(view), framebuffer, extent, wait, signal, NULL);
	if (used == &turned)
		wb_vector_release(&turned.items);
	paint_drawing_release(&drawing);
	if (result != VK_SUCCESS) {
		error = view_gpu_failed(view, view->gpu.operation, result);
		return error;
	}

	/* Succeeded: the image holds the page. */
	return 0;
}

/*
 * Records the drawing of the page shown into the caller's image, render
 * pass and all, into a command buffer the caller began and submits.  The
 * drawing recorded before must have finished.
 */
int
browser_view_record(
	struct browser_view *view,
	const struct browser_target *target,
	VkCommandBuffer commands)
{
	const struct paint_list *used;
	const struct paint_list *list;
	struct paint_drawing drawing;
	struct text_system *text;
	struct paint_list turned;
	VkFramebuffer framebuffer;
	VkExtent2D extent;
	VkResult result;
	int error;
	int windowed;

	/* A view of its own threads draws through browser_view_render_pixels. */
	windowed = view_front_window(view);
	if (windowed) {
		return ENOTSUP;
	}

	/* Refuses an absent or empty target before issuing any Vulkan command. */
	error = view_target(target);
	if (error != 0)
		return error;

	/* No page has nothing to draw. */
	if (view->page == NULL)
		return ENOENT;

	/* The page as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The glyphs the page cached go when they hold too much (the drawing below holds none yet). */
	view_trim_page_text(view);

	/* The frame this call records is the navigation's frame, when it is the first or shows the first content. */
	view_stats_note_list(&view->stats, &view->page->paint, view_drawn_scroll(view), view->height);

	/* The renderer for the target's format and layout, and the framebuffer over the target. */
	error = view_gpu_ready(view, target);
	if (error != 0)
		return error;
	error = view_framebuffer(view, target, &framebuffer);
	if (error != 0)
		return error;

	/* The frame recorded last, which the caller said whether it submitted, has finished: the pictures of groups it drew are there to find, or are given up. */
	view_gpu_frame_done(view);

	/* The frame's instances and atlas, written by the host now. */
	extent.width = target->width;
	extent.height = target->height - target->offset_y;
	error = view_open_held(view, &drawing, &list, &text);
	if (error != 0)
		return error;

	/* The pictures the recording draws are kept until the next one (the caller's commands may run until then). */
	if (view->drawn_frames_set)
		paint_drawing_release(&view->drawn_frames);
	view->drawn_frames = drawing;
	view->drawn_frames_set = 1;
	if (drawing.resolved)
		list = &view->drawn_frames.list;

	/* The frame's glyphs and items. */
	view_gpu_glyphs(view, text);
	error = view_turn_list(list, view->turn_degrees, &turned, &used);
	if (error != 0)
		return error;
	view->gpu.turned = view->turn_degrees != 0;
	result = paint_gpu_prepare(&view->gpu, used, text, view_drawn_scroll(view), extent, NULL);
	if (result != VK_SUCCESS) {
		if (used == &turned)
			wb_vector_release(&turned.items);
		paint_gpu_frame_done(&view->gpu, 0);
		error = view_gpu_failed(view, view->gpu.operation, result);
		return error;
	}

	/* The pass, into the caller's command buffer. */
	paint_gpu_record(&view->gpu, commands, used, framebuffer, extent);
	if (used == &turned)
		wb_vector_release(&turned.items);
	view_gpu_filters_again(view, view->page->paint_generation, view_drawn_scroll(view), 0, extent);

	/* Succeeded: the caller's commands draw the page. */
	return 0;
}

/*
 * Records the drawing of the latest committed frame of a view of its own
 * threads into the caller's image, render pass and all, into a command
 * buffer the caller (the drawing thread) began and submits, and reports
 * the frame's number for browser_view_presented.  The drawing recorded
 * before must have finished.  A view of the caller's thread records the
 * page as it is now (browser_view_record; number 0).
 */
int
browser_view_render(
	struct browser_view *view,
	const struct browser_target *target,
	VkCommandBuffer commands,
	uint64_t *serial)
{
	int error;

	/* No number until a frame is drawn. */
	*serial = 0;

	/* A view of the caller's thread records the page as it is now. */
	if (view->front == NULL) {
		error = browser_view_record(view, target, commands);
		if (error != 0)
			return error;

		/* Succeeded: the caller's commands draw the page. */
		return 0;
	}

	/* Refuses an absent or empty target before issuing any Vulkan command. */
	error = view_target(target);
	if (error != 0)
		return error;

	/* The latest committed frame, recorded while the drawing's calls take turns. */
	wb_mutex_lock(&view->render_lock);

	error = view_render_gpu(view, target, commands, serial);
	if (error != 0)
		view_front_drawing(view, NULL, 0, 0, 0, 0);

	wb_mutex_unlock(&view->render_lock);
	if (error != 0)
		return error;

	/* Succeeded: the caller's commands draw the frame. */
	return 0;
}

/*
 * Tells the view whether the frame it recorded last was submitted: the
 * pictures of groups that frame drew are kept for the frames that follow
 * only then (view_gpu_frame_done).
 */
void
browser_view_submitted(
	struct browser_view *view,
	int submitted)
{
	/* The drawing's calls take turns (in a view of its own threads, the drawing thread's). */
	wb_mutex_lock(&view->render_lock);

	view->gpu_submitted = submitted != 0;

	wb_mutex_unlock(&view->render_lock);
}

/* Sets how far the groups the page turns are turned further in the drawings that follow (a test's). */
void
browser_view_turn_groups(
	struct browser_view *view,
	float degrees)
{
	/* The drawing's calls take turns (in a view of its own threads, the drawing thread's). */
	wb_mutex_lock(&view->render_lock);

	view->turn_degrees = degrees;

	wb_mutex_unlock(&view->render_lock);
}

/*
 * Settles the pictures of groups the frame recorded last reserved: they were
 * drawn when the caller said it submitted the frame, and hold nothing when it
 * did not or said nothing (the render lock is held).  The answer is used once.
 */
static void
view_gpu_frame_done(
	struct browser_view *view)
{
	paint_gpu_frame_done(&view->gpu, view->gpu_submitted);
	view->gpu_submitted = PAINT_GPU_UNREPORTED;
}

/*
 * Makes the list a drawing reads: the page's own, or (when a test turns the groups) a copy of its items in which
 * each group that turns what it holds has its map turned by degrees about the group's origin.  *used is the list to
 * draw; when it is copy, the caller releases copy->items after the drawing is recorded (nothing else of the copy
 * is owned).
 */
static int
view_turn_list(
	const struct paint_list *list,
	float degrees,
	struct paint_list *copy,
	const struct paint_list **used)
{
	struct paint_item item;
	float radians;
	float cosine;
	float sine;
	float a;
	float b;
	size_t index;
	int error;

	/* No turning: the list as it is. */
	*used = list;
	if (degrees == 0.0f)
		return 0;

	/* The items again, a group's map turned by the angle. */
	radians = degrees * 3.14159265f / 180.0f;
	cosine = cosf(radians);
	sine = sinf(radians);
	*copy = *list;
	copy->lineage = 0U;
	wb_vector_init(&copy->items, sizeof(struct paint_item));
	for (index = 0; index < list->items.count; index++) {
		item = *(const struct paint_item *)wb_vector_at(&list->items, index);
		if (item.kind == PAINT_GROUP && item.transformed) {
			a = item.map[0];
			b = item.map[1];
			item.map[0] = cosine * a - sine * b;
			item.map[1] = sine * a + cosine * b;
			a = item.map[2];
			b = item.map[3];
			item.map[2] = cosine * a - sine * b;
			item.map[3] = sine * a + cosine * b;
		}
		error = wb_vector_push(&copy->items, &item);
		if (error != 0) {
			wb_vector_release(&copy->items);
			return error;
		}
	}

	/* Succeeded: the copy is what is drawn. */
	*used = copy;
	return 0;
}

/*
 * Tells a view of its own threads that the frame of a number (from
 * browser_view_render) was presented: the page's animation frames run
 * then (requestAnimationFrame waits for it).  Nothing in a view of the
 * caller's thread.
 */
void
browser_view_presented(
	struct browser_view *view,
	uint64_t serial)
{
	/* A view of the caller's thread has its animation frames by the clock. */
	if (view->front == NULL)
		return;

	/* The script thread hears of it. */
	view_front_presented(view, serial);
}

/*
 * Reports the diagnostic counters of the engine and of a view: the
 * process's, then the view's (browser_view_stats).
 */
int
browser_view_stats(
	const struct browser_view *view,
	struct browser_stats *stats)
{
	struct wb_stats_item process[WB_STATS_ITEMS];
	size_t process_count;
	size_t index;
	size_t mark;
	int64_t now;
	int64_t value;
	int64_t samples;
	int64_t still_ms;
	int64_t play_ms;
	int64_t effects;
	unsigned script_count;
	struct view_video_counts video_counts;
	struct media_counters media_counts;
	struct wb_mutex *lock;

	/* Refuses a call that names no view or no place for the answer. */
	if (view == NULL || stats == NULL)
		return EINVAL;

	/* Refuses a table of another layout, leaving it as it was. */
	if (stats->version != BROWSER_STATS_VERSION)
		return ENOTSUP;

	/* The process's items come first. */
	stats->count = 0;
	process_count = wb_stats_items(process, WB_STATS_ITEMS);
	for (index = 0; index < process_count; index++)
		view_stats_put(stats, process[index].name, process[index].value);

	/* The clock the view's absolute times are read against, and the navigation's start. */
	now = wb_stats_now_us();
	view_stats_put(stats, "clock.now.us", now);
	value = portable_atomic_load(&view->stats.nav_count, PORTABLE_ACQUIRE);
	view_stats_put(stats, "nav.count", value);
	value = portable_atomic_load(&view->stats.nav_start_us, PORTABLE_RELAXED);
	view_stats_put(stats, "nav.start.us", value);

	/* The marks the navigation reached, in the order they are named. */
	for (mark = 0; mark < (size_t)VIEW_MARKS; mark++) {
		value = portable_atomic_load(&view->stats.marks[mark], PORTABLE_RELAXED);
		if (value >= 0)
			view_stats_put(stats, view_mark_names[mark], value);
	}

	/* The inputs: how many were queued, and how long the shown ones waited for the frame that shows them (no sample, no wait to report). */
	value = portable_atomic_load(&view->stats.input_count, PORTABLE_RELAXED);
	view_stats_put(stats, "input.count", value);
	samples = portable_atomic_load(&view->stats.input_present_count, PORTABLE_ACQUIRE);
	if (samples > 0) {
		view_stats_put(stats, "input.present.count", samples);
		value = view_stats_p95_us(&view->stats);
		view_stats_put(stats, "input.present.p95.us", value);
		value = portable_atomic_load(&view->stats.input_present_max_us, PORTABLE_RELAXED);
		view_stats_put(stats, "input.present.max.us", value);
	}
	value = portable_atomic_load(&view->stats.input_unpainted, PORTABLE_RELAXED);
	view_stats_put(stats, "input.unpainted.count", value);

	/* The clicks that changed the page, and when the last did (none, no time). */
	effects = portable_atomic_load(&view->stats.input_effect_count, PORTABLE_RELAXED);
	view_stats_put(stats, "input.effect.count", effects);
	if (effects > 0) {
		value = portable_atomic_load(&view->stats.input_effect_last_us, PORTABLE_RELAXED);
		view_stats_put(stats, "input.effect.last.us", value);
	}

	/* The script thread's tasks and how long the inputs waited in the mailbox. */
	value = portable_atomic_load(&view->stats.task_count, PORTABLE_RELAXED);
	view_stats_put(stats, "task.count", value);
	value = portable_atomic_load(&view->stats.task_max_us, PORTABLE_RELAXED);
	view_stats_put(stats, "task.max.us", value);
	value = portable_atomic_load(&view->stats.task_long, PORTABLE_RELAXED);
	view_stats_put(stats, "task.long.count", value);
	value = portable_atomic_load(&view->stats.mailbox_wait_max_us, PORTABLE_RELAXED);
	view_stats_put(stats, "mailbox.wait.max.us", value);
	value = portable_atomic_load(&view->stats.mailbox_wait_us, PORTABLE_RELAXED);
	view_stats_put(stats, "mailbox.wait.us", value);

	/* The rendering updates and the frames they committed. */
	value = portable_atomic_load(&view->stats.update_count, PORTABLE_RELAXED);
	view_stats_put(stats, "render.update.count", value);
	value = portable_atomic_load(&view->stats.update_us, PORTABLE_RELAXED);
	view_stats_put(stats, "render.update.us", value);
	value = portable_atomic_load(&view->stats.update_max_us, PORTABLE_RELAXED);
	view_stats_put(stats, "render.update.max.us", value);
	value = portable_atomic_load(&view->stats.commit_count, PORTABLE_RELAXED);
	view_stats_put(stats, "commit.count", value);

	/* The drawings at a scroll the program placed before the view's thread ran it. */
	value = portable_atomic_load(&view->stats.scroll_async, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.async.count", value);
	value = portable_atomic_load(&view->stats.scroll_async_refused, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.async.refused.count", value);
	value = portable_atomic_load(&view->stats.scroll_async_flags, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.async.flags", value);
	value = portable_atomic_load(&view->stats.scroll_inner_ready, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.inner.ready.count", value);
	value = portable_atomic_load(&view->stats.scroll_inner_refused, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.inner.refused.count", value);
	value = portable_atomic_load(&view->stats.scroll_inner_flags, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.inner.flags", value);
	value = portable_atomic_load(&view->stats.scroll_inner, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.inner.count", value);
	value = portable_atomic_load(&view->stats.scroll_inner_edge, PORTABLE_RELAXED);
	view_stats_put(stats, "scroll.inner.edge.count", value);
	samples = portable_atomic_load(&view->stats.place_present_count, PORTABLE_ACQUIRE);
	if (samples > 0) {
		view_stats_put(stats, "scroll.place.present.count", samples);
		value = view_stats_place_p95_us(&view->stats);
		view_stats_put(stats, "scroll.place.present.p95.us", value);
		value = portable_atomic_load(&view->stats.place_present_max_us, PORTABLE_RELAXED);
		view_stats_put(stats, "scroll.place.present.max.us", value);
	}

	/* The video layers: the frames that had a hole, the pictures posted and replaced unseen, the layers asked for and given up, and the engine's GPU pictures. */
	if (view->video != NULL) {
		view_video_counts(view->video, &video_counts);
		view_stats_put(stats, "video.layer.frames.count", video_counts.layer_frames);
		view_stats_put(stats, "video.posted.count", video_counts.posted);
		view_stats_put(stats, "video.replaced.count", video_counts.replaced);
		view_stats_put(stats, "video.promotions.count", video_counts.promotions);
		view_stats_put(stats, "video.demotions.count", video_counts.demotions);
		view_stats_put(stats, "video.refused.count", video_counts.refused);
		view_stats_put(stats, "video.gpu.hold.count", video_counts.gpu_hold);
		view_stats_put(stats, "video.gpu.waits.count", video_counts.gpu_waits);
		view_stats_put(stats, "video.gpu.readback.count", video_counts.gpu_readback);
		view_stats_put(stats, "video.presented.count", video_counts.presented);
		view_stats_put(stats, "video.unwanted.count", video_counts.unwanted);
		view_stats_put(stats, "video.cpu.posted.count", video_counts.cpu_posted);
		view_stats_put(stats, "video.cpu.replaced.count", video_counts.cpu_replaced);
		view_stats_put(stats, "video.cpu.scaled.count", video_counts.cpu_scaled);
	}

	/* The engines' counters (the whole process's): the pictures taken more than 100 ms late, and the waits for sound and for picture with their time. */
	media_counters(&media_counts);
	view_stats_put(stats, "video.present.late.count", (int64_t)media_counts.late);
	view_stats_put(stats, "media.wait.sound.count", (int64_t)media_counts.wait_sound);
	view_stats_put(stats, "media.wait.video.count", (int64_t)media_counts.wait_video);
	view_stats_put(stats, "media.wait.ms", (int64_t)media_counts.wait_ms);

	/* How long the visible part of the page has stood still and the player has played, when the lines of these times are asked for. */
	still_ms = -1;
	play_ms = -1;
	if (view->front != NULL)
		view_front_watched(view, &still_ms, &play_ms);
	if (still_ms >= 0)
		view_stats_put(stats, "watch.still.ms", still_ms);
	if (play_ms >= 0)
		view_stats_put(stats, "watch.play.ms", play_ms);

	/* The scripts that ran longest, copied under the lock their writer holds. */
	lock = (struct wb_mutex *)&view->stats_lock;
	wb_mutex_lock(lock);

	script_count = view->stats.script_count;
	if (script_count > BROWSER_STATS_SCRIPTS)
		script_count = BROWSER_STATS_SCRIPTS;
	for (index = 0; index < script_count; index++)
		stats->scripts[index] = view->stats.scripts[index];
	stats->script_count = script_count;

	wb_mutex_unlock(lock);

	/* Succeeded: the table is filled. */
	return 0;
}

/* Gives the page shown to front.c (NULL: none), whose elements the lines of the times of its loading tell of. */
struct page *
view_page_shown(
	struct browser_view *view)
{
	/* The view's page. */
	return view->page;
}

/*
 * Tells front.c whether another document is on its way to be shown (1: it is
 * fetched, parsed or finished), and the number of the page shown now, which
 * changes with each page.
 */
int
view_page_loading(
	const struct browser_view *view,
	uint32_t *serial)
{
	/* The page shown, and any of the steps of a load. */
	*serial = view->page_serial;
	return view->pending != NULL || view->parsing != NULL || view->finishing != NULL;
}

/* Gives the view's diagnostic counters to front.c, which counts the mailbox and the frames. */
struct view_stats *
view_stats_of(
	struct browser_view *view)
{
	/* The counters live in the view. */
	return &view->stats;
}

/*
 * Chooses the scroll a committed frame is drawn at: the program's latest
 * scroll and shift past an end when the view's thread has not run them yet
 * (and the frame's list lets its items move: no pin_flags), else the
 * frame's own.  Reports 1 for a placed scroll, 0 for the frame's, -1 for a
 * placement the list refused (drawn at the frame's).
 */
static int
view_render_place(
	const struct view_commit *commit,
	const struct view_draw *draw,
	struct paint_scroll *scroll)
{
	const struct paint_list *list;
	layout_unit layout;
	layout_unit over;
	double y;
	int placed_y;
	int placed_over;

	/* The frame's own scroll, every item with it. */
	memset(scroll, 0, sizeof(*scroll));
	scroll->scroll_y = commit->scroll_y;
	scroll->pin_scroll = commit->layout_scroll;

	/*
	 * The boxes that stay with the viewport are moved from where the list painted them to where the frame's scroll has
	 * them (a list kept over scrolls was painted at an earlier one).
	 */
	list = &commit->scene->list;
	if (list->pin_flags == 0) {
		scroll->pins = list->pins;
		scroll->pin_count = list->pin_count;
	}

	/* The scroller the drawing moves ahead of the page, with the moves the view's thread has not run. */
	if (commit->roll.id != 0U) {
		scroll->roll_y = view_roll_place(&commit->roll, draw);
		scroll->roll_set = 1;
	}

	/* Nothing placed since the frame. */
	placed_y = draw->y_place > commit->place_done && !commit->user_fixed;
	placed_over = draw->over_place > commit->place_done;
	if (!placed_y && !placed_over)
		return 0;

	/* A list whose items cannot be moved so is drawn as it was committed. */
	if (list->pin_flags != 0)
		return -1;

	/* The placed scroll and shift, kept as the view's thread keeps them. */
	layout = commit->layout_scroll;
	if (placed_y) {
		/* The program's pixels count the scale it placed at; the frame's, the scale it was made at. */
		y = draw->y;
		if (draw->y_scale > 0.0 && commit->scale > 0.0)
			y = y * commit->scale / draw->y_scale;

		/* The place goes with the content the page moved its scroll for since it was placed. */
		y += (commit->scroll_held - draw->y_held) * commit->scale;
		layout = view_scroll_clamped(layout_place_from_px((float)y), commit->document_height, commit->height);
	}
	over = commit->overscroll;
	if (placed_over)
		over = view_overscroll_shift(draw->over, commit->height);
	scroll->scroll_y = layout - over;
	scroll->pin_scroll = layout;
	return 1;
}

/*
 * Makes the thumb of the page's place for a drawing of a committed frame at a
 * scroll (page_scroll_mark_place): while the frame has it, and at once at a
 * scroll the program placed, which the view's thread has yet to tell the
 * page.  Returns 0 when none is drawn.
 */
static int
view_render_mark(
	const struct view_commit *commit,
	const struct paint_scroll *scroll,
	struct paint_item *mark)
{
	int shown;

	/* Not over a page that shows none, nor over one that rests. */
	if (commit->scroll_mark == PAGE_SCROLL_MARK_NEVER)
		return 0;
	if (commit->scroll_mark == PAGE_SCROLL_MARK_HIDDEN &&
	    scroll->pin_scroll == commit->layout_scroll)
		return 0;

	/* The place in the document, without a shift past an end. */
	shown = page_scroll_mark_place(layout_from_px((float)commit->width), layout_from_px((float)commit->height), commit->document_height, scroll->pin_scroll, mark);
	return shown;
}

/* Counts a drawing at a placed scroll, or one the frame's list refused (and why), and one that moves a scroller ahead, for the view's counters. */
static void
view_render_counted(
	struct browser_view *view,
	const struct view_commit *commit,
	const struct paint_scroll *scroll,
	int placed)
{
	const struct paint_list *list;

	/* Whether the drawing may move the content of the scroller the person moved last. */
	list = &commit->scene->list;
	if (list->roll_flags != 0U) {
		portable_atomic_fetch_add(&view->stats.scroll_inner_refused, 1, PORTABLE_RELAXED);
		portable_atomic_store(&view->stats.scroll_inner_flags, (int64_t)list->roll_flags, PORTABLE_RELAXED);
	} else if (list->roll != 0U) {
		portable_atomic_fetch_add(&view->stats.scroll_inner_ready, 1, PORTABLE_RELAXED);
	}

	/* A scroller drawn moved ahead of the page, and one past the places its list holds content for. */
	if (scroll->roll_set && scroll->roll_y != commit->roll.y)
		portable_atomic_fetch_add(&view->stats.scroll_inner, 1, PORTABLE_RELAXED);
	if (scroll->roll_set && (scroll->roll_y < commit->roll.shown_low || scroll->roll_y > commit->roll.shown_high))
		portable_atomic_fetch_add(&view->stats.scroll_inner_edge, 1, PORTABLE_RELAXED);

	/* A drawing at the frame's own scroll is not counted. */
	if (placed > 0)
		portable_atomic_fetch_add(&view->stats.scroll_async, 1, PORTABLE_RELAXED);
	if (placed < 0) {
		portable_atomic_fetch_add(&view->stats.scroll_async_refused, 1, PORTABLE_RELAXED);
		portable_atomic_store(&view->stats.scroll_async_flags, (int64_t)commit->scene->list.pin_flags, PORTABLE_RELAXED);
	}
}

/*
 * Reports when what a drawing shows first was placed, for the counters of the
 * time from there to its present: a scroll of the page placed since the
 * frame, else a move of the drawn scroller that waits, the first time it is
 * drawn, else 0.
 */
static int64_t
view_render_place_us(
	struct browser_view *view,
	const struct view_commit *commit,
	const struct view_draw *draw,
	int placed)
{
	/* A scroll of the page. */
	if (placed > 0 && draw->y_place > commit->place_done)
		return draw->y_place_us;

	/* A move of the scroller drawn again at the same place waits no longer than the first time. */
	if (commit->roll.id == 0U ||
	    draw->roll_id != commit->roll.id ||
	    draw->roll_sum == commit->roll.told ||
	    draw->roll_place_us == view->roll_drawn_us)
		return 0;

	/* Succeeded: when the last move was queued. */
	view->roll_drawn_us = draw->roll_place_us;
	return draw->roll_place_us;
}

/* Records the latest committed frame on the drawing thread (the render lock held). */
static int
view_render_gpu(
	struct browser_view *view,
	const struct browser_target *target,
	VkCommandBuffer commands,
	uint64_t *serial)
{
	struct view_commit *commit;
	struct view_draw draw;
	struct paint_scroll scroll;
	struct paint_scene *scene;
	struct paint_drawing drawing;
	struct paint_video_state video;
	struct paint_list turned;
	const struct paint_list *list;
	struct paint_item mark;
	VkFramebuffer framebuffer;
	VkExtent2D extent;
	VkResult result;
	int64_t placed_us;
	int marked;
	int placed;
	int changed;
	int error;

	/* The latest committed frame, held, and what the program placed since. */
	commit = view_front_commit_draw(view, &draw);
	if (commit == NULL)
		return ENOENT;
	scene = commit->scene;

	/* The scroll it is drawn at: the program's placement when the view's thread has not run it yet (a list whose groups are turned is drawn again at each drawing). */
	placed = view_render_place(commit, &draw, &scroll);
	view_render_counted(view, commit, &scroll, placed);
	marked = view_render_mark(commit, &scroll, &mark);
	view_front_drawing(view, view->turn_degrees != 0.0f ? NULL : commit, scroll.scroll_y, scroll.pin_scroll, marked, view_roll_place(&commit->roll, &draw));

	/* The frames of other agents its list shows, the drawing's faces for the fonts, the renderer for the target, and the framebuffer over it. */
	view_render_frames(view, scene, &drawing);
	error = view_render_text(view, drawing.faces, drawing.adjust, commit->page_serial, &changed);

	/* A renderer's atlas holds the glyphs of the faces that changed, also when this drawing goes no further (the next one is not told of the change). */
	if (changed && view->gpu_open)
		paint_gpu_forget_glyphs(&view->gpu);
	if (error == 0)
		error = view_gpu_ready(view, target);

	/* The frame recorded last has finished (the caller waited for it): the pictures of groups it drew are there to find when it was submitted, and given up when it was not. */
	if (error == 0)
		view_gpu_frame_done(view);
	if (error == 0)
		error = view_framebuffer(view, target, &framebuffer);
	if (error != 0) {
		paint_drawing_release(&drawing);
		view_commit_release(commit);
		return error;
	}

	/* The frame's instances and atlas, written by the host now. */
	extent.width = target->width;
	extent.height = target->height - target->offset_y;
	list = paint_drawing_list(scene, &drawing);
	view_gpu_glyphs(view, &view->render_text);
	error = view_turn_list(list, view->turn_degrees, &turned, &list);
	if (error != 0) {
		paint_drawing_release(&drawing);
		view_commit_release(commit);
		return error;
	}
	if (view->video != NULL)
		view_video_state_open(view->video, commit->serial, &video);
	view->gpu.turned = view->turn_degrees != 0;
	if (marked)
		paint_gpu_over(&view->gpu, &mark);
	else
		paint_gpu_over(&view->gpu, NULL);
	result = paint_gpu_prepare_at(&view->gpu, list, &view->render_text, &scroll, extent, view->video != NULL ? &video : NULL);
	if (view->video != NULL)
		view_video_state_close(view->video, &video, result == VK_SUCCESS);
	if (result != VK_SUCCESS) {
		/* The frame is not recorded: the pictures it reserved were not drawn. */
		if (list == &turned)
			wb_vector_release(&turned.items);
		paint_gpu_frame_done(&view->gpu, 0);
		paint_drawing_release(&drawing);
		view_commit_release(commit);
		error = view_gpu_failed(view, view->gpu.operation, result);
		return error;
	}

	/* The pass, into the caller's command buffer. */
	paint_gpu_record(&view->gpu, commands, list, framebuffer, extent);
	if (list == &turned)
		wb_vector_release(&turned.items);

	/* The frame is kept until the next drawing (the work recorded may still read what it put in the atlas), with its frames. */
	view_commit_release(view->drawn);
	if (view->drawn_frames_set)
		paint_drawing_release(&view->drawn_frames);
	view->drawn_frames = drawing;
	view->drawn_frames_set = 1;
	view->drawn = commit;
	*serial = commit->serial;

	/* The frame the drawing thread drew last, which its present is for, and the scroll it drew it at. */
	placed_us = view_render_place_us(view, commit, &draw, placed);
	view_front_drawn(view, commit, scroll.scroll_y, placed_us);
	view_gpu_filters_again(view, commit->serial, scroll.scroll_y, scroll.roll_y, extent);

	/* Succeeded: the caller's commands draw the frame. */
	return 0;
}

/* Draws the latest committed frame with the CPU on the calling thread (the render lock held); what the frame leaves is its canvas color. */
static int
view_render_cpu(
	struct browser_view *view,
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	size_t stride)
{
	struct view_commit *commit;
	struct view_draw draw;
	struct paint_scroll scroll;
	struct paint_drawing drawing;
	struct paint_item mark;
	struct paint_bitmap bitmap;
	struct paint_video_state video;
	const struct paint_list *list;
	unsigned char *row_start;
	unsigned row;
	int64_t placed_us;
	int marked;
	int placed;
	int kept;
	int changed;
	int error;

	/* The latest committed frame, held, and what the program placed since. */
	commit = view_front_commit_draw(view, &draw);
	if (commit == NULL)
		return ENOENT;

	/* The scroll it is drawn at: the program's placement when the view's thread has not run it yet. */
	placed = view_render_place(commit, &draw, &scroll);
	view_render_counted(view, commit, &scroll, placed);
	marked = view_render_mark(commit, &scroll, &mark);
	view_front_drawing(view, commit, scroll.scroll_y, scroll.pin_scroll, marked, view_roll_place(&commit->roll, &draw));

	/* The frames of other agents its list shows, and the drawing's faces for the fonts (a GPU atlas of other glyphs starts over). */
	view_render_frames(view, commit->scene, &drawing);
	error = view_render_text(view, drawing.faces, drawing.adjust, commit->page_serial, &changed);
	if (error != 0) {
		paint_drawing_release(&drawing);
		view_commit_release(commit);
		return error;
	}

	/* Drops the glyphs the GPU kept when the faces changed. */
	if (changed && view->gpu_open)
		paint_gpu_forget_glyphs(&view->gpu);

	/* Rows packed one after another are drawn in place, others into a packed bitmap first. */
	bitmap.pixels = pixels;
	bitmap.width = (int)width;
	bitmap.height = (int)height;
	if (stride != (size_t)width * sizeof(uint32_t)) {
		error = paint_bitmap_create(&bitmap, (int)width, (int)height);
		if (error != 0) {
			paint_drawing_release(&drawing);
			view_commit_release(commit);
			return error;
		}
	}

	/*
	 * Draws the scene's display list into the bitmap, leaving the holes the video layers show through; a scene that
	 * may be drawn in part is drawn into the view's kept picture (only where it changed when that holds a picture of
	 * the same list) and copied from there: a frame shown again at the same scroll (the window presents one more than
	 * once) is then not drawn again.
	 */
	list = paint_drawing_list(commit->scene, &drawing);
	if (view->video != NULL)
		view_video_state_open(view->video, commit->serial, &video);
	kept = list == &commit->scene->list && commit->scene->partial;
	if (kept) {
		error = view_draw_kept(view, commit->scene, &scroll, (int)width, (int)height, view->video != NULL ? &video : NULL);
		for (row = 0; error == 0 && row < height; row++)
			memcpy(bitmap.pixels + (size_t)row * width, view->cpu_kept.pixels + (size_t)row * width, (size_t)width * sizeof(uint32_t));
	} else {
		view_kept_forget(view);
		error = view_draw_software_at(list, &view->render_text, &scroll, &bitmap, view->video != NULL ? &video : NULL);
	}
	if (view->video != NULL)
		view_video_state_close(view->video, &video, error == 0);

	/* The page's place, over the picture and not in the kept one. */
	if (error == 0 && marked)
		paint_software_over(&bitmap, &mark);

	/* A packed bitmap is copied into the caller's rows and goes. */
	if (bitmap.pixels != pixels) {
		for (row = 0; error == 0 && row < height; row++) {
			row_start = (unsigned char *)pixels + (size_t)row * stride;
			memcpy(row_start, bitmap.pixels + (size_t)row * width, (size_t)width * sizeof(uint32_t));
		}

		/* Gives the packed bitmap back. */
		paint_bitmap_release(&bitmap);
	}

	/* The frame the drawing thread drew last, which its present is for, and the scroll it drew it at. */
	if (error == 0) {
		placed_us = view_render_place_us(view, commit, &draw, placed);
		view_front_drawn(view, commit, scroll.scroll_y, placed_us);
	}

	/* The frame is let go, with its frames. */
	paint_drawing_release(&drawing);
	view_commit_release(commit);
	if (error != 0)
		return error;

	/* Succeeded: the pixels hold the frame. */
	return 0;
}

/*
 * Makes the drawing's text system draw a scene's glyphs: opened at the
 * first drawing on the view's fonts (the page's base faces), its web
 * faces on the font files and overrides the scene holds.  page_serial is
 * the page the scene is of.  *changed says the glyphs it cached were
 * forgotten.
 */
static int
view_render_text(
	struct browser_view *view,
	struct text_bytes *const *faces,
	const struct text_adjust *adjust,
	uint32_t page_serial,
	int *changed)
{
	int replaced;
	int trimmed;
	int face;
	int error;

	/* The glyphs drawn so far go when they hold too much; the GPU's atlas of them starts over too. */
	*changed = 0;
	if (view->render_text_open) {
		trimmed = view_trim_glyphs(&view->render_budget, &view->render_text, page_serial);
		if (trimmed)
			*changed = 1;
	}

	/* The base faces, once. */
	if (!view->render_text_open) {
		error = text_system_open_with(&view->render_text, &view->fonts, &view->companions);
		if (error != 0)
			return error;
		view->render_text_open = 1;
		*changed = 1;

		/* An empty cache: what it holds after this drawing is one drawing's. */
		view->render_budget.frame_bytes = 0;
		view->render_budget.fresh = 1;
		view->render_budget.page_serial = page_serial;
	}

	/* Each web face, the scene's. */
	for (face = TEXT_FACE_WEB; face < TEXT_FACES; face++) {
		error = text_system_use_face(&view->render_text, face, faces[face], &adjust[face], &replaced);
		if (replaced) {
			/* A replaced face forgot every glyph: this drawing's are all the cache takes. */
			*changed = 1;
			view->render_budget.fresh = 1;
		}
		if (error != 0)
			return error;
	}

	/* Succeeded: the faces are the scene's. */
	return 0;
}

/* Forgets the page's cached glyphs when they hold too much (a view of the caller's, before a drawing). */
static void
view_trim_page_text(
	struct browser_view *view)
{
	/* A page that drew no text has no cache yet. */
	if (view->page->text_open)
		(void)view_trim_glyphs(&view->page_budget, &view->page->text, view->page_serial);
}

/*
 * Forgets a drawing's cached glyphs before a drawing, when they hold more
 * than TEXT_GLYPH_CACHE_BYTES and more than twice what one drawing of the
 * page took: a page whose visible glyphs alone pass the fixed limit (large
 * pictures of emoji) does not make them all anew at each drawing.  Reports 1
 * when it forgot them, 0 otherwise.
 */
static int
view_trim_glyphs(
	struct view_glyph_budget *budget,
	struct text_system *system,
	uint32_t page_serial)
{
	size_t limit;
	int trimmed;

	/* Another page: the size of the last one's drawings is not this one's. */
	if (budget->page_serial != page_serial) {
		budget->frame_bytes = 0;
		budget->fresh = 0;
		budget->page_serial = page_serial;
	}

	/* The cache was forgotten before the drawing done last: it holds what one drawing takes. */
	if (budget->fresh) {
		budget->frame_bytes = system->cache_bytes;
		budget->fresh = 0;
	}

	/* The fixed limit, or twice a drawing's glyphs when that is more. */
	limit = TEXT_GLYPH_CACHE_BYTES;
	if (budget->frame_bytes > limit / 2U)
		limit = budget->frame_bytes * 2U;
	trimmed = text_system_trim(system, limit);
	if (!trimmed)
		return 0;

	/* Succeeded: the glyphs are forgotten, and the next drawing is measured. */
	budget->fresh = 1;
	return 1;
}

/*
 * Makes the GPU's atlas hold only the glyphs of the text system it draws
 * from now: when the system's generation is not the one the atlas was
 * filled under (its glyphs were forgotten, or it is another system), the
 * atlas starts over at the next frame.
 */
static void
view_gpu_glyphs(
	struct browser_view *view,
	const struct text_system *text)
{
	/* The same glyphs as before: the atlas's places still hold. */
	if (text->generation == view->gpu_text_generation)
		return;

	/* Others: the atlas starts over, and holds the system's from now. */
	paint_gpu_forget_glyphs(&view->gpu);
	view->gpu_text_generation = text->generation;

	/* Nothing to report: the atlas follows the system. */
	return;
}

/*
 * Finds the frame of another agent at a place of the view (on the page's
 * own thread, by the frame items of the latest committed frame, as the
 * user saw them), or the frame of a number wherever the place is (frame):
 * its number (0: none, or a view of the caller's) and the place in its
 * viewport, which is outside it for a frame of a number away from it.
 */
static uint64_t
view_route_at(
	struct browser_view *view,
	uint64_t frame,
	float x,
	float y,
	struct page_pointer *pointer)
{
	const struct paint_item *item;
	const struct paint_list *list;
	struct view_commit *commit;
	struct paint_scroll scroll;
	struct page_roll rolled;
	uint64_t found;
	uint64_t number;
	float document_y;

	/* Only a view of its own threads has frames of other agents. */
	if (view->front == NULL)
		return 0;
	commit = view_front_commit(view);
	if (commit == NULL)
		return 0;

	/* Where the frame items are: at the committed frame's scroll, or at the view's scroll now, with its pins, when the list lets the drawing move them (what the person saw when the input was made: the view's thread runs the inputs in order). */
	list = &commit->scene->list;
	memset(&scroll, 0, sizeof(scroll));
	scroll.scroll_y = commit->scroll_y;
	scroll.pin_scroll = commit->layout_scroll;
	if (list->pin_flags == 0) {
		scroll.scroll_y = view_drawn_scroll(view);
		scroll.pin_scroll = view->scroll_y;
		scroll.pins = list->pins;
		scroll.pin_count = list->pin_count;
	}

	/* The rolled scroller where the page has it now, while the frame's is still the page's. */
	if (commit->roll.id != 0U) {
		scroll.roll_set = 1;
		scroll.roll_y = commit->roll.y;
		number = view_front_roll_number(view);
		if (commit->roll.number == number && view->page != NULL) {
			page_roll_state(view->page, &rolled);
			scroll.roll_y = rolled.y;
		}
	}

	/* The last frame item under the place (the one painted on top), inside the clips it is drawn in (their rounded corners too), or the frame's own. */
	found = 0;
	if (frame == 0)
		item = paint_frame_at(list, &scroll, x, y);
	else
		item = view_route_frame_item(list, frame);
	if (item != NULL) {
		found = item->frame;
		document_y = y + layout_to_px(paint_item_scroll(&scroll, item));
		memset(pointer, 0, sizeof(*pointer));
		pointer->client_x = (int)floorf(x - layout_to_px(item->x));
		pointer->client_y = (int)floorf(document_y - layout_to_px(item->y));
	}

	/* Lets go of the frame. */
	view_commit_release(commit);

	/* The page's own hit test has the last word for a place: a box of the page over the frame, or an iframe the pointer passes through, keeps the input for the page. */
	if (frame == 0 && found != 0 && !view_route_page_hits(view, x, y, found))
		found = 0;

	/* Reports the frame found, or none. */
	return found;
}

/* Finds the frame item of a frame's number in a list (the last one painted), or NULL. */
static const struct paint_item *
view_route_frame_item(
	const struct paint_list *list,
	uint64_t frame)
{
	const struct paint_item *found;
	const struct paint_item *item;
	size_t index;

	/* Each frame item. */
	found = NULL;
	for (index = 0; index < list->items.count; index++) {
		item = wb_vector_at(&list->items, index);
		if (item->kind == PAINT_FRAME && item->frame == frame)
			found = item;
	}

	/* The last one of the number, or none. */
	return found;
}

/*
 * Tells whether the page's hit test at a place of the view (what the page
 * would target there) finds the iframe that shows a frame of another agent
 * (its number): not when a box of the page is painted over it there, or
 * when the iframe lets the pointer through (pointer-events: none).  A view
 * without a page, or whose page could not be laid out, leaves it to the
 * frame items (1).
 */
static int
view_route_page_hits(
	struct browser_view *view,
	float x,
	float y,
	uint64_t frame)
{
	struct page_pointer place;
	struct dom_node *node;
	int offset_x;
	int offset_y;
	int error;

	/* No page to ask: the frame items decide. */
	if (view->page == NULL)
		return 1;
	error = view_update(view);
	if (error != 0)
		return 1;

	/* The node the page would target at the place (inside the documents of its own iframes too). */
	view_pointer_at(view, x, y, 0, 0, &place);
	node = page_hit_node(view->page, place.x, place.y, &offset_x, &offset_y);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* Only the iframe of that frame takes it. */
	return view_remote_parent_calls.frame(NULL, (const struct dom_element *)node) == frame;
}

/*
 * Hands a pointer's input at a place to the frame of another agent there,
 * or, while a mouse button is held (held), to the frame the press went
 * into wherever the place is: 1 when one took it (a press makes it the
 * keys' and the held mouse's too), 0 when the input is the page's.
 */
static int
view_route_pointer(
	struct browser_view *view,
	float x,
	float y,
	const char *type,
	int button,
	uint32_t modifiers,
	float delta_x,
	float delta_y,
	int held,
	uint32_t contact)
{
	struct page_pointer pointer;
	struct page_pointer away;
	struct view_frames *frames;
	uint64_t frame;
	int order;
	int what;
	int error;

	/* A tap goes where its finger went down (none: the page), wherever it is. */
	if (contact != 0U && view_touch_frame_of(view, contact, &frame)) {
		if (frame != 0)
			frame = view_route_at(view, frame, x, y, &pointer);
	} else if (held) {
		/* The frame that has the held mouse (none: the page has it, as it has once the frame is gone), or the frame there. */
		frame = 0;
		if (view->press_frame != 0)
			frame = view_route_at(view, view->press_frame, x, y, &pointer);
		view->press_frame = frame;
	} else {
		frame = view_route_at(view, 0, x, y, &pointer);
	}

	/* A press that goes elsewhere closes the picker the frame that has the keys may have open. */
	order = strcmp(type, "mousedown");
	if (order == 0 && view->front != NULL && view->owner_frame != 0 && view->owner_frame != frame) {
		memset(&away, 0, sizeof(away));
		frames = view_front_frames(view->front);
		(void)view_remotes_pointer(view_frames_remotes(frames), view->owner_frame, "pickerclose", &away);
	}

	/* The mouse that goes elsewhere leaves the frame it was over. */
	if (contact == 0U && frame != view->hover_frame) {
		view_route_leave(view, x, y);
		view->hover_frame = frame;
		if (frame != 0)
			view_route_over(view, x, y, modifiers);
	}
	if (frame == 0)
		return 0;

	/* Its input, as the page's would be (the DOM's button numbers are the view's, and so are the buttons held and the clicks in a row). */
	pointer.button = button;
	pointer.buttons = view->buttons_down;
	pointer.clicks = view->clicks;
	pointer.modifiers = view_bind_modifiers(modifiers);
	pointer.delta_x = (double)delta_x;
	pointer.delta_y = (double)delta_y;
	frames = view_front_frames(view->front);
	order = strcmp(type, "mousedown");
	if (order == 0) {
		/* The frames hear where the focus went until now before the press, which may move it. */
		(void)view_focus_settle(view);
	}
	if (contact != 0U) {
		/* A tap's press or release is the frame's mouse events of the finger. */
		what = VIEW_REMOTE_TAP_RELEASE;
		if (order == 0)
			what = VIEW_REMOTE_TAP_PRESS;
		error = view_remotes_touch(view_frames_remotes(frames), frame, what, contact, &pointer);
	} else {
		error = view_remotes_pointer(view_frames_remotes(frames), frame, type, &pointer);
	}
	if (error == ENOENT) {
		view->press_frame = 0;
		return 0;
	}

	/* A press makes the frame the held mouse's too (one the frame could not take is lost, and is not the page's), and what is typed since is the frame's. */
	if (order == 0) {
		view->press_frame = frame;
		view_focus_chosen(view, 1);
	}

	/* Reports that the frame of another agent took the input. */
	return 1;
}

/* Tells the frames of other agents that have the held mouse or the keys that the press is given up. */
static void
view_route_cancel(
	struct browser_view *view)
{
	struct page_pointer pointer;
	struct view_frames *frames;
	uint64_t keys;
	uint64_t mouse;

	/* Only a view of its own threads has frames of other agents. */
	if (view->front == NULL)
		return;

	/* The frame the press went into, and the one that has the keys (Space). */
	mouse = view->press_frame;
	keys = view_focus_settle(view);
	memset(&pointer, 0, sizeof(pointer));
	frames = view_front_frames(view->front);
	if (mouse != 0)
		(void)view_remotes_pointer(view_frames_remotes(frames), mouse, "cancel", &pointer);

	/* The keys' frame too, when another (Space's arming is its). */
	if (keys != 0 && keys != mouse)
		(void)view_remotes_pointer(view_frames_remotes(frames), keys, "cancel", &pointer);
}

/* Tells the frame of another agent the mouse was over (if any) that the mouse left it, at a place of the view. */
static void
view_route_leave(
	struct browser_view *view,
	float x,
	float y)
{
	struct page_pointer pointer;
	struct view_frames *frames;
	uint64_t frame;

	/* No frame has the mouse. */
	frame = view->hover_frame;
	view->hover_frame = 0;
	if (frame == 0 || view->front == NULL)
		return;

	/* The place in its viewport (none when its frame item is gone), with no button held. */
	memset(&pointer, 0, sizeof(pointer));
	(void)view_route_at(view, frame, x, y, &pointer);
	frames = view_front_frames(view->front);
	(void)view_remotes_pointer(view_frames_remotes(frames), frame, "leave", &pointer);
}

/*
 * Tells the page that the mouse went over the iframe of the frame of another
 * agent at a place of the view: the page's pointer crosses to the iframe (out
 * and leave for what it was over, over and enter for the iframe) and moves
 * there once, as a move into the frame does in the page that has it.  The
 * moves inside the frame are the frame's alone; the page's next move
 * outside it crosses back from the iframe.
 */
static void
view_route_over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	int canceled;

	/* No page, or one that cannot be laid out, has nothing to tell. */
	if (view->page == NULL || view_update(view) != 0)
		return;

	/* The page's move at the place, which is over the iframe. */
	view_pointer_at(view, x, y, 0, modifiers, &pointer);
	if (page_pointer_mouse(view->page, PAGE_POINTER_MOVE, &pointer, &canceled) != 0)
		return;
	view_changed(view);
}

/*
 * Resolves the frames of other agents a committed scene shows for one
 * drawing (paint_frames_resolve): each frame item drawn as its frame's
 * latest scene.  A drawing that could not resolve them draws the scene
 * without them.
 */
static void
view_render_frames(
	struct browser_view *view,
	const struct paint_scene *scene,
	struct paint_drawing *drawing)
{
	struct view_frames *frames;
	struct view_remotes *remotes;

	/* The frames' scenes by their numbers. */
	paint_drawing_init(drawing);
	frames = view_front_frames(view->front);
	remotes = NULL;
	if (frames != NULL)
		remotes = view_frames_remotes(frames);
	(void)paint_frames_resolve(scene, view_remotes_scene, remotes, drawing);
}

/*
 * Gives the list and the text system a drawing of the caller's thread reads: the page's own, or, when its list holds
 * pictures (a view transition's), the list resolved into drawing, with the drawing text system for the faces.  The
 * caller releases drawing.
 */
static int
view_open_held(
	struct browser_view *view,
	struct paint_drawing *drawing,
	const struct paint_list **list,
	struct text_system **text)
{
	int changed;
	int error;

	/* The page's own, when its list holds no picture. */
	paint_drawing_init(drawing);
	*list = &view->page->paint;
	*text = &view->page->text;
	error = paint_list_open_held(&view->page->paint, &view->page->text, drawing);
	if (error != 0 || !drawing->resolved)
		return error;

	/* The faces of the page and the pictures (a GPU atlas of other glyphs starts over). */
	error = view_render_text(view, drawing->faces, drawing->adjust, view->page_serial, &changed);
	if (error != 0) {
		paint_drawing_release(drawing);
		return error;
	}
	if (changed && view->gpu_open)
		paint_gpu_forget_glyphs(&view->gpu);

	/* Succeeded: the pictures are drawn in their places. */
	*list = &drawing->list;
	*text = &view->render_text;
	return 0;
}

/*
 * Makes the scene of the page as it is now for the front's committed
 * frame, on the script thread: the page laid out and painted, its display
 * list taken into a new scene when it painted again (else the last one
 * again), held for the caller, and where the page is: the scroll it is
 * drawn at, the scroll and the shift past an end it is made of and the
 * document's height.  Reports 0,
 * ENOENT without a page, or the layout's error.
 */
int
view_commit_scene(
	struct browser_view *view,
	struct paint_scene **scene,
	struct view_place *place)
{
	struct paint_scene *made;
	struct page_roll rolled;
	const struct paint_list *list;
	int error;

	/* No page has nothing to commit. */
	*scene = NULL;
	if (view->page == NULL)
		return ENOENT;

	/* The page as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* A list taken before (the page shown again from the history) is painted again. */
	if (view->scene == NULL || view->scene_generation != view->page->paint_generation) {
		if (view->page->painted && view->page->paint_taken) {
			error = page_paint(view->page);
			if (error != 0)
				return error;
		}
	}

	/* A list painted since the last scene becomes the new one. */
	if (view->scene == NULL || view->scene_generation != view->page->paint_generation) {
		if (!view->page->painted)
			return ENOENT;

		/* The page's list is empty from here on, made into a scene or not, so the next commit paints it again. */
		error = paint_scene_make(&view->page->paint, &view->page->text, &made);
		view->page->paint_taken = 1;
		if (error != 0)
			return error;
		paint_scene_release(view->scene);
		view->scene = made;
		view->scene_generation = view->page->paint_generation;
	}

	/* Checks an existing scene when hidden documents or frames become visible, or when an unrecorded page scrolls. */
	if (view->scene != NULL &&
	    (view->page->paint_skipped_hidden ||
	     view->page->frame_paint_skipped_hidden ||
	     (view->page->window != NULL && !view->page->window->detached && !view->page->window->paint_recorded))) {
		page_paint_timing_record(view->page, &view->scene->list);
	}

	/* Succeeded: the scene, held for the frame, and where the page is. */
	paint_scene_retain(view->scene);
	*scene = view->scene;
	place->scroll_y = view_drawn_scroll(view);
	place->layout_scroll = view->scroll_y;
	place->scroll_held = view->scroll_held;
	place->overscroll = view->overscroll_y;
	place->document_height = view->page->layout.document_height;
	place->user_fixed = !view_user_scrolls(view);
	place->scroll_mark = page_scroll_mark_state(view->page);
	place->page_serial = view->page_serial;

	/* The scroller the drawing may move ahead, where the list holds its content. */
	memset(&place->roll, 0, sizeof(place->roll));
	place->roll_moves = 0;
	page_roll_state(view->page, &rolled);
	place->roll.low = rolled.low;
	place->roll.high = rolled.high;
	place->roll.gesture = rolled.gesture;
	list = &view->scene->list;
	if (list->roll != 0U) {
		place->roll.y = list->pins[list->roll].rolled;
		place->roll.shown_low = list->roll_low;
		place->roll.shown_high = list->roll_high;

		/* Only a list of the tree as it is now, whose content moves with nothing else, is moved. */
		if (list->roll_flags == 0U &&
		    list->pin_flags == 0U &&
		    rolled.turn != 0U &&
		    view->page->layout.roll_count != 0U &&
		    view->page->layout.roll_pins[0].rolled == place->roll.y)
			place->roll_moves = 1;
	}
	return 0;
}

/* Reports what names the page's scroller the drawing may move now, and the program's gesture that moves it. */
void
view_roll_now(
	const struct browser_view *view,
	struct view_roll_key *key,
	uint32_t *gesture)
{
	struct page_roll rolled;

	/* Without a page there is none. */
	memset(key, 0, sizeof(*key));
	*gesture = 0U;
	key->page_serial = view->page_serial;
	key->scale = view->device_scale;
	if (view->page == NULL)
		return;

	/* The page's. */
	page_roll_state(view->page, &rolled);
	key->turn = rolled.turn;
	*gesture = rolled.gesture;
}

/*
 * Makes the scene of an empty page, which a view shows while its first page
 * has not come, in the program's color scheme.  Reports 0 with the scene
 * held for the caller, ENOENT when there is a page, or ENOMEM.
 */
int
view_empty_scene(
	const struct browser_view *view,
	struct paint_scene **scene)
{
	struct paint_list list;
	int error;

	/* A page is shown as it is. */
	*scene = NULL;
	if (view->page != NULL)
		return ENOENT;

	/* The canvas alone, which needs no fonts. */
	paint_list_empty_page(&list, view->dark);
	error = paint_scene_make(&list, NULL, scene);
	if (error != 0)
		return error;

	/* Succeeded: the empty page's scene. */
	return 0;
}

/*
 * Tells, on the script thread, whether the page shown keeps its last
 * picture (1): a view transition of its document has the old state and
 * not the new one yet, so what the update callback changes is not shown
 * before the transition starts.
 */
int
view_picture_held(
	const struct browser_view *view)
{
	/* No page, or none of a transition, shows what it is now. */
	if (view->page == NULL)
		return 0;
	if (!view->page->transition_on)
		return 0;

	/* The tree of the transition is shown once the new state is known. */
	if (view->page->transition.show)
		return 0;
	return 1;
}

/* Whether the page shown holds the view transition of the document shown before it, not revealed yet. */
int
view_picture_carried(
	const struct browser_view *view)
{
	return view->page != NULL && view->page->transition_arrived;
}

/* Tells the page shown that a frame was presented (on the script thread): its animation frames are due now. */
void
view_frame_opportunity(
	struct browser_view *view)
{
	/* No page has no animation frames. */
	if (view->page == NULL)
		return;

	/* The page counts the chance. */
	page_frame_presented(view->page);
}

/* Tells whether an animation frame of the page shown waits for a present (on the script thread). */
int
view_animation_waiting(
	struct browser_view *view)
{
	int waits;

	/* No page has no animation frames. */
	if (view->page == NULL)
		return 0;

	/* The page's timers know, and those of the frames the page holds. */
	waits = bind_frames_waiting(view->page->window);
	if (!waits)
		waits = page_frames_waiting(view->page);
	return waits;
}

/*
 * Runs, on the script thread of a view of its own threads, the microtasks
 * the rendering update left (the layout of a commit resolves the
 * document's fonts' ready promise, outside any task), as a task's end
 * does, and asks for a redraw when they changed the page.  Reports
 * whether they changed it (the round commits it again).
 */
int
view_rendering_checkpoint(
	struct browser_view *view)
{
	void *phase;
	int changed;
	int moved;
	int error;

	/* No page has no jobs. */
	if (view->page == NULL)
		return 0;

	/* The jobs (a stopped script is no error of the page, the console said so). */
	error = page_task_checkpoint(view->page);
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
	if (view->page == NULL)
		return 0;

	/* A URL they gave the page is the view's; a page they left as it was, and where it was, needs nothing more. */
	moved = view_update_location(view);
	changed = page_needs_layout(view->page);
	if (!changed)
		changed = page_needs_paint(view->page);
	if (!changed)
		changed = view->page->scroll_requested;
	if (!changed)
		return moved;

	/* The redraw, and the title they may have set (a phase of its own). */
	phase = view_front_unit_begin(view, 1);
	view_redraw(view);
	view_update_title(view);
	view_front_unit_end(phase);
	return 1;
}

/*
 * Tells, on the script thread of a view of its own threads, after a round,
 * whether the page is at rest for a settle (browser_view_settle): no page
 * is being fetched, no request of the page or of its frames' loads is
 * under way, and either the page's clock reached budget or, before it, no
 * timer of the page is due by budget, no animation frame waits for a
 * present, no image is on its way, no navigation waits and no iframe's
 * thread has work left by budget (a request, news, an animation frame
 * waiting, or a timer due by then), nor a frame of another agent (an entry
 * in its inbox or news, a round under way, a request, or a timer due by
 * then; an entry on its way to the view's agent).
 * The budget counts from the time the page was made, not from the start of
 * its load, where its clock begins.
 * Work under way keeps it from rest up to VIEW_SETTLE_NETWORK_MS past
 * budget.  Reports 0 with *done, and *wait, the most milliseconds before
 * looking again (-1: until news); ENOENT when no page is shown, ETIMEDOUT
 * when work went on past the bound (both done).
 */
int
view_settle_state(
	struct browser_view *view,
	double budget,
	int *done,
	int *wait)
{
	double limit;
	double now;
	double due;
	double left;
	size_t requests;
	uint64_t by_ns;
	int frames_busy;
	int fetching;
	int compiling;
	int busy;
	int images;
	int navigation;
	int waiting;
	int found;
	int webgpu_waiting;

	/* Not yet, until news. */
	*done = 0;
	*wait = -1;

	/* A page being fetched or made; none at all is the load's failure. */
	fetching = view->pending != NULL || view->finishing != NULL || view->parsing != NULL || view->prefetch_waiting != 0;
	if (view->page == NULL) {
		if (fetching)
			return 0;
		*done = 1;
		return ENOENT;
	}

	/* The page's clock, what it reads at budget, and the work under way. */
	limit = budget + view->page->made_now;
	now = view_since(view->page_epoch);
	busy = fetching || view->page->frame_loads.count != 0;
	requests = 0;
	if (view->loader != NULL)
		requests = page_net_pending(view->loader);
	if (requests != 0 || page_fonts_decoding(view->page) || page_images_decoding(view->page) || page_scripts_preparing(view->page))
		busy = 1;

	/* A module compiling for a script is work under way too. */
	compiling = bind_wasm_busy(view->page);
	if (compiling)
		busy = 1;

	/* A promise of WebGPU waits for the GPU's answer. */
	webgpu_waiting = bind_webgpu_busy(view->page);
	if (webgpu_waiting)
		busy = 1;

	/* Past the bound, work under way did not end. */
	if (now >= limit + VIEW_SETTLE_NETWORK_MS) {
		*done = 1;
		if (busy)
			return ETIMEDOUT;
		return 0;
	}

	/* At budget the timers have run; only work under way is waited for. */
	if (now >= limit) {
		if (!busy) {
			*done = 1;
			return 0;
		}

		/* Waits only for the work under way, and then a little more. */
		left = limit + VIEW_SETTLE_NETWORK_MS - now;
		*wait = (int)left + 1;
		return 0;
	}

	/* Before it: looked at again at budget at the latest. */
	left = limit - now;
	*wait = (int)left + 1;
	if (busy)
		return 0;

	/* Images on their way, a navigation, and work left to the iframes' threads and to the frames of other agents keep the page going. */
	images = page_images_waiting(view->page);
	if (images || view->page->load_pending)
		return 0;
	navigation = bind_navigation_pending(view->page->window);
	if (navigation)
		return 0;
	waiting = bind_frames_waiting(view->page->window);
	if (waiting)
		return 0;
	frames_busy = 0;
	if (view->front != NULL) {
		frames_busy = view_frames_busy(view_front_frames(view->front), limit);
		if (!frames_busy) {
			by_ns = (view->page_epoch + (uint64_t)limit) * 1000000U;
			frames_busy = view_remotes_working(view_frames_remotes(view_front_frames(view->front)), by_ns);
		}
	}
	if (frames_busy)
		return 0;

	/* A timer due by budget runs first. */
	found = page_next_timer(view->page, &due);
	if (found && due <= limit)
		return 0;

	/* Succeeded: at rest. */
	*done = 1;
	return 0;
}

/*
 * Finds the image shown at a place of the view (a picture
 * dragged out of the browser): a copy of its pixels, premultiplied
 * 0xAARRGGBB words (the decoder's are straight), and the absolute URL of
 * its source.  browser_view_image_release frees them.  Returns 0, ENOENT
 * when no image is there, or ENOMEM.
 */
int
browser_view_image_at(
	struct browser_view *view,
	float x,
	float y,
	struct browser_image *image)
{
	const struct img_bitmap *bitmap;
	struct page_pointer pointer;
	struct wb_buffer source;
	int error;
	int windowed;

	/* A view of its own threads answers browser_view_request_image instead. */
	windowed = view_front_window(view);
	if (windowed) {
		return ENOTSUP;
	}

	/* Nothing yet, and a page. */
	memset(image, 0, sizeof(*image));
	if (view->page == NULL)
		return ENOENT;

	/* The image at the place in the document, and its source. */
	view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, 0U, &pointer);
	wb_buffer_init(&source);
	error = page_image_at(view->page, pointer.x, pointer.y, &bitmap, &source);
	if (error != 0) {
		wb_buffer_release(&source);
		return error;
	}

	/* The copy of its pixels and of the URL. */
	error = view_image_copy(bitmap, &source, image);
	wb_buffer_release(&source);
	if (error != 0)
		return error;

	/* Succeeded: the image. */
	return 0;
}

/*
 * Frees what browser_view_image_at gave.
 */
void
browser_view_image_release(
	struct browser_image *image)
{
	/* The pixels and the URL. */
	free(image->pixels);
	free(image->url);
	memset(image, 0, sizeof(*image));
}

/*
 * Reports the number of the state a view of its own threads published
 * last (0 before the first, and for a view of the caller's thread).
 */
uint64_t
browser_view_snapshot_serial(
	const struct browser_view *view)
{
	const struct view_snapshot *shown;

	/* A view of the caller's thread publishes nothing. */
	if (view->front == NULL)
		return 0;

	/* The state the program's getters read. */
	shown = view_front_snapshot(view);
	return shown->serial;
}

/*
 * Draws the latest picture of the page shown: the one a view of its own
 * threads made last (from any thread), or the page as it is now in a view
 * of the caller's (browser_view_draw_pixels).
 */
int
browser_view_render_pixels(
	struct browser_view *view,
	uint32_t *pixels,
	unsigned width,
	unsigned height,
	size_t stride)
{
	int error;

	/* Refuses an output whose rows overlap or wrap the address space. */
	error = view_pixels(pixels, width, height, stride);
	if (error != 0)
		return error;

	/* A view of the caller's thread draws now. */
	if (view->front == NULL) {
		error = browser_view_draw_pixels(view, pixels, width, height, stride);
		if (error != 0)
			return error;

		/* Succeeded: the pixels hold the page. */
		return 0;
	}

	/* The frame a view of its own threads committed last, drawn by the caller's thread (the drawing thread). */
	wb_mutex_lock(&view->render_lock);

	error = view_render_cpu(view, pixels, width, height, stride);
	if (error != 0)
		view_front_drawing(view, NULL, 0, 0, 0, 0);

	wb_mutex_unlock(&view->render_lock);
	if (error != 0)
		return error;

	/* Succeeded: the pixels hold the latest picture. */
	return 0;
}

/*
 * Reports whether a task of the page's scripts runs now, from any thread:
 * 1 with its number and how long it has run in a view of its own threads,
 * else 0 (and 0 always in a view of the caller's, whose tasks run in the
 * program's calls).
 */
int
browser_view_script_busy(
	const struct browser_view *view,
	uint32_t *task,
	uint32_t *milliseconds)
{
	int busy;

	/* Nothing runs on threads of a view of the caller's thread. */
	*task = 0U;
	*milliseconds = 0U;
	if (view->front == NULL)
		return 0;

	/* The longest task of the view's agents. */
	busy = view_front_script_busy(view, task, milliseconds);
	return busy;
}

/*
 * Reports whether an input of the person (a click or touch, a key, a
 * wheel turn or a scroll, a text) waits for the page's script thread, from
 * any thread: 1 with how long the oldest has waited, in milliseconds, or
 * 0 (and 0 in *milliseconds) when none waits, and always in a view of the
 * caller's thread.
 */
int
browser_view_input_waiting(
	const struct browser_view *view,
	uint32_t *milliseconds)
{
	int waiting;

	/* Nothing waits in a view of the caller's own thread. */
	*milliseconds = 0U;
	if (view->front == NULL)
		return 0;

	/* The oldest input of the view's mailbox. */
	waiting = view_front_input_waiting(view, milliseconds);
	return waiting;
}

/*
 * Ends the running task of the page's scripts of a number, from the
 * program's thread; the page stays.  Reports 0, ESRCH when that task does
 * not run any more, or ENOTSUP in a view of the caller's thread.
 */
int
browser_view_stop_script(
	struct browser_view *view,
	uint32_t task)
{
	int error;

	/* A view of the caller's thread runs its tasks in the program's own calls. */
	if (view->front == NULL)
		return ENOTSUP;

	/* The front asks the agent. */
	error = view_front_stop_script(view, task);
	return error;
}

/*
 * Asks for the image at a place of the view: a view of its own threads
 * queues the request and answers with the image callback later; a view of
 * the caller's thread answers before this returns.
 */
int
browser_view_request_image(
	struct browser_view *view,
	float x,
	float y)
{
	struct browser_image image;
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues the request. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_request_image(view, x, y);
		return error;
	}

	/* The image now, lent to the callback. */
	memset(&image, 0, sizeof(image));
	error = browser_view_image_at(view, x, y, &image);
	if (view->callbacks.image != NULL) {
		if (error == 0)
			view->callbacks.image(view->callbacks.context, view, 0, &image);
		else
			view->callbacks.image(view->callbacks.context, view, error, NULL);
	}

	/* What the program left of the image goes. */
	if (error == 0)
		browser_view_image_release(&image);

	/* Succeeded: the callback has the answer. */
	return 0;
}

/*
 * Commits text for the text input's session the program saw: text for a
 * session that has ended (the focus moved) is dropped.
 */
int
browser_view_commit_text_in(
	struct browser_view *view,
	uint64_t session,
	const char *text,
	uint32_t delete_before,
	uint32_t delete_after)
{
	uint64_t current;
	int windowed;
	int error;

	/* A view of its own threads checks the session on its own thread, where the focus is. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_commit_text(view, 1, session, text, delete_before, delete_after);
		return error;
	}

	/* Text for another session is dropped. */
	current = browser_view_text_session(view);
	if (current != session)
		return 0;

	/* The text, committed. */
	error = browser_view_commit_text(view, text, delete_before, delete_after);
	if (error != 0)
		return error;

	/* Succeeded: the text is in the field. */
	return 0;
}

/* Gives a view made on its script thread the front it runs under (before the program has it). */
void
view_attach_front(
	struct browser_view *view,
	struct view_front *front)
{
	/* The front, set once. */
	view->front = front;

	/* A view of its own threads can show a video in a layer below its frame; without the board it shows none. */
	(void)view_video_create(&view->video);
}

/* Reports a view's board of video layers (NULL for a view of the caller's thread). */
struct view_video *
view_video_of(
	const struct browser_view *view)
{
	/* The board made with the front. */
	return view->video;
}

/* Reports the front a view runs under (NULL for a view of the caller's thread). */
struct view_front *
view_front_of(
	const struct browser_view *view)
{
	/* The front set at the creation. */
	return view->front;
}

/*
 * Reports the instance a view belongs to.
 */
struct browser_instance *
view_instance_of(
	const struct browser_view *view)
{
	/* The instance given at creation, or the process's default instance. */
	return view->instance;
}

/*
 * Reports to the window registry when a published page disappeared before
 * being shown.
 *
 * A page still being parsed or waiting for style sheets stays published; any
 * other address is gone, so the registry drops its queued posts and either
 * resumes delivery to the previous shown page or reverts LIVE to OPENING.
 */
void
view_opener_settle(
	struct browser_view *view)
{
	struct view_frames *frames;
	int page_left;

	/* Only own-thread views join the registry. */
	if (view->front == NULL)
		return;

	/* Nothing published is waiting to be shown. */
	if (view->opener_page == NULL)
		return;

	/* The published page is still parsing or waiting for sheets (pointer compared only). */
	if (view->opener_page == view->parsing || view->opener_page == view->finishing)
		return;

	/* So may one be that waits for what the load it started brings. */
	if (view->opener_page == view->aside.page)
		return;

	/* Clears the remembered address and notifies the registry. */
	view->opener_page = NULL;
	page_left = 0;
	if (view->page != NULL)
		page_left = 1;
	frames = view_front_frames(view->front);
	opener_lost(view->instance->openers, frames, page_left);
}

/*
 * Gives the window registry to a window that may use it: the top-level window
 * of the page the view shows, or of the published page that runs its first
 * scripts (inside the call that loads it, being parsed or finishing its style
 * sheets).  A frame's window, a
 * window gone and a view outside the registry are given none.
 */
struct view_openers *
view_openers_for(
	struct browser_view *view,
	const struct bind_window *window)
{
	struct page *published;

	/* Only the views of their own threads are in the registry, and only a live top-level window speaks for its view. */
	if (view == NULL || view->front == NULL || view->opener_off)
		return NULL;
	if (window->detached || window->document == NULL || window->frame != NULL)
		return NULL;

	/* The window of the page shown. */
	if (view->page != NULL && view->page->window == window)
		return view->instance->openers;

	/* Else that of the published page whose first scripts run (the pointer is compared before the page is read). */
	published = view->opener_page;
	if (published == NULL)
		return NULL;
	if (published != view->opener_running && published != view->parsing && published != view->finishing)
		return NULL;
	if (published->window != window)
		return NULL;

	/* Succeeded: the published page's window. */
	return view->instance->openers;
}

/*
 * Tells the registry, before a message from window is sent, where the document
 * shown is now, when window is its window: a script that changed the address
 * (pushState) is then seen at the new one by whoever takes the message.
 */
void
view_opener_place_sent(
	struct browser_view *view,
	const struct bind_window *window)
{
	/* Only the page shown has a place in the registry: a published page is placed when it is shown. */
	if (view->page == NULL || view->page->window != window)
		return;
	view_opener_place(view);
}

/*
 * Delivers what the windows of other views queued for the view's window, each
 * as a task of the page shown, for at most 8 ms or 64 of them a round; the
 * rest is for the next round, which the view asks for itself.  Nothing is taken
 * while no page with a window is shown, or while the registry holds delivery
 * for a page to come.  A window asked to close is told to the program once
 * what was queued before the asking has been taken.
 */
void
view_opener_deliver(
	struct browser_view *view)
{
	struct view_frames *frames;
	struct opener_parcel parcel;
	int64_t limit;
	int64_t now;
	unsigned count;
	int taken;
	int full;
	int asked;

	/* Only own-thread views join the registry. */
	if (view->front == NULL)
		return;
	frames = view_front_frames(view->front);

	/* One at a time, the page looked up again for each, as the one before may have changed it. */
	full = 0;
	limit = wb_stats_now_us() + 8000;
	for (count = 0; count < 64U && !full; count++) {
		if (view->page == NULL || view->page->window == NULL)
			break;

		/* The next one, if any can be taken now. */
		taken = opener_take(view->instance->openers, frames, &parcel);
		if (!taken)
			break;

		/* Run, and let go. */
		view_remotes_opener(frames, view->page, &parcel);
		if (parcel.release != NULL)
			parcel.release(parcel.payload);

		/* The round's time or number is used up. */
		now = wb_stats_now_us();
		if (now >= limit || count + 1U >= 64U)
			full = 1;
	}

	/* The bridges of message ports whose end here closed end. */
	view_remotes_bridges_round(frames);

	/* What is left does not ring again: the view wakes itself for it. */
	if (full) {
		view_frames_ring(frames, NULL);
		return;
	}

	/* A window asked to close, once nothing queued before the asking is left to take. */
	asked = opener_close_asked(view->instance->openers, frames);
	if (asked)
		view_ask_close(view);
}

/*
 * Notes that the view was made for a page that reaches it by its number: it
 * begins with about:blank, which gives its place to the next document.
 */
void
view_opened(
	struct browser_view *view)
{
	view->blank_begin = 1;
}

/*
 * Asks the program to close the view's window (the close_window callback),
 * on the thread that runs the view's scripts.  The program closes it later,
 * not inside the callback; one without the callback closes no window.
 */
void
view_ask_close(
	struct browser_view *view)
{
	/* A program that closes no window. */
	if (view->callbacks.close_window == NULL)
		return;

	/* The program's part. */
	view->callbacks.close_window(view->callbacks.context, view);
}

/*
 * Takes the requests kept alive a thread that is over left behind (a
 * worker's, a frame's) onto the view's loader's own client, whose dispatch
 * sends their next hops from now on.
 */
void
view_take_left(
	struct browser_view *view,
	struct script_left *left)
{
	/* Nothing left, or no loader that carried them. */
	if (left->first == NULL || view->loader == NULL)
		return;

	/* Onto the view's list, then told of any that ended already. */
	page_script_left_move(left, &view->left, net_loader_own_client(view->loader));
	net_loader_ring(view->loader);
}

/* Reports a view's loader (NULL when it reads every page at once); it lives as long as the view. */
struct net_loader *
view_loader(
	const struct browser_view *view)
{
	/* The loader made with the view. */
	return view->loader;
}

/*
 * Fills the answers of a published state: the page's to the fingers that went
 * down, whether it has a touch-action, and the view's to the program's scroll
 * gestures (the rest of the state is not touched).
 */
void
view_fill_answers(
	const struct browser_view *view,
	struct view_snapshot *snapshot)
{
	memcpy(snapshot->touch_answers, view->touch_answers, sizeof(snapshot->touch_answers));
	snapshot->touch_answer_next = view->touch_answer_next;
	snapshot->touch_actions_used = 0;
	if (view->page != NULL)
		snapshot->touch_actions_used = view->page->touch_actions_used;
	memcpy(snapshot->scroll_answers, view->scroll_answers, sizeof(snapshot->scroll_answers));
	snapshot->scroll_answer_next = view->scroll_answer_next;
}

/*
 * Fills the state a view of its own threads publishes, on its script
 * thread (the strings are the state's own), but the document's height and
 * the scroll's range, which need the page laid out (the caller fills them).
 * Reports 0 or ENOMEM.
 */
int
view_fill_snapshot(
	struct browser_view *view,
	struct view_snapshot *snapshot)
{
	const char *title;

	/* The page's location and title. */
	memset(snapshot, 0, sizeof(*snapshot));
	if (view->path != NULL) {
		snapshot->url = strdup(view->path);
		if (snapshot->url == NULL)
			return ENOMEM;
	}

	/* Copies the page's title. */
	title = browser_view_title(view);
	if (title != NULL) {
		snapshot->title = strdup(title);
		if (snapshot->title == NULL)
			return ENOMEM;
	}

	/* The history, the load, the scroll and the document. */
	snapshot->history_index = view->history_index;
	snapshot->history_count = view->history_count;
	snapshot->stopped = view->stopped_path != NULL;
	snapshot->visits = view->visits;
	view_history_reach(view, &snapshot->reach);
	snapshot->resubmits = 0;
	if (view->callbacks.resubmit != NULL && view->history_index < view->history_count && view->history_post[view->history_index].post != NULL)
		snapshot->resubmits = 1;
	snapshot->progress = browser_view_load_progress(view);
	snapshot->scroll_y = browser_view_scroll_y(view);
	snapshot->scroll_held = view->scroll_held;
	snapshot->width = view->width;
	snapshot->height = view->height;
	snapshot->scale = view->device_scale;

	/* The page's answers to the fingers that went down, whether it has a touch-action, and the view's answers to the program's scroll gestures. */
	view_fill_answers(view, snapshot);

	/* What the text input is told of a frame of another agent that has the page's focus, as it is now. */
	if (view->front != NULL)
		view_remotes_text(view_frames_remotes(view_front_frames(view->front)), view->page);

	/* The text input: its session, its caret, and the value around the caret. */
	snapshot->text_session = browser_view_text_session(view);
	snapshot->has_target = browser_view_text_target(view, snapshot->caret);
	snapshot->context_text = malloc(VIEW_SNAPSHOT_TEXT_MAX);
	if (snapshot->context_text == NULL)
		return ENOMEM;
	snapshot->has_context = browser_view_text_context(view, snapshot->context_text, VIEW_SNAPSHOT_TEXT_MAX, &snapshot->cursor,
	    &snapshot->purpose, &snapshot->hints);
	if (!snapshot->has_context)
		snapshot->context_text[0] = '\0';

	/* Succeeded: the state is whole. */
	return 0;
}

/*
 * Tells which Vulkan call (or step) failed last in a drawing, and what it
 * returned (in a view of its own threads, a drawing of the drawing
 * thread's, which calls this).
 */
void
browser_view_gpu_failure(
	const struct browser_view *view,
	struct browser_gpu_failure *failure)
{
	/* The one kept. */
	*failure = view->failure;
}

/*
 * Makes an offscreen image of the engine's own, width by height, on a
 * device of its own; a failure is EIO with the Vulkan call in *failure.
 */
int
browser_offscreen_create(
	unsigned width,
	unsigned height,
	struct browser_offscreen **offscreen,
	struct browser_gpu_failure *failure)
{
	struct browser_offscreen *made;
	VkResult result;
	int error;

	/* Refuses missing result slots without dereferencing them. */
	if (offscreen == NULL || failure == NULL)
		return EINVAL;

	/* A refused creation leaves no owned image and no stale Vulkan error. */
	*offscreen = NULL;
	failure->operation = NULL;
	failure->result = VK_SUCCESS;

	/* Rejects empty images before the driver can receive invalid dimensions. */
	error = view_dimensions(width, height);
	if (error != 0)
		return error;

	/* Allocates the holder of the device and image. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The device and the image. */
	result = paint_offscreen_open(&made->offscreen, (uint32_t)width, (uint32_t)height);
	if (result != VK_SUCCESS) {
		failure->operation = made->offscreen.operation;
		failure->result = result;
		paint_offscreen_close(&made->offscreen);
		free(made);
		return EIO;
	}

	/* Succeeded: a view can draw into it. */
	*offscreen = made;
	return 0;
}

/* Gives the GPU and the target a view draws into the offscreen image with (left ready to be read back). */
void
browser_offscreen_target(
	const struct browser_offscreen *offscreen,
	struct browser_gpu *gpu,
	struct browser_target *target)
{
	/* The device. */
	gpu->instance = offscreen->offscreen.instance;
	gpu->physical = offscreen->offscreen.physical;
	gpu->device = offscreen->offscreen.device;
	gpu->queue_family = offscreen->offscreen.family;
	gpu->flags = 0U;
	if (offscreen->offscreen.shared_images)
		gpu->flags |= BROWSER_GPU_SHARED_IMAGES;

	/* The image, left as the copy that reads it back needs. */
	target->image = offscreen->offscreen.image;
	target->view = offscreen->offscreen.view;
	target->format = offscreen->offscreen.format;
	target->new_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	target->width = offscreen->offscreen.extent.width;
	target->height = offscreen->offscreen.extent.height;
	target->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	target->offset_y = 0U;
}

/*
 * Reads the offscreen image, drawn by a view, into 0xAARRGGBB pixels whose rows are stride bytes apart.
 */
int
browser_offscreen_read(
	struct browser_offscreen *offscreen,
	uint32_t *pixels,
	size_t stride,
	struct browser_gpu_failure *failure)
{
	VkResult result;
	int error;

	/* Refuses missing objects and result storage before accessing their fields. */
	if (offscreen == NULL || failure == NULL)
		return EINVAL;

	/* Starts this read without a stale driver failure from an earlier operation. */
	failure->operation = NULL;
	failure->result = VK_SUCCESS;

	/* Refuses an output span that cannot hold the complete image. */
	error = view_pixels(pixels, offscreen->offscreen.extent.width, offscreen->offscreen.extent.height, stride);
	if (error != 0)
		return error;

	/* The copy out of the image. */
	failure->operation = NULL;
	failure->result = VK_SUCCESS;
	result = paint_offscreen_read(&offscreen->offscreen, pixels, stride);
	if (result != VK_SUCCESS) {
		failure->operation = offscreen->offscreen.operation;
		failure->result = result;
		return EIO;
	}

	/* Succeeded: the pixels hold the picture. */
	return 0;
}

/* Ends an offscreen image and its device (no view may draw with it any more). */
void
browser_offscreen_destroy(
	struct browser_offscreen *offscreen)
{
	/* No offscreen image. */
	if (offscreen == NULL)
		return;

	/* The image, the device, the instance, then the holder. */
	paint_offscreen_close(&offscreen->offscreen);
	free(offscreen);
}

/*
 * Frees memory the engine handed to the program (a dump's text) with the
 * engine's own allocator.
 */
void
browser_free(
	void *memory)
{
	/* The C library of the engine's own. */
	free(memory);
}

/* Trusts the CA certificates of a PEM file for https, besides the system's roots, in every view. */
int
browser_add_ca_file(
	const char *path)
{
	int error;

	/* The TLS layer's list. */
	error = net_tls_add_ca_file(path);
	if (error != 0)
		return error;

	/* Succeeded: the file's authorities are trusted. */
	return 0;
}

/* The monotonic clock in milliseconds. */
static uint64_t
view_clock(void)
{
	uint64_t now;

	/* The clock. */
	now = wb_os_monotonic_ns();

	/* In milliseconds. */
	return now / 1000000U;
}

/* The milliseconds since a reading of view_clock, to a tenth of a millisecond (a page's time). */
static double
view_since(
	uint64_t epoch)
{
	uint64_t now;

	/* The clock, in tenths of a millisecond. */
	now = wb_os_monotonic_ns() / 100000U;

	/* A moment not reached yet is now. */
	if (now <= epoch * 10U)
		return 0.0;
	return (double)(now - epoch * 10U) / 10.0;
}

/*
 * Makes the page of a location the one shown, as a new step of the history
 * or one already in it: a file or data: page at once, an http or https
 * page as the view fetches (the first at once, or every one at once, or
 * every one without blocking).  Returns 0, or an errno value when the page
 * could not be opened (the page shown stays).
 */
static int
view_navigate(
    struct browser_view *view,
    const char *path,
    int step,
    size_t history_index,
    const char *referrer,
    int policy,
    const char *initiator,
    const struct bind_post *post)
{
	struct page *page;
	int background;
	int remote;
	int error;

	/* The document after the blank page a view begins with takes its place. */
	view_blank_step(view, &step, &history_index);

	/* A navigation begins: its marks start over. */
	view_stats_navigation(&view->stats);

	/* Whether a script sends the page away, for the step the page is left at (the last navigation started says it). */
	view->leaving_scripted = view->navigation_scripted;
	view->leaving_program = view->navigation_program;

	/* What posts is always a request of its own: never read at once, nor asked for with a GET in its place. */
	if (post != NULL) {
		remote = page_net_is_remote(path);
		if (!remote || view->loader == NULL) {
			view_failed(view, path, ENOTSUP, "");
			return ENOTSUP;
		}
		error = view_start_request(view, path, step, history_index, referrer, policy, initiator, "POST", post->content_type, post->body, post->length);
		if (error != 0)
			return error;

		/* Succeeded: the destination is pending and the current page remains shown. */
		return 0;
	}

	/* Whether an http or https page is fetched without blocking: never without a loader, the first one only when asked. */
	remote = page_net_is_remote(path);
	background = 0;
	if (remote && view->loader != NULL) {
		if (view->page != NULL || view->fetch == BROWSER_FETCH_BACKGROUND)
			background = 1;
	}

	/* Such a page is fetched; the page shown stays until it arrives. */
	if (background) {
		error = view_start_load(view, path, step, history_index, referrer, policy, initiator);
		if (error != 0)
			return error;

		/* Succeeded: the destination is pending and the current page remains shown. */
		return 0;
	}

	/* Any other page is read at once, and shown. */
	view_stop_load(view, 0);
	error = view_open_page(view, path, step, history_index, initiator, &page);
	if (error != 0)
		return error;
	error = view_show_page(view, page, path, step, history_index);
	if (error != 0) {
		view_failed(view, path, error, "");
		return error;
	}

	/* Succeeded: the page is the one shown. */
	return 0;
}

/*
 * Makes an empty page: its heap scanning the stack up to the view's frame,
 * the view's size for its scripts, its console through the view, its
 * clock starting when its load was asked for (began_us of wb_stats_now_us;
 * 0: now), and the loader for its images.
 */
static int
view_make_page(
	struct browser_view *view,
	int64_t began_us,
	struct page **page)
{
	const struct bind_worker_calls *calls;
	struct view_workers *workers;
	struct page *made;
	int follow;
	int error;

	/* The page, whose tasks are the view's agent's in a view of its own threads. */
	*page = NULL;
	error = page_create(&made, view->stack_base);
	if (error != 0)
		return error;
	if (view->front != NULL)
		vm_heap_set_agent(made->heap, view_front_agent(view->front));

	/* Only a view of its own threads has workers: elsewhere the window has no Worker. */
	workers = NULL;
	if (view->front != NULL)
		workers = view_remotes_workers(view_frames_remotes(view_front_frames(view->front)));
	calls = NULL;
	if (workers != NULL)
		calls = &view_worker_window_calls;
	error = bind_window_set_worker(made->window, calls, workers);
	if (error != 0) {
		page_destroy(made);
		return error;
	}
	made->view_top = 1;

	/* A view that is not seen makes its pages hidden from their first script. */
	if (view->hidden)
		page_start_hidden(made);

	/* In a view of its own threads its animation frames wait for the drawing thread's presents, and its iframes run on threads of their own. */
	if (view->front != NULL) {
		page_set_frames_presented(made, 1);
		page_set_images_defer(made, 1);
		follow = view_paint_follow_asked();
		if (follow)
			page_set_paint_follow(made, 1);
		page_set_yield(made, view_page_yield, view);
		page_set_frame_calls(made, view_frames_calls(), view_front_frames(view->front));
	}

	/* Its scripts see the view's size and its fonts, write their console through the view, and count time from now. */
	page_set_device_scale(made, view->device_scale);
	page_set_viewport(made, (int)view->width, (int)view->height);
	page_set_color_scheme(made, view->dark);
	page_set_window_fullscreen(made, view->window_fullscreen);
	page_set_screen(made, (int)view->screen_width, (int)view->screen_height);
	page_set_fonts(made, &view->fonts);
	page_set_font_companions(made, &view->companions);
	page_set_console(made, view_console, view);
	page_set_script_time(made, view_script_time, view);
	page_set_authenticator(made, &view_authenticator_calls, view);
	if (view->callbacks.choose_file != NULL)
		page_set_file_chooser(made, &view_file_calls, view);
	page_set_clipboard(made, &view_clipboard_host, view);
	if (view->callbacks.drag_text != NULL || view->callbacks.drag_start != NULL)
		page_set_drag_start(made, view_drag_start, view->callbacks.drag_start != NULL, view);
	page_set_window_opener(made, view->callbacks.open_window != NULL);
	page_set_program_fullscreen(made, view->callbacks.fullscreen != NULL);

	/* A view opened for a page's request: its documents are born in the sandbox the request left. */
	page_sandbox_add(made, view->open_sandbox);
	view->open_epoch = view_clock();
	if (began_us != 0)
		view->open_epoch = (uint64_t)(began_us / 1000);

	/* Its scripts' time counts from here. */
	page_advance_time(made, view_since(view->open_epoch));
	made->made_now = made->now;

	/* A view of the caller's thread that waits in each load (a headless one) reads its clock by steps, as a settle does, so that its pages run alike on every run. */
	if (view->fetch == BROWSER_FETCH_AT_ONCE && view->front == NULL)
		bind_window_follow_page_clock(made->window);

	/* Its pagereveal waits until the view shows it. */
	bind_window_reveal_hold(made->window);

	/* Its http and https images come through the loader (without one, they are read at once), with the instance's cookies and storage and the view's sessionStorage. */
	page_set_loader(made, view->loader);
	page_set_script_left(made, &view->left);
	page_set_instance(made, view->instance);
	page_set_session_areas(made, &view->session_areas);

	/* It begins with the focus of the view's program as the view has it, which is no change its scripts hear of. */
	made->window_focused = view->has_focus;

	/* Its videos may be shown in the layers of the view's board. */
	page_set_video(made, view->video, 1);

	/* Its canvases record their drawing while the view's GPU draws them. */
	page_set_canvas_record(made, &view->canvas_edge);

	/* Succeeded: the page is empty. */
	*page = made;
	return 0;
}

/*
 * Tells whether a view with a window is to keep the display list over the
 * scrolls that only move the boxes staying with the viewport: it is, unless
 * BROWSER_PAINT_FOLLOW=off (read once) asks for a painting at each of them.
 */
static int
view_paint_follow_asked(
	void)
{
	static int asked = -1;
	const char *value;
	int made;

	/* Read once (a race writes the same value). */
	made = portable_atomic_load(&asked, PORTABLE_RELAXED);
	if (made >= 0)
		return made;
	made = 1;
	value = getenv("BROWSER_PAINT_FOLLOW");
	if (value != NULL && strcmp(value, "off") == 0)
		made = 0;
	portable_atomic_store(&asked, made, PORTABLE_RELAXED);
	return made;
}

/*
 * Makes the page of a worker's window on its thread, in its heap: the view's
 * fonts, console, loader and instance, and nothing that draws (its size is
 * one pixel, and it has no storage of a tab, videos or canvases to record).
 */
int
view_make_worker_page(
	struct browser_view *view,
	const void *stack_base,
	struct page_heap *shared,
	struct page **page)
{
	struct page *made;
	int error;

	/* The page. */
	*page = NULL;
	error = page_create_in(&made, stack_base, shared);
	if (error != 0)
		return error;

	/* Its global has no document of its own to show. */
	page_set_nested(made);
	page_set_device_scale(made, 1.0);
	page_set_viewport(made, 1, 1);
	view_share_page(view, made);

	/* Succeeded: the page is empty. */
	*page = made;
	return 0;
}

/* Gives a page of another thread of the view's what it sees of the view: its fonts, console, script times, loader and instance. */
static void
view_share_page(
	struct browser_view *view,
	struct page *page)
{
	/* The same for every page of the view's. */
	page_set_fonts(page, &view->fonts);
	page_set_font_companions(page, &view->companions);
	page_set_console(page, view_console, view);
	page_set_script_time(page, view_script_time, view);
	page_set_loader(page, view->loader);
	page_set_instance(page, view->instance);
}

/*
 * Makes the page of a frame of another agent on its thread: in the heap
 * shared with the frames of its agent (no frame calls: its iframes keep its
 * agent and its thread),
 * the size its parent lays it out at, the view's fonts, its console
 * through the view, the view's loader (its requests go through the
 * calling thread's client), instance and board of videos.
 */
int
view_make_remote_page(
	struct browser_view *view,
	const void *stack_base,
	int width,
	int height,
	float zoom,
	int dark,
	int screen_width,
	int screen_height,
	struct page_heap *shared,
	struct page **page)
{
	struct page *made;
	int error;

	/* The page. */
	*page = NULL;
	error = page_create_in(&made, stack_base, shared);
	if (error != 0)
		return error;

	/* A frame's document has no autofocus of its own. */
	page_set_nested(made);

	/* Its scripts see its size, its parent's color scheme and the view's fonts, write their console through the view. */
	page_set_device_scale(made, (double)zoom);
	page_set_viewport(made, width, height);
	page_set_color_scheme(made, dark);
	page_set_screen(made, screen_width, screen_height);
	view_share_page(view, made);
	page_set_session_areas(made, &view->session_areas);
	page_set_window_opener(made, view->callbacks.open_window != NULL);
	page_set_program_fullscreen(made, view->callbacks.fullscreen != NULL);

	/* Its videos' pictures are taken by the view's presenter and drawn by the view's drawing, not by its thread; no layer shows them. */
	page_set_video(made, view->video, 0);

	/* Its canvases record their drawing while the view's GPU draws them. */
	page_set_canvas_record(made, &view->canvas_edge);

	/* Succeeded: the page is empty. */
	*page = made;
	return 0;
}

/*
 * Makes a page and reads into it a location that joins the history at history_index by step; a failure goes to the
 * load callback.
 */
static int
view_open_page(
	struct browser_view *view,
	const char *path,
	int step,
	size_t history_index,
	const char *initiator,
	struct page **page)
{
	struct page *loaded;
	char *plain;
	int parted;
	int remote;
	int error;

	/* The page, and the location the history compares it by, which has no fragment directive. */
	*page = NULL;
	plain = NULL;
	error = view_url_plain(path, &plain);
	if (error == 0)
		error = view_make_page(view, 0, &loaded);
	if (error != 0) {
		view_failed(view, path, error, "");
		free(plain);
		return error;
	}

	/* How the load was started, for the directive of the document it brings. */
	view_note_text_arrival(view, step, initiator, &loaded->text_arrival);

	/* On a reload the place of the page shown, then the entries around the document in the history, for its scripts. */
	/* This way gives before the load, so the origin an http or https redirect ends at is not known yet. */
	remote = page_net_is_remote(path);
	view_restore_give(view, loaded, view->navigation_reload, plain, step, history_index, !remote, view->navigation_entry);
	view_history_give(view, loaded, step, history_index);
	free(plain);

	/* The location: an object URL is the page shown's to read, or the Blob the view was opened at; else it is fetched. */
	loaded->navigation_type = view_navigation_type(step, view->navigation_revalidate);

	/* A page read at once shows no headers, so a web page read so counts as one a redirect with a policy led to. */
	view_opener_origin(path, &loaded->opener);
	if (remote) {
		loaded->opener.redirected = 1;
		loaded->opener.hop_policy = 1;
	}

	parted = view_opener_publish(view, loaded, path);
	view_name_give(view, loaded, step, history_index, path, parted);
	view->blob_downloaded = 0;
	view->opener_running = loaded;
	if (strncmp(path, "blob:", 5U) == 0 && ((view->page != NULL && view->page->window != NULL) || view->opened_blob != NULL))
		error = view_load_blob(view, loaded, path, step);
	else
		error = page_load_location(loaded, path);
	view->opener_running = NULL;
	if (error != 0) {
		/* A load that became a download is no failure. */
		if (view->blob_downloaded)
			view_tell_load(view, BROWSER_LOAD_DOWNLOADED, path, 0, "");
		else if (!view->blob_downloaded)
			view_failed(view, path, error, page_failure_reason(loaded));
		page_destroy(loaded);
		return error;
	}

	/* Succeeded: the page is loaded. */
	*page = loaded;
	return 0;
}

/*
 * Loads a page from the Blob an object URL names: made by the page shown or by a frame of its origin, or the Blob the
 * view was opened at.  The document has no headers of its own.  One of the page shown is in its sandbox and under the
 * policies the navigation carried, or the page shown's; one the view was opened at is under the policies carried from
 * the page that opened it, in the view's own sandbox.  Returns ENOENT for a URL that names no Blob of theirs (revoked,
 * or another origin's), and what view_keeps_page says of a Blob that is no document.
 */
static int
view_load_blob(
	struct browser_view *view,
	struct page *page,
	const char *location,
	int step)
{
	struct page_document_choice choice;
	struct net_response response;
	struct bind_window *maker;
	struct net_timing timing;
	struct wb_buffer policies;
	struct wb_buffer referrer;
	const struct wb_instance_blob *opened;
	const char *reason;
	int referrer_policy;
	int usable;
	int download;
	int error;

	/* The Blob's bytes and type, from the page shown's tables. */
	net_response_init(&response);
	wb_buffer_init(&policies);
	wb_buffer_init(&referrer);
	memset(&timing, 0, sizeof(timing));
	timing.begun_us = wb_stats_now_us();
	referrer_policy = NET_REFERRER_UNSAFE_URL;
	maker = NULL;
	error = ENOENT;
	if (view->page != NULL && view->page->window != NULL) {
		maker = view->page->window;
		error = page_script_fetch_blob(view->page, maker, location, &response.body, &response.url, &response.content_type, &response.status);
	}

	/* Or the copy the page shown keeps of one revoked after it asked for this navigation. */
	if (error == ENOENT && maker != NULL) {
		error = bind_object_url_kept(maker, location, &response.body, &response.content_type);
		if (error == 0) {
			response.status = 200;
			error = wb_buffer_append_string(&response.url, location);
			bind_object_url_kept_release(maker);
		}
	}

	/* Else the Blob the view was opened at, when it may be reached. */
	opened = NULL;
	usable = 0;
	if (error == ENOENT)
		usable = view_blob_opened(view, location, step);
	if (usable) {
		opened = view->opened_blob;
		maker = NULL;
		response.status = 200;
		error = wb_buffer_append(&response.body, opened->bytes.data, opened->bytes.length);
		if (error == 0)
			error = wb_buffer_append(&response.content_type, opened->type.data, opened->type.length);
		if (error == 0)
			error = wb_buffer_append_string(&response.url, location);
	}
	timing.finished_us = wb_stats_now_us();

	/* A Blob with no type is text, whatever it holds; one that is no document leaves the page shown. */
	if (error == 0 && response.content_type.length == 0)
		error = wb_buffer_append_string(&response.content_type, "text/plain");
	download = 0;
	if (error == 0)
		error = view_keeps_page(view, &response, location, &reason, &download);

	/* A file to save: the downloads take its bytes, and view_open_page says the load became one. */
	if (download) {
		view_download(view, &response, location, &response.body);
		view->blob_downloaded = 1;
	}

	/* The policies. */
	if (error == 0 && opened != NULL)
		error = wb_buffer_append(&policies, opened->policies.data, opened->policies.length);
	else if (error == 0 && view->navigation_rules != NULL && view->navigation_rules[0] == 'P')
		error = wb_buffer_append_string(&policies, view->navigation_rules);
	else if (error == 0)
		error = bind_csp_carry(maker, &policies);
	if (error == 0)
		error = bind_csp_take(page->window, wb_buffer_string(&policies));

	/* The sandbox and the referrer. */
	if (maker != NULL)
		page_sandbox_add(page, maker->sandbox);
	if (error == 0 && maker != NULL) {
		error = bind_window_referrer_url(maker, &referrer);
		referrer_policy = bind_window_referrer_policy(maker);
	} else if (error == 0 && opened != NULL) {
		error = wb_buffer_append(&referrer, opened->referrer.data, opened->referrer.length);
	}
	if (error == 0)
		error = page_set_referrer(page, wb_buffer_string(&referrer), referrer_policy, location);

	/* The document: a PDF's viewer, which takes the bytes over, or what the type says. */
	if (error == 0) {
		page_navigation_timing(page->window, location, 0, wb_buffer_string(&response.content_type), response.content_type.length, response.body.length, &timing,
		    page->navigation_type);
		page_document_choose(wb_buffer_string(&response.content_type), response.content_type.length, 0, response.body.data, response.body.length, &choice);
		if (choice.pdf)
			error = page_load_pdf(page, &response.body, location);
		else
			error = page_load_bytes(page, response.body.data, response.body.length, location, wb_buffer_string(&response.content_type), response.content_type.length);
	}
	net_response_release(&response);
	wb_buffer_release(&policies);
	wb_buffer_release(&referrer);
	return error;
}

/*
 * Tells whether the Blob the view was opened at answers a load of the object URL by step: the program's open, a step of
 * the history, the document loading itself again, or a document of the Blob's own origin.
 */
static int
view_blob_opened(
	const struct browser_view *view,
	const char *path,
	int step)
{
	const struct bind_origin *origin;
	int differs;

	/* The URL the view holds. */
	if (view->opened_blob == NULL)
		return 0;
	differs = strcmp(view->opened_blob->url, path);
	if (differs != 0)
		return 0;

	/* The program's open, a step of the history, or the document shown loading itself again. */
	if (view->opening || step == VIEW_STEP_KEEP)
		return 1;
	if (view->path != NULL && strcmp(view->path, path) == 0)
		return 1;

	/* Else a document of the Blob's origin only: another origin's page does not reach it. */
	if (view->page == NULL || view->page->window == NULL)
		return 0;
	origin = bind_window_origin(view->page->window);
	if (origin->kind == BIND_ORIGIN_TUPLE)
		return view_blob_origin_is(path, origin->text);
	if (origin->kind == BIND_ORIGIN_FILE)
		return view_blob_origin_is(path, "file://");
	return 0;
}

/*
 * Tells whether an object URL's origin is the one written as an opener's origin is: a tuple, "file://" for local files
 * or "null" for an opaque one (the URL of either of which is of the origin "null").
 */
static int
view_blob_origin_is(
	const char *url,
	const char *origin)
{
	struct net_url parsed;
	struct wb_buffer text;
	const char *expected;
	int differs;
	int same;
	int error;

	/* The URL's origin, against the one expected. */
	expected = origin;
	if (strcmp(origin, "file://") == 0)
		expected = "null";
	memset(&parsed, 0, sizeof(parsed));
	wb_buffer_init(&text);
	same = 0;
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0)
		error = net_url_component(&parsed, NET_URL_ORIGIN, &text);
	if (error == 0) {
		differs = strcmp(wb_buffer_string(&text), expected);
		same = differs == 0;
	}
	net_url_release(&parsed);
	wb_buffer_release(&text);
	return same;
}

/*
 * How a load joining the history by step reaches its document, for its
 * navigation entry.  revalidate says it asks the server again: a reload,
 * the program's or a script's, or a declarative refresh of the location
 * itself, which counts as one (a script's assignment of the same URL does
 * not).
 */
static const char *
view_navigation_type(
	int step,
	int revalidate)
{
	/* The document is loaded again. */
	if (revalidate)
		return "reload";

	/* A step already in the history is gone back or forward to. */
	if (step == VIEW_STEP_KEEP)
		return "back_forward";

	/* Any other load is a navigation. */
	return "navigate";
}

/*
 * Gives a page about to load what the document before it at its step kept: on
 * a reload (reload nonzero, and url the page shown's location but for its
 * fragment) the entries of the page shown's history, with their states, and
 * the place it is scrolled to; on a step gone back or forward to what that
 * step left, at its entry of number entry (-1: the one left at).  The page puts the place back itself (page_scroll_restore),
 * before its load is heard.  whole is zero to give no entries and no states,
 * only the scroll restoration mode and the place.
 */
static void
view_restore_give(
	struct browser_view *view,
	struct page *page,
	int reload,
	const char *url,
	int step,
	size_t history_index,
	int whole,
	int entry)
{
	struct view_left *given;
	struct bind_history_copy *copy;
	int same;
	int error;

	/*
	 * A document not shown yet that reloaded itself handed on its entries, which its place takes (no scroll: it was
	 * not shown).  The reload is the load's, or the page read at once.
	 */
	given = &view->pending_left;
	if (!given->valid)
		given = &view->navigation_left;
	if (given->valid) {
		same = view_same_location(given->url, url);
		if (same) {
			page->history_reloaded = given->reloaded;
			error = bind_window_history_adopt(page->window, given->copy, 0, whole, -1);
			if (error != 0 && view->callbacks.script_error != NULL)
				view->callbacks.script_error(view->callbacks.context, view, error);
			view_left_drop(given);
			return;
		}
	}

	/* A step gone back or forward to, whose document has to be loaded again, takes what that step left. */
	if (!reload) {
		view_left_give(view, page, url, step, history_index, whole, entry);
		return;
	}

	/* Only a reload of a document shown at a location (a PDF's viewer keeps its own place). */
	if (view->page == NULL || view->path == NULL)
		return;
	if (view->page->document->pdf_fragment != NULL)
		return;

	/* The same URL but for its fragment: a redirect elsewhere starts at its own top. */
	same = view_same_location(view->path, url);
	if (!same)
		return;
	page->history_reloaded = 1;

	/*
	 * The entries of the page shown, as its scripts left them, are the new document's before any of its scripts runs
	 * (one that restores the scroll by hand says so through them, and page_scroll_restore leaves it alone).
	 */
	error = bind_window_history_copy(view->page->window, &copy);
	if (error == 0)
		error = bind_window_history_adopt(page->window, copy, 0, whole, -1);
	bind_history_copy_release(copy);
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* The place, in the device pixels of the view's scale, which the new page has too. */
	page->restore_x = view->page->scroll_x;
	page->restore_y = view->page->scroll_y;
	page->restore_pending = 1;
}

/*
 * Gives a page about to load at url for a step of the history gone to what
 * that step left: its document's entries, before any script runs, at its
 * entry of number entry (-1: the one left at), and where that entry was
 * scrolled when it was left.  whole is zero to give no entries and no
 * states, only the scroll restoration mode and the place.
 */
static void
view_left_give(
	struct browser_view *view,
	struct page *page,
	const char *url,
	int step,
	size_t history_index,
	int whole,
	int entry)
{
	const struct view_left *left;
	const char *expected;
	const char *entry_url;
	double place_x;
	double place_y;
	int at;
	int current;
	int placed;
	int same;
	int error;

	/* Only a step the history has, gone to again. */
	if (step != VIEW_STEP_KEEP || history_index >= view->history_count)
		return;

	/* Only one that left something. */
	left = &view->history_left[history_index];
	if (!left->valid)
		return;

	/* The URL the document had: that of the entry gone to, when the step holds it, else where it was left. */
	expected = left->url;
	at = -1;
	if (entry >= 0) {
		entry_url = bind_history_copy_url(left->copy, (uint32_t)entry);
		if (entry_url != NULL) {
			expected = entry_url;
			at = entry;
		}
	}

	/* The document left was at the same URL but for its fragment (so of the same origin): one at another starts as a new document. */
	same = view_same_location(expected, url);
	if (!same)
		return;

	/* The entries, which the document reads as gone to by a step of the history. */
	error = bind_window_history_adopt(page->window, left->copy, 1, whole, at);
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* The place the step was left at is that of the entry it was left at: another has its own, or starts at the top. */
	place_x = left->scroll_x;
	place_y = left->scroll_y;
	current = 1;
	if (at >= 0)
		current = bind_history_copy_current(left->copy, (uint32_t)at);
	if (!current) {
		placed = bind_window_history_place(page->window, &place_x, &place_y);
		if (!placed)
			return;
	}

	/* The place, in the device pixels of the view's scale now, which the new page has. */
	page->restore_x = place_x * view->device_scale;
	page->restore_y = place_y * view->device_scale;
	page->restore_pending = 1;
}

/* Holds, for a step of the history whose page is left, what a document loaded for it again takes. */
static void
view_left_hold(
	struct browser_view *view,
	struct page *page,
	size_t index)
{
	/* The step's record. */
	view_left_fill(view, page, &view->history_left[index]);
}

/* Fills left with what a document loaded in page's place takes: where it was, its entries and its scroll. */
static void
view_left_fill(
	struct browser_view *view,
	struct page *page,
	struct view_left *left)
{
	int error;

	/* What it held before goes. */
	view_left_drop(left);

	/* Where the document was; one that cannot be told apart later leaves nothing. */
	if (page->base == NULL)
		return;
	left->url = strdup(page->base);
	if (left->url == NULL)
		return;

	/* The document's entries; without them the place alone is held. */
	error = bind_window_history_copy(page->window, &left->copy);
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* The place it is scrolled to. */
	left->scroll_x = page->scroll_x / view->device_scale;
	left->scroll_y = page->scroll_y / view->device_scale;
	left->reloaded = page->history_reloaded;
	left->valid = 1;
}

/*
 * Holds what the load's POST sends, for the step its page joins: the body with
 * the origin it is posted from and its Referer, which go with it when it is
 * posted again.  A body larger than VIEW_POST_MAX, or one that cannot be copied
 * with them, is not held: the page is then not posted again.
 */
static void
view_post_hold(
	struct browser_view *view,
	const char *initiator,
	const char *referrer,
	int policy,
	const char *content_type,
	const unsigned char *body,
	size_t length)
{
	struct view_post *held;

	/* A body too large to keep. */
	held = &view->pending_post;
	if (length > VIEW_POST_MAX)
		return;

	/* The body, then the origin and the Referer it goes with. */
	held->post = bind_post_create(content_type, body, length);
	held->initiator = initiator != NULL ? strdup(initiator) : NULL;
	held->referrer = referrer != NULL ? strdup(referrer) : NULL;
	held->policy = policy;

	/* Without its origin or its Referer it would be posted as another request: it is not held. */
	if ((initiator != NULL && held->initiator == NULL) || (referrer != NULL && held->referrer == NULL))
		view_post_release(held);
}

/* Lets go of what a step (or a load) holds of a POST, which leaves it no POST's. */
static void
view_post_release(
	struct view_post *held)
{
	/* The body, the origin and the Referer. */
	free(held->post);
	free(held->initiator);
	free(held->referrer);
	memset(held, 0, sizeof(*held));
}

/* Lets go of what a step of the history holds, which leaves it holding nothing. */
static void
view_left_release(
	struct browser_view *view,
	size_t index)
{
	/* The step's record. */
	view_left_drop(&view->history_left[index]);
}

/* Lets go of what a record of a document left holds, which leaves it holding nothing. */
static void
view_left_drop(
	struct view_left *left)
{
	/* The copy and the location, then the record. */
	bind_history_copy_release(left->copy);
	free(left->url);
	memset(left, 0, sizeof(*left));
}

/* Whether two URLs are the same but for their fragments. */
static int
view_same_location(
	const char *first,
	const char *second)
{
	size_t first_length;
	size_t second_length;
	int differs;

	/* The lengths before the fragments. */
	first_length = strcspn(first, "#");
	second_length = strcspn(second, "#");
	if (first_length != second_length)
		return 0;

	/* The characters before them. */
	differs = strncmp(first, second, first_length);
	if (differs != 0)
		return 0;

	/* Succeeded: they name the same document. */
	return 1;
}

/*
 * Gives a page about to be shown the view's size, scale, color scheme and screen as they are now (it was made, or left
 * for the history, when they may have been others).
 */
static void
view_page_adopt(
	struct browser_view *view,
	struct page *page)
{
	page_set_device_scale(page, view->device_scale);
	page_set_viewport(page, (int)view->width, (int)view->height);
	page_set_color_scheme(page, view->dark);
	page_set_window_fullscreen(page, view->window_fullscreen);
	page_set_screen(page, (int)view->screen_width, (int)view->screen_height);

	/* A drag of the page shown before is not dropped into this one. */
	view_drag_forget(view);

	/* From now on what the person does is this page's. */
	bind_window_activation_hear(page->window, 1);
}

/* Tells a page (NULL: none) whether the view is seen; a failure of its listeners is reported, as a script's. */
static void
view_page_visible(
	struct browser_view *view,
	struct page *page)
{
	int error;

	/* No page to tell. */
	if (page == NULL)
		return;

	/* A script whose task was asked to end is no error of the page. */
	error = page_set_visible(page, !view->hidden);
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
}

/*
 * Fires pageswap at the page shown before it is left for next, of session
 * history type VIEW_SWAP_*; in a view of its own threads its handlers have the
 * time its pagehide has.  A navigation between two documents of an origin,
 * not a reload nor the program's own push or replace, from a page seen that
 * opts in, gives a view transition: the old state is taken and, returned
 * (NULL: none), carried to the next page, which shows it when it opts in too.
 */
static struct page_transition_carried *
view_page_swap(
	struct browser_view *view,
	struct page *next,
	int type)
{
	const struct bind_origin *from;
	const struct bind_origin *to;
	struct page_transition_carried *carried;
	struct vm_agent *began;
	uint64_t started;
	size_t count;
	int shared;
	int transition;
	int opted;
	int live;
	int taken;
	int error;

	/* No page is left. */
	if (view->page == NULL || view->page == next || view->page->window == NULL)
		return NULL;

	/* The new page is told of only when it is of the same origin and no other one was on the way. */
	from = bind_window_origin(view->page->window);
	to = bind_window_origin(next->window);
	shared = bind_origin_same(from, to) && !next->opener.cross_redirected;

	/*
	 * Whether a view transition may be made, and whether the next document takes it.  A page painted at any time was seen:
	 * the list of its last painting is gone between a layout and the painting after it.
	 */
	transition = view->front != NULL && view->page->paint_generation != 0U && !view->hidden && shared && type != VIEW_SWAP_RELOAD &&
	    !((type == VIEW_SWAP_PUSH || type == VIEW_SWAP_REPLACE) && view->leaving_program);
	opted = transition && page_navigation_transition(next, NULL, 0U, &count);

	/* The event and the old state's capture, with the deadline set inside a task, as view_keep does for pagehide. */
	began = NULL;
	if (view->front != NULL) {
		began = vm_agent_unit_begin(view_front_agent(view->front), 0);
		vm_agent_set_deadline(view_front_agent(view->front), VIEW_UNLOAD_MS);
	}
	carried = NULL;
	started = view_clock();
	error = page_page_swap(view->page, next, type, shared, transition, &live);
	if (error == 0 && live) {
		/* The old state, taken unless the next document does not opt in. */
		taken = opted && page_view_transition(view->page, 1);
		if (taken)
			(void)page_transition_carry(view->page, &carried);
		error = page_page_swap_done(view->page, opted && !taken);
	}
	if (view->front != NULL) {
		vm_agent_clear_deadline(view_front_agent(view->front));
		vm_agent_unit_end(began);
	}
	if (carried != NULL)
		carried->began = started;

	/* A script stopped for taking too long is no error of the view; the page is then not kept. */
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
	return carried;
}

/*
 * Makes a loaded page the one shown, from its top, as a new step of the
 * history or one already in it; the committed callback hears of it.
 */
static int
view_show_page(
    struct browser_view *view,
    struct page *page,
    const char *path,
    int step,
    size_t history_index)
{
	struct wb_buffer referrer;
	struct view_part before;
	struct view_part after;
	struct page_transition_carried *carried;
	char *copy;
	char *history_copy;
	char *referrer_copy;
	size_t index;
	uint8_t before_mark;
	int replaced_touched;
	int touched;
	int leaves;
	int split;
	int swap;
	int error;

	/* The page's own location (a URL's after its redirects) is kept for the history and for resolving links. */
	if (page->base != NULL)
		path = page->base;
	copy = strdup(path);
	if (copy == NULL) {
		page_destroy(page);
		return ENOMEM;
	}

	/* A question of sending the replaced page's POST again is over. */
	view_resubmit_drop(view);

	/* A step that replaces or shows again one the history no longer has (a push dropped it) is a new one. */
	if (step != VIEW_STEP_NEW && (view->history_count == 0 || history_index >= view->history_count))
		step = VIEW_STEP_NEW;

	/* Reserves the history's location (where a redirect led) while every old page and forward step is still owned. */
	referrer_copy = NULL;
	history_copy = strdup(path);
	if (history_copy == NULL) {
		free(copy);
		page_destroy(page);
		return ENOMEM;
	}

	/* A new or replaced step keeps the Referer its page was reached with. */
	if (step == VIEW_STEP_NEW || step == VIEW_STEP_REPLACE) {
		wb_buffer_init(&referrer);
		error = page_referrer_text(page, &referrer);
		if (error == 0 && referrer.length != 0) {
			referrer_copy = strdup(wb_buffer_string(&referrer));
			if (referrer_copy == NULL)
				error = ENOMEM;
		}
		wb_buffer_release(&referrer);
		if (error != 0) {
			free(history_copy);
			free(copy);
			page_destroy(page);
			return error;
		}
	}

	/*
	 * The atlas's glyphs are the old page's (its text system goes with it,
	 * and the memory of their bitmaps may be used again by the new one's),
	 * and the pictures of groups are the old page's too.  The renderer is
	 * the drawing's, which may be opening or closing it on another thread:
	 * it is read and used under the drawing lock.
	 */
	wb_mutex_lock(&view->render_lock);

	if (view->gpu_open) {
		paint_gpu_forget_glyphs(&view->gpu);
		paint_gpu_forget_layers(&view->gpu);
	}

	wb_mutex_unlock(&view->render_lock);

	/* The new page has the focus of the view's program as the view has it now (its scripts hear of a change since it was made), and what the keys type. */
	(void)page_window_focus(page, view->has_focus);
	page_text_mode(page, view->text_mode);

	/* The old document is left: the program's full screen goes with it, and so does a paste or a cut that waits, with the input held. */
	if (view->page != NULL)
		view_fullscreen_left(view);
	view_clipboard_abandon(&view->clipboard, view, view->page, &view->callbacks);
	if (view->page != NULL)
		page_files_abandon(view->page);

	/* The step left for another is marked for the program's Back and Forward, while its page is at hand. */
	leaves = step == VIEW_STEP_NEW || history_index != view->history_index;
	if (leaves)
		view_history_mark(view, step == VIEW_STEP_NEW);

	/* A new step leaves the document shown at its current entry: the entries after it go, and from the step's count. */
	if (step == VIEW_STEP_NEW && view->page != NULL && view->history_count != 0) {
		error = bind_window_history_leave(view->page->window);
		if (error != 0 && view->callbacks.script_error != NULL)
			view->callbacks.script_error(view->callbacks.context, view, error);
		(void)view_history_take(view);
	}

	/*
	 * A reload still waiting for its document to grow goes where the page left is now (the person may have moved it
	 * meanwhile); a step gone to keeps the place that step left, not that of the page shown.
	 */
	if (page->restore_pending && view->page != NULL && history_index == view->history_index) {
		page->restore_x = view->page->scroll_x;
		page->restore_y = view->page->scroll_y;
	}

	/*
	 * A document replaced at its current entry (not reloaded) gives up that entry alone: those before and after it,
	 * when it has others, stay, as steps of their own.
	 */
	memset(&before, 0, sizeof(before));
	memset(&after, 0, sizeof(after));
	split = view_history_splits(view, page, step, history_index);
	replaced_touched = 0;
	if (split || (page->history_reloaded && !leaves))
		replaced_touched = view_history_touched(view);

	/* The page left hears where the navigation goes before it is put away or unloaded. */
	swap = VIEW_SWAP_TRAVERSE;
	if (page->history_reloaded || (step == VIEW_STEP_KEEP && history_index == view->history_index))
		swap = VIEW_SWAP_RELOAD;
	else if (step == VIEW_STEP_NEW)
		swap = VIEW_SWAP_PUSH;
	else if (step == VIEW_STEP_REPLACE)
		swap = VIEW_SWAP_REPLACE;
	carried = view_page_swap(view, page, swap);

	/*
	 * The new page replaces the old one (kept for Back and Forward, unless it
	 * is the same step loaded again or the step it replaces), from its top,
	 * with its own clock.
	 */
	if (view->page != NULL &&
	    view->history_count != 0 &&
	    !(step == VIEW_STEP_KEEP && history_index == view->history_index) &&
	    !(step == VIEW_STEP_REPLACE && history_index == view->history_index)) {
		view_keep(view, view->page, view->history_index);
	} else {
		/* The page left for good hears it first (a failure of its listeners does not keep it). */
		if (view->page != NULL)
			(void)page_unload(view->page);
		if (split) {
			view_part_take(view, view->page, -1, &before);
			view_part_take(view, view->page, 1, &after);
		}
		page_destroy(view->page);
	}
	view_page_adopt(view, page);
	view->page = page;
	if (carried != NULL)
		(void)page_transition_arrive(page, carried);
	view_opener_shown(view);
	view_clipboard_shown(&view->clipboard);
	view->press_button = -1;
	view->press_frame = 0;
	view_page_visible(view, page);
	(void)view_focus_settle(view);

	/* The window's name is the page's from now on. */
	free(view->open_name);
	view->open_name = NULL;
	view->page_serial++;
	view->page_epoch = view->open_epoch;
	free(view->path);
	view->path = copy;
	view->scroll_y = 0;
	view->overscroll_y = 0;

	/* A new step drops the steps after the one shown, and the oldest when the history is full. */
	if (step == VIEW_STEP_NEW) {
		view_history_truncate(view);
		if (view->history_count == VIEW_HISTORY_MAX)
			view_history_forget_oldest(view);

		/* Records the new step. */
		view->history[view->history_count] = history_copy;
		view->history_referrer[view->history_count] = referrer_copy;
		view->history_index = view->history_count;
		view->history_count++;
		view->visits++;
	} else if (step == VIEW_STEP_REPLACE) {
		/* The replaced step takes the new location; the steps after it stay, and so does a page kept for another step. */
		for (index = view->kept_count; index > 0; index--) {
			if (view->kept[index - 1U].index == history_index)
				view_kept_remove(view, index - 1U, 1);
		}
		free(view->history[history_index]);
		free(view->history_referrer[history_index]);
		view->history[history_index] = history_copy;
		view->history_referrer[history_index] = referrer_copy;
		view->history_index = history_index;
		/* A reload in its place is no new entry. */
		if (!page->history_reloaded)
			view->visits++;
	} else {
		/* Publishes the destination only after its page has replaced the old one, at the location it arrived at. */
		free(view->history[history_index]);
		view->history[history_index] = history_copy;
		view->history_index = history_index;
	}

	/* The blank page a view began with gave its place to this document, or a page that is not blank was added after it. */
	if (step == VIEW_STEP_REPLACE) {
		view->blank_begin = 0;
	} else if (step == VIEW_STEP_NEW && !page->opener.blank) {
		view->blank_begin = 0;
	}

	/*
	 * A step with a document of its own anew is not yet left.  A step gone to keeps the mark it was left with, and its
	 * document loaded again is taken as touched when the one left was, so that Back and Forward still stop at its entries;
	 * so is one reloaded in its place, which has the entries of the one before.
	 */
	touched = page->history_reloaded && !leaves && replaced_touched;
	if (step == VIEW_STEP_KEEP && leaves)
		touched = view->history_marks[view->history_index] == VIEW_MARK_TOUCHED;
	if (step != VIEW_STEP_KEEP || !leaves)
		view->history_marks[view->history_index] = 0;
	if (touched)
		bind_window_history_touch(view->page->window);

	/* Whether the step's page is what a POST brought, and what that POST sent, which the step takes from the load. */
	view_post_release(&view->history_post[view->history_index]);
	if (page->posted != 0) {
		view->history_post[view->history_index] = view->pending_post;
		view->history_post[view->history_index].posted = 1;
		memset(&view->pending_post, 0, sizeof(view->pending_post));
	}
	view_post_release(&view->pending_post);

	/* The replaced document's other entries go around the new one's step (the later ones first, which leaves it in place). */
	if (after.entries != 0)
		view_part_put(view, view->history_index + 1U, &after, VIEW_MARK_TOUCHED);
	if (before.entries != 0) {
		before_mark = VIEW_MARK_SKIP;
		if (replaced_touched)
			before_mark = VIEW_MARK_TOUCHED;
		view_part_put(view, view->history_index, &before, before_mark);
	}

	/* The step counts the document's entries (a push while it loaded drops the steps after it), and the document learns those around it. */
	(void)view_history_take(view);
	view_history_give(view, view->page, VIEW_STEP_KEEP, view->history_index);
	view_opener_place(view);

	/* The step shown has its document again, and holds nothing for another one. */
	view_left_release(view, view->history_index);

	/* Its title (it is laid out at the view's size when it is drawn). */
	wb_buffer_clear(&view->title);
	(void)page_title(view->page, &view->title);
	view->title_generation = view->page->document->generation;

	/* The caller hears of it and draws it. */
	if (view->callbacks.committed != NULL)
		view->callbacks.committed(view->callbacks.context, view);
	view_redraw(view);

	/* The page is shown: its first rendering update reveals it. */
	bind_window_reveal_show(view->page->window);

	/* Succeeded: the page is the one shown. */
	return 0;
}

/* Starts fetching an http or https page (any load under way is stopped); the page shown stays until it arrives. */
static int
view_start_load(
    struct browser_view *view,
    const char *path,
    int step,
    size_t history_index,
    const char *referrer,
    int policy,
    const char *initiator)
{
	return view_start_request(view, path, step, history_index, referrer, policy, initiator, NULL, NULL, NULL, 0);
}

/*
 * Starts fetching an http or https page as view_start_load does, with the request's method (NULL: GET) and, for a
 * POST, the body (of body_length bytes, possibly none) and its Content-Type (NULL or "": none).
 */
static int
view_start_request(
    struct browser_view *view,
    const char *path,
    int step,
    size_t history_index,
    const char *referrer,
    int policy,
    const char *initiator,
    const char *method,
    const char *content_type,
    const unsigned char *body,
    size_t body_length)
{
	struct net_send send;
	struct wb_buffer headers;
	struct view_aside aside;
	const char *origin;
	char *copy;
	int web;
	int error;

	/* The document after the blank page a view begins with takes its place. */
	view_blank_step(view, &step, &history_index);

	/* A document being made whose script asks for the load is kept, for an answer that brings no document. */
	memset(&aside, 0, sizeof(aside));
	if (view->navigation_aside)
		view_aside_take(view, &aside);
	view->navigation_aside = 0;

	/* One load at a time, which takes the place of one that was stopped. */
	view_stop_load(view, 0);
	view->aside = aside;
	free(view->stopped_path);
	view->stopped_path = NULL;

	/* The new page's time starts here, before any redirect. */
	view->pending_began_us = wb_stats_now_us();

	/* The location, kept for the arrival, whose no-store is not known yet. */
	copy = strdup(path);
	if (copy == NULL)
		return ENOMEM;

	/* The rules of a form that asked for this load; a load that cannot keep them is not sent. */
	free(view->pending_rules);
	view->pending_rules = NULL;
	if (view->navigation_rules != NULL) {
		view->pending_rules = strdup(view->navigation_rules);
		if (view->pending_rules == NULL) {
			free(copy);
			return ENOMEM;
		}
	}
	view->arrived_no_store = 0;
	view->arrived_posted = 0;
	view->arrived_sandbox = 0;
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;

	/* Until the response is read, the document counts as one a redirect with a policy led to. */
	memset(&view->arrived_opener, 0, sizeof(view->arrived_opener));
	view->arrived_opener.redirected = 1;
	view->arrived_opener.hop_policy = 1;

	/* The request. */
	free(view->pending_referrer);
	view->pending_referrer = referrer != NULL ? strdup(referrer) : NULL;
	view->pending_referrer_policy = policy;
	memset(&send, 0, sizeof(send));
	send.referrer = referrer;
	send.referrer_policy = policy;
	send.cookie_initiator = initiator;
	send.cookie_top_level = 1;
	send.scripted = view->navigation_scripted;
	if (view->navigation_revalidate)
		send.cache = NET_CACHE_NO_CACHE;
	if (view->pending_rules != NULL) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = view->pending_rules;
	}
	wb_buffer_init(&headers);
	error = 0;
	if (method != NULL && strcmp(method, "POST") == 0) {
		/* It says where it was started from, "null" for a document with no web origin. */
		origin = "null";
		web = 0;
		if (initiator != NULL)
			web = page_net_is_remote(initiator);

		/*
		 * A new window's request brings its referrer already worked out, under
		 * no policy to hold the origin back by: an empty one means the opener's
		 * policy hides where it comes from, and the origin is hidden with it.
		 */
		if (web && (referrer != NULL || policy != NET_REFERRER_UNSAFE_URL))
			origin = initiator;

		/* What a secure page sends to an insecure address is told to the console. */
		view_warn_insecure_post(view, initiator, path);
		error = page_post_fill(&send, &headers, content_type, body, body_length, origin);
	}
	if (error == 0)
		error = page_net_fetch_send_progress(view->loader, path, NET_FETCH_DOCUMENT, &send, view_document_arrived, view_document_progress, view, &view->pending);
	wb_buffer_release(&headers);
	if (error != 0) {
		free(view->pending_referrer);
		view->pending_referrer = NULL;
		view_failed(view, path, error, "");
		free(copy);
		return error;
	}

	/* What a document not shown yet handed on goes with the load that takes its place. */
	view_left_drop(&view->pending_left);
	view->pending_left = view->navigation_left;
	memset(&view->navigation_left, 0, sizeof(view->navigation_left));

	/* What it posts is held for the step its page joins; a load that posts nothing holds nothing. */
	view_post_release(&view->pending_post);
	if (method != NULL && strcmp(method, "POST") == 0)
		view_post_hold(view, initiator, referrer, policy, content_type, body, body_length);

	/* Succeeded: the page is loading. */
	view->pending_path = copy;
	view->pending_step = step;
	view->pending_index = history_index;
	view->pending_reload = view->navigation_reload;
	view->pending_starter = view->navigation_starter;
	view->pending_entry = view->navigation_entry;
	view->pending_revalidate = view->navigation_revalidate;
	view_note_text_arrival(view, step, initiator, &view->pending_text_arrival);
	view_tell_load(view, BROWSER_LOAD_STARTED, path, 0, "");
	return 0;
}

/*
 * The loader's callback for the page being fetched: a response becomes the
 * page shown (at its final URL, after redirects), once the parser-blocking
 * scripts it names were fetched; a failure is reported and the
 * page shown stays.
 */
static void
view_document_arrived(
	void *context,
	struct net_request *request)
{
	struct browser_view *view;
	const struct net_response *response;
	struct net_timing timing;
	const unsigned char *bytes;
	const char *url;
	const char *mime;
	char *path;
	size_t length;
	size_t mime_length;
	int64_t first_byte_us;
	struct page_document_choice choice;
	struct wb_buffer body;
	const char *reason;
	const char *stopped;
	char *rules;
	int nosniff;
	int kept;
	int download;
	int told;
	int error;

	/* The document's request is over. */
	view = context;
	view->pending = NULL;
	error = page_net_result(request, &bytes, &length, &url);

	/* A body parsed as it came that could not be decoded further, or whose connection was lost, shows what came of it, as other browsers do. */
	if (view->parsing != NULL && (error == EILSEQ || error == ECONNRESET || error == ETIMEDOUT)) {
		free(view->pending_rules);
		view->pending_rules = NULL;
		view_aside_drop(view);
		view_arrival_cut_short(view);
		return;
	}

	/* What was kept of it as it came goes. */
	view_arrival_reset(view);

	/* The rules of the form that asked for the load are this arrival's now. */
	rules = view->pending_rules;
	view->pending_rules = NULL;

	/* A redirect the rules refused was not followed: the page that sent the form is told, and it stays. */
	stopped = net_request_stopped(request);
	if (stopped != NULL) {
		view_form_stopped(view, rules, stopped);
		free(rules);
		view_document_none(view, EPERM, "");
		return;
	}

	/* A request that failed leaves the page shown. */
	if (error != 0) {
		/* What was parsed of it as it came goes too, and the document that asked for it; the page shown stays. */
		view_aside_drop(view);
		if (view->parsing != NULL) {
			view_prefetch_clear(view);
			view_parse_discard(view);
			free(view->arrived_headers);
			view->arrived_headers = NULL;
			view->arrived_headers_length = 0;
			free(view->pending_referrer);
			view->pending_referrer = NULL;
		}
		path = view->pending_path;
		view->pending_path = NULL;
		view_failed(view, path, error, page_net_reason(request));
		free(path);
		free(rules);
		return;
	}

	/*
	 * A policy that only reports is told of where a redirect ended (the enforced ones passed each hop); a report
	 * lost for want of memory changes nothing.
	 */
	if (rules != NULL && view->page != NULL)
		(void)bind_csp_form_redirected(view->page->windows, rules, url, &told);
	free(rules);

	/* The document's response is in; the loader noted when its first bytes came (the time the request ended stands for it when it did not). */
	net_request_timing(request, &timing);
	view->arrived_timing = timing;
	first_byte_us = timing.first_byte_us;
	if (first_byte_us == 0)
		first_byte_us = wb_stats_now_us();
	view_stats_mark(&view->stats, VIEW_MARK_FIRST_BYTE, first_byte_us);
	response = net_request_response(request);

	/* A response that brings no document leaves the page shown, and the history, and the load stops. */
	reason = "";
	kept = view_keeps_page(view, response, url, &reason, &download);

	/* A file to save: its bytes go to the instance's downloads, taken without a copy. */
	if (download) {
		wb_buffer_init(&body);
		net_request_take_body(request, &body);
		view_download(view, response, url, &body);
		wb_buffer_release(&body);
		view_document_downloaded(view);
		return;
	}
	if (kept != 0) {
		view_document_none(view, kept, reason);
		return;
	}

	/* A document takes the place of the one that asked for it, which is not shown any more. */
	view_aside_drop(view);
	mime = wb_buffer_string(&response->content_type);
	mime_length = response->content_type.length;
	view->arrived_no_store = response->no_store;
	view->arrived_posted = net_request_posted(request);
	view->arrived_status = response->status;
	view->arrived_sandbox = page_policy_sandbox((const char *)response->headers.data, response->headers.length);
	view_opener_note(view, (const char *)response->headers.data, response->headers.length, url,
	    response->redirects, response->opener_policy_hops, response->origin_changes);

	/* The headers are kept for the page: its policies are read when it is made. */
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	if (response->headers.length != 0) {
		view->arrived_headers = malloc(response->headers.length);
		if (view->arrived_headers == NULL) {
			view_prefetch_clear(view);
			view_parse_discard(view);
			path = view->pending_path;
			view->pending_path = NULL;
			view_failed(view, path, ENOMEM, "");
			free(path);
			return;
		}
		memcpy(view->arrived_headers, response->headers.data, response->headers.length);
		view->arrived_headers_length = response->headers.length;
	}

	/* A document parsed as it came has the rest of it parsed. */
	if (view->parsing != NULL) {
		view_arrival_finish(view, bytes, length, url, mime, mime_length);
		return;
	}

	/* Only an HTML document names scripts and sheets to fetch before its parser reaches them: not an XML one, nor a text. */
	nosniff = page_policy_nosniff(view->arrived_headers, view->arrived_headers_length);
	page_document_choose(mime, mime_length, nosniff, bytes, length, &choice);

	/* A PDF goes to the viewer, which takes its bytes over without a copy: nothing in it is fetched ahead. */
	if (choice.pdf) {
		view_prefetch_clear(view);
		wb_buffer_init(&body);
		net_request_take_body(request, &body);
		view_commit_document(view, bytes, length, url, mime, mime_length, &body);
		wb_buffer_release(&body);
		return;
	}
	if (choice.kind != PAGE_DOCUMENT_HTML) {
		view_prefetch_clear(view);
		view_commit_document(view, bytes, length, url, mime, mime_length, NULL);
		return;
	}

	/* The scripts and sheets it names are fetched, and it is parsed as far as they allow without blocking. */
	error = view_prefetch_start(view, bytes, length, url, mime, mime_length);
	if (error == 0 && view->parsing != NULL) {
		view_finish_check(view);
		return;
	}

	/* Nothing to wait for (or no memory to wait with: the parser reads them at once): the page now. */
	view_prefetch_clear(view);
	view_commit_document(view, bytes, length, url, mime, mime_length, NULL);
}

/*
 * Ends a load that brings no document to show: the page shown and the history stay, and the load stops.  error and
 * reason say why a view with no page to show (its first load) shows none.
 */
static void
view_document_none(
	struct browser_view *view,
	int error,
	const char *reason)
{
	char *path;

	/* Nothing read of it as it came goes on. */
	path = view_document_drop(view);

	/* With no page to leave shown (a view's first) nor one to show after all, the load says why the view shows none. */
	if (view->page == NULL && view->parsing == NULL && view->finishing == NULL)
		view_failed(view, path, error, reason);
	else
		view_tell_load(view, BROWSER_LOAD_STOPPED, path, 0, "");
	free(path);
}

/* Ends a load that became a download: the page shown and the history stay, with or without a page to show. */
static void
view_document_downloaded(
	struct browser_view *view)
{
	char *path;

	/* Nothing read of it as it came goes on. */
	path = view_document_drop(view);

	/* Says the load became a download. */
	view_tell_load(view, BROWSER_LOAD_DOWNLOADED, path, 0, "");
	free(path);
}

/* Lets go of what a load that brings no document kept, and gives its location, which the caller frees; the document that asked for it goes on. */
static char *
view_document_drop(
	struct browser_view *view)
{
	char *path;

	/* What was parsed of it as it came, and its location and referrer. */
	view_prefetch_clear(view);
	view_parse_discard(view);
	path = view->pending_path;
	view->pending_path = NULL;
	free(view->pending_referrer);
	view->pending_referrer = NULL;

	/* The document not shown yet whose script asked for the load is made on, to be shown. */
	view_aside_return(view);

	/* The location the load was of. */
	return path;
}

/*
 * Takes the document being made from the view, for a load its script asked
 * for to be started (aside is left as it is when none is made).
 */
static void
view_aside_take(
	struct browser_view *view,
	struct view_aside *aside)
{
	/* The one being parsed, whose step is still the load's.  What was fetched ahead for it goes: its page asks for it once its parse goes on. */
	if (view->parsing != NULL) {
		aside->page = view->parsing;
		aside->url = view->parsing_url;
		aside->step = view->pending_step;
		aside->index = view->pending_index;
		aside->parsing = 1;
		view->parsing = NULL;
		view->parsing_url = NULL;
		view_prefetch_clear(view);
	}

	/* Else the one that waits for its sheets. */
	if (view->finishing != NULL) {
		aside->page = view->finishing;
		aside->url = view->finishing_url;
		aside->step = view->finishing_step;
		aside->index = view->finishing_index;
		view->finishing = NULL;
		view->finishing_url = NULL;
	}

	/* None is made. */
	if (aside->page == NULL)
		return;

	/* The location its load was asked for and what that load posted stay its own. */
	aside->path = view->pending_path;
	aside->post = view->pending_post;
	view->pending_path = NULL;
	memset(&view->pending_post, 0, sizeof(view->pending_post));
}

/* Goes on with the document kept aside, whose script's load brought no document: it is shown as any that arrived. */
static void
view_aside_return(
	struct browser_view *view)
{
	struct view_aside *aside;

	/* None is kept. */
	aside = &view->aside;
	if (aside->page == NULL)
		return;

	/* Its parse goes on to the end of what came of it, or it waits for its sheets again. */
	if (aside->parsing) {
		view->parsing = aside->page;
		view->parsing_url = aside->url;
		view->source_complete = 1;
		view->pending_step = aside->step;
		view->pending_index = aside->index;
	} else {
		view->finishing = aside->page;
		view->finishing_url = aside->url;
		view->finishing_step = aside->step;
		view->finishing_index = aside->index;
		view->finishing_since = view_clock();
	}

	/* Its load is the view's again. */
	view->pending_path = aside->path;
	view_post_release(&view->pending_post);
	view->pending_post = aside->post;
	view->leaving_scripted = aside->leaving_scripted;
	view->leaving_program = aside->leaving_program;
	memset(aside, 0, sizeof(*aside));
}

/* Lets the document kept aside go, if any. */
static void
view_aside_drop(
	struct browser_view *view)
{
	struct view_aside *aside;

	/* None is kept. */
	aside = &view->aside;
	if (aside->page == NULL)
		return;

	/* Its page, and what was kept of its load. */
	page_destroy(aside->page);
	free(aside->url);
	free(aside->path);
	view_post_release(&aside->post);
	memset(aside, 0, sizeof(*aside));
}

/*
 * Tells why a form's redirect was not followed: the window that sent the form, when it is still in the page, and
 * else the page's console.
 */
static void
view_form_stopped(
	struct browser_view *view,
	const char *rules,
	const char *stopped)
{
	struct wb_buffer line;
	int told;
	int error;

	/* The sending window's own report, when it is there to be told. */
	told = 0;
	if (rules != NULL && view->page != NULL)
		(void)bind_csp_form_redirected(view->page->windows, rules, stopped, &told);
	if (told || view->page == NULL)
		return;

	/* The line; one lost for want of memory changes nothing. */
	wb_buffer_init(&line);
	error = bind_csp_form_refused_line(stopped, &line);
	if (error == 0)
		view_console(view, 2, wb_buffer_string(&line), line.length);
	wb_buffer_release(&line);
}

/*
 * The loader's callback while the page being fetched is still coming: an
 * HTML document of status 200, whose encoding its head or byte order mark
 * tells, is scanned, its resources fetched and its parse begun as it comes
 * (view_document_arrived ends it); any other is read whole when it ends.
 */
static void
view_document_progress(
	void *context,
	struct net_request *request)
{
	struct net_progress progress;
	struct browser_view *view;
	int error;

	/* What came since the last call. */
	view = context;
	net_progress_init(&progress);
	net_request_take_progress(request, &progress);

	/* The head decides whether it may be read as it comes, or is saved. */
	if (progress.head && view->arrival == VIEW_ARRIVAL_AWAITED)
		view_arrival_head(view, request, &progress);

	/* Its bytes wait until they tell the encoding or the type, then go to the page that parses them. */
	if (view->arrival == VIEW_ARRIVAL_PARSING) {
		if (progress.bytes.length != 0)
			view_arrival_grow(view, progress.bytes.data, progress.bytes.length);
	} else if (view->arrival != VIEW_ARRIVAL_AWAITED && view->arrival != VIEW_ARRIVAL_WHOLE && progress.bytes.length != 0) {
		error = wb_buffer_append(&view->arriving, progress.bytes.data, progress.bytes.length);
		if (error != 0)
			view->arrival = VIEW_ARRIVAL_WHOLE;
		if (view->arrival == VIEW_ARRIVAL_HEAD && view->arriving.length >= VIEW_ARRIVAL_DECIDE)
			view_arrival_start(view);
		if (view->arrival == VIEW_ARRIVAL_SNIFF && view->arriving.length >= PAGE_DOCUMENT_SNIFF_BYTES)
			view_arrival_sniff(view);
	}

	/* The progress has been taken. */
	net_progress_release(&progress);

	/* A response to save goes to the downloads, which may end this load: nothing of it is looked at after. */
	if (view->arrival == VIEW_ARRIVAL_SAVE)
		view_arrival_download(view, request);
}

/*
 * Keeps what the head of the document's response says, when the document may
 * be read as it comes (an HTML one of status 200 that is shown) or may be
 * saved (a successful one with a download folder).  Any other is read whole.
 */
static void
view_arrival_head(
	struct browser_view *view,
	struct net_request *request,
	const struct net_progress *progress)
{
	enum dom_document_content content;
	const char *headers;
	size_t length;
	int no_store;
	int attachment;
	int saved;
	int error;

	/* Read whole unless all of what follows holds. */
	view->arrival = VIEW_ARRIVAL_WHOLE;
	headers = (const char *)progress->headers.data;
	length = progress->headers.length;
	error = net_http_header_facts(headers, length, &view->arriving_mime, &no_store);
	if (error != 0)
		return;
	attachment = page_policy_attachment(headers, length);

	/* A response to save, or one whose first bytes tell whether it is one, is decided as it comes. */
	saved = view_arrival_saved(view, progress, attachment);
	if (saved != VIEW_ARRIVAL_WHOLE) {
		error = view_arrival_keep(view, progress);
		if (error == 0)
			view->arrival = saved;
		return;
	}

	/* An HTML document to be shown. */
	if (progress->status != 200 || attachment || view->arriving_mime.length == 0)
		return;
	error = page_document_content(wb_buffer_string(&view->arriving_mime), view->arriving_mime.length, &content);
	if (error != 0 || content != DOM_CONTENT_HTML)
		return;

	/* The facts of the response, kept as view_document_arrived keeps them. */
	error = view_arrival_keep(view, progress);
	if (error != 0)
		return;
	view->arrived_timing = progress->timing;
	view->arrived_no_store = no_store;

	/* The head is the final answer's, so the request's method is the one that brought it. */
	view->arrived_posted = net_request_posted(request);
	view->arrived_status = progress->status;
	view->arrived_sandbox = page_policy_sandbox(headers, length);
	view_opener_note(view, headers, length, wb_buffer_string(&progress->url), progress->redirects, progress->opener_policy_hops,
	    progress->origin_changes);

	/* The bytes that follow tell the rest. */
	view->arrival = VIEW_ARRIVAL_HEAD;
}

/*
 * How a response is taken by its head, as view_keeps_page takes it at its end:
 * VIEW_ARRIVAL_SAVE for a file to save, VIEW_ARRIVAL_SNIFF when its first
 * bytes tell, VIEW_ARRIVAL_WHOLE for a document or what is not saved.
 */
static int
view_arrival_saved(
	const struct browser_view *view,
	const struct net_progress *progress,
	int attachment)
{
	struct page_document_choice choice;
	const char *mime;
	size_t mime_length;
	int nosniff;
	int sniffs;
	int sandboxed;

	/* Only a successful response with a body is saved, only with a folder, and not where the sandbox refuses it. */
	sandboxed = view_downloads_sandboxed(view);
	if (view->instance->downloads == NULL || sandboxed)
		return VIEW_ARRIVAL_WHOLE;
	if (progress->status < 200 || progress->status > 299 || progress->status == 204 || progress->status == 205)
		return VIEW_ARRIVAL_WHOLE;

	/* An attachment is saved whatever its type. */
	if (attachment)
		return VIEW_ARRIVAL_SAVE;

	/* A type the declaration does not tell is told by the first bytes. */
	mime = wb_buffer_string(&view->arriving_mime);
	mime_length = view->arriving_mime.length;
	nosniff = page_policy_nosniff((const char *)progress->headers.data, progress->headers.length);
	sniffs = page_document_sniffs(mime, mime_length, nosniff);
	if (sniffs)
		return VIEW_ARRIVAL_SNIFF;

	/* A type the view shows is a document; another is a file to save. */
	page_document_choose(mime, mime_length, nosniff, NULL, 0, &choice);
	if (choice.shown || choice.pdf)
		return VIEW_ARRIVAL_WHOLE;

	/* Succeeded: it is saved. */
	return VIEW_ARRIVAL_SAVE;
}

/* Keeps a response's header lines and URL; returns 0, or ENOMEM with neither kept. */
static int
view_arrival_keep(
	struct browser_view *view,
	const struct net_progress *progress)
{
	size_t length;

	/* The header lines. */
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	length = progress->headers.length;
	if (length != 0) {
		view->arrived_headers = malloc(length);
		if (view->arrived_headers == NULL)
			return ENOMEM;
		memcpy(view->arrived_headers, progress->headers.data, length);
		view->arrived_headers_length = length;
	}

	/* The URL the response came from. */
	free(view->arriving_url);
	view->arriving_url = strdup(wb_buffer_string(&progress->url));
	if (view->arriving_url == NULL)
		return ENOMEM;

	/* Succeeded: both are kept. */
	return 0;
}

/* Decides by the bytes that came whether a response whose type they tell is saved; a document is read whole. */
static void
view_arrival_sniff(
	struct browser_view *view)
{
	struct page_document_choice choice;
	int nosniff;

	/* The type the declaration and the bytes give. */
	nosniff = page_policy_nosniff(view->arrived_headers, view->arrived_headers_length);
	page_document_choose(wb_buffer_string(&view->arriving_mime), view->arriving_mime.length, nosniff, view->arriving.data, view->arriving.length, &choice);
	if (!choice.shown && !choice.pdf) {
		view->arrival = VIEW_ARRIVAL_SAVE;
		return;
	}

	/* A document: what was kept of it goes, and it is read at its end. */
	view->arrival = VIEW_ARRIVAL_WHOLE;
	wb_buffer_release(&view->arriving);
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
}

/*
 * Hands the response still coming to the instance's downloads, which write it
 * as it comes: the load became a download, and the page shown stays.  When
 * they cannot take it, it is read whole and saved at its end.
 */
static void
view_arrival_download(
	struct browser_view *view,
	struct net_request *request)
{
	struct wb_download_source source;
	uint64_t total;
	char *rules;
	int told;
	int error;

	/* What the name is made from. */
	memset(&source, 0, sizeof(source));
	source.headers = view->arrived_headers;
	source.headers_length = view->arrived_headers_length;
	source.url = view->arriving_url;
	source.type = wb_buffer_string(&view->arriving_mime);
	source.type_length = view->arriving_mime.length;
	total = page_download_total(view->arrived_headers, view->arrived_headers_length);

	/* The request and what came of it are the downloads'. */
	error = wb_downloads_take(view->instance->downloads, &source, request, &view->arriving, total);
	if (error != 0) {
		view->arrival = VIEW_ARRIVAL_WHOLE;
		wb_buffer_release(&view->arriving);
		return;
	}
	view->pending = NULL;

	/* A policy that only reports is told of where a redirect ended, as at an arrival's end. */
	rules = view->pending_rules;
	view->pending_rules = NULL;
	if (rules != NULL && view->page != NULL)
		(void)bind_csp_form_redirected(view->page->windows, rules, view->arriving_url, &told);
	free(rules);

	/* Nothing of it is kept here, and the load ends. */
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	view_arrival_reset(view);
	view_document_downloaded(view);
}

/*
 * Begins to parse the document that is coming, from the bytes that came: the
 * resources they name are fetched and its page is made.  A document that
 * cannot be read as it comes is left to its end.
 */
static void
view_arrival_start(
	struct browser_view *view)
{
	const char *mime;
	size_t mime_length;
	int pieces;
	int error;

	/* The encoding must be told by what came. */
	view->arrival = VIEW_ARRIVAL_WHOLE;
	mime = wb_buffer_string(&view->arriving_mime);
	mime_length = view->arriving_mime.length;
	pieces = page_load_pieces(view->arriving.data, view->arriving.length, mime, mime_length);
	if (!pieces)
		return;

	/* The document's first bytes are in. */
	view_stats_mark(&view->stats, VIEW_MARK_FIRST_BYTE, view->arrived_timing.first_byte_us != 0 ? view->arrived_timing.first_byte_us : wb_stats_now_us());

	/* The scan of what came, and a fetch for each resource it names. */
	view_prefetch_clear(view);
	view->source_complete = 0;
	view->arrival_cut = 0;
	view->arrival_cut_to = 0;
	page_scan_init(&view->scan);
	view->scanning = 1;
	error = page_scan_policy(&view->scan, view->arrived_headers, view->arrived_headers_length, view->arriving_url);
	if (error == 0)
		error = page_scan_feed(&view->scan, view->arriving_url, view->arriving.data, view->arriving.length, 0);
	if (error == 0)
		error = view_prefetch_send(view, view->arriving_url);

	/* The page it is parsed into, even when nothing is named yet. */
	if (error == 0)
		error = view_prefetch_page(view, view->arriving.data, view->arriving.length, view->arriving_url, mime, mime_length);
	if (error != 0) {
		view_prefetch_clear(view);
		return;
	}

	/* Succeeded: the page holds the bytes now. */
	view->arrival = VIEW_ARRIVAL_PARSING;
	wb_buffer_release(&view->arriving);
	view_arrival_mark_cut(view);
}

/* Gives the parsing page more of its document, and fetches what the scan of it names now. */
static void
view_arrival_grow(
	struct browser_view *view,
	const unsigned char *bytes,
	size_t length)
{
	struct page *page;
	int error;

	/* Without the page or the memory the document is taken up again when it ends. */
	page = view->parsing;
	if (page == NULL)
		return;
	error = page_load_append(page, bytes, length);
	if (error != 0) {
		view->arrival = VIEW_ARRIVAL_WHOLE;
		return;
	}

	/* The scan of the new bytes, and how far the parse may be fed now. */
	view_arrival_scan(view, 0);
	view_arrival_mark_cut(view);
}

/*
 * Ends the reading of a document parsed as it came: the rest of its bytes
 * go to the page, its last resources are fetched, and the parse goes on to
 * its end.
 */
static void
view_arrival_finish(
	struct browser_view *view,
	const unsigned char *bytes,
	size_t length,
	const char *url,
	const char *mime,
	size_t mime_length)
{
	struct page *page;
	char *path;
	int error;

	/* What the callback of the end gives has all that came before, and the rest. */
	page = view->parsing;
	error = 0;
	if (length > page->parse_source.length)
		error = page_load_append(page, bytes + page->parse_source.length, length - page->parse_source.length);
	if (error != 0) {
		view_prefetch_clear(view);
		view_parse_discard(view);
		path = view->pending_path;
		view->pending_path = NULL;
		view_failed(view, url, error, "");
		free(path);
		return;
	}

	/* The last of the resources it names. */
	view_arrival_scan(view, 1);
	view->source_complete = 1;

	/* The navigation entry has the whole response's length and times now. */
	view_navigation_timing(view, page, url, mime, mime_length, length);
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	free(view->pending_referrer);
	view->pending_referrer = NULL;

	/* The parse goes on as far as what came allows. */
	view_finish_check(view);
}

/*
 * Ends the document parsed as it came with what came of it, when the rest of
 * its body could not be decoded.
 */
static void
view_arrival_cut_short(
	struct browser_view *view)
{
	struct wb_buffer mime;
	struct page *page;

	/* Its type outlives the rest of what was kept of it. */
	mime = view->arriving_mime;
	wb_buffer_init(&view->arriving_mime);
	view_arrival_reset(view);

	/* The end of what came is the end of the document. */
	page = view->parsing;
	view_arrival_finish(view, page->parse_source.data, page->parse_source.length, view->parsing_url, wb_buffer_string(&mime), mime.length);
	wb_buffer_release(&mime);
}

/*
 * Scans what came of the document the page parses, and fetches what it names
 * now.  Without memory the scan stops here: what it has not named, the parser
 * reads at once where the document names it.
 */
static void
view_arrival_scan(
	struct browser_view *view,
	int final)
{
	struct page *page;
	int error;

	/* No scan, or one that stopped before. */
	if (!view->scanning)
		return;

	/* The new bytes, and a fetch for each resource they name. */
	page = view->parsing;
	error = page_scan_feed(&view->scan, view->parsing_url, page->parse_source.data, page->parse_source.length, final);
	if (error == 0)
		error = view_prefetch_send(view, view->parsing_url);

	/* The requests sent stay; only the scan goes. */
	if (error != 0) {
		page_scan_release(&view->scan);
		view->scanning = 0;
		view->scan_taken = 0;
	}
}

/*
 * Moves the place the feed of the document still coming may be cut at: the
 * last "<" of what came that the scan has read (a piece cut there reads as
 * the whole does, and nothing before it names a resource not yet fetched).
 * Only the bytes past where it was looked for before are read, so that a
 * long run without one is read once.
 */
static void
view_arrival_mark_cut(
	struct browser_view *view)
{
	const unsigned char *bytes;
	size_t limit;

	/* As far as the scan has read (all of what came without a scan). */
	bytes = view->parsing->parse_source.data;
	limit = view->parsing->parse_source.length;
	if (view->scanning && view->scan.at < limit)
		limit = view->scan.at + 1U;

	/* The last "<" among the new bytes. */
	for (; view->arrival_cut_to < limit; view->arrival_cut_to++) {
		if (bytes[view->arrival_cut_to] == '<')
			view->arrival_cut = view->arrival_cut_to;
	}
}

/* Forgets what was kept of the document that was coming. */
static void
view_arrival_reset(
	struct browser_view *view)
{
	/* The bytes, the facts of its head and the way it was read. */
	wb_buffer_release(&view->arriving);
	wb_buffer_release(&view->arriving_mime);
	free(view->arriving_url);
	view->arriving_url = NULL;
	view->arrival = VIEW_ARRIVAL_AWAITED;
}

/* Records the navigation entry of the document that came, its end the time now while it is still coming. */
static void
view_navigation_timing(
	struct browser_view *view,
	struct page *page,
	const char *url,
	const char *mime,
	size_t mime_length,
	size_t length)
{
	struct net_timing timing;

	/* A response still coming has not ended: its end is taken as now. */
	timing = view->arrived_timing;
	if (timing.finished_us == 0)
		timing.finished_us = wb_stats_now_us();
	page_navigation_timing(page->window, url, view->arrived_status, mime, mime_length, length, &timing,
	    view_navigation_type(view->pending_step, view->pending_revalidate));
}

/*
 * Fills the origin and the about:blank mark the window registry is told of a
 * document from the location it comes from.  An origin of the document's own
 * is left empty.
 */
static void
view_opener_origin(
	const char *location,
	struct page_opener *opener)
{
	struct bind_origin origin;
	struct net_url url;
	int local;
	int about;
	int blob;
	int blank;
	int error;

	/* Nothing is known of the origin until the location says it. */
	opener->origin[0] = '\0';
	opener->blank = 0;

	/* A file the system names is a document of the local files. */
	local = wb_os_path_is_absolute(location);
	if (local) {
		snprintf(opener->origin, sizeof(opener->origin), "file:");
		return;
	}

	/* The other locations are addresses. */
	memset(&url, 0, sizeof(url));
	error = net_url_parse(location, strlen(location), NULL, &url);
	if (error != 0)
		return;

	/* about:blank is marked, a blob: document has an origin of its own, the others have their address's. */
	about = strcmp(url.scheme, "about") == 0;
	blob = strcmp(url.scheme, "blob") == 0;
	if (about) {
		blank = 0;
		if (url.host == NULL)
			blank = page_path_blank(url.path);
		if (blank)
			opener->blank = 1;
	} else if (!blob) {
		error = bind_origin_of_url(&url, &origin);
		if (error == 0 && origin.kind == BIND_ORIGIN_FILE) {
			snprintf(opener->origin, sizeof(opener->origin), "file:");
		} else if (error == 0 && origin.kind == BIND_ORIGIN_TUPLE) {
			snprintf(opener->origin, sizeof(opener->origin), "%s", origin.text);
		}
	}
	net_url_release(&url);
}

/*
 * Notes what the window registry is to be told of the document a response
 * brings: its policy, its origin, and what the redirects on the way were.
 */
static void
view_opener_note(
	struct browser_view *view,
	const char *headers,
	size_t length,
	const char *url,
	int redirects,
	int hops,
	int origin_changes)
{
	struct net_url parsed;
	int secure;
	int error;

	/* The origin of the final address, and whether it is one of a secure context. */
	view_opener_origin(url, &view->arrived_opener);
	secure = 0;
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0) {
		secure = page_url_trustworthy(&parsed);
		net_url_release(&parsed);
	}

	/* The policy the response gives, and the redirects that led to it. */
	view->arrived_opener.policy = page_policy_opener(headers, length, secure);
	view->arrived_opener.redirected = 0;
	if (redirects != 0)
		view->arrived_opener.redirected = 1;
	view->arrived_opener.hop_policy = 0;
	if (hops != 0)
		view->arrived_opener.hop_policy = 1;
	view->arrived_opener.cross_redirected = 0;
	if (origin_changes != 0)
		view->arrived_opener.cross_redirected = 1;
}

/*
 * Writes the address the window registry is told of a document at a location (a URL or an absolute path): the
 * URL without its user name, password and text directive.  A location that is no address, or none at all, is
 * written as about:blank, never as an empty text.  Returns 0 or ENOMEM.
 */
static int
view_opener_url(
	const char *location,
	struct wb_buffer *out)
{
	struct wb_buffer text;
	struct net_url url;
	char *plain;
	int local;
	int error;

	/* A page with no location yet is the empty document. */
	if (location == NULL) {
		error = wb_buffer_append_string(out, "about:blank");
		return error;
	}

	/* A path becomes a file: URL as the page's own URL does, and an address loses its text directive. */
	wb_buffer_init(&text);
	plain = NULL;
	local = wb_os_path_is_absolute(location);
	if (local) {
		error = net_url_from_file_path(location, &text);
	} else {
		error = view_url_plain(location, &plain);
		if (error == 0)
			error = wb_buffer_append_string(&text, plain);
		free(plain);
	}

	/* The user name and password go (both strings are the parsed URL's own, so they are emptied in place). */
	if (error == 0) {
		memset(&url, 0, sizeof(url));
		error = net_url_parse(wb_buffer_string(&text), text.length, NULL, &url);
		if (error == 0) {
			url.username[0] = '\0';
			url.password[0] = '\0';
			error = net_url_serialize(&url, 0, out);
			net_url_release(&url);
		}
	}
	wb_buffer_release(&text);

	/* A location that cannot be made an address is told as the empty document. */
	if (error != 0 && error != ENOMEM)
		error = wb_buffer_append_string(out, "about:blank");
	if (error != 0)
		return error;

	/* Succeeded: the address is written. */
	return 0;
}

/*
 * Publishes a new page to the window registry before its first script runs.  location is where the document
 * comes from, the one its origin was taken from (the final URL of a response, or the path or URL a page read
 * at once was asked for): the page itself takes it only when it loads.  Returns whether the document parted
 * the window from the others.
 */
static int
view_opener_publish(
	struct browser_view *view,
	struct page *page,
	const char *location)
{
	struct opener_arrival arrival;
	struct view_frames *frames;
	struct wb_buffer url;
	int sandboxed;
	int parted;
	int error;

	/* Only own-thread views join the registry; a view outside it has no other window that reaches its page. */
	page->text_arrival.alone = 1;
	if (view->front == NULL)
		return 0;

	/* What the registry judges the document by is what its page began with. */
	memset(&arrival, 0, sizeof(arrival));
	switch (page->opener.policy) {
	case PAGE_OPENER_SAME_ORIGIN:
		arrival.policy = OPENER_POLICY_SAME_ORIGIN;
		break;
	case PAGE_OPENER_SAME_ORIGIN_ALLOW_POPUPS:
		arrival.policy = OPENER_POLICY_SAME_ORIGIN_ALLOW_POPUPS;
		break;
	case PAGE_OPENER_NOOPENER_ALLOW_POPUPS:
		arrival.policy = OPENER_POLICY_NOOPENER_ALLOW_POPUPS;
		break;
	case PAGE_OPENER_NONE:
		arrival.policy = OPENER_POLICY_NONE;
		break;
	}
	arrival.redirected = page->opener.redirected;
	arrival.hop_policy = page->opener.hop_policy;
	arrival.blank = page->opener.blank;

	/* A document its headers sandbox has an origin of its own. */
	sandboxed = page_origin_sandboxed(page);
	if (!sandboxed)
		arrival.origin = page->opener.origin;

	/* The address shown with the origin once the document shows; without memory for it the registry is told none. */
	wb_buffer_init(&url);
	error = view_opener_url(location, &url);
	if (error == 0)
		arrival.url = wb_buffer_string(&url);

	/* Remembers the page address until it is shown or settles as lost. */
	view->opener_page = page;
	frames = view_front_frames(view->front);
	parted = opener_publish(view->instance->openers, frames, &arrival);
	wb_buffer_release(&url);

	/* Whether the window stands alone now, which the directive of its document asks. */
	page->text_arrival.alone = opener_alone(view->instance->openers, frames);

	/* Succeeded: whether the window was parted is reported. */
	return parted;
}

/*
 * Gives a new page's window its name before its first script runs.  A window's
 * name stays with it and its documents have it, except that a step gone back
 * or forward to has the name it was left with, a window with no opener that
 * reaches no other one loses its name when it goes on to another site, and a
 * window parted from the others has none.
 */
static void
view_name_give(
	struct browser_view *view,
	struct page *page,
	int step,
	size_t history_index,
	const char *location,
	int parted)
{
	const char *name;
	char *held;
	int same;

	/* The name of the step gone to, of the view as opened, or of the page shown. */
	held = NULL;
	name = NULL;
	if (parted) {
		free(view->open_name);
		view->open_name = NULL;
	} else if (step == VIEW_STEP_KEEP && history_index < view->history_count && history_index != view->history_index) {
		name = view->history_name[history_index];
	} else if (view->page == NULL) {
		name = view->open_name;
	} else {
		same = view_name_same_site(view, page, location);
		if (same || !page->text_arrival.alone)
			held = view_page_name(view->page);
		name = held;
	}

	/* A window without memory for its name has none. */
	if (name == NULL)
		name = "";
	(void)page_set_window_name(page, name);
	free(held);
}

/* Whether a new document at a location is of the same site as the one the view shows. */
static int
view_name_same_site(
	struct browser_view *view,
	struct page *page,
	const char *location)
{
	const struct bind_origin *from;
	struct bind_origin to;
	struct net_url url;
	int sandboxed;
	int local;
	int same;
	int error;

	/* A sandboxed document is of no site; about:blank is of the one that sends the window there. */
	sandboxed = page_origin_sandboxed(page);
	if (sandboxed)
		return 0;
	if (page->opener.blank)
		return 1;
	from = bind_window_origin(view->page->window);

	/* A file the system names is a document of the local files. */
	local = wb_os_path_is_absolute(location);
	if (local)
		return from->kind == BIND_ORIGIN_FILE;

	/* The new document's origin, as its address gives it. */
	memset(&url, 0, sizeof(url));
	error = net_url_parse(location, strlen(location), NULL, &url);
	if (error != 0)
		return 0;
	error = bind_origin_of_url(&url, &to);
	net_url_release(&url);
	if (error != 0)
		return 0;

	/* The same origin, or two of the web of one site. */
	same = bind_origin_same(from, &to);
	if (same || from->kind != BIND_ORIGIN_TUPLE || to.kind != BIND_ORIGIN_TUPLE)
		return same;
	memset(&url, 0, sizeof(url));
	error = net_url_parse(to.text, strlen(to.text), NULL, &url);
	if (error != 0)
		return 0;
	same = net_site_same(from->text, &url);
	net_url_release(&url);

	/* Succeeded: whether the two are of one site is reported. */
	return same;
}

/* The name of a page's window as a string of its own (NULL: none, or no memory for it). */
static char *
view_page_name(
	const struct page *page)
{
	struct wb_buffer text;
	char *name;
	int error;

	/* The name in UTF-8. */
	name = NULL;
	wb_buffer_init(&text);
	error = bind_window_target_name(page->window, &text);
	if (error == 0 && text.length != 0)
		name = strdup(wb_buffer_string(&text));
	wb_buffer_release(&text);

	/* Succeeded: the name, when the window has one, is reported. */
	return name;
}

/* Keeps a page's window name for the step of the history it is left at. */
static void
view_name_keep(
	struct browser_view *view,
	const struct page *page,
	size_t index)
{
	/* The name the step was left with before gives place to the one now. */
	free(view->history_name[index]);
	view->history_name[index] = view_page_name(page);
}

/* Marks the published page as shown in the window registry so delivery resumes. */
static void
view_opener_shown(
	struct browser_view *view)
{
	struct view_frames *frames;

	/* Only own-thread views join the registry. */
	if (view->front == NULL)
		return;

	/* Clears the pending address and resumes delivery on this window's row. */
	view->opener_page = NULL;
	frames = view_front_frames(view->front);
	opener_shown(view->instance->openers, frames);
}

/* Tells the window registry where the document shown is now and how many entries its history has. */
static void
view_opener_place(
	struct browser_view *view)
{
	struct view_frames *frames;
	struct view_reach reach;
	struct page_opener seen;
	struct wb_buffer url;
	const char *address;
	uint64_t entries;
	uint32_t steps;
	int differs;
	int error;

	/* Only own-thread views join the registry, and only a page shown has a place. */
	if (view->front == NULL || view->page == NULL)
		return;

	/* The address of the document shown, as its scripts left it. */
	wb_buffer_init(&url);
	address = NULL;
	error = view_opener_url(view->page->base, &url);
	if (error == 0)
		address = wb_buffer_string(&url);

	/*
	 * The registry gives the address to whoever has the origin the document was published with.  An address of
	 * another one (a page read at once, published with the URL asked for, that a redirect took elsewhere) is told
	 * as about:blank.
	 */
	if (address != NULL) {
		memset(&seen, 0, sizeof(seen));
		view_opener_origin(address, &seen);
		differs = strcmp(seen.origin, view->page->opener.origin);
		if (differs != 0)
			address = "about:blank";
	}

	/* The entries of the history, the one shown among them. */
	view_history_reach(view, &reach);
	entries = (uint64_t)reach.before + 1U + (uint64_t)reach.after;
	steps = UINT32_MAX;
	if (entries < UINT32_MAX)
		steps = (uint32_t)entries;

	frames = view_front_frames(view->front);
	opener_place(view->instance->openers, frames, address, steps);
	wb_buffer_release(&url);
}

/*
 * Makes the document that arrived the page shown, in a new page at its
 * final URL; a page that could not be made is reported and the page shown
 * stays.  The load's location goes.
 *
 * pdf is the response's body of a PDF, which the page's viewer takes over,
 * or NULL; the response's policies are not the viewer's (it fetches nothing
 * and runs no script, in a sandbox of its own).  So a PDF's response takes
 * no effect through them: neither its Refresh header nor its status is
 * applied to the page.
 */
static void
view_commit_document(
	struct browser_view *view,
	const unsigned char *bytes,
	size_t length,
	const char *url,
	const char *mime,
	size_t mime_length,
	struct wb_buffer *pdf)
{
	struct page *page;
	char *path;
	char *plain;
	size_t history_index;
	int parted;
	int finish;
	int step;
	int error;

	/* The load's location and how it joins the history, taken from the view. */
	path = view->pending_path;
	step = view->pending_step;
	history_index = view->pending_index;
	view->pending_path = NULL;

	/* A new page, which knows whether its document may be kept, in the sandbox the document's headers set. */
	plain = NULL;
	error = view_url_plain(url, &plain);
	if (error == 0)
		error = view_make_page(view, view->pending_began_us, &page);
	if (error == 0) {
		page->no_store = view->arrived_no_store;
		page->posted = view->arrived_posted;
		page->opener = view->arrived_opener;
		page->text_arrival = view->pending_text_arrival;
		page_sandbox_add(page, view->arrived_sandbox);

		/* The Content-Security-Policies its response's headers carry, read before its first script runs. */
		if (pdf == NULL)
			error = page_policy_install(page->window, view->arrived_status, view->arrived_headers, view->arrived_headers_length, plain);

		/* A PDF's viewer reads its own fragment, so only a document takes what the one before it kept. */
		if (pdf == NULL)
			view_restore_give(view, page, view->pending_reload, plain, step, history_index, 1, view->pending_entry);
		view_history_give(view, page, step, history_index);
		if (error == 0) {
			page_navigation_timing(page->window, plain, view->arrived_status, mime, mime_length, length, &view->arrived_timing,
			    view_navigation_type(step, view->pending_revalidate));
		}
		if (error == 0)
			error = page_set_referrer(page, view->pending_referrer, view->pending_referrer_policy, plain);
		if (error != 0)
			page_destroy(page);
	}
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	free(view->pending_referrer);
	view->pending_referrer = NULL;
	free(plain);

	/* The document, at its final URL: a PDF's viewer, or the parse (an HTML one waits for its style sheets without blocking). */
	finish = 0;
	if (error == 0) {
		parted = view_opener_publish(view, page, url);
		view_name_give(view, page, step, history_index, url, parted);
		view->opener_running = page;
		if (pdf != NULL)
			error = page_load_pdf(page, pdf, url);
		else
			error = page_load_begin(page, bytes, length, url, mime, mime_length, &finish);
		view->opener_running = NULL;
		if (error != 0)
			page_destroy(page);
	}

	/* A parser that waits for a script goes on as a document parsed as it came does, all of its bytes there. */
	if (error == 0 && finish == PAGE_LOAD_PARSING) {
		view_parse_discard(view);
		view->parsing_url = strdup(url);
		if (view->parsing_url == NULL) {
			page_destroy(page);
			error = ENOMEM;
		} else {
			view->parsing = page;
			view->parsing_pieces = 0;
			view->source_complete = 1;
			view->pending_step = step;
			view->pending_index = history_index;
			view->pending_path = path;
			return;
		}
	}
	if (error == 0 && finish) {
		view->finishing_url = strdup(url);
		if (view->finishing_url == NULL) {
			page_destroy(page);
			error = ENOMEM;
		}
	}
	if (error == 0 && finish) {
		view->finishing = page;
		view->finishing_step = step;
		view->finishing_index = history_index;
		view->finishing_since = view_clock();
		view->pending_path = path;
		view_finish_check(view);
		return;
	}

	/* The new page is shown; a page that could not be made is reported. */
	if (error == 0)
		error = view_show_page(view, page, url, step, history_index);

	/* Allocation failures during commit also reach the caller's failure callback. */
	if (error != 0)
		view_failed(view, url, error, "");
	free(path);
}

/*
 * Keeps the page left at a step of the history for Back and Forward, the
 * oldest kept one going when there are too many; a page that may not be
 * kept (its document came with no-store, it plays media, a script of it
 * was stopped, a script it inserted has yet to come or run, which
 * would run while the page is put away, a worker of it is busy, or a
 * message port of the view reaches another view's window) goes at once.
 */
static void
view_keep(
	struct browser_view *view,
	struct page *page,
	size_t index)
{
	struct view_kept *kept;
	struct vm_agent *began;
	size_t slot;
	int error;
	int stopped;
	int let_go;
	int rests;
	int bridged;

	/*
	 * A page that may not be kept is unloaded and goes (a failure of its
	 * listeners does not keep it); a page whose script was stopped runs no
	 * more script, so it goes without its unload.  A page holding or waiting
	 * for a Web Lock is let go too, so that others are not held up by it, and
	 * one whose workers are busy, or too many, so that they do not go on
	 * while it is not shown.
	 */
	view_name_keep(view, page, index);
	stopped = bind_window_was_terminated(page->window);
	let_go = page->no_store || page->media.count != 0 || stopped || page_scripts_unfinished(page) ||
	    bind_windows_event_sources(page->window, page->windows) || bind_windows_holds_locks(page->window, page->windows);

	/*
	 * A page whose message port reaches another view's window is let go too:
	 * put away it would take nothing, and what the other window posts would
	 * pile up on the port while that window could not tell it had gone.
	 */
	if (!let_go)
		let_go = view_bridged(view);

	/*
	 * The workers of a page that may be kept are put away before it hears
	 * pagehide, so that what its handlers send them waits until the page is
	 * shown again and does not set them to work.
	 */
	if (!let_go) {
		rests = view_workers_rest(view_page_workers(view), page->window->number);
		let_go = !rests;
	}
	if (let_go) {
		if (!stopped) {
			(void)page_unload(page);
			view_name_keep(view, page, index);
			view_left_hold(view, page, index);
		}
		page_destroy(page);
		return;
	}

	/*
	 * The page hears that it is put away for the history (a failure leaves
	 * it kept all the same, but a script of it or of its frames that was
	 * stopped); in a view of its own threads its handlers have a second,
	 * after which they are stopped and the page is not kept.  The deadline
	 * is set inside a task, as the dispatch of an event begins a task of
	 * its own that would clear one set before.
	 */
	began = NULL;
	if (view->front != NULL) {
		began = vm_agent_unit_begin(view_front_agent(view->front), 0);
		vm_agent_set_deadline(view_front_agent(view->front), VIEW_UNLOAD_MS);
	}
	error = page_page_transition(page, "pagehide", 1);
	if (view->front != NULL) {
		vm_agent_clear_deadline(view_front_agent(view->front));
		vm_agent_unit_end(began);
	}
	stopped = bind_window_was_terminated(page->window);
	if (stopped || error == VM_TERMINATED) {
		page_destroy(page);
		return;
	}

	/* A push or a history.go() of its pagehide is not carried out: the step away under way wins. */
	(void)bind_take_history_pushed(page->window);
	(void)bind_take_history_go(page->window);

	/*
	 * The step of the page shown takes the URL its scripts gave it last (in
	 * the same turn as the step away, or in its pagehide), so that the page
	 * comes back for that step.
	 */
	if (page == view->page && index == view->history_index)
		(void)view_update_location(view);

	/* The step holds what a document loaded again takes, should the page be let go before the step is gone to. */
	view_name_keep(view, page, index);
	view_left_hold(view, page, index);

	/*
	 * A worker made while pagehide was heard is put away too, unless it is
	 * still at work: then the page goes, as it does when pagehide sent a
	 * port to another view's window.
	 */
	rests = view_workers_rest(view_page_workers(view), page->window->number);
	bridged = view_bridged(view);
	if (!rests || bridged) {
		page_destroy(page);
		return;
	}

	/*
	 * A page put away runs nothing: its iframes' threads end (they are made again when it is shown again), and what its
	 * requests bring is held until then.  The fingers that are down are no longer its.
	 */
	page_frames_suspend(page);

	/* Its iframes' frames have ended and give no more activation; a page put away hears none. */
	bind_window_activation_hear(page->window, 0);
	page_pdf_suspend(page);
	page_pointer_put_away(page);
	page->put_away = 1;

	/* Its sound stops where it is, its contexts' time with it. */
	bind_web_audio_put_away(page, 1);

	/* Room, made by letting the oldest go, and a page kept before for the same step goes too. */
	for (slot = view->kept_count; slot > 0; slot--) {
		if (view->kept[slot - 1U].index == index)
			view_kept_remove(view, slot - 1U, 1);
	}
	if (view->kept_count == VIEW_KEPT_MAX)
		view_kept_remove(view, 0, 1);

	/* The page as it is left. */
	kept = &view->kept[view->kept_count++];
	kept->page = page;
	kept->index = index;
	kept->scroll_y = view->scroll_y;
	kept->device_scale = view->device_scale;
	kept->page_epoch = view->page_epoch;
	kept->left_at = view_clock();
}

/* The workers of a view's pages (NULL: a view without threads of its own has none). */
static struct view_workers *
view_page_workers(
	struct browser_view *view)
{
	/* Only a view with threads of its own has workers. */
	if (view->front == NULL)
		return NULL;

	/* Succeeded: they are kept with the front's frames. */
	return view_remotes_workers(view_frames_remotes(view_front_frames(view->front)));
}

/* Takes a kept page out of the list, destroying it when asked. */
static void
view_kept_remove(
	struct browser_view *view,
	size_t slot,
	int destroy)
{
	/* The page, when it goes. */
	if (destroy)
		page_destroy(view->kept[slot].page);

	/* The later ones close up. */
	memmove(view->kept + slot, view->kept + slot + 1U, (view->kept_count - slot - 1U) * sizeof(view->kept[0]));
	view->kept_count--;
}

/*
 * Shows again the page kept for a step of the history, as it was left: its
 * document, its scroll, and its clock going on from when it was left (its
 * timers did not run meanwhile), then the responses its scripts' requests
 * brought meanwhile; the page shown is kept in its turn.  A load under way
 * stops.  Returns ENOENT when no page is kept for the step (or the one kept
 * had more responses come than it could hold, and goes), ENOMEM.
 */
static int
view_restore(
	struct browser_view *view,
	size_t index)
{
	struct view_kept kept;
	struct page_transition_carried *carried;
	size_t slot;
	char *copy;
	int parted;
	int lost;
	int error;

	/* The page kept for the step, whose location is still the step's and which holds all its responses. */
	for (slot = 0; slot < view->kept_count; slot++) {
		if (view->kept[slot].index == index)
			break;
	}
	if (slot == view->kept_count || view->page == NULL)
		return ENOENT;

	/* A PDF whose bytes were given up for others has to be read again. */
	lost = page_pdf_lost(view->kept[slot].page);
	if (view->kept[slot].page->base == NULL || strcmp(view->kept[slot].page->base, view->history[index]) != 0 ||
	    view->kept[slot].page->held_over || lost) {
		view_kept_remove(view, slot, 1);
		return ENOENT;
	}
	copy = strdup(view->history[index]);
	if (copy == NULL)
		return ENOMEM;

	/* A load under way stops; the page comes out of the list. */
	view_stop_load(view, 1);
	kept = view->kept[slot];
	view_kept_remove(view, slot, 0);

	/* Its iframes get their threads again; a page whose iframes cannot is loaded again instead. */
	error = page_frames_resume(kept.page);
	if (error != 0) {
		page_frames_suspend(kept.page);
		page_destroy(kept.page);
		free(copy);
		return ENOENT;
	}
	page_pdf_resume(kept.page);

	/* A question of sending the left page's POST again is over. */
	view_resubmit_drop(view);

	/* Its workers go on from where they stopped. */
	view_workers_thaw(view_page_workers(view), kept.page->window->number);

	/* The atlas's glyphs are the page shown's (under the drawing lock); that page is kept in its turn. */
	wb_mutex_lock(&view->render_lock);

	if (view->gpu_open) {
		paint_gpu_forget_glyphs(&view->gpu);
		paint_gpu_forget_layers(&view->gpu);
	}

	wb_mutex_unlock(&view->render_lock);
	view_fullscreen_left(view);
	view_clipboard_abandon(&view->clipboard, view, view->page, &view->callbacks);
	if (view->page != NULL)
		page_files_abandon(view->page);
	view_history_mark(view, 0);

	/* A page kept for back and forward comes without a redirect this time, which the pageswap of the page left goes by. */
	kept.page->opener.cross_redirected = 0;
	carried = view_page_swap(view, kept.page, VIEW_SWAP_TRAVERSE);
	view_keep(view, view->page, view->history_index);

	/* The page comes back with the view's focus, its scroll, and its clock going on from where it stopped. */
	(void)page_window_focus(kept.page, view->has_focus);
	page_text_mode(kept.page, view->text_mode);
	view_page_adopt(view, kept.page);
	view->page = kept.page;
	if (carried != NULL)
		(void)page_transition_arrive(kept.page, carried);

	/* A page kept for back and forward comes without a redirect this time. */
	kept.page->opener.redirected = 0;
	kept.page->opener.hop_policy = 0;
	parted = view_opener_publish(view, kept.page, kept.page->base);
	if (parted)
		(void)page_set_window_name(kept.page, "");
	view_opener_shown(view);
	view_clipboard_shown(&view->clipboard);
	view->press_button = -1;
	view->press_frame = 0;
	(void)view_focus_settle(view);
	view->page_serial++;
	view->page_epoch = kept.page_epoch + (view_clock() - kept.left_at);
	view_page_time_sync(view);
	free(view->path);
	view->path = copy;
	view->scroll_y = kept.scroll_y;
	if (kept.device_scale > 0.0 && kept.device_scale != view->device_scale)
		view->scroll_y = (layout_unit)((double)kept.scroll_y * view->device_scale / kept.device_scale);
	view->overscroll_y = 0;
	view->history_index = index;

	/* A page kept for the history shown again is a navigation of its own: its marks start over. */
	view_stats_navigation(&view->stats);

	/* Its title, then the caller hears of it and draws it. */
	wb_buffer_clear(&view->title);
	(void)page_title(view->page, &view->title);
	view->title_generation = view->page->document->generation;
	if (view->callbacks.committed != NULL)
		view->callbacks.committed(view->callbacks.context, view);
	view_redraw(view);

	/* Its document learns the entries around it now, and the step holds nothing for another one. */
	view_history_give(view, view->page, VIEW_STEP_KEEP, index);
	view_opener_place(view);
	view_left_release(view, view->history_index);

	/* A page kept while the view's state was another takes the view's now, before it hears that it is shown. */
	view_page_visible(view, view->page);

	/* Its sound goes on from where it stopped. */
	bind_web_audio_put_away(view->page, 0);

	/* The page hears that it is shown again from the pages kept for the history, then what its requests and its writes of the clipboard brought meanwhile. */
	(void)page_page_transition(view->page, "pageshow", 1);
	bind_window_reveal_show(view->page->window);
	page_bring_back(view->page);
	view_clipboard_resume(&view->clipboard, view->page);

	/* Succeeded: the page is shown again. */
	return 0;
}

/*
 * Shows the document that waits for its style sheets once none is on its
 * way (or it waited VIEW_SHEETS_WAIT_MS): its scripts after the parse run
 * and its load events fire first.  A failure is reported and the page
 * shown stays.
 */
static void
view_finish_check(
	struct browser_view *view)
{
	struct page *page;
	char *path;
	char *url;
	size_t history_index;
	int pending;
	int step;
	int error;

	/* The document that arrived is parsed as far as what came allows; at its end it is the one that waits. */
	view_parse_advance(view);

	/* Nothing waits, its timers run now (it waits for the next call), or its sheets are still on their way. */
	if (view->finishing == NULL || view->finishing == view->parsing_feeding)
		return;
	pending = page_sheets_blocking(view->finishing);
	if (pending && view_clock() - view->finishing_since < VIEW_SHEETS_WAIT_MS)
		return;

	/* The modules the parser queued are waited for as they come (each fetch's end walks on). */
	if (page_modules_fetching(view->finishing))
		return;

	/* The page and its load, taken from the view (the scripts may start another load). */
	page = view->finishing;
	url = view->finishing_url;
	step = view->finishing_step;
	history_index = view->finishing_index;
	path = view->pending_path;
	view->finishing = NULL;
	view->finishing_url = NULL;
	view->pending_path = NULL;

	/* The rest of its loading, then it is shown; a failure is reported. */
	error = page_load_finish(page);
	if (error != 0)
		page_destroy(page);
	if (error == 0)
		error = view_show_page(view, page, url, step, history_index);
	if (error != 0)
		view_failed(view, url, error, "");
	free(url);
	free(path);
}

/*
 * Starts fetching the web scripts and style sheets a document names, and
 * starts the parse of the document into a page (kept in view->parsing, with
 * its URL) that view_parse_advance feeds as they come.  prefetch_waiting says
 * how many were started; view->parsing stays NULL when the document names
 * none (it need not wait).  Returns 0, or an error (memory, or a document the
 * page cannot start: the caller reads it at once).
 */
static int
view_prefetch_start(
	struct browser_view *view,
	const unsigned char *bytes,
	size_t length,
	const char *url,
	const char *mime,
	size_t mime_length)
{
	int error;

	/* Nothing waits yet. */
	view_prefetch_clear(view);

	/* The scripts and sheets the document names (a failure to scan leaves the parser to read them). */
	page_scan_init(&view->scan);
	view->scanning = 1;
	error = page_scan_policy(&view->scan, view->arrived_headers, view->arrived_headers_length, url);
	if (error == 0)
		error = page_scan_feed(&view->scan, url, bytes, length, 1);

	/* None: the document need not wait. */
	if (error != 0 || view->scan.locations.count == 0) {
		view_prefetch_clear(view);
		return error;
	}

	/* A fetch for each one, before the page is made (its requests need not wait for the realm). */
	error = view_prefetch_send(view, url);

	/* The page the document is parsed into, which has all of it. */
	view->source_complete = 1;
	if (error == 0)
		error = view_prefetch_page(view, bytes, length, url, mime, mime_length);

	/* Without memory or a page the requests go, and the parser reads what it needs at once. */
	if (error != 0) {
		view_prefetch_clear(view);
		return error;
	}

	/* The page has what it was made with. */
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	free(view->pending_referrer);
	view->pending_referrer = NULL;

	/* Succeeded: the document is parsed as they come. */
	return 0;
}

/*
 * Fetches the resources the scan of the document at url named since the last
 * call, and takes up the ones a later tag changed (a preload a script tag
 * names).  A page that parses already is told of the new ones.  Returns 0, or
 * ENOMEM (the caller lets them all go).
 */
static int
view_prefetch_send(
	struct browser_view *view,
	const char *url)
{
	struct net_send send;
	struct view_prefetch_script *script;
	struct wb_buffer header;
	struct bind_origin origin;
	struct net_url parsed;
	const char *named;
	const char *rules;
	char *location;
	size_t first;
	size_t taken;
	size_t count;
	size_t index;
	size_t step;
	size_t offset;
	int late;
	int policy;
	int error;

	/* The ones named before whose tag or need a later tag changed. */
	for (index = 0; index < view->prefetches.count; index++) {
		script = *(struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		late = *(const int *)wb_vector_at(&view->scan.late, script->entry);
		offset = *(const size_t *)wb_vector_at(&view->scan.offsets, script->entry);
		if (late != script->late)
			view_prefetch_promote(view, script, late, offset);
	}

	/* Nothing new. */
	taken = view->scan_taken;
	count = view->scan.locations.count;
	if (taken == count)
		return 0;

	/* The origin the document's requests are made from, as its page will have it (one its headers sandbox is opaque). */
	memset(&parsed, 0, sizeof(parsed));
	if ((view->arrived_sandbox & BIND_SANDBOX_ORIGIN) != 0 || net_url_parse(url, strlen(url), NULL, &parsed) != 0)
		bind_origin_opaque(&origin);
	else
		(void)bind_origin_of_url(&parsed, &origin);
	net_url_release(&parsed);

	/*
	 * A fetch for each new one; one that cannot start is left to the parser.
	 * The loader serves its requests in the order they come, so they go in the passes view_prefetch_pass tells, each of which walks the
	 * new ones once.
	 */
	first = view->prefetches.count;
	error = 0;
	for (step = 0; step < 3U * (count - taken); step++) {
		index = taken + step % (count - taken);
		if (view_prefetch_pass(*(const int *)wb_vector_at(&view->scan.late, index), *(const int *)wb_vector_at(&view->scan.kinds, index)) !=
		    step / (count - taken))
			continue;

		/* One the document's policy refuses is left to the parser, which tells of it at its tag. */
		if (*(const int *)wb_vector_at(&view->scan.refused, index) != 0)
			continue;

		/* The entry, which owns a copy of its location; without memory none more go. */
		named = *(const char *const *)wb_vector_at(&view->scan.locations, index);
		script = calloc(1, sizeof(*script));
		location = strdup(named);
		if (script == NULL || location == NULL) {
			free(script);
			free(location);
			error = ENOMEM;
			break;
		}

		/* Initializes the entry with view and location, and where its tag is. */
		script->view = view;
		script->location = location;
		script->entry = index;
		script->offset = *(const size_t *)wb_vector_at(&view->scan.offsets, index);
		script->late = *(const int *)wb_vector_at(&view->scan.late, index);
		script->cors = *(const int *)wb_vector_at(&view->scan.modes, index);
		script->kind = *(const int *)wb_vector_at(&view->scan.kinds, index);
		wb_buffer_init(&script->mime);
		wb_buffer_init(&script->headers);
		wb_buffer_init(&script->bytes);

		/* The view's list keeps it. */
		error = wb_vector_push(&view->prefetches, &script);
		if (error != 0) {
			free(location);
			free(script);
			break;
		}

		/* Its request; one that does not start leaves the parser to read it (the entry is dropped). */
		policy = *(const int *)wb_vector_at(&view->scan.policies, index);
		if (policy == 0)
			policy = net_http_referrer_policy_header(view->arrived_headers, view->arrived_headers_length);
		memset(&send, 0, sizeof(send));
		send.referrer = url;
		send.referrer_policy = policy;
		send.cookie_site = url;
		send.cookie_initiator = (view->arrived_sandbox & BIND_SANDBOX_ORIGIN) != 0 ? "null" : url;
		send.from_secure = strncmp(url, "https:", 6U) == 0;

		/* A redirect the document's policy does not allow is not followed; the tag then asks for it itself, and tells of it. */
		rules = *(const char *const *)wb_vector_at(&view->scan.rules, index);
		if (rules != NULL) {
			send.hop_check = bind_csp_hop_refused;
			send.hop_rules = rules;
		}

		/* A script's preload may never be used: it waits behind the others until the page needs it (page_preload_take). */
		send.speculative = script->late == PAGE_SCAN_PRELOAD && script->kind == NET_FETCH_SCRIPT;

		/* A crossorigin script is asked for as the CORS request the parser would make, and keeps the origin it was asked from. */
		wb_buffer_init(&header);
		if (script->cors != PAGE_CORS_NONE) {
			script->cors_origin = strdup(origin.text);
			error = script->cors_origin == NULL ? ENOMEM : page_script_cors_fill(origin.text, script->cors, location, &header, &send);
		}
		if (error == 0)
			error = page_net_fetch_send(view->loader, location, script->kind, &send, view_prefetch_arrived, script, &script->request);
		wb_buffer_release(&header);
		if (error != 0) {
			script->request = NULL;
			view->prefetches.count--;
			free(location);
			free(script->cors_origin);
			free(script);
			error = 0;
			continue;
		}

		/*
		 * One more the document waits for; the arrival of each lets the
		 * parse go on (view_parse_advance).
		 */
		if (script->late != PAGE_SCAN_PRELOAD)
			view->prefetch_waiting++;
	}
	/* A page that parses already hears of the new ones, those sent before a failure too. */
	if (view->parsing != NULL)
		view_prefetch_join(view, view->parsing, first);
	if (error != 0)
		return error;
	view->scan_taken = count;

	/* Succeeded: they are on their way. */
	return 0;
}

/*
 * Takes up a resource whose need or tag a later tag of the document changed:
 * a deferred script a parser script names too is needed by the parser, and a
 * preload a tag names is one the parse waits for and the page reads.
 */
static void
view_prefetch_promote(
	struct browser_view *view,
	struct view_prefetch_script *script,
	int late,
	size_t offset)
{
	int was;

	/* The new need and place. */
	was = script->late;
	script->late = late;
	script->offset = offset;

	/* One the parse waits for already, deferred or not. */
	if (was != PAGE_SCAN_PRELOAD)
		return;

	/* A preload on its way is now waited for, and no longer waits behind the others for its place. */
	if (!script->arrived) {
		view->prefetch_waiting++;
		net_request_urge(script->request);
	}

	/* The page's place for the preload becomes a resource fetched ahead. */
	if (view->parsing == NULL)
		return;
	page_prefetched_require(view->parsing, script->location, script->kind, script->cors);
	if (!script->arrived && script->pending == NULL && script->kind == NET_FETCH_SCRIPT && script->cors != PAGE_CORS_NONE)
		(void)page_add_prefetch_coming(view->parsing, script->location);
}

/*
 * Makes the page the document is parsed into, in the sandbox its headers set,
 * with its policies, referrer and navigation entry, its parse waiting for the
 * first text; it hears of the resources fetched ahead.  Returns 0 with
 * view->parsing, or an errno value.
 */
static int
view_prefetch_page(
	struct browser_view *view,
	const unsigned char *bytes,
	size_t length,
	const char *url,
	const char *mime,
	size_t mime_length)
{
	struct page *page;
	char *copy;
	char *plain;
	int parted;
	int pieces;
	int error;

	/* The page, and its parse. */
	page = NULL;
	copy = NULL;
	plain = NULL;
	pieces = 0;
	error = view_url_plain(url, &plain);
	if (error == 0)
		error = view_make_page(view, view->pending_began_us, &page);
	if (error == 0) {
		page->no_store = view->arrived_no_store;
		page->posted = view->arrived_posted;
		page->opener = view->arrived_opener;
		page->text_arrival = view->pending_text_arrival;
		page_sandbox_add(page, view->arrived_sandbox);

		/* The entries around the document in the history, and the Content-Security-Policies its response's headers carry and its referrer, before its first script runs. */
		view_restore_give(view, page, view->pending_reload, plain, view->pending_step, view->pending_index, 1, view->pending_entry);
		view_history_give(view, page, view->pending_step, view->pending_index);
		error = page_policy_install(page->window, view->arrived_status, view->arrived_headers, view->arrived_headers_length, plain);
		if (error == 0)
			view_navigation_timing(view, page, plain, mime, mime_length, length);
		if (error == 0)
			error = page_set_referrer(page, view->pending_referrer, view->pending_referrer_policy, plain);
		if (error == 0) {
			parted = view_opener_publish(view, page, url);
			view_name_give(view, page, view->pending_step, view->pending_index, url, parted);
			view->opener_running = page;
			error = page_load_start(page, bytes, length, url, mime, mime_length, &pieces);
			view->opener_running = NULL;
		}
		if (error != 0)
			page_destroy(page);
	}
	free(plain);
	if (error == 0) {
		copy = strdup(url);
		if (copy == NULL) {
			page_destroy(page);
			error = ENOMEM;
		}
	}
	if (error != 0)
		return error;
	view->parsing = page;
	view->parsing_url = copy;
	view->parsing_pieces = pieces;

	/* What came before the page was made goes to it now (the rest goes as it comes). */
	view_prefetch_join(view, page, 0);

	/* Succeeded: the page waits for its text. */
	return 0;
}

/* Tells the parsing page of the view's resources fetched ahead from the one at from on: what came, and what it waits for. */
static void
view_prefetch_join(
	struct browser_view *view,
	struct page *page,
	size_t from)
{
	struct view_prefetch_script *script;
	size_t index;

	/* Each one, in the order they were sent. */
	for (index = from; index < view->prefetches.count; index++) {
		script = *(struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		if (script->arrived)
			view_prefetch_hand(page, script);
		else if (script->late == PAGE_SCAN_PRELOAD)
			(void)page_add_prefetched_pending(page, script->location, script->kind, script->cors, script->cors_origin, &script->pending, &script->request);
		else if (script->kind == NET_FETCH_SCRIPT && script->cors != PAGE_CORS_NONE)
			(void)page_add_prefetch_coming(page, script->location);
	}
}

/*
 * Tells in which pass a resource the document names is fetched ahead, given
 * late and kind as page_scan_scripts gives them: first the ones the parse or
 * the first paint waits for (the parser's scripts and the style sheets), then
 * the ones the end of the parse needs (the deferred and the module scripts)
 * and the preloaded sheets and fonts, in the order the document names them,
 * last the preloaded scripts and modules, which only a later script or a
 * module's imports may use.
 */
static size_t
view_prefetch_pass(
	int late,
	int kind)
{
	/* What the parse or the first paint waits for. */
	if (late == 0)
		return 0;

	/* A preloaded script or module. */
	if (late == PAGE_SCAN_PRELOAD && kind == NET_FETCH_SCRIPT)
		return 2;

	/* What the end of the parse needs, and a preloaded sheet or font. */
	return 1;
}

/* The loader's callback for a script or a sheet fetched ahead: its result goes to the page that parses, and the parse goes on at the next turn. */
static void
view_prefetch_arrived(
	void *context,
	struct net_request *request)
{
	struct view_prefetch_script *script;
	struct page_prefetched *pending;
	const struct net_response *response;
	const unsigned char *bytes;
	const char *url;
	size_t length;
	int kept;
	int error;

	/* The request is over: its error, or its body (of any status, as reading it at once gives) with the status and the type a sheet is checked by. */
	script = context;
	script->request = NULL;
	net_request_timing(request, &script->timing);
	error = page_net_result(request, &bytes, &length, &url);
	if (error == 0) {
		response = net_request_response(request);
		script->status = response->status;
		script->origin_changes = response->origin_changes;
		script->origin_tainted = response->origin_tainted;
		error = wb_buffer_append(&script->mime, response->content_type.data, response->content_type.length);
		if (error == 0 && response->headers.length != 0)
			error = wb_buffer_append(&script->headers, response->headers.data, response->headers.length);
	}
	if (error == 0) {
		script->final_url = strdup(url);
		if (script->final_url == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = wb_buffer_append(&script->bytes, bytes, length);
	script->error = error;

	/* One fewer to wait for (a preload is not waited for). */
	script->arrived = 1;
	if (script->late != PAGE_SCAN_PRELOAD)
		script->view->prefetch_waiting--;

	/*
	 * A preload the page keeps a place for fills it, which takes what it
	 * brought.  The script waiting for it goes on, and may start a new load
	 * that lets the view's lists go: one kept for its page leaves the view's
	 * preloads first and goes after; one of the load under way is not
	 * touched after.
	 */
	if (script->pending != NULL) {
		pending = script->pending;
		kept = view_prefetch_unkeep(script->view, script);
		view_prefetch_record(pending->page, script);
		page_prefetched_fill(pending, &script->final_url, error, script->status, &script->mime, &script->headers, &script->bytes, script->origin_changes, script->origin_tainted);
		if (kept)
			view_prefetch_free_one(script);
		return;
	}

	/* The page's table keeps it from here; before the page is made the entry keeps it (view_prefetch_start hands it over). */
	if (script->view->parsing != NULL)
		view_prefetch_hand(script->view->parsing, script);
}

/* Records a resource fetched ahead that came without an error in the resource timeline of the page that takes it (NULL: none yet). */
static void
view_prefetch_record(
	struct page *page,
	const struct view_prefetch_script *script)
{
	const char *initiator;

	/* A failed fetch makes no entry. */
	if (page == NULL || script->error != 0)
		return;

	/* A preload or a sheet is a link; a script the parse waits for is a script. */
	initiator = "link";
	if (script->late != PAGE_SCAN_PRELOAD && script->kind == NET_FETCH_SCRIPT)
		initiator = "script";
	page_resource_timing(page, initiator, script->location, script->final_url, script->origin_changes, script->status, (const char *)script->headers.data,
	    script->headers.length, (const char *)script->mime.data, script->mime.length, script->bytes.length, &script->timing, script->late == 0);
}

/* Gives the page the result of a resource fetched ahead (without memory for that the parser reads it at once), and lets the entry's copy go. */
static void
view_prefetch_hand(
	struct page *page,
	struct view_prefetch_script *script)
{
	view_prefetch_record(page, script);
	(void)page_add_prefetched(page, script->location, &script->final_url, script->error, script->status, &script->mime, &script->headers, &script->bytes,
	    script->origin_changes, script->origin_tainted, script->late == PAGE_SCAN_PRELOAD, script->kind, script->cors, script->cors_origin);
	wb_buffer_release(&script->mime);
	wb_buffer_release(&script->headers);
	wb_buffer_release(&script->bytes);
}

/*
 * Tells whether a resource fetched ahead for the document that is parsed has
 * come and waits for its callback (view_prefetch_arrived), which a round that
 * ran out of its time left to the next one.
 */
static int
view_prefetch_waiting(
	const struct browser_view *view)
{
	const struct view_prefetch_script *script;
	size_t index;
	int ended;

	/* Any whose request ended and that the page does not have. */
	for (index = 0; index < view->prefetches.count; index++) {
		script = *(const struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		if (script->arrived || script->request == NULL)
			continue;
		ended = net_request_ended(script->request);
		if (ended)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Tells how far the parse of the document that arrived can go with what came:
 * the offset of the first tag of a script or a sheet the parser needs when it
 * reaches it that has not come (the document's length when none is missing).
 * *complete says that all came, the deferred scripts too (the parse can end).
 * Text that cannot be fed in pieces is fed once all came.
 */
static size_t
view_parse_cut(
	const struct browser_view *view,
	int *complete)
{
	const struct view_prefetch_script *script;
	size_t cut;
	size_t index;

	/* The whole document, or as far as what came is read, until a resource that has not come. */
	cut = view->parsing->parse_source.length;
	*complete = 1;
	if (!view->source_complete) {
		*complete = 0;
		cut = view->arrival_cut;
	}
	for (index = 0; index < view->prefetches.count; index++) {
		script = *(const struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		if (script->arrived || script->late == PAGE_SCAN_PRELOAD)
			continue;
		*complete = 0;
		if (!script->late && script->offset < cut)
			cut = script->offset;
	}

	/* Text that is read only as a whole waits for all of them. */
	if (!view->parsing_pieces && !*complete)
		cut = 0;
	return cut;
}

/*
 * Tells how much of the document that can be fed (up to cut) is fed at once:
 * while a resource fetched ahead has not come, up to the tag of the next one,
 * so that what comes during the feed is handed over soon; else all of it.
 */
static size_t
view_parse_piece(
	const struct browser_view *view,
	size_t cut)
{
	const struct view_prefetch_script *script;
	size_t piece;
	size_t index;
	int coming;

	/* Text that is read only as a whole. */
	if (!view->parsing_pieces)
		return cut;

	/* The first tag after what was fed, and whether anything is to come. */
	piece = cut;
	coming = 0;
	for (index = 0; index < view->prefetches.count; index++) {
		script = *(const struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		if (!script->arrived && script->request != NULL)
			coming = 1;
		if (script->offset > view->parsing->parse_fed && script->offset < piece)
			piece = script->offset;
	}

	/* Everything came: nothing would be handed over between the pieces. */
	if (!coming)
		return cut;

	/* Succeeded: up to that tag. */
	return piece;
}

/* Tells whether the parse of the document that arrived has something to do now: more of it to feed, or its end. */
static int
view_parse_due(
	const struct browser_view *view)
{
	size_t cut;
	int complete;
	int blocked;

	/* None parses, or a feed is under way. */
	if (view->parsing == NULL || view->parsing_feeding != NULL)
		return 0;

	/* An aborted parse has nothing more to wait for: its end is due. */
	if (view->parsing->parse_aborted)
		return 1;

	/* One that waits for a script goes on when the script ran. */
	blocked = page_parse_blocked(view->parsing);
	if (blocked)
		return 0;

	/* Text that came and was not fed, or all of it fed and everything came. */
	cut = view_parse_cut(view, &complete);
	if (cut > view->parsing->parse_fed)
		return 1;
	return complete && cut == view->parsing->parse_source.length;
}

/*
 * Goes on with the parse of the document that arrived as far as what came
 * allows (its scripts run as the parser reaches them), and ends it once all
 * came: the document then waits for its sheets like a parsed one
 * (view_finish_check).  A failure is reported and the page shown stays.
 */
static void
view_parse_advance(
	struct browser_view *view)
{
	struct page *page;
	char *path;
	char *url;
	size_t cut;
	int complete;
	int waiting;
	int blocked;
	int error;

	/* Nothing parses; or a feed is under way, whose scripts reached here again (the feed goes on by itself, and a page that arrived meanwhile waits for the next call). */
	if (view->parsing == NULL || view->parsing_feeding != NULL)
		return;
	page = view->parsing;

	/*
	 * What came for it is handed over first, by the rounds after this one: a
	 * large script or a sheet is parsed on another thread meanwhile, which
	 * would only begin after a feed that may run to the document's end.
	 */
	waiting = view_prefetch_waiting(view);
	if (waiting && !page->parse_aborted)
		return;
	view->parsing_feeding = page;
	error = 0;

	/* Its scripts read its clock as it is now. */
	page_advance_time(page, view_since(view->open_epoch));

	/* Feeds what can be fed (what came during a feed may allow more). */
	for (;;) {
		/* A stop aborted the parse: it ends at once, without waiting for the resources fetched ahead or the rest of the document. */
		if (page->parse_aborted) {
			if (view->pending != NULL) {
				page_net_cancel(view->pending);
				view->pending = NULL;
				view_arrival_reset(view);
			}
			view->source_complete = 1;
			error = page_load_end(page);
			break;
		}

		/* A parser that waits for a script is fed no more, and not ended, until the script ran. */
		blocked = page_parse_blocked(page);
		if (blocked)
			break;
		cut = view_parse_cut(view, &complete);
		if (cut > page->parse_fed) {
			error = page_load_feed(page, view_parse_piece(view, cut));
			if (error != 0 || view->parsing != page)
				break;

			/* What came during the feed is handed over before it goes on. */
			waiting = view_prefetch_waiting(view);
			if (waiting && !page->parse_aborted)
				break;
			continue;
		}

		/* The end, once the document's text is fed to its end and everything came. */
		if (complete && cut == page->parse_source.length)
			error = page_load_end(page);
		break;
	}
	view->parsing_feeding = NULL;

	/* A stop or a new load in the feed let the page go: it goes now (that was reported). */
	if (view->parsing != page) {
		if (view->parsing_dead == page) {
			view->parsing_dead = NULL;
			page_destroy(page);
		}
		return;
	}

	/* A failure: the page goes, and the caller hears of it. */
	if (error != 0) {
		url = view->parsing_url;
		view->parsing_url = NULL;
		view->parsing = NULL;
		path = view->pending_path;
		view->pending_path = NULL;
		if (view->pending != NULL) {
			page_net_cancel(view->pending);
			view->pending = NULL;
			view_arrival_reset(view);
		}
		page_destroy(page);
		view_prefetch_clear(view);
		view_failed(view, url, error, "");
		free(url);
		free(path);
		return;
	}

	/* Not at its end: it goes on when more comes. */
	if (page->parser != NULL)
		return;

	/* Parsed: it waits for its sheets, which the scripts after the parse wait for (the resources fetched ahead were handed to the page). */
	view->finishing = page;
	view->finishing_url = view->parsing_url;
	view->finishing_step = view->pending_step;
	view->finishing_index = view->pending_index;
	view->finishing_since = view_clock();
	view->parsing = NULL;
	view->parsing_url = NULL;
	view_prefetch_clear(view);
}

/* Lets the document that is parsed go, with its page. */
static void
view_parse_discard(
	struct browser_view *view)
{
	if (view->parsing == NULL)
		return;

	/* Its feed is under way: it goes when the feed returns (view_parse_advance); a page that is not being fed goes now. */
	if (view->parsing == view->parsing_feeding) {
		/* The rest of its scripts must not run. */
		(void)page_parse_abort(view->parsing);
		view->parsing_dead = view->parsing;
		view->parsing = NULL;
		free(view->parsing_url);
		view->parsing_url = NULL;
		return;
	}
	page_destroy(view->parsing);
	view->parsing = NULL;
	free(view->parsing_url);
	view->parsing_url = NULL;
}

/*
 * Runs the timers due of the document being parsed or waiting for its
 * sheets, on its own clock: the event loop goes on while it waits for what
 * it names.  A stop or a new load in them lets the page go as in its feed
 * (view_parse_advance).
 */
static void
view_parse_timers(
	struct browser_view *view)
{
	struct page *page;
	int error;

	/* None parses or waits, or its feed is under way (the round after it runs them). */
	page = view->parsing != NULL ? view->parsing : view->finishing;
	if (page == NULL || view->parsing_feeding != NULL)
		return;
	view->parsing_feeding = page;
	error = page_set_time(page, view_since(view->open_epoch));
	view->parsing_feeding = NULL;

	/* A stop or a new load in a timer let the page go: it goes now. */
	if (view->parsing != page && view->finishing != page) {
		if (view->parsing_dead == page) {
			view->parsing_dead = NULL;
			page_destroy(page);
		}
		return;
	}

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error != 0 && error != VM_TERMINATED && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* A stop in a timer aborted the parse: it ends now, rather than when a script it waited for arrives. */
	if (view->parsing == page && page->parse_aborted)
		view_parse_advance(view);
}

/* Reports in how many milliseconds the next timer of the document being parsed or waiting for its sheets, or a script of it that was prepared, is due (-1: none). */
static int
view_parse_timeout(
	const struct browser_view *view)
{
	struct page *page;
	double due;
	double wait;

	/* None parses or waits. */
	page = view->parsing != NULL ? view->parsing : view->finishing;
	if (page == NULL)
		return -1;

	/* A script of it that was prepared on a parse thread runs with the timers. */
	if (page_scripts_prepared_ready(page))
		return 0;

	/* It has no timer. */
	if (!page_next_timer(page, &due))
		return -1;

	/* Its time to go, on its own clock. */
	wait = due - view_since(view->open_epoch);
	if (wait < 0.0)
		wait = 0.0;
	if (wait > VIEW_WAIT_MAX)
		wait = VIEW_WAIT_MAX;
	return view_wait_ceil(wait);
}

/*
 * Tells whether a script that came is being prepared on a parse thread in a
 * page whose timers a wait for the network runs (view_settle_network), and
 * the script with them: the document being parsed or waiting for its sheets,
 * or the page shown until its first settle.
 */
static int
view_scripts_preparing(
	const struct browser_view *view)
{
	const struct page *page;

	/* The document being made. */
	page = view->parsing != NULL ? view->parsing : view->finishing;
	if (page != NULL && page_scripts_preparing(page))
		return 1;

	/* The page shown, whose own settle runs them later on. */
	page = view->page;
	if (page != NULL && !page->settle_based && page_scripts_preparing(page))
		return 1;

	/* None. */
	return 0;
}

/*
 * Runs the timers due of the page shown while its requests are waited for
 * (view_settle_network), on the clock the window's round keeps for it, until
 * its first settle puts it on its own clock: a script's request on its way
 * does not hold back the timers that are due meanwhile, as in the window.
 */
static void
view_shown_timers(
	struct browser_view *view)
{
	struct page *page;
	int error;

	/* No page is shown, or its settle runs its timers. */
	page = view->page;
	if (page == NULL || page->settle_based)
		return;

	/* The timers due by now, in the page's own time. */
	error = page_set_time(page, view_since(view->page_epoch));

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error != 0 && error != VM_TERMINATED && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
}

/* Reports in how many milliseconds the next timer of the page shown, or a script of it that was prepared, is due for view_shown_timers (-1: none). */
static int
view_shown_timeout(
	const struct browser_view *view)
{
	const struct page *page;
	double due;
	double wait;

	/* No page is shown, or its settle runs its timers. */
	page = view->page;
	if (page == NULL || page->settle_based)
		return -1;

	/* A script that was prepared on a parse thread runs with the timers. */
	if (page_scripts_prepared_ready(page))
		return 0;

	/* It has no timer. */
	if (!page_next_timer(page, &due))
		return -1;

	/* Its time to go, on its own clock. */
	wait = due - view_since(view->page_epoch);
	if (wait < 0.0)
		wait = 0.0;
	if (wait > VIEW_WAIT_MAX)
		wait = VIEW_WAIT_MAX;
	return view_wait_ceil(wait);
}

/*
 * Lets the resources fetched ahead for the load go, cancelling the requests
 * still running, but the preloads a page keeps a place for: those go to the
 * view's preloads, and their page or their end lets them go (the page may
 * stay: a new document may fail, or be kept for the history).
 */
static void
view_prefetch_clear(
	struct browser_view *view)
{
	struct view_prefetch_script *script;
	size_t index;

	/* The preloads that ended or whose page went, which nothing points at now. */
	view_preloads_free(view, 0);

	/* Each entry: kept for its page while on its way, else let go. */
	for (index = 0; index < view->prefetches.count; index++) {
		script = *(struct view_prefetch_script **)wb_vector_at(&view->prefetches, index);
		if (script->pending != NULL) {
			script->next = view->preloads;
			view->preloads = script;
		} else {
			view_prefetch_free_one(script);
		}
	}

	/* The scan that named them goes. */
	if (view->scanning)
		page_scan_release(&view->scan);
	view->scanning = 0;
	view->scan_taken = 0;

	/* The list is empty for the next load. */
	wb_vector_release(&view->prefetches);
	wb_vector_init(&view->prefetches, sizeof(struct view_prefetch_script *));

	/* None is waited for. */
	view->prefetch_waiting = 0;
}

/* Takes a script out of the view's preloads: 1 when it was there (the caller then frees it), 0 when it is of the load under way. */
static int
view_prefetch_unkeep(
	struct browser_view *view,
	struct view_prefetch_script *script)
{
	struct view_prefetch_script **link;

	/* Each kept preload, by the link to it. */
	for (link = &view->preloads; *link != NULL; link = &(*link)->next) {
		if (*link == script) {
			*link = script->next;
			script->next = NULL;
			return 1;
		}
	}

	/* Not kept. */
	return 0;
}

/*
 * Frees the view's preloads: the ones that ended or whose page went, or all
 * (a pending one's page entry then hears that it was let go).
 */
static void
view_preloads_free(
	struct browser_view *view,
	int all)
{
	struct view_prefetch_script **link;
	struct view_prefetch_script *script;

	/* Each kept preload, by the link to it. */
	link = &view->preloads;
	while (*link != NULL) {
		script = *link;
		if (!all && script->pending != NULL) {
			link = &script->next;
			continue;
		}
		*link = script->next;
		view_prefetch_free_one(script);
	}
}

/* Frees a list of scripts fetched ahead and the list's storage, cancelling their requests still running (their callbacks are not called). */
static void
view_prefetch_free(
	struct wb_vector *scripts)
{
	struct view_prefetch_script *script;
	size_t index;

	/* Each script. */
	for (index = 0; index < scripts->count; index++) {
		script = *(struct view_prefetch_script **)wb_vector_at(scripts, index);
		view_prefetch_free_one(script);
	}

	/* The list's storage. */
	wb_vector_release(scripts);
}

/* Frees a script fetched ahead: its page entry hears it was let go, its request still running is cancelled (its callback is not called), and its location and bytes go. */
static void
view_prefetch_free_one(
	struct view_prefetch_script *script)
{
	if (script->pending != NULL)
		page_prefetched_cancel(script->pending);
	if (script->request != NULL)
		page_net_cancel(script->request);
	free(script->location);
	free(script->final_url);
	free(script->cors_origin);
	wb_buffer_release(&script->mime);
	wb_buffer_release(&script->headers);
	wb_buffer_release(&script->bytes);
	free(script);
}

/* Drops the declarative refresh of the page shown, for a navigation its user started. */
static void
view_drop_refresh(
	struct browser_view *view)
{
	/* A refresh of the page shown does not take the place of the user's navigation. */
	if (view->page != NULL && view->page->window != NULL)
		bind_window_drop_refresh(view->page->window);
}

/* Stops the page being fetched, if any; report tells the load callback. */
static void
view_stop_load(
	struct browser_view *view,
	int report)
{
	/* What was handed on to a load goes with it, and so does the document whose script asked for it. */
	view_left_drop(&view->pending_left);
	view_aside_drop(view);

	/* The headers of a document that arrived are no longer wanted, nor what came of one still coming. */
	free(view->arrived_headers);
	view->arrived_headers = NULL;
	view->arrived_headers_length = 0;
	view_arrival_reset(view);

	/* Nothing loads: no request runs and no document is parsed or waits for its sheets. */
	if (view->pending == NULL && view->parsing == NULL && view->finishing == NULL)
		return;

	/* A parsed document that waits for its sheets goes (when its timers return, if they run now). */
	if (view->finishing != NULL) {
		if (view->finishing == view->parsing_feeding)
			view->parsing_dead = view->finishing;
		else
			page_destroy(view->finishing);
		view->finishing = NULL;
		free(view->finishing_url);
		view->finishing_url = NULL;
	}

	/* The request, or the resources a document that arrived is parsed with. */
	if (view->pending != NULL)
		page_net_cancel(view->pending);
	view->pending = NULL;
	view_prefetch_clear(view);
	view_parse_discard(view);
	if (report)
		view_tell_load(view, BROWSER_LOAD_STOPPED, view->pending_path, 0, "");

	/* A load the person stopped before any page was shown leaves its location to the reload. */
	if (report && view->page == NULL) {
		free(view->stopped_path);
		view->stopped_path = view->pending_path;
		view->pending_path = NULL;
	}

	/* The location and the referrer kept for it go too. */
	free(view->pending_path);
	view->pending_path = NULL;
	free(view->pending_referrer);
	view->pending_referrer = NULL;
	view_post_release(&view->pending_post);
}

/*
 * Lays the page out at the view's size and paints it when it changed or
 * the view was resized since it was last laid out (opening the fonts the
 * first time), and keeps the scroll inside the new document.  The focus
 * then leaves an element that can no longer have it (the rendering
 * update's focus fixup); what the listeners of its blur and focusout
 * changed is laid out again.
 */
static int
view_update(
	struct browser_view *view)
{
	int focused;
	int moved;
	int error;

	/* The page as it is. */
	error = view_update_page(view);
	if (error != 0)
		return error;
	if (view->page == NULL)
		return 0;

	/* The autofocus candidates, then the focus, which the layout may have hidden. */
	error = page_autofocus_flush(view->page, &focused);
	if (error != 0)
		return error;
	error = page_focus_fixup(view->page, &moved);
	if (error != 0)
		return error;
	if (!moved && !focused)
		return 0;

	/* The page as the focus's listeners left it (a change they make to the focus waits for the next update). */
	error = view_update_page(view);
	if (error != 0)
		return error;

	/* Succeeded: the page is ready to draw. */
	return 0;
}

/*
 * Renews the view's scene in place of painting the page again, when only the pixels of its canvases and videos, and
 * those that came to its pictures, changed since its list went into the scene (page_paint_pixels_only); reports
 * whether it did.
 */
static int
view_renew_scene(
	struct browser_view *view)
{
	struct paint_scene *made;

	/* Only the scene of the page's list, which only those pixels moved on from. */
	if (view->scene == NULL || view->scene_generation != view->page->paint_generation || !page_paint_pixels_only(view->page))
		return 0;
	if (paint_scene_renew(view->scene, &view->page->text, &made) != 0)
		return 0;

	/* No picture changed: the scene stands, under its number. */
	if (made == NULL) {
		page_paint_pixels_same(view->page);
		return 1;
	}

	/* The new scene in place of the old, under the page's new number. */
	paint_scene_release(view->scene);
	view->scene = made;
	page_paint_pixels_taken(view->page);
	view->scene_generation = view->page->paint_generation;
	page_paint_timing_record(view->page, &view->scene->list);
	return 1;
}

/*
 * Makes the view's scene again with the documents of its frames painted anew and the maps of the groups of boxes that
 * turned, when they are all that changed since the page's list went into the scene (page_paint_reframe); reports
 * whether it did (or found the scene standing).
 */
static int
view_reframe_scene(
	struct browser_view *view)
{
	struct paint_scene *made;

	/* Only the scene of the page's list, which only its frames moved on from. */
	if (view->scene == NULL || view->scene_generation != view->page->paint_generation || !page_paint_reframable(view->page))
		return 0;
	if (page_paint_reframe(view->page, view->scene, &made) != 0)
		return 0;

	/* The new scene in place of the old, under the page's new number (none: the old one stands, renewed when pixels came since). */
	if (made == NULL)
		return !page_paint_pixels_only(view->page) || view_renew_scene(view);
	paint_scene_release(view->scene);
	view->scene = made;
	view->scene_generation = view->page->paint_generation;
	return 1;
}

/*
 * Lays the page out and paints it (view_update_content), with the page's PDF viewers brought up to the screen before
 * (a list they need painted again is) and after (the tiles of a new list are asked).
 */
static int
view_update_page(
	struct browser_view *view)
{
	int error;

	/* The viewers first, the page as it was. */
	if (view->page != NULL)
		page_pdf_frame(view->page);

	/* The page laid out and painted. */
	error = view_update_content(view);
	if (error != 0)
		return error;

	/* Then the viewers again, over what was painted. */
	if (view->page != NULL)
		page_pdf_frame(view->page);

	/* Succeeded: the page is ready to draw. */
	return 0;
}

/* Lays the page out at the view's size and paints it when it changed (view_update). */
static int
view_update_content(
	struct browser_view *view)
{
	int changed;
	int repaint;
	int moved;
	int kept;
	int judged;
	int error;

	/* No page has nothing to lay out. */
	if (view->page == NULL)
		return 0;

	/* A reload whose load still waits goes back to its place once its document reaches that far. */
	if (view->page->restore_pending)
		(void)page_scroll_restore(view->page, 0);

	/* A scroll a script asked for that nobody took yet (the page was loading) is the view's now. */
	if (view->page->scroll_requested)
		view_take_scroll(view);

	/* A page laid out at the view's size and unchanged since needs at most its focus painted again (a view transition follows a layout a script forced). */
	changed = page_needs_layout(view->page);
	if (!changed)
		changed = page_view_transition_follow(view->page);
	if (!changed && !view->resized) {
		/* The boxes that stay with the viewport sit for the scroll first: that keeps the list or drops it. */
		(void)page_sticky_sync(view->page, view->scroll_y);
		repaint = page_needs_paint(view->page);
		if (!repaint) {
			error = view_verify_followed(view);
			return error;
		}

		/* A list not taken into a scene yet points at the records the pixels went into (the videos' pictures did not move: this leaves them). */
		if (page_paint_pixels_follow(view->page)) {
			page_paint_pixels_same(view->page);
			page_paint_timing_record(view->page, &view->page->paint);
			return 0;
		}
		if (view_renew_scene(view))
			return 0;
		if (view_reframe_scene(view))
			return 0;
		error = page_paint(view->page);
		if (error != 0)
			return error;
		return 0;
	}

	/* The fonts, opened once. */
	error = page_open_fonts(view->page, &view->fonts);
	if (error != 0)
		return error;

	/* The layout at the view's size. */
	error = page_layout(view->page, (int)view->width, (int)view->height);
	if (error != 0)
		return error;

	/* Judges the elements with content-visibility auto not judged yet, and lays out again with the content of the near ones. */
	judged = page_auto_judge(view->page, 1);
	if (judged) {
		/* Lays it out with what is shown (the layout keeps the scroll where it was in the content). */
		error = page_layout(view->page, (int)view->width, (int)view->height);
		if (error != 0)
			return error;
	}

	/* A scroll timeline new to this layout, or whose range it changed, is sampled and laid out once more. */
	if (page_timelines_settle(view->page)) {
		error = page_layout(view->page, (int)view->width, (int)view->height);
		if (error != 0)
			return error;
	}

	/* A scroll a layout moved with the content is the view's too. */
	if (view->page->scroll_requested)
		view_take_scroll(view);

	/* A box a view transition shows that this layout gave another size or place: laid out once more, for the tree of the transition. */
	if (page_view_transition_follow(view->page)) {
		error = page_layout(view->page, (int)view->width, (int)view->height);
		if (error != 0)
			return error;
	}

	/*
	 * The display list, unless the layout stood as it was and the list of it
	 * is still the page's own or the view's scene (nothing was drawn
	 * differently since).
	 */
	kept = page_paint_kept(view->page);
	if (kept && view->page->paint_taken)
		kept = view->scene != NULL && view->scene_generation == view->page->paint_generation;
	if (!kept && view_reframe_scene(view)) {
		/* The scene was made again with its frames painted anew. */
	} else if (!kept) {
		error = page_paint(view->page);
		if (error != 0)
			return error;
	} else {
		page_paint_skip(view->page);
	}

	/* The page fits the view now, and the scroll stays inside the new document. */
	view->resized = 0;
	view_clamp_scroll(view, 0);

	/* The sticky boxes sit for the scroll the page has now, and the list is painted again when they dropped it. */
	moved = page_sticky_sync(view->page, view->scroll_y);
	repaint = !view->page->painted;
	if (moved)
		repaint = page_needs_paint(view->page);
	if (repaint) {
		error = page_paint(view->page);
		if (error != 0)
			return error;
	} else {
		error = view_verify_followed(view);
		if (error != 0)
			return error;
	}

	/* Succeeded: the page is ready to draw. */
	return 0;
}

/*
 * With the cache being verified, compares the scene of a list kept over a
 * scroll with the page painted whole, and paints the page again when they
 * differ.
 */
static int
view_verify_followed(
	struct browser_view *view)
{
	struct page *page;
	enum page_cache_mode mode;
	int error;

	/* Only a verify, of a list painted at another scroll and drawn from the view's scene. */
	mode = page_cache_mode();
	if (mode != PAGE_CACHE_VERIFY)
		return 0;
	page = view->page;
	if (!page->painted || page->painted_scroll_y == page->layout.sticky_scroll)
		return 0;
	if (view->scene == NULL || view->scene_generation != page->paint_generation)
		return 0;

	/* The two compared; one that differs gives way to a list painted now. */
	error = page_paint_verify_kept(page, view->scene);
	if (error == 0)
		return 0;
	page_paint_drop(page);
	error = page_paint(page);
	return error;
}

/*
 * Runs the loader until it has no request left (the headless modes): waits
 * for its news (its network thread times its requests out), then runs the
 * callbacks of the requests that ended, which may start others.
 */
static int
view_settle_network(
	struct browser_view *view,
	uint64_t deadline)
{
	uint64_t now;
	size_t pending;
	int wait;
	int timer;

	/* A view without a loader read everything at once. */
	if (view->loader == NULL)
		return 0;

	/* Each round, while a request runs. */
	for (;;) {
		pending = page_net_pending(view->loader);
		if (pending == 0 && view->page != NULL && page_fonts_decoding(view->page))
			pending = 1;
		if (pending == 0 && view_scripts_preparing(view))
			pending = 1;
		if (pending == 0)
			break;

		/* Requests that go on past the bound (one started by the last's callback, and so on) are not waited for. */
		now = view_clock();
		if (now >= deadline)
			return ETIMEDOUT;

		/* The news, waited for until the bound or the next timer of the parsed document or of the page shown at most, then the callbacks, a parsed document whose sheets came, and the timers due. */
		wait = (int)(deadline - now);
		timer = view_parse_timeout(view);
		if (timer >= 0 && timer < wait)
			wait = timer;
		timer = view_shown_timeout(view);
		if (timer >= 0 && timer < wait)
			wait = timer;
		page_net_wait(view->loader, wait);
		page_net_process(view->loader);
		if (view->page != NULL)
			page_fonts_take(view->page);
		view_finish_check(view);
		view_parse_timers(view);
		view_shown_timers(view);
		view_parse_navigation(view);
	}

	/* A parsed document that waited for nothing more. */
	view_finish_check(view);
	return 0;
}

/* Takes the scroll the page asked for as the view's, and how much of it only followed the content. */
static void
view_take_scroll(
	struct browser_view *view)
{
	struct page_scroll_motion *motion;

	/* A scroll that moves by itself shows the page's place, as an element's does. */
	motion = page_scroll_motion_find(view->page, &view->page->document->node);
	if (motion != NULL)
		page_scroll_shown_note(view->page, &view->page->document->node);

	/* The place. */
	view->page->scroll_requested = 0;
	view->scroll_y = layout_place_from_px((float)view->page->scroll_y);

	/* The part that kept what is shown where it was, in CSS pixels (a change of the scale leaves the sum as it is). */
	view->scroll_held += view->page->scroll_held / view->device_scale;
	view->page->scroll_held = 0.0;
}

/* Keeps the scroll between the top and the last view's worth of the document as it is laid out. */
static void
view_clamp_scroll(
	struct browser_view *view,
	int user)
{
	double before;

	/* The place, within the furthest the page scrolls. */
	view->scroll_y = view_scroll_clamped(view->scroll_y, view->page->layout.document_height, view->height);

	/* The page's scripts see where the view is. */
	before = view->page->scroll_y;
	page_set_scroll(view->page, view->page->scroll_x, layout_to_px(view->scroll_y), user);

	/* The place shows over the page for a while after the person moved it. */
	if (user && view->page->scroll_y != before)
		page_scroll_shown_note(view->page, &view->page->document->node);
}

/* Reports the furthest a document of a height scrolls in a view of a height: the document's height less the view's (0 when it fits). */
static layout_unit
view_scroll_limit(
	layout_unit document_height,
	unsigned height)
{
	layout_unit limit;

	/* The document's height less the view's. */
	limit = document_height - (layout_unit)height * LAYOUT_UNIT;
	if (limit < 0)
		limit = 0;
	return limit;
}

/* Keeps a scroll between the top and the last view's worth of the document, as the view keeps its own. */
static layout_unit
view_scroll_clamped(
	layout_unit scroll,
	layout_unit document_height,
	unsigned height)
{
	layout_unit limit;

	/* The furthest the page scrolls. */
	limit = view_scroll_limit(document_height, height);

	/* The place, within the limits. */
	if (scroll > limit)
		scroll = limit;
	if (scroll < 0)
		scroll = 0;
	return scroll;
}

/* Reports the shift past an end a distance in pixels makes: at most the view's height either way (VIEW_OVERSCROLL_MAX). */
static layout_unit
view_overscroll_shift(
	double dy,
	unsigned height)
{
	float limit;
	float distance;

	/* At most the view's height either way. */
	limit = (float)height * VIEW_OVERSCROLL_MAX;
	distance = (float)dy;
	if (distance > limit)
		distance = limit;
	if (distance < -limit)
		distance = -limit;
	return layout_from_px(distance);
}

/* Takes the page's title again, and tells the caller when it changed. */
static void
view_update_title(
	struct browser_view *view)
{
	struct wb_buffer title;
	const char *told;
	int differs;
	int error;

	/* The title now, and the generation of the document it was taken of. */
	view->title_generation = view->page->document->generation;
	wb_buffer_init(&title);
	error = page_title(view->page, &title);
	if (error != 0) {
		wb_buffer_release(&title);
		return;
	}

	/* The same title is no change (an empty one has no bytes to compare). */
	differs = 1;
	if (title.length == view->title.length) {
		differs = 0;
		if (title.length != 0)
			differs = memcmp(title.data, view->title.data, title.length);
	}
	if (differs == 0) {
		wb_buffer_release(&title);
		return;
	}

	/* The new title is kept and told; a page whose title was emptied is told by its location. */
	wb_buffer_release(&view->title);
	view->title = title;
	if (view->callbacks.title == NULL)
		return;
	told = browser_view_title(view);
	if (told == NULL)
		told = "";
	view->callbacks.title(view->callbacks.context, view, told);
}

/*
 * Takes the page's URL again when its scripts changed it within the
 * document (pushState, replaceState, a fragment, a traversal of its own
 * entries): the location shown and the history's step shown take it, so
 * that a reload and the page kept for the step go to it.  The step shown
 * takes the number of the document's entries too.  Reports whether the URL
 * or the steps of the history changed (an allocation that fails leaves the
 * URL for the next look).
 */
static int
view_update_location(
	struct browser_view *view)
{
	char *path;
	char *step;
	size_t length;
	size_t old_length;
	uint32_t entries;
	int differs;
	int dropped;
	int recounted;
	int unchanged;

	/* The entries the document has now, first: a push may leave the URL as it was. */
	entries = 0U;
	if (view->history_index < view->history_count)
		entries = view->history_entries[view->history_index];
	dropped = view_history_take(view);
	recounted = dropped;
	if (view->history_index < view->history_count && view->history_entries[view->history_index] != entries)
		recounted = 1;

	/* The same URL is no change; entries that were added or dropped are what the window registry hears of. */
	unchanged = 1;
	if (view->page != NULL && view->page->base != NULL && view->path != NULL) {
		differs = strcmp(view->page->base, view->path);
		if (differs != 0)
			unchanged = 0;
	}
	if (unchanged) {
		if (recounted != 0)
			view_opener_place(view);
		return dropped;
	}

	/* The copies, before either is replaced. */
	path = strdup(view->page->base);
	step = strdup(view->page->base);
	if (path == NULL || step == NULL) {
		free(path);
		free(step);
		if (recounted != 0)
			view_opener_place(view);
		return dropped;
	}

	/* A URL that differs in more than its fragment is no longer the POST's: a reload asks for it with GET. */
	length = strcspn(path, "#");
	old_length = strcspn(view->path, "#");
	differs = 1;
	if (length == old_length)
		differs = strncmp(path, view->path, length);
	if (differs != 0 && view->history_index < view->history_count) {
		view_resubmit_forget(view, view->history_index);
		view_post_release(&view->history_post[view->history_index]);
	}

	/* The location and the step shown. */
	free(view->path);
	view->path = path;
	if (view->history_index < view->history_count) {
		free(view->history[view->history_index]);
		view->history[view->history_index] = step;
	} else {
		free(step);
	}

	/* The window registry hears of the new address. */
	view_opener_place(view);
	return 1;
}

/* Moves the scroll by a distance, kept between the top and the last view's worth of the document. */
static void
view_scroll(
	struct browser_view *view,
	layout_unit distance)
{
	layout_unit before;
	int error;

	/* No page, no scroll. */
	if (view->page == NULL)
		return;

	/* The document as it is laid out now, which the scroll stays inside. */
	error = view_update(view);
	if (error != 0)
		return;

	/* The new place, within the document. */
	before = view->scroll_y;
	view->scroll_y += distance;
	view_clamp_scroll(view, 1);

	/* A change is drawn again. */
	if (view->scroll_y != before)
		view_redraw(view);
}

/* Tells whether the person may scroll the page shown (laid out now): not when the root's or the body's overflow keeps them from it. */
static int
view_user_scrolls(
	struct browser_view *view)
{
	int user_x;
	int user_y;

	page_viewport_user_axes(&view->page->layout, &user_x, &user_y);
	return user_y;
}

/* Moves the scroll by a distance as the person does (a wheel, a key): only when the page lets the person scroll it. */
static void
view_user_scroll(
	struct browser_view *view,
	layout_unit distance)
{
	if (view->page == NULL || view_update(view) != 0 || !view_user_scrolls(view))
		return;
	view_scroll(view, distance);
}

/*
 * Asks for the view to be drawn again when the drawing just recorded left
 * filtered boxes out for lack of room on the GPU (a later drawing keeps the
 * ones drawn and draws more): the first time a frame (its number, scroll,
 * rolled scroller's scroll and size) is drawn so, and after that only while each drawing of it leaves
 * fewer, so that the asking ends.
 */
static void
view_gpu_filters_again(
	struct browser_view *view,
	uint64_t frame,
	layout_unit scroll_y,
	layout_unit roll_y,
	VkExtent2D extent)
{
	size_t before;
	size_t left;
	int same;

	left = paint_gpu_filters_left(&view->gpu);
	same = view->filters_frame == frame &&
	    view->filters_scroll == scroll_y &&
	    view->filters_roll == roll_y &&
	    view->filters_extent.width == extent.width &&
	    view->filters_extent.height == extent.height;
	before = view->filters_left;
	view->filters_left = left;
	view->filters_frame = frame;
	view->filters_scroll = scroll_y;
	view->filters_roll = roll_y;
	view->filters_extent = extent;
	if (left == 0U)
		return;

	/* The same frame again, leaving no fewer: another drawing would leave as many. */
	if (same && before != 0U && left >= before)
		return;

	/* The drawing thread of a view of its own threads draws the frame again; else the caller is asked to. */
	if (view->front != NULL)
		view_front_wake_drawing(view->front);
	else
		view_redraw(view);
}

/* Asks the caller to draw the view again. */
static void
view_redraw(
	struct browser_view *view)
{
	/* The callback, when there is one. */
	if (view->callbacks.redraw != NULL)
		view->callbacks.redraw(view->callbacks.context, view);
}

/* Tells the caller a load failed. */
static void
view_failed(
	struct browser_view *view,
	const char *url,
	int error,
	const char *reason)
{
	view_tell_load(view, BROWSER_LOAD_FAILED, url, error, reason);
}

/*
 * Tells the caller what a load of url came to, with the URL as the document is
 * at it: without its fragment directive.
 */
static void
view_tell_load(
	struct browser_view *view,
	int status,
	const char *url,
	int error,
	const char *reason)
{
	char *plain;
	int failed;

	/* The callback, when there is one. */
	if (view->callbacks.load == NULL)
		return;

	/* The URL as given is told when no memory is left for its copy. */
	plain = NULL;
	failed = view_url_plain(url, &plain);
	view->callbacks.load(view->callbacks.context, view, status, failed == 0 ? plain : url, error, reason);
	free(plain);
}

/* Makes a copy of a URL without its fragment directive (*plain, the caller's to free).  Returns 0 or ENOMEM. */
static int
view_url_plain(
	const char *url,
	char **plain)
{
	char *copy;
	char *directive;
	int error;

	/* Nothing is made when the copy cannot be. */
	*plain = NULL;
	copy = strdup(url);
	if (copy == NULL)
		return ENOMEM;

	/* The directive comes off the copy, and is let go here (the page's own load keeps it). */
	error = net_url_take_directive(copy, &directive);
	free(directive);
	if (error != 0) {
		free(copy);
		return error;
	}

	/* Succeeded: the caller has the URL. */
	*plain = copy;
	return 0;
}

/*
 * Notes how a load is started, for the directive of the document it brings:
 * the URL may scroll that document only when the program or a user's
 * activation stands behind it, or one the starting document hands on.
 */
static void
view_note_text_arrival(
	const struct browser_view *view,
	int step,
	const char *initiator,
	struct page_text_arrival *arrival)
{
	/* The origin of the document that started it, when one did. */
	memset(arrival, 0, sizeof(*arrival));
	if (initiator != NULL) {
		(void)snprintf(arrival->initiator, sizeof(arrival->initiator), "%s", initiator);
		arrival->has_initiator = 1;
	}

	/* A script without a user's activation has none; the program's own has all; a step gone to or a reload only marks. */
	arrival->user = !view->navigation_scripted || view->navigation_token;
	arrival->program = view->navigation_program;
	arrival->history = (step != VIEW_STEP_NEW && step != VIEW_STEP_REPLACE) || view->navigation_reload;
}

/* Whether the program has authenticators: its callback (the view's own, or the front's for a view of its own threads). */
static int
view_authenticator_available(
	void *context)
{
	struct browser_view *view;

	view = context;
	return view_authenticator_offered(view);
}

/* Whether the program has authenticators (the callback is set as the view is made and stays). */
int
view_authenticator_offered(
	struct browser_view *view)
{
	return view->callbacks.authenticate != NULL;
}

/* Takes the number of a new request, which no other of the view has. */
uint64_t
view_authenticator_number(
	struct browser_view *view)
{
	return (uint64_t)portable_atomic_fetch_add(&view->next_authentication, 1U, PORTABLE_RELAXED) + 1U;
}

/* Tells the program of a request, or of its end. */
void
view_authenticator_tell(
	struct browser_view *view,
	const struct browser_authenticator_request *request)
{
	/* A program without authenticators, or one tearing the view down, is told nothing. */
	if (view->callbacks.authenticate == NULL)
		return;
	view->callbacks.authenticate(view->callbacks.context, view, request);
}

/*
 * Hands a request of a window to the program: the view gives it its number and keeps who asked, then the callback gets
 * it (it may answer from inside the call).
 */
static int
view_authenticator_start(
	void *context,
	struct bind_window *window,
	struct browser_authenticator_request *request)
{
	struct browser_view *view;
	struct view_authentication *entry;

	view = context;
	if (view->callbacks.authenticate == NULL)
		return ENOTSUP;
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;
	entry->id = view_authenticator_number(view);
	entry->window = window;
	entry->next = view->authentications;
	view->authentications = entry;
	request->id = entry->id;

	/* The program's callback; an answer from inside it finds the entry. */
	view->callbacks.authenticate(view->callbacks.context, view, request);
	return 0;
}

/* Takes an entry out of the view's list (NULL when there is none of that number). */
static struct view_authentication *
view_authenticator_take(
	struct browser_view *view,
	uint64_t id)
{
	struct view_authentication **link;
	struct view_authentication *entry;

	link = &view->authentications;
	while (*link != NULL && (*link)->id != id)
		link = &(*link)->next;
	entry = *link;
	if (entry != NULL)
		*link = entry->next;
	return entry;
}

/* A request of a window is over without an answer (it was aborted, timed out or the window went): the program is told. */
static void
view_authenticator_cancel(
	void *context,
	struct bind_window *window,
	uint64_t id)
{
	struct browser_authenticator_request request;
	struct browser_view *view;
	struct view_authentication *entry;

	UNUSED_PARAMETER(window);
	view = context;
	entry = view_authenticator_take(view, id);
	if (entry == NULL)
		return;
	free(entry);
	if (view->callbacks.authenticate == NULL)
		return;
	memset(&request, 0, sizeof(request));
	request.id = id;
	request.operation = BROWSER_AUTHENTICATOR_CANCEL;
	view->callbacks.authenticate(view->callbacks.context, view, &request);
}

/* Asks the program for files for the page: the request's number goes to the page before the program hears of it. */
static int
view_file_ask(
	void *context,
	struct browser_file_request *request,
	uint64_t *id)
{
	struct browser_view *view;

	/* The next number, never 0. */
	view = context;
	view->file_requests++;
	*id = view->file_requests;
	request->id = view->file_requests;

	/* The program, which may answer at once. */
	view->callbacks.choose_file(view->callbacks.context, view, request);

	/* Succeeded: the program was asked. */
	return 0;
}

/* A request for files is over without its answer (the page went away): the program is told. */
static void
view_file_cancel(
	void *context,
	uint64_t id)
{
	struct browser_file_request request;
	struct browser_view *view;

	/* The program's chooser, when it has one. */
	view = context;
	if (view->callbacks.choose_file == NULL)
		return;

	/* The end of the request. */
	memset(&request, 0, sizeof(request));
	request.id = id;
	request.operation = BROWSER_FILE_CANCEL;
	view->callbacks.choose_file(view->callbacks.context, view, &request);
}

/*
 * Answers a request for an authenticator: the page's promise settles, with the answer or the error its status stands
 * for.  In a view of its own threads the answer is queued for the view's thread.
 */
int
browser_view_authenticator_answer(
	struct browser_view *view,
	uint64_t id,
	const struct browser_authenticator_result *result)
{
	struct view_authentication *entry;
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues the answer. */
	windowed = view_front_window(view);
	if (windowed)
		return view_front_authenticator_answer(view, id, result);

	/* The window that asked, whose script gets the answer; one of a frame of another agent has it on its thread. */
	entry = view_authenticator_take(view, id);
	if (entry == NULL) {
		if (view->front == NULL || view_front_frames(view->front) == NULL)
			return ENOENT;
		return view_remotes_authenticator_answer(view_frames_remotes(view_front_frames(view->front)), id, result);
	}
	error = bind_webauthn_complete(entry->window, id, result);
	free(entry);
	return error;
}

/* Answers a request of the choose_file callback (browser.h). */
int
browser_view_files_answer(
	struct browser_view *view,
	uint64_t id,
	const char *const *paths,
	size_t count)
{
	size_t index;
	int absolute;
	int windowed;
	int error;

	/* Every path of a choice is absolute. */
	if (count != 0 && paths == NULL)
		return EINVAL;
	for (index = 0; index < count; index++) {
		if (paths[index] == NULL)
			return EINVAL;
		absolute = wb_os_path_is_absolute(paths[index]);
		if (!absolute)
			return EINVAL;
	}

	/* A view of its own threads: the program's thread only queues the answer. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_files_answer(view, id, paths, count);
		return error;
	}

	/* The page shown keeps the request. */
	if (view->page == NULL)
		return ENOENT;
	error = page_file_answer(view->page, id, paths, count);
	return error;
}

/* The clipboard of a view (clipboard.h). */
struct view_clipboard *
view_clipboard_of(
	struct browser_view *view)
{
	return &view->clipboard;
}

/* The program's callbacks of a view, as the clipboard uses them. */
const struct browser_callbacks *
view_clipboard_callbacks(
	struct browser_view *view)
{
	return &view->callbacks;
}

/* The registry of locks of the view's instance. */
struct view_locks *
view_instance_locks(
	const struct browser_view *view)
{
	return view->instance->locks;
}

/* The page a view shows. */
struct page *
view_clipboard_page(
	struct browser_view *view)
{
	return view->page;
}

/* When the input that runs was made (0: it did not wait). */
int64_t
view_input_time(
	const struct browser_view *view)
{
	return view->input_us;
}

/* The place of the document under a point of the view, as a press there finds it: in the boxes of now. */
void
view_clipboard_spot(
	struct browser_view *view,
	float x,
	float y,
	int *page_x,
	int *page_y)
{
	struct page_pointer pointer;

	/* A page that cannot be laid out keeps the boxes it has. */
	(void)view_update(view);
	view_pointer_at(view, x, y, 0, 0U, &pointer);
	*page_x = pointer.x;
	*page_y = pointer.y;
}

/*
 * Hands forms copied or cut in a frame of another agent to the view's clipboard.
 *
 * Called on the page's own thread when an upward clipboard write is delivered.
 */
int
view_remote_clipboard_write(
	struct browser_view *view,
	struct page *page,
	const struct bind_clipboard_data *data)
{
	uint64_t id;
	int error;

	/* Only a frame of the page currently shown may write to the clipboard. */
	if (page != view->page)
		return EPERM;

	/* Forwards the forms to the program as a person-initiated write. */
	error = view_clipboard_put(&view->clipboard, view, page, &view->callbacks, PAGE_CLIPBOARD_PERSON, NULL, data, &id);
	if (error != 0)
		return error;

	/* Succeeded: the write was handed to the program. */
	return 0;
}

/*
 * Starts a clipboard read on behalf of a frame of another agent.
 *
 * Called on the page's own thread when an upward clipboard read is delivered.
 */
int
view_remote_clipboard_read(
	struct browser_view *view,
	struct page *page,
	uint64_t frame,
	uint64_t serial,
	int wanted,
	int64_t due_us)
{
	int error;

	/* Cancels immediately when the frame no longer belongs to the page shown. */
	if (page != view->page) {
		(void)view_clipboard_frame_reply(view, frame, serial, ECANCELED, NULL);
		return 0;
	}

	/* Submits the read through the view's clipboard without blocking main-page input. */
	error = view_clipboard_frame_read(&view->clipboard, view, &view->callbacks, frame, serial, wanted, due_us);
	if (error != 0)
		return error;

	/* Succeeded: the read was started or immediately answered. */
	return 0;
}

/*
 * Delivers a clipboard read answer back down to a frame of another agent.
 *
 * Called on the page's own thread from view_clipboard_answer, expire, or read refusal.
 */
int
view_clipboard_frame_reply(
	struct browser_view *view,
	uint64_t frame,
	uint64_t serial,
	int error,
	const struct bind_clipboard_data *data)
{
	struct view_frames *frames;
	int status;

	/* A view without remote frames has no frame to notify. */
	if (view->front == NULL)
		return ENOENT;

	/* Resolves the view's frames controller. */
	frames = view_front_frames(view->front);
	if (frames == NULL)
		return ENOENT;

	/* Queues the clipboard answer into the frame's inbox. */
	status = view_remotes_clipboard_answer(view_frames_remotes(frames), frame, serial, error, data);
	if (status != 0)
		return status;

	/* Succeeded: the answer is queued for the frame. */
	return 0;
}

/*
 * Writes the absolute URL of the link a press for a menu landed on into link,
 * which stays empty away from a link, for a link in a frame's document and for
 * a program that shows no menu.
 *
 * Returns 0, or ENOMEM.
 */
static int
view_menu_link(
	struct browser_view *view,
	const struct page_pointer *pointer,
	struct wb_buffer *link)
{
	struct dom_node *target;
	int found;
	int error;

	/* A program without the callback is told of no link. */
	if (view->callbacks.context_menu == NULL)
		return 0;

	/* Only an element of the page's own document: a frame's href is not made absolute here. */
	target = page_input_element_at(view->page, pointer->x, pointer->y, 1);
	if (target == NULL || target->document != view->page->document)
		return 0;

	/* The link around it, as its absolute URL. */
	error = page_link_of(view->page, target, link, &found);
	if (error != 0)
		return error;

	/* Succeeded: link holds the URL, or nothing. */
	return 0;
}

/* Tells the program that a menu is asked for at the last secondary press, with the edits that can be carried out and the link there (NULL for none). */
static void
view_menu_tell(
	struct browser_view *view,
	unsigned edits,
	const char *link)
{
	/* A program without the callback shows no menu. */
	if (view->callbacks.context_menu == NULL)
		return;
	view->callbacks.context_menu(view->callbacks.context, view, view->menu_x, view->menu_y, edits, link);
}

/* Keeps the forms of a drag of the view's page for a drop into it, and lets go of the buttons the drag takes over. */
static int
view_drag_keep(
	struct browser_view *view,
	struct page *page,
	const struct bind_clipboard_data *data)
{
	const struct browser_clipboard_item *item;
	size_t index;
	int error;

	/* The forms are kept for a drop into the page, copied before the program hears of them. */
	view_drag_forget(view);
	error = 0;
	for (index = 0; index < data->count && error == 0; index++) {
		item = &data->items[index];
		error = bind_clipboard_data_add(&view->drag_forms, item->type, item->data, item->length);
	}
	if (error != 0) {
		view_drag_forget(view);
		return error;
	}
	view->drag_page = page;

	/* The drag has the pointer from now on. */
	view_press_give_up(view);

	/* Succeeded: the view has the forms. */
	return 0;
}

/*
 * Gives up the mouse's press for a drag: a frame of another agent lets its
 * press go, no button of the page's is held (moves come with none), and the
 * releases of the buttons held now reach nothing and click nothing.
 */
static void
view_press_give_up(
	struct browser_view *view)
{
	if (view->press_frame != 0)
		view_route_cancel(view);
	view->buttons_given_up |= view->buttons_down;
	view->press_button = -1;
	view->buttons_down = 0U;
	view->press_frame = 0;
}

/* Gives the program a drag the page's pointer began (page_set_drag_start). */
static int
view_drag_start(
	void *context,
	struct page *page,
	const struct bind_clipboard_data *data,
	unsigned allowed)
{
	struct browser_view *view;
	const struct browser_clipboard_item *plain;
	struct browser_image picture;
	struct browser_drag drag;
	int picture_error;
	int error;

	/* Only the page shown has a person dragging. */
	view = context;
	if (page != view->page)
		return ENOTSUP;

	/* A program that takes any drag gets the data, what may be done with it, and the picture of an image dragged. */
	if (view->callbacks.drag_start != NULL) {
		error = view_drag_keep(view, page, data);
		if (error != 0)
			return error;
		memset(&drag, 0, sizeof(drag));
		drag.items = data->items;
		drag.count = data->count;
		drag.actions = allowed;

		/* The picture under the pointer, at its middle; one that cannot be copied leaves the drag without. */
		memset(&picture, 0, sizeof(picture));
		picture_error = view_drag_picture(page, &picture);
		if (picture_error == 0) {
			drag.picture = &picture;
			drag.hot_x = picture.width / 2;
			drag.hot_y = picture.height / 2;
		}

		error = view->callbacks.drag_start(view->callbacks.context, view, &drag);
		browser_view_image_release(&picture);
		if (error != 0)
			view_drag_forget(view);
		return error;
	}

	/* Else the program's drag is of text, and is not told what may be done with it. */
	if (view->callbacks.drag_text == NULL)
		return ENOTSUP;
	plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	if (plain == NULL)
		return ENOTSUP;
	error = view_drag_keep(view, page, data);
	if (error != 0)
		return error;

	/* The program starts its drag, while the button is held. */
	view->callbacks.drag_text(view->callbacks.context, view, data->items, data->count);

	/* Succeeded: the program has the forms. */
	return 0;
}

/*
 * Copies the picture of the image the page drags by itself (not a selection's
 * drag) into *picture, which is empty on a failure.  Returns 0, ENOENT when the
 * drag is of no picture, or ENOMEM.
 */
static int
view_drag_picture(
	struct page *page,
	struct browser_image *picture)
{
	const struct img_bitmap *bitmap;
	struct wb_buffer source;
	int error;

	/* A selection's drag, or an element's of another kind, has no picture. */
	if (page->drag.kept || page->drag.source != NULL || page->drag.node == NULL)
		return ENOENT;

	/* The image's picture as it is now, after the listeners ran. */
	wb_buffer_init(&source);
	error = page_node_image(page, page->drag.node, &bitmap, &source);
	if (error == 0)
		error = view_image_copy(bitmap, &source, picture);
	wb_buffer_release(&source);
	if (error != 0)
		return error;

	/* Succeeded: the picture is copied. */
	return 0;
}

/*
 * Copies a decoded bitmap into *image: its pixels premultiplied 0xAARRGGBB
 * words (the decoder's are straight), and the URL of its source.  *image is
 * empty on a failure.  Returns 0, ENOENT for a bitmap with no pixels, or ENOMEM.
 */
static int
view_image_copy(
	const struct img_bitmap *bitmap,
	const struct wb_buffer *source,
	struct browser_image *image)
{
	struct img_bitmap shown;
	const char *url;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	size_t count;
	size_t index;
	int error;

	/* A canvas's record is drawn into pixels, which are copied. */
	memset(image, 0, sizeof(*image));
	error = 0;
	if (bitmap != NULL && (bitmap->record != NULL || bitmap->drawn != NULL)) {
		error = canvas_shown(bitmap, &shown);
		bitmap = &shown;
	}
	if (error != 0)
		return error;

	/* A bitmap with no pixels has no picture to give. */
	if (bitmap == NULL || bitmap->pixels == NULL)
		return ENOENT;

	/* The pixels, copied and multiplied by their alpha. */
	count = (size_t)bitmap->width * (size_t)bitmap->height;
	image->pixels = malloc(count * sizeof(*image->pixels));
	if (image->pixels == NULL)
		return ENOMEM;

	/* Each pixel's colours times its alpha. */
	for (index = 0; index < count; index++) {
		pixel = bitmap->pixels[index];
		alpha = pixel >> 24;
		red = (((pixel >> 16) & 0xffU) * alpha + 127U) / 255U;
		green = (((pixel >> 8) & 0xffU) * alpha + 127U) / 255U;
		blue = ((pixel & 0xffU) * alpha + 127U) / 255U;
		image->pixels[index] = (alpha << 24) | (red << 16) | (green << 8) | blue;
	}

	/* Its size. */
	image->width = bitmap->width;
	image->height = bitmap->height;

	/* The source's URL, copied (empty when the element has none). */
	url = wb_buffer_string(source);
	if (url == NULL)
		url = "";
	image->url = strdup(url);
	if (image->url == NULL) {
		free(image->pixels);
		image->pixels = NULL;
		return ENOMEM;
	}

	/* Succeeded: the copy is the caller's. */
	return 0;
}

/*
 * Tells the program of a menu asked for in a frame of another agent.
 *
 * Called on the page's own thread when the frame's word of it is delivered.
 */
void
view_remote_menu(
	struct browser_view *view,
	struct page *page,
	unsigned edits)
{
	/* A frame of a page the view shows no more asks for no menu. */
	if (page == view->page)
		view_menu_tell(view, edits, NULL);
}

/* Gives the program the selected text a frame of another agent drags out (on the page's own thread). */
void
view_remote_drag_text(
	struct browser_view *view,
	struct page *page,
	const struct bind_clipboard_data *data)
{
	struct browser_drag drag;
	int error;

	/* A frame of a page the view shows no more drags nothing. */
	if (page != view->page)
		return;
	if (view->callbacks.drag_text == NULL && view->callbacks.drag_start == NULL)
		return;

	/* The page's drag is of no editing host of its own, and fires no event. */
	error = page_drag_take(page, data);
	if (error == 0)
		error = view_drag_keep(view, page, data);
	if (error != 0) {
		page_drag_forget(page);
		view_drag_forget(view);
		return;
	}
	if (view->callbacks.drag_start == NULL) {
		view->callbacks.drag_text(view->callbacks.context, view, data->items, data->count);
		return;
	}

	/* The selection of another agent's frame is copied, and has no picture. */
	memset(&drag, 0, sizeof(drag));
	drag.items = data->items;
	drag.count = data->count;
	drag.actions = BROWSER_DRAG_COPY;
	error = view->callbacks.drag_start(view->callbacks.context, view, &drag);
	if (error != 0) {
		page_drag_forget(page);
		view_drag_forget(view);
	}
}

/* Lets the view's own drag go. */
static void
view_drag_forget(
	struct browser_view *view)
{
	/* No drag, and none of its forms. */
	view->drag_page = NULL;
	bind_clipboard_data_release(&view->drag_forms);
}

/* Carries out a drop of files whose reading is done, and lets the view's drag go with it. */
static void
view_drag_round(
	struct browser_view *view)
{
	struct page *page;
	void *phase;
	int ready;
	int error;

	/* Only a drop waiting whose files are read. */
	page = view->page;
	ready = page_drag_ready(page);
	if (!ready)
		return;

	/* The page's listeners hear it, as a unit of the page's own. */
	phase = view_front_unit_begin(view, 1);
	error = page_drag_process(page);
	view_front_unit_end(phase);

	/* A script whose task was asked to end is no error of the page (the console said so). */
	if (error == VM_TERMINATED)
		error = 0;
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);

	/* The drag is over, unless the listeners left the page. */
	if (view->page == page && view->drag_page == page && !page->drag.active)
		view_drag_forget(view);
	view_changed(view);
}

/* Turns the words of browser_view_find into UTF-16 units, refusing no text and too many of them. */
static int
view_find_words(
	const char *text,
	struct wb_units *units)
{
	int error;

	wb_units_init(units);
	if (text == NULL)
		return EINVAL;
	error = wb_utf8_to_units((const unsigned char *)text, strlen(text), units);
	if (error != 0) {
		wb_units_release(units);
		return error;
	}
	if (units->length > VIEW_FIND_UNITS_MAX) {
		wb_units_release(units);
		return E2BIG;
	}

	/* Succeeded: the units are the caller's. */
	return 0;
}

/* Does a round of the search in the page and tells the program what it found; a view not seen is not searched. */
static void
view_find_round(
	struct browser_view *view)
{
	struct browser_find found;
	void *phase;
	int told;

	/* Nothing is looked for, and nothing of a search is left in the page. */
	if (view->hidden || (!view->find.on && view->page->find == NULL))
		return;

	/* A page shown anew, also one the history kept, is searched anew and marked from what it shows, without moving it. */
	if (view->find.on && view->page != view->find_page) {
		page_find_release(view->page);
		view->find.serial++;
		view->find.steps = 0;
		view->find.reveal = 0;
		view->find_page = view->page;
	}

	/* The page's text is read and searched, as a unit of the page's own. */
	phase = view_front_unit_begin(view, 1);
	told = page_find_round(view->page, &view->find, &found);
	view_front_unit_end(phase);
	if (told && view->callbacks.find_told != NULL)
		view->callbacks.find_told(view->callbacks.context, view, &found);
}

/* Tells whether the lists of a drag from outside are there, with their names. */
static int
view_offer_valid(
	const struct browser_drop *drop)
{
	const struct browser_clipboard_item *item;
	size_t index;
	int absolute;

	/* A list with a count. */
	if (drop == NULL)
		return 0;
	if ((drop->types == NULL && drop->type_count != 0U) || (drop->items == NULL && drop->count != 0U) ||
	    (drop->files == NULL && drop->file_count != 0U))
		return 0;

	/* Each type's name. */
	for (index = 0; index < drop->type_count; index++) {
		if (drop->types[index] == NULL)
			return 0;
	}

	/* Each file's path, which is absolute. */
	for (index = 0; index < drop->file_count; index++) {
		absolute = drop->files[index] != NULL && wb_os_path_is_absolute(drop->files[index]);
		if (!absolute)
			return 0;
	}

	/* Each item's name and bytes. */
	for (index = 0; index < drop->count; index++) {
		item = &drop->items[index];
		if (item->type == NULL || (item->data == NULL && item->length != 0U))
			return 0;
	}

	/* Succeeded: the lists can be read. */
	return 1;
}

/*
 * Starts the page's drag from outside with its types, and keeps forms with
 * nothing in them of what a drop could put in, which the moves answer by.
 */
static int
view_offer_types(
	struct browser_view *view,
	const struct browser_drop *drop)
{
	struct page *page;
	const char *type;
	size_t index;
	int differs;
	int html;
	int text;
	int taken;
	int error;

	/* The page's drag, whose listeners may end the one there and change the page. */
	page = view->page;
	error = page_drag_offer_types(page, drop->types, drop->type_count, &taken);
	view_drag_forget(view);
	if (error != 0)
		return error;
	if (!taken || view->page != page)
		return 0;
	view->drag_page = page;

	/* What a drop could put in: plain text (URLs too) and HTML. */
	text = 0;
	html = 0;
	for (index = 0; index < drop->type_count; index++) {
		type = page_drag_type(drop->types[index]);
		if (type == NULL)
			continue;
		differs = strcmp(type, "text/plain");
		if (!differs)
			text = 1;
		differs = strcmp(type, "text/uri-list");
		if (!differs)
			text = 1;
		differs = strcmp(type, "text/html");
		if (!differs)
			html = 1;
	}
	if (text)
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], "", 0U);
	if (error == 0 && html)
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_HTML], "", 0U);
	if (error != 0)
		return error;

	/* Succeeded: the drag is under way. */
	return 0;
}

/* Keeps the forms of what was dropped that a field or an editing host takes: the text (else the URLs), the HTML and the web data. */
static int
view_offer_forms(
	struct browser_view *view,
	const struct browser_drop *drop)
{
	const struct browser_clipboard_item *text;
	const struct browser_clipboard_item *item;
	int error;

	/* The forms with nothing in them go. */
	bind_clipboard_data_release(&view->drag_forms);

	/* The text, else the URLs' lines. */
	error = 0;
	text = view_offer_find(drop, "text/plain");
	if (text != NULL) {
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], text->data, text->length);
	} else {
		item = view_offer_find(drop, "text/uri-list");
		if (item != NULL)
			error = view_offer_urls(view, item);
	}
	if (error != 0)
		return error;

	/* The HTML and the web data. */
	item = view_offer_find(drop, "text/html");
	if (item != NULL)
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_HTML], item->data, item->length);
	item = view_offer_find(drop, "application/x-keiland-web-data");
	if (error == 0 && item != NULL)
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_WEB], item->data, item->length);
	if (error != 0)
		return error;

	/* Succeeded: the forms are kept. */
	return 0;
}

/* Finds the first item of a page's type among what was dropped, or NULL. */
static const struct browser_clipboard_item *
view_offer_find(
	const struct browser_drop *drop,
	const char *type)
{
	const char *given;
	size_t index;
	int differs;

	/* The first under one of the type's names. */
	for (index = 0; index < drop->count; index++) {
		given = page_drag_type(drop->items[index].type);
		if (given == NULL)
			continue;
		differs = strcmp(given, type);
		if (!differs)
			return &drop->items[index];
	}

	/* None of the type. */
	return NULL;
}

/* Keeps a form without its NULs; one over the clipboard's limit is left out. */
static int
view_offer_form(
	struct browser_view *view,
	const char *type,
	const void *data,
	size_t length)
{
	const char *bytes;
	char *copy;
	size_t index;
	size_t count;
	int error;

	/* A copy without the NULs. */
	bytes = data;
	copy = malloc(length + 1U);
	if (copy == NULL)
		return ENOMEM;
	count = 0U;
	for (index = 0; index < length; index++) {
		if (bytes[index] != '\0')
			copy[count++] = bytes[index];
	}

	/* Kept for the drop. */
	error = bind_clipboard_data_add(&view->drag_forms, type, copy, count);
	free(copy);
	if (error != 0 && error != EFBIG)
		return error;

	/* Succeeded: the form is kept, or left out. */
	return 0;
}

/* Keeps the URLs of a list (without its comments and empty lines) as plain text, one a line. */
static int
view_offer_urls(
	struct browser_view *view,
	const struct browser_clipboard_item *list)
{
	const char *bytes;
	char *lines;
	size_t start;
	size_t end;
	size_t length;
	int error;

	/* Room for every line with a newline between. */
	bytes = list->data;
	lines = malloc(list->length + 1U);
	if (lines == NULL)
		return ENOMEM;

	/* Each line but the comments and the empty ones. */
	length = 0U;
	for (start = 0; start < list->length; start = end + 1U) {
		end = start;
		while (end < list->length && bytes[end] != '\r' && bytes[end] != '\n')
			end++;
		if (end == start || bytes[start] == '#')
			continue;
		if (length != 0U)
			lines[length++] = '\n';
		memcpy(lines + length, bytes + start, end - start);
		length += end - start;
	}

	/* The text, when there was a URL. */
	error = 0;
	if (length != 0U)
		error = view_offer_form(view, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], lines, length);
	free(lines);
	if (error != 0)
		return error;

	/* Succeeded: the URLs are kept as text. */
	return 0;
}

/*
 * Gets the page ready for the view's own drag at a point of the view: 1 and
 * the pointer's place there when the drag is of the page shown and the point
 * is on it, 0 otherwise.
 */
static int
view_drag_at(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	struct page_pointer *pointer)
{
	int width;
	int height;

	/* Only the drag of the page shown. */
	if (view->page == NULL || view->drag_page != view->page)
		return 0;

	/* The boxes are the page's as it is now. */
	if (view_update(view) != 0 || view->page == NULL || view->drag_page != view->page)
		return 0;
	view_pointer_at(view, x, y, 0, modifiers, pointer);

	/* On the page. */
	width = (int)layout_to_px(view->page->layout.viewport_width);
	height = (int)layout_to_px(view->page->layout.viewport_height);
	if (pointer->client_x < 0 || pointer->client_y < 0 || pointer->client_x >= width || pointer->client_y >= height)
		return 0;

	/* Succeeded: the drag is at the point. */
	return 1;
}

/* A drag from outside comes over the view, or what it dropped arrives. */
int
browser_view_drag_offer(
	struct browser_view *view,
	const struct browser_drop *drop)
{
	int windowed;
	int valid;
	int error;

	/* The lists the program gives must be there. */
	valid = view_offer_valid(drop);
	if (!valid)
		return EINVAL;

	/* A view of its own threads: the program's thread only queues a copy. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_drag_offer(view, drop);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* A new drag with the types, which starts a drag of the page's. */
	error = 0;
	if (view->page != NULL && drop->type_count != 0U)
		error = view_offer_types(view, drop);

	/* The files dropped, for the drag from outside under way on the page shown, in place of items. */
	if (error == 0 && drop->file_count != 0U && view->page != NULL && view->drag_page == view->page && view->page->drag.outside) {
		error = page_drag_offer_files(view->page, drop->files, drop->file_count);
	} else if (error == 0 && drop->count != 0U && view->page != NULL && view->drag_page == view->page && view->page->drag.outside) {
		error = page_drag_offer_items(view->page, drop->items, drop->count);
		if (error == 0)
			error = view_offer_forms(view, drop);
	}

	/* The page's listeners may have changed it. */
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: the drag is told of. */
	return 0;
}

/* The view's own drag moves over the view: what a drop there would do is told (drag_answer). */
int
browser_view_drag_over(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	struct page_pointer pointer;
	unsigned action;
	int windowed;
	int error;
	int at;

	/* A view of its own threads: the program's thread only queues the move. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_drag_over(view, x, y, modifiers, flags);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* The page's answer for the point, none for a drag it does not take. */
	action = BROWSER_DRAG_NONE;
	error = 0;
	at = view_drag_at(view, x, y, modifiers, &pointer);
	if (at)
		error = page_drag_over(view->page, &pointer, &view->drag_forms, (flags & BROWSER_DRAG_OWN) != 0U, &action);
	else if (view->page != NULL)
		error = page_drag_leave(view->page);

	/* The page's listeners may have changed it; the program is told the answer even when the events failed. */
	view_changed(view);
	if (error != 0)
		action = BROWSER_DRAG_NONE;
	if (view->callbacks.drag_answer != NULL)
		view->callbacks.drag_answer(view->callbacks.context, view, action);
	if (error != 0)
		return error;

	/* Succeeded: the program knows what a drop would do. */
	return 0;
}

/* The drag left the view. */
int
browser_view_drag_leave(
	struct browser_view *view)
{
	struct page *page;
	int windowed;
	int outside;
	int error;

	/* A view of its own threads: the program's thread only queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_drag_leave(view);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* What the drag was over hears it leave; a drag from outside is over with it. */
	error = 0;
	page = view->page;
	outside = page != NULL && page->drag.active && page->drag.outside;
	if (page != NULL)
		error = page_drag_leave(page);
	if (outside && view->page == page && page->drag.outside && !page->drag.waiting) {
		page_drag_forget(page);
		view_drag_forget(view);
	}
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: the drag is off the page. */
	return 0;
}

/* The view's own drag is dropped at a point of the view: the page takes it, and the drag is over. */
int
browser_view_drag_drop(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	unsigned flags)
{
	struct page_pointer pointer;
	unsigned action;
	int windowed;
	int ended;
	int error;
	int at;

	/* A view of its own threads: the program's thread only queues the drop. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_drag_drop(view, x, y, modifiers, flags);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* The drop; one off the page takes the drag off it and ends it, so that a later end tells no operation. */
	action = BROWSER_DRAG_NONE;
	at = view_drag_at(view, x, y, modifiers, &pointer);
	if (at)
		error = page_drag_drop(view->page, &pointer, &view->drag_forms, (flags & BROWSER_DRAG_OWN) != 0U, &action);
	else if (view->page != NULL && view->drag_page == view->page)
		error = page_drag_leave(view->page);
	else
		return 0;

	/* A drop waiting for its files is carried out by a later round (view_drag_round). */
	if (view->page != NULL && view->drag_page == view->page && view->page->drag.waiting) {
		view_changed(view);
		return error;
	}

	/* The drag is over, and its source told so; the page as the drop left it is drawn again. */
	ended = 0;
	if (view->page != NULL)
		ended = page_drag_end(view->page, action);
	view_drag_forget(view);
	view_changed(view);
	if (error != 0)
		return error;
	if (ended != 0)
		return ended;

	/* Succeeded: the page has what was dropped, or took nothing. */
	return 0;
}

/* The drag is over, with what was done with it (BROWSER_DRAG_NONE: not dropped, or not started). */
int
browser_view_drag_end(
	struct browser_view *view,
	unsigned action)
{
	int windowed;
	int error;

	/* A view of its own threads: the program's thread only queues it. */
	windowed = view_front_window(view);
	if (windowed) {
		error = view_front_drag_end(view, action);
		return error;
	}

	/* The page's clock first: its handlers read it. */
	view_page_time_sync(view);

	/* The drag of the page shown ends; one a drop ended already is gone, and one waiting for its files goes on. */
	if (view->page != NULL && view->drag_page == view->page && view->page->drag.waiting)
		return 0;
	error = 0;
	if (view->page != NULL && view->drag_page == view->page)
		error = page_drag_end(view->page, action);
	view_drag_forget(view);
	view_changed(view);
	if (error != 0)
		return error;

	/* Succeeded: nothing is dragged. */
	return 0;
}

/* Puts the forms a page copies on the program's clipboard (page_clipboard_host). */
static int
view_clipboard_write(
	void *context,
	struct page *page,
	int writer,
	struct bind_window *window,
	const struct bind_clipboard_data *data,
	uint64_t *id)
{
	struct browser_view *view;
	int error;

	/* Only the page shown has a person to ask for it. */
	view = context;
	if (page != view->page)
		return EPERM;

	/* The view's clipboard. */
	error = view_clipboard_put(&view->clipboard, view, page, &view->callbacks, writer, window, data, id);
	if (error != 0)
		return error;

	/* Succeeded: the program has it, or answers later. */
	return 0;
}

/* A window whose writeText or read waits is gone (page_clipboard_host). */
static void
view_clipboard_gone(
	void *context,
	uint64_t id)
{
	struct browser_view *view;

	view = context;
	view_clipboard_forget(&view->clipboard, view, &view->callbacks, id);
}

/* Starts a script's read of the program's clipboard (page_clipboard_host). */
static int
view_clipboard_read_asked(
	void *context,
	struct page *page,
	struct bind_window *window,
	int all,
	uint64_t *id)
{
	struct browser_view *view;
	int error;

	/* Only the page shown has a person to ask for it. */
	view = context;
	if (page != view->page)
		return EPERM;

	/* The view's clipboard. */
	error = view_clipboard_read(&view->clipboard, view, page, &view->callbacks, window, all, id);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes, or came. */
	return 0;
}

/* Tells whether the person has let the page read the clipboard (page_clipboard_host). */
static int
view_clipboard_state_asked(
	void *context,
	struct page *page)
{
	struct browser_view *view;
	int state;

	/* A page that is not shown may not. */
	view = context;
	if (page != view->page)
		return BIND_CLIPBOARD_STATE_DENIED;

	/* Succeeded: what the person answered. */
	state = view_clipboard_read_state(&view->clipboard, page);
	return state;
}

/* Answers a request of the clipboard (browser.h).  In a view of its own threads the answer is queued for the view's thread. */
int
browser_view_clipboard_answer(
	struct browser_view *view,
	uint64_t id,
	int error,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct bind_clipboard_data data;
	int checked;
	int windowed;
	int status;

	/* What the program says: an answer it may not give ends the request too. */
	checked = view_clipboard_accept(error, items, count, &data);

	/* A view of its own threads: the program's thread only queues the answer. */
	windowed = view_front_window(view);
	if (windowed) {
		status = view_front_clipboard_answer(view, id, checked, &data);
	} else {
		/* The paste or the cut, drawn with what it changed. */
		view_page_time_sync(view);
		status = view_clipboard_answer(&view->clipboard, view, view->page, id, checked, &data);
		if (view->page != NULL)
			view_changed(view);
	}

	/* The forms were copied by whoever needed them. */
	bind_clipboard_data_release(&data);

	/* An answer that browser.h does not allow is said, and so is one there was no memory for. */
	if (checked == EINVAL && error != EINVAL)
		return EINVAL;

	/* The forms could not be copied. */
	if (checked == ENOMEM && error != ENOMEM)
		return ENOMEM;

	/* The answer could not be queued or carried out. */
	if (status != 0)
		return ENOMEM;

	/* Succeeded: the request is answered, or was over. */
	return 0;
}

/* Gives the program an error line of the view's console (the view's script thread). */
void
view_report(
	struct browser_view *view,
	const char *text)
{
	/* The line, as a page's own goes. */
	view_console(view, BIND_CONSOLE_ERROR, text, strlen(text));
}

/*
 * Whether a message port of the view still reaches another view's window (its
 * script thread).  The bridges whose end here has closed are ended first, so
 * that they count for nothing.
 */
static int
view_bridged(
	struct browser_view *view)
{
	struct view_frames *frames;
	size_t count;

	/* Only a view with threads of its own reaches another view's window. */
	frames = NULL;
	if (view->front != NULL)
		frames = view_front_frames(view->front);
	if (frames == NULL)
		return 0;

	/* The round first, then what is left. */
	view_remotes_bridges_round(frames);
	count = view_remotes_bridges_count(frames);
	return count != 0U;
}

/* Passes a page's console line to the caller. */
static void
view_console(
	void *context,
	int level,
	const char *text,
	size_t length)
{
	struct browser_view *view;

	/* The callback, when there is one. */
	view = context;
	if (view->callbacks.console != NULL)
		view->callbacks.console(view->callbacks.context, view, level, text, length);
}

/*
 * Notes the time a script took in the table of the scripts that ran longest
 * (the longest 8, longest first; a script already in it gains the time).  A
 * script's key is its URL, or its document's URL and "#inline" for an
 * inline one, cut to its last bytes when too long.
 */
static void
view_script_time(
	void *context,
	const char *name,
	int known_inline,
	int64_t microseconds)
{
	static const char suffix[] = "#inline";
	struct browser_stat_script *table;
	struct browser_stat_script entry;
	struct browser_view *view;
	struct wb_mutex *lock;
	size_t name_length;
	size_t suffix_length;
	size_t total;
	size_t skip;
	size_t index;
	size_t lowest;
	size_t out;
	unsigned count;

	/* The key of the script. */
	view = context;
	if (name == NULL)
		name = "";
	name_length = strlen(name);
	suffix_length = 0;
	if (known_inline)
		suffix_length = sizeof(suffix) - 1U;
	total = name_length + suffix_length;
	skip = 0;
	if (total > BROWSER_STATS_URL - 1U)
		skip = total - (BROWSER_STATS_URL - 1U);
	out = 0;
	for (index = skip; index < total; index++) {
		if (index < name_length) {
			entry.url[out] = name[index];
		} else {
			entry.url[out] = suffix[index - name_length];
		}
		out++;
	}
	entry.url[out] = '\0';
	entry.microseconds = microseconds;

	/* The table, under the lock browser_view_stats copies it with. */
	lock = &view->stats_lock;
	wb_mutex_lock(lock);
	table = view->stats.scripts;
	count = view->stats.script_count;

	/* A script already in it gains the time. */
	for (index = 0; index < count; index++) {
		if (strcmp(table[index].url, entry.url) == 0) {
			table[index].microseconds += microseconds;
			break;
		}
	}

	/* A new one takes a free place, or the place of the shortest when it ran longer. */
	if (index == count) {
		if (count < VIEW_STATS_SCRIPTS) {
			table[count] = entry;
			view->stats.script_count = count + 1U;
			index = count;
		} else {
			lowest = 0;
			for (index = 1; index < count; index++) {
				if (table[index].microseconds < table[lowest].microseconds)
					lowest = index;
			}
			if (microseconds <= table[lowest].microseconds) {
				wb_mutex_unlock(lock);
				return;
			}
			table[lowest] = entry;
			index = lowest;
		}
	}

	/* Keeps the longest first: the changed one moves up past the shorter. */
	while (index > 0 && table[index].microseconds > table[index - 1U].microseconds) {
		entry = table[index];
		table[index] = table[index - 1U];
		table[index - 1U] = entry;
		index--;
	}
	wb_mutex_unlock(lock);
}

/* Tells the view's console, as a warning, that the instance's storage could not save. */
static void
view_storage_failed(
	struct browser_view *view,
	int error)
{
	char line[128];
	int length;

	/* The line, with the backend's reason. */
	length = snprintf(line, sizeof(line), "storage: could not save (%s)", wb_os_error_text(error));
	if (length < 0)
		return;
	if ((size_t)length >= sizeof(line))
		length = (int)sizeof(line) - 1;

	/* The program's console, when it has one. */
	if (view->callbacks.console != NULL)
		view->callbacks.console(view->callbacks.context, view, 1, line, (size_t)length);
}

/*
 * Makes the renderer ready for a target on the caller's device: made at
 * the first drawing, and made again when the target's format or final
 * layout differs from the one its pass was made for.
 */
static int
view_gpu_ready(
	struct browser_view *view,
	const struct browser_target *target)
{
	VkResult result;
	int usable;
	int error;

	/* Without the caller's GPU there is nothing to draw with. */
	if (!view->has_device)
		return ENODEV;

	/* A renderer made for another kind of target goes. */
	if (view->gpu_open) {
		if (view->gpu_format != target->format || view->gpu_layout != target->new_layout)
			view_gpu_close(view);
	}

	/* A renderer for this kind of target is there. */
	if (view->gpu_open) {
		view_gpu_target(view, target);
		return 0;
	}

	/* The renderer on the caller's device, its pass for the target's format and final layout. */
	result = paint_gpu_open(
		&view->gpu,
		view->device.instance,
		view->device.physical,
		view->device.queue_family,
		view->device.device,
		target->format,
		target->new_layout,
		PAINT_GPU_LAYER_BUDGET_DEFAULT);
	if (result != VK_SUCCESS) {
		error = view_gpu_failed(view, view->gpu.operation, result);
		paint_gpu_close(&view->gpu);
		return error;
	}

	/* A device made with the extensions of shared images reads them, where their format can be imported. */
	if ((view->device.flags & BROWSER_GPU_SHARED_IMAGES) != 0U) {
		usable = gpu_share_usable(view->device.instance, view->device.physical);
		view->gpu.shared_images = usable;
	}

	/* Succeeded: the renderer draws this kind of target. */
	view->gpu_open = 1;
	view->gpu_format = target->format;
	view->gpu_layout = target->new_layout;
	view_gpu_target(view, target);
	return 0;
}

/* Tells the renderer the image it draws into now, the rows above the page in it, and whether a backdrop-filter can copy the page out of it (none is known before the first frame). */
static void
view_gpu_target(
	struct browser_view *view,
	const struct browser_target *target)
{
	view->gpu.target_image = target->image;
	view->gpu.target_copy = (target->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0U;
	view->gpu.origin_y = target->offset_y;
}

/* Tells the maker of shared images of a device a view was given: one that can share is noted, one that cannot ends the wait for one. */
static void
view_gpu_tell(
	const struct browser_gpu *gpu)
{
	/* A device that cannot import the pictures will never have them. */
	if ((gpu->flags & BROWSER_GPU_SHARED_IMAGES) == 0U) {
		gpu_share_expect(0);
		return;
	}

	/* Succeeded: noted, the first one staying. */
	gpu_share_note(gpu->instance, gpu->physical);
}

/* Releases the renderer and the framebuffers on the caller's device, once the device has finished with them. */
static void
view_gpu_close(
	struct browser_view *view)
{
	/* Nothing was made. */
	if (!view->gpu_open)
		return;

	/* The device's work that may still use them. */
	(void)vkDeviceWaitIdle(view->device.device);

	/* The framebuffers (made in the renderer's pass), then the renderer. */
	view_framebuffers_release(view);
	paint_gpu_close(&view->gpu);
	view->gpu_open = 0;
}

/* Destroys the framebuffers made for the caller's image views, oldest first. */
static void
view_framebuffers_release(
	struct browser_view *view)
{
	size_t index;

	/* Each framebuffer, oldest first. */
	for (index = 0; index < view->framebuffer_count; index++)
		vkDestroyFramebuffer(view->device.device, view->framebuffers[index].framebuffer, NULL);
	view->framebuffer_count = 0;
}

/*
 * Finds the framebuffer over a target's image view at its size, or makes
 * one in the renderer's pass (the oldest goes when the view keeps as many
 * as it can; the drawing into it has finished, as the caller promises).
 */
static int
view_framebuffer(
	struct browser_view *view,
	const struct browser_target *target,
	VkFramebuffer *framebuffer)
{
	struct view_framebuffer *kept;
	VkFramebufferCreateInfo create;
	VkResult result;
	size_t index;
	int error;

	/* One made for this image view at this size. */
	for (index = 0; index < view->framebuffer_count; index++) {
		kept = &view->framebuffers[index];
		if (kept->image_view != target->view)
			continue;
		if (kept->width != target->width || kept->height != target->height)
			continue;

		/* Found: the one to draw through. */
		*framebuffer = kept->framebuffer;
		return 0;
	}

	/* A full table lets its oldest go. */
	if (view->framebuffer_count == VIEW_FRAMEBUFFERS_MAX) {
		vkDestroyFramebuffer(view->device.device, view->framebuffers[0].framebuffer, NULL);
		memmove(view->framebuffers, view->framebuffers + 1, (VIEW_FRAMEBUFFERS_MAX - 1U) * sizeof(view->framebuffers[0]));
		view->framebuffer_count--;
	}

	/* The framebuffer over the image view, in the renderer's pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	create.renderPass = view->gpu.pass;
	create.attachmentCount = 1U;
	create.pAttachments = &target->view;
	create.width = target->width;
	create.height = target->height;
	create.layers = 1U;
	kept = &view->framebuffers[view->framebuffer_count];
	result = vkCreateFramebuffer(view->device.device, &create, NULL, &kept->framebuffer);
	if (result != VK_SUCCESS) {
		error = view_gpu_failed(view, "vkCreateFramebuffer", result);
		return error;
	}

	/* Succeeded: kept for the next frames into the same image. */
	kept->image_view = target->view;
	kept->width = target->width;
	kept->height = target->height;
	view->framebuffer_count++;
	*framebuffer = kept->framebuffer;
	return 0;
}

/* Keeps which Vulkan call failed and what it returned, for browser_view_gpu_failure; reports EIO. */
static int
view_gpu_failed(
	struct browser_view *view,
	const char *operation,
	VkResult result)
{
	/* The failure, for the caller's message. */
	view->failure.operation = operation;
	view->failure.result = result;

	/* The error the drawing reports. */
	return EIO;
}

/* Describes a place of the view to the page: in the document (scrolled) and in the viewport, whole pixels. */
static void
view_pointer_at(
	const struct browser_view *view,
	float x,
	float y,
	int button,
	uint32_t modifiers,
	struct page_pointer *pointer)
{
	/* The viewport's place, and the document's below the scroll. */
	memset(pointer, 0, sizeof(*pointer));
	pointer->client_x = (int)floorf(x);
	pointer->client_y = (int)floorf(y);
	pointer->x = pointer->client_x;
	pointer->y = pointer->client_y + (int)(view->scroll_y / LAYOUT_UNIT);

	/* The button, the modifiers, and the clicks in a row of the press or release under way. */
	pointer->button = button;
	pointer->buttons = view->buttons_down;
	pointer->modifiers = view_bind_modifiers(modifiers);
	pointer->clicks = view->clicks;
}

/* The DOM's bit of a pointer button in the buttons held (main 1, secondary 2, middle 4, back 8, forward 16). */
static unsigned
view_button_bit(
	int button)
{
	/* The buttons the DOM numbers. */
	if (button == BROWSER_BUTTON_PRIMARY)
		return 1U;
	if (button == BROWSER_BUTTON_SECONDARY)
		return 2U;
	if (button == BROWSER_BUTTON_MIDDLE)
		return 4U;
	if (button == BROWSER_BUTTON_BACK)
		return 8U;
	if (button == BROWSER_BUTTON_FORWARD)
		return 16U;

	/* Any other holds no bit. */
	return 0U;
}

/* Turns the view's modifier bits into the binding's. */
static unsigned
view_bind_modifiers(
	uint32_t modifiers)
{
	unsigned bits;

	/* Each modifier held. */
	bits = 0;
	if ((modifiers & BROWSER_MOD_SHIFT) != 0U)
		bits |= BIND_MOD_SHIFT;
	if ((modifiers & BROWSER_MOD_CTRL) != 0U)
		bits |= BIND_MOD_CTRL;
	if ((modifiers & BROWSER_MOD_ALT) != 0U)
		bits |= BIND_MOD_ALT;
	if ((modifiers & BROWSER_MOD_META) != 0U)
		bits |= BIND_MOD_META;

	/* The binding's bits. */
	return bits;
}

/*
 * Asks the caller to draw the view again when the page's scripts changed
 * its document, its focus or its scroll, and tells it of a new title.
 */
static void
view_changed(
	struct browser_view *view)
{
	int layout;
	int paint;

	/* No page, no change. */
	if (view->page == NULL)
		return;

	/* A scroll the scripts asked for is the view's, drawn again. */
	if (view->page->scroll_requested) {
		view_take_scroll(view);

		/* A document not laid out yet has no height to keep the scroll in: the layout does that once it is made. */
		if (!page_needs_layout(view->page))
			view_clamp_scroll(view, 0);
		view_redraw(view);
	}

	/* A document the scripts changed: drawn again, and its title may be new. */
	layout = page_needs_layout(view->page);
	if (layout) {
		view_redraw(view);
		view_update_title(view);
		return;
	}

	/* A focus that moved: drawn again with its ring. */
	paint = page_needs_paint(view->page);
	if (paint)
		view_redraw(view);
}

/*
 * The click of the main button at a place in the view: the page's scripts
 * get it first; unless they cancel it, the link under it is followed.
 */
static int
view_click(
	struct browser_view *view,
	float x,
	float y,
	uint32_t modifiers,
	uint32_t contact)
{
	struct page_pointer pointer;
	struct wb_buffer href;
	int canceled;
	int follow;
	int error;

	/* No page, nothing to click. */
	if (view->page == NULL)
		return 0;

	/* The boxes the click lands on are the page's as it is now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The page's scripts get the click first; a canceled click opens no link. */
	view_pointer_at(view, x, y, BROWSER_BUTTON_PRIMARY, modifiers, &pointer);
	pointer.contact = contact;
	error = page_mouse_click(view->page, &pointer, &canceled);
	if (error != 0)
		return error;
	view_changed(view);
	if (canceled) {
		view->page->pointers[0].click = NULL;
		view->page->pointers[0].link = NULL;
		return 0;
	}

	/* A page the listeners changed is laid out again before the element the click landed on is looked for. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* What the click does to that element (found once): a link in an iframe's document, a form control, a link the page follows, or the link the view follows itself. */
	wb_buffer_init(&href);
	follow = 0;
	error = page_click_activate(view->page, &pointer, &href, &follow);
	view_changed(view);
	if (error == 0 && follow) {
		view_drop_refresh(view);
		view_follow_link(view, wb_buffer_string(&href), NULL, 0, NULL, NULL);
	}
	wb_buffer_release(&href);
	return error;
}

/* Ends a selection's drag at the release of the main button, after its click (nothing for another button, or a press). */
static int
view_selecting_release(
	struct browser_view *view,
	float x,
	float y,
	int button,
	int pressed,
	uint32_t modifiers)
{
	struct page_pointer pointer;
	int error;

	/* Only the main button's release of a press that drags. */
	if (pressed || button != BROWSER_BUTTON_PRIMARY || view->page == NULL ||
	    (view->page->selecting.node == NULL && view->page->text_drag.element == NULL))
		return 0;

	/* The selection where the release is, in the boxes the click left. */
	error = view_update(view);
	if (error != 0)
		return error;
	view_pointer_at(view, x, y, button, modifiers, &pointer);
	error = page_selecting_release(view->page, &pointer);
	if (error != 0)
		return error;
	view_changed(view);

	/* Succeeded: the drag is over. */
	return 0;
}

/*
 * Gives a view opened for a page's request what the request left it: the
 * name its first document's window takes, the sandboxing flags its
 * documents are born in (already set), and a copy of the sessionStorage of
 * the view that asked, under the instance's storage lock.
 */
static int
view_open_options(
	struct browser_view *view,
	const struct browser_view_options *options)
{
	int error;

	/* The sandbox and the name, which the first document takes. */
	view->open_sandbox = options->sandbox;
	if (options->window_name != NULL && options->window_name[0] != '\0') {
		view->open_name = strdup(options->window_name);
		if (view->open_name == NULL)
			return ENOMEM;
	}

	/* A copy of the opener's session areas (of its views of the same instance only). */
	if (options->session_source == NULL)
		return 0;
	if (options->session_source->instance != view->instance) {
		free(view->open_name);
		view->open_name = NULL;
		return EINVAL;
	}
	error = page_storage_copy_session(view->instance, &options->session_source->session_areas, options->session_origin, &view->session_areas);
	if (error != 0) {
		free(view->open_name);
		view->open_name = NULL;
		page_storage_release(&view->session_areas);
	}
	return error;
}

/* Lets go of what view_open_options gave a view: the name left and the session areas. */
static void
view_open_release(
	struct browser_view *view)
{
	free(view->open_name);
	view->open_name = NULL;
	page_storage_release(&view->session_areas);
	wb_vector_release(&view->session_areas);
}

/*
 * Hands the program the new window the page's scripts asked for (the open_window callback), when it opens windows
 * and the location is one the document that asked may open.
 */
static void
view_script_open(
	struct browser_view *view)
{
	struct bind_open_request asked;
	struct browser_open_request request;
	struct net_url target;
	struct wb_buffer line;
	struct wb_buffer referrer;
	uint64_t serial;
	int error;

	/* The request, if any. */
	if (!bind_take_open(view->page->window, &asked))
		return;

	/* Not a script URL, which has no window to run in, nor a data: URL as a top-level document. */
	if (view->callbacks.open_window == NULL || view_link_runs_script(asked.url) || view_refuses_top_data(view, asked.url)) {
		bind_open_request_release(&asked);
		return;
	}

	/* Nor a URL of a scheme that no view opens, whose window would stay empty. */
	if (view_refuses_scheme(view, asked.base, asked.url, 0)) {
		bind_open_request_release(&asked);
		return;
	}

	/* A document that is not a local file opens no local file (the console says so, as other browsers do); it is the asking document that counts, not the top's. */
	if (!page_may_open(asked.base, asked.url)) {
		wb_buffer_init(&line);
		if (wb_buffer_printf(&line, "Not allowed to load local resource: %s", asked.url) == 0)
			view_console(view, 2, wb_buffer_string(&line), line.length);
		wb_buffer_release(&line);
		bind_open_request_release(&asked);
		return;
	}

	/*
	 * The Referer the first request carries: the asking document's location under the policy the request was made
	 * with.  An object URL's Blob is read now, while the page that made it is here, for the view the program makes.
	 */
	wb_buffer_init(&referrer);
	serial = 0;
	if (strncmp(asked.url, "blob:", 5U) == 0) {
		error = view_hold_blob(view, &asked, &referrer, &serial);
		if (error != 0) {
			wb_buffer_release(&referrer);
			bind_open_request_release(&asked);
			return;
		}
	} else if (net_url_parse(asked.url, strlen(asked.url), NULL, &target) == 0) {
		(void)net_http_referer(asked.source, &target, asked.referrer_policy, &referrer);
		net_url_release(&target);
	}

	/* The program opens the window. */
	memset(&request, 0, sizeof(request));
	request.url = asked.url;
	request.name = asked.name;
	request.referrer = wb_buffer_string(&referrer);
	request.opener_origin = asked.opener_origin;
	request.method = asked.method;
	request.body = asked.body;
	request.body_length = asked.body_length;
	request.content_type = asked.content_type;
	request.sandbox = asked.sandbox;
	request.noopener = asked.noopener;
	request.popup = asked.popup;
	request.width = asked.width;
	request.height = asked.height;
	request.background = asked.background;
	request.window_number = asked.ticket.number;
	error = view->callbacks.open_window(view->callbacks.context, view, &request);

	/* The number is the program's when it took the request, and goes back with the request otherwise. */
	if (error == 0)
		asked.ticket.number = 0U;
	if (error != 0 && serial != 0)
		wb_instance_blob_drop(view->instance, serial);
	wb_buffer_release(&referrer);
	bind_open_request_release(&asked);
}

/*
 * Reads the Blob of an object URL a page asks to open in a new window and has the instance hold it, under *serial, with
 * the policies of the page shown and the document.referrer its document reads, which is appended to *referrer too.
 * Only a document of the URL's origin opens it (the console says so otherwise, as other browsers do).  Returns 0,
 * EACCES for another origin's, ENOENT for a URL that names no Blob of the page shown or of a frame of its origin
 * (revoked), or ENOMEM.
 */
static int
view_hold_blob(
	struct browser_view *view,
	const struct bind_open_request *asked,
	struct wb_buffer *referrer,
	uint64_t *serial)
{
	const struct bind_origin *top;
	struct wb_instance_blob *blob;
	struct net_url target;
	struct net_url inner;
	struct wb_buffer path;
	struct wb_buffer url;
	struct wb_buffer line;
	int status;
	int same;
	int error;

	/* The asking document's origin; an opaque one's only when the page shown is opaque too, whose table is read. */
	same = view_blob_origin_is(asked->url, asked->opener_origin);
	top = bind_window_origin(view->page->window);
	if (strcmp(asked->opener_origin, "null") == 0 && top->kind != BIND_ORIGIN_OPAQUE)
		same = 0;
	if (!same) {
		wb_buffer_init(&line);
		if (wb_buffer_printf(&line, "Not allowed to load local resource: %s", asked->url) == 0)
			view_console(view, 2, wb_buffer_string(&line), line.length);
		wb_buffer_release(&line);
		return EACCES;
	}

	/* Held under the URL as the new view resolves it. */
	wb_buffer_init(&path);
	wb_buffer_init(&url);
	blob = NULL;
	error = page_resolve_document("about:blank", asked->url, &path);
	if (error == 0) {
		blob = wb_instance_blob_new(wb_buffer_string(&path));
		if (blob == NULL)
			error = ENOMEM;
	}

	/* The bytes and the type, and the policies its document takes. */
	if (error == 0) {
		error = page_script_fetch_blob(view->page, view->page->window, asked->url, &blob->bytes, &url, &blob->type, &status);
		if (error == ENOENT)
			error = bind_object_url_kept(view->page->window, asked->url, &blob->bytes, &blob->type);
	}
	if (error == 0)
		error = bind_csp_carry(view->page->window, &blob->policies);

	/* The referrer, made as for the URL the object URL holds, which is of the asking document's origin. */
	memset(&target, 0, sizeof(target));
	memset(&inner, 0, sizeof(inner));
	if (error == 0 && net_url_parse(asked->url, strlen(asked->url), NULL, &target) == 0 &&
	    net_url_parse(target.path, strlen(target.path), NULL, &inner) == 0)
		error = net_http_referer(asked->source, &inner, asked->referrer_policy, &blob->referrer);
	net_url_release(&target);
	net_url_release(&inner);
	if (error == 0)
		error = wb_buffer_append(referrer, blob->referrer.data, blob->referrer.length);
	wb_buffer_release(&path);
	wb_buffer_release(&url);
	if (error != 0) {
		wb_instance_blob_free(blob);
		return error;
	}

	/* Succeeded: the instance holds it until the new view takes it. */
	*serial = wb_instance_blob_hold(view->instance, blob);
	return 0;
}

/*
 * Hands the program the full screen the page's script asked to enter or to leave (the fullscreen callback); a program
 * that cannot, or that answers it cannot, gives the script a refusal.
 */
static void
view_script_fullscreen(
	struct browser_view *view)
{
	int taken;
	int enter;
	int error;

	/* The request, if any. */
	taken = bind_take_fullscreen(view->page->window, &enter);
	if (!taken)
		return;

	/* The program's answer; one without the callback cannot. */
	error = ENOTSUP;
	if (view->callbacks.fullscreen != NULL)
		error = view->callbacks.fullscreen(view->callbacks.context, view, enter);

	/* A refused enter is told to the script (a leave has nothing to refuse). */
	if (error != 0 && enter && view->page != NULL)
		bind_window_set_fullscreen(view->page->window, BROWSER_FULLSCREEN_REFUSED);
}

/*
 * Before the page shown is left: its script drops its fullscreen elements with no event, and the program, when the
 * document held or had asked for the full screen, leaves it.
 */
static void
view_fullscreen_left(
	struct browser_view *view)
{
	int held;

	/* What the document held or asked for. */
	held = bind_window_fullscreen_left(view->page->window);
	if (!held || view->callbacks.fullscreen == NULL)
		return;
	(void)view->callbacks.fullscreen(view->callbacks.context, view, 0);
}

/*
 * Opens a page's request for a new window (struct browser_open_request) in a view made for it, as the view's first
 * step: the request's location, with its method and body, and the Referer it gives.  A view of its own threads only
 * queues the load.
 */
int
browser_view_open(
	struct browser_view *view,
	const struct browser_open_request *request)
{
	struct wb_instance_blob *taken;
	struct wb_buffer path;
	const char *referrer;
	int post;
	int error;

	/* The request, checked. */
	if (view == NULL || request == NULL || request->url == NULL)
		return EINVAL;
	post = 0;
	if (request->method != NULL) {
		if (strcmp(request->method, "POST") == 0)
			post = 1;
		else if (strcmp(request->method, "GET") != 0)
			return EINVAL;
	}
	if (post && request->content_type != NULL && strpbrk(request->content_type, "\r\n") != NULL)
		return EINVAL;

	/* A view of its own threads: the program's thread only queues the load. */
	if (view_front_window(view))
		return view_front_open(view, request);

	/* The location, as a link would give it. */
	wb_buffer_init(&path);
	error = page_resolve_document("about:blank", request->url, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* The Referer is the request's already (under its policy), sent as it is. */
	referrer = request->referrer != NULL && request->referrer[0] != '\0' ? request->referrer : NULL;

	/* The Blob of an object URL, read when the page asked for the window, is the view's from now on. */
	if (strncmp(wb_buffer_string(&path), "blob:", 5U) == 0) {
		taken = wb_instance_blob_take(view->instance, wb_buffer_string(&path));
		if (taken != NULL) {
			wb_instance_blob_free(view->opened_blob);
			view->opened_blob = taken;
		}
	}
	view_before_unload(view);
	view->opening = 1;
	if (post && page_net_is_remote(wb_buffer_string(&path)) && view->loader != NULL)
		error = view_start_request(view, wb_buffer_string(&path), VIEW_STEP_NEW, view->history_index, referrer, NET_REFERRER_UNSAFE_URL,
		    request->opener_origin, "POST", request->content_type, request->body, request->body_length);
	else
		error = view_navigate(view, wb_buffer_string(&path), VIEW_STEP_NEW, view->history_index, referrer, NET_REFERRER_UNSAFE_URL, request->opener_origin, NULL);
	view->opening = 0;
	wb_buffer_release(&path);
	return error;
}

/*
 * Carries out the navigation to another document the shown page's scripts
 * asked for, as a link the program may allow or deny: a new step of the
 * history, or one in place of the step shown (location.replace, and a
 * navigation before the load event ends).
 */
static void
view_script_navigation(
	struct browser_view *view)
{
	int entries;

	/* A history.go() past the document's own entries goes through the history (none when a navigation was asked too). */
	entries = bind_take_history_go(view->page->window);
	if (entries != 0) {
		view_history_go(view, entries);
		return;
	}

	/* From the page shown's location, a replacing one in place of its step. */
	view_script_navigation_of(view, view->page, view->path, VIEW_STEP_REPLACE, view->history_index);
}

/*
 * Goes the entries history.go() asked for past the shown document's own, across the documents of the history
 * (negative: back): to the step whose document holds that entry, and there to the entry.
 */
static void
view_history_go(
	struct browser_view *view,
	int entries)
{
	size_t index;
	uint32_t entry;
	int found;

	/* The history as the page's scripts left it. */
	(void)view_update_location(view);

	/* The step whose document holds the entry. */
	found = view_history_find(view, entries, &index, &entry);
	if (!found)
		return;

	/* The step, as the program's Back and Forward take it (a failure is reported on the way). */
	(void)view_step_go(view, index, entry);
}

/*
 * Finds the step whose document holds the entry that many entries past the shown document's own (negative: back), and
 * the entry's number among that document's (from 0); 0 when the history does not reach that far.
 */
static int
view_history_find(
	const struct browser_view *view,
	int entries,
	size_t *index,
	uint32_t *entry)
{
	size_t step;
	uint32_t left;

	/* The step whose document holds the entry, counted from the one shown. */
	step = view->history_index;
	if (entries < 0) {
		left = (uint32_t)-(int64_t)entries;
		for (;;) {
			if (step == 0)
				return 0;
			step--;
			if (left <= view->history_entries[step])
				break;
			left -= view->history_entries[step];
		}

		/* Counted back from that document's last entry. */
		*entry = view->history_entries[step] - left;
	} else {
		left = (uint32_t)entries;
		for (;;) {
			if (step + 1U >= view->history_count)
				return 0;
			step++;
			if (left <= view->history_entries[step])
				break;
			left -= view->history_entries[step];
		}

		/* Counted on from that document's first entry. */
		*entry = left - 1U;
	}
	*index = step;

	/* Succeeded: the step is found. */
	return 1;
}

/* Tells how far the session history reaches from the entry shown, the document's own entries among the steps' (struct view_reach). */
static void
view_history_reach(
	const struct browser_view *view,
	struct view_reach *reach)
{
	const struct page *page;
	uint32_t own;
	uint32_t at;
	size_t index;
	int stopped;
	int touched;

	/* No history reaches nowhere. */
	memset(reach, 0, sizeof(*reach));
	if (view->history_index >= view->history_count)
		return;

	/* The document shown counts its entries and where it is among them; one whose scripts were stopped cannot move among them. */
	stopped = 1;
	page = view->page;
	if (page != NULL && page->window != NULL)
		stopped = bind_window_was_terminated(page->window);
	if (!stopped) {
		own = bind_window_history_own(page->window);
		at = bind_window_history_at(page->window);
		if (at > own)
			at = own;
		reach->own_before = at - 1U;
		reach->own_after = own - at;
	}

	/* The steps of the documents before add their entries. */
	reach->before = reach->own_before;
	for (index = 0; index < view->history_index; index++)
		reach->before += view->history_entries[index];

	/* Those of the documents after add theirs. */
	reach->after = reach->own_after;
	for (index = view->history_index + 1U; index < view->history_count; index++)
		reach->after += view->history_entries[index];

	/* Where one press of Back or Forward goes. */
	touched = view_history_touched(view);
	reach->back = view_history_back(view, reach, touched);
	reach->forward = view_history_forward(view, reach, touched);
}

/*
 * The entries one press of Back moves (negative; 0: none): one entry of a touched document, else to the last entry of
 * the nearest earlier step the history does not pass over.
 */
static int32_t
view_history_back(
	const struct browser_view *view,
	const struct view_reach *reach,
	int touched)
{
	uint32_t passed;
	size_t index;

	/* A document the user touched is gone through entry by entry. */
	if (touched && reach->own_before != 0U)
		return -1;

	/* Down the earlier steps, over those marked to be passed. */
	passed = 0;
	for (index = view->history_index; index > 0U; index--) {
		if (view->history_marks[index - 1U] != VIEW_MARK_SKIP)
			return -(int32_t)(reach->own_before + passed + 1U);
		passed += view->history_entries[index - 1U];
	}

	/* Nowhere to go. */
	return 0;
}

/*
 * The entries one press of Forward moves (0: none): within the document shown (one entry of a touched one, to the last
 * of an untouched one), else to the next step the history does not pass over, at the first entry of a document that was
 * left touched and at the last one of any other.
 */
static int32_t
view_history_forward(
	const struct browser_view *view,
	const struct view_reach *reach,
	int touched)
{
	uint32_t passed;
	size_t index;

	/* The document shown has later entries. */
	if (reach->own_after != 0U) {
		if (touched)
			return 1;
		return (int32_t)reach->own_after;
	}

	/* Up the later steps, over those marked to be passed. */
	passed = 0;
	for (index = view->history_index + 1U; index < view->history_count; index++) {
		if (view->history_marks[index] == VIEW_MARK_SKIP) {
			passed += view->history_entries[index];
			continue;
		}
		if (view->history_marks[index] == VIEW_MARK_TOUCHED)
			return (int32_t)(passed + 1U);
		return (int32_t)(passed + view->history_entries[index]);
	}

	/* Nowhere to go. */
	return 0;
}

/* Records that the user's input went to a frame of another agent, which touches the page shown with it (bind_window_history_touch). */
void
view_history_touch(
	struct browser_view *view)
{
	/* The frame's own window hears of it in its agent; the page shown, here. */
	if (view->page != NULL)
		bind_window_history_touch(view->page->window);
}

/* Whether the program's Back and Forward stop at each entry of the page shown: the user touched it, or nothing can tell. */
static int
view_history_touched(
	const struct browser_view *view)
{
	const struct page *page;
	int stopped;
	int touched;

	/* A page not there, or whose scripts were stopped, is taken as touched. */
	page = view->page;
	if (page == NULL || page->window == NULL)
		return 1;
	stopped = bind_window_was_terminated(page->window);
	if (stopped)
		return 1;
	touched = bind_window_history_touched(page->window);
	return touched;
}

/*
 * Marks the step shown as it is left (fresh: for a new step): touched, or passed over when a script sends its untouched
 * page to a new step.  A mark to pass over stays until the step is left touched.
 */
static void
view_history_mark(
	struct browser_view *view,
	int fresh)
{
	uint8_t mark;
	int touched;

	/* Only the step of a page shown. */
	if (view->page == NULL || view->history_index >= view->history_count)
		return;

	/* What the user did with its document. */
	mark = 0;
	touched = view_history_touched(view);
	if (touched)
		mark = VIEW_MARK_TOUCHED;
	else if ((fresh && view->leaving_scripted) || view->history_marks[view->history_index] == VIEW_MARK_SKIP)
		mark = VIEW_MARK_SKIP;
	view->history_marks[view->history_index] = mark;
}

/*
 * Shows the page of a step of the history in place of the one shown, its document at the entry of that number among its
 * own (from 0); the step shown is loaded again instead (a reload), at no entry in particular.
 */
static int
view_step_go(
	struct browser_view *view,
	size_t index,
	uint32_t entry)
{
	const struct view_left *left;
	const char *entry_url;
	const char *url;
	char *location;
	size_t slot;
	int reload;
	int error;

	/* The step shown is a reload. */
	reload = 0;
	if (index == view->history_index)
		reload = 1;

	/* A page a POST brought is not loaded again without the person's word, which the program is asked for. */
	if (reload && view->history_post[index].posted) {
		view_resubmit_ask(view, index);
		return 0;
	}

	/* A step whose page is neither kept nor to be asked for again fails at once: the page shown stays, and its refresh with it. */
	for (slot = 0; slot < view->kept_count; slot++) {
		if (view->kept[slot].index == index)
			break;
	}
	if (!reload && view->history_post[index].posted && slot == view->kept_count) {
		view_failed(view, view->history[index], ECANCELED, view_resend);
		return ECANCELED;
	}

	/* The page shown hears beforeunload, which may give its step another URL (replaceState) for the reload to go to. */
	view_drop_refresh(view);
	view_before_unload(view);
	(void)view_update_location(view);

	/* A page kept for that step comes back as it was left. */
	error = ENOENT;
	if (!reload)
		error = view_restore(view, index);
	if (error != 0 && error != ENOENT)
		return error;

	/* A kept page may have been left at another of its entries: it goes to the one asked for. */
	if (error == 0) {
		if (view->history_index == index && view->page != NULL) {
			error = bind_window_history_land(view->page->window, entry);
			if (error != 0 && view->callbacks.script_error != NULL)
				view->callbacks.script_error(view->callbacks.context, view, error);
		}

		/* Succeeded: the page is shown again. */
		return 0;
	}

	/* Otherwise the step is asked for, with nothing sent for one that held no page and was posted. */
	if (view->history_post[index].posted) {
		view_failed(view, view->history[index], ECANCELED, view_resend);
		return ECANCELED;
	}

	/* The URL of the entry gone to, when the step holds it: the new document takes that entry as its current one. */
	url = view->history[index];
	location = NULL;
	left = &view->history_left[index];
	entry_url = NULL;
	if (!reload && left->valid)
		entry_url = bind_history_copy_url(left->copy, entry);
	if (entry_url != NULL) {
		/* A copy of its own: the step lets go of what it holds once the page is shown. */
		location = strdup(entry_url);
		if (location == NULL)
			return ENOMEM;
		url = location;
		view->navigation_entry = (int)entry;
	}

	/* Loads the destination without publishing its history index before success; a reload asks the server again. */
	view->navigation_revalidate = reload;
	view->navigation_reload = reload;
	error = view_navigate(view, url, VIEW_STEP_KEEP, index, view->history_referrer[index], NET_REFERRER_UNSAFE_URL, NULL, NULL);
	view->navigation_revalidate = 0;
	view->navigation_reload = 0;
	view->navigation_entry = -1;
	free(location);
	if (error != 0)
		return error;

	/* Succeeded: the page is shown, or loading. */
	return 0;
}

/*
 * Tells whether page, joining the history at history_index by step, replaces
 * the document shown at its current entry alone, so that the document's other
 * entries stay as steps of their own (not on a reload, whose document takes
 * them).
 */
static int
view_history_splits(
	const struct browser_view *view,
	const struct page *page,
	int step,
	size_t history_index)
{
	uint32_t own;

	/* A replacement of the step shown, by another document. */
	if (step != VIEW_STEP_REPLACE || view->page == NULL || view->page == page || view->history_count == 0)
		return 0;
	if (history_index != view->history_index || page->history_reloaded)
		return 0;

	/* One with more entries than the one replaced. */
	own = bind_window_history_own(view->page->window);
	return own > 1U;
}

/* Gives a page's window the number of entries of the history before and after its document, which joins it at history_index by step. */
static void
view_history_give(
	const struct browser_view *view,
	struct page *page,
	int step,
	size_t history_index)
{
	uint32_t before;
	uint32_t after;
	uint32_t kept;
	uint32_t own;
	uint32_t at;
	size_t end;
	size_t start;
	size_t index;
	int leaving;
	int split;

	/* A document at a step keeps the steps on both sides; a new one goes after the one shown and drops those past it. */
	leaving = 0;
	if (step == VIEW_STEP_NEW || history_index >= view->history_count) {
		leaving = 1;
		end = 0;
		if (view->history_count != 0)
			end = view->history_index + 1U;
		start = view->history_count;
	} else {
		end = history_index;
		start = history_index + 1U;
	}

	/* The entries of the steps on each side. */
	before = 0;
	for (index = 0; index < end; index++)
		before += view->history_entries[index];

	after = 0;
	for (index = start; index < view->history_count; index++)
		after += view->history_entries[index];

	/* The other entries of a document replaced at its current one stay around the new document. */
	split = view_history_splits(view, page, step, history_index);
	at = 0;
	own = 0;
	if (split) {
		own = bind_window_history_own(view->page->window);
		at = bind_window_history_at(view->page->window);
		if (at >= 1U && at <= own) {
			before += at - 1U;
			after += own - at;
		}
	}

	/* A new step leaves the document shown at its current entry: the entries after it are not counted. */
	if (leaving && view->page != NULL && view->history_index < view->history_count) {
		kept = bind_window_history_kept(view->page->window);
		if (kept != 0) {
			before -= view->history_entries[view->history_index];
			before += kept;
		}
	}

	bind_window_set_history(page->window, before, after);
}

/* Lets go of what a step holds: its location, Referer, left document and POST. */
static void
view_history_release(
	struct browser_view *view,
	size_t index)
{
	/* The strings, then the records, each left empty. */
	free(view->history[index]);
	view->history[index] = NULL;
	free(view->history_referrer[index]);
	view->history_referrer[index] = NULL;
	free(view->history_name[index]);
	view->history_name[index] = NULL;
	view_left_release(view, index);
	view_resubmit_forget(view, index);
	view_post_release(&view->history_post[index]);
	view->history_marks[index] = 0;
}

/*
 * Moves what count steps hold from from to to (the two may overlap): every
 * array of the history's steps is moved here, and what is left behind must not
 * be released.
 */
static void
view_history_move(
	struct browser_view *view,
	size_t to,
	size_t from,
	size_t count)
{
	/* Each array of the steps. */
	memmove(view->history + to, view->history + from, count * sizeof(view->history[0]));
	memmove(view->history_referrer + to, view->history_referrer + from, count * sizeof(view->history_referrer[0]));
	memmove(view->history_name + to, view->history_name + from, count * sizeof(view->history_name[0]));
	memmove(view->history_post + to, view->history_post + from, count * sizeof(view->history_post[0]));
	memmove(view->history_entries + to, view->history_entries + from, count * sizeof(view->history_entries[0]));
	memmove(view->history_left + to, view->history_left + from, count * sizeof(view->history_left[0]));
	memmove(view->history_marks + to, view->history_marks + from, count * sizeof(view->history_marks[0]));
}

/* Forgets the oldest step of a history, with the page kept for it; the others move down. */
static void
view_history_forget_oldest(
	struct browser_view *view)
{
	size_t index;

	/* What it holds, then the others down; the last place then holds nothing of its own. */
	view_history_release(view, 0);
	view_history_move(view, 0, 1, view->history_count - 1U);
	view->history_count--;
	view->history[view->history_count] = NULL;
	view->history_referrer[view->history_count] = NULL;
	view->history_name[view->history_count] = NULL;
	memset(&view->history_post[view->history_count], 0, sizeof(view->history_post[0]));
	memset(&view->history_left[view->history_count], 0, sizeof(view->history_left[0]));
	view->history_marks[view->history_count] = 0;
	if (view->history_index != 0)
		view->history_index--;

	/* The kept pages' steps. */
	for (index = view->kept_count; index > 0; index--) {
		if (view->kept[index - 1U].index == 0)
			view_kept_remove(view, index - 1U, 1);
		else
			view->kept[index - 1U].index--;
	}
}

/*
 * Opens an empty step at index, the steps from it on, and the pages kept for
 * them, moving up.  A full history forgets its oldest step, or its newest when
 * the oldest is the one shown.  Gives the index of the step opened, or
 * VIEW_HISTORY_MAX when it would be older than all the history keeps.
 */
static size_t
view_history_insert(
	struct browser_view *view,
	size_t index)
{
	size_t kept;

	/* Room for one more. */
	if (view->history_count == VIEW_HISTORY_MAX && view->history_index == 0) {
		view->history_count--;
		view_history_release(view, view->history_count);
		for (kept = view->kept_count; kept > 0; kept--) {
			if (view->kept[kept - 1U].index >= view->history_count)
				view_kept_remove(view, kept - 1U, 1);
		}
	} else if (view->history_count == VIEW_HISTORY_MAX) {
		if (index == 0)
			return VIEW_HISTORY_MAX;
		view_history_forget_oldest(view);
		index--;
	}

	/* The later steps up, and nothing in the place opened. */
	view_history_move(view, index + 1U, index, view->history_count - index);
	view->history[index] = NULL;
	view->history_referrer[index] = NULL;
	view->history_name[index] = NULL;
	view->history_entries[index] = 0;
	memset(&view->history_post[index], 0, sizeof(view->history_post[0]));
	memset(&view->history_left[index], 0, sizeof(view->history_left[0]));
	view->history_marks[index] = 0;
	view->history_count++;
	if (view->history_index >= index)
		view->history_index++;
	for (kept = 0; kept < view->kept_count; kept++) {
		if (view->kept[kept].index >= index)
			view->kept[kept].index++;
	}

	/* Succeeded: the step is open. */
	return index;
}

/*
 * Takes, from a page replaced at its step, the entries of its document before
 * its current one (side -1) or after it (side 1) into part, which is left empty
 * when there are none or they cannot be copied.
 */
static void
view_part_take(
	struct browser_view *view,
	struct page *page,
	int side,
	struct view_part *part)
{
	const char *url;
	const char *referrer;
	uint32_t count;
	int same;
	int error;

	/* The entries of that side. */
	error = bind_window_history_copy_part(page->window, side, &part->left.copy);
	if (error != 0 && view->callbacks.script_error != NULL)
		view->callbacks.script_error(view->callbacks.context, view, error);
	count = bind_history_copy_count(part->left.copy);
	url = NULL;
	if (count != 0)
		url = bind_history_copy_url(part->left.copy, side < 0 ? count - 1U : 0U);

	/* The step is at the entry nearest the one replaced, and keeps the Referer of the document's step. */
	referrer = view->history_referrer[view->history_index];
	if (url != NULL) {
		part->left.url = strdup(url);
		part->location = strdup(url);
		part->referrer = referrer != NULL ? strdup(referrer) : NULL;
	}
	if (url == NULL || part->left.url == NULL || part->location == NULL || (referrer != NULL && part->referrer == NULL)) {
		bind_history_copy_release(part->left.copy);
		free(part->left.url);
		free(part->location);
		free(part->referrer);
		memset(part, 0, sizeof(*part));
		return;
	}

	/* A POST's location is not asked for again in its place: its body stays with the document replaced. */
	same = view_same_location(view->history[view->history_index], url);
	if (view->history_post[view->history_index].posted && same)
		part->posted = 1;
	part->name = view_page_name(page);
	part->left.valid = 1;
	part->entries = count;
}

/* Makes a step of its own, at index, of the entries part holds, which it takes (part is then empty). */
static void
view_part_put(
	struct browser_view *view,
	size_t index,
	struct view_part *part,
	uint8_t mark)
{
	size_t at;

	/* A step opened for them, or none: they are older than all the history keeps. */
	at = view_history_insert(view, index);
	if (at == VIEW_HISTORY_MAX) {
		bind_history_copy_release(part->left.copy);
		free(part->left.url);
		free(part->location);
		free(part->referrer);
		free(part->name);
	} else {
		view->history[at] = part->location;
		view->history_referrer[at] = part->referrer;
		view->history_name[at] = part->name;
		view->history_left[at] = part->left;
		view->history_post[at].posted = part->posted;
		view->history_entries[at] = part->entries;
		view->history_marks[at] = mark;
	}
	memset(part, 0, sizeof(*part));
}

/* Drops the steps after the one shown, with the pages kept for them. */
static void
view_history_truncate(
	struct browser_view *view)
{
	size_t index;

	/* What those steps hold. */
	for (index = view->history_index + 1U; index < view->history_count; index++)
		view_history_release(view, index);
	if (view->history_count != 0)
		view->history_count = view->history_index + 1U;

	/* Their kept pages. */
	for (index = view->kept_count; index > 0; index--) {
		if (view->kept[index - 1U].index >= view->history_count)
			view_kept_remove(view, index - 1U, 1);
	}
}

/*
 * Takes into the step shown what its document tells of the history: the number of its entries, and a push, which
 * drops the steps after it (as a new step does).  Reports whether steps were dropped.
 */
static int
view_history_take(
	struct browser_view *view)
{
	int pushed;

	/* The page shown is the step at history_index. */
	if (view->page == NULL || view->history_index >= view->history_count)
		return 0;
	view->history_entries[view->history_index] = bind_window_history_own(view->page->window);

	/* A push is a new entry and ends the steps after this one. */
	pushed = bind_take_history_pushed(view->page->window);
	if (pushed)
		view->visits++;
	if (!pushed || view->history_index + 1U >= view->history_count)
		return 0;
	view_history_truncate(view);
	return 1;
}

/*
 * Carries out the navigation the scripts of the document being made (parsed,
 * or waiting for its sheets) asked for: it takes that load's place, in the
 * history too (a step already there takes the new location).
 */
static void
view_parse_navigation(
	struct browser_view *view)
{
	int scripted;
	int program;

	/* None is made, or its feed or its timers run now (the round after them carries it out). */
	if (view->parsing_feeding != NULL)
		return;

	/* A load it starts keeps the document for its answer (view_start_request clears the mark when it does). */
	scripted = view->leaving_scripted;
	program = view->leaving_program;
	view->navigation_aside = 1;
	if (view->parsing != NULL && bind_navigation_pending(view->parsing->window))
		view_script_navigation_of(view, view->parsing, view->parsing_url, view->pending_step == VIEW_STEP_KEEP ? VIEW_STEP_REPLACE : view->pending_step,
		    view->pending_index);
	else if (view->finishing != NULL && bind_navigation_pending(view->finishing->window))
		view_script_navigation_of(view, view->finishing, view->finishing_url,
		    view->finishing_step == VIEW_STEP_KEEP ? VIEW_STEP_REPLACE : view->finishing_step, view->finishing_index);

	/* How the document's own load was started is kept with it. */
	if (!view->navigation_aside) {
		view->aside.leaving_scripted = scripted;
		view->aside.leaving_program = program;
	}
	view->navigation_aside = 0;

	/* A load that could not be started brings no answer to wait for. */
	if (view->pending == NULL)
		view_aside_drop(view);
}

/*
 * Carries out the navigation a top-level page's scripts asked for: from is
 * its location, and step and history_index where a replacing one goes (a
 * page not shown yet has each one go there).
 */
static void
view_script_navigation_of(
	struct browser_view *view,
	struct page *page,
	const char *from,
	int step,
	size_t history_index)
{
	enum browser_policy policy;
	struct bind_origin initiator;
	struct wb_buffer path;
	struct wb_buffer referrer;
	struct wb_buffer given;
	const struct view_post *held;
	const char *started;
	const char *referer;
	struct bind_post *post;
	char *location;
	char *rules;
	int replace;
	int referrer_policy;
	int foreign;
	int scripted;
	int token;
	int reload;
	int stopped;
	int error;

	/* A window.stop() of the page shown gives up the load its script or a link of it started. */
	stopped = bind_take_stop(page->window);
	if (stopped && page == view->page && view->pending_starter == view->page_serial) {
		view_stop_load(view, 1);

		/* The program may have let the page go when it heard of it. */
		if (view->page != page)
			return;
	}

	/* The request, if any, and the origin of another window whose script asked for it (asked before it is taken). */
	wb_buffer_init(&given);
	scripted = bind_navigation_scripted(page->window);
	token = bind_navigation_text_token(page->window);
	reload = bind_navigation_reload(page->window);
	foreign = bind_navigation_referrer(page->window, &given);
	started = NULL;
	if (bind_navigation_initiator(page->window, &initiator))
		started = initiator.text;
	location = bind_take_navigation(page->window, &replace, &referrer_policy, &post, &rules);
	if (location == NULL) {
		wb_buffer_release(&given);
		return;
	}

	/* A new step from the page shown is followed like a link, which the program hears of. */
	if (!replace && page == view->page) {
		view->navigation_scripted = scripted;
		view->navigation_token = token;
		view->navigation_rules = rules;
		view->navigation_starter = view->page_serial;
		view_follow_link(view, location, foreign ? wb_buffer_string(&given) : NULL, referrer_policy, started, post);
		view->navigation_starter = 0;
		view->navigation_rules = NULL;
		view->navigation_scripted = 0;
		view->navigation_token = 0;
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&given);
		return;
	}

	/* A page opens no data: URL as the top-level document. */
	if (view_refuses_top_data(view, location)) {
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&given);
		return;
	}

	/* A page that is not a local file opens no local file. */
	if (!page_may_open(from, location)) {
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&given);
		return;
	}

	/* A replacing one too, the caller deciding. */
	policy = BROWSER_POLICY_ALLOW;
	if (view->callbacks.link != NULL)
		policy = view->callbacks.link(view->callbacks.context, view, location);
	if (policy != BROWSER_POLICY_ALLOW) {
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&given);
		return;
	}

	/* One of a scheme that no view opens leaves the page, or the page on its way, as it is. */
	if (view_refuses_scheme(view, from, location, page == view->page)) {
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&given);
		return;
	}

	/* Its page, resolved against the page's location. */
	wb_buffer_init(&path);
	error = page_resolve_document(from, location, &path);
	free(location);
	if (error == 0) {
		wb_buffer_init(&referrer);
		if (foreign)
			(void)wb_buffer_append_string(&referrer, wb_buffer_string(&given));
		else
			(void)bind_window_referrer_url(page->window, &referrer);
		if (referrer_policy == 0)
			referrer_policy = bind_window_referrer_policy(page->window);

		/* The page's own origin, copied (the load lets a page not shown yet go before it reads it). */
		if (started == NULL && page_cookie_initiator(page) != NULL) {
			(void)snprintf(initiator.text, sizeof(initiator.text), "%s", page_cookie_initiator(page));
			started = initiator.text;
		}

		/*
		 * A script's reload of a page a POST brought posts it again as it was
		 * posted first, from the origin that posted it then: were it the page's
		 * own, another site's POST would carry the site's SameSite cookies.
		 */
		held = NULL;
		if (reload && page == view->page && history_index < view->history_count && view->history_post[history_index].posted &&
		    view_same_location(wb_buffer_string(&path), view->path))
			held = &view->history_post[history_index];
		referer = referrer.length != 0 ? wb_buffer_string(&referrer) : NULL;

		/* A body not held is not sent again, and nothing is asked for in its place. */
		if (held != NULL && held->post == NULL) {
			view_console(view, 1, view_resend, sizeof(view_resend) - 1U);
		} else {
			/* The page shown hears beforeunload; a page not shown yet goes without it. */
			if (page == view->page)
				view_before_unload(view);
			view->navigation_scripted = scripted;
			view->navigation_token = token;
			view->navigation_rules = rules;
			view->navigation_revalidate = replace == BIND_NAVIGATION_REVALIDATE;
			view->navigation_reload = page == view->page && replace == BIND_NAVIGATION_REVALIDATE;
			if (page != view->page && replace == BIND_NAVIGATION_REVALIDATE)
				view_left_fill(view, page, &view->navigation_left);
			view->navigation_starter = page == view->page ? view->page_serial : 0;
			if (held != NULL) {
				(void)view_resend_post(view, wb_buffer_string(&path), step, history_index);
			} else {
				(void)view_navigate(view, wb_buffer_string(&path), step, history_index, referer, referrer_policy, started, post);
			}
			view->navigation_starter = 0;
			view_left_drop(&view->navigation_left);
			view->navigation_revalidate = 0;
			view->navigation_reload = 0;
			view->navigation_rules = NULL;
			view->navigation_scripted = 0;
			view->navigation_token = 0;
		}
		wb_buffer_release(&referrer);
	}
	free(rules);
	free(post);
	wb_buffer_release(&path);
	wb_buffer_release(&given);
}

/*
 * Follows a link a click or Enter opened, when the link callback allows it (a load that fails goes to the load
 * callback); initiator is the origin of another window whose script asked for it (NULL: the page's document).
 */
static void
view_follow_link(
	struct browser_view *view,
	const char *href,
	const char *referrer,
	int referrer_policy,
	const char *initiator,
	const struct bind_post *post)
{
	enum browser_policy policy;
	struct wb_buffer line;

	/* A javascript: URL loads nothing: it runs in the page's window, and not at all when the window's scripts do not run. */
	if (view_link_runs_script(href))
		return;

	/* A page opens no data: URL as the top-level document (a download link's neither, as nothing is downloaded). */
	if (view_refuses_top_data(view, href))
		return;

	/* A page that is not a local file opens no local file (the console says so, as other browsers do). */
	if (!page_may_open(view->path, href)) {
		wb_buffer_init(&line);
		if (wb_buffer_printf(&line, "Not allowed to load local resource: %s", href) == 0)
			view_console(view, 2, wb_buffer_string(&line), line.length);
		wb_buffer_release(&line);
		return;
	}

	/* The caller decides. */
	policy = BROWSER_POLICY_ALLOW;
	if (view->callbacks.link != NULL)
		policy = view->callbacks.link(view->callbacks.context, view, href);

	/* A refused one goes nowhere. */
	if (policy != BROWSER_POLICY_ALLOW)
		return;

	/* Nor does one of a scheme that no view opens. */
	if (view_refuses_scheme(view, view->path, href, 1))
		return;

	/* An allowed link is followed. */
	(void)view_follow(view, href, 1, referrer, referrer_policy, initiator, post);
}

/*
 * Tells whether a location a page asks for (href, read against from) is of a
 * scheme that no view opens: mailto:, tel:, an application's own.  The page
 * stays, the program hears of no load and the console says so, as in other
 * browsers; the page shown (shown) hears beforeunload, as it does before any
 * navigation.
 */
static int
view_refuses_scheme(
	struct browser_view *view,
	const char *from,
	const char *href,
	int shown)
{
	static const char *const opened[] = { "http", "https", "file", "data", "blob", "about", "javascript" };
	struct wb_buffer path;
	struct wb_buffer line;
	struct net_url url;
	size_t index;
	int differs;
	int local;
	int error;

	/* The whole location; a file's path, absolute or what is no URL, is opened (a drive's path, C:\x, would parse as a URL). */
	wb_buffer_init(&path);
	memset(&url, 0, sizeof(url));
	local = 0;
	error = page_resolve_document(from, href, &path);
	if (error == 0)
		local = wb_os_path_is_absolute(wb_buffer_string(&path));
	if (error == 0 && !local)
		error = net_url_parse(wb_buffer_string(&path), path.length, NULL, &url);
	if (error != 0 || local) {
		wb_buffer_release(&path);
		return 0;
	}

	/* A scheme a view opens, or refuses on its own account. */
	differs = 1;
	for (index = 0; index < sizeof(opened) / sizeof(opened[0]) && differs != 0; index++)
		differs = strcmp(url.scheme, opened[index]);
	net_url_release(&url);
	if (differs == 0) {
		wb_buffer_release(&path);
		return 0;
	}

	/* Refused, with the line other browsers write. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "Failed to launch '%s' because the scheme does not have a registered handler.", wb_buffer_string(&path));
	wb_buffer_release(&path);
	if (shown)
		view_before_unload(view);
	if (error == 0)
		view_console(view, 2, wb_buffer_string(&line), line.length);
	wb_buffer_release(&line);
	return 1;
}

/*
 * Tells whether a page asked for a data: URL as the top-level document, which only the program opens (a location the
 * user typed): the console says so, as other browsers do.
 */
static int
view_refuses_top_data(
	struct browser_view *view,
	const char *href)
{
	struct wb_buffer line;
	int data;

	/* Any other target is the caller's to follow. */
	data = page_data_target(view->path, href);
	if (!data)
		return 0;

	/* Refused, with the line other browsers write. */
	wb_buffer_init(&line);
	if (wb_buffer_printf(&line, "Not allowed to navigate top frame to data URL: %s", href) == 0)
		view_console(view, 2, wb_buffer_string(&line), line.length);
	wb_buffer_release(&line);
	return 1;
}

/* Tells the console that a secure page's form sends what it holds to an insecure address (it is sent all the same). */
static void
view_warn_insecure_post(
	struct browser_view *view,
	const char *initiator,
	const char *path)
{
	static const char secure[] = "https:";
	static const char insecure[] = "http:";
	struct wb_buffer line;
	int differs;
	int error;

	/* Only from https. */
	if (initiator == NULL)
		return;
	differs = strncmp(initiator, secure, sizeof(secure) - 1U);
	if (differs != 0)
		return;

	/* Only to http. */
	differs = strncmp(path, insecure, sizeof(insecure) - 1U);
	if (differs != 0)
		return;

	/* The line, a warning. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "A form on a secure page is sent to an insecure address: %s", path);
	if (error == 0)
		view_console(view, 1, wb_buffer_string(&line), line.length);
	wb_buffer_release(&line);
}

/*
 * Tells whether a top-level document's response brings no document to show: 204
 * and 205 say there is none, and an attachment, or a type the view cannot show,
 * is a file to save.  *download is 1 when the instance saves it (a successful
 * response and a download folder), else the console says it is not saved.
 * Returns 0 for a document, else an errno value, and *reason the text that says
 * why.
 */
static int
view_keeps_page(
	struct browser_view *view,
	const struct net_response *response,
	const char *url,
	const char **reason,
	int *download)
{
	struct page_document_choice choice;
	struct wb_buffer origin;
	struct wb_buffer line;
	struct net_url parts;
	int attachment;
	int nosniff;
	int sandboxed;
	int error;

	/* Nothing is saved until the response turns out to be a file to save. */
	*download = 0;

	/* No content. */
	if (response->status == 204 || response->status == 205) {
		*reason = "The response brought no document.";
		return ECANCELED;
	}

	/* A document to show: not an attachment, and of a type that is shown. */
	attachment = page_policy_attachment((const char *)response->headers.data, response->headers.length);
	if (!attachment) {
		nosniff = page_policy_nosniff((const char *)response->headers.data, response->headers.length);
		page_document_choose(wb_buffer_string(&response->content_type), response->content_type.length, nosniff, response->body.data, response->body.length, &choice);
		if (choice.shown || choice.pdf)
			return 0;
	}

	/* A successful response the instance saves; an error page is no file to save.  A sandbox may keep it from being one. */
	if (response->status >= 200 && response->status <= 299 && view->instance->downloads != NULL) {
		sandboxed = view_downloads_sandboxed(view);
		if (sandboxed) {
			view_console(view, 1, view_download_refused, sizeof(view_download_refused) - 1);
			*reason = "The page's sandbox does not allow downloads.";
			return ECANCELED;
		}
		*reason = "";
		*download = 1;
		return ECANCELED;
	}

	/* A download, which is not made.  Only the origin of its URL is told, not its path or query, which may be private. */
	wb_buffer_init(&origin);
	wb_buffer_init(&line);
	memset(&parts, 0, sizeof(parts));
	error = net_url_parse(url, strlen(url), NULL, &parts);
	if (error == 0)
		error = net_url_component(&parts, NET_URL_ORIGIN, &origin);
	if (error == 0 && attachment)
		error = wb_buffer_printf(&line, "Downloads are not supported yet, so no file is saved: %s", wb_buffer_string(&origin));
	else if (error == 0)
		error = wb_buffer_printf(&line, "A document of type %s cannot be shown yet, and downloads are not supported, so no file is saved: %s", choice.type, wb_buffer_string(&origin));
	if (error == 0)
		view_console(view, 1, wb_buffer_string(&line), line.length);
	net_url_release(&parts);
	wb_buffer_release(&origin);
	wb_buffer_release(&line);

	/* Says why a view with no page to show shows none. */
	*reason = "Documents of this type cannot be shown yet.";
	if (attachment)
		*reason = "Downloads are not supported yet.";
	return ENOTSUP;
}

/*
 * Tells whether the sandbox of the document shown (or the one a window opened for a page's request is born in) keeps
 * the view from saving a file.
 */
static int
view_downloads_sandboxed(
	const struct browser_view *view)
{
	unsigned flags;

	/* The flags of both. */
	flags = view->open_sandbox;
	if (view->page != NULL && view->page->window != NULL)
		flags |= view->page->window->sandbox;
	return (flags & BIND_SANDBOX_DOWNLOADS) != 0U;
}

/* Gives a file to save to the instance's downloads, which take its bytes over. */
static void
view_download(
	struct browser_view *view,
	const struct net_response *response,
	const char *url,
	struct wb_buffer *body)
{
	struct wb_download_source source;
	struct wb_buffer line;
	int error;
	int failure;

	/* What the name is made from. */
	memset(&source, 0, sizeof(source));
	source.headers = (const char *)response->headers.data;
	source.headers_length = response->headers.length;
	source.url = url;
	source.type = wb_buffer_string(&response->content_type);
	source.type_length = response->content_type.length;

	/* A response that did not come whole is not saved. */
	failure = 0;
	if (response->cut)
		failure = ECONNABORTED;

	/* Hands the bytes over. */
	error = wb_downloads_add(view->instance->downloads, &source, body, failure);
	if (error == 0)
		return;

	/* A download that could not even be listed is told on the console. */
	wb_buffer_init(&line);
	error = wb_buffer_printf(&line, "The file could not be saved: %s", wb_os_error_text(error));
	if (error == 0)
		view_console(view, 1, wb_buffer_string(&line), line.length);
	wb_buffer_release(&line);
}

/* Tells whether a link's href is a javascript: URL. */
static int
view_link_runs_script(
	const char *href)
{
	struct net_url url;
	int script;

	if (net_url_parse(href, strlen(href), NULL, &url) != 0)
		return 0;
	script = strcmp(url.scheme, "javascript") == 0;
	net_url_release(&url);
	return script;
}

/*
 * Does the default action of a key the page's scripts did not cancel:
 * the history (Alt+Left, Alt+Right, the back and forward keys), reloading
 * (F5, Ctrl+R) and stopping (Escape), the focus (Tab, Shift+Tab) and a
 * link's activation (Enter), and scrolling (the arrows, Page Up and Down,
 * Space, Home, End).
 */
static int
view_key_default(
	struct browser_view *view,
	const char *key,
	const char *text,
	int repeat,
	uint32_t modifiers)
{
	int named;
	int alt;
	int ctrl;
	int meta;
	int shift;
	int action;
	int pressable;
	int handled;
	int step;
	int moved;
	int error;

	/* The key among the ones with an action, and the modifiers held. */
	named = view_key_named(key);
	alt = 0;
	if ((modifiers & BROWSER_MOD_ALT) != 0U)
		alt = 1;
	ctrl = 0;
	if ((modifiers & BROWSER_MOD_CTRL) != 0U)
		ctrl = 1;
	meta = 0;
	if ((modifiers & BROWSER_MOD_META) != 0U)
		meta = 1;
	shift = 0;
	if ((modifiers & BROWSER_MOD_SHIFT) != 0U)
		shift = 1;

	/* A closed select at the focus takes the keys that move its selection (and Alt+Left, Alt+Right stay with the history). */
	if (view->page != NULL) {
		handled = 0;
		error = page_select_key(view->page, key, text, view_bind_modifiers(modifiers), &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* A slider at the focus takes the keys that move its value, so they neither scroll nor step through the history. */
	if (view->page != NULL) {
		handled = 0;
		error = page_range_key(view->page, key, view_bind_modifiers(modifiers), &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* A radio button at the focus takes the arrows, which go through its group, so they neither scroll nor step through the history. */
	if (view->page != NULL) {
		handled = 0;
		error = page_radio_key(view->page, key, view_bind_modifiers(modifiers), &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* A focused media element with controls takes Space and horizontal arrows for playback and seeking. */
	if (view->page != NULL) {
		handled = 0;
		error = page_media_key(view->page, key, view_bind_modifiers(modifiers), &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* Escape closes a popover, a dialog or a CloseWatcher before it stops the load. */
	if (view->page != NULL) {
		handled = 0;
		error = page_close_key(view->page, key, view_bind_modifiers(modifiers), &handled);
		if (error != 0)
			return error;
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* A PDF's viewer at the focus takes its own zoom keys before the page is made larger or smaller. */
	action = view_key_action(key, repeat, modifiers);
	if (view->page != NULL && (action == VIEW_ZOOM_IN || action == VIEW_ZOOM_OUT || action == VIEW_ZOOM_NONE)) {
		handled = page_pdf_key(view->page, key, view_bind_modifiers(modifiers));
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* The history, reloading and stopping, and the page's zoom, with or without a page. */
	if (action != VIEW_HISTORY_NONE) {
		view_history_do(view, action);
		return 0;
	}

	/* A PDF's viewer at the focus takes its zoom keys and the arrows across. */
	if (view->page != NULL) {
		handled = page_pdf_key(view->page, key, view_bind_modifiers(modifiers));
		if (handled) {
			view_changed(view);
			return 0;
		}
	}

	/* The rest need a page, and neither Alt nor Meta. */
	if (view->page == NULL)
		return 0;
	if (alt || meta)
		return 0;

	/* The keys that scroll are the editing's where they edit. */
	if (named != VIEW_KEY_TAB && named != VIEW_KEY_ENTER && page_key_edits(view->page, key, shift))
		return 0;

	/* A scroller around what has the keys takes a key's scroll before the page does, from a form field too. */
	step = page_scroll_key_step(view->page, key, shift);
	if (step != PAGE_SCROLL_NONE) {
		/* It is found on the page as it is laid out now. */
		error = view_update(view);
		if (error != 0)
			return error;
		moved = page_scroll_step(view->page, NULL, step);
		if (moved) {
			view_changed(view);
			return 0;
		}
	}

	/* The focus, the activation and scrolling. */
	error = 0;
	switch (named) {
	case VIEW_KEY_TAB:
		/* Ctrl+Tab belongs to the program around the view (its tabs). */
		if (!ctrl)
			error = view_move_focus(view, shift);
		break;
	case VIEW_KEY_ENTER:
		error = view_activate(view, 0);
		break;
	case VIEW_KEY_DOWN:
		view_user_scroll(view, (layout_unit)VIEW_LINE_SCROLL * LAYOUT_UNIT);
		break;
	case VIEW_KEY_UP:
		view_user_scroll(view, -(layout_unit)VIEW_LINE_SCROLL * LAYOUT_UNIT);
		break;
	case VIEW_KEY_PAGE_DOWN:
		view_scroll_pages(view, 1);
		break;
	case VIEW_KEY_PAGE_UP:
		view_scroll_pages(view, -1);
		break;
	case VIEW_KEY_SPACE:
		/* Space presses a focused button or checkbox when let go (browser_view_key); otherwise it goes down a page, and up with Shift. */
		pressable = page_focus_pressable(view->page);
		if (pressable)
			break;
		if (shift)
			view_scroll_pages(view, -1);
		else
			view_scroll_pages(view, 1);
		break;
	case VIEW_KEY_HOME:
		view_scroll_to(view, VIEW_SCROLL_TOP);
		break;
	case VIEW_KEY_END:
		view_scroll_to(view, VIEW_SCROLL_BOTTOM);
		break;
	default:
		break;
	}

	/* Reports why the focus or the activation failed. */
	if (error != 0)
		return error;

	/* Succeeded: the key's default action is done (most keys have none). */
	return 0;
}

/*
 * Finds the view's own action of a key pressed or repeating (VIEW_HISTORY_NONE
 * for none).  The program's history and bookmarks are asked for once for one
 * press: a held key would show and hide the bar over and over.
 */
static int
view_key_action(
	const char *key,
	int repeat,
	uint32_t modifiers)
{
	int action;

	/* The action the key asks for. */
	action = view_history_of_key(key, modifiers);

	/* A repeat of the library's keys asks for nothing more. */
	if (repeat && action >= VIEW_LIBRARY_HISTORY && action <= VIEW_LIBRARY_BAR)
		return VIEW_HISTORY_NONE;

	/* Reports what is to be done. */
	return action;
}

/* Finds which of the view's own actions a key asks for with the modifiers held: the history, reloading, stopping, the zoom and the search (VIEW_HISTORY_NONE for every other). */
int
view_history_of_key(
	const char *key,
	uint32_t modifiers)
{
	int zoom;
	int library;
	int find;

	/* Control with the plus, the minus or the zero asks for the page larger, smaller or at its own size. */
	zoom = view_zoom_of_key(key, modifiers);
	if (zoom != VIEW_HISTORY_NONE)
		return zoom;

	/* Control with H, D, and with Shift O or B, asks for the program's history and bookmarks. */
	library = view_library_of_key(key, modifiers);
	if (library != VIEW_HISTORY_NONE)
		return library;

	/* Control with F and G, and F3, ask for the search in the page. */
	find = view_find_of_key(key, modifiers);
	if (find != VIEW_HISTORY_NONE)
		return find;

	/* The keys of the history alone, the arrows with Alt and R with Control. */
	switch (view_key_named(key)) {
	case VIEW_KEY_BACK:
		return VIEW_HISTORY_BACK;
	case VIEW_KEY_FORWARD:
		return VIEW_HISTORY_FORWARD;
	case VIEW_KEY_LEFT:
		if ((modifiers & BROWSER_MOD_ALT) != 0U)
			return VIEW_HISTORY_BACK;
		return VIEW_HISTORY_NONE;
	case VIEW_KEY_RIGHT:
		if ((modifiers & BROWSER_MOD_ALT) != 0U)
			return VIEW_HISTORY_FORWARD;
		return VIEW_HISTORY_NONE;
	case VIEW_KEY_REFRESH:
		return VIEW_HISTORY_RELOAD;
	case VIEW_KEY_R:
		if ((modifiers & BROWSER_MOD_CTRL) != 0U)
			return VIEW_HISTORY_RELOAD;
		return VIEW_HISTORY_NONE;
	case VIEW_KEY_STOP:
		return VIEW_HISTORY_STOP;
	default:
		return VIEW_HISTORY_NONE;
	}
}

/* Does one of the view's own actions of a key (a failure goes to the load callback). */
void
view_history_do(
	struct browser_view *view,
	int action)
{
	/* A step of the history, the page again, or the load stopped. */
	if (action == VIEW_HISTORY_BACK)
		(void)browser_view_go(view, -1);
	else if (action == VIEW_HISTORY_FORWARD)
		(void)browser_view_go(view, 1);
	else if (action == VIEW_HISTORY_RELOAD)
		(void)browser_view_go(view, 0);
	else if (action == VIEW_HISTORY_STOP)
		view_stop_load(view, 1);
	else if (action == VIEW_ZOOM_IN)
		view_zoom_tell(view, 1);
	else if (action == VIEW_ZOOM_OUT)
		view_zoom_tell(view, -1);
	else if (action == VIEW_ZOOM_NONE)
		view_zoom_tell(view, 0);
	else if (action == VIEW_LIBRARY_HISTORY)
		view_library_tell(view, BROWSER_LIBRARY_HISTORY);
	else if (action == VIEW_LIBRARY_ADD)
		view_library_tell(view, BROWSER_LIBRARY_ADD);
	else if (action == VIEW_LIBRARY_BOOKMARKS)
		view_library_tell(view, BROWSER_LIBRARY_BOOKMARKS);
	else if (action == VIEW_LIBRARY_BAR)
		view_library_tell(view, BROWSER_LIBRARY_BAR);
	else if (action == VIEW_FIND_OPEN)
		view_find_ask(view, 0);
	else if (action == VIEW_FIND_NEXT)
		view_find_ask(view, 1);
	else if (action == VIEW_FIND_PREVIOUS)
		view_find_ask(view, -1);
}

/* The zoom a key asks for with Control alone of Control, Alt and Meta (VIEW_HISTORY_NONE for no zoom key). */
static int
view_zoom_of_key(
	const char *key,
	uint32_t modifiers)
{
	int differs;

	/* Only with Control, and neither Alt nor Meta. */
	if ((modifiers & (BROWSER_MOD_CTRL | BROWSER_MOD_ALT | BROWSER_MOD_META)) != BROWSER_MOD_CTRL)
		return VIEW_HISTORY_NONE;

	/* The plus, or the equals sign it shares a key with on many keyboards. */
	differs = strcmp(key, "+");
	if (differs != 0)
		differs = strcmp(key, "=");
	if (differs == 0)
		return VIEW_ZOOM_IN;

	/* The minus. */
	differs = strcmp(key, "-");
	if (differs == 0)
		return VIEW_ZOOM_OUT;

	/* The zero puts the page at its own size. */
	differs = strcmp(key, "0");
	if (differs == 0)
		return VIEW_ZOOM_NONE;

	/* Any other key. */
	return VIEW_HISTORY_NONE;
}

/* Asks the program for the page larger (step 1), smaller (-1) or at its own size (0); a program that does not zoom hears nothing. */
static void
view_zoom_tell(
	struct browser_view *view,
	int step)
{
	/* The program lays the view out at its new scale, which it may do from inside the call. */
	if (view->callbacks.zoom != NULL)
		view->callbacks.zoom(view->callbacks.context, view, step);
}

/* The history or bookmarks a key asks for, with Control alone or with Shift (VIEW_HISTORY_NONE for every other key). */
static int
view_library_of_key(
	const char *key,
	uint32_t modifiers)
{
	uint32_t held;
	int same;

	/* Only Control, alone or with Shift, and neither Alt nor Meta. */
	held = modifiers & (BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT | BROWSER_MOD_ALT | BROWSER_MOD_META);

	/* Control alone: H shows the history, D bookmarks the page. */
	if (held == BROWSER_MOD_CTRL) {
		same = strcmp(key, "h");
		if (same != 0)
			same = strcmp(key, "H");
		if (same == 0)
			return VIEW_LIBRARY_HISTORY;
		same = strcmp(key, "d");
		if (same != 0)
			same = strcmp(key, "D");
		if (same == 0)
			return VIEW_LIBRARY_ADD;
		return VIEW_HISTORY_NONE;
	}

	/* Control with Shift: O shows the bookmarks, B their bar; with Shift the key's name is a capital. */
	if (held != (BROWSER_MOD_CTRL | BROWSER_MOD_SHIFT))
		return VIEW_HISTORY_NONE;
	same = strcmp(key, "O");
	if (same != 0)
		same = strcmp(key, "o");
	if (same == 0)
		return VIEW_LIBRARY_BOOKMARKS;
	same = strcmp(key, "B");
	if (same != 0)
		same = strcmp(key, "b");
	if (same == 0)
		return VIEW_LIBRARY_BAR;

	/* Any other key. */
	return VIEW_HISTORY_NONE;
}

/* Asks the program for its history or bookmarks; a program that keeps neither hears nothing. */
static void
view_library_tell(
	struct browser_view *view,
	int what)
{
	if (view->callbacks.library_ask != NULL)
		view->callbacks.library_ask(view->callbacks.context, view, what);
}

/*
 * The search a key asks for with neither Alt nor Meta: Control+F opens it,
 * Control+G and F3 go to the next place, those with Shift to the one before
 * (VIEW_HISTORY_NONE for no such key).
 */
static int
view_find_of_key(
	const char *key,
	uint32_t modifiers)
{
	int ctrl;
	int shift;
	int step;
	int differs;

	/* Alt and Meta make other keys of these. */
	if ((modifiers & (BROWSER_MOD_ALT | BROWSER_MOD_META)) != 0U)
		return VIEW_HISTORY_NONE;
	ctrl = 0;
	if ((modifiers & BROWSER_MOD_CTRL) != 0U)
		ctrl = 1;
	shift = 0;
	if ((modifiers & BROWSER_MOD_SHIFT) != 0U)
		shift = 1;

	/* F3 alone, or Control with G, goes to another place. */
	step = 0;
	if (ctrl) {
		differs = strcmp(key, "g");
		if (differs != 0)
			differs = strcmp(key, "G");
		if (differs == 0)
			step = 1;
	} else {
		differs = strcmp(key, "F3");
		if (differs == 0)
			step = 1;
	}
	if (step) {
		if (shift)
			return VIEW_FIND_PREVIOUS;
		return VIEW_FIND_NEXT;
	}

	/* Control with F, without Shift. */
	if (!ctrl || shift)
		return VIEW_HISTORY_NONE;
	differs = strcmp(key, "f");
	if (differs != 0)
		differs = strcmp(key, "F");
	if (differs == 0)
		return VIEW_FIND_OPEN;

	/* Any other key. */
	return VIEW_HISTORY_NONE;
}

/* Asks the program for the search field (step 0), or the next place (1) or the one before (-1); a program that does not search hears nothing. */
static void
view_find_ask(
	struct browser_view *view,
	int step)
{
	/* The program searches with browser_view_find and browser_view_find_next, which it may call from inside. */
	if (view->callbacks.find_ask != NULL)
		view->callbacks.find_ask(view->callbacks.context, view, step);
}

/*
 * Gathers a turn of the wheel with Control held and asks a zoom step for each
 * notch's distance: a wheel or a pad that turns by small parts of a notch
 * asks one step a notch, and a turn the other way starts again.
 */
static void
view_zoom_wheel(
	struct browser_view *view,
	float delta_y)
{
	int steps;

	/* A turn the other way drops what was gathered. */
	if ((view->zoom_rest > 0.0 && delta_y < 0.0f) || (view->zoom_rest < 0.0 && delta_y > 0.0f))
		view->zoom_rest = 0.0;

	/* The distance so far: down is smaller, up larger. */
	view->zoom_rest += (double)delta_y;
	for (steps = 0; steps < VIEW_ZOOM_TURN_MOST; steps++) {
		if (view->zoom_rest >= VIEW_ZOOM_NOTCH) {
			view->zoom_rest -= VIEW_ZOOM_NOTCH;
			view_zoom_tell(view, -1);
		} else if (view->zoom_rest <= -VIEW_ZOOM_NOTCH) {
			view->zoom_rest += VIEW_ZOOM_NOTCH;
			view_zoom_tell(view, 1);
		} else {
			return;
		}
	}

	/* A turn past the most steps leaves nothing over. */
	view->zoom_rest = 0.0;
}

/* Tells the program that Tab (backward 1: Shift+Tab) went past an end of the view's page (its focus_left callback). */
void
view_focus_left(
	struct browser_view *view,
	const struct page *page,
	int backward)
{
	/* A page the view shows no more has no keyboard to give away. */
	if (page != view->page)
		return;

	/* A program without the callback leaves the page as it is: the next Tab starts from that end. */
	if (view->callbacks.focus_left == NULL)
		return;

	/* The program may give the keyboard to a control of its own. */
	view->callbacks.focus_left(view->callbacks.context, view, backward);
}

/* Scrolls what is around the iframe of a frame of another agent by a wheel or a key's step the frame did not use. */
void
view_scroll_around(
	struct browser_view *view,
	struct dom_element *element,
	int step,
	double delta_x,
	double delta_y)
{
	int moved;
	int error;

	/* The page as it is laid out now. */
	if (view->page == NULL)
		return;
	error = view_update(view);
	if (error != 0)
		return;

	/* The innermost scroller around the iframe that can move. */
	if (step != PAGE_SCROLL_NONE)
		moved = page_scroll_step(view->page, &element->node, step);
	else
		moved = page_scroll_chain_by(view->page, &element->node, delta_x, delta_y);
	if (moved) {
		view_changed(view);
		return;
	}

	/* The page, by the vertical distance (it does not scroll sideways yet). */
	if (step == PAGE_SCROLL_TOP) {
		view_scroll_to(view, VIEW_SCROLL_TOP);
		return;
	}
	if (step == PAGE_SCROLL_BOTTOM) {
		view_scroll_to(view, VIEW_SCROLL_BOTTOM);
		return;
	}
	if (step != PAGE_SCROLL_NONE)
		page_scroll_step_distance(step, (double)view->height, &delta_x, &delta_y);
	view_user_scroll(view, layout_from_px((float)delta_y));
}

/* Finds which of the keys with a default action a DOM key name is (VIEW_KEY_OTHER for the rest). */
static int
view_key_named(
	const char *key)
{
	size_t index;
	int differs;

	/* The table's names. */
	for (index = 0; view_key_names[index].name != NULL; index++) {
		differs = strcmp(key, view_key_names[index].name);
		if (differs == 0)
			return view_key_names[index].key;
	}

	/* A key without a default action. */
	return VIEW_KEY_OTHER;
}

/* Moves the focus forward or backward (Tab), and scrolls the focused element into view. */
static int
view_move_focus(
	struct browser_view *view,
	int backward)
{
	int left;
	int error;

	/* The order of the elements is the page's as it is laid out now. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The move. */
	error = page_focus_move(view->page, backward, &left);
	if (error != 0)
		return error;
	view_changed(view);

	/* Past an end of the page the program hears of it, last: its callback may load another page. */
	if (left)
		view_focus_left(view, view->page, backward);

	/* Succeeded: the focus moved. */
	return 0;
}

/* Activates the focused element (Enter): its click, and the link it is in is followed unless the click was canceled. */
static int
view_activate(
	struct browser_view *view,
	int space)
{
	struct wb_buffer href;
	int found;
	int error;

	/* The click at the focused element, and its link. */
	wb_buffer_init(&href);
	error = page_activate_focused(view->page, space, &href, &found);
	if (error != 0) {
		wb_buffer_release(&href);
		return error;
	}

	/* The page as the click's listeners left it is drawn again. */
	view_changed(view);

	/* The link, when there is one, is followed. */
	if (found) {
		view_drop_refresh(view);
		view_follow_link(view, wb_buffer_string(&href), NULL, 0, NULL, NULL);
	}
	wb_buffer_release(&href);

	/* Succeeded: the element is activated. */
	return 0;
}

/*
 * Scrolls the least that brings the focused element into view, with a
 * little room around it (its top when it is taller than the view).
 */
static int
view_scroll_into_view(
	struct browser_view *view)
{
	struct layout_rect rect;
	layout_unit margin;
	layout_unit height;
	layout_unit target;
	int found;
	int error;

	/* The page laid out and painted with the focus as it is. */
	error = view_update(view);
	if (error != 0)
		return error;

	/* The focused element's rectangle; nothing focused scrolls nothing. */
	found = page_focus_rect(view->page, &rect);
	if (!found)
		return 0;

	/* The view's height and the room kept around the element. */
	margin = (layout_unit)VIEW_FOCUS_MARGIN * LAYOUT_UNIT;
	height = (layout_unit)view->height * LAYOUT_UNIT;
	target = view->scroll_y;

	/* Below the view: its bottom at the view's bottom; above it (or taller than it): its top at the view's top. */
	if (rect.y + rect.height + margin > target + height)
		target = rect.y + rect.height + margin - height;
	if (rect.y - margin < target)
		target = rect.y - margin;

	/* The scroll, kept inside the document. */
	view_scroll(view, target - view->scroll_y);

	/* Succeeded: the element is in view. */
	return 0;
}

/* Scrolls by pages: the view's height less a little kept in view, each. */
static void
view_scroll_pages(
	struct browser_view *view,
	int pages)
{
	layout_unit step;

	/* A page's step. */
	step = ((layout_unit)view->height - VIEW_PAGE_OVERLAP) * LAYOUT_UNIT;
	view_user_scroll(view, step * pages);
}

/* Scrolls to the document's top or bottom. */
static void
view_scroll_to(
	struct browser_view *view,
	int place)
{
	int error;

	/* No page, no scroll. */
	if (view->page == NULL)
		return;

	/* The document's height is the one laid out now. */
	error = view_update(view);
	if (error != 0)
		return;

	/* The top, or the bottom (the scroll stops at the last view's worth). */
	if (place == VIEW_SCROLL_TOP)
		view_user_scroll(view, -view->scroll_y);
	else
		view_user_scroll(view, view->page->layout.document_height);
}

/* Reports the scroll the page is drawn at: the scroll less the caller's shift past an end (a shift down shows the document from higher up). */
static layout_unit
view_drawn_scroll(
	const struct browser_view *view)
{
	/* The scroll with the shift. */
	return view->scroll_y - view->overscroll_y;
}

/*
 * Adds one item to the table browser_view_stats fills.  The table's last
 * place is kept for stats.dropped.count: when more items come than fit, it
 * tells how many were left out.
 */
static void
view_stats_put(
	struct browser_stats *stats,
	const char *name,
	int64_t value)
{
	/* The table is full: one more item is left out. */
	if (stats->count >= BROWSER_STATS_MAX) {
		stats->items[BROWSER_STATS_MAX - 1].value++;
		return;
	}

	/* The first item that does not fit takes the last place, as the count of those left out. */
	if (stats->count == BROWSER_STATS_MAX - 1) {
		name = "stats.dropped.count";
		value = 1;
	}

	/* The item, named and valued. */
	stats->items[stats->count].name = name;
	stats->items[stats->count].value = value;
	stats->count++;
}

/* Draws a display list into a bitmap on the CPU, counting the time it took. */
static int
view_draw_software(
	const struct paint_list *list,
	struct text_system *text,
	layout_unit scroll_y,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video)
{
	struct paint_scroll scroll;
	int error;

	/* Every item at the one scroll. */
	memset(&scroll, 0, sizeof(scroll));
	scroll.scroll_y = scroll_y;
	scroll.pin_scroll = scroll_y;
	error = view_draw_software_at(list, text, &scroll, bitmap, video);
	return error;
}

/* Draws a display list into a bitmap on the CPU, each item scrolled as the scroll says, counting the time it took. */
static int
view_draw_software_at(
	const struct paint_list *list,
	struct text_system *text,
	const struct paint_scroll *scroll,
	struct paint_bitmap *bitmap,
	struct paint_video_state *video)
{
	int64_t started;
	int error;

	/* The drawing, and its time. */
	started = wb_stats_now_us();
	error = paint_software_at(list, text, scroll, bitmap, video);
	wb_stats_add(WB_STAT_CPU_DRAW_US, wb_stats_now_us() - started);
	return error;
}

/*
 * Draws a scene that may be drawn in part into the view's kept picture
 * (the drawing thread's, the render lock held): only the part that differs
 * when the picture is of the same list at the same scroll and size
 * (paint_scene_damage), else the whole of it.  The picture is then the
 * scene's.
 */
static int
view_draw_kept(
	struct browser_view *view,
	struct paint_scene *scene,
	const struct paint_scroll *scroll,
	int width,
	int height,
	struct paint_video_state *video)
{
	struct paint_clip damage;
	int64_t started;
	int partial;
	int error;

	/* A picture of another size is made again. */
	if (view->cpu_kept.pixels != NULL && (view->cpu_kept.width != width || view->cpu_kept.height != height))
		view_kept_forget(view);
	if (view->cpu_kept.pixels == NULL) {
		error = paint_bitmap_create(&view->cpu_kept, width, height);
		if (error != 0)
			return error;
	}

	/* Only the part that changed since the picture, or the whole. */
	partial = view->cpu_kept_scene != NULL && view->cpu_kept_scroll_y == scroll->scroll_y && view->cpu_kept_pin_scroll == scroll->pin_scroll &&
	    view->cpu_kept_roll_y == scroll->roll_y && view->cpu_kept_roll_set == scroll->roll_set &&
	    paint_scene_damage(view->cpu_kept_scene, scene, scroll, width, height, &damage);
	paint_scene_release(view->cpu_kept_scene);
	view->cpu_kept_scene = NULL;
	started = wb_stats_now_us();
	if (partial && damage.pixel_right > damage.pixel_left)
		error = paint_software_part(&scene->list, &view->render_text, scroll, &view->cpu_kept, video, &damage);
	else if (partial) {
		error = 0;
		if (video != NULL)
			video->count = 0;
	} else
		error = paint_software_at(&scene->list, &view->render_text, scroll, &view->cpu_kept, video);
	wb_stats_add(WB_STAT_CPU_DRAW_US, wb_stats_now_us() - started);
	if (error != 0)
		return error;

	/* Succeeded: the picture is the scene's. */
	paint_scene_retain(scene);
	view->cpu_kept_scene = scene;
	view->cpu_kept_scroll_y = scroll->scroll_y;
	view->cpu_kept_pin_scroll = scroll->pin_scroll;
	view->cpu_kept_roll_y = scroll->roll_y;
	view->cpu_kept_roll_set = scroll->roll_set;
	return 0;
}

/* Lets go of the view's kept picture and its scene. */
static void
view_kept_forget(
	struct browser_view *view)
{
	/* The scene, then the pixels. */
	paint_scene_release(view->cpu_kept_scene);
	view->cpu_kept_scene = NULL;
	if (view->cpu_kept.pixels != NULL)
		paint_bitmap_release(&view->cpu_kept);
	memset(&view->cpu_kept, 0, sizeof(view->cpu_kept));
}

/*
 * Records the marks the page shown reached since the navigation began (the
 * times its parser, its DOMContentLoaded and its load wrote); a time of the
 * navigation before is left by view_stats_mark.
 */
static void
view_stats_poll(
	struct browser_view *view)
{
	const struct page *page;

	/* No page has reached nothing. */
	page = view->page;
	if (page == NULL)
		return;

	/* The document's bytes in hand (the mark of a document read at once; a fetched one has it already), the parse's end, DOMContentLoaded and the window's load, each when it happened. */
	if (page->fetched_us != 0)
		view_stats_mark(&view->stats, VIEW_MARK_FIRST_BYTE, page->fetched_us);
	if (page->parse_end_us != 0)
		view_stats_mark(&view->stats, VIEW_MARK_PARSE_END, page->parse_end_us);
	if (page->dcl_us != 0)
		view_stats_mark(&view->stats, VIEW_MARK_DCL, page->dcl_us);
	if (page->load_us != 0)
		view_stats_mark(&view->stats, VIEW_MARK_LOAD, page->load_us);

	/* The gauges of what the page holds. */
	view_stats_gauges(view);
}

/*
 * Sets the process's gauges (the styles the engine keeps and the detached
 * ones among them, the boxes of the tree, the items of the list), at most
 * once a second and only for a page that is laid out and painted (the
 * first time it is, at once).
 */
static void
view_stats_gauges(
	struct browser_view *view)
{
	const struct page *page;
	int64_t now;
	int64_t last;

	/* Nothing to say of a page that is not laid out and painted. */
	page = view->page;
	if (page == NULL || !page->laid_out || page->css == NULL)
		return;
	if (!page->painted && view->scene == NULL)
		return;

	/* A second between the sets. */
	now = wb_stats_now_us();
	last = portable_atomic_load(&view->stats.gauge_us, PORTABLE_RELAXED);
	if (last != 0 && now - last < 1000000)
		return;
	portable_atomic_store(&view->stats.gauge_us, now, PORTABLE_RELAXED);

	/* The engine's kept styles and the boxes of the tree. */
	wb_stats_set(WB_STAT_STYLE_CACHE_ENTRIES_COUNT, (int64_t)css_engine_kept_styles(page->css));
	wb_stats_set(WB_STAT_STYLE_CACHE_DETACHED_COUNT, (int64_t)css_engine_detached_styles(page->css));
	wb_stats_set(WB_STAT_LAYOUT_BOXES_COUNT, (int64_t)layout_box_count(&page->layout));

	/* The list: the committed scene's when the page's own was taken into it. */
	if (page->painted && !page->paint_taken) {
		wb_stats_set(WB_STAT_LIST_ITEMS_COUNT, (int64_t)page->paint.items.count);
	} else if (view->scene != NULL) {
		wb_stats_set(WB_STAT_LIST_ITEMS_COUNT, (int64_t)view->scene->list.items.count);
	}
}

/* Reports the generation of the document shown (0 without a page): it grows with every change to a tree of the document. */
static uint32_t
view_document_generation(
	const struct browser_view *view)
{
	/* No page, no document. */
	if (view->page == NULL)
		return 0;
	if (view->page->document == NULL)
		return 0;

	/* Succeeded: the document's generation. */
	return view->page->document->generation;
}

/* Rejects sizes the signed layout coordinates cannot represent. */
static int
view_dimensions(
    unsigned width,
    unsigned height)
{
	/* Both axes must contain pixels and fit the layout's signed dimensions. */
	if (width == 0 || width > INT_MAX)
		return EINVAL;

	/* The height has the same representation as the width. */
	if (height == 0 || height > INT_MAX)
		return EINVAL;

	/* Succeeded: both dimensions are usable by the layout engine. */
	return 0;
}

/* Validates the complete byte span before a renderer writes the caller's rows. */
static int
view_pixels(
    const uint32_t *pixels,
    unsigned width,
    unsigned height,
    size_t stride)
{
	size_t row_bytes;
	int error;

	/* Refuses an absent output before any renderer can write through it. */
	if (pixels == NULL)
		return EINVAL;

	/* Rejects empty or unrepresentable dimensions before calculating byte counts. */
	error = view_dimensions(width, height);
	if (error != 0)
		return error;

	/* Detects packed-row multiplication wrap on either client word size. */
	row_bytes = (size_t)width * sizeof(uint32_t);
	if (row_bytes / sizeof(uint32_t) != (size_t)width)
		return EINVAL;

	/* Every row needs its complete pixels, even when there is padding after it. */
	if (stride < row_bytes)
		return EINVAL;

	/* The last row's start and complete contents must not wrap the byte span. */
	if (height > 1U) {
		if (stride > (SIZE_MAX - row_bytes) / (size_t)(height - 1U))
			return EINVAL;
	}

	/* Succeeded: each output row has a distinct, representable byte span. */
	return 0;
}

/* Refuses targets that cannot name a nonempty Vulkan color attachment. */
static int
view_target(
    const struct browser_target *target)
{
	int error;

	/* The caller must supply a target before its fields can be inspected. */
	if (target == NULL)
		return EINVAL;

	/* Both handles belong to the caller and must survive the submitted drawing. */
	if (target->image == VK_NULL_HANDLE || target->view == VK_NULL_HANDLE)
		return EINVAL;

	/* The target must have a usable color format. */
	if (target->format == VK_FORMAT_UNDEFINED)
		return EINVAL;

	/* Validates dimensions before framebuffer creation or viewport recording. */
	error = view_dimensions(target->width, target->height);
	if (error != 0)
		return error;

	/* The page needs a row of its own below the rows above it. */
	if (target->offset_y >= target->height)
		return EINVAL;

	/* Succeeded: the target describes a complete attachment. */
	return 0;
}

/*
 * Turns the new step that follows the blank page a view begins with (one made
 * with a number) into one that replaces it.  Asked at a navigation's start,
 * before its page reads how many entries there are.
 */
static void
view_blank_step(
	const struct browser_view *view,
	int *step,
	size_t *history_index)
{
	/* Only the next document after the blank page a view began with, while it is the one entry. */
	if (!view->blank_begin || view->history_count != 1U || *step != VIEW_STEP_NEW)
		return;

	/* It takes the blank page's place. */
	*step = VIEW_STEP_REPLACE;
	*history_index = view->history_index;
}

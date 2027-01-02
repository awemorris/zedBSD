/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page: one document loaded into a tab, with its heap, its DOM, its
 * style sheets and, as the engine grows, its layout and display list.
 *
 * The headless modes and the window both load pages through here, so a
 * page looks the same whether it is drawn on the host for a test or in a
 * the compositor window.
 */

#ifndef KEILAND_BROWSER_PAGE_H
#define KEILAND_BROWSER_PAGE_H

/*
 * The most boxes that may change for the scene of the page's list to be made again of them, and the most of those that
 * are painted again, as a scene holds no more runs of its list painted apart (past either, the page is painted whole).
 */
#define PAGE_MOVED_MAX		1024U
#define PAGE_REPAINT_MAX	PAINT_REGIONS_MAX

#include "bind/bind.h"
#include "bind/style-trees.h"
#include "css/css.h"
#include "dom/dom.h"
#include "html/html.h"
#include "image/image.h"
#include "layout/layout.h"
#include "net/net.h"
#include "paint/paint.h"
#include "text/text.h"

/*
 * A box of the page's layout that changed since the page's list was made:
 * whether its transform's map alone did (turned, the box standing where it
 * was), or it is painted again.
 */
struct page_paint_moved {
	const struct layout_box *box;
	int turned;
};

/* The deepest chain of iframes the page goes through. */
#define PAGE_FRAME_DEPTH	16

/* The most bytes of live cells the heap of a worker may hold. */
#define PAGE_WORKER_HEAP_LIMIT	((size_t)512U * 1024U * 1024U)
/* The limit of an audio worklet's heap. */
#define PAGE_WORKLET_HEAP_LIMIT	((size_t)128U * 1024U * 1024U)

/*
 * Where a page's console lines go: a function of the embedder's with its
 * context (NULL writes them to standard error).
 */
typedef void (*page_console)(void *context, int level, const char *text, size_t length);

/*
 * Where the time a classic script took goes: a function of the embedder's
 * (name is the script's URL, or the document's for an inline script, which
 * known_inline says).
 */
typedef void (*page_script_time)(void *context, const char *name, int known_inline, int64_t microseconds);

struct page;
struct page_download;
struct page_find;
struct page_scroll_state;

/* Whose a text put on the clipboard is: the person's copy, the person's cut (whose answer takes the text out), a script's execCommand, or its writeText (whose answer settles a promise). */
#define PAGE_CLIPBOARD_PERSON	0
#define PAGE_CLIPBOARD_CUT	1
#define PAGE_CLIPBOARD_SCRIPT	2
#define PAGE_CLIPBOARD_PROMISE	3

/*
 * The program's clipboard, as the embedder gives it to a page
 * (page_set_clipboard).  write puts the forms of data there for a writer (a
 * PAGE_CLIPBOARD_*; window is whose writeText it is, NULL for the others):
 * 0, with the write's number in *id (put there before any answer of the
 * write), or an errno value when it does not begin.  The answer to a cut
 * comes to page_clipboard_cut_finish, and one to a writeText to
 * bind_clipboard_written, maybe before write returns; forget says that a
 * writeText's or a read's window is gone.  read starts a script's read for a
 * window (all: every form, not the plain text alone): 0 with the read's
 * number in *id (put there before any answer), which comes to
 * bind_clipboard_read_done, maybe before read returns; or an errno value.
 * read_state tells a BIND_CLIPBOARD_STATE_* of the page.
 */
struct page_clipboard_host {
	int (*write)(void *context, struct page *page, int writer, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
	void (*forget)(void *context, uint64_t id);
	int (*read)(void *context, struct page *page, struct bind_window *window, int all, uint64_t *id);
	int (*read_state)(void *context, struct page *page);
};

/*
 * The requests kept alive that the pages of one thread left behind (Fetch's keepalive): each goes on with no page,
 * and is freed when it ends, or by page_script_left_release once the loader, or the thread's client of it, is gone.
 */
struct page_fetch_request;
struct script_left {
	struct page_fetch_request *first;
};

/* The network's loader and its requests (net/net.h), which the embedder runs through page_net_*. */
struct net_loader;
struct net_request;
struct net_cookie_jar;
struct net_cookie_watch;
struct net_cache;
struct browser_instance;
struct view_video;
struct net_response;
struct frame_load;
struct bind_csp_set;
struct page_box_slot;
struct page_transition_cache;
struct bind_motions;
struct js_prepared;
struct page_sheet_job;
struct net_url;
struct page_modules;
/* The import maps of a module state, merged, and what was resolved under them (importmap.c). */
struct page_import_map;

/* A request's callback, as the loader calls it (net_request_done). */
typedef void (*page_request_done)(void *context, struct net_request *request);

/*
 * A parser-blocking script or a style sheet fetched before its document
 * was parsed (script.c): its location (resolved against the document's
 * URL), the URL the response came from after its redirects (NULL when the
 * fetch gave none), how the fetch ended (0, or an errno value), the
 * response's status, Content-Type and headers (a CORS check reads them), and the bytes it brought.  The page owns it from
 * page_add_prefetched to page_destroy.
 */
struct page_prefetched {
	char *location;
	char *final_url;
	int error;
	int status;
	struct wb_buffer mime;
	struct wb_buffer headers;
	struct wb_buffer bytes;
	/* The redirects of its fetch that changed origin (net_response's origin_changes). */
	int origin_changes;
	/* Set when a CORS redirect tainted the request origin to opaque ("null"). */
	int origin_tainted;
	/* The CORS mode it was fetched in (a PAGE_CORS_*) and, for a CORS one, the origin its request was made from (NULL for none). */
	int cors;
	char *cors_origin;
	/* A resource fetched for a preload: the first script, sheet or font of its kind (a NET_FETCH_*) the page adds with its URL takes it (used), and the parser does not. */
	int preload;
	int kind;
	int used;
	/*
	 * A preload whose fetch has not ended: its end fills it in
	 * (page_prefetched_fill), and the script that took it goes on then
	 * (waiter).  owner and request point at the view's own fields for it,
	 * which the page clears when it lets the entry go.
	 */
	int pending;
	struct page *page;
	struct page_script *waiter;
	struct page_sheet *sheet_waiter;
	struct page_font *font_waiter;
	/* The module states whose graph waits for it (the page's own, which fetches its modules while its document is parsed). */
	struct page_modules *module_waiter;
	struct page_prefetched **owner;
	struct net_request **request;
	/* A style sheet the first part of whose parse was prepared when it arrived (NULL for none). */
	struct page_sheet_job *sheet_job;
	/* A script being prepared on a parse thread since it arrived (NULL for none, or once the script that runs it took it). */
	struct js_prepared *script_job;
};

struct page_script;
struct page_sheet;
struct page_font;

/* What page_scan_scripts reports in late for a preloaded script: the parse waits for it neither before its tag nor at its end. */
#define PAGE_SCAN_PRELOAD 2

/*
 * The reading of a document's markup for the scripts and sheets it names,
 * which goes on as more of the document comes (page_scan_feed).  at is how
 * far the markup was read: nothing before it names a resource that is not in
 * the lists, which hold what page_scan_scripts gives, at the same indices.
 */
struct page_scan {
	size_t at;
	/* How many templates whose content is inert are open. */
	size_t templates;
	/* How many preloads and module preloads were named. */
	size_t preloads;
	size_t modules;
	/* The referrer policy of the last <meta name=referrer> (0 for none). */
	int meta;
	/* Whether the first <base href> was read, and whether what follows resolves against scan_base. */
	int based;
	int rebased;
	struct wb_buffer scan_base;
	/* Set once nothing more is named: the end was read, or the most resources were. */
	int done;
	/* The place of the comment or script whose text has not ended, and where to look for its end next. */
	size_t text_at;
	size_t text_from;
	struct wb_vector locations;
	struct wb_vector kinds;
	struct wb_vector offsets;
	struct wb_vector late;
	struct wb_vector policies;
	struct wb_vector modes;
	/*
	 * The document's enforced CSP as far as it is read (its response's headers, then each <meta> the scan passes; NULL:
	 * none), the URL 'self' stands for in a meta one (NULL: an opaque origin), at each index whether it refuses the
	 * script there (an int), which is then not fetched ahead, and what the redirects of an allowed one's fetch are asked
	 * of (a char *, NULL for none).
	 */
	struct bind_csp_set *csp;
	char *csp_self;
	struct wb_vector refused;
	struct wb_vector rules;
};

/* How a page's canvases draw (BROWSER_CANVAS, read once for the process). */
enum page_canvas_mode {
	/* A record where the view's GPU draws it (paint_gpu_canvas_edge), else their own pixels. */
	PAGE_CANVAS_AUTO,
	/* Into their own pixels. */
	PAGE_CANVAS_CPU,
	/* A record of the drawing in place of pixels, where it may, with or without a GPU. */
	PAGE_CANVAS_RECORD
};

/* How the cache of style and layout works (BROWSER_LAYOUT_CACHE, read once for the process). */
enum page_cache_mode {
	/* Style and layout are made again whole after every change, as they always were. */
	PAGE_CACHE_OFF,
	/* Only what a change can reach is computed again. */
	PAGE_CACHE_ON,
	/* As ON, then made again whole and compared; a difference is told, and the whole one is used. */
	PAGE_CACHE_VERIFY
};

/* How the layout may use several threads (BROWSER_LAYOUT_PARALLEL, read once for the process). */
enum page_parallel_mode {
	/* One thread (the default). */
	PAGE_PARALLEL_OFF,
	/* The threads there are. */
	PAGE_PARALLEL_ON,
	/* As ON; every layout is then made again whole, once as the mode says and once on one thread, and the two are compared, deeply. */
	PAGE_PARALLEL_VERIFY,
	/* As VERIFY, with every group of tasks run (on several threads) in an order the order setting gives. */
	PAGE_PARALLEL_SHUFFLE,
	/* As VERIFY, with the tasks' copies and merges made on one thread, in the order the order setting gives. */
	PAGE_PARALLEL_SERIAL_COPY
};

/* The order shuffle and serial-copy run the tasks of a group in (BROWSER_LAYOUT_PARALLEL_ORDER: forward, reverse, or seed=N or N for a shuffle by that seed). */
enum page_parallel_order {
	PAGE_ORDER_FORWARD,
	PAGE_ORDER_REVERSE,
	PAGE_ORDER_SEED
};

/* What the cache did for a page, counted for BROWSER_LAYOUT_CACHE_STATS. */
struct page_cache_counts {
	/* The style engines made. */
	uint64_t engines;
	/* The styles computed, and the ones given from the kept ones. */
	uint64_t styles;
	uint64_t style_hits;
	/* The kept styles dropped by a change. */
	uint64_t invalidated;
	/* The box trees laid out. */
	uint64_t layouts;
	/* The boxes that could be reused, the ones that were, how many boxes that took, and the sizes carried over. */
	uint64_t roots;
	uint64_t grafts;
	uint64_t graft_boxes;
	uint64_t intrinsic;
	/* The differences a comparison found. */
	uint64_t mismatches;
	/* The layouts that made the styles current first, and the styles that were already (not in style_hits). */
	uint64_t restyles;
	uint64_t restyle_hits;
	/* The layouts the last tree stood for (nothing the boxes are made of had changed). */
	uint64_t gated;
	/* The questions of a size the tree that stands answered with no new layout, and the ones that asked for it and got a layout. */
	uint64_t sizes_kept;
	uint64_t sizes_laid;
	/* The layouts compared with one made on one thread (BROWSER_LAYOUT_PARALLEL=verify), and the differences found. */
	uint64_t parallel_verified;
	uint64_t parallel_differ;
	/*
	 * The scenes made again compared with the page painted whole (BROWSER_LAYOUT_CACHE=verify), and the groups let
	 * through with a larger rectangle (paint_scene_differs).
	 */
	uint64_t scenes;
	uint64_t scene_grown;
	/*
	 * The layouts of frames' documents, the ones compared with a whole one made apart (BROWSER_LAYOUT_CACHE=verify),
	 * and the differences and kept styles of elements no longer in their document that those found.
	 */
	uint64_t frames;
	uint64_t frame_verified;
	uint64_t frame_mismatches;
	/* The frames' layouts that stood as they were, and the boxes of theirs that kept what they had. */
	uint64_t frame_gated;
	uint64_t frame_grafts;
};

/*
 * Why a layout of a frame's document was made instead of reading the one kept of it (page->frame_why, told on the
 * lines of BROWSER_WATCH): none is kept, or the kept one was made of another document generation, engine, size, scroll,
 * pictures or fonts.
 */
#define PAGE_FRAME_WHY_NONE	0x01U
#define PAGE_FRAME_WHY_DOC	0x02U
#define PAGE_FRAME_WHY_ENGINE	0x04U
#define PAGE_FRAME_WHY_SIZE	0x08U
#define PAGE_FRAME_WHY_SCROLL	0x10U
#define PAGE_FRAME_WHY_IMAGES	0x20U
#define PAGE_FRAME_WHY_FONTS	0x40U

/*
 * A loaded page.
 *
 * The page owns its heap; the document is a root of it for as long as the
 * page lives.  Its realm's global object is the document's window, which
 * runs the page's scripts.  base is the page's location: the absolute path
 * of its file, or its URL (not what relative URLs resolve against:
 * page_document_base is, for the document's <base>); now the
 * page's clock in milliseconds, and the two
 * generations the document's generation (page_generation: without the
 * changes no style can see) when the style sheets were gathered and when
 * the page was last laid out.  images is the table of
 * the page's decoded images (page/images.c), by location; loader (the
 * embedder's, or NULL) fetches http and https images without blocking,
 * and images_generation counts the images that arrived, which
 * laid_out_images is compared with to lay the page out again.  instance
 * (the view's, borrowed; NULL until the view gives it, when the thread's
 * default instance is used, page_instance) holds the cookies and the Web
 * Storage areas the page sees, but for the sessionStorage areas, which are
 * session_areas (the view's, borrowed, shared by the pages of its top-level
 * browsing context; NULL: the instance's).
 *
 * The style sheets (sheets.c): sheets is the table of the page's parsed
 * sheets (<style> texts and fetched sheets, by location);
 * sheets_generation counts the sheets that arrived, styled_sheets is its
 * value when the page was last styled, and styling numbers the stylings.
 *
 * The focus (input.c): focus_document is the document whose window has
 * the focus (NULL for the page's own; else one its iframes of the same
 * agent show, at any depth), and focused the element of it the keys go to
 * (NULL for none: its body gets them), both roots of the heap; an iframe
 * on the way to focus_document is its document's active element.  An iframe
 * that shows a frame of another agent is focused itself while the focus is in
 * that frame, which has the keys: focus_quiet says that it hears no focus
 * events of its own for it (the frame took the focus, or Tab went into it, no
 * script called its focus()), focus_enter that Tab went into it (1 forward, -1
 * backward), which the view takes.  In a frame of another agent, focus_claim
 * is called before the focus moves to something in the page, for the frame to
 * take the focus from the other frames.
 * focus_visible says the
 * focused element shows the focus (:focus-visible), so its ring is drawn while
 * window_focused says the view has the focus of its program: a control that
 * takes text or a select always does, one the keyboard reached too, one the
 * mouse pressed does not, and one a script focused does unless the mouse was
 * the last to move the focus.  focus_generation counts the
 * changes of the three, and painted_focus is its value when the display
 * list was made, so a change paints the page again without a new layout.
 * text_mode is what the keys type into the view's text input, as the view
 * was told (PAGE_TEXT_MODE_KANA or another value): in kana input the caret
 * of what takes text is a block over the next character (form_caret_block).
 * No script sees it.
 *
 * The geometry scripts ask for (geometry.c): query_css is the
 * style engine their selectors are matched with (made when first needed,
 * apart from the styling's engine, which is made anew at each change);
 * font_paths are the fonts the view gives (NULL until it does), with the
 * sans font's companions (font_companions; NULL for the defaults), and
 * viewport_width and viewport_height its size, with which a script's
 * question lays the page out when it changed, and dark its color scheme
 * (nonzero for the dark one, prefers-color-scheme); scroll_x and scroll_y are
 * how far the view is scrolled, in device pixels (the layout's; a script
 * sees them divided by device_scale).  scroll_requested says a
 * script moved them, which the view takes as its scroll.
 * layout_serial counts the layouts; box_index (box_index_capacity slots,
 * open addressing by the node) finds each node's first box of the layout
 * whose serial box_index_serial is, made when a script first asks after a
 * layout (geometry.c).  A layout that took boxes of the tree the index is of
 * (box_index_tree, the tree's build) brings it up to date with the boxes it
 * made (page_box_index_update), so it is not made again; the entries of boxes
 * that are gone may stand in it then (box_index_updated), and a lookup checks
 * that the box is in the tree.  box_index_used counts its entries, and a tree
 * with split inline boxes (box_index_split) is indexed again whole instead.
 * box_index_lined is nonzero once the index also holds, for each text node,
 * the range of its block's lines that hold pieces of it.
 */
/*
 * How an embedder gives a page's iframes threads of their own: attach
 * gives an iframe's browsing context its thread before its first document
 * (0, or why not: the iframe then has no browsing context), detach ends it
 * (the iframe left its document, or the page is put away), and ring wakes
 * a runner's thread (NULL: the page's own) for work it has to do.  The
 * calls are made with the page's tasks held (on any of its threads).
 */
struct page;

/* A response an iframe shows in a browsing context of another agent: its final URL, its Content-Type and its bytes. */
struct page_remote_response {
	const char *url;
	const char *mime;
	size_t mime_length;
	const unsigned char *body;
	size_t length;
	/* The URLs of the documents that embed the frame, fragments excluded, nearest first, each ended by LF. */
	const char *ancestor_urls;
	size_t ancestor_urls_length;
	/* The origins of the documents that embed the frame, nearest first, each ended by LF ("null" for an opaque one). */
	const char *ancestor_origins;
	size_t ancestor_origins_length;
	/* What location.ancestorOrigins of the frame's document shows (bind_frame_ancestor_list), with what the iframe hides. */
	const char *ancestor_list;
	size_t ancestor_list_length;
	/* The response's header lines (one "Name: value" and LF each), which the document's Content-Security-Policies are read from (NULL or empty: none). */
	const char *headers;
	size_t headers_length;
	/* The response's status code (0: none). */
	int status;
	/* A form's POST brought it (a redirect that turned into a GET did not). */
	int posted;
	/* The target name of the frame (its window.name), UTF-8 (NULL or empty: none). */
	const char *name;
	size_t name_length;
	/* The URL of the document the request was sent from (NULL: none) and the referrer policy it was sent under (a NET_REFERRER_*; 0: none), which document.referrer reads. */
	const char *referrer;
	int referrer_policy;
	/* The parent's document is not in a secure context, so the frame's is not either. */
	int insecure;
	/* The features the permissions policy gives the frame's document (BIND_PERMISSION_*). */
	unsigned permissions;
};

/* How long the listeners of beforeunload of a frame of another agent have, in milliseconds (the page asking waits as long). */
#define PAGE_UNLOAD_MS		1000U

/*
 * With the threads, how an embedder gives an iframe whose document is of
 * another origin a browsing context in an agent of its own (NULL calls:
 * the page keeps every document in its own heap): remote_load shows a
 * response there (in the context the iframe has, or a new one), which
 * runs on a thread and in a heap of its own, and tells the page when its
 * document loaded (page_remote_loaded); remote_close ends it (the iframe
 * left its document, shows a document of the page's agent again, or the
 * page is put away); remote_frame gives the number of its frame item,
 * told the size the page lays it out at and the zoom it is under (on any of the page's threads, the
 * style thread's too; 0: none).  The calls that change it are made with the
 * page's tasks held.
 */
struct page_frame_calls {
	int (*attach)(void *context, struct page *page, struct dom_element *element);
	void (*detach)(void *context, struct dom_element *element);
	void (*ring)(void *context, void *runner);
	int (*remote_load)(void *context, struct page *page, struct dom_element *element, const struct page_remote_response *response);
	void (*remote_close)(void *context, struct dom_element *element);
	uint64_t (*remote_frame)(void *context, const struct dom_element *element, int width, int height, float zoom);
	const struct bind_remote_calls *remote;
	/* Has the frames of other agents some iframes show fire beforeunload, all at once, and waits up to milliseconds for them (the view's agent held). */
	void (*remote_before_unload)(void *context, struct dom_element *const *elements, size_t count, uint32_t milliseconds);
	/* Tells the frames of other agents the page holds what of them the top-level viewport shows now (the view's agent held). */
	void (*remote_seen)(void *context, struct page *page);
	/* Tells the frames of other agents which of their items the page's display list lets a layer below the window show videos in (after each list; the view's agent held). */
	void (*remote_layers)(void *context, struct page *page);
	/* Has the document the iframe's frame shows go to a fragment of its URL (attribute: the element's source names it; replace: its entry is replaced).  0 when it was asked; page_remote_fragment_done tells how it went. */
	int (*remote_fragment)(void *context, struct dom_element *element, const char *url, int attribute, int replace);
	/* The latest scene of a frame of another agent by its number, held, and its scroll (a view transition's picture keeps it). */
	struct paint_scene *(*remote_scene)(void *context, uint64_t frame, layout_unit *scroll_x, layout_unit *scroll_y);
};

/*
 * The pointers a page has seen (pointer.c): slot 0 is the mouse, the others are fingers.  The element fields are roots
 * of the page's heap.
 */
#define PAGE_POINTERS_MAX 11U

/* How often a list box scrolls while a drag from a press in it holds the pointer near or past its top or bottom (ms, about a frame). */
#define PAGE_LIST_SCROLL_MS 16.0

/* Whether the place of the page's own document is drawn over it by the view: never (the person cannot scroll it, or it asks for no scrollbar), not now, or now. */
#define PAGE_SCROLL_MARK_NEVER	0
#define PAGE_SCROLL_MARK_HIDDEN	1
#define PAGE_SCROLL_MARK_SHOWN	2

/* How long the position of a scroller the person moved stays shown over it after the last move, in milliseconds. */
#define PAGE_SCROLL_SHOWN_MS 1000.0

/* How long what a tap pressed stays pressed to :active after it, in milliseconds. */
#define PAGE_TAP_ACTIVE_MS 150.0

/* The most ancestors a pointer's boundary events walk, and the most of the element it is over that it keeps. */
#define PAGE_POINTER_CHAIN_MAX 256U

/* Elements the page gave a state of the user's doings to (DOM_USER_*), innermost first (roots of the heap). */
struct page_user_chain {
	struct dom_element *items[PAGE_POINTER_CHAIN_MAX];
	size_t count;
};

/* The most autofocus candidates a page keeps (input.c); the ones inserted past them are not taken. */
#define PAGE_AUTOFOCUS_MAX 16U

/* Which way a finger that went down on a slider went: not far enough to tell, along the slider (its value follows), or across it (its value stays). */
#define PAGE_SLIDE_NONE 0
#define PAGE_SLIDE_ALONG 1
#define PAGE_SLIDE_ACROSS 2

struct page_pointer_state {
	/* Whether the slot is a pointer now. */
	int used;
	/* The DOM's pointerId: 1 for the mouse, 2 and on for the fingers. */
	int32_t id;
	/* The number the view gave the finger (0 for the mouse). */
	uint32_t contact;
	/* BIND_POINTER_*, and whether it is the primary pointer of its kind. */
	int type;
	int primary;
	/* The buttons held (the DOM's bit for each). */
	unsigned buttons;
	/* Whether a move of the pointer is kept to measure the next from, and its place in the viewport (device pixels). */
	int moved;
	int moved_x;
	int moved_y;
	/* How far the move being told went from that one (0 while no move is told). */
	double movement_x;
	double movement_y;
	/* A canceled pointerdown keeps the mouse's own events (mousedown, mousemove, mouseup) from being fired until every button is let go. */
	int prevent_mouse;
	/* The element the pointer is over (where its boundary events stand), the one that captures it, and the one asked to. */
	struct dom_element *over;
	struct dom_element *capture;
	struct dom_element *pending;
	/* Whether that capture, and the one asked for, is the thumb's of a slider the mouse drags (page_pointer_drag), which scripts neither see nor give up. */
	int capture_thumb;
	int pending_thumb;
	/*
	 * The elements the pointer is over in each document from the page's own down through iframes, each with its
	 * ancestors in the flat tree up to its document as its last boundary events found them (over_count of them, the
	 * page's own first, the element first in each; the rest NULL), which tell where it leaves from when listeners
	 * took the element or an iframe out of its place since.
	 */
	struct dom_node *over_chain[PAGE_POINTER_CHAIN_MAX];
	size_t over_count;
	/* The node a press of the mouse landed on, which its focus moves to (NULL for none). */
	struct dom_node *pressed;
	/* The element the mouse's press landed on, which the click of its release needs (NULL for none), and the element that click goes to, which the release chose (NULL: no click). */
	struct dom_node *down;
	/* The root element (documentElement) of the document the first button's press landed in, which holds moves and releases in that document until every button is let go (NULL for none). */
	struct dom_node *down_root;
	struct dom_node *click;
	/* Whether that click comes however far from its press the release was. */
	int click_far;
	/* Whether the main button's press could begin a drag and drop (of a link, an image or a draggable element): a move is that drag's then, and only a release near the press clicks. */
	int down_drags;
	/* Where the main button went down (as struct page_pointer has it), and whether a move from there tried to begin a drag. */
	int down_x;
	int down_y;
	int down_client_x;
	int down_client_y;
	unsigned down_modifiers;
	int down_tried;
	/* Whether the press was given up for a drag (page_pointer_give_up), which the view reads and clears. */
	int given_up;
	/* The link around that element when the click was fired (NULL for none), which the click follows when its listeners took the element out of the document. */
	struct dom_node *link;
	/* The slider a finger went down on, which its moves take along (NULL for none; the mouse's is the page's range_pressed), where it went down, and which way it went (PAGE_SLIDE_*). */
	struct dom_element *slider;
	int slider_x;
	int slider_y;
	int slider_way;
	/* Whether that click's activation was done with its dispatch (a checkbox or a radio button, which changes before its listeners), so that nothing else follows it. */
	int activated;
};

/* The fingers that were lifted, whose pointerdown's cancelation, and whether they had a slider, the tap that follows still asks (touch_prevents). */
#define PAGE_TOUCH_PREVENTS 8U
struct page_touch_prevent {
	uint32_t contact;
	int32_t id;
	int prevent;
	int slid;
};

/* A link or style element whose sheet arrived (or failed), waiting for its load or error event (a root of the heap while it waits). */
struct page_link_event {
	struct dom_element *element;
	int failed;
	/* Nonzero when a style-src-elem violation must be reported before firing load or error. */
	int tell;
	char *url;
	char *asked;
	int redirected;
	/* Policy count and nonce snapshot captured when the link made its request. */
	size_t policies;
	int has_nonce;
	char *nonce;
};

/* What page_load_begin's *finish says when the parser waits for a script: the parse goes on as a document fed in pieces does. */
#define PAGE_LOAD_PARSING 2

/* How long after a document began its render-blocking elements are waited for at most (render-block.c). */
#define PAGE_RENDER_WAIT_MS 30000.0

/* What the page's document holds its rendering for (render-block.c). */
struct page_render_block {
	/* The scripts, sheets and rel=expect links waited for (struct page_render_entry pointers; each roots its element). */
	struct wb_vector elements;
	/* How many of them are rel=expect links. */
	unsigned expects;
	/* The parse is over: no rel=expect link is waited for any more. */
	int satisfied;
};

/* Maximum queued @import Content-Security-Policy violations before falling back to console-only logging. */
#define PAGE_SHEET_VIOLATIONS_MAX 256U

/* An @import Content-Security-Policy violation waiting to be reported on the page thread. */
struct page_sheet_violation {
	uint64_t window_number;
	char *location;
	char *reached;
};

/* The module scripts of one window (the page's own, or an in-process frame's): its graph and its roots. */
struct page_modules {
	struct page *page;
	/* NULL: the page's own window. */
	struct bind_window *window;
	/* The frame's realm, rooted while this lives (NULL for the page's own). */
	struct vm_cell *realm_root;
	struct js_module_graph *graph;
	/* struct page_inline_module * */
	struct wb_vector scripts;
	/* The modules whose response came from another URL than the one they are named by (struct page_module_arrival, module.c). */
	struct wb_vector arrivals;
	/* The parser-inserted deferred scripts of the window's document waiting for its parse to end (struct page_deferred *, script.c). */
	struct wb_vector deferred;
	/* Graph calls and deferred runs under way: this is not released while it is nonzero. */
	unsigned busy;
	/* Whether the modules the graph is loading now come from a script that a policy's nonce or its 'strict-dynamic' let in (the modules they import are then let in too). */
	int loading_trusted;
	/* Whether the graph is loading a worker's own module script, whose imports are asked of the maker's worker-src. */
	int loading_worker;
	/* The modules fetched ahead for the graph that is about to run (struct page_module_ahead *), and the runs under way that use them. */
	struct wb_vector ahead;
	unsigned ahead_users;
	/* The fetch of the parser's modules is under way (it holds the table for their run), how many entries are on their way, and the mark of the last walk over them. */
	int fetching;
	size_t ahead_pending;
	unsigned ahead_scan;
	/* The entries that came are being made into modules now (a callback during that waits for it to go on). */
	int ahead_running;
	/* The calls of import() whose module has not run yet, in the order they were made (struct page_import *). */
	struct wb_vector imports;
	/* The function a timer calls to run one of them that is ready (a global pin; undefined until the first import()), and whether that timer is set. */
	vm_value import_task;
	int import_queued;
	/* The import maps of the window's document and what was resolved under them (NULL until either). */
	struct page_import_map *import_map;
	/* What the module script of a worker says of the credentials of its imports (a BIND_CREDENTIALS_*); the same-origin ones for any other. */
	int import_credentials;
};

/* A base URL of a child frame document and the url_epoch it was first seen at. */
struct page_frame_base_mark {
	uint32_t scope;
	unsigned long epoch;
	char *base;
};

/* A base URL of the document and the url_epoch it was first seen at (page_base_note). */
struct page_base_mark {
	unsigned long epoch;
	char *base;
};

/*
 * What a layout of a frame's document was made of: the document's generation, the engine's serial, the size and scroll,
 * the document's images, the page's images the layout may show without a watch, the page's faces (and the ones hidden)
 * and visited links.
 */
struct frame_laid {
	uint32_t generation;
	uint64_t serial;
	int width;
	int height;
	layout_unit scroll_x;
	layout_unit scroll_y;
	uint32_t images;
	uint32_t images_whole;
	uint32_t fonts;
	uint32_t fonts_hidden;
	uint32_t visits;
};

/*
 * A layout of a frame's document (geometry.c), read again while nothing it was made from changed (laid).  The page's
 * table holds one a document (on: it has a tree), read by geometry, painted and hit; an entry of the frames the page
 * painted holds the one it painted, and a reader on the stack the one it reads (refs counts them all).  readers counts
 * those whose tree must not be made again in place.  A view transition's tree, or one of a document of another heap,
 * is not in the table.  stamp is the dom_detach_serial at which all its nodes were last known to be alive, and
 * readable says a hit test may read it (the document kept what was taken out of it since).  The pictures its boxes show
 * stay while it is kept (page_child_tree_mark_images).  index is the index of its boxes (index_capacity slots, as
 * box_index), made when a reader first asks; used is the page's child_tree_clock when it was last lent.  styles holds
 * the cascade whose engine the tree was made with, as long as the tree is (NULL without one): the boxes' styles point
 * into that engine.
 */
struct page_child_tree {
	unsigned refs;
	unsigned readers;
	int on;
	struct dom_document *document;
	struct layout_tree tree;
	struct bind_style_context *styles;
	struct frame_laid laid;
	/* The styles of the document were made current before the tree was made: the marks since then tell all that changed. */
	int restyled;
	/* The document's svg_reference_generation its inline svg elements were last marked at (page_svg_references_mark). */
	uint32_t svg_reference_seen;
	/* The page's frame_sheets_generation and layout_serial when this child tree was laid out, and whether it met any query container. */
	uint32_t laid_frame_sheets;
	uint32_t laid_page_serial;
	int has_containers;
	int readable;
	uint64_t stamp;
	uint64_t used;
	struct page_box_slot *index;
	size_t index_capacity;
};

/* How many layouts of frames' documents that no painted frame holds the page's table keeps (the ones lent last). */
#define PAGE_CHILD_TREES	4

/*
 * The run of the person's input that moves one scroll container that snaps (page/snap.c), from its first move to when it
 * comes to rest on a snap position: where it started, how far it may go on each axis before a position that may not be
 * passed (-HUGE_VAL and HUGE_VAL where there is none), how much of its way a script took back by putting the scroller
 * where the run started (page_snap_place), and when its last input came (the page's time).  The positions
 * are the layout's pixels.  The scroller is a root of the heap; NULL: no run is under way.
 */
struct page_snap {
	struct dom_node *scroller;
	double from_x;
	double from_y;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double lost_x;
	double lost_y;
	double input_at;
};

/*
 * What a snapping scroller rests on (page/snap.c), so that it stays there when
 * the layout changes: the scroller, the scroll position chosen (the layout's
 * pixels) and, for each axis (across, down), the areas aligned there.  The
 * nodes are roots of the heap; the records form a list, the newest first, of
 * at most PAGE_SNAP_RECORDS.
 */
#define PAGE_SNAP_RECORDS	64
struct page_snap_record {
	struct page_snap_record *next;
	struct dom_node *scroller;
	double x;
	double y;
	struct layout_snap_target targets[2][LAYOUT_SNAP_TARGETS];
	size_t counts[2];
};

/*
 * A layout of a document lent to a search for snap positions, with where its viewport is scrolled, its size (the
 * layout's pixels) and the zoom its CSS pixels are under; record is the frame's lent tree (NULL for the page's own
 * layout).  Given back with page_snap_return.
 */
struct page_snap_view {
	const struct layout_tree *tree;
	struct page_child_tree *record;
	double scroll_x;
	double scroll_y;
	double width;
	double height;
	double zoom;
};

/*
 * A scroll under way that moves by itself (page/scroll-motion.c): the element or the page's document node (a root of
 * the heap; NULL: none), where it started and where it goes (an element's pixels; CSS pixels for the document), when it
 * started and when the person's input behind it came (the page's time), the velocity a spring starts with toward its
 * place (the element's pixels a second), and its form (PAGE_MOTION_*).
 */
#define PAGE_SCROLL_MOTIONS	8	/* how many scrolls move at a time */
#define PAGE_MOTION_SETTLE	0	/* a spring that comes to rest, at the end of a person's run */
#define PAGE_MOTION_SMOOTH	1	/* an eased curve over a time by the distance, a script's smooth scroll or a key */
struct page_scroll_motion {
	struct dom_node *scroller;
	double from_x;
	double from_y;
	double to_x;
	double to_y;
	double start;
	/* When a motion that has not stepped yet was asked for. */
	double began;
	double input_at;
	double velocity_x;
	double velocity_y;
	int kind;
};

/*
 * The heap of the pages of one agent: the documents of frames of one origin
 * live in it, so that their scripts reach each other's objects.  A page that
 * lives in a heap of its own has none of these.  pages lists the pages in it
 * (struct page *), which the heap asks for room when it is full.  A
 * script's checkpoint starts what it left ready in its own page only and
 * sets owed, as the script may have left work in the others too: the agent's
 * thread clears it and has page_checkpoint start each page's as that page's
 * own work, which ends with that page and not with the script's.  leaving is
 * set while a page that leaves the agent for good fires its unload: a
 * synchronous request of any of the pages, which its listeners reach, fails
 * at once.
 */
struct page_heap {
	struct vm_heap *heap;
	struct wb_vector pages;
	int owed;
	int leaving;
	/* The collections the heap runs for the memory of its pictures, for every page in it. */
	struct bind_canvas_reclaim canvas_reclaim;
};

/* How a composition in an editing host ends (page_editing_end): by the input method itself, by the page (which the input method hears of), or without events. */
#define PAGE_EDITING_OVER	0
#define PAGE_EDITING_END	1
#define PAGE_EDITING_DROP	2

/*
 * What an input method composes in an editing host (editing.c): the host, set
 * while composing is (the page was told compositionstart and is owed the
 * end), the text last told and its cursor, from cursor_begin to cursor, in
 * units; caret says the input method's cursor shows at cursor (it does not
 * with a chosen part, and an input method may hide it).
 */
struct page_editing {
	struct dom_element *host;
	int composing;
	struct wb_units composed;
	size_t cursor_begin;
	size_t cursor;
	int caret;
	int bare;
};

/* What came under a mouse that does not move, for over.c. */
struct page_over {
	/* When the page is told what is under the mouse now (wb_os_monotonic_ns; 0: nothing waits). */
	uint64_t due;
	/* The page's count of layouts (layout_serial) at the last look. */
	uint32_t layout;
	/* Whether the last crossing of the mouse asked for a layout that is not made yet: that one is not looked at. */
	int own;
	/* The page's page_generation when it was told: a change after it makes that layout the page's own too. */
	uint32_t generation;
	/* The page's scroll and the time of the inner scroller's mark at the last round. */
	double scroll_y;
	double shown_due;
};

/*
 * The drag of a selection by the main button or a tap (selecting.c): one
 * from a press that could select until its release, or until the pointer
 * leaves the view.  node is the node pressed, a root of the heap (NULL: no
 * drag), whose document the drag stays in.  A press inside the selection is
 * pending until the pointer moves from it (a new selection begins there) or
 * is let go.  The press's place is kept in the view and in the document, and
 * the place in the document last dragged to.  The pointer's last place in the
 * view (outside it when it is there) and the document's x less the view's are
 * kept, and scroll_due is when a drag held at an edge scrolls on (the page's
 * time; 0: it does not).  A press on a PDF viewer's pages (pdf) selects in the
 * viewer's own text; it is pending until the pointer moves from it.
 */
struct page_selecting {
	struct dom_node *node;
	int pending;
	int press_client_x;
	int press_client_y;
	int press_x;
	int press_y;
	int last_x;
	int last_y;
	int client_x;
	int client_y;
	int shift_x;
	double scroll_due;
	int pdf;
};

/*
 * A drag of this page's own over the pages of its view (drag.c): whether one
 * is under way; the editing host its selection was taken from (NULL: not from
 * an editing host of this page); the node dragstart and dragend are fired at
 * (NULL: the drag is not of this page, one of a frame of another agent); the
 * data its events give (NULL: it fires none); the operations the source
 * allows (BROWSER_DRAG_* together); a number that changes with each session
 * and is never cleared; and the place of the pointer the drag saw last, in
 * struct page_pointer's units; whether the selection dragged is kept by the
 * prelude of the node's window (BIND_SELECT_DRAG_KEEP); the element the
 * pointer is over (NULL: none); and the operation the last move over the page
 * answered.  A drag from outside (outside) has no source node, and moved says
 * it has moved over the page; its files are read at its drop (file.c).
 * source, node, store and target are roots of the heap.
 */
struct page_drag {
	int active;
	struct dom_element *source;
	struct dom_node *node;
	struct vm_cell *store;
	unsigned allowed;
	uint32_t generation;
	int x;
	int y;
	int client_x;
	int client_y;
	unsigned modifiers;
	int kept;
	struct dom_node *target;
	unsigned action;
	int outside;
	int moved;
	/* Of a drag from outside: "Files" shows, the last dragover was canceled, the files dropped being read (NULL: none), and whether the drop waits for them. */
	int has_files;
	int claimed;
	struct page_file_job *job;
	int waiting;
};

/* What a drag in a text control takes at a time. */
enum page_text_unit {
	PAGE_TEXT_CHARACTER,
	PAGE_TEXT_WORD,
	PAGE_TEXT_LINE
};

/*
 * The drag of a selection in a text control by the main button or a tap
 * (form.c), from the press until its release, or until the pointer leaves
 * the view.  element is the control, a root of the heap (NULL: no drag);
 * unit is what the drag takes at a time, start and end what the press took
 * (it stays selected while the drag turns around it), selected whether what
 * the drag last selected was not empty (which its release tells), x and y
 * the pointer's last place in the document and client_x and client_y in the
 * viewport (a release there did not move, whatever the page scrolled),
 * caret and anchor the selection the drag last left (another one is a
 * script's, which ends the drag), and due when a drag held outside the
 * control goes on (the page's time; 0: it does not).
 */
struct page_text_drag {
	struct dom_element *element;
	enum page_text_unit unit;
	size_t start;
	size_t end;
	int selected;
	int x;
	int y;
	int client_x;
	int client_y;
	size_t caret;
	size_t anchor;
	double due;
};

/* How often a drag held outside its text control goes on (milliseconds). */
#define PAGE_TEXT_SCROLL_MS	50.0

/*
 * The boxes the collector's walk of a layout holds a place for: one for each box on its way down that has both a child and
 * a next box.  A tree that needs more is walked on by a call for each such box past these (page_trace_boxes).
 */
#define PAGE_TRACE_DEPTH	8224

/* The most rows a select's picker keeps, and the most it shows at once. */
#define PAGE_PICKER_ROWS_MAX	10000
#define PAGE_PICKER_SHOWN_MAX	20
/* The most rows a picker draws: a list between rows shows a part of one more. */
#define PAGE_PICKER_VIEW_MAX	(PAGE_PICKER_SHOWN_MAX + 1)

/* What a picker is open for. */
#define PAGE_PICKER_SELECT	1
#define PAGE_PICKER_CALENDAR	2
#define PAGE_PICKER_SUGGEST	3

/* The most rows a list of suggestions keeps and shows, and the most units of a value or a label it draws. */
#define PAGE_SUGGEST_ROWS_MAX	512
#define PAGE_SUGGEST_SHOWN_MAX	10
#define PAGE_SUGGEST_TEXT_MAX	1024

/* What a calendar shows: the days of a month, the months of a year, some years, or a time alone. */
#define PAGE_CALENDAR_DAYS	0
#define PAGE_CALENDAR_MONTHS	1
#define PAGE_CALENDAR_YEARS	2
#define PAGE_CALENDAR_TIMES	3

/* The parts of a calendar the keys and the pointer go to; the time columns are HOUR to MERIDIEM. */
#define PAGE_CALENDAR_NOTHING	0
#define PAGE_CALENDAR_GRID	1	/* a day, a month or a year */
#define PAGE_CALENDAR_HOUR	2
#define PAGE_CALENDAR_MINUTE	3
#define PAGE_CALENDAR_SECOND	4
#define PAGE_CALENDAR_MERIDIEM	5
#define PAGE_CALENDAR_CLEAR	6
#define PAGE_CALENDAR_TODAY	7
#define PAGE_CALENDAR_HEADING	8
#define PAGE_CALENDAR_PREVIOUS	9
#define PAGE_CALENDAR_NEXT	10

/* The days of a month's grid (six weeks), and the most cells a calendar draws. */
#define PAGE_CALENDAR_GRID_DAYS	42
#define PAGE_CALENDAR_CELLS	100

/* What a press on a cell of a calendar does: its part, the number in the grid, and the way of a time column's button (-1 or 1, 0 elsewhere). */
struct page_calendar_hit {
	int part;
	int index;
	int direction;
};

/*
 * One row of a list of suggestions: copies of an option's value and label (the
 * label is empty when it says nothing more than the value), the colour its
 * swatch shows (a color input's), and whether it is the row that opens a date
 * input's calendar instead.
 */
struct page_suggest_row {
	struct wb_units value;
	struct wb_units label;
	uint32_t swatch;
	int has_swatch;
	int other;
	layout_unit value_width;	/* measured when the list is placed */
	layout_unit label_width;
};

/* The list of suggestions of an input's datalist (page/suggest.c), which an open picker of that kind points to. */
struct page_suggest {
	struct page_suggest_row *rows;
	size_t count;
	size_t room;
	long active;		/* the highlighted row; -1: none */
};

/*
 * The calendar of a date or time input (page/calendar.c), which an open picker
 * of that kind points to.  Dates are counted in days from January 1, 1970.
 */
struct page_calendar {
	int view;				/* PAGE_CALENDAR_DAYS and so on */
	int type;				/* the input's (enum dom_input_type) */
	unsigned long language;			/* dom_datetime_language's number */
	int week_start;				/* 0 Sunday, 1 Monday (always for a week input) */
	long year;				/* the month shown (in the lists, where the keys are) */
	long month;
	double day;				/* the highlighted day; a week's Monday, a month input's first */
	int has_day;				/* a day is highlighted */
	long time;				/* the highlighted time of the day, in ms */
	double today;
	long now;				/* the time of the day now, in whole minutes, as ms */

	/* The grid's first day and which of its days can be chosen, made for a month and a document generation. */
	double first;
	unsigned char choosable[PAGE_CALENDAR_GRID_DAYS];
	int filled;
	long filled_year;
	long filled_month;
	uint32_t filled_generation;

	/* The value the input had when this opened, and whether a value was written since. */
	struct wb_units opened;
	int moved;

	int part;				/* the part the keys are in */
	struct page_calendar_hit press;		/* a press that has not been released (part NOTHING: none) */
	struct page_calendar_hit hover;
	double touch_x;				/* where a finger went down, in the page's pixels */
	double touch_y;
	double wheel_at;			/* the page's time of the last turn of the wheel */

	/* The cells the last page_paint made, from the picker's corner, and what a press on each does. */
	struct paint_calendar_cell cells[PAGE_CALENDAR_CELLS];
	struct page_calendar_hit hits[PAGE_CALENDAR_CELLS];
	size_t count;
	struct text_font font;
};

/*
 * One row of an open picker: an option or an optgroup's label.  element is not
 * a root: it is read only while the document has not changed since the rows
 * were made (page/picker.c checks, and makes them again otherwise).
 */
struct page_picker_row {
	struct dom_element *element;
	int group;		/* an optgroup's label */
	int nested;		/* an option in an optgroup */
	int choosable;		/* an option a person can choose */
	int disabled;		/* an option that is shown greyed */
};

/*
 * The picker of a select shown as a menu list, or of a date or time input
 * (page/picker.c): the select it
 * is open for (NULL: closed), its rows, the row shown highlighted, and the one
 * the keys chose (a close that is not an acceptance keeps it); where the last
 * page_paint placed it, in the page's document in layout units, and the rows
 * it shows, which the painting draws.
 *
 * A list scrolls by the pixel under a finger, so it may rest between rows:
 * first is then the row that shows in part at the top and offset how much of
 * it is above the list.  offset is 0 when first is the last it can be.
 */
struct page_picker {
	struct dom_element *owner;		/* traced; NULL: closed */
	int kind;				/* PAGE_PICKER_SELECT, PAGE_PICKER_CALENDAR or PAGE_PICKER_SUGGEST */
	struct page_calendar *calendar;		/* a calendar picker's state */
	struct page_suggest *suggest;		/* a list of suggestions */
	struct dom_element *highlight;		/* traced; NULL: no row can be */
	struct dom_element *pending;		/* traced; the keys' choice (the hover does not change it) */

	/* The rows, and the document and its generation they were made from. */
	struct page_picker_row *rows;
	size_t row_count;
	size_t row_room;
	const struct dom_document *rows_document;
	uint32_t rows_generation;
	int rows_made;
	int widest_known;			/* whether widest is measured (for widest_size) */
	float widest_size;
	layout_unit widest;

	int press_held;				/* the main button's press that opened it is still down */
	double wheel_rest;			/* the wheel's distance not yet a whole row, in pixels */
	double gesture_rest;			/* a finger's distance not yet a whole layout unit, in pixels */

	/* Where the last page_paint put it (placed: it did). */
	int placed;
	struct layout_rect anchor;		/* the select's border box */
	int viewport_width;			/* the page's viewport when placed (another size closes it) */
	int viewport_height;
	layout_unit x, y, width, height;	/* the picker's border box */
	layout_unit row, border, thumb;		/* thumb: the scroll thumb's width, 0 when every row shows */
	long first, shown, total;		/* the first row shown, how many whole rows fit, all rows */
	layout_unit offset;			/* how much of the first row is above the list: 0 or more, less than a row */
	uint32_t pin;
	int rtl;
	struct text_font plain;			/* the select's font, and the optgroup labels' bold one */
	struct text_font bold;
	float zoom;

	/* The rows shown, and the text of each. */
	struct paint_picker_row view[PAGE_PICKER_VIEW_MAX];
	struct layout_shown view_text[PAGE_PICKER_VIEW_MAX];
	long view_count;
};

/* The most units of a validation message a bubble keeps, and the most lines it shows. */
#define PAGE_BUBBLE_UNITS	512
#define PAGE_BUBBLE_LINES	8

/*
 * The bubble that tells why a form's control is invalid (page/bubble.c): the
 * control it is open on (NULL: none), its message, the state of the control
 * when it opened, when it closes, and where the last page_paint placed it in
 * layout units of the page's document.
 */
struct page_bubble {
	struct dom_element *owner;		/* traced; NULL: closed */
	struct wb_units text;			/* the message */
	struct wb_units value;			/* the control's value when it opened */
	int checked;
	const struct dom_element *chosen;	/* a select's chosen option, only compared */
	double opened;				/* the page's time */
	double due;				/* the page's time it closes at (0: none) */

	/* Where the last page_paint put it (placed: it did). */
	int placed;
	layout_unit anchor_x, anchor_y;		/* the control in the view */
	layout_unit x, y, width, height;	/* the card */
	layout_unit row, pad, icon, gap;
	layout_unit arrow, arrow_x;
	int above;				/* the card is above the control */
	float zoom;
	uint32_t pin;
	struct text_font font;
	struct layout_text_line lines[PAGE_BUBBLE_LINES];
	long line_count;
};

/* The program's file chooser: ask hands it a request, writing its number into *id before the program hears of it; cancel says that one is over. */
struct page_file_calls {
	int (*ask)(void *context, struct browser_file_request *request, uint64_t *id);
	void (*cancel)(void *context, uint64_t id);
};

/* The reading of the files of an answer or a drop (file.c). */
struct page_file_job;

/*
 * The request for files of a page: the input that asked (rooted; NULL:
 * none), its number, whether a folder was asked for, whether the answer came
 * and the reading of its paths (NULL: none).
 */
struct page_files {
	const struct page_file_calls *calls;
	void *context;
	struct dom_element *element;
	uint64_t id;
	int folder;
	int answered;
	struct page_file_job *job;
};

/* What a document's Cross-Origin-Opener-Policy says (frame-policy.c). */
enum page_opener_policy {
	PAGE_OPENER_NONE,
	PAGE_OPENER_SAME_ORIGIN,
	PAGE_OPENER_SAME_ORIGIN_ALLOW_POPUPS,
	PAGE_OPENER_NOOPENER_ALLOW_POPUPS
};

/* What the window registry is told of a page's document: its policy, its origin's text (empty: one of its own), whether a redirect led to it and a response on the way had a policy, and whether it is about:blank. */
struct page_opener {
	enum page_opener_policy policy;
	char origin[BIND_ORIGIN_TEXT_MAX];
	int redirected;
	int hop_policy;
	int blank;
	/* A redirect on the way went to another origin (pageswap tells the page left nothing of where it goes). */
	int cross_redirected;
};

/* How the load that makes a document was started, which says whether its fragment directive may scroll. */
struct page_text_arrival {
	char initiator[BIND_ORIGIN_TEXT_MAX];	/* the origin of the document that started it */
	int has_initiator;
	int user;				/* a user's activation, or the program, stands behind it */
	int program;				/* the program's own (its address field, a bookmark) */
	int history;				/* a traversal or a reload */
	int alone;				/* no other window can reach this one */
};

/*
 * The element a layout of the page is to leave where it is in the viewport (scroll anchoring): one is found in the layout
 * that stands before the page is laid out, and the scroll is moved by as much as the new one moved it.
 */
struct page_anchor {
	const struct dom_node *node;	/* the element held in place (NULL: none) */
	layout_unit top;		/* its first box's y in the layout it was found in */
	uint64_t path;			/* what of its style and its ancestors' says a move is the page's own */
};

/*
 * The names the boxes of a layout give their scroll timelines, and the
 * elements whose timeline-scope holds names (timeline.c).  Its elements are
 * only to be read while the layout it was gathered of stands: serial is that
 * layout's (0: to be gathered again).
 */
struct page_timeline_table {
	struct wb_vector definers;
	struct wb_vector scopes;
	uint32_t serial;
};

struct page {
	struct vm_heap *heap;
	struct dom_document *document;
	struct vm_realm *realm;
	struct bind_window *window;
	/* The heap the page shares with other pages of its agent (NULL: the heap is the page's own), and its realm as a cell the page keeps alive there (NULL in its own). */
	struct page_heap *shared;
	struct vm_cell *realm_cell;
	/* Every window of the page's documents and of its frames' that is not freed yet (bind_host.windows). */
	struct bind_window *windows;
	/* The viewers of the page's PDF documents and of its frames' (pdf/pdf-view.h). */
	struct page_pdf *pdfs;
	/* How many times a viewer wanted the display list painted again (page_pdf_frame), and the count when it was last made. */
	uint32_t pdf_generation;
	uint32_t painted_pdf;
	/* Borrowed while page_load_html owns the live parser; NULL afterward. */
	struct html_parser *parser;
	/* The parser is reading text now (a feed or its end is under way), not waiting between feeds for what it is to read next. */
	int parse_running;
	/* The bytes of the document being parsed in pieces (page_load_start), how many of them were fed to the parser, and the encoding they are read in. */
	struct wb_buffer parse_source;
	size_t parse_fed;
	/* The parse was aborted (the window's stop): the rest of the input is thrown away and the end of the parse does not run. */
	int parse_aborted;
	int parse_encoding;
	struct css_engine *css;
	/* The transitions of the elements' transforms that run, which the engine is told of whenever it is made (kept for as long as the document). */
	struct css_motions *motions;
	/* The search in the page browser_view_find asked for (find.c; NULL when there is none). */
	struct page_find *find;
	/* The names the layout gives the scroll timelines of the page's own animations. */
	struct page_timeline_table timelines;
	/* The engine css took the place of, kept until a layout is made of css, for what the styles changed from (NULL for none). */
	struct css_engine *retired_css;
	struct text_system text;
	int text_open;
	struct layout_tree layout;
	int laid_out;
	struct layout_tree previous_layout;
	int previous_laid_out;
	/*
	 * The query containers of the last layout (struct css_container_size), ordered
	 * by the element's address.  It is filled after each tree the layout
	 * builds, stands until the next one, and is emptied when a layout fails or
	 * the page goes.
	 */
	struct wb_vector containers;
	struct paint_list paint;
	int painted;
	/* Whether the display list is kept when a scroll only moves the boxes that stay with the viewport (a view with a window asks: page_set_paint_follow). */
	int paint_follow;
	/*
	 * What the list painted last stands for: why the drawing may not move its items (paint_list.pin_flags, pins_apart, and
	 * an allocation that failed), the scroll its boxes were placed for, and their pins then (struct layout_pin, kept only
	 * when paint_follow).
	 */
	unsigned painted_pin_flags;
	int painted_apart;
	layout_unit painted_scroll_x;
	layout_unit painted_scroll_y;
	struct wb_vector painted_pins;
	/* The number of the display list painted last, which no other list of any page has (a view of its own threads takes each into a scene). */
	uint64_t paint_generation;
	/* Whether the display list painted last was taken into a scene (the page's list is empty until it paints again). */
	int paint_taken;
	/* Whether the documents of frames painted into the list taken into a scene changed since, and nothing else: the scene stands but for them (page_paint_reframe). */
	int paint_frames_stale;
	/* The boxes of the page's layout that changed since that list was made, and nothing else: the scene stands but for their maps and the runs around them (page_paint_reframe; none: paint_moved_count 0). */
	struct page_paint_moved paint_moved[PAGE_MOVED_MAX];
	size_t paint_moved_count;
	/* Whether the last layout was the previous one again (the gate let it stand), so the display list made of it is still its own. */
	int layout_gated;
	/* Set while a gated layout is being verified (the display lists of the verify ask the geometry of the tree that stood; no layout may start then). */
	int gate_verifying;
	/* How many display lists of this page are being built now (their iframes ask the geometry of the tree that stands; no layout may start then). */
	int painting;
	/* Set while the prelude is told the animations and transitions of the layout just made (its boxes are being walked; no layout may start then). */
	int animations_syncing;
	/* Set by the walk for those events when no box had an animation or a transition (boxes that take new painted values keep it so). */
	int motions_none;
	/* Set when a restyle made an element's first transition record, which its box may not tell of: the next walk combines the boxes' bits again. */
	int motions_walk_whole;
	/* Whether the walk told the prelude all of the tree that stands and no style changed since but by an animation's step, and the document's shape_generation and the motions' revision it was made at. */
	int motions_told;
	uint32_t motions_told_generation;
	uint32_t motions_told_revision;
	/* The motions' count of the transitions they cancelled (css_motions_cancels) at the last walk for those events. */
	uint32_t motions_cancels;
	/* Set while a layout runs (one asked for meanwhile is not started, and what would run a script waits for page_set_time). */
	int laying_out;
	/* Set by a layout that found every sheet and web font in: page_set_time resolves document.fonts.ready. */
	int fonts_ready_due;
	/* Set by a layout of a frame's document whose fonts.ready is not resolved: page_set_time looks at the frames' documents. */
	int frame_fonts_due;
	/* Set by a frame paint on the style thread when a frame painted contentful items and awaits recording on the script thread. */
	int frame_paint_due;
	/* Set when a display list was built while the document was hidden, so visibility changes can check it once. */
	int paint_skipped_hidden;
	/* Set when a contentful same-agent child frame was painted while hidden, so visibility changes can promote it. */
	int frame_paint_skipped_hidden;
	/* Set when a painted same-agent child frame had no content yet and awaits live pixel arrival. */
	int frame_paint_unrecorded;
	/* Live pixel generations last checked against unrecorded same-agent child frame slots. */
	uint64_t frame_paint_images;
	uint64_t frame_paint_canvas;
	uint64_t frame_paint_media;
	/* Image generations captured when top-level first-contentful-paint was recorded. */
	uint64_t fcp_images_generation;
	uint64_t fcp_images_pixels_generation;
	/* Memo of the last display list verified to have no visible contentful items for the main document. */
	int paint_timing_checked;
	int paint_timing_no_candidate;
	uint64_t paint_timing_generation;
	uint64_t paint_timing_canvas;
	uint64_t paint_timing_images;
	uint64_t paint_timing_media;
	layout_unit paint_timing_scroll_x;
	layout_unit paint_timing_scroll_y;
	layout_unit paint_timing_width;
	layout_unit paint_timing_height;
	/* How many works of this page are lent now (the caller of the outermost lend starts the fetches its works met). */
	int lending;
	/* Whether its animation frames wait for the presents of a drawing thread (frames_presented), and how many came. */
	int frames_presented;
	uint64_t frames;
	char *base;
	/*
	 * The bytes of the response a document made around a picture or a media was given, and the location they are of
	 * (its element asks for it): the element takes them once, in place of a fetch.  The page owns both; only the page's
	 * thread reads them.  Empty and NULL when there is none.  media_document is set for a document made around a sound
	 * or a video, whose bytes only a media element takes.
	 */
	struct wb_buffer given;
	char *given_location;
	int media_document;
	/* The document's origin, fixed when it is loaded (a script changing its URL does not change it); its headers' sandbox without allow-same-origin gives it an opaque one. */
	struct bind_origin origin;
	/* What the window registry is told of the document, fixed when its load starts (view.c). */
	struct page_opener opener;
	/* What followed ":~:" in the URL the document was loaded at (which base no longer has; NULL: none), and how that load was started. */
	char *text_directive;
	struct page_text_arrival text_arrival;
	/* The document's base URL page_document_base found (NULL: none yet), the location (base) and the document's base generation it was found for. */
	char *base_url;
	char *base_url_location;
	unsigned long base_url_generation;
	/*
	 * The base URLs the document had, oldest first (page_base_mark; neighbours differ), each from the url_epoch it was first
	 * seen at: an element's URLs are resolved against the one of the epoch its source was set in.  The document they were
	 * kept for, and the url_epoch the last one was noted at (valid: none is noted for another document).
	 */
	struct wb_vector base_marks;
	struct wb_vector frame_base_marks;
	const struct dom_document *base_marks_document;
	unsigned long base_marks_epoch;
	int base_marks_valid;
	double now;

	/* What the clock read when a view made the page: the time its load had taken by then, which a settle's budget begins after. */
	double made_now;
	/* The page's time page_layout_run last brought the running transitions and animations to. */
	double motions_now;
	/* The time of the last frame's update of the animations (page_animation_tick): the clock the transitions and animations run by. */
	double motion_time;
	/* The document generation at which the transition generation was last advanced. */
	uint32_t motions_generation;
	/*
	 * Whether the only document changes since the last clean layout were CSS
	 * animation control operations, and the page_generation() right after the
	 * latest such control.
	 */
	int motions_control_clean;
	uint32_t motions_control_generation;
	/*
	 * The update of the last step the animations that only turn took, while it is measured (turn_measured): what its styles, layout
	 * and painting took so far in microseconds, and whether the step is alone in it, as far as the document's generation and the
	 * scroll it is made for tell (page_turn_measure_check).
	 */
	int turn_measured;
	int turn_alone;
	uint32_t turn_generation;
	double turn_scroll_x;
	double turn_scroll_y;
	int64_t turn_cost_us;
	/*
	 * When the document's bytes were in hand for the page to read (a
	 * document read at once, as the loader's response is for a fetched
	 * one), when it finished parsing, when DOMContentLoaded was
	 * dispatched and when the window's load was, as wb_stats_now_us tells
	 * (0 until each happened).  The view reads them for its navigation's
	 * marks.
	 */
	int64_t fetched_us;
	int64_t parse_end_us;
	int64_t dcl_us;
	int64_t load_us;
	uint32_t styled_generation;
	uint32_t laid_out_generation;
	/* The sum of the generations of the documents in the iframes when the page was laid out, and how many iframe elements there were. */
	uint64_t laid_out_frames;
	size_t laid_out_iframes;
	/* Only successful same-origin child navigations observed by this page. */
	struct wb_vector visited_urls;
	uint32_t visits_generation;
	uint32_t styled_visits;
	uint32_t laid_out_visits;
	struct wb_vector images;
	/* The images by location and CORS mode: open addressing over a power of two slots, at most half used (NULL: none, the table is searched in turn). */
	struct page_image **images_index;
	size_t images_index_capacity;
	/* The images by the address of their bitmap, in as many slots (NULL with the index). */
	struct page_image **images_bitmaps;
	/* The number of the page's display list being made or last made: a vector picture's drawing asked for in it or since is not drawn again at another size. */
	uint32_t images_variant_clock;
	/* The inline svg pictures in the table, how many the last sweep kept (page_images_sweep), and the number of the page's layout under way (a picture looked up in it stays). */
	size_t images_svg_count;
	size_t images_svg_kept;
	uint32_t images_epoch;
	/* How many images of the table have a body that came and waits to be decoded (images.c). */
	size_t images_arrived;
	/* How many images of the table have their bytes on the decode threads (images.c). */
	size_t images_decoding;
	/* How many of those are not decoded yet (queued or being decoded), and how many are decoded and not taken in yet, read and written under the decode threads' lock (images.c). */
	size_t images_running;
	size_t images_done;
	/* How many images of the table have more than one frame, and how many of their frames are with the decode threads (images.c). */
	size_t images_moving;
	size_t images_frames_running;
	/* The index of the image the frames are asked for first: the one the limit left out last (images.c). */
	size_t images_motion_turn;
	/*
	 * The tiers of the images (images.c): the number of the display list the images were last found in, the scroll and the
	 * direction (1: down) the tiers were last made for, whether they are to be made again, whether bodies may be held undecoded
	 * (the window's view sets it; the other pages decode every picture), whether a picture decoded in place changed its size and
	 * the layout is to follow, how many bodies are held undecoded,
	 * and how many near pictures' jobs are queued or running and the pixels they will have (the page's thread alone counts them).
	 */
	uint32_t images_note;
	double images_tier_scroll;
	int images_scroll_down;
	int images_tiers_dirty;
	int images_defer;
	int images_late;
	size_t images_held;
	size_t images_near_running;
	size_t images_near_bytes;
	/* How many pictures are being fetched (images.c). */
	size_t images_fetching;
	/* When (wb_stats_now_us; 0: not since a fetch was sent) and at which scroll the places of the pictures no display list has yet were last looked at. */
	int64_t images_places_us;
	double images_places_scroll;
	/* How many pictures got their pixels in a bitmap the layout had the size of (images.c), and the count when the display list was last made. */
	uint32_t images_pixels_generation;
	uint32_t painted_images_pixels;
	/*
	 * Set when pictures the display list may have been made into a scene with let their pixels go (images.c): only a list
	 * painted whole again gives a scene that does not hold them.  page_paint clears it.
	 */
	int paint_pixels_dropped;
	/*
	 * Whether the display list being made is the page's own (its inline svg pictures far from the viewport wait to be
	 * drawn), whether some picture waits, and the scroll the waiting ones were last looked at for.
	 */
	int images_svg_list;
	int images_svg_waiting;
	double images_svg_scroll;
	/* The number of the display list the waiting inline svg drawings were last found in. */
	uint32_t images_svg_note;
	/* The <img> elements (heap roots) whose load or error event is still to be fired (struct page_image_watch *). */
	struct wb_vector image_watches;
	/* The pictures composed for -webkit-cross-fade() values (struct images_cross_fade *, images.c). */
	struct wb_vector cross_fades;
	/* The locations and CORS modes (struct images_deferred, images.c) of the http, https and object URL images a work lent to the style thread met new, fetched by the page's thread when the work came back. */
	struct wb_vector images_deferred;
	/*
	 * The document's <img>, <object> and <iframe> elements in tree order (struct dom_element *) as the last layout
	 * found them, and what they were loaded against then: the document's loader_generation and base_generation.
	 * While the two stay, no such element went in or out and none resolves its source anew, and
	 * the layout goes through the list in place of the tree (images_list_valid: it may be used).
	 */
	struct wb_vector images_list;
	uint32_t images_list_loaders;
	unsigned long images_list_base_generation;
	int images_list_valid;
	/*
	 * What the document's media queries were tested against when its elements were last loaded (the viewport, the
	 * scale, the screen, the color scheme): while it stays, a watched <img> chooses the picture it chose then.
	 */
	struct css_media_env images_list_env;
	/*
	 * The SVG documents the <use> elements of the page's document name by URL (struct page_svg_resource *): the href's
	 * text before the fragment, the base it was resolved against (the document's url_epoch) and the image of the
	 * table that holds the document (images.c).
	 */
	struct wb_vector svg_resources;
	/* Whether an <img> chose its picture by the window's size (a srcset with widths, a <picture>): a change of the viewport makes the choices anew. */
	int images_responsive;
	/* The count of <img> elements with loading=lazy that wait to come near the viewport, as the last load pass found it. */
	size_t images_lazy_pending;
	/* The viewport's size in CSS pixels and the scale the last publication of it had (images_responsive images choose again when they change). */
	double images_view_width;
	double images_view_height;
	double images_view_scale;
	struct net_loader *loader;
	/* The requests of links with the download attribute whose heads have not come (page/download.c). */
	struct page_download *downloading;
	/* Where the requests kept alive go when this page or a window of it goes (NULL: they are cancelled with it). */
	struct script_left *left;
	/* Wakes the page's thread when a thread of its own work (a decode) is done with something for it (NULL: the loader's own client is rung), with its context. */
	void (*wake)(void *context);
	void *wake_context;
	/* The request for the icon the page's document names (NULL: none on its way). */
	struct net_request *icon_request;
	/* The embedder's threads for the iframes (NULL: they run on the page's thread), with their context. */
	const struct page_frame_calls *frame_calls;
	void *frame_calls_context;
	/* The count of frames, shared with the page that embeds this one. */
	struct bind_frame_tally *frame_tally;
	struct browser_instance *instance;
	struct wb_vector *session_areas;
	uint32_t images_generation;
	uint32_t laid_out_images;
	/* How many times an element with content-visibility auto was judged otherwise, the count the layout was made with, and how many such elements the layout has. */
	uint32_t auto_generation;
	uint32_t laid_out_auto;
	size_t auto_count;
	/* The images that came that any box may show (not only the boxes of the <img> elements watched for them, which are marked), and the count the layout was made with. */
	uint32_t images_whole_generation;
	uint32_t laid_out_images_whole;
	/* The document's svg_reference_generation the inline svg elements were last marked at (page_svg_references_mark). */
	uint32_t svg_reference_seen;
	/* How many times a picture an inline svg may draw, or an SVG document it may name, came (images.c). */
	uint32_t svg_pictures_generation;
	struct wb_vector sheets;
	struct wb_vector link_events;
	struct wb_vector sheet_violations;
	/* The elements whose coming the document's rendering waits for. */
	struct page_render_block render_block;
	uint32_t sheets_generation;
	/* A sheet of a frame's link came or failed (the frames are laid out again, the page's own styling stays). */
	uint32_t frame_sheets_generation;
	/* The last state of live iframe windows and sheet generations scanned for pending iframe link events. */
	uint64_t frame_links_stamp;
	int frame_links_scanned;
	/* The number the last external sheet of the table was given (a frame's cascade names the sheets it waits for by theirs). */
	uint32_t sheet_numbers;
	/* page_sheets_fetch_deferred is walking the table (it does not walk it inside itself). */
	int sheets_reading;
	uint32_t styled_sheets;
	/* How many times the sheets were gathered, and the count the layout was made with (a gathering outside a layout makes it stale). */
	uint32_t gathered;
	uint32_t laid_out_gathered;
	/* The shadow trees whose sheets page->css has, and whether it is not known to have just those (it is then made again for a change of them). */
	struct bind_style_trees style_trees;
	int style_trees_stale;
	/* What the cache of style and layout did for this page (page_cache_report). */
	struct page_cache_counts cache;
	/*
	 * Why the frame layout about to be made is made (PAGE_FRAME_WHY_ bits), set by its caller and told with it on the
	 * lines of BROWSER_WATCH, which clear it.
	 */
	unsigned frame_why;
	/* What the last complete layout was made with: the next one takes content from it only when these are all the same (page_layout_previous). */
	const struct css_engine *reuse_engine;
	uint32_t reuse_gathered;
	uint32_t reuse_images_whole;
	uint32_t reuse_fonts;
	/* Whole-tree font generation of the last complete layout that reuse may take boxes from. */
	uint32_t reuse_fonts_whole;
	uint32_t reuse_visits;
	uint32_t reuse_transition;
	uint32_t reuse_transition_frame;
	int reuse_valid;
	/* Whether the styles of the whole document were made current for the layout being made (page_restyle_work): only then may it take boxes of the previous one. */
	int restyled;
	/* Whether an element with a transition or an animation was given another style since the last layout, which tells its events: no size is answered without one then (page_style_timed). */
	int timed_changes;
	/* The element whose change of style page_style_restyling was told of last (only its address is compared). */
	const struct dom_element *restyling_last;
	struct wb_vector scripts;
	/* The page's own module scripts and their retained URL graph, and those of its in-process frames (struct page_modules *). */
	struct page_modules modules;
	struct wb_vector frame_modules;
	struct wb_vector fetches;
	/* The WebSockets of its scripts that are not over (socket.c). */
	struct wb_vector sockets;
	/* The parser-blocking scripts the view fetched before the document was parsed (struct page_prefetched *). */
	struct wb_vector prefetched;
	/* The locations of the CORS scripts the view is still fetching for the parse, which have no entry there yet (char *). */
	struct wb_vector prefetch_coming;
	/* Whether the parse of the document ended, after which no sheet fetched ahead has its parse begun on the parse thread (page_sheet_jobs_end). */
	int sheet_jobs_ended;
	/* Whether the window's load was fired or the document's parse given up, after which no script fetched ahead is prepared on a parse thread (page_script_jobs_end). */
	int script_jobs_ended;
	/* Pending child responses own temporary native roots until task completion. */
	struct wb_vector frame_loads;
	/* The child loads being activated, innermost first: each is out of frame_loads while its scripts run. */
	struct frame_load *frame_activating;
	/* The URLs of the documents of another agent that embed this page's document, fragments excluded, nearest first, each ended by LF (empty for a top-level page). */
	struct wb_buffer embedder_urls;
	/* The origins of the documents of another agent that embed this page's document, nearest first, each ended by LF (empty for a top-level page). */
	struct wb_buffer embedder_origins;
	/* The site for cookies page_cookie_send last gave (a copy of the top-level origin, or "null"). */
	struct wb_buffer cookie_site;
	/* The page's watch of the cookies (cookieStore's change events), the jar it is on, and how many windows watch. */
	struct net_cookie_watch *cookie_watch;
	struct net_cookie_jar *cookie_watch_jar;
	unsigned cookie_watchers;
	/* The painted documents of the page's iframes, the last ones made (struct frame_cache_entry *, each allocated on its own). */
	struct wb_vector frame_cache;
	/* Non-zero while an entry of frame_cache, or a tree for one, is held on a stack (page_frames_prune lets none go, page_images_sweep no picture). */
	unsigned frame_cache_busy;
	/* The paint_generation page_frames_prune last let go of the frames no painting since asked for. */
	uint64_t frames_pruned;
	/*
	 * The iframe elements of the page's own document and how deep each is (struct frame_element), found by walking it when
	 * its embed_generation was frame_elements_generation: kept for as long as that stays (no subtree with an iframe went
	 * in or out, which is the only way one comes, goes or moves), so that asking whether the frames changed does not
	 * walk the whole tree each time.
	 */
	struct wb_vector frame_elements;
	/* Nodes (struct dom_node *) whose scroll a frame's layout held, until the page's thread notes them once no lend is out (page_frame_scrolls_note). */
	struct wb_vector scroll_settled;
	uint32_t frame_elements_generation;
	int frame_elements_valid;
	/* Defer nested child-response checkpoints while the outer snapshot drains. */
	int frames_running;
	/* The frames the parse and the document's end started load after the timers next run, not in the parse's task nor in that of DOMContentLoaded. */
	int frames_held;
	/* When a settle stops waiting for work under way, on the monotonic clock (0: its own bound alone counts). */
	uint64_t settle_deadline_ns;
	/* The window's load event waits for the frames the document embeds (those of other agents too: how many have not loaded). */
	int load_pending;
	/* window.stop() after the parse took the window's load away: it never fires (a script-written document brings its own). */
	int load_stopped;
	unsigned remote_loads;
	/* The document came with Cache-Control: no-store (the view keeps no copy of it for Back and Forward). */
	int no_store;
	/* The document is what a POST brought (the view asks for it again only by sending a POST anew). */
	int posted;
	/* The document is a reload of its step's, whose entries it takes (the view does not make steps of their own of them). */
	int history_reloaded;
	/* How the document being loaded at once was reached, for its navigation entry (NULL: "navigate"). */
	const char *navigation_type;
	/* The page is being closed for good (page_close): its synchronous requests fail at once. */
	int closing;
	/* The document's page is showing: set by its pageshow, cleared by its pagehide (HTML's page showing). */
	int showing;
	/* The page's view is not seen (page_set_visible): its documents are hidden, its timers run less often and no frame is drawn. */
	int background;
	/* A view's top-level page, not a frame's or a worker's: its load lifts its site's first refusal of WebGL. */
	int view_top;
	/*
	 * The page is put away for Back and Forward: what its scripts' requests bring is held, held_bytes of it, for when
	 * it is shown again; held_over, when that grew too large, makes it one not to be shown again as it was left.
	 */
	int put_away;
	size_t held_bytes;
	unsigned held_count;
	int held_over;
	/* Why the last load of a location failed over TLS ("" when it did not), for the load callback. */
	char failure_reason[NET_TLS_REASON_MAX];
	/* Defer nested ready-script drains while the outer insertion-order loop runs. */
	int scripts_running;
	/* How many of its external scripts came and are being prepared on a parse thread, to run once they are (page_scripts_prepared). */
	unsigned scripts_preparing;
	/* How many dynamically inserted module scripts wait for their own event-loop task turn (page_set_time). */
	unsigned scripts_queued;
	/* How many external scripts are running (document.write is ignored in them once the parse has ended). */
	int ignore_writes;
	/* A script-created parser of the document was opened while the window's load was being dispatched. */
	int stream_in_load;
	/* The page's own end has run its scripts and gone on to DOMContentLoaded and the window's load. */
	int end_events;
	/* How many script-created parses of the document have ended (one that ends in a listener runs the rest of the end). */
	unsigned stream_ends;
	/* A script opened the document before the page's own end reached DOMContentLoaded: that end runs no more scripts and fires no events (the end of the script-created parse does). */
	int end_dropped;
	struct wb_vector fonts;
	/* Queued faces whose load, failure, drop or expiry awaits selective layout marking. */
	struct wb_vector fonts_changed;
	/* Prefix of fonts_changed currently being processed by an active layout pass. */
	size_t fonts_marking;
	uint32_t fonts_generation;
	/* Advances only when a web font change requires discarding the whole previous layout tree. */
	uint32_t fonts_whole_generation;
	/* How many times a face's text started or stopped hiding (a count), and the count when the display list was last made: only the list is made again. */
	uint32_t fonts_hidden_generation;
	uint32_t painted_fonts_hidden;
	/* The last number given to a document's web fonts. */
	uint32_t font_scopes;
	/* The last number given to a web font a script declared (document.fonts and FontFace). */
	uint32_t fonts_script_id;
	/* The last order number given to a web font that left the page's choice (page_fonts_collect). */
	uint64_t fonts_left_serial;
	/* How many layout passes collected web fonts, and whether a font waits for one to close a slot for it. */
	uint32_t fonts_passes;
	int fonts_slot_waiting;
	uint32_t laid_out_fonts;
	/* Whole-tree font generation installed into the last layout. */
	uint32_t laid_out_fonts_whole;
	/* A web font was read while a script ran and waits for the page's next turn. */
	int fonts_held;
	/* A script asked for a document's set of faces (from then on a face's fetch that begins is noted for it). */
	int fonts_watched;
	/* A face's fetch began since the sets were last told (the next turn tells them). */
	int fonts_start_due;
	/* The current sheet-gathering pass number, face rank counted in it, and next expected table index. */
	uint32_t fonts_gathering;
	uint32_t fonts_met;
	size_t fonts_expected;
	/* Set while gathering sheets for a scratch engine so the page's active web font list stays unchanged. */
	int fonts_apart;
	/* Set when the listed web faces or their order changed and must be pushed to the text system. */
	int fonts_reorder;
	uint32_t styling;
	page_console console;
	void *console_context;
	const struct bind_authenticator_calls *authenticator;
	void *authenticator_context;
	/* The program's file chooser and the request out (page/file.c). */
	struct page_files files;
	/* The program's clipboard (NULL: the page has none), with its context. */
	const struct page_clipboard_host *clipboard;
	void *clipboard_context;
	/* The program's drag of the selected text of a page that fires no event of it (page_set_drag_text; NULL: none), with its context. */
	int (*drag_text)(void *context, struct page *page, const struct bind_clipboard_data *data);
	void *drag_context;
	/* The program's drag of a page that fires its events (page_set_drag_start; NULL: none), whether draggable elements are dragged, and its context. */
	int (*drag_start)(void *context, struct page *page, const struct bind_clipboard_data *data, unsigned allowed);
	int drag_elements;
	void *drag_start_context;
	/* The document a paste under way is for, and the control or editing host a cut under way is of (NULL: none), roots of the heap while they are set. */
	struct dom_document *clipboard_document;
	struct dom_element *clipboard_cut;
	/* The selection endpoints when an editing-host cut began (NULL: form control or none), roots while set. */
	struct dom_node *clipboard_cut_start;
	struct dom_node *clipboard_cut_end;
	uint32_t clipboard_cut_start_offset;
	uint32_t clipboard_cut_end_offset;
	/* The DataTransfer the input events of a paste under way carry (NULL: none), a root while a paste runs. */
	struct vm_cell *paste_transfer;
	/* Whether the program opens new windows for the page's requests (a request opens in place of the top-level document otherwise). */
	int window_opener;
	/* Whether the program can make its window fullscreen for the page's requests. */
	int program_fullscreen;
	page_script_time script_time;
	void *script_time_context;
	struct dom_document *focus_document;
	struct dom_element *focused;
	/* The element page_focus_drop took the focus from, which hears of it later (a root of the heap; NULL: none). */
	struct dom_element *focus_dropped;
	/*
	 * Sequential focus navigation starting point (input.c), roots of the heap
	 * (NULL: none): when tab_from_gap is 0, tab_from itself; when 1, the child
	 * position in tab_from right after tab_from_prev (or before its first child
	 * when tab_from_prev is NULL).
	 */
	struct dom_node *tab_from;
	struct dom_node *tab_from_prev;
	int tab_from_gap;
	/* What an input method composes in an editing host (its host a root of the heap). */
	struct page_editing editing;
	/* What the pointer selects now. */
	struct page_selecting selecting;
	/* What came under the mouse while it stayed. */
	struct page_over over;
	struct page_text_drag text_drag;
	struct page_drag drag;
	/*
	 * The autofocus candidates (input.c): the elements with autofocus inserted into the document, oldest first, roots
	 * of the heap; autofocus_done says the document's autofocus is settled (one was focused, or a focus or the URL's
	 * target came first, or the page is a frame's): no more are taken.
	 */
	struct dom_element *autofocus[PAGE_AUTOFOCUS_MAX];
	/* The scroller the program's scroll gesture moves (an element or a frame's document, a root of the heap; NULL: the page's own scroll) and the gesture's number (0: none). */
	struct dom_node *scroll_latch;
	uint32_t scroll_gesture;
	/*
	 * The scroller the turns of the wheel move while they go on (an element, a frame's document, or the page's own document
	 * for the page's scroll; a root of the heap; NULL: none moved yet), where the pointer was at the first of them (in the
	 * viewport, device pixels), and when the last was carried out (the monotonic clock, nanoseconds).
	 */
	struct dom_node *wheel_latch;
	int wheel_latch_x;
	int wheel_latch_y;
	uint64_t wheel_latch_ns;
	/* What the snapping scrollers rest on, the newest first (snap.c). */
	struct page_snap_record *snap_records;
	/* The person's run on a scroller that snaps (snap.c). */
	struct page_snap snap;
	/* The scroll that moves by itself (scroll-motion.c). */
	struct page_scroll_motion scroll_motions[PAGE_SCROLL_MOTIONS];
	/* The scroller the person moved last (an element or a frame's document, a root of the heap; NULL: none), whose position the painting shows over it until scroll_shown_due (the page's time; 0: none). */
	struct dom_node *scroll_shown;
	double scroll_shown_due;
	/* The scroller of the page's document the person moved down or up last (an element, a root of the heap; NULL: none), whose content the drawing may move (layout/roll.c). */
	struct dom_node *roll_node;
	/* How many times roll_node was given another scroller, when the person moved it last (wb_os_monotonic_ns) and which way (1: down), and whether its gesture's moves wait for the page (a listener may cancel the wheel there). */
	uint32_t roll_turn;
	uint64_t roll_moved_ns;
	int roll_way;
	int roll_waits;
	/* Whether the time the page's own place is shown ended since the view looked last: the view, which draws that place over the page, draws again without it. */
	int scroll_mark_ended;
	/* The node the person pressed last (a root of the heap; NULL: none), which a key's scroll starts at while no element of its document has the focus. */
	struct dom_node *scroll_from;
	size_t autofocus_count;
	int autofocus_done;
	struct page_pointer_state pointers[PAGE_POINTERS_MAX];
	/* Whether the click being carried out asks for its link in a window behind the page (Control held alone). */
	int click_apart;
	/* The elements around the mouse's place, which :hover matches. */
	struct page_user_chain hover;
	/* The elements around what the mouse, a tap or Space presses, which :active matches, and when a tap's end it (page->now; 0: not by itself). */
	struct page_user_chain active;
	double active_due;
	/* The elements around the focused one, itself first, which :focus-within matches (the states of the focus are given to them). */
	struct page_user_chain focus_within;
	/* The element the focus is on its way to while the one before hears that it lost it (a root of the heap; NULL: none). */
	struct dom_element *focus_coming;
	/* The focus_generation, and the generation of the focused element's document, focus_within was made of. */
	uint32_t focus_told;
	uint32_t focus_told_tree;
	/*
	 * The list box the main button's press chose in (its drag goes on choosing, its release fires input and change when
	 * the selection differs from the press's), the option a shift press, a shift key or the drag extends from, and the
	 * one the last press, drag or key ended at, which the keys move from in a multiple list box (roots of the heap;
	 * NULL: none); the selectedness the drag gives the options from that one to the one under the pointer, and whether
	 * the others keep what they had at the press (a press with Ctrl) or lose it.  Once the drag reached the list box
	 * (list_scrolling), the list box scrolls every PAGE_LIST_SCROLL_MS (list_scroll_due, the page's time; 0: none)
	 * while the pointer (list_x, list_y, in the document) is near or past its top or bottom.
	 */
	struct dom_element *list_pressed;
	struct dom_element *list_anchor;
	struct dom_element *list_end;
	int list_state;
	int list_keep;
	int list_scrolling;
	int list_x;
	int list_y;
	double list_scroll_due;
	/* The list box whose scroll bar's thumb the main button holds (a root of the heap; NULL: none), and where on the thumb it was taken. */
	struct dom_element *bar_pressed;
	layout_unit bar_offset;
	/*
	 * The element whose resize grip the main button holds (a root of the heap; NULL: none), where the button went down
	 * (in the document), and the element's width and height then, as its style gives them, in CSS pixels.
	 */
	struct dom_element *grip_pressed;
	int grip_x;
	int grip_y;
	double grip_width;
	double grip_height;
	/* The slider the main button's press landed on (a root of the heap; NULL: none): a drag moves its value, the release fires change. */
	struct dom_element *range_pressed;
	/*
	 * The media element whose controls' track the main button's press landed on (a root of the heap; NULL: none): a drag
	 * seeks along the track.  media_sought: the click that ends the press is still to come, and does nothing more.
	 */
	struct dom_element *media_pressed;
	int media_sought;
	/* The picker of a select shown as a menu list, or of a date input (page/picker.c). */
	struct page_picker picker;
	/*
	 * The input whose suggestions are wanted (NULL: none; a root of the
	 * heap), which a picker of them is open for while there is a row to show,
	 * and what its rows were made from: the value, and the document at a
	 * generation.
	 */
	struct dom_element *suggest_for;
	struct wb_units suggest_filter;
	uint32_t suggest_generation;
	int suggest_built;
	int suggest_toggled;		/* the indicator's press closed the list, so its click opens none */
	/* Which calendar is open: one more for each that opens, so that one a listener replaced is told apart. */
	unsigned long calendar_serial;
	/* The bubble of an invalid control's message (page/bubble.c). */
	struct page_bubble bubble;
	/* The button of a mouse press the picker took, whose release it takes too (-1: none), and the finger it took (its moves, up, cancel and tap; 0: none). */
	int picker_press;
	uint32_t picker_touch;
	/* The program's scroll gesture that an open list holds, which moves the list and nothing else (0: none). */
	uint32_t picker_gesture;
	/*
	 * The touch pad's scroll gesture, which the page hears as turns of the wheel (input.c; 0: none): its place, and how
	 * much of its moves the page was told of before they were made.  pad_turns says that its moves scroll nothing by
	 * themselves and are turns of the wheel; pad_still, that the iframe of this frame keeps the document still.
	 */
	uint32_t pad_gesture;
	int pad_x;
	int pad_y;
	int pad_client_x;
	int pad_client_y;
	double pad_told_x;
	double pad_told_y;
	int pad_turns;
	int pad_still;
	/* The type-ahead of a select (its picker's, or a closed one's): the text typed, its length, and when the last character came (the page's time). */
	uint16_t select_typed[32];
	size_t select_typed_length;
	double select_typed_at;
	int32_t next_pointer_id;
	struct page_touch_prevent touch_prevents[PAGE_TOUCH_PREVENTS];
	unsigned touch_prevent_next;
	/* Whether a box of the page's layout, or of an iframe's it shows, has a touch-action other than auto or is a slider's (set when the layouts are built). */
	int touch_actions_used;
	int focus_visible;
	/* Whether a script's focus() shows no ring: a press of the mouse that moves the focus sets it from focus_by_mouse, a key that is no shortcut clears it. */
	int focus_from_mouse;
	/* Whether an element last got the focus from the mouse (a press or a label's click) rather than from Tab; 0 before either. */
	int focus_by_mouse;
	/* Whether the focused element got the focus with focus({focusVisible: false}), so that a key does not show its ring. */
	int focus_ring_off;
	/* Whether a press of Space armed the focused element, which its release presses (cleared when the focus leaves it). */
	int space_armed;
	/* Whether the last keydown the page heard was a repeat of a key held down (its default action may ask). */
	int key_repeated;
	/* Whether the person's last press landed on what is not edited, inside what has the focus since (cleared when the focus moves). */
	int press_fixed;
	/* The editing host a press with shift is moving the focus to, while it moves (NULL otherwise; only compared with, never followed). */
	const struct dom_node *press_extending;
	int window_focused;
	unsigned text_mode;
	int focus_quiet;
	int focus_enter;
	/* Whether the last press left the focus in a document of the origin it was on (0: a listener took it to another's). */
	int focus_landed;
	void (*focus_claim)(void *context);
	void *focus_claim_context;
	uint32_t focus_generation;
	uint32_t painted_focus;
	/* The last number given to a radio button that got the focus (struct dom_control radio_entered). */
	uint64_t radio_entered;
	/* While Tab's order is gathered again, in the tree's order (input.c): the focused element, no stop of the order itself (NULL otherwise). */
	const struct dom_element *tab_start;
	/*
	 * While Tab's order is gathered for a starting point (input.c): the node
	 * marking the starting position (NULL otherwise), whether the mark stands
	 * strictly before that node rather than at it, and whether sorting stays
	 * disabled because the starting element has a negative tabindex.
	 */
	const struct dom_node *tab_mark;
	int tab_mark_before;
	int tab_mark_tree;
	/*
	 * The input method's session (page_compose_session): the count it reports,
	 * and what it was last made of: the document that had the focus (only
	 * compared with, never followed) and the counts of the page's document
	 * and of that one.
	 */
	const struct dom_document *compose_document;
	uint32_t compose_page_count;
	uint32_t compose_document_count;
	uint32_t compose_changes;
	/* The media (media.c): struct page_media *, the pictures that came, and their count when painted. */
	struct wb_vector media;
	/* When a media of the page was last heard (microseconds, monotonic), 0 before any was. */
	int64_t media_sounded_us;
	/*
	 * The document's loader_generation at the last walk for new media (media_walked: the walk still holds while the
	 * two agree), and the <iframe>, <object> and <embed> elements of the document that the walk met (struct dom_element *),
	 * which stay in the document's tree as long: a document one of them shows has a generation of its own, and may
	 * have been replaced, so it is walked each time.
	 */
	struct wb_vector media_frames;
	uint32_t media_walked_loaders;
	int media_walked;
	/*
	 * The layout_serial and paint_generation when the lost media records that still had their bitmap drawn were last
	 * looked at (media.c), and whether a record was lost since (not looked at yet).
	 */
	uint32_t media_lost_layout;
	uint64_t media_lost_paint;
	int media_lost_new;
	/*
	 * How many media outside the document, with nothing to do, are worth a collection of the heap that finds the ones
	 * nothing refers to (media_idle_settle; 0 before the first look), whether one was asked for, and how many old
	 * collections the heap had done then.
	 */
	size_t media_idle_most;
	int media_idle_asked;
	size_t media_idle_olds;
	/* The number the last MediaSource was given (media-mse.c): numbers go up and are not used again. */
	uint32_t media_next_source;
	uint32_t media_generation;
	uint32_t painted_media;
	/* The pictures the videos drew into their bitmaps since (a count), and the count when the display list was last made or its scene renewed. */
	uint32_t media_picture_generation;
	uint32_t painted_media_picture;
	/* The canvases drawn on since the page was laid out (a count), and the count when the display list was last made. */
	uint32_t canvas_generation;
	uint32_t painted_canvas;
	/* The canvases that keep a spare picture, for page_set_time to let those no longer drawn go. */
	struct canvas_spares *canvas_spares;
	/* The collections a heap of the page's own runs for the memory of its pictures (a shared heap keeps its own). */
	struct bind_canvas_reclaim canvas_reclaim;
	/* The board of the view's video layers the page's videos post to (NULL: none, a video is drawn into the frame), and whether a layer may show them (a frame's page: when its parent's list has a hole for it). */
	struct view_video *video;
	int video_layers;
	struct css_engine *query_css;
	const struct text_font_paths *font_paths;
	const struct text_font_companions *font_companions;
	int viewport_width;
	int viewport_height;
	/* The device pixels in a CSS pixel the document is shown in (1: a CSS pixel is a pixel); the viewport above is in device pixels. */
	double device_scale;
	/* The screen's size in CSS pixels (0 and 0 while not known). */
	int screen_width;
	int screen_height;
	int dark;
	/* Whether the view's window is fullscreen (the display-mode media feature). */
	int window_fullscreen;
	/*
	 * Counts the changes of what the view shows the page in (the viewport, the color scheme, the full screen and the
	 * screen), and the count the layout was made with: the document may be the same while its media queries and its
	 * lengths of the viewport answer otherwise, so another count makes the layout stale.
	 */
	uint32_t environment_generation;
	uint32_t laid_out_environment;
	/* The color schemes the document's color-scheme meta asks for (CSS_COLOR_SCHEME_ bits), and the meta generation they were read at (scheme_valid 0: not read yet). */
	unsigned scheme_bits;
	unsigned long scheme_seen;
	int scheme_valid;
	double scroll_x;
	double scroll_y;
	/*
	 * In a page a frame of another agent shows, what of its viewport the top-level viewport shows, as its parent gave
	 * it (frame_seen_given; left, top, right, bottom; frame_seen_any 0: none of it).
	 */
	int frame_seen_given;
	int frame_seen_any;
	double frame_seen[4];
	int scroll_requested;
	/* The anchor of the layout being made (its node NULL outside page_layout). */
	struct page_anchor anchor;
	/* How far page_auto_hold moved the scroll with the content since the view last took it (device pixels). */
	double scroll_held;
	/* The URL's fragment was scrolled to after the parse, and where that put the scroll: the window's load scrolls to it
	 * again (what loaded since may have moved it), unless the scroll moved in between. */
	int fragment_pending;
	double fragment_y;
	/* A reload of the document: the scroll it was left at (device pixels), put back once the document reaches that far,
	 * or at its load. */
	int restore_pending;
	double restore_x;
	double restore_y;
	/* Set while the page is laid out for a rendering update (the position options that last fit are remembered then). */
	int rendering;
	/* Asks the embedder whether a round of timers should end early (NULL: never), and the settle that must not (while it runs). */
	int (*yield)(void *context);
	void *yield_context;
	int settling;
	/* The time the page's scripts had read when it was first settled (its load, however long it took): a settle's budget counts from there. */
	int settle_based;
	double settle_base;
	uint32_t layout_serial;
	/* Whether an anchor places a box of the tree of the layout anchored_serial names (anchored_known: one was looked through). */
	int anchored_known;
	int anchored;
	uint32_t anchored_serial;
	/*
	 * The layouts of frames' documents (geometry.c), one a document, read again while nothing one was made from
	 * changed (struct page_child_tree *; child_tree_clock stamps the lends).  A frame inside a frame asks its parent's
	 * document's layout for its size at each read of it, so the page keeps more than one.
	 */
	struct wb_vector child_trees;
	uint64_t child_tree_clock;
	/*
	 * The layout geometry made with the content of the boxes with content-visibility hidden made too (geometry.c), to
	 * answer what a script asks of a node in skipped content, kept while the page's layout, the document and the scroll are as
	 * they were, and the index of its boxes (unskipped_index_capacity slots, as box_index), made when a script first asks.
	 * unskipped_holder is the box of the page's layout whose content alone the tree has (its root stands for the box, and
	 * goes up into the page's layout: the tree goes whenever the page's layout may change), NULL when the tree is of the
	 * whole document.  unskipped_failed tells that the last one could not be made, for what the fields say (unskipped_on is
	 * 0 then): it is not made again for them.  unskipped_css is the engine the tree was made with, which the page keeps
	 * as long as the tree (NULL without one): the boxes' styles point into it.
	 */
	struct layout_tree unskipped_tree;
	struct css_engine *unskipped_css;
	int unskipped_on;
	int unskipped_failed;
	const struct layout_box *unskipped_holder;
	uint32_t unskipped_serial;
	uint32_t unskipped_generation;
	struct dom_document *unskipped_document;
	layout_unit unskipped_scroll_x;
	layout_unit unskipped_scroll_y;
	uint32_t unskipped_images;
	uint32_t unskipped_images_whole;
	uint32_t unskipped_fonts;
	int unskipped_width;
	int unskipped_height;
	struct page_box_slot *unskipped_index;
	size_t unskipped_index_capacity;
	struct page_box_slot *box_index;
	size_t box_index_capacity;
	uint32_t box_index_serial;
	uint64_t box_index_tree;
	size_t box_index_used;
	unsigned char box_index_updated;
	unsigned char box_index_split;
	unsigned char box_index_lined;
	/* The lines of the boxes scripts measured last in the page's layout (layout/line-index.c). */
	struct layout_line_index line_index;
	/* The view transition (transition.c): its state, whether there is one, and the counts that tell the layout it changed. */
	struct layout_transition transition;
	int transition_on;
	/* The shown tree cannot go on (a box it names was split into fragments), and the script side was told. */
	int transition_broken;
	/*
	 * A transition carried from the document shown before (page_transition_arrive), until it ends: when pageswap was
	 * about to be fired there (milliseconds of the monotonic clock) and the viewport its pictures were taken in.
	 */
	int transition_arrived;
	uint64_t transition_began;
	int transition_width;
	int transition_height;
	/*
	 * Advanced whenever anything a layout reads of the view transition changes, before the next layout: a layout kept or
	 * reused across the same generation relies on it.  What the clock moves of the shown tree (the elapsed time), and where
	 * the named boxes of the new state are, are the exception: they advance transition_frame instead, which only the boxes
	 * of the tree read, and neither those nor the root's are taken from a previous layout.
	 */
	uint32_t transition_generation;
	uint32_t laid_out_transition;
	/*
	 * Advanced when only the time of the shown tree's animations, or a rectangle the tree follows, moved (only the boxes of
	 * the tree change, and a layout may take the others from the last one), the count the last layout was made at,
	 * and the page's time the tree was shown at.
	 */
	uint32_t transition_frame;
	uint32_t laid_out_transition_frame;
	/* The page's time the shown tree was last laid out for (page_view_transition_tick). */
	double transition_ticked;
	/* The count of the numbers given to the names of the view transitions of the page and its frames. */
	uint32_t transition_serial;
	/* Whether a view transition is active and its types (for :active-view-transition; the style engines are told). */
	int vt_active;
	const struct vm_string *vt_types[8];
	int vt_type_count;
	/* The plans of the transition events (page.c). */
	struct page_transition_cache *transition_cache;
	/* The document's shape_generation as the work that made the layout began: while it is the document's, every node of the layout is in the document. */
	uint32_t laid_out_shape;
	/* The device pixels in a CSS pixel the layout was made at (the boxes of one made at another are not measured against the scroll). */
	double laid_out_scale;
	/* The boxes still to visit as the collector walks a layout (page_trace_boxes), here for the walk to need no memory. */
	const struct layout_box *trace_pending[PAGE_TRACE_DEPTH];
};

/*
 * One input of the pointer for the page: its place in the document and in
 * the viewport (pixels), the DOM's button number, the modifiers held
 * (BIND_MOD_*), the buttons held (the DOM's bit for each), a wheel's
 * distances in pixels, and the count of the clicks in a row of a button's
 * press and release (1 for a single click, 2 for a double click; the
 * detail of mousedown, mouseup, click, auxclick and dblclick).
 */
struct page_pointer {
	int x;
	int y;
	int client_x;
	int client_y;
	int button;
	unsigned buttons;
	unsigned modifiers;
	double delta_x;
	double delta_y;
	int clicks;
	/* The finger's number of a tap's click, 0 for the mouse's. */
	uint32_t contact;
	/* The program's scroll gesture that begins here is a touch pad's. */
	int pad;
	/* The movements a merged move stands for, in the viewport's pixels, the oldest first (move_count 0: none merged); they live for the input only. */
	const struct bind_move *moves;
	size_t move_count;
};

/* What a pointer did, for page_pointer_mouse. */
#define PAGE_POINTER_MOVE 0
#define PAGE_POINTER_PRESS 1
#define PAGE_POINTER_RELEASE 2
#define PAGE_POINTER_LEAVE 3
#define PAGE_POINTER_CANCEL 4
#define PAGE_POINTER_OVER 5		/* it stayed and the page moved under it */

/* What a finger did, for page_pointer_touch (the numbers of BROWSER_TOUCH_*, which the view passes on). */
#define PAGE_TOUCH_DOWN 0
#define PAGE_TOUCH_MOVE 1
#define PAGE_TOUCH_UP 2
#define PAGE_TOUCH_CANCEL 3

/* The double tap's bit of a touch-action answer, above the CSS_TOUCH_ALLOW_* bits (it is allowed only where touch-action is auto); the CSS_TOUCH_ALLOW_* bits and this one are the bits of BROWSER_TOUCH_*, which the view passes on. */
#define PAGE_TOUCH_DOUBLE_TAP 0x20U

/* Pages (page.c). */
enum page_cache_mode page_cache_mode(void);
enum page_canvas_mode page_canvas_mode(void);
int page_canvas_fills(void);
void page_set_canvas_record(struct page *page, const unsigned *edge);
enum page_parallel_mode page_parallel_mode(void);
enum page_parallel_order page_parallel_order(uint64_t *seed);
int page_parallel_deep(void);
void page_cache_report(struct page *page);
void page_cache_fold(struct page *page);
int page_heap_create(struct page_heap **shared, const void *stack_base);
int page_heap_create_limited(struct page_heap **shared, const void *stack_base, size_t limit, int small);
void page_heap_destroy(struct page_heap *shared);
int page_create(struct page **page, const void *stack_base);
int page_create_in(struct page **page, const void *stack_base, struct page_heap *shared);
struct page *page_of_document(struct page *page, const struct dom_document *document);
void page_destroy(struct page *page);
void page_given_release(struct page *page);
int page_load_html(struct page *page, const unsigned char *bytes, size_t length);
/*
 * Loads the viewer of a PDF into the page (created and empty) for a URL.  body is taken over when the reader takes it;
 * the caller releases what is left of it.  Returns 0, ENOMEM or EINVAL.
 */
int page_load_pdf(struct page *page, struct wb_buffer *body, const char *location);
/*
 * Whether a PDF is shown in the viewer here: a helper can be started.  Found
 * out once.
 */
int page_pdf_available(void);

/*
 * Makes a frame's window, just made with an empty document, the viewer of a
 * PDF whose bytes are body's (taken over when the reader takes them).  The
 * viewer is the page's: it goes with the frame's window or the page.
 * Returns 0, ENOMEM or EINVAL.
 */
int page_frame_pdf(struct page *page, struct bind_window *window, struct wb_buffer *body, const char *location);

/* Does what a control of a PDF viewer's document does (a click on it, or Enter in its page number). */
void page_pdf_activate(struct dom_element *element);

/*
 * Takes a key the PDF viewer of the focused document has an action for
 * (modifiers are BIND_MOD_*); returns 1 when it took it.
 */
int page_pdf_key(struct page *page, const char *key, unsigned modifiers);
/*
 * Gives a finger (PAGE_TOUCH_*) to the PDF viewers: one that goes down to the viewer of node's document, the others
 * to the viewer that follows it.  Returns 1 when that viewer has another finger down too.
 */
int page_pdf_finger(struct page *page, const struct dom_node *node, int what, uint32_t contact, const struct page_pointer *pointer);
/* Gives a turn of the wheel under Control at node to the viewer of its document, to zoom; returns 1 when it has one. */
int page_pdf_wheel(struct page *page, const struct dom_node *node, const struct page_pointer *pointer);
/* Carries out a click on the box of a PDF viewer's pages: *taken says a link was there; a URL the view is to follow is left in href with *follow 1. */
int page_pdf_click(struct page *page, const struct dom_node *node, const struct page_pointer *pointer, struct wb_buffer *href, int *follow, int *taken);
/*
 * Begins a selection in the text of a PDF for a press on the box of a viewer's
 * pages (*taken says it was one); a press for a menu keeps the selection, and a
 * finger's long press takes the word.
 */
int page_pdf_select_press(struct page *page, const struct dom_node *node, const struct page_pointer *pointer, int *taken);
/* Extends the selection of the PDF pressed to a place of the document, in page's device pixels. */
void page_pdf_select_to(struct page *page, int x, int y);
/*
 * Carries out a copy or a select all (BIND_CLIPBOARD_*) for the pages of the
 * PDF viewer of a document (*taken says the document has one); a viewer has
 * nothing to cut.  Returns 0 or an errno value.
 */
int page_pdf_command(struct page *page, struct dom_document *document, int command, int *taken);
/* Puts a plain text the person copied on the program's clipboard; returns 0 or an errno value. */
int page_clipboard_put_text(struct page *page, const char *text, size_t length);
/* How long in milliseconds until a viewer's zoom has rested and its tiles are asked, or -1. */
int page_pdf_timeout(const struct page *page);
/* Takes what the readers of the page's PDF documents answered, and puts at most one tile into the list's records. */
void page_pdf_process(struct page *page);
/*
 * Brings the page's PDF viewers up to where the screen is, before the list is painted and after: the tiles asked,
 * whether they show, and whether the list is to be painted again.
 */
void page_pdf_frame(struct page *page);
/* Ends the helpers of a page put away, and lets its documents be read again as it is shown again. */
void page_pdf_suspend(struct page *page);
void page_pdf_resume(struct page *page);
/* Whether a PDF of a page put away lost its bytes, so that the page is loaded again instead. */
int page_pdf_lost(const struct page *page);
int page_load_file(struct page *page, const char *path);
int page_load_location(struct page *page, const char *location);
/* Runs the scripts and meta pragmas of an XML document of a window in document order, each script through the hook (context is the hook's). */
int page_xml_scripts_run(struct bind_window *window, struct dom_document *document, html_script_hook hook, void *context);
/* Tells whether the path of an about: URL is about:blank's. */
int page_path_blank(const char *path);
int page_dump_dom(const struct page *page, struct wb_buffer *out);
int page_dump_style(struct page *page, struct wb_buffer *out);
int page_open_fonts(struct page *page, const struct text_font_paths *paths);
int page_layout(struct page *page, int width, int height);
int page_lend(struct page *page, vm_lend_work work, void *argument);
int page_lend_layout_unskipped(struct page *page, struct layout_tree *tree, const struct layout_box *holder, int *whole, struct css_engine **engine);
int page_lend_layout(struct page *page, struct layout_tree *tree, struct css_engine *engine, struct dom_document *document, int width, int height,
    layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, struct layout_tree *previous, int cached, uint64_t *serial,
    int *took);
int page_lend_child_restyle(struct page *page, struct css_engine *engine, struct dom_document *document);
/* Gives an engine the measure of the digit 0 and forgets its styles when a width it kept changed (1; else 0).  context is the page. */
int page_zero_refresh(void *context, struct css_engine *engine, struct dom_document *document);
/* Gives one font unit of a media query of a script's by the initial font, the page laid out first (context is the page; geometry.c). */
float page_media_font_unit(void *context, int measure);
void page_svg_references_mark(struct page *page, struct dom_document *document, uint32_t *seen, const struct layout_tree *tree);
/* Adds the inline svg elements of a document whose pictures what ids name may draw otherwise now (images.c). */
int page_images_svg_named(const struct page *page, const struct dom_document *document, struct wb_vector *elements);
int page_lend_paint(struct page *page, struct paint_list *list, struct layout_tree *tree, struct css_engine *engine, struct bind_window *window);
int page_update_styles(struct page *page);
/* The same as a piece of the host's work (page_task_checkpoint), whose links' handlers do not keep the cells nothing has. */
int page_task_update_styles(struct page *page);
uint32_t page_generation(const struct page *page);
int page_load_resources(struct page *page);
int page_wait_sheets(struct page *page);
int page_checkpoint(struct page *page);
int page_load_waiting(const struct page *page);
int page_paint(struct page *page);
int page_paint_list_has_content(const struct paint_list *list, layout_unit scroll_x, layout_unit scroll_y, layout_unit viewport_width, layout_unit viewport_height);
int page_paint_list_slot_has_content(const struct paint_list *list, size_t range_first, size_t range_end, layout_unit clip_x, layout_unit clip_y, layout_unit clip_width, layout_unit clip_height, const struct paint_frame_slot *sub_slots, size_t sub_slot_count, size_t sub_slot_offset);
void page_paint_timing_record(struct page *page, const struct paint_list *list);
int page_paint_timing_waiting(struct page *page);
void page_paint_timing_mark_checked(struct page *page);
void page_paint_for_timing(struct page *page);
int page_title(const struct page *page, struct wb_buffer *out);

/* Whether a response may be shown in a frame (frame-policy.c). */
enum page_frame_verdict {
	PAGE_FRAME_ALLOWED,
	PAGE_FRAME_BLOCKED_XFO,
	PAGE_FRAME_BLOCKED_CSP
};
int page_frame_policy_check(const char *headers, size_t headers_length, const char *url, size_t url_length, const char *ancestors, size_t ancestors_length, int *verdict, struct wb_buffer *message);
/* The sandboxing flags the Content-Security-Policy headers of a document's response set (frame-policy.c). */
unsigned page_policy_sandbox(const char *headers, size_t headers_length);
/* The Cross-Origin-Opener-Policy a document's response headers give it; none unless the response came from a secure context (frame-policy.c). */
enum page_opener_policy page_policy_opener(const char *headers, size_t headers_length, int secure);
/* Tells whether a response's Content-Disposition makes it a file to save rather than a document to show (frame-policy.c). */
int page_policy_attachment(const char *headers, size_t headers_length);
/* Tells whether a response's X-Content-Type-Options forbids telling its type from its bytes (frame-policy.c). */
int page_policy_nosniff(const char *headers, size_t headers_length);
/* Tells whether the response's Document-Policy asks for the document to load at its top (force-load-at-top). */
int page_policy_load_at_top(const char *headers, size_t headers_length);
/*
 * Asks the img-src policy of a window (asker; NULL: the page's) whether it refuses a picture's location, or the URL
 * redirects reached from it (reached; NULL: none), and tells the violation unless quiet is set.  *refused is 1 when it
 * does, and when it cannot be asked; with quiet set it is 1 for the violation of a policy that only reports too, which is
 * told by asking again without quiet.  Returns 0, or an error number (images.c).
 */
int page_image_policy(struct page *page, struct bind_window *asker, const char *location, const char *reached, int quiet, int *refused);
/* Notes the policies an <object>'s data is judged by, before a fetch of it, unless they are noted already (images.c). */
void page_object_note_policies(struct dom_element *element);
/* Shows an <object> or <embed>'s fetched response as its image without a second fetch; *shown is ready now, *waiting awaits decode or an in-flight load (images.c). */
int page_images_object_adopt(struct page *page, struct dom_element *element, const char *location, const struct net_response *response, int *shown, int *waiting);
/* Drops any pending image watch for an <object> or <embed> element (images.c). */
void page_images_object_unwatch(struct page *page, struct dom_element *element);
/* Tells whether a response that forbids sniffing is refused, for its declared type, to a classic script or a style sheet (frame-policy.c). */
int page_nosniff_refuses(int kind, const char *type, size_t type_length, const char *headers, size_t headers_length);
/* The same, saying on a window's console why one is refused (frame-policy.c). */
int page_nosniff_judge(struct bind_window *window, int kind, const char *url, const char *type, size_t type_length, const char *headers, size_t headers_length);
int page_origin_sandboxed(const struct page *page);
/* Tells whether a document at a URL is in a secure context (page.c). */
int page_url_trustworthy(const struct net_url *url);
/* Reads an HTTP date of the preferred form into seconds since 1970; 0 for another form (media.c). */
int page_http_date(const char *text, size_t length, int64_t *seconds);
/* Gives a window the Content-Security-Policies a response's headers carry (frame-policy.c). */
int page_policy_install(struct bind_window *window, int status, const char *headers, size_t headers_length, const char *self);
/* The same for the response of a worker's script: its Content-Security-Policies and its Referrer-Policy. */
int page_policy_install_worker(struct bind_window *window, const char *headers, size_t headers_length, const char *self);
/* Puts the page's document in the sandbox its headers set, before its first script runs (page.c). */
void page_sandbox_add(struct page *page, unsigned flags);

/* Child response tasks (frame-load.c). */
void page_frames_init(struct page *page);
void page_frames_release(struct page *page);
void page_frames_make_room(struct page *page);
int page_frames_checkpoint(struct page *page);
int page_frames_fonts_settle(struct page *page);
void page_frames_fonts_unpainted(struct page *page, struct dom_document *document, const struct layout_tree *tree);
struct page_image_marks;
void page_frames_mark_images(struct page *page, struct page_image_marks *marks);
void page_frames_prune(struct page *page);
int page_frames_inserted(struct page *page, struct dom_node *node);
int page_frames_parsed(struct page *page, struct dom_document *document);
void page_frames_size(struct page *page);
/* Tells each <object> and <embed> that shows an SVG document the size the document gives it now, and marks one whose size changed for a new layout. */
void page_frame_shapes_sync(struct page *page);
void page_set_frame_tally(struct page *page, struct bind_frame_tally *tally);
void page_set_frame_calls(struct page *page, const struct page_frame_calls *calls, void *context);
int page_frame_attach(void *context, struct dom_element *element);
void page_frame_detach(void *context, struct dom_element *element);
void page_frames_suspend(struct page *page);
int page_frames_resume(struct page *page);
uint64_t page_frame_remote(void *context, const struct dom_element *element, layout_unit width, layout_unit height, float zoom);
void page_remote_loading(struct page *page, struct dom_element *element);
int page_remote_loaded(struct page *page, struct dom_element *element, int fire);
/* What a frame of another agent answered for a move to a fragment: epoch is element->child_epoch as it was when the frame was asked; whole: the frame shows another document by now. */
int page_remote_fragment_done(struct page *page, struct dom_element *element, uint64_t epoch, int whole, int attribute);
int page_remote_navigate(struct page *page, struct dom_element *element, const struct bind_origin *initiator, const char *referrer, int referrer_policy, const char *url, const char *rules,
    const struct bind_post *post, int revalidate);
int page_before_unload(struct page *page);

/* Dynamic scripts (script.c). */
void page_scripts_init(struct page *page);
void page_scripts_release(struct page *page);
/* What a script's connection is asked of (script.c): whether window's connect-src refuses a location, and the origin its request is made from. */
int page_connect_refused(struct bind_window *window, const char *location, const char *reached);
int page_request_origin(struct page *page, struct bind_window *window, struct wb_buffer *origin);
/* The page's WebSockets (socket.c): bind_host.socket_open, socket_drop, socket_send and socket_close, and every socket dropped as the page goes. */
int page_socket_open(void *context, struct bind_window *window, const char *url, const char *protocols, bind_socket_told told, void *told_context, void **handle);
void page_socket_drop(void *context, void *handle);
int page_socket_send(void *context, void *handle, int kind, const unsigned char *bytes, size_t length);
int page_socket_close(void *context, void *handle, int code, const unsigned char *reason, size_t length);
void page_sockets_release(struct page *page);
void page_set_script_left(struct page *page, struct script_left *left);
void page_script_left_release(struct script_left *left);
void page_script_left_move(struct script_left *from, struct script_left *to, struct net_loader_client *client);

/* Parser-inserted inline modules (module.c). */
void page_modules_init(struct page *page);
void page_modules_release(struct page *page);
int page_module_enqueue(struct page *page, struct bind_window *window, struct dom_element *script);
int page_module_prepare(struct page *page, struct bind_window *window, struct dom_element *script, char **url, const struct wb_units *given);
int page_module_run(struct page *page, struct bind_window *window, const char *url, struct dom_element *element);
int page_modules_run(struct page *page, struct bind_window *window);
/* Finds the module state of a window (the page's own for NULL or the page's window), making one for a frame when create is set; ENOENT: none (module.c). */
int page_modules_of(struct page *page, struct bind_window *window, int create, struct page_modules **modules);
/* Runs the parser-inserted modules of a window among the first end of its list that have not run (module.c). */
int page_modules_run_before(struct page *page, struct bind_window *window, size_t end);
/* The first parser module of a state before end that has not run (SIZE_MAX: none), whether one's graph is still on its way, and whether it is async (module.c). */
size_t page_modules_next(const struct page_modules *m, size_t end);
int page_modules_coming(struct page_modules *m, size_t index);
int page_modules_async(const struct page_modules *m, size_t index);
/* Drops a window's parser-inserted modules that have not run (module.c). */
void page_modules_drop(struct page_modules *m);
void page_modules_prune(struct page *page);
int page_modules_fetch(struct page *page);
int page_modules_prefetched(struct page *page, const char *location);
int page_modules_fetching(struct page *page);
void page_modules_fetch_end(struct page *page);
void page_modules_preload_end(struct page_modules *m, struct page_prefetched *entry);
void page_modules_cancel(struct page *page);
/* Tells whether an import() of the page's windows has yet to run; with coming_only set, whether what one loads is still on its way. */
int page_modules_importing(const struct page *page, int coming_only);
int page_script_module(const struct dom_element *script);
int page_script_classic(const struct dom_element *script);
int page_script_importmap(const struct dom_element *script);
/* Registers a script element's import map, or fires error at an external one, which is not fetched (script.c). */
int page_import_map_prepare(struct page *page, struct bind_window *window, struct dom_element *script, const struct wb_units *given);
/* Writes the serialized base URL of a module state's document (module.c). */
int page_modules_base_url(const struct page_modules *modules, struct wb_buffer *out);
/* Merges a map's text into a module state's maps; a text that is no map is reported to the window (importmap.c). */
int page_import_map_register(struct page_modules *modules, struct bind_window *window, const uint16_t *text, size_t length, const char *base);
/* Resolves a specifier against a base under a module state's maps: 0 with the URL written, EINVAL (*why says what a map refused), or ENOMEM (importmap.c). */
int page_import_map_resolve(struct page_modules *modules, const char *base, const char *specifier, struct wb_buffer *url, const char **why);
/* Tells whether a module's bytes match the integrity the maps give for its URL (importmap.c). */
int page_import_map_integrity_ok(const struct page_import_map *map, const char *url, const unsigned char *bytes, size_t length);
/* Frees a module state's maps (NULL is none). */
void page_import_map_release(struct page_import_map *map);

/*
 * Decodes the bytes of a classic script: a byte order mark, else the charset of the Content-Type
 * (mime, NULL for none), else the charset attribute of the element, else its document's encoding.
 * Appends the text to out.  Returns 0, or ENOMEM.
 */
int page_script_decode_text(const struct dom_element *element, const char *mime, size_t mime_length,
    const unsigned char *bytes, size_t length, struct wb_units *out);
/* Copies an element's integrity attribute as UTF-8 (*metadata is NULL when it has none, or an empty one); the caller frees it.  Returns 0 or ENOMEM (integrity.c). */
int page_integrity_attribute(const struct dom_element *element, char **metadata);
/*
 * Judges the bytes of a script or a style sheet by the integrity metadata asked for (NULL: none).  readable tells whether
 * the response may be read (of its origin's own, or allowed by CORS); url is what the message names.  Returns 0, or
 * EACCES with the reason on the window's console (a NULL window says nothing) (integrity.c).
 */
int page_integrity_judge(struct bind_window *window, const char *metadata, int readable, const char *url, const unsigned char *data, size_t length);
int page_import_module(void *context, struct bind_window *window, const char *specifier, const char *base, int json, unsigned source_flags, vm_value *promise);
/* An audio worklet's addModule(): the promise tells 0 when the module ran and 1 when it could not be fetched (module.c). */
int page_import_worklet(void *context, struct bind_window *window, const char *url, int credentials, vm_value *promise);
/* Keeps a parser-inserted deferred script of a window, with its src, until the document is parsed (script.c). */
int page_script_defer(struct page *page, struct bind_window *window, struct dom_element *script, struct vm_string *src);
/*
 * How an external script is queued: one a script added (or a frame's async one), the page's parser-inserted async one,
 * which the window's load waits for and which runs after the parse, or one a script-written document's parser stopped
 * at, which goes on once it ran.
 */
#define PAGE_SCRIPT_ADDED	0
#define PAGE_SCRIPT_ASYNC	1
#define PAGE_SCRIPT_BLOCKING	2
#define PAGE_SCRIPT_DEFERRED	3
/* Queues an external classic script on the page's script queue, as the PAGE_SCRIPT_* kind says (script.c). */
int page_script_prepare_external(struct page *page, struct bind_window *window, struct dom_element *script, const struct vm_string *src, int kind);
/* Prepares an inline script a frame's parser stops at, which waits for the sheets before it; *kept tells whether it waits (script.c). */
int page_script_prepare_inline(struct page *page, struct bind_window *window, struct dom_element *script, uint32_t line, uint32_t column, int *kept);
/*
 * Runs a window's deferred scripts and parser-inserted modules, in document order, once its document is parsed; with
 * waiting set, only as far as they and the sheets before them are in, *waiting telling whether one is left to wait for
 * (script.c).
 */
int page_deferred_run(struct page *page, struct bind_window *window, int *waiting);
/* Tells whether the next of a frame's deferred scripts and modules cannot run yet (script.c). */
int page_deferred_waiting(struct page *page, struct bind_window *window);
/* Tells whether a frame's load waits for what runs after its parse, which a stop of its window then ends (frame-load.c). */
int page_frame_stop(struct page *page, const struct bind_window *window);
/* Stops pending child frame fetches of a window's document without firing their load events (frame-load.c). */
void page_frames_stop(struct page *page, struct bind_window *window);
/* Queues a javascript: URL task on an iframe whose src attribute was set (frame-load.c). */
int page_frame_script(void *context, struct dom_element *element, struct vm_string *old_value);
/* Replaces a framed window's document with the HTML string a javascript: URL returned (frame-load.c). */
int page_frame_made(void *context, struct bind_window *window, const uint16_t *units, size_t length);
/* Fires beforeunload at the documents a frame's window leaves by a navigation its script makes (frame-load.c). */
int page_frame_before_unload(void *context, struct bind_window *window);
/* Drops the deferred scripts still waiting, with their roots (script.c). */
void page_deferred_release(struct page_modules *m);
/* Fetches and runs a frame's external classic script, in the script scope the caller entered (frame-load.c). */
int page_frame_script_run(struct vm_cover cover, struct page *page, struct bind_window *window, struct dom_element *script, const struct vm_string *src, const char *integrity, int *failed);
int page_parse_abort(struct page *page);
void page_scripts_abort(struct page *page);
/* Gives up what waits for the parse of a window's document that a script's open replaces (script.c). */
int page_stream_drop(struct page *page, struct bind_window *window);
/* Gives a script-created parser of a frame's document the hooks the frame's own parser has (frame-load.c). */
int page_frame_stream_start(struct page *page, struct bind_window *window, struct html_parser *parser);
/* Runs the parser-inserted async scripts that waited for the parse to end, and tells whether a document still waits for a script (script.c). */
int page_scripts_run_ready(struct page *page);
int page_scripts_pending(const struct page *page, const struct dom_document *document);
/* The scripts that came and are prepared on a parse thread before they run: whether there is one, whether one is ready to run, and the run of those that are (script.c). */
int page_scripts_preparing(const struct page *page);
int page_scripts_prepared_ready(const struct page *page);
void page_scripts_prepared(struct page *page);
/* Tells whether an external script the page inserted has yet to run, its fetch under way or its turn to come (script.c). */
int page_scripts_unfinished(const struct page *page);
/* Gives a page shown again what its scripts' requests brought while it was put away, in the order it came (script.c). */
void page_bring_back(struct page *page);
int page_sheets_fire_links(struct vm_cover cover, struct page *page);
int page_sheets_style_changed(struct page *page, struct dom_element *element);
int page_sheets_style_replaced(struct page *page, struct dom_element *element);
int page_sheets_style_inserted(struct page *page, struct dom_node *root);
int page_sheets_link_judge(struct page *page, struct dom_element *element);
int page_sheets_link_inserted(struct page *page, struct dom_node *root);
int page_sheets_links_before_meta(struct page *page, struct dom_document *document, struct dom_element *meta);
int page_style_parsed(void *context, struct dom_element *style);
/* What the sheet of a <link> of the page's document is, for the CSSOM (struct bind_host's link_sheet_state). */
int page_sheets_link_state(void *context, struct dom_element *element, struct bind_link_state *state);
/* What the sheet an @import rule of a <style>'s or <link>'s sheet names is, for the CSSOM (struct bind_host's import_sheet_state). */
int page_sheets_import_state(void *context, struct dom_element *element, const char *base, const char *url, struct bind_link_state *state, struct wb_buffer *href);

/* The parser-blocking scripts and the style sheets fetched before a document is parsed (script.c). */
int page_scan_scripts(const char *base, const unsigned char *bytes, size_t length, struct wb_vector *locations, struct wb_vector *kinds, struct wb_vector *offsets, struct wb_vector *late, struct wb_vector *policies, struct wb_vector *modes);
void page_scan_init(struct page_scan *scan);
int page_scan_feed(struct page_scan *scan, const char *base, const unsigned char *bytes, size_t length, int final);
void page_scan_release(struct page_scan *scan);
/* The CSP of the response a scan reads the document of (frame-policy.c): before the first page_scan_feed. */
int page_scan_policy(struct page_scan *scan, const char *headers, size_t headers_length, const char *url);
int page_add_prefetched(struct page *page, const char *location, char **final_url, int error, int response_status, struct wb_buffer *mime, struct wb_buffer *headers, struct wb_buffer *bytes, int origin_changes, int origin_tainted, int preload, int kind, int cors, const char *cors_origin);
int page_add_prefetched_pending(struct page *page, const char *location, int kind, int cors, const char *cors_origin, struct page_prefetched **owner, struct net_request **request);
int page_add_prefetch_coming(struct page *page, const char *location);
void page_prefetched_require(struct page *page, const char *location, int kind, int cors);
int page_prefetch_coming(const struct page *page, const char *location);
int page_sheet_job_start(const struct wb_buffer *mime, const unsigned char *bytes, size_t length, struct page_sheet_job **job);
void page_sheet_job_drop(struct page_sheet_job *job);
void page_sheet_jobs_end(struct page *page);
void page_script_jobs_end(struct page *page);
void page_prefetched_fill(struct page_prefetched *entry, char **final_url, int error, int response_status, struct wb_buffer *mime, struct wb_buffer *headers, struct wb_buffer *bytes, int origin_changes, int origin_tainted);
void page_prefetched_cancel(struct page_prefetched *entry);
struct page_prefetched *page_prefetched_find(const struct page *page, const char *location);
const struct page_prefetched *page_prefetched_find_cors(const struct page *page, const char *location, int cors, const char *origin);
struct page_prefetched *page_preload_take(struct page *page, const char *location, int kind, int cors, const char *origin, int pending);

/* Style sheets (sheets.c). */
void page_sheets_init(struct page *page);
int page_sheets_add(struct page *page, struct bind_style_trees *trees);
void page_sheets_sync(struct page *page, const char **why);
int page_word_in(const struct vm_string *list, const char *word);
int page_sheets_element_media(struct css_engine *engine, const struct dom_element *element, const struct css_media **chain);
/* Resolves the urls of a sheet a script made for an element against the base of the element's epoch. */
int page_sheets_resolve_for_element(struct page *page, const struct dom_element *element, struct css_sheet *sheet);
/* The host's callbacks for the links of a frame's document, and what the frame's load does with them. */
int page_sheets_link(void *context, struct css_engine *engine, struct dom_element *element, const char *base, struct bind_sheet_waits *waits);
uint32_t page_sheets_frame_generation(void *context);
int page_sheets_came(void *context, const struct wb_vector *numbers);
void page_sheets_fetch_deferred(struct page *page);
int page_sheets_frame_start(struct page *page, struct dom_document *document);
int page_sheets_frame_pending(struct page *page, struct dom_document *document);
/* Tells whether a sheet the scripts of a frame's document wait for is on its way, starting the links' sheets (sheets.c). */
int page_sheets_frame_blocking(struct page *page, struct dom_document *document, int *blocking);
int page_images_frame_start(struct page *page, struct dom_document *document);
int page_images_frame_pending(const struct page *page, const struct dom_document *document);
int page_sheets_frame_fire(struct page *page, struct bind_window *window);
int page_sheets_pending(const struct page *page);
int page_sheets_blocking(const struct page *page);
int page_sheets_blocking_for(struct page *page, struct net_loader_client *client);
void page_sheets_release(struct page *page);

/* Render-blocking elements (render-block.c). */
void page_render_block_init(struct page *page);
void page_render_block_release(struct page *page);
int page_render_blocked(const struct page *page);
void page_render_block_script(struct page *page, struct dom_element *script, int implicit);
void page_render_block_judge(struct page *page, struct dom_element *element);
void page_render_block_closed(void *context, struct dom_element *element);
void page_render_block_inserted(struct page *page, struct dom_node *root);
void page_render_block_removed(struct page *page, const struct dom_node *root);
void page_render_block_done(struct page *page, const struct dom_element *element);
void page_render_block_parsed(struct page *page);

/* The page's own parser waiting for a script (script.c). */
int page_parse_blocked(const struct page *page);
int page_scripts_wait_parser(struct page *page);

/* Web fonts (fonts.c). */
void page_fonts_init(struct page *page);
int page_fonts_gather_sheets(struct page *page);
int page_fonts_media_update(struct page *page);
int page_fonts_add_frame(struct page *page, struct dom_document *document, const struct css_engine *engine);
void page_fonts_collect(struct page *page);
int page_fonts_install(struct page *page);
/* Opens the fonts that arrived without saying that a layout has them. */
int page_fonts_open(struct page *page);
/* Marks live elements affected by queued web font changes using the previous layout tree, returning how many queued entries were processed. */
size_t page_fonts_mark_changed(struct page *page, const struct layout_tree *tree);
/* Consumes the first count queued web font changes once a layout succeeds. */
void page_fonts_changed_consume(struct page *page, size_t count);
void page_fonts_fetch_wanted(struct page *page);
int page_fonts_pending(const struct page *page);
void page_fonts_check(struct page *page);
void page_fonts_release_held(struct page *page);
void page_fonts_periods(struct page *page);
int page_fonts_next_period(const struct page *page, double *due);
int page_fonts_family_same(const void *left, const void *right);
void page_fonts_preload_end(struct page_font *font, struct page_prefetched *entry);
void page_sheets_preload_end(struct page_sheet *entry, struct page_prefetched *ahead);
int page_fonts_load(void *context, struct dom_document *document, const struct css_canvas_font *font, const uint32_t *points, size_t count, int start, int *state);
int page_fonts_pending_scope(const struct page *page, uint32_t scope);
int page_fonts_unlaid(const struct page *page);
int page_fonts_unlaid_scope(const struct page *page, uint32_t scope);
int page_fonts_loading_scope(const struct page *page, uint32_t scope);
int page_fonts_fetching(const struct page *page);
int page_fonts_decoding(const struct page *page);
void page_fonts_take(struct page *page);
void page_fonts_wanted(void *owner, int entry);
int page_fonts_declare(void *context, struct dom_document *document, const uint16_t *units, size_t length, int quiet, const struct bind_font_file *file, uint32_t *id);
int page_fonts_state(void *context, struct dom_document *document, uint32_t id, int start);
int page_fonts_list(void *context, struct dom_document *document, struct wb_vector *faces);
int page_fonts_describe(void *context, struct dom_document *document, uint32_t id, struct wb_units *family, struct wb_units *descriptors, struct wb_units *sources);
int page_fonts_matching(void *context, struct dom_document *document, const struct css_canvas_font *font, const uint32_t *points, size_t count, struct wb_vector *ids);
int page_fonts_watch(void *context, struct dom_document *document);
int page_fonts_announce(struct page *page);
void page_fonts_drop(void *context, struct dom_document *document, uint32_t id);
void page_fonts_detach_scope(struct page *page, uint32_t scope);
void page_fonts_release(struct page *page);
struct text_system *page_text_system(void *context);

/* Scripts, events and time (script.c). */
int page_start_scripts(struct page *page);
int page_url(const struct page *page, struct net_url *url);
int page_run_script_element(struct vm_cover cover, void *context, struct dom_element *script, uint32_t line, uint32_t column);
int page_fire_load(struct page *page);
int page_fire_load_resume(struct page *page);
/* A microtask checkpoint, and the document told to be interactive, each as a piece of the host's work: the caller keeps no cell over it that is in no root and no pin (page.c). */
int page_task_checkpoint(struct page *page);
int page_tell_interactive(struct page *page);
int page_set_time(struct page *page, double now);
/* Moves the page's clock, and its frames', to now without running a timer. */
void page_advance_time(struct page *page, double now);
int page_next_timer(const struct page *page, double *due);
int page_canvas_timeout(const struct page *page);
int page_settle(struct page *page, double budget);
double page_settle_limit(struct page *page, double budget);
int page_needs_layout(struct page *page);
int page_needs_layout_boxes(struct page *page);
int page_needs_layout_for_motions(struct page *page);
void page_child_tree_settle(struct page *page);
uint64_t page_child_tree_fonts_oldest(struct page *page, uint64_t need);
uint64_t page_frames_fonts_oldest(const struct page *page);
void page_child_tree_release(struct page *page);
void page_child_tree_mark_images(struct page *page, struct page_image_marks *marks);
int page_child_tree_make(struct page *page, struct dom_document *document, struct css_engine *engine, int width, int height, layout_unit scroll_x, layout_unit scroll_y,
    const struct layout_transition *transition, int apart, struct page_child_tree **made, int *built);
struct page_child_tree *page_child_tree_find(const struct page *page, const struct dom_document *document);
void page_child_tree_unref(struct page_child_tree *record);
void page_frames_settle(struct page *page, struct dom_document *document);
void page_frame_why(struct page *page, const struct dom_document *document, uint64_t serial, int width, int height, layout_unit scroll_x, layout_unit scroll_y);
unsigned page_frame_why_better(unsigned bits, unsigned best);
void page_child_verify(struct page *page, struct dom_document *document, struct css_engine *engine, struct layout_tree *tree, int width, int height, layout_unit scroll_x, layout_unit scroll_y);

/* The user's input and the focus (input.c). */
int page_mouse_menu(struct page *page, const struct page_pointer *pointer, int *canceled);
int page_wheel_event(struct page *page, const struct page_pointer *pointer, int cancelable, int *canceled);

/*
 * A touch pad's scroll gesture in the page: its beginning with its first move, which tells the page of it as a turn of the
 * wheel the page may stop (page->pad_turns says it did) unless a frame there was told (tells is 0); and a move of it, less
 * what the page has heard of already, for a turn of the wheel at the gesture's place (1, or 0 when nothing is left of it).
 */
int page_pad_begin(struct page *page, uint32_t gesture, const struct page_pointer *pointer, int tells);
int page_pad_move(struct page *page, double delta_x, double delta_y, struct page_pointer *turn);
int page_wheel_turn(struct page *page, const struct page_pointer *pointer, int zooms, int *canceled, int *scrolled, int *zoomed);
int page_pointer_mouse(struct page *page, int what, const struct page_pointer *pointer, int *canceled);
int page_pointer_capture(void *context, struct dom_element *element, int32_t id, int op, int *answer);
int page_pointer_touch(struct page *page, int what, uint32_t contact, const struct page_pointer *pointer, unsigned *actions);
int page_pointer_compat(struct page *page, int what, uint32_t contact, const struct page_pointer *pointer, int *canceled);
void page_pointer_drag(struct page *page, struct dom_element *slider);
/* Tells whether a node is in a document the page still shows. */
int page_pointer_shows(struct page *page, const struct dom_node *node);
struct dom_node *page_pointer_holder(struct page *page);	/* The element that captures the mouse or was asked to, or NULL. */
int page_pointer_slid(const struct page *page, uint32_t contact);
void page_pointer_put_away(struct page *page);
/* Takes the state of the mouse's place (:hover) to the elements around a node (NULL: none). */
void page_hover_set(struct page *page, struct dom_node *target);
/* What comes under a mouse that stays (over.c): notes a round, takes the time that came, and tells the next one (UINT64_MAX: none). */
void page_over_note(struct page *page, double scroll_y, int layouts);
int page_over_take(struct page *page);
uint64_t page_over_next(struct page *page, int layouts);
/* Around the mouse's events: lets the last crossing's own layout go by, and notes that the page knows what is under the mouse. */
void page_over_absorb(struct page *page);
void page_over_told(struct page *page);
/* Takes :active to the elements around a pressed node, or to it alone (only, as Space presses it); NULL: nothing is pressed. */
void page_active_set(struct page *page, struct dom_node *target, int only);
/* Drops the elements the page no longer shows from its chains, and their states. */
void page_user_sweep(struct page *page);
/*
 * Gives the states of the focus to the elements around the focused one (NULL: none), and takes them from the ones that had them:
 * :focus-within to all of them, :focus to it and the hosts of the shadow trees it is in (whole; not when it only stands for a part
 * of it), and :focus-visible to it (visible).  While none is focused, the elements around both the one before and the one the
 * focus goes to (coming, NULL: none) keep :focus-within.
 */
void page_focus_set(struct page *page, struct dom_element *focused, int whole, int visible, struct dom_element *coming);
void page_pointer_click(const struct page *page, uint32_t contact, struct bind_pointer *pointer);
unsigned page_touch_action(struct page *page, int x, int y);
int page_touch_actions_find(const struct layout_tree *tree);
int page_frames_touch_actions(const struct page *page);
/* The element under a point (deep: in the document of the iframe it is in); NULL where that document is a blank one whose context is not made yet (nothing in it listens). */
struct dom_node *page_input_element_at(struct page *page, int x, int y, int deep);
/*
 * The element under a point, in the document of the iframe it is in.  *blank: the point is in a blank document whose
 * context is not made yet, where nothing listens (the element is its iframe, which stands for it).  A press (make)
 * makes that context first.  Returns 0, or ENOMEM.
 */
int page_input_target_at(struct page *page, int x, int y, int make, struct dom_node **target, int *blank);
/*
 * The element under a point within one shown document, without entering its iframes; outside the document's box, or
 * where no box is under the point, the document's root element (NULL when it has none).
 */
struct dom_node *page_input_target_in_document(struct page *page, struct dom_document *document, int x, int y);
struct bind_window *page_input_window(struct page *page, const struct dom_node *node);
int page_key_letter(const char *key, const char *code);
void page_input_frame_point(struct page *page, const struct dom_node *target, int x, int y, struct bind_mouse *mouse);
/* Tells whether a node is a disabled form control (a fieldset is not one) or in one, in the flat tree: the user's mousedown, mouseup and click do not reach it. */
int page_input_disabled_around(const struct dom_node *node);
int page_input_disabled_at(const struct dom_node *node);
int page_key_event(struct page *page, const char *type, const struct bind_key *key, int *canceled);
int page_focus_at(struct page *page, const struct page_pointer *pointer);
int page_focus_pressed(struct page *page, const struct page_pointer *pointer);
const struct bind_origin *page_document_origin(const struct page *page, const struct dom_document *document);
int page_list_box_press(struct page *page, const struct page_pointer *pointer);
int page_list_box_release(struct page *page, int canceled);
int page_select_changed(struct page *page, struct dom_element *select);
int page_option_shown(struct page *page, const struct dom_node *row);
int page_option_choosable(struct page *page, const struct dom_node *row);
#define PAGE_SELECT_NEXT	0
#define PAGE_SELECT_PREVIOUS	1
#define PAGE_SELECT_FIRST	2
#define PAGE_SELECT_LAST	3
struct dom_element *page_select_step(struct page *page, struct dom_element *select, struct dom_element *from, int how);
struct dom_element *page_select_skip(struct page *page, struct dom_element *select, struct dom_element *from, int direction, long rows);
struct dom_element *page_select_typeahead(struct page *page, struct dom_element *select, struct dom_element *from, const char *text);
int page_select_key(struct page *page, const char *key, const char *text, unsigned modifiers, int *handled);
int page_select_typed(struct page *page, const char *text, size_t *length, int *repeated);
int page_select_label_begins(const struct dom_element *option, const uint16_t *typed, size_t length);

/* The bubble of an invalid control's message (bubble.c). */
int page_bubble_shown(const struct page *page);
int page_bubble_open(void *context, struct dom_element *element, const uint16_t *units, size_t length);
void page_bubble_close(struct page *page);
void page_bubble_key(struct page *page, const char *key, int pressed, int *taken);
void page_bubble_place(struct page *page);
int page_bubble_paint(struct page *page);
void page_bubble_release(struct page *page);

/* The picker of a select shown as a menu list (picker.c). */
int page_picker_shown(const struct page *page);
int page_picker_open(struct page *page, struct dom_element *select);
int page_picker_close(struct page *page, int commit);
void page_picker_place(struct page *page);
int page_picker_paint(struct page *page);
int page_picker_key(struct page *page, const char *key, const char *text, unsigned modifiers, int pressed, int *taken);
void page_picker_release(struct page *page);
void page_picker_clear(struct page *page);
int page_picker_busy(const struct page *page);
int page_picker_hit(const struct page *page, int x, int y);
int page_picker_button(struct page *page, const struct page_pointer *pointer, int pressed, int *taken);
int page_picker_move(struct page *page, const struct page_pointer *pointer, int *taken);
int page_picker_wheel(struct page *page, const struct page_pointer *pointer, int *taken);
int page_picker_touch(struct page *page, int kind, uint32_t contact, const struct page_pointer *pointer, int *taken);
int page_picker_press_default(struct page *page, const struct page_pointer *pointer);
int page_picker_scroll_range(struct page *page, const struct page_pointer *pointer, struct page_scroll_state *state);
int page_picker_scroll_by(struct page *page, double delta_y);
void page_picker_reveal_row(struct page_picker *picker, long index);

/* The suggestions of an input's datalist (suggest.c), shown by the picker. */
void page_suggest_edited(struct page *page, struct dom_element *element);
int page_suggest_click(struct page *page, struct dom_element *element);
int page_suggest_arrow(struct page *page, struct dom_element *element, int *handled);
int page_suggest_date(struct page *page, struct dom_element *element);
int page_suggest_sync(struct page *page);
void page_suggest_forget(struct page *page, const struct dom_element *element);
void page_suggest_dismiss(struct page *page);
void page_suggest_free(struct page_suggest *suggest);
void page_suggest_release(struct page *page);
int page_suggest_key(struct page *page, const char *key, unsigned modifiers, int pressed, int *taken);
long page_suggest_row_at(const struct page *page, int x, int y);
void page_suggest_highlight(struct page *page, long row);
int page_suggest_accept(struct page *page, long row);
int page_suggest_layout(struct page *page, struct layout_tree *tree, const struct css_style *style, float zoom, layout_unit view_width,
    layout_unit below, layout_unit above, layout_unit field, layout_unit *width, layout_unit *height, int *upward);
void page_suggest_view(struct page *page);

/* The text control's value replaced whole by a choice of the person's, as one edit undo takes back (form.c). */
int page_control_replace_value(struct page *page, struct dom_element *element, const uint16_t *units, size_t length);

/* The calendar of a date or time input, which suggestions do not come before (calendar.c). */
int page_calendar_show(struct page *page, struct dom_element *element);

/* The calendar of a date or time input (calendar.c), drawn and placed by the picker. */
int page_calendar_open(struct page *page, struct dom_element *element);
int page_datetime_set(struct page *page, struct dom_element *element, const uint16_t *units, size_t length);
int page_datetime_indicator(struct page *page, struct dom_element *element, const struct page_pointer *pointer, int *on);
void page_calendar_fill(struct page_calendar *calendar, const struct dom_element *element);
void page_calendar_free(struct page_calendar *calendar);
int page_calendar_ready(const struct page *page);
int page_calendar_layout(struct page *page, struct layout_tree *tree, const struct css_style *style, float zoom, layout_unit room, layout_unit *width, layout_unit *height);
int page_calendar_key(struct page *page, const char *key, unsigned modifiers);
void page_calendar_press(struct page *page, const struct page_pointer *pointer);
int page_calendar_release(struct page *page, const struct page_pointer *pointer);
void page_calendar_hover(struct page *page, const struct page_pointer *pointer);
int page_calendar_wheel(struct page *page, const struct page_pointer *pointer);
int page_calendar_touch(struct page *page, int kind, const struct page_pointer *pointer);
int page_calendar_press_default(struct page *page, const struct page_pointer *pointer, struct dom_element *element);
int page_list_box_drag(struct page *page, const struct page_pointer *pointer);
int page_list_box_scroll(struct page *page);
void page_list_bar_press(struct page *page, const struct page_pointer *pointer);
void page_list_bar_drag(struct page *page, const struct page_pointer *pointer);
void page_list_bar_release(struct page *page);
/*
 * The resize grip of an element (grip.c): the main button's press on it (taken: the press is the grip's), the drag that
 * resizes the element, and the release.
 */
int page_grip_press(struct page *page, const struct page_pointer *pointer, int *taken);
int page_grip_drag(struct page *page, const struct page_pointer *pointer, int *taken);
void page_grip_release(struct page *page);
int page_range_press(struct page *page, const struct page_pointer *pointer);
int page_range_drag(struct page *page, const struct page_pointer *pointer);
int page_range_release(struct page *page);
int page_range_held(struct page *page);
int page_range_touch_down(struct page *page, struct page_pointer_state *state, const struct page_pointer *pointer);
int page_range_touch_move(struct page *page, struct page_pointer_state *state, const struct page_pointer *pointer);
int page_range_touch_up(struct page *page, struct page_pointer_state *state);
unsigned page_range_pan(struct page *page, const struct dom_element *element, int x, int y);
int page_range_key(struct page *page, const char *key, unsigned modifiers, int *handled);

/*
 * The fields of a date or time input (datetime.c): their keys, Tab among them, the field a focus or a press makes
 * current, and the end of typing when the focus leaves them.
 */
int page_datetime_key(struct page *page, const char *key, const char *text, unsigned modifiers, int *handled);
int page_datetime_tab(struct page *page, int backward, int *moved);
void page_datetime_enter(struct page *page, struct dom_element *element, int backward);
int page_datetime_leave(struct page *page, struct dom_element *element);
int page_datetime_finish(struct page *page, struct dom_element *element);
int page_datetime_press(struct page *page, struct dom_element *element, const struct page_pointer *pointer, int *taken);
int page_radio_key(struct page *page, const char *key, unsigned modifiers, int *handled);
int page_close_key(struct page *page, const char *key, unsigned modifiers, int *handled);
int page_focus_move(struct page *page, int backward, int *left);
int page_focus_any(struct page *page);
int page_focus_field(struct page *page, const char *token);
int page_focus_control(struct page *page, struct dom_element *element);
int page_focus_drag(struct page *page, struct dom_element *element);
int page_window_focus(struct page *page, int focused);

/* What the keys type in kana input (BROWSER_TEXT_MODE_KANA), and telling the page of it. */
#define PAGE_TEXT_MODE_KANA	1U
void page_text_mode(struct page *page, unsigned mode);
struct dom_element *form_caret_block(struct page *page);
/* Before the styles are looked at: the states of the focus follow what left the page or moved in it since they were given. */
void page_focus_settle(struct page *page);
void page_focus_node_removed(struct page *page, struct dom_node *node);
int page_focus_frame(struct page *page, struct dom_element *element);
int page_focus_leave_frame(struct page *page, struct dom_element *element, int backward, int *left);
void page_focus_frame_gone(struct page *page, const struct dom_element *element);
void page_focus_drop(struct page *page);
int page_frame_focus(struct page *page, int held, int focused);
int page_focus_fixup(struct page *page, int *moved);
void page_autofocus_init(struct page *page);
void page_autofocus_release(struct page *page);
int page_autofocus_flush(struct page *page, int *moved);
void page_set_nested(struct page *page);
struct dom_element *page_focused_host(void *context, struct dom_document *document);
int page_press_extends(void *context, const struct dom_node *node);
struct dom_element *page_focused_element(struct page *page);
struct dom_document *page_focused_document(struct page *page);
struct dom_element *page_document_body(const struct dom_document *document);
uint32_t page_compose_session(struct page *page);
int page_focus_host(void *context, struct dom_element *element, int how);
int page_page_transition(struct page *page, const char *type, int persisted);
/*
 * Fires pageswap before the page is left for next (session history type 0 push, 1 replace, 2 reload, 3 traverse;
 * shared: same origin).  With transition the event gives a view transition, and *live tells whether it was not skipped.
 */
int page_page_swap(struct page *page, struct page *next, int type, int shared, int transition, int *live);
/* Settles the view transition pageswap gave, once the old state is taken (failed: it could not be). */
int page_page_swap_done(struct page *page, int failed);
int page_set_visible(struct page *page, int visible);
void page_start_hidden(struct page *page);
int page_unload(struct page *page);
int page_close(struct page *page);
int page_activate_focused(struct page *page, int space, struct wb_buffer *href, int *found);
int page_space_press(struct page *page);
int page_space_release(struct page *page);
int page_click_activate(struct page *page, const struct page_pointer *pointer, struct wb_buffer *href, int *follow);
int page_link_click_apart(struct page *page);
int page_mouse_click(struct page *page, const struct page_pointer *pointer, int *canceled);
int page_focus_pressable(struct page *page);
int page_focus_rect(struct page *page, struct layout_rect *rect);
int page_needs_paint(const struct page *page);
int page_paint_kept(const struct page *page);
void page_paint_skip(struct page *page);
int page_paint_focus(struct page *page);

/* Forms (form.c). */
int page_is_editing(struct page *page);
int page_edit_key(struct page *page, const char *key, const char *code, const char *text, unsigned modifiers, int *handled);
int page_editing_key(struct page *page, const char *key, int letter, const char *text, unsigned modifiers, int *handled);
int page_activate_control(struct page *page, struct dom_element *element, int implicit, struct wb_buffer *href, int *found, int *handled);
int page_text_press(struct page *page, struct dom_element *element, const struct page_pointer *pointer);
int page_text_drag(struct page *page, const struct page_pointer *pointer);
int page_text_scroll(struct page *page);
int page_text_release(struct page *page, const struct page_pointer *pointer);
void page_text_forget(struct page *page);
int page_caret_to_end(struct page *page);
int page_text_enter(struct page *page);
void page_textarea_reveal(struct page *page, struct dom_element *element);
int page_paint_caret(struct page *page);
int page_paint_caret_in(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document);
int page_paint_frame_focus(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document);
void page_scroll_shown_note(struct page *page, struct dom_node *scroller);
void page_scroll_shown_expire(struct page *page);
int page_scroll_mark_state(const struct page *page);
int page_scroll_mark_place(layout_unit width, layout_unit height, layout_unit document_height, layout_unit scroll_y, struct paint_item *mark);
int page_paint_scroll_shown(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document);
struct dom_element *page_text_element(struct page *page);
struct dom_element *page_compose_element(struct page *page);
int page_compose(struct page *page, const char *text, int begin, int cursor);

/* What the focused control is for, for an input method (the numbers are text-input-v3's purposes and hints). */
#define PAGE_PURPOSE_NORMAL	0
#define PAGE_PURPOSE_DIGITS	2
#define PAGE_PURPOSE_NUMBER	3
#define PAGE_PURPOSE_PHONE	4
#define PAGE_PURPOSE_URL	5
#define PAGE_PURPOSE_EMAIL	6
#define PAGE_PURPOSE_PASSWORD	8
#define PAGE_PURPOSE_PIN	9
#define PAGE_HINT_HIDDEN	0x40U
#define PAGE_HINT_SENSITIVE	0x80U
#define PAGE_HINT_MULTILINE	0x200U
int page_compose_context(struct page *page, struct wb_buffer *text, size_t *caret, int *purpose, unsigned *hints);
int page_commit_text(struct page *page, const char *text, uint32_t before, uint32_t after);
void page_compose_end(struct page *page, struct dom_element *element);
int page_compose_commit(struct page *page, struct dom_element *element);
int page_edit_commit(struct page *page, struct dom_element *element);
int page_compose_settle(struct page *page);
int page_text_units(const char *text, int lines, struct wb_units *units);

/* The events an undo or a redo of an editing host's edit fires, and the caret shown after it (editing.c). */
int page_editing_history_before(struct page *page, struct dom_element *host, const char *input_type, int *canceled);
int page_editing_history_input(struct page *page, struct dom_element *host, const char *input_type);

/* An input method in an editing host (editing.c). */
struct dom_element *page_editing_host(struct page *page);
int page_process_key(struct page *page, const char *type);
int page_editing_compose(struct page *page, const char *text, int begin, int cursor);
void page_editing_context(struct page *page, struct dom_element *host, struct wb_buffer *text, size_t *caret);
int page_editing_delete(struct page *page, uint32_t before, uint32_t after);
int page_editing_commit(struct page *page, const char *text);
int page_editing_end(struct page *page, int how);
int page_editing_caret(struct page *page, struct layout_rect *rect, int *placed);
int page_editing_press_ends(struct page *page, int x, int y);
struct dom_element *page_editing_host_of_node(const struct dom_node *node);
int page_selection_allows(const struct css_style *style, const struct dom_node *node);
int page_editing_selection(struct page *page, struct dom_element *host, struct wb_units *text, struct dom_node **start, uint32_t *start_offset, struct dom_node **end, uint32_t *end_offset);
int page_editing_cut(struct page *page, struct dom_element *host, int script);
int page_editing_paste(struct page *page, struct dom_element *host, const struct bind_clipboard_data *data);
int page_editing_drop(struct page *page, struct dom_element *host, const struct bind_clipboard_data *data);
int page_editing_drag_out(struct page *page, struct dom_element *host);
struct dom_element *page_editing_target_host(struct page *page, const struct dom_document *document);
int page_editing_exec_edit(struct page *page, struct dom_element *host, int edit, int *done);
int page_editing_exec_insert_text(struct page *page, struct dom_element *host, const struct wb_units *text, int *done);
int page_editing_exec_insert_html(struct page *page, struct dom_element *host, const struct wb_units *html, int *done);

/* Selecting with the pointer (selecting.c). */
int page_selecting_press(struct page *page, const struct page_pointer *pointer, const struct dom_element *focus);
int page_selecting_drag(struct page *page, const struct page_pointer *pointer);
int page_selecting_release(struct page *page, const struct page_pointer *pointer);
/* The text and HTML of the document node is of, as a copy would give them: *some is 1 when there is text, and the caller releases data then. */
int page_selection_forms(struct page *page, struct dom_node *node, struct bind_clipboard_data *data, int *some);
/* Tells whether the point of the page is in the selection of node's document, whoever made it. */
int page_selection_holds(struct page *page, struct dom_node *node, int x, int y, int *holds);
/* Tells whether the press that clicks a node selected text there (1 in *made); 0, or an errno. */
int page_selecting_made(struct page *page, struct dom_node *node, int *made);
void page_selecting_forget(struct page *page);
int page_selecting_scroll(struct page *page);	/* Takes the due step of a drag's scroll: 0, or an errno. */
int page_menu_press(struct page *page, const struct page_pointer *pointer);
void page_set_drag_text(struct page *page, int (*drag_text)(void *context, struct page *page, const struct bind_clipboard_data *data), void *context);

/*
 * Dragging over the page and dropping into it (drag.c).  forms are those of
 * the view's own drag, and *action is the BROWSER_DRAG_* a drop at the
 * pointer would carry out.  The page hears the events of the drag over it;
 * page_drag_leave fires dragleave at what the drag was over.  own is that of
 * the view's own drag, and not that of one from outside.
 */
int page_drag_over(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, int own, unsigned *action);
int page_drag_leave(struct page *page);
int page_drag_drop(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, int own, unsigned *action);

/*
 * A drag from outside (drag.c): its types when it comes over the page (a new
 * drag; *taken says the page can be given one of them), and what was dropped
 * (the same drag, its data now readable).  page_drag_type gives the page's type
 * of a program's name of one, or NULL for a type it is not given.
 */
int page_drag_offer_types(struct page *page, const char *const *types, size_t count, int *taken);
int page_drag_offer_items(struct page *page, const struct browser_clipboard_item *items, size_t count);
/*
 * The files dropped, in place of items: read from now on off the page's thread,
 * and the drop that follows waits for them.  page_drag_ready tells that it may
 * be carried out, and page_drag_process carries it out.
 */
int page_drag_offer_files(struct page *page, const char *const *paths, size_t count);
int page_drag_process(struct page *page);
int page_drag_ready(const struct page *page);
const char *page_drag_type(const char *name);

/*
 * Sets where a drag of the page's goes when the pointer begins it (NULL: the
 * page begins none): the program's drag, with the data as other programs are
 * given it and the operations the source allows (BROWSER_DRAG_* together).
 * It reports an errno value when no drag began.  elements says whether
 * draggable elements are dragged too, not the selected text alone.  A page
 * set with this fires the events of its drags; page_set_drag_text is for the
 * page of a frame of another agent, which fires none.
 */
void page_set_drag_start(struct page *page, int (*drag_start)(void *context, struct page *page, const struct bind_clipboard_data *data, unsigned allowed), int elements, void *context);

/*
 * The session of a drag (drag.c).  page_drag_start starts one from node at
 * the press, with the selection's forms (NULL: a draggable element's or an
 * image's): dragstart, pointercancel, then the program's drag; *started says
 * whether the press became a drag.  page_drag_take keeps the data of the
 * selection a frame of another agent drags out, which fires no event.
 * page_drag_end ends the drag with the operation done (a BROWSER_DRAG_*) and
 * fires dragend;
 * page_drag_forget lets the session go without an event.
 * page_pointer_give_up (pointer.c) gives up the mouse's press for a drag,
 * with pointercancel.
 */
int page_drag_start(struct page *page, struct dom_node *node, const struct bind_clipboard_data *forms, const struct page_pointer *press, const struct page_pointer *pointer, int *started);
int page_drag_take(struct page *page, const struct bind_clipboard_data *forms);
int page_drag_end(struct page *page, unsigned action);
void page_drag_forget(struct page *page);
int page_pointer_give_up(struct page *page, const struct page_pointer *pointer);
/* How far the pointer may move, in pixels of the view, from a press before it drags what it is on. */
#define PAGE_DRAG_SLOP	4
/* The move of a press on a draggable element or an image drags it (drag.c): *taken says whether the press became a drag. */
int page_drag_press(struct page *page, const struct page_pointer *pointer, int *taken);
void page_compose_marks(struct page *page, struct layout_tree *tree, const struct dom_document *document);
/* The custom highlights over a tree's texts, made for one painting of it and freed after (highlight.c). */
void page_highlights_refresh(struct page *page);
int page_highlights_selection(struct page *page, struct bind_window *window, struct bind_highlight_range *range);
void page_highlights_make(struct page *page, struct css_engine *engine, struct layout_tree *tree, struct bind_window *window);
void page_highlights_release(struct layout_tree *tree);
void page_caret_block(struct page *page, struct layout_tree *tree, const struct dom_document *document);
int page_paint_editing(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document);
void page_selection_changed(void *context);

/* The highlight of selected text (0xAARRGGBB, drawn over it). */
#define PAGE_SELECTION_COLOR	0x59338fffU

/* Whether what a box holds is seen, so that a highlight or a caret may be drawn over it (editing.c). */
int page_box_seen(const struct layout_box *box);

/* The words of a text, for the keys that edit by words (word.c). */
size_t page_word_after(const struct wb_units *units, size_t offset);
void page_word_around(const struct wb_units *units, size_t offset, size_t *start, size_t *end);
size_t page_word_before(const struct wb_units *units, size_t offset);

/* Links (link.c). */
int page_link_of(struct page *page, const struct dom_node *node, struct wb_buffer *href, int *found);
int page_image_at(struct page *page, int x, int y, const struct img_bitmap **bitmap, struct wb_buffer *source);
/* The picture an <img> of the page's own document shows and the absolute URL of its source (link.c): 0, ENOENT for no such picture, or ENOMEM. */
int page_node_image(struct page *page, struct dom_node *node, const struct img_bitmap **bitmap, struct wb_buffer *source);
int page_resolve_file(const char *base, const char *href, struct wb_buffer *out);
int page_resolve_location(const char *base, const char *href, struct wb_buffer *out);
int page_document_base(struct page *page, const char **base);
int page_style_url(void *context, const struct dom_element *element, const struct vm_string *url, struct vm_string **resolved);
int page_style_base_url(void *context, const struct vm_string *base, const struct vm_string *url, struct vm_string **resolved);
int page_base_note(struct page *page);
const char *page_base_of(struct page *page, const struct dom_element *element);
void page_base_release(struct page *page);
int page_resolve_href(struct page *page, const char *href, struct wb_buffer *out);
int page_resolve_href_url(struct page *page, const char *href, struct wb_buffer *out);
int page_url_blank(const char *text);
int page_icon_start(struct page *page);
void page_icon_cancel(struct page *page);
int page_may_open(const char *base, const char *href);
int page_data_target(const char *base, const char *href);
int page_resolve_document(const char *base, const char *href, struct wb_buffer *out);
int page_reference_local(struct dom_document *document, const char *text, size_t length);
int page_record_visited(struct page *page, const struct wb_buffer *url);
void page_images_init(struct page *page);
int page_images_fetch_deferred(struct page *page);
void page_set_loader(struct page *page, struct net_loader *loader);
void page_set_wake(struct page *page, void (*wake)(void *context), void *context);
void page_wake(struct page *page);
void page_set_thread_client(struct net_loader_client *client);
struct net_loader_client *page_client(const struct page *page);
void page_set_instance(struct page *page, struct browser_instance *instance);
struct browser_instance *page_instance(struct page *page);
struct net_cookie_jar *page_cookies(struct page *page);
int page_note_location(struct page *page, const char *location);
int page_load_bytes(struct page *page, const unsigned char *bytes, size_t length, const char *location, const char *mime, size_t mime_length);
int page_load_worker(struct page *page, const char *url, const struct bind_origin *origin, int insecure);
/*
 * Loads and runs the module script a worker was given (its text; mime is its
 * Content-Type; credentials is a BIND_CREDENTIALS_* for what it imports).
 * *loaded says whether it and all it imports came and linked: when not,
 * nothing ran, and the console was told why.  An exception of a script is
 * reported as any other.  headers (NULL: none) are the header lines of the
 * script's response, whose policies the script runs under.  Returns 0, ENOMEM
 * or VM_TERMINATED.
 */
int page_run_worker_module(struct page *page, const char *url, const uint16_t *units, size_t length, const char *mime, int credentials, const char *headers, int *loaded);
int page_load_begin(struct page *page, const unsigned char *bytes, size_t length, const char *location, const char *mime, size_t mime_length, int *finish);
int page_load_finish(struct page *page);
int page_load_start(struct page *page, const unsigned char *bytes, size_t length, const char *location, const char *mime, size_t mime_length, int *pieces);
int page_load_feed(struct page *page, size_t end);
int page_load_append(struct page *page, const unsigned char *bytes, size_t length);
int page_load_pieces(const unsigned char *bytes, size_t length, const char *mime, size_t mime_length);
int page_load_end(struct page *page);
void page_load_abort(struct page *page);
int page_net_create(struct net_cookie_jar *jar, struct net_cache *cache, void (*notify)(void *context), void *context, struct net_loader **loader);
void page_net_destroy(struct net_loader *loader);
size_t page_net_pending(const struct net_loader *loader);
void page_net_wait(struct net_loader *loader, int timeout);
void page_net_process(struct net_loader *loader);
int page_net_is_remote(const char *location);
int page_net_fetch(struct net_loader *loader, const char *location, int kind, const char *referrer, int policy, const struct net_send *cookies, page_request_done done, void *context, struct net_request **request);
int page_net_fetch_send(struct net_loader *loader, const char *location, int kind, const struct net_send *send, page_request_done done, void *context, struct net_request **request);
int page_net_fetch_send_progress(struct net_loader *loader, const char *location, int kind, const struct net_send *send, page_request_done done, net_request_progress progress, void *context, struct net_request **request);
void page_cookie_send(struct page *page, const char *initiator, struct net_send *send);
void page_window_cookie_send(struct page *page, struct bind_window *window, struct net_send *send);
void page_cookie_unwatch(struct page *page);
const char *page_cookie_initiator(struct page *page);
const char *page_cookie_site_of(struct wb_buffer *out, const char *own, const char *lines, size_t length);
int page_cookie_context(struct page *page, struct bind_window *window, const struct net_url *url);
/* The origins of the documents of a window and of those that embed it, nearest first, each ended by LF (frame-load.c). */
int page_window_ancestor_origins(struct page *page, struct bind_window *window, struct wb_buffer *out);
/*
 * The partition of a window's storage (frame-load.c): "1" for a top-level window and one whose embedding documents
 * are all of its site, else "3:" and the top-level document's site ("3:file://" for a local file); empty for a window
 * of an opaque origin.  *opaque is 1, and nothing is written, when another site's document embeds it and the top-level
 * one has no site of its own to name.  Returns 0, ENOENT when the way up is cut, or ENOMEM.
 */
int page_window_partition(struct page *page, struct bind_window *window, struct wb_buffer *out, int *opaque);
/*
 * The name a window's IndexedDB is kept under (indexed-key.c): its origin, and '^' with the top-level site when another
 * site's document embeds it.  *memory is 1 for a key that may not reach the disk.  Returns 0, EACCES (an opaque
 * origin), ENOENT (the way up is cut) or ENOMEM; out is empty on failure.
 */
int page_window_indexed_key(struct page *page, struct bind_window *window, struct wb_buffer *out, int *memory);
/* The key from an origin and a top-level site (NULL: every embedding document is of the origin's site). */
int page_indexed_key_text(const char *origin, const char *top_site, struct wb_buffer *out);
int page_referrer_send(struct page *page, struct bind_window *window, struct wb_buffer *text, struct net_send *send);
int page_post_fill(struct net_send *send, struct wb_buffer *headers, const char *content_type, const unsigned char *body, size_t body_length, const char *origin);
int page_set_referrer(struct page *page, const char *referrer, int policy, const char *url);
int page_document_set_referrer(struct page *page, struct dom_document *document, const char *referrer, int policy, const char *url);
int page_referrer_text(struct page *page, struct wb_buffer *text);
void page_net_cancel(struct net_request *request);
int page_net_result(const struct net_request *request, const unsigned char **bytes, size_t *length, const char **url);
const char *page_net_reason(const struct net_request *request);
int page_load_images(struct page *page);
void page_images_lazy_check(struct page *page);
void page_images_note_list(struct page *page);
void page_images_tiers_check(struct page *page);
int page_images_next_frame(const struct page *page, double *due);
void page_images_move(struct page *page);
void page_images_still(struct page *page);
void page_set_viewport(struct page *page, int width, int height);
/* Tells the page the device pixels in a CSS pixel (its lengths are laid out in them, its scripts see the viewport divided by it). */
void page_set_device_scale(struct page *page, double scale);
void page_set_color_scheme(struct page *page, int dark);
/* Tells the page whether the program's window is fullscreen (page.c). */
void page_set_window_fullscreen(struct page *page, int fullscreen);
/* Tells the page the screen's size in CSS pixels (0 and 0 when not known): its device-width media queries and its scripts' screen see it. */
void page_set_screen(struct page *page, int width, int height);
void page_set_fonts(struct page *page, const struct text_font_paths *paths);
void page_set_font_companions(struct page *page, const struct text_font_companions *companions);
void page_set_frames_presented(struct page *page, int presented);
void page_set_images_defer(struct page *page, int defer);
void page_set_yield(struct page *page, int (*yield)(void *context), void *context);
int page_yield(void *context);
void page_frame_presented(struct page *page);
int page_frame_count(void *context, uint64_t *count);
int page_sticky_sync(struct page *page, layout_unit scroll_y);
void page_set_scroll(struct page *page, double x, double y, int user);

/* The geometry and the selectors of scripts (geometry.c). */
struct css_engine *page_selector_engine(void *context);
void page_user_states_settle(void *context);
int page_grid_tracks(void *context, struct dom_node *node, int columns, struct wb_vector *sizes, int *leading, int *repeats, int *found);
int page_node_box(void *context, struct dom_node *node, struct bind_box *box);
int page_node_size(void *context, struct dom_node *node, unsigned axes, struct bind_box *box);
int page_node_scroll_box(void *context, struct dom_node *node, struct bind_box *box);
int page_node_local_point(void *context, struct dom_node *node, double *x, double *y);
int page_node_svg_matrix(void *context, struct dom_node *node, double near[6], double screen[6], double box[4]);
int page_node_svg_text(void *context, struct dom_node *node, struct bind_svg_chars *chars);
int page_intersections(void *context, struct dom_document *document, struct dom_node *root, const struct bind_margins *margins, const struct bind_margins *scroll_margins, double root_rect[4], int *root_given, struct bind_intersection *items, size_t count);
/* What of an iframe's content the top-level viewport shows, in the frame's viewport (left, top, right, bottom; *any 0: none of it). */
void page_frame_seen(struct page *page, const struct dom_element *element, double edges[4], int *any);
/* Takes what of its viewport the top-level viewport shows (a page a frame of another agent shows). */
void page_set_frame_seen(struct page *page, const double edges[4], int any);
/* Asks the observers of the frames below a window to measure again (what: PAGE_OBSERVERS_*). */
#define PAGE_OBSERVERS_LAYOUT	0	/* the page was laid out: every window's observers */
#define PAGE_OBSERVERS_CHANGED	1	/* a window's document changed: the observers of the windows below it */
#define PAGE_OBSERVERS_SCROLLED	2	/* a window's document or an element scrolled: the IntersectionObservers below it that the scroll moves */
#define PAGE_OBSERVERS_SEEN	3	/* what the top-level viewport shows of the page changed: those of every window */
void page_observers_note(struct page *page, struct bind_window *from, int what);
void page_frames_note(void *context, struct bind_window *window, int what);
/* Tells whether an animation frame of a window below the page's waits for a present. */
int page_frames_waiting(struct page *page);
/* Finds the element that is to stay where it is in the viewport while the page is laid out again. */
void page_auto_anchor(struct page *page, struct page_anchor *anchor);
/* Moves the page's scroll by as much as the layout made since moved that element; its scroll event is due. */
void page_auto_hold(struct page *page, const struct page_anchor *anchor);
/* Judges which elements with content-visibility auto are near the viewport (only the ones not judged yet when new_only); returns 1 when the page is to be laid out again. */
int page_auto_judge(struct page *page, int new_only);
/* Keeps the sizes the elements with content-visibility auto have with their content laid out. */
void page_auto_remember(struct page *page);
/* Tells whether a node without a box is in the content that content-visibility auto skips, and is drawn when that is shown. */
int page_auto_shown(struct page *page, const struct dom_node *node);
/* Has the content a node is in shown where content-visibility auto skips it. */
void page_auto_reveal(void *context, struct dom_node *node);
/* Tells the window how much waits to come near the viewport, so that a scroll asks for a rendering update. */
void page_publish_waiting(struct page *page);
/* Tells whether a node of the page's own document has a box in the layout, by the box index (the layout must be current). */
int page_node_has_box(struct page *page, const struct dom_node *node);
/* Reports whether an iframe element currently has a visible non-empty box and its dimensions. */
void page_frame_box_state(struct page *page, const struct dom_node *node, int *visible, layout_unit *width, layout_unit *height);
/* Tells whether a node's box in the last layout shows a picture at a density (0 when no layout stands to tell). */
int page_node_shows(struct page *page, const struct dom_node *node, const struct img_bitmap *image, float density);
/* Tells whether an element of the page whose animation only turns may be in sight (0: hidden, or far out of the view; CSS_MOTIONS_SEEN_UNSURE; a css_motions_mark test). */
int page_turn_seen(void *context, const struct dom_element *element);
int page_pseudo_box(void *context, struct dom_node *node, int pseudo, struct bind_box *box);
struct dom_node *page_hit_node(struct page *page, int x, int y, int *offset_x, int *offset_y);
struct dom_node *page_hit_node_in(struct page *page, int x, int y, int *offset_x, int *offset_y, const struct layout_tree **found, int *blank);
struct dom_node *page_hit_made_summary(struct page *page, int x, int y);
struct dom_element *page_frame_owner(struct page *page, const struct dom_document *document, int *shown);
struct dom_document *page_frame_document(struct page *page, const struct dom_element *element);
int page_frame_holds(const struct dom_element *element);
int page_frame_embeds(const struct dom_element *element);
int page_frame_tree(struct page *page, const struct dom_document *document, struct layout_tree **tree, layout_unit *left, layout_unit *top);
int page_frame_tree_at(struct page *page, const struct dom_document *document, layout_unit x, layout_unit y, struct layout_tree **tree, layout_unit *left, layout_unit *top);
int page_box_content_origin(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node, layout_unit *x, layout_unit *y);
int page_frame_rect(struct page *page, struct dom_element *element, struct layout_rect *rect);
int page_frame_view_transition(void *context, struct dom_element *element, int step);
void page_frame_removed(void *context, struct dom_element *element);
void page_object_url_leaves(void *context, struct bind_window *window, const char *url);
const struct layout_transition *page_frame_transition(struct page *page, const struct dom_document *document);
int page_frame_capture(void *context, struct dom_element *element);
int page_document_shown(const struct page *page, const struct dom_document *document);
uint64_t page_frames_generation(struct page *page);
uint64_t page_frames_generation_count(struct page *page, size_t *iframes);
int page_frame_paint(void *context, const struct dom_element *element, layout_unit width, layout_unit height, float zoom, struct paint_frame **out);
void page_frames_collect_hidden_paint(struct page *page, const struct paint_list *list);
void page_frames_check_pixels(struct page *page, const struct paint_list *list);
int page_node_rects(void *context, struct dom_node *node, struct bind_rect *rects, size_t max, size_t *count);
int page_paint_candidates(void *context, const struct dom_document *document, double scroll_x, double scroll_y, double width, double height, double largest, struct wb_vector *list, int *waiting);
int page_layout_waiting(void *context, const struct dom_document *document);
int page_caret_rect(void *context, struct dom_node *node, uint32_t offset, int painted, struct bind_rect *rect);
int page_position_at(void *context, struct dom_node *root, double x, double y, struct dom_node **node, uint32_t *offset);
int page_text_rects(void *context, struct dom_node *node, uint32_t start, uint32_t end, struct bind_rect *rects, size_t max, size_t *count);
int page_view_transition(void *context, int step);
/* The most names a view transition takes and the most memory its pictures of the old state hold (more: it is skipped). */
#define PAGE_TRANSITION_NAMES_MAX	256U
#define PAGE_TRANSITION_BYTES_MAX	((size_t)64U << 20)
int page_view_transition_capture(struct page *page, const struct layout_tree *tree, struct layout_transition *transition);
/* The most milliseconds from pageswap to the reveal of a transition across documents (after them: it is skipped). */
#define PAGE_TRANSITION_REVEAL_MS	4000U
/* A name of a transition as it is carried across documents: the text of no heap, the old state's rectangle, map, declarations and picture. */
struct page_carried_name {
	uint16_t *name;
	size_t name_length;
	uint16_t *classes;
	size_t classes_length;
	int is_root;
	struct layout_rect old_rect;
	double old_map[9];
	char *look;
	char *old_backdrop;
	struct paint_picture *old_image;
};
/* What a transition takes from the document left to the one shown after it, held by the view meanwhile. */
struct page_transition_carried {
	struct page_carried_name *names;
	size_t count;
	/* The viewport it was taken in, and when pageswap was about to be fired (milliseconds of the monotonic clock). */
	int width;
	int height;
	uint64_t began;
};
/* Takes the page's transition (its old state taken) into *out and ends it: ENOENT when it has none, ENOMEM. */
int page_transition_carry(struct page *page, struct page_transition_carried **out);
/* Gives the page a carried transition, which is released whatever is returned (ENOMEM). */
int page_transition_arrive(struct page *page, struct page_transition_carried *carried);
void page_transition_carried_release(struct page_transition_carried *carried);
/* Tells at the page's first rendering update whether its carried transition is revealed, with its types; if not, it ends (bind_host). */
int page_transition_reveal(void *context, struct vm_string **types, size_t capacity, size_t *count);
/* The milliseconds left until a carried transition not revealed yet is given up (0: due), or -1 with none; expire gives a due one up (1: it did). */
int page_transition_timeout(const struct page *page);
int page_transition_expire(struct page *page);
/* Whether the document's @view-transition rule opts its navigations in, with its types (css_engine_navigation_transition). */
int page_navigation_transition(struct page *page, struct vm_string **types, size_t capacity, size_t *count);
int page_vt_pseudo_style(void *context, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
int page_view_transition_tick(struct page *page);
int page_view_transition_follow(struct page *page);
void page_view_transition_forget(struct css_motions *motions, const struct dom_document *document);
int page_view_transition_pseudo_name(void *context, const struct dom_element *element, int pseudo, struct wb_units *units);
int page_view_transition_keyframes(void *context, const struct dom_element *element, const struct vm_string *name, struct wb_units *units);
int page_view_transition_look(struct dom_document *document, struct layout_transition *transition, const struct layout_box *root, int old_state, int *changed);
int page_view_transition_rules(struct layout_transition *transition, int *changed);
void page_view_transition_rules_shown(void *context, const struct dom_document *document, const uint16_t **units, size_t *length);
/* Notes the change of the elements that have a transition running (the script's frame callback); gives how many transitions still run. */
int page_animation_tick(void *context, int *rest);
void page_animation_catch_up(void *context);
double page_animation_time(void *context);
int page_animation_elapsed(void *context, struct dom_element *element, int index, double *elapsed);
int page_css_animations(void *context, const struct dom_node *root, struct wb_vector *out);
int page_css_animation_sync(void *context, struct dom_node *root, uint32_t serial, uint32_t *revision, double *motion_time, struct css_motion_listed *out);
int page_css_animation_control(void *context, struct dom_document *document, uint32_t serial, int operation, double time, double *elapsed);
int page_css_animation_range(void *context, struct dom_element *element, uint32_t serial, int end, const uint16_t *units, size_t length);
int page_css_transition_endpoints(void *context, struct dom_document *document, uint32_t serial, struct css_style *from, struct css_style *to, const char **property);
int page_script_animation(void *context, struct dom_element *element, uint32_t id, const uint16_t *keyframes, size_t length, const struct css_animation *timing, const char *easing, double current, double rate, int state);
int page_script_animation_time(void *context, struct dom_element *element, uint32_t id, double current, int edge);
int page_transition_change(void *context, struct dom_element *element, const char *name, uint32_t *serial, double *elapsed, const uint16_t **from, size_t *length);
void page_view_transition_style(void *context, int pseudo, const struct vm_string *name, const char *text);
void page_view_transition_active(void *context, int active, struct vm_string **types, size_t count);
void page_document_size(void *context, double *width, double *height);
void page_scroll(void *context, double *x, double *y);
int page_computed_style(void *context, struct dom_element *element, struct css_style *style);
int page_cascaded_style(void *context, struct dom_element *element, struct css_style *style);
int page_custom_style(void *context, struct dom_element *element, struct css_style *style);
void page_box_index_release(struct page *page);
/* Brings the index of the boxes up to the layout just made, when that layout took boxes of the tree the index is of (else it is made again when asked). */
void page_box_index_update(struct page *page);
void page_unskipped_release(struct page *page);
void page_scroll_to(void *context, double x, double y);
int page_scroll_restore(struct page *page, int last);
void page_rendering(void *context);
int page_layout_current(struct page *page);
/* The layout of a document of the page's agent, lent to a reader (geometry.c). */
struct page_tree_lease {
	struct page_child_tree *record;
};
const struct layout_tree *page_tree_lend(struct page *page, struct dom_document *document, struct page_tree_lease *lease);
void page_tree_return(struct page *page, struct page_tree_lease *lease);
int page_restyle_standing(struct page *page);
int page_verify_size(struct page *page, const struct dom_node *node, layout_unit width, layout_unit height, unsigned axes);
int page_textarea_wrapped_value(void *context, struct dom_element *element, struct wb_units *out, int *wrapped);
const struct layout_box *page_first_box(struct page *page, const struct dom_node *node);
void page_text_lines(struct page *page, const struct dom_node *node, size_t *first, size_t *end);
int page_elements_at(void *context, double x, double y, int all, struct wb_vector *elements, struct dom_node **target);
int page_child_elements_at(void *context, struct bind_window *window, double x, double y, int all, struct wb_vector *elements, struct dom_node **target);
void page_child_document_size(void *context, struct bind_window *window, double *width, double *height);
void page_child_containers_sync(void *context, struct bind_window *window);
int page_child_containers_note(struct css_engine *engine, const struct layout_tree *tree);
void page_child_scroll_to(void *context, struct bind_window *window, double x, double y);

/*
 * The transitions and animations of a frame's document, kept by its window and run by the page that lays it out (the
 * bind_host.child_ entries).  page_frame_window gives the frame's window of a document (NULL: the page's own).
 */
struct bind_window *page_frame_window(const struct dom_document *document);
void page_child_motions(void *context, struct bind_window *window, struct css_engine *engine, int verification);
void page_child_rendering(void *context, struct bind_window *window);
void page_child_animations_sync(struct bind_motions *state, struct css_engine *engine, const struct layout_tree *layout);
void page_child_animations_hidden(struct bind_motions *state);
void page_child_motions_clock(struct page *page, struct bind_motions *state);
int page_child_animation_tick(void *context, struct bind_window *window, int *rest);
void page_child_animation_catch_up(void *context, struct bind_window *window);
void page_child_node_removed(void *context, struct bind_window *window, struct dom_node *node);
void page_scroll_limits(const struct layout_tree *tree, double width, double height, double *low_x, double *high_x, double *low_y, double *high_y);
void page_scroll_clamp(double *value, double low, double high);
void page_viewport_user_axes(const struct layout_tree *tree, int *user_x, int *user_y);
/*
 * A scroller the person moves (an element or a frame's document): where it is scrolled (x, y), how far it goes
 * (low_x..high_x, low_y..high_y, from the scroll origin) and the size it shows (width, height), in the page's pixels;
 * zoom is how many of them an element's own scroll (CSS pixels of its document) counts for (0: not an element's).
 */
struct page_scroll_state {
	double zoom;
	double x;
	double y;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double width;
	double height;

	/* page_scroll_find gave none because a scroller on the way keeps the scroll to itself (overscroll-behavior): nothing around it is to move. */
	int kept;
	/* The one that keeps it (an element, or a frame's document), when kept is set. */
	struct dom_node *keeper;
};

/* The scroller of the page's document the drawing may move, as it is now (page_roll_state): its turn (grows as another is chosen; 0: none), the program's gesture that moves it (0: none), its scroll and how far the person may move it (layout units). */
struct page_roll {
	uint32_t turn;
	uint32_t gesture;
	layout_unit y;
	layout_unit low;
	layout_unit high;
};
void page_roll_state(const struct page *page, struct page_roll *roll);
int page_user_scroll_range(const struct layout_tree *tree, const struct dom_element *element, struct page_scroll_state *state);
int page_script_scroll_range(const struct layout_tree *tree, const struct dom_element *element, struct page_scroll_state *state);
const struct layout_box *page_layout_box(struct page *page, const struct dom_node *node);
/* The scroll timelines (timeline.c). */
void page_timeline_tick(void *context, struct bind_window *window);
int page_timelines_settle(struct page *page);
int page_timelines_settle_clocks(struct page *page, int phase);
int page_child_timelines_settle(struct page *page, struct bind_window *window, const struct layout_tree *tree, double width, double height, double zoom);
void page_timelines_changed(void *context, unsigned count);
void page_child_timelines_changed(void *context, unsigned count);
int page_timeline_script(void *context, struct bind_window *window, const struct bind_timeline_query *query, struct bind_timeline_measure *measure);
struct dom_element *page_timeline_script_source(void *context, struct bind_window *window, struct dom_element *subject);
void page_timeline_table_release(struct page_timeline_table *table);
/* CSS Scroll Snap (snap.c): the person's inputs held and put on a snap position, a script's places put on one, and what rests on one kept there by a layout. */
int page_snap_settle(struct page *page, struct dom_document *document, const struct layout_tree *tree, double width, double height, double zoom);
void page_snap_forget(struct page *page);
int page_snap_limit(struct page *page, struct dom_node *scroller, const struct page_scroll_state *state, double *next_x, double *next_y);
int page_snap_range(struct page *page, struct dom_node *scroller, struct page_scroll_state *state);
int page_snap_release(struct page *page, struct dom_node *scroller, double vx, double vy);
int page_snap_key(struct page *page, struct dom_node *scroller, double delta_x, double delta_y, int way);
int page_snap_rest(void *context, struct dom_node *target);
int page_snap_place(void *context, struct dom_element *scroller, double *x, double *y, unsigned axes, int relative);
int page_snap_borrow(struct page *page, struct dom_document *document, struct page_snap_view *view);
void page_snap_return(struct page *page, struct page_snap_view *view);
void page_scroll_snapped(struct page *page, double x, double y);
/* A scroll that moves by itself (scroll-motion.c): started, taken over by a script or the person's input, and stepped each frame. */
void page_scroll_motion_to(struct page *page, struct dom_node *node, double x, double y, int kind, double input_at);
int page_scroll_motion_document(void *context, double x, double y);
void page_scroll_bound(struct page *page, double *x, double *y);
void page_scroll_motion_place(struct page *page, double x, double y, int last);
double page_scroll_goal_y(struct page *page);	/* where the page's own scroll goes (device pixels): its place, or the end of the scroll under way */
struct page_scroll_motion *page_scroll_motion_find(struct page *page, const struct dom_node *node);
void page_scroll_motion_velocity(struct page *page, const struct dom_element *element, double vx, double vy);
int page_scroll_motion_script(void *context, struct dom_element *scroller, double x, double y, int smooth);
int page_scroll_motion_step(struct page *page, double now);
int page_scroll_motion_input(struct page *page, struct dom_node *node, double delta_x, double delta_y, int gesture);
void page_scroll_motion_stop(struct page *page, struct dom_node *node);
int page_motion_step(void *context, double now);
struct dom_node *page_scroll_find(struct page *page, struct dom_node *node, double delta_x, double delta_y, struct page_scroll_state *state);
int page_scroll_move(struct page *page, struct dom_node *scroller, double delta_x, double delta_y, struct page_scroll_state *state);
int page_scroll_chain_by(struct page *page, struct dom_node *node, double delta_x, double delta_y);

/*
 * What a key scrolls by: a line, a page of the scroller, or to an end.  page_scroll_key_step names a key's (PAGE_SCROLL_NONE
 * for a key that scrolls nothing), page_scroll_step_distance how far it goes in a scroller that shows a size (an end is
 * further than any range, which holds it), and page_scroll_step scrolls the innermost scroller around a node, or around what
 * has the keys (node NULL), that can move so: 1 when one moved or a scroller keeps the scroll to itself
 * (overscroll-behavior), 0 when none can and the page's own scroll is next.  page_scroll_chain_by answers the same way.
 */
#define PAGE_SCROLL_NONE	0
#define PAGE_SCROLL_LINE_UP	1
#define PAGE_SCROLL_LINE_DOWN	2
#define PAGE_SCROLL_LINE_LEFT	3
#define PAGE_SCROLL_LINE_RIGHT	4
#define PAGE_SCROLL_PAGE_UP	5
#define PAGE_SCROLL_PAGE_DOWN	6
#define PAGE_SCROLL_TOP		7
#define PAGE_SCROLL_BOTTOM	8
int page_scroll_key_step(struct page *page, const char *key, int shift);
int page_key_edits(struct page *page, const char *key, int shift);
void page_scroll_step_distance(int step, double height, double *delta_x, double *delta_y);
int page_scroll_step(struct page *page, struct dom_node *node, int step);

/* The scroll of the page's own document where no view keeps it (a page a frame of another agent shows): moved as the person does (whether it moves; apply 0 only tells), and kept inside the document as it is laid out now. */
int page_scroll_own(struct page *page, int apply, double delta_x, double delta_y);
int page_scroll_root_kept(struct page *page, double delta_x, double delta_y);
void page_scroll_keep(struct page *page);
void page_scroll_settle(struct page *page, const struct layout_tree *tree);
void page_frame_scrolls_note(struct page *page);

/* Web Storage (storage.c): the window's calls, the release of an instance's or a view's areas, and the view's sessionStorage areas a page uses. */
const struct bind_storage_calls *page_storage_calls(void);
void page_storage_flush(struct browser_instance *instance);
void page_storage_release(struct wb_vector *areas);
/* Copies the session areas of a view into another's (the origin's only, or all when origin is NULL), under the instance's storage lock. */
int page_storage_copy_session(struct browser_instance *instance, const struct wb_vector *from, const char *origin, struct wb_vector *to);
void page_set_session_areas(struct page *page, struct wb_vector *areas);
void page_set_console(struct page *page, page_console console, void *context);

/* Says whether the program opens new windows for the page's requests (page.c). */
void page_set_window_opener(struct page *page, int opens);

/* Says whether the program can make its window fullscreen for the page's requests (page.c). */
void page_set_program_fullscreen(struct page *page, int able);

/* Gives the page's window its name (window.name), for a window the program opened for a page's request (page.c). */
int page_set_window_name(struct page *page, const char *name);

/* The program's authenticators for WebAuthn (NULL: the page has none), and the window calls that reach them (script.c). */
void page_set_authenticator(struct page *page, const struct bind_authenticator_calls *calls, void *context);
extern const struct bind_authenticator_calls page_authenticator_calls;
/* The files a page asks the program for, for an <input type=file> (file.c); page_media_type_at is link.c's table. */
void page_set_file_chooser(struct page *page, const struct page_file_calls *calls, void *context);
int page_file_open(struct page *page, struct dom_element *element);
int page_file_answer(struct page *page, uint64_t id, const char *const *paths, size_t count);
int page_files_ready(const struct page *page);
int page_files_process(struct page *page);
void page_files_abandon(struct page *page);
const char *page_file_type(const char *name);
/*
 * The reading of files off the page's thread (file.c), which the request for
 * files and a drop of files share: page_file_job_files gives what was read, in
 * the order of the paths, or the errno that stopped it, with the console told,
 * and the job keeps it until page_file_job_drop.  page_file_put puts files into
 * a file input and tells it input and change when they differ.
 */
int page_file_job_start(struct page *page, const char *const *paths, size_t count, int folder, struct page_file_job **job);
int page_file_job_done(struct page_file_job *job);
int page_file_job_files(struct page_file_job *job, const struct bind_file **files, size_t *count);
void page_file_job_drop(struct page_file_job *job);
int page_file_put(struct page *page, struct dom_element *element, const struct bind_file *files, size_t count);
int page_media_type_at(size_t index, const char **extension, const char **type);

/* What a paste now would reach: nobody, a control or an editing host that takes the plain text, or a listener of the paste event, which takes every type. */
#define PAGE_CLIPBOARD_WANTS_NOTHING	0
#define PAGE_CLIPBOARD_WANTS_TEXT	1
#define PAGE_CLIPBOARD_WANTS_ALL	2

/*
 * The clipboard (clipboard.c).  page_clipboard_command carries out a BIND_CLIPBOARD_* of the person's (not a paste) in
 * the document with the focus.  A paste takes two calls: page_clipboard_expect notes the document with the focus, and
 * page_clipboard_paste gives it the forms the program read (NULL: none), unless the focus has left it;
 * page_clipboard_wants_paste tells before what anybody there takes (a PAGE_CLIPBOARD_WANTS_*), and page_menu_edits which BROWSER_EDIT_* a menu
 * can offer now.  A cut is two as well: the command writes the
 * text, and page_clipboard_cut_finish, once the program has it, takes it out of the control when it is the text (UTF-8)
 * that is selected there still.  page_clipboard_drop forgets either (page_destroy does too).
 */
void page_set_clipboard(struct page *page, const struct page_clipboard_host *host, void *context);
int page_clipboard_command(struct page *page, int command);
int page_clipboard_wants_paste(struct page *page, int *wanted);
int page_menu_edits(struct page *page, unsigned *edits);
int page_clipboard_expect(struct page *page);
int page_clipboard_paste(struct page *page, const struct bind_clipboard_data *data);
int page_clipboard_cut_finish(struct page *page, const char *text, size_t length);
void page_clipboard_drop(struct page *page);
extern const struct bind_clipboard_calls page_clipboard_calls;

/*
 * What a press was on (clipboard.c): page_press_mark notes the element under a point of the document (*mark NULL without
 * one), page_press_marked tells whether the same one is under a point now, and page_press_mark_free lets the note go,
 * before the page does (NULL: nothing).
 */
struct page_press_mark;
int page_press_mark(struct page *page, int x, int y, struct page_press_mark **mark);
int page_press_marked(struct page *page, const struct page_press_mark *mark, int x, int y);
void page_press_mark_free(struct page *page, struct page_press_mark *mark);

/* What the clipboard does in a text control (form.c). */
int page_control_selection(struct dom_element *element, struct wb_units *units, int *kept);
int page_control_select_all(struct page *page, struct dom_element *element);
int page_list_select_all(struct page *page, int *handled);
int page_control_cut(struct page *page, struct dom_element *element, int script);
int page_control_delete(struct page *page, struct dom_element *element, int forward, int *done);
int page_control_insert_text(struct page *page, struct dom_element *element, const struct wb_units *text, int *done);
int page_control_break(struct page *page, struct dom_element *element, const char *input_type, int *done);
int page_control_insert_html(struct page *page, struct dom_element *element, const struct wb_units *html, int *done);
int page_control_paste(struct page *page, const struct dom_document *document, const struct wb_units *text);
int page_control_drops(const struct dom_element *element);
int page_control_place(struct page *page, struct dom_element *element, int x, int y, size_t *offset, int *found);
int page_control_drop(struct page *page, struct dom_element *element, size_t offset, const struct wb_units *text);
struct dom_element *page_focused_text(struct page *page);
struct dom_element *page_control_editable(struct page *page);
int page_control_history_before(struct page *page, struct dom_element *element, const char *input_type, int *canceled);
int page_control_history_input(struct page *page, struct dom_element *element, const char *input_type);
int page_control_restore(void *context, struct dom_element *element, size_t at, size_t count, const uint16_t *text, size_t length, size_t start, size_t end, int backward, uint32_t serial);

/* The undo and redo of the user's edits (history-edit.c). */
int page_history(struct page *page, struct dom_document *document, int redo, int script, int *handled);
int page_history_enabled(struct page *page, struct dom_document *document, int redo);
int page_control_types(const struct dom_element *element);
void page_set_script_time(struct page *page, page_script_time script_time, void *context);
const char *page_failure_reason(const struct page *page);
int page_image_current(void *context, struct dom_element *element, struct wb_buffer *location);
const struct img_bitmap *page_image_of(void *context, struct css_engine *css, const struct dom_element *element, const struct css_style *style, int mask_layer, float *density);
/* The picture an <image> of an svg draws, as page_load_images fetched it (images.c); NULL while it has no pixels. */
const struct img_bitmap *page_svg_image(struct page *page, const struct dom_element *element);
/* Draws again the inline svgs that have a <text>: a web font's block period ended, and text drawn as nothing shows (page/images.c). */
void page_images_fonts_shown(struct page *page);
int page_image_source_moved(struct page *page, const struct dom_element *element, const struct vm_string *attribute, const struct vm_string *old_value);

/* What an inline svg's root takes from the page's style: its color (for currentColor) and its fill and stroke (css_paint_kind and the color of each). */
struct page_svg_paint {
	uint32_t color;
	uint32_t fill;
	uint32_t stroke;
	int fill_kind;
	int stroke_kind;
	/* The engine and the svg element's own style: the SVG elements inside and the HTML inside a <foreignObject> are styled by them (both NULL for none). */
	struct css_engine *css;
	const struct css_style *style;
	/* The font the svg's text inherits (its size, weight, whether it is monospace; 0 for the defaults) and the fonts it is drawn with (NULL: text is not drawn). */
	float font_size;
	int font_weight;
	int monospace;
	/* The document's web fonts its text may draw with (0: none, an SVG image's), and the number the fonts' picks hold under (text_select_serial). */
	uint32_t font_scope;
	uint64_t font_serial;
	/* How many times the size its box shows it at an inline svg is drawn at (0 is taken as 1): a user unit is as much larger. */
	float magnify;
	struct text_system *text;
	/* The page whose SVG documents a <use> may name by URL (page_svg_resource; NULL: a use names an element of its own tree only). */
	struct page *page;
};
/* What the picture of an inline svg names by id (page_svg_style_digest). */
#define PAGE_SVG_NAMES_OUTSIDE	1	/* an id that no element of the svg answers to first */
#define PAGE_SVG_NAMES_PICTURE	2	/* an <image>'s picture, or an element of another document */
#define PAGE_SVG_NAMES_INSIDE	4	/* an id of one of its own elements, which an element before it may take */
uint64_t page_svg_style_digest(const struct dom_element *svg, const struct page_svg_paint *paint, int *kept, int *has_text, int *names);
/* A digest of what a <mask> draws and names, styled as under the box's element (owner; paint its style). */
uint64_t page_svg_definition_digest(const struct dom_element *definition, const struct dom_element *owner, const struct page_svg_paint *paint,
    int *has_text, int *names);
uint64_t page_svg_markup_digest(const struct dom_element *svg);
int page_svg_has_references(const struct dom_element *svg);
int page_svg_clip_shape(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom, struct layout_clip_shape *out);
/* Draws what of an area of a box the clipPath a url() names shows (layout_tree.clip_cover). */
int page_svg_clip_cover(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom,
    const float area[4], int pixel_width, int pixel_height, uint32_t *pixels);
/* The outline of the clipPath a url() names when it shows one path, polygon or polyline (layout_tree.clip_outline). */
int page_svg_clip_outline(void *context, const struct dom_element *element, const struct vm_string *url, float width, float height, float zoom,
    struct vec_lines *lines, int *evenodd, int *found);
/* The program of a box's filter: url() (layout_filter_lookup; context is the struct page; page/svg-filter-read.c). */
int page_svg_filter_lookup(void *context, const struct dom_element *element, const struct vm_string *url, const float box[4], const float view[2], float zoom, float scale_x, float scale_y, struct svg_filter_program **program);

/* The longest paint server id kept (the text of its url() after the #; a space stands for a reference with no id). */
#define SVG_REF_MAX		64

/* What a url()'s reference names (page/svg.c): the id kept in out (SVG_REF_MAX bytes) and the first element of an id under a node. */
void svg_ref_from_atom(char *out, struct dom_document *document, const struct vm_string *url);
const struct dom_element *svg_find_id(const struct dom_node *node, const char *identifier, int depth);
/* A <filter>'s region in user units (page/svg.c). */
void page_svg_filter_region(const struct dom_element *filter, const float box[4], float font_size, float view_width, float view_height, float region[4]);
int page_svg_render(const struct dom_element *svg, struct img_bitmap *bitmap, int width, int height, const struct page_svg_paint *paint);
/* The alpha of the part of a foreignObject's box its svg's picture shows, with the shapes painted over the box below it (page/svg.c). */
int page_svg_cover(const struct dom_element *svg, const struct dom_element *foreign, struct img_bitmap *bitmap, int svg_width, int svg_height,
    const struct vec_matrix *map, float box_width, float box_height, int width, int height, const struct page_svg_paint *paint);

/*
 * Where a <mask> element's drawing goes: the area it covers (x, y, width, height, from the border box's top left, in
 * layout pixels), the border box's size, the zoom (the mask's user units are CSS pixels), the element the box is of, and
 * how the coverage is read (enum css_mask_mode; MATCH: as the mask's mask-type says).
 */
struct page_svg_mask_place {
	float x;
	float y;
	float width;
	float height;
	float box_width;
	float box_height;
	float zoom;
	const struct dom_element *owner;
	int mode;
};
/* Draws the coverage of a <mask> element for a box: white, its alpha how much of the box shows (page/svg.c).  has_text is set when a <text> was drawn, with the fonts. */
int page_svg_mask(const struct dom_element *mask, struct img_bitmap *bitmap, const struct page_svg_mask_place *place, int width, int height,
    const struct page_svg_paint *paint, int *has_text);

/* The most shapes, points and nested clips a recorded picture holds (more: it is not recorded). */
#define PAGE_SVG_SHAPES_MAX	256
#define PAGE_SVG_POINTS_MAX	65536
#define PAGE_SVG_SHAPE_CLIPS	8

/* The most shapes, their pixels' extents not overlapping, an opacity is folded into (more: it is not recorded). */
#define PAGE_SVG_FOLD_MAX	16

/* The most pixels the masks of a picture's shapes cover together: a multiple of the picture's area, and at most (more: it is not recorded). */
#define PAGE_SVG_MASK_AREA_FACTOR	2
#define PAGE_SVG_MASK_AREA_MAX	1048576

/*
 * An outline in the pixels of a recorded picture (its top left the
 * origin): point_count points (x, y pairs), its subpaths starting at the
 * starts (subpath_count of them, the first 0), each closed back to its
 * first point; filled by the nonzero rule, or the even-odd one.
 */
struct page_svg_outline {
	const float *points;
	const uint32_t *starts;
	uint32_t point_count;
	uint32_t subpath_count;
	int evenodd;
};

/* A part of a clip: an outline that covers with an alpha (a clip path's shape, or a viewport's rectangle). */
struct page_svg_part {
	struct page_svg_outline outline;
	float alpha;
};

/*
 * A clip: the parts from first (count of them, at least 1), together
 * covering a pixel as they would composited "over" one another, and the
 * hash of their outlines and alphas.
 */
struct page_svg_clip {
	uint32_t first;
	uint32_t count;
	uint64_t key;
};

/*
 * A shape of a recorded picture, painted in order: its outline; its color
 * (0xAARRGGBB, straight, the fill or stroke opacity and the opacities
 * folded into the alpha); the clips it is drawn through, the innermost
 * first; the pixels it may cover, [left, right) by [top, bottom), inside
 * the picture and its clips; and the hash of its outline, rule, extent and
 * clips (not of its color).
 */
struct page_svg_shape {
	struct page_svg_outline outline;
	uint32_t color;
	int clips[PAGE_SVG_SHAPE_CLIPS];
	int clip_count;
	int left;
	int top;
	int right;
	int bottom;
	uint64_t key;
};

/*
 * An inline svg recorded at a pixel size: its shapes, which painted in
 * order with their coverage (page_svg_coverage) times their color make
 * the picture page_svg_render draws at that size (but for the rounding of
 * the coverage to 8 bits and the pixels on the edge of a clip where two
 * shapes overlap).  Counted: page_svg_record gives it with one reference.
 */
struct page_svg_picture {
	unsigned refs;
	int width;
	int height;
	const struct page_svg_shape *shapes;
	size_t shape_count;
	const struct page_svg_clip *clips;
	size_t clip_count;
	const struct page_svg_part *parts;
	size_t part_count;
	/* The storage the outlines point into. */
	float *points;
	uint32_t *starts;
};

/* The size an inline svg is drawn at when laid out at none (page_svg_render's with width and height 0), with no pixels. */
int page_svg_measure(const struct dom_element *svg, const struct page_svg_paint *paint, struct img_bitmap *bitmap);
int page_svg_measure_at(const struct dom_element *svg, int out_width, int out_height, const struct page_svg_paint *paint, struct img_bitmap *bitmap);
/* Brings the size a vector picture is shown at within the bounds of a drawing's bitmap, keeping its ratio: 1 when it was larger. */
int page_svg_shown_size(int *width, int *height);

/* Whether an inline svg's picture is transparent at every size (none of its children is drawn): 1, else 0. */
int page_svg_draws_nothing(const struct dom_element *svg);

/*
 * Records an inline svg at the size it is laid out at (as page_svg_render
 * draws it at that width and height) as shapes for the GPU.
 *
 * Returns 0 and the picture, ENOTSUP for one that cannot be recorded (a
 * gradient, pattern or image paint, an opacity over shapes that overlap,
 * a clip in a clip path, or more than the limits; it is to be drawn by
 * page_svg_render), EINVAL for an svg with no area, or ENOMEM.
 */
int page_svg_record(const struct dom_element *svg, int width, int height, const struct page_svg_paint *paint,
    struct page_svg_picture **picture);

/*
 * Makes the coverage of a picture's shape: a bitmap of its extent
 * (right - left by bottom - top) whose pixels are 0x00ffffff with the
 * coverage, its clips' included, in the alpha (the same scan
 * page_svg_render fills with).  Returns 0, or ENOMEM.
 */
int page_svg_coverage(const struct page_svg_picture *picture, const struct page_svg_shape *shape, struct img_bitmap *mask);

/* Takes one more reference to a picture, and lets one go (the last frees it). */
void page_svg_picture_retain(struct page_svg_picture *picture);
void page_svg_picture_release(struct page_svg_picture *picture);
const struct dom_element *page_svg_hit(const struct dom_element *svg, const struct dom_element *foreign, const struct page_svg_paint *paint, int width, int height, float x, float y);
int page_svg_text_near(const struct dom_element *svg, const struct page_svg_paint *paint, int width, int height, float x, float y, struct dom_node **node, size_t *offset);

/*
 * Where an element inside an svg is: the rectangle around it in the picture's pixels, its bounding box in its own user
 * space (x, y, width, height) and the size of the viewport its percentage lengths are of.
 */
struct page_svg_place {
	float rect[4];
	float box[4];
	float view[2];
	/*
	 * What page_svg_geometry also tells: the element's space to the picture's pixels (placed) and to the coordinates of
	 * its nearest viewport (near, a, b, c, d, e, f).  near of an element inside a nested svg (nested set) is in the user
	 * units of that svg's parent, not in the picture's pixels.  known is set when the matrices were worked out.
	 */
	float placed[6];
	float near[6];
	int nested;
	int known;
};

int page_svg_place(const struct dom_element *svg, const struct page_svg_paint *paint, int width, int height, const struct dom_element *element, struct page_svg_place *place);
int page_svg_geometry(const struct dom_element *svg, const struct page_svg_paint *paint, int width, int height, const struct dom_element *element, struct page_svg_place *place, struct bind_svg_chars *chars);
int page_svg_element_place(const struct layout_tree *tree, const struct dom_element *element, struct layout_rect *rect, const struct layout_box **svg_box, struct page_svg_place *place);
int page_svg_element_geometry(const struct layout_tree *tree, const struct dom_element *element, const struct layout_box **svg_box, layout_unit *left, layout_unit *top, struct page_svg_place *place, struct bind_svg_chars *chars);
struct dom_node *page_hit_svg(const struct layout_tree *tree, struct dom_node *node, layout_unit x, layout_unit y);
int page_tree_position_at(const struct layout_tree *tree, const struct dom_node *root, layout_unit x, layout_unit y, struct dom_node **node, size_t *offset);
int page_hit_target(struct page *page, int x, int y, int make, struct dom_node **node, int *blank);
struct dom_node *page_hit_list_box(const struct layout_tree *tree, struct dom_node *node, layout_unit x, layout_unit y);
struct dom_node *page_hit_image_map(const struct layout_tree *tree, struct dom_node *node, layout_unit x, layout_unit y);
const struct dom_element *page_area_image(const struct dom_element *area);
int page_svg_decode(struct page *page, const unsigned char *bytes, size_t length, struct img_bitmap *bitmap, int width, int height);
/* The same, into a bitmap of exactly the size asked, which the caller bounds (svg.c). */
int page_svg_decode_exact(struct page *page, const unsigned char *bytes, size_t length, struct img_bitmap *bitmap, int width, int height);
/* The size an SVG document's root gives it, styled as an image of it is, with no pixels (svg.c). */
int page_svg_measure_document(struct page *page, struct dom_element *svg, struct img_bitmap *bitmap);
int page_svg_parse(struct page *page, const unsigned char *bytes, size_t length, struct vm_cell **root);
/* The same from the text, and the first svg element of a document (NULL when none). */
int page_svg_parse_units(struct page *page, const uint16_t *units, size_t length, struct vm_cell **root);
struct dom_element *page_svg_first(struct dom_document *document);
const char *page_svg_href(const struct dom_element *element, struct wb_buffer *buffer);
const struct dom_document *page_svg_resource(struct page *page, const struct dom_element *use, const char *href, size_t length);
const struct img_bitmap *page_image_variant(void *context, const struct layout_box *box, const struct img_bitmap *image, int width, int height, float magnify);
const struct img_bitmap *page_image_by_url(void *context, const struct dom_document *document, const struct vm_string *url);
int page_image_url_pending(void *context, const struct dom_document *document, const struct vm_string *url);
void page_images_release(struct page *page);
void page_images_engine_moved(struct page *page, const struct css_engine *from, struct css_engine *to);
void page_images_sweep(struct page *page);
void page_image_marks_tree(struct page_image_marks *marks, const struct layout_tree *tree);
void page_image_marks_list(struct page_image_marks *marks, const struct paint_list *list);
int page_bitmaps_shown(struct page *page, const struct img_bitmap *const *bitmaps, int *shown, size_t count);
int page_image_host(void *context, struct dom_element *element, int restart, struct bind_image *state);
int page_images_inserted(struct page *page, struct dom_node *node);
int page_image_parsed(void *context, struct dom_element *element);
void page_canvas_changed(void *context, struct dom_element *element, int resized);
int page_paint_pixels_only(const struct page *page);
int page_paint_reframable(const struct page *page);
int page_paint_moves(const struct page *page);
int page_paint_moved_note(struct page *page, const struct layout_box *box, int turned);
void page_paint_moved_clear(struct page *page);
void page_paint_drop(struct page *page);
void page_set_paint_follow(struct page *page, int follow);
void page_paint_scrolled(struct page *page, int moved);
int page_paint_reframe(struct page *page, const struct paint_scene *old, struct paint_scene **out);
int page_paint_verify_scene(struct page *page, const struct paint_scene *scene);
int page_paint_verify_kept(struct page *page, const struct paint_scene *scene);
void page_paint_pixels_taken(struct page *page);
int page_paint_pixels_follow(const struct page *page);
void page_paint_pixels_same(struct page *page);
const struct img_bitmap *page_element_bitmap(void *context, struct dom_element *element, unsigned *flags);
int page_element_vector_draw(void *context, struct dom_element *element, int width, int height, struct img_bitmap *drawn);
int page_images_checkpoint(struct page *page);
int page_images_waiting(const struct page *page);

/* The most elements left out and videos a look tells of (struct page_watch). */
#define PAGE_WATCH_OUT_MAX	4U
#define PAGE_WATCH_MEDIA_MAX	4U

/* One video of the page: its place in the page's table, the layer its pictures go to (0: none), its position (seconds), its state, its picture's size, and whether it is in the player and shows an advertisement. */
struct page_watch_media {
	unsigned number;
	uint32_t layer;
	double time;
	int ready;
	int paused;
	int width;
	int height;
	int player;
	int advertisement;
};

/*
 * What a look at a page's elements saw (page_watch_look): whether the
 * places of the elements were known (known: the page was laid out as it
 * stands; the pictures and the elements left out say nothing without it),
 * the <img> elements in the viewport (images), those whose picture has not
 * come or is not decoded (missing), has no source (blank) or failed
 * (failed), the rectangles of the elements left out in CSS pixels of the
 * viewport, the device pixels in a CSS pixel (zoom), and the media.
 */
struct page_watch {
	int known;
	unsigned images;
	unsigned missing;
	unsigned blank;
	unsigned failed;
	double zoom;
	double out[PAGE_WATCH_OUT_MAX][4];
	unsigned out_count;
	struct page_watch_media media[PAGE_WATCH_MEDIA_MAX];
	unsigned media_count;
};

void page_watch_look(struct page *page, struct page_watch *seen);
int page_watch_link(struct page *page, double rect[4]);
int page_images_look(struct page *page, struct page_watch *seen);
int page_images_pending(const struct page *page);
int page_images_decoding(const struct page *page);
int page_images_ready(const struct page *page);

/* The media of <video> and <audio> (media.c). */
struct media_status;
void page_media_init(struct page *page);
void page_media_release(struct page *page);
int page_load_media(struct page *page);
int page_media_inserted(struct page *page, struct dom_node *node);
const struct img_bitmap *page_media_bitmap(const struct page *page, const struct dom_element *element);
/* The poster attribute of a <video> that shows it now (NULL: it shows its media or has none). */
const struct vm_string *page_media_poster(const struct page *page, const struct dom_element *element);
size_t page_media_overlay(void *context, const struct dom_element *element, int width, int height, int dark, struct layout_overlay_rect *rects, size_t capacity, struct layout_overlay_text *text);
size_t page_media_captions(void *context, const struct dom_element *element, const struct layout_caption **captions, int *reserved);
const struct img_bitmap *page_media_picture(struct page *page, const struct dom_element *element, unsigned *flags);
int page_url_own_origin(const struct page *page, const char *url);
/* Records a fetch the page's own document made in its window's resource timeline (network.c). */
struct net_timing;
struct net_request;
void page_resource_timing(struct page *page, const char *initiator, const char *location, const char *final_url, int origin_changes, int status, const char *headers, size_t headers_length, const char *mime, size_t mime_length, size_t body_length, const struct net_timing *timing, int blocking);
void page_resource_timing_request(struct page *page, const char *initiator, const char *location, int crossed, struct net_request *request, int blocking);
void page_navigation_timing(struct bind_window *window, const char *location, int status, const char *mime, size_t mime_length, size_t body_length, const struct net_timing *timing, const char *type);
void page_resource_timing_sync(struct page *page, const char *initiator, const char *location, const char *final_url, int origin_changes, int status, const char *headers, size_t headers_length, const char *mime, size_t mime_length, size_t body_length, int64_t begun_us, int blocking);
int page_origin_text(const struct page *page, struct wb_buffer *origin);
int page_cors_allows(const struct page *page, const char *headers, size_t length, int credentials);
int page_cors_allows_origin(const char *origin, const char *headers, size_t length, int credentials);
int page_origin_owns(const char *origin, const char *url);
/*
 * The CORS mode an element's crossorigin attribute asks for (images.c): none
 * (no attribute: no-cors, with cookies), anonymous (any other value: cookies
 * only to the asking origin) or use-credentials (in any case: cookies go).
 */
#define PAGE_CORS_NONE		0
#define PAGE_CORS_ANONYMOUS	1
#define PAGE_CORS_CREDENTIALS	2
int page_cors_mode(const struct dom_element *element);
int page_media_timeout(const struct page *page);
int page_media_opening(const struct page *page);
int page_media_in_frames(const struct page *page);
void page_media_process(struct page *page);
/* The window's call for whether a media of the page plays sound (bind_host.sounding; context: the page). */
int page_media_sounding(void *context);
int page_media_play(struct page *page, const struct dom_element *element, int play);
int page_media_host(void *context, struct dom_element *element, int request, double value, struct bind_media *state);
int page_media_click(struct page *page, struct dom_element *element, int x, int y);
int page_media_key(struct page *page, const char *key, unsigned modifiers, int *handled);
/* The main button held on the track of a media element's controls (the slider's press, drag and release in form.c call these). */
void page_media_track_press(struct page *page, struct dom_element *element, const struct page_pointer *pointer);
void page_media_track_drag(struct page *page, const struct page_pointer *pointer);
void page_media_track_release(struct page *page);
int page_media_track_held(const struct page *page, const struct dom_element *element);
/* A finger on that track: whether a point is on it, and what a finger that has it does (PAGE_TOUCH_DOWN, _MOVE or _UP). */
int page_media_track_hit(struct page *page, const struct dom_element *element, int x, int y);
int page_media_track_finger(struct page *page, const struct dom_element *element, int what, const struct page_pointer *pointer);
/* The board of video layers the page's videos post to (NULL for none) and whether a layer may show them, and the list the page painted, whose videos tell which may (media.c). */
void page_set_video(struct page *page, struct view_video *video, int layers);
void page_set_video_layers(struct page *page, int layers);
void page_media_note_list(struct page *page);
/* The window's calls for a media element's time ranges and text (bind_host.media_ranges and media_text). */
int page_media_ranges(void *context, struct dom_element *element, int which, struct wb_vector *ranges);
int page_media_text(void *context, struct dom_element *element, int which, struct wb_buffer *text);
/* The window's call for an element's sound going into Web Audio (bind_host.media_tap). */
struct webaudio_tap;
int page_media_tap_host(void *context, struct dom_element *element, struct webaudio_tap *tap);
/* The window's call for the cues a video shows (bind_host.media_captions). */
int page_media_captions_host(void *context, struct dom_element *element, const struct bind_caption *captions, size_t count);
/* The MediaSource stores of the page's media elements (bind_host.mse; media-mse.c). */
extern const struct bind_mse_calls page_mse_calls;
/* The cookies of an http or https fetch go to and come from a jar (page_cookies; NULL for none). */
int page_fetch(struct net_cookie_jar *jar, const char *base, const char *href, struct wb_buffer *bytes, struct wb_buffer *final_url);
/* The base page_fetch is given for what the document of a window of the page (NULL: the page's own) loads. */
const char *page_window_fetch_base(const struct page *page, const struct bind_window *window);
/* Fresh response storage receives owned metadata/body, or an empty response on failure. */
int page_fetch_response(struct net_cookie_jar *jar, const char *base, const char *href, struct net_response *response);
int page_fetch_now(struct page *page, const char *href, int kind, struct wb_buffer *bytes, struct wb_buffer *final_url, struct wb_buffer *content_type, int *status);
int page_window_fetch_now(struct page *page, struct bind_window *window, const char *href, int kind, const char *rules, struct wb_buffer *bytes, struct wb_buffer *final_url, struct wb_buffer *content_type, int *status,
    int *origin_changes);
int page_fetch_response_now(struct page *page, const char *location, int kind, struct net_response *response);
/* The same with a method, headers and body (send; NULL is a plain GET), for a synchronous XMLHttpRequest. */
int page_send_response_now(struct page *page, const char *location, int kind, const struct net_send *send, struct net_response *response);
/* Tells whether an HTTP status is acceptable for a script or style sheet response (2xx or 304). */
int page_status_ok(int status);
/* Fills the mode, Origin line and credentials of a classic script's CORS request made from origin. */
int page_script_cors_fill(const char *origin, int cors, const char *location, struct wb_buffer *header, struct net_send *send);
/* A CORS classic script (its element's crossorigin attribute asked for it) fetched and waited for from a web URL, its response judged against the origin of window: the bytes, the URL they came from, the Content-Type and the status. */
int page_script_fetch_cors_now(struct page *page, struct bind_window *window, struct dom_element *element, int cors, const char *location, struct wb_buffer *bytes, struct wb_buffer *final_url, struct wb_buffer *mime, int *status);
/* What the page may be told of a classic script's errors (a BIND_SCRIPT_*): cors its CORS mode, location where it was fetched from, origin_changes net_response's count. */
int page_script_disclosure(int cors, const char *location, int origin_changes);
/*
 * Judges the bytes of a classic script by the integrity its element asked for (NULL: none).  cors is its CORS mode, url
 * the URL its response came from and origin_changes the redirects that changed origin: one of another origin that was
 * not asked for with CORS cannot be judged.  Returns 0, EACCES or ENOMEM.
 */
int page_script_integrity(struct page *page, struct bind_window *window, const char *metadata, int cors, const char *url, int origin_changes, const unsigned char *data, size_t length);
/* The Blob of an object URL (blob:...) as a classic script's response: its bytes, the URL, its type and the status. */
int page_script_fetch_blob(struct page *page, struct bind_window *window, const char *url, struct wb_buffer *bytes, struct wb_buffer *final_url, struct wb_buffer *mime, int *status);
/* The files a page saves itself (download.c): a link's (bind_host.download), a response all here, whether it saves at all and the end of its requests. */
int page_download(void *context, struct bind_window *window, const char *url, const char *name);
int page_download_response(struct page *page, const char *name, struct net_response *response);
int page_downloads(struct page *page);
void page_download_release(struct page *page);
/* The length of the file a response's header lines ("Name: value" and LF each) announce, or 0 when they announce none. */
uint64_t page_download_total(const char *headers, size_t length);
/* Declared MIME essence selects a supported native document kind; failures preserve content. */
int page_document_content(const char *mime, size_t length, enum dom_document_content *content);
/* Finds the essence of a declared Content-Type within it; EINVAL when it names no type (resource.c). */
int page_mime_essence(const char *mime, size_t length, size_t *start, size_t *end);
/* Tells whether a MIME essence is one of the JavaScript types, in any case (script.c). */
int page_script_mime_javascript(const char *essence, size_t length);
/* Tells whether a Content-Type is one a script response never runs with: image, audio, video or text/csv (script.c). */
int page_script_mime_blocked(const char *mime, size_t length);
/* The most bytes of a type's name page_document_choose gives back, its NUL included. */
#define PAGE_DOCUMENT_TYPE_MAX	64

/* How the bytes of a response become a document. */
enum page_document_kind {
	PAGE_DOCUMENT_HTML,
	PAGE_DOCUMENT_XML,
	PAGE_DOCUMENT_TEXT,
	/* A picture, or a sound or a video, opened by itself: a document the page makes around it. */
	PAGE_DOCUMENT_IMAGE,
	PAGE_DOCUMENT_MEDIA
};

/*
 * What a response is as a document (page_document_choose).  It is decided once for one response and lives as long as
 * the load that made it; its declared value is a range of the Content-Type the caller holds.
 */
struct page_document_choice {
	enum page_document_kind kind;
	/* The kind of XML document (DOM_CONTENT_HTML for the other kinds). */
	enum dom_document_content content;
	/* Whether it is shown as a document, rather than a file to save. */
	int shown;
	/* Whether it is a PDF the viewer shows (page_pdf_available), where shown is 0. */
	int pdf;
	/* The type decided, lowercase, with no parameter, cut when it is longer. */
	char type[PAGE_DOCUMENT_TYPE_MAX];
	/* The declared value it was read from, for its charset (in the caller's bytes; NULL when there is none). */
	const char *declared;
	size_t declared_length;
	/* Whether the bytes to be parsed are markup the browser made itself (around a picture or a media). */
	int own_markup;
};

/* The type a local file's extension declares, or application/octet-stream (link.c). */
const char *page_file_mime(const char *path);

/* Decides how a response becomes a document, from its declared type and first bytes (resource.c). */
void page_document_choose(const char *mime, size_t mime_length, int nosniff, const unsigned char *bytes, size_t length, struct page_document_choice *choice);
/* How many leading bytes of a body tell its type, and whether a response's type needs them (resource.c). */
#define PAGE_DOCUMENT_SNIFF_BYTES	1445U
int page_document_sniffs(const char *mime, size_t mime_length, int nosniff);
/* Writes the document made around a picture (framed: in a frame) or a media, whose URL, type and size are given (page.c). */
int page_media_markup(const char *url, const struct page_document_choice *choice, int framed, int player, int shown, int width, int height, struct wb_buffer *markup);
/* Tells whether a type, lowercase and with no parameter, is one of JSON. */
int page_json_type(const char *type);

#endif

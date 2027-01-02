/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inside of the DOM binding: the window's record, the tables that
 * describe each interface, and the helpers the interfaces share.
 *
 * An interface is described by a table (its name, its parent, its
 * attributes with their getters and setters, its operations and its
 * constants) from which window.c makes the interface object and its
 * prototype.  The tables are what a WebIDL generator would write; they are
 * written by hand while the interfaces are few.
 */

#ifndef KEILAND_BROWSER_BIND_INTERNAL_H
#define KEILAND_BROWSER_BIND_INTERNAL_H

#include "bind/bind.h"
#include "bind/interaction.h"

/* The parent of an interface that has none. */
#define BIND_NO_PARENT (-1)

/* The phases of an event (Event.eventPhase). */
#define BIND_PHASE_NONE 0
#define BIND_PHASE_CAPTURING 1
#define BIND_PHASE_AT_TARGET 2
#define BIND_PHASE_BUBBLING 3

/*
 * The interfaces the binding makes, parents before children (window.c
 * makes them in this order, so a prototype's parent exists when it is
 * made).
 */
enum bind_interface_index {
	BIND_EVENT_TARGET,
	BIND_NODE,
	BIND_CHARACTER_DATA,
	BIND_TEXT,
	BIND_CDATA_SECTION,
	BIND_PROCESSING_INSTRUCTION,
	BIND_COMMENT,
	BIND_DOCUMENT,
	BIND_XML_DOCUMENT,
	BIND_DOM_IMPLEMENTATION,
	BIND_DOCUMENT_TYPE,
	BIND_DOCUMENT_FRAGMENT,
	BIND_ELEMENT,
	BIND_HTML_ELEMENT,
	BIND_HTML_DETAILS_ELEMENT,
	BIND_WINDOW,
	BIND_EVENT,
	BIND_UI_EVENT,
	BIND_MOUSE_EVENT,
	BIND_CUSTOM_EVENT,
	BIND_MESSAGE_EVENT,
	BIND_KEYBOARD_EVENT,
	BIND_FOCUS_EVENT,
	BIND_WHEEL_EVENT,
	BIND_POINTER_EVENT,
	BIND_NAVIGATOR,
	BIND_SCREEN,
	BIND_PERFORMANCE,
	BIND_LOCATION,
	BIND_HTML_IMAGE_ELEMENT,
	BIND_HTML_SCRIPT_ELEMENT,
	BIND_DOM_TOKEN_LIST,
	BIND_DOM_STRING_MAP,
	BIND_DOM_RECT,
	BIND_CSS_STYLE_DECLARATION,
	BIND_TEXT_ENCODER,
	BIND_TEXT_DECODER,
	BIND_STORAGE,
	BIND_HTML_TEMPLATE_ELEMENT,
	BIND_DOM_EXCEPTION,
	BIND_HTML_IFRAME_ELEMENT,
	BIND_HTML_BUTTON_ELEMENT,
	BIND_HTML_LABEL_ELEMENT,
	BIND_HTML_META_ELEMENT,
	BIND_HTML_LINK_ELEMENT,
	BIND_HTML_OBJECT_ELEMENT,
	BIND_TREE_WALKER,
	BIND_NODE_ITERATOR,
	BIND_HTML_COLLECTION,
	BIND_HTML_FORM_ELEMENT,
	BIND_HTML_FORM_CONTROLS_COLLECTION,
	BIND_NODE_LIST,
	BIND_RADIO_NODE_LIST,
	BIND_HTML_INPUT_ELEMENT,
	BIND_SUBMIT_EVENT,
	BIND_HTML_TABLE_ELEMENT,
	BIND_HTML_TABLE_SECTION_ELEMENT,
	BIND_HTML_TABLE_ROW_ELEMENT,
	BIND_HTML_TABLE_CAPTION_ELEMENT,
	BIND_HTML_SELECT_ELEMENT,
	BIND_HTML_OPTION_ELEMENT,
	BIND_HTML_OPT_GROUP_ELEMENT,
	BIND_HTML_OPTIONS_COLLECTION,
	BIND_ABSTRACT_RANGE,
	BIND_RANGE,
	BIND_HTML_STYLE_ELEMENT,
	BIND_STYLE_SHEET,
	BIND_CSS_STYLE_SHEET,
	BIND_STYLE_SHEET_LIST,
	BIND_CSS_RULE_LIST,
	BIND_SVG_ELEMENT,
	BIND_SVG_GRAPHICS_ELEMENT,
	BIND_SVG_TEXT_CONTENT_ELEMENT,
	BIND_SVG_TEXT_POSITIONING_ELEMENT,
	BIND_SVG_TEXT_ELEMENT,
	BIND_SVG_TSPAN_ELEMENT,
	BIND_SVG_TEXT_PATH_ELEMENT,
	BIND_SVG_GEOMETRY_ELEMENT,
	BIND_SVG_RECT_ELEMENT,
	BIND_SVG_ANIMATED_LENGTH,
	BIND_SVG_LENGTH,
	BIND_SVG_A_ELEMENT,
	BIND_SVG_USE_ELEMENT,
	BIND_SVG_IMAGE_ELEMENT,
	BIND_SVG_STYLE_ELEMENT,
	BIND_HTML_MEDIA_ELEMENT,
	BIND_HTML_VIDEO_ELEMENT,
	BIND_HTML_AUDIO_ELEMENT,
	BIND_HTML_TEXT_AREA_ELEMENT,
	BIND_PERFORMANCE_ENTRY,
	BIND_PERFORMANCE_MARK,
	BIND_PERFORMANCE_PAINT_TIMING,
	BIND_PERFORMANCE_OBSERVER,
	BIND_PERFORMANCE_OBSERVER_ENTRY_LIST,
	BIND_HTML_DIALOG_ELEMENT,
	BIND_HTML_CANVAS_ELEMENT,
	BIND_ERROR_EVENT,
	BIND_SHADOW_ROOT,
	BIND_HTML_ANCHOR_ELEMENT,
	BIND_HTML_AREA_ELEMENT,
	BIND_HTML_BASE_ELEMENT,
	BIND_HTML_BODY_ELEMENT,
	BIND_HTML_BR_ELEMENT,
	BIND_HTML_DATA_ELEMENT,
	BIND_HTML_DATA_LIST_ELEMENT,
	BIND_HTML_DIRECTORY_ELEMENT,
	BIND_HTML_DIV_ELEMENT,
	BIND_HTML_DLIST_ELEMENT,
	BIND_HTML_EMBED_ELEMENT,
	BIND_HTML_FIELD_SET_ELEMENT,
	BIND_HTML_FONT_ELEMENT,
	BIND_HTML_FRAME_ELEMENT,
	BIND_HTML_FRAME_SET_ELEMENT,
	BIND_HTML_HEAD_ELEMENT,
	BIND_HTML_HEADING_ELEMENT,
	BIND_HTML_HR_ELEMENT,
	BIND_HTML_HTML_ELEMENT,
	BIND_HTML_LEGEND_ELEMENT,
	BIND_HTML_LI_ELEMENT,
	BIND_HTML_MAP_ELEMENT,
	BIND_HTML_MARQUEE_ELEMENT,
	BIND_HTML_MENU_ELEMENT,
	BIND_HTML_METER_ELEMENT,
	BIND_HTML_MOD_ELEMENT,
	BIND_HTML_OLIST_ELEMENT,
	BIND_HTML_OUTPUT_ELEMENT,
	BIND_HTML_PARAGRAPH_ELEMENT,
	BIND_HTML_PARAM_ELEMENT,
	BIND_HTML_PICTURE_ELEMENT,
	BIND_HTML_PRE_ELEMENT,
	BIND_HTML_PROGRESS_ELEMENT,
	BIND_HTML_QUOTE_ELEMENT,
	BIND_HTML_SLOT_ELEMENT,
	BIND_HTML_SOURCE_ELEMENT,
	BIND_HTML_SPAN_ELEMENT,
	BIND_HTML_TABLE_CELL_ELEMENT,
	BIND_HTML_TABLE_COL_ELEMENT,
	BIND_HTML_TIME_ELEMENT,
	BIND_HTML_TITLE_ELEMENT,
	BIND_HTML_TRACK_ELEMENT,
	BIND_HTML_ULIST_ELEMENT,
	BIND_HTML_UNKNOWN_ELEMENT,
	BIND_PAGE_TRANSITION_EVENT,
	BIND_HTML_DOCUMENT,
	BIND_ATTR,
	BIND_NAMED_NODE_MAP,
	BIND_MUTATION_OBSERVER,
	BIND_MUTATION_RECORD,
	BIND_INTERSECTION_OBSERVER,
	BIND_RESIZE_OBSERVER,
	BIND_INTERSECTION_OBSERVER_ENTRY,
	BIND_RESIZE_OBSERVER_ENTRY,
	BIND_RESIZE_OBSERVER_SIZE,
	BIND_CANVAS_RENDERING_CONTEXT_2D,
	BIND_CANVAS_GRADIENT,
	BIND_CANVAS_PATTERN,
	BIND_MATHML_ELEMENT,
	BIND_HTML_ALL_COLLECTION,
	BIND_DOM_RECT_LIST,
	BIND_PATH_2D,
	BIND_OFFSCREEN_CANVAS,
	BIND_OFFSCREEN_CANVAS_RENDERING_CONTEXT_2D,
	BIND_IMAGE_BITMAP,
	BIND_IMAGE_BITMAP_RENDERING_CONTEXT,
	BIND_INTERFACES
};

/*
 * One attribute of an interface: an accessor on the prototype with a
 * native getter and, unless the attribute is read-only, a native setter.
 */
struct bind_attribute {
	const char *name;
	vm_native getter;
	vm_native setter;
};

/*
 * One operation of an interface: a method on the prototype.
 */
struct bind_operation {
	const char *name;
	unsigned length;
	vm_native method;
};

/*
 * One constant of an interface, on both the interface object and its
 * prototype.
 */
struct bind_constant {
	const char *name;
	int value;
};

/*
 * An interface: what window.c needs to make its interface object (a
 * constructor, which throws unless the interface has one) and its
 * prototype.  Each list ends with an entry whose name is NULL; a NULL list
 * is empty.
 */
struct bind_interface {
	const char *name;
	int parent;
	unsigned length;
	vm_native construct;
	const struct bind_attribute *attributes;
	const struct bind_operation *operations;
	const struct bind_constant *constants;
};

/*
 * A timer of setTimeout, setInterval or requestAnimationFrame: when it is
 * due (in the window's milliseconds), its period for an interval, what it
 * calls and with what, and the order it was made in (timers due at the
 * same time run in that order).  An animation frame of a window whose
 * frames are presented waits for a present too: it is due once the count
 * of presents reaches frame (0 for one that waits only for its time).
 * incumbent is the realm of the script that made it (NULL for none), the
 * incumbent while its callback runs.  next is the place (counted from 1)
 * of the timer after it in its bucket of the window's timer_buckets, 0 for
 * the last one.
 */
struct bind_timer {
	uint32_t id;
	uint32_t next;
	int repeat;
	int animation;
	uint64_t frame;
	double due;
	double interval;
	uint64_t sequence;
	vm_value callback;
	vm_value arguments;
	struct vm_realm *incumbent;
	/* A timer of the browser's own scripts: its numbers are its own, and the page's clear functions do not see it. */
	int own;
	/* A timer a page's script made (setTimeout or setInterval), which a page that is not seen runs less often. */
	int script;
	/* The event of a violation by a style element or a style sheet's link, which goes before that element's load or error. */
	int style_violation;
};

/*
 * A task of window.scheduler waiting in the window's queue (bind/scheduler.c).
 * run is the function the script group made to carry it out, due the time
 * it was queued at and sequence its place in the count the timers share;
 * rank is its priority (the BIND_TASK_RANK_ values, the odd ones for the
 * continuations) and group names the tasks that change priority together (0
 * for none).
 */
struct bind_task {
	vm_value run;
	double due;
	uint64_t sequence;
	uint32_t rank;
	uint32_t group;
};

/*
 * The ranks of a scheduled task: the higher runs first.  A user-visible task
 * shares the timers' order, a rank above it runs ahead of every timer, and a
 * background one runs only when nothing else does.
 */
#define BIND_TASK_RANK_BACKGROUND	0U
#define BIND_TASK_RANK_VISIBLE		2U
#define BIND_TASK_RANK_BLOCKING		4U

/*
 * How a timer is started (bind_timer_start): as one of the browser's own scripts, whose numbers are apart from the page's, to run
 * again each period, and (BIND_TIMER_FRONT) due at once, ahead of the timers queued before it.
 */
#define BIND_TIMER_OWN		0x1U
#define BIND_TIMER_REPEAT	0x2U
#define BIND_TIMER_FRONT	0x8U

/* Window-owned C style storage and parser/request state use private definitions. */
struct bind_style_context;

/*
 * The transitions and animations of a frame's document, which its window keeps as the page keeps its own document's.  The page
 * that lays the frame out makes them (bind_host.child_motions) and runs them; the window releases them when its document goes or
 * it retires.
 */
struct bind_motions {
	struct css_motions *motions;
	struct bind_window *window;
	/* The host that runs them (the page that lays the frame out). */
	void *context;
	/* Set while the events of a layout are told (no restyle is recorded then). */
	int syncing;
	/* Set when a restyle made an element's first transition record, which its box may not tell of: the next walk combines the boxes' bits again. */
	int walk_whole;
	/* The engine that last computed the frame's styles with these records, which the restyle hook asks (NULL before). */
	struct css_engine *engine;
	/* Uses that keep the record while the window lets it go (bind_window_motions_hold), and set once it did. */
	unsigned holds;
	int released;
	/* A change was noted that the next rendering update of the window tells. */
	int wake;
	/* The last telling of the events found an element with a transition or an animation. */
	int active;
	/* The transitions cancelled at the last telling of the events (css_motions_cancels). */
	uint32_t cancels;
	/* The document generation at which the transition generation was last advanced. */
	uint32_t doc_generation;
	/*
	 * Whether the only document changes in this child frame since its last
	 * clean layout were CSS animation control operations, along with the
	 * document generation right after control, the child tree's laid
	 * generation, and the page's frame_sheets_generation then.
	 */
	int control_clean;
	uint32_t control_generation;
	uint32_t control_laid_generation;
	uint32_t control_frame_sheets;
	/* The time of the animations' clock the table was last brought to. */
	double now;
};

/*
 * The sheet of a <style> element (or an adopted one) of a child Document, parsed once and shared by the window's cascades: the
 * text it was parsed from and its hash, and the base URL its url() values were resolved against (NULL without one).  The table
 * of them holds one holder of each sheet and frees the text and the base.
 */
struct bind_shared_sheet {
	uint32_t hash;
	uint16_t *text;
	size_t length;
	char *base;
	struct css_sheet *sheet;
};

struct html_parser;

struct bind_request_pending;
struct bind_socket_pending;
struct bind_webauthn_pending;
struct bind_clipboard_pending;

/* What a window that sees WebGPU keeps (bind/webgpu-internal.h). */
struct gpu_window;

/* A document's sandboxing flags: a set flag forbids what it names (the allow- tokens of a sandbox clear them). */
#define BIND_SANDBOX_POPUPS		0x0001U
#define BIND_SANDBOX_TOP		0x0002U
#define BIND_SANDBOX_TOP_USER		0x0004U
#define BIND_SANDBOX_ORIGIN		0x0008U
#define BIND_SANDBOX_FORMS		0x0010U
#define BIND_SANDBOX_SCRIPTS		0x0020U
/* allow-popups-to-escape-sandbox: a new window is born in the sandbox of the window that opens it unless this is clear (the allow- token clears it). A program that opens no windows opens a popup in place of the top-level page instead, which needs BIND_SANDBOX_TOP or BIND_SANDBOX_TOP_USER clear whatever this says. */
#define BIND_SANDBOX_ESCAPE		0x0040U
#define BIND_SANDBOX_MODALS		0x0080U
#define BIND_SANDBOX_DOWNLOADS		0x0100U
#define BIND_SANDBOX_NAVIGATION		0x0200U
#define BIND_SANDBOX_ALL		0x03ffU

/* The features of the permissions policy a document may use: WebAuthn's get and create, the clipboard's reads and full screen. */
#define BIND_PERMISSION_CREDENTIALS_GET		1U
#define BIND_PERMISSION_CREDENTIALS_CREATE	2U
#define BIND_PERMISSION_CLIPBOARD_READ		4U
#define BIND_PERMISSION_FULLSCREEN		8U
#define BIND_PERMISSIONS_ALL			15U

/* Where a window stands to the window that navigates it (bind_navigation_entry). */
#define BIND_NAVIGATOR_SELF			0	/* the navigator itself, or a descendant of it */
#define BIND_NAVIGATOR_TOP			1	/* the navigator's top-level window */
#define BIND_NAVIGATOR_OTHER			2	/* any other window */

/* Why a window's sandbox may not navigate another (HTML's allowed by sandboxing to navigate). */
#define BIND_NAVIGATION_REFUSED_TOP		1	/* the top-level window: neither allow-top-navigation nor allow-top-navigation-by-user-activation */
#define BIND_NAVIGATION_REFUSED_TOP_USER	2	/* the top-level window: allow-top-navigation-by-user-activation, without a user's activation */
#define BIND_NAVIGATION_REFUSED_OTHER		3	/* neither the window itself, a descendant of it, nor its top-level window */
#define BIND_NAVIGATION_REFUSED_FRAMEBUST	4	/* the top-level window of another origin, from an unsandboxed frame with no user's activation (the console has been told) */
#define BIND_NAVIGATION_REFUSED_FAMILIAL	5	/* another window that is not the top-level one: the navigator is of an origin neither it nor any ancestor of it has (the console has been told) */

/*
 * A scroll event a rendering update fires: its target (a document node or an element) and its kind.  A list box a script
 * chose an option of (BIND_SCROLL_REVEAL) shows the row of its first chosen option in that update, before its events.
 */
#define BIND_SCROLL_EVENT	0
#define BIND_SCROLL_END		1
#define BIND_SCROLL_SETTLING	2
#define BIND_SCROLL_REVEAL	3
struct bind_scroll_pending {
	struct dom_node *target;
	int kind;
	/* A settling scroll of a scroller that snaps: when it settles the host brings it to rest first. */
	int snaps;
};

/* How many BarProp attributes a Window has: locationbar, menubar, personalbar, scrollbars, statusbar and toolbar. */
#define BIND_BAR_PROPS	6

/* How many window states told by the program wait for the hook (PAGE then NONE at once are both given). */
#define BIND_FULLSCREEN_TOLD 4

/* The fragment directive of a window's document (text-target.c). */
struct bind_text_target {
	char *arrived;			/* what the document was loaded with (NULL: it came with none) */
	int arrived_allowed;		/* whether that may be marked (a BIND_TEXT_* but refused), which its history entry keeps */
	char *directive;		/* what is to be put to the document (NULL: the marks are taken away) */
	int pending;			/* it has not been put to the document yet */
	int allowed;			/* what may be done with it (a BIND_TEXT_*) */
	int seek;			/* the load's next search scrolls to the first range again */
	struct vm_cell **ranges;	/* live Ranges of the text it named, in its order (the window traces them) */
	size_t range_count;
};

struct web_audio_worklets;

/*
 * The window of a page: the realm whose global object it is, the
 * document, the host, the prototypes of the interfaces, the window's own
 * event listeners, the timers, and the time and viewport the page gave
 * it.
 *
 * A primary lives from bind_window_create to bind_window_destroy; its tracer
 * keeps the cells it holds alive. A managed child is traced and finalized by
 * its realm, so saved script references retain both records.  ready_state is a static string.
 * location is the window's Location object (document.location reports it
 * too), and time_origin the moment of the window's time 0, in milliseconds
 * since 1970 (performance.timeOrigin; the moment the window was made until
 * the first time it is told fixes it).  local_storage and session_storage
 * are the window's Storage objects, made when a script first asks for them
 * (NULL until then).
 */
struct bind_window {
	struct vm_realm *realm;
	/*
	 * An owned window is an embedding element's (or was a page's that is gone): its document's URL is the document's
	 * own record, and its realm finalizes it.  A detached window runs no tasks.
	 */
	int owned;
	int detached;
	/* The neighbours on the host's list of its windows (bind_host.windows), while on it. */
	struct bind_window *list_next;
	struct bind_window **list_link;
	/* Error dispatch and extraction are separately bounded across reentrant reporting. */
	int reporting_error;
	unsigned exception_reports;
	/*
	 * The number by which a promise told of as unhandled names the window
	 * again (vm_heap_rejection_number), and whether the task that takes the
	 * realm's notices is queued.
	 */
	uint32_t rejection_number;
	int rejection_task;
	/*
	 * A task of the window's scripts was asked to end (VM_TERMINATED) at
	 * least once: terminated stays set for the window's life, and
	 * terminated_task is the heap's number of the last such task, whose
	 * console line is written (one line per task).
	 */
	int terminated;
	uint32_t terminated_task;
	/* Globals retain relatives; frame is cleared before child retirement. */
	struct vm_object *parent_global;
	struct vm_object *top_global;
	struct dom_element *frame;
	unsigned context_depth;
	/* Initial blank children retain the actual inherited fallback base URL. */
	struct vm_string *base_url;
	/* The window's name (window.name) when no frame element holds it: a top-level window's, or a window of another agent's frame. */
	struct vm_string *target_name;
	/* The name of the view transition pseudo-element whose computed declaration was read last of an element of the window's document (computed.c), or NULL. */
	struct vm_string *computed_pseudo_name;
	struct dom_document *document;
	struct bind_host host;
	/* This child-only C cache owns engine storage without registering VM roots. */
	struct bind_style_context *style_context;
	/* This child-only window's transitions and animations (NULL until its first cascade, or without a host that runs them). */
	struct bind_motions *motions_state;
	/* How many animations run along scroll timelines: a scroll asks for an update only for them when not 0. */
	unsigned timelines;
	/* How many of those are timelines a script holds (ScrollTimeline and ViewTimeline objects whose time was read). */
	unsigned script_timelines;
	/* The caches it took the place of while a caller held styles of theirs (style_holds of them), destroyed when the last lets go. */
	struct bind_style_context *style_retired;
	unsigned style_holds;
	/* The child's engine for the selectors of its scripts: no sheets and no viewport, as a page's own (NULL until the first). */
	struct css_engine *query_css;
	/* The sheets made for the custom properties a script registered (struct css_sheet *, owned), in the order they were registered. */
	struct wb_vector registered_sheets;
	/* The sheets parsed for the child Document's cascades, by their text and base URL (struct bind_shared_sheet). */
	struct wb_vector shared_sheets;
	/* The answers the style engine gave for declarations of inline style (style.c owns it), or NULL until the first. */
	struct style_memo *style_memo;
	/* A script-created parser is traced and destroyed only through its Window owner. */
	struct html_parser *document_parser;
	/* Active parse calls defer requested EOF until the outer native stack unwinds. */
	unsigned document_parser_depth;
	int document_parser_close;
	/* The document's parser was aborted: from then on its document.open and document.write do nothing. */
	int parser_aborted;
	/*
	 * A frame's stream a script opened and closed, whose document's load its element has not heard: 0: none; 1: closed,
	 * the next scan of the page's frames makes a task that fires it; 2: the page holds the load that fires the
	 * document's events (that task, or the load under way of the document the stream replaced).
	 */
	int stream_ended;
	/* How many streams scripts opened for this window's documents (a script that sees it change knows one did). */
	unsigned stream_opens;
	/* The stream was opened in a listener of a load of this document or its element: it ends at DOMContentLoaded, with no load. */
	int stream_quiet;
	/* How many of the window's beforeunload, pagehide, visibilitychange (to hidden) and unload events are being dispatched (the document's unload counter). */
	unsigned unload_depth;
	/* How many of a frame's scripts that run after its parse are running: a write of theirs has no insertion point and is ignored. */
	int ignore_writes;
	struct vm_object *prototypes[BIND_INTERFACES];
	/* The accessor behind the "stack" property of every exception the engine throws in the window, or NULL until the first (exception.c makes it). */
	struct vm_accessor *stack_accessor;
	struct vm_object *console;
	struct vm_cell *listeners;
	/* The timers (struct bind_timer, traced), a heap by the order they run in: only timer.c changes it. */
	struct wb_vector timers;
	/* No timer in the queue refers to a cell a copy of the young cells would move, so copies leave the queue out; 0 when one may (bind_timers_trace). */
	int timers_settled;
	/* The first timer of each bucket of the timers' numbers (its place counted from 1; 0: empty), a power of two of buckets; a timer of number 0 is in none. */
	uint32_t *timer_buckets;
	size_t timer_bucket_count;
	/* The tasks of window.scheduler (struct bind_task, traced), a heap by the order they run in: only scheduler.c changes it. */
	struct wb_vector tasks;
	/* The built-ins the prelude gives the script group "scheduler" (scheduler.c), traced; NULL until it gives them. */
	struct vm_cell *scheduler_support;
	/* The animation frame callbacks of the rendering update now running (struct bind_timer, traced); a cancelled one is emptied. */
	struct wb_vector frame_callbacks;
	/* The IntersectionObservers and ResizeObservers that wait to report (cells of this window's observers, traced), and the ones being served. */
	struct wb_vector layout_pending;
	struct wb_vector layout_serving;
	/*
	 * The scroll events the next rendering update fires (struct bind_scroll_pending, in the order
	 * they came, each pair of a target and a type once; the targets traced), when the user's scrolls
	 * settle (their scrollend), and whether a listener or handler of scroll or scrollend was added.
	 */
	struct wb_vector scroll_pending;
	double scroll_settle_due;
	/* When a settling scroll of a scroller that snaps may come to rest. */
	double scroll_snap_due;
	int scroll_watched;
	/* The count that gives each new layout observer its creation order. */
	uint64_t layout_sequence;
	/* A rendering update is asked for (an animation timer without a callback is queued for it), and one is running. */
	int rendering_requested;
	int rendering_active;
	/* A scroll that moves by itself goes on, so the update to come asks for the one after it. */
	int scroll_motion_wanted;
	/*
	 * The count of presented frames when the last rendering update ran (rendered_known: it was counted), and the window's time then
	 * (rendered_once: one has run).
	 */
	uint64_t rendered_present;
	int rendered_known;
	double rendered_at;
	int rendered_once;
	/* The update was brought forward at this count of presented frames (prompted: it has not run yet). */
	uint64_t prompted_present;
	int prompted;
	/* The task that delivers the IntersectionObservers' entries is queued, and its function (NULL until first needed, traced). */
	int intersection_task_queued;
	struct vm_cell *intersection_notify;
	/* The function of the tasks that fire contentvisibilityautostatechange (NULL until first needed, traced). */
	struct vm_cell *visibility_notify;
	/* The rendering update asked for when a delayed IntersectionObserver is next due: whether one waits, when, and its function. */
	int intersection_wake_queued;
	double intersection_wake_due;
	struct vm_cell *intersection_wake;
	/* The (observer, target) pairs IntersectionObservers and ResizeObservers watch, and the document's generation the last rendering update's observers saw. */
	size_t intersection_count;
	size_t resize_count;
	/* The count of <img> elements with loading=lazy that wait to come near the viewport (the host tells it). */
	size_t lazy_pending;
	uint32_t observer_generation;
	/* The document's generation the host's frames_note last saw. */
	uint32_t frames_generation;
	uint32_t next_timer_id;
	uint32_t next_own_timer_id;
	/* The numbers of requestAnimationFrame: their own, apart from the timers'. */
	uint32_t next_animation_id;
	/* The numbers of the browser's own animation frames, apart from the page's. */
	uint32_t next_own_animation_id;
	uint64_t next_sequence;
	double now;
	/* The window's time and the monotonic clock's reading in nanoseconds when it was last given (0: never, the time only moves when the page says so), and the last time the script was given. */
	double base_now;
	uint64_t base_ns;
	/* Whether the window was told its time and so has fixed performance.timeOrigin. */
	int origin_fixed;
	double clock_seen;
	/* The time of the last input whose events were fired (0: none). */
	double input_seen;
	/* What Date reads at the window's time 0, in milliseconds since 1970, once the page's clock goes apart from the system's (0: Date reads the system's clock). */
	double clock_origin;
	int viewport_width;
	int viewport_height;
	/* The size the window's resize event last reported (valid once viewport_reported is set; it follows the size until the load event has ended). */
	int viewport_reported;
	int reported_width;
	int reported_height;
	/* The pixels per CSS pixel the document is drawn at (devicePixelRatio; 1 until the host says otherwise). */
	double device_scale;
	/* The screen's size in CSS pixels (0 while not known: the viewport stands for it). */
	int screen_width;
	int screen_height;
	/* The viewport's size in CSS pixels as real numbers (visualViewport), and the one its resize event last reported. */
	double viewport_exact_width;
	double viewport_exact_height;
	double reported_exact_width;
	double reported_exact_height;
	/* The viewport or the color scheme changed since the media query hook last ran. */
	int media_changed;
	/* Nonzero when the view's color scheme is dark (prefers-color-scheme, matchMedia). */
	int dark;
	/* A frame's document is holding its painting (a view transition's update callback is running): the page shows the last one. */
	int frame_hold;
	/* Whether the updates of its rendering wait: no animation frame of it runs (a view transition's update callback has not settled). */
	int frames_suppressed;
	/* The document's origin, fixed when the document is made; a later change of its URL does not change it. */
	struct bind_origin origin;
	/* The document's origin is an opaque one (always the same as the origin's kind): its origin is null. */
	int opaque;
	/* The document is not in a secure context: the members only one has were taken away (bind_window_set_insecure). */
	int insecure;
	/* Whether the document's response forbids telling its type from its bytes (X-Content-Type-Options: nosniff). */
	int nosniff;
	/* The features its frames' permissions policy gives the document (BIND_PERMISSION_*): fixed when it is made. */
	unsigned permissions;
	/* What the document's Permissions-Policy header declares of them (webauthn_policy_parse's text; NULL: nothing), which narrows them. */
	char *declared_policy;
	/* The document's active sandboxing flags (BIND_SANDBOX_*): its frame's sandbox and its parent's flags, fixed when it is made. */
	unsigned sandbox;
	/*
	 * While a navigation entry of the window runs (bind_navigation_entry): the window whose script called it (the
	 * navigator): its sandboxing flags, whether it acts on a user's activation, and where this window stands to it
	 * (BIND_NAVIGATOR_*).
	 */
	unsigned navigator_sandbox;
	int navigator_activation;
	int navigator_relation;
	/* The navigator itself, whose origin a document it navigates to about:blank takes. */
	const struct bind_window *navigator;
	/* The navigator's sticky activation (or a user's click now), its origin ("null" when opaque) and its document's URL; valid while the navigation entry runs. */
	int navigator_activated;
	const char *navigator_origin;
	const char *navigator_url;
	/* How many navigation entries of the window are running; with none, the window is its own navigator. */
	unsigned navigation_depth;
	/* Whether this window's script is navigating another window on a user's activation (a click or a submission) right now. */
	int navigation_activation;
	/* The referrer policy the hyperlink it follows then asks for (a NET_REFERRER_*; 0: its document's). */
	int navigation_referrer_policy;
	const char *ready_state;
	/* Set once the window's load event has finished dispatching. */
	int load_ended;
	/* Set while the window hears its first pageshow: a navigation still replaces the entry. */
	int in_pageshow;
	/* How many navigations of the window were asked for (a fragment's move is none): a submission planned before one is dropped by it. */
	uint32_t navigation_serial;
	/* The submission planned for the window: its number (0: none). */
	uint32_t planned_form;
	/* The window whose form planned it; only compared with the host's windows, as it may be gone. */
	const struct bind_window *planned_from;
	/* Set once a frame's element is told of the load of this window's document. */
	int element_loaded;
	/* Set when the window's document is being left for another (its page is hidden): its navigation methods are refused. */
	int unloading;
	/* Set when a frame's window goes with its element or the page around it, not for another document: its history hands nothing over. */
	int going;
	/* Set when a frame's element left its document (not the page around it): its navigations under way are aborted. */
	int removed;
	/* Set when a frame's documents heard beforeunload for the navigation its script is about to make (bind_frame_navigate takes it). */
	int unload_asked;
	/* Set while the window's document is hidden (visibilityState "hidden"): page_hidden or background. */
	int hidden;
	/* Set from the page's pagehide until it is shown again (the document is left or kept for the history). */
	int page_hidden;
	/* Set while the view that shows the page is not seen (browser_view_set_visible): no animation frame runs and script timers are slowed. */
	int background;
	/* Set while a frame's document's page is showing: from its pageshow, or its completion in place, to its pagehide. */
	int showing;
	/* Set once first-paint and first-contentful-paint have been recorded for this window's document. */
	int paint_recorded;
	/* Set by a frame's display list paint when contentful items were drawn and await recording on the script thread. */
	int paint_pending;
	/* Document, resource, scroll, and viewport snapshot taken when first-contentful-paint was recorded. */
	uint32_t paint_doc_generation;
	uint32_t paint_images_generation;
	uint64_t paint_sheets_generation;
	double paint_scroll_x;
	double paint_scroll_y;
	int paint_viewport_width;
	int paint_viewport_height;
	/* Snapshot of an unrecorded child frame's last no-content check in virtual-clock mode. */
	int paint_checked;
	const struct dom_document *paint_checked_document;
	uint32_t paint_checked_generation;
	uint32_t paint_checked_images;
	uint64_t paint_checked_sheets;
	uint64_t paint_checked_page_images;
	uint64_t paint_checked_images_pixels;
	uint64_t paint_checked_canvas;
	uint64_t paint_checked_media;
	uint64_t paint_checked_media_picture;
	uint64_t paint_checked_fonts;
	uint64_t paint_checked_fonts_hidden;
	double paint_checked_scroll_x;
	double paint_checked_scroll_y;
	int paint_checked_frame_visible;
	int32_t paint_checked_frame_width;
	int32_t paint_checked_frame_height;
	struct dom_node *current_script;
	struct vm_object *location;
	double time_origin;
	/* The live lists of the names that several elements have, by name and without a prototype, for the window's and the document's named properties (NULL until the first). */
	struct vm_object *named_lists;
	struct vm_object *document_lists;
	struct vm_object *local_storage;
	struct vm_object *session_storage;
	/* window.status, which holds what the page sets (NULL: the empty string). */
	struct vm_string *status_text;
	/* window.styleMedia, made when it is first read (NULL until then). */
	struct vm_object *style_media;
	/* The BarProp objects of window.locationbar and the others, and window.external, each made at its first read. */
	struct vm_object *bar_props[BIND_BAR_PROPS];
	struct vm_object *external;
	/* The event whose listener runs now, which window.event reads (NULL: none). */
	struct vm_cell *current_event;
	struct bind_request_pending *requests;
	/* The WebSockets of its scripts that are not over (websocket.c). */
	struct bind_socket_pending *sockets;
	unsigned long next_request;
	/* How many EventSource objects of the window are not closed. */
	size_t event_sources;
	/* The WebAuthn requests under way (webauthn.c) and the number the next one the engine answers itself has. */
	struct bind_webauthn_pending *webauthn;
	uint64_t next_webauthn;
	/*
	 * What the mutation observers of every window of the agent share (mutation.c: the observers to notify, the
	 * signalled slots and whether the notification is queued), NULL until first needed; and the notification
	 * function a microtask of this window's realm runs (traced).
	 */
	struct bind_mutation_agent *mutation_agent;
	struct vm_cell *mutation_notify;
	/*
	 * The observer that serves the custom elements of this window (traced, NULL for none): it gets a record of every change
	 * of an attribute a definition observes on a custom element that is built, wherever the element is; and the names
	 * (an array of strings, traced), NULL for every name.
	 */
	struct vm_cell *custom_observer;
	struct vm_cell *custom_names;
	/*
	 * Whether a definition has form callbacks, so form-associated custom elements are recorded when their forms change;
	 * and whether one of them has ever had a form attribute, so that a change of an id is looked at too.
	 */
	int custom_forms;
	int custom_form_ids;
	/* Whether a script's reset() resets a form now: its custom elements hear of it before that call returns. */
	int reset_called;
	/*
	 * The prelude's function the page's parser calls to build a custom element (traced, NULL until the prelude sets it), and
	 * how many of its constructors and first attribute callbacks run now: they may not write into the parser.
	 */
	struct vm_cell *custom_parse_hook;
	unsigned custom_parsing;
	/* Set while the record of a node the parser has just made is queued, which the custom elements' observer passes over. */
	int parsed_fresh;
	/* The prelude's function that follows a clicked hyperlink (NULL until the prelude sets it). */
	struct vm_cell *follow_hyperlink;
	/* The prelude's function that carries out a form's submission after its submit event (NULL until the prelude sets it). */
	struct vm_cell *submit_form;
	/* The prelude's function that checks a form's constraints before a submission, and reports them (NULL until the prelude sets it; traced). */
	struct vm_cell *validate_form;
	/* What a link or a form of another window sends with the one navigation it makes this window do (NULL: none; traced). */
	struct vm_cell *navigation_handoff;
	/* The prelude's function that fires a securitypolicyviolation event (NULL until the prelude sets it). */
	struct vm_cell *violation_hook;
	/*
	 * The default policy of Trusted Types, as a function of (kind, input, sink) that gives undefined when the policy
	 * has no callback of the kind, null when the callback gave nothing, and else the string (NULL: none; traced).
	 */
	struct vm_cell *trusted_default;
	/* The prelude's function that carries out a declarative refresh from its content (NULL until the prelude sets it). */
	struct vm_cell *refresh_hook;
	/*
	 * Whether a refresh's content was queued for the hook, and whether the document no longer refreshes (never cleared:
	 * one brought back from the history does not refresh either).
	 */
	int refresh_queued;
	int refresh_dropped;
	/* The HTTP status code of the response the document came from, which its violations report (0: not from an HTTP response). */
	int response_status;
	/* The prelude's function that fires a storage event another window of the origin queued here (NULL until the prelude sets it). */
	struct vm_cell *storage_hook;
	/*
	 * A top-level window's: the WeakMap the preludes of all the windows of its tree keep the state of their objects in
	 * (prelude.c's registry(); NULL until its prelude gives it).
	 */
	struct vm_cell *prelude_registry;
	/*
	 * The interface objects and namespace objects of the names made later (bind/surface.c), by surface number: NULL
	 * until the name is first used (malloc'd, traced, freed when the window is released).
	 */
	struct vm_object **surface_objects;
	/*
	 * What the table's parents name, taken when the window was installed so that a page that replaces a global does not
	 * change them: the constructors and then the prototypes of the globals surface_globals[] names, then the
	 * constructors of the window's interfaces (by BIND_ number).  NULL where there is none (malloc'd, traced, freed when
	 * the window is released).
	 */
	struct vm_object **surface_parents;
	/*
	 * The script groups of the table (bind/surface-group.c): what each group's function gave (an object of functions
	 * by interface and member), and the WeakMap of the records of the group's values, which the windows of a top-level
	 * window's tree share (only the top-level window's is used).  Both are indexed by the group's number, which starts
	 * at 1, so each holds SURFACE_GROUP_COUNT + 1 slots; NULL until used (malloc'd, traced, freed when the window is
	 * released).
	 */
	struct vm_object **surface_groups;
	struct vm_cell **surface_registries;

	/* Array.prototype's entries, keys and forEach as they were before any script (surface.c puts them on value iterables). */
	struct vm_object *surface_array_functions[3];

	/*
	 * Web Crypto (bind/subtle.c): the global crypto object, the one SubtleCrypto object, and the implementation the
	 * "subtle" script group gave (an object of functions by interface and member).  NULL until made; traced.
	 */
	struct vm_object *crypto_object;
	struct vm_object *subtle_object;
	struct vm_object *subtle_group;
	/* A top-level window's: the WeakMap the subtle groups of all the windows of its tree keep their keys' records in (NULL until a group gives it; traced). */
	struct vm_cell *subtle_registry;
	/* The window's performance buffer (bind/environment.c), where resource entries are made without the performance object; NULL until made; traced. */
	struct vm_cell *performance_timeline;
	/* performance.eventCounts: how many trusted events of each listed type the window dispatched (bind/environment.c; NULL until the first). */
	uint32_t *event_counts;
	/* Which of the window's events come of one press of a pointer or a key (bind/interaction.c). */
	struct bind_interactions interactions;
	/* The window's own structuredClone (bind/environment.c), which copies the detail of marks and measures whatever the page puts in its place; NULL when not made; traced. */
	struct vm_cell *structured_clone;
	/* The copy of a value the session history keeps (bind/environment.c), which the history's prelude calls; NULL when not made; traced. */
	struct vm_cell *stored_clone;
	/* Built-in functions and accessors captured before page scripts run for structuredClone and message serialization; NULL when not made; traced. */
	struct vm_cell *clone_builtins;
	/* Prelude helpers for reading and making Blob, File and ImageData during structured cloning; NULL until prelude runs; traced. */
	struct vm_cell *clone_prelude;
	/* The Content-Security-Policies the document is under (policies of its response, of its meta elements and of its parent's), and how many. */
	struct bind_csp_policy **csp;
	size_t csp_count;
	/* Whether a policy of the document, one that only reports included, requires trusted values at the sinks. */
	int trusted_required;
	/* A number no other window of the process has, by which a form's navigation names the window that sends it. */
	uint64_t number;
	/*
	 * The form-action rules of the form that navigates now and the URL it sends to (NULL otherwise): a navigation
	 * to that URL that starts meanwhile carries them, and no other does.
	 */
	char *form_rules;
	char *form_rules_url;
	/*
	 * What the form that navigates another window now posts, and the URL it posts to (NULL otherwise): a navigation
	 * to that URL that starts meanwhile through that window's proxy carries it, and no other does.
	 */
	struct bind_post *form_post;
	char *form_post_url;
	/* A top-level window's navigation to another document a script asked for, which the program carries out (NULL for none). */
	char *top_navigation;
	/*
	 * A top-level window's session history beyond its own document, which the program's history keeps: the entries
	 * before this document and after it (the program sets them), this document's entries, its frames' steps among
	 * them (0 reads as 1), whether an entry was pushed (the steps after the document's are dropped), and the steps
	 * to another document history.go() asks for (0: none).
	 */
	uint32_t history_before;
	uint32_t history_after;
	uint32_t history_own;
	/* The current one of them, counted from 1 (0: none told, the first). */
	uint32_t history_at;
	/* Whether the user touched the document or a frame in it (bind_window_history_touch). */
	int history_touched;
	int history_pushed;
	int history_go;
	/* What that navigation posts (NULL: it is not a POST), owned until the program takes the navigation. */
	struct bind_post *top_navigation_post;
	int top_navigation_replace;
	/* Whether it is the document's reload by a script (not a refresh of its location). */
	int top_navigation_reload;
	/* The referrer policy its hyperlink asked for (a NET_REFERRER_*; 0: the document's). */
	int top_navigation_policy;
	/* The origin of the window whose script asked for it when it was another window's (top_navigation_foreign; 0: its own). */
	struct bind_origin top_navigation_initiator;
	int top_navigation_foreign;
	/* Whether a script asked for it without a user's activation (the request then carries no Sec-Fetch-User). */
	int top_navigation_scripted;
	/*
	 * Whether the load of the window's document had a user's activation that no navigation of it has handed on yet
	 * (the next one may use a text directive with it), and whether the pending navigation has it.
	 */
	int text_token;
	int top_navigation_token;
	/* Whether the document's response asked for it to load at its top, with no scroll to a fragment or a place. */
	int load_at_top;
	/* Whether window.stop() was called and the program has not given up the load it may have started (bind_take_stop). */
	int top_stop;
	/* The fragment directive of the window's document (NULL: it never had one). */
	struct bind_text_target *text_target;
	/* That window's referrer URL when it was another's (NULL: the window's own document's; "": none). */
	char *top_navigation_referrer;
	/* The rules that go with the navigation, which its redirects are asked of (NULL: none). */
	char *top_navigation_rules;
	/* A top-level window's request for a new window, which the program carries out (NULL for none). */
	struct bind_open_request *open_request;
	/* The prelude's function that starts and stops the animation events of the page's elements (NULL until the prelude sets it). */
	struct vm_cell *animation_hook;
	/* The prelude's function that samples the scripts' scroll and view timelines at a frame (NULL until the prelude sets it). */
	struct vm_cell *timeline_hook;
	/* The prelude's function that starts and stops the transition events of the page's elements (NULL until the prelude sets it). */
	struct vm_cell *transition_hook;
	/* The number of the pass of the page's layouts the transition events are on, and whether the prelude has transitions running. */
	uint32_t transition_pass;
	int transition_live;
	/* The animations that only turn stopped their steps as all of them were out of sight (a scroll asks for their steps again). */
	int turns_unseen;
	/* The prelude's function that tells the media query lists whose result changed (NULL until the prelude sets it). */
	struct vm_cell *media_query_hook;
	/*
	 * The prelude's function that fires cookieStore's change events (NULL until the prelude sets it), whether the
	 * window watches the cookies (the host counts it) and the number of the last change it has read.
	 */
	struct vm_cell *cookie_hook;
	/* The prelude's function that gives an SVG element's href as an SVGAnimatedString (NULL until the prelude sets it). */
	struct vm_cell *svg_string_hook;
	uint64_t cookie_seen;
	int cookie_watched;
	/* The prelude's function that fires visualViewport's resize event (NULL until the prelude sets it). */
	struct vm_cell *viewport_hook;
	/* The prelude's function of the fullscreen elements (NULL until the prelude sets it): it takes the window's states, fires the events, and is told a document is left. */
	struct vm_cell *fullscreen_hook;
	/*
	 * The prelude's function of close requests and light dismiss (NULL until the prelude sets it, traced), and what it has
	 * now to close (BIND_CLOSE_*): the engine calls the function only for what it says.
	 */
	struct vm_cell *close_hook;
	unsigned close_needs;
	/* The prelude's function that fires the clipboard's events (NULL until the prelude sets it). */
	struct vm_cell *clipboard_hook;
	/* The Range object the document's selection holds (NULL when it is empty), and whether its focus is the start. */
	struct vm_cell *selection_range;
	int selection_backward;
	/*
	 * What the last paint of the window's document drew of the selection: whether it drew anything, and the ends it drew
	 * (compared only, never followed).  A script can move the selection's Range with no word to the engine, so a change of
	 * the selection that paints nothing itself still repaints when what was drawn is not where the Range is now.
	 */
	int selection_drawn;
	const struct dom_node *selection_drawn_start;
	const struct dom_node *selection_drawn_end;
	uint32_t selection_drawn_start_offset;
	uint32_t selection_drawn_end_offset;
	/* The prelude's function that places the selection's caret and reads its text (NULL until the prelude sets it). */
	struct vm_cell *selection_hook;
	/* The prelude's function that edits an editing host (NULL until the prelude sets it). */
	struct vm_cell *editing_hook;
	/* The prelude's CSS.registerProperty and the getter of CSS.highlights, which the CSS namespace calls (NULL until the prelude keeps them). */
	struct vm_cell *css_register_property;
	struct vm_cell *css_highlights;
	/* The prelude's function that gives a property's animated value and the object of the names it knows (NULL until it keeps them). */
	struct vm_cell *css_animated_value;
	struct vm_cell *css_animated_keys;
	/* The prelude's function that hands the custom highlights over, and the engine's copy of them (highlight.c; NULL until one changes). */
	struct vm_cell *highlight_hook;
	struct bind_highlights *highlights;
	/* The live Range of the text an input method composes in an editing host of the window (NULL for none), which a paint underlines. */
	struct vm_cell *composition_range;
	/* The writes of the clipboard the window's scripts wait for (clipboard.c). */
	struct bind_clipboard_pending *clipboard_writes;

	/* Where clipboardLeave puts what a copy's listener left, while the data of an event ends (NULL otherwise; clipboard.c). */
	struct bind_clipboard_data *clipboard_left;
	/* What the script asks of the window's full screen and the view has not taken yet: 0 nothing, 1 go fullscreen, 2 leave it. */
	int fullscreen_request;
	/* Whether an enter the view took is not answered yet (the program has not told PAGE or REFUSED). */
	int fullscreen_asking;
	/* The window's state the program told last, but for a refusal, which changes nothing (an enum browser_fullscreen). */
	int fullscreen_state;
	/* The states the program told that the hook has not had, oldest first: a full list has its last replaced. */
	int fullscreen_told[BIND_FULLSCREEN_TOLD];
	unsigned fullscreen_told_count;
	/* Whether fullscreen events wait for the next rendering update. */
	int fullscreen_events;
	/*
	 * The frames' requests, in the outermost window of the agent (struct vm_cell *, traced, NULL: none): the iframe
	 * whose document's enter waits for the program's answer, and the one whose document left full screen and that the
	 * view has not handled.  The iframe may be one of another agent.
	 */
	struct vm_cell *fullscreen_asker;
	struct vm_cell *fullscreen_leaver;
	/*
	 * The elements made fullscreen (struct vm_cell *, traced), watched for their removal from the document by the
	 * subscription (NULL until the first is made so); fullscreen_removed says one left and the hook has not heard.
	 */
	struct wb_vector fullscreen_elements;
	struct dom_removal_subscription *fullscreen_removal;
	int fullscreen_removed;
	/* Whether the program's window is fullscreen (the display-mode media feature), for the page or by itself. */
	int window_fullscreen;
	/* The prelude's function that takes what a media element's host saw: events to queue, play() promises to settle (NULL until the prelude sets it). */
	struct vm_cell *media_hook;
	/* The prelude's function of the video frame callbacks (NULL until the prelude sets it), and whether a new picture waits for it. */
	struct vm_cell *video_frame_hook;
	int video_frames;
	/* The function the next update of the rendering calls once at its end (a view transition's capture of the old state; NULL: none). */
	struct vm_cell *rendering_end;
	/* The head of the OffscreenCanvases whose pictures wait for the next rendering update (canvas-placeholder.c). */
	struct vm_cell *canvas_noted;
	/* The message prelude's function that sends the picture of one whose canvas is in another agent (NULL until set). */
	struct vm_cell *canvas_hook;
	/* Whether a WebGL context drew since the last rendering update (bind/webgl.c). */
	int webgl_noted;
	/* A canvas was drawn again while its picture still ran at the last bind_webgl_deliver: the animation callbacks wait. */
	int webgl_behind;
	/* A WebGL context of this window's was lost with its device: the window is given no more (bind/webgl-loss.c). */
	int webgl_refused;
	/* What WebGPU keeps of the window (bind/webgpu.c); NULL until it sees it. */
	struct gpu_window *webgpu;
	/* The prelude's function that gives the bytes of the Blob an object URL names, or null (NULL until the prelude sets it). */
	struct vm_cell *object_url_reader;
	/*
	 * A top-level window's copy of a Blob whose object URL was revoked while the navigation or the new window it
	 * asked for named it (the URL, NULL for none, and the Blob's bytes and type), until the program has carried
	 * them out (object-url.c).
	 */
	char *object_url_kept;
	struct wb_buffer object_url_kept_bytes;
	struct wb_buffer object_url_kept_type;
	/* The prelude's function that gives a restricted view of another window (postMessage only), for an opaque origin (NULL until the prelude sets it). */
	struct vm_cell *window_wrapper;
	/* The prelude's function that gives the one window proxy an <iframe> element has (it follows the element's current document) (NULL until the prelude sets it). */
	struct vm_cell *frame_proxy_maker;
	/* The prelude's function that fires the navigate event before the frame's element loads another source (NULL until the prelude sets it). */
	struct vm_cell *attribute_navigator;
	/*
	 * The prelude's function of the joint session history (NULL until the prelude sets it): a top-level window's keeps
	 * the steps its frames record, a frame's traverses to an entry when the top-level window undoes or redoes a step.
	 */
	struct vm_cell *joint_hook;
	/* The prelude's function of the events around a change of document (NULL until the prelude gives it). */
	struct vm_cell *page_hook;
	/* The document's pagereveal is still to fire at a rendering update, and the view holds it until it shows the page. */
	int reveal_due;
	int reveal_held;
	/* A view transition was carried to the document: its first rendering update runs though nothing hears pagereveal. */
	int reveal_transition;
	/* The shown view transition is to be skipped at the end of a rendering update. */
	int transition_break_due;
	/* The accessor pair of isTrusted, which every event the window makes has as its own property (NULL until the interfaces are made). */
	struct vm_cell *event_is_trusted;
	/* The document of the frame's session history this window's document is (0 until it takes the history). */
	uint64_t session_doc;
	/* The session history of the frame of another agent this window is the top-level window of (the frame holds it; NULL for none). */
	struct bind_session *remote_session;
	/*
	 * Windows of other agents (remote.c): the functions of the remote
	 * prelude (the proxy maker, the message's writer and reader; NULL until
	 * it runs), and for the top-level window of a frame of another agent
	 * (framed) the proxies of its parent and top (the same one when its
	 * parent is the top: parent_is_top).
	 */
	struct vm_cell *remote_maker;
	struct vm_cell *remote_write;
	struct vm_cell *remote_read;
	struct vm_cell *remote_lookup;
	/* The prelude's object of the message ports' hooks (port.c; NULL until the prelude sets it). */
	struct vm_cell *port_hooks;
	/* What byte streams work with (streams-bytes.c), traced; NULL until the prelude gives it. */
	struct vm_cell *stream_support;
	/*
	 * Web Locks (locks.c): the prelude's helpers for the script group,
	 * the group's function that hears of the window's requests (NULL until
	 * set), the pair of ends the registry's news comes through (0 until the
	 * first request) and the window's client id ("" until then).
	 */
	struct vm_cell *lock_support;
	struct vm_cell *lock_hook;
	uint64_t lock_stay;
	uint64_t lock_move;
	char lock_client[BIND_LOCK_CLIENT_SIZE];
	/*
	 * Workers (worker.c): the prelude's object of the worker realm's hooks (NULL until it sets it), whether the window
	 * is a worker's global, and whether its close() was called, after which no task of it runs.
	 */
	struct vm_cell *worker_hooks;
	int worker;
	/* Whether the worker is an audio worklet's scope (worker is 1 too), and then the seat of its context (NULL otherwise). */
	int worklet;
	struct webaudio_seat *seat;
	/* The record of the audio worklets this window made (web-audio.c; NULL until the first). */
	struct web_audio_worklets *worklet_ends;
	int scope_closed;
	/* A worker's script's URL (NULL until the window is made a worker's global), freed with the window. */
	char *worker_url;
	/* The numbers of the ends the writes that run in this window carried, in order (each write takes its own off the end). */
	struct wb_vector port_carried;
	/* The blocks of bytes (struct bind_tape_item) the writes that run in this window copied, taken off the end likewise. */
	struct wb_vector bytes_carried;
	int remote_framed;
	int remote_parent_is_top;
	struct vm_cell *remote_parent;
	struct vm_cell *remote_top;
	/* The origins of the documents of other agents that embed this window's document, nearest first, each ended by LF; the last is the top-level window's. */
	struct wb_buffer embedder_origins;
	/*
	 * What location.ancestorOrigins shows: the origins of the documents around the frame this window is in, nearest
	 * first, each ended by LF, "null" for those the iframe's referrerpolicy hides; empty for a top-level window.  It is
	 * fixed when the window is made and never decides anything (embedder_origins hides none and does).
	 */
	struct wb_buffer ancestor_list;
	/* The DOMStringList made of it at the first read (NULL until then), and whether that is the empty one of a window since detached. */
	struct vm_object *ancestor_strings;
	int ancestor_strings_gone;
	/*
	 * Whether the window has had a user's activation (sticky activation): a trusted keydown, mousedown, pointerdown or
	 * pointerup of its document, which sets it in the windows of this agent that embed it too.
	 */
	int activated;
	/*
	 * The engine's monotonic time of the window's last user's activation (0 for none), and, in the outermost window of
	 * this agent, the time its tree's last activation was consumed (a new window was opened on it).
	 */
	uint64_t activation_ns;
	uint64_t activation_used_ns;
	/* When the window's page was last shown (0: it is not); it hears the shared activations given after that. */
	uint64_t activation_since_ns;
	/* Greater than 0 while the window runs the listeners of its beforeunload event, in which it may open no windows. */
	int dismissal;
};

/* A Content-Security-Policy a window is under (csp.c). */
struct bind_csp_policy;

/*
 * One traced inline source owns its C model and original DOM Text until its
 * final GC release.  The sheet of an @import rule is one too: it has no owner
 * element, but the sheet that holds the rule (parent) and that rule's identity
 * in it; the parent keeps it and it keeps the parent.
 */
struct bind_style_sheet {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The element of a <style>'s or <link>'s sheet; NULL for the sheet of an @import rule. */
	struct dom_element *owner;
	/* The sheet of an @import: the sheet that holds its rule, and the rule's identity there.  NULL and 0 for an element's sheet. */
	struct bind_style_sheet *parent;
	uint32_t parent_rule;
	/*
	 * The sheets made for this sheet's @import rules (struct bind_style_sheet *, one a rule).  The trace marks each by value,
	 * which pins the cell where it is, so the array of pointers needs no rewriting; a push is followed by the write barrier.
	 */
	struct wb_vector imports;
	struct css_rule_model *model;
	struct wb_units original;
	/* Serialized active @import rules as last observed, and whether any edit changed them since creation. */
	struct wb_units import_signature;
	int imports_changed;
	/* A genuine model edit selects current rule sources instead of untouched original DOM Text. */
	int changed;
	/* CSSStyleSheet.disabled: the sheet gives no rules to the page. */
	int disabled;
	/* Current source identity retains its independently collectible public wrappers. */
	struct vm_object *wrapper;
	struct vm_object *rules;
	/* A <link>'s sheet: the host's key of the sheet it was made from (malloc), its href as the CSSOM gives it, and whether the document may read its rules. */
	int link;
	char *location;
	struct vm_string *href;
	int clean;
	/* The media text the CSSOM set, and the media attribute's string it was set against (a changed attribute wins again). */
	struct vm_string *media_text;
	struct vm_string *media_attribute;
};

/* URL reflection helpers borrow the network module's parsed URL record. */
struct net_url;

/*
 * One event listener of a target: its type, its callback (a function or
 * an object with handleEvent), its flags, and the document's generation
 * when it was added.  An event handler (onclick and the like) is a
 * listener too, marked handler, placed where it was first set; its
 * callback is null while the handler is null.  incumbent is the realm of
 * the script that added or set it (NULL for none), the incumbent while it
 * runs.
 */
struct bind_listener {
	struct vm_string *type;
	vm_value callback;
	struct vm_string *source;
	int capture;
	int once;
	int handler;
	int inactive;
	/* The option passive: 0 for false, 1 for true (a passive listener's preventDefault does nothing); a call that gave none has the DOM's default (bind_default_passive). */
	int passive;
	uint32_t generation;
	/* Monotonic sequence assigned when this listener was added to its list. */
	uint64_t sequence;
	struct vm_realm *incumbent;
	/* The signal of the option signal, whose abort takes the listener away (NULL for none). */
	struct bind_abort *signal;
};

/*
 * The state of an AbortSignal (abort.c).  It is kept by the signal's set of
 * listeners, by every listener added with the signal and by the signals made
 * to follow it, and is never moved.
 */
struct bind_abort {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The signal's object, the target its abort event is fired at. */
	struct vm_object *object;
	/* The signal's own set of listeners. */
	struct bind_listeners *events;
	int aborted;
	/* Nonzero while an abort gathers the dependents, which keeps all of them. */
	int gathering;
	vm_value reason;
	/* The sets of listeners that hold a listener of this signal, each once (struct vm_cell *, weak). */
	struct wb_vector targets;
	/* The states of the signals this one follows (struct vm_cell *, strong). */
	struct wb_vector sources;
	/* The states of the signals that follow this one (struct vm_cell *, weak). */
	struct wb_vector dependents;
};

/*
 * The cell of an ImageBitmap (image-bitmap.c): the picture it holds, which
 * close() releases, and whether it may be read.
 */
struct bind_image_bitmap {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct img_bitmap bitmap;
	int origin_clean;
	/* Set for one made with premultiplyAlpha 'none', whose colours WebGL uploads not multiplied by alpha; the 2D context does not look at it. */
	int straight;
	/* Set once the picture was released (close, or a transfer). */
	int detached;
	/* The bytes of the picture the heap was told of (bind_external_tell). */
	size_t told;
};

/*
 * The cell of an event target's listeners.
 */
struct bind_listeners {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The realm whose EventTarget made the target of its own these are the listeners of (NULL for a node's and a window's). */
	struct vm_realm *home;
	/* The state of the AbortSignal these are the listeners of (NULL for any other target). */
	struct bind_abort *abort;
	/* The cell of the object the listeners are of, when it keeps one of its own (an OffscreenCanvas's); else NULL. */
	struct vm_cell *payload;
	struct bind_listener *items;
	size_t count;
	size_t capacity;
	/* Next monotonic sequence stamped on a listener added to this list. */
	uint64_t next_sequence;
};

/* How many values of the members of the surface table's interfaces an event holds (surface-event.c); EVENT_SLOTS of gen-surface.py. */
#define BIND_EVENT_SURFACE_SLOTS 4U

/*
 * The state of an event, the cell an Event object wraps: its type, where
 * it is being dispatched, its flags, for a mouse or wheel event the
 * pointer, and for a key event its key, its code and whether it repeats
 * (key and code are NULL for other events; the modifiers of a key event
 * are kept with the pointer's).  target_override is the target the event
 * reports instead of the one it is dispatched at (the document for the
 * window's load), or the empty value.
 */
struct bind_event {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct vm_string *type;
	vm_value target;
	vm_value current_target;
	vm_value detail;
	/* UI view retains its Window global through the event cell tracer. */
	vm_value view;
	/* A SubmitEvent strongly retains its actual triggering HTMLElement. */
	vm_value submitter;
	vm_value source;
	vm_value ports;
	vm_value target_override;
	struct vm_string *origin;
	struct vm_string *last_event_id;
	/* ErrorEvent owns its message/source strings and retains its error in detail. */
	struct vm_string *error_message;
	struct vm_string *error_filename;
	uint32_t error_line;
	uint32_t error_column;
	int phase;
	int bubbles;
	int cancelable;
	/* Set while a passive listener runs: preventDefault then does nothing. */
	int passive_call;
	/* Event.composed: whether the event's path crosses out of a shadow tree. */
	int composed;
	int canceled;
	int stop;
	int stop_immediate;
	int dispatching;
	/* Factory events cannot dispatch until a legacy initializer sets this flag. */
	int initialized;
	/* Internal interface identity supplies UI receiver branding without prototype tests. */
	int interface;
	int trusted;
	double time_stamp;
	struct bind_mouse mouse;
	struct vm_string *key;
	struct vm_string *code;
	int repeat;
	/* MouseEvent.screenX/screenY and movementX/movementY. */
	double screen_x;
	double screen_y;
	int32_t movement_x;
	int32_t movement_y;
	/* KeyboardEvent's legacy numbers (charCode, keyCode), location and isComposing. */
	uint32_t char_code;
	uint32_t key_code;
	uint32_t location;
	int composing;
	/* PageTransitionEvent.persisted. */
	int persisted;
	/* MouseEvent.relatedTarget: the other target of an enter or leave, or null. */
	vm_value related;
	/*
	 * An event of an interface of the surface table (surface-event.c): the surface number of the interface plus one (0 for
	 * any other event), and the values of the attributes of that interface and of the table's parents of it, in the order
	 * the table holds them, the parents' first; undefined until given.
	 */
	uint32_t surface_interface;
	vm_value surface_value[BIND_EVENT_SURFACE_SLOTS];
	/* An InputEvent's range of the edit (getTargetRanges), NULL for none, and the root of the tree it was in when the event was made. */
	struct vm_cell *target_range;
	struct vm_cell *target_root;
	/* While the event is dispatched: its path (the invocation targets, the target first), and for each item its closed-tree bits (EVENT_PATH_CLOSED_*), NULL when no item has any; NULL otherwise. */
	struct vm_object *path;
	struct vm_object *path_closed;
	/*
	 * PointerEvent: the array of the events it stands for (getCoalescedEvents);
	 * null: it stands for none, as an event of that array does; undefined: none
	 * was given or made yet.
	 */
	vm_value coalesced;
	/* PointerEvent: the pointer's number, its kind (BIND_POINTER_*), whether it is the primary one, its contact size and pressure. */
	int32_t pointer_id;
	int pointer_type;
	int is_primary;
	double pointer_width;
	double pointer_height;
	double pressure;
	/* PointerEvent: the pen's tangential pressure, tilt and twist in degrees, its angles in radians, and the kind a constructor was given (NULL: pointer_type names it). */
	double tangential_pressure;
	int32_t tilt_x;
	int32_t tilt_y;
	int32_t twist;
	double altitude;
	double azimuth;
	struct vm_string *pointer_kind;
	/* WheelEvent: the depth and the unit of its distances (deltaZ, deltaMode), the legacy distances (wheelDeltaX, wheelDeltaY; 120 to a notch, positive is up and left) and whether the turn is a fling's (momentum). */
	double delta_z;
	uint32_t delta_mode;
	int32_t wheel_delta_x;
	int32_t wheel_delta_y;
	int momentum;
};

/* Native canonical SVG node classification and text-content interfaces. */
extern const struct bind_interface bind_svg_geometry_element_interface;
extern const struct bind_interface bind_svg_rect_element_interface;
extern const struct bind_interface bind_svg_animated_length_interface;
extern const struct bind_interface bind_svg_length_interface;
extern const struct bind_interface bind_svg_element_interface;
extern const struct bind_interface bind_svg_graphics_element_interface;
extern const struct bind_interface bind_svg_text_content_element_interface;
extern const struct bind_interface bind_svg_text_positioning_element_interface;
extern const struct bind_interface bind_svg_text_element_interface;
extern const struct bind_interface bind_svg_tspan_element_interface;
extern const struct bind_interface bind_svg_text_path_element_interface;
extern const struct bind_interface bind_svg_a_element_interface;
extern const struct bind_interface bind_svg_use_element_interface;
extern const struct bind_interface bind_svg_image_element_interface;
/* The length attributes of the use and image elements (svg-length.c). */
extern const struct bind_attribute bind_svg_use_attributes[];
extern const struct bind_attribute bind_svg_image_attributes[];
extern const struct bind_interface bind_svg_style_element_interface;

/* Scoped branded HTML reflected attributes (html-reflection.c). */
extern const struct bind_interface bind_html_button_element_interface;
extern const struct bind_interface bind_html_details_element_interface;
extern const struct bind_interface bind_html_dialog_element_interface;
extern const struct bind_interface bind_html_anchor_element_interface;
extern const struct bind_interface bind_html_area_element_interface;

/* The interfaces of the other HTML elements, which have no members of their own (html-elements.c). */
extern const struct bind_interface bind_html_base_element_interface;
extern const struct bind_interface bind_html_body_element_interface;
extern const struct bind_interface bind_html_br_element_interface;
extern const struct bind_interface bind_html_data_element_interface;
extern const struct bind_interface bind_html_data_list_element_interface;
extern const struct bind_interface bind_html_directory_element_interface;
extern const struct bind_interface bind_html_div_element_interface;
extern const struct bind_interface bind_html_dlist_element_interface;
extern const struct bind_interface bind_html_embed_element_interface;
extern const struct bind_interface bind_html_field_set_element_interface;
extern const struct bind_interface bind_html_font_element_interface;
extern const struct bind_interface bind_html_frame_element_interface;
extern const struct bind_interface bind_html_frame_set_element_interface;
extern const struct bind_interface bind_html_head_element_interface;
extern const struct bind_interface bind_html_heading_element_interface;
extern const struct bind_interface bind_html_hr_element_interface;
extern const struct bind_interface bind_html_html_element_interface;
extern const struct bind_interface bind_html_legend_element_interface;
extern const struct bind_interface bind_html_li_element_interface;
extern const struct bind_interface bind_html_map_element_interface;
extern const struct bind_interface bind_html_marquee_element_interface;
extern const struct bind_interface bind_html_menu_element_interface;
extern const struct bind_interface bind_html_meter_element_interface;
extern const struct bind_interface bind_html_mod_element_interface;
extern const struct bind_interface bind_html_olist_element_interface;
extern const struct bind_interface bind_html_output_element_interface;
extern const struct bind_interface bind_html_paragraph_element_interface;
extern const struct bind_interface bind_html_param_element_interface;
extern const struct bind_interface bind_html_picture_element_interface;
extern const struct bind_interface bind_html_pre_element_interface;
extern const struct bind_interface bind_html_progress_element_interface;
extern const struct bind_interface bind_html_quote_element_interface;
extern const struct bind_interface bind_html_source_element_interface;
extern const struct bind_interface bind_html_span_element_interface;
extern const struct bind_interface bind_html_table_cell_element_interface;
extern const struct bind_interface bind_html_table_col_element_interface;
extern const struct bind_interface bind_html_time_element_interface;
extern const struct bind_interface bind_html_title_element_interface;
extern const struct bind_interface bind_html_track_element_interface;
extern const struct bind_interface bind_html_ulist_element_interface;
extern const struct bind_interface bind_html_unknown_element_interface;
extern const struct bind_interface bind_attr_interface;
extern const struct bind_interface bind_named_node_map_interface;
extern const struct bind_interface bind_html_canvas_element_interface;
extern const struct bind_interface bind_html_label_element_interface;
extern const struct bind_interface bind_html_meta_element_interface;
extern const struct bind_interface bind_html_link_element_interface;
extern const struct bind_interface bind_html_object_element_interface;
extern const struct bind_interface bind_tree_walker_interface;
extern const struct bind_interface bind_node_iterator_interface;
extern const struct bind_interface bind_html_collection_interface;
extern const struct bind_interface bind_html_all_collection_interface;
extern const struct bind_interface bind_html_table_element_interface;
extern const struct bind_interface bind_html_table_section_element_interface;
extern const struct bind_interface bind_html_table_row_element_interface;
extern const struct bind_interface bind_html_table_caption_element_interface;
extern const struct bind_interface bind_html_form_element_interface;
extern const struct bind_interface bind_html_input_element_interface;
extern const struct bind_interface bind_html_form_controls_collection_interface;
extern const struct bind_interface bind_node_list_interface;
extern const struct bind_interface bind_radio_node_list_interface;

/* Native range boundary factories and interface identities. */
extern const struct bind_interface bind_abstract_range_interface;
extern const struct bind_interface bind_range_interface;

/* Select-family identities and SameObject native option membership. */
extern const struct bind_interface bind_html_select_element_interface;
extern const struct bind_interface bind_html_option_element_interface;
extern const struct bind_interface bind_html_opt_group_element_interface;
extern const struct bind_interface bind_html_options_collection_interface;

/* Initial HTML iframe contexts and their synchronous removal hooks (frame.c). */
extern const struct bind_interface bind_html_iframe_element_interface;

/* Native CSSOM interfaces expose genuine inline source identity and current list counts. */
extern const struct bind_interface bind_html_style_element_interface;
extern const struct bind_interface bind_style_sheet_interface;
extern const struct bind_interface bind_css_style_sheet_interface;
extern const struct bind_interface bind_style_sheet_list_interface;
extern const struct bind_interface bind_css_rule_list_interface;

/* The interface tables (node.c, element.c, document.c, event.c, window.c). */
extern const struct bind_interface bind_event_target_interface;
extern const struct bind_interface bind_node_interface;
extern const struct bind_interface bind_character_data_interface;
extern const struct bind_interface bind_text_interface;
extern const struct bind_interface bind_cdata_interface;
extern const struct bind_interface bind_pi_interface;
extern const struct bind_interface bind_comment_interface;
extern const struct bind_interface bind_document_interface;
extern const struct bind_interface bind_xml_document_interface;
extern const struct bind_interface bind_html_document_interface;
extern const struct bind_interface bind_dom_implementation_interface;
extern const struct bind_interface bind_document_type_interface;
extern const struct bind_interface bind_document_fragment_interface;
extern const struct bind_interface bind_element_interface;
extern const struct bind_interface bind_html_element_interface;
extern const struct bind_interface bind_mathml_element_interface;
int bind_details_queue_toggle(struct bind_window *window, struct dom_element *element);

/*
 * The selection API of input and textarea (html-input.c): what op does
 * (BIND_TEXT_*) for the receiver, an HTMLTextAreaElement when textarea is
 * set, else an HTMLInputElement.
 */
#define BIND_TEXT_START_GET		0
#define BIND_TEXT_START_SET		1
#define BIND_TEXT_END_GET		2
#define BIND_TEXT_END_SET		3
#define BIND_TEXT_DIRECTION_GET		4
#define BIND_TEXT_DIRECTION_SET		5
#define BIND_TEXT_SET_RANGE		6
#define BIND_TEXT_SET_RANGE_TEXT	7
#define BIND_TEXT_SELECT		8
int bind_text_selection(struct vm_realm *realm, vm_value receiver, int textarea, int op, const vm_value *args, unsigned count, vm_value *result);
/* Writes a value as a color field keeps it (#rrggbb, or #000000 for text that is no color). */
int bind_color_sanitize(struct wb_units *units);
extern const struct bind_interface bind_window_interface;
extern const struct bind_interface bind_event_interface;
extern const struct bind_interface bind_submit_event_interface;
extern const struct bind_interface bind_ui_event_interface;
extern const struct bind_interface bind_mouse_event_interface;
extern const struct bind_interface bind_custom_event_interface;
extern const struct bind_interface bind_message_event_interface;
extern const struct bind_interface bind_error_event_interface;
extern const struct bind_interface bind_page_transition_event_interface;
extern const struct bind_interface bind_keyboard_event_interface;
extern const struct bind_interface bind_focus_event_interface;
extern const struct bind_interface bind_wheel_event_interface;
extern const struct bind_interface bind_pointer_event_interface;
extern const struct bind_interface bind_navigator_interface;
extern const struct bind_interface bind_screen_interface;
extern const struct bind_interface bind_performance_interface;
extern const struct bind_interface bind_performance_entry_interface;
extern const struct bind_interface bind_performance_mark_interface;
extern const struct bind_interface bind_performance_paint_timing_interface;
extern const struct bind_interface bind_performance_observer_interface;

/* The observer interfaces (mutation.c, environment.c). */
extern const struct bind_interface bind_mutation_observer_interface;
extern const struct bind_interface bind_mutation_record_interface;
extern const struct bind_interface bind_intersection_observer_interface;
extern const struct bind_interface bind_intersection_observer_entry_interface;
extern const struct bind_interface bind_resize_observer_entry_interface;
extern const struct bind_interface bind_resize_observer_size_interface;
extern const struct bind_interface bind_resize_observer_interface;
extern const struct bind_interface bind_canvas_rendering_context_2d_interface;
extern const struct bind_interface bind_canvas_gradient_interface;
extern const struct bind_interface bind_canvas_pattern_interface;
extern const struct bind_interface bind_path_2d_interface;
extern const struct bind_interface bind_offscreen_canvas_interface;
extern const struct bind_interface bind_offscreen_canvas_rendering_context_2d_interface;
extern const struct bind_interface bind_image_bitmap_interface;
extern const struct bind_interface bind_image_bitmap_rendering_context_interface;
extern const struct bind_interface bind_performance_observer_entry_list_interface;
extern const struct bind_interface bind_location_interface;
extern const struct bind_interface bind_html_image_element_interface;
extern const struct bind_interface bind_html_media_element_interface;
extern const struct bind_interface bind_html_video_element_interface;
extern const struct bind_interface bind_html_audio_element_interface;
extern const struct bind_interface bind_html_text_area_element_interface;
extern const struct bind_interface bind_html_script_element_interface;
extern const struct bind_interface bind_dom_token_list_interface;
extern const struct bind_interface bind_dom_string_map_interface;
extern const struct bind_interface bind_dom_rect_interface;
extern const struct bind_interface bind_dom_rect_list_interface;
extern const struct bind_interface bind_css_style_declaration_interface;
extern const struct bind_interface bind_text_encoder_interface;
extern const struct bind_interface bind_text_decoder_interface;
extern const struct bind_interface bind_storage_interface;
extern const struct bind_interface bind_html_template_element_interface;
extern const struct bind_interface bind_shadow_root_interface;
extern const struct bind_interface bind_dom_exception_interface;

/* Native node classification and range/options construction share these entry points. */
int bind_svg_node_interface(const struct dom_element *element);
int bind_html_interface_of(const struct dom_element *element);
int bind_create_range(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
/* Tells whether a Range covers some of a node (range.c). */
int bind_range_meets(struct vm_cell *range, struct dom_node *node);
int bind_range_points(struct vm_cell *range, struct dom_node **start, uint32_t *start_offset, struct dom_node **end, uint32_t *end_offset);
int bind_select_options(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_input_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_textarea_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_select_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_button_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_output_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_progress_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_meter_labels_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_element_labels(struct vm_realm *realm, struct dom_node *node, vm_value *result);
int bind_select_selected_options(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_fieldset_elements(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_datalist_options(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_image_rendered_dimension(struct vm_realm *realm, struct dom_element *element, const char *name, int *available, vm_value *result);

/* A select's list operations, which its options collection shares (select.c). */
int bind_select_add(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_select_remove(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_select_index_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_select_index_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_select_length_set(struct vm_realm *realm, struct dom_node *select, vm_value value);
/* A select's length and option of an index, read through its options collection (collection.c). */
int bind_select_length(struct vm_realm *realm, struct dom_element *select, vm_value *result);
int bind_select_option(struct vm_realm *realm, struct dom_element *select, uint32_t index, struct dom_node **out);
int bind_select_option_set(struct vm_realm *realm, struct dom_node *select, uint32_t index, vm_value value);

/* SameObject live Document links (collection.c). */
int bind_document_forms(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_images(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_links(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_scripts(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_anchors(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_embeds(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_applets(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_document_all(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* URL resolution and frame helpers retain actual parent/child document ownership. */
int bind_document_url(struct dom_document *document, int use_base, struct wb_buffer *out);
/* Gives a frame's blank document the about: URL it was asked for as (0, or ENOMEM). */
int bind_document_set_blank_url(struct dom_document *document, const char *url);
int bind_inline_source(struct bind_window *window, vm_value *source);
int bind_inline_source_flagged(struct bind_window *window, uint32_t flags, const char *base, vm_value *source);
int bind_frame_location(struct bind_window *window, int part, struct wb_buffer *out);
/* What the window asks the registry of the views' windows through its host (op, a BIND_OPENER_).  ENOENT when it reaches none. */
int bind_opener_ask(struct bind_window *window, int op, uint64_t number, struct wb_buffer *text, uint64_t *answer);

/* What the console says of a window a script asks to close but may not. */
#define BIND_UNCLOSABLE		"Scripts may close only the windows that were opened by them."

/* Appends one part (a BIND_LOCATION_) of an address. */
int bind_location_text(const char *url, int part, struct wb_buffer *out);
void bind_frame_name_start(struct dom_element *element);
unsigned bind_frame_sandbox_flags(struct dom_element *element);
int bind_document_scripting(const struct dom_document *document);
/* How a window sees another (the other's global, or a restricted view of it); the realm is the one whose script asked, where a refusal is thrown. */
int bind_window_view(struct vm_realm *realm, struct bind_window *viewer, struct bind_window *target, vm_value *result);
/* The Window a value is the global of (NULL for any other value), found without running any script. */
int bind_window_of_global(struct vm_realm *realm, vm_value value, struct bind_window **window);
/* What bind_clone_brand tells structuredClone and the message writer of an object's internal kind. */
#define BIND_BRAND_NONE		0
#define BIND_BRAND_ARRAY	1
#define BIND_BRAND_DATE		2
#define BIND_BRAND_REGEXP	3
#define BIND_BRAND_BOOLEAN	4
#define BIND_BRAND_NUMBER	5
#define BIND_BRAND_STRING	6
#define BIND_BRAND_BIGINT	7
#define BIND_BRAND_ERROR	8
#define BIND_BRAND_BUFFER	9
#define BIND_BRAND_TYPED	10
#define BIND_BRAND_DATA_VIEW	11
#define BIND_BRAND_MAP		12
#define BIND_BRAND_SET		13
#define BIND_BRAND_PLATFORM	14
#define BIND_BRAND_FUNCTION	15
#define BIND_BRAND_PROXY	16
#define BIND_BRAND_ARGUMENTS	17
#define BIND_BRAND_PROMISE	18
#define BIND_BRAND_WEAK_MAP	19
#define BIND_BRAND_WEAK_SET	20
#define BIND_BRAND_SYMBOL	21
#define BIND_BRAND_GENERATOR	22
#define BIND_BRAND_EXOTIC	23
#define BIND_BRAND_WEBASSEMBLY	24

/* The live window whose global object an object is (its document still has it as its view), or NULL; nothing of the page runs. */
struct bind_window *bind_window_of_object(const struct vm_object *object);
/* Whether an object is a Window global object, live or detached; nothing of the page runs. */
int bind_window_is_global(const struct vm_object *object);
/* Puts on the global object an accessor whose getter gives a value fixed for the window (and a setter that replaces it when replaceable). */
int bind_window_global_value(struct vm_realm *realm, const char *name, vm_value value, uint32_t attributes, int replaceable);
/* Records a user's activation of the window, and of its ancestors of this agent. */
void bind_window_activate(struct bind_window *window);
/* The same without the history's touch: a press that is the user's activation but no touch of the document. */
void bind_window_activate_untouched(struct bind_window *window);
/* Whether the window has transient activation (a user's activation of the last few seconds that is not consumed); consume uses it up. */
int bind_window_activation_take(struct bind_window *window, int consume);
/* Whether the window has ever had a user's activation (sticky activation), including one shared with the top-level window. */
int bind_window_activated(struct bind_window *window);
/* A window's parent (or, with top set, its outermost ancestor) as the viewer sees it. */
int bind_frame_relative(struct vm_realm *realm, struct bind_window *viewer, struct bind_window *window, int top, vm_value *result);
/* Queues a message for the target window as the sender posts it. */
int bind_window_post(struct vm_realm *realm, struct bind_window *target, struct bind_window *sender, const vm_value *args, unsigned count);
/* The origin a postMessage target origin other than '*' names (the sender's for '/'); a SyntaxError for text that is not a URL or names an opaque origin. */
int bind_window_post_origin(struct vm_realm *realm, const struct bind_window *sender, const struct vm_string *target_origin, struct bind_origin *origin);
int bind_window_reachable(struct bind_window *viewer, struct bind_window *target);
/* The judgement and the run of a javascript: URL, shared by the preludes' natives and by an iframe's source (prelude.c). */
int bind_javascript_url_allowed(struct bind_window *window, const uint16_t *text, size_t length, int *allowed);
int bind_javascript_url_run(struct bind_window *window, const uint16_t *source, size_t length, struct wb_units *made, int *string);
int bind_window_javascript_url(struct bind_window *source, struct bind_window *target, const char *url, struct wb_units *made, int *string, int *ran);
/* bind_run_script_source for an inline script of the document that also gives the string it ended with (made: NULL when not wanted). */
int bind_run_script_made(struct bind_window *window, const uint16_t *source, size_t length, const char *name, struct wb_units *made, int *string);
/* A script array of a view transition's types (session.c). */
int bind_type_list(struct bind_window *window, struct vm_string *const *types, size_t count, vm_value *out);
int bind_frame_admit(struct bind_window *parent, struct dom_element *element);
int bind_frame_install(struct bind_window *parent, struct dom_element *element, struct dom_document *document, const struct bind_origin *initiator, int blocked, const char *carried,
    int (*ready)(struct bind_window *made, void *context), void *context, struct bind_window **window);
int bind_frame_initial(struct bind_window *parent, struct dom_element *element, struct bind_window **window);
/* Whether a connected iframe would get an initial blank context now (a script's first look at it may make it instead). */
int bind_frame_blank_later(struct bind_window *parent, const struct dom_element *element);
/* Whether an iframe's insertion loaded its blank document without making its context, which bind_frame_initial makes. */
int bind_frame_blank_waits(const struct dom_element *element);
/*
 * What a document of a frame that no response makes (a blank, srcdoc, data: or blob: one) takes from the document that
 * holds the frame, as that one was when the frame's source was given: the sandboxing flags of the iframe's sandbox
 * attribute, how many Content-Security-Policies the holder was under (they are only added to), its referrer policy and
 * its document base URL.  url is where the made document's own URL starts.  Both URLs are NUL-terminated UTF-8.
 * It is one allocation, which free releases; an element keeps it as frame_blank or frame_source.
 */
struct bind_container {
	unsigned sandbox;
	size_t policies;
	int referrer_policy;
	size_t url;
	char base[];
};
/* Notes what the holder gives now, for a document at url (0, or ENOMEM).  *out is the caller's. */
int bind_container_note(struct bind_window *holder, struct dom_element *element, const char *url, struct bind_container **out);
/* What a frame's context made now takes, kept at its insertion (NULL: the element and its parent as they are now). */
const struct bind_container *bind_frame_blank_kept(const struct dom_element *element);
/* Writes what a document made from another one takes (bind_csp_carry's lines for the first policies of from, then base's line and the referrer policy's). */
int bind_container_carry(const struct bind_window *from, size_t policies, const char *base, int referrer_policy, struct wb_buffer *out);
/* The same for a navigation from starts now: all its policies, its base URL and referrer policy of now. */
int bind_container_carry_now(const struct bind_window *from, struct wb_buffer *out);
int bind_frame_source_note(struct bind_window *holder, struct dom_element *element);
/* The sandboxing flags of a frame's context made now: those kept at its insertion, else its sandbox attribute's. */
unsigned bind_frame_sandbox_made(struct dom_element *element);
/* How many frames a window's document has (its window.length to another window), and the index-th as the viewer sees it. */
unsigned bind_window_frame_count(struct bind_window *window);
/* Each iframe element of a window's document, counted as bind_window_frame_count does, in one walk. */
int bind_window_frame_each(struct bind_window *window, int (*visit)(struct dom_element *element, void *argument), void *argument);
/* The window of the iframe of a window's document that has the number (a frame element's frame_number), made as a script's first look at it would; NULL when there is none or it shows a frame of another agent. */
int bind_window_find_number(struct bind_window *window, uint64_t number, struct bind_window **found);
int bind_window_frame_at(struct vm_realm *realm, struct bind_window *viewer, struct bind_window *window, unsigned index, vm_value *result);
/* A frame element of a window's document as the viewer sees its window (undefined when there is none). */
int bind_window_frame_view(struct vm_realm *realm, struct bind_window *viewer, struct bind_window *window, struct dom_element *element, vm_value *result);
/* The first iframe of a window's document whose browsing context has the name (NULL: none; a frame of another agent counts). */
struct dom_element *bind_window_frame_named(struct bind_window *window, const struct vm_string *name);
int bind_remote_child(struct bind_window *viewer, struct dom_element *element, vm_value *result);
int bind_remote_child_own(struct dom_element *element, vm_value *result);
int bind_remote_relative(struct bind_window *window, int kind, vm_value *result);
int bind_remote_parent_of(struct bind_window *asker, struct bind_window *root, vm_value *result);
/* The proxy of the window of another agent a number names, as the window sees it (via: the BIND_REMOTE_PARENT or _TOP proxy whose frames it is one of). */
int bind_remote_lookup(struct bind_window *window, uint64_t number, int via, vm_value *result);
void bind_remote_trace(struct vm_heap *heap, struct bind_window *window);
int bind_remote_ready(struct bind_window *window);
int bind_clone_builtins_install(struct bind_window *window);
int bind_platform_brand(struct vm_heap *heap, vm_value target, const char *name);
int bind_platform_brand_value(struct vm_heap *heap, vm_value target, vm_value name);
int bind_clone_brand(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_platform(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* held, transferKind, transferCopy and transferDetach, for structuredClone and the message writer (environment.c). */
int bind_clone_buffer_held(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_transfer_kind(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_transfer_copy(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_transfer_detach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_read_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_make_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_read_exception(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_read_geometry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_make_geometry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_prelude_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clone_module(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_surface_geometry_read(struct vm_realm *realm, vm_value value, vm_value *result);
int bind_surface_geometry_make(struct vm_realm *realm, vm_value name, vm_value values, vm_value *result);
int bind_dom_rect_info(vm_value value, int *is_mutable, double coords[4]);
int bind_rect_readonly_create(struct bind_window *window, double x, double y, double width, double height, vm_value *value);
int bind_dom_exception_info(vm_value value, struct vm_string **name, struct vm_string **message);
/* A frame's session history, kept by its element (session.c). */
struct bind_session;
int bind_session_install(struct vm_realm *realm, struct vm_object *natives);
int bind_compression_install(struct vm_realm *realm, struct vm_object *natives);
void bind_session_reset(struct dom_element *element);
struct bind_session *bind_session_share(struct dom_element *element);
void bind_session_release(struct bind_session *session);
int bind_session_attach(struct bind_window *window, struct bind_session *session);
int bind_joint_record_frame(struct bind_window *top, struct dom_element *element, uint32_t prev, uint32_t key);
int bind_joint_traverse_own(struct bind_window *window, uint32_t handle);
int bind_joint_go_own(struct bind_window *top, int32_t delta, int held);
void bind_session_drop_pending(struct dom_element *element);
/* The frame of another agent an element shows ends without a navigation: its document hands nothing over any more. */
void bind_session_abandon(struct dom_element *element);
void bind_session_ask(struct dom_element *element, int replace);
/* Takes, once, whether the navigation another window asked of the frame replaces its entry. */
int bind_session_asked_replace(struct dom_element *element);
int bind_session_load(struct dom_element *element, const struct bind_origin *initiator, const char *url, int posts, char **judged);
void bind_session_set_posted(struct bind_window *window, int posted);
int bind_session_set_policies(struct bind_window *window, const char *policies);
int bind_session_is_posted(struct bind_window *window);
int bind_session_pending(const struct dom_element *element);
int bind_session_traversing(const struct dom_element *element);
/* The URL the document a frame shows has now, whichever agent runs it (ENOENT: not known), and the change of it its window makes. */
int bind_session_url(struct dom_element *element, struct wb_buffer *out);
void bind_session_note_url(struct bind_window *window, const char *url);

/* AbortSignal's state and natives (abort.c). */
int bind_abort_install(struct vm_realm *realm, struct vm_object *natives);
int bind_custom_registry_install(struct vm_realm *realm, struct vm_object *natives);
struct bind_abort *bind_abort_of(struct vm_realm *realm, vm_value value);
int bind_abort_watch(struct vm_heap *heap, struct bind_abort *state, struct bind_listeners *listeners);
void bind_abort_unwatch(struct bind_abort *state, const struct bind_listeners *listeners);
void bind_abort_listened(struct vm_heap *heap, struct bind_abort *state);
int bind_remote_tape_write(struct vm_realm *realm, vm_value array, struct bind_tape *tape, struct wb_vector *blocks);
int bind_remote_write(struct vm_realm *caller, struct bind_window *window, const vm_value *args, unsigned count, struct bind_tape *tape);
/* The same for a message between windows of one heap, which may be left to go as it is (*kept, the tape empty). */
int bind_remote_write_or_keep(struct vm_realm *caller, struct bind_window *window, const vm_value *args, unsigned count, struct bind_tape *tape, int *kept);
int bind_remote_tape_read(struct vm_realm *realm, const struct bind_tape *tape, vm_value *array);
/* As bind_remote_tape_read, but the array's buffers take the tape's bytes, which the tape then has no more: it is read once. */
int bind_remote_tape_take(struct vm_realm *realm, struct bind_tape *tape, vm_value *array);
/* Reads a message's tape into a window's heap: the value and the ports, held by a root slot of the caller's (left empty when the message is dropped, as anything failing on that side drops it). */
int bind_remote_read(struct bind_window *window, struct bind_tape *tape, struct vm_cell **holder, vm_value *value, vm_value *ports);
int bind_port_natives(struct vm_realm *realm, struct vm_object *natives);
int bind_worker_natives(struct vm_realm *realm, struct vm_object *natives);
/* Calls a hook the worker's prelude gave, reporting its exception (nothing when the window has none) (worker.c). */
int bind_worker_hook(struct bind_window *window, const char *name, const vm_value *args, unsigned count);
/* Gives a worker of the window the audio worklet of a seat, under the window's policies and origin; *started says whether it was taken (worker.c). */
int bind_worker_start_worklet(struct bind_window *window, uint64_t number, struct webaudio_seat *seat, const char *url, int *started);
/* The natives of an audio worklet's global (audio-worklet.c). */
int bind_audio_worklet_natives(struct vm_realm *realm, struct vm_object *natives);
/* Adds scopeBase, a worker's script's URL, to the object the network prelude is given (worker.c). */
int bind_worker_base_natives(struct vm_realm *realm, struct vm_object *natives);
/*
 * Tells a worker's owner of an uncaught exception its global did not cancel, with the error event's message and place
 * (worker.c).  *told says whether the worker's hook took it; the console then says nothing here.
 */
void bind_worker_error(struct bind_window *window, const struct wb_buffer *message, vm_value source, uint32_t line, uint32_t column, int *told);
int bind_port_kind(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_port_export(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_port_adopt(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_port_canvas_carry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_port_canvas_adopt(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
void bind_port_forget(struct bind_window *window);
int bind_run_inline_script(struct bind_window *window, struct dom_element *script);
int bind_run_inline_script_at(struct bind_window *window, struct dom_element *script, uint32_t line, uint32_t column);
int bind_run_inline_script_at_covered(struct vm_cover cover, struct bind_window *window, struct dom_element *script, uint32_t line, uint32_t column);
/*
 * Around a script that a script-created parser stopped at and waited for: it runs between the two with the parser's
 * insertion point where the parser stopped, and the parser goes on after it (and ends its input when a close waits).
 */
void bind_stream_script_begin(struct bind_window *window);
int bind_stream_script_end(struct bind_window *window);
int bind_reflection_base(struct dom_document *document, struct net_url *base);
/* The base element under base-uri: settled before a new policy, and a violation told on the page's thread. */
int bind_base_policy_settle(struct bind_window *window);
int bind_base_policy_tell(struct bind_window *window);
int bind_resolve_css_url(struct vm_heap *heap, const struct net_url *base, const struct vm_string *url, struct vm_string **resolved);

/* Resolves the two URLs inside the value of a -webkit-cross-fade() with a css_url_resolver (the whole as an atom; a URL it cannot resolve stays). */
int bind_resolve_cross_fade(struct vm_heap *heap, const struct vm_string *url, int (*resolve)(void *context, const struct vm_string *url, struct vm_string **resolved), void *context, struct vm_string **resolved);
/* The realm's check of a string made into code (eval, Function): throws an EvalError when the Content-Security-Policy refuses it. */
int bind_csp_compile_strings(struct vm_realm *realm, const struct vm_string *source, unsigned how);
/* The realm's check of a WebAssembly module made from bytes: throws a CompileError when the Content-Security-Policy refuses it. */
int bind_csp_compile_wasm(struct vm_realm *realm, const char *who);
int bind_reflect_url_get(struct vm_realm *realm, vm_value receiver, int tag, const char *name, vm_value *result);
int bind_reflect_url_set(struct vm_realm *realm, vm_value receiver, int tag, const char *name, const vm_value *args, unsigned count, vm_value *result);
/*
 * The reflection of content attributes (html-reflection.c).  The tag is the
 * receiver's brand, an HTML element of that tag; write and store take an
 * element the caller has branded.
 */
int bind_reflection_get(struct vm_realm *realm, vm_value receiver, int tag, const char *name, vm_value *result);
int bind_reflection_set(struct vm_realm *realm, vm_value receiver, int tag, const char *name, const vm_value *args, unsigned count);
int bind_reflection_write(struct vm_realm *realm, struct dom_element *element, const char *name, vm_value value);
int bind_reflection_equal_folded(const struct vm_string *text, const char *keyword);
int bind_reflection_bool_get(struct vm_realm *realm, vm_value receiver, int tag, const char *name, vm_value *result);
int bind_reflection_bool_set(struct vm_realm *realm, vm_value receiver, int tag, const char *name, const vm_value *args, unsigned count);
int bind_reflection_ulong_get(struct vm_realm *realm, vm_value receiver, int tag, const char *name, uint32_t fallback, vm_value *result);
int bind_reflection_ulong_set(struct vm_realm *realm, vm_value receiver, int tag, const char *name, uint32_t fallback, const vm_value *args, unsigned count);
int bind_reflection_store(struct vm_realm *realm, struct dom_element *element, const char *name, const char *text);
int bind_reflection_parse_integer(const struct vm_string *text, int *negative, uint32_t *magnitude);
int bind_object_document(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_object_window(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_object_svg_document(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_embed_svg_document(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
void bind_frames_attach(struct bind_window *window);
void bind_frames_detach(struct bind_window *window);
int bind_frames_unload(struct dom_node *root, int with_root);
void bind_frames_release(struct bind_window *window);
int bind_frames_ask(struct bind_window *window, int (*ask)(struct bind_window *each, void *argument), void *argument);
int bind_frame_parent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
struct bind_window *bind_frame_child(const struct dom_node *node);
/* Fires the navigate event of the document an iframe shows, after a script gave the element's attribute name a value (prelude.c). */
int bind_frame_source_navigate(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name);
/* The time a script sees now: the later of the window's time and the live clock, never going back; the window's own time is not moved. */
double bind_window_current_time(struct bind_window *window);
/* Makes Date follow the window's time from now on (the page's clock may leap ahead of the system's), from what it reads now. */
void bind_window_follow_page_clock(struct bind_window *window);
/* The window of the document that holds the window's embedding element, or NULL. */
struct bind_window *bind_window_frame_parent(struct bind_window *window);
/* The generation of what the window's observers measure (its document's and those of the other documents their roots are in). */
uint32_t bind_observer_generation(struct bind_window *window);
int bind_navigation_rules(const struct bind_window *source, const char *url, char **rules);
int bind_form_post_take(struct bind_window *source, const char *url, struct bind_post **post);
int bind_frame_navigate(struct bind_window *window, const struct bind_origin *initiator, const char *referrer, int referrer_policy, const char *location, size_t length, const char *rules,
    const struct bind_post *post, int *started);
void bind_frame_navigation_drop(struct bind_window *window);
void bind_frame_source_take(struct dom_element *element);
/* What a name found among the frames: a window of this agent, or the element of a frame of another agent (neither: nothing). */
struct bind_frame_found {
	struct bind_window *window;
	struct dom_element *element;
};
/* Finds the window or frame element a navigation of the source names, that the source may navigate. */
int bind_frame_find(struct bind_window *source, struct vm_string *name, struct bind_frame_found *found);
int bind_frame_top(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_frame_self(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_frame_closed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_frame_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* HTMLIFrameElement's reflected string attributes (html-reflection.c). */
int bind_iframe_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_name_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_frame_border_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_frame_border_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_scrolling_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_scrolling_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_width_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_width_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_height_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_height_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_allow_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_allow_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_align_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_align_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_margin_width_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_margin_width_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_margin_height_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_margin_height_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_long_desc_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_long_desc_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_allow_fullscreen_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_allow_fullscreen_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_loading_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_iframe_loading_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* HTMLImageElement's reflected attributes besides src (html-reflection.c). */
int bind_image_srcset_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_srcset_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_sizes_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_sizes_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_loading_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_loading_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_decoding_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_image_decoding_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* HTMLInputElement's members that override what its form is sent with (html-reflection.c). */
int bind_input_form_action_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_action_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_enctype_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_enctype_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_method_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_method_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_no_validate_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_no_validate_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_target_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_input_form_target_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The listed controls' form owner getters (html-reflection.c). */
int bind_button_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_fieldset_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_object_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_default_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_default_value_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_form_reset_outputs(struct vm_realm *realm, struct dom_element *form);
int bind_select_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_textarea_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_label_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_legend_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_option_form_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Native CSSOM getters and mutations operate on the traced source model. */
int bind_cssom_document_sheets(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_style_sheet(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_owner(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_href(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_rules(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_sheets_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_sheets_item(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_rules_length(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_insert(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_disabled_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_disabled_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_rule_info(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_rule_replace(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_parent(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_import_sheet(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_import_rewrite(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
/*
 * The sheet of one @import rule of parent (by the rule's identity), made when first asked and the same object after.
 * *sheet is NULL while there is none to show (not there yet, no URL, a sheet that imports itself).
 */
int bind_import_sheet_get(struct dom_document *document, struct bind_style_sheet *parent, uint32_t rule, struct bind_style_sheet **sheet);

/* Inline source association stays native before public CSSOM wrapper construction. */
int bind_style_sheet_get(struct dom_element *element, struct bind_style_sheet **sheet);
void bind_style_sheet_changed(struct bind_style_sheet *sheet);
/* Invalidates the cascade for a current sheet without marking its model edited. */
void bind_style_sheet_note(struct bind_style_sheet *sheet);
/* The sheet of a <style> (its inline source) or of a <link> (the one the host's sheet makes); NULL when the element has none. */
int bind_element_sheet_get(struct dom_element *element, struct bind_style_sheet **sheet);
/* Tells whether a <style> element's type attribute lets its text be a sheet (absent, empty, or text/css in any case). */
int bind_style_type_css(const struct dom_element *element);
/* Tells whether a <link> has a sheet now (one came or failed, or an earlier one stays while a new one is awaited); makes none. */
int bind_link_sheet_present(struct dom_element *element);
/* The media text that applies to a sheet now. */
struct vm_string *bind_style_sheet_media_now(struct bind_style_sheet *sheet);
int bind_cssom_link_sheet(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_title(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_type(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_null(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_media_text(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_cssom_media_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* Window-owned child CSS cascade and connected ancestor inheritance. */
int bind_frame_viewport(struct bind_window *window);
/* Publishes an object's Symbol.toStringTag label (window.c). */
int bind_define_tag(struct vm_realm *realm, struct vm_object *object, const char *name);
/* The members of the Window interface a window without a screen or a user answers by doing nothing or saying it has none (window-legacy.c). */
int bind_window_status_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_status_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_event_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_event_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_offscreen_buffering_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_offscreen_buffering_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_style_media(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_cross_origin_isolated(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_origin_agent_cluster(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_ignore(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_confirm(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_prompt(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_move_by(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_move_to(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_resize_by(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_resize_to(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_report_error(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Defines the window's members that are not in the Window table's shape (window-legacy.c). */
int bind_window_legacy_install(struct bind_window *window);
/* Tells whether a media query list written as text holds at the window's viewport, resolution, screen and color scheme (prelude.c). */
int bind_window_media_matches(struct bind_window *window, const struct vm_string *text, int *matches);
int bind_style_context_engine(struct bind_window *window, struct css_engine **engine);
/* The engine a child window has now, not brought up to its Document (NULL: none). */
struct css_engine *bind_style_context_current(const struct bind_window *window);
/* Keeps what the styles computed for a caller point at, though the cascade is made again, until as many calls let go. */
void bind_style_context_hold(struct bind_window *window);
void bind_style_context_let_go(struct bind_window *window);
int bind_style_context_query_engine(struct bind_window *window, struct css_engine **engine);
int bind_style_context_compute(struct bind_window *window, struct dom_element *element, struct css_style *style);
int bind_style_context_compute_pseudo(struct bind_window *window, struct dom_element *element, int pseudo, const struct vm_string *name, struct css_style *style);
unsigned bind_document_color_scheme(const struct dom_document *document);
void bind_style_context_release(struct bind_window *window);
/* Lets the window's transitions and animations go, and takes them from its engines. */
void bind_window_motions_release(struct bind_window *window);
/* Keeps a window's transitions and animations while they are used by code a release may run in (NULL: none), until they are let go. */
struct bind_motions *bind_window_motions_hold(struct bind_window *window);
void bind_window_motions_let_go(struct bind_motions *state);
/* Whether the window's transitions or animations have something to tell. */
int bind_window_motions_due(const struct bind_motions *state);
/* Asks for a rendering update of the window when its transitions or animations have something to tell. */
void bind_window_motions_wake(struct bind_window *window);
/* Lets go of what a child's engine changed its styles from, once a layout is made of them. */
void bind_window_child_styles_settle(struct bind_window *window, const struct css_engine *engine);
/* The animations' tick and catch-up of a window: a frame's own, else the page's (bind_host). */
int bind_window_animation_tick(struct bind_window *window, int *rest);
/* Samples the scroll and view timelines scripts hold (phase 0 before a frame's callbacks, 1 after a layout); 1 when one more layout is wanted. */
int bind_timeline_sample(struct bind_window *window, int phase, uint32_t serial);
void bind_window_animation_catch_up(struct bind_window *window);
void bind_style_memo_release(struct bind_window *window);

/* Window environment state is traced, disconnected and checkpointed by its owner. */
void bind_environment_release(struct bind_window *window);
void bind_environment_trace(struct vm_heap *heap, struct bind_window *window);

void bind_environment_disconnect(struct bind_window *window);

/* The interfaces made when a page first uses their names (surface.c). */
/* Puts the table's names on the global object in the observed order, once, after the prelude (0 or ENOMEM); constructors is the slot of an array of the interface objects by their BIND_ index. */
int bind_surface_install(struct bind_window *window, const vm_value *constructors);
/*
 * The numbers of the values made later of the accessors of bind's tables,
 * above the surface table's: a style property's by its place in the list,
 * an event handler's by its interface above its type's index, a reflected
 * member's by its place in its table.  The realm's maker
 * (bind_surface_begin) passes each to the file whose table it is.
 */
#define BIND_LAZY_STYLE		0x100000U
#define BIND_LAZY_HANDLER	0x200000U
#define BIND_LAZY_REFLECT	0x300000U
/* Gives the realm the maker of its window's values made later, before any object takes one. */
void bind_surface_begin(struct vm_realm *realm);
int bind_style_lazy_make(struct vm_realm *realm, uint32_t index, vm_value *value);
int bind_handler_lazy_make(struct vm_realm *realm, uint32_t number, vm_value *value);
int bind_reflect_lazy_make(struct vm_realm *realm, uint32_t number, vm_value *value);
/* Defines the members of an interface (a BIND_ index) that only reflect a content attribute on its prototype (reflect-table.c). */
int bind_define_reflections(struct bind_window *window, struct vm_object *prototype, int interface);
/* Gives a surface number's interface object, making it and its parents when needed (0, EINVAL or ENOMEM). */
int bind_surface_object(struct bind_window *window, uint32_t number, struct vm_object **object);
/* Gives a surface number's interface prototype; a namespace has none (0, EINVAL or ENOMEM). */
int bind_surface_prototype(struct bind_window *window, uint32_t number, struct vm_object **prototype);
/* Gives the surface number of an interface by its name (0, or ENOENT when the table has no such interface). */
int bind_surface_number(const char *name, uint32_t *number);
/* Gives the surface number of the interface of the SVG elements of a local name (0, or ENOENT when the table gives them none). */
int bind_surface_svg_element(const struct vm_string *local_name, uint32_t *number);
/* Gives the binding's interface (BIND_...) the surface interface of a number inherits from, as far up as the table's parents go (EINVAL when none). */
int bind_surface_bind_ancestor(uint32_t number, int *index);
/* Visits the slots of the objects the window keeps of the table. */
void bind_surface_trace(struct vm_heap *heap, struct bind_window *window);
/* Frees the window's arrays of the table; the realm's maker stays. */
void bind_surface_release(struct bind_window *window);
/* The name of a script group by its number; NULL for 0 and for a number the table has no group of. */
const char *bind_surface_group_name(unsigned group);

/*
 * The custom highlights (highlight.c): the natives the prelude tells the engine of them with, and the release and the marking of the window's copy.
 */
int bind_highlights_changed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_highlights_entry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_highlights_range_given(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
void bind_highlights_release(struct bind_window *window);
void bind_highlights_trace(struct vm_heap *heap, struct bind_window *window);

/* The script groups of the table (surface-group.c). */
/* Gives a script group's object of functions, evaluating the group when it is not yet (0, EINVAL, ENOMEM or VM_THROWN). */
int bind_surface_group(struct bind_window *window, unsigned group, struct vm_object **object);
/* The native that gives the prototype of the table's interface of a name (EINVAL for a name the table has not). */
int bind_surface_group_prototype(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* What the getters, the setters, the operations and the static operations of a member the group implements call. */
int bind_surface_script_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_surface_script_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_surface_script_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_surface_script_static(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* What an interface object the group constructs calls without new (it throws) and with new. */
int bind_surface_script_plain_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_surface_script_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* A native a script group's host has besides the common ones: its name, its length and its function (a name of NULL ends a list). */
struct bind_group_native {
	const char *name;
	unsigned length;
	vm_native native;
};

/* Web Locks (locks.c): the natives of the script group "locks" and of the prelude, the news of a request and the window's end. */
extern const struct bind_group_native bind_lock_group_natives[];
int bind_lock_natives(struct vm_realm *realm, struct vm_object *natives);
int bind_lock_deliver(struct bind_window *window, const struct bind_tape *tape);
/* navigator.locks: what the script group "locks" keeps once for the window (surface-group.c). */
int bind_surface_lock_manager(struct vm_realm *realm, vm_value *result);
/* A DOMStringList of the lines of a text, each ended by LF, made by the script group "string-list" (surface-group.c). */
int bind_surface_string_list(struct vm_realm *realm, const char *lines, size_t length, vm_value *result);
void bind_locks_leave(struct bind_window *window);

/*
 * Prioritized task scheduling (scheduler.c): the natives of the script group
 * "scheduler" and of the prelude, window.scheduler, and the window's queue of
 * tasks that the timers' round runs from.
 */
extern const struct bind_group_native bind_scheduler_group_natives[];
/* support() of a group's host: the built-ins the prelude's scheduler.js gave (scheduler.c). */
int bind_scheduler_native_support(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scheduler_natives(struct vm_realm *realm, struct vm_object *natives);
int bind_scheduler_install(struct bind_window *window);
int bind_scheduler_waits(const struct bind_window *window);
const struct bind_task *bind_scheduler_first(const struct bind_window *window);
int bind_scheduler_run_covered(struct vm_cover cover, struct bind_window *window);
void bind_scheduler_trace(struct vm_heap *heap, struct bind_window *window);
void bind_scheduler_drop(struct bind_window *window);

/* Byte streams (streams-bytes.c): the natives of the script group "streams-bytes" and of the prelude. */
extern const struct bind_group_native bind_streams_group_natives[];
int bind_streams_natives(struct vm_realm *realm, struct vm_object *natives);

/* The natives of the group "web-audio" (web-audio.c). */
extern const struct bind_group_native bind_web_audio_natives[];
/* Ends the audio contexts a window computes, as it is detached (web-audio.c). */
void bind_web_audio_forget(struct bind_window *window);
/* Lets go of the record of a window's audio worklets, as it is released (web-audio.c). */
void bind_web_audio_window_release(struct bind_window *window);

/* The realm's host hook that takes a WebAssembly module to compile away from its thread (wasm-compile.c, vm_compile_wasm_later). */
int bind_wasm_later(struct vm_realm *realm, struct wasm_compiling *compiling, const vm_value *request);
/* Lets go of the modules a window waits for, as it is detached (wasm-compile.c). */
void bind_wasm_forget(struct bind_window *window);

/* The natives of the group "geometry" (surface-geometry.c). */
extern const struct bind_group_native bind_geometry_natives[];
/* The natives of the group "svg-values" (svg-geometry.c). */
extern const struct bind_group_native bind_svg_values_natives[];
/* Calls a function of the group of an interface with numbers (surface-group.c). */
int bind_surface_group_call(struct vm_realm *realm, const char *interface, const char *name, const vm_value *args, unsigned count, vm_value *result);

/* The geometry members of SVG elements (svg-geometry.c): those of SVGElement and SVGGraphicsElement, then of SVGSVGElement. */
int bind_svg_owner_element_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_viewport_element_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_nearest_viewport_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_farthest_viewport_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_bbox(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_ctm(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_screen_ctm(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_get_element_by_id(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_create_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_svg_create_length(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);


/* Trusted Types (trusted-types.c): the kinds of trusted values, whose numbers the script group "trusted-types" reads. */
enum bind_trusted_kind {
	BIND_TRUSTED_HTML = 1,
	BIND_TRUSTED_SCRIPT,
	BIND_TRUSTED_SCRIPT_URL
};
/* Whether a value is a trusted value the engine made (1), with its kind and string; runs and allocates nothing. */
int bind_trusted_value(vm_value value, int *kind, vm_value *string);
/* The realm's code_like hook: 1 with the string of a TrustedScript, else 0. */
int bind_trusted_code(struct vm_realm *realm, vm_value value, vm_value *string);
/*
 * One place that takes a trusted value: the kind it takes, the start of the exception's message, the name the default
 * policy and a violation's sample tell, and whether null is the empty string.
 */
struct bind_trusted_sink {
	int kind;
	const char *prefix;
	const char *name;
	int null_empty;
};
/* Turns a sink's value into the string to use, by the rules of the document's window (0, VM_THROWN or an error number); leaves it when the window requires no trusted value.  The caller has pinned value. */
int bind_trusted_apply(struct vm_realm *realm, struct dom_document *document, const struct bind_trusted_sink *sink, vm_value *value);
/* The native trustedString(value, text, name): the string to use at the sink of the name in this realm's window, from the value the page gave and its string; throws when the document refuses it. */
int bind_trusted_string(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The native skipsContent(element): whether content-visibility skips the content of the element now (computed.c). */
int bind_skips_content(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The native trustedInnerText(element, value): what innerText puts in the element, from the value the page gave (as it is but in a script whose window requires trusted values); throws when the document refuses it. */
int bind_trusted_inner_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Judges a javascript: URL's decoded script in the window it is about to run in: puts the script to run in judged, or clears *allowed.  Runs the microtasks the default policy queued. */
int bind_trusted_url_script(struct bind_window *window, const uint16_t *source, size_t length, struct wb_units *judged, int *allowed);
/* Judges a string that eval or a Function constructor makes into code: 0 lets it be compiled, VM_THROWN has thrown the EvalError. */
int bind_trusted_compile(struct vm_realm *realm, struct dom_document *document, const struct vm_string *source, int function);
/* Judges the value given to an attribute of an element (its namespace a DOM_NS_*, its local name) by the rules of the element's window; prefix starts the exception's message.  The caller has pinned value. */
int bind_trusted_attribute(struct vm_realm *realm, struct dom_element *element, int ns, const struct vm_string *name, const char *prefix, vm_value *value);
/* The same for a property that reflects the attribute; one that takes a plain string is left. */
int bind_trusted_property(struct vm_realm *realm, struct dom_element *element, int tag, const char *attribute, vm_value *value);
/* Puts trustedTypes on the window's global object (0 or ENOMEM). */
int bind_trusted_install(struct bind_window *window);
/* The natives of the group "trusted-types" (trusted-types.c). */
extern const struct bind_group_native bind_trusted_natives[];
/* The natives of the group "typed-om" (typed-om.c). */
extern const struct bind_group_native bind_typed_om_natives[];
/* The natives of the group "typed-om-style" (typed-om.c). */
extern const struct bind_group_native bind_typed_om_style_natives[];
/* The natives of the group "typed-om-reify" (typed-om.c). */
extern const struct bind_group_native bind_typed_om_reify_natives[];
/* The natives of the group "typed-om-map", an element's attributeStyleMap, and the style rules' styleMap the prelude asks for (typed-om.c). */
extern const struct bind_group_native bind_typed_om_map_natives[];
int bind_typed_om_attribute_map(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_typed_om_install(struct vm_realm *realm, struct vm_object *natives);
int bind_typed_om_computed_map(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_typed_om_factory(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The natives of the group "url-pattern" (url-pattern.c). */
extern const struct bind_group_native bind_url_pattern_natives[];
/* The rendering update's observer steps: the ResizeObservers report, then the IntersectionObservers' entries are made (environment.c). */
int bind_environment_rendering(struct bind_window *window);
int bind_environment_rendering_covered(struct vm_cover cover, struct bind_window *window);
/* Asks for a rendering update when none is asked for (timer.c). */
int bind_rendering_request(struct bind_window *window);
void bind_window_reveal_request(struct bind_window *window);
/* Tells whether the window has a listener or a handler of an event type (event.c). */
int bind_window_listens(struct bind_window *window, const char *type);
/* The same for a scroll: the update runs before the next present when none has run since the last (timer.c). */
int bind_rendering_request_prompt(struct bind_window *window);
/* Queues the task that tells the page whether the content of an element with content-visibility auto is skipped now (environment.c). */
int bind_visibility_changed(struct bind_window *window, struct dom_element *element);
/*
 * Reports an error the engine found that no script threw: an error event at the window with the message, the
 * document's URL, line and column 0 and a null error; the console gets the message unless a listener cancels it (window.c).
 */
void bind_report_message(struct bind_window *window, const char *message);

/* The registered observer lists, the records and their delivery (mutation.c). */
void bind_mutation_trace(struct vm_heap *heap, struct bind_window *window);
void bind_mutation_disconnect(struct bind_window *window);
void bind_mutation_release(struct bind_window *window);
int bind_mutation_prepare(struct bind_window *window);
void bind_mutation_slot_changed(struct dom_document *document, struct dom_element *slot);
int bind_mutation_requeue(struct bind_window *window);
void bind_mutation_dropped(struct bind_window *window, int all);
int bind_mutation_custom(struct vm_realm *realm, vm_value observer, vm_value names);
int bind_custom_concerns(const struct dom_element *element, const struct vm_string *name);
int bind_mutation_adopted(struct dom_document *origin, struct dom_node *node);
int bind_mutation_moved(struct dom_node *node);
int bind_mutation_made(struct bind_window *caller, struct dom_node *root);
int bind_custom_parsed(struct vm_cover cover, struct dom_document *document, int step, struct vm_string *name, struct vm_object *registry, struct dom_element **element);
int bind_mutation_forms_children(struct bind_window *window, struct dom_node *parent, struct dom_node *const *nodes, size_t count);
int bind_mutation_forms_attribute(struct bind_window *window, struct dom_element *element, struct vm_string *name, int ns);
int bind_mutation_forms_reset(struct bind_window *window, struct dom_element *form);
int bind_mutation_attribute(struct dom_document *document, struct dom_element *element, struct vm_string *name, int ns, struct vm_string *namespace_uri, struct vm_string *old_value);
int bind_character_data_replace(struct dom_node *node, size_t offset, size_t count, const uint16_t *units, size_t length);
int bind_mutation_character_interest(struct dom_node *node);
int bind_mutation_character_data(struct dom_document *document, struct dom_node *node, struct vm_string *old_value);
int bind_mutation_watched(struct dom_node *node);
int bind_mutation_children(struct bind_window *window, struct dom_node *parent, struct dom_node *const *added, size_t added_count, struct dom_node *const *removed, size_t removed_count, struct dom_node *previous, struct dom_node *next);
int bind_mutation_parsed(struct dom_document *document, struct dom_node *parent, struct dom_node *node, int removed, struct dom_node *previous, struct dom_node *next);
int bind_environment_attribute_mutation(struct dom_document *document, struct dom_element *element, struct vm_string *name, int ns, struct vm_string *namespace_uri, struct vm_string *old_value);
int bind_environment_character_mutation(struct dom_document *document, struct dom_node *node, struct vm_string *old_value);
int bind_empty_node_list(struct bind_window *window, vm_value *result);
int bind_environment_children_mutation(struct bind_window *window, struct dom_node *parent, struct dom_node *const *added, size_t added_count, struct dom_node *const *removed, size_t removed_count, struct dom_node *previous, struct dom_node *next);

/* Markup (markup.c). */
int bind_template_contents(struct dom_element *element, struct dom_node **contents);
int bind_cssom_shadow_sheets(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_attach_shadow(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
extern const struct bind_interface bind_html_slot_element_interface;
int bind_slot_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_slot_name_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_assigned_slot_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_shadow_root_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_root_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_node_is_equal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_node_is_same(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_node_lookup_prefix(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_node_lookup_namespace_uri(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_node_is_default_namespace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_namespace_is(int ns, const struct vm_string *uri, const struct vm_string *string);
int bind_markup_contextual_fragment(struct vm_realm *realm, struct dom_node *node, vm_value text, struct dom_node **fragment);
int bind_inner_html_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_inner_html_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_markup_put(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_html_unsafe(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_outer_html_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_outer_html_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_insert_adjacent_html(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_insert_adjacent_element(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_insert_adjacent_text(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Web Storage (storage.c). */
int bind_local_storage(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_session_storage(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The inline style (style.c). */
int bind_style_install(struct bind_window *window);
/* CSS.supports and CSS.escape, which the table of the CSS namespace names. */
int bind_css_supports(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_css_escape(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* CSS.registerProperty and CSS.highlights, whose functions the prelude keeps in the window (typed-om.c). */
int bind_css_register_property(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_css_highlights(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_style_property_name(struct vm_realm *realm, struct wb_units *units, struct vm_string **name);
int bind_style_valid(struct vm_realm *realm, const struct vm_string *name, const struct vm_string *value, int *valid);
int bind_style_is_shorthand(const struct vm_string *name);
int bind_style_declared_text(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, vm_value *result);
int bind_style_put(struct vm_realm *realm, struct dom_element *element, struct vm_string *name, struct vm_string *value);
int bind_style_take_off(struct vm_realm *realm, struct dom_element *element, struct vm_string *name);
int bind_style_names(struct vm_realm *realm, struct dom_element *element, vm_value *result);

/* The computed style (computed.c). */
int bind_get_computed_style(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_computed_element(vm_value value, struct dom_element **element);
int bind_computed_font_size(struct bind_window *window, struct dom_element *element, double *size);
int bind_computed_rendered(struct bind_window *window, struct dom_element *element, int *rendered);
int bind_computed_value(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, vm_value *result);
/* For computedStyleMap: a value of the element's own style (computed with plain, resolved else), and the listed names. */
int bind_computed_declared(struct vm_realm *realm, struct dom_element *element, const struct vm_string *name, int plain, vm_value *result);
int bind_computed_names(struct vm_realm *realm, struct dom_element *element, vm_value *result);
int bind_check_visibility(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_computed_held(struct vm_realm *realm, vm_value declaration, const char *name, int *held);
void bind_computed_exact(int exact);
int bind_computed_animation_elapsed(struct vm_realm *realm, vm_value declaration, int index, double *elapsed);
int bind_computed_animation_root(struct vm_realm *realm, vm_value declaration, vm_value *result);
int bind_computed_transition_change(struct vm_realm *realm, vm_value declaration, const char *name, uint32_t *serial, double *elapsed, const uint16_t **from, size_t *length);
size_t bind_computed_count(void);
size_t bind_computed_length(struct dom_element *element);
int bind_computed_name(struct dom_element *element, size_t index, struct vm_string **name);
const char *bind_computed_fallback_name(size_t index);
int bind_style(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The Selectors API, classList and dataset (query.c). */
int bind_query_selector(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_query_selector_all(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_matches(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webkit_matches_selector(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_closest(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_class_list(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_class_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_part_list_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_part_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_sandbox_list_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_sandbox_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_link_rel_list_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_link_rel_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_anchor_rel_list_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_anchor_rel_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_for_list_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_output_for_list_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_script_blocking_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_script_blocking_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dataset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_split_classes(struct vm_realm *realm, const struct vm_string *classes, struct vm_object *names);

/* The geometry of elements and the window's scrolling (geometry.c). */
int bind_geometry_install(struct bind_window *window);
/* Makes DOMRect inherit from DOMRectReadOnly, which the table has made (geometry.c); constructors is bind_surface_install's. */
int bind_geometry_inherit(struct bind_window *window, const vm_value *constructors);
/* The members of DOMRectReadOnly the table gives it (geometry.c). */
int bind_dom_rect_readonly_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_rect_readonly_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_rect_to_json(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_rect_readonly_from_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* QuotaExceededError and DOMError, whose interfaces the table makes (exception.c). */
int bind_quota_exceeded_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_quota_exceeded_quota(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_quota_exceeded_requested(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_error_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_error_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_dom_error_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* GPUPipelineError (exception.c): new of it, its reason, and the one a promise is rejected with. */
int bind_gpu_pipeline_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_gpu_pipeline_reason(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_gpu_pipeline_error(struct bind_window *window, int internal, const char *message, vm_value *value);
/* BarProp's visible and External's two operations (window-legacy.c). */
int bind_window_bar_prop_visible(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_external_ignore(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_element_padding_origin(struct bind_window *window, struct dom_element *element, double *x, double *y);
void bind_element_layout_point(struct bind_window *window, struct dom_element *element, double *x, double *y);
int bind_element_layer_origin(struct bind_window *window, struct dom_element *element, int *found, double *x, double *y);
void bind_window_scroll(const struct bind_window *window, double *x, double *y);
void bind_window_scroll_move(struct bind_window *window, double x, double y);
void bind_scroll_target_into_view(struct bind_window *window, struct dom_element *element, int stay);
int bind_get_bounding_client_rect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_client_rects(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_rect_list_create(struct vm_realm *realm, const vm_value *rects, uint32_t count, vm_value *result);
int bind_client_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
void bind_geometry_content_size(struct bind_window *window, struct dom_element *element, double *width, double *height);
double bind_geometry_document_position(struct dom_element *element, int top);
int bind_client_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_client_top(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_current_css_zoom(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_client_left(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_top(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_left(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_top_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_position_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_offset_width(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_offset_height(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_offset_parent(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_offset_top(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_offset_left(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_scroll_to(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_scroll_by(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_element_scroll_to(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_element_scroll_by(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_into_view(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_scroll_into_view_if_needed(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_scroll_x(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_window_scroll_y(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Web Crypto (subtle.c): the window's crypto object and what its interfaces do (the natives the surface table names are declared by its generated file). */
int bind_subtle_install(struct bind_window *window);
void bind_subtle_trace(struct vm_heap *heap, struct bind_window *window);
int bind_crypto_get_random_values(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_crypto_random_uuid(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_crypto_subtle(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The window's environment: navigator, screen, performance, location and Image (environment.c). */
int bind_environment_install(struct bind_window *window);
/* The members of the performance interfaces the table gives natives (environment.c). */
int bind_performance_entry_json(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_legacy_navigation_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_legacy_navigation_json(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_measure_detail(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_navigation_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_resource_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_timing_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_performance_timing_json(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* performance.eventCounts (environment.c): counts a trusted event of a listed type, and the members of EventCounts. */
int bind_performance_count_event(struct bind_window *window, const struct vm_string *type);
/*
 * The listeners of a counted event (type: its number) have run: the event waits for the next rendering update to become
 * an entry.  held is a pointerdown's serial while its interaction is not known (bind/interaction.c), 0 otherwise.
 */
void bind_performance_event_dispatched(struct bind_window *window, int type, const struct bind_event *event, double processing_start, uint64_t interaction, uint32_t held);
/* The interaction of the pointerdown held under a serial is known (0 for none): its entry can be made. */
void bind_performance_event_released(struct bind_window *window, uint32_t serial, uint64_t interaction);
/* A rendering update of the window ended: the events that waited for it become entries, for those who want them. */
void bind_performance_event_presented(struct bind_window *window);
/* The getters of PerformanceEventTiming (the interface table's native). */
int bind_performance_event_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_has(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_entries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_keys(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_values(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_counts_for_each(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
double bind_epoch_milliseconds(void);
int bind_document_create_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_location_part(struct bind_window *window, int part, vm_value *value);
int bind_scroll_to_fragment(struct bind_window *window, const struct wb_buffer *fragment, int stay, int *found);
int bind_mark_fragment(struct bind_window *window, const struct wb_buffer *fragment, int *found);
/* How a fragment names an element (bind_fragment_match). */
#define BIND_FRAGMENT_NONE	0
#define BIND_FRAGMENT_ID	1
#define BIND_FRAGMENT_NAME	2
int bind_fragment_target(struct bind_window *window, const struct wb_buffer *fragment, struct dom_node **target);
int bind_fragment_match(const struct dom_element *element, const char *bytes, size_t length, int *match);

/* The window and the shared helpers (window.c). */
struct bind_window *bind_window_of(struct vm_realm *realm);
int bind_window_stop_loading(struct bind_window *window);
struct bind_window *bind_window_incumbent(struct vm_realm *realm);
int bind_window_set_target_name(struct bind_window *window, const char *utf8, size_t length);
int bind_window_target_name(const struct bind_window *window, struct wb_buffer *out);
int bind_window_install(struct bind_window *window);
int bind_throw_illegal(struct vm_realm *realm);
int bind_illegal_constructor(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_string(struct vm_realm *realm, const char *ascii, vm_value *value);
int bind_define_operation(struct vm_realm *realm, struct vm_object *object, const char *name, unsigned length, vm_native method);
int bind_install_prelude(struct bind_window *window);
/* The node a StaticRange of an editing host's edit (bind_editing_target and the like) starts at, into *start (NULL: none). */
int bind_editing_range_start(struct bind_window *window, struct dom_node *host, struct vm_cell *range, struct dom_node **start);
/* parseURL(input, base) (prelude.c): the parts of the URL as an array of strings, or null when it does not parse; the order is that of bind/prelude/url.js. */
int bind_prelude_parse_url(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Gives the function a script group's source evaluates to (bind/surface-js/<name>.js), compiled once for the heap (0, ENOENT for no such group, or an error number). */
int bind_prelude_group(struct vm_realm *realm, const char *name, vm_value *function);
/* Gives the top-level window of a frame's window (NULL: none; see bind/prelude.c). */
int bind_prelude_joint_top(struct vm_realm *realm, struct bind_window *window, struct bind_window **top);
void bind_requests_release(struct bind_window *window);
void bind_requests_cancel(struct bind_window *window);
/* The WebSockets of a window (websocket.c): the natives of the prelude's, and the sockets let go as the window goes. */
int bind_socket_natives(struct vm_realm *realm, struct vm_object *natives);
void bind_sockets_release(struct bind_window *window);
void bind_sockets_cancel(struct bind_window *window);
int bind_follow_hyperlink(struct bind_window *window, struct dom_element *element, int user);
int bind_viewport_steps_pending(const struct bind_window *window);
int bind_viewport_steps(struct vm_cover cover, struct bind_window *window);
/* The steps of cookieStore's change events (prelude.c): whether changes wait, firing them, and the end of the window's watch. */
int bind_cookie_steps_pending(const struct bind_window *window);
int bind_cookie_steps(struct bind_window *window);
void bind_cookie_watch_end(struct bind_window *window);
/* The calls of the FinalizationRegistry objects whose cleanup function is of the window's realm (timer.c): whether some wait, and a round of them. */
int bind_finalization_waits(const struct bind_window *window);
int bind_finalization_steps(struct vm_cover cover, struct bind_window *window);
/* The scroll events (geometry.c): fired in a rendering update, the user's scrollend once settled, and the listeners that ask for them. */
int bind_scroll_steps(struct bind_window *window);
int bind_scroll_waiting(const struct bind_window *window);
int bind_scroll_settle(struct bind_window *window);
int bind_scroll_settle_due(const struct bind_window *window, double *due);
void bind_scroll_watch(struct bind_window *window, vm_value target, const struct vm_string *type);
void bind_scroll_trace(struct vm_heap *heap, struct bind_window *window);
void bind_list_reveal_later(struct dom_element *select);
/* The op of an animation of an element's ::before or ::after has the pseudo-element shifted by 4 added. */
int bind_animation_sync(struct bind_window *window, int op, struct dom_element *element, const struct vm_string *name, double delay, double duration, double iterations, uint32_t serial);
/*
 * The transition events (prelude.c): a pass of the page's layouts begins (the pass number is counted natively), a property of an element
 * changed its value from the last pass (the prelude starts its events), and the pass ends (the prelude drops the transitions of the
 * properties the pass did not report).  Nothing is called while no transition runs and no value changed.  The property's number of a
 * ::before's or ::after's transition has the pseudo-element above DOM_TRANSITION_PSEUDO_SHIFT (dom.h).
 */
int bind_transition_enabled(const struct bind_window *window);
uint32_t bind_transition_begin(struct bind_window *window);
int bind_transition_start(struct bind_window *window, struct dom_element *element, const char *name, int property, double delay, double duration, uint32_t serial);
int bind_transition_end(struct bind_window *window);
/* A key of the resolved value of a property (a number bind_computed_property gives) of a laid-out style (computed.c): equal keys, equal values; 0 for a property not reported. */
int bind_computed_property(const char *name, const char **canonical);
int bind_computed_key(const struct css_style *style, int property, double *key);
/* Whether the key of such a property is the same under any zoom of the document (computed.c): a color, an opacity, a visibility. */
int bind_computed_zoomless(int property);
/* Writes the resolved value of such a property of a style when the layout does not decide it (computed.c): 1, or 0 for one it decides (or no memory). */
int bind_computed_style_text(const struct css_style *style, int property, struct wb_units *out);
/* Writes the computed value of such a property of a style without a layout box (computed.c): 1 on success, or 0 on failure. */
int bind_computed_property_text(const struct css_style *style, const struct bind_box *box, int property, struct wb_units *out);
/* The kind of the value of such a property for a transition (computed.c): 0, or two kinds that do not agree, give none unless it allows the discrete. */
uint32_t bind_computed_smooth(const struct css_style *style, int property);
/* Whether a transition moves such a property between values of two kinds bind_computed_smooth gave (computed.c). */
int bind_computed_smooth_between(int property, uint32_t from, uint32_t to);
int bind_units(struct vm_realm *realm, const uint16_t *units, size_t length, vm_value *value);
/*
 * A script's value as a string (WebIDL's DOMString), three ways.  bind_to_string gives one that is never moved, a copy when the value's own
 * may be: for a C structure that keeps it for long, and for a DOM function that takes a string.  Code that only reads the characters
 * has the other two: bind_value_to_units appends them to units, which the caller releases on a failure too, and bind_value_to_string gives the
 * string itself, which may move, in a slot the caller has pinned.
 */
int bind_to_string(struct vm_realm *realm, vm_value value, struct vm_string **string);
int bind_value_to_string(struct vm_realm *realm, vm_value value, vm_value *string);
int bind_value_to_units(struct vm_realm *realm, vm_value value, struct wb_units *units);
int bind_to_atom(struct vm_realm *realm, vm_value value, int lower, struct vm_string **atom);
int bind_get_option(struct vm_realm *realm, vm_value options, const char *name, int *present, vm_value *value);

/* DOM traversal keeps callback and candidate graphs collectible. */
int bind_traversal_install(struct bind_window *window);
int bind_filter_callback(struct vm_realm *realm, vm_value filter, struct dom_node *node, uint32_t *accepted);
int bind_create_node_iterator(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_create_tree_walker(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Script-created documents share checked namespace creation and binding snapshots. */
int bind_create_element_ns(struct vm_realm *realm, struct dom_document *document, struct vm_string *uri, struct vm_string *qualified, struct dom_element **created);
int bind_validate_and_extract(struct vm_realm *realm, struct vm_string *uri, struct vm_string *qualified, int attribute, struct vm_string **prefix, struct vm_string **local);

/* Attr, NamedNodeMap and the Element methods that take or give attributes (attr.c). */
int bind_named_node_map(struct vm_realm *realm, struct dom_element *element, vm_value *result);
int bind_attribute_qualified(struct vm_realm *realm, const struct dom_attribute *attribute, struct vm_string **qualified);
int bind_attribute_local_name_valid(const struct vm_string *name);
int bind_get_attribute_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_attribute_node_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_attribute_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_attribute_node_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_remove_attribute_node(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_attribute_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_remove_attribute_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* What a name of a window stands for among its document's elements, frames aside (collection.c): 1 and *value, 0, or a negative errno. */
int bind_window_named_items(struct bind_window *window, vm_value key, vm_value *value);

/* A legacy platform object's indices and names (collection.c). */
int bind_legacy_index_key(vm_value key, uint32_t *index);
int bind_legacy_name_visible(struct vm_heap *heap, struct vm_object *object, vm_value key);
extern const struct vm_native_operations bind_form_native;
extern const struct vm_native_operations bind_select_native;
extern const struct vm_native_operations bind_document_named_native;
int bind_document_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_document_implementation(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Nodes (node.c). */
int bind_wrap(struct bind_window *window, struct dom_node *node, vm_value *value);
int bind_elements_from_point(struct vm_realm *realm, struct dom_node *scope, const char *method, const char *interface, const vm_value *args, unsigned count, int all, vm_value *result);
int bind_wrap_or_null(struct bind_window *window, struct dom_node *node, vm_value *value);
struct dom_node *bind_node_of(vm_value value);
/* The interface (a BIND_ index, or past them a surface table's) a node's wrapper has. */
int bind_node_interface_index(const struct dom_node *node);
struct bind_window *bind_document_window(struct dom_document *document);
int bind_interface_prototype(struct bind_window *window, struct dom_document *document, int index, struct vm_object **prototype);
int bind_this_node(struct vm_realm *realm, vm_value this_value, struct dom_node **node);
int bind_argument_node(struct vm_realm *realm, vm_value value, struct dom_node **node);
int bind_text_content(const struct dom_node *node, struct wb_units *units);
int bind_child_text_content(const struct dom_node *node, struct wb_units *units);
int bind_replace_all_text(struct vm_realm *realm, struct dom_node *node, const uint16_t *units, size_t length);
int bind_validate_replace_all(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node);
int bind_validate_replace(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *child);
int bind_validate_insert(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *reference);
const char *bind_move_interface(const struct dom_node *parent);
int bind_validate_move(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *reference);
int bind_split_text(struct vm_realm *realm, struct dom_node *node, uint32_t offset, struct dom_node **created);
/*
 * The registry a copy gives the nodes with the null custom element registry (DOM's fallback registry): a registry
 * object or null, and whether the copy passes one at all (cloneNode passes none, and they keep the null one).
 */
struct clone_registry {
	vm_value fallback;
	int given;
};
int bind_clone_node(struct vm_realm *realm, struct dom_document *document, struct dom_node *source, int deep, const struct clone_registry *registry, struct dom_node **created);
int bind_clone_document(struct vm_realm *realm, struct dom_document *source, int deep, struct dom_document **created);
int bind_document_windowless(struct vm_realm *realm, struct dom_document *source, struct dom_document **created);
int bind_document_import(struct vm_realm *realm, struct dom_document *document, vm_value node, int deep, const struct clone_registry *registry, vm_value *result);
int bind_template_inert(const struct dom_node *node);
int bind_images_adopted(struct dom_node *node);
int bind_insert(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *reference);
int bind_move(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *reference);

/*
 * A rooted list of nodes that outlives their tree edges: a node's children, or the node itself (mixin.c).
 * Every registered root belongs to heap until release, including partially acquired snapshots.
 */
struct bind_node_snapshot {
	struct vm_heap *heap;
	struct dom_node **nodes;
	struct vm_cell **roots;
	size_t count;
	size_t registered;
};
int bind_node_snapshot_capture(struct dom_node *node, int children, struct bind_node_snapshot *snapshot);
void bind_node_snapshot_release(struct bind_node_snapshot *snapshot);
int bind_adopt_with_removal(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node);
/* Insertions that make one record for a whole change (node.c). */
int bind_remove_node(struct bind_window *window, struct dom_node *node);
int bind_insert_nodes(struct bind_window *window, struct dom_node *parent, struct dom_node *node, struct dom_node *reference, struct bind_node_snapshot *inserted);
int bind_insert_finish(struct bind_window *window, const struct bind_node_snapshot *inserted);
int bind_replace_all(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node);
int bind_replace_child(struct vm_realm *realm, struct dom_node *parent, struct dom_node *node, struct dom_node *child);
int bind_notify_style_parent(struct dom_node *parent);

/*
 * The nodes of the arguments of append, prepend and replaceChildren, converted to one node: a node as it is, any other value
 * as a text node, and a fragment holding them when there are not exactly one.  Every node is rooted until release (mixin.c).
 */
struct bind_converted {
	struct vm_heap *heap;
	struct vm_cell **slots;
	struct vm_cell *fragment;
	struct dom_node *node;
	unsigned registered;
	int fragment_registered;
};
int bind_convert_nodes(struct vm_realm *realm, struct dom_node *parent, const vm_value *args, unsigned count, struct bind_converted *converted);
void bind_converted_nodes_release(struct bind_converted *converted);
int bind_array_create(struct vm_realm *realm, struct vm_object **array);
/* Adds the media natives (mediaState, mediaCall, ...) to the object the prelude is given (media.c). */
int bind_media_natives(struct vm_realm *realm, struct vm_object *natives);
/* Adds the object URL natives (setObjectUrlReader, objectUrlLeaves) to the object the prelude is given (object-url.c). */
int bind_object_url_natives(struct vm_realm *realm, struct vm_object *natives);
/* Adds the object URL native (objectUrlRecord) to the object the network prelude is given (object-url.c). */
int bind_object_url_net_natives(struct vm_realm *realm, struct vm_object *natives);
/* Adds the canvas natives (canvasReset, canvasRead, ...) to the object the prelude is given (canvas.c). */
int bind_canvas_natives(struct vm_realm *realm, struct vm_object *natives);
/*
 * Tells the heap the bytes a cell's pictures take outside it (now), where it
 * was told *told of them before, and keeps the new count in *told.  A cell
 * that lets go of its pictures tells 0, in its finalizer too (canvas.c).
 */
void bind_external_tell(struct vm_heap *heap, size_t *told, size_t now);
/* Collects for pixels that cannot be had, unless a failed try before rests it; a canvas surface's reclaim (context: struct bind_canvas_reclaim) (canvas.c). */
int bind_reclaim(void *context);
/* Takes how the try after bind_reclaim went; a canvas surface's retried (canvas.c). */
void bind_reclaim_retried(void *context, int error);
/* Tells whether an allocation that failed with error is to be tried once more, after a collection when it was short of memory (canvas.c). */
int bind_reclaim_retry(struct bind_canvas_reclaim *record, int error);
struct bind_image_bitmap *bind_image_bitmap_of(vm_value value);
int bind_image_bitmap_make(struct vm_realm *realm, struct img_bitmap *taken, int origin_clean, vm_value *result);
int bind_image_bitmap_clone(struct vm_realm *realm, const struct bind_image_bitmap *image, vm_value *result);
void bind_image_bitmap_detach(struct vm_heap *heap, struct bind_image_bitmap *image);
/* An ImageBitmap's picture held once more, for a message that leaves the heap (image-bitmap.c). */
int bind_image_bitmap_picture(struct vm_realm *realm, const struct bind_image_bitmap *image, struct img_bitmap *copy);
/* An OffscreenCanvas of a size without a context (offscreen.c). */
int bind_canvas_offscreen_make(struct vm_realm *realm, uint64_t width, uint64_t height, vm_value *result);
int bind_image_bitmap_natives(struct vm_realm *realm, struct vm_object *natives);

/* Writes the origin a window's GPU session is kept for: its tuple, or "null#<id>" for another (webgl.c). */
void bind_gpu_origin_write(const struct bind_window *window, char *text, size_t capacity);

/* Whether the window's animation callbacks wait for the device, as bind_webgl_deliver settled it (webgl.c). */
int bind_webgl_behind(const struct bind_window *window);
/* Adds the Media Source Extensions natives (mseAttach, mseAppend, ...) to the object the prelude is given (mse.c). */
int bind_mse_natives(struct vm_realm *realm, struct vm_object *natives);
/* A frame's window that held or asked for full screen is retired: its ancestors in this agent put their iframes away (prelude.c). */
void bind_window_fullscreen_gone(struct bind_window *window);
/* Tells whether a window's document may use a feature (BIND_PERMISSION_*): its frames give it, and its own declaration does not keep it out (webauthn.c). */
int bind_window_permitted(struct bind_window *window, unsigned permission);
/* Adds the clipboard's natives (setClipboardHook, clipboardWrite, clipboardRefusal, clipboardLeave, clipboardCommand, clipboardSelected, clipboardRead, clipboardReadState) to the object the prelude is given (clipboard.c). */
int bind_clipboard_natives(struct vm_realm *realm, struct vm_object *natives);
/* Lets go of the writes and reads of the clipboard a window's scripts wait for, as the window goes: their promises never settle. */
void bind_clipboard_end(struct bind_window *window);
/* Fires an event the prelude made at a target, as a trusted event of the browser's; whether a listener canceled it (prelude.c). */
int bind_prelude_fire(struct vm_realm *realm, vm_value target, vm_value event, const char *type, int *canceled);

/*
 * Works out the features (BIND_PERMISSION_*) the document of an origin in an iframe gets: those its parent's document has
 * that the iframe's allow attribute gives it, or, for one the attribute does not name, that its origin being the
 * parent's gives it (webauthn.c).  A parent without a window gives nothing.  Returns 0, or ENOMEM.
 */
int bind_frame_permissions(struct dom_element *frame, const struct bind_origin *origin, unsigned *permissions);
/* Adds the WebAuthn natives (webauthnAvailable, webauthnBegin, webauthnCancel) to the object the prelude is given (webauthn.c). */
int bind_webauthn_natives(struct vm_realm *realm, struct vm_object *natives);
/* Ends a window's WebAuthn requests: tells the program they are over (cancel) when asked, and lets the records go. */
void bind_webauthn_end(struct bind_window *window, int cancel);

/* Adds the native that tells the prelude what navigator.userAgentData is made of (environment.c). */
int bind_navigator_natives(struct vm_realm *realm, struct vm_object *natives);
/* The XMLSerializer native: the node as XML (xml.c). */
int bind_xml_serialize(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Adds the natives that make a DOMParser's document (parseDocument) and write a node as XML (serializeXml) to the object the prelude is given (implementation.c). */
int bind_implementation_natives(struct vm_realm *realm, struct vm_object *natives);
int bind_get_html(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_aria_elements(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_aria_set_elements(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_array_push_node(struct bind_window *window, struct vm_object *array, struct dom_node *node);
int bind_throw_dom(struct vm_realm *realm, const char *name, const char *message);
/* Makes a DOMException of a name with a message, as new DOMException does, in a window that has the interface (exception.c). */
int bind_dom_exception(struct bind_window *window, struct vm_string *name, struct vm_string *message, vm_value *exception);
int bind_dom_refusal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_navigation_entry(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_navigation_refusal(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* The directive to be put to a window's document (text-target.c): sets it (NULL: takes the marks away), and releases the record. */
int bind_window_set_text_directive(struct bind_window *window, const char *directive, int allowed);
void bind_window_release_text_target(struct bind_window *window);
void bind_text_target_trace(struct vm_heap *heap, struct bind_window *window);
int bind_element_style(struct bind_window *window, struct dom_element *element, struct css_style *style);
int bind_range_between(struct bind_window *window, struct dom_node *start, uint32_t start_offset, struct dom_node *end, uint32_t end_offset, vm_value *result);
void bind_scroll_range_into_view(struct bind_window *window, struct dom_node *node, uint32_t offset, struct dom_node *end, uint32_t end_offset, int stay);
/* The natives of cookieStore (document.c): the cookies of the window's document, and one written to it. */
int bind_cookie_list(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_cookie_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_cookie_changes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Makes a DOMRect (geometry.c). */
int bind_rect_create(struct bind_window *window, double x, double y, double width, double height, vm_value *value);
struct dom_node *bind_following(const struct dom_node *node, const struct dom_node *root);
int bind_element_by_id(struct vm_realm *realm, struct dom_node *root, const vm_value *args, unsigned count, vm_value *result);
struct dom_element *bind_first_element_child(const struct dom_node *node);

/* The mixins' getters and methods shared by several interfaces (node.c). */
int bind_children(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_first_element_child_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_last_element_child_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_child_element_count(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_append(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_replace_children(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_move_before(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_prepend(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_remove(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_before(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_after(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_replace_with(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_previous_element_sibling(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_next_element_sibling(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_elements_by_tag_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_elements_by_class_name(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_get_elements_by_tag_name_ns(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Live collections of the document-order queries and of child nodes (collection.c, mixin.c). */
int bind_collection_tag_name(struct vm_realm *realm, struct dom_node *root, struct vm_string *name, struct vm_string *lower, vm_value *result);
int bind_collection_class_name(struct vm_realm *realm, struct dom_node *root, struct vm_object *names, vm_value *result);
int bind_collection_namespace_name(struct vm_realm *realm, struct dom_node *root, struct vm_string *local, struct vm_string *space, vm_value *result);
int bind_collection_element_name(struct vm_realm *realm, struct dom_node *root, struct vm_string *name, vm_value *result);
int bind_child_nodes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Makes a static NodeList of the given nodes, owned by the owner's Document (collection.c). */
int bind_static_node_list(struct vm_realm *realm, struct dom_node *owner, struct dom_node *const *nodes, size_t count, vm_value *result);
int bind_qualified_name_matches(const struct dom_element *element, const struct vm_string *name, const struct vm_string *lower);

/* Elements (element.c). */
int bind_element_has_class(const struct dom_element *element, const struct vm_string *name);
const char *bind_element_dir_keyword(const struct dom_element *element);

/* Events (event.c). */
struct bind_event *bind_event_of(vm_value value);
int bind_event_create(struct bind_window *window, int interface, struct vm_string *type, vm_value *value, struct bind_event **event);
int bind_event_install(struct bind_window *window);
int bind_submit_event(struct bind_window *window, struct dom_element *form, struct dom_element *submitter, int *canceled);
/* Tells the prelude that the popover attribute of a shown popover changed: one of another kind is hidden (its events run scripts). */
int bind_popover_changed(struct dom_element *element);
int bind_click(struct bind_window *window, struct dom_element *element);
int bind_click_covered(struct vm_cover cover, struct bind_window *window, struct dom_element *element);
struct vm_string *bind_element_target(struct dom_element *element, struct dom_element *submitter, int *blank);
int bind_click_dispatch(struct bind_window *window, vm_value target, vm_value event_value, int *canceled);
int bind_click_dispatch_covered(struct vm_cover cover, struct bind_window *window, vm_value target, vm_value event_value, int *canceled);
int bind_dispatch(struct bind_window *window, vm_value target, vm_value event_value, int *canceled);
int bind_dispatch_covered(struct vm_cover cover, struct bind_window *window, vm_value target, vm_value event_value, int *canceled);
void *bind_unit_begin(struct bind_window *window, int weak);
void bind_unit_end(void *unit);
int bind_event_prepare(struct bind_window *window, struct dom_node *target, int interface, const char *type, unsigned flags, vm_value *event_value, vm_value *target_value, struct bind_event **event);
int bind_event_construct(struct vm_realm *realm, int interface, const vm_value *args, unsigned count, vm_value *result, struct bind_event **event);
/* bind_event_construct for an interface derived from interface whose prototype is fallback when new.target gives none. */
int bind_event_construct_prototype(struct vm_realm *realm, int interface, struct vm_object *fallback, const vm_value *args, unsigned count, vm_value *result,
    struct bind_event **event);
/* Takes a legacy initializer's view: a Window, or null for null and undefined; a TypeError otherwise. */
int bind_event_window_value(struct vm_realm *realm, vm_value given, vm_value *view);
/* Makes an event's base state anew for a legacy initializer: its type and flags, ready to be dispatched. */
void bind_event_initialize(struct vm_heap *heap, struct bind_event *event, struct vm_string *type, int bubbles, int cancelable);
/* Converts a value to a USVString: the DOMString with each lone surrogate as U+FFFD. */
int bind_event_scalar_string(struct vm_realm *realm, vm_value given, struct vm_string **text);

/* The events of the surface table's interfaces (surface-event.c). */
/* The one constructor of the table's event interfaces that new makes. */
int bind_surface_event_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
/* Makes an event of the table's interface of a surface number from its constructor's arguments, which the caller has pinned. */
int bind_surface_event_make(struct vm_realm *realm, uint32_t number, const vm_value *args, unsigned count, vm_value *result);
/* Makes an event of a surface interface's ancestor one of that interface, with its prototype (the ancestor's when the window has no table). */
int bind_surface_event_attach(struct bind_window *window, uint32_t number, vm_value value, struct bind_event *event);
/* Fires contentvisibilityautostatechange at an element's wrapper, which the caller keeps alive (surface-event.c). */
int bind_fire_visibility_event(struct vm_cover cover, struct bind_window *window, vm_value target, int skipped);
/* Makes a trusted PromiseRejectionEvent of the window; the caller has pinned *value's slot. */
int bind_surface_rejection_event(struct bind_window *window, const char *type, int cancelable, vm_value promise, vm_value reason, vm_value *value, struct bind_event **event);
/* Makes a trusted WebGLContextEvent of the window; the caller has pinned *value's slot. */
int bind_surface_webgl_event(struct bind_window *window, const char *type, int cancelable, const char *message, vm_value *value, struct bind_event **event);
/* Makes a trusted uncapturederror event of the window with a GPUError; the caller has pinned *value's slot and the error. */
int bind_surface_gpu_event(struct bind_window *window, vm_value error, vm_value *value, struct bind_event **event);
struct dom_node *bind_surface_event_source(const struct bind_event *event);
int bind_event_init_mouse(struct vm_realm *realm, vm_value init, struct bind_event *event);
void bind_event_set_mouse(const struct bind_window *window, struct bind_event *event, const struct bind_mouse *mouse);
/* The window's time at a moment of the monotonic clock in microseconds, not after latest; latest when it cannot be told. */
double bind_event_time_at(const struct bind_window *window, int64_t made_us, double latest);
void bind_event_set_pointer(struct bind_event *event, const struct bind_pointer *pointer);
int bind_event_init_related(struct vm_realm *realm, vm_value init, struct bind_event *event);
int bind_event_is_mouse(int interface);
int bind_interface_parent(int interface);
int bind_event_this(struct vm_realm *realm, vm_value this_value, int interface, struct bind_event **event);
int bind_event_init_message(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The modifiers' getters of MouseEvent, and the modifiers of an event's init (input.c). */
int bind_event_shift_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_ctrl_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_alt_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_meta_key(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_init_modifiers(struct vm_realm *realm, vm_value init, struct bind_event *event);
int bind_mouse_get_modifier_state(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_event_init_keyboard(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_listeners_of(struct bind_window *window, vm_value target, int create, struct bind_listeners **listeners);
int bind_event_target_init(struct vm_realm *realm, struct vm_object *object);
struct vm_cell *bind_event_target_payload(vm_value value, const struct vm_cell_type *type);
int bind_node_listeners(struct dom_node *node, int create, struct bind_listeners **listeners);
int bind_listeners_add(struct vm_heap *heap, struct bind_listeners *listeners, const struct bind_listener *listener, size_t position);
void bind_listener_barrier(struct vm_heap *heap, struct bind_listeners *listeners, const struct bind_listener *listener);
int bind_listeners_find(const struct bind_listeners *listeners, const struct vm_string *type, vm_value callback, int capture, int handler, size_t *index);
int bind_listeners_find_handler(const struct bind_listeners *listeners, const struct vm_string *type, size_t *index);
int bind_node_default_passive(const struct dom_node *node, const struct vm_string *type);
int bind_default_passive(struct bind_window *window, vm_value target, const struct vm_string *type);
void bind_listeners_remove(struct bind_listeners *listeners, size_t index);
/* Takes every listener off a target's listeners. */
void bind_listeners_clear(struct bind_listeners *listeners);

/* Event handlers (handler.c). */
int bind_define_handlers(struct bind_window *window, struct vm_object *prototype, int interface);
/* Takes away from a window whose document is not in a secure context the members only one has, before its first script runs (window.c). */
int bind_window_set_insecure(struct bind_window *window);
int bind_handler_prepare(struct bind_window *window, vm_value current, struct vm_string *type);
/* The handler of a type (an atom) of any event target, as its on attribute reads and sets it (handler.c). */
int bind_handler_value(struct bind_window *window, vm_value target, struct vm_string *type, vm_value *result);
int bind_handler_put(struct bind_window *window, vm_value target, struct vm_string *type, vm_value value);
int bind_handler_attribute_type(const struct dom_element *element, const struct vm_string *name);
int bind_handler_attribute_pending(const struct dom_node *node, const struct bind_listeners *listeners, const struct vm_string *type,
    const struct vm_string *name);
int bind_handler_attribute_changed(struct bind_window *window, struct dom_element *element, int type_index, int existed);

/* The timers (timer.c). */
void bind_timers_trace(struct vm_heap *heap, struct bind_window *window);
void bind_timers_drop(struct bind_window *window);
/* Adds a timer to the window's queue; one of the browser's own tasks has the number 0. */
int bind_timer_push(struct bind_window *window, const struct bind_timer *timer);
/*
 * Starts a timer that calls a function (never a string, which the page's
 * policy may not allow to run) after delay milliseconds: the page's, or one
 * of the browser's own scripts (BIND_TIMER_OWN); stops one of the browser's
 * own by its number.
 */
int bind_timer_start(struct vm_realm *realm, vm_value callback, double delay, unsigned flags);
void bind_timer_stop(struct vm_realm *realm, uint32_t id);
int bind_set_timeout(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_interval(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clear_timer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_own_timer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_own_page_timer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_clear_own_timer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_request_animation_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_set_own_animation_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_cancel_animation_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* Typed native table child operations (table.c). */
int bind_table_caption_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_caption_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_caption_create(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_caption_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_head_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_head_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_head_create(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_head_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_foot_get(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_foot_set(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_foot_create(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_foot_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);

/* Native row mutations and pure logical membership (table-row.c, collection.c). */
int bind_table_body_create(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_row_insert(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_table_row_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_section_row_insert(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_section_row_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_row_cell_insert(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_row_cell_delete(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_row_index(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
int bind_row_section_index(struct vm_realm *realm, vm_value receiver, const vm_value *args, unsigned count, vm_value *result);
struct dom_node *bind_table_row_next(struct dom_node *table, struct dom_node *previous);

#endif
